// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/editor_show_hidden.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_patch1;
static swqol::PatchSite g_patch2;

static void ApplyAll(const SwModHost* host, bool enabled) {
    g_patch1.SetApplied(host, enabled, "hidden_check_1");
    g_patch2.SetApplied(host, enabled, "hidden_check_2");
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key || strcmp(key, "show_hidden_components") != 0) return;
    ApplyAll(owner, value != 0.0);
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kPat1[] = {
        0x48, 0xA9, 0x00, 0x00, 0x00, 0x20, // TEST RAX, 0x20000000
        0x77, 0x67                          // JA
    };
    static const uint8_t kMask1[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF
    };

    static const uint8_t kPat2[] = {
        0x48, 0x8B, 0x86, 0xB8, 0x02, 0x00, 0x00, // MOV RAX, [RSI + 0x2B8]
        0x48, 0xA9, 0x00, 0x00, 0x00, 0x20        // TEST RAX, 0x20000000
    };
    static const uint8_t kMask2[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* addr1 = swqol::FindSig(host, kPat1, kMask1, "hidden_check_1");
    uint8_t* addr2 = swqol::FindSig(host, kPat2, kMask2, "hidden_check_2");
    if (!addr1 || !addr2) return false;

    static const uint8_t kNop2[] = { 0x90, 0x90 };
    static const uint8_t kZero4[] = { 0x00, 0x00, 0x00, 0x00 };
    if (!g_patch1.Capture(host, addr1 + (sizeof(kPat1) - 2), kNop2, sizeof(kNop2), "hidden_check_1")) return false;
    if (!g_patch2.Capture(host, addr2 + (sizeof(kPat2) - 4), kZero4, sizeof(kZero4), "hidden_check_2")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "show_hidden_components",
            "Show Hidden Components (reload save)",
            "Forces the editor to show components flagged as hidden. Reload your save to apply.",
            true),
    };
    if (host->api->settings->registerPage(host, "Show Hidden Components", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool enabled = true;
    host->api->settings->getBool(host, "show_hidden_components", &enabled);
    ApplyAll(host, enabled);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_patch1.Restore(g_host, "hidden_check_1");
        g_patch2.Restore(g_host, "hidden_check_2");
    }
    g_page = 0;
    g_host = nullptr;
}
