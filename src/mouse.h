// mouse.h
#pragma once

#include "common.h"

#include <vector>

struct MouseEvent
{
    LONG dx, dy, wheel;
    USHORT down, up;
    DWORD sequence;
};

class MouseSink
{
public:
    // raw input thread, under RawMouseLock
    virtual void OnMouse(const MouseEvent* events, size_t count, HWND foreground, DWORD time) = 0;

protected:
    ~MouseSink() = default;
};

bool RawMouseStart();
void RawMouseCheck();
void RawMouseLock();
void RawMouseUnlock();

// the rest under RawMouseLock
void RawMouseAttach(MouseSink* sink);
void RawMouseDetach(MouseSink* sink);
USHORT RawMouseButtons();

// GUID_SysMouse on top of the raw input thread; the real device is kept for objects, properties and validation
class MouseEmulation final : public MouseSink
{
public:
    ~MouseEmulation();

    bool Acquired();
    void SetDataFormat(LPCDIDATAFORMAT format, IDirectInputDevice8A* real);
    void SetCooperativeLevel(HWND window, DWORD flags);
    void SetEventNotification(HANDLE event);
    void SetBufferSize(DWORD size);
    void SetAxisMode(DWORD mode);

    HRESULT Acquire();
    HRESULT Unacquire();
    HRESULT GetDeviceState(DWORD size, void* data);
    HRESULT GetDeviceData(DWORD size, DIDEVICEOBJECTDATA* data, DWORD* count, DWORD flags);
    HRESULT Poll();

    void OnMouse(const MouseEvent* events, size_t count, HWND foreground, DWORD time) override;

private:
    static constexpr DWORD Unmapped = 0xFFFFFFFF;
    static constexpr int Axes = 3;
    static constexpr int Buttons = 8;

    bool IsForeground(HWND foreground) const;
    HRESULT NotAcquired();
    void Lose();
    void Clip();
    void Unclip();
    void Push(DWORD offset, DWORD data, DWORD time, DWORD sequence);

    DWORD m_size = 0;
    DWORD m_axis[Axes] = {Unmapped, Unmapped, Unmapped};
    DWORD m_button[Buttons] = {Unmapped, Unmapped, Unmapped, Unmapped, Unmapped, Unmapped, Unmapped, Unmapped};
    bool m_absolute = false;

    HWND m_window = nullptr;
    HWND m_root = nullptr;
    DWORD m_flags = DISCL_NONEXCLUSIVE | DISCL_BACKGROUND;
    HANDLE m_event = nullptr;

    bool m_attached = false;
    bool m_acquired = false;
    bool m_lost = false;
    std::atomic<bool> m_clipped{false};

    LONG m_delta[Axes] = {};
    LONG m_position[Axes] = {};
    USHORT m_buttons = 0;
    // pressed since the last GetDeviceState, so a click shorter than a frame is still seen
    USHORT m_pressed = 0;

    std::vector<DIDEVICEOBJECTDATA> m_buffer;
    size_t m_head = 0;
    size_t m_count = 0;
    bool m_overflow = false;
};
