/* v3 process-global value-ticket registry. Real production native C linked
 * with a scalar C guest. No official .atto compiler or OS UI toolkit proof.
 */
#define ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL old_dispatch_ticket_main
#include "dispatch_ticket_lifetime_test.c"
#undef ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL
#include <stddef.h>
#include <stdint.h>
#include <pthread.h>
#include <string.h>
_Static_assert(offsetof(axp_adapter_v3, base)==0, "v3 must preserve v2 prefix");
_Static_assert(offsetof(axp_adapter_v3, post_drain_value)>=sizeof(axp_adapter_v2),
               "v3 must not truncate v2 ABI");
_Static_assert(sizeof(axp_dispatch_value_v3)==24, "token v3 must be 24 bytes");

typedef struct value_host {
  ticket_host native;  /* first field: v1 view adapter casts to ticket_host */
  axp_dispatch_value_v3 values[128];
  axp_dispatch_value_v3 latest;
  int reject_post;
  int adapter_retired;
} value_host;
static int guarded_value_ui_thread(void *ctx) {
  value_host *h = ctx;
  assert(!h->adapter_retired && "retired native adapter context was touched");
  return pthread_equal(pthread_self(), h->native.ui) != 0;
}
static axp_ui_result post_value(void *ctx, axp_dispatch_value_v3 value) {
  value_host *host = ctx;
  assert(value.generation != 0);
  assert(value.nonce_hi != 0 && value.nonce_lo != 0);
  assert(pthread_mutex_lock(&host->native.mu)==0);
  if (host->native.posted < 128u)
    host->values[host->native.posted] = value;
  host->latest = value;
  ++host->native.posted;
  assert(pthread_mutex_unlock(&host->native.mu)==0);
  return host->reject_post ? AXP_UI_QUOTA : AXP_UI_OK;
}
static void init_value(value_host *h) {
  memset(h,0,sizeof *h);
  init_host(&h->native);
}
static axp_adapter_v3 value_adapter(value_host *h) {
  axp_adapter_v3 a;
  memset(&a,0,sizeof a);
  a.base=mk_adapter(&h->native);
  a.base.base.struct_size=sizeof a;
  a.base.post_drain_ticket=NULL;
  a.post_drain_value=post_value;
  return a;
}
static axp_app *new_value_app(value_host *h) {
  axp_adapter_v3 a=value_adapter(h);
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a.base.base,&app)==AXP_UI_OK && app);
  assert(axp_app_start(app)==AXP_UI_OK);
  return app;
}
static int value_equal(axp_dispatch_value_v3 l, axp_dispatch_value_v3 r) {
  return l.nonce_hi==r.nonce_hi &&
         l.nonce_lo==r.nonce_lo && l.generation==r.generation;
}
static void test_reject_missing_callback(void) {
  value_host h;init_value(&h);
  axp_adapter_v3 a=value_adapter(&h);
  a.post_drain_value=NULL;
  axp_app *app=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(&GUEST,&a.base.base,&app)==AXP_UI_BAD_ARGUMENT);
  assert(app==NULL);
  drop_host(&h.native);
}
static void test_forgery_and_replay_after_free(void) {
  value_host h;init_value(&h);
  axp_app *app=new_value_app(&h);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  const axp_dispatch_value_v3 value=h.latest;
  axp_dispatch_value_v3 forged=value;
  forged.nonce_hi^=0x12345678u;
  assert(axp_dispatch_value_settle(forged)==AXP_UI_STALE);
  assert(axp_dispatch_value_cancel(forged)==AXP_UI_STALE);
  forged=value; forged.nonce_lo^=0x93u;
  assert(axp_dispatch_value_cancel(forged)==AXP_UI_STALE);
  forged=value; forged.generation++;
  assert(axp_dispatch_value_settle(forged)==AXP_UI_STALE);
  forged=value; forged.generation=0;
  assert(axp_dispatch_value_cancel(forged)==AXP_UI_STALE);
  assert(axp_app_pending_events(app)==1);
  assert(axp_dispatch_value_settle(value)==AXP_UI_OK);
  assert(axp_app_state(app)==1 && axp_app_pending_dispatches(app)==0);
  assert(!strcmp(h.native.recorder.text,"n=1"));
  assert(axp_dispatch_value_cancel(value)==AXP_UI_STALE);
  assert(axp_dispatch_value_settle(value)==AXP_UI_STALE);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  for(unsigned i=0;i<8;i++) {
    assert(axp_dispatch_value_cancel(value)==AXP_UI_STALE);
    assert(axp_dispatch_value_settle(value)==AXP_UI_STALE);
  }
  drop_host(&h.native);
  puts("ATTOXP_V3_FORGED_DUPLICATE_AND_FREED_SCENE_VALUES_REJECTED=PASS");
}
static void test_cancel_close_and_replay(void) {
  value_host h;init_value(&h);
  axp_app *app=new_value_app(&h);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  axp_dispatch_value_v3 value=h.latest;
  assert(axp_dispatch_value_cancel(value)==AXP_UI_OK);
  assert(axp_app_pending_dispatches(app)==0);
  assert(axp_app_pending_events(app)==0);
  assert(axp_app_state(app)==0);
  assert(axp_dispatch_value_cancel(value)==AXP_UI_STALE);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  assert(axp_dispatch_value_settle(value)==AXP_UI_STALE);
  drop_host(&h.native);
}
typedef struct wrong_value {
  axp_dispatch_value_v3 value;
  axp_ui_result result;
} wrong_value;
static void *wrong_value_settle(void *arg) {
  wrong_value *w=arg;
  w->result=axp_dispatch_value_settle(w->value);
  return NULL;
}
static void test_wrong_thread_retry(void) {
  value_host h;init_value(&h);
  axp_app *app=new_value_app(&h);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  wrong_value w={h.latest,AXP_UI_OK};
  pthread_t worker;
  assert(pthread_create(&worker,NULL,wrong_value_settle,&w)==0);
  assert(pthread_join(worker,NULL)==0);
  assert(w.result==AXP_UI_WRONG_THREAD);
  assert(axp_app_pending_events(app)==1);
  assert(axp_app_pending_dispatches(app)==1);
  assert(axp_dispatch_value_settle(w.value)==AXP_UI_OK);
  assert(axp_app_state(app)==1 && h.native.recorder.commits==2);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&h.native);
}
typedef struct race_value {
  pthread_mutex_t mu;
  pthread_cond_t go_cv;
  int go;
  axp_dispatch_value_v3 value;
  axp_ui_result cancel_result;
} race_value;
static void *race_cancel_value(void *arg) {
  race_value *r=arg;
  assert(pthread_mutex_lock(&r->mu)==0);
  while(!r->go) assert(pthread_cond_wait(&r->go_cv,&r->mu)==0);
  assert(pthread_mutex_unlock(&r->mu)==0);
  r->cancel_result=axp_dispatch_value_cancel(r->value);
  return NULL;
}
static void test_same_value_cancel_vs_settle(void) {
  for(unsigned iteration=0;iteration<80;iteration++) {
    value_host h;init_value(&h);
    axp_app *app=new_value_app(&h);
    assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
    race_value r;
    memset(&r,0,sizeof r);
    r.value=h.latest;
    assert(pthread_mutex_init(&r.mu,NULL)==0);
    assert(pthread_cond_init(&r.go_cv,NULL)==0);
    pthread_t worker;
    assert(pthread_create(&worker,NULL,race_cancel_value,&r)==0);
    assert(pthread_mutex_lock(&r.mu)==0);
    r.go=1;
    assert(pthread_cond_signal(&r.go_cv)==0);
    assert(pthread_mutex_unlock(&r.mu)==0);
    const axp_ui_result settled=axp_dispatch_value_settle(r.value);
    assert(pthread_join(worker,NULL)==0);
    assert((settled==AXP_UI_OK && r.cancel_result==AXP_UI_STALE) ||
           (settled==AXP_UI_STALE && r.cancel_result==AXP_UI_OK));
    const int expected=settled==AXP_UI_OK ? 1 : 0;
    assert(axp_app_state(app)==expected &&
           axp_app_revision(app)==(uint64_t)(1+expected));
    assert(axp_app_pending_events(app)==0 &&
           axp_app_pending_dispatches(app)==0);
    assert(axp_dispatch_value_cancel(r.value)==AXP_UI_STALE);
    assert(axp_dispatch_value_settle(r.value)==AXP_UI_STALE);
    assert(pthread_cond_destroy(&r.go_cv)==0);
    assert(pthread_mutex_destroy(&r.mu)==0);
    assert(axp_app_close(app)==AXP_UI_OK);
    axp_app_destroy(app);
    drop_host(&h.native);
  }
  puts("ATTOXP_V3_SAME_VALUE_COMPETING_TERMINAL_OPERATIONS=80_PASS");
}
static axp_dispatch_value_v3 inflight;
static axp_ui_result inflight_cancel_result;
static int64_t cancel_during_guest_update(int64_t state,int64_t action) {
  inflight_cancel_result=axp_dispatch_value_cancel(inflight);
  return guest_update(state,action);
}
static void test_claimed_token_race_denial(void) {
  value_host h;init_value(&h);
  axp_adapter_v3 adapter=value_adapter(&h);
  axp_guest_v1 g=GUEST;
  g.update=cancel_during_guest_update;
  axp_app *app=NULL;
  assert(axp_app_create(&g,&adapter.base.base,&app)==AXP_UI_OK);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  inflight=h.latest;
  inflight_cancel_result=AXP_UI_OK;
  assert(axp_dispatch_value_settle(inflight)==AXP_UI_OK);
  assert(inflight_cancel_result==AXP_UI_STALE);
  assert(axp_app_state(app)==1);
  assert(axp_dispatch_value_cancel(inflight)==AXP_UI_STALE);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&h.native);
}
static void test_global_registry_quota_and_reuse(void) {
  value_host *hosts=(value_host *)calloc(5,sizeof *hosts);
  assert(hosts!=NULL);
  axp_app *apps[5]={0};
  for(unsigned i=0;i<5;i++) {
    init_value(&hosts[i]);
    apps[i]=new_value_app(&hosts[i]);
  }
  for(unsigned i=0;i<4;i++) {
    for(unsigned j=0;j<64;j++)
      assert(axp_app_press(apps[i],hosts[i].native.recorder.button)==AXP_UI_QUEUED);
  }
  assert(axp_app_pending_dispatches(apps[0])==64);
  assert(axp_app_press(apps[4],hosts[4].native.recorder.button)==AXP_UI_QUOTA);
  assert(axp_app_pending_events(apps[4])==0);
  axp_dispatch_value_v3 retired=hosts[0].values[0];
  assert(axp_dispatch_value_cancel(retired)==AXP_UI_OK);
  assert(axp_app_press(apps[4],hosts[4].native.recorder.button)==AXP_UI_QUEUED);
  axp_dispatch_value_v3 replacement=hosts[4].latest;
  assert(!value_equal(retired,replacement));
  assert(axp_dispatch_value_cancel(retired)==AXP_UI_STALE);
  for(unsigned i=0;i<5;i++) {
    const unsigned count=(i==4)?1:64;
    for(unsigned j=0;j<count;j++) {
      if(i==0 && j==0) continue;  /* retired already */
      assert(axp_dispatch_value_cancel(hosts[i].values[j])==AXP_UI_OK);
    }
    assert(axp_app_pending_dispatches(apps[i])==0);
    assert(axp_app_pending_events(apps[i])==0);
    assert(axp_app_close(apps[i])==AXP_UI_OK);
    axp_app_destroy(apps[i]);
    drop_host(&hosts[i].native);
  }
  assert(axp_dispatch_value_cancel(retired)==AXP_UI_STALE);
  free(hosts);
  puts("ATTOXP_V3_GLOBAL_QUOTA_AND_NO_ABA=PASS");
}
static void test_registry_reuse_and_post_close_lifetime(void) {
  value_host h;init_value(&h);
  axp_app *app=new_value_app(&h);
  axp_dispatch_value_v3 retired={0};
  for(unsigned i=0;i<600;i++) {
    assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
    axp_dispatch_value_v3 value=h.latest;
    if(i==0) retired=value;
    assert(axp_dispatch_value_settle(value)==AXP_UI_OK);
    assert(axp_dispatch_value_settle(retired)==AXP_UI_STALE);
    assert(axp_app_pending_events(app)==0 &&
           axp_app_pending_dispatches(app)==0);
  }
  assert(axp_app_state(app)==600 && axp_app_revision(app)==601);
  assert(!strcmp(h.native.recorder.text,"n=600"));
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  assert(axp_dispatch_value_settle(retired)==AXP_UI_STALE);
  drop_host(&h.native);
  puts("ATTOXP_V3_GENERATION_REUSE_CHURN=600_PASS");
}
static void test_scheduler_rejection_releases_ticket(void) {
  value_host h;init_value(&h);
  axp_app *app=new_value_app(&h);
  h.reject_post=1;
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUOTA);
  assert(h.native.posted==1);
  assert(axp_app_pending_events(app)==0 &&
         axp_app_pending_dispatches(app)==0);
  assert(axp_dispatch_value_cancel(h.latest)==AXP_UI_STALE);
  assert(axp_dispatch_value_settle(h.latest)==AXP_UI_STALE);
  h.reject_post=0;
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_dispatch_value_settle(h.latest)==AXP_UI_OK);
  assert(axp_app_state(app)==1 && axp_app_revision(app)==2);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&h.native);
  puts("ATTOXP_V3_REJECTED_SCHEDULER_AUTO_CANCEL=PASS");
}
static void test_settle_post_destroy(void) {
  value_host h;init_value(&h);
  axp_adapter_v3 adapter=value_adapter(&h);
  adapter.base.base.is_ui_thread=guarded_value_ui_thread;
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&adapter.base.base,&app)==AXP_UI_OK);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  const axp_dispatch_value_v3 value=h.latest;
  assert(axp_app_pending_dispatches(app)==1);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  h.adapter_retired=1; /* any is_ui_thread(ctx) call is now a test failure */
  assert(axp_dispatch_value_settle(value)==AXP_UI_CLOSED_SCENE);
  assert(axp_dispatch_value_settle(value)==AXP_UI_STALE);
  assert(axp_dispatch_value_cancel(value)==AXP_UI_STALE);
  assert(h.native.recorder.commits==1 &&
         !strcmp(h.native.recorder.text,"n=0"));
  drop_host(&h.native);
  puts("ATTOXP_V3_POST_DESTROY_SETTLE_CLOSED_ONCE=PASS");
}
static axp_ui_handle_v1 v3_second_button;
static int64_t v3_mixed_count(int64_t state) { (void)state; return 4; }
static int64_t v3_mixed_kind(int64_t state,int64_t id) {
  (void)state;
  return id==0 ? AXP_NODE_COLUMN : id==1 ? AXP_NODE_TEXT : AXP_NODE_BUTTON;
}
static int64_t v3_mixed_parent(int64_t state,int64_t id) {
  (void)state; return id==0 ? -1 : 0;
}
static int64_t v3_mixed_action(int64_t state,int64_t id) {
  (void)state; return id==2 ? 1 : id==3 ? 2 : 0;
}
static int64_t v3_mixed_len(int64_t state,int64_t id) {
  return id==3 ? 1 : guest_len(state,id);
}
static int64_t v3_mixed_byte(int64_t state,int64_t id,int64_t pos) {
  return id==3 ? 'B' : guest_byte(state,id,pos);
}
static int64_t v3_mixed_update(int64_t state,int64_t action) {
  assert(action==1 || action==2);
  return state*5+action;
}
static axp_ui_result v3_mixed_create(void *ctx,uint32_t id,uint32_t kind,
                                     uint32_t parent,const char *text,
                                     const axp_ui_handle_v1 *token) {
  if(id==4) {
    assert(kind==AXP_NODE_BUTTON && token);
    v3_second_button=*token;
    return AXP_UI_OK;
  }
  return cnode(ctx,id,kind,parent,text,token);
}
static void test_v3_mixed_action_identity(void) {
  for(unsigned scenario=0;scenario<512;scenario++) {
    value_host host;init_value(&host);
    axp_adapter_v3 adapter=value_adapter(&host);
    adapter.base.base.create_node=v3_mixed_create;
    axp_guest_v1 guest=GUEST;
    guest.node_count=v3_mixed_count;
    guest.node_kind=v3_mixed_kind;
    guest.node_parent=v3_mixed_parent;
    guest.node_action=v3_mixed_action;
    guest.node_text_len=v3_mixed_len;
    guest.node_text_byte=v3_mixed_byte;
    guest.update=v3_mixed_update;
    axp_app *app=NULL;
    memset(&v3_second_button,0,sizeof v3_second_button);
    assert(axp_app_create(&guest,&adapter.base.base,&app)==AXP_UI_OK);
    assert(axp_app_start(app)==AXP_UI_OK);
    assert(v3_second_button.generation!=0 &&
           host.native.recorder.button.generation!=0);
    const int actions[4]={1,2,1,2};
    for(unsigned i=0;i<4;i++) {
      axp_ui_handle_v1 press=actions[i]==1 ?
          host.native.recorder.button : v3_second_button;
      assert(axp_app_press(app,press)==AXP_UI_QUEUED);
    }
    unsigned order[4]={0,1,2,3};
    uint32_t seed=(uint32_t)(scenario*0x9e3779b9u+0x6a09e667u);
    for(unsigned i=3;i>0;i--) {
      seed=seed*1664525u+1013904223u;
      const unsigned j=seed%(i+1);
      const unsigned tmp=order[i];order[i]=order[j];order[j]=tmp;
    }
    /* Every later callback delivered before the head must be deferred,
     * rather than silently executing an action ahead of its admission. */
    for(unsigned id=3;id>0;id--) {
      assert(axp_dispatch_value_settle(host.values[id])==AXP_UI_QUEUED);
      assert(axp_app_state(app)==0 && axp_app_revision(app)==1);
      assert(axp_app_pending_events(app)==4 &&
             axp_app_pending_dispatches(app)==4);
    }
    /* Native cancellation need not follow FIFO; remove every cancelled
     * value in shuffled order, without committing any guest updates. */
    unsigned terminal=0;
    for(unsigned i=0;i<4;i++) {
      const unsigned id=order[i];
      if ((scenario & (1u<<id))==0) {
        assert(axp_dispatch_value_cancel(host.values[id])==AXP_UI_OK);
        terminal++;
        assert(axp_app_pending_events(app)==4-terminal);
        assert(axp_app_pending_dispatches(app)==4-terminal);
      }
    }
    int64_t expected=0; uint64_t revision=1;
    /* Surviving actions MUST be committed in original press order. */
    for(unsigned id=0;id<4;id++) {
      if ((scenario & (1u<<id))!=0) {
        assert(axp_dispatch_value_settle(host.values[id])==AXP_UI_OK);
        expected=expected*5+actions[id]; ++revision; ++terminal;
        assert(axp_app_pending_events(app)==4-terminal);
        assert(axp_app_pending_dispatches(app)==4-terminal);
        assert(axp_app_state(app)==expected);
        assert(axp_app_revision(app)==revision);
        assert(host.native.recorder.commits==(int)revision);
      } else {
        assert(axp_dispatch_value_settle(host.values[id])==AXP_UI_STALE);
      }
    }
    assert(terminal==4 && axp_app_pending_events(app)==0);
    assert(axp_app_pending_dispatches(app)==0);
    char expected_text[64];
    const int n=snprintf(expected_text,sizeof expected_text,"n=%lld",
                         (long long)expected);
    assert(n>0 && (size_t)n<sizeof expected_text);
    assert(!strcmp(expected_text,host.native.recorder.text));
    assert(axp_app_close(app)==AXP_UI_OK);
    axp_app_destroy(app);
    drop_host(&host.native);
  }
  puts("ATTOXP_V3_FIFO_DISTINCT_ACTION_SELECTION_512_PASS");
}
static void test_quarantine_skips_retired_context(void) {
  value_host h;init_value(&h);
  axp_adapter_v3 adapter=value_adapter(&h);
  adapter.base.base.is_ui_thread=guarded_value_ui_thread;
  axp_guest_v1 guest=GUEST;
  guest.node_count=bad_second_view_count;
  axp_app *app=NULL;
  assert(axp_app_create(&guest,&adapter.base.base,&app)==AXP_UI_OK);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_dispatch_value_settle(h.values[0])==AXP_UI_QUARANTINED);
  assert(axp_app_quarantined(app));
  h.adapter_retired=1;
  assert(axp_dispatch_value_settle(h.values[1])==AXP_UI_QUARANTINED);
  assert(axp_app_pending_dispatches(app)==0);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&h.native);
  puts("ATTOXP_V3_QUARANTINE_SKIPS_RETIRED_ADAPTER=PASS");
}
#ifndef ATTOXP_V3_TEST_MAIN_SYMBOL
#define ATTOXP_V3_TEST_MAIN_SYMBOL main
#endif
int ATTOXP_V3_TEST_MAIN_SYMBOL(void) {
  test_quarantine_skips_retired_context();
  test_v3_mixed_action_identity();
  test_scheduler_rejection_releases_ticket();
  test_settle_post_destroy();
  test_reject_missing_callback();
  test_forgery_and_replay_after_free();
  test_cancel_close_and_replay();
  test_wrong_thread_retry();
  test_claimed_token_race_denial();
  test_same_value_cancel_vs_settle();
  test_global_registry_quota_and_reuse();
  test_registry_reuse_and_post_close_lifetime();
  puts("ATTOXP_V3_SCALAR_GUEST=HOST_C_ONLY");
  return 0;
}
