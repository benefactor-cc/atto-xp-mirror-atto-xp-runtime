/* Exact native production C mixed-action schedule proof.
 * The linked guest is a synthetic C double, not compiled .atto. */
#define ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL original_dispatch_ticket_test_entry
#include "dispatch_ticket_lifetime_test.c"
#undef ATTOXP_DISPATCH_LIFETIME_MAIN_SYMBOL
#include <stdint.h>
#include <string.h>
#include <stdio.h>

static axp_ui_handle_v1 alternate_press;
static int64_t mixed_count(int64_t state) { (void)state; return 4; }
static int64_t mixed_kind(int64_t state,int64_t i) {
  (void)state;
  return i==0 ? AXP_NODE_COLUMN : i==1 ? AXP_NODE_TEXT : AXP_NODE_BUTTON;
}
static int64_t mixed_parent(int64_t state,int64_t i) {
  (void)state; return i==0 ? -1 : 0;
}
static int64_t mixed_action(int64_t state,int64_t i) {
  (void)state; return i==2 ? 1 : i==3 ? 2 : 0;
}
static int64_t mixed_update(int64_t state,int64_t action) {
  assert(action==1 || action==2);
  return state*5+action;
}
static int64_t mixed_len(int64_t state,int64_t i) {
  return i==3 ? 1 : guest_len(state,i);
}
static int64_t mixed_byte(int64_t state,int64_t i,int64_t pos) {
  return i==3 ? (int64_t)'B' : guest_byte(state,i,pos);
}
static axp_ui_result mixed_create(void *ctx,uint32_t id,uint32_t kind,
                                  uint32_t parent,const char *text,
                                  const axp_ui_handle_v1 *token) {
  if(id==4) {
    assert(kind==AXP_NODE_BUTTON && token);
    alternate_press=*token;
  }
  return cnode(ctx,id,kind,parent,text,token);
}
static void check_mixed_settle_cancel_orders(void) {
  unsigned executed=0;
  for(unsigned scenario=0;scenario<256;scenario++) {
    ticket_host host;
    init_host(&host);
    memset(&alternate_press,0,sizeof alternate_press);
    axp_guest_v1 g=GUEST;
    g.node_count=mixed_count;
    g.node_kind=mixed_kind;
    g.node_parent=mixed_parent;
    g.node_action=mixed_action;
    g.node_text_len=mixed_len;
    g.node_text_byte=mixed_byte;
    g.update=mixed_update;
    axp_adapter_v2 adapter=mk_adapter(&host);
    adapter.base.create_node=mixed_create;
    axp_app *app=NULL;
    assert(axp_app_create(&g,&adapter.base,&app)==AXP_UI_OK);
    assert(axp_app_start(app)==AXP_UI_OK);
    const axp_ui_handle_v1 one=host.recorder.button,two=alternate_press;
    assert(one.generation!=0 && two.generation!=0);
    const unsigned actions[4]={1,2,1,2};
    for(unsigned i=0;i<4;i++)
      assert(axp_app_press(app,(actions[i]==1)?one:two)==AXP_UI_QUEUED);
    assert(host.posted==4 && axp_app_pending_dispatches(app)==4 &&
           axp_app_pending_events(app)==4);
    unsigned order[4]={0,1,2,3};
    uint32_t seed=0x9e3779b9u ^ (scenario*0x85ebca6bu);
    for(unsigned i=3;i>0;i--) {
      seed=seed*1664525u+1013904223u;
      const unsigned j=seed%(i+1);
      const unsigned tmp=order[i];
      order[i]=order[j];
      order[j]=tmp;
    }
    int64_t expected=0;
    uint64_t revision=1;
    for(unsigned step=0;step<4;step++) {
      const unsigned id=order[step];
      if ((scenario & (1u<<id))!=0) {
        assert(axp_dispatch_settle(host.scheduled[id])==AXP_UI_OK);
        expected=expected*5+(int64_t)actions[id];
        revision++;
      } else {
        axp_dispatch_cancel(host.scheduled[id]);
      }
      assert(axp_app_pending_events(app)==3-step);
      assert(axp_app_pending_dispatches(app)==3-step);
      assert(axp_app_state(app)==expected);
      assert(axp_app_revision(app)==revision);
      assert(host.recorder.commits==(int)revision);
    }
    char wanted[64];
    const int chars=snprintf(wanted,sizeof wanted,"n=%lld",
                             (long long)expected);
    assert(chars>0 && (size_t)chars<sizeof wanted);
    assert(!strcmp(host.recorder.text,wanted));
    assert(host.quarantine_count==0);
    assert(axp_app_close(app)==AXP_UI_OK);
    axp_app_destroy(app);
    drop_host(&host);
    ++executed;
  }
  assert(executed==256);
  puts("ATTOXP_V2_MIXED_ACTION_SETTLE_CANCEL_256_PASS");
}
int main(void) {
  check_mixed_settle_cancel_orders();
  puts("ATTOXP_MIXED_ACTION_GUEST_CLASS=HOST_C_ONLY");
  return 0;
}
