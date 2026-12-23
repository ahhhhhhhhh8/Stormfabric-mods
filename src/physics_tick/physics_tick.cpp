// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

#include <math.h>

static const float kBaseTps = 60.0f;

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_divisorPatch;
static swqol::PatchSite g_branchPatch;
static swqol::PatchSite g_fixedStepPatch;

static volatile float* g_divisorPtr = nullptr;
static volatile float* g_fixedStepPtr = nullptr;

static bool g_enabled = false;
static float g_speedPct = 100.0f;
static float g_rateHz = 60.0f;

static float ClampRange(double v, int lo, int hi) {
    int iv = static_cast<int>(v + (v >= 0.0 ? 0.5 : -0.5));
    if (iv < lo) iv = lo;
    if (iv > hi) iv = hi;
    return static_cast<float>(iv);
}

static void Apply(const SwModHost* host) {
    if (g_divisorPtr) *g_divisorPtr = kBaseTps * 100.0f / g_speedPct;
    if (g_fixedStepPtr) *g_fixedStepPtr = 1.0f / g_rateHz;
    g_divisorPatch.SetApplied(host, g_enabled, "physics_divisor");
    g_branchPatch.SetApplied(host, g_enabled, "physics_branch");
    g_fixedStepPatch.SetApplied(host, g_enabled, "physics_fixed_step");
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "physics_tick_enabled") == 0) {
        g_enabled = (value != 0.0);
    } else if (strcmp(key, "physics_speed_pct") == 0) {
        g_speedPct = ClampRange(value, 1, 255);
    } else if (strcmp(key, "physics_step_rate_hz") == 0) {
        g_rateHz = ClampRange(value, 1, 255);
    }
    Apply(owner);
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasCodeAllocNear(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0x8B, 0x83, 0xD0, 0x00, 0x00, 0x00,             // MOV      EAX, [RBX + 0xD0]
        0xF3, 0x0F, 0x5E, 0x83, 0xB8, 0x00, 0x00, 0x00, // DIVSS    XMM0, [RBX + 0xB8]
        0xF3, 0x48, 0x0F, 0x2A, 0xC8,                   // CVTSI2SS XMM1, RAX
        0xF3, 0x0F, 0x5E, 0x0D, 0x00, 0x00, 0x00, 0x00, // DIVSS    XMM1, [60.0f]
        0x75, 0x08,                                     // JNZ      +8
        0xF3, 0x0F, 0x10, 0x05, 0x00, 0x00, 0x00, 0x00, // MOVSS    XMM0, [1/60f]
        0x48, 0x8B, 0x83, 0xC0, 0x00, 0x00, 0x00,       // MOV      RAX, [RBX + 0xC0]
        0x41, 0xB8, 0xE8, 0x03, 0x00, 0x00,             // MOV      R8D, 1000
        0x0F, 0x5A, 0xD8                                // CVTPS2PD XMM3, XMM0
    };
    static const uint8_t kMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF
    };

    uint8_t* site = swqol::FindSig(host, kPat, kMask, "physics_step");
    if (!site) return false;

    uint8_t* divDispAt = site + 23;
    uint8_t* branchAt = site + 27;
    uint8_t* stepDispAt = site + 33;

    // Validate original constants (60.0f and 1/60f).
    int32_t origDivDisp = 0, origStepDisp = 0;
    if (host->api->native->readMemory(host, divDispAt, &origDivDisp, 4) != SW_OK ||
        host->api->native->readMemory(host, stepDispAt, &origStepDisp, 4) != SW_OK) {
        return false;
    }
    float origDiv = 0.0f, origStep = 0.0f;
    if (host->api->native->readMemory(host, divDispAt + 4 + origDivDisp, &origDiv, 4) != SW_OK ||
        host->api->native->readMemory(host, stepDispAt + 4 + origStepDisp, &origStep, 4) != SW_OK) {
        return false;
    }
    if (fabsf(origDiv - kBaseTps) > 0.001f || fabsf(origStep - (1.0f / kBaseTps)) > 0.0001f) {
        swqol::Logf(host, "unexpected physics constants: div=%f step=%f", origDiv, origStep);
        return false;
    }

    void* block = host->api->native->codeAllocNear(host, site, 0x1000);
    if (!block) {
        swqol::Logf(host, "codeAllocNear failed");
        return false;
    }
    auto* data = static_cast<uint8_t*>(block);
    g_divisorPtr = reinterpret_cast<volatile float*>(data + 0);
    g_fixedStepPtr = reinterpret_cast<volatile float*>(data + 4);
    *g_divisorPtr = kBaseTps;
    *g_fixedStepPtr = 1.0f / kBaseTps;

    int32_t newDivDisp = 0, newStepDisp = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(divDispAt + 4),
                          reinterpret_cast<uintptr_t>(data + 0), &newDivDisp) ||
        !swqol::CalcRel32(reinterpret_cast<uintptr_t>(stepDispAt + 4),
                          reinterpret_cast<uintptr_t>(data + 4), &newStepDisp)) {
        swqol::Logf(host, "physics data block out of rel32 range");
        return false;
    }

    static const uint8_t kNop2[] = { 0x90, 0x90 };
    if (!g_divisorPatch.Capture(host, divDispAt, &newDivDisp, 4, "physics_divisor")) return false;
    if (!g_branchPatch.Capture(host, branchAt, kNop2, 2, "physics_branch")) return false;
    if (!g_fixedStepPatch.Capture(host, stepDispAt, &newStepDisp, 4, "physics_fixed_step")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("physics_tick_enabled", "Custom Physics Rate",
                          "Lets you change physics speed and step rate. Experimental, single-player only.", false),
        swqol::MakeSlider("physics_speed_pct", "Physics Speed (%)",
                          "1..255 (100 = vanilla; higher = faster physics, lower = slow motion).", 1.0, 255.0, 1.0, 100.0),
        swqol::MakeSlider("physics_step_rate_hz", "Physics Step Rate (Hz)",
                          "1..255 (vanilla is 60 Hz). Overrides Physics Detail while enabled.", 1.0, 255.0, 1.0, 60.0),
    };
    if (host->api->settings->registerPage(host, "Physics Rate", descs, 3,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    double spd = 100.0, hz = 60.0;
    host->api->settings->getBool(host, "physics_tick_enabled", &g_enabled);
    host->api->settings->getNumber(host, "physics_speed_pct", &spd);
    host->api->settings->getNumber(host, "physics_step_rate_hz", &hz);
    g_speedPct = ClampRange(spd, 1, 255);
    g_rateHz = ClampRange(hz, 1, 255);
    Apply(host);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_divisorPatch.Restore(g_host, "physics_divisor");
        g_branchPatch.Restore(g_host, "physics_branch");
        g_fixedStepPatch.Restore(g_host, "physics_fixed_step");
    }
    g_divisorPtr = nullptr;
    g_fixedStepPtr = nullptr;
    g_page = 0;
    g_host = nullptr;
}
