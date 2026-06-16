/*
 * Copyright 2017, Data61, CSIRO (ABN 41 687 119 230).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Child process for seL4 test runner.
 * Behavior depends on argc:
 *   - argc == 0: normal exit mode - run briefly then stop (test 3.1)
 *   - argc == 1: argv[0] is endpoint cap, seL4_Call to block (test 4)
 *   - argc >= 2: forced kill mode - idle loop forever, wait for parent to kill (test 3.2)
 *
 * Note: seL4 has no process exit mechanism. "Normal exit" means the task
 * suspends itself via TCB_Suspend on its own cap. "Forced kill" means
 * the parent will suspend and destroy the process externally.
 */

#include <stdio.h>
#include <stdlib.h>

#include <sel4/sel4.h>

int main(int argc, char **argv) {
    if (argc == 0) {
        /* Normal exit: do some work, then return */
        printf("app: normal mode, running briefly...\n");
        for (volatile int i = 0; i < 1000000; i++) {}
        printf("app: work done, returning\n");
        return 0;
    } else if (argc == 1) {
        /* IPC block mode: seL4_Call on endpoint */
        seL4_CPtr ep = (seL4_CPtr) strtoul(argv[0], NULL, 10);
        printf("app: calling endpoint cap=0x%lx, will block\n", (unsigned long)ep);

        seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
        seL4_SetMR(0, 0x6161);
        seL4_Call(ep, tag);

        printf("app: got reply, entering idle\n");
    } else {
        /* Forced kill mode: idle loop forever */
        printf("app: forced-kill mode, looping forever...\n");
    }

    while (1) {}

    return 0;
}
