/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// rawinput.h
#pragma once

#include "common.h"

#include <vector>

enum class RawKind : BYTE
{
    Mouse = 1,
    Keyboard = 2,
};

struct RawEvent
{
    RawKind kind;
    BYTE key;
    bool down;
    USHORT buttonsDown, buttonsUp;
    LONG dx, dy, wheel;
    DWORD sequence;
};

class RawSink
{
public:
    // raw input thread, under RawInputLock
    virtual void OnInput(const RawEvent* events, size_t count, HWND foreground, DWORD time) = 0;

protected:
    ~RawSink() = default;
};

// starts the thread if needed, makes sure the device class is registered to it and that nothing released is still held
bool RawInputEnable(RawKind kind);

void RawInputLock();
void RawInputUnlock();

// the rest under RawInputLock
void RawInputAttach(RawSink* sink);
void RawInputDetach(RawSink* sink);
USHORT RawMouseButtons();
bool RawKeyDown(BYTE key);
// while a device of the kind is held exclusively the process gets no legacy messages from it; one call to release
// for each hold
void RawInputExclusive(RawKind kind, bool exclusive);
bool RawInputHeld(RawKind kind);
// while a listed window is in front, the windows keys are swallowed; one call to unblock for each block
void RawInputBlockWinKey(HWND root, bool block);
