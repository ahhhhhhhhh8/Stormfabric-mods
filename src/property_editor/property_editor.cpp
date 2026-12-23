// SPDX-License-Identifier: Apache-2.0 OR MIT
// Ported from https://github.com/HvTcCore/swQolSuite (src/tweaks/property_editor.rs)
// Upstream: Copyright (c) 2024 David Mahany and swQolSuite contributors
// StormFabric port: Copyright (C) 2026 ahhhhhhhhh8
// License texts: LICENSE-UPSTREAM-APACHE (Apache-2.0) and LICENSE-UPSTREAM-MIT (MIT)
//
// Port of swqolsuite2/src/tweaks/property_editor.rs (SWRIPE - Illegal Property Editor)
// for StormFabric.
//
// Uses a floating in-editor overlay built with StormFabric's SwImageApi
// (`SW_SURFACE_EDITOR`) and a lock-free VEH + hardware execute breakpoint
// on the editor/game thread.
//
// Controls inside the editor:
//   - F9 (or Mods -> Settings button): show/hide the floating panel
//   - Enabled checkbox: arms the hardware breakpoint + VEH on the editor thread
//   - F3 or Capture checkbox: capture property addresses when selecting a component
//   - Prevent writes checkbox: skip the `movss [rax],xmm2` write so illegal values stick
//   - Instant update checkbox: apply edits immediately as you type or click - / +
//   - Click a value box to type any float (Enter commits, Esc cancels)
//   - - / + buttons step by 0.1 (hold Shift for 1.0)
//   - Apply pins values against unchanged game slider writes; Clear forgets captured addresses

#include "swqol_common.h"
#include "swqol_panel.h"

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <windows.h>

namespace {

constexpr size_t kMaxProps = 5;
constexpr uint64_t kBurstMs = 25;
constexpr uint32_t kNoBpSlot = 4;
constexpr DWORD kThreadAccess =
    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_INFORMATION;

constexpr uint64_t kPinPending = 1ULL << 32;
constexpr uint64_t kPinActive = 2ULL << 32;

const char* kPropNames[kMaxProps] = {
    "1: Stiff/Rotor/Burn/Grip",
    "2: Damp/Fuel/Radius",
    "3: Grip/Pressure",
    "4: Radius",
    "5: Pressure",
};

// ---- lock-free shared state accessed by the VEH ----
std::atomic<uintptr_t> g_target{0};
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_capture{false};
std::atomic<bool> g_blockWrites{false};
std::atomic<bool> g_bpSet{false};
std::atomic<bool> g_bpError{false};
std::atomic<uint32_t> g_bpSlot{kNoBpSlot};
std::atomic<uintptr_t> g_bpThreadHandle{0};
std::atomic<uint64_t> g_bpOriginalAddr{0};
std::atomic<uint64_t> g_bpOriginalDr7{0};
std::atomic<uintptr_t> g_vehHandle{0};
std::atomic<uint32_t> g_vehActive{0};
std::atomic<uint32_t> g_serial{0};
std::atomic<uint64_t> g_lastMs{0};

std::atomic<uintptr_t> g_propAddrs[kMaxProps];
std::atomic<uint64_t> g_pinInfo[kMaxProps];
std::atomic<uint32_t> g_pinValue[kMaxProps];

struct ActiveHandlerGuard {
    ActiveHandlerGuard() { g_vehActive.fetch_add(1, std::memory_order_acq_rel); }
    ~ActiveHandlerGuard() { g_vehActive.fetch_sub(1, std::memory_order_release); }
};

uint32_t FloatToBits(float v) {
    uint32_t u = 0;
    memcpy(&u, &v, sizeof(u));
    return u;
}

float BitsToFloat(uint32_t u) {
    float v = 0.0f;
    memcpy(&v, &u, sizeof(v));
    return v;
}

LONG CALLBACK ExceptionHandler(EXCEPTION_POINTERS* info) {
    if (!info) return EXCEPTION_CONTINUE_SEARCH;
    ActiveHandlerGuard guard;

    if (!info->ExceptionRecord || !info->ContextRecord ||
        info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if (!g_bpSet.load(std::memory_order_acquire)) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    CONTEXT* ctx = info->ContextRecord;
    const uint32_t slot = g_bpSlot.load(std::memory_order_relaxed);
    if (slot >= kNoBpSlot ||
        static_cast<uint64_t>(g_target.load(std::memory_order_relaxed)) != ctx->Rip ||
        (ctx->Dr6 & (1ULL << slot)) == 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const uintptr_t prop = static_cast<uintptr_t>(ctx->Rax);

    if (g_capture.load(std::memory_order_relaxed) && prop != 0) {
        bool known = false;
        for (size_t i = 0; i < kMaxProps; ++i) {
            if (g_propAddrs[i].load(std::memory_order_relaxed) == prop) {
                known = true;
                break;
            }
        }
        if (!known) {
            const uint64_t now = GetTickCount64();
            const uint64_t last = g_lastMs.exchange(now, std::memory_order_relaxed);
            if (last != 0 && now > last && (now - last) > kBurstMs) {
                for (size_t i = 0; i < kMaxProps; ++i) {
                    g_propAddrs[i].store(0, std::memory_order_relaxed);
                    g_pinInfo[i].store(0, std::memory_order_relaxed);
                }
                g_serial.fetch_add(1, std::memory_order_relaxed);
            }
            for (size_t i = 0; i < kMaxProps; ++i) {
                uintptr_t expected = 0;
                if (g_propAddrs[i].compare_exchange_strong(expected, prop,
                                                           std::memory_order_relaxed,
                                                           std::memory_order_relaxed)) {
                    g_serial.fetch_add(1, std::memory_order_relaxed);
                    break;
                }
            }
        }
    }

    // Keep an applied value pinned while the game keeps writing the same slider value.
    if (prop != 0) {
        for (size_t i = 0; i < kMaxProps; ++i) {
            if (g_propAddrs[i].load(std::memory_order_relaxed) != prop) continue;

            uint64_t* xmm2Low = reinterpret_cast<uint64_t*>(&ctx->FltSave.XmmRegisters[2].Low);
            const uint64_t pin = g_pinInfo[i].load(std::memory_order_acquire);
            const uint64_t state = pin >> 32;
            if (state == 1) {
                g_pinInfo[i].store(kPinActive | static_cast<uint64_t>(static_cast<uint32_t>(*xmm2Low)),
                                   std::memory_order_release);
                const uint32_t val = g_pinValue[i].load(std::memory_order_relaxed);
                *xmm2Low = (*xmm2Low & ~0xFFFFFFFFULL) | static_cast<uint64_t>(val);
            } else if (state == 2 && static_cast<uint32_t>(pin) == static_cast<uint32_t>(*xmm2Low)) {
                const uint32_t val = g_pinValue[i].load(std::memory_order_relaxed);
                *xmm2Low = (*xmm2Low & ~0xFFFFFFFFULL) | static_cast<uint64_t>(val);
            } else if (state == 2) {
                g_pinInfo[i].store(0, std::memory_order_release);
            }
            break;
        }
    }

    ctx->Dr6 &= ~(1ULL << slot);
    if (g_blockWrites.load(std::memory_order_relaxed)) {
        ctx->Rip += 4;  // skip 4-byte `movss [rax], xmm2`
    }
    ctx->EFlags |= 0x10000;  // RF: resume without re-triggering on the same instruction
    return EXCEPTION_CONTINUE_EXECUTION;
}

// ---- hardware breakpoint management (worker thread) ----
enum class BpCmdKind { Arm, Disarm, Stop };
struct BpCmd {
    BpCmdKind kind;
    DWORD threadId;
};

struct alignas(16) AlignedContext {
    CONTEXT ctx;
};

uint64_t GetDrAddr(const CONTEXT& ctx, uint32_t slot) {
    switch (slot) {
        case 0: return ctx.Dr0;
        case 1: return ctx.Dr1;
        case 2: return ctx.Dr2;
        default: return ctx.Dr3;
    }
}

void SetDrAddr(CONTEXT& ctx, uint32_t slot, uint64_t addr) {
    switch (slot) {
        case 0: ctx.Dr0 = addr; break;
        case 1: ctx.Dr1 = addr; break;
        case 2: ctx.Dr2 = addr; break;
        default: ctx.Dr3 = addr; break;
    }
}

uint64_t SlotMask(uint32_t slot) {
    return (0x3ULL << (slot * 2)) | (0xFULL << (16 + slot * 4));
}

template <typename Fn>
bool WithSuspendedContext(HANDLE thread, Fn&& fn) {
    if (SuspendThread(thread) == static_cast<DWORD>(-1)) return false;
    AlignedContext ac = {};
    ac.ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    const bool ok = (GetThreadContext(thread, &ac.ctx) != 0) && fn(ac.ctx);
    ResumeThread(thread);
    return ok;
}

bool InstallBreakpoint(DWORD threadId) {
    const uintptr_t target = g_target.load(std::memory_order_relaxed);
    if (!target || threadId == 0 || g_bpSet.load(std::memory_order_acquire)) return false;
    HANDLE thread = OpenThread(kThreadAccess, FALSE, threadId);
    if (!thread) return false;

    const bool ok = WithSuspendedContext(thread, [&](CONTEXT& ctx) {
        uint32_t slot = kNoBpSlot;
        for (uint32_t s = 0; s < 4; ++s) {
            if ((ctx.Dr7 & (0x3ULL << (s * 2))) == 0) {
                slot = s;
                break;
            }
        }
        if (slot >= kNoBpSlot) return false;

        const uint64_t origAddr = GetDrAddr(ctx, slot);
        const uint64_t mask = SlotMask(slot);
        const uint64_t origDr7 = ctx.Dr7 & mask;

        SetDrAddr(ctx, slot, static_cast<uint64_t>(target));
        ctx.Dr7 = (ctx.Dr7 & ~mask) | (1ULL << (slot * 2));
        ctx.Dr6 &= ~(1ULL << slot);
        if (!SetThreadContext(thread, &ctx)) return false;

        g_bpOriginalAddr.store(origAddr, std::memory_order_relaxed);
        g_bpOriginalDr7.store(origDr7, std::memory_order_relaxed);
        g_bpSlot.store(slot, std::memory_order_relaxed);
        g_bpThreadHandle.store(reinterpret_cast<uintptr_t>(thread), std::memory_order_relaxed);
        g_bpSet.store(true, std::memory_order_release);
        return true;
    });

    if (!ok) CloseHandle(thread);
    return ok;
}

bool ClearBreakpoint() {
    if (!g_bpSet.load(std::memory_order_acquire)) return true;
    HANDLE thread = reinterpret_cast<HANDLE>(g_bpThreadHandle.load(std::memory_order_relaxed));
    if (!thread) {
        g_bpSet.store(false, std::memory_order_release);
        g_bpSlot.store(kNoBpSlot, std::memory_order_relaxed);
        return true;
    }

    const bool ok = WithSuspendedContext(thread, [&](CONTEXT& ctx) {
        const uint32_t slot = g_bpSlot.load(std::memory_order_relaxed);
        if (slot < kNoBpSlot) {
            const bool ours =
                (GetDrAddr(ctx, slot) == static_cast<uint64_t>(g_target.load(std::memory_order_relaxed))) &&
                ((ctx.Dr7 & (1ULL << (slot * 2))) != 0);
            if (ours) {
                SetDrAddr(ctx, slot, g_bpOriginalAddr.load(std::memory_order_relaxed));
                const uint64_t mask = SlotMask(slot);
                ctx.Dr7 = (ctx.Dr7 & ~mask) | g_bpOriginalDr7.load(std::memory_order_relaxed);
                ctx.Dr6 &= ~(1ULL << slot);
                if (!SetThreadContext(thread, &ctx)) return false;
            }
        }
        g_bpSet.store(false, std::memory_order_release);
        g_bpSlot.store(kNoBpSlot, std::memory_order_relaxed);
        g_bpThreadHandle.store(0, std::memory_order_relaxed);
        return true;
    });

    if (ok) {
        CloseHandle(thread);
        return true;
    }

    DWORD exitCode = 0;
    if (GetExitCodeThread(thread, &exitCode) && exitCode != STILL_ACTIVE) {
        g_bpSet.store(false, std::memory_order_release);
        g_bpSlot.store(kNoBpSlot, std::memory_order_relaxed);
        g_bpThreadHandle.store(0, std::memory_order_relaxed);
        CloseHandle(thread);
        return true;
    }
    return false;
}

bool RemoveVeh() {
    PVOID handle = reinterpret_cast<PVOID>(g_vehHandle.load(std::memory_order_relaxed));
    if (!handle) return true;
    if (!RemoveVectoredExceptionHandler(handle)) return false;
    g_vehHandle.store(0, std::memory_order_relaxed);
    return true;
}

std::mutex g_cmdMutex;
std::condition_variable g_cmdCv;
std::deque<BpCmd> g_cmdQueue;
std::thread g_worker;

void PostBpCmd(BpCmdKind kind, DWORD threadId = 0) {
    {
        std::lock_guard<std::mutex> lock(g_cmdMutex);
        g_cmdQueue.push_back({kind, threadId});
    }
    g_cmdCv.notify_one();
}

void BreakpointWorker() {
    for (;;) {
        BpCmd cmd;
        {
            std::unique_lock<std::mutex> lock(g_cmdMutex);
            g_cmdCv.wait(lock, [] { return !g_cmdQueue.empty(); });
            cmd = g_cmdQueue.front();
            g_cmdQueue.pop_front();
        }
        if (cmd.kind == BpCmdKind::Arm) {
            if (g_enabled.load(std::memory_order_acquire) &&
                g_vehHandle.load(std::memory_order_relaxed) != 0 &&
                !g_bpSet.load(std::memory_order_acquire)) {
                g_bpError.store(false, std::memory_order_relaxed);
                if (!InstallBreakpoint(cmd.threadId)) {
                    g_bpError.store(true, std::memory_order_relaxed);
                }
            }
        } else if (cmd.kind == BpCmdKind::Disarm) {
            if (!g_enabled.load(std::memory_order_acquire) &&
                g_bpSet.load(std::memory_order_acquire) &&
                !ClearBreakpoint()) {
                g_bpError.store(true, std::memory_order_relaxed);
            }
        } else {
            g_enabled.store(false, std::memory_order_release);
            g_capture.store(false, std::memory_order_relaxed);
            g_blockWrites.store(false, std::memory_order_relaxed);
            while (g_bpSet.load(std::memory_order_acquire) && !ClearBreakpoint()) {
                Sleep(5);
            }
            Sleep(2);
            while (g_vehActive.load(std::memory_order_acquire) != 0) {
                Sleep(1);
            }
            while (g_vehHandle.load(std::memory_order_relaxed) != 0 && !RemoveVeh()) {
                Sleep(5);
            }
            break;
        }
    }
}

void ClearCaptured() {
    for (size_t i = 0; i < kMaxProps; ++i) {
        g_propAddrs[i].store(0, std::memory_order_release);
        g_pinInfo[i].store(0, std::memory_order_release);
    }
    g_lastMs.store(0, std::memory_order_release);
    g_serial.fetch_add(1, std::memory_order_acq_rel);
}

void EnableFeature() {
    if (g_vehHandle.load(std::memory_order_relaxed) == 0) {
        PVOID h = AddVectoredExceptionHandler(1, &ExceptionHandler);
        if (!h) {
            g_bpError.store(true, std::memory_order_relaxed);
            return;
        }
        g_vehHandle.store(reinterpret_cast<uintptr_t>(h), std::memory_order_relaxed);
    }
    g_bpError.store(false, std::memory_order_relaxed);
    g_capture.store(false, std::memory_order_relaxed);
    g_enabled.store(true, std::memory_order_release);
}

void DisableFeature() {
    g_enabled.store(false, std::memory_order_release);
    g_capture.store(false, std::memory_order_relaxed);
    g_blockWrites.store(false, std::memory_order_relaxed);
    ClearCaptured();
}

// ---- mod & overlay UI state ----
const SwModHost* g_host = nullptr;
SwHandle g_page = 0;
SwHandle g_image = 0;
SwHandle g_toggleAction = 0;
SwHandle g_eventSub = 0;
SwHandle g_tickTask = 0;

std::mutex g_uiMutex;
bool g_workerRequested = false;
bool g_instantUpdate = false;
bool g_showAddrs = false;
float g_values[kMaxProps] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
uint32_t g_lastSerial = 0;

constexpr int kPanelW = 460;
constexpr int kPanelH = 436;
constexpr int kTitleH = 28;
swqol_ui::Canvas g_canvas;
std::atomic<bool> g_panelVisible{false};
bool g_dirty = true;
float g_panelX = 460.0f;
float g_panelY = 120.0f;
bool g_dragging = false;
float g_dragOffX = 0.0f;
float g_dragOffY = 0.0f;

int g_hoverId = -1;
int g_focusedProp = -1;
std::string g_draft;

// Hit IDs:
//   0..4   input box
//   10..14 minus button
//   20..24 plus button
//   30     close X
//   31     Enabled checkbox
//   32     Capture (F3) checkbox
//   33     Prevent writes checkbox
//   34     Instant update checkbox
//   35     Apply button
//   36     Clear button
//   37     Show addrs checkbox

void ApplyValues() {
    for (size_t i = 0; i < kMaxProps; ++i) {
        const uintptr_t a = g_propAddrs[i].load(std::memory_order_relaxed);
        if (a != 0) {
            const uint32_t bits = FloatToBits(g_values[i]);
            g_pinValue[i].store(bits, std::memory_order_relaxed);
            g_pinInfo[i].store(kPinPending, std::memory_order_release);
            *reinterpret_cast<float*>(a) = BitsToFloat(bits);
        }
    }
}

void SetKeyboardFocus(bool focus) {
    if (g_host && g_image && g_host->api && g_host->api->image &&
        g_host->api->image->setKeyboardFocus) {
        g_host->api->image->setKeyboardFocus(g_host, g_image, focus);
    }
}

swqol_ui::Rect CloseBtnRect()      { return {kPanelW - 30, 3, 24, 22}; }
swqol_ui::Rect EnabledCheckRect()  { return {12, 36, 190, 24}; }
swqol_ui::Rect CaptureCheckRect()  { return {220, 36, 228, 24}; }
swqol_ui::Rect BlockCheckRect()    { return {12, 66, 210, 24}; }
swqol_ui::Rect InstantCheckRect()  { return {220, 66, 228, 24}; }

swqol_ui::Rect PropInputRect(int i) { return {12, 144 + i * 44, 170, 24}; }
swqol_ui::Rect PropMinusRect(int i) { return {188, 144 + i * 44, 28, 24}; }
swqol_ui::Rect PropPlusRect(int i)  { return {220, 144 + i * 44, 28, 24}; }

swqol_ui::Rect ApplyBtnRect()      { return {12, 366, 92, 28}; }
swqol_ui::Rect ClearBtnRect()      { return {114, 366, 92, 28}; }
swqol_ui::Rect AddrsCheckRect()    { return {220, 368, 220, 24}; }

int HitTest(float x, float y) {
    if (CloseBtnRect().Contains(x, y)) return 30;
    if (EnabledCheckRect().Contains(x, y)) return 31;
    if (CaptureCheckRect().Contains(x, y)) return 32;
    if (BlockCheckRect().Contains(x, y)) return 33;
    if (InstantCheckRect().Contains(x, y)) return 34;
    if (ApplyBtnRect().Contains(x, y)) return 35;
    if (ClearBtnRect().Contains(x, y)) return 36;
    if (AddrsCheckRect().Contains(x, y)) return 37;

    if (g_enabled.load(std::memory_order_relaxed)) {
        for (int i = 0; i < static_cast<int>(kMaxProps); ++i) {
            if (g_propAddrs[i].load(std::memory_order_relaxed) == 0) continue;
            if (PropInputRect(i).Contains(x, y)) return i;
            if (PropMinusRect(i).Contains(x, y)) return 10 + i;
            if (PropPlusRect(i).Contains(x, y)) return 20 + i;
        }
    }
    return -1;
}

bool CommitFocused() {
    if (g_focusedProp < 0 || g_focusedProp >= static_cast<int>(kMaxProps)) return false;
    if (!g_draft.empty() && g_draft != "-" && g_draft != ".") {
        char* end = nullptr;
        const float v = strtof(g_draft.c_str(), &end);
        if (end && end != g_draft.c_str() && std::isfinite(v)) {
            g_values[g_focusedProp] = v;
            if (g_instantUpdate) ApplyValues();
        }
    }
    g_focusedProp = -1;
    g_draft.clear();
    g_dirty = true;
    return true;
}

void RenderPanel() {
    if (!g_host || !g_image || !g_panelVisible.load(std::memory_order_relaxed)) return;

    g_canvas.Clear(swqol_ui::kColBg);
    g_canvas.StrokeRect(0, 0, kPanelW, kPanelH, swqol_ui::kColBorder);
    g_canvas.FillRect(1, 1, kPanelW - 2, kTitleH - 1, swqol_ui::kColTitleBg);
    g_canvas.Text(10, 7, "SWRIPE Property Editor", swqol_ui::kColText, 2);
    g_canvas.DrawButton(CloseBtnRect(), "X", g_hoverId == 30, false, 2);

    const bool en = g_enabled.load(std::memory_order_relaxed);
    const bool cap = g_capture.load(std::memory_order_relaxed);
    const bool blk = g_blockWrites.load(std::memory_order_relaxed);
    const bool bpSet = g_bpSet.load(std::memory_order_acquire);
    const bool bpErr = g_bpError.load(std::memory_order_relaxed);

    g_canvas.DrawCheckbox(EnabledCheckRect(), "Enabled", en, g_hoverId == 31, 2);
    g_canvas.DrawCheckbox(CaptureCheckRect(), "Capture (F3)", cap, g_hoverId == 32, 2);
    g_canvas.DrawCheckbox(BlockCheckRect(), "Prevent writes", blk, g_hoverId == 33, 2);
    g_canvas.DrawCheckbox(InstantCheckRect(), "Instant update", g_instantUpdate, g_hoverId == 34, 2);

    const char* status = "Disabled (click Enabled to arm)";
    uint32_t statusCol = swqol_ui::kColDim;
    if (en) {
        if (bpErr) {
            status = "BP failed (no free DR slot)";
            statusCol = swqol_ui::kColWarn;
        } else if (!bpSet) {
            status = "Arming breakpoint on editor thread...";
            statusCol = swqol_ui::kColWarn;
        } else if (cap) {
            status = "Capture ON: select a component";
            statusCol = swqol_ui::kColCheckOn;
        } else {
            status = "Armed. Press F3 to capture.";
            statusCol = swqol_ui::kColDim;
        }
    } else if (bpErr) {
        status = "BP init failed; toggle off/on to retry";
        statusCol = swqol_ui::kColWarn;
    }
    g_canvas.Text(12, 98, status, statusCol, 2);
    g_canvas.FillRect(10, 118, kPanelW - 20, 1, swqol_ui::kColBorder);

    bool hasSelection = false;
    for (size_t i = 0; i < kMaxProps; ++i) {
        if (g_propAddrs[i].load(std::memory_order_relaxed) != 0) {
            hasSelection = true;
            break;
        }
    }

    if (!en) {
        g_canvas.Text(12, 160, "Enable to watch component properties", swqol_ui::kColDim, 2);
        g_canvas.Text(12, 184, "and edit float values past limits.", swqol_ui::kColDim, 2);
    } else if (!hasSelection) {
        g_canvas.Text(12, 160, "No component captured.", swqol_ui::kColWarn, 2);
        g_canvas.Text(12, 184, "Enable Capture (F3) & select a part.", swqol_ui::kColDim, 2);
    } else {
        char buf[64];
        for (int i = 0; i < static_cast<int>(kMaxProps); ++i) {
            const uintptr_t addr = g_propAddrs[i].load(std::memory_order_relaxed);
            if (addr == 0) continue;

            const int ly = 126 + i * 44;
            g_canvas.Text(12, ly, kPropNames[i], swqol_ui::kColDim, 2);

            const bool foc = (g_focusedProp == i);
            if (foc) {
                snprintf(buf, sizeof(buf), "%s_", g_draft.c_str());
            } else {
                snprintf(buf, sizeof(buf), "%.4g", g_values[i]);
            }
            g_canvas.DrawInputBox(PropInputRect(i), buf, foc, g_hoverId == i, 2);
            g_canvas.DrawButton(PropMinusRect(i), "-", g_hoverId == 10 + i, false, 2);
            g_canvas.DrawButton(PropPlusRect(i), "+", g_hoverId == 20 + i, false, 2);

            if (g_showAddrs) {
                snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(addr));
                g_canvas.Text(258, ly + 22, buf, swqol_ui::kColDim, 1);
            }
        }
    }

    g_canvas.FillRect(10, 356, kPanelW - 20, 1, swqol_ui::kColBorder);
    g_canvas.DrawButton(ApplyBtnRect(), "Apply", g_hoverId == 35, false, 2);
    g_canvas.DrawButton(ClearBtnRect(), "Clear", g_hoverId == 36, false, 2);
    g_canvas.DrawCheckbox(AddrsCheckRect(), "Show addrs", g_showAddrs, g_hoverId == 37, 2);
    g_canvas.Text(12, 404, "F9: Toggle  F3: Capture  Shift: +/-1", swqol_ui::kColDim, 2);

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
    int wantFocus = -1;  // -1 = unchanged, 0 = release, 1 = acquire
    {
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
            if (h != g_focusedProp && g_focusedProp != -1) {
                if (CommitFocused()) wantFocus = 0;
            }
            if (h == 30) {
                g_panelVisible.store(false, std::memory_order_relaxed);
                g_host->api->image->setVisible(g_host, g_image, false);
                wantFocus = 0;
            } else if (h == 31) {
                const bool next = !g_enabled.load(std::memory_order_relaxed);
                if (next) EnableFeature();
                else DisableFeature();
                g_dirty = true;
            } else if (h == 32) {
                g_capture.store(!g_capture.load(std::memory_order_relaxed), std::memory_order_relaxed);
                g_dirty = true;
            } else if (h == 33) {
                g_blockWrites.store(!g_blockWrites.load(std::memory_order_relaxed), std::memory_order_relaxed);
                g_dirty = true;
            } else if (h == 34) {
                g_instantUpdate = !g_instantUpdate;
                g_dirty = true;
            } else if (h == 35) {
                if (g_enabled.load(std::memory_order_relaxed)) ApplyValues();
                g_dirty = true;
            } else if (h == 36) {
                ClearCaptured();
                g_lastSerial = 0;
                g_dirty = true;
            } else if (h == 37) {
                g_showAddrs = !g_showAddrs;
                g_dirty = true;
            } else if (h >= 0 && h < static_cast<int>(kMaxProps)) {
                g_focusedProp = h;
                char buf[32];
                snprintf(buf, sizeof(buf), "%.4g", g_values[h]);
                g_draft = buf;
                wantFocus = 1;
                g_dirty = true;
            } else if (h >= 10 && h < 10 + static_cast<int>(kMaxProps)) {
                const int i = h - 10;
                const float step = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1.0f : 0.1f;
                g_values[i] -= step;
                if (g_instantUpdate) ApplyValues();
                g_dirty = true;
            } else if (h >= 20 && h < 20 + static_cast<int>(kMaxProps)) {
                const int i = h - 20;
                const float step = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1.0f : 0.1f;
                g_values[i] += step;
                if (g_instantUpdate) ApplyValues();
                g_dirty = true;
            }
        } else if (ev->type == SW_IMAGE_INPUT_MOUSE_UP && ev->button == SW_IMAGE_BUTTON_LEFT) {
            g_dragging = false;
        } else if (ev->type == SW_IMAGE_INPUT_BLUR) {
            if (g_focusedProp != -1) CommitFocused();
        } else if (g_focusedProp != -1) {
            if (ev->type == SW_IMAGE_INPUT_KEY_DOWN) {
                if (ev->virtualKey == VK_RETURN) {
                    if (CommitFocused()) wantFocus = 0;
                } else if (ev->virtualKey == VK_ESCAPE) {
                    g_focusedProp = -1;
                    g_draft.clear();
                    wantFocus = 0;
                    g_dirty = true;
                } else if (ev->virtualKey == VK_BACK) {
                    if (!g_draft.empty()) g_draft.pop_back();
                    g_dirty = true;
                }
            } else if (ev->type == SW_IMAGE_INPUT_CHAR) {
                const uint32_t ch = ev->codepoint;
                const bool ok = (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' ||
                                ch == 'e' || ch == 'E' || ch == '+';
                if (ok && g_draft.size() < 12) {
                    g_draft.push_back(static_cast<char>(ch));
                    g_dirty = true;
                }
            }
        }
    }

    // Call SetKeyboardFocus outside g_uiMutex because it synchronously delivers FOCUS/BLUR events.
    if (wantFocus == 1) SetKeyboardFocus(true);
    else if (wantFocus == 0) SetKeyboardFocus(false);
}

void OnEvent(const SwEvent* ev, void*) {
    if (!ev || !g_host) return;
    if (ev->type == SW_EVENT_ACTION && ev->handle == g_toggleAction && ev->value == 1) {
        const bool next = !g_panelVisible.load(std::memory_order_relaxed);
        g_panelVisible.store(next, std::memory_order_relaxed);
        if (g_image) g_host->api->image->setVisible(g_host, g_image, next);
        if (!next) SetKeyboardFocus(false);
        std::lock_guard<std::mutex> lock(g_uiMutex);
        g_dirty = true;
    }
}

void PollTimer(void*) {
    if (!g_host) return;

    const bool en = g_enabled.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(g_uiMutex);
        if (en && !g_workerRequested) {
            PostBpCmd(BpCmdKind::Arm, GetCurrentThreadId());
            g_workerRequested = true;
            g_dirty = true;
        } else if (!en && g_workerRequested) {
            PostBpCmd(BpCmdKind::Disarm);
            g_workerRequested = false;
            g_dirty = true;
        }
    }

    // F3 edge toggle for Capture Mode while enabled and not typing.
    static bool s_prevF3 = false;
    const bool f3Down = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
    if (f3Down && !s_prevF3 && en && g_focusedProp == -1) {
        g_capture.store(!g_capture.load(std::memory_order_relaxed), std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(g_uiMutex);
        g_dirty = true;
    }
    s_prevF3 = f3Down;

    std::lock_guard<std::mutex> lock(g_uiMutex);
    const uint32_t serial = g_serial.load(std::memory_order_relaxed);
    if (serial != g_lastSerial) {
        for (size_t i = 0; i < kMaxProps; ++i) {
            const uintptr_t a = g_propAddrs[i].load(std::memory_order_relaxed);
            if (a != 0) {
                g_values[i] = *reinterpret_cast<const float*>(a);
            }
        }
        g_lastSerial = serial;
        g_dirty = true;
    }

    static bool s_lastBpSet = false;
    static bool s_lastBpErr = false;
    const bool curBpSet = g_bpSet.load(std::memory_order_acquire);
    const bool curBpErr = g_bpError.load(std::memory_order_relaxed);
    if (curBpSet != s_lastBpSet || curBpErr != s_lastBpErr) {
        s_lastBpSet = curBpSet;
        s_lastBpErr = curBpErr;
        g_dirty = true;
    }

    if (g_dirty && g_panelVisible.load(std::memory_order_relaxed)) {
        RenderPanel();
    }
}

void OnSettingChanged(const SwModHost*, const char* key, double value, void*) {
    if (!key) return;
    std::lock_guard<std::mutex> lock(g_uiMutex);
    if (strcmp(key, "illegal_property_editor") == 0) {
        if (value != 0.0) EnableFeature();
        else DisableFeature();
        g_dirty = true;
    } else if (strcmp(key, "show_panel") == 0) {
        const bool next = !g_panelVisible.load(std::memory_order_relaxed);
        g_panelVisible.store(next, std::memory_order_relaxed);
        if (g_image && g_host) g_host->api->image->setVisible(g_host, g_image, next);
        if (!next) SetKeyboardFocus(false);
        g_dirty = true;
    }
}

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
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
    for (size_t i = 0; i < kMaxProps; ++i) {
        g_propAddrs[i].store(0, std::memory_order_relaxed);
        g_pinInfo[i].store(0, std::memory_order_relaxed);
        g_pinValue[i].store(0, std::memory_order_relaxed);
    }

    // `movss [rax], xmm2; add rsp, 0x30` (unique in stormworks64_33.exe).
    static const uint8_t kPropWriteBytes[] = {
        0xF3, 0x0F, 0x11, 0x10,
        0x48, 0x83, 0xC4, 0x30,
    };
    static const uint8_t kPropWriteMask[] = {
        0xFF, 0xFF, 0xFF, 0xFF,
        0xFF, 0xFF, 0xFF, 0xFF,
    };
    uint8_t* target = swqol::FindSig(host, kPropWriteBytes, kPropWriteMask, "property_write");
    if (!target) return false;
    g_target.store(reinterpret_cast<uintptr_t>(target), std::memory_order_relaxed);

    g_worker = std::thread(&BreakpointWorker);

    g_canvas.Resize(kPanelW, kPanelH);
    const SwImageRect rect = {g_panelX, g_panelY, static_cast<float>(kPanelW), static_cast<float>(kPanelH), 0};
    if (host->api->image->create(host, SW_SURFACE_EDITOR, kPanelW, kPanelH, SW_IMAGE_RGBA8,
                                 SW_IMAGE_FLAG_NEAREST, &g_image) != SW_OK || !g_image) {
        swqol::Logf(host, "image->create failed");
        PostBpCmd(BpCmdKind::Stop);
        if (g_worker.joinable()) g_worker.join();
        return false;
    }
    host->api->image->setRect(host, g_image, &rect);
    host->api->image->setInputCallback(host, g_image, &OnImageInput, nullptr);
    host->api->image->setVisible(host, g_image, g_panelVisible.load(std::memory_order_relaxed));

    if (host->api->input && host->api->input->registerAction && host->api->input->bindKey) {
        if (host->api->input->registerAction(host, "property_editor_toggle", &g_toggleAction) == SW_OK) {
            host->api->input->bindKey(host, g_toggleAction, VK_F9, 0);
        }
    }
    host->api->runtime->subscribe(host, SW_EVENT_MASK(SW_EVENT_ACTION), &OnEvent, nullptr, &g_eventSub);
    host->api->runtime->schedule(host, 0.03, 0.03, &PollTimer, nullptr, &g_tickTask);

    const SwSettingDesc descs[] = {
        swqol::MakeToggle("illegal_property_editor", "SWRIPE - Illegal Property Editor",
                          "Enable hardware breakpoint + VEH to capture and edit component properties past normal limits (F9 panel, F3 capture).", false),
        swqol::MakeButton("show_panel", "Toggle Property Panel (F9)",
                          "Show or hide the floating SWRIPE property editor panel in the vehicle editor."),
    };
    if (host->api->settings->registerPage(host, "SWRIPE Property Editor", descs, 2,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    bool en = false;
    host->api->settings->getBool(host, "illegal_property_editor", &en);
    if (en) EnableFeature();

    RenderPanel();
    swqol::Logf(host, "loaded (SwImageApi floating editor panel ready, F9 to toggle)");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    DisableFeature();
    if (g_worker.joinable()) {
        PostBpCmd(BpCmdKind::Stop);
        g_worker.join();
    }
    if (g_host) {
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
    g_host = nullptr;
}
