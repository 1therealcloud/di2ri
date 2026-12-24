/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// rawinput.cpp
#include "rawinput.h"

#include <algorithm>
#include <atomic>
#include <bitset>

namespace
{

constexpr USHORT UsagePageGeneric = 1;
constexpr USHORT UsageMouse = 2;
constexpr USHORT UsageKeyboard = 6;
constexpr UINT WM_REGISTER = WM_APP + 1;
constexpr UINT WM_UPDATEHOOK = WM_APP + 2;
constexpr USHORT OverrunMakeCode = 0xFF;
const wchar_t ClassName[] = L"dinput8 raw input";

SRWLOCK s_lock = SRWLOCK_INIT;
INIT_ONCE s_once = INIT_ONCE_STATIC_INIT;
HWND s_window;
bool s_running;
// a 32-bit process on 64-bit windows gets 64-bit headers from GetRawInputBuffer
UINT s_dataOffset = sizeof(RAWINPUTHEADER);
ULONG_PTR s_align = sizeof(void*);

// under the lock
std::vector<RawSink*>* s_sinks;
std::vector<HWND>* s_noWinKey;
USHORT s_buttons;
std::bitset<256> s_keys;
DWORD s_sequence;

// the thread's own
std::vector<RawEvent>* s_events;
std::bitset<256> s_threadKeys;
HHOOK s_hook;
enum class WinKey : BYTE
{
    Up,
    Passed,
    Swallowed,
} s_winKeys[2];
// devices held exclusively, by kind
std::atomic<int> s_exclusive[3];

// absolute devices (rdp, vm tablets) send positions, turned into deltas here
bool s_haveAbsolute;
LONG s_absoluteX, s_absoluteY;

// what the thread got, logged every few seconds while there is input
constexpr ULONGLONG StatsPeriod = 5000;
struct
{
    ULONGLONG start;
    DWORD packets[3];
    DWORD wakeups;
    DWORD batches;
    DWORD biggestBatch;
} s_stats;

USHORT UsageOf(RawKind kind)
{
    return kind == RawKind::Mouse ? UsageMouse : UsageKeyboard;
}

bool FindRegistration(USHORT usage, RAWINPUTDEVICE* found)
{
    UINT count = 0;
    GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
    if (!count)
        return false;
    std::vector<RAWINPUTDEVICE> devices(count);
    if (GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) == (UINT)-1)
        return false;
    for (UINT i = 0; i < count; i++)
    {
        if (devices[i].usUsagePage == UsagePageGeneric && devices[i].usUsage == usage)
        {
            *found = devices[i];
            return true;
        }
    }
    return false;
}

// what GetAsyncKeyState says about the keys; one it can't tell is in neither set
void ReadKeys(std::bitset<256>& down, std::bitset<256>& up)
{
    const BYTE digits[] = {VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, 0,          VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6,
                           0,          VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD0, VK_DECIMAL};
    // the virtual keys are those of the layout in front
    HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
    UINT virtualKeys[256] = {};
    int keysOf[256] = {};
    for (int key = 1; key < 256; key++)
    {
        UINT vk = key == DIK_PAUSE ? VK_PAUSE
                                   : MapVirtualKeyExW((key & 0x7F) | (key & 0x80 ? 0xE000 : 0), MAPVK_VSC_TO_VK_EX, layout);
        virtualKeys[key] = vk & 0xFF;
        keysOf[vk & 0xFF]++;
    }
    for (int key = 1; key < 256; key++)
    {
        UINT vk = virtualKeys[key];
        if (!vk)
            continue;
        BYTE digit = key >= DIK_NUMPAD7 && key <= DIK_DECIMAL ? digits[key - DIK_NUMPAD7] : 0;
        bool digitDown = digit && (GetAsyncKeyState(digit) & 0x8000);
        bool vkDown = (GetAsyncKeyState(vk) & 0x8000) != 0;
        // both enters are one virtual key, and so are the arrows and the numpad without num lock
        if (digitDown || (vkDown && keysOf[vk] == 1))
            down.set(key);
        else if (!vkDown)
            up.set(key);
    }
}

// raw input only reports changes, and none that happen on the secure desktop or in front of an elevated window: lets
// go of what isn't held any more, with presses also takes what is
void SyncKeys(std::vector<RawEvent>& events, bool presses)
{
    std::bitset<256> down, up;
    ReadKeys(down, up);
    for (int key = 1; key < 256; key++)
    {
        bool held = s_threadKeys.test(key);
        if (held ? !up.test(key) : !presses || !down.test(key))
            continue;
        s_threadKeys.set(key, !held);
        events.push_back({RawKind::Keyboard, (BYTE)key, !held});
    }
}

// GetAsyncKeyState reads the physical buttons, as raw input does
void SyncButtons(std::vector<RawEvent>& events, bool presses)
{
    const int keys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    USHORT buttons = 0;
    for (int i = 0; i < 5; i++)
        if (GetAsyncKeyState(keys[i]) & 0x8000)
            buttons |= 1 << i;
    // only this thread writes s_buttons
    RawEvent event{RawKind::Mouse};
    event.buttonsUp = s_buttons & ~buttons;
    if (presses)
        event.buttonsDown = buttons & ~s_buttons;
    if (event.buttonsUp || event.buttonsDown)
        events.push_back(event);
}

// an exclusive device takes the legacy messages away from the whole process, as in the system dinput; the sink
// stays since the message-only window is never the foreground one
DWORD FlagsOf(RawKind kind)
{
    if (!s_exclusive[(int)kind])
        return RIDEV_INPUTSINK;
    return RIDEV_INPUTSINK | RIDEV_NOLEGACY | (kind == RawKind::Mouse ? RIDEV_CAPTUREMOUSE : RIDEV_NOHOTKEYS);
}

void TranslateMouse(const RAWMOUSE& mouse, std::vector<RawEvent>& events)
{
    RawEvent event{RawKind::Mouse};
    if (mouse.usFlags & MOUSE_MOVE_ABSOLUTE)
    {
        bool desktop = (mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        LONG x = MulDiv(mouse.lLastX, GetSystemMetrics(desktop ? SM_CXVIRTUALSCREEN : SM_CXSCREEN), 65535);
        LONG y = MulDiv(mouse.lLastY, GetSystemMetrics(desktop ? SM_CYVIRTUALSCREEN : SM_CYSCREEN), 65535);
        if (s_haveAbsolute)
        {
            event.dx = x - s_absoluteX;
            event.dy = y - s_absoluteY;
        }
        s_haveAbsolute = true;
        s_absoluteX = x;
        s_absoluteY = y;
    }
    else
    {
        event.dx = mouse.lLastX;
        event.dy = mouse.lLastY;
        // a click can come without the flag
        if (event.dx || event.dy)
            s_haveAbsolute = false;
    }

    USHORT flags = mouse.usButtonFlags;
    for (int i = 0; i < 5; i++)
    {
        if (flags & (RI_MOUSE_BUTTON_1_DOWN << (i * 2)))
            event.buttonsDown |= 1 << i;
        if (flags & (RI_MOUSE_BUTTON_1_UP << (i * 2)))
            event.buttonsUp |= 1 << i;
    }
    if (flags & RI_MOUSE_WHEEL)
        event.wheel = (SHORT)mouse.usButtonData;

    if (event.dx || event.dy || event.wheel || event.buttonsDown || event.buttonsUp)
        events.push_back(event);
}

void TranslateKeyboard(const RAWKEYBOARD& keyboard, std::vector<RawEvent>& events)
{
    // 0xFF is the second half of pause and other escaped sequences
    if (keyboard.VKey == 0xFF || keyboard.MakeCode == OverrunMakeCode)
        return;
    USHORT code = keyboard.MakeCode & 0x7F;
    bool extended = (keyboard.Flags & RI_KEY_E0) != 0;
    if (!code)
    {
        // some injected input comes with a virtual key only
        UINT scan = MapVirtualKeyW(keyboard.VKey, MAPVK_VK_TO_VSC_EX);
        code = scan & 0x7F;
        // raw input gives the generic vk_control and keeps the e0 in the flags
        extended = extended || (scan & 0xFF00) == 0xE000;
        if (!code)
            return;
    }
    BYTE key;
    if (keyboard.Flags & RI_KEY_E1)
    {
        if (code != 0x1D)
            return;
        key = DIK_PAUSE;
    }
    else
    {
        // the shifts windows wraps around print screen and the grey keys with num lock on
        if (extended && (code == 0x2A || code == 0x36))
            return;
        key = (BYTE)(code | (extended ? 0x80 : 0));
    }

    bool down = !(keyboard.Flags & RI_KEY_BREAK);
    // auto-repeat: dinput only reports changes
    if (s_threadKeys.test(key) == down)
        return;
    s_threadKeys.set(key, down);
    RawEvent event{RawKind::Keyboard, key, down};
    events.push_back(event);
}

void Translate(const RAWINPUTHEADER& header, const BYTE* data, std::vector<RawEvent>& events)
{
    if (header.dwType == RIM_TYPEMOUSE || header.dwType == RIM_TYPEKEYBOARD)
        s_stats.packets[header.dwType == RIM_TYPEMOUSE ? (int)RawKind::Mouse : (int)RawKind::Keyboard]++;
    if (header.dwType == RIM_TYPEMOUSE)
        TranslateMouse(*(const RAWMOUSE*)data, events);
    else if (header.dwType == RIM_TYPEKEYBOARD)
        TranslateKeyboard(*(const RAWKEYBOARD*)data, events);
}

void Drain(std::vector<RawEvent>& events)
{
    alignas(8) static BYTE buffer[16384];
    for (;;)
    {
        UINT size = sizeof(buffer);
        UINT count = GetRawInputBuffer((RAWINPUT*)buffer, &size, sizeof(RAWINPUTHEADER));
        if (count == 0 || count == (UINT)-1)
            return;
        s_stats.batches++;
        s_stats.biggestBatch = count > s_stats.biggestBatch ? count : s_stats.biggestBatch;
        RAWINPUT* input = (RAWINPUT*)buffer;
        for (UINT i = 0; i < count; i++)
        {
            Translate(input->header, (const BYTE*)input + s_dataOffset, events);
            ULONG_PTR next = (ULONG_PTR)input + input->header.dwSize;
            input = (RAWINPUT*)((next + s_align - 1) & ~(s_align - 1));
        }
    }
}

void Deliver(std::vector<RawEvent>& events, bool always = false)
{
    if (events.empty() && !always)
        return;
    HWND foreground = GetForegroundWindow();
    DWORD time = GetTickCount();
    AcquireSRWLockExclusive(&s_lock);
    for (RawEvent& event : events)
    {
        event.sequence = ++s_sequence;
        if (event.kind == RawKind::Mouse)
            s_buttons = (s_buttons | event.buttonsDown) & ~event.buttonsUp;
        else
            s_keys.set(event.key, event.down);
    }
    for (RawSink* sink : *s_sinks)
        sink->OnInput(events.data(), events.size(), foreground, time);
    ReleaseSRWLockExclusive(&s_lock);
    events.clear();
}

void Resync(RawKind kind, bool presses)
{
    // with the legacy messages off GetAsyncKeyState isn't to be trusted
    if (!s_events || (!presses && s_exclusive[(int)kind]))
        return;
    // what is already in the queue goes first
    Drain(*s_events);
    if (kind == RawKind::Mouse)
        SyncButtons(*s_events, presses);
    else
        SyncKeys(*s_events, presses);
    Deliver(*s_events);
}

// foreground devices let go as soon as the window goes to the back, not on the next input. the desktop switches for
// ctrl+alt+del, the lock screen and uac
void CALLBACK ForegroundChanged(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD)
{
    if (!s_events)
        return;
    Deliver(*s_events, true);
    Resync(RawKind::Keyboard, false);
    Resync(RawKind::Mouse, false);
}

bool Register(RawKind kind)
{
    USHORT usage = UsageOf(kind);
    DWORD flags = FlagsOf(kind);
    const char* name = kind == RawKind::Mouse ? "mouse" : "keyboard";
    RAWINPUTDEVICE existing;
    bool ours = false;
    if (FindRegistration(usage, &existing))
    {
        ours = existing.hwndTarget == s_window;
        if (ours && existing.dwFlags == flags)
        {
            Resync(kind, false);
            return true;
        }
        if (!ours)
            Log(LogLevel::Info, "raw input: taking over the %s from window %p, flags 0x%lX", name,
                existing.hwndTarget, existing.dwFlags);
    }
    RAWINPUTDEVICE device{UsagePageGeneric, usage, flags, s_window};
    if (!RegisterRawInputDevices(&device, 1, sizeof(device)))
    {
        Log(LogLevel::Info, "raw input: %s not registered with 0x%lX, error %lu", name, flags, GetLastError());
        return false;
    }
    if (ours)
    {
        Log(LogLevel::Info, "raw input: %s flags 0x%lX", name, flags);
        return true;
    }
    Resync(kind, true);
    Log(LogLevel::Info, "raw input: %s registered", name);
    return true;
}

void ReportStats()
{
    ULONGLONG now = GetTickCount64();
    if (!s_stats.start)
        s_stats.start = now;
    ULONGLONG elapsed = now - s_stats.start;
    if (elapsed < StatsPeriod)
        return;
    DWORD mouse = s_stats.packets[(int)RawKind::Mouse];
    DWORD keyboard = s_stats.packets[(int)RawKind::Keyboard];
    if (mouse || keyboard)
        Log(LogLevel::Info,
            "raw input: mouse %llu/s, keyboard %llu/s, %llu wakeups/s, %lu reads, up to %lu packets in one",
            mouse * 1000ull / elapsed, keyboard * 1000ull / elapsed, s_stats.wakeups * 1000ull / elapsed,
            s_stats.batches, s_stats.biggestBatch);
    s_stats = {};
    s_stats.start = now;
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM wparam, LPARAM lparam)
{
    auto* key = (const KBDLLHOOKSTRUCT*)lparam;
    if (code == HC_ACTION && (key->vkCode == VK_LWIN || key->vkCode == VK_RWIN))
    {
        WinKey& state = s_winKeys[key->vkCode == VK_RWIN];
        if (key->flags & LLKHF_UP)
        {
            // windows gets the release of what it saw pressed, else the key stays down for it
            bool swallowed = state == WinKey::Swallowed;
            state = WinKey::Up;
            return swallowed ? 1 : CallNextHookEx(nullptr, code, wparam, lparam);
        }
        // the state here is from before this press, so it is up when the release was missed
        if (state == WinKey::Passed && (GetAsyncKeyState(key->vkCode) & 0x8000))
            return CallNextHookEx(nullptr, code, wparam, lparam);
        HWND root = GetAncestor(GetForegroundWindow(), GA_ROOT);
        AcquireSRWLockShared(&s_lock);
        bool block = root && std::find(s_noWinKey->begin(), s_noWinKey->end(), root) != s_noWinKey->end();
        ReleaseSRWLockShared(&s_lock);
        state = block ? WinKey::Swallowed : WinKey::Passed;
        if (block)
            return 1;
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}

void UpdateHook()
{
    AcquireSRWLockShared(&s_lock);
    bool wanted = !s_noWinKey->empty();
    ReleaseSRWLockShared(&s_lock);
    if (wanted && !s_hook)
    {
        s_winKeys[0] = GetAsyncKeyState(VK_LWIN) & 0x8000 ? WinKey::Passed : WinKey::Up;
        s_winKeys[1] = GetAsyncKeyState(VK_RWIN) & 0x8000 ? WinKey::Passed : WinKey::Up;
        s_hook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, g_self, 0);
        if (!s_hook)
            Log(LogLevel::Info, "raw input: windows key hook failed, error %lu", GetLastError());
    }
    else if (!wanted && s_hook)
    {
        UnhookWindowsHookEx(s_hook);
        s_hook = nullptr;
    }
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message)
    {
    case WM_REGISTER:
        return Register((RawKind)wparam);
    case WM_UPDATEHOOK:
        UpdateHook();
        return 0;
    case WM_INPUT:
        // what GetRawInputBuffer left behind
        if (s_events)
        {
            RAWINPUT input;
            UINT size = sizeof(input);
            if (GetRawInputData((HRAWINPUT)lparam, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1)
                Translate(input.header, (const BYTE*)&input.data, *s_events);
        }
        break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

DWORD WINAPI ThreadProc(void* ready)
{
    WNDCLASSEXW windowClass{sizeof(windowClass)};
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = g_self;
    windowClass.lpszClassName = ClassName;
    RegisterClassExW(&windowClass);
    s_window = CreateWindowExW(0, ClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_self, nullptr);
    if (!s_window)
        Log(LogLevel::Info, "raw input: CreateWindowEx failed, error %lu", GetLastError());
    s_running = s_window != nullptr;
    SetEvent((HANDLE)ready);
    if (!s_running)
        return 0;

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, ForegroundChanged, 0, 0,
                    WINEVENT_OUTOFCONTEXT);
    SetWinEventHook(EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_DESKTOPSWITCH, nullptr, ForegroundChanged, 0, 0,
                    WINEVENT_OUTOFCONTEXT);
    std::vector<RawEvent> events;
    events.reserve(1024);
    s_events = &events;
    // with the log on it also wakes by itself, so the numbers come on time and not with the next input
    DWORD wait = LogEnabled(LogLevel::Info) ? (DWORD)StatsPeriod : INFINITE;
    for (;;)
    {
        if (MsgWaitForMultipleObjects(0, nullptr, FALSE, wait, QS_ALLINPUT) != WAIT_TIMEOUT)
            s_stats.wakeups++;
        // clears the wake bit first, so input that comes during Drain wakes the next wait
        GetQueueStatus(QS_RAWINPUT);
        Drain(events);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        Deliver(events);
        if (wait != INFINITE)
            ReportStats();
    }
}

BOOL CALLBACK StartOnce(PINIT_ONCE, PVOID, PVOID*)
{
    char value[8];
    if (GetEnvironmentVariableA("DINPUT8_RAWINPUT", value, sizeof(value)) && value[0] == '0')
    {
        Log(LogLevel::Info, "raw input: off");
        return TRUE;
    }

#ifndef _WIN64
    BOOL wow64 = FALSE;
    if (IsWow64Process(GetCurrentProcess(), &wow64) && wow64)
    {
        s_dataOffset += 8;
        s_align = 8;
    }
#endif
    s_sinks = new std::vector<RawSink*>();
    s_noWinKey = new std::vector<HWND>();

    // the thread runs our code until the process exits
    HMODULE pinned;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCWSTR)&StartOnce,
                       &pinned);

    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE thread = ready ? CreateThread(nullptr, 0, ThreadProc, ready, 0, nullptr) : nullptr;
    if (thread)
    {
        WaitForSingleObject(ready, INFINITE);
        CloseHandle(thread);
    }
    if (ready)
        CloseHandle(ready);
    if (!s_running)
        Log(LogLevel::Info, "raw input: failed, the system devices are used");
    return TRUE;
}

}  // namespace

bool RawInputEnable(RawKind kind)
{
    InitOnceExecuteOnce(&s_once, StartOnce, nullptr, nullptr);
    if (!s_running)
        return false;
    return SendMessageW(s_window, WM_REGISTER, (WPARAM)kind, 0) != 0;
}

void RawInputLock()
{
    AcquireSRWLockExclusive(&s_lock);
}

void RawInputUnlock()
{
    ReleaseSRWLockExclusive(&s_lock);
}

void RawInputAttach(RawSink* sink)
{
    s_sinks->push_back(sink);
}

void RawInputDetach(RawSink* sink)
{
    std::erase(*s_sinks, sink);
}

USHORT RawMouseButtons()
{
    return s_buttons;
}

bool RawKeyDown(BYTE key)
{
    return s_keys.test(key);
}

bool RawInputHeld(RawKind kind)
{
    return s_exclusive[(int)kind] != 0;
}

void RawInputExclusive(RawKind kind, bool exclusive)
{
    int count = s_exclusive[(int)kind] += exclusive ? 1 : -1;
    if (count == (exclusive ? 1 : 0))
        PostMessageW(s_window, WM_REGISTER, (WPARAM)kind, 0);
}

void RawInputBlockWinKey(HWND root, bool block)
{
    if (block)
        s_noWinKey->push_back(root);
    else
    {
        auto it = std::find(s_noWinKey->begin(), s_noWinKey->end(), root);
        if (it == s_noWinKey->end())
            return;
        s_noWinKey->erase(it);
    }
    PostMessageW(s_window, WM_UPDATEHOOK, 0, 0);
}
