/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

// sysdevice.h
#pragma once

#include "common.h"

bool IsSysDevice(REFGUID guid);

// fails when raw input isn't available, the caller then uses the system device
HRESULT CreateSysDevice(REFGUID guid, REFIID riid, void** out);
