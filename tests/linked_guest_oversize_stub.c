/* Host-negative fixture: compile the same scalar C guest, but return
 * a valid 40-byte text for node 1. The recording adapter has a 32-byte
 * buffer and must quarantine instead of overflowing.
 * This is NOT a compiler-generated .atto guest.
 */
#include <stdint.h>
#define axp_guest_node_text_len axp_guest_node_text_len_original
#define axp_guest_node_text_byte axp_guest_node_text_byte_original
#include "linked_guest_host_stub.c"
#undef axp_guest_node_text_len
#undef axp_guest_node_text_byte
int64_t axp_guest_node_text_len(int64_t state,int64_t node) {
  return node==1 ? 40 : axp_guest_node_text_len_original(state,node);
}
int64_t axp_guest_node_text_byte(int64_t state,int64_t node,int64_t pos) {
  if (node==1 && pos>=3 && pos<40) return 120;
  return axp_guest_node_text_byte_original(state,node,pos);
}
