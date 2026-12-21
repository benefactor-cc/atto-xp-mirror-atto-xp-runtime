#ifndef ATTOXP_COND_H
#define ATTOXP_COND_H
/* Cross-platform condition variable paired with axp_mutex. The caller holds
 * the mutex on entry to wait; wait releases and reacquires it atomically. */
#include "attoxp_mutex.h"
#if defined(_WIN32)
typedef CONDITION_VARIABLE axp_cond;
static inline int axp_cond_init(axp_cond *c) { InitializeConditionVariable(c); return 0; }
static inline void axp_cond_wait(axp_cond *c, axp_mutex *m) {
  SleepConditionVariableSRW(c, m, INFINITE, 0);
}
static inline void axp_cond_signal(axp_cond *c) { WakeAllConditionVariable(c); }
static inline int axp_cond_destroy(axp_cond *c) { (void)c; return 0; }
#else
typedef pthread_cond_t axp_cond;
static inline int axp_cond_init(axp_cond *c) { return pthread_cond_init(c, 0); }
static inline void axp_cond_wait(axp_cond *c, axp_mutex *m) { pthread_cond_wait(c, m); }
static inline void axp_cond_signal(axp_cond *c) { pthread_cond_broadcast(c); }
static inline int axp_cond_destroy(axp_cond *c) { return pthread_cond_destroy(c); }
#endif
#endif
