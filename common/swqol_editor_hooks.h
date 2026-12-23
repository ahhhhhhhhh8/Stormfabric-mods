// SPDX-License-Identifier: Apache-2.0 OR MIT
// Copyright (C) 2026 ahhhhhhhhh8
//
#pragma once
// Shared service interface published by `editor_hooks` ("swqol.editor_hooks").
// Hooks Stormworks' editor_update and editor_destructor once and fans out to
// any dependent editor mod without hookInline collisions.

#include "sw_mod_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SWQOL_EDITOR_HOOKS_SERVICE "swqol.editor_hooks"
#define SWQOL_EDITOR_HOOKS_VERSION SW_SERVICE_VERSION(1, 0)

typedef void (*SwEditorUpdateCb)(uintptr_t editor, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, void* userData);
typedef void (*SwEditorDtorCb)(uintptr_t editor, void* userData);

typedef struct SwEditorHooksApi {
    uint32_t structSize;
    uintptr_t (*getEditor)(void);
    SwResult (*addUpdateCallback)(const SwModHost* owner, SwEditorUpdateCb cb, void* userData, SwHandle* out);
    SwResult (*addDtorCallback)(const SwModHost* owner, SwEditorDtorCb cb, void* userData, SwHandle* out);
    SwResult (*removeCallback)(const SwModHost* owner, SwHandle handle);
} SwEditorHooksApi;

#ifdef __cplusplus
}
#endif
