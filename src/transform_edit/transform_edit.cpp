// Port of swqolsuite2/src/tweaks/transform_edit.rs for StormFabric.
//
// Uses a floating in-editor overlay built with StormFabric's SwImageApi
// (`SW_SURFACE_EDITOR`) so you can edit the 3x3 placement rotation matrix
// directly in the vehicle editor without opening the Mods menu.
//
// Controls inside the editor:
//   - F8 (or Mods -> Settings toggle): show/hide the floating panel
//   - Click a matrix cell to type an integer (Enter commits, Esc cancels)
//   - - / + buttons or Numpad 1-9 (hold Left Alt to decrement)
//   - Reset button or Numpad 0 resets to identity
//   - Shift+Ctrl+Click (when enabled) copies a block's transform matrix & flip variant

#include "swqol_common.h"
#include "swqol_panel.h"

#include <atomic>
#include <mutex>
#include <windows.h>

namespace {

// Transform layout from swqolsuite2/src/types/mod.rs.
struct Transform {
    uint8_t pad1[0x78];
    int32_t rotPrev[9];
    int32_t rotCur[9];
    float rotCurF[9];
};

using UpdateQuatFn = void(__fastcall*)(Transform*);
using EditorDtorFn = uintptr_t(__fastcall*)(uintptr_t, uint32_t);
using SetPlacingFn = void(__fastcall*)(uintptr_t editor, void* componentType);

const SwModHost* g_host = nullptr;
SwHandle g_page = 0;
SwHandle g_hookUpdateQuat = 0;
SwHandle g_hookEditorDtor = 0;
SwHandle g_image = 0;
SwHandle g_toggleAction = 0;
SwHandle g_eventSub = 0;
SwHandle g_tickTask = 0;

UpdateQuatFn g_origUpdateQuat = nullptr;
EditorDtorFn g_origEditorDtor = nullptr;
SetPlacingFn g_setPlacingFn = nullptr;

void* g_updateQuatRelay = nullptr;
void* g_safetyStub = nullptr;
void* g_ctrlClickStub = nullptr;

swqol::PatchSite g_slerpPatch;
swqol::PatchSite g_safetyPatch;
swqol::PatchSite g_ctrlClickPatch;

std::atomic<bool> g_enabled{true};
std::atomic<bool> g_shiftCopy{true};
std::atomic<bool> g_panelVisible{true};
std::atomic<bool> g_slerpDisabled{false};
std::atomic<bool> g_pendingApply{false};
std::atomic<Transform*> g_transform{nullptr};

int32_t g_pendingMatrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
std::mutex g_uiMutex;

// Overlay geometry & state
constexpr int kPanelW = 420;
constexpr int kPanelH = 224;
constexpr int kTitleH = 28;
swqol_ui::Canvas g_canvas;
bool g_dirty = true;
float g_panelX = 24.0f;
float g_panelY = 120.0f;
bool g_dragging = false;
float g_dragOffX = 0.0f;
float g_dragOffY = 0.0f;

int g_hoverId = -1;       // 0..8 input, 10..18 minus, 20..28 plus, 30 reset, 31 close, 32 shift_copy, 33 enabled
int g_focusedCell = -1;   // 0..8 when typing in a cell
std::string g_draft;

int32_t ReadI32(const uint8_t* addr) {
    int32_t v = 0;
    memcpy(&v, addr, sizeof(v));
    return v;
}

bool IsOrthonormal(const int32_t m[9]) {
    auto dot = [](int32_t ax, int32_t ay, int32_t az, int32_t bx, int32_t by, int32_t bz) -> int32_t {
        return ax * bx + ay * by + az * bz;
    };
    const int32_t c1x = m[0], c1y = m[3], c1z = m[6];
    const int32_t c2x = m[1], c2y = m[4], c2z = m[7];
    const int32_t c3x = m[2], c3y = m[5], c3z = m[8];
    const bool norm = dot(c1x, c1y, c1z, c1x, c1y, c1z) == 1 &&
                      dot(c2x, c2y, c2z, c2x, c2y, c2z) == 1 &&
                      dot(c3x, c3y, c3z, c3x, c3y, c3z) == 1;
    const bool ortho = dot(c1x, c1y, c1z, c2x, c2y, c2z) == 0 &&
                       dot(c1x, c1y, c1z, c3x, c3y, c3z) == 0 &&
                       dot(c2x, c2y, c2z, c3x, c3y, c3z) == 0;
    const int32_t det = m[0] * (m[4] * m[8] - m[7] * m[5]) -
                        m[1] * (m[3] * m[8] - m[5] * m[6]) +
                        m[2] * (m[3] * m[7] - m[4] * m[6]);
    return norm && ortho && det >= 0;
}

void ForceUpdateQuat() {
    Transform* tr = g_transform.load(std::memory_order_acquire);
    if (tr && g_origUpdateQuat) {
        g_origUpdateQuat(tr);
    }
}

void CheckOrthonormal(const int32_t m[9]) {
    if (!g_host) return;
    const bool ortho = IsOrthonormal(m);
    const bool curDisabled = g_slerpDisabled.load(std::memory_order_relaxed);
    if (ortho == curDisabled) {
        const bool wantDisable = !curDisabled;
        g_slerpDisabled.store(wantDisable, std::memory_order_relaxed);
        g_slerpPatch.SetApplied(g_host, wantDisable, "quat_slerp");
        g_safetyPatch.SetApplied(g_host, wantDisable, "safety_check");
        if (!wantDisable) {
            ForceUpdateQuat();
        }
    }
}

void WriteMatrix(Transform* tr, const int32_t next[9], bool refreshQuat) {
    if (!tr) return;
    for (int i = 0; i < 9; ++i) {
        tr->rotCur[i] = next[i];
        tr->rotPrev[i] = next[i];
        tr->rotCurF[i] = static_cast<float>(next[i]);
    }
    CheckOrthonormal(next);
    if (refreshQuat) {
        ForceUpdateQuat();
        if (!IsOrthonormal(next)) {
            for (int i = 0; i < 9; ++i) tr->rotCurF[i] = static_cast<float>(next[i]);
        }
    }
    g_dirty = true;
}

void ResetTransform() {
    Transform* tr = g_transform.load(std::memory_order_acquire);
    if (!tr) return;
    static const int32_t kIdentity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    WriteMatrix(tr, kIdentity, true);
}

void AddCell(int idx, int32_t delta) {
    if (!g_enabled.load(std::memory_order_relaxed)) return;
    Transform* tr = g_transform.load(std::memory_order_acquire);
    if (!tr || idx < 0 || idx >= 9) return;
    int32_t next[9];
    memcpy(next, tr->rotCur, sizeof(next));
    const int64_t sum = static_cast<int64_t>(next[idx]) + delta;
    if (sum > INT32_MAX) next[idx] = INT32_MAX;
    else if (sum < INT32_MIN) next[idx] = INT32_MIN;
    else next[idx] = static_cast<int32_t>(sum);
    WriteMatrix(tr, next, false);
}

void __fastcall UpdateQuatHook(Transform* tr) {
    g_origUpdateQuat(tr);
    if (tr && !IsOrthonormal(tr->rotCur)) {
        for (int i = 0; i < 9; ++i) tr->rotCurF[i] = static_cast<float>(tr->rotCur[i]);
    }
    g_transform.store(tr, std::memory_order_release);
}

uintptr_t __fastcall EditorDtorHook(uintptr_t editor, uint32_t flags) {
    g_transform.store(nullptr, std::memory_order_release);
    g_pendingApply.store(false, std::memory_order_release);
    const uintptr_t res = g_origEditorDtor(editor, flags);
    g_transform.store(nullptr, std::memory_order_release);
    g_pendingApply.store(false, std::memory_order_release);
    return res;
}

void __cdecl CtrlClickCallback(uintptr_t component, uintptr_t editor) {
    if (!component || !editor || !g_setPlacingFn) return;
    // ComponentBase::flip_type is at +0x58, matrix is at +0x30.
    // GameStateEditor::placing_flip_type is at +0x15B8.
    void* flipType = *reinterpret_cast<void**>(component + 0x58);
    if (!flipType) return;
    void* componentType = *reinterpret_cast<void**>(flipType);
    g_setPlacingFn(editor, componentType);

    const bool shiftDown = (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0;
    if (shiftDown && g_enabled.load(std::memory_order_relaxed) &&
        g_shiftCopy.load(std::memory_order_relaxed)) {
        memcpy(g_pendingMatrix, reinterpret_cast<const void*>(component + 0x30), sizeof(g_pendingMatrix));
        g_pendingApply.store(true, std::memory_order_release);
        *reinterpret_cast<void**>(editor + 0x15B8) = flipType;
    }
}

void EmitAbsJmp(std::vector<uint8_t>& code, uintptr_t target) {
    // FF 25 00 00 00 00 <u64 target>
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

void EmitAbsCall(std::vector<uint8_t>& code, uintptr_t target) {
    // FF 15 02 00 00 00 EB 08 <u64 target>
    const uint8_t hdr[] = {0xFF, 0x15, 0x02, 0x00, 0x00, 0x00, 0xEB, 0x08};
    code.insert(code.end(), hdr, hdr + sizeof(hdr));
    const uint64_t t = static_cast<uint64_t>(target);
    const auto* p = reinterpret_cast<const uint8_t*>(&t);
    code.insert(code.end(), p, p + 8);
}

bool BuildNearStubs(const SwModHost* host, uint8_t* updateAddr, uint8_t* safetyAddr, uint8_t* ctrlClickAddr) {
    // 1) Relay stub for update_quaternion (so hookInline can use a 5-byte rel32 jump on the 9-byte prologue).
    {
        std::vector<uint8_t> code;
        EmitAbsJmp(code, reinterpret_cast<uintptr_t>(&UpdateQuatHook));
        g_updateQuatRelay = host->api->native->codeAllocNear(host, updateAddr, code.size());
        if (!g_updateQuatRelay) return false;
        memcpy(g_updateQuatRelay, code.data(), code.size());
        FlushInstructionCache(GetCurrentProcess(), g_updateQuatRelay, code.size());
    }

    // 2) safety_check stub (reproduces swqolsuite2's exact zero-increment guard).
    {
        std::vector<uint8_t> code = {
            // Original 17 bytes:
            0x41, 0x03, 0xC6,             // add eax, r14d
            0x8B, 0x4D, 0x18,             // mov ecx, [rbp+0x18]
            0x41, 0x0F, 0xAF, 0xC9,       // imul ecx, r9d
            0x03, 0xC1,                   // add eax, ecx
            0x99,                         // cdq
            0x33, 0xC2,                   // xor eax, edx
            0x2B, 0xC2,                   // sub eax, edx
            // if (eax == 0) eax = 1;
            0x85, 0xC0,                   // test eax, eax
            0xBA, 0x01, 0x00, 0x00, 0x00, // mov edx, 1
            0x0F, 0x44, 0xC2,             // cmovz eax, edx
            0x50,                         // push rax
            // if ([rsp + 8 + 8 + 0x78] == 0) = 1
            0x8B, 0x84, 0x24, 0x88, 0x00, 0x00, 0x00,
            0x85, 0xC0,
            0xBA, 0x01, 0x00, 0x00, 0x00,
            0x0F, 0x44, 0xC2,
            0x89, 0x84, 0x24, 0x88, 0x00, 0x00, 0x00,
            // if ([rbp - 0x68] == 0) = 1
            0x8B, 0x45, 0x98,
            0x85, 0xC0,
            0xBA, 0x01, 0x00, 0x00, 0x00,
            0x0F, 0x44, 0xC2,
            0x89, 0x45, 0x98,
            0x58,                         // pop rax
            0xC3,                         // ret
        };
        g_safetyStub = host->api->native->codeAllocNear(host, safetyAddr, code.size());
        if (!g_safetyStub) return false;
        memcpy(g_safetyStub, code.data(), code.size());
        FlushInstructionCache(GetCurrentProcess(), g_safetyStub, code.size());
    }

    // 3) ctrl_click stub: RCX = component, RSI = editor -> call CtrlClickCallback(component, editor).
    {
        std::vector<uint8_t> code;
        code.push_back(0x48); code.push_back(0x8B); code.push_back(0xD6); // mov rdx, rsi
        code.push_back(0x48); code.push_back(0x83); code.push_back(0xEC); code.push_back(0x28); // sub rsp, 0x28
        EmitAbsCall(code, reinterpret_cast<uintptr_t>(&CtrlClickCallback));
        code.push_back(0x48); code.push_back(0x83); code.push_back(0xC4); code.push_back(0x28); // add rsp, 0x28
        code.push_back(0xC3); // ret
        g_ctrlClickStub = host->api->native->codeAllocNear(host, ctrlClickAddr, code.size());
        if (!g_ctrlClickStub) return false;
        memcpy(g_ctrlClickStub, code.data(), code.size());
        FlushInstructionCache(GetCurrentProcess(), g_ctrlClickStub, code.size());
    }

    return true;
}

// Layout helpers for the floating editor panel.
swqol_ui::Rect CellInputRect(int i) {
    const int r = i / 3, c = i % 3;
    const int x0 = 12 + c * 134;
    const int y0 = 76 + r * 32;
    return {x0, y0, 56, 26};
}
swqol_ui::Rect CellMinusRect(int i) {
    const auto ir = CellInputRect(i);
    return {ir.x + ir.w + 4, ir.y, 24, 26};
}
swqol_ui::Rect CellPlusRect(int i) {
    const auto mr = CellMinusRect(i);
    return {mr.x + mr.w + 3, mr.y, 24, 26};
}
swqol_ui::Rect EnabledCheckRect()   { return {12, 38, 200, 26}; }
swqol_ui::Rect ShiftCheckRect()     { return {220, 38, 188, 26}; }
swqol_ui::Rect ResetBtnRect()       { return {12, 180, 96, 30}; }
swqol_ui::Rect CloseBtnRect()       { return {kPanelW - 30, 3, 24, 22}; }

int HitTest(float x, float y) {
    if (CloseBtnRect().Contains(x, y)) return 31;
    if (EnabledCheckRect().Contains(x, y)) return 33;
    if (ShiftCheckRect().Contains(x, y)) return 32;
    if (ResetBtnRect().Contains(x, y)) return 30;
    for (int i = 0; i < 9; ++i) {
        if (CellInputRect(i).Contains(x, y)) return i;
        if (CellMinusRect(i).Contains(x, y)) return 10 + i;
        if (CellPlusRect(i).Contains(x, y)) return 20 + i;
    }
    return -1;
}

void CommitFocusedCell() {
    if (g_focusedCell < 0 || g_focusedCell >= 9) return;
    Transform* tr = g_transform.load(std::memory_order_acquire);
    if (tr && !g_draft.empty() && g_draft != "-") {
        char* end = nullptr;
        const long long v = strtoll(g_draft.c_str(), &end, 10);
        if (end && end != g_draft.c_str()) {
            int32_t next[9];
            memcpy(next, tr->rotCur, sizeof(next));
            if (v > INT32_MAX) next[g_focusedCell] = INT32_MAX;
            else if (v < INT32_MIN) next[g_focusedCell] = INT32_MIN;
            else next[g_focusedCell] = static_cast<int32_t>(v);
            WriteMatrix(tr, next, true);
        }
    }
    g_focusedCell = -1;
    g_draft.clear();
    g_dirty = true;
}

void RenderPanel() {
    if (!g_host || !g_image || !g_panelVisible.load(std::memory_order_relaxed)) return;

    g_canvas.Clear(swqol_ui::kColBg);
    g_canvas.StrokeRect(0, 0, kPanelW, kPanelH, swqol_ui::kColBorder);
    g_canvas.FillRect(1, 1, kPanelW - 2, kTitleH - 1, swqol_ui::kColTitleBg);
    g_canvas.Text(10, 7, "Placement Transform", swqol_ui::kColText, 2);
    g_canvas.DrawButton(CloseBtnRect(), "X", g_hoverId == 31, false, 2);

    g_canvas.DrawCheckbox(EnabledCheckRect(), "Enabled",
                          g_enabled.load(std::memory_order_relaxed), g_hoverId == 33, 2);
    g_canvas.DrawCheckbox(ShiftCheckRect(), "Shift Copy",
                          g_shiftCopy.load(std::memory_order_relaxed), g_hoverId == 32, 2);

    Transform* tr = g_transform.load(std::memory_order_acquire);
    if (!tr) {
        g_canvas.Text(12, 92, "Rotate a block in editor", swqol_ui::kColWarn, 2);
        g_canvas.Text(12, 118, "to capture its transform.", swqol_ui::kColDim, 2);
    } else {
        char buf[32];
        for (int i = 0; i < 9; ++i) {
            const auto ir = CellInputRect(i);
            const bool foc = (g_focusedCell == i);
            if (foc) {
                snprintf(buf, sizeof(buf), "%s_", g_draft.c_str());
            } else {
                snprintf(buf, sizeof(buf), "%d", tr->rotCur[i]);
            }
            g_canvas.DrawInputBox(ir, buf, foc, g_hoverId == i, 2);
            g_canvas.DrawButton(CellMinusRect(i), "-", g_hoverId == 10 + i, false, 2);
            g_canvas.DrawButton(CellPlusRect(i), "+", g_hoverId == 20 + i, false, 2);
            snprintf(buf, sizeof(buf), "%d", i + 1);
            g_canvas.Text(CellPlusRect(i).x + 28, ir.y + 6, buf, swqol_ui::kColDim, 2);
        }
    }

    g_canvas.DrawButton(ResetBtnRect(), "Reset", g_hoverId == 30, false, 2);
    g_canvas.Text(120, 188, "F8: Toggle  Numpad 1-9/0", swqol_ui::kColDim, 2);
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
        const int h = HitTest(ev->x, ev->y);
        if (h != g_hoverId) {
            g_hoverId = h;
            g_dirty = true;
        }
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_MOUSE_LEAVE) {
        if (g_hoverId != -1) {
            g_hoverId = -1;
            g_dirty = true;
        }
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
        if (h != g_focusedCell && g_focusedCell != -1) {
            CommitFocusedCell();
        }
        if (h == 31) {
            g_panelVisible.store(false, std::memory_order_relaxed);
            g_host->api->image->setVisible(g_host, g_image, false);
            if (g_host->api->image->setKeyboardFocus) g_host->api->image->setKeyboardFocus(g_host, g_image, false);
        } else if (h == 33) {
            const bool next = !g_enabled.load(std::memory_order_relaxed);
            g_enabled.store(next, std::memory_order_relaxed);
            if (!next) ResetTransform();
            g_dirty = true;
        } else if (h == 32) {
            g_shiftCopy.store(!g_shiftCopy.load(std::memory_order_relaxed), std::memory_order_relaxed);
            g_dirty = true;
        } else if (h == 30) {
            ResetTransform();
        } else if (h >= 0 && h < 9) {
            Transform* tr = g_transform.load(std::memory_order_acquire);
            if (tr) {
                g_focusedCell = h;
                char buf[32];
                snprintf(buf, sizeof(buf), "%d", tr->rotCur[h]);
                g_draft = buf;
                g_dirty = true;
            }
        } else if (h >= 10 && h < 19) {
            AddCell(h - 10, -1);
        } else if (h >= 20 && h < 29) {
            AddCell(h - 20, 1);
        }
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_MOUSE_UP && ev->button == SW_IMAGE_BUTTON_LEFT) {
        g_dragging = false;
        return;
    }

    if (ev->type == SW_IMAGE_INPUT_BLUR) {
        if (g_focusedCell != -1) CommitFocusedCell();
        return;
    }

    if (g_focusedCell != -1) {
        if (ev->type == SW_IMAGE_INPUT_KEY_DOWN) {
            if (ev->virtualKey == VK_RETURN) {
                CommitFocusedCell();
            } else if (ev->virtualKey == VK_ESCAPE) {
                g_focusedCell = -1;
                g_draft.clear();
                g_dirty = true;
            } else if (ev->virtualKey == VK_BACK) {
                if (!g_draft.empty()) g_draft.pop_back();
                g_dirty = true;
            }
        } else if (ev->type == SW_IMAGE_INPUT_CHAR) {
            const uint32_t ch = ev->codepoint;
            if ((ch >= '0' && ch <= '9') || (ch == '-' && g_draft.empty())) {
                if (g_draft.size() < 8) g_draft.push_back(static_cast<char>(ch));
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

void PollTimer(void*) {
    if (!g_host) return;

    // Apply eyedropped matrix queued from Shift+Ctrl+Click.
    if (g_pendingApply.load(std::memory_order_acquire)) {
        Transform* tr = g_transform.load(std::memory_order_acquire);
        if (tr) {
            WriteMatrix(tr, g_pendingMatrix, true);
            g_pendingApply.store(false, std::memory_order_release);
        }
    }

    // Check orthonormal status periodically.
    if (Transform* tr = g_transform.load(std::memory_order_acquire)) {
        CheckOrthonormal(tr->rotCur);
    }

    // Handle Numpad 1-9/0 when panel isn't actively typing in a cell.
    static bool prevNum[10] = {};
    if (g_enabled.load(std::memory_order_relaxed) && g_focusedCell == -1) {
        const int32_t delta = (GetAsyncKeyState(VK_LMENU) & 0x8000) ? -1 : 1;
        static const int kVkToIdx[10] = {-1, 6, 7, 8, 3, 4, 5, 0, 1, 2};
        for (int n = 0; n <= 9; ++n) {
            const bool down = (GetAsyncKeyState(VK_NUMPAD0 + n) & 0x8000) != 0;
            if (down && !prevNum[n]) {
                if (n == 0) ResetTransform();
                else AddCell(kVkToIdx[n], delta);
            }
            prevNum[n] = down;
        }
    }

    std::lock_guard<std::mutex> lock(g_uiMutex);
    static Transform* s_lastTr = nullptr;
    static int32_t s_lastMat[9] = {};
    Transform* tr = g_transform.load(std::memory_order_acquire);
    if (tr != s_lastTr) {
        s_lastTr = tr;
        if (tr) memcpy(s_lastMat, tr->rotCur, sizeof(s_lastMat));
        g_dirty = true;
    } else if (tr && memcmp(s_lastMat, tr->rotCur, sizeof(s_lastMat)) != 0) {
        memcpy(s_lastMat, tr->rotCur, sizeof(s_lastMat));
        g_dirty = true;
    }

    if (g_dirty && g_panelVisible.load(std::memory_order_relaxed)) {
        RenderPanel();
    }
}

void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    std::lock_guard<std::mutex> lock(g_uiMutex);
    if (strcmp(key, "transform_edit_enabled") == 0) {
        const bool want = (value != 0.0);
        g_enabled.store(want, std::memory_order_relaxed);
        if (!want) ResetTransform();
        g_dirty = true;
    } else if (strcmp(key, "shift_copies_transform") == 0) {
        g_shiftCopy.store(value != 0.0, std::memory_order_relaxed);
        g_dirty = true;
    } else if (strcmp(key, "show_panel") == 0) {
        const bool next = !g_panelVisible.load(std::memory_order_relaxed);
        g_panelVisible.store(next, std::memory_order_relaxed);
        if (g_image && g_host) g_host->api->image->setVisible(g_host, g_image, next);
        g_dirty = true;
    }
}

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    if (!swqol::HasHookInline(host) || !swqol::HasCodeAllocNear(host)) {
        swqol::Logf(host, "hookInline/codeAllocNear unavailable");
        return false;
    }
    if (host->api->structSize < offsetof(SwEngineApi, image) + sizeof(host->api->image) ||
        !host->api->image || !host->api->image->create || !host->api->image->setInputCallback) {
        swqol::Logf(host, "SwImageApi unavailable");
        return false;
    }
    if (!host->api->runtime ||
        !(host->api->runtime->capabilities() & SW_CAP_NATIVE_IMAGE)) {
        swqol::Logf(host, "SW_CAP_NATIVE_IMAGE not available");
        return false;
    }

    g_host = host;

    static const uint8_t kUpdateQuatBytes[] = {
        0x40, 0x53,
        0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,
        0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,
        0x48, 0x33, 0xC4,
        0x48, 0x89, 0x44, 0x24, 0x70,
        0x48, 0x8B, 0xD9,
        0xC7, 0x81, 0x1C, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t kUpdateQuatMask[] = {
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };
    uint8_t* updateQuatAddr = swqol::FindSig(host, kUpdateQuatBytes, kUpdateQuatMask, "update_quaternion");
    if (!updateQuatAddr) return false;

    static const uint8_t kDtorNewBytes[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08,
        0x57,
        0x48, 0x83, 0xEC, 0x20,
        0x8B, 0xDA,
        0x48, 0x8B, 0xF9,
        0xE8, 0x00, 0x00, 0x00, 0x00,
        0xF6, 0xC3, 0x01,
        0x74, 0x00,
        0xBA, 0x30, 0x9D, 0x00, 0x00
    };
    static const uint8_t kDtorNewMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF,
        0xFF, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF
    };
    uint8_t* editorDtorAddr = swqol::FindSig(host, kDtorNewBytes, kDtorNewMask, "editor_destructor");
    if (!editorDtorAddr) return false;

    static const uint8_t kSlerpBytes[] = {
        0x48, 0x8D, 0x93, 0xC0, 0x00, 0x00, 0x00,
        0x48, 0x8D, 0x4C, 0x24, 0x20,
        0xE8, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t kSlerpMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00
    };
    uint8_t* slerpAddr = swqol::FindSig(host, kSlerpBytes, kSlerpMask, "quat_slerp_call");
    if (!slerpAddr) return false;

    static const uint8_t kSafetyBytes[] = {
        0x41, 0x03, 0xC6,
        0x8B, 0x4D, 0x18,
        0x41, 0x0F, 0xAF, 0xC9,
        0x03, 0xC1,
        0x99,
        0x33, 0xC2,
        0x2B, 0xC2
    };
    static const uint8_t kSafetyMask[] = {
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF,
        0xFF,
        0xFF, 0xFF,
        0xFF, 0xFF
    };
    uint8_t* safetyAddr = swqol::FindSig(host, kSafetyBytes, kSafetyMask, "safety_check");
    if (!safetyAddr) return false;

    static const uint8_t kCtrlBytes[] = {
        0x48, 0x8B, 0x51, 0x58,
        0x48, 0x8B, 0x12,
        0x48, 0x8B, 0xCE,
        0xE8, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t kCtrlMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF,
        0xFF, 0x00, 0x00, 0x00, 0x00
    };
    uint8_t* ctrlAddr = swqol::FindSig(host, kCtrlBytes, kCtrlMask, "ctrl_click");
    if (!ctrlAddr) return false;

    // Decode set_placing_component target from `E8 rel32` at ctrlAddr+10..15.
    const uintptr_t setPlacingAddr =
        reinterpret_cast<uintptr_t>(ctrlAddr + 15) + static_cast<intptr_t>(ReadI32(ctrlAddr + 11));
    g_setPlacingFn = reinterpret_cast<SetPlacingFn>(setPlacingAddr);

    if (!BuildNearStubs(host, updateQuatAddr, safetyAddr, ctrlAddr)) {
        swqol::Logf(host, "failed to allocate near code stubs");
        return false;
    }

    // Patch 1: NOP the quaternion_to_matrix3f CALL (5 bytes at slerpAddr+12).
    static const uint8_t kNop5[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
    if (!g_slerpPatch.Capture(host, slerpAddr + 12, kNop5, 5, "quat_slerp")) return false;

    // Patch 2: call g_safetyStub (5 bytes E8 rel32 + 12 NOPs).
    {
        uint8_t patch[17];
        memset(patch, 0x90, sizeof(patch));
        int32_t rel = 0;
        if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(safetyAddr + 5),
                              reinterpret_cast<uintptr_t>(g_safetyStub), &rel)) {
            swqol::Logf(host, "safety_check stub out of rel32 range");
            return false;
        }
        patch[0] = 0xE8;
        memcpy(patch + 1, &rel, sizeof(rel));
        if (!g_safetyPatch.Capture(host, safetyAddr, patch, sizeof(patch), "safety_check")) return false;
    }

    // Patch 3: call g_ctrlClickStub (5 bytes E8 rel32 + 10 NOPs).
    {
        uint8_t patch[15];
        memset(patch, 0x90, sizeof(patch));
        int32_t rel = 0;
        if (!swqol::CalcRel32(reinterpret_cast<uintptr_t>(ctrlAddr + 5),
                              reinterpret_cast<uintptr_t>(g_ctrlClickStub), &rel)) {
            swqol::Logf(host, "ctrl_click stub out of rel32 range");
            return false;
        }
        patch[0] = 0xE8;
        memcpy(patch + 1, &rel, sizeof(rel));
        if (!g_ctrlClickPatch.Capture(host, ctrlAddr, patch, sizeof(patch), "ctrl_click")) return false;
        g_ctrlClickPatch.SetApplied(host, true, "ctrl_click");
    }

    // Hook 1: update_quaternion (9-byte non-RIP-relative prologue -> rel32 jump to near relay stub).
    void* uqTramp = nullptr;
    if (host->api->native->hookInline(host, updateQuatAddr, g_updateQuatRelay,
                                      kUpdateQuatBytes, 9, &uqTramp, &g_hookUpdateQuat) != SW_OK ||
        !uqTramp) {
        swqol::Logf(host, "hookInline(update_quaternion) failed");
        return false;
    }
    g_origUpdateQuat = reinterpret_cast<UpdateQuatFn>(uqTramp);

    // Hook 2: editor_destructor (15-byte non-RIP-relative prologue).
    void* dtorTramp = nullptr;
    if (host->api->native->hookInline(host, editorDtorAddr, reinterpret_cast<void*>(&EditorDtorHook),
                                      kDtorNewBytes, 15, &dtorTramp, &g_hookEditorDtor) != SW_OK ||
        !dtorTramp) {
        swqol::Logf(host, "hookInline(editor_destructor) failed");
        return false;
    }
    g_origEditorDtor = reinterpret_cast<EditorDtorFn>(dtorTramp);

    // Create the floating editor overlay image.
    g_canvas.Resize(kPanelW, kPanelH);
    const SwImageRect rect = {g_panelX, g_panelY, static_cast<float>(kPanelW), static_cast<float>(kPanelH), 0};
    if (host->api->image->create(host, SW_SURFACE_EDITOR, kPanelW, kPanelH, SW_IMAGE_RGBA8,
                                 SW_IMAGE_FLAG_NEAREST, &g_image) != SW_OK || !g_image) {
        swqol::Logf(host, "image->create failed");
        return false;
    }
    host->api->image->setRect(host, g_image, &rect);
    host->api->image->setInputCallback(host, g_image, &OnImageInput, nullptr);
    host->api->image->setVisible(host, g_image, g_panelVisible.load(std::memory_order_relaxed));

    // Register F8 toggle hotkey via SwInputApi.
    if (host->api->input && host->api->input->registerAction && host->api->input->bindKey) {
        if (host->api->input->registerAction(host, "transform_edit_toggle", &g_toggleAction) == SW_OK) {
            host->api->input->bindKey(host, g_toggleAction, VK_F8, 0);
        }
    }
    host->api->runtime->subscribe(host, SW_EVENT_MASK(SW_EVENT_ACTION), &OnEvent, nullptr, &g_eventSub);
    host->api->runtime->schedule(host, 0.03, 0.03, &PollTimer, nullptr, &g_tickTask);

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("transform_edit_enabled", "Placement Transform Editing",
                          "Enable editing the 3x3 placement rotation matrix (floating panel in editor, F8 to toggle).", true),
        swqol::MakeToggle("shift_copies_transform", "Shift Copies Transform",
                          "Hold Shift while Ctrl+Clicking a block to copy its transform matrix and mirror variant.", true),
        swqol::MakeButton("show_panel", "Toggle Editor Panel (F8)",
                          "Show or hide the floating transform panel in the vehicle editor."),
    };
    if (host->api->settings->registerPage(host, "Placement Transform", descs, 3,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool en = true, sc = true;
    host->api->settings->getBool(host, "transform_edit_enabled", &en);
    host->api->settings->getBool(host, "shift_copies_transform", &sc);
    g_enabled.store(en, std::memory_order_relaxed);
    g_shiftCopy.store(sc, std::memory_order_relaxed);

    RenderPanel();
    swqol::Logf(host, "loaded (SwImageApi floating editor panel ready, F8 to toggle)");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    if (g_host) {
        ResetTransform();
        g_slerpPatch.Restore(g_host, "quat_slerp");
        g_safetyPatch.Restore(g_host, "safety_check");
        g_ctrlClickPatch.Restore(g_host, "ctrl_click");
        if (g_hookUpdateQuat && g_host->api && g_host->api->native && g_host->api->native->hookRestore) {
            g_host->api->native->hookRestore(g_host, g_hookUpdateQuat);
            g_hookUpdateQuat = 0;
        }
        if (g_hookEditorDtor && g_host->api && g_host->api->native && g_host->api->native->hookRestore) {
            g_host->api->native->hookRestore(g_host, g_hookEditorDtor);
            g_hookEditorDtor = 0;
        }
        if (g_tickTask && g_host->api && g_host->api->runtime && g_host->api->runtime->cancelTask) {
            g_host->api->runtime->cancelTask(g_host, g_tickTask);
            g_tickTask = 0;
        }
        if (g_eventSub && g_host->api && g_host->api->runtime && g_host->api->runtime->unsubscribe) {
            g_host->api->runtime->unsubscribe(g_host, g_eventSub);
            g_eventSub = 0;
        }
        if (g_image && g_host->api && g_host->api->image && g_host->api->image->destroy) {
            g_host->api->image->destroy(g_host, g_image);
            g_image = 0;
        }
    }
    g_transform.store(nullptr, std::memory_order_release);
    g_origUpdateQuat = nullptr;
    g_origEditorDtor = nullptr;
    g_setPlacingFn = nullptr;
    g_host = nullptr;
}
