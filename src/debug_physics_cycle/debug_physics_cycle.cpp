// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_patch;

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key || strcmp(key, "debug_physics_cycle") != 0) return;
    g_patch.SetApplied(owner, value != 0.0, "debug_physics_cycle");
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0x83, 0xFE, 0x62,                               // CMP  ESI, 0x62
        0x75, 0x00,                                     // JNZ
        0x83, 0xFB, 0x01,                               // CMP  EBX, 1
        0x0F, 0x94, 0xC0,                               // SETE AL
        0x88, 0x87, 0x00, 0x00, 0x00, 0x00,             // MOV  [RDI + state flag], AL
        0xE9, 0x00, 0x00, 0x00, 0x00,                   // JMP
        0x83, 0xFE, 0x31,                               // CMP  ESI, 0x31 (F2)
        0x0F, 0x85, 0x00, 0x00, 0x00, 0x00,             // JNZ
        0x83, 0xFB, 0x01,                               // CMP  EBX, 1
        0x0F, 0x85, 0x00, 0x00, 0x00, 0x00,             // JNZ
        0x45, 0x33, 0xE4,                               // XOR  R12D, R12D
        0x41, 0x8B, 0xDC,                               // MOV  EBX, R12D
        0x44, 0x39, 0xA7, 0x00, 0x00, 0x00, 0x00,       // CMP  [RDI + state], R12D
        0x0F, 0x94, 0xC3,                               // SETE BL
        0x89, 0x9F, 0x00, 0x00, 0x00, 0x00              // MOV  [RDI + state], EBX
    };
    static const uint8_t kMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00
    };

    uint8_t* addr = swqol::FindSig(host, kPat, kMask, "debug_physics_cycle");
    if (!addr) return false;

    uint8_t stateDisp[4] = {};
    if (host->api->native->readMemory(host, addr + 49, stateDisp, sizeof(stateDisp)) != SW_OK) {
        swqol::Logf(host, "failed to read state disp32");
        return false;
    }

    const bool knownDisp =
        (stateDisp[0] == 0x50 && stateDisp[1] == 0x3B && stateDisp[2] == 0x00 && stateDisp[3] == 0x00) ||
        (stateDisp[0] == 0x60 && stateDisp[1] == 0x3B && stateDisp[2] == 0x00 && stateDisp[3] == 0x00);
    if (!knownDisp) {
        swqol::Logf(host, "unexpected F2 overlay state offset: %02X %02X %02X %02X",
                    stateDisp[0], stateDisp[1], stateDisp[2], stateDisp[3]);
        return false;
    }

    // state = (state + 1) & 3  (leaves R12D zeroed)
    const uint8_t patchBytes[19] = {
        0x8B, 0x9F, stateDisp[0], stateDisp[1], stateDisp[2], stateDisp[3], // MOV EBX, [RDI + state]
        0xFF, 0xC3,                                                         // INC EBX
        0x83, 0xE3, 0x03,                                                   // AND EBX, 3
        0x89, 0x9F, stateDisp[0], stateDisp[1], stateDisp[2], stateDisp[3], // MOV [RDI + state], EBX
        0x90, 0x90                                                          // NOP padding
    };
    if (!g_patch.Capture(host, addr + 43, patchBytes, sizeof(patchBytes), "debug_physics_cycle")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "debug_physics_cycle",
            "Full F2 Debug Overlay Cycle",
            "Restores F2 cycling through off, vehicle physics, buoyancy mesh, and buoyancy volume.",
            false),
    };
    if (host->api->settings->registerPage(host, "Debug Physics Cycle", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool enabled = false;
    host->api->settings->getBool(host, "debug_physics_cycle", &enabled);
    g_patch.SetApplied(host, enabled, "debug_physics_cycle");

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_patch.Restore(g_host, "debug_physics_cycle");
    }
    g_page = 0;
    g_host = nullptr;
}
