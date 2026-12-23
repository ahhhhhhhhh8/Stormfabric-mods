// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/fullscreen.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_noMinimizePatch;
static swqol::PatchSite g_noTopmostPatch;
static swqol::PatchSite g_borderlessPatch;

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    const bool on = (value != 0.0);
    if (strcmp(key, "disable_minimize_on_lost_focus") == 0) {
        g_noMinimizePatch.SetApplied(owner, on, "no_minimize");
        g_noTopmostPatch.SetApplied(owner, on, "no_topmost");
    } else if (strcmp(key, "force_borderless_fullscreen") == 0) {
        g_borderlessPatch.SetApplied(owner, on, "borderless");
    }
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kNoMinimizePat[] = {
        0x48, 0x8B, 0x8E, 0x48, 0x03, 0x00, 0x00, // MOV RCX, [RSI + 0x348]
        0xBA, 0x06, 0x00, 0x00, 0x00,             // MOV EDX, 0x6 (SW_MINIMIZE)
        0xFF, 0x15, 0x00, 0x00, 0x00, 0x00        // CALL [USER32::ShowWindow]
    };
    static const uint8_t kNoMinimizeMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00
    };

    static const uint8_t kNoTopmostPat[] = {
        0x8B, 0x00, 0xE0,                         // MOV param_1, [RBP + ..]
        0x48, 0xC7, 0x00, 0xFF, 0xFF, 0xFF, 0xFF  // MOV param_2, -1 (HWND_TOPMOST)
    };
    static const uint8_t kNoTopmostMask[] = {
        0xFF, 0x00, 0xFF,
        0xFF, 0xFF, 0x00, 0xFF, 0xFF, 0xFF, 0xFF
    };

    static const uint8_t kBorderlessPat[] = {
        0x00, 0x83, 0x00, 0x00, 0x00,             // CMP
        0x74, 0x00,                               // JZ
        0xBB, 0x00, 0x00, 0x00, 0x86              // MOV EBX, 0x86000000
    };
    static const uint8_t kBorderlessMask[] = {
        0x00, 0xFF, 0x00, 0x00, 0x00,
        0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* noMinAddr = swqol::FindSig(host, kNoMinimizePat, kNoMinimizeMask, "no_minimize");
    uint8_t* noTopAddr = swqol::FindSig(host, kNoTopmostPat, kNoTopmostMask, "no_topmost");
    uint8_t* borderAddr = swqol::FindSig(host, kBorderlessPat, kBorderlessMask, "borderless");
    if (!noMinAddr || !noTopAddr || !borderAddr) return false;

    static const uint8_t kNop6[] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
    static const uint8_t kNotTopmost[4] = { 0xFE, 0xFF, 0xFF, 0xFF }; // HWND_NOTOPMOST (-2)
    static const uint8_t kNoPopup[4] = { 0x00, 0x00, 0x00, 0x06 };    // 0x86000000 & ~WS_POPUP (0x80000000)

    if (!g_noMinimizePatch.Capture(host, noMinAddr + (sizeof(kNoMinimizePat) - 6), kNop6, sizeof(kNop6), "no_minimize")) return false;
    if (!g_noTopmostPatch.Capture(host, noTopAddr + (sizeof(kNoTopmostPat) - 4), kNotTopmost, sizeof(kNotTopmost), "no_topmost")) return false;
    if (!g_borderlessPatch.Capture(host, borderAddr + (sizeof(kBorderlessPat) - 4), kNoPopup, sizeof(kNoPopup), "borderless")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "disable_minimize_on_lost_focus",
            "Disable Minimize on Lost Focus",
            "Prevents minimizing when tabbing out in fullscreen. Toggle fullscreen off/on to clear topmost.",
            true),
        swqol::MakeToggle(
            "force_borderless_fullscreen",
            "Force Borderless Fullscreen",
            "Opens fullscreen as borderless instead of exclusive. Toggle fullscreen to update.",
            true),
    };
    if (host->api->settings->registerPage(host, "Fullscreen Tweaks", descs, 2,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool noMin = true;
    bool borderless = true;
    host->api->settings->getBool(host, "disable_minimize_on_lost_focus", &noMin);
    host->api->settings->getBool(host, "force_borderless_fullscreen", &borderless);
    g_noMinimizePatch.SetApplied(host, noMin, "no_minimize");
    g_noTopmostPatch.SetApplied(host, noMin, "no_topmost");
    g_borderlessPatch.SetApplied(host, borderless, "borderless");

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_noMinimizePatch.Restore(g_host, "no_minimize");
        g_noTopmostPatch.Restore(g_host, "no_topmost");
        g_borderlessPatch.Restore(g_host, "borderless");
    }
    g_page = 0;
    g_host = nullptr;
}
