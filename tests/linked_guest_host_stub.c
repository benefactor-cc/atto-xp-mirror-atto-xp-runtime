/* HOST_C_TEST_DOUBLE: never classify this as compiler-created .atto. */
#include <stdint.h>
int64_t axp_guest_abi_major(void) { return 1; }
int64_t axp_guest_abi_minor(void) { return 0; }
int64_t axp_guest_init(void) { return 0; }
int64_t axp_guest_update(int64_t state, int64_t action) {
  return action == 1 && state >= 0 && state < 9 ? state + 1 : state;
}
int64_t axp_guest_node_count(int64_t state) { (void)state; return 3; }
int64_t axp_guest_node_kind(int64_t state,int64_t node) {
  (void)state;
  return node == 0 ? 1 : node == 1 ? 3 : 4;
}
int64_t axp_guest_node_parent(int64_t state,int64_t node) {
  (void)state; return node == 0 ? -1 : 0;
}
int64_t axp_guest_node_action(int64_t state,int64_t node) {
  (void)state; return node == 2 ? 1 : 0;
}
int64_t axp_guest_node_text_len(int64_t state,int64_t node) {
  (void)state; return node == 0 ? 0 : node == 1 ? 3 : 5;
}
int64_t axp_guest_node_text_byte(int64_t state,int64_t node,int64_t pos) {
  if (node == 1) {
    if (pos == 0) return 110;
    if (pos == 1) return 61;
    if (pos == 2) return 48 + state;
  }
  if (node == 2) {
    const char *word="press";
    if (pos >= 0 && pos < 5) return (uint8_t)word[pos];
  }
  return -1;
}
