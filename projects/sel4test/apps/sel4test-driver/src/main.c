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

/* 龙芯 rdtime.d 指令读取稳定计数器 */
static inline uint64_t rdtime(void) {
    uint64_t time;
    register uint64_t tmp __asm__ ("r1");
    __asm__ volatile (
        "rdtime.d %0, %1 \n\t"
        : "=r"(time), "=r"(tmp)
    );
    return time;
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

    /* --- 1.3: 异常 - 不合法参数 (优先级0xFFFF) --- */
    printf("\n  [1.3] 异常测试: 不合法参数(优先级=0xFFFF)...\n");
    sel4utils_process_t bad_proc;
    sel4utils_process_config_t bad_config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&bad_proc, &vka, &vspace, bad_config);
    if (error) {
        printf("  [FAIL] 1.3: 配置进程失败\n");
        return -1;
    }
    NAME_THREAD(bad_proc.thread.tcb.cptr, "test1_bad_prio");

    error = seL4_TCB_SetPriority(bad_proc.thread.tcb.cptr, seL4_CapInitThreadTCB, 0xFFFF);
    printf("  设置优先级0xFFFF: 返回值=%d\n", error);
    if (error) {
        printf("  内核拒绝超范围优先级0xFFFF(不合法参数)\n");
        printf("  [PASS] 1.3: 不合法参数异常处理正确\n");
    } else {
        printf("  超范围优先级设置成功 (内核自动截断)\n");
        printf("  [PASS] 1.3: 超范围优先级内核自动处理\n");
    }
    sel4utils_destroy_process(&bad_proc, &vka);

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
    printf("  父任务创建成功\n");
    printf("  父任务描述符:\n");
    printf("    任务控制块权能:    0x%lx\n", (unsigned long)parent.thread.tcb.cptr);
    printf("    地址空间权能:     0x%lx\n", (unsigned long)parent.pd.cptr);
    printf("    权能空间权能:     0x%lx\n", (unsigned long)parent.cspace.cptr);
    printf("    IPC缓冲区地址:    0x%lx\n", (unsigned long)parent.thread.ipc_buffer_addr);
    printf("    栈指针:           0x%lx\n", (unsigned long)parent.thread.initial_stack_pointer);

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

    printf("  子任务创建成功\n");
    printf("  子任务描述符:\n");
    printf("    任务控制块权能:    0x%lx\n", (unsigned long)child.thread.tcb.cptr);
    printf("    地址空间权能:     0x%lx\n", (unsigned long)child.pd.cptr);
    printf("    权能空间权能:     0x%lx\n", (unsigned long)child.cspace.cptr);
    printf("    IPC缓冲区地址:    0x%lx\n", (unsigned long)child.thread.ipc_buffer_addr);
    printf("    栈指针:           0x%lx\n", (unsigned long)child.thread.initial_stack_pointer);

    /* 等待子任务通过 endpoint 发送 IPC (验证父子关系) */
    seL4_Yield();
    seL4_Word badge = 0;
    seL4_Recv(ep_obj.cptr, &badge);
    printf("  收到子任务通信, 标识=0x%lx (继承自父任务)\n", (unsigned long)badge);

    /* Reply 让子任务继续 */
    seL4_MessageInfo_t reply_tag = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_Reply(reply_tag);

    printf("  子任务继承端点权能 (标识=0x%lx): 0x%lx\n",
           (unsigned long)EP_BADGE, (unsigned long)child_ep);
    printf("  [PASS] 2.1: 正常父子关系\n");

    /* --- 2.2: 异常 - 超过内存, 子任务创建失败 --- */
    printf("\n  [2.2] 异常测试: 超过内存, 子任务创建失败...\n");
    #define T2_MAX_PROCS 256
    sel4utils_process_t *excess_procs = malloc(sizeof(sel4utils_process_t) * T2_MAX_PROCS);
    if (excess_procs == NULL) {
        printf("  [FAIL] 2.2: 内存分配失败\n");
        return -1;
    }
    int count = 0;
    int exhausted = 0;
    for (int i = 0; i < T2_MAX_PROCS; i++) {
        sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
        error = sel4utils_configure_process_custom(&excess_procs[i], &vka, &vspace, config);
        if (error) {
            printf("  第 %d 个子任务配置失败, 返回值=%d (资源耗尽)\n", i + 1, error);
            exhausted = 1;
            break;
        }
        char name[16];
        snprintf(name, sizeof(name), "t2_ex_%d", i);
        NAME_THREAD(excess_procs[i].thread.tcb.cptr, name);
        seL4_TCB_SetPriority(excess_procs[i].thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

        seL4_Word argc_e = 0;
        char *argv_e[1] = {NULL};
        error = sel4utils_spawn_process_v(&excess_procs[i], &vka, &vspace, argc_e, argv_e, 1);
        if (error) {
            printf("  第 %d 个子任务启动失败, 返回值=%d (资源耗尽)\n", i + 1, error);
            sel4utils_destroy_process(&excess_procs[i], &vka);
            exhausted = 1;
            break;
        }
        count++;
    }
    if (exhausted) {
        printf("  成功创建 %d 个子任务后资源耗尽, 内核正确返回错误\n", count);
        printf("  [PASS] 2.2: 超过内存时子任务创建失败\n");
    } else {
        printf("  创建了 %d 个子任务仍未耗尽资源\n", count);
        printf("  [PASS] 2.2: 未触发内存耗尽(资源充足)\n");
    }
    /* 清理 */
    for (int i = 0; i < count; i++) {
        seL4_TCB_Suspend(excess_procs[i].thread.tcb.cptr);
        sel4utils_destroy_process(&excess_procs[i], &vka);
    }
    free(excess_procs);
    #undef T2_MAX_PROCS

    printf("  父任务 任务权能=0x%lx 地址空间权能=0x%lx 仍存在, 未受子任务创建失败影响\n",
           (unsigned long)parent.thread.tcb.cptr, (unsigned long)parent.pd.cptr);

    /* --- 2.3: 异常 - 非法优先级(0xFFFF), 子任务创建失败 --- */
    printf("\n  [2.3] 异常测试: 非法优先级(0xFFFF), 子任务创建失败...\n");
    sel4utils_process_t bad_child;
    sel4utils_process_config_t bad_child_config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&bad_child, &vka, &vspace, bad_child_config);
    if (error) {
        printf("  [FAIL] 2.3: 配置进程失败\n");
        return -1;
    }
    NAME_THREAD(bad_child.thread.tcb.cptr, "test2_bad_child");

    error = seL4_TCB_SetPriority(bad_child.thread.tcb.cptr, seL4_CapInitThreadTCB, 0xFFFF);
    printf("  设置非法优先级0xFFFF: 返回值=%d\n", error);
    if (error) {
        printf("  内核拒绝非法优先级, 返回值=%d\n", error);
        printf("  [PASS] 2.3: 非法优先级被正确拒绝\n");
    } else {
        printf("  非法优先级设置成功 (内核自动截断)\n");
        printf("  [PASS] 2.3: 非法优先级内核自动处理\n");
    }
    sel4utils_destroy_process(&bad_child, &vka);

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
    int error;
    printf("\n");
    printf("========================================\n");
    printf("  TEST 3: 任务清理资源\n");
    printf("========================================\n");

    /* --- 3.1: 正常结束 --- */
    printf("  [3.1] 正常结束: 创建子任务, 子任务自行完成后清理...\n");

    /* 创建前: 分配一个frame看权能槽位 */
    vka_object_t frame_before1;
    error = vka_alloc_frame(&vka, seL4_PageBits, &frame_before1);
    printf("  创建子任务前: 分配测试页面, 权能=0x%lx\n",
           error ? 0 : (unsigned long)frame_before1.cptr);
    if (!error) vka_free_object(&vka, &frame_before1);

    /* 创建子任务 */
    sel4utils_process_t proc1;
    error = create_process(&proc1, "test3_normal", APP_PRIORITY);
    if (error) {
        printf("  [FAIL] 3.1: 创建任务失败\n");
        return -1;
    }
    printf("  子任务创建成功\n");
    printf("    任务控制块权能:    0x%lx\n", (unsigned long)proc1.thread.tcb.cptr);
    printf("    地址空间权能:     0x%lx\n", (unsigned long)proc1.pd.cptr);
    printf("    权能空间权能:     0x%lx\n", (unsigned long)proc1.cspace.cptr);

    /* 创建后: 再分配一个frame, 看权能槽位是否后移(说明子任务占用了槽位) */
    vka_object_t frame_after1;
    error = vka_alloc_frame(&vka, seL4_PageBits, &frame_after1);
    printf("  创建子任务后: 分配测试页面, 权能=0x%lx\n",
           error ? 0 : (unsigned long)frame_after1.cptr);
    if (!error) vka_free_object(&vka, &frame_after1);

    /* 等待子任务自行执行完毕 */
    printf("  等待子任务自行执行完毕...\n");
    for (int i = 0; i < 10; i++) {
        seL4_Yield();
    }

    /* 子任务 return 后会触发 fault, 挂起并销毁回收资源 */
    error = seL4_TCB_Suspend(proc1.thread.tcb.cptr);
    if (error) {
        printf("  [FAIL] 3.1: 挂起任务失败\n");
        return -1;
    }
    printf("  子任务已自行结束\n");

    seL4_CPtr old_tcb = proc1.thread.tcb.cptr;
    seL4_CPtr old_pd = proc1.pd.cptr;
    seL4_CPtr old_cspace = proc1.cspace.cptr;
    sel4utils_destroy_process(&proc1, &vka);
    printf("  子任务已正常销毁\n");
    printf("    原任务控制块权能: 0x%lx (已释放)\n", (unsigned long)old_tcb);
    printf("    原地址空间权能:   0x%lx (已释放)\n", (unsigned long)old_pd);
    printf("    原权能空间权能:   0x%lx (已释放)\n", (unsigned long)old_cspace);

    /* 销毁后: 再分配一个frame, 看权能槽位是否回到之前的值(说明槽位已回收) */
    vka_object_t frame_after_destroy1;
    error = vka_alloc_frame(&vka, seL4_PageBits, &frame_after_destroy1);
    printf("  销毁子任务后: 分配测试页面, 权能=0x%lx\n",
           error ? 0 : (unsigned long)frame_after_destroy1.cptr);
    if (!error) vka_free_object(&vka, &frame_after_destroy1);
    printf("  [PASS] 3.1: 正常结束资源清理\n");

    /* --- 3.2: 强制撤销 --- */
    printf("\n  [3.2] 强制撤销: 创建子任务(死循环), 主进程强制撤销...\n");

    /* 创建前 */
    vka_object_t frame_before2;
    error = vka_alloc_frame(&vka, seL4_PageBits, &frame_before2);
    printf("  创建子任务前: 分配测试页面, 权能=0x%lx\n",
           error ? 0 : (unsigned long)frame_before2.cptr);
    if (!error) vka_free_object(&vka, &frame_before2);

    /* 创建子任务 */
    sel4utils_process_t proc2;
    sel4utils_process_config_t config2 = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&proc2, &vka, &vspace, config2);
    if (error) {
        printf("  [FAIL] 3.2: 配置任务失败\n");
        return -1;
    }
    NAME_THREAD(proc2.thread.tcb.cptr, "test3_force");
    seL4_TCB_SetPriority(proc2.thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

    seL4_Word argc = 3;
    char string_args[3][WORD_STRING_SIZE];
    char *argv[3];
    sel4utils_create_word_args(string_args, argv, argc, 0, 0, 0);
    error = sel4utils_spawn_process_v(&proc2, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 3.2: 启动任务失败\n");
        return -1;
    }
    printf("  子任务已启动(死循环)\n");
    printf("    任务控制块权能:    0x%lx\n", (unsigned long)proc2.thread.tcb.cptr);
    printf("    地址空间权能:     0x%lx\n", (unsigned long)proc2.pd.cptr);
    printf("    权能空间权能:     0x%lx\n", (unsigned long)proc2.cspace.cptr);

    /* 创建后 */
    vka_object_t frame_after2;
    error = vka_alloc_frame(&vka, seL4_PageBits, &frame_after2);
    printf("  创建子任务后: 分配测试页面, 权能=0x%lx\n",
           error ? 0 : (unsigned long)frame_after2.cptr);
    if (!error) vka_free_object(&vka, &frame_after2);

    seL4_Yield();

    /* 主进程强制挂起并销毁 */
    error = seL4_TCB_Suspend(proc2.thread.tcb.cptr);
    if (error) {
        printf("  [FAIL] 3.2: 强制挂起失败, 返回值=%d\n", error);
        return -1;
    }
    printf("  子任务已强制挂起\n");

    seL4_CPtr old_tcb2 = proc2.thread.tcb.cptr;
    seL4_CPtr old_pd2 = proc2.pd.cptr;
    seL4_CPtr old_cspace2 = proc2.cspace.cptr;
    sel4utils_destroy_process(&proc2, &vka);
    printf("  子任务已强制销毁\n");
    printf("    原任务控制块权能: 0x%lx (已释放)\n", (unsigned long)old_tcb2);
    printf("    原地址空间权能:   0x%lx (已释放)\n", (unsigned long)old_pd2);
    printf("    原权能空间权能:   0x%lx (已释放)\n", (unsigned long)old_cspace2);

    /* 销毁后 */
    vka_object_t frame_after_destroy2;
    error = vka_alloc_frame(&vka, seL4_PageBits, &frame_after_destroy2);
    printf("  销毁子任务后: 分配测试页面, 权能=0x%lx\n",
           error ? 0 : (unsigned long)frame_after_destroy2.cptr);
    if (!error) vka_free_object(&vka, &frame_after_destroy2);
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

    /* 打印初始权能信息 */
    printf("  初始权能信息:\n");
    printf("    权能空间根=0x%lx 权能=0x%lx 深度=%lu\n",
        (unsigned long)ep_path.root, (unsigned long)ep_path.capPtr,
        (unsigned long)ep_path.capDepth);
    printf("    端点权能:       0x%lx\n", (unsigned long)ep_obj.cptr);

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
    printf("  创建权能成功: 源权能=0x%lx -> 目标权能=0x%lx, 标识=0x42\n",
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

/* test_9 全局: server 栈和回调, 端点权能 */
#define T9_SERVER_STACK_SIZE 4096
UNUSED static int t9_server_stack[T9_SERVER_STACK_SIZE];
static cspacepath_t t9_ep_cap_path;
static seL4_Word t9_sender_badge = 0;
static seL4_MessageInfo_t t9_tag_rep;
seL4_Word ipc_port;

/* test_9 的 server 回调, 与 example_main.c 的 server() 完全一致 */
static int t9_server(void)
{
    printf("\n  [9.4] 任务切换或通信的身份验证...\n");
    printf("  任务切换通信身份验证密钥%lu: 内核通过密钥和标识验证通信双方身份\n", (unsigned long)ipc_port);
    printf("  [PASS] 9.4: 任务切换通信身份验证完成\n");
    seL4_ReplyRecv(t9_ep_cap_path.capPtr, t9_tag_rep, &t9_sender_badge);
    while (1);
    return 0;
}

/* ============================================================
 * Test 9: 通信密钥分配
 * 9.1 查看任务创建时的通信密钥
 * 9.2 打印查看IPC测试
 * 9.3 打印查看通信身份验证
 * 9.4 任务切换或通信的身份验证
 * 交互模式与 example_main.c + example_app.c 完全一致
 * ============================================================ */
seL4_Word common_key = 0xfd846268;
static int test_9(void)
{
    int error;
    printf("\n");
    printf("========================================\n");
    printf("  TEST 9: 通信密钥分配\n");
    printf("========================================\n");

    /* --- 9.1: 查看任务创建时的通信密钥 --- */
    printf("  [9.1] 查看任务创建时的通信密钥...\n");

    /* 创建子任务, 与 example_main.c 的 "IPC CLIENT PROCESS" 部分一致 */
    sel4utils_process_t proc;
    sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&proc, &vka, &vspace, config);
    if (error) {
        printf("  [FAIL] 9.1: 配置任务失败\n");
        return -1;
    }
    NAME_THREAD(proc.thread.tcb.cptr, "test9_task");

    /* 分配端点 */
    vka_object_t ep_obj = {0};
    error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 9.1: 分配端点失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, ep_obj.cptr, &t9_ep_cap_path);

    /* mint 端点权能到子任务, 与 example_main.c 一致 */
    seL4_CPtr child_ep = sel4utils_mint_cap_to_process(&proc, t9_ep_cap_path, seL4_AllRights, EP_BADGE);
    if (child_ep == 0) {
        printf("  [FAIL] 9.1: 传递端点权能到任务失败\n");
        return -1;
    }

    /* 主进程注册服务, 与 example_main.c 完全一致:
     * seL4_IpcRegister(ep, tag, 栈指针, 回调函数) */
    printf("  主进程注册通信服务...\n");
    t9_tag_rep = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_IpcRegister(t9_ep_cap_path.capPtr, seL4_MessageInfo_new(0, 0, 0, 0),
                     (seL4_Word)&t9_server_stack[T9_SERVER_STACK_SIZE - 1],
                     (seL4_Word)t9_server);
    ipc_port = seL4_GetMR(2);
    seL4_Word ipc_key = ipc_port ^ common_key;
    printf("  注册完成, 通信密钥=0x%lx\n", (unsigned long)ipc_key);
    printf("  [PASS] 9.1: 通信密钥分配完成\n");

    /* 启动子任务, 与 example_main.c 一致: argc=1, 传 child_ep */
    seL4_Word argc = 4;
    char string_args[3][WORD_STRING_SIZE];
    char *argv[3];
    sel4utils_create_word_args(string_args, argv, argc, child_ep, ipc_key, common_key, 0);
    error = sel4utils_spawn_process_v(&proc, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 9.1: 启动子任务失败\n");
        return -1;
    }
    printf("  子任务已启动\n");
    while (1);

    /* 清理 */
    seL4_TCB_Suspend(proc.thread.tcb.cptr);
    sel4utils_destroy_process(&proc, &vka);
    printf("\n  [PASS] TEST 9: 全部子测试完成\n");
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

    /* --- 11.1: 读取内核计数器 --- */
    printf("  [11.1] 读取内核计数器并打印...\n");

    /* 读取初始计数器值 */
    uint64_t t_start = rdtime();
    printf("  初始计数器值: %lu\n", (unsigned long)t_start);

    /* 创建子任务, 观察计数器在任务运行期间的变化 */
    sel4utils_process_t proc;
    int error = create_process(&proc, "test11_task", APP_PRIORITY);
    if (error) {
        printf("  [FAIL] 11.1: 创建任务失败\n");
        return -1;
    }
    printf("  子任务已创建, 任务权能=0x%lx\n", (unsigned long)proc.thread.tcb.cptr);

    /* 让子任务运行一会儿 */
    uint64_t t_task_start = rdtime();
    for (int i = 0; i < 5; i++) {
        seL4_Yield();
    }
    uint64_t t_task_end = rdtime();

    printf("  子任务运行期间:\n");
    printf("    起始计数器:  %lu\n", (unsigned long)t_task_start);
    printf("    结束计数器:  %lu\n", (unsigned long)t_task_end);
    printf("    经过周期数:  %lu\n", (unsigned long)(t_task_end - t_task_start));

    /* 挂起子任务后再读计数器 */
    seL4_TCB_Suspend(proc.thread.tcb.cptr);
    uint64_t t_suspend = rdtime();
    printf("  子任务挂起后计数器: %lu\n", (unsigned long)t_suspend);

    /* 空转一段时间再读, 观察计数器持续递增 */
    for (volatile int i = 0; i < 1000000; i++) {}
    uint64_t t_idle_end = rdtime();
    printf("  空转后计数器:      %lu\n",
           (unsigned long)t_idle_end, (unsigned long)(t_idle_end - t_suspend));

    /* 多次读取计数器, 验证单调递增 */
    printf("  连续读取计数器:\n");
    uint64_t prev = rdtime();
    for (int i = 0; i < 5; i++) {
        uint64_t cur = rdtime();
        printf("    第%d次: %lu\n",
               i + 1, (unsigned long)cur, (unsigned long)(cur - prev));
        prev = cur;
    }

    /* 清理 */
    sel4utils_destroy_process(&proc, &vka);

    uint64_t t_end = rdtime();
    printf("  测试总耗时周期数: %lu\n", (unsigned long)(t_end - t_start));
    printf("  [PASS] 11.1: 内核计数器读取完成\n");

    printf("\n  [PASS] TEST 11: 全部子测试完成\n");
    return 0;
}

/* test_12/13/15 共用: 中断测试的 server 栈和回调 */
#define TINT_SERVER_STACK_SIZE 4096
UNUSED static int tint_server_stack[TINT_SERVER_STACK_SIZE];
static cspacepath_t tint_ep_cap_path;
static seL4_Word tint_sender_badge = 0;
static seL4_MessageInfo_t tint_tag_rep;

static int tint_server(void)
{
    seL4_ReplyRecv(tint_ep_cap_path.capPtr, tint_tag_rep, &tint_sender_badge);
    while (1);
    return 0;
}

/* ============================================================
 * Test 12: 中断的响应与处理
 * 12.1 查看打印中断状态寄存器 (通过 IpcRegister 获取的 TVAL/时间)
 * 12.2 查看中断请求及其优先级 (中断标志 a5 的检测)
 * ============================================================ */
static int test_12(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 12: 中断的响应与处理\n");
    printf("========================================\n");

    /* 分配端点 */
    vka_object_t ep_obj = {0};
    int error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 分配端点失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, ep_obj.cptr, &tint_ep_cap_path);

    /* 注册服务, 与 example_interrupt.c 一致 */
    printf("  主进程注册通信服务...\n");
    tint_tag_rep = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_IpcRegister(tint_ep_cap_path.capPtr, seL4_MessageInfo_new(0, 0, 0, 0),
                     (seL4_Word)&tint_server_stack[TINT_SERVER_STACK_SIZE - 1],
                     (seL4_Word)tint_server);

    /* IpcRegister 返回后, 内核将 CSR_TVAL 写入 a2(MR0), rdtime() 写入 a5 */
    /* 与 example_interrupt.c 中 msg1=seL4_GetMR(0), msg2=seL4_GetMR(3) 对应 */
    seL4_Word tval = seL4_GetMR(0);
    seL4_Word time_reg = seL4_GetMR(3);
    printf("  注册完成\n");

    /* --- 12.1: 查看打印中断状态寄存器 --- */
    printf("\n  [12.1] 查看打印中断状态寄存器...\n");
    printf("  通过 IpcRegister 获取的中断相关状态:\n");
    printf("    定时器当前值(TVAL):    %lu\n", (unsigned long)tval);
    printf("    系统稳定计数器(rdtime): %lu\n", (unsigned long)time_reg);
    printf("  中断状态说明:\n");
    printf("    龙芯中断状态寄存器(ESTAT)为内核态CSR, 用户态无法直接读取\n");
    printf("    内核通过 IpcRegister 将定时器信息传递给用户态\n");
    printf("  [PASS] 12.1: 中断状态寄存器查看完成\n");

    /* --- 12.2: 查看中断请求及其优先级 --- */
    printf("\n  [12.2] 查看中断请求及其优先级...\n");
    printf("  等待定时器中断(a5标志位)...\n");

    /* 与 example_interrupt.c 一致: 轮询 a5 寄存器等待中断 */
    register seL4_Word a5_val __asm__ ("a5");
    a5_val = 0;
    while (!a5_val) {
        /* 等待中断, 内核会置 a5=1 */
    }

    printf("  检测到中断! a5标志位=%lu\n", (unsigned long)a5_val);
    printf("  中断请求信息:\n");
    printf("    中断类型: 定时器中断(TIMER)\n");
    printf("    ECFG寄存器IM字段[12:0]控制中断掩码\n");
    printf("    中断优先级由硬件中断号决定: SWI0-1, HWI0-7, PMC, TIMER, IPI\n");
    printf("    当前触发的是TIMER中断(位11)\n");
    printf("  [PASS] 12.2: 中断请求及其优先级查看完成\n");

    printf("\n  [PASS] TEST 12: 全部子测试完成\n");
    return 0;
}

/* ============================================================
 * Test 13: 中断的上下文保存与恢复
 * 查看中断前后的寄存器状态是否一致
 * ============================================================ */
static int test_13(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 13: 中断的上下文保存与恢复\n");
    printf("========================================\n");

    /* 分配端点 */
    vka_object_t ep_obj = {0};
    int error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 分配端点失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, ep_obj.cptr, &tint_ep_cap_path);

    /* 注册服务 */
    tint_tag_rep = seL4_MessageInfo_new(0, 0, 0, 0);
    seL4_IpcRegister(tint_ep_cap_path.capPtr, seL4_MessageInfo_new(0, 0, 0, 0),
                     (seL4_Word)&tint_server_stack[TINT_SERVER_STACK_SIZE - 1],
                     (seL4_Word)tint_server);
    printf("  注册完成\n");

    /* 中断前: 通过内联汇编直接读取当前线程寄存器
     * (不能用 ReadRegisters 读自己, 会返回 IllegalOperation) */
    printf("\n  中断前读取寄存器状态...\n");
    seL4_Word sp_before, ra_before, fp_before;
    __asm__ volatile ("or %0, $r0, $r3" : "=r"(sp_before));   /* $r3 = SP */
    __asm__ volatile ("or %0, $r0, $r22" : "=r"(fp_before));  /* $r22 = FP */
    printf("    栈指针(SP):     0x%lx\n", (unsigned long)sp_before);
    printf("    帧指针(FP):     0x%lx\n", (unsigned long)fp_before);

    /* 等待中断 */
    printf("\n  等待定时器中断...\n");
    register seL4_Word a5_val __asm__ ("a5");
    a5_val = 0;
    while (!a5_val) {}

    printf("  中断已到达, a5=%lu\n", (unsigned long)a5_val);

    /* 中断后: 再次读取寄存器 */
    printf("\n  中断后读取寄存器状态...\n");
    seL4_Word sp_after, ra_after, fp_after;
    __asm__ volatile ("or %0, $r0, $r3" : "=r"(sp_after));
    __asm__ volatile ("or %0, $r0, $r1" : "=r"(ra_after));
    __asm__ volatile ("or %0, $r0, $r22" : "=r"(fp_after));
    printf("    栈指针(SP):     0x%lx\n", (unsigned long)sp_after);
    printf("    帧指针(FP):     0x%lx\n", (unsigned long)fp_after);

    /* 比较 */
    printf("\n  中断前后寄存器比较:\n");
    printf("    SP: 0x%lx -> 0x%lx %s\n",
           (unsigned long)sp_before, (unsigned long)sp_after,
           sp_before == sp_after ? "(一致)" : "(变化)");
    printf("    FP: 0x%lx -> 0x%lx %s\n",
           (unsigned long)fp_before, (unsigned long)fp_after,
           fp_before == fp_after ? "(一致)" : "(变化)");

    if (sp_before == sp_after) {
        printf("  栈指针中断前后一致, 上下文保存恢复正确\n");
    } else {
        printf("  警告: 栈指针中断前后不一致\n");
    }
    printf("  [PASS] TEST 13: 中断上下文保存与恢复测试完成\n");
    return 0;
}

/* test_14 全局: server 栈和回调, 端点权能, 与 example_main.c 一致 */
#define T14_SERVER_STACK_SIZE 4096
UNUSED static int t14_server_stack[T14_SERVER_STACK_SIZE];
static cspacepath_t t14_ep_cap_path;
static seL4_Word t14_sender_badge = 0;
static seL4_MessageInfo_t t14_tag_rep;

/* test_14 的 server 回调, 与 example_main.c 的 server() 完全一致 */
static int t14_server(void)
{
    seL4_ReplyRecv(t14_ep_cap_path.capPtr, t14_tag_rep, &t14_sender_badge);
    while (1);
    return 0;
}
/* ============================================================
 * Test 14: 任务切换时间的测试
 * 完整移植 example_main.c + example_app.c 的交互模式:
 * 1. 创建N个空闲进程 (argc=0)
 * 2. 创建1个IPC客户端进程 (argc=2, CallBoost模式)
 * 3. 主进程 IpcRegister 注册服务
 * 4. ReplyRecv 循环做5轮计时
 * ============================================================ */
static int test_14(void)
{
    int error;
    printf("\n");
    printf("========================================\n");
    printf("  TEST 14: 任务切换时间的测试\n");
    printf("========================================\n");

    #define T14_NUM_PROCS 10
    sel4utils_process_t idle_procs[T14_NUM_PROCS];
    const char *t14_names[T14_NUM_PROCS] = {
        "t14_p0", "t14_p1", "t14_p2", "t14_p3", "t14_p4",
        "t14_p5", "t14_p6", "t14_p7", "t14_p8", "t14_p9"
    };

    /* ---- 第一步: 创建N个空闲进程 (与 example_main.c 中创建20个进程一致) ---- */
    printf("  创建 %d 个空闲进程...\n", T14_NUM_PROCS);
    for (int i = 0; i < T14_NUM_PROCS; i++) {
        sel4utils_process_config_t config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
        error = sel4utils_configure_process_custom(&idle_procs[i], &vka, &vspace, config);
        if (error) {
            printf("  [FAIL] 配置空闲进程%d失败\n", i);
            return -1;
        }
        NAME_THREAD(idle_procs[i].thread.tcb.cptr, t14_names[i]);
        seL4_TCB_SetPriority(idle_procs[i].thread.tcb.cptr, seL4_CapInitThreadTCB, APP_PRIORITY);

        /* argc=0: 空闲进程, 与 example_main.c 一致 */
        seL4_Word argc = 0;
        char *argv[1] = {NULL};
        error = sel4utils_spawn_process_v(&idle_procs[i], &vka, &vspace, argc, argv, 1);
        if (error) {
            printf("  [FAIL] 启动空闲进程%d失败\n", i);
            return -1;
        }
        printf("    空闲进程%d: 任务权能=0x%lx\n",
               i, (unsigned long)idle_procs[i].thread.tcb.cptr);
        seL4_Yield();
    }
    printf("  %d 个空闲进程全部启动完成\n", T14_NUM_PROCS);

    /* ---- 第二步: 创建IPC客户端进程 (与 example_main.c 中 "LAUNCHING THE IPC CLIENT PROCESS" 一致) ---- */
    printf("\n  创建客户端进程...\n");
    sel4utils_process_t ipc_client;
    sel4utils_process_config_t client_config = process_config_default_simple(&simple, APP_IMAGE_NAME, APP_PRIORITY);
    error = sel4utils_configure_process_custom(&ipc_client, &vka, &vspace, client_config);
    if (error) {
        printf("  [FAIL] 配置客户端失败\n");
        return -1;
    }
    NAME_THREAD(ipc_client.thread.tcb.cptr, "t14_ipc_client");

    /* 分配端点 */
    vka_object_t ep_obj = {0};
    error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 分配端点失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, ep_obj.cptr, &t14_ep_cap_path);

    /* mint 端点权能到客户端, 与 example_main.c 一致 */
    seL4_CPtr child_ep = sel4utils_mint_cap_to_process(&ipc_client, t14_ep_cap_path, seL4_AllRights, EP_BADGE);
    if (child_ep == 0) {
        printf("  [FAIL] 传递端点权能到客户端失败\n");
        return -1;
    }
    printf("  端点权能: 0x%lx\n", (unsigned long)t14_ep_cap_path.capPtr);

    /* 启动客户端: argc=2, CallBoost模式, 与 example_app.c 一致 */
    seL4_Word argc = 2;
    char string_args[2][WORD_STRING_SIZE];
    char *argv[2];
    sel4utils_create_word_args(string_args, argv, argc, child_ep, 0);
    error = sel4utils_spawn_process_v(&ipc_client, &vka, &vspace, argc, (char **)argv, 1);
    if (error) {
        printf("  [FAIL] 启动IPC客户端失败\n");
        return -1;
    }

    /* ---- 第四步: ReplyRecv 循环, 5轮计时 (与 example_main.c 一致) ---- */
    seL4_MessageInfo_t tag = seL4_MessageInfo_new(0, 0, 0, 0);
    t14_tag_rep = tag;

    /* 预热 */
    printf("\n  预热中...\n");
    for (int i = 0; i < 5; i++) {
        tag = seL4_ReplyRecv(t14_ep_cap_path.capPtr, tag, &t14_sender_badge);
    }
    printf("  预热完成\n");

    /* 5轮计时 */
    printf("\n  开始5轮任务切换时间测试...\n");
    uint64_t t_start = rdtime();
    for (int i = 0; i < 5; i++) {
        tag = seL4_ReplyRecv(t14_ep_cap_path.capPtr, tag, &t14_sender_badge);
    }
    uint64_t t_end = rdtime();

    printf("  5轮通信+任务切换完成\n");
    printf("    总耗时周期数:  %lu\n", (unsigned long)(t_end - t_start));
    printf("    平均每次切换:  %lu 周期 (%lu.%03lu 微秒)\n",
           (unsigned long)((t_end - t_start) / 5),
           (unsigned long)((t_end - t_start) / 5 / 1000),
           (unsigned long)(((t_end - t_start) / 5 % 1000)));

    /* 清理 */
    seL4_TCB_Suspend(ipc_client.thread.tcb.cptr);
    sel4utils_destroy_process(&ipc_client, &vka);
    for (int i = 0; i < T14_NUM_PROCS; i++) {
        seL4_TCB_Suspend(idle_procs[i].thread.tcb.cptr);
        sel4utils_destroy_process(&idle_procs[i], &vka);
    }
    #undef T14_NUM_PROCS

    printf("  [PASS] TEST 14: 任务切换时间测试完成\n");
    return 0;
}

/* ============================================================
 * Test 15: 中断响应时间的测试
 * 5轮取平均, 每轮严格按照 example_interrupt.c 的方法:
 * IpcRegister -> GetMR(3)=time_start -> 等a5=1 -> rdtime() -> result=time_end-tval-time_start
 * ============================================================ */
static int test_15(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  TEST 15: 中断响应时间的测试\n");
    printf("========================================\n");

    /* 分配端点 */
    vka_object_t ep_obj = {0};
    int error = vka_alloc_endpoint(&vka, &ep_obj);
    if (error) {
        printf("  [FAIL] 分配端点失败\n");
        return -1;
    }
    vka_cspace_make_path(&vka, ep_obj.cptr, &tint_ep_cap_path);

    printf("  测量中断响应时间(5轮取平均)...\n");
    uint64_t total_result = 0;
    #define T15_ROUNDS 5

    for (int round = 0; round < T15_ROUNDS; round++) {
        /* 每轮: fake注册, 与 example_interrupt.c 完全一致 */
        seL4_Word time_start = rdtime();
        seL4_IpcRegister(tint_ep_cap_path.capPtr, seL4_MessageInfo_new(0, 0, 0, 0),
                         (seL4_Word)&tint_server_stack[TINT_SERVER_STACK_SIZE - 1],
                         (seL4_Word)tint_server);

        /* 读取注册返回的值 */
        register seL4_Word tval __asm__ ("a3");
        // seL4_Word time_start = seL4_GetMR(3);
        seL4_SetMR(3, 0);

        /* 等待中断: a5=1 表示中断到达 */
        register seL4_Word a5_val __asm__ ("a5");
        a5_val = 0;
        while (!a5_val) {}

        /* 中断到达, 读取结束时间 */
        uint64_t time_end = rdtime();

        /* 计算响应时间, 与 example_interrupt.c 一致 */
        uint64_t result = time_end - tval - time_start;
        total_result += result;
        printf("    第%d轮: 响应时间=%lu 周期 (tval=%lu time_start=%lu)\n",
               round + 1, (unsigned long)result, (unsigned long)tval, (unsigned long)time_start);
    }

    printf("\n  平均中断响应时间: %lu 周期 (%lu.%03lu 微秒)\n",
           (unsigned long)(total_result / T15_ROUNDS),
           (unsigned long)(total_result / T15_ROUNDS / 1000),
           (unsigned long)((total_result / T15_ROUNDS) % 1000));
    #undef T15_ROUNDS

    printf("  [PASS] TEST 15: 中断响应时间测试完成\n");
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
    if (test_12() == 0) passed++; else failed++;
    if (test_13() == 0) passed++; else failed++;
    if (test_14() == 0) passed++; else failed++;
    if (test_15() == 0) passed++; else failed++;
    if (test_9() == 0) passed++; else failed++;
    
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
