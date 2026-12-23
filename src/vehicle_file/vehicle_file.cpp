// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/CircuitButKerbin/sw-qol-suite (src/tweaks/vehicle_file.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
// Port of coral/sw-qol-suite/src/tweaks/vehicle_file.rs for StormFabric.
//
// Lets you load a vehicle .xml from anywhere on disk into the workbench
// ("Load File") or into the selection tool ("Import File") by invoking the
// editor's own UI_EVENT_FILE_CHOSEN handler with a synthetic load-menu entry.
//
// Controls:
//   - F7 (or Mods -> Settings button): show/hide the floating panel
//   - Load File / Import File buttons in the panel or Mods -> Settings

#include "swqol_common.h"
#include "swqol_editor_hooks.h"
#include "swqol_panel.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// Game structure offsets (1.15.28)
// ---------------------------------------------------------------------------
namespace off {
constexpr size_t ED_MODE          = 0x0eb4; // i32
constexpr size_t ED_SELECT_STATE  = 0x1018; // i32
constexpr size_t ED_LOAD_CONTENT  = 0x13e4; // u8
constexpr size_t ED_VT_UI_EVENT   = 0x00a0; // vtable slot 20

constexpr int32_t MODE_SELECT          = 8;
constexpr int32_t MODE_MICROCONTROLLER = 9;
constexpr int32_t SELECT_SELECTING     = 0;

constexpr uint32_t UI_EVENT_FILE_CHOSEN = 0x11;
constexpr uint32_t FILE_STORE_AS_IS     = 2;

constexpr size_t ENTRY_SIZE  = 0x100;
constexpr size_t ENTRY_STORE = 0x0b0;
constexpr size_t ENTRY_NAME  = 0x0c8;
constexpr size_t ENTRY_PATH  = 0x0e8;
}  // namespace off

// ---------------------------------------------------------------------------
// Signatures (from coral/sw-qol-suite/src/internals/aob.rs)
// ---------------------------------------------------------------------------
// LOAD_MENU_SELECTED_ENTRY (1.15.27)
const uint8_t kSigSelectedEntry[] = {
    0x8b,0x81,0xe0,0x00,0x00,0x00,
    0x83,0xf8,0x01,
    0x75,0x16,
    0x48,0x8b,0x81,0x98,0x00,0x00,0x00,
    0x48,0x8b,0x80,0xa0,0x00,0x00,0x00,
    0x48,0x8b,0x80,0xa0,0x00,0x00,0x00,
    0xc3,
    0x83,0xf8,0x02,
    0x75,0x16,
    0x48,0x8b,0x81,0xa0,0x00,0x00,0x00
};
const uint8_t kMaskSelectedEntry[] = {
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xFF,
    0xFF,0xFF,0xFF,
    0xFF,0xFF,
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
// Helpers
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

void WriteMmString(uint8_t* at, const std::string& text) {
    const char* ptr = text.c_str();
    const uint32_t len = static_cast<uint32_t>(text.size());
    const uint32_t cap = len + 1;
    memcpy(at, &ptr, sizeof(ptr));
    memcpy(at + 8, &len, sizeof(len));
    memcpy(at + 12, &cap, sizeof(cap));
}

bool WideToAcp(const std::wstring& w, std::string* out) {
    if (w.empty()) {
        out->clear();
        return true;
    }
    BOOL usedDefault = FALSE;
    const int needed = WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, nullptr, 0, nullptr, &usedDefault);
    if (needed <= 0 || usedDefault) return false;
    std::string buf(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.c_str(), -1, &buf[0], needed, nullptr, &usedDefault);
    if (usedDefault) return false;
    *out = std::move(buf);
    return true;
}

// ---------------------------------------------------------------------------
// Types & globals
// ---------------------------------------------------------------------------
using SelectedEntryFn = uintptr_t(__fastcall*)(uintptr_t menu);
using EditorUpdateFn  = void(__fastcall*)(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5);
using EditorDtorFn    = uintptr_t(__fastcall*)(uintptr_t editor, uint32_t flags);
using UiEventFn       = void(__fastcall*)(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uint32_t ev);
using GetOpenFileNameWFn = BOOL(WINAPI*)(LPOPENFILENAMEW);

const SwModHost* g_host = nullptr;
const SwEditorHooksApi* g_edHooks = nullptr;
SwHandle g_page = 0;
SwHandle g_hookSelected = 0;
SwHandle g_cbUpdate = 0;
SwHandle g_cbDtor = 0;
SwHandle g_image = 0;
SwHandle g_toggleAction = 0;
SwHandle g_eventSub = 0;
SwHandle g_tickTask = 0;

SelectedEntryFn g_origSelected = nullptr;
void* g_relaySelected = nullptr;

std::atomic<uintptr_t> g_editor{0};
std::atomic<uintptr_t> g_entryOverride{0};
std::atomic<bool> g_picking{false};
std::atomic<bool> g_panelVisible{false};

struct Request {
    std::string path;
    std::string name;
    bool importMode = false;
};

std::mutex g_reqMutex;
bool g_hasReq = false;
Request g_req;
std::string g_statusMsg;

// Panel geometry
constexpr int kPanelW = 280;
constexpr int kPanelH = 128;
constexpr int kTitleH = 28;
swqol_ui::Canvas g_canvas;
std::mutex g_uiMutex;
bool g_dirty = true;
float g_panelX = 24.0f;
float g_panelY = 360.0f;
bool g_dragging = false;
float g_dragOffX = 0.0f;
float g_dragOffY = 0.0f;
int g_hoverId = -1; // 1 close, 2 load, 3 import

bool CanLoad(uintptr_t editor) {
    return OkPtr(editor) && Rd<int32_t>(editor + off::ED_MODE) != off::MODE_MICROCONTROLLER;
}

bool CanImport(uintptr_t editor) {
    return OkPtr(editor) &&
           Rd<int32_t>(editor + off::ED_MODE) == off::MODE_SELECT &&
           Rd<int32_t>(editor + off::ED_SELECT_STATE) == off::SELECT_SELECTING;
}

void SetStatus(const char* msg) {
    std::lock_guard<std::mutex> lock(g_reqMutex);
    g_statusMsg = msg ? msg : "";
    g_dirty = true;
}

// ---------------------------------------------------------------------------
// File picker worker thread
// ---------------------------------------------------------------------------
void PickWorker(bool importMode) {
    HMODULE comdlg = LoadLibraryA("comdlg32.dll");
    auto fn = comdlg ? reinterpret_cast<GetOpenFileNameWFn>(GetProcAddress(comdlg, "GetOpenFileNameW")) : nullptr;
    if (!fn) {
        SetStatus("comdlg32.dll unavailable");
        g_picking.store(false, std::memory_order_release);
        return;
    }

    wchar_t fileBuf[MAX_PATH * 4] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Vehicle (*.xml)\0*.xml\0All files (*.*)\0*.*\0\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(sizeof(fileBuf) / sizeof(fileBuf[0]));
    ofn.lpstrTitle = importMode ? L"Import vehicle XML" : L"Load vehicle XML";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (fn(&ofn)) {
        std::wstring full(fileBuf);
        for (auto& ch : full) {
            if (ch == L'\\') ch = L'/';
        }
        const size_t slash = full.find_last_of(L'/');
        std::wstring stem = (slash == std::wstring::npos) ? full : full.substr(slash + 1);
        const size_t dot = stem.find_last_of(L'.');
        if (dot != std::wstring::npos) stem = stem.substr(0, dot);

        std::string acpPath, acpName;
        if (WideToAcp(full, &acpPath) && WideToAcp(stem, &acpName)) {
            std::lock_guard<std::mutex> lock(g_reqMutex);
            g_req.path = std::move(acpPath);
            g_req.name = std::move(acpName);
            g_req.importMode = importMode;
            g_hasReq = true;
            g_statusMsg.clear();
            g_dirty = true;
        } else {
            SetStatus("Path has unsupported chars");
        }
    }

    if (comdlg) FreeLibrary(comdlg);
    g_picking.store(false, std::memory_order_release);
    g_dirty = true;
}

void StartPicking(bool importMode) {
    bool expected = false;
    if (!g_picking.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
    SetStatus("Choosing file...");
    std::thread(PickWorker, importMode).detach();
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
uintptr_t __fastcall SelectedEntryHook(uintptr_t menu) {
    const uintptr_t ov = g_entryOverride.load(std::memory_order_acquire);
    return ov ? ov : g_origSelected(menu);
}

void EditorUpdateCb(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, void*) {
    g_editor.store(editor, std::memory_order_release);

    Request req;
    bool have = false;
    if (g_reqMutex.try_lock()) {
        if (g_hasReq) {
            req = std::move(g_req);
            g_hasReq = false;
            have = true;
        }
        g_reqMutex.unlock();
    }

    if (have && OkPtr(editor)) {
        const bool allowed = req.importMode ? CanImport(editor) : CanLoad(editor);
        if (!allowed) {
            SetStatus(req.importMode ? "Enter empty select tool" : "Exit MC editor first");
        } else {
            alignas(8) uint8_t entry[off::ENTRY_SIZE] = {};
            const uint32_t store = off::FILE_STORE_AS_IS;
            memcpy(entry + off::ENTRY_STORE, &store, sizeof(store));
            WriteMmString(entry + off::ENTRY_NAME, req.name);
            WriteMmString(entry + off::ENTRY_PATH, req.path);

            Wr<uint8_t>(editor + off::ED_LOAD_CONTENT, req.importMode ? 1 : 0);

            const uintptr_t vtable = Rd<uintptr_t>(editor);
            if (OkPtr(vtable)) {
                const UiEventFn onEvent = Rd<UiEventFn>(vtable + off::ED_VT_UI_EVENT);
                if (onEvent) {
                    g_entryOverride.store(reinterpret_cast<uintptr_t>(entry), std::memory_order_release);
                    onEvent(editor, a2, a3, a4, a5, off::UI_EVENT_FILE_CHOSEN);
                    g_entryOverride.store(0, std::memory_order_release);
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
// Panel UI
// ---------------------------------------------------------------------------
swqol_ui::Rect CloseBtnRect()  { return {kPanelW - 32, 4, 24, 20}; }
swqol_ui::Rect LoadBtnRect()   { return {12, 42, 122, 32}; }
swqol_ui::Rect ImportBtnRect() { return {146, 42, 122, 32}; }

int HitTest(float px, float py) {
    if (CloseBtnRect().Contains(px, py)) return 1;
    if (LoadBtnRect().Contains(px, py)) return 2;
    if (ImportBtnRect().Contains(px, py)) return 3;
    return -1;
}

void UpdateImageRect() {
    if (!g_host || !g_image || !g_host->api->image->setRect) return;
    const SwImageRect rect = {g_panelX, g_panelY, static_cast<float>(kPanelW), static_cast<float>(kPanelH), 0};
    g_host->api->image->setRect(g_host, g_image, &rect);
}

void RenderPanel() {
    if (!g_host || !g_image || !g_panelVisible.load(std::memory_order_relaxed)) return;

    const uintptr_t ed = g_editor.load(std::memory_order_acquire);
    const bool picking = g_picking.load(std::memory_order_acquire);
    const bool canLoad = !picking && CanLoad(ed);
    const bool canImp  = !picking && CanImport(ed);

    g_canvas.Clear(swqol_ui::kColBg);
    g_canvas.StrokeRect(0, 0, kPanelW, kPanelH, swqol_ui::kColBorder);
    g_canvas.FillRect(1, 1, kPanelW - 2, kTitleH - 1, swqol_ui::kColTitleBg);
    g_canvas.Text(10, 7, "Vehicle File", swqol_ui::kColText, 2);
    g_canvas.DrawButton(CloseBtnRect(), "X", g_hoverId == 1, false, 2);

    g_canvas.DrawButton(LoadBtnRect(), "Load XML", canLoad && g_hoverId == 2, false, 1);
    g_canvas.DrawButton(ImportBtnRect(), "Import XML", canImp && g_hoverId == 3, false, 1);

    std::string status;
    {
        std::lock_guard<std::mutex> lock(g_reqMutex);
        status = g_statusMsg;
    }
    if (!ed) {
        g_canvas.Text(12, 86, "Open workbench first.", swqol_ui::kColWarn, 1);
    } else if (!status.empty()) {
        g_canvas.Text(12, 86, status.c_str(), swqol_ui::kColDim, 1);
    } else {
        g_canvas.Text(12, 86, "F7: toggle panel", swqol_ui::kColDim, 1);
    }

    g_canvas.Upload(g_host, g_image);
    g_dirty = false;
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
    if (ev->type == SW_IMAGE_INPUT_MOUSE_DOWN && ev->button == SW_IMAGE_BUTTON_LEFT) {
        const int h = HitTest(ev->x, ev->y);
        if (h == -1 && ev->y < kTitleH) {
            g_dragging = true;
            g_dragOffX = ev->x;
            g_dragOffY = ev->y;
            return;
        }
        const uintptr_t ed = g_editor.load(std::memory_order_acquire);
        if (h == 1) {
            g_panelVisible.store(false, std::memory_order_relaxed);
            g_host->api->image->setVisible(g_host, g_image, false);
        } else if (h == 2 && CanLoad(ed)) {
            StartPicking(false);
        } else if (h == 3 && CanImport(ed)) {
            StartPicking(true);
        }
        return;
    }
    if (ev->type == SW_IMAGE_INPUT_MOUSE_UP && ev->button == SW_IMAGE_BUTTON_LEFT) {
        g_dragging = false;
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
    std::lock_guard<std::mutex> lock(g_uiMutex);
    if (g_dirty) RenderPanel();
}

void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key || value == 0.0) return;
    if (strcmp(key, "toggle_panel") == 0) {
        const bool next = !g_panelVisible.load(std::memory_order_relaxed);
        g_panelVisible.store(next, std::memory_order_relaxed);
        if (g_host && g_image) g_host->api->image->setVisible(g_host, g_image, next);
        std::lock_guard<std::mutex> lock(g_uiMutex);
        g_dirty = true;
    } else if (strcmp(key, "load_file") == 0) {
        StartPicking(false);
    } else if (strcmp(key, "import_file") == 0) {
        StartPicking(true);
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

    uint8_t* selAddr = swqol::FindSig(host, kSigSelectedEntry, kMaskSelectedEntry, "load_menu_selected_entry");
    if (!selAddr) {
        swqol::Logf(host, "load_menu_selected_entry signature failed");
        return false;
    }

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

    g_relaySelected = MakeRelay(host, selAddr, reinterpret_cast<uintptr_t>(&SelectedEntryHook));
    if (!g_relaySelected) {
        swqol::Logf(host, "codeAllocNear failed");
        return false;
    }

    const auto* n = host->api->native;
    void* orig = nullptr;
    if (n->hookInline(host, selAddr, g_relaySelected, kSigSelectedEntry, 6, &orig, &g_hookSelected) != SW_OK || !orig) return false;
    g_origSelected = reinterpret_cast<SelectedEntryFn>(orig);

    g_edHooks->addUpdateCallback(host, &EditorUpdateCb, nullptr, &g_cbUpdate);
    g_edHooks->addDtorCallback(host, &EditorDtorCb, nullptr, &g_cbDtor);

    const SwSettingDesc descs[] = {
        swqol::MakeButton("toggle_panel", "Show / Hide Panel", "Toggle the floating Vehicle File panel (hotkey: F7)."),
        swqol::MakeButton("load_file", "Load Vehicle XML...", "Load a vehicle .xml from anywhere on disk into the workbench."),
        swqol::MakeButton("import_file", "Import Vehicle XML...", "Import a vehicle .xml into the selection tool."),
    };
    host->api->settings->registerPage(host, "Vehicle File Loader", descs, 3, &OnSettingChanged, nullptr, &g_page);

    if (host->api->input->registerAction(host, "vehicle_file.toggle", &g_toggleAction) == SW_OK) {
        host->api->input->bindKey(host, g_toggleAction, VK_F7, 0);
    }
    host->api->runtime->subscribe(host, SW_EVENT_MASK(SW_EVENT_ACTION), &OnEvent, nullptr, &g_eventSub);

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
    swqol::Logf(host, "loaded (F7 to toggle Vehicle File panel)");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (!g_host) return;
    if (g_tickTask && g_host->api->runtime) g_host->api->runtime->cancelTask(g_host, g_tickTask);
    if (g_eventSub && g_host->api->runtime) g_host->api->runtime->unsubscribe(g_host, g_eventSub);
    if (g_image && g_host->api->image) g_host->api->image->destroy(g_host, g_image);
    const auto* n = g_host->api->native;
    if (g_hookSelected) n->hookRestore(g_host, g_hookSelected);
    g_hookSelected = 0;
    if (g_edHooks) {
        if (g_cbUpdate) g_edHooks->removeCallback(g_host, g_cbUpdate);
        if (g_cbDtor)   g_edHooks->removeCallback(g_host, g_cbDtor);
    }
    g_cbUpdate = g_cbDtor = 0;
    g_edHooks = nullptr;
    g_entryOverride.store(0, std::memory_order_release);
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
