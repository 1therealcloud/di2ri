// mouse.cpp
#include "mouse.h"

namespace
{

class Locked
{
public:
    Locked()
    {
        RawMouseLock();
    }

    ~Locked()
    {
        RawMouseUnlock();
    }
};

}  // namespace

MouseEmulation::~MouseEmulation()
{
    {
        Locked lock;
        if (m_attached)
            RawMouseDetach(this);
        m_acquired = false;
    }
    Unclip();
}

bool MouseEmulation::Acquired()
{
    Locked lock;
    return m_acquired;
}

void MouseEmulation::SetDataFormat(LPCDIDATAFORMAT format, IDirectInputDevice8A* real)
{
    DWORD axis[Axes] = {Unmapped, Unmapped, Unmapped};
    DWORD button[Buttons];
    for (DWORD& offset : button)
        offset = Unmapped;

    // the real device has already checked the format, so it tells which object each offset got
    for (DWORD i = 0; real && i < format->dwNumObjs; i++)
    {
        DWORD offset = format->rgodf[i].dwOfs;
        DIDEVICEOBJECTINSTANCEA info{sizeof(info)};
        if (FAILED(real->GetObjectInfo(&info, offset, DIPH_BYOFFSET)))
            continue;
        if (IsEqualGUID(info.guidType, GUID_XAxis))
            axis[0] = offset;
        else if (IsEqualGUID(info.guidType, GUID_YAxis))
            axis[1] = offset;
        else if (IsEqualGUID(info.guidType, GUID_ZAxis))
            axis[2] = offset;
        // the axes are instances 0-2, so button n is instance 3 + n
        else if ((info.dwType & DIDFT_BUTTON) && (DWORD)DIDFT_GETINSTANCE(info.dwType) - Axes < (DWORD)Buttons)
            button[DIDFT_GETINSTANCE(info.dwType) - Axes] = offset;
    }

    Locked lock;
    m_size = format->dwDataSize;
    m_absolute = (format->dwFlags & DIDF_ABSAXIS) != 0;
    for (int i = 0; i < Axes; i++)
        m_axis[i] = axis[i];
    for (int i = 0; i < Buttons; i++)
        m_button[i] = button[i];
}

void MouseEmulation::SetCooperativeLevel(HWND window, DWORD flags)
{
    Locked lock;
    m_window = window;
    m_root = window ? GetAncestor(window, GA_ROOT) : nullptr;
    m_flags = flags;
}

void MouseEmulation::SetEventNotification(HANDLE event)
{
    Locked lock;
    m_event = event;
}

void MouseEmulation::SetBufferSize(DWORD size)
{
    Locked lock;
    m_buffer.assign(size, DIDEVICEOBJECTDATA{});
    m_head = 0;
    m_count = 0;
    m_overflow = false;
}

void MouseEmulation::SetAxisMode(DWORD mode)
{
    Locked lock;
    m_absolute = mode == DIPROPAXISMODE_ABS;
}

HRESULT MouseEmulation::Acquire()
{
    {
        Locked lock;
        if (!m_size)
            return DIERR_INVALIDPARAM;
        if (m_acquired)
            return DI_NOEFFECT;
        if ((m_flags & DISCL_FOREGROUND) && !IsForeground(GetForegroundWindow()))
            return DIERR_OTHERAPPHASPRIO;
        if (!m_attached)
        {
            RawMouseAttach(this);
            m_attached = true;
        }
        m_acquired = true;
        m_lost = false;
        for (LONG& delta : m_delta)
            delta = 0;
        m_buttons = RawMouseButtons();
        m_pressed = 0;
        m_head = 0;
        m_count = 0;
        m_overflow = false;
        if ((m_flags & DISCL_EXCLUSIVE) && (m_flags & DISCL_FOREGROUND))
            Clip();
    }
    RawMouseCheck();
    return DI_OK;
}

HRESULT MouseEmulation::Unacquire()
{
    {
        Locked lock;
        if (!m_acquired && !m_lost)
            return DI_NOEFFECT;
        m_acquired = false;
        m_lost = false;
    }
    Unclip();
    return DI_OK;
}

HRESULT MouseEmulation::GetDeviceState(DWORD size, void* data)
{
    if (!data)
        return E_POINTER;
    Locked lock;
    if (m_acquired && (m_flags & DISCL_FOREGROUND) && !IsForeground(GetForegroundWindow()))
        Lose();
    if (!m_acquired)
        return NotAcquired();
    if (size != m_size)
        return DIERR_INVALIDPARAM;

    ZeroMemory(data, size);
    BYTE* bytes = (BYTE*)data;
    for (int i = 0; i < Axes; i++)
    {
        if (m_axis[i] != Unmapped && m_axis[i] + sizeof(LONG) <= size)
        {
            LONG value = m_absolute ? m_position[i] : m_delta[i];
            memcpy(bytes + m_axis[i], &value, sizeof(value));
        }
        m_delta[i] = 0;
    }
    USHORT buttons = m_buttons | m_pressed;
    for (int i = 0; i < Buttons; i++)
        if (m_button[i] != Unmapped && m_button[i] < size)
            bytes[m_button[i]] = (buttons >> i) & 1 ? 0x80 : 0;
    m_pressed = 0;
    return DI_OK;
}

HRESULT MouseEmulation::GetDeviceData(DWORD size, DIDEVICEOBJECTDATA* data, DWORD* count, DWORD flags)
{
    if (!count)
        return E_POINTER;
    if (size != sizeof(DIDEVICEOBJECTDATA) && size != sizeof(DIDEVICEOBJECTDATA_DX3))
        return DIERR_INVALIDPARAM;
    DWORD asked = *count;
    *count = 0;

    Locked lock;
    if (m_buffer.empty())
        return DIERR_NOTBUFFERED;
    if (m_acquired && (m_flags & DISCL_FOREGROUND) && !IsForeground(GetForegroundWindow()))
        Lose();
    if (!m_acquired)
        return NotAcquired();

    size_t n = asked < m_count ? asked : m_count;
    if (data)
    {
        for (size_t i = 0; i < n; i++)
            memcpy((BYTE*)data + i * size, &m_buffer[(m_head + i) % m_buffer.size()], size);
    }
    HRESULT hr = m_overflow ? DI_BUFFEROVERFLOW : DI_OK;
    if (!(flags & DIGDD_PEEK))
    {
        m_head = (m_head + n) % m_buffer.size();
        m_count -= n;
        m_overflow = false;
    }
    *count = (DWORD)n;
    return hr;
}

HRESULT MouseEmulation::Poll()
{
    Locked lock;
    return m_acquired ? DI_NOEFFECT : NotAcquired();
}

void MouseEmulation::OnMouse(const MouseEvent* events, size_t count, HWND foreground, DWORD time)
{
    if (!m_acquired)
        return;
    if ((m_flags & DISCL_FOREGROUND) && !IsForeground(foreground))
    {
        Lose();
        return;
    }

    for (size_t i = 0; i < count; i++)
    {
        const MouseEvent& event = events[i];
        const LONG moves[Axes] = {event.dx, event.dy, event.wheel};
        for (int axis = 0; axis < Axes; axis++)
        {
            if (!moves[axis])
                continue;
            m_delta[axis] += moves[axis];
            m_position[axis] += moves[axis];
            if (m_axis[axis] != Unmapped)
                Push(m_axis[axis], m_absolute ? m_position[axis] : moves[axis], time, event.sequence);
        }
        USHORT changed = (USHORT)(event.down | event.up);
        m_buttons = (m_buttons | event.down) & ~event.up;
        m_pressed |= event.down;
        for (int button = 0; button < Buttons; button++)
            if (((changed >> button) & 1) && m_button[button] != Unmapped)
                Push(m_button[button], (event.down >> button) & 1 ? 0x80 : 0, time, event.sequence);
    }
    if (m_event)
        SetEvent(m_event);
}

bool MouseEmulation::IsForeground(HWND foreground) const
{
    return foreground && (foreground == m_window || GetAncestor(foreground, GA_ROOT) == m_root);
}

// the first call after the loss says so, the next ones just say not acquired
HRESULT MouseEmulation::NotAcquired()
{
    if (!m_lost)
        return DIERR_NOTACQUIRED;
    m_lost = false;
    return DIERR_INPUTLOST;
}

void MouseEmulation::Lose()
{
    m_acquired = false;
    m_lost = true;
    Unclip();
}

void MouseEmulation::Clip()
{
    RECT rect;
    if (!m_window || !GetClientRect(m_window, &rect))
        return;
    MapWindowPoints(m_window, nullptr, (POINT*)&rect, 2);
    if (ClipCursor(&rect))
        m_clipped = true;
}

void MouseEmulation::Unclip()
{
    if (m_clipped.exchange(false))
        ClipCursor(nullptr);
}

void MouseEmulation::Push(DWORD offset, DWORD data, DWORD time, DWORD sequence)
{
    if (m_buffer.empty())
        return;
    if (m_count == m_buffer.size())
    {
        m_overflow = true;
        return;
    }
    DIDEVICEOBJECTDATA& entry = m_buffer[(m_head + m_count) % m_buffer.size()];
    entry.dwOfs = offset;
    entry.dwData = data;
    entry.dwTimeStamp = time;
    entry.dwSequence = sequence;
    entry.uAppData = (UINT_PTR)-1;
    m_count++;
}
