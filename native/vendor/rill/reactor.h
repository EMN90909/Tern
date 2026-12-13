/* SPDX-License-Identifier: Apache-2.0
 * Rill native readiness host. One owner thread; no hidden worker threads.
 */
#ifndef RILL_NATIVE_REACTOR_H
#define RILL_NATIVE_REACTOR_H
#include <stdint.h>
#include <sys/select.h>
typedef struct {
    uint64_t polls, ready, interruptions, timeouts;
} rill_native_reactor;
void rill_reactor_init(rill_native_reactor *r);
int rill_reactor_wait(rill_native_reactor *r, int max_fd, fd_set *readable,
                      fd_set *writable, fd_set *exceptional, unsigned timeout_ms);
#endif
