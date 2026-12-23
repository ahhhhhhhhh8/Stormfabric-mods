// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/editor_camera_speed.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

#include <windows.h>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static SwHandle g_task = 0;
static swqol::PatchSite g_patch;
static volatile float* g_speedPtr = nullptr;

static float g_baseSpeed = 0.8f;
static float g_shiftMult = 3.0f;
static float g_ctrlMult = 0.2f;

static float ClampSpeed(double v) {
    if (v < 0.05) v = 0.05;
    if (v > 20.0) v = 20.0;
    return static_cast<float>(v);
}

static void UpdateSpeed(void*) {
    if (!g_speedPtr) return;
    float s = g_baseSpeed;
    const HWND fg = GetForegroundWindow();
    DWORD fgPid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fgPid);
    if (fgPid == GetCurrentProcessId()) {
        if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) s *= g_shiftMult;
        if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) s *= g_ctrlMult;
    }
    *g_speedPtr = s;
}

static void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "base_speed") == 0) {
        g_baseSpeed = ClampSpeed(value);
    } else if (strcmp(key, "shift_multiplier") == 0) {
        g_shiftMult = ClampSpeed(value);
    } else if (strcmp(key, "control_multiplier") == 0) {
        g_ctrlMult = ClampSpeed(value);
    }
    UpdateSpeed(nullptr);
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasCodeAllocNear(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0x80, 0xB9, 0x00, 0x00, 0x00, 0x00, 0x00,       // CMP byte ptr [RCX + shift_down], 0
        0x74, 0x0A,                                     // JZ +0xA
        0xF3, 0x0F, 0x10, 0x2D, 0x00, 0x00, 0x00, 0x00, // MOVSS XMM5, [rip -> 0.2f]
        0xEB, 0x08,                                     // JMP +0x8
        0xF3, 0x0F, 0x10, 0x2D, 0x00, 0x00, 0x00, 0x00  // MOVSS XMM5, [rip -> 1.0f]
    };
    static const uint8_t kMask[] = {
        0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00
    };

    uint8_t* addr = swqol::FindSig(host, kPat, kMask, "editor_camera_speed");
    if (!addr) return false;

    void* block = host->api->native->codeAllocNear(host, addr, 0x1000);
    if (!block) {
        swqol::Logf(host, "codeAllocNear failed (out of +/-2GB range)");
        return false;
    }

    int32_t disp = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(addr + 8),
                          reinterpret_cast<uintptr_t>(block), &disp)) {
        swqol::Logf(host, "allocated float out of RIP-relative range");
        return false;
    }

    g_speedPtr = static_cast<volatile float*>(block);
    *g_speedPtr = g_baseSpeed;

    uint8_t patch[sizeof(kPat)];
    memset(patch, 0x90, sizeof(patch));
    // MOVSS XMM5, dword ptr [rip + disp32]
    patch[0] = 0xF3;
    patch[1] = 0x0F;
    patch[2] = 0x10;
    patch[3] = 0x2D;
    memcpy(patch + 4, &disp, sizeof(disp));

    if (!g_patch.Capture(host, addr, patch, sizeof(patch), "editor_camera_speed")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeSlider("base_speed", "Camera Base Speed",
                          "Default: 0.8, vanilla: 1.0.", 0.1, 4.0, 0.1, 0.8),
        swqol::MakeSlider("shift_multiplier", "Camera Shift Multiplier",
                          "Default: 3.0, vanilla: 0.2.", 0.1, 4.0, 0.1, 3.0),
        swqol::MakeSlider("control_multiplier", "Camera Ctrl Multiplier",
                          "Default: 0.2, vanilla: 1.0.", 0.1, 4.0, 0.1, 0.2),
    };
    if (host->api->settings->registerPage(host, "Editor Camera Speed", descs, 3,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    double baseV = 0.8, shiftV = 3.0, ctrlV = 0.2;
    host->api->settings->getNumber(host, "base_speed", &baseV);
    host->api->settings->getNumber(host, "shift_multiplier", &shiftV);
    host->api->settings->getNumber(host, "control_multiplier", &ctrlV);
    g_baseSpeed = ClampSpeed(baseV);
    g_shiftMult = ClampSpeed(shiftV);
    g_ctrlMult = ClampSpeed(ctrlV);
    UpdateSpeed(nullptr);

    g_patch.SetApplied(host, true, "editor_camera_speed");

    if (host->api->runtime && host->api->runtime->schedule) {
        host->api->runtime->schedule(host, 0.0, 0.016, &UpdateSpeed, nullptr, &g_task);
    }

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        if (g_task && g_host->api->runtime && g_host->api->runtime->cancelTask) {
            g_host->api->runtime->cancelTask(g_host, g_task);
        }
        g_patch.Restore(g_host, "editor_camera_speed");
    }
    g_task = 0;
    g_speedPtr = nullptr;
    g_page = 0;
    g_host = nullptr;
}
