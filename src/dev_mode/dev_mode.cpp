// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/dev_mode.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_patch;

static void Apply(const SwModHost* host) {
    bool enabled = false;
    host->api->settings->getBool(host, "dev_mode", &enabled);
    g_patch.SetApplied(host, enabled, "dev_mode");
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key || strcmp(key, "dev_mode") != 0) return;
    g_patch.SetApplied(owner, value != 0.0, "dev_mode");
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0x48, 0x39, 0x34, 0xD0,             // CMP [RAX + RDX*8], RSI
        0x74, 0x00,                         // JZ
        0xFF, 0xC3,                         // INC EBX
        0xE9, 0x00, 0x00, 0x00, 0x00,       // JMP
        0xB0, 0x01                          // MOV AL, 1
    };
    static const uint8_t kMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0x00,
        0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF
    };

    uint8_t* addr = swqol::FindSig(host, kPat, kMask, "dev_mode");
    if (!addr) return false;

    const uint8_t patchByte = 0x75; // JZ -> JNZ
    if (!g_patch.Capture(host, addr + 4, &patchByte, 1, "dev_mode")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "dev_mode",
            "Dev Mode (reload main menu)",
            "Enables developer tools on the main menu. Open a save then quit to menu to reload.",
            false),
    };
    if (host->api->settings->registerPage(host, "Dev Mode", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    Apply(host);
    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_patch.Restore(g_host, "dev_mode");
    }
    g_page = 0;
    g_host = nullptr;
}
