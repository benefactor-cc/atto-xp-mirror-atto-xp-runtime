/* Inject native entropy provider repeatedly emitting zero (not an error).
 * This must never spin forever during app creation or token issuance.
 * Exact production native C, synthetic guest, Linux GNU ld wrapper only.
 */
#define main old_guest_reentry_main
#include "reentrant_guest_lifecycle_test.c"
#undef main
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>

static unsigned entropy_zero_draws;
int __wrap_getentropy(void *dst, size_t size) {
  memset(dst,0,size);
  ++entropy_zero_draws;
  return 0;
}
int main(void) {
  view_record record={0};
  axp_adapter_v1 a={
    sizeof a,0,&record,ui_thread,post,create,set_text,
    remove_node,committed,quarantined
  };
  axp_app *out=(axp_app *)(uintptr_t)1;
  assert(axp_app_create(&GUEST,&a,&out)==AXP_UI_QUOTA);
  assert(out==NULL);
  assert(entropy_zero_draws==4u);
  puts("ATTOXP_NATIVE_ZERO_ENTROPY_RETRY_BOUND=4_PASS");
  puts("ATTOXP_GUEST_EXECUTION=HOST_C_ONLY");
  return 0;
}
