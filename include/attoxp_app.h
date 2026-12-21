#ifndef ATTOXP_APP_H
#define ATTOXP_APP_H
/* The AttoXP application runtime: drives a compiled .atto guest and commits its
 * view to a platform adapter.
 *
 *   guest (pure i64 exports) -> pull view -> diff -> wire batch
 *     -> copy + validate whole batch -> commit on UI thread -> adapter widgets
 *   native press -> token check -> bounded queue -> recheck on UI thread
 *     -> guest update -> render
 *
 * Threading: everything except axp_app_press, axp_dispatch_cancel and
 * axp_app_pending_dispatches runs on the UI thread. Adapters must not call
 * back into the app except axp_app_press, or consume v2 dispatch tickets by
 * settle/cancel. Producer threads must be stopped and joined before destroy.
 * Legacy v1 post_drain(raw app*) remains caller-quiescence-only; prefer
 * v3 for retry-safe and duplicate-safe value-ticket callbacks. */
#include <stddef.h>
#include <stdint.h>
#include "attoxp_guest_abi_v1.h"
#include "attoxp_ui_abi_v1.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct axp_app axp_app;
/* One owned callback claim. A successful settlement or cancellation consumes
 * the ticket exactly once; never use a consumed pointer again. */
typedef struct axp_dispatch_ticket axp_dispatch_ticket;

typedef struct axp_adapter_v1 {
  uint32_t struct_size;
  uint32_t reserved_zero;
  void *ctx;
  int (*is_ui_thread)(void *ctx);
  /* Schedule axp_app_drain on the UI thread. May be called from any thread and
   * must not run the drain synchronously. */
  void (*post_drain)(void *ctx, axp_app *app);
  /* `text` is NUL-terminated valid UTF-8, borrowed for this call. Append to
   * `parent` (0 = scene root). `press_token` is non-NULL only for buttons: keep
   * its value and hand it to axp_app_press from the native click callback. */
  axp_ui_result (*create_node)(void *ctx, uint32_t id, uint32_t kind, uint32_t parent,
                               const char *text, const axp_ui_handle_v1 *press_token);
  axp_ui_result (*set_text)(void *ctx, uint32_t id, const char *text);
  axp_ui_result (*remove_node)(void *ctx, uint32_t id);
  void (*committed)(void *ctx, uint64_t revision);
  /* The app is dead from here on. Show an error state; do not call back. */
  void (*quarantined)(void *ctx, axp_ui_result why);
} axp_adapter_v1;

/* Opt-in asynchronous lifetime-safe scheduler. Keep the v1 prefix binary
 * identical. A v2 adapter MUST set base.struct_size = sizeof(axp_adapter_v2),
 * and provide post_drain_ticket; base.post_drain is ignored. The posted ticket
 * pins the application until the adapter calls settle or cancel exactly once.
 * A callback MUST NOT run synchronously inside post_drain_ticket. */
typedef struct axp_adapter_v2 {
  axp_adapter_v1 base;
  void (*post_drain_ticket)(void *ctx, axp_dispatch_ticket *ticket);
} axp_adapter_v2;

/* Process-owned, generation-fenced value ticket. No native address or app
 * pointer is exposed to scheduler queues. Never interpret these numbers as
 * pointers, and reject an all-zero token. */
typedef struct axp_dispatch_value_v3 {
  uint64_t nonce_hi, nonce_lo, generation;
} axp_dispatch_value_v3;

typedef struct axp_adapter_v3 {
  axp_adapter_v2 base; /* full v1/v2 ABI prefix remains byte-for-byte */
  /* Must acknowledge ownership with AXP_UI_OK; a non-OK result causes
   * automatic event withdrawal and claim retirement. */
  axp_ui_result (*post_drain_value)(void *ctx, axp_dispatch_value_v3 token);
} axp_adapter_v3;

/* Exactly one caller may win a terminal transition on any v3 token.
 * SUCCESS consumes the token; all subsequent uses return AXP_UI_STALE,
 * including after the native app allocation has been reclaimed. No v3
 * operation dereferences a pointer supplied by a scheduler callback.
 * WRONG_THREAD/REENTRANT and AXP_UI_QUEUED from settle leave the token
 * pending for retry. QUEUED means an earlier press on this scene has not
 * settled/cancelled. V3 guest effects execute in admission FIFO order,
 * regardless of native callback delivery order. Native adapters must
 * retry deferred values asynchronously after predecessors advance; do
 * not spin/reenter the event loop synchronously. */
axp_ui_result axp_dispatch_value_settle(axp_dispatch_value_v3 token);
axp_ui_result axp_dispatch_value_cancel(axp_dispatch_value_v3 token);

/* Called by an owned asynchronous ticket on the UI thread. Consumes
 * exactly its own queued event; it NEVER drains another callback's event.
 * CLOSED_SCENE/QUARANTINED also consume the ticket without running guest code.
 * Wrong-thread or REENTRANT leaves it owned, so the caller can retry on the
 * UI thread or cancel from any thread. */
axp_ui_result axp_dispatch_settle(axp_dispatch_ticket *ticket);
/* Any thread; atomically withdraws its pending queue event (if any), then
 * releases exactly one owned claim. No other ticket can run that event. */
void axp_dispatch_cancel(axp_dispatch_ticket *ticket);
/* Any thread, before axp_app_destroy. Counts outstanding v2 callback claims. */
uint32_t axp_app_pending_dispatches(axp_app *app);

/* Negotiates the guest ABI and allocates. Does not call the guest's init.
 * If out is non-NULL, it is set to NULL before validation; every failure
 * leaves it NULL and releases each successfully initialized native resource. */
axp_ui_result axp_app_create(const axp_guest_v1 *guest, const axp_adapter_v1 *adapter,
                             axp_app **out);
/* Runs guest init and commits the first view. */
axp_ui_result axp_app_start(axp_app *app);
/* Any thread. Returns AXP_UI_QUEUED once admitted; the token is checked again
 * on the UI thread because the button may be gone by then. */
axp_ui_result axp_app_press(axp_app *app, axp_ui_handle_v1 token);
/* V1 legacy drain; returns UNSUPPORTED for v2, where only ticket
 * settlement may perform a guest update. */
axp_ui_result axp_app_drain(axp_app *app);
/* Applies an externally encoded batch. Needs the host's app pointer: the bare
 * axp_ui_submit_v1 has no trusted caller context and stays fail-closed in atto-xp-abi. */
axp_ui_result axp_app_submit(axp_app *app, const axp_ui_batch_v1 *batch);
/* Invalidates every token before the adapter tears down native views. */
axp_ui_result axp_app_close(axp_app *app);
/* v1: only after close, after the adapter has independently stopped and
 * joined every posted raw-pointer callback and producer thread.
 * v2/v3: only after close and producer-thread quiescence. Relinquishes the
 * owner's app reference immediately; if dispatch tickets still exist, the
 * allocation is reclaimed automatically by the final ticket settlement.
 * Do NOT use app after this call, even if outstanding tickets remain. */
void axp_app_destroy(axp_app *app);

/* Read-only accessors, UI thread. */
uint64_t axp_app_revision(const axp_app *app);
int64_t axp_app_state(const axp_app *app);
/* FNV-1a over each committed (revision, wire bytes). Excludes random tokens, so
 * the same guest and inputs must give the same value on every platform. */
uint64_t axp_app_trace(const axp_app *app);
int axp_app_quarantined(const axp_app *app);
axp_ui_result axp_app_failure(const axp_app *app);
uint32_t axp_app_stale_presses(const axp_app *app);
uint32_t axp_app_pending_events(axp_app *app); /* any thread */
axp_ui_handle_v1 axp_app_scene(const axp_app *app);

#ifdef __cplusplus
}
#endif
#endif
