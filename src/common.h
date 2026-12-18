/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// common.h
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <unknwn.h>
#include <dinput.h>

#include <atomic>
#include <new>

enum class LogLevel
{
    Off = 0,
    Info = 1,
    Trace = 2,
};

void LogInit(HMODULE self);
bool LogEnabled(LogLevel level);
void Log(LogLevel level, const char* format, ...);
HRESULT LogCall(LogLevel level, HRESULT hr, const char* format, ...);

const char* GuidName(REFGUID guid);
const char* PropName(REFGUID prop);
const char* HrName(HRESULT hr);

struct RealDInput8
{
    HMODULE module;
    HRESULT(WINAPI* DirectInput8Create)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    HRESULT(WINAPI* DllCanUnloadNow)();
    HRESULT(WINAPI* DllGetClassObject)(REFCLSID, REFIID, LPVOID*);
    HRESULT(WINAPI* DllRegisterServer)();
    HRESULT(WINAPI* DllUnregisterServer)();
    LPCDIDATAFORMAT(WINAPI* GetdfDIJoystick)();
};

extern HMODULE g_self;
const RealDInput8* Real();

IUnknown* IdentityOf(IUnknown* any);

// every object handed out, for DllCanUnloadNow
void TrackObject(LONG delta);

// one wrapper per real object, keyed by its IUnknown, so COM identity holds
class Wrapper
{
public:
    static LONG LiveCount();

    // takes a reference on the wrapper, nullptr if it couldn't be made
    template <class T, class... Args>
    static T* For(IUnknown* real, Args... args)
    {
        IUnknown* identity = IdentityOf(real);
        if (!identity)
            return nullptr;
        Lock();
        T* result = static_cast<T*>(Find(identity));
        if (result)
            result->m_refs.fetch_add(1);
        else if ((result = new (std::nothrow) T(identity, args...)) != nullptr)
            Insert(identity, result);
        Unlock();
        identity->Release();
        return result;
    }

protected:
    explicit Wrapper(IUnknown* identity);
    virtual ~Wrapper();

    // the address the log shows for the object, the same from every base
    const void* Id() const
    {
        return this;
    }

    virtual const char* Name() const = 0;
    virtual void* Interface(REFIID riid) = 0;

    HRESULT QueryInterfaceImpl(REFIID riid, void** out);
    ULONG AddRefImpl();
    ULONG ReleaseImpl();

    template <class I>
    I* Lazy(I* volatile& slot, REFIID riid)
    {
        I* current = slot;
        if (current)
            return current;
        I* fresh = nullptr;
        if (FAILED(m_identity->QueryInterface(riid, (void**)&fresh)) || !fresh)
            return nullptr;
        I* previous = (I*)InterlockedCompareExchangePointer((void* volatile*)&slot, fresh, nullptr);
        if (previous)
        {
            fresh->Release();
            return previous;
        }
        return fresh;
    }

    IUnknown* const m_identity;

private:
    static void Lock();
    static void Unlock();
    static Wrapper* Find(IUnknown* identity);
    static void Insert(IUnknown* identity, Wrapper* wrapper);
    static void Erase(IUnknown* identity, Wrapper* wrapper);

    std::atomic<LONG> m_refs{1};
};

// takes over the reference on real; without a wrapper the real object goes out as it is
template <class T>
HRESULT HandOut(T* wrapper, IUnknown* real, REFIID riid, void** out)
{
    if (!wrapper)
    {
        *out = real;
        return S_OK;
    }
    real->Release();
    HRESULT hr = wrapper->QueryInterface(riid, out);
    wrapper->Release();
    return hr;
}

HRESULT WrapDirectInput8(IUnknown* real, REFIID riid, void** out);
HRESULT WrapDevice(IUnknown* real, REFIID riid, void** out, const GUID* instance);
HRESULT WrapEffect(IUnknown* real, REFIID riid, void** out);
HRESULT WrapClassFactory(IUnknown* real, REFCLSID clsid, REFIID riid, void** out);

IDirectInputDevice8A* WrapDeviceForCallbackA(IDirectInputDevice8A* real);
IDirectInputDevice8W* WrapDeviceForCallbackW(IDirectInputDevice8W* real);
IDirectInputEffect* WrapEffectForCallback(IDirectInputEffect* real);
