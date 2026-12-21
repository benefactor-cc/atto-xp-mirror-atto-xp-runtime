/* Adversarial v2 ticket lifetime tests against actual production app code.
 * We reuse the hostile scalar C guest and recording adapter from the
 * production-native lifecycle test. This is NOT compiler-backed .atto proof.
 */
#define main existing_host_reentry_main
#include "reentrant_guest_lifecycle_test.c"
#undef main
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
_Static_assert(offsetof(axp_adapter_v2, base)==0,
               "v2 must retain v1 adapter prefix at offset zero");
_Static_assert(offsetof(axp_adapter_v2, post_drain_ticket)>=sizeof(axp_adapter_v1),
               "v2 callback must not alias or truncate the v1 ABI");

enum { MAX_TEST_POSTS = 128, PRODUCERS = 4, POSTS_EACH = 10 };
typedef struct {
  view_record recorder;
  pthread_t ui;
  pthread_mutex_t mu;
  pthread_cond_t posted_cv;
  axp_dispatch_ticket *scheduled[MAX_TEST_POSTS];
  unsigned posted;
  unsigned legacy_posts;
  unsigned quarantine_count;
  axp_ui_result quarantine_reason;
} ticket_host;

static int check_ui(void *ctx) {
  return pthread_equal(pthread_self(), ((ticket_host *)ctx)->ui) != 0;
}
static void post_legacy(void *ctx, axp_app *app) {
  (void)app;
  ((ticket_host *)ctx)->legacy_posts++;
}
static void post_ticket(void *ctx, axp_dispatch_ticket *ticket) {
  ticket_host *h = ctx;
  assert(pthread_mutex_lock(&h->mu) == 0);
  assert(h->posted < MAX_TEST_POSTS);
  h->scheduled[h->posted++] = ticket; /* accepts strong ownership */
  assert(pthread_cond_signal(&h->posted_cv) == 0);
  assert(pthread_mutex_unlock(&h->mu) == 0);
}
static axp_ui_result cnode(void *ctx,uint32_t id,uint32_t kind,
                           uint32_t parent,const char *value,
                           const axp_ui_handle_v1 *token) {
  return create(&((ticket_host *)ctx)->recorder,id,kind,parent,value,token);
}
static axp_ui_result stext(void *ctx,uint32_t id,const char *value) {
  return set_text(&((ticket_host *)ctx)->recorder,id,value);
}
static axp_ui_result rnode(void *ctx,uint32_t id) {
  return remove_node(&((ticket_host *)ctx)->recorder,id);
}
static void cdone(void *ctx,uint64_t revision) {
  committed(&((ticket_host *)ctx)->recorder,revision);
}
static void qdone(void *ctx,axp_ui_result why) {
  ticket_host *h=ctx;
  ++h->quarantine_count;
  h->quarantine_reason=why;
}
static void init_host(ticket_host *h) {
  memset(h,0,sizeof *h);
  h->ui = pthread_self();
  assert(pthread_mutex_init(&h->mu,NULL) == 0);
  assert(pthread_cond_init(&h->posted_cv,NULL) == 0);
  probe.mode=PROBE_NONE;
}
static void drop_host(ticket_host *h) {
  assert(pthread_cond_destroy(&h->posted_cv) == 0);
  assert(pthread_mutex_destroy(&h->mu) == 0);
}
static axp_adapter_v2 mk_adapter(ticket_host *h) {
  axp_adapter_v2 a;
  memset(&a,0,sizeof a);
  a.base.struct_size = sizeof a;
  a.base.ctx = h;
  a.base.is_ui_thread = check_ui;
  a.base.post_drain = NULL; /* v2 never permits raw-pointer legacy scheduling */
  a.base.create_node = cnode;
  a.base.set_text = stext;
  a.base.remove_node = rnode;
  a.base.committed = cdone;
  a.base.quarantined = qdone;
  a.post_drain_ticket = post_ticket;
  return a;
}
static axp_app *mk_app(ticket_host *h) {
  axp_adapter_v2 a=mk_adapter(h);
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a.base,&app)==AXP_UI_OK && app);
  return app;
}
typedef struct { axp_app *app; axp_ui_handle_v1 token; } producer;
static void *produce(void *p) {
  producer *args = p;
  for (unsigned i=0;i<POSTS_EACH;i++)
    assert(axp_app_press(args->app,args->token)==AXP_UI_QUEUED);
  return NULL;
}
typedef struct { axp_dispatch_ticket *ticket; axp_ui_result result; } wrong;
static void *wrong_thread_settle(void *p) {
  wrong *ctx=p;
  ctx->result=axp_dispatch_settle(ctx->ticket);
  return NULL;
}
typedef struct { axp_dispatch_ticket **tickets; unsigned first,last; } release_range;
static void *release_background(void *p) {
  release_range *r=p;
  for(unsigned i=r->first;i<r->last;i++)
    axp_dispatch_cancel(r->tickets[i]);
  return NULL;
}
static void test_deferred_close_then_settle(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  assert(!strcmp(host.recorder.text,"n=0"));
  assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
  assert(host.posted==1 && axp_app_pending_dispatches(a)==1);
  const axp_ui_handle_v1 token=host.recorder.button;
  assert(axp_app_close(a)==AXP_UI_OK);
  assert(axp_app_pending_events(a)==0);
  assert(axp_app_press(a,token)==AXP_UI_CLOSED_SCENE);
  axp_app_destroy(a); /* owner gives up pointer while ticket pins allocation */
  assert(axp_dispatch_settle(host.scheduled[0])==AXP_UI_CLOSED_SCENE);
  /* app has been reclaimed: DO NOT dereference it. */
  assert(host.recorder.commits==1 && !strcmp(host.recorder.text,"n=0"));
  drop_host(&host);
}
static void test_wrong_thread_keeps_claim(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
  assert(axp_app_pending_dispatches(a)==1);
  wrong w={host.scheduled[0],AXP_UI_OK};
  pthread_t thread;
  assert(pthread_create(&thread,NULL,wrong_thread_settle,&w)==0);
  assert(pthread_join(thread,NULL)==0);
  assert(w.result==AXP_UI_WRONG_THREAD);
  assert(axp_app_pending_dispatches(a)==1);
  assert(axp_dispatch_settle(w.ticket)==AXP_UI_OK);
  assert(axp_app_state(a)==1 && axp_app_pending_dispatches(a)==0);
  assert(!strcmp(host.recorder.text,"n=1"));
  assert(axp_app_close(a)==AXP_UI_OK);
  axp_app_destroy(a);
  drop_host(&host);
}
static void test_parallel_posts_then_cancel_after_destroy(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  producer p={a,host.recorder.button};
  pthread_t producers[PRODUCERS];
  for (unsigned i=0;i<PRODUCERS;i++)
    assert(pthread_create(&producers[i],NULL,produce,&p)==0);
  for (unsigned i=0;i<PRODUCERS;i++)
    assert(pthread_join(producers[i],NULL)==0);
  assert(host.posted==PRODUCERS*POSTS_EACH);
  assert(axp_app_pending_dispatches(a)==host.posted);
  assert(axp_app_pending_events(a)==host.posted);
  assert(host.recorder.commits==1);
  assert(axp_app_close(a)==AXP_UI_OK);
  assert(axp_app_pending_events(a)==0);
  axp_app_destroy(a);
  /* Cross-thread ticket cancellation must eventually reclaim app only
   * after the last strong claim has been dropped. */
  release_range ranges[PRODUCERS];
  pthread_t releasers[PRODUCERS];
  for (unsigned i=0;i<PRODUCERS;i++) {
    ranges[i]=(release_range){host.scheduled,i*POSTS_EACH,(i+1)*POSTS_EACH};
    assert(pthread_create(&releasers[i],NULL,release_background,&ranges[i])==0);
  }
  for (unsigned i=0;i<PRODUCERS;i++)
    assert(pthread_join(releasers[i],NULL)==0);
  assert(host.recorder.commits==1);
  assert(!strcmp(host.recorder.text,"n=0"));
  drop_host(&host);
}
static void test_v1_binary_compatibility(void) {
  ticket_host host;init_host(&host);
  axp_adapter_v2 v2=mk_adapter(&host);
  axp_adapter_v1 a=v2.base;
  a.struct_size=sizeof a;
  a.post_drain=post_legacy;
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a,&app)==AXP_UI_OK);
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(axp_app_press(app,host.recorder.button)==AXP_UI_QUEUED);
  assert(host.legacy_posts==1 && axp_app_pending_dispatches(app)==0);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(!strcmp(host.recorder.text,"n=1"));
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&host);
}
static void test_reject_null_v2_post(void) {
  ticket_host host;init_host(&host);
  axp_adapter_v2 a=mk_adapter(&host);
  a.post_drain_ticket=NULL;
  axp_app *app=NULL;
  assert(axp_app_create(&GUEST,&a.base,&app)==AXP_UI_BAD_ARGUMENT);
  assert(app==NULL);
  drop_host(&host);
}
/* 32 deterministic schedule orderings: 16 cancel/settle outcome masks,
 * each in forward and reverse ticket order. This detects the former bug
 * where cancellation dropped the refcount but a different ticket's bulk
 * drain executed the cancelled action. */
static void test_cancel_settle_schedule_matrix(void) {
  unsigned cases=0;
  for (unsigned reverse=0;reverse<2;reverse++) {
    for (unsigned mask=0;mask<16;mask++) {
      ticket_host host;init_host(&host);
      axp_app *a=mk_app(&host);
      assert(axp_app_start(a)==AXP_UI_OK);
      const axp_ui_handle_v1 token=host.recorder.button;
      for (unsigned i=0;i<4;i++)
        assert(axp_app_press(a,token)==AXP_UI_QUEUED);
      assert(host.posted==4 && axp_app_pending_dispatches(a)==4);
      assert(axp_app_pending_events(a)==4);
      /* Bulk app_drain is intentionally forbidden for v2. It would let
       * a different pending ticket run the action being cancelled. */
      assert(axp_app_drain(a)==AXP_UI_UNSUPPORTED);
      assert(axp_app_state(a)==0 && axp_app_pending_events(a)==4);
      unsigned updates=0;
      for (unsigned step=0;step<4;step++) {
        const unsigned which=reverse ? 3-step : step;
        if ((mask & (1u<<which))!=0) {
          assert(axp_dispatch_settle(host.scheduled[which])==AXP_UI_OK);
          ++updates;
        } else {
          axp_dispatch_cancel(host.scheduled[which]);
        }
        assert(axp_app_pending_dispatches(a)==3-step);
        assert(axp_app_pending_events(a)==3-step);
        assert(axp_app_state(a)==(int64_t)updates);
        assert(axp_app_revision(a)==updates+1);
        assert(host.recorder.commits==updates+1);
      }
      char expected[8];
      int n=snprintf(expected,sizeof expected,"n=%u",updates);
      assert(n>0 && (size_t)n<sizeof expected);
      assert(!strcmp(host.recorder.text,expected));
      assert(host.quarantine_count==0);
      assert(axp_app_close(a)==AXP_UI_OK);
      axp_app_destroy(a);
      drop_host(&host);
      cases++;
    }
  }
  assert(cases==32);
  puts("ATTOXP_V2_CANCEL_SETTLE_INTERLEAVINGS=32_PASS");
}

/* Releasing one callback ticket must free its bounded FIFO slot without
 * causing a different ticket to consume a withdrawn event. */
static void test_full_queue_cancel_then_reenqueue(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  const axp_ui_handle_v1 token=host.recorder.button;
  for (unsigned i=0;i<64;i++)
    assert(axp_app_press(a,token)==AXP_UI_QUEUED);
  assert(host.posted==64 && axp_app_pending_events(a)==64);
  assert(axp_app_press(a,token)==AXP_UI_QUOTA);
  assert(host.posted==64 && axp_app_pending_dispatches(a)==64);
  axp_dispatch_cancel(host.scheduled[0]);
  assert(axp_app_pending_events(a)==63);
  assert(axp_app_pending_dispatches(a)==63);
  assert(axp_app_press(a,token)==AXP_UI_QUEUED);
  assert(host.posted==65 && axp_app_pending_events(a)==64);
  /* The 64 remaining claims are independent; processing the newly posted
   * event may not execute the other 63 events. */
  assert(axp_dispatch_settle(host.scheduled[64])==AXP_UI_OK);
  assert(axp_app_state(a)==1 && axp_app_pending_events(a)==63);
  assert(axp_app_pending_dispatches(a)==63);
  for (unsigned i=1;i<64;i++) axp_dispatch_cancel(host.scheduled[i]);
  assert(axp_app_pending_dispatches(a)==0);
  assert(axp_app_pending_events(a)==0);
  assert(axp_app_state(a)==1 && host.recorder.commits==2);
  assert(!strcmp(host.recorder.text,"n=1"));
  assert(axp_app_close(a)==AXP_UI_OK);
  axp_app_destroy(a);
  drop_host(&host);
  puts("ATTOXP_V2_CANCEL_FREES_EXACT_QUEUE_SLOT=PASS");
}

/* Failure in the first guest transition quarantines and cancels every
 * remaining pending event. Settling a later ticket must not run the guest. */
static int64_t bad_second_view_count(int64_t state) {
  return state==0 ? 3 : INT64_MAX;
}
static void test_quarantine_fences_pending_tickets(void) {
  ticket_host host;init_host(&host);
  axp_adapter_v2 adapter=mk_adapter(&host);
  axp_guest_v1 guest=GUEST;
  guest.node_count=bad_second_view_count;
  axp_app *a=NULL;
  assert(axp_app_create(&guest,&adapter.base,&a)==AXP_UI_OK);
  assert(axp_app_start(a)==AXP_UI_OK);
  const axp_ui_handle_v1 token=host.recorder.button;
  assert(axp_app_press(a,token)==AXP_UI_QUEUED);
  assert(axp_app_press(a,token)==AXP_UI_QUEUED);
  assert(axp_app_pending_dispatches(a)==2);
  assert(axp_dispatch_settle(host.scheduled[0])==AXP_UI_QUARANTINED);
  assert(axp_app_quarantined(a));
  assert(axp_app_failure(a)==AXP_UI_QUOTA);
  assert(host.quarantine_count==1 && host.quarantine_reason==AXP_UI_QUOTA);
  assert(axp_app_pending_events(a)==0);
  assert(axp_app_pending_dispatches(a)==1);
  assert(axp_dispatch_settle(host.scheduled[1])==AXP_UI_QUARANTINED);
  assert(axp_app_pending_dispatches(a)==0);
  assert(host.recorder.commits==1 && !strcmp(host.recorder.text,"n=0"));
  assert(host.quarantine_count==1);
  assert(axp_app_press(a,token)==AXP_UI_QUARANTINED);
  assert(axp_app_close(a)==AXP_UI_OK);
  axp_app_destroy(a);
  drop_host(&host);
  puts("ATTOXP_V2_QUARANTINE_FENCES_PENDING_TICKETS=PASS");
}

static void test_cancel_before_owner_destroy(void) {
  ticket_host host;init_host(&host);
  axp_app *a=mk_app(&host);
  assert(axp_app_start(a)==AXP_UI_OK);
  assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
  assert(axp_app_pending_events(a)==1);
  axp_dispatch_cancel(host.scheduled[0]);
  assert(axp_app_pending_events(a)==0);
  assert(axp_app_pending_dispatches(a)==0);
  assert(axp_app_drain(a)==AXP_UI_UNSUPPORTED);
  assert(axp_app_state(a)==0 && host.recorder.commits==1);
  assert(axp_app_close(a)==AXP_UI_OK);
  axp_app_destroy(a);
  drop_host(&host);
}

/* Post-vs-close is legal: close must revoke admissions even when a producer
 * is in the middle of scheduling a ticket. Destroy waits for producer
 * threads to join, then outstanding tickets retain the native allocation. */
static void *produce_during_close(void *ctx) {
  producer *p=ctx;
  for (unsigned i=0;i<POSTS_EACH;i++) {
    axp_ui_result result=axp_app_press(p->app,p->token);
    assert(result==AXP_UI_QUEUED || result==AXP_UI_CLOSED_SCENE ||
           result==AXP_UI_QUOTA);
  }
  return NULL;
}
static void test_close_race_with_producers(void) {
  for (unsigned repeat=0;repeat<20;repeat++) {
    ticket_host host;init_host(&host);
    axp_app *a=mk_app(&host);
    assert(axp_app_start(a)==AXP_UI_OK);
    producer p={a,host.recorder.button};
    pthread_t threads[PRODUCERS];
    for(unsigned i=0;i<PRODUCERS;i++)
      assert(pthread_create(&threads[i],NULL,produce_during_close,&p)==0);
    assert(pthread_mutex_lock(&host.mu)==0);
    while(host.posted==0)
      assert(pthread_cond_wait(&host.posted_cv,&host.mu)==0);
    assert(pthread_mutex_unlock(&host.mu)==0);
    assert(axp_app_close(a)==AXP_UI_OK);
    for(unsigned i=0;i<PRODUCERS;i++)
      assert(pthread_join(threads[i],NULL)==0);
    assert(axp_app_pending_events(a)==0);
    assert(host.posted>0 && host.posted<=PRODUCERS*POSTS_EACH);
    assert(axp_app_pending_dispatches(a)==host.posted);
    axp_app_destroy(a);
    for(unsigned i=0;i<host.posted;i++)
      axp_dispatch_cancel(host.scheduled[i]);
    assert(host.recorder.commits==1 && !strcmp(host.recorder.text,"n=0"));
    drop_host(&host);
  }
  puts("ATTOXP_V2_PRODUCER_VS_CLOSE_RACES=20_PASS");
}

/* Cancellation and settlement on DIFFERENT tickets may race safely. A
 * double-use of the SAME raw pointer remains outside the v2 contract. */
static void test_cancel_parallel_with_one_live_settlement(void) {
  for(unsigned repeat=0;repeat<20;repeat++) {
    ticket_host host;init_host(&host);
    axp_app *a=mk_app(&host);
    assert(axp_app_start(a)==AXP_UI_OK);
    for(unsigned i=0;i<5;i++)
      assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
    release_range r={host.scheduled,1,5};
    pthread_t cancel_worker;
    assert(pthread_create(&cancel_worker,NULL,release_background,&r)==0);
    assert(axp_dispatch_settle(host.scheduled[0])==AXP_UI_OK);
    assert(pthread_join(cancel_worker,NULL)==0);
    assert(axp_app_pending_events(a)==0 &&
           axp_app_pending_dispatches(a)==0);
    assert(axp_app_state(a)==1 && axp_app_revision(a)==2);
    assert(host.recorder.commits==2 &&
           !strcmp(host.recorder.text,"n=1"));
    assert(axp_app_close(a)==AXP_UI_OK);
    axp_app_destroy(a);
    drop_host(&host);
  }
  puts("ATTOXP_V2_DISTINCT_TICKET_CANCEL_SETTLE_RACES=20_PASS");
}

/* Calling settlement from an in-progress guest reducer is rejected without
 * consuming its ticket. The UI can subsequently settle that ticket. */
static axp_dispatch_ticket *inner_ticket;
static axp_ui_result inner_result;
static int64_t update_with_inner_settle(int64_t state,int64_t action) {
  if (inner_ticket) inner_result=axp_dispatch_settle(inner_ticket);
  return guest_update(state,action);
}
static void test_reentrant_settle_preserves_ticket(void) {
  ticket_host host;init_host(&host);
  axp_guest_v1 g=GUEST;
  g.update=update_with_inner_settle;
  axp_adapter_v2 adapter=mk_adapter(&host);
  axp_app *a=NULL;
  assert(axp_app_create(&g,&adapter.base,&a)==AXP_UI_OK);
  assert(axp_app_start(a)==AXP_UI_OK);
  for(unsigned i=0;i<2;i++)
    assert(axp_app_press(a,host.recorder.button)==AXP_UI_QUEUED);
  inner_ticket=host.scheduled[1];
  inner_result=AXP_UI_OK;
  assert(axp_dispatch_settle(host.scheduled[0])==AXP_UI_OK);
  assert(inner_result==AXP_UI_REENTRANT);
  assert(axp_app_pending_dispatches(a)==1 &&
         axp_app_pending_events(a)==1 && axp_app_state(a)==1);
  inner_ticket=NULL;
  assert(axp_dispatch_settle(host.scheduled[1])==AXP_UI_OK);
  assert(axp_app_pending_events(a)==0 && axp_app_pending_dispatches(a)==0);
  assert(axp_app_state(a)==2 && axp_app_revision(a)==3);
  assert(!strcmp(host.recorder.text,"n=2"));
  assert(axp_app_close(a)==AXP_UI_OK);
  axp_app_destroy(a);
  drop_host(&host);
  puts("ATTOXP_V2_REENTRANT_SETTLE_PRESERVES_OWNERSHIP=PASS");
}
#ifndef ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL
#define ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL main
#endif
int ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL(void) {
  test_reentrant_settle_preserves_ticket();
  test_cancel_parallel_with_one_live_settlement();
  test_close_race_with_producers();
  test_cancel_settle_schedule_matrix();
  test_full_queue_cancel_then_reenqueue();
  test_quarantine_fences_pending_tickets();
  test_cancel_before_owner_destroy();
  test_reject_null_v2_post();
  test_v1_binary_compatibility();
  test_wrong_thread_keeps_claim();
  test_deferred_close_then_settle();
  test_parallel_posts_then_cancel_after_destroy();
  puts("ATTOXP_V2_DISPATCH_LIFETIME_ASYNC_CLOSE_DESTROY=PASS");
  puts("ATTOXP_V2_DISPATCH_LIFETIME_PARALLEL_CANCEL=PASS");
  puts("ATTOXP_V1_POST_DRAIN_CALLER_QUIESCENCE_REQUIRED");
  puts("ATTOXP_COMPILER_PRODUCED_GUEST=NOT_EXECUTED");
  return 0;
}
