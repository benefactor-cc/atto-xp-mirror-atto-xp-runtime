/* Refinement over the ACTUAL C handle-table implementation.
 * 8^4 = 4096 ordered traces, 2 independent scenes, 1 actor per scene.
 * Host reference only: serial execution is not a concurrency proof.
 */
#include "../include/attoxp_handle_table.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#if defined(NDEBUG)
#error "assertions must be enabled in security refinement tests"
#endif

enum { CHECK_A, CHECK_FOREIGN, PIN_A, PIN_B, UNPIN_A,
       REVOKE_A, CLOSE_A, REPLAY_A, ACTIONS=8, DEPTH=4, TRACES=4096 };

static void trace(unsigned code) {
  axp_handle_table table;
  const axp_principal a={1,11,7}, b={1,12,9}, outsider={1,11,8};
  axp_handle ha={0}, hb={0};
  axp_pin_ticket claims_a[DEPTH], claims_b[DEPTH];
  unsigned pa=0, pb=0;
  int alive_a=1, closed_a=0;
  assert(axp_table_init(&table)==AXP_H_OK);
  assert(axp_table_open(&table,a,1,100,101,&ha)==AXP_H_OK);
  assert(axp_table_open(&table,b,1,200,201,&hb)==AXP_H_OK);
  assert(ha.generation>0 && hb.generation>0);

  for (unsigned step=0;step<DEPTH;step++) {
    const unsigned action=code%ACTIONS;
    code/=ACTIONS;
    switch (action) {
      case CHECK_A:
        assert(axp_table_check(&table,a,1,ha)==(alive_a?AXP_H_OK:AXP_H_STALE));
        break;
      case CHECK_FOREIGN:
        assert(axp_table_check(&table,outsider,1,ha)==
          (alive_a?AXP_H_DENIED:AXP_H_STALE));
        break;
      case PIN_A: {
        axp_pin_ticket claim={0};
        assert(axp_table_pin(&table,a,1,ha,&claim)==(alive_a?AXP_H_OK:AXP_H_STALE));
        if(alive_a) claims_a[pa++]=claim;
        break;
      }
      case PIN_B: {
        axp_pin_ticket claim={0};
        assert(axp_table_pin(&table,b,1,hb,&claim)==AXP_H_OK);
        claims_b[pb++]=claim;
        break;
      }
      case UNPIN_A:
        if(pa) {
          axp_pin_ticket claim=claims_a[--pa];
          assert(axp_table_unpin(&table,claim)==AXP_H_OK);
          assert(axp_table_unpin(&table,claim)==AXP_H_STALE);
        } else {
          axp_pin_ticket forged={ha,UINT64_MAX};
          assert(axp_table_unpin(&table,forged)==AXP_H_STALE);
        }
        break;
      case REVOKE_A:
        assert(axp_table_revoke(&table,a,1,ha)==(alive_a?AXP_H_OK:AXP_H_STALE));
        alive_a=0;
        /* Negative-control witness: revocation must immediately deny
         * its original token, before scene close can mask the defect. */
        if (axp_table_check(&table,a,1,ha) != AXP_H_STALE) {
          fputs("ATTOXP_REVOKE_FENCE_VIOLATION\n", stderr);
          assert(axp_table_check(&table,a,1,ha) == AXP_H_STALE);
        }
        break;
      case CLOSE_A:
        assert(axp_table_close_scene(&table,a.app,a.scene)==
          (closed_a?AXP_H_CLOSED:AXP_H_OK));
        alive_a=0;
        closed_a=1;
        break;
      case REPLAY_A: {
        axp_handle replay={0};
        assert(axp_table_open(&table,a,1,100,101,&replay)==
          (closed_a?AXP_H_CLOSED:AXP_H_COLLISION));
        break;
      }
      default: assert(0);
    }
    /* Independent model assertions after EACH real native call. */
    assert(axp_table_check(&table,a,1,ha)==(alive_a?AXP_H_OK:AXP_H_STALE));
    assert(axp_table_check(&table,outsider,1,ha)==
      (alive_a?AXP_H_DENIED:AXP_H_STALE));
    assert(axp_table_check(&table,b,1,hb)==AXP_H_OK);
    assert(axp_table_check(&table,a,2,ha)==
      (alive_a?AXP_H_DENIED:AXP_H_STALE));
    unsigned actual_pa=0,actual_pb=0;
    for(unsigned i=0;i<AXP_TABLE_CAPACITY;i++){
      if(table.slots[i].occupied && table.slots[i].token.nonce_hi==ha.nonce_hi)
        actual_pa+=table.slots[i].pins;
      if(table.slots[i].occupied && table.slots[i].token.nonce_hi==hb.nonce_hi)
        actual_pb+=table.slots[i].pins;
    }
    assert(actual_pa==pa && actual_pb==pb);
  }
  if(!closed_a) assert(axp_table_close_scene(&table,a.app,a.scene)==AXP_H_OK);
  assert(axp_table_close_scene(&table,b.app,b.scene)==AXP_H_OK);
  while(pa) {
    axp_pin_ticket claim=claims_a[--pa];
    assert(axp_table_unpin(&table,claim)==AXP_H_OK);
    assert(axp_table_unpin(&table,claim)==AXP_H_STALE);
  }
  while(pb) {
    axp_pin_ticket claim=claims_b[--pb];
    assert(axp_table_unpin(&table,claim)==AXP_H_OK);
    assert(axp_table_unpin(&table,claim)==AXP_H_STALE);
  }
  assert(axp_table_destroy(&table)==AXP_H_OK);
}
int main(void){
  for(unsigned trace_no=0;trace_no<TRACES;trace_no++)trace(trace_no);
  puts("PASS: 4096 two-scene native C handle-table refinement traces (serial host only)");
  return 0;
}
