// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/microcontroller_size.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

#include <atomic>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static SwHandle g_hook = 0;

using EditorUpdateFn = void(__fastcall*)(uint8_t*, size_t, size_t, size_t);
static EditorUpdateFn g_origUpdate = nullptr;

static std::atomic<bool> g_unlocked{false};
static std::atomic<int32_t> g_minSize{1};
static std::atomic<int32_t> g_maxSize{6};
static std::atomic<uintptr_t> g_widthSlider{0};
static std::atomic<uintptr_t> g_lengthSlider{0};

static uintptr_t SliderPtr(uintptr_t o, size_t widgetOff) {
    const uintptr_t widget = *reinterpret_cast<const uintptr_t*>(o + widgetOff);
    if (!widget) return 0;
    return *reinterpret_cast<const uintptr_t*>(widget + 0x90);
}

static void SetBounds(uintptr_t slider, float minV, float maxV) {
    if (!slider) return;
    *reinterpret_cast<float*>(slider + 0x68) = minV;
    *reinterpret_cast<float*>(slider + 0x6C) = maxV;
}

static int32_t ClampInt(double v, int32_t lo, int32_t hi) {
    int32_t iv = static_cast<int32_t>(v + (v >= 0 ? 0.5 : -0.5));
    if (iv < lo) iv = lo;
    if (iv > hi) iv = hi;
    return iv;
}

static void __fastcall EditorUpdateHook(uint8_t* self, size_t a, size_t b, size_t c) {
    if (self) {
        const uintptr_t mc = *reinterpret_cast<const uintptr_t*>(self + 0xB8);
        const uintptr_t o = *reinterpret_cast<const uintptr_t*>(self + 0x98);
        if (mc && o) {
            const uintptr_t w = SliderPtr(o, 0x98);
            const uintptr_t l = SliderPtr(o, 0xA0);
            g_widthSlider.store(w, std::memory_order_relaxed);
            g_lengthSlider.store(l, std::memory_order_relaxed);

            int32_t minV = 1, baseMax = 6;
            if (g_unlocked.load(std::memory_order_relaxed)) {
                minV = g_minSize.load(std::memory_order_relaxed);
                baseMax = g_maxSize.load(std::memory_order_relaxed);
            }

            int32_t curW = *reinterpret_cast<const int32_t*>(mc + 0x40);
            int32_t curL = *reinterpret_cast<const int32_t*>(mc + 0x44);
            if (curW < 1) curW = 1; else if (curW > 4096) curW = 4096;
            if (curL < 1) curL = 1; else if (curL > 4096) curL = 4096;

            const int32_t maxW = (baseMax > curW) ? baseMax : curW;
            const int32_t maxL = (baseMax > curL) ? baseMax : curL;
            SetBounds(w, static_cast<float>(minV), static_cast<float>(maxW));
            SetBounds(l, static_cast<float>(minV), static_cast<float>(maxL));
        }
    }
    if (g_origUpdate) g_origUpdate(self, a, b, c);
}

static void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "unlock_microcontroller_size") == 0) {
        g_unlocked.store(value != 0.0, std::memory_order_relaxed);
    } else if (strcmp(key, "min_size") == 0) {
        g_minSize.store(ClampInt(value, 1, 16), std::memory_order_relaxed);
    } else if (strcmp(key, "max_size") == 0) {
        g_maxSize.store(ClampInt(value, 1, 64), std::memory_order_relaxed);
    }
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasHookInline(host)) return false;
    g_host = host;

    static const uint8_t kPat[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08,       // MOV  [RSP+8], RBX
        0x48, 0x89, 0x74, 0x24, 0x10,       // MOV  [RSP+10], RSI
        0x48, 0x89, 0x7C, 0x24, 0x18,       // MOV  [RSP+18], RDI
        0x55, 0x41, 0x54, 0x41, 0x55,       // PUSH RBP, R12, R13
        0x41, 0x56, 0x41, 0x57,             // PUSH R14, R15
        0x48, 0x8B, 0xEC,                   // MOV  RBP, RSP
        0x48, 0x83, 0xEC, 0x00,             // SUB  RSP, <frame>
        0x4C, 0x8B, 0xF1,                   // MOV  R14, RCX
        0x33, 0xFF,                         // XOR  EDI, EDI
        0x89, 0x7D, 0x00,                   // MOV  [RBP-?], EDI
        0x48, 0x39, 0xB9, 0xB8, 0x00, 0x00, 0x00 // CMP [RCX+..B8], RDI
    };
    static const uint8_t kMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00
    };

    uint8_t* addr = swqol::FindSig(host, kPat, kMask, "mc_editor_update");
    if (!addr) return false;

    uint8_t prologue[15] = {};
    if (host->api->native->readMemory(host, addr, prologue, sizeof(prologue)) != SW_OK) return false;

    void* tramp = nullptr;
    const SwResult hr = host->api->native->hookInline(
        host, addr, reinterpret_cast<void*>(&EditorUpdateHook),
        prologue, sizeof(prologue), &tramp, &g_hook);
    if (hr != SW_OK || !tramp) {
        swqol::Logf(host, "hookInline failed (result=%d)", static_cast<int>(hr));
        return false;
    }
    g_origUpdate = reinterpret_cast<EditorUpdateFn>(tramp);

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("unlock_microcontroller_size", "Unlock Microcontroller Size",
                          "Raises width/length size slider range in the microcontroller editor (vanilla 1..6).", false),
        swqol::MakeStepper("min_size", "MC Min Size",
                           "Minimum width/length slider value.", 1.0, 16.0, 1.0, 1.0),
        swqol::MakeStepper("max_size", "MC Max Size",
                           "Maximum width/length slider value.", 1.0, 64.0, 1.0, 6.0),
    };
    if (host->api->settings->registerPage(host, "Microcontroller Size", descs, 3,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool unlocked = false;
    double minV = 1.0, maxV = 6.0;
    host->api->settings->getBool(host, "unlock_microcontroller_size", &unlocked);
    host->api->settings->getNumber(host, "min_size", &minV);
    host->api->settings->getNumber(host, "max_size", &maxV);
    g_unlocked.store(unlocked, std::memory_order_relaxed);
    g_minSize.store(ClampInt(minV, 1, 16), std::memory_order_relaxed);
    g_maxSize.store(ClampInt(maxV, 1, 64), std::memory_order_relaxed);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    g_unlocked.store(false, std::memory_order_relaxed);
    SetBounds(g_widthSlider.load(std::memory_order_relaxed), 1.0f, 6.0f);
    SetBounds(g_lengthSlider.load(std::memory_order_relaxed), 1.0f, 6.0f);
    if (g_host && g_hook) {
        g_host->api->native->hookRestore(g_host, g_hook);
    }
    g_hook = 0;
    g_origUpdate = nullptr;
    g_page = 0;
    g_host = nullptr;
}
