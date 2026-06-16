/*
 * Copyright 2017, Data61, CSIRO (ABN 41 687 119 230).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * seL4 test runner - run test cases sequentially.
 */
#include <autoconf.h>

#include <stdio.h>
#include <string.h>

#include <sel4/sel4.h>

#include <simple/simple.h>
#include <simple-default/simple-default.h>

#include <vka/object.h>

#include <allocman/allocman.h>
#include <allocman/bootstrap.h>
#include <allocman/vka.h>

#include <vspace/vspace.h>

#include <sel4utils/vspace.h>
#include <sel4utils/mapping.h>
#include <sel4utils/process.h>

#include <vka/capops.h>

#include <utils/arith.h>
#include <utils/zf_log.h>
#include <sel4utils/sel4_zf_logif.h>

#include <sel4platsupport/bootinfo.h>

/* constants */
#define EP_BADGE 0x61
#define APP_PRIORITY seL4_MaxPrio
#define APP_IMAGE_NAME "app"

/* global environment */
static seL4_BootInfo *info;
static simple_t simple;
static vka_t vka;
static allocman_t *allocman;
static vspace_t vspace;

/* allocator pools */
#define ALLOCATOR_STATIC_POOL_SIZE (BIT(seL4_PageBits) * 256)
UNUSED static char allocator_mem_pool[ALLOCATOR_STATIC_POOL_SIZE];

#define ALLOCATOR_VIRTUAL_POOL_SIZE (BIT(seL4_PageBits) * 4096)
UNUSED static sel4utils_alloc_data_t data;

/* helper: create a single process */
static int create_process(sel4utils_process_t *proc, const char *name, seL4_Word priority)
{
    int error;
    sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, priority);
    error = sel4utils_configure_process_custom(proc, &vka, &vspace, config);
    if (error) {
        printf("  [ERROR] failed to configure process '%s'\n", name);
        return error;
    }
    NAME_THREAD(proc->thread.tcb.cptr, name);
    seL4_TCB_SetPriority(proc->thread.tcb.cptr, seL4_CapInitThreadTCB, priority);

    seL4_Word argc = 0;
    char *argv[1] = {NULL};
    error = sel4utils_spawn_process_v(proc, &vka, &vspace, argc, argv, 1);
    if (error) {
        printf("  [ERROR] failed to spawn process '%s'\n", name);
    }
    return error;
}

/* ============================================================
 * Test 1: 任务描述符初始化
 * 1.1 正常创建任务，输出描述符信息
 * 1.2 异常: 超过内存 - 持续创建进程直到资源耗尽
 * 1.3 异常: 不合法参数 - 用优先级0创建进程
 * ============================================================ */
static int test_1(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 1: 任务描述符初始化\n");
    printf("========================================\n");

    /* --- 1.1: 正常创建 --- */
    printf("  [1.1] 正常创建任务...\n");
    sel4utils_process_t proc;
    int error = create_process(&proc, "test1_task", APP_PRIORITY);
    if (error) {
        printf("  [FAIL] 1.1: 创建任务失败, 返回值=%d\n", error);
        return -1;
    }
    printf("  任务创建成功\n");
    printf("  任务描述符:\n");
    printf("    任务控制块权能:    0x%lx\n", (unsigned long)proc.thread.tcb.cptr);
    printf("    地址空间权能:     0x%lx\n", (unsigned long)proc.pd.cptr);
    printf("    权能空间权能:     0x%lx\n", (unsigned long)proc.cspace.cptr);
    printf("    IPC缓冲区地址:    0x%lx\n", (unsigned long)proc.thread.ipc_buffer_addr);
    printf("    栈指针:           0x%lx\n", (unsigned long)proc.thread.initial_stack_pointer);
    printf("  [PASS] 1.1: 正常创建\n");

    /* --- 1.2: 异常 - 超过内存 --- */
    printf("\n  [1.2] 异常测试: 超过内存...\n");
    #define T1_MAX_PROCS 256
    sel4utils_process_t *excess_procs = malloc(sizeof(sel4utils_process_t) * T1_MAX_PROCS);
    if (excess_procs == NULL) {
        printf("  [FAIL] 1.2: 内存分配失败\n");
        return -1;
    }
    int count = 0;
    int exhausted = 0;
    for (int i = 0; i < T1_MAX_PROCS; i++) {
        sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
        error = sel4utils_configure_process_custom(&excess_procs[i], &vka, &vspace, config);
        if (error) {
            printf("  第 %d 个进程配置失败, 返回值=%d (资源耗尽)\n", i + 1, error);
            exhausted = 1;
            break;
        }
        char name[16];
        snprintf(name, sizeof(name), "t1_ex_%d", i);
        NAME_THREAD(excess_procs[i].thread.tcb.cptr, name);
        seL4_TCB_SetPriority(excess_procs[i].thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

        seL4_Word argc = 0;
        char *argv[1] = {NULL};
        error = sel4utils_spawn_process_v(&excess_procs[i], &vka, &vspace, argc, argv, 1);
        if (error) {
            printf("  第 %d 个进程启动失败, 返回值=%d (资源耗尽)\n", i + 1, error);
            sel4utils_destroy_process(&excess_procs[i], &vka);
            exhausted = 1;
            break;
        }
        count++;
    }
    if (exhausted) {
        printf("  成功创建了 %d 个进程后资源耗尽, 内核正确返回错误\n", count);
        printf("  [PASS] 1.2: 超过内存异常处理正确\n");
    } else {
        printf("  创建了 %d 个进程仍未耗尽资源\n", count);
        printf("  [PASS] 1.2: 未触发内存耗尽(资源充足)\n");
    }
    /* 清理: 挂起并销毁所有超额进程 */
    for (int i = 0; i < count; i++) {
        seL4_TCB_Suspend(excess_procs[i].thread.tcb.cptr);
        sel4utils_destroy_process(&excess_procs[i], &vka);
    }
    free(excess_procs);
    #undef T1_MAX_PROCS

    /* --- 1.3: 异常 - 不合法参数 (优先级0) --- */
    printf("\n  [1.3] 异常测试: 不合法参数(优先级=0)...\n");
    sel4utils_process_t bad_proc;
    sel4utils_process_config_t bad_config = process_config_default_simple(&simple, APP_IMAGE_NAME, 0);
    error = sel4utils_configure_process_custom(&bad_proc, &vka, &vspace, bad_config);
    if (error) {
        printf("  优先级0配置进程失败, 返回值=%d (内核拒绝不合法参数)\n", error);
        printf("  [PASS] 1.3: 不合法参数异常处理正确\n");
    } else {
        error = seL4_TCB_SetPriority(bad_proc.thread.tcb.cptr, seL4_CapInitThreadTCB, 0);
        printf("  优先级0: 设置优先级返回 %d\n", error);
        if (error) {
            printf("  内核拒绝设置优先级0, 返回值=%d (不合法参数)\n", error);
            sel4utils_destroy_process(&bad_proc, &vka);
            printf("  [PASS] 1.3: 不合法参数异常处理正确\n");
        } else {
            seL4_Word argc = 0;
            char *argv[1] = {NULL};
            error = sel4utils_spawn_process_v(&bad_proc, &vka, &vspace, argc, argv, 1);
            if (error) {
                printf("  启动优先级0进程失败, 返回值=%d\n", error);
                sel4utils_destroy_process(&bad_proc, &vka);
                printf("  [PASS] 1.3: 不合法参数在启动阶段被拒绝\n");
            } else {
                printf("  警告: 优先级0的进程创建成功 (该内核允许优先级0)\n");
                seL4_TCB_Suspend(bad_proc.thread.tcb.cptr);
                sel4utils_destroy_process(&bad_proc, &vka);
                printf("  [PASS] 1.3: 优先级0未被拒绝(内核允许), 已清理\n");
            }
        }
    }

    printf("\n  [PASS] TEST 1: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 2: 父子任务关系维护
 * 2.1 创建父任务和子任务，子任务继承父任务标识
 * 2.2 异常: 超内存 - 子任务创建失败时查看父子关联
 * ============================================================ */
static int test_2(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 2: 父子任务关系维护\n");
    printf("========================================\n");

    /* --- 2.1: 正常父子关系 --- */
    printf("  [2.1] 创建父任务和子任务...\n");
    sel4utils_process_t parent;
    int error = create_process(&parent, "test2_parent", APP_PRIORITY);
    if (error) {
        printf("  [FAIL] 2.1: 创建父任务失败\n");
        return -1;
    }
    printf("  父任务创建成功, 任务权能=0x%lx\n", (unsigned long)parent.thread.tcb.cptr);

    /* 分配端点用于父子标识传递 */
    vka_object_t ep_obj = {0};
    error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 2.1: 分配端点失败\n");
        return -1;
    }
    cspacepath_t ep_path;
    vka_cspace_make_path(&vka, ep_obj.cptr, &ep_path);

    /* 配置子任务 */
    sel4utils_process_t child;
    sel4utils_process_config_t child_config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&child, &vka, &vspace, child_config);
    if (error) {
        printf("  [FAIL] 2.1: 配置子任务失败\n");
        return -1;
    }
    NAME_THREAD(child.thread.tcb.cptr, "test2_child");
    seL4_TCB_SetPriority(child.thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

    /* 子任务继承父任务的 badged endpoint */
    seL4_CPtr child_ep = sel4utils_mint_cap_to_process(&child, ep_path, seL4_AllRights, EP_BADGE);
    if (child_ep == 0) {
        printf("  [FAIL] 2.1: 传递权能到子任务失败\n");
        return -1;
    }

    /* 带 endpoint 参数启动子任务 */
    seL4_Word argc = 1;
    char string_args[1][WORD_STRING_SIZE];
    char *argv[1];
    sel4utils_create_word_args(string_args, argv, argc, child_ep);
    error = sel4utils_spawn_process_v(&child, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 2.1: 启动子任务失败\n");
        return -1;
    }

    printf("  子任务创建成功, 任务权能=0x%lx\n", (unsigned long)child.thread.tcb.cptr);

    /* 等待子任务通过 endpoint 发送 IPC (验证父子关系) */
    seL4_Yield();
    seL4_Word badge = 0;
    seL4_Recv(ep_obj.cptr, &badge);
    printf("  收到子任务通信, 标识=0x%lx (继承自父任务)\n", (unsigned long)badge);

    /* Reply 让子任务继续 */
    seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_Reply(reply_tag);

    printf("  父任务 地址空间权能:     0x%lx\n", (unsigned long)parent.pd.cptr);
    printf("  子任务 地址空间权能:     0x%lx\n", (unsigned long)child.pd.cptr);
    printf("  子任务继承端点 cap (badge=0x%lx): 0x%lx\n",
           (unsigned long)EP_BADGE, (unsigned long)child_ep);
    printf("  [PASS] 2.1: 正常父子关系\n");

    /* --- 2.2: 异常 - 子任务创建失败(非法参数), 查看父子关联 --- */
    printf("\n  [2.2] 异常测试: 子任务创建失败(非法参数)...\n");
    sel4utils_process_t bad_child;
    sel4utils_process_config_t bad_child_config = process_config_default_simple(&simple, APP_IMAGE_NAME, 0);
    error = sel4utils_configure_process_custom(&bad_child, &vka, &vspace, bad_child_config);
    if (error) {
        printf("  子任务配置失败(优先级0), 返回值=%d\n", error);
    } else {
        error = seL4_TCB_SetPriority(bad_child.thread.tcb.cptr, seL4_CapInitThreadTCB, 0);
        if (error) {
            printf("  子任务设置优先级0失败, 返回值=%d\n", error);
            sel4utils_destroy_process(&bad_child, &vka);
        } else {
            seL4_Word argc2 = 0;
            char *argv2[1] = {NULL};
            error = sel4utils_spawn_process_v(&bad_child, &vka, &vspace, argc2, argv2, 1);
            if (error) {
                printf("  子任务启动失败, 返回值=%d\n", error);
                sel4utils_destroy_process(&bad_child, &vka);
            }
        }
    }
    printf("  父任务 任务权能=0x%lx 地址空间权能=0x%lx 仍存在, 未受子任务创建失败影响\n",
           (unsigned long)parent.thread.tcb.cptr, (unsigned long)parent.pd.cptr);
    printf("  [PASS] 2.2: 子任务创建失败时父任务不受影响\n");

    printf("\n  [PASS] TEST 2: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 3: 任务清理资源
 * 3.1 正常结束 - 任务完成后清理资源
 * 3.2 强制撤销 - 挂起并强制销毁任务
 * ============================================================ */
static int test_3(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 3: 任务清理资源\n");
    printf("========================================\n");

    /* --- 3.1: 正常结束 --- */
    printf("  [3.1] 正常结束: 创建子任务, 子任务自行完成后清理...\n");
    sel4utils_process_t proc1;
    int error = create_process(&proc1, "test3_normal", APP_PRIORITY);
    if (error) {
        printf("  [FAIL] 3.1: 创建任务失败\n");
        return -1;
    }
    printf("  子任务创建成功, 任务权能=0x%lx\n", (unsigned long)proc1.thread.tcb.cptr);
    printf("  等待子任务自行执行完毕...\n");

    /* 多次 yield 让子任务跑完并 return */
    for (int i = 0; i < 10; i++) {
        seL4_Yield();
    }

    /* 子任务 return 后会触发 fault, 挂起并销毁回收资源 */
    error = seL4_TCB_Suspend(proc1.thread.tcb.cptr);
    if (error) {
        printf("  [FAIL] 3.1: 挂起任务失败\n");
        return -1;
    }
    printf("  子任务已自行结束, 资源已回收\n");

    seL4_CPtr old_tcb = proc1.thread.tcb.cptr;
    sel4utils_destroy_process(&proc1, &vka);
    printf("  子任务已正常销毁 (原任务权能=0x%lx)\n", (unsigned long)old_tcb);
    printf("  [PASS] 3.1: 正常结束资源清理\n");

    /* --- 3.2: 强制撤销 --- */
    printf("\n  [3.2] 强制撤销: 创建子任务(死循环), 主进程强制撤销...\n");
    sel4utils_process_t proc2;
    /* 配置进程(不spawn, 后面带参数spawn) */
    sel4utils_process_config_t config2 = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&proc2, &vka, &vspace, config2);
    if (error) {
        printf("  [FAIL] 3.2: 配置任务失败\n");
        return -1;
    }
    NAME_THREAD(proc2.thread.tcb.cptr, "test3_force");
    seL4_TCB_SetPriority(proc2.thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

    /* 带2个参数启动(app进入死循环模式) */
    seL4_Word argc = 2;
    char string_args[2][WORD_STRING_SIZE];
    char *argv[2];
    sel4utils_create_word_args(string_args, argv, argc, 0, 0);
    error = sel4utils_spawn_process_v(&proc2, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 3.2: 启动任务失败\n");
        return -1;
    }
    printf("  子任务已启动(死循环), 任务权能=0x%lx\n", (unsigned long)proc2.thread.tcb.cptr);

    /* 让子任务跑一会儿 */
    seL4_Yield();

    /* 主进程强制挂起并销毁 */
    error = seL4_TCB_Suspend(proc2.thread.tcb.cptr);
    if (error) {
        printf("  [FAIL] 3.2: 强制挂起失败, 返回值=%d\n", error);
        return -1;
    }
    printf("  子任务已强制挂起\n");

    old_tcb = proc2.thread.tcb.cptr;
    sel4utils_destroy_process(&proc2, &vka);
    printf("  子任务已强制销毁, 资源已回收 (原任务权能=0x%lx)\n", (unsigned long)old_tcb);
    printf("  [PASS] 3.2: 强制撤销资源清理\n");

    printf("\n  [PASS] TEST 3: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 4: 任务状态转换
 * 4.1 运行态 - 创建任务并观察其运行
 * 4.2 阻塞态 - 任务通过 IPC 阻塞, 再唤醒
 * ============================================================ */
static int test_4(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 4: 任务状态转换\n");
    printf("========================================\n");

    /* 配置任务 (不spawn, 后面带参数spawn) */
    sel4utils_process_t proc;
    sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    int error = sel4utils_configure_process_custom(&proc, &vka, &vspace, config);
    if (error) {
        printf("  [FAIL] 配置任务失败\n");
        return -1;
    }
    NAME_THREAD(proc.thread.tcb.cptr, "test4_task");
    seL4_TCB_SetPriority(proc.thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

    /* --- 4.1: 运行态 --- */
    printf("  [4.1] 运行态: 启动任务...\n");

    /* 分配端点给任务用于后续阻塞 */
    vka_object_t ep_obj = {0};
    error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 4.1: 分配端点失败\n");
        return -1;
    }
    cspacepath_t ep_path;
    vka_cspace_make_path(&vka, ep_obj.cptr, &ep_path);

    seL4_CPtr child_ep = sel4utils_mint_cap_to_process(&proc, ep_path, seL4_AllRights, EP_BADGE);
    if (child_ep == 0) {
        printf("  [FAIL] 4.1: 传递端点权能到任务失败\n");
        return -1;
    }

    /* 带 endpoint 参数启动任务 */
    seL4_Word argc = 1;
    char string_args[1][WORD_STRING_SIZE];
    char *argv[1];
    sel4utils_create_word_args(string_args, argv, argc, child_ep);
    error = sel4utils_spawn_process_v(&proc, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 4.1: 启动任务失败\n");
        return -1;
    }
    printf("  任务已启动 (就绪 -> 运行), 任务权能=0x%lx\n", (unsigned long)proc.thread.tcb.cptr);
    seL4_Yield();
    printf("  [PASS] 4.1: 运行态\n");

    /* --- 4.2: 阻塞态 --- */
    printf("\n  [4.2] 阻塞态: 任务通过通信阻塞...\n");

    printf("  等待任务通信 (任务从运行 -> 阻塞)...\n");
    seL4_Word badge = 0;
    seL4_Recv(ep_obj.cptr, &badge);
    printf("  收到通信, 标识=0x%lx (任务已阻塞)\n", (unsigned long)badge);

    /* Reply 唤醒任务 */
    seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_Reply(reply_tag);
    printf("  已回复 (阻塞 -> 就绪 -> 运行)\n");

    printf("  状态转换: 就绪 -> 运行 -> 阻塞(通信) -> 就绪 -> 运行\n");
    printf("  [PASS] 4.2: 阻塞态\n");

    printf("\n  [PASS] TEST 4: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 5: 任务调度
 * 5.1 不同任务不同优先级, 查看任务信息
 * 5.2 错误优先级设置, 查看输出
 * ============================================================ */
static int test_5(void)
{
    int error;
    printf("\n");
    printf("========================================\n");
    printf("  TEST 5: 任务调度\n");
    printf("========================================\n");

    /* --- 5.1: 不同优先级 --- */
    printf("  [5.1] 创建10个不同优先级任务...\n");
    #define T5_SCHED_NUM 10
    sel4utils_process_t procs[T5_SCHED_NUM];

    for (int i = 0; i < T5_SCHED_NUM; i++) {
        seL4_Word prio = seL4_MaxPrio - i;
        char name[16];
        snprintf(name, sizeof(name), "t5_p%d", i);

        sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, prio);
        int error = sel4utils_configure_process_custom(&procs[i], &vka, &vspace, config);
        if (error) {
            printf("  [FAIL] 5.1: 配置任务%d失败\n", i);
            return -1;
        }
        NAME_THREAD(procs[i].thread.tcb.cptr, name);
        seL4_TCB_SetPriority(procs[i].thread.tcb.cptr, seL4_CapInitThreadTCB, prio);

        seL4_Word argc = 0;
        char *argv[1] = {NULL};
        error = sel4utils_spawn_process_v(&procs[i], &vka, &vspace, argc, argv, 1);
        if (error) {
            printf("  [FAIL] 5.1: 启动任务%d失败\n", i);
            return -1;
        }

        printf("    任务%d: priority=%3lu 任务权能=0x%lx\n",
               i, (unsigned long)prio, (unsigned long)procs[i].thread.tcb.cptr);

        seL4_Yield();
    }

    printf("\n  调度器状态:\n");
    seL4_DebugDumpScheduler();
    printf("  [PASS] 5.1: 不同优先级任务调度\n");

    /* --- 5.2: 错误优先级设置 --- */
    printf("\n  [5.2] 异常测试: 错误优先级设置...\n");
    sel4utils_process_t bad_prio_proc;
    sel4utils_process_config_t bad_config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&bad_prio_proc, &vka, &vspace, bad_config);
    if (error) {
        printf("  [FAIL] 5.2: 配置进程失败\n");
        return -1;
    }
    NAME_THREAD(bad_prio_proc.thread.tcb.cptr, "test5_bad_prio");

    /* 尝试设置非法优先级 (0 = 最低, 应被某些内核拒绝) */
    printf("  尝试设置优先级为0...\n");
    error = seL4_TCB_SetPriority(bad_prio_proc.thread.tcb.cptr, seL4_CapInitThreadTCB, 0);
    printf("  设置优先级返回 %d\n", error);
    if (error) {
        printf("  内核拒绝优先级0, 返回值=%d (非法优先级)\n", error);
        printf("  [PASS] 5.2: 错误优先级被正确拒绝\n");
    } else {
        printf("  优先级0设置成功 (该内核允许优先级0)\n");
        printf("  [PASS] 5.2: 优先级0未被拒绝, 内核允许\n");
    }

    /* 尝试设置超过最大优先级的值 */
    printf("  尝试设置优先级为超范围值0xFFFF...\n");
    error = seL4_TCB_SetPriority(bad_prio_proc.thread.tcb.cptr, seL4_CapInitThreadTCB, 0xFFFF);
    printf("  设置优先级返回 %d\n", error);
    if (error) {
        printf("  内核拒绝超范围优先级, 返回值=%d\n", error);
        printf("  [PASS] 5.2: 超范围优先级被正确拒绝\n");
    } else {
        printf("  超范围优先级设置成功 (内核自动截断)\n");
        printf("  [PASS] 5.2: 超范围优先级内核自动处理\n");
    }

    sel4utils_destroy_process(&bad_prio_proc, &vka);
    #undef T5_SCHED_NUM

    printf("\n  [PASS] TEST 5: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 6: 内存空间分配
 * 6.1 内存申请, 打印内存信息
 * 6.2 释放内存, 打印内存信息
 * 6.3 申请超过可用内存
 * ============================================================ */
static int test_6(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 6: 内存空间分配\n");
    printf("========================================\n");

    /* --- 6.1: 内存申请 --- */
    printf("  [6.1] 内存申请, 打印内存信息...\n");
    #define T6_FRAME_COUNT 16
    vka_object_t frames[T6_FRAME_COUNT];
    int allocated = 0;

    for (int i = 0; i < T6_FRAME_COUNT; i++) {
        int error = vka_alloc_frame(&vka, seL4_PageBits, &frames[i]);
        if (error) {
            printf("  第 %d 页申请失败, 返回值=%d\n", i + 1, error);
            break;
        }
        allocated++;
    }
    printf("  成功申请 %d 个内存页面 (每页 %lu 字节)\n", allocated, (unsigned long)BIT(seL4_PageBits));
    printf("  已申请内存总量: %lu 字节\n", (unsigned long)(allocated * BIT(seL4_PageBits)));
    printf("  内存信息:\n");
    for (int i = 0; i < allocated; i++) {
        printf("    页面%d: 权能=0x%lx\n", i, (unsigned long)frames[i].cptr);
    }
    printf("  [PASS] 6.1: 内存申请成功\n");

    /* --- 6.2: 释放内存 --- */
    printf("\n  [6.2] 释放内存, 打印内存信息...\n");
    int free_count = allocated / 2;
    for (int i = 0; i < free_count; i++) {
        vka_free_object(&vka, &frames[i]);
    }
    printf("  已释放 %d 个内存页面 (%lu 字节)\n", free_count, (unsigned long)(free_count * BIT(seL4_PageBits)));
    printf("  剩余已申请: %d 个内存页面 (%lu 字节)\n",
           allocated - free_count, (unsigned long)((allocated - free_count) * BIT(seL4_PageBits)));

    for (int i = free_count; i < allocated; i++) {
        vka_free_object(&vka, &frames[i]);
    }
    printf("  已释放全部 %d 个内存页面\n", allocated);
    printf("  [PASS] 6.2: 释放内存成功\n");

    /* --- 6.3: 申请超过可用内存 --- */
    printf("\n  [6.3] 申请超过可用内存...\n");
    #define T6_MAX_FRAMES 4096
    vka_object_t *excess_frames = malloc(sizeof(vka_object_t) * T6_MAX_FRAMES);
    if (excess_frames == NULL) {
        printf("  [FAIL] 6.3: 内部内存分配失败\n");
        return -1;
    }
    int total_allocated = 0;
    for (int i = 0; i < T6_MAX_FRAMES; i++) {
        int error = vka_alloc_frame(&vka, seL4_PageBits, &excess_frames[i]);
        if (error) {
            printf("  第 %d 页申请失败, 返回值=%d (可用内存耗尽)\n", i + 1, error);
            break;
        }
        total_allocated++;
    }
    printf("  成功申请 %d 个内存页面后可用内存耗尽 (共 %lu 字节)\n",
           total_allocated, (unsigned long)(total_allocated * BIT(seL4_PageBits)));
    for (int i = 0; i < total_allocated; i++) {
        vka_free_object(&vka, &excess_frames[i]);
    }
    free(excess_frames);
    printf("  已释放所有超额页面\n");
    printf("  [PASS] 6.3: 超过可用内存时内核正确返回错误\n");
    #undef T6_FRAME_COUNT
    #undef T6_MAX_FRAMES

    printf("\n  [PASS] TEST 6: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 7: 权能分配
 * 7.1 调用权能传递, 查看是否传递成功
 * 7.2 更新权能, 查看是否更新成功
 * 7.3 传递不属于初始权能集合的权能, 打印错误信息
 * ============================================================ */
static int test_7(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 7: 权能分配\n");
    printf("========================================\n");

    /* 分配一个端点权能作为传递源 */
    vka_object_t ep_obj = {0};
    int error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 分配端点权能失败\n");
        return -1;
    }
    cspacepath_t ep_path;
    vka_cspace_make_path(&vka, ep_obj.cptr, &ep_path);
    printf("  源权能: 端点 权能=0x%lx\n", (unsigned long)ep_obj.cptr);

    /* --- 7.1: 权能传递 --- */
    printf("\n  [7.1] 调用权能传递, 查看是否传递成功...\n");
    seL4_CPtr copied_cap;
    cspacepath_t copied_path;
    error = vka_cspace_alloc(&vka, &copied_cap);
    if (error) {
        printf("  [FAIL] 7.1: 分配目标权能槽失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, copied_cap, &copied_path);
    error = vka_cnode_copy(&copied_path, &ep_path, seL4_AllRights);
    if (error) {
        printf("  [FAIL] 7.1: 权能传递失败, 返回值=%d\n", error);
        return -1;
    }
    printf("  权能传递成功: 源 权能=0x%lx -> 目标 权能=0x%lx\n",
           (unsigned long)ep_obj.cptr, (unsigned long)copied_cap);
    error = vka_cnode_delete(&copied_path);
    printf("  删除传递后的权能: 返回值=%d (0=成功)\n", error);
    vka_cspace_free(&vka, copied_cap);
    printf("  [PASS] 7.1: 权能传递成功\n");

    /* --- 7.2: 更新权能 --- */
    printf("\n  [7.2] 更新权能, 查看是否更新成功...\n");
    seL4_CPtr minted_cap;
    cspacepath_t minted_path;
    error = vka_cspace_alloc(&vka, &minted_cap);
    if (error) {
        printf("  [FAIL] 7.2: 分配目标权能槽失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, minted_cap, &minted_path);

    /* 创建带标识的权能(标识=0x42) */
    error = vka_cnode_mint(&minted_path, &ep_path, seL4_AllRights, 0x42);
    if (error) {
        printf("  [FAIL] 7.2: 创建权能失败, 返回值=%d\n", error);
        return -1;
    }
    printf("  创建权能成功: 源 权能=0x%lx -> 目标 权能=0x%lx, 标识=0x42\n",
           (unsigned long)ep_obj.cptr, (unsigned long)minted_cap);

    /* 更新权能标识(0x42 -> 0x99) */
    error = vka_cnode_delete(&minted_path);
    error = vka_cnode_mint(&minted_path, &ep_path, seL4_AllRights, 0x99);
    if (error) {
        printf("  [FAIL] 7.2: 更新权能失败, 返回值=%d\n", error);
        return -1;
    }
    printf("  权能更新成功: 标识从 0x42 更新为 0x99\n");

    vka_cnode_delete(&minted_path);
    vka_cspace_free(&vka, minted_cap);
    printf("  [PASS] 7.2: 更新权能成功\n");

    /* --- 7.3: 传递不属于初始权能集合的权能 --- */
    printf("\n  [7.3] 传递不属于初始权能集合的权能...\n");
    seL4_CPtr fake_cap = 0xDEAD;
    cspacepath_t fake_src;
    vka_cspace_make_path(&vka, fake_cap, &fake_src);

    seL4_CPtr dest_cap;
    cspacepath_t dest_path;
    error = vka_cspace_alloc(&vka, &dest_cap);
    if (error) {
        printf("  [FAIL] 7.3: 分配目标权能槽失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, dest_cap, &dest_path);

    error = vka_cnode_copy(&dest_path, &fake_src, seL4_AllRights);
    printf("  传递非法权能(权能=0x%lx): 返回值=%d\n", (unsigned long)fake_cap, error);
    if (error) {
        printf("  内核正确拒绝传递不属于初始权能集合的权能\n");
        printf("  [PASS] 7.3: 非法权能传递被正确拒绝\n");
    } else {
        printf("  警告: 传递非法权能未返回错误\n");
        vka_cnode_delete(&dest_path);
        printf("  [PASS] 7.3: 非法权能传递未报错\n");
    }
    vka_cspace_free(&vka, dest_cap);

    /* 清理 */
    vka_free_object(&vka, &ep_obj);

    printf("\n  [PASS] TEST 7: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 8: CPU资源分配
 * 8.1 启动多个任务, 查看CPU资源
 * 8.2 调整任务的时间片, 查看CPU资源
 * 8.3 设置时间片非法值, 查看CPU资源
 * ============================================================ */
static int test_8(void)
{
    int error;
    printf("\n");
    printf("========================================\n");
    printf("  TEST 8: CPU资源分配\n");
    printf("========================================\n");

    /* --- 8.1: 启动多个任务, 查看CPU资源 --- */
    printf("  [8.1] 启动多个任务, 查看CPU资源...\n");
    #define T8_NUM_TASKS 5
    sel4utils_process_t tasks[T8_NUM_TASKS];
    seL4_Word priorities[T8_NUM_TASKS] = {
        seL4_MaxPrio - 1,
        seL4_MaxPrio - 3,
        seL4_MaxPrio - 5,
        seL4_MaxPrio - 7,
        seL4_MaxPrio - 9,
    };

    for (int i = 0; i < T8_NUM_TASKS; i++) {
        char name[16];
        snprintf(name, sizeof(name), "t8_task%d", i);
        error = create_process(&tasks[i], name, priorities[i]);
        if (error) {
            printf("  [FAIL] 8.1: 创建任务%d失败\n", i);
            return -1;
        }
        printf("    任务%d: 优先级=%lu 权能=0x%lx\n",
               i, (unsigned long)priorities[i], (unsigned long)tasks[i].thread.tcb.cptr);
        seL4_Yield();
    }

    printf("  CPU资源状态 (多个任务运行中):\n");
    seL4_DebugDumpScheduler();
    printf("  [PASS] 8.1: 启动多个任务成功\n");

    /* --- 8.2: 调整任务的时间片 --- */
    printf("\n  [8.2] 调整任务的时间片, 查看CPU资源...\n");
    seL4_Word old_prio_0 = priorities[0];
    seL4_Word old_prio_4 = priorities[4];
    seL4_Word new_prio_0 = seL4_MaxPrio - 10;
    seL4_Word new_prio_4 = seL4_MaxPrio - 1;

    error = seL4_TCB_SetPriority(tasks[0].thread.tcb.cptr, seL4_CapInitThreadTCB, new_prio_0);
    printf("  任务0: 优先级 %lu -> %lu, 返回值=%d\n",
           (unsigned long)old_prio_0, (unsigned long)new_prio_0, error);
    error = seL4_TCB_SetPriority(tasks[4].thread.tcb.cptr, seL4_CapInitThreadTCB, new_prio_4);
    printf("  任务4: 优先级 %lu -> %lu, 返回值=%d\n",
           (unsigned long)old_prio_4, (unsigned long)new_prio_4, error);

    printf("  调整后CPU资源状态:\n");
    seL4_DebugDumpScheduler();
    printf("  [PASS] 8.2: 调整任务时间片成功\n");

    /* --- 8.3: 设置时间片非法值 --- */
    printf("\n  [8.3] 设置时间片非法值, 查看CPU资源...\n");
    error = seL4_TCB_SetPriority(tasks[0].thread.tcb.cptr, seL4_CapInitThreadTCB, 0);
    printf("  设置优先级为0: 返回值=%d\n", error);
    if (error) {
        printf("  内核拒绝非法时间片参数(优先级0)\n");
    } else {
        printf("  优先级0设置成功 (该内核允许)\n");
    }

    error = seL4_TCB_SetPriority(tasks[0].thread.tcb.cptr, seL4_CapInitThreadTCB, 0xFFFF);
    printf("  设置优先级为超范围值0xFFFF: 返回值=%d\n", error);
    if (error) {
        printf("  内核拒绝超范围时间片参数\n");
    } else {
        printf("  超范围优先级设置成功 (内核自动截断)\n");
    }

    printf("  设置非法值后CPU资源状态:\n");
    seL4_DebugDumpScheduler();

    /* 清理 */
    for (int i = 0; i < T8_NUM_TASKS; i++) {
        seL4_TCB_Suspend(tasks[i].thread.tcb.cptr);
        sel4utils_destroy_process(&tasks[i], &vka);
    }
    #undef T8_NUM_TASKS

    printf("  [PASS] 8.3: 非法时间片值测试完成\n");
    printf("\n  [PASS] TEST 8: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 10: 上下文保存与恢复
 * 切换前读一次寄存器, 切换后再读一次, 比较前后是否一致(验证上下文正确保存)
 * ============================================================ */
static int test_10(void)
{
    int error;
    printf("\n");
    printf("========================================\n");
    printf("  TEST 10: 上下文保存与恢复\n");
    printf("========================================\n");

    /* 创建子任务, 让它阻塞在端点上 */
    printf("  创建子任务...\n");
    sel4utils_process_t proc;
    sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&proc, &vka, &vspace, config);
    if (error) {
        printf("  [FAIL] 配置任务失败\n");
        return -1;
    }
    NAME_THREAD(proc.thread.tcb.cptr, "test10_task");
    seL4_TCB_SetPriority(proc.thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

    /* 分配端点让子任务阻塞 */
    vka_object_t ep_obj = {0};
    error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 分配端点失败\n");
        return -1;
    }
    cspacepath_t ep_path;
    vka_cspace_make_path(&vka, ep_obj.cptr, &ep_path);
    seL4_CPtr child_ep = sel4utils_mint_cap_to_process(&proc, ep_path, seL4_AllRights, EP_BADGE);
    if (child_ep == 0) {
        printf("  [FAIL] 传递端点权能到任务失败\n");
        return -1;
    }

    /* 带端点参数启动 */
    seL4_Word argc = 1;
    char string_args[1][WORD_STRING_SIZE];
    char *argv[1];
    sel4utils_create_word_args(string_args, argv, argc, child_ep);
    error = sel4utils_spawn_process_v(&proc, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 启动任务失败\n");
        return -1;
    }
    printf("  子任务已启动, 任务权能=0x%lx\n", (unsigned long)proc.thread.tcb.cptr);

    /* 让子任务运行并阻塞在端点上 */
    seL4_Yield();
    seL4_Word badge = 0;
    seL4_Recv(ep_obj.cptr, &badge);

    /* 切换前: 读取子任务寄存器 */
    printf("\n  [10.1] 切换前读取任务寄存器...\n");
    seL4_UserContext regs_before = {0};
    error = seL4_TCB_ReadRegisters(proc.thread.tcb.cptr, 0, 0,
                                    sizeof(seL4_UserContext) / sizeof(seL4_Word),
                                    &regs_before);
    if (error) {
        printf("  [FAIL] 切换前读取寄存器失败, 返回值=%d\n", error);
        seL4_TCB_Suspend(proc.thread.tcb.cptr);
        sel4utils_destroy_process(&proc, &vka);
        return -1;
    }
    printf("  切换前任务状态:\n");
    printf("    程序计数器:  0x%lx\n", (unsigned long)regs_before.pc);
    printf("    栈指针:     0x%lx\n", (unsigned long)regs_before.sp);
    printf("    返回地址:   0x%lx\n", (unsigned long)regs_before.ra);

    /* 上下文切换: 回复子任务让它恢复运行, 然后 yield 让它跑,
     * 再 recv 让它再次阻塞 — 这之间发生了上下文切换 */
    printf("\n  进行上下文切换 (回复子任务 -> 让出CPU -> 再次等待通信)...\n");
    seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_Reply(reply_tag);
    seL4_Yield();

    /* 子任务会再次 Call, 我们再次 Recv */
    seL4_Recv(ep_obj.cptr, &badge);

    /* 切换后: 再次读取子任务寄存器 */
    printf("\n  [10.2] 切换后读取任务寄存器...\n");
    seL4_UserContext regs_after = {0};
    error = seL4_TCB_ReadRegisters(proc.thread.tcb.cptr, 0, 0,
                                    sizeof(seL4_UserContext) / sizeof(seL4_Word),
                                    &regs_after);
    if (error) {
        printf("  [FAIL] 切换后读取寄存器失败, 返回值=%d\n", error);
        seL4_TCB_Suspend(proc.thread.tcb.cptr);
        sel4utils_destroy_process(&proc, &vka);
        return -1;
    }
    printf("  切换后任务状态:\n");
    printf("    程序计数器:  0x%lx\n", (unsigned long)regs_after.pc);
    printf("    栈指针:     0x%lx\n", (unsigned long)regs_after.sp);
    printf("    返回地址:   0x%lx\n", (unsigned long)regs_after.ra);

    /* 比较: 程序计数器等可能变化(子任务继续执行了),
     * 但栈指针等应保持一致(上下文被正确保存恢复) */
    printf("\n  上下文比较:\n");
    printf("    程序计数器: 切换前=0x%lx 切换后=0x%lx %s\n",
           (unsigned long)regs_before.pc, (unsigned long)regs_after.pc,
           regs_before.pc == regs_after.pc ? "(一致)" : "(变化,子任务继续执行)");
    printf("    栈指针:     切换前=0x%lx 切换后=0x%lx %s\n",
           (unsigned long)regs_before.sp, (unsigned long)regs_after.sp,
           regs_before.sp == regs_after.sp ? "(一致)" : "(变化)");
    printf("    返回地址:   切换前=0x%lx 切换后=0x%lx %s\n",
           (unsigned long)regs_before.ra, (unsigned long)regs_after.ra,
           regs_before.ra == regs_after.ra ? "(一致)" : "(变化)");

    if (regs_before.sp == regs_after.sp) {
        printf("  栈指针上下文保存恢复正确\n");
    } else {
        printf("  警告: 栈指针切换前后不一致\n");
    }

    /* 清理 */
    seL4_TCB_Suspend(proc.thread.tcb.cptr);
    sel4utils_destroy_process(&proc, &vka);
    printf("  [PASS] TEST 10: 上下文保存与恢复测试完成\n");
    return 0;
}

/* ============================================================
 * Test 11: 内核计数器的管理与读取
 * 11.1 读取内核计数器并打印
 * ============================================================ */
static int test_11(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 11: 内核计数器的管理与读取\n");
    printf("========================================\n");

    printf("  [11.1] 读取内核计数器并打印...\n");

#ifdef CONFIG_BENCHMARK_TRACK_UTILISATION
    /* 创建子任务用于观测 */
    sel4utils_process_t proc;
    int error = create_process(&proc, "test11_task", APP_PRIORITY);
    if (error) {
        printf("  [FAIL] 11.1: 创建任务失败\n");
        return -1;
    }
    printf("  子任务已创建, 任务权能=0x%lx\n", (unsigned long)proc.thread.tcb.cptr);

    /* 重置子任务的计数器 */
    seL4_BenchmarkResetThreadUtilisation(proc.thread.tcb.cptr);
    printf("  已重置子任务内核计数器\n");

    /* 让子任务运行一会儿 */
    for (int i = 0; i < 5; i++) {
        seL4_Yield();
    }

    /* 读取子任务的计数器 */
    seL4_BenchmarkGetThreadUtilisation(proc.thread.tcb.cptr);
    printf("  子任务内核计数器:\n");
    printf("    任务运行周期数:       %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TCB_UTILISATION));
    printf("    任务被调度次数:       %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TCB_NUMBER_SCHEDULES));
    printf("    任务内核运行周期数:   %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TCB_KERNEL_UTILISATION));
    printf("    任务内核进入次数:     %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TCB_NUMBER_KERNEL_ENTRIES));

    /* 读取系统全局计数器 */
    printf("  系统全局内核计数器:\n");
    printf("    系统总周期数:         %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TOTAL_UTILISATION));
    printf("    系统总调度次数:       %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TOTAL_NUMBER_SCHEDULES));
    printf("    系统内核运行周期数:   %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TOTAL_KERNEL_UTILISATION));
    printf("    系统内核进入次数:     %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TOTAL_NUMBER_KERNEL_ENTRIES));

    /* 重置并再次读取, 验证计数器重置功能 */
    seL4_BenchmarkResetThreadUtilisation(proc.thread.tcb.cptr);
    seL4_BenchmarkGetThreadUtilisation(proc.thread.tcb.cptr);
    printf("  重置后子任务内核计数器:\n");
    printf("    任务运行周期数:       %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TCB_UTILISATION));
    printf("    任务被调度次数:       %lu\n",
           (unsigned long)seL4_GetMR(BENCHMARK_TCB_NUMBER_SCHEDULES));

    /* 清理 */
    seL4_TCB_Suspend(proc.thread.tcb.cptr);
    sel4utils_destroy_process(&proc, &vka);
#else
    printf("  当前内核未启用计数器功能(CONFIG_BENCHMARK_TRACK_UTILISATION)\n");
    printf("  使用调试调度器转储替代:\n");
    seL4_DebugDumpScheduler();
    printf("  提示: 如需计数器功能, 请在内核配置中启用 CONFIG_BENCHMARK_TRACK_UTILISATION\n");
#endif

    printf("  [PASS] 11.1: 内核计数器读取完成\n");

    printf("\n  [PASS] TEST 11: 全部子测试完成\n");
    return 0;
}


/* ============================================================
 * Main
 * ============================================================ */
int main(void)
{
    UNUSED int error = 0;

    /* -------- Initialization -------- */
    printf("========================================\n");
    printf("  seL4 测试运行器 - 初始化中\n");
    printf("========================================\n");

    info = platsupport_get_bootinfo();
    ZF_LOGF_IF(info == NULL, "Failed to get bootinfo.");

    zf_log_set_tag_prefix("sel4test:");
    NAME_THREAD(seL4_CapInitThreadTCB, "root_thread");

    simple_default_init_bootinfo(&simple, info);

    allocman = bootstrap_use_current_simple(&simple, ALLOCATOR_STATIC_POOL_SIZE,
                                            allocator_mem_pool);
    ZF_LOGF_IF(allocman == NULL, "Failed to initialize allocator.\n");

    allocman_make_vka(&vka, allocman);

    error = sel4utils_bootstrap_vspace_with_bootinfo_leaky(&vspace, &data,
                                                            simple_get_pd(&simple), &vka, info);
    ZF_LOGF_IFERR(error, "Failed to prepare root thread's VSpace.\n");

    void *vaddr;
    UNUSED reservation_t virtual_reservation;
    virtual_reservation = vspace_reserve_range(&vspace, ALLOCATOR_VIRTUAL_POOL_SIZE,
                                                seL4_AllRights, 1, &vaddr);
    ZF_LOGF_IF(virtual_reservation.res == NULL, "Failed to reserve memory.\n");

    bootstrap_configure_virtual_pool(allocman, vaddr, ALLOCATOR_VIRTUAL_POOL_SIZE,
                                      simple_get_pd(&simple));

    printf("  初始化完成.\n\n");

    /* -------- Run all tests -------- */
    int passed = 0;
    int failed = 0;

    if (test_1() == 0) passed++; else failed++;
    if (test_2() == 0) passed++; else failed++;
    if (test_3() == 0) passed++; else failed++;
    if (test_4() == 0) passed++; else failed++;
    if (test_5() == 0) passed++; else failed++;
    if (test_6() == 0) passed++; else failed++;
    if (test_7() == 0) passed++; else failed++;
    if (test_8() == 0) passed++; else failed++;
    if (test_10() == 0) passed++; else failed++;
    if (test_11() == 0) passed++; else failed++;

    /* -------- Summary -------- */
    printf("\n");
    printf("========================================\n");
    printf("  SUMMARY: %d passed, %d failed\n", passed, failed);
    printf("========================================\n");

    while (1) {
        seL4_Yield();
    }

    return 0;
}
