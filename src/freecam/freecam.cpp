// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
#include "swqol_common.h"

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_returnPatch;
static swqol::PatchSite g_noTeleportPatch;

static void ApplyAll(const SwModHost* host, bool enabled) {
    g_returnPatch.SetApplied(host, enabled, "noclip_return");
    g_noTeleportPatch.SetApplied(host, enabled, "noclip_no_teleport");
}

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key || strcmp(key, "freecam") != 0) return;
    ApplyAll(owner, value != 0.0);
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    g_host = host;

    static const uint8_t kReturnPat[] = {
        0x41, 0x0F, 0xB6, 0x44, 0x24, 0x08,             // MOVZX EAX, byte ptr [R12 + 8]
        0x41, 0x88, 0x87, 0x00, 0x00, 0x00, 0x00,       // MOV   byte ptr [R15 + ..], AL
        0x84, 0xC0,                                     // TEST  AL, AL
        0x74, 0x00,                                     // JZ    <noclip OFF path>
        0x49, 0x8B, 0x07,                               // MOV   RAX, [R15]
        0x48, 0x8B, 0x88, 0x00, 0x00, 0x00, 0x00,       // MOV   RCX, [RAX + ..]
        0x48, 0x85, 0xC9,                               // TEST  RCX, RCX
        0x0F, 0x84, 0x00, 0x00, 0x00, 0x00,             // JZ    <done>
        0x83, 0x39, 0x04,                               // CMP   dword ptr [RCX], 4
        0x0F, 0x85, 0x00, 0x00, 0x00, 0x00              // JNZ   <done>
    };
    static const uint8_t kReturnMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF,
        0xFF, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00
    };

    static const uint8_t kNoTeleportPat[] = {
        0xF2, 0x0F, 0x11, 0x70, 0x10,                   // MOVSD    [RAX + 0x10], XMM6
        0x66, 0x0F, 0x15, 0xF6,                         // UNPCKHPD XMM6, XMM6
        0xF2, 0x0F, 0x11, 0x70, 0x18,                   // MOVSD    [RAX + 0x18], XMM6
        0xF2, 0x0F, 0x11, 0x78, 0x20,                   // MOVSD    [RAX + 0x20], XMM7
        0x48, 0x8B, 0xD0,                               // MOV      RDX, RAX
        0x48, 0x8D, 0x8E, 0x40, 0x03, 0x00, 0x00,       // LEA      RCX, [RSI + 0x340]
        0xE8, 0x00, 0x00, 0x00, 0x00,                   // CALL     enqueue
        0xE9, 0x00, 0x00, 0x00, 0x00                    // JMP      <done>
    };
    static const uint8_t kNoTeleportMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0x00, 0x00, 0x00, 0x00
    };

    uint8_t* returnAddr = swqol::FindSig(host, kReturnPat, kReturnMask, "noclip_return");
    uint8_t* noTpAddr = swqol::FindSig(host, kNoTeleportPat, kNoTeleportMask, "noclip_no_teleport");
    if (!returnAddr || !noTpAddr) return false;

    static const uint8_t kNop2[] = { 0x90, 0x90 };
    static const uint8_t kNop5[] = { 0x0F, 0x1F, 0x44, 0x00, 0x00 };
    if (!g_returnPatch.Capture(host, returnAddr + 15, kNop2, sizeof(kNop2), "noclip_return")) return false;
    if (!g_noTeleportPatch.Capture(host, noTpAddr + 29, kNop5, sizeof(kNop5), "noclip_no_teleport")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle(
            "freecam",
            "Freecam",
            "Fly the camera without moving or resetting your character. Turning noclip off returns you to your start position. Experimental.",
            false),
    };
    if (host->api->settings->registerPage(host, "Freecam", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool enabled = false;
    host->api->settings->getBool(host, "freecam", &enabled);
    ApplyAll(host, enabled);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_returnPatch.Restore(g_host, "noclip_return");
        g_noTeleportPatch.Restore(g_host, "noclip_no_teleport");
    }
    g_page = 0;
    g_host = nullptr;
}
