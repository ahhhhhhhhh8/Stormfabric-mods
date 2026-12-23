// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

#include <windows.h>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;

static swqol::PatchSite g_spawnPatch;
static swqol::PatchSite g_rampPatch;
static swqol::PatchSite g_scalePatch;

static volatile float* g_factorPtr = nullptr;
static volatile float* g_scaleFactorPtr = nullptr;
static volatile float* g_rampPtr = nullptr;

static bool g_enabled = false;
static float g_magFactor = 5.0f;
static float g_rampFactor = 20.0f;
static float g_origRamp = 0.0f;

static float ClampFactor(double v) {
    if (v < 0.1) v = 0.1;
    if (v > 100.0) v = 100.0;
    return static_cast<float>(v);
}

static void ApplyValues() {
    if (!g_factorPtr || !g_scaleFactorPtr || !g_rampPtr) return;
    const float mag = g_enabled ? g_magFactor : 1.0f;
    const float ramp = g_enabled ? (g_origRamp * g_rampFactor) : g_origRamp;
    *g_factorPtr = mag;
    *g_scaleFactorPtr = mag;
    *g_rampPtr = ramp;
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "tsunami_magnitude") == 0) {
        g_enabled = (value != 0.0);
        g_spawnPatch.SetApplied(owner, g_enabled, "tsunami_spawn");
    } else if (strcmp(key, "tsunami_magnitude_factor") == 0) {
        g_magFactor = ClampFactor(value);
    } else if (strcmp(key, "tsunami_ramp_factor") == 0) {
        g_rampFactor = ClampFactor(value);
    }
    ApplyValues();
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasCodeAllocNear(host)) return false;
    g_host = host;

    static const uint8_t kSpawnPat[] = {
        0x66, 0x0F, 0x5A, 0xD8,                   // CVTPD2PS XMM3, XMM0
        0x48, 0x8B, 0x4F, 0x08,                   // MOV      RCX, [RDI + 8]
        0x48, 0x8B, 0x01,                         // MOV      RAX, [RCX]
        0x48, 0x8B, 0x17,                         // MOV      RDX, [RDI]
        0x48, 0x81, 0xC2, 0x80, 0x02, 0x00, 0x00, // ADD      RDX, 0x280
        0x4C, 0x8D, 0x45, 0xC7,                   // LEA      R8, [RBP - 0x39]
        0xFF, 0x90, 0xA8, 0x01, 0x00, 0x00        // CALL     [RAX + 0x1a8]
    };
    static const uint8_t kSpawnMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    static const uint8_t kRampPat[] = {
        0xF3, 0x0F, 0x10, 0x81, 0xC4, 0x3B, 0x0B, 0x00, // MOVSS   XMM0, [RCX + 0xb3bc4]
        0xF3, 0x0F, 0x10, 0x89, 0xC8, 0x3B, 0x0B, 0x00, // MOVSS   XMM1, [RCX + 0xb3bc8]
        0xF3, 0x0F, 0x58, 0x05, 0x00, 0x00, 0x00, 0x00, // ADDSS   XMM0, [rip -> ramp rate]
        0x0F, 0x28, 0xD1,                               // MOVAPS  XMM2, XMM1
        0xF3, 0x0F, 0x5D, 0xD0,                         // MINSS   XMM2, XMM0
        0x0F, 0x2E, 0xD1,                               // UCOMISS XMM2, XMM1
        0xF3, 0x0F, 0x11, 0x91, 0xC4, 0x3B, 0x0B, 0x00  // MOVSS   [RCX + 0xb3bc4], XMM2
    };
    static const uint8_t kRampMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* spawnSite = swqol::FindSig(host, kSpawnPat, kSpawnMask, "tsunami_spawn");
    uint8_t* rampSite = swqol::FindSig(host, kRampPat, kRampMask, "tsunami_ramp");
    if (!spawnSite || !rampSite) return false;

    uint8_t* patchAt = spawnSite + 4;
    uint8_t* rampDispAt = rampSite + 20;
    uint8_t* scaleLoadAt = rampSite + 8;

    int32_t origRampDisp = 0;
    if (host->api->native->readMemory(host, rampDispAt, &origRampDisp, 4) != SW_OK) return false;
    if (host->api->native->readMemory(host, rampDispAt + 4 + origRampDisp, &g_origRamp, 4) != SW_OK) return false;
    if (!(g_origRamp > 0.0001f && g_origRamp < 0.01f)) {
        swqol::Logf(host, "unexpected tsunami ramp rate constant: %f", g_origRamp);
        return false;
    }

    void* block = host->api->native->codeAllocNear(host, patchAt, 0x1000);
    if (!block) {
        swqol::Logf(host, "codeAllocNear failed");
        return false;
    }
    auto* base = static_cast<uint8_t*>(block);
    g_factorPtr = reinterpret_cast<volatile float*>(base + 0x00);
    g_rampPtr = reinterpret_cast<volatile float*>(base + 0x08);
    g_scaleFactorPtr = reinterpret_cast<volatile float*>(base + 0x30);
    *g_factorPtr = 1.0f;
    *g_scaleFactorPtr = 1.0f;
    *g_rampPtr = g_origRamp;

    // Stub 1: mov rcx,[rdi+8] ; mov rax,[rcx] ; mulss xmm3,[rip+factor] ; jmp returnTo
    uint8_t* stub1 = base + 0x10;
    uint8_t code1[20] = {
        0x48, 0x8B, 0x4F, 0x08,
        0x48, 0x8B, 0x01,
        0xF3, 0x0F, 0x59, 0x1D, 0, 0, 0, 0,
        0xE9, 0, 0, 0, 0
    };
    int32_t d1 = 0, r1 = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(stub1 + 15),
                          reinterpret_cast<uintptr_t>(base + 0x00), &d1) ||
        !swqol::CalcRel32(reinterpret_cast<uintptr_t>(stub1 + 20),
                          reinterpret_cast<uintptr_t>(patchAt + 7), &r1)) {
        return false;
    }
    memcpy(code1 + 11, &d1, 4);
    memcpy(code1 + 16, &r1, 4);
    memcpy(stub1, code1, sizeof(code1));

    // Stub 2: movss xmm1,[rcx+0xb3bc8] ; mulss xmm1,[rip+scale_factor] ; jmp returnTo
    uint8_t* stub2 = base + 0x40;
    uint8_t code2[21] = {
        0xF3, 0x0F, 0x10, 0x89, 0xC8, 0x3B, 0x0B, 0x00,
        0xF3, 0x0F, 0x59, 0x0D, 0, 0, 0, 0,
        0xE9, 0, 0, 0, 0
    };
    int32_t d2 = 0, r2 = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(stub2 + 16),
                          reinterpret_cast<uintptr_t>(base + 0x30), &d2) ||
        !swqol::CalcRel32(reinterpret_cast<uintptr_t>(stub2 + 21),
                          reinterpret_cast<uintptr_t>(scaleLoadAt + 8), &r2)) {
        return false;
    }
    memcpy(code2 + 12, &d2, 4);
    memcpy(code2 + 17, &r2, 4);
    memcpy(stub2, code2, sizeof(code2));

    FlushInstructionCache(GetCurrentProcess(), base, 0x1000);

    int32_t spawnJmp = 0, scaleJmp = 0, newRampDisp = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(patchAt + 5), reinterpret_cast<uintptr_t>(stub1), &spawnJmp) ||
        !swqol::CalcRel32(reinterpret_cast<uintptr_t>(scaleLoadAt + 5), reinterpret_cast<uintptr_t>(stub2), &scaleJmp) ||
        !swqol::CalcRel32(reinterpret_cast<uintptr_t>(rampDispAt + 4), reinterpret_cast<uintptr_t>(base + 0x08), &newRampDisp)) {
        swqol::Logf(host, "tsunami stub out of rel32 range");
        return false;
    }

    uint8_t spawnPatchBytes[7] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90 };
    memcpy(spawnPatchBytes + 1, &spawnJmp, 4);

    uint8_t scalePatchBytes[8] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90 };
    memcpy(scalePatchBytes + 1, &scaleJmp, 4);

    if (!g_spawnPatch.Capture(host, patchAt, spawnPatchBytes, 7, "tsunami_spawn")) return false;
    if (!g_rampPatch.Capture(host, rampDispAt, &newRampDisp, 4, "tsunami_ramp")) return false;
    if (!g_scalePatch.Capture(host, scaleLoadAt, scalePatchBytes, 8, "tsunami_scale")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("tsunami_magnitude", "Tsunami Magnitude Multiplier",
                          "Multiplies the magnitude and ramp cap of tsunamis started via spawnTsunami. Experimental.", false),
        swqol::MakeSlider("tsunami_magnitude_factor", "Tsunami Magnitude Factor",
                          "Multiplier for magnitude and scale cap (0.1..100).", 0.1, 100.0, 0.5, 5.0),
        swqol::MakeSlider("tsunami_ramp_factor", "Tsunami Ramp Speed Factor",
                          "How much faster tsunamis ramp up (1.0 = vanilla).", 0.1, 100.0, 0.5, 20.0),
    };
    if (host->api->settings->registerPage(host, "Tsunami Magnitude", descs, 3,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    double magV = 5.0, rampV = 20.0;
    host->api->settings->getBool(host, "tsunami_magnitude", &g_enabled);
    host->api->settings->getNumber(host, "tsunami_magnitude_factor", &magV);
    host->api->settings->getNumber(host, "tsunami_ramp_factor", &rampV);
    g_magFactor = ClampFactor(magV);
    g_rampFactor = ClampFactor(rampV);
    ApplyValues();

    g_rampPatch.SetApplied(host, true, "tsunami_ramp");
    g_scalePatch.SetApplied(host, true, "tsunami_scale");
    g_spawnPatch.SetApplied(host, g_enabled, "tsunami_spawn");

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    g_enabled = false;
    ApplyValues();
    if (g_host) {
        g_spawnPatch.Restore(g_host, "tsunami_spawn");
        // Keep ramp/scale reading vanilla values in case a thread is still inside the stub.
    }
    g_page = 0;
    g_host = nullptr;
}
