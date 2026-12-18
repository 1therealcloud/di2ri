// sysdevice.h
#pragma once

#include "common.h"

bool IsSysDevice(REFGUID guid);

// fails when raw input isn't available, the caller then uses the system device
HRESULT CreateSysDevice(REFGUID guid, REFIID riid, void** out);
