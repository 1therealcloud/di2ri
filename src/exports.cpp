/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// exports.cpp
#include "common.h"

extern "C" HRESULT WINAPI Proxy_DirectInput8Create(HINSTANCE instance, DWORD version, REFIID riid, LPVOID* out,
                                                   LPUNKNOWN outer)
{
    const RealDInput8* real = Real();
    if (!real)
    {
        if (out)
            *out = nullptr;
        return LogCall(LogLevel::Info, DIERR_GENERIC, "DirectInput8Create(0x%lX, %s): no system dinput8", version,
                       GuidName(riid));
    }

    HRESULT hr;
    if (!out || outer)
    {
        hr = real->DirectInput8Create(instance, version, riid, out, outer);
    }
    else
    {
        IUnknown* object = nullptr;
        hr = real->DirectInput8Create(instance, version, riid, (LPVOID*)&object, nullptr);
        if (SUCCEEDED(hr) && object)
            hr = WrapDirectInput8(object, riid, out);
        else
            *out = object;
    }
    return LogCall(LogLevel::Info, hr, "DirectInput8Create(%p, 0x%lX, %s, outer %p) = %p", instance, version,
                   GuidName(riid), outer, out ? *out : nullptr);
}

extern "C" HRESULT WINAPI Proxy_DllCanUnloadNow()
{
    if (Wrapper::LiveCount() > 0)
        return S_FALSE;
    const RealDInput8* real = Real();
    return real && real->DllCanUnloadNow ? real->DllCanUnloadNow() : S_OK;
}

extern "C" HRESULT WINAPI Proxy_DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out)
{
    const RealDInput8* real = Real();
    if (!out)
        return E_POINTER;
    *out = nullptr;
    if (!real || !real->DllGetClassObject)
        return CLASS_E_CLASSNOTAVAILABLE;

    IUnknown* factory = nullptr;
    HRESULT hr = real->DllGetClassObject(clsid, riid, (LPVOID*)&factory);
    if (SUCCEEDED(hr) && factory)
        hr = WrapClassFactory(factory, clsid, riid, out);
    return LogCall(LogLevel::Info, hr, "DllGetClassObject(%s, %s) = %p", GuidName(clsid), GuidName(riid), *out);
}

extern "C" HRESULT WINAPI Proxy_DllRegisterServer()
{
    const RealDInput8* real = Real();
    return real && real->DllRegisterServer ? real->DllRegisterServer() : E_NOTIMPL;
}

extern "C" HRESULT WINAPI Proxy_DllUnregisterServer()
{
    const RealDInput8* real = Real();
    return real && real->DllUnregisterServer ? real->DllUnregisterServer() : E_NOTIMPL;
}

extern "C" LPCDIDATAFORMAT WINAPI Proxy_GetdfDIJoystick()
{
    const RealDInput8* real = Real();
    return real && real->GetdfDIJoystick ? real->GetdfDIJoystick() : nullptr;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_self = module;
        DisableThreadLibraryCalls(module);
        LogInit(module);
    }
    return TRUE;
}
