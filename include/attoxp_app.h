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
 * Threading: everything except axp_app_press runs on the UI thread and returns
 * AXP_UI_WRONG_THREAD elsewhere. Adapter callbacks must not call back into the
 * app except axp_app_press. */
#include <stddef.h>
#include <stdint.h>
#include "attoxp_guest_abi_v1.h"
#include "attoxp_ui_abi_v1.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct axp_app axp_app;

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

/* Negotiates the guest ABI and allocates. Does not call the guest's init. */
axp_ui_result axp_app_create(const axp_guest_v1 *guest, const axp_adapter_v1 *adapter,
                             axp_app **out);
/* Runs guest init and commits the first view. */
axp_ui_result axp_app_start(axp_app *app);
/* Any thread. Returns AXP_UI_QUEUED once admitted; the token is checked again
 * on the UI thread because the button may be gone by then. */
axp_ui_result axp_app_press(axp_app *app, axp_ui_handle_v1 token);
axp_ui_result axp_app_drain(axp_app *app);
/* Applies an externally encoded batch. Needs the host's app pointer: the bare
 * axp_ui_submit_v1 has no trusted caller context and stays fail-closed in atto-xp-abi. */
axp_ui_result axp_app_submit(axp_app *app, const axp_ui_batch_v1 *batch);
/* Invalidates every token before the adapter tears down native views. */
axp_ui_result axp_app_close(axp_app *app);
/* Owner-thread destruction, only after close and after the adapter has
 * detached external callback sources (so no *new* caller can enter an app
 * pointer). Blocks until all previously admitted post_drain callbacks return;
 * such callbacks MUST be bounded/nonblocking and MUST NOT synchronously wait
 * for this same owner thread. This protects already-admitted callbacks, not
 * callers that access a pointer after its ownership has been retired. */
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
