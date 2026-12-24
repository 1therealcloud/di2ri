/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// log.cpp
#include "common.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static LogLevel s_level = LogLevel::Off;
static CRITICAL_SECTION s_lock;
static HANDLE s_file = INVALID_HANDLE_VALUE;
static bool s_opened = false;
static wchar_t s_path[MAX_PATH];
static LARGE_INTEGER s_start, s_frequency;

void LogInit(HMODULE self)
{
    InitializeCriticalSection(&s_lock);
    QueryPerformanceFrequency(&s_frequency);
    QueryPerformanceCounter(&s_start);

    char value[16];
    DWORD length = GetEnvironmentVariableA("DINPUT8_LOG", value, sizeof(value));
    if (length > 0 && length < sizeof(value))
    {
        int level = atoi(value);
        s_level = level <= 0 ? LogLevel::Off : level == 1 ? LogLevel::Info : LogLevel::Trace;
    }

    DWORD size = GetModuleFileNameW(self, s_path, MAX_PATH);
    if (size == 0 || size >= MAX_PATH)
    {
        s_level = LogLevel::Off;
        return;
    }
    wchar_t* slash = wcsrchr(s_path, L'\\');
    wchar_t* name = slash ? slash + 1 : s_path;
    if ((size_t)(name - s_path) + wcslen(L"dinput8.log") + 1 > MAX_PATH)
    {
        s_level = LogLevel::Off;
        return;
    }
    wcscpy_s(name, MAX_PATH - (name - s_path), L"dinput8.log");
}

bool LogEnabled(LogLevel level)
{
    return s_level != LogLevel::Off && level <= s_level;
}

static void Write(const char* format, va_list args)
{
    char line[1024];
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double ms = (double)(now.QuadPart - s_start.QuadPart) * 1000.0 / (double)s_frequency.QuadPart;
    int head = _snprintf_s(line, sizeof(line), _TRUNCATE, "%10.3f [%5lu] ", ms, GetCurrentThreadId());
    if (head < 0)
        head = 0;
    int body = _vsnprintf_s(line + head, sizeof(line) - head, _TRUNCATE, format, args);
    size_t length = body < 0 ? sizeof(line) - 1 : (size_t)(head + body);
    if (length > sizeof(line) - 3)
        length = sizeof(line) - 3;
    line[length++] = '\r';
    line[length++] = '\n';

    EnterCriticalSection(&s_lock);
    if (!s_opened)
    {
        s_opened = true;
        s_file = CreateFileW(s_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                             nullptr);
    }
    if (s_file != INVALID_HANDLE_VALUE)
    {
        DWORD written;
        WriteFile(s_file, line, (DWORD)length, &written, nullptr);
    }
    LeaveCriticalSection(&s_lock);
}

void Log(LogLevel level, const char* format, ...)
{
    if (!LogEnabled(level))
        return;
    va_list args;
    va_start(args, format);
    Write(format, args);
    va_end(args);
}

HRESULT LogCall(LogLevel level, HRESULT hr, const char* format, ...)
{
    if (!LogEnabled(level))
        return hr;
    char call[768];
    va_list args;
    va_start(args, format);
    _vsnprintf_s(call, sizeof(call), _TRUNCATE, format, args);
    va_end(args);
    Log(level, "%s -> %s", call, HrName(hr));
    return hr;
}

static char* NextBuffer()
{
    static thread_local char buffers[8][64];
    static thread_local unsigned next;
    return buffers[next++ % 8];
}

struct NamedGuid
{
    const GUID* guid;
    const char* name;
};

const char* GuidName(REFGUID guid)
{
    static const NamedGuid known[] = {
        {&IID_IUnknown, "IID_IUnknown"},
        {&IID_IClassFactory, "IID_IClassFactory"},
        {&IID_IDirectInput8A, "IID_IDirectInput8A"},
        {&IID_IDirectInput8W, "IID_IDirectInput8W"},
        {&IID_IDirectInputDevice8A, "IID_IDirectInputDevice8A"},
        {&IID_IDirectInputDevice8W, "IID_IDirectInputDevice8W"},
        {&IID_IDirectInputEffect, "IID_IDirectInputEffect"},
        {&CLSID_DirectInput8, "CLSID_DirectInput8"},
        {&CLSID_DirectInputDevice8, "CLSID_DirectInputDevice8"},
        {&GUID_SysMouse, "GUID_SysMouse"},
        {&GUID_SysKeyboard, "GUID_SysKeyboard"},
        {&GUID_Joystick, "GUID_Joystick"},
        {&GUID_SysMouseEm, "GUID_SysMouseEm"},
        {&GUID_SysMouseEm2, "GUID_SysMouseEm2"},
        {&GUID_SysKeyboardEm, "GUID_SysKeyboardEm"},
        {&GUID_SysKeyboardEm2, "GUID_SysKeyboardEm2"},
        {&GUID_XAxis, "GUID_XAxis"},
        {&GUID_YAxis, "GUID_YAxis"},
        {&GUID_ZAxis, "GUID_ZAxis"},
        {&GUID_Button, "GUID_Button"},
        {&GUID_Key, "GUID_Key"},
        {&GUID_POV, "GUID_POV"},
        {&GUID_ConstantForce, "GUID_ConstantForce"},
        {&GUID_RampForce, "GUID_RampForce"},
        {&GUID_Square, "GUID_Square"},
        {&GUID_Sine, "GUID_Sine"},
        {&GUID_Triangle, "GUID_Triangle"},
        {&GUID_SawtoothUp, "GUID_SawtoothUp"},
        {&GUID_SawtoothDown, "GUID_SawtoothDown"},
        {&GUID_Spring, "GUID_Spring"},
        {&GUID_Damper, "GUID_Damper"},
        {&GUID_Inertia, "GUID_Inertia"},
        {&GUID_Friction, "GUID_Friction"},
        {&GUID_CustomForce, "GUID_CustomForce"},
    };
    if (!&guid)
        return "null";
    for (const NamedGuid& entry : known)
        if (IsEqualGUID(*entry.guid, guid))
            return entry.name;
    char* buffer = NextBuffer();
    _snprintf_s(buffer, 64, _TRUNCATE, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", guid.Data1, guid.Data2,
                guid.Data3, guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5],
                guid.Data4[6], guid.Data4[7]);
    return buffer;
}

const char* PropName(REFGUID prop)
{
    // DIPROP_* aren't GUIDs but their numbers cast to a GUID's address
    ULONG_PTR value = (ULONG_PTR)&prop;
    if (value >= 0x10000)
        return GuidName(prop);
    static const char* const names[] = {
        nullptr,
        "DIPROP_BUFFERSIZE",
        "DIPROP_AXISMODE",
        "DIPROP_GRANULARITY",
        "DIPROP_RANGE",
        "DIPROP_DEADZONE",
        "DIPROP_SATURATION",
        "DIPROP_FFGAIN",
        "DIPROP_FFLOAD",
        "DIPROP_AUTOCENTER",
        "DIPROP_CALIBRATIONMODE",
        "DIPROP_CALIBRATION",
        "DIPROP_GUIDANDPATH",
        "DIPROP_INSTANCENAME",
        "DIPROP_PRODUCTNAME",
        "DIPROP_JOYSTICKID",
        "DIPROP_GETPORTDISPLAYNAME",
        nullptr,
        "DIPROP_PHYSICALRANGE",
        "DIPROP_LOGICALRANGE",
        "DIPROP_KEYNAME",
        "DIPROP_CPOINTS",
        "DIPROP_APPDATA",
        "DIPROP_SCANCODE",
        "DIPROP_VIDPID",
        "DIPROP_USERNAME",
        "DIPROP_TYPENAME",
    };
    if (value < sizeof(names) / sizeof(names[0]) && names[value])
        return names[value];
    char* buffer = NextBuffer();
    _snprintf_s(buffer, 64, _TRUNCATE, "DIPROP(%u)", (unsigned)value);
    return buffer;
}

const char* HrName(HRESULT hr)
{
    switch (hr)
    {
    case DI_OK: return "DI_OK";
    case S_FALSE: return "S_FALSE";
    case DI_POLLEDDEVICE: return "DI_POLLEDDEVICE";
    case DI_DOWNLOADSKIPPED: return "DI_DOWNLOADSKIPPED";
    case DI_EFFECTRESTARTED: return "DI_EFFECTRESTARTED";
    case DI_TRUNCATED: return "DI_TRUNCATED";
    case DI_SETTINGSNOTSAVED: return "DI_SETTINGSNOTSAVED";
    case DI_TRUNCATEDANDRESTARTED: return "DI_TRUNCATEDANDRESTARTED";
    case DI_WRITEPROTECT: return "DI_WRITEPROTECT";
    case DIERR_OLDDIRECTINPUTVERSION: return "DIERR_OLDDIRECTINPUTVERSION";
    case DIERR_BETADIRECTINPUTVERSION: return "DIERR_BETADIRECTINPUTVERSION";
    case DIERR_BADDRIVERVER: return "DIERR_BADDRIVERVER";
    case DIERR_DEVICENOTREG: return "DIERR_DEVICENOTREG";
    case DIERR_NOTFOUND: return "DIERR_NOTFOUND";
    case DIERR_INVALIDPARAM: return "DIERR_INVALIDPARAM";
    case DIERR_NOINTERFACE: return "DIERR_NOINTERFACE";
    case DIERR_GENERIC: return "DIERR_GENERIC";
    case DIERR_OUTOFMEMORY: return "DIERR_OUTOFMEMORY";
    case DIERR_UNSUPPORTED: return "DIERR_UNSUPPORTED";
    case DIERR_NOTINITIALIZED: return "DIERR_NOTINITIALIZED";
    case DIERR_ALREADYINITIALIZED: return "DIERR_ALREADYINITIALIZED";
    case DIERR_NOAGGREGATION: return "DIERR_NOAGGREGATION";
    case DIERR_OTHERAPPHASPRIO: return "DIERR_OTHERAPPHASPRIO";
    case DIERR_INPUTLOST: return "DIERR_INPUTLOST";
    case DIERR_ACQUIRED: return "DIERR_ACQUIRED";
    case DIERR_NOTACQUIRED: return "DIERR_NOTACQUIRED";
    case DIERR_INSUFFICIENTPRIVS: return "DIERR_INSUFFICIENTPRIVS";
    case DIERR_DEVICEFULL: return "DIERR_DEVICEFULL";
    case DIERR_MOREDATA: return "DIERR_MOREDATA";
    case DIERR_NOTDOWNLOADED: return "DIERR_NOTDOWNLOADED";
    case DIERR_HASEFFECTS: return "DIERR_HASEFFECTS";
    case DIERR_NOTEXCLUSIVEACQUIRED: return "DIERR_NOTEXCLUSIVEACQUIRED";
    case DIERR_INCOMPLETEEFFECT: return "DIERR_INCOMPLETEEFFECT";
    case DIERR_NOTBUFFERED: return "DIERR_NOTBUFFERED";
    case DIERR_EFFECTPLAYING: return "DIERR_EFFECTPLAYING";
    case DIERR_UNPLUGGED: return "DIERR_UNPLUGGED";
    case DIERR_REPORTFULL: return "DIERR_REPORTFULL";
    case DIERR_MAPFILEFAIL: return "DIERR_MAPFILEFAIL";
    case E_POINTER: return "E_POINTER";
    }
    char* buffer = NextBuffer();
    _snprintf_s(buffer, 64, _TRUNCATE, "0x%08lX", (unsigned long)hr);
    return buffer;
}
