/* Exact production C v3 FIFO and shutdown concurrency tests. Compiles the
 * real native app implementation and uses a synthetic C guest. No .atto
 * compiler/toolkit parity is asserted by this executable.
 */
#define ATTOXP_V3_TEST_MAIN_SYMBOL attoxp_prior_v3_test_main
#include "dispatch_value_v3_test.c"
#undef ATTOXP_V3_TEST_MAIN_SYMBOL
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void test_head_of_line_defers_without_consumption(void) {
  value_host h; init_value(&h);
  axp_app *app=new_value_app(&h);
  for (unsigned i=0;i<3;i++)
    assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  assert(h.native.posted==3);
  const axp_dispatch_value_v3 a=h.values[0], b=h.values[1], c=h.values[2];
  for (unsigned i=0;i<4;i++) {
    assert(axp_dispatch_value_settle(c)==AXP_UI_QUEUED);
    assert(axp_dispatch_value_settle(b)==AXP_UI_QUEUED);
    assert(axp_app_pending_events(app)==3);
    assert(axp_app_pending_dispatches(app)==3);
    assert(axp_app_revision(app)==1 && axp_app_state(app)==0);
  }
  assert(axp_dispatch_value_cancel(a)==AXP_UI_OK);
  assert(axp_dispatch_value_settle(c)==AXP_UI_QUEUED);
  assert(axp_dispatch_value_settle(b)==AXP_UI_OK);
  assert(axp_dispatch_value_settle(c)==AXP_UI_OK);
  assert(axp_app_state(app)==2 && axp_app_revision(app)==3);
  assert(!strcmp(h.native.recorder.text,"n=2"));
  assert(axp_app_pending_events(app)==0 &&
         axp_app_pending_dispatches(app)==0);
  assert(axp_dispatch_value_settle(a)==AXP_UI_STALE);
  assert(axp_dispatch_value_cancel(b)==AXP_UI_STALE);
  assert(axp_dispatch_value_settle(c)==AXP_UI_STALE);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&h.native);
  puts("ATTOXP_V3_FIFO_DEFER_AND_CANCEL_WAKES_SUCCESSOR=PASS");
}

/* A backlog in one scene must not stop another scene from committing. */
static void test_fifo_scene_isolation_and_foreign_button(void) {
  value_host a,b; init_value(&a);init_value(&b);
  axp_app *app_a=new_value_app(&a);
  axp_app *app_b=new_value_app(&b);
  assert(axp_app_press(app_a,a.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_app_press(app_a,a.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_app_press(app_b,a.native.recorder.button)==AXP_UI_STALE);
  assert(axp_app_pending_events(app_b)==0);
  assert(axp_app_press(app_b,b.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_dispatch_value_settle(a.values[1])==AXP_UI_QUEUED);
  assert(axp_dispatch_value_settle(b.values[0])==AXP_UI_OK);
  assert(axp_app_state(app_b)==1 && axp_app_state(app_a)==0);
  assert(axp_dispatch_value_cancel(a.values[0])==AXP_UI_OK);
  assert(axp_dispatch_value_settle(a.values[1])==AXP_UI_OK);
  assert(axp_app_state(app_a)==1);
  assert(axp_app_pending_dispatches(app_a)==0 &&
         axp_app_pending_dispatches(app_b)==0);
  assert(axp_app_close(app_a)==AXP_UI_OK);
  assert(axp_app_close(app_b)==AXP_UI_OK);
  axp_app_destroy(app_a);axp_app_destroy(app_b);
  drop_host(&a.native);drop_host(&b.native);
  puts("ATTOXP_V3_FIFO_ISOLATES_SCENES_AND_FOREIGN_BUTTONS=PASS");
}

/* The caller may close/destroy with pending values after it has joined
 * native app-pointer producers; close must supersede FIFO retry. */
static void test_fifo_close_retires_deferred_value(void) {
  value_host h;init_value(&h);
  axp_app *app=new_value_app(&h);
  for(unsigned i=0;i<3;i++)
    assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_dispatch_value_settle(h.values[2])==AXP_UI_QUEUED);
  assert(axp_app_pending_dispatches(app)==3);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  assert(axp_dispatch_value_settle(h.values[2])==AXP_UI_CLOSED_SCENE);
  assert(axp_dispatch_value_cancel(h.values[0])==AXP_UI_OK);
  assert(axp_dispatch_value_settle(h.values[1])==AXP_UI_CLOSED_SCENE);
  for(unsigned i=0;i<3;i++)
    assert(axp_dispatch_value_cancel(h.values[i])==AXP_UI_STALE);
  assert(h.native.recorder.commits==1);
  assert(!strcmp(h.native.recorder.text,"n=0"));
  drop_host(&h.native);
  puts("ATTOXP_V3_FIFO_DEFERRED_VALUE_CLOSE_DESTROY=PASS");
}

typedef struct blocked_host {
  value_host h; /* must be first: passed to native adapter and view recorder */
  pthread_cond_t cv;
  int entered;
  int release;
  int reject;
} blocked_host;
typedef struct press_arg {
  axp_app *app;
  axp_ui_handle_v1 button;
  axp_ui_result outcome;
} press_arg;
static void *v3_native_press_worker(void *arg) {
  press_arg *p=arg;
  p->outcome=axp_app_press(p->app,p->button);
  return NULL;
}
static axp_ui_result blocked_native_post(void *ctx,axp_dispatch_value_v3 value) {
  blocked_host *b=(blocked_host *)ctx;
  assert(pthread_mutex_lock(&b->h.native.mu)==0);
  assert(!b->entered);
  b->h.latest=value;
  b->h.values[0]=value;
  b->h.native.posted=1;
  b->entered=1;
  assert(pthread_cond_signal(&b->cv)==0);
  while(!b->release)
    assert(pthread_cond_wait(&b->cv,&b->h.native.mu)==0);
  assert(pthread_mutex_unlock(&b->h.native.mu)==0);
  return b->reject ? AXP_UI_QUOTA : AXP_UI_OK;
}
/* Intentionally overlapping producer posting with UI close. The adapter
 * must not destroy the app until the raw-pointer producer is joined. */
static void test_close_during_blocked_scheduler_post(void) {
  unsigned cases=0;
  for(unsigned iteration=0;iteration<24;iteration++) {
    for(unsigned reject=0;reject<2;reject++) {
      blocked_host b; memset(&b,0,sizeof b);
      init_value(&b.h);
      assert(pthread_cond_init(&b.cv,NULL)==0);
      b.reject=(int)reject;
      axp_adapter_v3 adapter=value_adapter(&b.h);
      adapter.post_drain_value=blocked_native_post;
      axp_app *app=NULL;
      assert(axp_app_create(&GUEST,&adapter.base.base,&app)==AXP_UI_OK);
      assert(axp_app_start(app)==AXP_UI_OK);
      press_arg args={app,b.h.native.recorder.button,AXP_UI_BAD_ARGUMENT};
      pthread_t producer;
      assert(pthread_create(&producer,NULL,v3_native_press_worker,&args)==0);
      assert(pthread_mutex_lock(&b.h.native.mu)==0);
      while(!b.entered)
        assert(pthread_cond_wait(&b.cv,&b.h.native.mu)==0);
      assert(pthread_mutex_unlock(&b.h.native.mu)==0);
      assert(axp_app_pending_dispatches(app)==1);
      assert(axp_app_pending_events(app)==1);
      assert(axp_app_close(app)==AXP_UI_OK);
      assert(pthread_mutex_lock(&b.h.native.mu)==0);
      b.release=1;
      assert(pthread_cond_signal(&b.cv)==0);
      assert(pthread_mutex_unlock(&b.h.native.mu)==0);
      assert(pthread_join(producer,NULL)==0);
      assert(args.outcome==(reject ? AXP_UI_QUOTA : AXP_UI_QUEUED));
      assert(axp_app_pending_events(app)==0);
      assert(axp_app_pending_dispatches(app)==(reject ? 0u : 1u));
      axp_app_destroy(app);
      const axp_ui_result late=axp_dispatch_value_settle(b.h.latest);
      assert(late==(reject ? AXP_UI_STALE : AXP_UI_CLOSED_SCENE));
      assert(axp_dispatch_value_cancel(b.h.latest)==AXP_UI_STALE);
      assert(b.h.native.recorder.commits==1);
      assert(pthread_cond_destroy(&b.cv)==0);
      drop_host(&b.h.native);
      ++cases;
    }
  }
  assert(cases==48);
  puts("ATTOXP_V3_POST_CLOSE_SCHEDULER_ACCEPT_REJECT_RACES=48_PASS");
}

/* The same later token may be offered for UI settlement while a worker
 * races to cancel it. If settlement is deferred, the claim must be restored
 * and the cancellation must eventually be retryable. */
static void test_deferred_same_value_cancel_race(void) {
  for(unsigned iteration=0;iteration<64;iteration++) {
    value_host h;init_value(&h);
    axp_app *app=new_value_app(&h);
    assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
    assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
    const axp_dispatch_value_v3 earlier=h.values[0],later=h.values[1];
    race_value r;
    memset(&r,0,sizeof r);
    r.value=later;
    assert(pthread_mutex_init(&r.mu,NULL)==0);
    assert(pthread_cond_init(&r.go_cv,NULL)==0);
    pthread_t worker;
    assert(pthread_create(&worker,NULL,race_cancel_value,&r)==0);
    assert(pthread_mutex_lock(&r.mu)==0);
    r.go=1;
    assert(pthread_cond_signal(&r.go_cv)==0);
    assert(pthread_mutex_unlock(&r.mu)==0);
    const axp_ui_result settle=axp_dispatch_value_settle(later);
    assert(pthread_join(worker,NULL)==0);
    assert(settle==AXP_UI_QUEUED || settle==AXP_UI_STALE);
    assert(r.cancel_result==AXP_UI_OK || r.cancel_result==AXP_UI_STALE);
    if(r.cancel_result==AXP_UI_STALE) {
      assert(settle==AXP_UI_QUEUED);
      assert(axp_dispatch_value_cancel(later)==AXP_UI_OK);
    }
    assert(axp_dispatch_value_cancel(earlier)==AXP_UI_OK);
    assert(axp_app_state(app)==0 && axp_app_revision(app)==1);
    assert(axp_app_pending_events(app)==0 &&
           axp_app_pending_dispatches(app)==0);
    assert(axp_dispatch_value_settle(later)==AXP_UI_STALE);
    assert(pthread_cond_destroy(&r.go_cv)==0);
    assert(pthread_mutex_destroy(&r.mu)==0);
    assert(axp_app_close(app)==AXP_UI_OK);
    axp_app_destroy(app);
    drop_host(&h.native);
  }
  puts("ATTOXP_V3_DEFERRED_SAME_VALUE_CANCEL_RACES=64_PASS");
}

int main(void) {
  test_deferred_same_value_cancel_race();
  test_head_of_line_defers_without_consumption();
  test_fifo_scene_isolation_and_foreign_button();
  test_fifo_close_retires_deferred_value();
  test_close_during_blocked_scheduler_post();
  puts("ATTOXP_V3_FIFO_HOST_NATIVE_ONLY");
  return 0;
}
