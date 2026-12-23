// SPDX-License-Identifier: Apache-2.0 OR MIT
// Copyright (C) 2026 ahhhhhhhhh8
//
#pragma once
// Shared helper for StormFabric ports of swqolsuite tweaks.
// Uses only StormFabric's public SDK (SwNativeApi + SwSettingsApi).
// Zero hardcoded game addresses or struct offsets.

#include "sw_mod_sdk.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace swqol {

inline bool CheckHostApis(const SwModHost* host) {
    if (!host || host->sdkVersion < 2 || !host->api ||
        host->api->abiVersion != SW_ENGINE_API_VERSION) {
        return false;
    }
    const SwEngineApi* api = host->api;
    if (api->structSize < offsetof(SwEngineApi, settings) + sizeof(api->settings) ||
        !api->native || !api->settings) {
        return false;
    }
    const SwNativeApi* native = api->native;
    if (native->structSize < offsetof(SwNativeApi, writeMemory) + sizeof(native->writeMemory) ||
        !native->findSignature || !native->readMemory || !native->writeMemory) {
        return false;
    }
    const SwSettingsApi* settings = api->settings;
    if (settings->structSize < offsetof(SwSettingsApi, getNumber) + sizeof(settings->getNumber) ||
        !settings->registerPage || !settings->getBool || !settings->getNumber) {
        return false;
    }
    return true;
}

inline bool HasFindSigAll(const SwModHost* host) {
    const SwNativeApi* n = host->api->native;
    return n->structSize >= offsetof(SwNativeApi, findSignatureAll) + sizeof(n->findSignatureAll) &&
           n->findSignatureAll != nullptr;
}

inline bool HasCodeAllocNear(const SwModHost* host) {
    const SwNativeApi* n = host->api->native;
    return n->structSize >= offsetof(SwNativeApi, codeAllocNear) + sizeof(n->codeAllocNear) &&
           n->codeAllocNear != nullptr;
}

inline bool HasHookInline(const SwModHost* host) {
    const SwNativeApi* n = host->api->native;
    return n->structSize >= offsetof(SwNativeApi, hookRestore) + sizeof(n->hookRestore) &&
           n->hookInline != nullptr && n->hookRestore != nullptr;
}

inline bool CalcRel32(uintptr_t nextIp, uintptr_t target, int32_t* out) {
    const intptr_t diff = static_cast<intptr_t>(target) - static_cast<intptr_t>(nextIp);
    if (diff < INT32_MIN || diff > INT32_MAX) return false;
    *out = static_cast<int32_t>(diff);
    return true;
}

template <size_t N>
inline size_t FindSigAll(const SwModHost* host,
                         const uint8_t (&bytes)[N],
                         const uint8_t (&mask)[N],
                         uint32_t flags,
                         uint8_t** outAddrs,
                         size_t capacity,
                         const char* label) {
    if (!HasFindSigAll(host)) {
        Logf(host, "findSignatureAll unavailable (update StormFabric)");
        return 0;
    }
    size_t count = 0;
    const SwResult r = host->api->native->findSignatureAll(
        host, bytes, mask, N, flags,
        const_cast<const void**>(reinterpret_cast<void**>(outAddrs)), capacity, &count);
    if (r != SW_OK && r != SW_BUFFER_TOO_SMALL) {
        Logf(host, "signatureAll '%s' failed (result=%d)", label, static_cast<int>(r));
        return 0;
    }
    return count;
}

inline void Logf(const SwModHost* host, const char* fmt, ...) {
    if (!host || !host->log) return;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    host->log(host->modId, buf);
}

template <size_t N>
inline uint8_t* FindSig(const SwModHost* host,
                        const uint8_t (&bytes)[N],
                        const uint8_t (&mask)[N],
                        const char* label) {
    const void* addr = nullptr;
    const SwResult r = host->api->native->findSignature(host, bytes, mask, N, &addr);
    if (r != SW_OK || !addr) {
        Logf(host, "signature '%s' failed (result=%d)", label, static_cast<int>(r));
        return nullptr;
    }
    return const_cast<uint8_t*>(static_cast<const uint8_t*>(addr));
}

struct PatchSite {
    void* addr = nullptr;
    std::vector<uint8_t> orig;
    std::vector<uint8_t> patched;
    bool applied = false;

    bool Capture(const SwModHost* host, void* target, const void* newBytes, size_t len, const char* label) {
        if (!target || !newBytes || len == 0) return false;
        std::vector<uint8_t> original(len);
        const SwResult r = host->api->native->readMemory(host, target, original.data(), len);
        if (r != SW_OK) {
            Logf(host, "readMemory failed for '%s' (result=%d)", label, static_cast<int>(r));
            return false;
        }
        addr = target;
        orig = std::move(original);
        const auto* p = static_cast<const uint8_t*>(newBytes);
        patched.assign(p, p + len);
        applied = false;
        return true;
    }

    bool Capture(const SwModHost* host, void* target, const std::vector<uint8_t>& newBytes, const char* label) {
        return Capture(host, target, newBytes.data(), newBytes.size(), label);
    }

    bool SetApplied(const SwModHost* host, bool want, const char* label) {
        if (!addr || orig.empty() || patched.size() != orig.size()) return false;
        if (applied == want) return true;
        const std::vector<uint8_t>& src = want ? patched : orig;
        const SwResult r = host->api->native->writeMemory(host, addr, src.data(), src.size());
        if (r != SW_OK) {
            Logf(host, "writeMemory(%s) failed for '%s' (result=%d)",
                 want ? "patch" : "restore", label, static_cast<int>(r));
            return false;
        }
        applied = want;
        return true;
    }

    // Overwrite patch bytes with a new value; if currently applied, write immediately.
    bool UpdateAndApply(const SwModHost* host, const void* newBytes, size_t len, const char* label) {
        if (!addr || len != orig.size()) return false;
        const auto* p = static_cast<const uint8_t*>(newBytes);
        patched.assign(p, p + len);
        const SwResult r = host->api->native->writeMemory(host, addr, patched.data(), patched.size());
        if (r != SW_OK) {
            Logf(host, "writeMemory(update) failed for '%s' (result=%d)", label, static_cast<int>(r));
            return false;
        }
        applied = true;
        return true;
    }

    void Restore(const SwModHost* host, const char* label) {
        if (applied) {
            SetApplied(host, false, label);
        }
    }
};

inline SwSettingDesc MakeToggle(const char* key, const char* title, const char* desc, bool defaultVal) {
    SwSettingDesc d = {};
    d.structSize = sizeof(SwSettingDesc);
    d.type = SW_SETTING_TOGGLE;
    d.key = key;
    d.title = title;
    d.description = desc;
    d.defaultValue = defaultVal ? 1.0 : 0.0;
    return d;
}

inline SwSettingDesc MakeSlider(const char* key, const char* title, const char* desc,
                                double minVal, double maxVal, double step, double defaultVal) {
    SwSettingDesc d = {};
    d.structSize = sizeof(SwSettingDesc);
    d.type = SW_SETTING_SLIDER;
    d.key = key;
    d.title = title;
    d.description = desc;
    d.minValue = minVal;
    d.maxValue = maxVal;
    d.step = step;
    d.defaultValue = defaultVal;
    return d;
}

inline SwSettingDesc MakeStepper(const char* key, const char* title, const char* desc,
                                 double minVal, double maxVal, double step, double defaultVal) {
    SwSettingDesc d = {};
    d.structSize = sizeof(SwSettingDesc);
    d.type = SW_SETTING_STEPPER;
    d.key = key;
    d.title = title;
    d.description = desc;
    d.minValue = minVal;
    d.maxValue = maxVal;
    d.step = step;
    d.defaultValue = defaultVal;
    return d;
}

inline SwSettingDesc MakeButton(const char* key, const char* title, const char* desc) {
    SwSettingDesc d = {};
    d.structSize = sizeof(SwSettingDesc);
    d.type = SW_SETTING_BUTTON;
    d.key = key;
    d.title = title;
    d.description = desc;
    return d;
}

}  // namespace swqol
