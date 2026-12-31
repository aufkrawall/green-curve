// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#ifndef GREEN_CURVE_GUI_MUTATION_FORWARD_H
#define GREEN_CURVE_GUI_MUTATION_FORWARD_H

#include "gui_mutation_queue_policy.h"

#ifndef GREEN_CURVE_SERVICE_BINARY
static void auto_profile_on_mutation_completed(int slot,
    ServiceApplyOrigin origin, bool success, const char* result);
static void auto_profile_on_mutation_superseded(int slot);
static void app_launch_on_mutation_completed(int slot, bool success,
    const char* result);
static void gui_mutation_pending_was_superseded(GuiMutationUiContext context,
    int profileSlot, ServiceApplyOrigin origin, gc_u64 operationId);
static void gui_fan_choice_made(const char* how);  // gui_fan_recovery.h
static bool gui_mutation_queue_apply(const DesiredSettings* desired,
    bool interactive, ServiceApplyOrigin origin,
    ServiceProfileSource profileSource, int profileSlot,
    GuiMutationUiContext context, const char* source,
    char* status, size_t statusSize, gc_u64 reviewedControls = 0);
static void gui_mutation_advance_gpu_epoch(const char* reason, bool queueFullSync = true);
// Re-asserts the Apply button's enable gate, which follows the in-flight state
// (gui_service_actionability_policy.h).  Declared here because the queue that
// drives that state is compiled before ui_pending_changes.cpp defines it.
static void gui_pending_changes_refresh();
static gc_u64 gui_service_io_connection_epoch();
static bool gui_service_io_queue_full_sync(const char* reason);
// GPU selection agreement with the service (gui_gpu_selection_sync.cpp).
struct GuiServiceIoCompletion;
static void gui_service_io_set_full_sync_target(const GpuAdapterInfo* target,
    int sharedSlot = 0);
static void gui_gpu_selection_after_read(
    const GuiServiceIoCompletion* completion, bool accepted);
static void gui_gpu_selection_choose(unsigned int index);
static void gui_apply_loaded_shared_slot_to_editor(int slot,
    const DesiredSettings* desired);
static void gui_gpu_selection_request_shared_slot(int slot,
    const GpuAdapterInfo* expectedTarget);
static bool validate_published_shared_slot_gpu_for_client(int slot,
    char* err, size_t errSize);
static bool validate_reset_gpu_selection_for_client(char* err, size_t errSize);
static bool gui_gpu_selection_switch_expected();
static bool gui_service_io_queue_telemetry(bool redrawControls);
static bool gui_service_io_queue_admin_toggle(bool enable, bool repair,
    const char* configPath, char* status, size_t statusSize);
#endif

#endif
