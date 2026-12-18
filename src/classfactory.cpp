/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// classfactory.cpp
#include "common.h"

namespace
{

class ClassFactory final : public IClassFactory, public Wrapper
{
public:
    ClassFactory(IUnknown* identity, const CLSID* clsid) : Wrapper(identity), m_clsid(*clsid)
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

    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** out) override
    {
        HRESULT hr;
        if (!out || outer)
            hr = Real()->CreateInstance(outer, riid, out);
        else
        {
            IUnknown* created = nullptr;
            hr = Real()->CreateInstance(nullptr, riid, (void**)&created);
            if (FAILED(hr) || !created)
                *out = created;
            else if (IsEqualCLSID(m_clsid, CLSID_DirectInput8))
                hr = WrapDirectInput8(created, riid, out);
            else if (IsEqualCLSID(m_clsid, CLSID_DirectInputDevice8))
                hr = WrapDevice(created, riid, out, nullptr);
            else
                *out = created;
        }
        return LogCall(LogLevel::Info, hr, "ClassFactory(%s)::CreateInstance(%s, outer %p) = %p", GuidName(m_clsid),
                       GuidName(riid), outer, out ? *out : nullptr);
    }

    STDMETHODIMP LockServer(BOOL lock) override
    {
        return Real()->LockServer(lock);
    }

private:
    ~ClassFactory() override
    {
        if (m_real)
            m_real->Release();
    }

    const char* Name() const override
    {
        return "ClassFactory";
    }

    void* Interface(REFIID riid) override
    {
        if ((IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) && Real())
            return static_cast<IClassFactory*>(this);
        return nullptr;
    }

    IClassFactory* Real()
    {
        return Lazy(m_real, IID_IClassFactory);
    }

    IClassFactory* volatile m_real = nullptr;
    const CLSID m_clsid;
};

}  // namespace

HRESULT WrapClassFactory(IUnknown* real, REFCLSID clsid, REFIID riid, void** out)
{
    return HandOut(Wrapper::For<ClassFactory>(real, &clsid), real, riid, out);
}
