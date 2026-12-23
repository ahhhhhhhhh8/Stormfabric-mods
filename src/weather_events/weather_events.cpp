// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 ahhhhhhhhh8
//
// Port of swqolsuite2/src/tweaks/weather_events.rs for StormFabric.
//
// Recovers 5 spawn event vtables at load time from MSVC RTTI and verifies each
// against its `B8 <type_id> C3` getter stub. Reuses `pause_simulation`'s shared
// UI->logic event queue service (`swqol.ui_queue`) so only one detour is
// installed on the UI manager per-frame update function.

#include "swqol_common.h"
#include "swqol_ui_queue_service.h"

#include <windows.h>

namespace {

struct SpawnEventDef {
    const char* key;
    const char* name;
    const char* className;
    uint32_t expectedTypeId;
};

const SpawnEventDef kSpawnEvents[5] = {
    {"spawn_tornado",   "Tornado",   "c_event_game_to_logic_spawn_tornado",   18},
    {"spawn_meteor",    "Meteor",    "c_event_game_to_logic_spawn_meteor",    19},
    {"spawn_whirlpool", "Whirlpool", "c_event_game_to_logic_spawn_whirlpool", 17},
    {"spawn_megalodon", "Megalodon", "c_event_game_to_logic_spawn_megalodon", 21},
    {"spawn_kraken",    "Kraken",    "c_event_game_to_logic_spawn_kraken",    22},
};

const SwModHost* g_host = nullptr;
const SwqolUiQueueService* g_queueSvc = nullptr;
SwHandle g_page = 0;
uintptr_t g_vtables[5] = {};

size_t FindBytes(const uint8_t* hay, size_t hayLen, const uint8_t* needle, size_t needleLen, size_t start) {
    if (!hay || !needle || needleLen == 0 || start + needleLen > hayLen) return SIZE_MAX;
    const size_t limit = hayLen - needleLen;
    for (size_t i = start; i <= limit; ++i) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, needleLen) == 0) return i;
    }
    return SIZE_MAX;
}

bool GetGameImageRange(const uint8_t** outBase, size_t* outSize) {
    HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod) return false;
    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    *outBase = base;
    *outSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    return *outSize > 0;
}

// Locate a class's vtable at runtime through MSVC x64 RTTI and verify vtable[+8]
// points to a `MOV EAX, <expectedTypeId>; RET` (`B8 <id> C3`) stub.
bool FindRttiVtable(const uint8_t* image, size_t imageSize,
                    const char* className, uint32_t expectedTypeId,
                    uintptr_t* outVtable) {
    char decorated[128];
    const int decLen = snprintf(decorated, sizeof(decorated), ".?AU%s@@", className);
    if (decLen <= 0 || static_cast<size_t>(decLen) >= sizeof(decorated)) return false;

    const size_t nameOff = FindBytes(image, imageSize,
                                     reinterpret_cast<const uint8_t*>(decorated),
                                     static_cast<size_t>(decLen), 0);
    if (nameOff == SIZE_MAX || nameOff < 16) return false;

    const size_t tdRva = nameOff - 16;
    for (size_t k = 8; k < 16; ++k) {
        if (image[tdRva + k] != 0) return false;
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(image);
    if (imageSize < 20) return false;

    for (size_t off = 0; off <= imageSize - 20; off += 4) {
        if (image[off] != 1 || image[off + 1] != 0 || image[off + 2] != 0 || image[off + 3] != 0) {
            continue;
        }
        uint32_t ptd = 0;
        memcpy(&ptd, image + off + 12, sizeof(ptd));
        if (ptd != static_cast<uint32_t>(tdRva)) continue;

        const uint64_t colVa = static_cast<uint64_t>(base + off);
        uint8_t needle[8];
        memcpy(needle, &colVa, sizeof(needle));

        size_t pos = 0;
        while ((pos = FindBytes(image, imageSize, needle, sizeof(needle), pos)) != SIZE_MAX) {
            if (pos + 24 <= imageSize) {
                const size_t vtRva = pos + 8;
                uint64_t getterVa = 0;
                memcpy(&getterVa, image + vtRva + 8, sizeof(getterVa));
                if (getterVa >= base) {
                    const size_t getterRva = static_cast<size_t>(getterVa - base);
                    if (getterRva + 6 <= imageSize &&
                        image[getterRva] == 0xB8 && image[getterRva + 5] == 0xC3) {
                        uint32_t gid = 0;
                        memcpy(&gid, image + getterRva + 1, sizeof(gid));
                        if (gid == expectedTypeId) {
                            *outVtable = base + vtRva;
                            return true;
                        }
                    }
                }
            }
            ++pos;
        }
    }
    return false;
}

void OnSettingChanged(const SwModHost*, const char* key, double, void*) {
    if (!key || !g_queueSvc || !g_queueSvc->sendEvent) return;
    for (int i = 0; i < 5; ++i) {
        if (strcmp(key, kSpawnEvents[i].key) == 0) {
            if (g_queueSvc->sendEvent(g_vtables[i], 0)) {
                swqol::Logf(g_host, "triggered spawn %s", kSpawnEvents[i].name);
            }
            return;
        }
    }
}

}  // namespace

SW_MOD_EXPORT bool SwModInit(const SwModHost* host) {
    if (!swqol::CheckHostApis(host)) return false;
    if (host->api->structSize < offsetof(SwEngineApi, services) + sizeof(host->api->services) ||
        !host->api->services || !host->api->services->get) {
        swqol::Logf(host, "SwServiceApi unavailable");
        return false;
    }

    const void* svcTable = nullptr;
    uint32_t svcVer = 0;
    size_t svcSize = 0;
    const SwResult sr = host->api->services->get(
        host, SWQOL_UI_QUEUE_SERVICE_NAME, SWQOL_UI_QUEUE_SERVICE_VERSION,
        &svcTable, &svcVer, &svcSize);
    if (sr != SW_OK || !svcTable || svcSize < sizeof(SwqolUiQueueService)) {
        swqol::Logf(host, "required service '%s' unavailable (result=%d); ensure pause_simulation is enabled",
                    SWQOL_UI_QUEUE_SERVICE_NAME, static_cast<int>(sr));
        return false;
    }

    g_host = host;
    g_queueSvc = static_cast<const SwqolUiQueueService*>(svcTable);

    const uint8_t* image = nullptr;
    size_t imageSize = 0;
    if (!GetGameImageRange(&image, &imageSize)) {
        swqol::Logf(host, "failed to get game image range");
        return false;
    }

    for (int i = 0; i < 5; ++i) {
        if (!FindRttiVtable(image, imageSize, kSpawnEvents[i].className,
                            kSpawnEvents[i].expectedTypeId, &g_vtables[i])) {
            swqol::Logf(host, "RTTI vtable lookup failed for %s (typeId=%u)",
                        kSpawnEvents[i].name, kSpawnEvents[i].expectedTypeId);
            return false;
        }
    }

    const SwSettingDesc descs[] = {
        swqol::MakeButton("spawn_tornado", "Spawn Tornado",
                          "Spawns a Tornado ~1km ahead of you. Single-player only."),
        swqol::MakeButton("spawn_meteor", "Spawn Meteor",
                          "Spawns a Meteor ~1km ahead of you. Single-player only."),
        swqol::MakeButton("spawn_whirlpool", "Spawn Whirlpool",
                          "Spawns a Whirlpool ~1km ahead of you. Single-player only."),
        swqol::MakeButton("spawn_megalodon", "Spawn Megalodon",
                          "Spawns a Megalodon ~1km ahead of you. Single-player only."),
        swqol::MakeButton("spawn_kraken", "Spawn Kraken",
                          "Spawns a Kraken ~1km ahead of you. Single-player only."),
    };
    if (host->api->settings->registerPage(host, "Weather & Creature Events", descs, 5,
                                          &OnSettingChanged, nullptr, &g_page) != SW_OK) {
        swqol::Logf(host, "failed to register settings page");
        return false;
    }

    swqol::Logf(host, "loaded (5 RTTI spawn event vtables verified)");
    return true;
}

SW_MOD_EXPORT void SwModUnload(void) {
    g_queueSvc = nullptr;
    for (int i = 0; i < 5; ++i) g_vtables[i] = 0;
    g_host = nullptr;
}
