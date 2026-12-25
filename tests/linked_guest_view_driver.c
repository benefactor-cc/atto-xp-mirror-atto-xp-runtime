/* Actual production AttoXP app/wire/handle runtime, scalar guest ABI.
 * The adapter is a C recorder, not a real OS UI toolkit.
 * HOST_C_TEST_DOUBLE or OFFICIAL_COMPILER_GUEST is determined exclusively
 * by the calling build workflow, never by this executable's output alone.
 */
#include "../include/attoxp_app.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct native_recorder {
  int on_ui;
  unsigned committed,post_calls,created,updates,removed,quarantines;
  char counter[32],button[32];
  axp_ui_handle_v1 press_token;
} native_recorder;
static int is_ui(void *ctx) { return ((native_recorder *)ctx)->on_ui; }
static void post(void *ctx,axp_app *app) {
  (void)app; ((native_recorder *)ctx)->post_calls++;
}
static axp_ui_result create(void *ctx,uint32_t id,uint32_t kind,uint32_t parent,
                            const char *text,const axp_ui_handle_v1 *token) {
  native_recorder *r=(native_recorder *)ctx;
  r->created++;
  if(id==1) { assert(kind==1 && parent==0 && text[0]=='\0' && !token); }
  else if(id==2) {
    assert(kind==3 && parent==1 && !token);
    const size_t len=strlen(text);
    if (len>=sizeof r->counter) return AXP_UI_BAD_ARGUMENT;
    memcpy(r->counter,text,len+1);
  } else if(id==3) {
    assert(kind==4 && parent==1 && token);
    const size_t len=strlen(text);
    if (len>=sizeof r->button) return AXP_UI_BAD_ARGUMENT;
    memcpy(r->button,text,len+1);
    r->press_token=*token;
  } else assert(0 && "unrecognized guest node");
  return AXP_UI_OK;
}
static axp_ui_result set(void *ctx,uint32_t id,const char *text) {
  native_recorder *r=(native_recorder *)ctx;
  assert(id==2);
  const size_t len=strlen(text);
  if (len>=sizeof r->counter) return AXP_UI_BAD_ARGUMENT;
  memcpy(r->counter,text,len+1);
  r->updates++;
  return AXP_UI_OK;
}
static axp_ui_result remove_node(void *ctx,uint32_t id) {
  (void)id; ((native_recorder *)ctx)->removed++;
  return AXP_UI_OK;
}
static void committed(void *ctx,uint64_t revision) {
  native_recorder *r=(native_recorder *)ctx;
  r->committed++;
  assert(revision==r->committed);
}
static void quarantined(void *ctx,axp_ui_result why) {
  (void)why; ((native_recorder *)ctx)->quarantines++;
}
static axp_app *make(native_recorder *r) {
  memset(r,0,sizeof *r);
  r->on_ui=1;
  const axp_adapter_v1 adapter={
    sizeof adapter,0,r,is_ui,post,create,set,remove_node,committed,quarantined
  };
  axp_app *app=NULL;
  assert(axp_app_create(axp_guest_linked(),&adapter,&app)==AXP_UI_OK);
  return app;
}
int main(void) {
  native_recorder ui;
  axp_app *app=make(&ui);
#if defined(AXP_TEST_OVERSIZED_VIEW)
  /* A valid UTF-8 view larger than this native adapter's local buffer must
   * fail closed and quarantine without overflowing or claiming a commit. */
  assert(axp_app_start(app)==AXP_UI_QUARANTINED);
  assert(axp_app_quarantined(app));
  assert(axp_app_failure(app)==AXP_UI_BAD_ARGUMENT);
  assert(ui.quarantines==1 && ui.committed==0);
  assert(axp_app_close(app)==AXP_UI_OK);
  axp_app_destroy(app);
  puts("ATTOXP_OVERSIZED_NATIVE_VIEW_BUFFER_DENIED=PASS");
  return 0;
#else
  native_recorder other;
  assert(axp_app_start(app)==AXP_UI_OK);
  assert(!strcmp(ui.counter,"n=0") && !strcmp(ui.button,"press"));
  assert(ui.committed==1 && ui.created==3 && ui.quarantines==0);
  const uint64_t t0=axp_app_trace(app);
  const axp_ui_handle_v1 token=ui.press_token;
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(!strcmp(ui.counter,"n=0") && axp_app_pending_events(app)==1);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(axp_app_state(app)==1 && axp_app_revision(app)==2);
  assert(!strcmp(ui.counter,"n=1") && ui.committed==2);
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(axp_app_state(app)==2 && axp_app_revision(app)==3);
  assert(!strcmp(ui.counter,"n=2") && ui.committed==3);
  assert(axp_app_trace(app)!=t0 && ui.quarantines==0);
  assert(ui.updates==2 && ui.post_calls==2);

  /* This capability is scene-local; a foreign scene must reject it. */
  axp_app *foreign=make(&other);
  assert(axp_app_start(foreign)==AXP_UI_OK);
  assert(axp_app_press(foreign,token)==AXP_UI_STALE);
  assert(axp_app_state(foreign)==0 && axp_app_pending_events(foreign)==0);
  assert(axp_app_close(foreign)==AXP_UI_OK);
  axp_app_destroy(foreign);

  /* Pending work is fenced on close; no late event may mutate state. */
  assert(axp_app_press(app,token)==AXP_UI_QUEUED);
  assert(axp_app_pending_events(app)==1);
  assert(axp_app_close(app)==AXP_UI_OK);
  assert(axp_app_pending_events(app)==0);
  assert(axp_app_press(app,token)==AXP_UI_CLOSED_SCENE);
  assert(axp_app_drain(app)==AXP_UI_OK);
  assert(!strcmp(ui.counter,"n=2") && axp_app_state(app)==2);
  assert(axp_app_revision(app)==3 && ui.committed==3);
  assert(!axp_app_quarantined(app));
  axp_app_destroy(app);

  /* Never display punctuation after the single-digit guest reaches 9. */
  native_recorder bounded;
  axp_app *counter=make(&bounded);
  assert(axp_app_start(counter)==AXP_UI_OK);
  for(int i=0;i<12;++i) {
    assert(axp_app_press(counter,bounded.press_token)==AXP_UI_QUEUED);
    assert(axp_app_drain(counter)==AXP_UI_OK);
  }
  assert(axp_app_state(counter)==9 && axp_app_revision(counter)==10);
  assert(!strcmp(bounded.counter,"n=9") && bounded.committed==10);
  assert(bounded.updates==9 && bounded.post_calls==12);
  assert(!axp_app_quarantined(counter));
  assert(axp_app_close(counter)==AXP_UI_OK);
  axp_app_destroy(counter);
  puts("ATTOXP_ONE_DIGIT_COUNTER_SATURATION=PASS");
  puts("ATTOXP_LINKED_GUEST_SCALAR_FUNCTION_TABLE_AND_HOST_VIEW=PASS");
  puts("ATTOXP_UI_TOOLKIT=NOT_EXECUTED");
  return 0;
#endif
}
