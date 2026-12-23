// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/CircuitButKerbin/sw-qol-suite (src/tweaks/editor_paint.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
// Port of coral/sw-qol-suite/src/tweaks/editor_paint.rs for StormFabric.
//
// Floating in-editor paint color picker overlay built with StormFabric's SwImageApi
// (`SW_SURFACE_EDITOR`).
//
// Controls inside the editor:
//   - F10 (or Mods -> Settings toggle): show/hide the floating panel
//   - Drag R/G/B bars or click the hex box to type #RRGGBB (Enter commits, Esc cancels)
//   - Click a custom palette swatch to use it; Right-click or Shift+Click to save current color
//   - Click a preset swatch to use it
//   - Optional palette persistence via StormFabric's SwStorageApi

#include "swqol_common.h"
#include "swqol_editor_hooks.h"
#include "swqol_panel.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace {

// ---------------------------------------------------------------------------
// Game structure offsets (1.15.28)
// ---------------------------------------------------------------------------
namespace off {
constexpr size_t ED_INTERFACE    = 0x08a8;
constexpr size_t ED_PAINT_COLOR  = 0x08b0; // u32 RGBA
constexpr size_t ED_PALETTE      = 0x0e98; // ring<u32>*
constexpr size_t ED_PRESETS      = 0x2110; // ring<u32> inline

constexpr size_t IF_PAINT_BOX    = 0x0068;
constexpr size_t PB_BUTTON       = 0x0078;
constexpr size_t PB_SLIDERS      = 0x0090;
constexpr size_t SLIDER_R        = 0x0088;
constexpr size_t SLIDER_G        = 0x0090;
constexpr size_t SLIDER_B        = 0x0098;
constexpr size_t SHELF_BUTTONS   = 0x00b0;
constexpr size_t BUTTON_SWATCH   = 0x0060;
constexpr size_t BUTTON_COLOR    = 0x0068;
constexpr size_t BUTTON_SLOT     = 0x0070;
constexpr size_t SWATCH_COLOR    = 0x0060;
}  // namespace off

constexpr size_t kMaxPalette = 35;
constexpr uint32_t kMaxRing  = 1024;
constexpr size_t kSwatchesPerRow = 7;

// ---------------------------------------------------------------------------
// Signatures (from coral/sw-qol-suite/src/internals/aob.rs)
// ---------------------------------------------------------------------------
// SET_PAINT_COLOR (1.15.27)
const uint8_t kSigSetPaintColor[] = {
    0x89,0x54,0x24,0x10,
    0x57,
    0x48,0x83,0xec,0x20,
    0x89,0x91,0xb0,0x08,0x00,0x00,
    0x45,0x0f,0xb6,0xd0,
    0x89,0x91,0xb4,0x08,0x00,0x00,
    0x48,0x8b,0xf9,
    0x45,0x84,0xc9,
    0x74,0x07,
    0xc6,0x81, 0,0, 0x00,0x00,0x00,
    0x48,0x8b,0x81,0xa8,0x08,0x00,0x00
};
const uint8_t kMaskSetPaintColor[] = {
    0xFF,0xFF,0xFF,0xFF,
    0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,
    0xFF,0xFF, 0x00,0x00, 0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

// EDITOR_UPDATE (1.15.27)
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

// EDITOR_DESTRUCTOR (1.15.28)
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

// ---------------------------------------------------------------------------
// Memory helpers
// ---------------------------------------------------------------------------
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

bool ReadRingElems(uintptr_t addr, size_t stride, std::vector<uintptr_t>& out) {
    out.clear();
    if (!OkPtr(addr)) return false;
    const uintptr_t data = Rd<uintptr_t>(addr);
    const uint32_t cap   = Rd<uint32_t>(addr + 0x8);
    const uint32_t start = Rd<uint32_t>(addr + 0xc);
    const uint32_t count = Rd<uint32_t>(addr + 0x10);
    if (count > kMaxRing) return false;
    if (count == 0) return true;
    if (!OkPtr(data) || cap == 0 || count > cap || cap > (1u << 22)) return false;
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t idx = (start + i) % cap;
        out.push_back(data + static_cast<size_t>(idx) * stride);
    }
    return true;
}

uintptr_t PaintBox(uintptr_t editor) {
    const uintptr_t iface = Rd<uintptr_t>(editor + off::ED_INTERFACE);
    if (!OkPtr(iface)) return 0;
    const uintptr_t pb = Rd<uintptr_t>(iface + off::IF_PAINT_BOX);
    return OkPtr(pb) ? pb : 0;
}

uintptr_t PaintShelf(uintptr_t editor) {
    const uintptr_t pb = PaintBox(editor);
    if (!pb) return 0;
    const uintptr_t shelf = Rd<uintptr_t>(pb + off::PB_SLIDERS);
    return OkPtr(shelf) ? shelf : 0;
}

bool PaintUiReady(uintptr_t editor) {
    if (!OkPtr(editor)) return false;
    const uintptr_t pb = PaintBox(editor);
    const uintptr_t shelf = PaintShelf(editor);
    if (!pb || !shelf) return false;
    const uintptr_t btn = Rd<uintptr_t>(pb + off::PB_BUTTON);
    if (!OkPtr(btn) || !OkPtr(Rd<uintptr_t>(btn + off::BUTTON_SWATCH))) return false;
    return OkPtr(Rd<uintptr_t>(shelf + off::SLIDER_R)) &&
           OkPtr(Rd<uintptr_t>(shelf + off::SLIDER_G)) &&
           OkPtr(Rd<uintptr_t>(shelf + off::SLIDER_B));
}

bool GetPaletteSlots(uintptr_t editor, std::vector<uintptr_t>& out) {
    const uintptr_t pal = Rd<uintptr_t>(editor + off::ED_PALETTE);
    if (!OkPtr(pal)) return false;
    if (!ReadRingElems(pal, 4, out)) return false;
    if (out.size() > kMaxPalette) out.resize(kMaxPalette);
    return true;
}

void SetPaletteSlot(uintptr_t editor, const std::vector<uintptr_t>& slots, size_t index, uint32_t rgba) {
    if (index >= slots.size()) return;
    Wr(slots[index], rgba);
    const uintptr_t shelf = PaintShelf(editor);
    if (!shelf) return;
    std::vector<uintptr_t> btns;
    if (!ReadRingElems(shelf + off::SHELF_BUTTONS, 8, btns)) return;
    for (uintptr_t b : btns) {
        const uintptr_t btn = Rd<uintptr_t>(b);
        if (!OkPtr(btn) || Rd<uint32_t>(btn + off::BUTTON_SLOT) != static_cast<uint32_t>(index)) continue;
        Wr(btn + off::BUTTON_COLOR, rgba);
        const uintptr_t swatch = Rd<uintptr_t>(btn + off::BUTTON_SWATCH);
        if (OkPtr(swatch)) {
            Wr(swatch + off::SWATCH_COLOR, rgba);
        }
    }
}

// ---------------------------------------------------------------------------
// Types & globals
// ---------------------------------------------------------------------------
using SetPaintColorFn = void(__fastcall*)(uintptr_t editor, uint32_t rgba, uint8_t keepSliders, uint8_t clearFlag);
using EditorUpdateFn  = void(__fastcall*)(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
using EditorDtorFn    = uintptr_t(__fastcall*)(uintptr_t editor, uint32_t flags);

const SwModHost* g_host = nullptr;
const SwEditorHooksApi* g_edHooks = nullptr;
SwHandle g_page = 0;
SwHandle g_cbUpdate = 0;
SwHandle g_cbDtor = 0;
SwHandle g_image = 0;
SwHandle g_toggleAction = 0;
SwHandle g_eventSub = 0;
SwHandle g_tickTask = 0;

SetPaintColorFn g_setPaintColor = nullptr;

std::atomic<uintptr_t> g_editor{0};
std::atomic<bool> g_panelVisible{false};
std::atomic<bool> g_savePalette{false};
std::atomic<bool> g_pendingColorValid{false};
std::atomic<uint32_t> g_pendingColor{0xFFFFFFFFu};
std::atomic<bool> g_pendingSlotValid{false};
std::atomic<uint32_t> g_pendingSlotIdx{0};
std::atomic<uint32_t> g_pendingSlotColor{0};
std::atomic<bool> g_pendingLoadPalette{false};

std::vector<uint32_t> g_savedPalette;
std::vector<uint32_t> g_cachedPalette;
std::vector<uint32_t> g_cachedPresets;
uint32_t g_lastColor = 0xFFFFFFFFu;
std::mutex g_uiMutex;

// Overlay geometry
constexpr int kPanelW = 280;
constexpr int kPanelH = 440;
constexpr int kTitleH = 28;
swqol_ui::Canvas g_canvas;
bool g_dirty = true;
float g_panelX = 460.0f;
float g_panelY = 120.0f;
bool g_dragging = false;
float g_dragOffX = 0.0f;
float g_dragOffY = 0.0f;
int g_dragChannel = -1; // 0=R, 1=G, 2=B

int g_hoverId = -1; // -1 none, 1 close, 2 hex, 10..12 sliders, 100.. palette, 200.. presets
bool g_hexFocused = false;
std::string g_hexDraft;

// ---------------------------------------------------------------------------
// Palette persistence via SwStorageApi
// ---------------------------------------------------------------------------
bool HasStorage(const SwModHost* host) {
    return host && host->api &&
           host->api->structSize >= offsetof(SwEngineApi, storage) + sizeof(host->api->storage) &&
           host->api->storage &&
           host->api->storage->readConfig && host->api->storage->writeConfig;
}

bool ParseHex6(const char* s, uint32_t* outRgba) {
    if (!s) return false;
    while (*s == ' ' || *s == '\t' || *s == '#') ++s;
    if (strlen(s) < 6) return false;
    uint32_t rgb = 0;
    for (int i = 0; i < 6; ++i) {
        const char c = s[i];
        uint32_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(10 + c - 'A');
        else return false;
        rgb = (rgb << 4) | d;
    }
    const uint8_t r = static_cast<uint8_t>((rgb >> 16) & 0xFF);
    const uint8_t g = static_cast<uint8_t>((rgb >> 8) & 0xFF);
    const uint8_t b = static_cast<uint8_t>(rgb & 0xFF);
    *outRgba = swqol_ui::RGBA(r, g, b, 255);
    return true;
}

void FormatHex(uint32_t rgba, char* buf, size_t sz) {
    snprintf(buf, sz, "#%02X%02X%02X",
             static_cast<unsigned>(rgba & 0xFF),
             static_cast<unsigned>((rgba >> 8) & 0xFF),
             static_cast<unsigned>((rgba >> 16) & 0xFF));
}

void SavePaletteToStorage(const std::vector<uint32_t>& pal) {
    if (!HasStorage(g_host) || pal.empty()) return;
    std::string out;
    char hex[16];
    for (size_t i = 0; i < pal.size(); ++i) {
        FormatHex(pal[i], hex, sizeof(hex));
        if (i > 0) out.push_back('\n');
        out += hex;
    }
    g_host->api->storage->writeConfig(g_host, "editor_paint_palette",
                                        reinterpret_cast<const uint8_t*>(out.data()), out.size());
}

void LoadPaletteFromStorage() {
    if (!HasStorage(g_host)) return;
    char buf[1024] = {};
    size_t outLen = 0;
    if (g_host->api->storage->readConfig(g_host, "editor_paint_palette",
                                         reinterpret_cast<uint8_t*>(buf), sizeof(buf) - 1, &outLen) != SW_STORAGE_OK) {
        return;
    }
    buf[outLen] = '\0';
    std::vector<uint32_t> pal;
    const char* p = buf;
    while (*p) {
        while (*p == '\r' || *p == '\n' || *p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        uint32_t c = 0;
        if (ParseHex6(p, &c)) pal.push_back(c);
        while (*p && *p != '\r' && *p != '\n') ++p;
    }
    if (!pal.empty()) {
        std::lock_guard<std::mutex> lock(g_uiMutex);
        g_savedPalette = std::move(pal);
        g_pendingLoadPalette.store(true, std::memory_order_release);
    }
}

// ---------------------------------------------------------------------------
// Game thread hooks
// ---------------------------------------------------------------------------
void EditorUpdateCb(uintptr_t editor, uintptr_t, uintptr_t, uintptr_t, uintptr_t, void*) {
    g_editor.store(editor, std::memory_order_release);

    if (PaintUiReady(editor)) {
        if (g_pendingColorValid.exchange(false, std::memory_order_acq_rel)) {
            const uint32_t rgba = g_pendingColor.load(std::memory_order_relaxed);
            g_setPaintColor(editor, rgba, 0, 1);
        }
        if (g_pendingSlotValid.exchange(false, std::memory_order_acq_rel)) {
            const uint32_t idx = g_pendingSlotIdx.load(std::memory_order_relaxed);
            const uint32_t rgba = g_pendingSlotColor.load(std::memory_order_relaxed);
            std::vector<uintptr_t> slots;
            if (GetPaletteSlots(editor, slots) && idx < slots.size()) {
                SetPaletteSlot(editor, slots, idx, rgba);
                if (g_savePalette.load(std::memory_order_relaxed)) {
                    std::vector<uint32_t> snap;
                    snap.reserve(slots.size());
                    for (uintptr_t s : slots) snap.push_back(Rd<uint32_t>(s));
                    SavePaletteToStorage(snap);
                }
            }
        }
        if (g_pendingLoadPalette.exchange(false, std::memory_order_acq_rel)) {
            std::vector<uint32_t> toLoad;
            {
                std::lock_guard<std::mutex> lock(g_uiMutex);
                toLoad = g_savedPalette;
            }
            std::vector<uintptr_t> slots;
            if (GetPaletteSlots(editor, slots)) {
                const size_t n = std::min(toLoad.size(), slots.size());
                for (size_t i = 0; i < n; ++i) {
                    SetPaletteSlot(editor, slots, i, toLoad[i]);
                }
            }
        }
    }
}

void EditorDtorCb(uintptr_t, void*) {
    g_editor.store(0, std::memory_order_release);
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

// ---------------------------------------------------------------------------
// Panel layout & rendering
// ---------------------------------------------------------------------------
swqol_ui::Rect CloseBtnRect()   { return {kPanelW - 32, 4, 24, 20}; }
swqol_ui::Rect SwatchPreview()  { return {12, 38, 44, 30}; }
swqol_ui::Rect HexInputRect()   { return {66, 38, 202, 30}; }
swqol_ui::Rect SliderRect(int c){ return {36, 78 + c * 26, 200, 18}; }

swqol_ui::Rect PaletteRect(size_t i, int baseY) {
    const int col = static_cast<int>(i % kSwatchesPerRow);
    const int row = static_cast<int>(i / kSwatchesPerRow);
    return {12 + col * 37, baseY + row * 28, 32, 24};
}

int PaletteBaseY() { return 174; }
int PresetsBaseY(size_t palCount) {
    const int rows = static_cast<int>((palCount + kSwatchesPerRow - 1) / kSwatchesPerRow);
    return PaletteBaseY() + std::max(1, rows) * 28 + 20;
}

int HitTest(float px, float py) {
    if (CloseBtnRect().Contains(px, py)) return 1;
    if (HexInputRect().Contains(px, py)) return 2;
    for (int c = 0; c < 3; ++c) {
        if (SliderRect(c).Contains(px, py)) return 10 + c;
    }
    const int pBase = PaletteBaseY();
    for (size_t i = 0; i < g_cachedPalette.size() && i < kMaxPalette; ++i) {
        if (PaletteRect(i, pBase).Contains(px, py)) return 100 + static_cast<int>(i);
    }
    const int preBase = PresetsBaseY(g_cachedPalette.size());
    for (size_t i = 0; i < g_cachedPresets.size() && i < 21; ++i) {
        if (PaletteRect(i, preBase).Contains(px, py)) return 200 + static_cast<int>(i);
    }
    return -1;
}

void ApplySliderAt(int channel, float px) {
    const auto r = SliderRect(channel);
    float t = (px - static_cast<float>(r.x)) / static_cast<float>(r.w);
    t = std::max(0.0f, std::min(1.0f, t));
    const uint8_t byteVal = static_cast<uint8_t>(t * 255.0f + 0.5f);
    uint32_t c = g_lastColor | 0xFF000000u;
    const uint32_t shift = static_cast<uint32_t>(channel * 8);
    c = (c & ~(0xFFu << shift)) | (static_cast<uint32_t>(byteVal) << shift);
    g_lastColor = c;
    g_pendingColor.store(c, std::memory_order_relaxed);
    g_pendingColorValid.store(true, std::memory_order_release);
    g_dirty = true;
}

void CommitHex() {
    uint32_t c = 0;
    if (ParseHex6(g_hexDraft.c_str(), &c)) {
        g_lastColor = c;
        g_pendingColor.store(c, std::memory_order_relaxed);
        g_pendingColorValid.store(true, std::memory_order_release);
    }
    g_hexFocused = false;
    g_hexDraft.clear();
    g_dirty = true;
}

void RenderPanel() {
    if (!g_host || !g_image || !g_panelVisible.load(std::memory_order_relaxed)) return;

    g_canvas.Clear(swqol_ui::kColBg);
    g_canvas.StrokeRect(0, 0, kPanelW, kPanelH, swqol_ui::kColBorder);
    g_canvas.FillRect(1, 1, kPanelW - 2, kTitleH - 1, swqol_ui::kColTitleBg);
    g_canvas.Text(10, 7, "Paint Color", swqol_ui::kColText, 2);
    g_canvas.DrawButton(CloseBtnRect(), "X", g_hoverId == 1, false, 2);

    const uintptr_t ed = g_editor.load(std::memory_order_acquire);
    if (!ed || !PaintUiReady(ed)) {
        g_canvas.Text(12, 84, "Open vehicle editor", swqol_ui::kColWarn, 2);
        g_canvas.Text(12, 108, "to edit paint color.", swqol_ui::kColDim, 2);
        g_canvas.Upload(g_host, g_image);
        g_dirty = false;
        return;
    }

    // Current preview & hex input
    const auto prev = SwatchPreview();
    g_canvas.FillRect(prev, g_lastColor | 0xFF000000u);
    g_canvas.StrokeRect(prev, swqol_ui::kColBorder);

    char hexBuf[16];
    if (g_hexFocused) {
        snprintf(hexBuf, sizeof(hexBuf), "%s_", g_hexDraft.c_str());
    } else {
        FormatHex(g_lastColor, hexBuf, sizeof(hexBuf));
    }
    g_canvas.DrawInputBox(HexInputRect(), hexBuf, g_hexFocused, g_hoverId == 2, 2);

    // RGB sliders
    static const char* kLabels[3] = {"R", "G", "B"};
    static const uint32_t kBarCols[3] = {
        swqol_ui::RGBA(220, 68, 68),
        swqol_ui::RGBA(68, 200, 96),
        swqol_ui::RGBA(72, 148, 235),
    };
    for (int c = 0; c < 3; ++c) {
        const auto sr = SliderRect(c);
        const uint8_t val = static_cast<uint8_t>((g_lastColor >> (c * 8)) & 0xFF);
        g_canvas.Text(14, sr.y + 2, kLabels[c], swqol_ui::kColDim, 2);
        g_canvas.FillRect(sr, swqol_ui::kColInputBg);
        g_canvas.StrokeRect(sr, (g_hoverId == 10 + c || g_dragChannel == c) ? swqol_ui::kColAccent : swqol_ui::kColBorder);
        const int fillW = (sr.w - 2) * val / 255;
        g_canvas.FillRect(sr.x + 1, sr.y + 1, fillW, sr.h - 2, kBarCols[c]);
        char vbuf[8];
        snprintf(vbuf, sizeof(vbuf), "%u", static_cast<unsigned>(val));
        g_canvas.Text(sr.x + sr.w + 6, sr.y + 2, vbuf, swqol_ui::kColText, 1);
    }

    // Custom palette
    g_canvas.Text(12, 156, "Palette (R-click save)", swqol_ui::kColDim, 1);
    const int pBase = PaletteBaseY();
    for (size_t i = 0; i < g_cachedPalette.size() && i < kMaxPalette; ++i) {
        const auto r = PaletteRect(i, pBase);
        g_canvas.FillRect(r, g_cachedPalette[i] | 0xFF000000u);
        const bool sel = ((g_cachedPalette[i] & 0xFFFFFFu) == (g_lastColor & 0xFFFFFFu));
        const bool hov = (g_hoverId == 100 + static_cast<int>(i));
        g_canvas.StrokeRect(r, sel ? swqol_ui::kColText : (hov ? swqol_ui::kColAccent : swqol_ui::kColBorder));
    }

    // Presets
    if (!g_cachedPresets.empty()) {
        const int preBase = PresetsBaseY(g_cachedPalette.size());
        g_canvas.Text(12, preBase - 14, "Presets", swqol_ui::kColDim, 1);
        for (size_t i = 0; i < g_cachedPresets.size() && i < 21; ++i) {
            const auto r = PaletteRect(i, preBase);
            g_canvas.FillRect(r, g_cachedPresets[i] | 0xFF000000u);
            const bool hov = (g_hoverId == 200 + static_cast<int>(i));
            g_canvas.StrokeRect(r, hov ? swqol_ui::kColAccent : swqol_ui::kColBorder);
        }
    }

    g_canvas.Upload(g_host, g_image);
    g_dirty = false;
}

void UpdateImageRect() {
    if (!g_host || !g_image || !g_host->api->image->setRect) return;
    const SwImageRect rect = {g_panelX, g_panelY, static_cast<float>(kPanelW), static_cast<float>(kPanelH), 0};
    g_host->api->image->setRect(g_host, g_image, &rect);
}

void OnImageInput(const SwImageInput* ev, void*) {
    if (!ev || !g_host) return;
    std::lock_guard<std::mutex> lock(g_uiMutex);

    if (ev->type == SW_IMAGE_INPUT_MOUSE_MOVE) {
        if (g_dragging) {
            g_panelX += (ev->x - g_dragOffX);
            g_panelY += (ev->y - g_dragOffY);
            if (g_panelX < 0.0f) g_panelX = 0.0f;
            if (g_panelY < 0.0f) g_panelY = 0.0f;
            UpdateImageRect();
            return;
        }
        if (g_dragChannel >= 0 && g_dragChannel < 3) {
            ApplySliderAt(g_dragChannel, ev->x);
            return;
        }
        const int h = HitTest(ev->x, ev->y);
        if (h != g_hoverId) {
            g_hoverId = h;
            g_dirty = true;
        }
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_MOUSE_LEAVE) {
        g_hoverId = -1;
        g_dirty = true;
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_MOUSE_DOWN) {
        const int h = HitTest(ev->x, ev->y);
        if (ev->button == SW_IMAGE_BUTTON_RIGHT && h >= 100 && h < 100 + static_cast<int>(kMaxPalette)) {
            g_pendingSlotIdx.store(static_cast<uint32_t>(h - 100), std::memory_order_relaxed);
            g_pendingSlotColor.store(g_lastColor | 0xFF000000u, std::memory_order_relaxed);
            g_pendingSlotValid.store(true, std::memory_order_release);
            g_dirty = true;
            return;
        }
        if (ev->button != SW_IMAGE_BUTTON_LEFT) return;

        if (h == -1 && ev->y < kTitleH) {
            g_dragging = true;
            g_dragOffX = ev->x;
            g_dragOffY = ev->y;
            return;
        }
        if (h != 2 && g_hexFocused) CommitHex();

        if (h == 1) {
            g_panelVisible.store(false, std::memory_order_relaxed);
            g_host->api->image->setVisible(g_host, g_image, false);
        } else if (h == 2) {
            char buf[16];
            FormatHex(g_lastColor, buf, sizeof(buf));
            g_hexDraft = buf;
            g_hexFocused = true;
            g_dirty = true;
        } else if (h >= 10 && h < 13) {
            g_dragChannel = h - 10;
            ApplySliderAt(g_dragChannel, ev->x);
        } else if (h >= 100 && h < 100 + static_cast<int>(g_cachedPalette.size())) {
            const size_t idx = static_cast<size_t>(h - 100);
            if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
                g_pendingSlotIdx.store(static_cast<uint32_t>(idx), std::memory_order_relaxed);
                g_pendingSlotColor.store(g_lastColor | 0xFF000000u, std::memory_order_relaxed);
                g_pendingSlotValid.store(true, std::memory_order_release);
            } else {
                const uint32_t c = g_cachedPalette[idx] | 0xFF000000u;
                g_lastColor = c;
                g_pendingColor.store(c, std::memory_order_relaxed);
                g_pendingColorValid.store(true, std::memory_order_release);
            }
            g_dirty = true;
        } else if (h >= 200 && h < 200 + static_cast<int>(g_cachedPresets.size())) {
            const size_t idx = static_cast<size_t>(h - 200);
            const uint32_t c = g_cachedPresets[idx] | 0xFF000000u;
            g_lastColor = c;
            g_pendingColor.store(c, std::memory_order_relaxed);
            g_pendingColorValid.store(true, std::memory_order_release);
            g_dirty = true;
        }
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_MOUSE_UP && ev->button == SW_IMAGE_BUTTON_LEFT) {
        g_dragging = false;
        g_dragChannel = -1;
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_BLUR && g_hexFocused) {
        CommitHex();
        return;
    }

    if (g_hexFocused) {
        if (ev->type == SW_IMAGE_INPUT_KEY_DOWN) {
            if (ev->virtualKey == VK_RETURN) CommitHex();
            else if (ev->virtualKey == VK_ESCAPE) { g_hexFocused = false; g_hexDraft.clear(); g_dirty = true; }
            else if (ev->virtualKey == VK_BACK && !g_hexDraft.empty()) { g_hexDraft.pop_back(); g_dirty = true; }
        } else if (ev->type == SW_IMAGE_INPUT_CHAR) {
            const uint32_t ch = ev->codepoint;
            const bool isHex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                               (ch >= 'A' && ch <= 'F') || (ch == '#' && g_hexDraft.empty());
            if (isHex && g_hexDraft.size() < 7) {
                g_hexDraft.push_back(static_cast<char>(ch));
                g_dirty = true;
            }
        }
    }
}

void OnEvent(const SwEvent* ev, void*) {
    if (!ev || !g_host) return;
    if (ev->type == SW_EVENT_ACTION && ev->handle == g_toggleAction && ev->value == 1) {
        const bool next = !g_panelVisible.load(std::memory_order_relaxed);
        g_panelVisible.store(next, std::memory_order_relaxed);
        if (g_image) g_host->api->image->setVisible(g_host, g_image, next);
        std::lock_guard<std::mutex> lock(g_uiMutex);
        g_dirty = true;
    }
}

void OnTick(void*) {
    if (!g_host || !g_image || !g_panelVisible.load(std::memory_order_relaxed)) return;
    const uintptr_t ed = g_editor.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lock(g_uiMutex);

    if (ed && PaintUiReady(ed)) {
        const uint32_t cur = Rd<uint32_t>(ed + off::ED_PAINT_COLOR);
        if (cur != g_lastColor && !g_pendingColorValid.load(std::memory_order_relaxed) && g_dragChannel == -1) {
            g_lastColor = cur;
            g_dirty = true;
        }
        std::vector<uintptr_t> slots;
        if (GetPaletteSlots(ed, slots)) {
            if (slots.size() != g_cachedPalette.size()) g_dirty = true;
            g_cachedPalette.resize(slots.size());
            for (size_t i = 0; i < slots.size(); ++i) {
                const uint32_t v = Rd<uint32_t>(slots[i]);
                if (v != g_cachedPalette[i]) {
                    g_cachedPalette[i] = v;
                    g_dirty = true;
                }
            }
        }
        std::vector<uintptr_t> pre;
        if (ReadRingElems(ed + off::ED_PRESETS, 4, pre)) {
            if (pre.size() != g_cachedPresets.size()) g_dirty = true;
            g_cachedPresets.resize(pre.size());
            for (size_t i = 0; i < pre.size(); ++i) {
                const uint32_t v = Rd<uint32_t>(pre[i]);
                if (v != g_cachedPresets[i]) {
                    g_cachedPresets[i] = v;
                    g_dirty = true;
                }
            }
        }
    }

    if (g_dirty) {
        RenderPanel();
    }
}

void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    if (strcmp(key, "toggle_panel") == 0 && value != 0.0) {
        const bool next = !g_panelVisible.load(std::memory_order_relaxed);
        g_panelVisible.store(next, std::memory_order_relaxed);
        if (g_host && g_image) g_host->api->image->setVisible(g_host, g_image, next);
        std::lock_guard<std::mutex> lock(g_uiMutex);
        g_dirty = true;
    } else if (strcmp(key, "save_palette") == 0) {
        const bool on = (value != 0.0);
        g_savePalette.store(on, std::memory_order_relaxed);
        if (on) LoadPaletteFromStorage();
    }
}

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host) || !swqol::HasHookInline(host) || !swqol::HasCodeAllocNear(host)) {
        if (host && host->log) host->log(host->modId, "required native hook APIs unavailable");
        return false;
    }
    if (host->api->structSize < offsetof(SwEngineApi, image) + sizeof(host->api->image) ||
        !host->api->image || !host->api->runtime || !host->api->input) {
        swqol::Logf(host, "image/runtime/input APIs unavailable");
        return false;
    }
    g_host = host;

    uint8_t* setColorAddr = swqol::FindSig(host, kSigSetPaintColor, kMaskSetPaintColor, "set_paint_color");
    if (!setColorAddr) {
        swqol::Logf(host, "set_paint_color signature failed");
        return false;
    }
    g_setPaintColor = reinterpret_cast<SetPaintColorFn>(setColorAddr);

    if (host->api->structSize < offsetof(SwEngineApi, services) + sizeof(host->api->services) ||
        !host->api->services || !host->api->services->get) {
        swqol::Logf(host, "services API unavailable");
        return false;
    }
    const void* svc = nullptr;
    if (host->api->services->get(host, SWQOL_EDITOR_HOOKS_SERVICE, SWQOL_EDITOR_HOOKS_VERSION, &svc, nullptr, nullptr) != SW_OK || !svc) {
        swqol::Logf(host, "swqol.editor_hooks service unavailable (enable editor_hooks mod)");
        return false;
    }
    g_edHooks = static_cast<const SwEditorHooksApi*>(svc);
    g_edHooks->addUpdateCallback(host, &EditorUpdateCb, nullptr, &g_cbUpdate);
    g_edHooks->addDtorCallback(host, &EditorDtorCb, nullptr, &g_cbDtor);

    // Settings
    const SwSettingDesc descs[] = {
        swqol::MakeButton("toggle_panel", "Show / Hide Paint Picker", "Toggle the floating paint color panel (hotkey: F10)."),
        swqol::MakeToggle("save_palette", "Save Custom Palette", "Persist custom palette colors across sessions.", false),
    };
    host->api->settings->registerPage(host, "Editor Paint Picker", descs, 2, &OnSettingChanged, nullptr, &g_page);
    bool savePal = false;
    host->api->settings->getBool(host, "save_palette", &savePal);
    g_savePalette.store(savePal, std::memory_order_relaxed);
    if (savePal) LoadPaletteFromStorage();

    // Hotkey F10
    if (host->api->input->registerAction(host, "editor_paint.toggle", &g_toggleAction) == SW_OK) {
        host->api->input->bindKey(host, g_toggleAction, VK_F10, 0);
    }
    host->api->runtime->subscribe(host, SW_EVENT_MASK(SW_EVENT_ACTION), &OnEvent, nullptr, &g_eventSub);

    // Floating overlay image on editor surface
    g_canvas.Resize(kPanelW, kPanelH);
    if (host->api->image->create(host, SW_SURFACE_EDITOR, kPanelW, kPanelH, SW_IMAGE_RGBA8,
                                 SW_IMAGE_FLAG_NEAREST, &g_image) == SW_OK && g_image) {
        UpdateImageRect();
        if (host->api->image->setInputCallback) {
            host->api->image->setInputCallback(host, g_image, &OnImageInput, nullptr);
        }
        host->api->image->setVisible(host, g_image, false);
        RenderPanel();
    }

    host->api->runtime->schedule(host, 0.03, 0.03, &OnTick, nullptr, &g_tickTask);
    swqol::Logf(host, "loaded (F10 to toggle Paint Picker)");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (!g_host) return;
    if (g_tickTask && g_host->api->runtime) g_host->api->runtime->cancelTask(g_host, g_tickTask);
    if (g_eventSub && g_host->api->runtime) g_host->api->runtime->unsubscribe(g_host, g_eventSub);
    if (g_image && g_host->api->image) g_host->api->image->destroy(g_host, g_image);
    if (g_edHooks) {
        if (g_cbUpdate) g_edHooks->removeCallback(g_host, g_cbUpdate);
        if (g_cbDtor)   g_edHooks->removeCallback(g_host, g_cbDtor);
    }
    g_cbUpdate = g_cbDtor = 0;
    g_edHooks = nullptr;
    g_editor.store(0, std::memory_order_release);
    if (g_page && g_host->api->settings->unregisterPage) {
        g_host->api->settings->unregisterPage(g_host, g_page);
    }
    g_page = 0;
    g_image = 0;
    g_tickTask = 0;
    g_eventSub = 0;
    g_host = nullptr;
}
