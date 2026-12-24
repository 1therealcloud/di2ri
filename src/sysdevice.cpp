/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// sysdevice.cpp
#include "sysdevice.h"

#include "rawinput.h"

#include <array>
#include <climits>
#include <lmcons.h>
#include <cstdio>
#include <cwctype>
#include <vector>

namespace
{

constexpr DWORD Unmapped = 0xFFFFFFFF;
constexpr int MouseAxes = 3;
constexpr int MouseButtons = 8;
// DIPROP_BUFFERSIZE takes any number, a bigger buffer than this is never needed
constexpr DWORD MaxBuffer = 65536;
constexpr UINT_PTR NoAppData = (UINT_PTR)-1;
// from dinputd.h, which the sdk no longer has
constexpr DWORD TypeMask = 0xFF;
constexpr DWORD Optional = 0x80000000;
constexpr ULONGLONG StatsPeriod = 5000;

// what dinput lists for an enhanced pc keyboard
const BYTE KeyboardKeys[] = {
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13,
    0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C,
    0x4D, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0x53, 0x56, 0x57, 0x58, 0x7E, 0x90, 0x99, 0x9C, 0x9D, 0xA0, 0xA1, 0xA2, 0xA4,
    0xAE, 0xB0, 0xB2, 0xB5, 0xB7, 0xB8, 0xC5, 0xC7, 0xC8, 0xC9, 0xCB, 0xCD, 0xCF, 0xD0, 0xD1, 0xD2, 0xD3, 0xDB, 0xDC,
    0xDD, 0xDE, 0xDF, 0xE3, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED};

const DWORD MouseType = DI8DEVTYPE_MOUSE | (DI8DEVTYPEMOUSE_UNKNOWN << 8);
const DWORD KeyboardType = DI8DEVTYPE_KEYBOARD | (DI8DEVTYPEKEYBOARD_PCENH << 8);

// the physical device semantics of action mapping
constexpr DWORD KeyboardSemantic = 0x81000000;
constexpr DWORD MouseSemantic = 0x82000000;

DWORD Instance(DWORD id)
{
    return (id >> 8) & 0xFFFF;
}

DWORD ScanCode(BYTE key)
{
    if (key == DIK_PAUSE)
        return 0x45;
    if (key == DIK_NUMLOCK)
        return 0x451DE1;
    if (key & 0x80)
        return ((key & 0x7Fu) << 8) | 0xE0;
    return key;
}

// keys GetKeyNameText has no name for
const struct
{
    BYTE key;
    const wchar_t* name;
} MediaKeys[] = {
    {0x90, L"Prev Track"}, {0x99, L"Next Track"}, {0xA0, L"Mute"},     {0xA1, L"Calculator"}, {0xA2, L"Play/Pause"},
    {0xA4, L"Media Stop"}, {0xAE, L"Volume -"},   {0xB0, L"Volume +"}, {0xB2, L"Web/Home"},   {0xDE, L"Power"},
    {0xDF, L"Sleep"},      {0xE3, L"Wake"},       {0xE5, L"Search"},   {0xE6, L"Favorites"},  {0xE7, L"Refresh"},
    {0xE8, L"Web Stop"},   {0xE9, L"Forward"},    {0xEA, L"Back"},     {0xEB, L"My Computer"}, {0xEC, L"Mail"},
    {0xED, L"Media"},
};

// the character of the key, else its name
void KeyName(BYTE key, wchar_t* name, int size)
{
    for (const auto& media : MediaKeys)
    {
        if (media.key == key)
        {
            wcscpy_s(name, size, media.name);
            return;
        }
    }
    if (key <= 0x53)
    {
        // the layout of the active window's thread, as the system dinput; flag 0 keeps its dead key behavior too
        HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetActiveWindow(), nullptr));
        UINT vk = MapVirtualKeyExW(key, MAPVK_VSC_TO_VK_EX, layout);
        BYTE state[256] = {};
        wchar_t typed[MAX_PATH];
        if (ToUnicodeEx(vk, key, state, typed, MAX_PATH, 0, layout) == 1 &&
            (iswctype(typed[0], _UPPER | _LOWER | _ALPHA) || iswctype(typed[0], _PUNCT)))
        {
            name[0] = towupper(typed[0]);
            name[1] = 0;
            return;
        }
    }
    // num lock is the extended 0x45 for GetKeyNameText, pause the plain one
    LONG lparam = key == DIK_PAUSE ? 0x45 << 16 : (key & 0x7F) << 16;
    if ((key & 0x80 && key != DIK_PAUSE) || key == DIK_NUMLOCK)
        lparam |= 1 << 24;
    if (!GetKeyNameTextW(lparam, name, size))
        name[0] = 0;
}

void CopyName(const wchar_t* from, wchar_t* to, int size)
{
    wcsncpy_s(to, size, from, _TRUNCATE);
}

void CopyName(const wchar_t* from, char* to, int size)
{
    if (!WideCharToMultiByte(CP_ACP, 0, from, -1, to, size, nullptr, nullptr))
        to[0] = 0;
}

template <class Char>
struct Types;

template <>
struct Types<char>
{
    using DeviceInstance = DIDEVICEINSTANCEA;
    using DeviceInstanceDX3 = DIDEVICEINSTANCE_DX3A;
    using ObjectInstance = DIDEVICEOBJECTINSTANCEA;
    using ObjectInstanceDX3 = DIDEVICEOBJECTINSTANCE_DX3A;
    using ObjectCallback = LPDIENUMDEVICEOBJECTSCALLBACKA;
    using ActionFormat = DIACTIONFORMATA;
    using Action = DIACTIONA;
};

template <>
struct Types<wchar_t>
{
    using DeviceInstance = DIDEVICEINSTANCEW;
    using DeviceInstanceDX3 = DIDEVICEINSTANCE_DX3W;
    using ObjectInstance = DIDEVICEOBJECTINSTANCEW;
    using ObjectInstanceDX3 = DIDEVICEOBJECTINSTANCE_DX3W;
    using ObjectCallback = LPDIENUMDEVICEOBJECTSCALLBACKW;
    using ActionFormat = DIACTIONFORMATW;
    using Action = DIACTIONW;
};

// crc32 as the system dinput has it: the table starts with the polynomial, not 0, and every field is walked from
// its last byte back
class ActionCrc
{
public:
    explicit ActionCrc(DWORD seed) : m_crc(seed)
    {
    }

    // first..last, last byte included
    void Add(const void* first, const void* last)
    {
        static const auto table = [] {
            std::array<DWORD, 256> t{};
            for (DWORD i = 0; i < 256; i++)
            {
                DWORD c = i;
                for (int bit = 0; bit < 8; bit++)
                    c = c & 1 ? (c >> 1) ^ 0xEDB88320 : c >> 1;
                t[i] = c;
            }
            t[0] = 0x04C11DB7;
            return t;
        }();
        for (const BYTE* p = (const BYTE*)last; p >= (const BYTE*)first; p--)
            m_crc = (m_crc >> 8) ^ table[(*p ^ m_crc) & 0xFF];
    }

    DWORD Value() const
    {
        return m_crc;
    }

private:
    DWORD m_crc;
};

template <class Format>
DWORD FormatCrc(const Format* format, REFGUID device)
{
    ActionCrc crc(format->dwNumActions);
    crc.Add(&format->guidActionMap, &format->dwBufferSize);
    for (DWORD i = 0; i < format->dwNumActions; i++)
    {
        const auto& action = format->rgoAction[i];
        if (IsEqualGUID(action.guidInstance, device) && (action.dwHow & 0x3F) && !(action.dwFlags & DIA_APPNOMAP))
            crc.Add(&action.guidInstance, &action.dwHow);
    }
    return crc.Value();
}

class Locked
{
public:
    Locked()
    {
        RawInputLock();
    }

    ~Locked()
    {
        RawInputUnlock();
    }
};

LogLevel Changed(std::atomic<HRESULT>& last, HRESULT hr)
{
    return last.exchange(hr) == hr ? LogLevel::Trace : LogLevel::Info;
}

struct Object
{
    const GUID* guid;
    DWORD id;
    DWORD flags;
    DWORD native;
    BYTE key;
};

struct Slot
{
    DWORD offset = Unmapped;
    UINT_PTR appData = NoAppData;
    LONG delta = 0;
    LONG position = 0;
    bool down = false;
    // pressed since the last GetDeviceState, so a press shorter than a frame is still seen
    bool pressed = false;
};

class SysDevice final : public IDirectInputDevice8A, public IDirectInputDevice8W, public RawSink
{
public:
    explicit SysDevice(bool keyboard)
        : m_keyboard(keyboard), m_guid(keyboard ? GUID_SysKeyboard : GUID_SysMouse),
          m_name(keyboard ? "Keyboard" : "Mouse")
    {
        TrackObject(1);
        for (int& index : m_index)
            index = -1;
        if (keyboard)
        {
            for (BYTE key : KeyboardKeys)
            {
                m_index[key] = (int)m_objects.size();
                m_objects.push_back({&GUID_Key, (DWORD)(DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(key)), 0, key, key});
            }
        }
        else
        {
            m_index[0] = 0;
            m_objects.push_back({&GUID_XAxis, DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(0), DIDOI_ASPECTPOSITION, 0, 0});
            m_index[1] = 1;
            m_objects.push_back({&GUID_YAxis, DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(1), DIDOI_ASPECTPOSITION, 4, 0});
            if (GetSystemMetrics(SM_MOUSEWHEELPRESENT))
            {
                m_index[2] = 2;
                m_objects.push_back({&GUID_ZAxis, DIDFT_RELAXIS | DIDFT_MAKEINSTANCE(2), DIDOI_ASPECTPOSITION, 8, 0});
            }
            int buttons = GetSystemMetrics(SM_CMOUSEBUTTONS);
            buttons = buttons < 0 ? 0 : buttons > MouseButtons ? MouseButtons : buttons;
            for (int i = 0; i < buttons; i++)
            {
                m_index[MouseAxes + i] = (int)m_objects.size();
                m_objects.push_back({&GUID_Button, (DWORD)(DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(MouseAxes + i)), 0,
                                     (DWORD)(12 + i), 0});
            }
        }
        m_slots.resize(m_objects.size());
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (!out)
            return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirectInputDevice8A))
            *out = static_cast<IDirectInputDevice8A*>(this);
        else if (IsEqualIID(riid, IID_IDirectInputDevice8W))
            *out = static_cast<IDirectInputDevice8W*>(this);
        else
        {
            *out = nullptr;
            return LogCall(LogLevel::Info, E_NOINTERFACE, "%s(%p)::QueryInterface(%s)", m_name, this,
                           GuidName(riid));
        }
        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override
    {
        return (ULONG)m_refs.fetch_add(1) + 1;
    }

    STDMETHODIMP_(ULONG) Release() override
    {
        LONG refs = m_refs.fetch_sub(1) - 1;
        if (refs == 0)
        {
            Log(LogLevel::Info, "%s(%p) released", m_name, this);
            delete this;
        }
        return (ULONG)(refs < 0 ? 0 : refs);
    }

    STDMETHODIMP GetCapabilities(LPDIDEVCAPS caps) override
    {
        if (!caps)
            return E_POINTER;
        if (caps->dwSize != sizeof(DIDEVCAPS) && caps->dwSize != sizeof(DIDEVCAPS_DX3))
            return DIERR_INVALIDPARAM;
        DWORD size = caps->dwSize;
        ZeroMemory(caps, size);
        caps->dwSize = size;
        caps->dwFlags = DIDC_ATTACHED | DIDC_EMULATED;
        caps->dwDevType = m_keyboard ? KeyboardType : MouseType;
        if (m_keyboard)
            caps->dwButtons = 128;
        else
        {
            caps->dwAxes = m_index[2] >= 0 ? 3 : 2;
            caps->dwButtons = (DWORD)m_objects.size() - caps->dwAxes;
        }
        return DI_OK;
    }

    STDMETHODIMP GetProperty(REFGUID prop, LPDIPROPHEADER header) override
    {
        HRESULT hr = GetPropertyImpl(prop, header);
        return LogCall(LogLevel::Info, hr, "%s(%p)::GetProperty(%s, how %lu obj %lu)", m_name, this, PropName(prop),
                       header ? header->dwHow : 0, header ? header->dwObj : 0);
    }

    STDMETHODIMP SetProperty(REFGUID prop, LPCDIPROPHEADER header) override
    {
        DWORD value = header && header->dwSize >= sizeof(DIPROPDWORD) ? ((const DIPROPDWORD*)header)->dwData : 0;
        HRESULT hr = SetPropertyImpl(prop, header);
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetProperty(%s, how %lu obj %lu, dword %lu)", m_name, this,
                       PropName(prop), header ? header->dwHow : 0, header ? header->dwObj : 0, value);
    }

    STDMETHODIMP Acquire() override
    {
        HRESULT hr = AcquireImpl();
        return LogCall(Changed(m_lastAcquire, hr), hr, "%s(%p)::Acquire", m_name, this);
    }

    STDMETHODIMP Unacquire() override
    {
        HRESULT hr;
        {
            Locked lock;
            if (!m_acquired && !m_lost)
                hr = DI_NOEFFECT;
            else
            {
                m_acquired = false;
                m_lost = false;
                LetGo();
                hr = DI_OK;
            }
            ShowCursorAgain();
        }
        return LogCall(Changed(m_lastUnacquire, hr), hr, "%s(%p)::Unacquire", m_name, this);
    }

    STDMETHODIMP GetDeviceState(DWORD size, LPVOID data) override
    {
        HRESULT hr = GetDeviceStateImpl(size, data);
        return LogCall(Changed(m_lastState, hr), hr, "%s(%p)::GetDeviceState(%lu)", m_name, this, size);
    }

    STDMETHODIMP GetDeviceData(DWORD size, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) override
    {
        DWORD asked = count ? *count : 0;
        HRESULT hr = GetDeviceDataImpl(size, data, count, flags);
        return LogCall(Changed(m_lastData, hr), hr, "%s(%p)::GetDeviceData(%lu, %lu of %lu, 0x%lX)", m_name, this,
                       size, count ? *count : 0, asked, flags);
    }

    STDMETHODIMP SetDataFormat(LPCDIDATAFORMAT format) override
    {
        HRESULT hr = SetDataFormatImpl(format);
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetDataFormat(size %lu, objects %lu, flags 0x%lX)", m_name, this,
                       format ? format->dwDataSize : 0, format ? format->dwNumObjs : 0, format ? format->dwFlags : 0);
    }

    STDMETHODIMP SetEventNotification(HANDLE event) override
    {
        HRESULT hr = SetEventNotificationImpl(event);
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetEventNotification(%p)", m_name, this, event);
    }

    STDMETHODIMP SetCooperativeLevel(HWND window, DWORD flags) override
    {
        HRESULT hr = SetCooperativeLevelImpl(window, flags);
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetCooperativeLevel(%p, %s%s%s%s%s)", m_name, this, window,
                       flags & DISCL_EXCLUSIVE ? "EXCLUSIVE " : "", flags & DISCL_NONEXCLUSIVE ? "NONEXCLUSIVE " : "",
                       flags & DISCL_FOREGROUND ? "FOREGROUND " : "", flags & DISCL_BACKGROUND ? "BACKGROUND " : "",
                       flags & DISCL_NOWINKEY ? "NOWINKEY" : "");
    }

    STDMETHODIMP RunControlPanel(HWND, DWORD) override
    {
        wchar_t command[] = L"control.exe main.cpl";
        wchar_t keyboard[] = L"control.exe main.cpl @1";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process;
        HRESULT hr = DI_OK;
        if (CreateProcessW(nullptr, m_keyboard ? keyboard : command, nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                           &startup, &process))
        {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
        else
            hr = HRESULT_FROM_WIN32(GetLastError());
        return LogCall(LogLevel::Info, hr, "%s(%p)::RunControlPanel", m_name, this);
    }

    STDMETHODIMP Initialize(HINSTANCE, DWORD version, REFGUID guid) override
    {
        HRESULT hr = IsEqualGUID(guid, m_guid) ? DI_OK : DIERR_DEVICENOTREG;
        return LogCall(LogLevel::Info, hr, "%s(%p)::Initialize(0x%lX, %s)", m_name, this, version, GuidName(guid));
    }

    STDMETHODIMP CreateEffect(REFGUID guid, LPCDIEFFECT, LPDIRECTINPUTEFFECT* effect, LPUNKNOWN) override
    {
        if (effect)
            *effect = nullptr;
        return LogCall(LogLevel::Info, DIERR_UNSUPPORTED, "%s(%p)::CreateEffect(%s)", m_name, this, GuidName(guid));
    }

    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKA, LPVOID, DWORD) override
    {
        return DI_OK;
    }

    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKW, LPVOID, DWORD) override
    {
        return DI_OK;
    }

    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOA, REFGUID) override
    {
        return DIERR_DEVICENOTREG;
    }

    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOW, REFGUID) override
    {
        return DIERR_DEVICENOTREG;
    }

    STDMETHODIMP GetForceFeedbackState(LPDWORD) override
    {
        return DIERR_UNSUPPORTED;
    }

    STDMETHODIMP SendForceFeedbackCommand(DWORD) override
    {
        return DIERR_UNSUPPORTED;
    }

    STDMETHODIMP EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK, LPVOID, DWORD) override
    {
        return DI_OK;
    }

    STDMETHODIMP Escape(LPDIEFFESCAPE) override
    {
        return DIERR_UNSUPPORTED;
    }

    STDMETHODIMP Poll() override
    {
        HRESULT hr;
        {
            Locked lock;
            CheckForeground();
            hr = m_acquired ? DI_NOEFFECT : NotAcquired();
        }
        return LogCall(Changed(m_lastPoll, hr), hr, "%s(%p)::Poll", m_name, this);
    }

    STDMETHODIMP SendDeviceData(DWORD, LPCDIDEVICEOBJECTDATA, LPDWORD count, DWORD) override
    {
        Locked lock;
        if (count)
            *count = 0;
        return m_acquired ? DIERR_UNSUPPORTED : DIERR_NOTACQUIRED;
    }

    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA callback, LPVOID ref, DWORD flags) override
    {
        return LogCall(LogLevel::Info, EnumObjectsImpl<char>(callback, ref, flags), "%s(%p)::EnumObjectsA(0x%lX)",
                       m_name, this, flags);
    }

    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKW callback, LPVOID ref, DWORD flags) override
    {
        return LogCall(LogLevel::Info, EnumObjectsImpl<wchar_t>(callback, ref, flags), "%s(%p)::EnumObjectsW(0x%lX)",
                       m_name, this, flags);
    }

    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA info, DWORD obj, DWORD how) override
    {
        return LogCall(LogLevel::Info, GetObjectInfoImpl<char>(info, obj, how), "%s(%p)::GetObjectInfoA(%lu, %lu)",
                       m_name, this, obj, how);
    }

    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEW info, DWORD obj, DWORD how) override
    {
        return LogCall(LogLevel::Info, GetObjectInfoImpl<wchar_t>(info, obj, how), "%s(%p)::GetObjectInfoW(%lu, %lu)",
                       m_name, this, obj, how);
    }

    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEA info) override
    {
        return LogCall(LogLevel::Info, GetDeviceInfoImpl<char>(info), "%s(%p)::GetDeviceInfoA", m_name, this);
    }

    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEW info) override
    {
        return LogCall(LogLevel::Info, GetDeviceInfoImpl<wchar_t>(info), "%s(%p)::GetDeviceInfoW", m_name, this);
    }

    // effect files have nothing to do with the device, the system dinput reads them
    STDMETHODIMP EnumEffectsInFile(LPCSTR file, LPDIENUMEFFECTSINFILECALLBACK callback, LPVOID ref,
                                   DWORD flags) override
    {
        IDirectInputDevice8A* real = RealA();
        return LogCall(LogLevel::Info, real ? real->EnumEffectsInFile(file, callback, ref, flags) : DIERR_NOTFOUND,
                       "%s(%p)::EnumEffectsInFileA(\"%s\")", m_name, this, file ? file : "");
    }

    STDMETHODIMP EnumEffectsInFile(LPCWSTR file, LPDIENUMEFFECTSINFILECALLBACK callback, LPVOID ref,
                                   DWORD flags) override
    {
        IDirectInputDevice8W* real = RealW();
        return LogCall(LogLevel::Info, real ? real->EnumEffectsInFile(file, callback, ref, flags) : DIERR_NOTFOUND,
                       "%s(%p)::EnumEffectsInFileW(\"%ls\")", m_name, this, file ? file : L"");
    }

    STDMETHODIMP WriteEffectToFile(LPCSTR file, DWORD count, LPDIFILEEFFECT effects, DWORD flags) override
    {
        IDirectInputDevice8A* real = RealA();
        return LogCall(LogLevel::Info, real ? real->WriteEffectToFile(file, count, effects, flags) : DIERR_UNSUPPORTED,
                       "%s(%p)::WriteEffectToFileA(\"%s\")", m_name, this, file ? file : "");
    }

    STDMETHODIMP WriteEffectToFile(LPCWSTR file, DWORD count, LPDIFILEEFFECT effects, DWORD flags) override
    {
        IDirectInputDevice8W* real = RealW();
        return LogCall(LogLevel::Info, real ? real->WriteEffectToFile(file, count, effects, flags) : DIERR_UNSUPPORTED,
                       "%s(%p)::WriteEffectToFileW(\"%ls\")", m_name, this, file ? file : L"");
    }

    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATA format, LPCSTR, DWORD flags) override
    {
        return LogCall(LogLevel::Info, BuildActionMapImpl<char>(format, flags), "%s(%p)::BuildActionMapA(0x%lX)",
                       m_name, this, flags);
    }

    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATW format, LPCWSTR, DWORD flags) override
    {
        return LogCall(LogLevel::Info, BuildActionMapImpl<wchar_t>(format, flags), "%s(%p)::BuildActionMapW(0x%lX)",
                       m_name, this, flags);
    }

    STDMETHODIMP SetActionMap(LPDIACTIONFORMATA format, LPCSTR user, DWORD flags) override
    {
        wchar_t wide[UNLEN + 1] = {};
        if (user)
            MultiByteToWideChar(CP_ACP, 0, user, (int)strnlen(user, UNLEN), wide, UNLEN);
        return LogCall(LogLevel::Info, SetActionMapImpl<char>(format, user ? wide : nullptr, flags), "%s(%p)::SetActionMapA(0x%lX)", m_name, this,
                       flags);
    }

    STDMETHODIMP SetActionMap(LPDIACTIONFORMATW format, LPCWSTR user, DWORD flags) override
    {
        return LogCall(LogLevel::Info, SetActionMapImpl<wchar_t>(format, user, flags), "%s(%p)::SetActionMapW(0x%lX)", m_name,
                       this, flags);
    }

    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERA) override
    {
        return DIERR_NOTFOUND;
    }

    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERW) override
    {
        return DIERR_NOTFOUND;
    }

    void OnInput(const RawEvent* events, size_t count, HWND foreground, DWORD time) override
    {
        if (!m_acquired)
            return;
        if ((m_flags & DISCL_FOREGROUND) && !IsForeground(foreground))
        {
            Lose();
            return;
        }
        RawKind kind = m_keyboard ? RawKind::Keyboard : RawKind::Mouse;
        bool any = false;
        for (size_t i = 0; i < count; i++)
        {
            const RawEvent& event = events[i];
            if (event.kind != kind)
                continue;
            any = true;
            m_stats.events++;
            m_stats.sinceRead++;
            if (m_keyboard)
            {
                Button(m_index[event.key], event.down, time, event.sequence);
                continue;
            }
            const LONG moves[MouseAxes] = {event.dx, event.dy, event.wheel};
            for (int axis = 0; axis < MouseAxes; axis++)
                if (moves[axis])
                    Axis(m_index[axis], moves[axis], time, event.sequence);
            for (int button = 0; button < MouseButtons; button++)
            {
                if ((event.buttonsDown >> button) & 1)
                    Button(m_index[MouseAxes + button], true, time, event.sequence);
                if ((event.buttonsUp >> button) & 1)
                    Button(m_index[MouseAxes + button], false, time, event.sequence);
            }
        }
        if (any && m_event)
            SetEvent(m_event);
    }

private:
    ~SysDevice()
    {
        {
            Locked lock;
            if (m_attached)
                RawInputDetach(this);
            m_acquired = false;
            LetGo();
            ShowCursorAgain();
        }
        if (m_event)
            CloseHandle(m_event);
        if (m_realA)
            m_realA->Release();
        if (m_realW)
            m_realW->Release();
        TrackObject(-1);
    }

    bool IsAxis(int index) const
    {
        return (m_objects[index].id & DIDFT_AXIS) != 0;
    }

    bool IsForeground(HWND foreground) const
    {
        return foreground && (foreground == m_window || GetAncestor(foreground, GA_ROOT) == m_root);
    }

    // the first call after the loss says so, the next ones just say not acquired
    HRESULT NotAcquired()
    {
        if (!m_lost)
            return DIERR_NOTACQUIRED;
        m_lost = false;
        return DIERR_INPUTLOST;
    }

    void CheckForeground()
    {
        if (m_acquired && (m_flags & DISCL_FOREGROUND) && !IsForeground(GetForegroundWindow()))
            Lose();
        ShowCursorAgain();
    }

    void Lose()
    {
        m_acquired = false;
        m_lost = true;
        LetGo();
        ShowCursorAgain();
    }

    // what an exclusive or nowinkey acquire took, the cursor aside
    void LetGo()
    {
        if (m_blockingWinKey)
        {
            RawInputBlockWinKey(m_root, false);
            m_blockingWinKey = false;
        }
        if (m_holding)
        {
            RawInputExclusive(m_keyboard ? RawKind::Keyboard : RawKind::Mouse, false);
            m_holding = false;
        }
    }

    // as the system dinput: the cursor goes to the middle of the window and hides, the buttons held are let go
    // first since the window won't see them come up
    void HideCursor()
    {
        // still hidden by another thread, which shows it again
        if (m_cursorThread)
            return;
        GetCursorPos(&m_cursorWas);
        RECT rect;
        if (GetWindowRect(m_window, &rect))
            SetCursorPos((rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2);
        ShowCursor(FALSE);
        ShowCursor(FALSE);
        m_cursorThread = GetCurrentThreadId();
        INPUT ups[3] = {};
        UINT count = 0;
        const int keys[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON};
        const DWORD flags[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP};
        for (int i = 0; i < 3; i++)
        {
            if (GetAsyncKeyState(keys[i]) < 0)
            {
                ups[count].type = INPUT_MOUSE;
                ups[count].mi.dwFlags = flags[i];
                count++;
            }
        }
        if (count)
            SendInput(count, ups, sizeof(INPUT));
    }

    // the display count is the hiding thread's own, so it waits for that thread to come by
    void ShowCursorAgain()
    {
        if (!m_cursorThread || m_acquired || GetCurrentThreadId() != m_cursorThread)
            return;
        m_cursorThread = 0;
        ShowCursor(TRUE);
        ShowCursor(TRUE);
        if (MonitorFromPoint(m_cursorWas, MONITOR_DEFAULTTONULL))
            SetCursorPos(m_cursorWas.x, m_cursorWas.y);
    }

    void Axis(int index, LONG move, DWORD time, DWORD sequence)
    {
        if (index < 0)
            return;
        Slot& slot = m_slots[index];
        slot.delta += move;
        slot.position += move;
        if (slot.offset != Unmapped)
            Push(slot, m_absolute ? (DWORD)slot.position : (DWORD)move, time, sequence);
    }

    void Button(int index, bool down, DWORD time, DWORD sequence)
    {
        if (index < 0)
            return;
        Slot& slot = m_slots[index];
        slot.down = down;
        if (down)
            slot.pressed = true;
        if (slot.offset != Unmapped)
            Push(slot, down ? 0x80 : 0, time, sequence);
    }

    void Push(const Slot& slot, DWORD data, DWORD time, DWORD sequence)
    {
        if (m_buffer.empty())
            return;
        if (m_count == m_buffer.size())
        {
            m_overflow = true;
            m_stats.lost++;
            return;
        }
        DIDEVICEOBJECTDATA& entry = m_buffer[(m_head + m_count) % m_buffer.size()];
        entry.dwOfs = slot.offset;
        entry.dwData = data;
        entry.dwTimeStamp = time;
        entry.dwSequence = sequence;
        entry.uAppData = slot.appData;
        m_count++;
        m_stats.fullest = m_count > m_stats.fullest ? m_count : m_stats.fullest;
    }

    // how the game keeps up with the input, logged every few seconds while it reads
    void Read()
    {
        m_stats.reads++;
        m_stats.mostPerRead = m_stats.sinceRead > m_stats.mostPerRead ? m_stats.sinceRead : m_stats.mostPerRead;
        m_stats.sinceRead = 0;
        if (!LogEnabled(LogLevel::Info))
            return;
        ULONGLONG now = GetTickCount64();
        if (!m_stats.start)
            m_stats.start = now;
        ULONGLONG elapsed = now - m_stats.start;
        if (elapsed < StatsPeriod)
            return;
        char buffer[96] = "";
        if (!m_buffer.empty())
            sprintf_s(buffer, ", buffer up to %zu of %zu, %lu lost", m_stats.fullest, m_buffer.size(), m_stats.lost);
        Log(LogLevel::Info, "%s(%p): %llu reads/s, %llu events/s, up to %lu in one read%s", m_name, this,
            m_stats.reads * 1000ull / elapsed, m_stats.events * 1000ull / elapsed, m_stats.mostPerRead, buffer);
        m_stats = {};
        m_stats.start = now;
    }

    HRESULT Find(DWORD obj, DWORD how, int* index) const
    {
        switch (how)
        {
        case DIPH_BYOFFSET:
            if (!m_size)
                return DIERR_NOTFOUND;
            for (size_t i = 0; i < m_slots.size(); i++)
            {
                if (m_slots[i].offset == obj)
                {
                    *index = (int)i;
                    return DI_OK;
                }
            }
            return DIERR_NOTFOUND;
        case DIPH_BYID:
            for (size_t i = 0; i < m_objects.size(); i++)
            {
                if ((m_objects[i].id & 0x00FFFFFF) == (obj & 0x00FFFFFF))
                {
                    *index = (int)i;
                    return DI_OK;
                }
            }
            return DIERR_NOTFOUND;
        case DIPH_BYUSAGE:
            return DIERR_UNSUPPORTED;
        }
        return DIERR_INVALIDPARAM;
    }

    void Name(int index, wchar_t* name, int size) const
    {
        const Object& object = m_objects[index];
        if (m_keyboard)
            KeyName(object.key, name, size);
        else if (IsEqualGUID(*object.guid, GUID_XAxis))
            wcscpy_s(name, size, L"X-axis");
        else if (IsEqualGUID(*object.guid, GUID_YAxis))
            wcscpy_s(name, size, L"Y-axis");
        else if (IsEqualGUID(*object.guid, GUID_ZAxis))
            wcscpy_s(name, size, L"Wheel");
        else
            swprintf_s(name, size, L"Button %lu", Instance(object.id) - MouseAxes);
    }

    template <class Info>
    void FillObject(Info* info, DWORD size, int index) const
    {
        ZeroMemory(info, size);
        info->dwSize = size;
        const Object& object = m_objects[index];
        info->guidType = *object.guid;
        info->dwOfs = object.native;
        info->dwType = object.id;
        info->dwFlags = object.flags;
        wchar_t name[MAX_PATH];
        Name(index, name, MAX_PATH);
        CopyName(name, info->tszName, MAX_PATH);
    }

    template <class Char>
    HRESULT EnumObjectsImpl(typename Types<Char>::ObjectCallback callback, LPVOID ref, DWORD flags)
    {
        if (!callback)
            return DIERR_INVALIDPARAM;
        std::vector<typename Types<Char>::ObjectInstance> found;
        {
            Locked lock;
            for (size_t i = 0; i < m_objects.size(); i++)
            {
                DWORD id = m_objects[i].id;
                if ((flags & TypeMask) && !(flags & id & TypeMask))
                    continue;
                // force feedback, output, alias and the like: none of them here
                if (flags & 0xFF000000 & ~Optional)
                    continue;
                found.emplace_back();
                FillObject(&found.back(), sizeof(found.back()), (int)i);
            }
        }
        for (const auto& info : found)
            if (callback(&info, ref) == DIENUM_STOP)
                break;
        return DI_OK;
    }

    template <class Char>
    HRESULT GetObjectInfoImpl(typename Types<Char>::ObjectInstance* info, DWORD obj, DWORD how)
    {
        if (!info)
            return E_POINTER;
        DWORD size = info->dwSize;
        if (size != sizeof(typename Types<Char>::ObjectInstance) &&
            size != sizeof(typename Types<Char>::ObjectInstanceDX3))
            return DIERR_INVALIDPARAM;
        Locked lock;
        int index;
        HRESULT hr = Find(obj, how, &index);
        if (SUCCEEDED(hr))
            FillObject(info, size, index);
        return hr;
    }

    template <class Char>
    HRESULT GetDeviceInfoImpl(typename Types<Char>::DeviceInstance* info)
    {
        if (!info)
            return E_POINTER;
        DWORD size = info->dwSize;
        if (size != sizeof(typename Types<Char>::DeviceInstance) &&
            size != sizeof(typename Types<Char>::DeviceInstanceDX3))
            return DIERR_INVALIDPARAM;
        ZeroMemory(info, size);
        info->dwSize = size;
        info->guidInstance = m_guid;
        info->guidProduct = m_guid;
        info->dwDevType = m_keyboard ? KeyboardType : MouseType;
        const wchar_t* name = m_keyboard ? L"Keyboard" : L"Mouse";
        CopyName(name, info->tszInstanceName, MAX_PATH);
        CopyName(name, info->tszProductName, MAX_PATH);
        return DI_OK;
    }

    HRESULT AcquireImpl()
    {
        {
            Locked lock;
            ShowCursorAgain();
            if (!m_size)
                return DIERR_INVALIDPARAM;
            if (m_acquired)
                return DI_NOEFFECT;
            if ((m_flags & DISCL_FOREGROUND) && !IsForeground(GetForegroundWindow()))
                return DIERR_OTHERAPPHASPRIO;
        }
        // registration can be taken by someone else in the process, then it is taken back here
        if (!RawInputEnable(m_keyboard ? RawKind::Keyboard : RawKind::Mouse))
            return DIERR_OTHERAPPHASPRIO;

        Locked lock;
        if (m_acquired)
            return DI_NOEFFECT;
        if ((m_flags & DISCL_EXCLUSIVE) && RawInputHeld(m_keyboard ? RawKind::Keyboard : RawKind::Mouse))
            return DIERR_OTHERAPPHASPRIO;
        if (!m_attached)
        {
            RawInputAttach(this);
            m_attached = true;
        }
        m_acquired = true;
        m_lost = false;
        USHORT buttons = RawMouseButtons();
        for (size_t i = 0; i < m_slots.size(); i++)
        {
            Slot& slot = m_slots[i];
            slot.delta = 0;
            slot.pressed = false;
            if (m_keyboard)
                slot.down = RawKeyDown(m_objects[i].key);
            else if (!IsAxis((int)i))
                slot.down = (buttons >> (Instance(m_objects[i].id) - MouseAxes)) & 1;
        }
        m_head = 0;
        m_count = 0;
        m_overflow = false;
        if (m_keyboard && (m_flags & DISCL_NOWINKEY) && (m_flags & DISCL_FOREGROUND))
        {
            RawInputBlockWinKey(m_root, true);
            m_blockingWinKey = true;
        }
        if (m_flags & DISCL_EXCLUSIVE)
        {
            RawInputExclusive(m_keyboard ? RawKind::Keyboard : RawKind::Mouse, true);
            m_holding = true;
            if (!m_keyboard)
                HideCursor();
        }
        return DI_OK;
    }

    HRESULT GetDeviceStateImpl(DWORD size, LPVOID data)
    {
        if (!data)
            return E_POINTER;
        Locked lock;
        CheckForeground();
        if (!m_acquired)
            return NotAcquired();
        if (size != m_size)
            return DIERR_INVALIDPARAM;

        ZeroMemory(data, size);
        BYTE* bytes = (BYTE*)data;
        for (size_t i = 0; i < m_slots.size(); i++)
        {
            Slot& slot = m_slots[i];
            if (slot.offset != Unmapped)
            {
                if (IsAxis((int)i))
                {
                    LONG value = m_absolute ? slot.position : slot.delta;
                    memcpy(bytes + slot.offset, &value, sizeof(value));
                }
                else
                    bytes[slot.offset] = slot.down || slot.pressed ? 0x80 : 0;
            }
            slot.delta = 0;
            slot.pressed = false;
        }
        Read();
        return DI_OK;
    }

    HRESULT GetDeviceDataImpl(DWORD size, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags)
    {
        if (!count)
            return E_POINTER;
        if (size != sizeof(DIDEVICEOBJECTDATA))
            return DIERR_INVALIDPARAM;
        DWORD asked = *count;
        *count = 0;

        Locked lock;
        if (m_buffer.empty())
            return DIERR_NOTBUFFERED;
        CheckForeground();
        if (!m_acquired)
            return NotAcquired();

        size_t n = asked < m_count ? asked : m_count;
        if (data)
            for (size_t i = 0; i < n; i++)
                data[i] = m_buffer[(m_head + i) % m_buffer.size()];
        HRESULT hr = m_overflow ? DI_BUFFEROVERFLOW : DI_OK;
        if (!(flags & DIGDD_PEEK))
        {
            m_head = (m_head + n) % m_buffer.size();
            m_count -= n;
            m_overflow = false;
            Read();
        }
        *count = (DWORD)n;
        return hr;
    }

    HRESULT SetDataFormatImpl(LPCDIDATAFORMAT format)
    {
        if (!format)
            return E_POINTER;
        std::vector<DWORD> offsets(m_objects.size(), Unmapped);
        HRESULT hr = ParseFormat(format, offsets);

        Locked lock;
        if (m_acquired)
            return DIERR_ACQUIRED;
        // a format that fails takes the old one with it
        m_size = SUCCEEDED(hr) ? format->dwDataSize : 0;
        m_absolute = SUCCEEDED(hr) ? (format->dwFlags & DIDF_ABSAXIS) != 0 : m_absolute;
        for (size_t i = 0; i < m_slots.size(); i++)
            m_slots[i].offset = offsets[i];
        return hr;
    }

    HRESULT ParseFormat(LPCDIDATAFORMAT format, std::vector<DWORD>& offsets) const
    {
        if (format->dwSize != sizeof(DIDATAFORMAT) || format->dwObjSize != sizeof(DIOBJECTDATAFORMAT) ||
            (format->dwDataSize & 3) || (format->dwNumObjs && !format->rgodf))
            return DIERR_INVALIDPARAM;
        for (DWORD i = 0; i < format->dwNumObjs; i++)
        {
            const DIOBJECTDATAFORMAT& wanted = format->rgodf[i];
            DWORD types = wanted.dwType & TypeMask;
            DWORD instance = Instance(wanted.dwType);
            DWORD aspect = wanted.dwFlags & DIDOI_ASPECTMASK;
            int match = -1;
            for (size_t j = 0; j < m_objects.size() && match < 0; j++)
            {
                const Object& object = m_objects[j];
                if (offsets[j] != Unmapped)
                    continue;
                if (wanted.pguid && !IsEqualGUID(*wanted.pguid, *object.guid))
                    continue;
                if (types && !(types & object.id))
                    continue;
                if (instance != 0xFFFF && instance != Instance(object.id))
                    continue;
                if (aspect && aspect != (object.flags & DIDOI_ASPECTMASK))
                    continue;
                match = (int)j;
            }
            if (match < 0)
            {
                if (wanted.dwType & Optional)
                    continue;
                offsets.assign(offsets.size(), Unmapped);
                return DIERR_INVALIDPARAM;
            }
            DWORD bytes = IsAxis(match) ? 4 : 1;
            if (format->dwDataSize < bytes || wanted.dwOfs > format->dwDataSize - bytes || (bytes == 4 && (wanted.dwOfs & 3)))
            {
                offsets.assign(offsets.size(), Unmapped);
                return DIERR_INVALIDPARAM;
            }
            offsets[match] = wanted.dwOfs;
        }
        return DI_OK;
    }

    HRESULT SetEventNotificationImpl(HANDLE event)
    {
        HANDLE duplicate = nullptr;
        if (event && !DuplicateHandle(GetCurrentProcess(), event, GetCurrentProcess(), &duplicate, 0, FALSE,
                                      DUPLICATE_SAME_ACCESS))
            return E_HANDLE;
        HANDLE old;
        {
            Locked lock;
            if (m_acquired)
            {
                if (duplicate)
                    CloseHandle(duplicate);
                return DIERR_ACQUIRED;
            }
            old = m_event;
            m_event = duplicate;
        }
        if (old)
            CloseHandle(old);
        return DI_OK;
    }

    HRESULT SetCooperativeLevelImpl(HWND window, DWORD flags)
    {
        const DWORD known = DISCL_EXCLUSIVE | DISCL_NONEXCLUSIVE | DISCL_FOREGROUND | DISCL_BACKGROUND | DISCL_NOWINKEY;
        bool exclusive = (flags & DISCL_EXCLUSIVE) != 0;
        bool foreground = (flags & DISCL_FOREGROUND) != 0;
        if ((flags & ~known) || exclusive == !!(flags & DISCL_NONEXCLUSIVE) ||
            foreground == !!(flags & DISCL_BACKGROUND))
            return DIERR_INVALIDPARAM;
        if ((foreground || exclusive) && (!window || !IsWindow(window)))
            return E_HANDLE;
        if (exclusive && (GetWindowLongW(window, GWL_STYLE) & WS_CHILD))
            return E_HANDLE;
        if (exclusive && !foreground)
            return DIERR_UNSUPPORTED;
        if (m_keyboard && (flags & DISCL_NOWINKEY) && !foreground)
            return DIERR_UNSUPPORTED;

        Locked lock;
        if (m_acquired)
            return DIERR_ACQUIRED;
        m_window = window;
        m_root = window ? GetAncestor(window, GA_ROOT) : nullptr;
        m_flags = flags;
        return DI_OK;
    }

    static DWORD PropId(REFGUID prop)
    {
        ULONG_PTR id = (ULONG_PTR)&prop;
        return id < 0x10000 ? (DWORD)id : 0;
    }

    static DWORD PropSize(DWORD id)
    {
        switch (id)
        {
        case 4:
        case 18:
        case 19:
            return sizeof(DIPROPRANGE);
        case 12:
            return sizeof(DIPROPGUIDANDPATH);
        case 13:
        case 14:
        case 16:
        case 20:
        case 25:
        case 26:
            return sizeof(DIPROPSTRING);
        case 21:
            return sizeof(DIPROPCPOINTS);
        case 22:
            return sizeof(DIPROPPOINTER);
        }
        return id && id <= 26 && id != 11 && id != 17 ? sizeof(DIPROPDWORD) : 0;
    }

    HRESULT PropTarget(DWORD id, LPCDIPROPHEADER header, int* index) const
    {
        if (!header)
            return E_POINTER;
        if (header->dwHeaderSize != sizeof(DIPROPHEADER))
            return DIERR_INVALIDPARAM;
        *index = -1;
        if (header->dwHow == DIPH_DEVICE)
        {
            if (header->dwObj)
                return DIERR_INVALIDPARAM;
        }
        else
        {
            HRESULT hr = Find(header->dwObj, header->dwHow, index);
            if (FAILED(hr))
                return hr;
        }
        // the calibration takes no size the system dinput accepts
        if (id == 11)
            return DIERR_INVALIDPARAM;
        DWORD size = PropSize(id);
        if (size && header->dwSize != size)
            return DIERR_INVALIDPARAM;
        return size ? DI_OK : DIERR_UNSUPPORTED;
    }

    HRESULT GetPropertyImpl(REFGUID prop, LPDIPROPHEADER header)
    {
        DWORD id = PropId(prop);
        Locked lock;
        int index;
        HRESULT hr = PropTarget(id, header, &index);
        // the system dinput knows the abnt c1 key without listing it
        if (hr == DIERR_NOTFOUND && m_keyboard && (id == 20 || id == 23) && header->dwHow == DIPH_BYID &&
            (header->dwObj & 0x00FFFFFF) == (DWORD)(DIDFT_PSHBUTTON | DIDFT_MAKEINSTANCE(DIK_ABNT_C1)) &&
            header->dwSize == PropSize(id))
        {
            if (id == 20)
                return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            ((DIPROPDWORD*)header)->dwData = DIK_ABNT_C1;
            return DI_OK;
        }
        if (FAILED(hr))
            return hr;
        auto* dword = (DIPROPDWORD*)header;
        if (index < 0)
        {
            switch (id)
            {
            case 1:
                dword->dwData = m_bufferSize;
                return DI_OK;
            case 2:
                dword->dwData = m_absolute ? DIPROPAXISMODE_ABS : DIPROPAXISMODE_REL;
                return DI_OK;
            case 7:
                dword->dwData = m_ffGain;
                return DI_OK;
            case 25:
                wcscpy_s(((DIPROPSTRING*)header)->wsz, m_user);
                return m_user[0] ? DI_OK : DI_NOEFFECT;
            case 20:
            case 23:
                return DIERR_INVALIDPARAM;
            }
            return DIERR_UNSUPPORTED;
        }

        if (id == 22)
        {
            if (!m_size)
                return DIERR_NOTINITIALIZED;
            ((DIPROPPOINTER*)header)->uData = m_slots[index].appData;
            return DI_OK;
        }
        if (IsAxis(index))
        {
            if (id == 3)
            {
                dword->dwData = Instance(m_objects[index].id) == 2 ? WHEEL_DELTA : 1;
                return DI_OK;
            }
            if (id == 4)
            {
                ((DIPROPRANGE*)header)->lMin = LONG_MIN;
                ((DIPROPRANGE*)header)->lMax = LONG_MAX;
                return DI_OK;
            }
        }
        if (m_keyboard && id == 20)
        {
            KeyName(m_objects[index].key, ((DIPROPSTRING*)header)->wsz, MAX_PATH);
            return DI_OK;
        }
        if (m_keyboard && id == 23)
        {
            dword->dwData = ScanCode(m_objects[index].key);
            return DI_OK;
        }
        return DIERR_UNSUPPORTED;
    }

    HRESULT SetPropertyImpl(REFGUID prop, LPCDIPROPHEADER header)
    {
        DWORD id = PropId(prop);
        Locked lock;
        int index;
        HRESULT hr = PropTarget(id, header, &index);
        if (FAILED(hr))
            return hr;
        DWORD value = ((const DIPROPDWORD*)header)->dwData;
        if (index < 0)
        {
            switch (id)
            {
            case 1:
                if (m_acquired)
                    return DIERR_ACQUIRED;
                m_bufferSize = value;
                m_buffer.assign(value < MaxBuffer ? value : MaxBuffer, DIDEVICEOBJECTDATA{});
                m_head = 0;
                m_count = 0;
                m_overflow = false;
                return DI_OK;
            case 2:
                if (m_acquired)
                    return DIERR_ACQUIRED;
                if (value != DIPROPAXISMODE_ABS && value != DIPROPAXISMODE_REL)
                    return DIERR_INVALIDPARAM;
                if (m_keyboard)
                    return DI_PROPNOEFFECT;
                m_absolute = value == DIPROPAXISMODE_ABS;
                return DI_OK;
            case 5:
            case 6:
                return DI_OK;
            case 7:
                if (value > DI_FFNOMINALMAX)
                    return DIERR_INVALIDPARAM;
                m_ffGain = value;
                return DI_OK;
            case 3:
                return DIERR_READONLY;
            }
            return DIERR_UNSUPPORTED;
        }
        if (id == 22)
        {
            if (m_acquired)
                return DIERR_ACQUIRED;
            if (!m_size)
                return DIERR_NOTINITIALIZED;
            m_slots[index].appData = ((const DIPROPPOINTER*)header)->uData;
            return DI_OK;
        }
        if (id == 3 || id == 4)
            return DIERR_READONLY;
        return DIERR_UNSUPPORTED;
    }

    // the object a device semantic of action mapping names, -1 for none or a semantic of another kind
    int SemanticObject(DWORD semantic) const
    {
        if (m_keyboard)
            return (semantic & 0xFF000000) == KeyboardSemantic ? m_index[semantic & 0xFF] : -1;
        if ((semantic & 0xFF000000) != MouseSemantic)
            return -1;
        DWORD offset = semantic & 0xFF;
        if (offset == DIMOFS_X || offset == DIMOFS_Y || offset == DIMOFS_Z)
            return m_index[offset / 4];
        if (offset >= DIMOFS_BUTTON0 && offset <= DIMOFS_BUTTON7)
            return m_index[MouseAxes + offset - DIMOFS_BUTTON0];
        return -1;
    }

    int ObjectById(DWORD id) const
    {
        for (size_t i = 0; i < m_objects.size(); i++)
            if (m_objects[i].id == (id & ~Optional))
                return (int)i;
        return -1;
    }

    template <class Char>
    HRESULT BuildActionMapImpl(typename Types<Char>::ActionFormat* format, DWORD flags)
    {
        if (!format)
            return E_POINTER;
        if (format->dwSize != sizeof(*format) || format->dwActionSize != sizeof(typename Types<Char>::Action) ||
            !format->dwNumActions || !format->rgoAction)
            return DIERR_INVALIDPARAM;
        bool mapped = false;
        for (DWORD i = 0; i < format->dwNumActions; i++)
        {
            auto& action = format->rgoAction[i];
            bool ours = IsEqualGUID(action.guidInstance, m_guid);
            if (ours && (flags & (DIDBAM_INITIALIZE | DIDBAM_HWDEFAULTS)))
            {
                action.dwHow = DIAH_UNMAPPED;
                action.dwObjID = 0;
                action.guidInstance = GUID_NULL;
                ours = false;
            }
            if (ours && action.dwHow != DIAH_UNMAPPED)
            {
                // with preserve only what this call maps counts
                if (ObjectById(action.dwObjID) < 0)
                    action.dwHow = DIAH_ERROR;
                else if (!(flags & DIDBAM_PRESERVE))
                    mapped = true;
                continue;
            }
            if (action.dwHow != DIAH_UNMAPPED)
                continue;
            int index = SemanticObject(action.dwSemantic);
            if (index < 0)
                continue;
            action.guidInstance = m_guid;
            action.dwObjID = m_objects[index].id;
            action.dwHow = DIAH_DEFAULT;
            mapped = true;
        }
        format->dwCRC = FormatCrc(format, m_guid);
        return mapped ? DI_OK : DI_NOEFFECT;
    }

    template <class Char>
    HRESULT SetActionMapImpl(typename Types<Char>::ActionFormat* format, const wchar_t* user, DWORD flags)
    {
        if (!format)
            return E_POINTER;
        if (format->dwSize != sizeof(*format) || format->dwActionSize != sizeof(typename Types<Char>::Action) ||
            !format->dwNumActions || !format->rgoAction || (flags & ~3u) || flags == 3)
            return DIERR_INVALIDPARAM;
        // only forgets the user, the map isn't applied
        if (flags & DIDSAM_NOUSER)
        {
            Locked lock;
            m_user[0] = 0;
            return DI_OK;
        }
        wchar_t name[UNLEN + 1] = {};
        DWORD length = UNLEN + 1;
        if (user)
            wcsncpy_s(name, user, _TRUNCATE);
        else if (!GetUserNameW(name, &length))
            name[0] = 0;
        DWORD crc = FormatCrc(format, m_guid);
        bool save = (flags & DIDSAM_FORCESAVE) || crc != format->dwCRC || _wcsicmp(name, m_user) != 0;

        std::vector<DIOBJECTDATAFORMAT> objects;
        std::vector<UINT_PTR> appData;
        for (DWORD i = 0; i < format->dwNumActions; i++)
        {
            const auto& action = format->rgoAction[i];
            if (!IsEqualGUID(action.guidInstance, m_guid) || action.dwHow == DIAH_UNMAPPED ||
                (action.dwHow & DIAH_ERROR) || ObjectById(action.dwObjID) < 0)
                continue;
            objects.push_back({nullptr, i * 4, action.dwObjID & ~Optional, 0});
            appData.push_back(action.uAppData);
        }
        DWORD axes = m_keyboard ? DIDF_ABSAXIS : DIDF_RELAXIS;
        DIDATAFORMAT data{sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), axes, format->dwDataSize,
                          (DWORD)objects.size(), objects.data()};
        HRESULT hr = SetDataFormatImpl(&data);
        if (FAILED(hr))
            return hr;

        Locked lock;
        for (size_t i = 0; i < objects.size(); i++)
            for (Slot& slot : m_slots)
                if (slot.offset == objects[i].dwOfs)
                    slot.appData = appData[i];
        m_bufferSize = format->dwBufferSize;
        m_buffer.assign(m_bufferSize < MaxBuffer ? m_bufferSize : MaxBuffer, DIDEVICEOBJECTDATA{});
        m_head = 0;
        m_count = 0;
        m_overflow = false;
        m_ffGain = DI_FFNOMINALMAX;
        wcscpy_s(m_user, name);
        // a changed map would be saved for the user; we keep nothing, as the system dinput when it can't write
        if (save)
            return DI_SETTINGSNOTSAVED;
        return objects.empty() ? DI_NOEFFECT : DI_OK;
    }

    IDirectInputDevice8W* RealW()
    {
        if (m_realW)
            return m_realW;
        const RealDInput8* real = Real();
        IDirectInput8W* input = nullptr;
        IDirectInputDevice8W* device = nullptr;
        if (real && SUCCEEDED(real->DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION,
                                                       IID_IDirectInput8W, (void**)&input, nullptr)))
        {
            input->CreateDevice(m_guid, &device, nullptr);
            input->Release();
        }
        if (device && InterlockedCompareExchangePointer((void* volatile*)&m_realW, device, nullptr))
            device->Release();
        return m_realW;
    }

    IDirectInputDevice8A* RealA()
    {
        if (m_realA)
            return m_realA;
        IDirectInputDevice8W* w = RealW();
        IDirectInputDevice8A* a = nullptr;
        if (w && SUCCEEDED(w->QueryInterface(IID_IDirectInputDevice8A, (void**)&a)) &&
            InterlockedCompareExchangePointer((void* volatile*)&m_realA, a, nullptr))
            a->Release();
        return m_realA;
    }

    std::atomic<LONG> m_refs{1};
    const bool m_keyboard;
    const GUID m_guid;
    const char* const m_name;
    std::vector<Object> m_objects;
    // keyboard: by DIK code; mouse: the axes, then the buttons from MouseAxes
    int m_index[256];

    std::vector<Slot> m_slots;
    DWORD m_size = 0;
    // what the system dinput reports before a data format is set
    bool m_absolute = true;

    HWND m_window = nullptr;
    HWND m_root = nullptr;
    DWORD m_flags = DISCL_NONEXCLUSIVE | DISCL_BACKGROUND;
    HANDLE m_event = nullptr;

    bool m_attached = false;
    bool m_acquired = false;
    bool m_lost = false;
    bool m_blockingWinKey = false;
    bool m_holding = false;
    DWORD m_cursorThread = 0;
    POINT m_cursorWas{};

    DWORD m_bufferSize = 0;
    DWORD m_ffGain = DI_FFNOMINALMAX;
    wchar_t m_user[UNLEN + 1] = {};
    std::vector<DIDEVICEOBJECTDATA> m_buffer;
    size_t m_head = 0;
    size_t m_count = 0;
    bool m_overflow = false;
    struct
    {
        ULONGLONG start;
        DWORD reads, events, sinceRead, mostPerRead, lost;
        size_t fullest;
    } m_stats{};

    IDirectInputDevice8W* volatile m_realW = nullptr;
    IDirectInputDevice8A* volatile m_realA = nullptr;

    static constexpr HRESULT None = 0x7FFFFFFF;
    std::atomic<HRESULT> m_lastAcquire{None}, m_lastUnacquire{None}, m_lastState{None}, m_lastData{None},
        m_lastPoll{None};
};

}  // namespace

bool IsSysDevice(REFGUID guid)
{
    return IsEqualGUID(guid, GUID_SysMouse) || IsEqualGUID(guid, GUID_SysKeyboard);
}

HRESULT CreateSysDevice(REFGUID guid, REFIID riid, void** out)
{
    bool keyboard = IsEqualGUID(guid, GUID_SysKeyboard);
    if (!IsSysDevice(guid) || !RawInputEnable(keyboard ? RawKind::Keyboard : RawKind::Mouse))
        return E_FAIL;
    auto* device = new (std::nothrow) SysDevice(keyboard);
    if (!device)
        return E_OUTOFMEMORY;
    HRESULT hr = device->QueryInterface(riid, out);
    device->Release();
    return hr;
}
