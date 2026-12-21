/* Compile actual native app source in this test TU so no test-only hooks
 * are exposed in public ABI. Probe both generation exhaustion guards.
 * Do NOT separately link native/attoxp_app.c with this executable.
 */
#include "../native/attoxp_app.c"
#define ATTOXP_V3_TEST_MAIN_SYMBOL v3_prior_main_generation
#include "dispatch_value_v3_test.c"
#undef ATTOXP_V3_TEST_MAIN_SYMBOL
#include <stdint.h>
#include <stdio.h>

int main(void) {
  value_host h; init_value(&h);
  axp_app *app=new_value_app(&h);
  const uint64_t generation_before=value_next_generation;
  value_next_generation=UINT64_MAX;
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUOTA);
  assert(axp_app_pending_events(app)==0);
  assert(axp_app_pending_dispatches(app)==0);
  assert(h.native.posted==0);
  value_next_generation=generation_before;
  puts("ATTOXP_V3_GLOBAL_GENERATION_EXHAUSTION_DENIED=PASS");

  const uint64_t scene_seq_before=app->next_dispatch_sequence;
  app->next_dispatch_sequence=UINT64_MAX;
  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUOTA);
  assert(axp_app_pending_events(app)==0);
  assert(axp_app_pending_dispatches(app)==0);
  assert(h.native.posted==0);
  app->next_dispatch_sequence=scene_seq_before;
  puts("ATTOXP_V3_SCENE_SEQUENCE_EXHAUSTION_DENIED=PASS");

  assert(axp_app_press(app,h.native.recorder.button)==AXP_UI_QUEUED);
  assert(axp_dispatch_value_cancel(h.latest)==AXP_UI_OK);
  assert(axp_app_pending_dispatches(app)==0);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  drop_host(&h.native);
  puts("ATTOXP_V3_GENERATION_FENCE_TEST=HOST_NATIVE_ONLY");
  return 0;
}
