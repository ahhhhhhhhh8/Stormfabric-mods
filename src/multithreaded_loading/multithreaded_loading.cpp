// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/multithreaded_loading.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
#include "swqol_common.h"

#include <atomic>
#include <mutex>
#include <thread>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;
static SwHandle g_romHook = 0;
static SwHandle g_saveHook = 0;

using LoadRomFn = void(__fastcall*)(void*, void*, size_t, void*);
using LoadSaveFn = void(__fastcall*)(void*, void*, void*, void*, void*);

static LoadRomFn g_origLoadRom = nullptr;
static LoadSaveFn g_origLoadSave = nullptr;

static std::atomic<bool> g_enabled{false};
static std::mutex g_threadMutex;
static std::thread g_romThread;

static void JoinRomThread() {
    std::thread t;
    {
        std::lock_guard<std::mutex> lock(g_threadMutex);
        if (g_romThread.joinable()) t = std::move(g_romThread);
    }
    if (t.joinable()) t.join();
}

static void __fastcall LoadRomHook(void* p1, void* p2, size_t p3, void* p4) {
    if (!g_enabled.load(std::memory_order_relaxed)) {
        if (g_origLoadRom) g_origLoadRom(p1, p2, p3, p4);
        return;
    }
    JoinRomThread();
    std::lock_guard<std::mutex> lock(g_threadMutex);
    g_romThread = std::thread([p1, p2, p3, p4]() {
        if (g_origLoadRom) g_origLoadRom(p1, p2, p3, p4);
    });
}

static void __fastcall LoadSaveHook(void* p1, void* p2, void* p3, void* p4, void* p5) {
    if (g_origLoadSave) g_origLoadSave(p1, p2, p3, p4, p5);
    JoinRomThread();
}

static void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key || strcmp(key, "multithreaded_loading") != 0) return;
    const bool on = (value != 0.0);
    g_enabled.store(on, std::memory_order_relaxed);
    if (!on) JoinRomThread();
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasHookInline(host)) return false;
    g_host = host;

    static const uint8_t kLoadRomPat[] = {
        0x40, 0x55,                              // PUSH RBP
        0x00, 0x00, 0x00,                        // 3x 1-byte pushes
        0x00, 0x00, 0x00, 0x00,                  // 2x 2-byte pushes
        0x00, 0x00, 0x00, 0x00,                  // 2x 2-byte pushes
        0x00, 0x8D, 0x6C, 0x00, 0xE1,            // LEA  RBP, [RSP - 0x1f]
        0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00 // SUB  RSP, 0xf8
    };
    static const uint8_t kLoadRomMask[] = {
        0xFF, 0xFF,
        0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0xFF, 0xFF, 0x00, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    static const uint8_t kNewLoadSavePat[] = {
        0x48, 0x89, 0x5C, 0x24, 0x18,
        0x44, 0x88, 0x4C, 0x24, 0x20,
        0x48, 0x89, 0x54, 0x24, 0x10,
        0x48, 0x89, 0x4C, 0x24, 0x08,
        0x55, 0x56, 0x57,
        0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x8D, 0x6C, 0x24, 0xE1,
        0x48, 0x81, 0xEC, 0x00, 0x01, 0x00, 0x00
    };
    static const uint8_t kNewLoadSaveMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    static const uint8_t kOldLoadSavePat[] = {
        0x00, 0x89, 0x5C, 0x00, 0x18,
        0x00, 0x89, 0x54, 0x00, 0x10,
        0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x8D, 0x6C, 0x00, 0xE1,
        0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00
    };
    static const uint8_t kOldLoadSaveMask[] = {
        0x00, 0xFF, 0xFF, 0x00, 0xFF,
        0x00, 0xFF, 0xFF, 0x00, 0xFF,
        0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0xFF, 0xFF, 0x00, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };

    uint8_t* romAddr = swqol::FindSig(host, kLoadRomPat, kLoadRomMask, "load_rom");
    uint8_t* saveAddr = swqol::FindSig(host, kNewLoadSavePat, kNewLoadSaveMask, "load_save_new");
    if (!saveAddr) saveAddr = swqol::FindSig(host, kOldLoadSavePat, kOldLoadSaveMask, "load_save_old");
    if (!romAddr || !saveAddr) return false;

    uint8_t romPrologue[18] = {};
    uint8_t savePrologue[15] = {};
    if (host->api->native->readMemory(host, romAddr, romPrologue, sizeof(romPrologue)) != SW_OK ||
        host->api->native->readMemory(host, saveAddr, savePrologue, sizeof(savePrologue)) != SW_OK) {
        return false;
    }

    void* romTramp = nullptr;
    void* saveTramp = nullptr;
    if (host->api->native->hookInline(host, romAddr, reinterpret_cast<void*>(&LoadRomHook),
                                      romPrologue, sizeof(romPrologue), &romTramp, &g_romHook) != SW_OK) {
        swqol::Logf(host, "hookInline(load_rom) failed");
        return false;
    }
    if (host->api->native->hookInline(host, saveAddr, reinterpret_cast<void*>(&LoadSaveHook),
                                      savePrologue, sizeof(savePrologue), &saveTramp, &g_saveHook) != SW_OK) {
        host->api->native->hookRestore(host, g_romHook);
        g_romHook = 0;
        swqol::Logf(host, "hookInline(load_save) failed");
        return false;
    }
    g_origLoadRom = reinterpret_cast<LoadRomFn>(romTramp);
    g_origLoadSave = reinterpret_cast<LoadSaveFn>(saveTramp);

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("multithreaded_loading", "Multithreaded Loading (experimental)",
                          "Splits asset loading into a separate thread to reduce world load times.", false),
    };
    if (host->api->settings->registerPage(host, "Multithreaded Loading", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool enabled = false;
    host->api->settings->getBool(host, "multithreaded_loading", &enabled);
    g_enabled.store(enabled, std::memory_order_relaxed);

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    g_enabled.store(false, std::memory_order_relaxed);
    JoinRomThread();
    if (g_host) {
        if (g_saveHook) g_host->api->native->hookRestore(g_host, g_saveHook);
        if (g_romHook) g_host->api->native->hookRestore(g_host, g_romHook);
    }
    g_saveHook = 0;
    g_romHook = 0;
    g_origLoadRom = nullptr;
    g_origLoadSave = nullptr;
    g_page = 0;
    g_host = nullptr;
}
