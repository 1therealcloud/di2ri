// device.cpp
#include "mouse.h"

namespace
{

struct CreatedEffectsContext
{
    LPDIENUMCREATEDEFFECTOBJECTSCALLBACK callback;
    LPVOID ref;
};

BOOL CALLBACK CreatedEffectsThunk(LPDIRECTINPUTEFFECT effect, LPVOID ref)
{
    auto* context = (CreatedEffectsContext*)ref;
    IDirectInputEffect* wrapped = WrapEffectForCallback(effect);
    BOOL result = context->callback(wrapped ? wrapped : effect, context->ref);
    if (wrapped)
        wrapped->Release();
    return result;
}

// the formats dinput8.lib has, told apart by size and object count
const char* DataFormatName(LPCDIDATAFORMAT format)
{
    if (!format)
        return "null";
    switch (format->dwDataSize)
    {
    case sizeof(DIMOUSESTATE):
        return format->dwNumObjs == 7 ? "c_dfDIMouse" : "custom";
    case sizeof(DIMOUSESTATE2):
        return format->dwNumObjs == 11 ? "c_dfDIMouse2" : "custom";
    case 256:
        return format->dwNumObjs == 256 ? "c_dfDIKeyboard" : "custom";
    case sizeof(DIJOYSTATE):
        return format->dwNumObjs == 44 ? "c_dfDIJoystick" : "custom";
    case sizeof(DIJOYSTATE2):
        return format->dwNumObjs == 164 ? "c_dfDIJoystick2" : "custom";
    }
    return "custom";
}

const char* KindOf(const GUID* instance)
{
    if (!instance)
        return "Device";
    if (IsEqualGUID(*instance, GUID_SysMouse) || IsEqualGUID(*instance, GUID_SysMouseEm) ||
        IsEqualGUID(*instance, GUID_SysMouseEm2))
        return "Mouse";
    if (IsEqualGUID(*instance, GUID_SysKeyboard) || IsEqualGUID(*instance, GUID_SysKeyboardEm) ||
        IsEqualGUID(*instance, GUID_SysKeyboardEm2))
        return "Keyboard";
    return "Joystick";
}

// a per-frame call goes to Info only when its result changes
LogLevel Changed(std::atomic<HRESULT>& last, HRESULT hr)
{
    return last.exchange(hr) == hr ? LogLevel::Trace : LogLevel::Info;
}

class DirectInputDevice8 final : public IDirectInputDevice8A, public IDirectInputDevice8W, public Wrapper
{
public:
    DirectInputDevice8(IUnknown* identity, const GUID* instance, bool rawMouse)
        : Wrapper(identity), m_name(KindOf(instance)), m_mouse(rawMouse ? new (std::nothrow) MouseEmulation() : nullptr)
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

    STDMETHODIMP GetCapabilities(LPDIDEVCAPS caps) override
    {
        HRESULT hr = Any()->GetCapabilities(caps);
        if (FAILED(hr) || !caps)
            return LogCall(LogLevel::Info, hr, "%s(%p)::GetCapabilities", m_name, Id());
        return LogCall(LogLevel::Info, hr,
                       "%s(%p)::GetCapabilities: flags 0x%lX type 0x%lX axes %lu buttons %lu povs %lu",
                       m_name, Id(), caps->dwFlags, caps->dwDevType, caps->dwAxes, caps->dwButtons, caps->dwPOVs);
    }

    STDMETHODIMP GetProperty(REFGUID prop, LPDIPROPHEADER header) override
    {
        return LogCall(LogLevel::Info, Any()->GetProperty(prop, header), "%s(%p)::GetProperty(%s, how %lu obj %lu)",
                       m_name, Id(), PropName(prop), header ? header->dwHow : 0, header ? header->dwObj : 0);
    }

    STDMETHODIMP SetProperty(REFGUID prop, LPCDIPROPHEADER header) override
    {
        DWORD value = header && header->dwSize >= sizeof(DIPROPDWORD) ? ((const DIPROPDWORD*)header)->dwData : 0;
        bool buffer = &prop == &DIPROP_BUFFERSIZE, axisMode = &prop == &DIPROP_AXISMODE;
        HRESULT hr;
        if (m_mouse && (buffer || axisMode) && m_mouse->Acquired())
            hr = DIERR_ACQUIRED;
        else
        {
            hr = Any()->SetProperty(prop, header);
            if (SUCCEEDED(hr) && m_mouse && buffer)
                m_mouse->SetBufferSize(value);
            if (SUCCEEDED(hr) && m_mouse && axisMode)
                m_mouse->SetAxisMode(value);
        }
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetProperty(%s, how %lu obj %lu, dword %lu)", m_name, Id(),
                       PropName(prop), header ? header->dwHow : 0, header ? header->dwObj : 0, value);
    }

    STDMETHODIMP Acquire() override
    {
        HRESULT hr = m_mouse ? m_mouse->Acquire() : Any()->Acquire();
        return LogCall(Changed(m_lastAcquire, hr), hr, "%s(%p)::Acquire", m_name, Id());
    }

    STDMETHODIMP Unacquire() override
    {
        HRESULT hr = m_mouse ? m_mouse->Unacquire() : Any()->Unacquire();
        return LogCall(Changed(m_lastUnacquire, hr), hr, "%s(%p)::Unacquire", m_name, Id());
    }

    STDMETHODIMP GetDeviceState(DWORD size, LPVOID data) override
    {
        HRESULT hr = m_mouse ? m_mouse->GetDeviceState(size, data) : Any()->GetDeviceState(size, data);
        return LogCall(Changed(m_lastState, hr), hr, "%s(%p)::GetDeviceState(%lu)", m_name, Id(), size);
    }

    STDMETHODIMP GetDeviceData(DWORD size, LPDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) override
    {
        DWORD asked = count ? *count : 0;
        HRESULT hr =
            m_mouse ? m_mouse->GetDeviceData(size, data, count, flags) : Any()->GetDeviceData(size, data, count, flags);
        return LogCall(Changed(m_lastData, hr), hr, "%s(%p)::GetDeviceData(%lu, %lu of %lu, 0x%lX)", m_name, Id(), size,
                       count ? *count : 0, asked, flags);
    }

    STDMETHODIMP SetDataFormat(LPCDIDATAFORMAT format) override
    {
        HRESULT hr;
        if (m_mouse && m_mouse->Acquired())
            hr = DIERR_ACQUIRED;
        else
        {
            hr = Any()->SetDataFormat(format);
            if (SUCCEEDED(hr) && m_mouse)
                m_mouse->SetDataFormat(format, RealA());
        }
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetDataFormat(%s: size %lu, objects %lu, flags 0x%lX)", m_name, Id(),
                       DataFormatName(format), format ? format->dwDataSize : 0, format ? format->dwNumObjs : 0,
                       format ? format->dwFlags : 0);
    }

    STDMETHODIMP SetEventNotification(HANDLE event) override
    {
        HRESULT hr;
        if (m_mouse && m_mouse->Acquired())
            hr = DIERR_ACQUIRED;
        else
        {
            hr = Any()->SetEventNotification(event);
            if (SUCCEEDED(hr) && m_mouse)
                m_mouse->SetEventNotification(event);
        }
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetEventNotification(%p)", m_name, Id(), event);
    }

    STDMETHODIMP SetCooperativeLevel(HWND window, DWORD flags) override
    {
        HRESULT hr = Any()->SetCooperativeLevel(window, flags);
        if (SUCCEEDED(hr) && m_mouse)
            m_mouse->SetCooperativeLevel(window, flags);
        return LogCall(LogLevel::Info, hr, "%s(%p)::SetCooperativeLevel(%p, %s%s%s%s%s)", m_name, Id(), window,
                       flags & DISCL_EXCLUSIVE ? "EXCLUSIVE " : "", flags & DISCL_NONEXCLUSIVE ? "NONEXCLUSIVE " : "",
                       flags & DISCL_FOREGROUND ? "FOREGROUND " : "", flags & DISCL_BACKGROUND ? "BACKGROUND " : "",
                       flags & DISCL_NOWINKEY ? "NOWINKEY" : "");
    }

    STDMETHODIMP RunControlPanel(HWND owner, DWORD flags) override
    {
        return LogCall(LogLevel::Info, Any()->RunControlPanel(owner, flags), "%s(%p)::RunControlPanel(%p, 0x%lX)",
                       m_name, Id(), owner, flags);
    }

    STDMETHODIMP Initialize(HINSTANCE instance, DWORD version, REFGUID guid) override
    {
        return LogCall(LogLevel::Info, Any()->Initialize(instance, version, guid), "%s(%p)::Initialize(%p, 0x%lX, %s)",
                       m_name, Id(), instance, version, GuidName(guid));
    }

    STDMETHODIMP CreateEffect(REFGUID guid, LPCDIEFFECT params, LPDIRECTINPUTEFFECT* effect, LPUNKNOWN outer) override
    {
        HRESULT hr;
        if (!effect || outer)
            hr = Any()->CreateEffect(guid, params, effect, outer);
        else
        {
            IDirectInputEffect* created = nullptr;
            hr = Any()->CreateEffect(guid, params, &created, nullptr);
            if (SUCCEEDED(hr) && created)
            {
                // keeps success codes like DI_DOWNLOADSKIPPED
                HRESULT wrapped = WrapEffect(created, IID_IDirectInputEffect, (void**)effect);
                if (FAILED(wrapped))
                    hr = wrapped;
            }
            else
                *effect = created;
        }
        return LogCall(LogLevel::Info, hr, "%s(%p)::CreateEffect(%s, outer %p) = %p", m_name, Id(), GuidName(guid),
                       outer, effect ? *effect : nullptr);
    }

    STDMETHODIMP GetForceFeedbackState(LPDWORD state) override
    {
        return LogCall(LogLevel::Trace, Any()->GetForceFeedbackState(state), "%s(%p)::GetForceFeedbackState", m_name,
                       Id());
    }

    STDMETHODIMP SendForceFeedbackCommand(DWORD command) override
    {
        return LogCall(LogLevel::Info, Any()->SendForceFeedbackCommand(command),
                       "%s(%p)::SendForceFeedbackCommand(0x%lX)", m_name, Id(), command);
    }

    STDMETHODIMP EnumCreatedEffectObjects(LPDIENUMCREATEDEFFECTOBJECTSCALLBACK callback, LPVOID ref,
                                          DWORD flags) override
    {
        CreatedEffectsContext context{callback, ref};
        HRESULT hr = Any()->EnumCreatedEffectObjects(callback ? CreatedEffectsThunk : nullptr,
                                                     callback ? &context : ref, flags);
        return LogCall(LogLevel::Info, hr, "%s(%p)::EnumCreatedEffectObjects(0x%lX)", m_name, Id(), flags);
    }

    STDMETHODIMP Escape(LPDIEFFESCAPE escape) override
    {
        return LogCall(LogLevel::Info, Any()->Escape(escape), "%s(%p)::Escape(%lu)", m_name, Id(),
                       escape ? escape->dwCommand : 0);
    }

    STDMETHODIMP Poll() override
    {
        HRESULT hr = m_mouse ? m_mouse->Poll() : Any()->Poll();
        return LogCall(Changed(m_lastPoll, hr), hr, "%s(%p)::Poll", m_name, Id());
    }

    STDMETHODIMP SendDeviceData(DWORD size, LPCDIDEVICEOBJECTDATA data, LPDWORD count, DWORD flags) override
    {
        return LogCall(LogLevel::Trace, Any()->SendDeviceData(size, data, count, flags),
                       "%s(%p)::SendDeviceData(%lu, 0x%lX)", m_name, Id(), size, flags);
    }

    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKA callback, LPVOID ref, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealA()->EnumObjects(callback, ref, flags), "%s(%p)::EnumObjectsA(0x%lX)",
                       m_name, Id(), flags);
    }

    STDMETHODIMP EnumObjects(LPDIENUMDEVICEOBJECTSCALLBACKW callback, LPVOID ref, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealW()->EnumObjects(callback, ref, flags), "%s(%p)::EnumObjectsW(0x%lX)",
                       m_name, Id(), flags);
    }

    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEA info, DWORD obj, DWORD how) override
    {
        return LogCall(LogLevel::Info, RealA()->GetObjectInfo(info, obj, how), "%s(%p)::GetObjectInfoA(%lu, %lu)",
                       m_name, Id(), obj, how);
    }

    STDMETHODIMP GetObjectInfo(LPDIDEVICEOBJECTINSTANCEW info, DWORD obj, DWORD how) override
    {
        return LogCall(LogLevel::Info, RealW()->GetObjectInfo(info, obj, how), "%s(%p)::GetObjectInfoW(%lu, %lu)",
                       m_name, Id(), obj, how);
    }

    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEA info) override
    {
        return LogCall(LogLevel::Info, RealA()->GetDeviceInfo(info), "%s(%p)::GetDeviceInfoA", m_name, Id());
    }

    STDMETHODIMP GetDeviceInfo(LPDIDEVICEINSTANCEW info) override
    {
        return LogCall(LogLevel::Info, RealW()->GetDeviceInfo(info), "%s(%p)::GetDeviceInfoW", m_name, Id());
    }

    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKA callback, LPVOID ref, DWORD type) override
    {
        return LogCall(LogLevel::Info, RealA()->EnumEffects(callback, ref, type), "%s(%p)::EnumEffectsA(0x%lX)", m_name,
                       Id(), type);
    }

    STDMETHODIMP EnumEffects(LPDIENUMEFFECTSCALLBACKW callback, LPVOID ref, DWORD type) override
    {
        return LogCall(LogLevel::Info, RealW()->EnumEffects(callback, ref, type), "%s(%p)::EnumEffectsW(0x%lX)", m_name,
                       Id(), type);
    }

    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOA info, REFGUID guid) override
    {
        return LogCall(LogLevel::Info, RealA()->GetEffectInfo(info, guid), "%s(%p)::GetEffectInfoA(%s)", m_name, Id(),
                       GuidName(guid));
    }

    STDMETHODIMP GetEffectInfo(LPDIEFFECTINFOW info, REFGUID guid) override
    {
        return LogCall(LogLevel::Info, RealW()->GetEffectInfo(info, guid), "%s(%p)::GetEffectInfoW(%s)", m_name, Id(),
                       GuidName(guid));
    }

    STDMETHODIMP EnumEffectsInFile(LPCSTR file, LPDIENUMEFFECTSINFILECALLBACK callback, LPVOID ref,
                                   DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealA()->EnumEffectsInFile(file, callback, ref, flags),
                       "%s(%p)::EnumEffectsInFileA(\"%s\", 0x%lX)", m_name, Id(), file ? file : "", flags);
    }

    STDMETHODIMP EnumEffectsInFile(LPCWSTR file, LPDIENUMEFFECTSINFILECALLBACK callback, LPVOID ref,
                                   DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealW()->EnumEffectsInFile(file, callback, ref, flags),
                       "%s(%p)::EnumEffectsInFileW(\"%ls\", 0x%lX)", m_name, Id(), file ? file : L"", flags);
    }

    STDMETHODIMP WriteEffectToFile(LPCSTR file, DWORD count, LPDIFILEEFFECT effects, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealA()->WriteEffectToFile(file, count, effects, flags),
                       "%s(%p)::WriteEffectToFileA(\"%s\", %lu, 0x%lX)", m_name, Id(), file ? file : "", count, flags);
    }

    STDMETHODIMP WriteEffectToFile(LPCWSTR file, DWORD count, LPDIFILEEFFECT effects, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealW()->WriteEffectToFile(file, count, effects, flags),
                       "%s(%p)::WriteEffectToFileW(\"%ls\", %lu, 0x%lX)", m_name, Id(), file ? file : L"", count,
                       flags);
    }

    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATA format, LPCSTR user, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealA()->BuildActionMap(format, user, flags), "%s(%p)::BuildActionMapA(0x%lX)",
                       m_name, Id(), flags);
    }

    STDMETHODIMP BuildActionMap(LPDIACTIONFORMATW format, LPCWSTR user, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealW()->BuildActionMap(format, user, flags), "%s(%p)::BuildActionMapW(0x%lX)",
                       m_name, Id(), flags);
    }

    STDMETHODIMP SetActionMap(LPDIACTIONFORMATA format, LPCSTR user, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealA()->SetActionMap(format, user, flags), "%s(%p)::SetActionMapA(0x%lX)",
                       m_name, Id(), flags);
    }

    STDMETHODIMP SetActionMap(LPDIACTIONFORMATW format, LPCWSTR user, DWORD flags) override
    {
        return LogCall(LogLevel::Info, RealW()->SetActionMap(format, user, flags), "%s(%p)::SetActionMapW(0x%lX)",
                       m_name, Id(), flags);
    }

    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERA header) override
    {
        return LogCall(LogLevel::Info, RealA()->GetImageInfo(header), "%s(%p)::GetImageInfoA", m_name, Id());
    }

    STDMETHODIMP GetImageInfo(LPDIDEVICEIMAGEINFOHEADERW header) override
    {
        return LogCall(LogLevel::Info, RealW()->GetImageInfo(header), "%s(%p)::GetImageInfoW", m_name, Id());
    }

private:
    ~DirectInputDevice8() override
    {
        delete m_mouse;
        if (m_a)
            m_a->Release();
        if (m_w)
            m_w->Release();
    }

    const char* Name() const override
    {
        return m_name;
    }

    void* Interface(REFIID riid) override
    {
        if (IsEqualIID(riid, IID_IUnknown))
            return static_cast<IDirectInputDevice8A*>(this);
        if (IsEqualIID(riid, IID_IDirectInputDevice8A) && RealA())
            return static_cast<IDirectInputDevice8A*>(this);
        if (IsEqualIID(riid, IID_IDirectInputDevice8W) && RealW())
            return static_cast<IDirectInputDevice8W*>(this);
        return nullptr;
    }

    IDirectInputDevice8A* RealA()
    {
        return Lazy(m_a, IID_IDirectInputDevice8A);
    }

    IDirectInputDevice8W* RealW()
    {
        return Lazy(m_w, IID_IDirectInputDevice8W);
    }

    // methods without strings sit in the same slots of A and W with the same signatures
    IDirectInputDevice8A* Any()
    {
        IDirectInputDevice8A* a = m_a;
        return a ? a : (IDirectInputDevice8A*)RealW();
    }

    IDirectInputDevice8A* volatile m_a = nullptr;
    IDirectInputDevice8W* volatile m_w = nullptr;
    const char* const m_name;
    // the system mouse comes from our raw input thread, the real device is never acquired
    MouseEmulation* const m_mouse;
    static constexpr HRESULT None = 0x7FFFFFFF;
    std::atomic<HRESULT> m_lastAcquire{None}, m_lastUnacquire{None}, m_lastState{None}, m_lastData{None},
        m_lastPoll{None};
};

}  // namespace

HRESULT WrapDevice(IUnknown* real, REFIID riid, void** out, const GUID* instance)
{
    bool rawMouse = instance && IsEqualGUID(*instance, GUID_SysMouse) && RawMouseStart();
    return HandOut(Wrapper::For<DirectInputDevice8>(real, instance, rawMouse), real, riid, out);
}

IDirectInputDevice8A* WrapDeviceForCallbackA(IDirectInputDevice8A* real)
{
    return Wrapper::For<DirectInputDevice8>(real, (const GUID*)nullptr, false);
}

IDirectInputDevice8W* WrapDeviceForCallbackW(IDirectInputDevice8W* real)
{
    DirectInputDevice8* wrapper = Wrapper::For<DirectInputDevice8>(real, (const GUID*)nullptr, false);
    if (!wrapper)
        return nullptr;
    IDirectInputDevice8W* w = nullptr;
    wrapper->QueryInterface(IID_IDirectInputDevice8W, (void**)&w);
    wrapper->Release();
    return w;
}
