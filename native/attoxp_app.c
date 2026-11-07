#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* getentropy on glibc */
#endif
#include "../include/attoxp_app.h"
#include "../include/attoxp_handle_table.h"
#include "attoxp_wire_v1.h"
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <bcrypt.h>
#else
#include <unistd.h>
#endif

enum { HANDLE_KIND_SCENE = 1 };
#define QUEUE_CAPACITY 64u
/* Max outstanding independent schedule claims per scene. */
#define MAX_DISPATCH_CLAIMS 128u
/* Global process registry is bounded and recycled using a process-wide
 * monotonic generation. A historical value is never revived by slot reuse. */
#define VALUE_REGISTRY_SLOTS 256u
/* Stops a guest from spending unbounded time building one view. */
#define MAX_TEXT_BYTES AXP_UI_MAX_TEXT_BYTES

typedef struct staged_node {
  uint8_t kind;
  uint32_t parent; /* wire id; 0 = scene root */
  int64_t action;
  uint32_t text_len;
  uint8_t text[MAX_TEXT_BYTES];
} staged_node;

typedef struct retained_node {
  uint32_t text_len;
  uint8_t text[MAX_TEXT_BYTES];
} retained_node;

struct axp_dispatch_ticket { axp_app *app; uint64_t sequence; };

struct axp_app {
  axp_guest_v1 guest;
  axp_adapter_v1 adapter;
  void (*post_drain_ticket)(void *ctx, axp_dispatch_ticket *ticket);
  axp_ui_result (*post_drain_value)(void *ctx, axp_dispatch_value_v3 token);
  uint32_t dispatch_claims; /* under queue_mu */
  int destroy_requested; /* under queue_mu */
  axp_handle_table table;
  axp_principal principal;
  axp_handle scene;
  int64_t state;
  uint64_t revision;
  uint64_t trace;
  uint32_t stale_presses;
  axp_ui_result failure;
  int started, starting, closed, quarantined, committing, draining;

  axp_wire_tree tree;
  axp_wire_tree stage;
  retained_node retained[AXP_UI_MAX_NODES + 1u];
  staged_node view[AXP_UI_MAX_NODES];
  uint8_t encoded[ATTOXP_UI_MAX_BYTES];
  uint8_t copied[ATTOXP_UI_MAX_BYTES];

  axp_mutex queue_mu; /* guards the queue and press_tokens */
  axp_handle queue[QUEUE_CAPACITY];
  /* 0 denotes v1 callback; each v2 event has a unique scene-local sequence.
   * Cancel and settle target exactly their own queued event, not all events. */
  uint64_t queue_dispatch_sequences[QUEUE_CAPACITY];
  uint64_t next_dispatch_sequence;
  uint32_t queue_head, queue_count;
  /* Live press tokens by node id; all zero when the node has none. These are not
   * table handles: the table retires identities for a scene's whole life, while a
   * long-running scene rebuilds buttons without limit. Each token gets fresh random
   * nonces and a generation that never repeats, so a stale one can never match. */
  axp_handle press_tokens[AXP_UI_MAX_NODES + 1u];
  uint64_t next_press_generation;
};

static int random_bytes(void *out, size_t n) {
#if defined(_WIN32)
  return BCryptGenRandom(NULL, (PUCHAR)out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#elif defined(__APPLE__) || defined(__ANDROID__)
  arc4random_buf(out, n);
  return 1;
#else
  return getentropy(out, n) == 0;
#endif
}
static int random_u64(uint64_t *out) {
  /* CSPRNG failure or a broken host entropy provider must not spin forever
   * producing an invalid nonce. Four independent zero draws are an admission
   * failure; zero is reserved by every scene/token ABI. */
  for (unsigned attempt=0; attempt<4u; ++attempt) {
    if (!random_bytes(out, sizeof *out)) return 0;
    if (*out != 0) return 1;
  }
  return 0;
}

static axp_handle from_ui(axp_ui_handle_v1 h) {
  axp_handle r = {h.nonce_hi, h.nonce_lo, h.generation};
  return r;
}
static axp_ui_handle_v1 to_ui(axp_handle h) {
  axp_ui_handle_v1 r = {h.nonce_hi, h.nonce_lo, h.generation};
  return r;
}
static axp_ui_result map_table(axp_h_status s) {
  switch (s) {
    case AXP_H_OK: return AXP_UI_OK;
    case AXP_H_STALE: return AXP_UI_STALE;
    case AXP_H_DENIED: return AXP_UI_WRONG_OWNER;
    case AXP_H_CLOSED: return AXP_UI_CLOSED_SCENE;
    case AXP_H_QUOTA: return AXP_UI_QUOTA;
    default: return AXP_UI_BAD_ARGUMENT;
  }
}

/* Terminal. Revokes every token first so no late click reaches a dead tree. */
static void quarantine(axp_app *a, axp_ui_result why) {
  if (a->quarantined) return;
  axp_mutex_lock(&a->queue_mu);
  a->quarantined = 1;
  a->queue_count = 0;
  memset(a->press_tokens, 0, sizeof a->press_tokens);
  axp_mutex_unlock(&a->queue_mu);
  a->failure = why;
  axp_table_close_scene(&a->table, a->principal.app, a->principal.scene);
  if (a->adapter.quarantined) a->adapter.quarantined(a->adapter.ctx, why);
}

static void trace_mix(uint64_t *hash, const uint8_t *data, size_t size) {
  uint64_t h = *hash;
  for (size_t i = 0; i < size; ++i) {
    h ^= data[i];
    h *= 1099511628211ull;
  }
  *hash = h;
}

static axp_ui_result open_press_token(axp_app *a, uint32_t id, axp_handle *out) {
  uint64_t hi, lo;
  if (!random_u64(&hi) || !random_u64(&lo)) return AXP_UI_QUOTA;
  axp_mutex_lock(&a->queue_mu);
  /* A generation must never wrap: 0 is invalid and a reused value could
   * eventually revive a retired action token. Quarantine the scene when its
   * finite generation space is exhausted, before publishing a new token. */
  if (a->next_press_generation == UINT64_MAX) {
    axp_mutex_unlock(&a->queue_mu);
    return AXP_UI_QUOTA;
  }
  const axp_handle token = {hi, lo, ++a->next_press_generation};
  a->press_tokens[id] = token;
  axp_mutex_unlock(&a->queue_mu);
  *out = token;
  return AXP_UI_OK;
}
static void revoke_press_token(axp_app *a, uint32_t id) {
  axp_mutex_lock(&a->queue_mu);
  memset(&a->press_tokens[id], 0, sizeof a->press_tokens[id]);
  axp_mutex_unlock(&a->queue_mu);
}
/* Caller holds queue_mu. Returns the node id, or 0 if no live token matches. */
static uint32_t find_press_token(const axp_app *a, axp_handle token) {
  if (token.generation == 0) return 0;
  for (uint32_t id = 1; id <= AXP_UI_MAX_NODES; ++id) {
    const axp_handle *live = &a->press_tokens[id];
    if (live->generation == token.generation && live->nonce_hi == token.nonce_hi &&
        live->nonce_lo == token.nonce_lo)
      return id;
  }
  return 0;
}

static axp_ui_result apply_op(axp_app *a, const axp_wire_op *op) {
  char text[MAX_TEXT_BYTES + 1u];
  retained_node *r = &a->retained[op->id];
  void *ctx = a->adapter.ctx;
  switch (op->code) {
    case AXP_WIRE_CREATE: {
      memcpy(text, op->text, op->text_len);
      text[op->text_len] = '\0';
      memset(r, 0, sizeof *r);
      memcpy(r->text, op->text, op->text_len);
      r->text_len = op->text_len;
      axp_ui_handle_v1 ui_token;
      const axp_ui_handle_v1 *token = NULL;
      if (op->kind == AXP_NODE_BUTTON) {
        axp_handle opened_token;
        const axp_ui_result opened = open_press_token(a, op->id, &opened_token);
        if (opened != AXP_UI_OK) return opened;
        ui_token = to_ui(opened_token);
        token = &ui_token;
      }
      return a->adapter.create_node(ctx, op->id, op->kind, op->parent, text, token);
    }
    case AXP_WIRE_SET_TEXT:
      memcpy(text, op->text, op->text_len);
      text[op->text_len] = '\0';
      memcpy(r->text, op->text, op->text_len);
      r->text_len = op->text_len;
      return a->adapter.set_text(ctx, op->id, text);
    case AXP_WIRE_SET_ACTION:
      return AXP_UI_OK; /* Lives in the tree; the widget never sees actions. */
    case AXP_WIRE_REMOVE:
      /* Revoke before the native view goes, so a racing click reads as stale. */
      revoke_press_token(a, op->id);
      memset(r, 0, sizeof *r);
      return a->adapter.remove_node(ctx, op->id);
    default:
      return AXP_UI_BAD_ARGUMENT;
  }
}

/* All-or-nothing up to the point native mutation starts; quarantine after it. */
static axp_ui_result app_submit(axp_app *a, const axp_ui_batch_v1 *b) {
  if (!axp_ui_valid_batch_shape(b)) return AXP_UI_BAD_ARGUMENT;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->quarantined) return AXP_UI_QUARANTINED;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->committing) return AXP_UI_REENTRANT;
  const axp_h_status scene =
      axp_table_check(&a->table, a->principal, HANDLE_KIND_SCENE, from_ui(b->scene));
  if (scene != AXP_H_OK) return map_table(scene);
  if (b->expected_revision != a->revision) return AXP_UI_REVISION;
  if (a->revision == UINT64_MAX) return AXP_UI_QUOTA;

  /* The batch is borrowed: copy first so the caller cannot change it between
   * validation and commit. */
  memcpy(a->copied, b->encoded_data, b->encoded_size);
  const axp_ui_result valid = axp_wire_validate(&a->tree, a->copied, b->encoded_size,
                                                b->operation_count, &a->stage);
  if (valid != AXP_UI_OK) return valid;

  a->committing = 1;
  axp_wire_cursor cursor;
  axp_wire_cursor_init(&cursor, a->copied, b->encoded_size);
  axp_wire_op op;
  while (axp_wire_next(&cursor, &op) == 1) {
    const axp_ui_result applied = apply_op(a, &op);
    if (applied != AXP_UI_OK) {
      a->committing = 0;
      quarantine(a, applied);
      return AXP_UI_QUARANTINED;
    }
  }
  memcpy(&a->tree, &a->stage, sizeof a->tree);
  a->revision++;
  uint8_t rev[8];
  for (int i = 0; i < 8; ++i) rev[i] = (uint8_t)(a->revision >> (8 * i));
  trace_mix(&a->trace, rev, sizeof rev);
  trace_mix(&a->trace, a->copied, b->encoded_size);
  /* The committed() callback is still an adapter callback: do not permit it
   * to recursively submit, drain or close the scene during publication. */
  if (a->adapter.committed) a->adapter.committed(a->adapter.ctx, a->revision);
  a->committing = 0;
  return AXP_UI_OK;
}

axp_ui_result axp_app_submit(axp_app *a, const axp_ui_batch_v1 *batch) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  /* The trusted native caller cannot re-enter while guest or adapter code
   * holds a provisional view; the internal render() uses app_submit(). */
  if (a->starting || a->draining || a->committing) return AXP_UI_REENTRANT;
  if (!a->started) return AXP_UI_BAD_ARGUMENT;
  return app_submit(a, batch);
}

/* Reads the whole view through the untrusted scalar boundary. */
static axp_ui_result pull_view(axp_app *a, uint32_t *out_count) {
  const axp_guest_v1 *g = &a->guest;
  const int64_t state = a->state;
  const int64_t count = g->node_count(state);
  if (count < 1 || count > (int64_t)AXP_UI_MAX_NODES) return AXP_UI_QUOTA;
  for (int64_t i = 0; i < count; ++i) {
    staged_node *n = &a->view[i];
    const int64_t kind = g->node_kind(state, i);
    if (kind < AXP_NODE_COLUMN || kind > AXP_NODE_BUTTON) return AXP_UI_BAD_ARGUMENT;
    const int64_t parent = g->node_parent(state, i);
    /* parent < node makes a cycle unrepresentable. */
    if (i == 0 ? parent != -1 : (parent < 0 || parent >= i)) return AXP_UI_BAD_ARGUMENT;
    const int64_t len = g->node_text_len(state, i);
    if (len < 0) return AXP_UI_BAD_ARGUMENT;
    if (len > (int64_t)MAX_TEXT_BYTES) return AXP_UI_QUOTA;
    for (int64_t p = 0; p < len; ++p) {
      const int64_t byte = g->node_text_byte(state, i, p);
      if (byte < 0 || byte > 255) return AXP_UI_BAD_ARGUMENT;
      n->text[p] = (uint8_t)byte;
    }
    n->kind = (uint8_t)kind;
    n->parent = (uint32_t)(parent + 1);
    n->action = g->node_action(state, i);
    n->text_len = (uint32_t)len;
  }
  *out_count = (uint32_t)count;
  return AXP_UI_OK;
}

/* Sibling order is index order, so a structural change at index m rebuilds the
 * suffix from m: remove then append keeps every sibling list ordered. */
static void diff_view(axp_app *a, uint32_t count, axp_wire_writer *w) {
  uint32_t m = 0;
  while (m < count) {
    const axp_wire_node *old = &a->tree.nodes[m + 1];
    if (!old->live || old->kind != a->view[m].kind || old->parent != a->view[m].parent) break;
    m++;
  }
  /* Leaves first. Ids above m never parent ids at or below m in a guest tree. */
  uint32_t children[AXP_UI_MAX_NODES + 1u];
  uint8_t live[AXP_UI_MAX_NODES + 1u];
  for (uint32_t id = 0; id <= AXP_UI_MAX_NODES; ++id) {
    children[id] = a->tree.nodes[id].children;
    live[id] = a->tree.nodes[id].live;
  }
  for (int progressed = 1; progressed;) {
    progressed = 0;
    for (uint32_t id = AXP_UI_MAX_NODES; id > m; --id) {
      if (!live[id] || children[id] != 0) continue;
      axp_wire_write_remove(w, id);
      live[id] = 0;
      const uint32_t parent = a->tree.nodes[id].parent;
      if (parent) children[parent]--;
      progressed = 1;
    }
  }
  for (uint32_t i = 0; i < m; ++i) {
    const staged_node *n = &a->view[i];
    const retained_node *r = &a->retained[i + 1];
    if (n->text_len != r->text_len || memcmp(n->text, r->text, n->text_len) != 0)
      axp_wire_write_set_text(w, i + 1, n->text, n->text_len);
    if (n->action != a->tree.nodes[i + 1].action)
      axp_wire_write_set_action(w, i + 1, n->action);
  }
  for (uint32_t i = m; i < count; ++i) {
    const staged_node *n = &a->view[i];
    axp_wire_write_create(w, n->kind, i + 1, n->parent, n->action, n->text, n->text_len);
  }
}

/* A bad view is a guest bug, so it kills the app rather than half-rendering. */
static axp_ui_result render(axp_app *a) {
  uint32_t count = 0;
  const axp_ui_result pulled = pull_view(a, &count);
  if (pulled != AXP_UI_OK) {
    quarantine(a, pulled);
    return AXP_UI_QUARANTINED;
  }
  axp_wire_writer w;
  axp_wire_writer_init(&w, a->encoded, sizeof a->encoded);
  diff_view(a, count, &w);
  if (w.op_count == 0) return AXP_UI_OK;
  if (w.overflowed || w.op_count > ATTOXP_UI_MAX_OPS) {
    quarantine(a, AXP_UI_QUOTA);
    return AXP_UI_QUARANTINED;
  }
  axp_ui_batch_v1 batch;
  memset(&batch, 0, sizeof batch);
  batch.struct_size = sizeof batch;
  batch.scene = to_ui(a->scene);
  batch.expected_revision = a->revision;
  batch.request_id = a->revision + 1;
  batch.encoded_data = a->encoded;
  batch.encoded_size = (uint32_t)w.size;
  batch.operation_count = w.op_count;
  const axp_ui_result submitted = app_submit(a, &batch);
  if (submitted != AXP_UI_OK && !a->quarantined) quarantine(a, submitted);
  return submitted;
}

axp_ui_result axp_app_create(const axp_guest_v1 *guest, const axp_adapter_v1 *adapter,
                             axp_app **out) {
  if (!out) return AXP_UI_BAD_ARGUMENT;
  /* On every failure, the caller must never retain a stale app pointer.
   * Do this before guest/adapter validation and before allocating resources. */
  *out = NULL;
  if (!guest || !adapter ||
      (adapter->struct_size != sizeof *adapter &&
       adapter->struct_size != sizeof(axp_adapter_v2) &&
       adapter->struct_size != sizeof(axp_adapter_v3)) ||
      adapter->reserved_zero != 0)
    return AXP_UI_BAD_ARGUMENT;
  /* A v2 is explicitly opt-in. Never inspect the tail of a v1 adapter. */
  const int is_v2 = adapter->struct_size == sizeof(axp_adapter_v2);
  const int is_v3 = adapter->struct_size == sizeof(axp_adapter_v3);
  const axp_adapter_v2 *v2 = is_v2 ? (const axp_adapter_v2 *)adapter : NULL;
  const axp_adapter_v3 *v3 = is_v3 ? (const axp_adapter_v3 *)adapter : NULL;
  if ((is_v2 && !v2->post_drain_ticket) ||
      (is_v3 && !v3->post_drain_value) ||
      (!is_v2 && !is_v3 && !adapter->post_drain) ||
      !adapter->is_ui_thread || !adapter->create_node ||
      !adapter->set_text || !adapter->remove_node)
    return AXP_UI_BAD_ARGUMENT;
  if (!guest->abi_major || !guest->abi_minor || !guest->init || !guest->update ||
      !guest->node_count || !guest->node_kind || !guest->node_parent ||
      !guest->node_action || !guest->node_text_len || !guest->node_text_byte)
    return AXP_UI_BAD_ARGUMENT;
  if (guest->abi_major() != AXP_GUEST_ABI_MAJOR || guest->abi_minor() != AXP_GUEST_ABI_MINOR)
    return AXP_UI_BAD_ABI;
  axp_app *a = (axp_app *)calloc(1, sizeof *a);
  if (!a) return AXP_UI_QUOTA;
  a->guest = *guest;
  a->adapter = *adapter;
  a->post_drain_ticket = is_v2 ? v2->post_drain_ticket : NULL;
  a->post_drain_value = is_v3 ? v3->post_drain_value : NULL;
  a->trace = 14695981039346656037ull;
  a->principal.actor = 1;
  uint64_t scene_hi, scene_lo;
  /* Do not free the app while a successfully initialized mutex or handle
   * table is still live. Constructor failure must unwind in reverse order. */
  if (axp_mutex_init(&a->queue_mu) != 0) {
    free(a);
    return AXP_UI_QUOTA;
  }
  if (axp_table_init(&a->table) != AXP_H_OK) {
    (void)axp_mutex_destroy(&a->queue_mu);
    free(a);
    return AXP_UI_QUOTA;
  }
  if (!random_u64(&a->principal.app) || !random_u64(&a->principal.scene) ||
      !random_u64(&scene_hi) || !random_u64(&scene_lo) ||
      axp_table_open(&a->table, a->principal, HANDLE_KIND_SCENE, scene_hi, scene_lo,
                     &a->scene) != AXP_H_OK) {
    (void)axp_table_destroy(&a->table);
    (void)axp_mutex_destroy(&a->queue_mu);
    free(a);
    return AXP_UI_QUOTA;
  }
  axp_wire_tree_init(&a->tree);
  *out = a;
  return AXP_UI_OK;
}

axp_ui_result axp_app_start(axp_app *a) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  if (a->started) return AXP_UI_BAD_ARGUMENT;
  a->started = 1;
  a->starting = 1;
  a->state = a->guest.init();
  const axp_ui_result result = render(a);
  a->starting = 0;
  return result;
}

typedef struct axp_value_entry {
  axp_dispatch_value_v3 value;
  axp_app *app;
  uint64_t sequence;
  unsigned state; /* 0=vacant/reusable, 1=pending, 2=claimed */
} axp_value_entry;
static axp_mutex value_registry_mu = AXP_MUTEX_STATIC_INIT;
static axp_value_entry value_registry[VALUE_REGISTRY_SLOTS];
static uint64_t value_next_generation;

static int value_same(axp_dispatch_value_v3 l, axp_dispatch_value_v3 r) {
  return l.generation != 0 && l.generation == r.generation &&
         l.nonce_hi == r.nonce_hi && l.nonce_lo == r.nonce_lo;
}
static axp_value_entry *value_find(axp_dispatch_value_v3 token) {
  for (uint32_t i = 0; i < VALUE_REGISTRY_SLOTS; ++i) {
    axp_value_entry *e = &value_registry[i];
    if (e->state != 0 && value_same(token, e->value)) return e;
  }
  return NULL;
}

/* Lock order on admission: value_registry_mu -> app.queue_mu; every other
 * operation releases value_registry_mu before touching app.queue_mu.
 * Never call a guest or adapter while either mutex is held. */
static axp_ui_result app_press_value(axp_app *a, axp_ui_handle_v1 token) {
  /* Reject obvious invalid admissions before requesting OS entropy. These
   * checks are only advisory: close, quarantine, revocation and queue quotas
   * MUST be revalidated after random draws under the final registry/scene
   * locks. A producer's raw app pointer remains caller-owned until joined. */
  axp_mutex_lock(&a->queue_mu);
  axp_ui_result preliminary = AXP_UI_QUEUED;
  if (a->closed || a->destroy_requested) preliminary = AXP_UI_CLOSED_SCENE;
  else if (a->quarantined) preliminary = AXP_UI_QUARANTINED;
  else if (find_press_token(a, from_ui(token)) == 0) preliminary = AXP_UI_STALE;
  else if (a->queue_count == QUEUE_CAPACITY ||
           a->dispatch_claims == MAX_DISPATCH_CLAIMS ||
           a->next_dispatch_sequence == UINT64_MAX)
    preliminary = AXP_UI_QUOTA;
  axp_mutex_unlock(&a->queue_mu);
  if (preliminary != AXP_UI_QUEUED) return preliminary;

  /* Never run getentropy/BCryptGenRandom while holding global registry or
   * scene locks. A blocking entropy provider may delay this producer, but
   * must not stall admission or settlement for independent scenes. */
  axp_dispatch_value_v3 value = {0};
  if (!random_u64(&value.nonce_hi) || !random_u64(&value.nonce_lo))
    return AXP_UI_QUOTA;

  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *entry = NULL;
  for (uint32_t i = 0; i < VALUE_REGISTRY_SLOTS; ++i) {
    if (!value_registry[i].state) { entry = &value_registry[i]; break; }
  }
  axp_mutex_lock(&a->queue_mu);
  axp_ui_result result = AXP_UI_QUEUED;
  if (a->closed || a->destroy_requested) result = AXP_UI_CLOSED_SCENE;
  else if (a->quarantined) result = AXP_UI_QUARANTINED;
  else if (find_press_token(a, from_ui(token)) == 0) result = AXP_UI_STALE;
  else if (!entry || a->queue_count == QUEUE_CAPACITY ||
           a->dispatch_claims == MAX_DISPATCH_CLAIMS ||
           a->next_dispatch_sequence == UINT64_MAX ||
           value_next_generation == UINT64_MAX) result = AXP_UI_QUOTA;
  /* Final admission recheck handles concurrent close/cancel/quota
   * changes while OS entropy was fetched without locks. */
  if (result == AXP_UI_QUEUED) {
    value.generation = ++value_next_generation;
    const uint64_t sequence = ++a->next_dispatch_sequence;
    const uint32_t slot = (a->queue_head + a->queue_count) % QUEUE_CAPACITY;
    a->queue[slot] = from_ui(token);
    a->queue_dispatch_sequences[slot] = sequence;
    ++a->queue_count;
    ++a->dispatch_claims; /* strong claim before any posted callback */
    entry->value = value;
    entry->sequence = sequence;
    entry->app = a;
    entry->state = 1; /* publish authenticated ticket atomically */
  }
  axp_mutex_unlock(&a->queue_mu);
  axp_mutex_unlock(&value_registry_mu);
  if (result == AXP_UI_QUEUED) {
    const axp_ui_result posted = a->post_drain_value(a->adapter.ctx, value);
    if (posted != AXP_UI_OK) {
      /* A rejecting scheduler MUST NOT leak the queue event or the pin. */
      (void)axp_dispatch_value_cancel(value);
      return posted;
    }
  }
  return result;
}

axp_ui_result axp_app_press(axp_app *a, axp_ui_handle_v1 token) {
  if (a && a->post_drain_value) return app_press_value(a, token);
  if (!a) return AXP_UI_BAD_ARGUMENT;
  /* v2 has one heap-owned claim per successful post. Allocate BEFORE
   * queue_mu and before publishing an event so OOM cannot leave a ghost
   * queued event without a corresponding scheduler ownership claim. */
  axp_dispatch_ticket *ticket = NULL;
  if (a->post_drain_ticket) {
    ticket = (axp_dispatch_ticket *)calloc(1, sizeof *ticket);
    if (!ticket) return AXP_UI_QUOTA;
    ticket->app = a;
  }
  axp_mutex_lock(&a->queue_mu);
  axp_ui_result result = AXP_UI_QUEUED;
  if (a->closed || a->destroy_requested) {
    result = AXP_UI_CLOSED_SCENE;
  } else if (a->quarantined) {
    result = AXP_UI_QUARANTINED;
  } else if (find_press_token(a, from_ui(token)) == 0) {
    result = AXP_UI_STALE;
  } else if (a->queue_count == QUEUE_CAPACITY ||
             (ticket && (a->dispatch_claims == MAX_DISPATCH_CLAIMS ||
                         a->next_dispatch_sequence == UINT64_MAX))) {
    result = AXP_UI_QUOTA;
  } else {
    const uint32_t slot = (a->queue_head + a->queue_count) % QUEUE_CAPACITY;
    a->queue[slot] = from_ui(token);
    if (ticket) ticket->sequence = ++a->next_dispatch_sequence;
    a->queue_dispatch_sequences[slot] = ticket ? ticket->sequence : 0;
    a->queue_count++;
    if (ticket) ++a->dispatch_claims;
  }
  /* The ticket holds a strong claim before the mutex is released. A UI
   * close/destroy cannot free the app while post_drain_ticket is in flight. */
  void (*schedule)(void *, axp_dispatch_ticket *) = a->post_drain_ticket;
  void *ctx = a->adapter.ctx;
  axp_mutex_unlock(&a->queue_mu);
  if (result == AXP_UI_QUEUED) {
    if (ticket) schedule(ctx, ticket);
    else a->adapter.post_drain(ctx, a); /* documented legacy v1 path */
  } else {
    free(ticket);
  }
  return result;
}

/* queue_mu required. Remove exactly one v2 event; preserve the relative
 * order of all surviving v1/v2 events even when the ring has wrapped.
 * A cancellation MUST withdraw its pending event before releasing the
 * lifetime claim, or another ticket could accidentally run that action. */
static int queue_take_dispatch(axp_app *a, uint64_t sequence,
                               axp_handle *token) {
  if (sequence == 0) return 0;
  for (uint32_t pos = 0; pos < a->queue_count; ++pos) {
    const uint32_t slot = (a->queue_head + pos) % QUEUE_CAPACITY;
    if (a->queue_dispatch_sequences[slot] != sequence) continue;
    if (token) *token = a->queue[slot];
    for (uint32_t j = pos + 1; j < a->queue_count; ++j) {
      const uint32_t from = (a->queue_head + j) % QUEUE_CAPACITY;
      const uint32_t to = (a->queue_head + j - 1) % QUEUE_CAPACITY;
      a->queue[to] = a->queue[from];
      a->queue_dispatch_sequences[to] = a->queue_dispatch_sequences[from];
    }
    --a->queue_count;
    return 1;
  }
  return 0;
}

/* Reclaim only after both the owner and every v2 scheduler claim relinquish
 * their references. This function is never called with queue_mu held. */
static void app_reclaim(axp_app *a) {
  axp_table_destroy(&a->table);
  axp_mutex_destroy(&a->queue_mu);
  free(a);
}

/* Ticket owner must settle/cancel exactly once, after its scheduler is done
 * using it. No mutex is held while invoking native callbacks or guest code. */
static void release_app_claim(axp_app *a) {
  axp_mutex_lock(&a->queue_mu);
  --a->dispatch_claims;
  const int reclaim = a->destroy_requested && a->dispatch_claims == 0;
  axp_mutex_unlock(&a->queue_mu);
  if (reclaim) app_reclaim(a);
}
static void release_dispatch_claim(axp_dispatch_ticket *ticket) {
  axp_app *a = ticket->app;
  free(ticket);
  release_app_claim(a);
}

axp_ui_result axp_dispatch_settle(axp_dispatch_ticket *ticket) {
  if (!ticket) return AXP_UI_BAD_ARGUMENT;
  axp_app *a = ticket->app;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  /* The caller retains its ticket for a later attempt if we cannot enter
   * the UI's non-reentrant guest transaction. */
  if (a->starting || a->committing || a->draining) return AXP_UI_REENTRANT;
  a->draining = 1;
  axp_mutex_lock(&a->queue_mu);
  const int closed = a->closed || a->destroy_requested;
  const int quarantined = a->quarantined;
  axp_handle token = {0};
  const int found = !closed && !quarantined &&
      queue_take_dispatch(a, ticket->sequence, &token);
  const uint32_t node_id = found ? find_press_token(a, token) : 0;
  axp_mutex_unlock(&a->queue_mu);

  axp_ui_result result = AXP_UI_OK;
  if (closed) result = AXP_UI_CLOSED_SCENE;
  else if (quarantined) result = AXP_UI_QUARANTINED;
  else if (!found) result = AXP_UI_STALE;
  else if (node_id == 0) ++a->stale_presses;
  else {
    const int64_t action = a->tree.nodes[node_id].action;
    if (action != 0) {
      a->state = a->guest.update(a->state, action);
      result = render(a);
    }
  }
  a->draining = 0;
  release_dispatch_claim(ticket);
  return result;
}

void axp_dispatch_cancel(axp_dispatch_ticket *ticket) {
  if (!ticket) return;
  axp_app *a = ticket->app;
  axp_mutex_lock(&a->queue_mu);
  (void)queue_take_dispatch(a, ticket->sequence, NULL);
  axp_mutex_unlock(&a->queue_mu);
  release_dispatch_claim(ticket);
}

/* A terminal operation reserves registry ownership BEFORE touching app
 * memory. A competing operation sees state=2 and gets STALE; after release,
 * any replay sees missing key or a new generation and gets STALE. */
static axp_ui_result value_claim(axp_dispatch_value_v3 token,
                                 axp_app **app, uint64_t *sequence) {
  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *e = value_find(token);
  if (!e || e->state != 1) {
    axp_mutex_unlock(&value_registry_mu);
    return AXP_UI_STALE;
  }
  e->state = 2;
  *app = e->app;
  *sequence = e->sequence;
  axp_mutex_unlock(&value_registry_mu);
  return AXP_UI_OK;
}

static void value_restore(axp_dispatch_value_v3 token) {
  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *e = value_find(token);
  if (e && e->state == 2) e->state = 1;
  axp_mutex_unlock(&value_registry_mu);
}
static void value_retire(axp_dispatch_value_v3 token, axp_app *a) {
  axp_mutex_lock(&value_registry_mu);
  axp_value_entry *e = value_find(token);
  /* Only the winner of value_claim is allowed to retire this entry. */
  if (e && e->state == 2 && e->app == a) {
    e->state = 0;
    e->app = NULL;
    e->sequence = 0;
  }
  axp_mutex_unlock(&value_registry_mu);
  release_app_claim(a); /* keep app alive through final user callback */
}

axp_ui_result axp_dispatch_value_cancel(axp_dispatch_value_v3 token) {
  axp_app *a = NULL; uint64_t sequence = 0;
  axp_ui_result admitted = value_claim(token, &a, &sequence);
  if (admitted != AXP_UI_OK) return admitted;
  axp_mutex_lock(&a->queue_mu);
  (void)queue_take_dispatch(a, sequence, NULL);
  axp_mutex_unlock(&a->queue_mu);
  value_retire(token, a);
  return AXP_UI_OK;
}

axp_ui_result axp_dispatch_value_settle(axp_dispatch_value_v3 token) {
  axp_app *a = NULL; uint64_t sequence = 0;
  axp_ui_result admitted = value_claim(token, &a, &sequence);
  if (admitted != AXP_UI_OK) return admitted;
  /* A UI scheduler may deliver a value after the owner has destroyed the
   * scene and retired its platform adapter context. Detect terminal state
   * from native-owned memory BEFORE calling is_ui_thread(ctx); no guest or
   * adapter callback is needed to retire a closed/quarantined value. */
  axp_mutex_lock(&a->queue_mu);
  const int already_closed = a->closed || a->destroy_requested;
  const int already_quarantined = a->quarantined;
  axp_mutex_unlock(&a->queue_mu);
  if (already_closed || already_quarantined) {
    value_retire(token, a);
    return already_closed ? AXP_UI_CLOSED_SCENE : AXP_UI_QUARANTINED;
  }
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) {
    value_restore(token);
    return AXP_UI_WRONG_THREAD;
  }
  if (a->starting || a->committing || a->draining) {
    value_restore(token);
    return AXP_UI_REENTRANT;
  }
  a->draining = 1;
  axp_mutex_lock(&a->queue_mu);
  const int closed = a->closed || a->destroy_requested;
  const int quarantined = a->quarantined;
  /* V3 effect order follows press admission, NOT delivery order of native
   * scheduler callbacks. A later value cannot consume an earlier event.
   * QUEUED is nonterminal here: adapter must retry it asynchronously after
   * preceding values settle/cancel. Do not block a UI thread or hold locks
   * waiting for an earlier callback. V1/V2 semantics remain unchanged. */
  const int fifo_deferred = !closed && !quarantined &&
      a->queue_count != 0 &&
      a->queue_dispatch_sequences[a->queue_head] != sequence;
  if (fifo_deferred) {
    axp_mutex_unlock(&a->queue_mu);
    a->draining = 0;
    value_restore(token); /* claim stays live: no event/pin consumed */
    return AXP_UI_QUEUED;
  }
  axp_handle pressed = {0};
  const int found = !closed && !quarantined &&
      queue_take_dispatch(a, sequence, &pressed);
  const uint32_t id = found ? find_press_token(a, pressed) : 0;
  axp_mutex_unlock(&a->queue_mu);
  axp_ui_result result = AXP_UI_OK;
  if (closed) result = AXP_UI_CLOSED_SCENE;
  else if (quarantined) result = AXP_UI_QUARANTINED;
  else if (!found) result = AXP_UI_STALE;
  else if (id == 0) ++a->stale_presses;
  else {
    const int64_t action = a->tree.nodes[id].action;
    if (action != 0) {
      a->state = a->guest.update(a->state, action);
      result = render(a);
    }
  }
  a->draining = 0;
  value_retire(token, a);
  return result;
}

uint32_t axp_app_pending_dispatches(axp_app *a) {
  if (!a) return 0;
  axp_mutex_lock(&a->queue_mu);
  const uint32_t count = a->dispatch_claims;
  axp_mutex_unlock(&a->queue_mu);
  return count;
}

axp_ui_result axp_app_drain(axp_app *a) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  /* v2 settlement is per-ticket; a bulk drain could execute events whose
   * owners later cancel, violating cancellation semantics. */
  if (a->post_drain_ticket || a->post_drain_value) return AXP_UI_UNSUPPORTED;
  if (a->starting || a->committing || a->draining) return AXP_UI_REENTRANT;
  a->draining = 1;
  axp_ui_result result = AXP_UI_OK;
  for (;;) {
    axp_mutex_lock(&a->queue_mu);
    if (a->queue_count == 0 || a->closed || a->quarantined) {
      axp_mutex_unlock(&a->queue_mu);
      break;
    }
    const axp_handle token = a->queue[a->queue_head];
    a->queue_head = (a->queue_head + 1) % QUEUE_CAPACITY;
    a->queue_count--;
    /* The earlier event in this drain may have removed this button. */
    const uint32_t id = find_press_token(a, token);
    axp_mutex_unlock(&a->queue_mu);

    if (id == 0) {
      a->stale_presses++;
      continue;
    }
    const int64_t action = a->tree.nodes[id].action;
    if (action == 0) continue;
    a->state = a->guest.update(a->state, action);
    result = render(a);
    if (result != AXP_UI_OK) break;
  }
  a->draining = 0;
  return result;
}

axp_ui_result axp_app_close(axp_app *a) {
  if (!a) return AXP_UI_BAD_ARGUMENT;
  if (!a->adapter.is_ui_thread(a->adapter.ctx)) return AXP_UI_WRONG_THREAD;
  /* A guest reducer, initializer, or adapter callback must not close its
   * own scene mid-transaction and then resume mutating the retired view. */
  if (a->committing || a->starting || a->draining) return AXP_UI_REENTRANT;
  if (a->closed) return AXP_UI_CLOSED_SCENE;
  axp_mutex_lock(&a->queue_mu);
  a->closed = 1;
  a->queue_count = 0;
  memset(a->press_tokens, 0, sizeof a->press_tokens);
  axp_mutex_unlock(&a->queue_mu);
  /* Already revoked if quarantined; AXP_H_CLOSED is then expected. */
  axp_table_close_scene(&a->table, a->principal.app, a->principal.scene);
  return AXP_UI_OK;
}

void axp_app_destroy(axp_app *a) {
  if (!a) return;
  /* UI owner must have joined its raw-pointer producers before calling us.
   * For v2, a posted claim prevents reclamation until its callback settles
   * or is cancelled. Never block the UI thread waiting for an async callback. */
  axp_mutex_lock(&a->queue_mu);
  a->destroy_requested = 1;
  const int reclaim = a->dispatch_claims == 0;
  axp_mutex_unlock(&a->queue_mu);
  if (reclaim) app_reclaim(a);
}

uint64_t axp_app_revision(const axp_app *a) { return a->revision; }
int64_t axp_app_state(const axp_app *a) { return a->state; }
uint64_t axp_app_trace(const axp_app *a) { return a->trace; }
int axp_app_quarantined(const axp_app *a) { return a->quarantined; }
axp_ui_result axp_app_failure(const axp_app *a) { return a->failure; }
uint32_t axp_app_stale_presses(const axp_app *a) { return a->stale_presses; }
uint32_t axp_app_pending_events(axp_app *a) {
  axp_mutex_lock(&a->queue_mu);
  const uint32_t count = a->queue_count;
  axp_mutex_unlock(&a->queue_mu);
  return count;
}
axp_ui_handle_v1 axp_app_scene(const axp_app *a) { return to_ui(a->scene); }
