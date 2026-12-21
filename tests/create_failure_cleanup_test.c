/* Exact production C constructor-failure unwinding under deterministic
 * native fault injection. No official compiler-produced .atto guest.
 * Link with GNU --wrap=pthread_mutex_init/destroy and --wrap=getentropy.
 */
#define main original_reentry_test_entry
#include "reentrant_guest_lifecycle_test.c"
#undef main
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int init_calls, destroy_calls, fail_init_on, entropy_calls;
int __real_pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *);
int __real_pthread_mutex_destroy(pthread_mutex_t *);

int __wrap_pthread_mutex_init(pthread_mutex_t *mutex,
                              const pthread_mutexattr_t *attrs) {
  ++init_calls;
  if (init_calls == fail_init_on) return EAGAIN;
  return __real_pthread_mutex_init(mutex, attrs);
}
int __wrap_pthread_mutex_destroy(pthread_mutex_t *mutex) {
  /* Count only a *successful* release. Merely calling pthread_mutex_destroy
   * is insufficient when it returns EBUSY or EINVAL. */
  const int status=__real_pthread_mutex_destroy(mutex);
  if(status==0) ++destroy_calls;
  return status;
}
int __wrap_getentropy(void *bytes, size_t length) {
  (void)bytes;
  (void)length;
  ++entropy_calls;
  return -1;
}

static axp_adapter_v1 good_adapter(view_record *r) {
  const axp_adapter_v1 adapter = {
    sizeof(axp_adapter_v1),0,r,ui_thread,post,create,set_text,
    remove_node,committed,quarantined
  };
  return adapter;
}
static void reset_faults(int fail_at) {
  init_calls=0;
  destroy_calls=0;
  entropy_calls=0;
  fail_init_on=fail_at;
  probe.mode=PROBE_NONE;
}
static axp_app *stale_sentinel(void) {
  return (axp_app *)(uintptr_t)1;
}
static void test_bad_inputs_zero_output(void) {
  reset_faults(0);
  view_record r={0};
  axp_adapter_v1 adapter=good_adapter(&r);
  axp_app *out=stale_sentinel();
  assert(axp_app_create(NULL,&adapter,&out)==AXP_UI_BAD_ARGUMENT);
  assert(out==NULL);
  out=stale_sentinel();
  assert(axp_app_create(&GUEST,NULL,&out)==AXP_UI_BAD_ARGUMENT);
  assert(out==NULL);
  adapter.struct_size=0;
  out=stale_sentinel();
  assert(axp_app_create(&GUEST,&adapter,&out)==AXP_UI_BAD_ARGUMENT);
  assert(out==NULL);
  assert(init_calls==0 && destroy_calls==0 && entropy_calls==0);
}

static void test_failed_first_mutex_init(void) {
  reset_faults(1);
  view_record r={0};
  axp_adapter_v1 adapter=good_adapter(&r);
  axp_app *out=stale_sentinel();
  assert(axp_app_create(&GUEST,&adapter,&out)==AXP_UI_QUOTA);
  assert(out==NULL);
  assert(init_calls==1 && destroy_calls==0 && entropy_calls==0);
}
static void test_failed_second_mutex_init(void) {
  reset_faults(2);
  view_record r={0};
  axp_adapter_v1 adapter=good_adapter(&r);
  axp_app *out=stale_sentinel();
  assert(axp_app_create(&GUEST,&adapter,&out)==AXP_UI_QUOTA);
  assert(out==NULL);
  /* Queue mutex succeeded; table mutex failed. Never leave the first live. */
  assert(init_calls==2 && destroy_calls==1 && entropy_calls==0);
}
static void test_entropy_failure_unwinds_both_mutexes(void) {
  reset_faults(0);
  view_record r={0};
  axp_adapter_v1 adapter=good_adapter(&r);
  axp_app *out=stale_sentinel();
  assert(axp_app_create(&GUEST,&adapter,&out)==AXP_UI_QUOTA);
  assert(out==NULL);
  /* A failed random identity must not leave the initialized queue mutex
   * or the initialized handle-table mutex behind. */
  assert(init_calls==2 && destroy_calls==2 && entropy_calls==1);
}
int main(void) {
  test_bad_inputs_zero_output();
  test_failed_first_mutex_init();
  test_failed_second_mutex_init();
  test_entropy_failure_unwinds_both_mutexes();
  puts("ATTOXP_CREATE_OUT_NULL_ON_FAILURE=PASS");
  puts("ATTOXP_CREATE_PARTIAL_INIT_UNWINDS_MUTEXES=PASS");
  puts("ATTOXP_ENTROPY_FAILURE_CLEANUP=PASS");
  puts("ATTOXP_GUEST_COMPILER=NOT_EXECUTED");
  return 0;
}
