/*
 * Copyright 2017, Data61, CSIRO (ABN 41 687 119 230).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Child process for seL4 test runner.
 * Behavior depends on argc:
 *   - argc == 0: normal exit mode - run briefly then return (test 3.1)
 *   - argc == 1: argv[0] is endpoint cap, seL4_Call in loop (test 4/10)
 *   - argc == 2: argv[0] is endpoint cap, argv[1] is ipc port,
 *                seL4_CallBoost in loop (test 9/14)
 *   - argc >= 3: forced kill mode - idle loop forever (test 3.2)
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include <sel4/sel4.h>

/* 龙芯 rdtime.d 读取稳定计数器 */
static inline uint64_t rdtime(void) {
    uint64_t time;
    register uint64_t tmp __asm__ ("r1");
    __asm__ volatile (
        "rdtime.d %0, %1 \n\t"
        : "=r"(time), "=r"(tmp)
    );
    return time;
}

int main(int argc, char **argv) {
    if (argc == 0) {
        /* Normal exit: do some work, then return */
        for (volatile int i = 0; i < 1000000; i++) {}
        return 0;
    } else if (argc == 1) {
        /* seL4_Call loop mode */
        seL4_CPtr ep = (seL4_CPtr) strtoul(argv[0], NULL, 10);

        while (1) {
            seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
            seL4_SetMR(0, 0x6161);
            seL4_Call(ep, tag);
        }
    } else if (argc == 2) {
        /* seL4_CallBoost mode: argv[0]=endpoint cap, argv[1]=ipc port */
        seL4_CPtr ep = (seL4_CPtr) strtoul(argv[0], NULL, 10);
        seL4_Word ipc_port = (seL4_Word) strtoul(argv[1], NULL, 10);

        /* 预热 */
        for (int i = 0; i < 5; i++) {
            seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
            seL4_SetMR(0, 0x6161);
            seL4_Call(ep, tag);
        }

        /* 测试: 5轮 CallBoost */
        uint64_t t0 = rdtime();
        for (int i = 0; i < 5; i++) {
            seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
            seL4_SetMR(0, 0x6161);
            seL4_Call(ep, tag);
        }
        uint64_t t1 = rdtime();
        printf("任务切换5轮完成, 平均=%lu 周期/轮\n",
               (unsigned long)((t1 - t0) / 5));

        /* 持续调用, 让父进程继续测试 */
        while (1) {
            seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
            seL4_SetMR(0, 0x6161);
            seL4_Call(ep, tag);
        }
    } else if (argc == 3) {
        /* forced kill mode: idle loop forever */
        while (1) {}
    } else if (argc == 4) {
        seL4_CPtr ep = (seL4_CPtr) strtoul(argv[0], NULL, 10);
        seL4_Word ipc_key = (seL4_Word) strtoul(argv[1], NULL, 10);
        seL4_Word common_key = (seL4_Word) strtoul(argv[2], NULL, 10);
        seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 1);
        seL4_SetMR(0, 0x6161);
        seL4_CallBoost(ep, tag, ipc_key ^ common_key);
    }

    while (1) {}
    return 0;
}
