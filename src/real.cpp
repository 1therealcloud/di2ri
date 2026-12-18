/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// real.cpp
#include "common.h"

HMODULE g_self;

static INIT_ONCE s_once = INIT_ONCE_STATIC_INIT;
static RealDInput8 s_real;
static bool s_loaded;

static BOOL CALLBACK Load(PINIT_ONCE, PVOID, PVOID*)
{
    // for a 32-bit process on WOW64 this is SysWOW64
    wchar_t path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, MAX_PATH);
    if (length == 0 || length + wcslen(L"\\dinput8.dll") >= MAX_PATH)
    {
        Log(LogLevel::Info, "real dinput8: no system directory (%lu)", GetLastError());
        return TRUE;
    }
    wcscat_s(path, L"\\dinput8.dll");

    HMODULE module = LoadLibraryW(path);
    if (!module)
    {
        Log(LogLevel::Info, "real dinput8: %ls not loaded (%lu)", path, GetLastError());
        return TRUE;
    }
    if (module == g_self)
    {
        Log(LogLevel::Info, "real dinput8: %ls is this wrapper", path);
        FreeLibrary(module);
        return TRUE;
    }

    s_real.module = module;
    s_real.DirectInput8Create =
        (decltype(s_real.DirectInput8Create))GetProcAddress(module, "DirectInput8Create");
    s_real.DllCanUnloadNow = (decltype(s_real.DllCanUnloadNow))GetProcAddress(module, "DllCanUnloadNow");
    s_real.DllGetClassObject = (decltype(s_real.DllGetClassObject))GetProcAddress(module, "DllGetClassObject");
    s_real.DllRegisterServer = (decltype(s_real.DllRegisterServer))GetProcAddress(module, "DllRegisterServer");
    s_real.DllUnregisterServer = (decltype(s_real.DllUnregisterServer))GetProcAddress(module, "DllUnregisterServer");
    s_real.GetdfDIJoystick = (decltype(s_real.GetdfDIJoystick))GetProcAddress(module, "GetdfDIJoystick");

    if (!s_real.DirectInput8Create)
    {
        Log(LogLevel::Info, "real dinput8: %ls has no DirectInput8Create", path);
        FreeLibrary(module);
        s_real = {};
        return TRUE;
    }

    s_loaded = true;
    Log(LogLevel::Info, "real dinput8: %ls at %p", path, module);
    return TRUE;
}

const RealDInput8* Real()
{
    InitOnceExecuteOnce(&s_once, Load, nullptr, nullptr);
    return s_loaded ? &s_real : nullptr;
}
