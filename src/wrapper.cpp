/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// wrapper.cpp
#include "common.h"

#include <unordered_map>

static SRWLOCK s_lock = SRWLOCK_INIT;
static std::atomic<LONG> s_live{0};

// never destroyed: wrappers can outlive the CRT's static destructors at process exit
static std::unordered_map<IUnknown*, Wrapper*>& Registry()
{
    static auto* registry = new std::unordered_map<IUnknown*, Wrapper*>();
    return *registry;
}

IUnknown* IdentityOf(IUnknown* any)
{
    IUnknown* identity = nullptr;
    if (!any || FAILED(any->QueryInterface(IID_IUnknown, (void**)&identity)))
        return nullptr;
    return identity;
}

void TrackObject(LONG delta)
{
    s_live.fetch_add(delta);
}

Wrapper::Wrapper(IUnknown* identity) : m_identity(identity)
{
    m_identity->AddRef();
    TrackObject(1);
}

Wrapper::~Wrapper()
{
    m_identity->Release();
    TrackObject(-1);
}

LONG Wrapper::LiveCount()
{
    return s_live.load();
}

HRESULT Wrapper::QueryInterfaceImpl(REFIID riid, void** out)
{
    if (!out)
        return E_POINTER;
    *out = Interface(riid);
    if (*out)
    {
        AddRefImpl();
        return LogCall(LogLevel::Info, S_OK, "%s(%p)::QueryInterface(%s)", Name(), Id(), GuidName(riid));
    }
    return LogCall(LogLevel::Info, m_identity->QueryInterface(riid, out), "%s(%p)::QueryInterface(%s), not wrapped",
                   Name(), Id(), GuidName(riid));
}

ULONG Wrapper::AddRefImpl()
{
    return (ULONG)m_refs.fetch_add(1) + 1;
}

ULONG Wrapper::ReleaseImpl()
{
    // under the lock, so For() never finds a wrapper that is being deleted
    Lock();
    LONG refs = m_refs.fetch_sub(1) - 1;
    if (refs == 0)
        Erase(m_identity, this);
    Unlock();
    if (refs == 0)
    {
        Log(LogLevel::Info, "%s(%p) released", Name(), Id());
        delete this;
    }
    return (ULONG)(refs < 0 ? 0 : refs);
}

void Wrapper::Lock()
{
    AcquireSRWLockExclusive(&s_lock);
}

void Wrapper::Unlock()
{
    ReleaseSRWLockExclusive(&s_lock);
}

Wrapper* Wrapper::Find(IUnknown* identity)
{
    auto& registry = Registry();
    auto it = registry.find(identity);
    if (it == registry.end() || it->second->m_refs.load() == 0)
        return nullptr;
    return it->second;
}

void Wrapper::Insert(IUnknown* identity, Wrapper* wrapper)
{
    Registry()[identity] = wrapper;
}

void Wrapper::Erase(IUnknown* identity, Wrapper* wrapper)
{
    auto& registry = Registry();
    auto it = registry.find(identity);
    if (it != registry.end() && it->second == wrapper)
        registry.erase(it);
}
