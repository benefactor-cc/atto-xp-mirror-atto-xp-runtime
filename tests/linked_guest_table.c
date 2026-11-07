/* Scalar-only link-time bridge to official AttoLang LLVM guest exports.
 * Each symbol must be provided by the actual compiler-produced object,
 * or by an explicitly labeled C host test double; no function crosses an
 * actor mailbox or untrusted channel.
 */
#include "../include/attoxp_app.h"
extern int64_t axp_guest_abi_major(void);
extern int64_t axp_guest_abi_minor(void);
extern int64_t axp_guest_init(void);
extern int64_t axp_guest_update(int64_t, int64_t);
extern int64_t axp_guest_node_count(int64_t);
extern int64_t axp_guest_node_kind(int64_t, int64_t);
extern int64_t axp_guest_node_parent(int64_t, int64_t);
extern int64_t axp_guest_node_action(int64_t, int64_t);
extern int64_t axp_guest_node_text_len(int64_t, int64_t);
extern int64_t axp_guest_node_text_byte(int64_t, int64_t, int64_t);
const axp_guest_v1 *axp_guest_linked(void) {
  static const axp_guest_v1 exports = {
    axp_guest_abi_major, axp_guest_abi_minor, axp_guest_init,
    axp_guest_update, axp_guest_node_count, axp_guest_node_kind,
    axp_guest_node_parent, axp_guest_node_action, axp_guest_node_text_len,
    axp_guest_node_text_byte
  };
  return &exports;
}
