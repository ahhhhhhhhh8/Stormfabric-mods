// SPDX-License-Identifier: Apache-2.0 OR MIT
// Shared editor hook service for the StormFabric ports from
// https://github.com/CircuitButKerbin/sw-qol-suite
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
// Shared StormFabric service that installs the single inline hook on
// editor_update and editor_destructor and dispatches callbacks to dependent mods.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "swqol_common.h"
#include "swqol_editor_hooks.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace {

// EDITOR_UPDATE (1.15.27+)
const uint8_t kSigEditorUpdate[] = {
    0x48,0x8b,0xc4,
    0x55,0x53,0x56,0x57,
    0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
    0x48,0x8d,0xa8,0x68,0xf5,0xff,0xff,
    0x48,0x81,0xec,0x58,0x0b,0x00,0x00
};
const uint8_t kMaskEditorUpdate[] = {
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

// EDITOR_DESTRUCTOR (1.15.28+)
const uint8_t kSigEditorDtor[] = {
    0x48,0x89,0x5c,0x24,0x08,
    0x57,
    0x48,0x83,0xec,0x20,
    0x8b,0xda,
    0x48,0x8b,0xf9,
    0xe8, 0,0,0,0,
    0xf6,0xc3,0x01,
    0x74,0,
    0xba,0x30,0x9d,0x00,0x00
};
const uint8_t kMaskEditorDtor[] = {
    0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF,0xFF
};

using EditorUpdateFn = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using EditorDtorFn   = uintptr_t(__fastcall*)(uintptr_t, uint32_t);

struct UpdateEntry {
    SwHandle handle = 0;
    const SwModHost* owner = nullptr;
    SwEditorUpdateCb cb = nullptr;
    void* userData = nullptr;
};

struct DtorEntry {
    SwHandle handle = 0;
    const SwModHost* owner = nullptr;
    SwEditorDtorCb cb = nullptr;
    void* userData = nullptr;
};

const SwModHost* g_host = nullptr;
SwHandle g_hookUpdate = 0;
SwHandle g_hookDtor = 0;
void* g_relayUpdate = nullptr;
void* g_relayDtor = nullptr;
EditorUpdateFn g_origUpdate = nullptr;
EditorDtorFn g_origDtor = nullptr;

std::atomic<uintptr_t> g_editor{0};
std::mutex g_cbMutex;
SwHandle g_nextHandle = 1;
std::vector<UpdateEntry> g_updateCbs;
std::vector<DtorEntry> g_dtorCbs;

void __fastcall EditorUpdateHook(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5) {
    g_editor.store(editor, std::memory_order_release);
    std::vector<UpdateEntry> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_cbMutex);
        snapshot = g_updateCbs;
    }
    for (const auto& e : snapshot) {
        if (e.cb) e.cb(editor, a2, a3, a4, a5, e.userData);
    }
    if (g_origUpdate) g_origUpdate(editor, a2, a3, a4, a5);
}

uintptr_t __fastcall EditorDtorHook(uintptr_t editor, uint32_t flags) {
    std::vector<DtorEntry> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_cbMutex);
        snapshot = g_dtorCbs;
    }
    for (const auto& e : snapshot) {
        if (e.cb) e.cb(editor, e.userData);
    }
    g_editor.store(0, std::memory_order_release);
    const uintptr_t res = g_origDtor ? g_origDtor(editor, flags) : 0;
    g_editor.store(0, std::memory_order_release);
    return res;
}

uintptr_t ApiGetEditor() {
    return g_editor.load(std::memory_order_acquire);
}

SwResult ApiAddUpdate(const SwModHost* owner, SwEditorUpdateCb cb, void* userData, SwHandle* out) {
    if (!owner || !cb || !out) return SW_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_cbMutex);
    const SwHandle h = g_nextHandle++;
    g_updateCbs.push_back({h, owner, cb, userData});
    *out = h;
    return SW_OK;
}

SwResult ApiAddDtor(const SwModHost* owner, SwEditorDtorCb cb, void* userData, SwHandle* out) {
    if (!owner || !cb || !out) return SW_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_cbMutex);
    const SwHandle h = g_nextHandle++;
    g_dtorCbs.push_back({h, owner, cb, userData});
    *out = h;
    return SW_OK;
}

SwResult ApiRemove(const SwModHost* owner, SwHandle handle) {
    if (!owner || !handle) return SW_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_cbMutex);
    for (auto it = g_updateCbs.begin(); it != g_updateCbs.end(); ++it) {
        if (it->handle == handle) {
            if (it->owner != owner) return SW_INVALID_OWNER;
            g_updateCbs.erase(it);
            return SW_OK;
        }
    }
    for (auto it = g_dtorCbs.begin(); it != g_dtorCbs.end(); ++it) {
        if (it->handle == handle) {
            if (it->owner != owner) return SW_INVALID_OWNER;
            g_dtorCbs.erase(it);
            return SW_OK;
        }
    }
    return SW_NOT_FOUND;
}

void OnOwnerRelease(const SwModHost* released, void*) {
    if (!released) return;
    std::lock_guard<std::mutex> lock(g_cbMutex);
    for (auto it = g_updateCbs.begin(); it != g_updateCbs.end(); ) {
        if (it->owner == released) it = g_updateCbs.erase(it);
        else ++it;
    }
    for (auto it = g_dtorCbs.begin(); it != g_dtorCbs.end(); ) {
        if (it->owner == released) it = g_dtorCbs.erase(it);
        else ++it;
    }
}

void EmitAbsJmp(std::vector<uint8_t>& code, uintptr_t target) {
    code.push_back(0xFF);
    code.push_back(0x25);
    code.push_back(0x00);
    code.push_back(0x00);
    code.push_back(0x00);
    code.push_back(0x00);
    const uint64_t t = static_cast<uint64_t>(target);
    const auto* p = reinterpret_cast<const uint8_t*>(&t);
    code.insert(code.end(), p, p + 8);
}

void* MakeRelay(const SwModHost* host, void* nearTarget, uintptr_t dest) {
    std::vector<uint8_t> code;
    EmitAbsJmp(code, dest);
    void* mem = host->api->native->codeAllocNear(host, nearTarget, code.size());
    if (!mem) return nullptr;
    memcpy(mem, code.data(), code.size());
    FlushInstructionCache(GetCurrentProcess(), mem, code.size());
    return mem;
}

static const SwEditorHooksApi kServiceTable = {
    sizeof(SwEditorHooksApi),
    &ApiGetEditor,
    &ApiAddUpdate,
    &ApiAddDtor,
    &ApiRemove,
};

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasHookInline(host) || !swqol::HasCodeAllocNear(host)) {
        if (host && host->log) host->log(host->modId, "required native hook APIs unavailable");
        return false;
    }
    if (host->api->structSize < offsetof(SwEngineApi, services) + sizeof(host->api->services) ||
        !host->api->services || !host->api->services->publish) {
        swqol::Logf(host, "services API unavailable");
        return false;
    }
    g_host = host;

    uint8_t* updateAddr = swqol::FindSig(host, kSigEditorUpdate, kMaskEditorUpdate, "editor_update");
    uint8_t* dtorAddr   = swqol::FindSig(host, kSigEditorDtor, kMaskEditorDtor, "editor_dtor");
    if (!updateAddr || !dtorAddr) {
        swqol::Logf(host, "editor_update/editor_dtor signatures failed");
        return false;
    }

    g_relayUpdate = MakeRelay(host, updateAddr, reinterpret_cast<uintptr_t>(&EditorUpdateHook));
    g_relayDtor   = MakeRelay(host, dtorAddr, reinterpret_cast<uintptr_t>(&EditorDtorHook));
    if (!g_relayUpdate || !g_relayDtor) {
        swqol::Logf(host, "codeAllocNear failed");
        return false;
    }

    const auto* n = host->api->native;
    void* orig = nullptr;
    if (n->hookInline(host, updateAddr, g_relayUpdate, kSigEditorUpdate, 7, &orig, &g_hookUpdate) != SW_OK || !orig) {
        swqol::Logf(host, "hookInline(editor_update) failed");
        return false;
    }
    g_origUpdate = reinterpret_cast<EditorUpdateFn>(orig);
    if (n->hookInline(host, dtorAddr, g_relayDtor, kSigEditorDtor, 15, &orig, &g_hookDtor) != SW_OK || !orig) {
        swqol::Logf(host, "hookInline(editor_dtor) failed");
        n->hookRestore(host, g_hookUpdate);
        g_hookUpdate = 0;
        return false;
    }
    g_origDtor = reinterpret_cast<EditorDtorFn>(orig);

    if (host->api->services->structSize >= offsetof(SwServiceApi, setOwnerReleaseCallback) + sizeof(host->api->services->setOwnerReleaseCallback) &&
        host->api->services->setOwnerReleaseCallback) {
        host->api->services->setOwnerReleaseCallback(host, &OnOwnerRelease, nullptr);
    }

    if (host->api->services->publish(host, SWQOL_EDITOR_HOOKS_SERVICE, SWQOL_EDITOR_HOOKS_VERSION,
                                     &kServiceTable, sizeof(kServiceTable)) != SW_OK) {
        swqol::Logf(host, "failed to publish swqol.editor_hooks service");
        n->hookRestore(host, g_hookUpdate);
        n->hookRestore(host, g_hookDtor);
        g_hookUpdate = g_hookDtor = 0;
        return false;
    }

    swqol::Logf(host, "loaded (published swqol.editor_hooks v1.0)");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (!g_host) return;
    if (g_host->api->services && g_host->api->services->unpublish) {
        g_host->api->services->unpublish(g_host, SWQOL_EDITOR_HOOKS_SERVICE);
    }
    {
        std::lock_guard<std::mutex> lock(g_cbMutex);
        g_updateCbs.clear();
        g_dtorCbs.clear();
    }
    const auto* n = g_host->api->native;
    if (g_hookUpdate) n->hookRestore(g_host, g_hookUpdate);
    if (g_hookDtor)   n->hookRestore(g_host, g_hookDtor);
    g_hookUpdate = g_hookDtor = 0;
    g_editor.store(0, std::memory_order_release);
    g_host = nullptr;
}
