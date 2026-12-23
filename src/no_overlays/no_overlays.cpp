// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
// No Overlays — StormFabric mod
//
// Removes two full-screen gameplay overlays by patching the per-frame
// render-state builder, where each overlay is switched on:
//   * grayscale overlay when health is low
//   * radiation exposure overlay (grayscale + film grain)
//
// Each overlay has its own toggle in the MODS -> Settings page.
//
// The mod locates the relevant instruction sequences in the executable via
// signature scanning (no hardcoded addresses), validates the bytes it is
// about to change, and edits them in place (same instruction length).
//
// All pattern matching uses StormFabric's public SDK (SwNativeApi +
// SwSettingsApi). Zero hardcoded game addresses or struct offsets.

#include "swqol_common.h"

#include <vector>

static const SwModHost* g_host = nullptr;
static SwSettingsPage g_page = 0;

// ---------------------------------------------------------------------------
// Patch descriptor
//
// pattern    : exact signature bytes used with findSignature (unique match)
// patch_off  : offset within the matched pattern of the 2-byte short
//              conditional jump that is turned into an unconditional jump
// ---------------------------------------------------------------------------
struct OverlayPatch {
    const char* key;
    const char* title;
    const char* desc;
    const uint8_t* pattern;
    size_t pattern_len;
    size_t patch_off;

    void* addr = nullptr;
    std::vector<uint8_t> orig;
    std::vector<uint8_t> patched;
    bool applied = false;
};

// Patch 1: radiation exposure overlay
//   The state builder scales the radiation level into a 0..0.1 overlay
//   strength and only applies the overlay (grayscale + film grain) when that
//   strength is above zero:
//     comiss xmm1, xmm9
//     jbe    +0x31                            <- patched
//     mov    dword ptr [rsi + 0x870], 1       ; grayscale
//     ...
//     movss  dword ptr [rsi + 0x880], xmm1    ; film grain strength
//   Patch: jbe (76) -> jmp (EB), same displacement, so the overlay block is
//   always skipped and execution continues with the next effect.
static const uint8_t kPat1[] = {
    0x41, 0x0F, 0x2F, 0xC9,                    // comiss xmm1, xmm9
    0x76, 0x31,                                // jbe +0x31  <- patched
    0xC7, 0x86, 0x70, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,  // mov dword ptr [rsi + 0x870], 1
    0xF3, 0x41, 0x0F, 0x59, 0xCF,              // mulss xmm1, xmm15
    0x0F, 0x28, 0xC1,                          // movaps xmm0, xmm1
    0xF3, 0x0F, 0x5F, 0x86, 0x74, 0x08, 0x00, 0x00,  // maxss xmm0, dword ptr [rsi + 0x874]
};

// Patch 2: low-health grayscale overlay
//   When a local player exists (rdi != 0), the state builder switches the
//   tonemapper to grayscale and derives its strength from the player's
//   health. When rdi == 0 the whole block is skipped and only the exposure
//   value is copied at the merge point:
//     test rdi, rdi
//     je   +0x4f                              <- patched
//     mov  dword ptr [rsi + 0x870], 1         ; grayscale
//     ...
//   Patch: je (74) -> jmp (EB), same displacement, so the grayscale block is
//   always skipped; execution resumes at the normal no-player path, which
//   still copies exposure into the render state.
static const uint8_t kPat2[] = {
    0x48, 0x85, 0xFF,                          // test rdi, rdi
    0x74, 0x4F,                                // je +0x4f  <- patched
    0xC7, 0x86, 0x70, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,  // mov dword ptr [rsi + 0x870], 1
    0x48, 0x8B, 0x87, 0x58, 0x02, 0x00, 0x00,  // mov rax, qword ptr [rdi + 0x258]
    0xF3, 0x0F, 0x10, 0x80, 0xF4, 0x03, 0x00, 0x00,  // movss xmm0, dword ptr [rax + 0x3f4]
};

static OverlayPatch g_patches[] = {
    {
        "no_radiation_overlay",
        "Remove Radiation Overlay",
        "Removes the radiation exposure screen overlay.",
        kPat1, sizeof(kPat1), 4,
    },
    {
        "no_health_grayscale_overlay",
        "Remove Low-Health Grayscale Overlay",
        "Removes the grayscale screen overlay when health is low.",
        kPat2, sizeof(kPat2), 3,
    },
};

static const size_t kPatchCount = sizeof(g_patches) / sizeof(g_patches[0]);
static const size_t kPatchLen = 2;  // short conditional jump + 1-byte rel8

static void OnSettingChanged(const SwModHost* owner, const char* key,
                             double value, void*) {
    if (!key || !owner) return;
    const bool on = (value != 0.0);
    for (size_t i = 0; i < kPatchCount; ++i) {
        OverlayPatch& p = g_patches[i];
        if (strcmp(key, p.key) == 0) {
            const std::vector<uint8_t>& src = on ? p.patched : p.orig;
            void* patch_addr = static_cast<uint8_t*>(p.addr) + p.patch_off;
            const SwResult r = owner->api->native->writeMemory(
                owner, patch_addr, src.data(), src.size());
            if (r != SW_OK) {
                swqol::Logf(owner, "writeMemory(%s) failed for '%s' (result=%d)",
                            on ? "patch" : "restore", p.key, static_cast<int>(r));
            } else {
                p.applied = on;
                swqol::Logf(owner, "overlay '%s' %s", p.key, on ? "removed" : "restored");
            }
            return;
        }
    }
}

// Build the patched byte vector for a patch site.
// orig_bytes are the original bytes read from memory at the patch location;
// they must still match the signature bytes we matched.
static bool BuildPatch(const OverlayPatch* p,
                       const uint8_t* orig_bytes, size_t orig_len,
                       std::vector<uint8_t>& out_patched) {
    if (orig_len < kPatchLen) return false;
    if (p->patch_off + kPatchLen > p->pattern_len) return false;

    // The bytes being patched are part of the exact-match signature, so
    // verify memory still holds what the signature matched.
    if (memcmp(orig_bytes, p->pattern + p->patch_off, kPatchLen) != 0) {
        swqol::Logf(g_host, "unexpected bytes at %s patch site", p->key);
        return false;
    }
    out_patched.assign(orig_bytes, orig_bytes + kPatchLen);

    // Short conditional jump (0x70..0x7F, e.g. 74 je, 76 jbe) -> unconditional
    // short jump EB, keeping the displacement byte.
    const uint8_t op = orig_bytes[0];
    if (op < 0x70 || op > 0x7F) {
        swqol::Logf(g_host, "unexpected short jump opcode %02x at %s", op, p->key);
        return false;
    }
    out_patched[0] = 0xEB;
    return true;
}

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    const SwNativeApi* native = host->api->native;
    if (!native->findSignature || !native->readMemory || !native->writeMemory) {
        swqol::Logf(host, "native signature/read/write unavailable");
        return false;
    }
    g_host = host;

    // 1) Find each signature and build patches.
    for (size_t i = 0; i < kPatchCount; ++i) {
        OverlayPatch& p = g_patches[i];

        // Every pattern byte is an exact match (all-0xFF mask).
        std::vector<uint8_t> pat(p.pattern, p.pattern + p.pattern_len);
        std::vector<uint8_t> msk(p.pattern_len, 0xFF);

        const void* addr = nullptr;
        const SwResult r = native->findSignature(
            host, pat.data(), msk.data(), p.pattern_len, &addr);
        if (r != SW_OK || !addr) {
            swqol::Logf(host, "signature '%s' not found (result=%d)",
                        p.key, static_cast<int>(r));
            return false;
        }
        p.addr = const_cast<void*>(addr);

        // Read only the bytes at the patch location.
        void* patch_addr = static_cast<uint8_t*>(p.addr) + p.patch_off;
        p.orig.resize(kPatchLen);
        const SwResult r2 = native->readMemory(host, patch_addr,
                                               p.orig.data(), kPatchLen);
        if (r2 != SW_OK) {
            swqol::Logf(host, "readMemory failed for '%s' (result=%d)",
                        p.key, static_cast<int>(r2));
            return false;
        }

        if (!BuildPatch(&p, p.orig.data(), p.orig.size(), p.patched)) {
            return false;
        }

        swqol::Logf(host, "found overlay patch '%s' at %p (patch at %p, len=%zu)",
                    p.key, addr, patch_addr, kPatchLen);
    }

    // 2) Register settings page with one toggle per overlay.
    const SwSettingDesc descs[] = {
        swqol::MakeToggle(g_patches[0].key, g_patches[0].title, g_patches[0].desc, false),
        swqol::MakeToggle(g_patches[1].key, g_patches[1].title, g_patches[1].desc, false),
    };
    static_assert(sizeof(descs) / sizeof(descs[0]) == kPatchCount, "toggle count mismatch");
    if (host->api->settings->registerPage(host, "No Overlays", descs,
                                          static_cast<uint32_t>(kPatchCount),
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    // 3) Apply initial persisted state.
    for (size_t i = 0; i < kPatchCount; ++i) {
        OverlayPatch& p = g_patches[i];
        bool enabled = false;
        host->api->settings->getBool(host, p.key, &enabled);
        if (enabled) {
            void* patch_addr = static_cast<uint8_t*>(p.addr) + p.patch_off;
            const SwResult r = host->api->native->writeMemory(
                host, patch_addr, p.patched.data(), p.patched.size());
            if (r != SW_OK) {
                swqol::Logf(host, "initial writeMemory failed for '%s' (result=%d)",
                            p.key, static_cast<int>(r));
            } else {
                p.applied = true;
            }
        }
    }

    swqol::Logf(host, "loaded");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        for (size_t i = 0; i < kPatchCount; ++i) {
            OverlayPatch& p = g_patches[i];
            if (p.applied) {
                void* patch_addr = static_cast<uint8_t*>(p.addr) + p.patch_off;
                g_host->api->native->writeMemory(
                    g_host, patch_addr, p.orig.data(), p.orig.size());
            }
        }
    }
    g_page = 0;
    g_host = nullptr;
}
