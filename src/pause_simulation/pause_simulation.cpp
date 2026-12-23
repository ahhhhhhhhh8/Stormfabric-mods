// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
// Port of swqolsuite2/src/tweaks/pause_simulation.rs for StormFabric.
//
// Hooks the UI manager per-frame update function (via SwNativeApi::hookInline)
// to capture `this` (UI_MANAGER), and sends `c_event_game_to_logic_debug_set_is_scene_paused`
// through the game's own allocator and UI->logic event queue.
//
// Publishes `swqol.ui_queue` via SwServiceApi so `weather_events` can reuse the
// same hook without installing a second detour on the same function.

#include "swqol_common.h"
#include "swqol_ui_queue_service.h"

#include <atomic>

namespace {

using UiUpdateFn = uintptr_t(__fastcall*)(uint8_t*, uintptr_t, uintptr_t);
using GameNewFn = uint8_t*(__cdecl*)(size_t);
using GameEnqueueFn = uintptr_t(__cdecl*)(uintptr_t, uint8_t*);

const SwModHost* g_host = nullptr;
SwHandle g_page = 0;
SwHandle g_hook = 0;
UiUpdateFn g_origUiUpdate = nullptr;

std::atomic<uintptr_t> g_uiManager{0};
std::atomic<bool> g_scenePaused{false};

bool g_servicePublished = false;
GameNewFn g_newFn = nullptr;
GameEnqueueFn g_enqueueFn = nullptr;
size_t g_queueOfs = 0;
uintptr_t g_vtableScene = 0;

uintptr_t __fastcall UiUpdateHook(uint8_t* self, uintptr_t a, uintptr_t b) {
    g_uiManager.store(reinterpret_cast<uintptr_t>(self), std::memory_order_relaxed);
    return g_origUiUpdate(self, a, b);
}

int32_t ReadI32(const uint8_t* addr) {
    int32_t v = 0;
    memcpy(&v, addr, sizeof(v));
    return v;
}

uint32_t ReadU32(const uint8_t* addr) {
    uint32_t v = 0;
    memcpy(&v, addr, sizeof(v));
    return v;
}

uintptr_t RelTarget(const uint8_t* relAt, const uint8_t* end) {
    return reinterpret_cast<uintptr_t>(end) + static_cast<intptr_t>(ReadI32(relAt));
}

uintptr_t GetUiManagerImpl() {
    return g_uiManager.load(std::memory_order_relaxed);
}

bool SendEventImpl(uintptr_t vtable, uint64_t payload) {
    if (!g_newFn || !g_enqueueFn || !vtable) return false;
    const uintptr_t ui = g_uiManager.load(std::memory_order_relaxed);
    if (ui == 0) {
        swqol::Logf(g_host, "UI manager hasn't been seen yet (try again in a moment)");
        return false;
    }
    uint8_t* event = g_newFn(0x10);
    if (!event) {
        swqol::Logf(g_host, "game allocator returned null");
        return false;
    }
    memcpy(event, &vtable, sizeof(vtable));
    memcpy(event + 8, &payload, sizeof(payload));
    g_enqueueFn(ui + g_queueOfs, event);
    return true;
}

const SwqolUiQueueService g_service = {
    sizeof(SwqolUiQueueService),
    &GetUiManagerImpl,
    &SendEventImpl,
};

void SetScenePaused(bool want) {
    if (g_scenePaused.load(std::memory_order_relaxed) == want) return;
    if (SendEventImpl(g_vtableScene, want ? 1ull : 0ull)) {
        g_scenePaused.store(want, std::memory_order_relaxed);
    }
}

void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "pause_scene") == 0) {
        SetScenePaused(value != 0.0);
    }
}

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    if (!swqol::HasFindSigAll(host)) {
        swqol::Logf(host, "findSignatureAll unavailable (update StormFabric)");
        return false;
    }
    if (!swqol::HasHookInline(host)) {
        swqol::Logf(host, "hookInline/hookRestore unavailable");
        return false;
    }
    if (host->api->structSize < offsetof(SwEngineApi, services) + sizeof(host->api->services) ||
        !host->api->services || !host->api->services->publish) {
        swqol::Logf(host, "SwServiceApi unavailable");
        return false;
    }

    g_host = host;

    // 1) UI manager per-frame update function (hooked only to capture `this`).
    static const uint8_t kUpdateBytes[] = {
        0x48, 0x8B, 0xC4,                         // MOV  RAX,RSP
        0x48, 0x89, 0x58, 0x18,                   // MOV  [RAX+0x18],RBX
        0x55, 0x56, 0x57,                         // PUSH RBP,RSI,RDI
        0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, // PUSH R12..R15
        0x48, 0x8D, 0x68, 0x00,                   // LEA  RBP,[RAX-?]
        0x48, 0x81, 0xEC, 0x00, 0x00, 0x00, 0x00, // SUB  RSP,<frame size>
        0x0F, 0x29, 0x70, 0x00,                   // MOVAPS [RAX-?],XMM6
        0x0F, 0x29, 0x78, 0x00,                   // MOVAPS [RAX-?],XMM7
        0x44, 0x0F, 0x29, 0x40, 0x00,             // MOVAPS [RAX-?],XMM8
        0x44, 0x0F, 0x29, 0x48, 0x00,             // MOVAPS [RAX-?],XMM9
        0x44, 0x0F, 0x29, 0x90, 0x00, 0x00, 0x00, 0x00, // MOVAPS [RAX-?],XMM10
        0x44, 0x0F, 0x29, 0x98, 0x00, 0x00, 0x00, 0x00, // MOVAPS [RAX-?],XMM11
        0x4D, 0x8B, 0xE8,                         // MOV  R13,R8
        0x48, 0x8B, 0xFA,                         // MOV  RDI,RDX
        0x4C, 0x8B, 0xF1,                         // MOV  R14,RCX
        0x45, 0x33, 0xE4                          // XOR  R12D,R12D
    };
    static const uint8_t kUpdateMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF
    };
    static_assert(sizeof(kUpdateBytes) == sizeof(kUpdateMask), "update mask size mismatch");

    uint8_t* updateAddr = swqol::FindSig(host, kUpdateBytes, kUpdateMask, "ui_manager_update");
    if (!updateAddr) return false;

    // 2) Anchor: UI event sender (set_is_simulation_paused(false)).
    static const uint8_t kSimBytes[] = {
        0xB9, 0x10, 0x00, 0x00, 0x00,             // MOV  ECX,0x10
        0xE8, 0x00, 0x00, 0x00, 0x00,             // CALL operator new
        0x48, 0x89, 0x45, 0x00,                   // MOV  [RBP-?],RAX
        0x4C, 0x8D, 0x25, 0x00, 0x00, 0x00, 0x00, // LEA  R12,[base vtable]
        0x4C, 0x89, 0x20,                         // MOV  [RAX],R12
        0x48, 0x8D, 0x0D, 0x00, 0x00, 0x00, 0x00, // LEA  RCX,[event vtable]
        0x48, 0x89, 0x08,                         // MOV  [RAX],RCX
        0xC6, 0x40, 0x08, 0x00,                   // MOV  byte [RAX+8],0
        0x48, 0x8B, 0xD0,                         // MOV  RDX,RAX
        0x49, 0x8D, 0x8E, 0x00, 0x00, 0x00, 0x00, // LEA  RCX,[R14+queue offset]
        0xE8, 0x00, 0x00, 0x00, 0x00              // CALL enqueue
    };
    static const uint8_t kSimMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0x00, 0x00, 0x00, 0x00
    };
    static_assert(sizeof(kSimBytes) == sizeof(kSimMask), "sim mask size mismatch");

    uint8_t* simHits[16] = {};
    const size_t simCount = swqol::FindSigAll(host, kSimBytes, kSimMask, SW_SCAN_EXEC,
                                              simHits, 16, "ui_event_sender");
    if (simCount == 0 || !simHits[0]) {
        swqol::Logf(host, "UI event sender not found");
        return false;
    }

    // 3) Debug sender for `debug_set_is_scene_paused(bool)`.
    static const uint8_t kSceneBytes[] = {
        0x45, 0x85, 0xFF,                         // TEST R15D,R15D
        0x0F, 0x94, 0xC3,                         // SETE BL
        0xB9, 0x10, 0x00, 0x00, 0x00,             // MOV  ECX,0x10
        0xE8, 0x00, 0x00, 0x00, 0x00,             // CALL operator new
        0x48, 0x89, 0x45, 0x00,                   // MOV  [RBP-?],RAX
        0x48, 0x8D, 0x3D, 0x00, 0x00, 0x00, 0x00, // LEA  RDI,[base vtable]
        0x48, 0x89, 0x38,                         // MOV  [RAX],RDI
        0x48, 0x8D, 0x0D, 0x00, 0x00, 0x00, 0x00, // LEA  RCX,[event vtable]
        0x48, 0x89, 0x08,                         // MOV  [RAX],RCX
        0x88, 0x58, 0x08,                         // MOV  [RAX+8],BL
        0x48, 0x8B, 0xD0,                         // MOV  RDX,RAX
        0x48, 0x8B, 0x8D, 0x00, 0x00, 0x00, 0x00, // MOV  RCX,[RBP+?]
        0xE8, 0x00, 0x00, 0x00, 0x00              // CALL enqueue
    };
    static const uint8_t kSceneMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0x00, 0x00, 0x00, 0x00
    };
    static_assert(sizeof(kSceneBytes) == sizeof(kSceneMask), "scene mask size mismatch");

    uint8_t* sceneSite = swqol::FindSig(host, kSceneBytes, kSceneMask, "scene_pause_sender");
    if (!sceneSite) return false;

    const uintptr_t newFn = RelTarget(simHits[0] + 6, simHits[0] + 10);
    const size_t queueOfs = ReadU32(simHits[0] + 44);
    const uintptr_t enqueueFn = RelTarget(simHits[0] + 49, simHits[0] + 53);

    const uintptr_t newFn2 = RelTarget(sceneSite + 12, sceneSite + 16);
    const uintptr_t vtableScene = RelTarget(sceneSite + 33, sceneSite + 37);
    const uintptr_t enqueueFn2 = RelTarget(sceneSite + 54, sceneSite + 58);

    if (newFn != newFn2 || enqueueFn != enqueueFn2) {
        swqol::Logf(host, "pause event senders disagree on new/enqueue; refusing to continue");
        return false;
    }

    g_newFn = reinterpret_cast<GameNewFn>(newFn);
    g_enqueueFn = reinterpret_cast<GameEnqueueFn>(enqueueFn);
    g_queueOfs = queueOfs;
    g_vtableScene = vtableScene;

    // First 18 bytes are whole non-RIP-relative instructions:
    //   MOV RAX,RSP (3) + MOV [RAX+0x18],RBX (4) + PUSH RBP/RSI/RDI (3) + PUSH R12..R15 (8)
    constexpr size_t kPrologueBytes = 18;
    void* trampoline = nullptr;
    const SwResult hr = host->api->native->hookInline(
        host, updateAddr, reinterpret_cast<void*>(&UiUpdateHook),
        kUpdateBytes, kPrologueBytes, &trampoline, &g_hook);
    if (hr != SW_OK || !trampoline) {
        swqol::Logf(host, "hookInline(ui_manager_update) failed (result=%d)", static_cast<int>(hr));
        return false;
    }
    g_origUiUpdate = reinterpret_cast<UiUpdateFn>(trampoline);

    const SwResult sr = host->api->services->publish(
        host, SWQOL_UI_QUEUE_SERVICE_NAME, SWQOL_UI_QUEUE_SERVICE_VERSION,
        &g_service, sizeof(g_service));
    if (sr != SW_OK) {
        swqol::Logf(host, "failed to publish service '%s' (result=%d)",
                    SWQOL_UI_QUEUE_SERVICE_NAME, static_cast<int>(sr));
    } else {
        g_servicePublished = true;
    }

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("pause_scene", "Pause Scene",
                          "Freezes the whole scene using the game's debug \"scene paused\" event. Noclip keeps working. Single-player only.",
                          false),
    };
    if (host->api->settings->registerPage(host, "Pause Scene", descs, 1,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    // Read persisted value (we don't send it during SwModInit because the UI manager
    // won't exist until the first frame of the UI loop).
    bool persisted = false;
    host->api->settings->getBool(host, "pause_scene", &persisted);
    if (persisted) {
        swqol::Logf(host, "note: pause_scene is saved as ON; toggle it once in-game to pause");
    }

    swqol::Logf(host, "loaded (queue_ofs=0x%zX)", g_queueOfs);
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        // Don't leave the game paused when the mod is unloaded.
        SetScenePaused(false);
        if (g_servicePublished && g_host->api && g_host->api->services &&
            g_host->api->services->unpublish) {
            g_host->api->services->unpublish(g_host, SWQOL_UI_QUEUE_SERVICE_NAME);
            g_servicePublished = false;
        }
        if (g_hook && g_host->api && g_host->api->native && g_host->api->native->hookRestore) {
            g_host->api->native->hookRestore(g_host, g_hook);
            g_hook = 0;
        }
    }
    g_origUiUpdate = nullptr;
    g_uiManager.store(0, std::memory_order_relaxed);
    g_scenePaused.store(false, std::memory_order_relaxed);
    g_newFn = nullptr;
    g_enqueueFn = nullptr;
    g_queueOfs = 0;
    g_vtableScene = 0;
    g_host = nullptr;
}
