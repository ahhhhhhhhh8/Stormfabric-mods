// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

#include <windows.h>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_patchA;
static swqol::PatchSite g_patchB;
static volatile float* g_factorPtr = nullptr;

static float ClampFactor(double v) {
    if (v < 1.0) v = 1.0;
    if (v > 1000.0) v = 1000.0;
    return static_cast<float>(v);
}

static bool BuildStub(uint8_t* dst, const uint8_t orig[5], uint8_t modrm, uintptr_t factorAddr) {
    memcpy(dst, orig, 5);
    dst[5] = 0xF3;
    dst[6] = 0x0F;
    dst[7] = 0x59;
    dst[8] = modrm;
    int32_t disp = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(dst + 13), factorAddr, &disp)) return false;
    memcpy(dst + 9, &disp, 4);
    dst[13] = 0xC3;
    return true;
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "slider_multiplier") == 0) {
        const bool on = (value != 0.0);
        g_patchA.SetApplied(owner, on, "slider_clamp");
        g_patchB.SetApplied(owner, on, "slider_lerp");
    } else if (strcmp(key, "slider_multiplier_factor") == 0) {
        if (g_factorPtr) *g_factorPtr = ClampFactor(value);
    }
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasCodeAllocNear(host)) return false;
    g_host = host;

    static const uint8_t kPatA[] = {
        0x0F, 0x2F, 0xD3,                   // COMISS XMM2, XMM3
        0xF3, 0x0F, 0x10, 0x43, 0x6C,       // MOVSS  XMM0, [RBX + 0x6C]
        0x77, 0x03                          // JA     +3
    };
    static const uint8_t kMaskA[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF
    };

    static const uint8_t kPatB[] = {
        0x0F, 0x29, 0x7C, 0x24, 0x30,       // MOVAPS [RSP + 0x30], XMM7
        0xF3, 0x0F, 0x10, 0x79, 0x6C,       // MOVSS  XMM7, [RCX + 0x6C]
        0x0F, 0x28, 0xCF                    // MOVAPS XMM1, XMM7
    };
    static const uint8_t kMaskB[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF
    };

    uint8_t* addrA = swqol::FindSig(host, kPatA, kMaskA, "slider_clamp");
    uint8_t* addrB = swqol::FindSig(host, kPatB, kMaskB, "slider_lerp");
    if (!addrA || !addrB) return false;

    uint8_t* siteA = addrA + 3;
    uint8_t* siteB = addrB + 5;

    static const uint8_t kOrigA[5] = { 0xF3, 0x0F, 0x10, 0x43, 0x6C };
    static const uint8_t kOrigB[5] = { 0xF3, 0x0F, 0x10, 0x79, 0x6C };

    void* block = host->api->native->codeAllocNear(host, siteA, 0x1000);
    if (!block) {
        swqol::Logf(host, "codeAllocNear failed");
        return false;
    }

    auto* base = static_cast<uint8_t*>(block);
    g_factorPtr = reinterpret_cast<volatile float*>(base + 0x00);
    *g_factorPtr = 10.0f;

    uint8_t* stubA = base + 0x10;
    uint8_t* stubB = base + 0x30;
    const uintptr_t factorAddr = reinterpret_cast<uintptr_t>(base + 0x00);
    if (!BuildStub(stubA, kOrigA, 0x05, factorAddr) ||
        !BuildStub(stubB, kOrigB, 0x3D, factorAddr)) {
        swqol::Logf(host, "stub build out of range");
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), base, 0x1000);

    int32_t relA = 0, relB = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(siteA + 5), reinterpret_cast<uintptr_t>(stubA), &relA) ||
        !swqol::CalcRel32(reinterpret_cast<uintptr_t>(siteB + 5), reinterpret_cast<uintptr_t>(stubB), &relB)) {
        swqol::Logf(host, "site out of rel32 range of stub");
        return false;
    }

    uint8_t callA[5] = { 0xE8 };
    uint8_t callB[5] = { 0xE8 };
    memcpy(callA + 1, &relA, 4);
    memcpy(callB + 1, &relB, 4);

    if (!g_patchA.Capture(host, siteA, callA, 5, "slider_clamp")) return false;
    if (!g_patchB.Capture(host, siteB, callB, 5, "slider_lerp")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("slider_multiplier", "Slider Max Multiplier",
                          "Multiplies the maximum of standard in-game sliders by the factor below.", false),
        swqol::MakeSlider("slider_multiplier_factor", "Slider Max Factor",
                          "Multiplier applied when enabled (1..1000).", 1.0, 1000.0, 1.0, 10.0),
    };
    if (host->api->settings->registerPage(host, "Slider Multiplier", descs, 2,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool enabled = false;
    double factor = 10.0;
    host->api->settings->getBool(host, "slider_multiplier", &enabled);
    host->api->settings->getNumber(host, "slider_multiplier_factor", &factor);
    *g_factorPtr = ClampFactor(factor);
    g_patchA.SetApplied(host, enabled, "slider_clamp");
    g_patchB.SetApplied(host, enabled, "slider_lerp");

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_patchA.Restore(g_host, "slider_clamp");
        g_patchB.Restore(g_host, "slider_lerp");
    }
    g_factorPtr = nullptr;
    g_page = 0;
    g_host = nullptr;
}
