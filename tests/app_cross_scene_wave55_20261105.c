/* Native host-only app/scene isolation regression: not a compiled .atto guest. */
#include "../include/attoxp_app.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(NDEBUG)
#error "AttoXP scene isolation tests require active assertions"
#endif

typedef struct {
  int on_ui;
  unsigned commits;
  unsigned quarantines;
  axp_ui_handle_v1 token;
} recorder;
static int is_ui(void *ctx) { return ((recorder *)ctx)->on_ui; }
static void post(void *ctx, axp_app *app) { (void)ctx; (void)app; }
static axp_ui_result create(void *ctx, uint32_t id, uint32_t kind, uint32_t parent,
                            const char *text, const axp_ui_handle_v1 *token) {
  recorder *r = (recorder *)ctx;
  (void)id; (void)parent; (void)text;
  if (kind == AXP_NODE_BUTTON) {
    assert(token != NULL);
    r->token = *token;
  } else assert(token == NULL);
  return AXP_UI_OK;
}
static axp_ui_result set_text(void *ctx, uint32_t id, const char *text) {
  (void)ctx; (void)id; (void)text;
  return AXP_UI_OK;
}
static axp_ui_result remove_node(void *ctx, uint32_t id) {
  (void)ctx; (void)id;
  return AXP_UI_OK;
}
static void committed(void *ctx, uint64_t revision) {
  assert(revision > 0);
  ((recorder *)ctx)->commits++;
}
static void quarantined(void *ctx, axp_ui_result why) {
  (void)why;
  ((recorder *)ctx)->quarantines++;
}
static int64_t major(void) { return 1; }
static int64_t minor(void) { return 0; }
static int64_t init(void) { return 0; }
static int64_t update(int64_t state, int64_t action) {
  return action == 7 ? state + 1 : state;
}
static int64_t count(int64_t state) { (void)state; return 2; }
static int64_t kind(int64_t state, int64_t node) {
  (void)state;
  return node == 0 ? AXP_NODE_COLUMN : AXP_NODE_BUTTON;
}
static int64_t parent(int64_t state, int64_t node) {
  (void)state;
  return node == 0 ? -1 : 0;
}
static int64_t action(int64_t state, int64_t node) {
  (void)state;
  return node == 1 ? 7 : 0;
}
static int64_t text_len(int64_t state, int64_t node) {
  (void)state;
  return node == 1 ? 3 : 0;
}
static int64_t text_byte(int64_t state, int64_t node, int64_t index) {
  (void)state;
  const char *s="tap";
  return node == 1 && index >= 0 && index < 3 ? (unsigned char)s[index] : -1;
}
static const axp_guest_v1 GUEST = {
  major, minor, init, update, count, kind, parent, action, text_len, text_byte
};
static axp_app *make(recorder *r) {
  axp_adapter_v1 adapter = {sizeof adapter, 0, r, is_ui, post,
    create, set_text, remove_node, committed, quarantined};
  axp_app *app = NULL;
  assert(axp_app_create(&GUEST,&adapter,&app)==AXP_UI_OK);
  assert(app != NULL);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(r->commits==1);
  return app;
}
int main(void) {
  recorder a_rec={1,0,0,{0}}, b_rec={1,0,0,{0}};
  axp_app *a=make(&a_rec), *b=make(&b_rec);
  const axp_ui_handle_v1 token_a=a_rec.token, token_b=b_rec.token;
  assert(token_a.generation != 0 && token_b.generation != 0);
  /* A valid token for scene A grants no authority in scene B. */
  assert(axp_app_press(b,token_a)==AXP_UI_STALE);
  assert(axp_app_pending_events(b)==0);
  assert(axp_app_press(a,token_b)==AXP_UI_STALE);
  assert(axp_app_pending_events(a)==0);
  assert(axp_app_press(a,token_a)==AXP_UI_QUEUED);
  assert(axp_app_pending_events(a)==1);
  a_rec.on_ui=0;
  assert(axp_app_drain(a)==AXP_UI_WRONG_THREAD);
  assert(axp_app_state(a)==0 && axp_app_pending_events(a)==1);
  a_rec.on_ui=1;
  assert(axp_app_drain(a)==AXP_UI_OK);
  assert(axp_app_state(a)==1 && axp_app_state(b)==0);
  assert(axp_app_close(a)==AXP_UI_OK);
  assert(axp_app_press(a,token_a)!=AXP_UI_QUEUED);
  axp_app_destroy(a);
  /* Closing A must not revoke or drain scene B. */
  assert(axp_app_press(b,token_b)==AXP_UI_QUEUED);
  assert(axp_app_drain(b)==AXP_UI_OK);
  assert(axp_app_state(b)==1);
  assert(axp_app_close(b)==AXP_UI_OK);
  axp_app_destroy(b);
  assert(a_rec.quarantines==0 && b_rec.quarantines==0);
  puts("native cross-scene event authority: PASS (host only)");
  return 0;
}
