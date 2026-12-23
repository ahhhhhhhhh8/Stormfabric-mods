// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/fast_loading_animations.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

#include <windows.h>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static swqol::PatchSite g_fadePatch;
static swqol::PatchSite g_skipFinishPatch;

static void OnSettingChanged(const SwModHost* owner, const char* key, double value, void*) {
    if (!key) return;
    const bool on = (value != 0.0);
    if (strcmp(key, "fast_main_menu_fade") == 0) {
        g_fadePatch.SetApplied(owner, on, "fast_main_menu_fade");
    } else if (strcmp(key, "skip_loading_finish_animation") == 0) {
        g_skipFinishPatch.SetApplied(owner, on, "skip_loading_finish_animation");
    }
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasCodeAllocNear(host)) return false;
    g_host = host;

    static const uint8_t kFadePat[] = {
        0x49, 0x8B, 0xD7,                         // MOV  RDX, R15
        0xFF, 0x90, 0xF0, 0x00, 0x00, 0x00,       // CALL qword ptr [RAX + 0xF0]
        0x41, 0xFF, 0x85, 0x00, 0x00, 0x00, 0x00  // INC  dword ptr [R13 + fade_cur]
    };
    static const uint8_t kFadeMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00
    };

    static const uint8_t kSkipPat[] = {
        0x0F, 0x2E, 0xC6, // UCOMISS XMM0, XMM6
        0x7A, 0x41,       // JP  +0x41
        0x75, 0x3F        // JNZ +0x3F
    };
    static const uint8_t kSkipMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF
    };

    uint8_t* fadeAddr = swqol::FindSig(host, kFadePat, kFadeMask, "fast_main_menu_fade");
    uint8_t* skipAddr = swqol::FindSig(host, kSkipPat, kSkipMask, "skip_loading_finish_animation");
    if (!fadeAddr || !skipAddr) return false;

    uint8_t fadeDisp[4] = {};
    if (host->api->native->readMemory(host, fadeAddr + 12, fadeDisp, 4) != SW_OK) return false;

    void* block = host->api->native->codeAllocNear(host, fadeAddr, 0x1000);
    if (!block) {
        swqol::Logf(host, "codeAllocNear failed for menu fade stub");
        return false;
    }

    auto* stub = static_cast<uint8_t*>(block);
    const uintptr_t returnTo = reinterpret_cast<uintptr_t>(fadeAddr + sizeof(kFadePat));

    // mov rdx, r15                  (3 bytes)
    // call qword ptr [rax + 0xf0]   (6 bytes)
    // add dword ptr [r13 + disp], 15 (8 bytes)
    // jmp returnTo                  (5 bytes)
    uint8_t code[22];
    code[0] = 0x49; code[1] = 0x8B; code[2] = 0xD7;
    code[3] = 0xFF; code[4] = 0x90; code[5] = 0xF0; code[6] = 0x00; code[7] = 0x00; code[8] = 0x00;
    code[9] = 0x41; code[10] = 0x83; code[11] = 0x85;
    memcpy(code + 12, fadeDisp, 4);
    code[16] = 15;
    int32_t backRel = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(stub + 22), returnTo, &backRel)) return false;
    code[17] = 0xE9;
    memcpy(code + 18, &backRel, 4);

    memcpy(stub, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), stub, sizeof(code));

    int32_t toStubRel = 0;
    if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(fadeAddr + 5),
                          reinterpret_cast<uintptr_t>(stub), &toStubRel)) return false;

    uint8_t fadePatchBytes[sizeof(kFadePat)];
    memset(fadePatchBytes, 0x90, sizeof(fadePatchBytes));
    fadePatchBytes[0] = 0xE9;
    memcpy(fadePatchBytes + 1, &toStubRel, 4);

    static const uint8_t kNop2[] = { 0x90, 0x90 };
    if (!g_fadePatch.Capture(host, fadeAddr, fadePatchBytes, sizeof(fadePatchBytes), "fast_main_menu_fade")) return false;
    if (!g_skipFinishPatch.Capture(host, skipAddr + 5, kNop2, sizeof(kNop2), "skip_loading_finish_animation")) return false;

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("fast_main_menu_fade", "Fast Main Menu Fade",
                          "Speeds up the main menu loading fade.", true),
        swqol::MakeToggle("skip_loading_finish_animation", "Skip Loading Finish Animation",
                          "Skips the animation of the progress bar going to 100%.", true),
    };
    if (host->api->settings->registerPage(host, "Fast Loading Animations", descs, 2,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool fadeOn = true, skipOn = true;
    host->api->settings->getBool(host, "fast_main_menu_fade", &fadeOn);
    host->api->settings->getBool(host, "skip_loading_finish_animation", &skipOn);
    g_fadePatch.SetApplied(host, fadeOn, "fast_main_menu_fade");
    g_skipFinishPatch.SetApplied(host, skipOn, "skip_loading_finish_animation");

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        g_fadePatch.Restore(g_host, "fast_main_menu_fade");
        g_skipFinishPatch.Restore(g_host, "skip_loading_finish_animation");
    }
    g_page = 0;
    g_host = nullptr;
}
