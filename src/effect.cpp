/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// effect.cpp
#include "common.h"

namespace
{

class DirectInputEffect final : public IDirectInputEffect, public Wrapper
{
public:
    explicit DirectInputEffect(IUnknown* identity) : Wrapper(identity)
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

    STDMETHODIMP Initialize(HINSTANCE instance, DWORD version, REFGUID guid) override
    {
        return LogCall(LogLevel::Info, Real()->Initialize(instance, version, guid), "Effect(%p)::Initialize(%s)", Id(),
                       GuidName(guid));
    }

    STDMETHODIMP GetEffectGuid(LPGUID guid) override
    {
        return LogCall(LogLevel::Info, Real()->GetEffectGuid(guid), "Effect(%p)::GetEffectGuid", Id());
    }

    // games update effects as often as every frame, so these are Trace
    STDMETHODIMP GetParameters(LPDIEFFECT params, DWORD flags) override
    {
        return LogCall(LogLevel::Trace, Real()->GetParameters(params, flags), "Effect(%p)::GetParameters(0x%lX)", Id(),
                       flags);
    }

    STDMETHODIMP SetParameters(LPCDIEFFECT params, DWORD flags) override
    {
        return LogCall(LogLevel::Trace, Real()->SetParameters(params, flags), "Effect(%p)::SetParameters(0x%lX)", Id(),
                       flags);
    }

    STDMETHODIMP Start(DWORD iterations, DWORD flags) override
    {
        return LogCall(LogLevel::Trace, Real()->Start(iterations, flags), "Effect(%p)::Start(%lu, 0x%lX)", Id(),
                       iterations, flags);
    }

    STDMETHODIMP Stop() override
    {
        return LogCall(LogLevel::Trace, Real()->Stop(), "Effect(%p)::Stop", Id());
    }

    STDMETHODIMP GetEffectStatus(LPDWORD status) override
    {
        return LogCall(LogLevel::Trace, Real()->GetEffectStatus(status), "Effect(%p)::GetEffectStatus", Id());
    }

    STDMETHODIMP Download() override
    {
        return LogCall(LogLevel::Info, Real()->Download(), "Effect(%p)::Download", Id());
    }

    STDMETHODIMP Unload() override
    {
        return LogCall(LogLevel::Info, Real()->Unload(), "Effect(%p)::Unload", Id());
    }

    STDMETHODIMP Escape(LPDIEFFESCAPE escape) override
    {
        return LogCall(LogLevel::Info, Real()->Escape(escape), "Effect(%p)::Escape(%lu)", Id(),
                       escape ? escape->dwCommand : 0);
    }

private:
    ~DirectInputEffect() override
    {
        if (m_real)
            m_real->Release();
    }

    const char* Name() const override
    {
        return "Effect";
    }

    void* Interface(REFIID riid) override
    {
        if ((IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDirectInputEffect)) && Real())
            return static_cast<IDirectInputEffect*>(this);
        return nullptr;
    }

    IDirectInputEffect* Real()
    {
        return Lazy(m_real, IID_IDirectInputEffect);
    }

    IDirectInputEffect* volatile m_real = nullptr;
};

}  // namespace

HRESULT WrapEffect(IUnknown* real, REFIID riid, void** out)
{
    return HandOut(Wrapper::For<DirectInputEffect>(real), real, riid, out);
}

IDirectInputEffect* WrapEffectForCallback(IDirectInputEffect* real)
{
    return Wrapper::For<DirectInputEffect>(real);
}
