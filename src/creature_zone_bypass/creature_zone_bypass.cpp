// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

#include <windows.h>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_patches[4];

static void ApplyAll(const SwModHost* host, bool enabled) {
    for (int i = 0; i < 4; ++i) {
        g_patches[i].SetApplied(host, enabled, "creature_zone_bypass");
    }
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key || strcmp(key, "creature_zone_bypass") != 0) return;
    ApplyAll(owner, value != 0.0);
}

static bool BuildPositionStub(uint8_t* dst, uintptr_t returnTo) {
    size_t len = 0;
    const uint32_t pairs[3][2] = {
        { 0xA70, 0x110 },
        { 0xA78, 0x118 },
        { 0xA80, 0x120 },
    };
    for (int i = 0; i < 3; ++i) {
        // movsd xmm0, [r15 + src]
        dst[len++] = 0xF2; dst[len++] = 0x41; dst[len++] = 0x0F; dst[len++] = 0x10; dst[len++] = 0x87;
        memcpy(dst + len, &pairs[i][0], 4); len += 4;
        // movsd [rbp + dst], xmm0
        dst[len++] = 0xF2; dst[len++] = 0x0F; dst[len++] = 0x11; dst[len++] = 0x85;
        memcpy(dst + len, &pairs[i][1], 4); len += 4;
    }
    int32_t rel = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(dst + len + 5), returnTo, &rel)) return false;
    dst[len++] = 0xE9;
    memcpy(dst + len, &rel, 4);
    len += 4;
    FlushInstructionCache(GetCurrentProcess(), dst, len);
    return true;
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasFindSigAll(host) || !swqol::HasCodeAllocNear(host)) {
        return false;
    }
    g_host = host;

    static const uint8_t kCheckPat[] = {
        0x0F, 0x57, 0xD2,                   // XORPS XMM2, XMM2
        0x48, 0x8D, 0x55, 0x50,             // LEA   RDX, [RBP + 0x50]
        0x48, 0x8B, 0xCB,                   // MOV   RCX, RBX
        0xE8, 0x00, 0x00, 0x00, 0x00,       // CALL  <registry search>
        0x84, 0xC0,                         // TEST  AL, AL
        0x0F, 0x84, 0x00, 0x00, 0x00, 0x00  // JZ    <fail>
    };
    static const uint8_t kCheckMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00
    };

    static const uint8_t kPosPat[] = {
        0xF2, 0x0F, 0x11, 0x8D, 0x10, 0x01, 0x00, 0x00, // MOVSD [RBP+0x110], XMM1
        0xF2, 0x0F, 0x10, 0x05, 0x00, 0x00, 0x00, 0x00, // MOVSD XMM0, [rip -> 0.0]
        0xF2, 0x0F, 0x11, 0x85, 0x18, 0x01, 0x00, 0x00  // MOVSD [RBP+0x118], XMM0
    };
    static const uint8_t kPosMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* checkMatches[2] = {};
    uint8_t* posMatches[2] = {};
    const size_t checkCount = swqol::FindSigAll(host, kCheckPat, kCheckMask, SW_SCAN_EXEC, checkMatches, 2, "creature_check");
    const size_t posCount = swqol::FindSigAll(host, kPosPat, kPosMask, SW_SCAN_EXEC, posMatches, 2, "creature_pos");
    if (checkCount != 2 || checkMatches[0] >= checkMatches[1]) {
        swqol::Logf(host, "expected 2 ordered creature check sites, got %zu", checkCount);
        return false;
    }
    if (posCount != 2 || posMatches[0] >= posMatches[1]) {
        swqol::Logf(host, "expected 2 ordered creature position sites, got %zu", posCount);
        return false;
    }

    static const uint8_t kNop8[8] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
    const size_t kZWriteLen = 9;

    for (int i = 0; i < 2; ++i) {
        uint8_t* checkAt = checkMatches[i] + sizeof(kCheckPat) - 8;
        if (!g_patches[i * 2].Capture(host, checkAt, kNop8, sizeof(kNop8), "creature_check")) return false;

        uint8_t* zWriteAt = posMatches[i] + sizeof(kPosPat);
        void* block = host->api->native->codeAllocNear(host, zWriteAt, 0x1000);
        if (!block) {
            swqol::Logf(host, "codeAllocNear failed for creature stub %d", i);
            return false;
        }
        auto* stub = static_cast<uint8_t*>(block);
        if (!BuildPositionStub(stub, reinterpret_cast<uintptr_t>(zWriteAt + kZWriteLen))) return false;

        int32_t rel = 0;
        if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(zWriteAt + 5), reinterpret_cast<uintptr_t>(stub), &rel)) return false;

        uint8_t jmpPatch[kZWriteLen] = { 0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90 };
        memcpy(jmpPatch + 1, &rel, 4);
        if (!g_patches[i * 2 + 1].Capture(host, zWriteAt, jmpPatch, sizeof(jmpPatch), "creature_pos")) return false;
    }

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("creature_zone_bypass", "Megalodon/Kraken Spawn At You",
                          "Bypasses encounter zone checks and spawns megalodon/kraken at your exact position. Single-player only.", false),
    };
    if (host->api->settings->registerPage(host, "Creature Zone Bypass", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool enabled = false;
    host->api->settings->getBool(host, "creature_zone_bypass", &enabled);
    ApplyAll(host, enabled);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        for (int i = 0; i < 4; ++i) {
            g_patches[i].Restore(g_host, "creature_zone_bypass");
        }
    }
    g_page = 0;
    g_host = nullptr;
}
