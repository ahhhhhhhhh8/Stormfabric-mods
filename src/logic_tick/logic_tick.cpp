// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_patch;
static bool g_enabled = false;
static uint8_t g_intervalMs = 16;

static uint8_t ClampInterval(double value) {
    if (value < 1.0) value = 1.0;
    if (value > 127.0) value = 127.0;
    return static_cast<uint8_t>(value + 0.5);
}

static void Apply(const SwModHost* host) {
    if (g_enabled) {
        g_patch.UpdateAndApply(host, &g_intervalMs, 1, "logic_tick_interval");
    } else {
        g_patch.SetApplied(host, false, "logic_tick_interval");
    }
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "logic_tick_enabled") == 0) {
        g_enabled = (value != 0.0);
        Apply(owner);
    } else if (strcmp(key, "logic_tick_interval_ms") == 0) {
        g_intervalMs = ClampInterval(value);
        Apply(owner);
    }
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0xE8, 0x00, 0x00, 0x00, 0x00,       // CALL get_time_ms
        0x2B, 0xC6,                         // SUB  EAX, ESI
        0x83, 0xF8, 0x10,                   // CMP  EAX, 0x10
        0x72, 0xF4,                         // JB   <wait again>
        0x48, 0x8B, 0x5C, 0x24, 0x58,       // MOV  RBX, [RSP + 0x58]
        0x48, 0x8B, 0x6C, 0x24, 0x60,       // MOV  RBP, [RSP + 0x60]
        0x48, 0x83, 0xC4, 0x30,             // ADD  RSP, 0x30
        0x41, 0x5E, 0x5F, 0x5E, 0xC3        // POP  R14, RDI, RSI; RET
    };
    static const uint8_t kMask[] = {
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* addr = swqol::FindSig(host, kPat, kMask, "logic_tick_interval");
    if (!addr) return false;

    const uint8_t vanillaMs = 16;
    if (!g_patch.Capture(host, addr + 9, &vanillaMs, 1, "logic_tick_interval")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "logic_tick_enabled",
            "Custom Logic Tick Rate",
            "Lets you change how fast the game's logic ticks. Experimental. Single-player only.",
            false),
        swqol::MakeStepper(
            "logic_tick_interval_ms",
            "Logic Tick Interval (ms)",
            "Minimum time between logic ticks. Vanilla is 16 ms (~62 ticks/s). Lower = faster, higher = slow motion.",
            1.0, 127.0, 1.0, 16.0),
    };
    if (host->api->settings->registerPage(host, "Logic Tick Rate", descs, 2,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    double interval = 16.0;
    host->api->settings->getBool(host, "logic_tick_enabled", &g_enabled);
    host->api->settings->getNumber(host, "logic_tick_interval_ms", &interval);
    g_intervalMs = ClampInterval(interval);
    Apply(host);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_patch.Restore(g_host, "logic_tick_interval");
    }
    g_page = 0;
    g_host = nullptr;
}
