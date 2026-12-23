// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/map_lag.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_sleepPatch;

static void ApplySleep(const SwModHost* host, double value) {
    if (value < 0.0) value = 0.0;
    if (value > 20.0) value = 20.0;
    const uint8_t ms = static_cast<uint8_t>(value + 0.5);
    g_sleepPatch.UpdateAndApply(host, &ms, 1, "map_sleep_ms");
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key || strcmp(key, "sleep_ms") != 0) return;
    ApplySleep(owner, value);
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0x74, 0x0B,                         // JZ (skip Sleep call)
        0xB9, 0x0A, 0x00, 0x00, 0x00,       // MOV ECX, 10
        0xFF, 0x15, 0x00, 0x00, 0x00, 0x00, // CALL [KERNEL32::Sleep]
        0x48                                // MOV ...
    };
    static const uint8_t kMask[] = {
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF
    };

    uint8_t* addr = swqol::FindSig(host, kPat, kMask, "map_sleep");
    if (!addr) return false;

    const uint8_t defaultMs = 0;
    if (!g_sleepPatch.Capture(host, addr + 3, &defaultMs, 1, "map_sleep_ms")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeSlider(
            "sleep_ms",
            "Map Sleep (ms)",
            "Artificial delay in map screen rendering (0 = fastest, 10 = vanilla).",
            0.0, 20.0, 1.0, 0.0),
    };
    if (host->api->settings->registerPage(host, "Map Lag Fix", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    double ms = 0.0;
    host->api->settings->getNumber(host, "sleep_ms", &ms);
    ApplySleep(host, ms);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_sleepPatch.Restore(g_host, "map_sleep_ms");
    }
    g_page = 0;
    g_host = nullptr;
}
