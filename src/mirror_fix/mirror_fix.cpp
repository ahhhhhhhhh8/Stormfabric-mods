// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/CircuitButKerbin/sw-qol-suite (src/tweaks/mirror_fix.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
// Port of coral/sw-qol-suite/src/tweaks/mirror_fix.rs for StormFabric.
//
// Fixes mirroring and flipping of XML-edited (skewed) components in the vehicle
// editor along the world axis:
//   - Correct Symmetry Mirroring (placement matrix, mirror bits, copy position,
//     outline preview, and symmetry preview mesh)
//   - Correct Selection Flip Mirroring (selection tool flip)
//
// Note: Offsets match Stormworks 1.15.28 (from sw-qol-suite internals).

#include "swqol_common.h"

#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <windows.h>

namespace {

// ---------------------------------------------------------------------------
// Game structure offsets (1.15.28)
// ---------------------------------------------------------------------------
namespace off {
constexpr size_t ED_VEHICLE         = 0x1400; // ptr -> vehicle
constexpr size_t ED_SELECTION       = 0x1408; // ptr -> selection vehicle
constexpr size_t ED_PLACE_MAT_PREV  = 0x14d8; // i32[9]
constexpr size_t ED_PLACE_MATF      = 0x1520; // f32[9]
constexpr size_t ED_PREVIEW_NODES   = 0x0e60; // ptr u8
constexpr size_t ED_SYMMETRY        = 0x0eb8; // i32: 0 off, 1 X, 2 Y, 3 Z
constexpr size_t ED_PLACE_DEF       = 0x15b8; // ptr definition

constexpr size_t BODY_COMPONENTS    = 0x0398; // ring<ptr>
constexpr size_t VEHICLE_TF         = 0x0190; // f64[16]

constexpr size_t COMP_MAT           = 0x0030; // i32[9]
constexpr size_t COMP_DEF           = 0x0058; // ptr definition

constexpr size_t DEF_VARIANTS       = 0x0000; // ptr[8]
constexpr size_t DEF_MIRROR         = 0x0040; // u8
}  // namespace off

constexpr uint32_t kMaxComponents = 1u << 20;
constexpr uint32_t kMaxBodies     = 4096;
constexpr uint32_t kMaxRingCap    = 1u << 22;

using M3 = std::array<int32_t, 9>;

inline bool OkPtr(uintptr_t p) {
    return p >= 0x10000 && p < 0x00007FFFFFFFFFFFULL;
}

template <typename T>
inline T Rd(uintptr_t addr) {
    T val = {};
    memcpy(&val, reinterpret_cast<const void*>(addr), sizeof(T));
    return val;
}

template <typename T>
inline void Wr(uintptr_t addr, const T& val) {
    memcpy(reinterpret_cast<void*>(addr), &val, sizeof(T));
}

struct Ring {
    uintptr_t data = 0;
    uint32_t cap = 0;
    uint32_t start = 0;
    uint32_t count = 0;

    static bool Read(uintptr_t addr, uint32_t maxCount, Ring* out) {
        if (!OkPtr(addr)) return false;
        Ring r;
        r.data  = Rd<uintptr_t>(addr);
        r.cap   = Rd<uint32_t>(addr + 0x8);
        r.start = Rd<uint32_t>(addr + 0xc);
        r.count = Rd<uint32_t>(addr + 0x10);
        if (r.count > maxCount) return false;
        if (r.count == 0) {
            *out = r;
            return true;
        }
        if (!OkPtr(r.data) || r.cap == 0 || r.count > r.cap || r.cap > kMaxRingCap) {
            return false;
        }
        *out = r;
        return true;
    }

    uintptr_t PtrAt(uint32_t i) const {
        const uint32_t idx = (start + i) % (cap ? cap : 1);
        return Rd<uintptr_t>(data + static_cast<size_t>(idx) * 8);
    }
};

// ---------------------------------------------------------------------------
// Signatures (from coral/sw-qol-suite/src/internals/aob.rs)
// ---------------------------------------------------------------------------
// SELECTION_FLIP (1.15.27)
const uint8_t kSigSelectionFlip[] = {
    0x48,0x8b,0xc4, 0x48,0x89,0x58,0x10, 0x48,0x89,0x70,0x18, 0x48,0x89,0x78,0x20,
    0x55, 0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
    0x48,0x8d,0xa8, 0,0,0,0,
    0x48,0x81,0xec, 0,0,0,0,
    0x0f,0x29,0x70,0, 0x0f,0x29,0x78,0,
    0x44,0x0f,0x29,0x40,0, 0x44,0x0f,0x29,0x48,0, 0x44,0x0f,0x29,0x50,0,
    0x44,0x0f,0x29,0x98, 0,0,0,0,
    0x44,0x0f,0x29,0xa0, 0,0,0,0,
    0x44,0x0f,0x29,0xa8, 0,0,0,0,
    0x44,0x0f,0x29,0xb0, 0,0,0,0,
    0x44,0x0f,0x29,0xb8, 0,0,0,0,
    0x48,0x8b,0x05, 0,0,0,0,
    0x48,0x33,0xc4,
    0x48,0x89,0x45,0,
    0x89,0x55,0,
    0x48,0x8b,0xf9,
    0x48,0x89,0x4d,0,
    0x45,0x33,0xf6,
    0x44,0x89,0xb1, 0,0,0,0,
    0x41,0xb8,0x01,0x00,0x00,0x00,
    0x41,0xb9,0xff,0xff,0xff,0xff,
    0x85,0xd2,
    0x45,0x0f,0x44,0xc1
};
const uint8_t kMaskSelectionFlip[] = {
    0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0xFF, 0xFF,0xFF,0xFF,0xFF,
    0xFF, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00, 0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF,0x00, 0xFF,0xFF,0xFF,0xFF,0x00, 0xFF,0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF
};

// SYMMETRY_COPY_MATRIX (1.15.28)
const uint8_t kSigSymmetryCopyMatrix[] = {
    0x49,0x8b,0xd5,
    0x49,0x8b,0x4d,0,
    0xe8, 0,0,0,0,
    0x4c,0x8b,0xf0,
    0x0f,0x10,0x86, 0,0,0,0,
    0x0f,0x11,0x40,0,
    0x0f,0x10,0x8e, 0,0,0,0,
    0x0f,0x11,0x48,0,
    0x8b,0x8e, 0,0,0,0,
    0x89,0x48,0
};
const uint8_t kMaskSymmetryCopyMatrix[] = {
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0x00,
    0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0x00
};

// PLACE_COMPONENT_MATRIX (1.15.27)
const uint8_t kSigPlaceCompMatrix[] = {
    0x48,0x8b,0xf1,
    0x49,0x8b,0x41,0,
    0x44,0x8b,0x80, 0,0,0,0,
    0x49,0x8b,0xd1,
    0x49,0x8b,0xca,
    0xe8, 0,0,0,0,
    0x48,0x8b,0xf8,
    0x0f,0x10,0x86, 0,0,0,0,
    0x0f,0x11,0x40,0,
    0x0f,0x10,0x8e, 0,0,0,0,
    0x0f,0x11,0x48,0,
    0x8b,0x96, 0,0,0,0,
    0x89,0x50,0
};
const uint8_t kMaskPlaceCompMatrix[] = {
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0x00
};
constexpr size_t kMatrixCopyLen = 31;

// SYMMETRY_MIRROR_BITS (1.15.27)
const uint8_t kSigSymmetryMirrorBits[] = {
    0x48,0x89,0x5c,0x24,0x08,
    0x48,0x89,0x7c,0x24,0x10,
    0x44,0x8b,0x81, 0,0,0,0,
    0x45,0x33,0xd2,
    0x48,0x8b,0xfa,
    0x45,0x8b,0xda,
    0x41,0x8b,0xda,
    0x41,0x83,0xe8,0x01,
    0x74,0,
    0x41,0x83,0xe8,0x01,
    0x74,0,
    0x41,0x83,0xf8,0x01,
    0x75,0,
    0x41,0x8b,0xd8,
    0xeb,0,
    0x41,0xba,0x01,0x00,0x00,0x00,
    0xeb,0,
    0x41,0xbb,0x01,0x00,0x00,0x00
};
const uint8_t kMaskSymmetryMirrorBits[] = {
    0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0x00,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

// SYMMETRY_COPY_POSITION (1.15.27)
const uint8_t kSigSymmetryCopyPos[] = {
    0x48,0x8b,0xc4,
    0x48,0x89,0x58,0x10,
    0x55,0x56,0x57,
    0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,
    0x48,0x81,0xec, 0,0,0,0,
    0x41,0x8b,0x29,
    0x4c,0x8b,0xea,
    0x45,0x8b,0x79,0x04,
    0x45,0x8b,0x61,0x08,
    0x49,0x8b,0x59,0x10,
    0x4c,0x8b,0xb4,0x24, 0,0,0,0,
    0x48,0x81,0xc3, 0,0,0,0,
    0x0f,0x29,0x70,0,
    0x0f,0x57,0xf6,
    0x0f,0x29,0x78,0,
    0x0f,0x57,0xff
};
const uint8_t kMaskSymmetryCopyPos[] = {
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF
};

// PLACEMENT_OUTLINE (1.15.27)
const uint8_t kSigPlacementOutline[] = {
    0x4c,0x8b,0xdc,
    0x55,
    0x41,0x56,
    0x49,0x8d,0xab, 0,0,0,0,
    0x48,0x81,0xec, 0,0,0,0,
    0x48,0x8b,0x05, 0,0,0,0,
    0x48,0x33,0xc4,
    0x48,0x89,0x85, 0,0,0,0,
    0x4c,0x8b,0xb5, 0,0,0,0,
    0x49,0x89,0x5b,0,
    0x48,0x8b,0x9d, 0,0,0,0,
    0x49,0x89,0x73,0,
    0x48,0x8b,0xf1,
    0x49,0x89,0x7b,0,
    0x4d,0x89,0x63,0
};
const uint8_t kMaskPlacementOutline[] = {
    0xFF,0xFF,0xFF,
    0xFF,
    0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF,0x00
};

// SYMMETRY_PREVIEW_DRAW (1.15.27)
const uint8_t kSigSymmetryPreviewDraw[] = {
    0x4c,0x8d,0x8d, 0,0,0,0,
    0x4c,0x8d,0x85, 0,0,0,0,
    0x48,0x8b,0x7d,0,
    0x48,0x8d,0x97, 0,0,0,0,
    0x48,0x8b,0xcb,
    0xe8, 0,0,0,0,
    0x49,0x8b,0x86, 0,0,0,0,
    0x80,0x38,0x00
};
const uint8_t kMaskSymmetryPreviewDraw[] = {
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF,
    0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00,
    0xFF,0xFF,0xFF
};
constexpr size_t kPreviewDrawLen = 15;
constexpr size_t kPreviewDrawTail = 3;

// ---------------------------------------------------------------------------
// Function pointer types & globals
// ---------------------------------------------------------------------------
using SelectionFlipFn = void(__fastcall*)(uintptr_t, int32_t);
using MirrorBitsFn    = uint8_t(__fastcall*)(uintptr_t, uintptr_t);
using CopyPosFn       = uintptr_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using OutlineFn       = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
using DrawDefFn       = void(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);

const SwModHost* g_host = nullptr;
SwHandle g_page = 0;

SwHandle g_hookSelFlip = 0;
SwHandle g_hookMirrorBits = 0;
SwHandle g_hookCopyPos = 0;
SwHandle g_hookOutline = 0;

SelectionFlipFn g_origSelFlip = nullptr;
MirrorBitsFn    g_origMirrorBits = nullptr;
CopyPosFn       g_origCopyPos = nullptr;
OutlineFn       g_origOutline = nullptr;
DrawDefFn       g_drawDefFn = nullptr;

swqol::PatchSite g_placePatch;
swqol::PatchSite g_symLoopPatch;
swqol::PatchSite g_previewPatch;

void* g_relaySelFlip = nullptr;
void* g_relayMirrorBits = nullptr;
void* g_relayCopyPos = nullptr;
void* g_relayOutline = nullptr;
void* g_previewThunk = nullptr;

std::atomic<bool> g_correctSymmetry{true};
std::atomic<bool> g_correctSelectionFlip{true};
std::atomic<uintptr_t> g_previewEditor{0};

std::mutex g_swapMutex;
bool g_hasSwapped = false;
M3 g_swappedOut = {};

// ---------------------------------------------------------------------------
// Math helpers (mirror_fix.rs)
// ---------------------------------------------------------------------------
size_t AlignedAxis(const M3& m, size_t axis) {
    size_t best = 0;
    uint32_t bestAbs = static_cast<uint32_t>(std::abs(static_cast<int64_t>(m[axis])));
    for (size_t r = 1; r < 3; ++r) {
        const uint32_t v = static_cast<uint32_t>(std::abs(static_cast<int64_t>(m[r * 3 + axis])));
        if (v > bestAbs) {
            best = r;
            bestAbs = v;
        }
    }
    return best;
}

template <typename T>
void NegateRowAndCol(std::array<T, 9>& m, size_t row, size_t col) {
    for (size_t i = 0; i < 3; ++i) {
        m[i * 3 + col] = -m[i * 3 + col];
        m[row * 3 + i] = -m[row * 3 + i];
    }
}

uint8_t GameMirrorBits(const M3& m, size_t axis) {
    uint8_t bits = 0;
    for (size_t k = 0; k < 3; ++k) {
        if (m[k * 3 + axis] != 0) bits |= static_cast<uint8_t>(1u << k);
    }
    return bits;
}

void WorldFlip(const M3& m, size_t axis, uint8_t* outBit, M3* outMat) {
    if (axis > 2) axis = 2;
    const size_t k = AlignedAxis(m, axis);
    M3 out = m;
    NegateRowAndCol(out, k, axis);
    *outBit = static_cast<uint8_t>(1u << k);
    *outMat = out;
}

bool ComputeCorrection(const M3& m, size_t axis, uint8_t* outBit, M3* outMat) {
    auto placed = [](uint8_t bits, const M3& mat) -> M3 {
        M3 res;
        for (size_t i = 0; i < 9; ++i) {
            if (bits & (1u << (i / 3))) {
                res[i] = (mat[i] == INT32_MIN) ? INT32_MAX : -mat[i];
            } else {
                res[i] = mat[i];
            }
        }
        return res;
    };
    const uint8_t game = GameMirrorBits(m, axis);
    uint8_t bit = 0;
    M3 flipped;
    WorldFlip(m, axis, &bit, &flipped);
    if (placed(game, m) == placed(bit, flipped)) return false;
    *outBit = bit;
    *outMat = flipped;
    return true;
}

uintptr_t MirrorVariant(uintptr_t def, uint8_t bits) {
    bits &= 7;
    const uintptr_t variant = Rd<uintptr_t>(def + off::DEF_VARIANTS + static_cast<size_t>(bits) * 8);
    if (OkPtr(variant) && Rd<uint8_t>(variant + off::DEF_MIRROR) == bits) {
        return variant;
    }
    return 0;
}

struct CopyCorrection {
    M3 m;
    M3 flipped;
    uint8_t bit = 0;
    size_t axis = 0;
    size_t local = 0;
};

bool GetCopyCorrection(uintptr_t editor, CopyCorrection* out) {
    if (!OkPtr(editor) || !g_correctSymmetry.load(std::memory_order_relaxed)) return false;
    const int32_t sym = Rd<int32_t>(editor + off::ED_SYMMETRY) - 1;
    if (sym < 0 || sym > 2) return false;
    const size_t axis = static_cast<size_t>(sym);

    M3 m;
    {
        std::lock_guard<std::mutex> lock(g_swapMutex);
        m = g_hasSwapped ? g_swappedOut : Rd<M3>(editor + off::ED_PLACE_MAT_PREV);
    }

    uint8_t bit = 0;
    M3 flipped;
    if (!ComputeCorrection(m, axis, &bit, &flipped)) return false;
    out->m = m;
    out->flipped = flipped;
    out->bit = bit;
    out->axis = axis;
    out->local = AlignedAxis(m, axis);
    return true;
}

template <typename Fn>
auto WithCopyMatrices(uintptr_t editor, Fn&& fn) -> decltype(fn()) {
    CopyCorrection c;
    if (!GetCopyCorrection(editor, &c)) {
        return fn();
    }
    auto mf = Rd<std::array<float, 9>>(editor + off::ED_PLACE_MATF);
    auto mfFlipped = mf;
    NegateRowAndCol(mfFlipped, c.local, c.axis);
    {
        std::lock_guard<std::mutex> lock(g_swapMutex);
        g_hasSwapped = true;
        g_swappedOut = c.m;
    }
    Wr(editor + off::ED_PLACE_MAT_PREV, c.flipped);
    Wr(editor + off::ED_PLACE_MATF, mfFlipped);
    auto result = fn();
    Wr(editor + off::ED_PLACE_MAT_PREV, c.m);
    Wr(editor + off::ED_PLACE_MATF, mf);
    {
        std::lock_guard<std::mutex> lock(g_swapMutex);
        g_hasSwapped = false;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
void PrepareSelectionFlip(uintptr_t editor, size_t axis) {
    if (!OkPtr(editor)) return;
    Ring bodies;
    if (!Ring::Read(Rd<uintptr_t>(editor + off::ED_SELECTION), kMaxBodies, &bodies)) return;
    for (uint32_t bi = 0; bi < bodies.count; ++bi) {
        const uintptr_t body = bodies.PtrAt(bi);
        if (!OkPtr(body)) continue;
        Ring comps;
        if (!Ring::Read(body + off::BODY_COMPONENTS, kMaxComponents, &comps)) continue;
        for (uint32_t ci = 0; ci < comps.count; ++ci) {
            const uintptr_t comp = comps.PtrAt(ci);
            if (!OkPtr(comp)) continue;
            const uintptr_t def = Rd<uintptr_t>(comp + off::COMP_DEF);
            if (!OkPtr(def)) continue;
            const M3 m = Rd<M3>(comp + off::COMP_MAT);
            uint8_t bit = 0;
            M3 flipped;
            if (!ComputeCorrection(m, axis, &bit, &flipped)) continue;
            const uint8_t game = GameMirrorBits(m, axis);
            const uint8_t bits = static_cast<uint8_t>(Rd<uint8_t>(def + off::DEF_MIRROR) ^ game ^ bit);
            const uintptr_t variant = MirrorVariant(def, bits);
            if (!variant) continue;
            Wr(comp + off::COMP_DEF, variant);
            Wr(comp + off::COMP_MAT, flipped);
        }
    }
}

void __fastcall SelectionFlipHook(uintptr_t editor, int32_t axis) {
    if (g_correctSelectionFlip.load(std::memory_order_relaxed) && axis >= 0 && axis <= 2) {
        PrepareSelectionFlip(editor, static_cast<size_t>(axis));
    }
    g_origSelFlip(editor, axis);
}

uintptr_t __fastcall PlacementMatrixHook(uintptr_t editor, uintptr_t comp) {
    if (OkPtr(editor) && OkPtr(comp)) {
        const M3 m = Rd<M3>(editor + off::ED_PLACE_MAT_PREV);
        Wr(comp + off::COMP_MAT, m);
        CopyCorrection c;
        if (GetCopyCorrection(editor, &c)) {
            const uintptr_t placing = Rd<uintptr_t>(editor + off::ED_PLACE_DEF);
            const uintptr_t def = Rd<uintptr_t>(comp + off::COMP_DEF);
            if (OkPtr(placing) && def != placing) {
                const uint8_t wantBits = static_cast<uint8_t>(Rd<uint8_t>(placing + off::DEF_MIRROR) ^ c.bit);
                const uintptr_t want = MirrorVariant(placing, wantBits);
                if (want == def) {
                    Wr(comp + off::COMP_MAT, c.flipped);
                }
            }
        }
    }
    return comp;
}

uint8_t __fastcall MirrorBitsHook(uintptr_t editor, uintptr_t def) {
    const uint8_t game = g_origMirrorBits(editor, def);
    if (!OkPtr(editor) || !OkPtr(def)) return game;
    CopyCorrection c;
    if (GetCopyCorrection(editor, &c)) {
        return static_cast<uint8_t>(Rd<uint8_t>(def + off::DEF_MIRROR) ^ c.bit);
    }
    return game;
}

uintptr_t __fastcall CopyPosHook(uintptr_t editor, uintptr_t def, uintptr_t group,
                                 uintptr_t pos, uintptr_t pos2, uintptr_t out) {
    return WithCopyMatrices(editor, [&]() {
        return g_origCopyPos(editor, def, group, pos, pos2, out);
    });
}

void __fastcall OutlineHook(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t tf,
                            uintptr_t pos, uintptr_t def, uintptr_t group, uintptr_t flag) {
    if (OkPtr(editor) && def != Rd<uintptr_t>(editor + off::ED_PLACE_DEF)) {
        WithCopyMatrices(editor, [&]() {
            g_origOutline(editor, a2, a3, tf, pos, def, group, flag);
            return 0;
        });
    } else {
        g_origOutline(editor, a2, a3, tf, pos, def, group, flag);
    }
}

void CorrectPreviewRotation(uintptr_t editor, uintptr_t transform) {
    CopyCorrection c;
    if (!GetCopyCorrection(editor, &c)) return;
    const uintptr_t vehicle = Rd<uintptr_t>(editor + off::ED_VEHICLE);
    if (!OkPtr(vehicle)) return;
    const auto v = Rd<std::array<double, 16>>(vehicle + off::VEHICLE_TF);
    const auto mfRaw = Rd<std::array<float, 9>>(editor + off::ED_PLACE_MATF);
    std::array<double, 9> mf;
    for (size_t i = 0; i < 9; ++i) mf[i] = static_cast<double>(mfRaw[i]);

    auto product = [&](const std::array<double, 9>& m) {
        std::array<double, 9> out = {};
        for (size_t i = 0; i < 9; ++i) {
            double sum = 0.0;
            for (size_t j = 0; j < 3; ++j) {
                sum += m[(i / 3) * 3 + j] * v[j * 4 + (i % 3)];
            }
            out[i] = sum;
        }
        return out;
    };

    auto r = Rd<std::array<double, 16>>(transform);
    const auto expected = product(mf);
    for (size_t i = 0; i < 9; ++i) {
        if (std::fabs(r[(i / 3) * 4 + (i % 3)] - expected[i]) > 1e-3 * (1.0 + std::fabs(expected[i]))) {
            return;
        }
    }
    auto flipped = mf;
    NegateRowAndCol(flipped, c.local, c.axis);
    const auto corrected = product(flipped);
    for (size_t i = 0; i < 9; ++i) {
        r[(i / 3) * 4 + (i % 3)] = corrected[i];
    }
    Wr(transform, r);
}

uintptr_t __fastcall PreviewDrawHook(uintptr_t def, uintptr_t ctx, uintptr_t list, uintptr_t transform,
                                     uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9) {
    const uintptr_t editor = g_previewEditor.load(std::memory_order_acquire);
    if (OkPtr(editor) && OkPtr(transform)) {
        CorrectPreviewRotation(editor, transform);
    }
    g_drawDefFn(def, ctx, list, transform, a5, a6, a7, a8, a9);
    return OkPtr(editor) ? Rd<uintptr_t>(editor + off::ED_PREVIEW_NODES) : 0;
}

// ---------------------------------------------------------------------------
// Stub / patch builders
// ---------------------------------------------------------------------------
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

// Builds:
//   mov rax, &g_previewEditor
//   mov [rax], r14
//   mov rcx, rbx
//   jmp PreviewDrawHook
void* MakePreviewThunk(const SwModHost* host, void* nearTarget) {
    std::vector<uint8_t> code;
    code.push_back(0x48); code.push_back(0xB8); // mov rax, imm64
    const uint64_t edAddr = reinterpret_cast<uintptr_t>(&g_previewEditor);
    const auto* ep = reinterpret_cast<const uint8_t*>(&edAddr);
    code.insert(code.end(), ep, ep + 8);
    code.push_back(0x4C); code.push_back(0x89); code.push_back(0x30); // mov [rax], r14
    code.push_back(0x48); code.push_back(0x8B); code.push_back(0xCB); // mov rcx, rbx
    EmitAbsJmp(code, reinterpret_cast<uintptr_t>(&PreviewDrawHook));

    void* mem = host->api->native->codeAllocNear(host, nearTarget, code.size());
    if (!mem) return nullptr;
    memcpy(mem, code.data(), code.size());
    FlushInstructionCache(GetCurrentProcess(), mem, code.size());
    return mem;
}

std::vector<uint8_t> MakeMatrixCopyInject() {
    std::vector<uint8_t> code = {
        0x48, 0x8B, 0xCE, // mov rcx, rsi (editor)
        0x48, 0x8B, 0xD0, // mov rdx, rax (component)
        0x48, 0xB8        // mov rax, imm64
    };
    const uint64_t fn = reinterpret_cast<uintptr_t>(&PlacementMatrixHook);
    const auto* fp = reinterpret_cast<const uint8_t*>(&fn);
    code.insert(code.end(), fp, fp + 8);
    code.push_back(0xFF); code.push_back(0xD0); // call rax
    code.resize(kMatrixCopyLen, 0x90);
    return code;
}

std::vector<uint8_t> MakePreviewInject(void* thunk) {
    std::vector<uint8_t> code = {0x48, 0xB8}; // mov rax, imm64
    const uint64_t fn = reinterpret_cast<uintptr_t>(thunk);
    const auto* fp = reinterpret_cast<const uint8_t*>(&fn);
    code.insert(code.end(), fp, fp + 8);
    code.push_back(0xFF); code.push_back(0xD0); // call rax
    code.resize(kPreviewDrawLen, 0x90);
    return code;
}

void ApplySymmetryPatches(bool want) {
    if (!g_host) return;
    g_placePatch.SetApplied(g_host, want, "place_component_matrix");
    g_symLoopPatch.SetApplied(g_host, want, "symmetry_copy_matrix");
    g_previewPatch.SetApplied(g_host, want, "symmetry_preview_draw");
}

void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    const bool on = (value != 0.0);
    if (strcmp(key, "correct_symmetry") == 0) {
        g_correctSymmetry.store(on, std::memory_order_relaxed);
        ApplySymmetryPatches(on);
    } else if (strcmp(key, "correct_selection_flip") == 0) {
        g_correctSelectionFlip.store(on, std::memory_order_relaxed);
    }
}

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasHookInline(host) || !swqol::HasCodeAllocNear(host)) {
        if (host && host->log) host->log(host->modId, "required native hook APIs unavailable");
        return false;
    }
    g_host = host;

    uint8_t* selFlipAddr = swqol::FindSig(host, kSigSelectionFlip, kMaskSelectionFlip, "selection_flip");
    uint8_t* symCopyAddr = swqol::FindSig(host, kSigSymmetryCopyMatrix, kMaskSymmetryCopyMatrix, "symmetry_copy_matrix");
    uint8_t* placeAddr   = swqol::FindSig(host, kSigPlaceCompMatrix, kMaskPlaceCompMatrix, "place_component_matrix");
    uint8_t* mirrorAddr  = swqol::FindSig(host, kSigSymmetryMirrorBits, kMaskSymmetryMirrorBits, "symmetry_mirror_bits");
    uint8_t* copyPosAddr = swqol::FindSig(host, kSigSymmetryCopyPos, kMaskSymmetryCopyPos, "symmetry_copy_position");
    uint8_t* outlineAddr = swqol::FindSig(host, kSigPlacementOutline, kMaskPlacementOutline, "placement_outline");
    uint8_t* previewAddr = swqol::FindSig(host, kSigSymmetryPreviewDraw, kMaskSymmetryPreviewDraw, "symmetry_preview_draw");

    if (!selFlipAddr || !symCopyAddr || !placeAddr || !mirrorAddr || !copyPosAddr || !outlineAddr || !previewAddr) {
        swqol::Logf(host, "one or more mirror_fix signatures failed (game build may differ from 1.15.28)");
        return false;
    }

    // Extract draw_definition target from preview match:
    // entry = previewAddr + sizeof(kSigSymmetryPreviewDraw) - kPreviewDrawTail - kPreviewDrawLen
    uint8_t* previewEntry = previewAddr + sizeof(kSigSymmetryPreviewDraw) - kPreviewDrawTail - kPreviewDrawLen;
    int32_t rel = 0;
    memcpy(&rel, previewEntry + 3 + 1, sizeof(rel));
    g_drawDefFn = reinterpret_cast<DrawDefFn>(previewEntry + 3 + 5 + rel);

    // Prepare inline hook relays
    g_relaySelFlip    = MakeRelay(host, selFlipAddr, reinterpret_cast<uintptr_t>(&SelectionFlipHook));
    g_relayMirrorBits = MakeRelay(host, mirrorAddr, reinterpret_cast<uintptr_t>(&MirrorBitsHook));
    g_relayCopyPos    = MakeRelay(host, copyPosAddr, reinterpret_cast<uintptr_t>(&CopyPosHook));
    g_relayOutline    = MakeRelay(host, outlineAddr, reinterpret_cast<uintptr_t>(&OutlineHook));
    g_previewThunk    = MakePreviewThunk(host, previewEntry);
    if (!g_relaySelFlip || !g_relayMirrorBits || !g_relayCopyPos || !g_relayOutline || !g_previewThunk) {
        swqol::Logf(host, "codeAllocNear failed");
        return false;
    }

    // Prepare patches
    uint8_t* placeEntry   = placeAddr + sizeof(kSigPlaceCompMatrix) - kMatrixCopyLen;
    uint8_t* symLoopEntry = symCopyAddr + sizeof(kSigSymmetryCopyMatrix) - kMatrixCopyLen;
    const auto matInject  = MakeMatrixCopyInject();
    const auto prevInject = MakePreviewInject(g_previewThunk);

    if (!g_placePatch.Capture(host, placeEntry, matInject, "place_component_matrix") ||
        !g_symLoopPatch.Capture(host, symLoopEntry, matInject, "symmetry_copy_matrix") ||
        !g_previewPatch.Capture(host, previewEntry, prevInject, "symmetry_preview_draw")) {
        return false;
    }

    // Register settings
    const SwSettingDesc descs[] = {
        swqol::MakeToggle("correct_symmetry", "Correct Symmetry Mirroring",
                          "Properly mirror XML-edited (skewed) components during symmetry placement and preview.", true),
        swqol::MakeToggle("correct_selection_flip", "Correct Selection Flip Mirroring",
                          "Properly mirror XML-edited (skewed) components when flipping with the selection tool.", true),
    };
    host->api->settings->registerPage(host, "Mirror Fix", descs, 2, &OnSettingChanged, nullptr, &g_page);

    bool symOn = true, flipOn = true;
    host->api->settings->getBool(host, "correct_symmetry", &symOn);
    host->api->settings->getBool(host, "correct_selection_flip", &flipOn);
    g_correctSymmetry.store(symOn, std::memory_order_relaxed);
    g_correctSelectionFlip.store(flipOn, std::memory_order_relaxed);

    // Install detours (explicit non-RIP-relative prologue lengths)
    const auto* n = host->api->native;
    void* orig = nullptr;
    if (n->hookInline(host, selFlipAddr, g_relaySelFlip, kSigSelectionFlip, 7, &orig, &g_hookSelFlip) != SW_OK || !orig) return false;
    g_origSelFlip = reinterpret_cast<SelectionFlipFn>(orig);
    if (n->hookInline(host, mirrorAddr, g_relayMirrorBits, kSigSymmetryMirrorBits, 5, &orig, &g_hookMirrorBits) != SW_OK || !orig) return false;
    g_origMirrorBits = reinterpret_cast<MirrorBitsFn>(orig);
    if (n->hookInline(host, copyPosAddr, g_relayCopyPos, kSigSymmetryCopyPos, 7, &orig, &g_hookCopyPos) != SW_OK || !orig) return false;
    g_origCopyPos = reinterpret_cast<CopyPosFn>(orig);
    if (n->hookInline(host, outlineAddr, g_relayOutline, kSigPlacementOutline, 6, &orig, &g_hookOutline) != SW_OK || !orig) return false;
    g_origOutline = reinterpret_cast<OutlineFn>(orig);

    if (symOn) {
        ApplySymmetryPatches(true);
    }

    swqol::Logf(host, "loaded (symmetry=%d, selection_flip=%d)", symOn ? 1 : 0, flipOn ? 1 : 0);
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (!g_host) return;
    ApplySymmetryPatches(false);
    const auto* n = g_host->api->native;
    if (g_hookSelFlip)    n->hookRestore(g_host, g_hookSelFlip);
    if (g_hookMirrorBits) n->hookRestore(g_host, g_hookMirrorBits);
    if (g_hookCopyPos)    n->hookRestore(g_host, g_hookCopyPos);
    if (g_hookOutline)    n->hookRestore(g_host, g_hookOutline);
    g_hookSelFlip = g_hookMirrorBits = g_hookCopyPos = g_hookOutline = 0;
    g_previewEditor.store(0, std::memory_order_release);
    if (g_page && g_host->api->settings->unregisterPage) {
        g_host->api->settings->unregisterPage(g_host, g_page);
    }
    g_page = 0;
    g_host = nullptr;
}
