/* Runs the runtime against hostile C guests and a recording adapter. Everything
 * a real guest or native callback could do wrong has a case here. */
#include "../include/attoxp_app.h"
#include "../include/attoxp_smoke.h"
#include "attoxp_wire_v1.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

/* ---- recording adapter ---- */
typedef struct post_gate {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int entered, release, callback_done, owner_at_destroy, destroy_returned;
} post_gate;
typedef struct rec_node { int live; uint32_t kind, parent; char text[1024]; axp_ui_handle_v1 token; } rec_node;
typedef struct rec {
  rec_node nodes[AXP_UI_MAX_NODES + 1];
  int on_ui, commits, creates, removes, sets, quarantines;
  atomic_int drains;
  axp_ui_result last_quarantine;
  int fail_create_at; /* nth create fails, to force a mid-commit failure */
  axp_app *reenter;
  post_gate *block_post;
  axp_ui_result reenter_drain, reenter_close, reenter_submit;
} rec;
static int rec_is_ui(void *c) { return ((rec *)c)->on_ui; }
static void rec_post(void *c, axp_app *a) {
  (void)a;
  rec *r = c;
  if (r->block_post) {
    post_gate *g = r->block_post;
    pthread_mutex_lock(&g->mu);
    g->entered++;
    pthread_cond_broadcast(&g->cv);
    while (!g->release) pthread_cond_wait(&g->cv, &g->mu);
    g->callback_done++;
    atomic_fetch_add_explicit(&r->drains, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g->mu);
    return;
  }
  atomic_fetch_add_explicit(&r->drains, 1, memory_order_relaxed);
}
static axp_ui_result rec_create(void *c, uint32_t id, uint32_t kind, uint32_t parent, const char *text,
                                const axp_ui_handle_v1 *token) {
  rec *r = c;
  r->creates++;
  if (r->fail_create_at && r->creates == r->fail_create_at) return AXP_UI_UNSUPPORTED;
  assert(id >= 1 && id <= AXP_UI_MAX_NODES && !r->nodes[id].live);
  if (parent) assert(r->nodes[parent].live);
  rec_node *n = &r->nodes[id];
  n->live = 1; n->kind = kind; n->parent = parent;
  strcpy(n->text, text);
  assert((token != NULL) == (kind == AXP_NODE_BUTTON));
  if (token) n->token = *token;
  return AXP_UI_OK;
}
static axp_ui_result rec_set(void *c, uint32_t id, const char *text) {
  rec *r = c; r->sets++;
  if (r->reenter) {
    r->reenter_drain = axp_app_drain(r->reenter);
    r->reenter_close = axp_app_close(r->reenter);
    const uint8_t bytes[8] = {4, 0, 0, 0, 2, 0, 0, 0};
    axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
    b.struct_size = sizeof b; b.scene = axp_app_scene(r->reenter);
    b.expected_revision = axp_app_revision(r->reenter);
    b.encoded_data = bytes; b.encoded_size = 8; b.operation_count = 1;
    r->reenter_submit = axp_app_submit(r->reenter, &b);
  }
  assert(r->nodes[id].live);
  strcpy(r->nodes[id].text, text);
  return AXP_UI_OK;
}
static axp_ui_result rec_remove(void *c, uint32_t id) {
  rec *r = c; r->removes++;
  assert(r->nodes[id].live);
  for (uint32_t i = 1; i <= AXP_UI_MAX_NODES; ++i)
    assert(!(r->nodes[i].live && r->nodes[i].parent == id)); /* leaves first */
  memset(&r->nodes[id], 0, sizeof r->nodes[id]);
  return AXP_UI_OK;
}
static void rec_commit(void *c, uint64_t rev) { (void)rev; ((rec *)c)->commits++; }
static void rec_q(void *c, axp_ui_result why) { rec *r = c; r->quarantines++; r->last_quarantine = why; }
static axp_adapter_v1 adapter_for(rec *r) {
  axp_adapter_v1 a = {sizeof a, 0, r, rec_is_ui, rec_post, rec_create, rec_set, rec_remove, rec_commit, rec_q};
  return a;
}

/* ---- a well-behaved guest: state selects the shape ----
 * state 0..99: column[text "n=<state>", button "inc"(action 1), button "drop"(action 2)]
 * state 100+ : column[text "gone"], so the buttons disappear. */
static int64_t g_major(void) { return 1; }
static int64_t g_minor(void) { return 0; }
static int64_t g_init(void) { return 0; }
static int64_t g_update(int64_t s, int64_t action) { return action == 1 ? s + 1 : action == 2 ? 100 : s; }
static int64_t g_count(int64_t s) { return s >= 100 ? 2 : 4; }
static int64_t g_kind(int64_t s, int64_t n) { (void)s; return n == 0 ? AXP_NODE_COLUMN : n == 1 ? AXP_NODE_TEXT : AXP_NODE_BUTTON; }
static int64_t g_parent(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : 0; }
static int64_t g_action(int64_t s, int64_t n) { (void)s; return n == 2 ? 1 : n == 3 ? 2 : 0; }
static char g_text_buf[32];
static const char *g_text(int64_t s, int64_t n) {
  if (n == 0) return "";
  if (n == 2) return "inc";
  if (n == 3) return "drop";
  if (s >= 100) return "gone";
  snprintf(g_text_buf, sizeof g_text_buf, "n=%lld", (long long)s);
  return g_text_buf;
}
static int64_t g_len(int64_t s, int64_t n) { return (int64_t)strlen(g_text(s, n)); }
static int64_t g_byte(int64_t s, int64_t n, int64_t p) { return (uint8_t)g_text(s, n)[p]; }
static const axp_guest_v1 GOOD = {g_major, g_minor, g_init, g_update, g_count, g_kind, g_parent, g_action, g_len, g_byte};

static axp_app *make(rec *r, const axp_guest_v1 *g) {
  memset(r, 0, sizeof *r);
  atomic_init(&r->drains, 0);
  r->on_ui = 1;
  axp_adapter_v1 ad = adapter_for(r);
  axp_app *a = NULL;
  assert(axp_app_create(g, &ad, &a) == AXP_UI_OK);
  return a;
}
static void finish(axp_app *a) { axp_app_close(a); axp_app_destroy(a); }

static void test_happy_path(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(r.commits == 1 && axp_app_revision(a) == 1);
  assert(!strcmp(r.nodes[2].text, "n=0") && !strcmp(r.nodes[3].text, "inc"));
  const uint64_t trace0 = axp_app_trace(a);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED && r.drains == 1);
  assert(axp_app_pending_events(a) == 1);
  assert(!strcmp(r.nodes[2].text, "n=0")); /* nothing happens until the drain */
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "n=1") && axp_app_state(a) == 1);
  assert(axp_app_revision(a) == 2 && axp_app_trace(a) != trace0);
  assert(r.creates == 4 && r.sets == 1); /* minimal diff: only the label moved */
  finish(a);
}

static void test_trace_is_deterministic_despite_random_tokens(void) {
  uint64_t traces[2];
  uint64_t first_nonce = 0;
  for (int i = 0; i < 2; ++i) {
    rec r; axp_app *a = make(&r, &GOOD);
    assert(axp_app_start(a) == AXP_UI_OK);
    assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
    assert(axp_app_drain(a) == AXP_UI_OK);
    if (i == 0) first_nonce = r.nodes[3].token.nonce_hi;
    else assert(r.nodes[3].token.nonce_hi != first_nonce);
    traces[i] = axp_app_trace(a);
    finish(a);
  }
  assert(traces[0] == traces[1]);
}

static void test_stale_and_forged_tokens(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 inc = r.nodes[3].token, drop = r.nodes[4].token;
  /* Forgeries: wrong nonce, wrong generation, the scene's own handle. */
  axp_ui_handle_v1 bad = inc; bad.nonce_lo ^= 1;
  assert(axp_app_press(a, bad) == AXP_UI_STALE);
  bad = inc; bad.generation += 1;
  assert(axp_app_press(a, bad) == AXP_UI_STALE);
  assert(axp_app_press(a, axp_app_scene(a)) == AXP_UI_STALE); /* a scene handle is not a press token */
  assert(axp_app_pending_events(a) == 0);
  /* Press drop then inc; drop removes inc, so inc must die at the recheck even
   * though it was valid when admitted. */
  assert(axp_app_press(a, drop) == AXP_UI_QUEUED);
  assert(axp_app_press(a, inc) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(axp_app_state(a) == 100 && axp_app_stale_presses(a) == 1);
  assert(!r.nodes[3].live && r.removes == 2);
  /* And it stays dead on any later attempt (callback after dispose). */
  assert(axp_app_press(a, inc) == AXP_UI_STALE);
  finish(a);
}

static void test_wrong_thread(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  r.on_ui = 0;
  assert(axp_app_start(a) == AXP_UI_WRONG_THREAD);
  assert(r.creates == 0);
  r.on_ui = 1;
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  r.on_ui = 0;
  assert(axp_app_drain(a) == AXP_UI_WRONG_THREAD);
  assert(axp_app_state(a) == 0 && axp_app_pending_events(a) == 1);
  assert(axp_app_close(a) == AXP_UI_WRONG_THREAD);
  r.on_ui = 1;
  finish(a);
}

static void test_abi_negotiation(void) {
  rec r; memset(&r, 0, sizeof r); r.on_ui = 1;
  axp_adapter_v1 ad = adapter_for(&r);
  axp_app *a = NULL;
  axp_guest_v1 g = GOOD;
  g.abi_major = g_minor; /* reports 0 */
  assert(axp_app_create(&g, &ad, &a) == AXP_UI_BAD_ABI);
  g = GOOD;
  g.abi_minor = g_major; /* reports 1 */
  assert(axp_app_create(&g, &ad, &a) == AXP_UI_BAD_ABI);
  g = GOOD; g.update = NULL;
  assert(axp_app_create(&g, &ad, &a) == AXP_UI_BAD_ARGUMENT);
  axp_adapter_v1 bad = ad; bad.reserved_zero = 1;
  assert(axp_app_create(&GOOD, &bad, &a) == AXP_UI_BAD_ARGUMENT);
  bad = ad; bad.struct_size = 4;
  assert(axp_app_create(&GOOD, &bad, &a) == AXP_UI_BAD_ARGUMENT);
  assert(a == NULL);
}

/* ---- hostile guests: each must quarantine with nothing on screen ---- */
static int64_t h_count_zero(int64_t s) { (void)s; return 0; }
static int64_t h_count_neg(int64_t s) { (void)s; return -1; }
static int64_t h_count_huge(int64_t s) { (void)s; return INT64_MAX; }
static int64_t h_count_over(int64_t s) { (void)s; return AXP_UI_MAX_NODES + 1; }
static int64_t h_kind_bad(int64_t s, int64_t n) { (void)s; (void)n; return 99; }
static int64_t h_parent_self(int64_t s, int64_t n) { (void)s; return n; }
static int64_t h_parent_forward(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n + 1; }
static int64_t h_parent_neg(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : -5; }
static int64_t h_parent_leaf(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n == 1 ? 0 : 1; }
static int64_t h_len_neg(int64_t s, int64_t n) { (void)s; (void)n; return -1; }
static int64_t h_len_huge(int64_t s, int64_t n) { (void)s; (void)n; return INT64_MAX; }
static int64_t h_len_over(int64_t s, int64_t n) { (void)s; return n == 1 ? AXP_UI_MAX_TEXT_BYTES + 1 : 0; }
static int64_t h_len_one(int64_t s, int64_t n) { (void)s; return n == 1 ? 1 : 0; }
static int64_t h_len_two(int64_t s, int64_t n) { (void)s; return n == 1 ? 2 : 0; }
static int64_t h_byte_range(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 256; }
static int64_t h_byte_neg(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return -1; }
static int64_t h_byte_nul(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 0; }
static int64_t h_byte_overlong(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; return p == 0 ? 0xC0 : 0x80; }
static int64_t h_action_on_text(int64_t s, int64_t n) { (void)s; return n == 1 ? 7 : 0; }
static int64_t h_text_on_col(int64_t s, int64_t n) { (void)s; return n == 0 ? 1 : 0; }
static int64_t h_byte_a(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 'a'; }

static void expect_quarantine(const axp_guest_v1 *g) {
  rec r; axp_app *a = make(&r, g);
  assert(axp_app_start(a) != AXP_UI_OK);
  assert(axp_app_quarantined(a) && r.quarantines == 1 && r.commits == 0);
  assert(r.creates == 0); /* validation precedes any native mutation */
  assert(axp_app_press(a, (axp_ui_handle_v1){1, 1, 1}) == AXP_UI_QUARANTINED);
  finish(a);
}
#define HOSTILE(field, fn) do { axp_guest_v1 g = GOOD; g.field = fn; expect_quarantine(&g); } while (0)
static void test_hostile_guests(void) {
  HOSTILE(node_count, h_count_zero);
  HOSTILE(node_count, h_count_neg);
  HOSTILE(node_count, h_count_huge);
  HOSTILE(node_count, h_count_over);
  HOSTILE(node_kind, h_kind_bad);
  HOSTILE(node_parent, h_parent_self);
  HOSTILE(node_parent, h_parent_forward);
  HOSTILE(node_parent, h_parent_neg);
  HOSTILE(node_parent, h_parent_leaf); /* text/button cannot have children */
  HOSTILE(node_text_len, h_len_neg);
  HOSTILE(node_text_len, h_len_huge);
  HOSTILE(node_text_len, h_len_over);
  HOSTILE(node_action, h_action_on_text);
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_one; g.node_text_byte = h_byte_range; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_one; g.node_text_byte = h_byte_neg; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_one; g.node_text_byte = h_byte_nul; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_len_two; g.node_text_byte = h_byte_overlong; expect_quarantine(&g); }
  { axp_guest_v1 g = GOOD; g.node_text_len = h_text_on_col; g.node_text_byte = h_byte_a; expect_quarantine(&g); }
}

/* A later hostile view must not disturb what is already on screen. */
static int64_t turn_count(int64_t s) { return s == 0 ? 4 : INT64_MAX; }
static void test_quarantine_after_good_commit(void) {
  axp_guest_v1 g = GOOD; g.node_count = turn_count;
  rec r; axp_app *a = make(&r, &g);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 inc = r.nodes[3].token;
  assert(axp_app_press(a, inc) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_QUARANTINED);
  assert(r.commits == 1 && !strcmp(r.nodes[2].text, "n=0"));
  assert(axp_app_failure(a) == AXP_UI_QUOTA);
  assert(axp_app_press(a, inc) == AXP_UI_QUARANTINED);
  finish(a);
}

static void test_mid_commit_adapter_failure(void) {
  rec r; memset(&r, 0, sizeof r); r.on_ui = 1; r.fail_create_at = 3;
  axp_adapter_v1 ad = adapter_for(&r);
  axp_app *a = NULL;
  assert(axp_app_create(&GOOD, &ad, &a) == AXP_UI_OK);
  assert(axp_app_start(a) == AXP_UI_QUARANTINED);
  assert(r.commits == 0 && r.quarantines == 1 && r.last_quarantine == AXP_UI_UNSUPPORTED);
  assert(axp_app_revision(a) == 0);
  finish(a);
}

static void test_reentry_from_inside_a_commit_denied(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  r.reenter = a; /* the commit's set_text calls back into the app */
  assert(axp_app_drain(a) == AXP_UI_OK);
  r.reenter = NULL;
  assert(r.reenter_drain == AXP_UI_REENTRANT);
  assert(r.reenter_close == AXP_UI_REENTRANT);
  assert(r.reenter_submit == AXP_UI_REENTRANT);
  assert(axp_app_revision(a) == 2 && !strcmp(r.nodes[2].text, "n=1"));
  finish(a);
}

static void test_queue_quota(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  int queued = 0;
  axp_ui_result last = AXP_UI_QUEUED;
  while ((last = axp_app_press(a, r.nodes[3].token)) == AXP_UI_QUEUED) queued++;
  assert(last == AXP_UI_QUOTA && queued == 64);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(axp_app_state(a) == 64 && axp_app_pending_events(a) == 0);
  finish(a);
}

static void test_close_revokes(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 inc = r.nodes[3].token, scene = axp_app_scene(a);
  assert(axp_app_press(a, inc) == AXP_UI_QUEUED);
  assert(axp_app_close(a) == AXP_UI_OK);
  assert(axp_app_pending_events(a) == 0);
  assert(axp_app_press(a, inc) == AXP_UI_CLOSED_SCENE);
  assert(axp_app_close(a) == AXP_UI_CLOSED_SCENE);
  axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
  const uint8_t bytes[8] = {4, 0, 0, 0, 2, 0, 0, 0};
  b.struct_size = sizeof b; b.scene = scene; b.encoded_data = bytes; b.encoded_size = 8; b.operation_count = 1;
  assert(axp_app_submit(a, &b) == AXP_UI_CLOSED_SCENE);
  axp_app_destroy(a);
}

/* A worker has already entered post_drain but the owner closes the app.
 * Destruction must wait for the admitted callback, without asking it to
 * synchronously execute an event drain on the UI thread. */
typedef struct press_worker {
  axp_app *app;
  axp_ui_handle_v1 token;
  axp_ui_result result;
} press_worker;
static void *press_while_closing(void *ctx) {
  press_worker *w = ctx;
  w->result = axp_app_press(w->app, w->token);
  return NULL;
}
typedef struct destroy_worker {
  axp_app *app;
  post_gate *gate;
  axp_ui_result close_result;
} destroy_worker;
static void *close_and_destroy_on_owner(void *ctx) {
  destroy_worker *owner = ctx;
  post_gate *g = owner->gate;
  owner->close_result = axp_app_close(owner->app);
  pthread_mutex_lock(&g->mu);
  g->owner_at_destroy = 1;
  pthread_cond_broadcast(&g->cv);
  pthread_mutex_unlock(&g->mu);
  axp_app_destroy(owner->app);
  pthread_mutex_lock(&g->mu);
  g->destroy_returned = 1;
  pthread_cond_broadcast(&g->cv);
  pthread_mutex_unlock(&g->mu);
  return NULL;
}
static void test_destroy_waits_for_admitted_post(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  post_gate g = {0};
  assert(!pthread_mutex_init(&g.mu, NULL));
  assert(!pthread_cond_init(&g.cv, NULL));
  r.block_post = &g;
  enum { POST_WORKERS = 4 };
  press_worker workers[POST_WORKERS];
  pthread_t pressers[POST_WORKERS];
  for (int i = 0; i < POST_WORKERS; ++i) {
    workers[i] = (press_worker){a, r.nodes[3].token, AXP_UI_BAD_ARGUMENT};
    assert(!pthread_create(&pressers[i], NULL, press_while_closing, &workers[i]));
  }
  destroy_worker owner = {a, &g, AXP_UI_BAD_ARGUMENT};
  pthread_t destroyer;

  /* Barrier 1: worker admitted the callback and is blocked inside it. */
  pthread_mutex_lock(&g.mu);
  while (g.entered != POST_WORKERS) pthread_cond_wait(&g.cv, &g.mu);
  pthread_mutex_unlock(&g.mu);
  assert(!pthread_create(&destroyer, NULL, close_and_destroy_on_owner, &owner));

  /* Barrier 2: owner has completed close and is about to call destroy.
   * The timed wait checks for premature return (not sleep-based polling).
   * Its timeout is a watchdog, not a statement of real-time performance. */
  pthread_mutex_lock(&g.mu);
  while (!g.owner_at_destroy) pthread_cond_wait(&g.cv, &g.mu);
  struct timespec until;
  assert(timespec_get(&until, TIME_UTC) == TIME_UTC);
  until.tv_nsec += 500000000L;
  if (until.tv_nsec >= 1000000000L) {
    until.tv_sec++; until.tv_nsec -= 1000000000L;
  }
  int wait_result = 0;
  while (!g.destroy_returned && wait_result != ETIMEDOUT)
    wait_result = pthread_cond_timedwait(&g.cv, &g.mu, &until);
  assert(wait_result == 0 || wait_result == ETIMEDOUT);
  /* A source mutant that omits the in-flight wait can finish here while
   * the callback is still held. The negative control must detect this. */
  if (g.destroy_returned) fputs("ATTOXP_POST_QUIESCENCE_VIOLATION\n", stderr);
  assert(!g.destroy_returned);
  g.release = 1;
  pthread_cond_broadcast(&g.cv);
  pthread_mutex_unlock(&g.mu);

  for (int i = 0; i < POST_WORKERS; ++i) {
    assert(!pthread_join(pressers[i], NULL));
    assert(workers[i].result == AXP_UI_QUEUED);
  }
  assert(!pthread_join(destroyer, NULL));
  assert(owner.close_result == AXP_UI_OK);
  assert(g.entered == POST_WORKERS && g.callback_done == POST_WORKERS);
  assert(g.destroy_returned && r.drains == POST_WORKERS);
  assert(!pthread_cond_destroy(&g.cv));
  assert(!pthread_mutex_destroy(&g.mu));
}

/* The batch entry, exercised the way an external caller would use it. */
/* Moves between two trees the way screens do: state 0 is a button at id 3, state 1
 * is a row at id 3 holding a button at id 4, so every press rebuilds the buttons.
 * The handle table could not back this: it keeps retired identities for a scene's
 * whole life. Tokens must not run out however long the app runs. */
static int64_t toggle_update(int64_t s, int64_t action) { (void)action; return s == 0 ? 1 : 0; }
static int64_t toggle_count(int64_t s) { return s == 0 ? 3 : 4; }
static int64_t toggle_kind(int64_t s, int64_t n) {
  if (n == 0) return AXP_NODE_COLUMN;
  if (n == 1) return AXP_NODE_TEXT;
  return (n == 2 && s == 1) ? AXP_NODE_ROW : AXP_NODE_BUTTON;
}
static int64_t toggle_parent(int64_t s, int64_t n) { (void)s; return n == 0 ? -1 : n == 3 ? 2 : 0; }
static int64_t toggle_action(int64_t s, int64_t n) { return (s == 0 && n == 2) || (s == 1 && n == 3) ? 1 : 0; }
static int64_t toggle_len(int64_t s, int64_t n) { return n == 0 || (n == 2 && s == 1) ? 0 : 1; }
static int64_t toggle_byte(int64_t s, int64_t n, int64_t p) { (void)s; (void)n; (void)p; return 'x'; }

static void test_long_running_scene_rebuilds_buttons(void) {
  const axp_guest_v1 g = {g_major, g_minor, g_init, toggle_update, toggle_count, toggle_kind,
                          toggle_parent, toggle_action, toggle_len, toggle_byte};
  rec r; axp_app *a = make(&r, &g);
  assert(axp_app_start(a) == AXP_UI_OK);
  uint64_t last_generation = 0;
  for (int i = 0; i < 40000; ++i) {
    const axp_ui_handle_v1 live = r.nodes[axp_app_state(a) == 0 ? 3 : 4].token;
    assert(live.generation > last_generation); /* never reused */
    last_generation = live.generation;
    assert(axp_app_press(a, live) == AXP_UI_QUEUED);
    assert(axp_app_drain(a) == AXP_UI_OK);
    assert(axp_app_press(a, live) == AXP_UI_STALE); /* its button is gone */
  }
  assert(!axp_app_quarantined(a) && axp_app_revision(a) == 40001);
  finish(a);
}

static void test_submit_abi(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  uint8_t bytes[256];
  axp_wire_writer w; axp_wire_writer_init(&w, bytes, sizeof bytes);
  axp_wire_write_set_text(&w, 2, (const uint8_t *)"hello", 5);
  axp_ui_batch_v1 b; memset(&b, 0, sizeof b);
  b.struct_size = sizeof b; b.scene = axp_app_scene(a); b.expected_revision = 1;
  b.encoded_data = bytes; b.encoded_size = (uint32_t)w.size; b.operation_count = w.op_count;

  assert(axp_app_submit(NULL, &b) == AXP_UI_BAD_ARGUMENT);
  assert(axp_app_submit(a, NULL) == AXP_UI_BAD_ARGUMENT);
  axp_ui_batch_v1 x = b; x.struct_size = 8;
  assert(axp_app_submit(a, &x) == AXP_UI_BAD_ARGUMENT);
  x = b; x.scene.nonce_lo ^= 1;
  assert(axp_app_submit(a, &x) == AXP_UI_STALE); /* forged scene */
  x = b; x.scene.generation += 1;
  assert(axp_app_submit(a, &x) == AXP_UI_STALE); /* stale generation */
  x = b; x.expected_revision = 7;
  assert(axp_app_submit(a, &x) == AXP_UI_REVISION);
  x = b; x.operation_count = 2;
  assert(axp_app_submit(a, &x) == AXP_UI_BAD_ARGUMENT); /* lied about op count */
  r.on_ui = 0;
  assert(axp_app_submit(a, &b) == AXP_UI_WRONG_THREAD);
  r.on_ui = 1;
  assert(!strcmp(r.nodes[2].text, "n=0") && axp_app_revision(a) == 1); /* all rejected */

  assert(axp_app_submit(a, &b) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "hello") && axp_app_revision(a) == 2);
  assert(axp_app_submit(a, &b) == AXP_UI_REVISION); /* no replay */

  /* A rejected batch touching a removed node leaves the UI and revision alone. */
  axp_wire_writer_init(&w, bytes, sizeof bytes);
  axp_wire_write_set_text(&w, 2, (const uint8_t *)"partial", 7);
  axp_wire_write_set_text(&w, 99, (const uint8_t *)"nope", 4);
  b.expected_revision = 2; b.encoded_size = (uint32_t)w.size; b.operation_count = w.op_count;
  assert(axp_app_submit(a, &b) == AXP_UI_BAD_ARGUMENT);
  assert(!strcmp(r.nodes[2].text, "hello") && axp_app_revision(a) == 2);

  /* The next guest render still converges from the externally committed text. */
  assert(axp_app_press(a, r.nodes[3].token) == AXP_UI_QUEUED);
  assert(axp_app_drain(a) == AXP_UI_OK);
  assert(!strcmp(r.nodes[2].text, "n=1"));
  finish(a);
}

/* Concurrent admission from many threads; run under TSan. */
static void *hammer(void *ctx) {
  void **args = ctx;
  axp_app *a = args[0];
  const axp_ui_handle_v1 *token = args[1];
  for (int i = 0; i < 2000; ++i) {
    const axp_ui_result s = axp_app_press(a, *token);
    assert(s == AXP_UI_QUEUED || s == AXP_UI_QUOTA);
  }
  return NULL;
}
static void test_concurrent_press(void) {
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_ui_handle_v1 token = r.nodes[3].token;
  void *args[2] = {a, (void *)&token};
  pthread_t threads[4];
  for (int i = 0; i < 4; ++i) assert(!pthread_create(&threads[i], NULL, hammer, args));
  for (int i = 0; i < 4; ++i) assert(!pthread_join(threads[i], NULL));
  assert(axp_app_pending_events(a) == 64);
  finish(a);
}

/* A run may not begin until the platform says the app is on screen. */
static int ready_after;
static int fake_ready(void *ctx) { (void)ctx; return ready_after-- <= 0; }
static int no_press(void *ctx, uint32_t node) { (void)ctx; (void)node; return 0; }
static int reads_seen;
static int count_read(void *ctx, uint32_t node, char *out, size_t cap) {
  (void)ctx; (void)node; (void)cap; reads_seen++; strcpy(out, "n=0"); return 1;
}
static void test_smoke_waits_for_visibility(void) {
  static const axp_smoke_step steps[] = {{AXP_SMOKE_EXPECT, 2, "n=0"}, {AXP_SMOKE_END, 0, 0}};
  rec r; axp_app *a = make(&r, &GOOD);
  assert(axp_app_start(a) == AXP_UI_OK);
  const axp_smoke_script script = {"t", steps, 1, axp_app_trace(a)};
  axp_smoke_driver d = {NULL, no_press, count_read, fake_ready};
  axp_smoke smoke;

  /* Becomes visible on the fourth tick: nothing is read before that. */
  ready_after = 3; reads_seen = 0;
  axp_smoke_begin(&smoke, &script);
  for (int i = 0; i < 3; ++i) {
    assert(axp_smoke_tick(&smoke, a, &d) == AXP_SMOKE_RUNNING);
    assert(reads_seen == 0);
  }
  axp_smoke_status status;
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) {}
  assert(status == AXP_SMOKE_PASS && reads_seen == 1);

  /* Never visible: fails instead of passing or hanging. */
  ready_after = 1 << 30; reads_seen = 0;
  axp_smoke_begin(&smoke, &script);
  uint32_t ticks = 0;
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) ticks++;
  assert(status == AXP_SMOKE_FAIL && reads_seen == 0 && ticks == AXP_SMOKE_READY_TICKS - 1);
  assert(strstr(smoke.message, "never became visible"));

  /* No gate, as in host harnesses, starts straight away. */
  d.ready = NULL; reads_seen = 0;
  axp_smoke_begin(&smoke, &script);
  while ((status = axp_smoke_tick(&smoke, a, &d)) == AXP_SMOKE_RUNNING) {}
  assert(status == AXP_SMOKE_PASS && reads_seen == 1);
  finish(a);
}

int main(void) {
  test_happy_path();
  test_trace_is_deterministic_despite_random_tokens();
  test_stale_and_forged_tokens();
  test_wrong_thread();
  test_abi_negotiation();
  test_hostile_guests();
  test_quarantine_after_good_commit();
  test_mid_commit_adapter_failure();
  test_reentry_from_inside_a_commit_denied();
  test_queue_quota();
  test_close_revokes();
  test_destroy_waits_for_admitted_post();
  test_long_running_scene_rebuilds_buttons();
  test_submit_abi();
  test_concurrent_press();
  test_smoke_waits_for_visibility();
  puts("app runtime tests: PASS");
  return 0;
}
