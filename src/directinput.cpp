/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// directinput.cpp
#include "sysdevice.h"

namespace
{

template <class Callback>
struct EnumDevicesContext
{
    Callback callback;
    LPVOID ref;
    unsigned count;
};

void LogInstance(const DIDEVICEINSTANCEA* instance)
{
    Log(LogLevel::Info, "  device %s product %s type 0x%08lX \"%s\"", GuidName(instance->guidInstance),
        GuidName(instance->guidProduct), instance->dwDevType, instance->tszInstanceName);
}

void LogInstance(const DIDEVICEINSTANCEW* instance)
{
    Log(LogLevel::Info, "  device %s product %s type 0x%08lX \"%ls\"", GuidName(instance->guidInstance),
        GuidName(instance->guidProduct), instance->dwDevType, instance->tszInstanceName);
}

template <class Instance, class Callback>
BOOL CALLBACK EnumDevicesThunk(const Instance* instance, LPVOID ref)
{
    auto* context = (EnumDevicesContext<Callback>*)ref;
    context->count++;
    if (LogEnabled(LogLevel::Info))
        LogInstance(instance);
    return context->callback(instance, context->ref);
}

template <class Callback>
struct BySemanticsContext
{
    Callback callback;
    LPVOID ref;
};

BOOL CALLBACK BySemanticsThunkA(LPCDIDEVICEINSTANCEA instance, LPDIRECTINPUTDEVICE8A device, DWORD flags,
                                DWORD remaining, LPVOID ref)
{
    auto* context = (BySemanticsContext<LPDIENUMDEVICESBYSEMANTICSCBA>*)ref;
    IDirectInputDevice8A* wrapped = nullptr;
    if (!IsSysDevice(instance->guidInstance) ||
        FAILED(CreateSysDevice(instance->guidInstance, IID_IDirectInputDevice8A, (void**)&wrapped)))
        wrapped = WrapDeviceForCallbackA(device);
    BOOL result = context->callback(instance, wrapped ? wrapped : device, flags, remaining, context->ref);
    if (wrapped)
        wrapped->Release();
    return result;
}

BOOL CALLBACK BySemanticsThunkW(LPCDIDEVICEINSTANCEW instance, LPDIRECTINPUTDEVICE8W device, DWORD flags,
                                DWORD remaining, LPVOID ref)
{
    auto* context = (BySemanticsContext<LPDIENUMDEVICESBYSEMANTICSCBW>*)ref;
    IDirectInputDevice8W* wrapped = nullptr;
    if (!IsSysDevice(instance->guidInstance) ||
        FAILED(CreateSysDevice(instance->guidInstance, IID_IDirectInputDevice8W, (void**)&wrapped)))
        wrapped = WrapDeviceForCallbackW(device);
    BOOL result = context->callback(instance, wrapped ? wrapped : device, flags, remaining, context->ref);
    if (wrapped)
        wrapped->Release();
    return result;
}

class DirectInput8 final : public IDirectInput8A, public IDirectInput8W, public Wrapper
{
public:
    explicit DirectInput8(IUnknown* identity) : Wrapper(identity)
    {
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        return QueryInterfaceImpl(riid, out);
    }

    STDMETHODIMP_(ULONG) AddRef() override
    {
        return AddRefImpl();
    }

    STDMETHODIMP_(ULONG) Release() override
    {
        return ReleaseImpl();
    }

    STDMETHODIMP GetDeviceStatus(REFGUID guid) override
    {
        return LogCall(LogLevel::Info, Any()->GetDeviceStatus(guid), "%s(%p)::GetDeviceStatus(%s)", Name(), Id(),
                       GuidName(guid));
    }

    STDMETHODIMP RunControlPanel(HWND owner, DWORD flags) override
    {
        return LogCall(LogLevel::Info, Any()->RunControlPanel(owner, flags), "%s(%p)::RunControlPanel(%p, 0x%lX)",
                       Name(), Id(), owner, flags);
    }

    STDMETHODIMP Initialize(HINSTANCE instance, DWORD version) override
    {
        return LogCall(LogLevel::Info, Any()->Initialize(instance, version), "%s(%p)::Initialize(%p, 0x%lX)", Name(),
                       Id(), instance, version);
    }

    STDMETHODIMP CreateDevice(REFGUID guid, LPDIRECTINPUTDEVICE8A* device, LPUNKNOWN outer) override
    {
        return CreateDeviceImpl(RealA(), IID_IDirectInputDevice8A, "CreateDeviceA", guid, device, outer);
    }

    STDMETHODIMP CreateDevice(REFGUID guid, LPDIRECTINPUTDEVICE8W* device, LPUNKNOWN outer) override
    {
        return CreateDeviceImpl(RealW(), IID_IDirectInputDevice8W, "CreateDeviceW", guid, device, outer);
    }

    STDMETHODIMP EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKA callback, LPVOID ref, DWORD flags) override
    {
        return EnumDevicesImpl<DIDEVICEINSTANCEA>(RealA(), "EnumDevicesA", type, callback, ref, flags);
    }

    STDMETHODIMP EnumDevices(DWORD type, LPDIENUMDEVICESCALLBACKW callback, LPVOID ref, DWORD flags) override
    {
        return EnumDevicesImpl<DIDEVICEINSTANCEW>(RealW(), "EnumDevicesW", type, callback, ref, flags);
    }

    STDMETHODIMP FindDevice(REFGUID product, LPCSTR name, LPGUID instance) override
    {
        return LogCall(LogLevel::Info, RealA()->FindDevice(product, name, instance), "%s(%p)::FindDeviceA(%s, \"%s\")",
                       Name(), Id(), GuidName(product), name ? name : "");
    }

    STDMETHODIMP FindDevice(REFGUID product, LPCWSTR name, LPGUID instance) override
    {
        return LogCall(LogLevel::Info, RealW()->FindDevice(product, name, instance),
                       "%s(%p)::FindDeviceW(%s, \"%ls\")", Name(), Id(), GuidName(product), name ? name : L"");
    }

    STDMETHODIMP EnumDevicesBySemantics(LPCSTR user, LPDIACTIONFORMATA format, LPDIENUMDEVICESBYSEMANTICSCBA callback,
                                        LPVOID ref, DWORD flags) override
    {
        BySemanticsContext<LPDIENUMDEVICESBYSEMANTICSCBA> context{callback, ref};
        HRESULT hr = RealA()->EnumDevicesBySemantics(user, format, callback ? BySemanticsThunkA : nullptr,
                                                     callback ? &context : ref, flags);
        return LogCall(LogLevel::Info, hr, "%s(%p)::EnumDevicesBySemanticsA(0x%lX)", Name(), Id(), flags);
    }

    STDMETHODIMP EnumDevicesBySemantics(LPCWSTR user, LPDIACTIONFORMATW format,
                                        LPDIENUMDEVICESBYSEMANTICSCBW callback, LPVOID ref, DWORD flags) override
    {
        BySemanticsContext<LPDIENUMDEVICESBYSEMANTICSCBW> context{callback, ref};
        HRESULT hr = RealW()->EnumDevicesBySemantics(user, format, callback ? BySemanticsThunkW : nullptr,
                                                     callback ? &context : ref, flags);
        return LogCall(LogLevel::Info, hr, "%s(%p)::EnumDevicesBySemanticsW(0x%lX)", Name(), Id(), flags);
    }

    // the callback's IUnknown is the application's own surface
    STDMETHODIMP ConfigureDevices(LPDICONFIGUREDEVICESCALLBACK callback, LPDICONFIGUREDEVICESPARAMSA params,
                                  DWORD flags, LPVOID ref) override
    {
        return LogCall(LogLevel::Info, RealA()->ConfigureDevices(callback, params, flags, ref),
                       "%s(%p)::ConfigureDevicesA(0x%lX)", Name(), Id(), flags);
    }

    STDMETHODIMP ConfigureDevices(LPDICONFIGUREDEVICESCALLBACK callback, LPDICONFIGUREDEVICESPARAMSW params,
                                  DWORD flags, LPVOID ref) override
    {
        return LogCall(LogLevel::Info, RealW()->ConfigureDevices(callback, params, flags, ref),
                       "%s(%p)::ConfigureDevicesW(0x%lX)", Name(), Id(), flags);
    }

private:
    ~DirectInput8() override
    {
        if (m_a)
            m_a->Release();
        if (m_w)
            m_w->Release();
    }

    const char* Name() const override
    {
        return "DirectInput8";
    }

    void* Interface(REFIID riid) override
    {
        if (IsEqualIID(riid, IID_IUnknown))
            return static_cast<IDirectInput8A*>(this);
        if (IsEqualIID(riid, IID_IDirectInput8A) && RealA())
            return static_cast<IDirectInput8A*>(this);
        if (IsEqualIID(riid, IID_IDirectInput8W) && RealW())
            return static_cast<IDirectInput8W*>(this);
        return nullptr;
    }

    template <class Real, class Device>
    HRESULT CreateDeviceImpl(Real* real, REFIID riid, const char* method, REFGUID guid, Device** device,
                             LPUNKNOWN outer)
    {
        HRESULT hr;
        if (device && !outer && IsSysDevice(guid) && SUCCEEDED(CreateSysDevice(guid, riid, (void**)device)))
            hr = DI_OK;
        else if (!device || outer)
            hr = real->CreateDevice(guid, device, outer);
        else
        {
            Device* created = nullptr;
            hr = real->CreateDevice(guid, &created, nullptr);
            if (SUCCEEDED(hr) && created)
                hr = WrapDevice(created, riid, (void**)device, &guid);
            else
                *device = created;
        }
        return LogCall(LogLevel::Info, hr, "%s(%p)::%s(%s, outer %p) = %p", Name(), Id(), method, GuidName(guid), outer,
                       device ? *device : nullptr);
    }

    template <class Instance, class Real, class Callback>
    HRESULT EnumDevicesImpl(Real* real, const char* method, DWORD type, Callback callback, LPVOID ref, DWORD flags)
    {
        if (!callback)
            return LogCall(LogLevel::Info, real->EnumDevices(type, callback, ref, flags), "%s(%p)::%s(0x%lX, 0x%lX)",
                           Name(), Id(), method, type, flags);
        Log(LogLevel::Info, "%s(%p)::%s(0x%lX, 0x%lX)", Name(), Id(), method, type, flags);
        EnumDevicesContext<Callback> context{callback, ref, 0};
        HRESULT hr = real->EnumDevices(type, EnumDevicesThunk<Instance, Callback>, &context, flags);
        return LogCall(LogLevel::Info, hr, "%s(%p)::%s: %u", Name(), Id(), method, context.count);
    }

    IDirectInput8A* RealA()
    {
        return Lazy(m_a, IID_IDirectInput8A);
    }

    IDirectInput8W* RealW()
    {
        return Lazy(m_w, IID_IDirectInput8W);
    }

    // GetDeviceStatus, RunControlPanel and Initialize sit in the same slots of A and W with the same signatures
    IDirectInput8A* Any()
    {
        IDirectInput8A* a = m_a;
        return a ? a : (IDirectInput8A*)RealW();
    }

    IDirectInput8A* volatile m_a = nullptr;
    IDirectInput8W* volatile m_w = nullptr;
};

}  // namespace

HRESULT WrapDirectInput8(IUnknown* real, REFIID riid, void** out)
{
    return HandOut(Wrapper::For<DirectInput8>(real), real, riid, out);
}
