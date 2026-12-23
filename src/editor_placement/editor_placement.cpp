// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/editor_placement.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_supportPatch;
static swqol::PatchSite g_mergePatch;

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "disable_placement_support_check") == 0) {
        g_supportPatch.SetApplied(owner, value != 0.0, "support_check");
    } else if (strcmp(key, "disable_merge_check") == 0) {
        g_mergePatch.SetApplied(owner, value != 0.0, "merge_check");
    }
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kOldSupportPat[] = {
        0x4C, 0x8B, 0xDC,
        0x49, 0x89, 0x5B, 0x10,
        0x49, 0x89, 0x6B, 0x18,
        0x56, 0x57,
        0x41, 0x54, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00
    };
    static const uint8_t kOldSupportMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    static const uint8_t kNewSupportPat[] = {
        0x48, 0x89, 0x5C, 0x24, 0x18,
        0x55, 0x56, 0x57,
        0x41, 0x56, 0x41, 0x57,
        0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00,
        0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x33, 0xC4
    };
    static const uint8_t kNewSupportMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF
    };

    static const uint8_t kMergePat[] = {
        0x48, 0x8B, 0xC4,
        0x4C, 0x89, 0x40, 0x18,
        0x48, 0x89, 0x50, 0x10,
        0x48, 0x89, 0x48, 0x08,
        0x55, 0x56, 0x57,
        0x41, 0x54,
        0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00
    };
    static const uint8_t kMergeMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* supportAddr = swqol::FindSig(host, kNewSupportPat, kNewSupportMask, "support_check_new");
    if (!supportAddr) {
        supportAddr = swqol::FindSig(host, kOldSupportPat, kOldSupportMask, "support_check_old");
    }
    uint8_t* mergeAddr = swqol::FindSig(host, kMergePat, kMergeMask, "merge_check");
    if (!supportAddr || !mergeAddr) return false;

    static const uint8_t kReturnTrue[] = { 0xB0, 0x01, 0xC3 }; // MOV AL, 1; RET
    if (!g_supportPatch.Capture(host, supportAddr, kReturnTrue, sizeof(kReturnTrue), "support_check")) return false;
    if (!g_mergePatch.Capture(host, mergeAddr, kReturnTrue, sizeof(kReturnTrue), "merge_check")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "disable_placement_support_check",
            "Disable Placement Support Check",
            "Allows placing parts (e.g. pipes) without requiring support on a side.",
            true),
        swqol::MakeToggle(
            "disable_merge_check",
            "Disable Merge Check",
            "Allows merging subgrids even when they are not touching.",
            true),
    };
    if (host->api->settings->registerPage(host, "Editor Placement", descs, 2,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool supportOn = true;
    bool mergeOn = true;
    host->api->settings->getBool(host, "disable_placement_support_check", &supportOn);
    host->api->settings->getBool(host, "disable_merge_check", &mergeOn);
    g_supportPatch.SetApplied(host, supportOn, "support_check");
    g_mergePatch.SetApplied(host, mergeOn, "merge_check");

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_supportPatch.Restore(g_host, "support_check");
        g_mergePatch.Restore(g_host, "merge_check");
    }
    g_page = 0;
    g_host = nullptr;
}
