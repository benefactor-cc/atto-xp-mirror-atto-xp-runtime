/* Production native v3 lock-contention test. A deliberately suspended
 * entropy syscall in scene A must not hold the process registry mutex and
 * block admission in independent scene B. Uses Linux GNU ld wrapping.
 * This is HOST C evidence, not official compiled AttoLang/UI-toolkit proof.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define ATTOXP_V3_TEST_MAIN_SYMBOL old_v3_entropy_test_main
#include "dispatch_value_v3_test.c"
#undef ATTOXP_V3_TEST_MAIN_SYMBOL
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

typedef struct entropy_gate {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  pthread_t target;
  int target_set;
  int enabled;
  int entered;
  int release;
  int other_done;
} entropy_gate;
static entropy_gate gate;

int __real_getentropy(void *, size_t);
int __wrap_getentropy(void *dst, size_t count) {
  assert(pthread_mutex_lock(&gate.mu)==0);
  const int target=gate.enabled && gate.target_set &&
      pthread_equal(pthread_self(),gate.target);
  if (target && !gate.release) {
    gate.entered=1;
    assert(pthread_cond_broadcast(&gate.cv)==0);
    while(!gate.release)
      assert(pthread_cond_wait(&gate.cv,&gate.mu)==0);
  }
  assert(pthread_mutex_unlock(&gate.mu)==0);
  return __real_getentropy(dst,count);
}
typedef struct entropy_press {
  axp_app *app;
  axp_ui_handle_v1 button;
  int is_target;
  axp_ui_result result;
} entropy_press;
static void *press_with_entropy_gate(void *ctx) {
  entropy_press *p=ctx;
  if (p->is_target) {
    assert(pthread_mutex_lock(&gate.mu)==0);
    gate.target=pthread_self();
    gate.target_set=1;
    assert(pthread_mutex_unlock(&gate.mu)==0);
  }
  p->result=axp_app_press(p->app,p->button);
  if (!p->is_target) {
    assert(pthread_mutex_lock(&gate.mu)==0);
    gate.other_done=1;
    assert(pthread_cond_broadcast(&gate.cv)==0);
    assert(pthread_mutex_unlock(&gate.mu)==0);
  }
  return NULL;
}
static void test_entropy_no_global_mutex_held(int close_target_during_entropy) {
  memset(&gate,0,sizeof gate);
  assert(pthread_mutex_init(&gate.mu,NULL)==0);
  assert(pthread_cond_init(&gate.cv,NULL)==0);
  value_host a,b;init_value(&a);init_value(&b);
  axp_app *app_a=new_value_app(&a);
  axp_app *app_b=new_value_app(&b);
  assert(pthread_mutex_lock(&gate.mu)==0);
  gate.enabled=1;
  assert(pthread_mutex_unlock(&gate.mu)==0);
  entropy_press first={app_a,a.native.recorder.button,1,AXP_UI_BAD_ARGUMENT};
  entropy_press other={app_b,b.native.recorder.button,0,AXP_UI_BAD_ARGUMENT};
  pthread_t blocked,independent;
  assert(pthread_create(&blocked,NULL,press_with_entropy_gate,&first)==0);
  assert(pthread_mutex_lock(&gate.mu)==0);
  struct timespec entry_deadline;
  assert(clock_gettime(CLOCK_REALTIME,&entry_deadline)==0);
  entry_deadline.tv_sec+=8;
  while(!gate.entered) {
    const int rc=pthread_cond_timedwait(&gate.cv,&gate.mu,&entry_deadline);
    if(rc==ETIMEDOUT) break;
    assert(rc==0);
  }
  const int blocked_entropy_observed=gate.entered;
  assert(pthread_mutex_unlock(&gate.mu)==0);
  assert(blocked_entropy_observed &&
         "target producer did not enter bounded entropy fault injection");
  assert(pthread_create(&independent,NULL,press_with_entropy_gate,&other)==0);
  struct timespec deadline;
  assert(clock_gettime(CLOCK_REALTIME,&deadline)==0);
  deadline.tv_sec+=8;
  assert(pthread_mutex_lock(&gate.mu)==0);
  while(!gate.other_done) {
    const int rc=pthread_cond_timedwait(&gate.cv,&gate.mu,&deadline);
    if(rc==ETIMEDOUT) break;
    assert(rc==0);
  }
  const int independently_admitted=gate.other_done;
  assert(pthread_mutex_unlock(&gate.mu)==0);
  /* With the first producer blocked in OS entropy, closing its scene must
   * win the final native admission check after entropy returns. */
  if (close_target_during_entropy)
    assert(axp_app_close(app_a)==AXP_UI_OK);
  assert(pthread_mutex_lock(&gate.mu)==0);
  gate.release=1;
  assert(pthread_cond_broadcast(&gate.cv)==0);
  assert(pthread_mutex_unlock(&gate.mu)==0);
  assert(pthread_join(blocked,NULL)==0);
  assert(pthread_join(independent,NULL)==0);
  assert(independently_admitted &&
         "global registry lock held through slow external entropy provider");
  assert(first.result==(close_target_during_entropy ?
                        AXP_UI_CLOSED_SCENE : AXP_UI_QUEUED));
  assert(other.result==AXP_UI_QUEUED);
  assert(axp_app_pending_dispatches(app_a)==
         (close_target_during_entropy ? 0u : 1u));
  assert(axp_app_pending_dispatches(app_b)==1);
  if (close_target_during_entropy) {
    assert(a.native.posted==0);
  } else {
    assert(axp_dispatch_value_cancel(a.latest)==AXP_UI_OK);
  }
  assert(axp_dispatch_value_cancel(b.latest)==AXP_UI_OK);
  assert(axp_app_pending_events(app_a)==0 &&
         axp_app_pending_events(app_b)==0);
  if (!close_target_during_entropy)
    assert(axp_app_close(app_a)==AXP_UI_OK);
  assert(axp_app_close(app_b)==AXP_UI_OK);
  axp_app_destroy(app_a);axp_app_destroy(app_b);
  drop_host(&a.native);drop_host(&b.native);
  assert(pthread_cond_destroy(&gate.cv)==0);
  assert(pthread_mutex_destroy(&gate.mu)==0);
  if (close_target_during_entropy)
    puts("ATTOXP_V3_FINAL_CLOSE_RECHECK_DURING_ENTROPY=PASS");
  else
    puts("ATTOXP_V3_ENTROPY_OUTSIDE_GLOBAL_AND_SCENE_MUTEX=PASS");
}
int main(void) {
  test_entropy_no_global_mutex_held(0);
  test_entropy_no_global_mutex_held(1);
  puts("ATTOXP_V3_ENTROPY_SCHEDULER_EVIDENCE=HOST_NATIVE_C_ONLY");
  return 0;
}
