// rawmouse.cpp
#include "mouse.h"

namespace
{

constexpr USHORT UsagePageGeneric = 1;
constexpr USHORT UsageMouse = 2;
constexpr UINT WM_REREGISTER = WM_APP + 1;
const wchar_t ClassName[] = L"dinput8 raw mouse";

SRWLOCK s_lock = SRWLOCK_INIT;
INIT_ONCE s_once = INIT_ONCE_STATIC_INIT;
std::vector<MouseSink*>* s_sinks;
USHORT s_buttons;
DWORD s_sequence;
HWND s_window;
bool s_running;
// a 32-bit process on 64-bit windows gets 64-bit headers from GetRawInputBuffer
UINT s_dataOffset = sizeof(RAWINPUTHEADER);
ULONG_PTR s_align = sizeof(void*);

// absolute devices (rdp, vm tablets) send positions, turned into deltas here
bool s_haveAbsolute;
LONG s_absoluteX, s_absoluteY;

bool FindRegistration(RAWINPUTDEVICE* found)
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
        if (devices[i].usUsagePage == UsagePageGeneric && devices[i].usUsage == UsageMouse)
        {
            *found = devices[i];
            return true;
        }
    }
    return false;
}

bool Register()
{
    RAWINPUTDEVICE existing;
    if (FindRegistration(&existing) && existing.hwndTarget != s_window)
        Log(LogLevel::Info, "raw mouse: taking over the registration of window %p, flags 0x%lX", existing.hwndTarget,
            existing.dwFlags);
    RAWINPUTDEVICE device{UsagePageGeneric, UsageMouse, RIDEV_INPUTSINK, s_window};
    if (RegisterRawInputDevices(&device, 1, sizeof(device)))
        return true;
    Log(LogLevel::Info, "raw mouse: RegisterRawInputDevices failed, error %lu", GetLastError());
    return false;
}

void Translate(const RAWMOUSE& mouse, std::vector<MouseEvent>& events)
{
    MouseEvent event{};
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
        s_haveAbsolute = false;
    }

    USHORT flags = mouse.usButtonFlags;
    for (int i = 0; i < 5; i++)
    {
        if (flags & (RI_MOUSE_BUTTON_1_DOWN << (i * 2)))
            event.down |= 1 << i;
        if (flags & (RI_MOUSE_BUTTON_1_UP << (i * 2)))
            event.up |= 1 << i;
    }
    if (flags & RI_MOUSE_WHEEL)
        event.wheel = (SHORT)mouse.usButtonData;

    if (event.dx || event.dy || event.wheel || event.down || event.up)
        events.push_back(event);
}

void Drain(std::vector<MouseEvent>& events)
{
    alignas(8) static BYTE buffer[16384];
    for (;;)
    {
        UINT size = sizeof(buffer);
        UINT count = GetRawInputBuffer((RAWINPUT*)buffer, &size, sizeof(RAWINPUTHEADER));
        if (count == 0 || count == (UINT)-1)
            return;
        RAWINPUT* input = (RAWINPUT*)buffer;
        for (UINT i = 0; i < count; i++)
        {
            if (input->header.dwType == RIM_TYPEMOUSE)
                Translate(*(const RAWMOUSE*)((const BYTE*)input + s_dataOffset), events);
            ULONG_PTR next = (ULONG_PTR)input + input->header.dwSize;
            input = (RAWINPUT*)((next + s_align - 1) & ~(s_align - 1));
        }
    }
}

void Deliver(std::vector<MouseEvent>& events)
{
    if (events.empty())
        return;
    HWND foreground = GetForegroundWindow();
    DWORD time = GetTickCount();
    AcquireSRWLockExclusive(&s_lock);
    for (MouseEvent& event : events)
    {
        event.sequence = ++s_sequence;
        s_buttons = (s_buttons | event.down) & ~event.up;
    }
    for (MouseSink* sink : *s_sinks)
        sink->OnMouse(events.data(), events.size(), foreground, time);
    ReleaseSRWLockExclusive(&s_lock);
    events.clear();
}

std::vector<MouseEvent>* s_events;

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_REREGISTER)
    {
        Register();
        return 0;
    }
    // what GetRawInputBuffer left behind
    if (message == WM_INPUT && s_events)
    {
        RAWINPUT input;
        UINT size = sizeof(input);
        if (GetRawInputData((HRAWINPUT)lparam, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            input.header.dwType == RIM_TYPEMOUSE)
            Translate(input.data.mouse, *s_events);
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
        Log(LogLevel::Info, "raw mouse: CreateWindowEx failed, error %lu", GetLastError());
    s_running = s_window && Register();
    SetEvent((HANDLE)ready);
    if (!s_running)
        return 0;

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    std::vector<MouseEvent> events;
    events.reserve(1024);
    s_events = &events;
    for (;;)
    {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, INFINITE, QS_RAWINPUT | QS_POSTMESSAGE | QS_SENDMESSAGE);
        // clears the wake bit first, so input that comes during Drain wakes the next wait
        GetQueueStatus(QS_RAWINPUT);
        Drain(events);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        Deliver(events);
    }
}

BOOL CALLBACK StartOnce(PINIT_ONCE, PVOID, PVOID*)
{
    char value[8];
    if (GetEnvironmentVariableA("DINPUT8_RAWMOUSE", value, sizeof(value)) && value[0] == '0')
    {
        Log(LogLevel::Info, "raw mouse: off");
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
    s_sinks = new std::vector<MouseSink*>();
    // raw input only reports changes; GetAsyncKeyState reads the physical buttons, as raw input does
    const int keys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
    for (int i = 0; i < 5; i++)
        if (GetAsyncKeyState(keys[i]) & 0x8000)
            s_buttons |= 1 << i;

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
    Log(LogLevel::Info, "raw mouse: %s", s_running ? "on" : "failed, the system mouse is used");
    return TRUE;
}

}  // namespace

bool RawMouseStart()
{
    InitOnceExecuteOnce(&s_once, StartOnce, nullptr, nullptr);
    return s_running;
}

void RawMouseCheck()
{
    if (!s_running)
        return;
    RAWINPUTDEVICE found;
    if (FindRegistration(&found) && found.hwndTarget == s_window)
        return;
    PostMessageW(s_window, WM_REREGISTER, 0, 0);
}

void RawMouseLock()
{
    AcquireSRWLockExclusive(&s_lock);
}

void RawMouseUnlock()
{
    ReleaseSRWLockExclusive(&s_lock);
}

void RawMouseAttach(MouseSink* sink)
{
    s_sinks->push_back(sink);
}

void RawMouseDetach(MouseSink* sink)
{
    std::erase(*s_sinks, sink);
}

USHORT RawMouseButtons()
{
    return s_buttons;
}
