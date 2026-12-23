// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#pragma once
// Shared service interface published by pause_simulation and consumed by weather_events.
// Lets both mods share a single inline hook on the UI manager per-frame update function.

#include "sw_mod_sdk.h"
#include <stddef.h>
#include <stdint.h>

#define SWQOL_UI_QUEUE_SERVICE_NAME "swqol.ui_queue"
#define SWQOL_UI_QUEUE_SERVICE_VERSION SW_SERVICE_VERSION(1, 0)

struct SwqolUiQueueService {
    uint32_t structSize;
    // Returns the most recently seen UI manager pointer, or 0 if not seen yet.
    uintptr_t (*getUiManager)(void);
    // Allocates a 0x10-byte event with the game's operator new, writes {vtable, payload},
    // and enqueues it onto ui_manager + queue_ofs. Returns false if UI manager is 0 or
    // allocation failed.
    bool (*sendEvent)(uintptr_t vtable, uint64_t payload);
};
