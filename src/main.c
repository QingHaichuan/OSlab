/**
 * @file
 * @brief 实验六：用户堆与 brk、任务 yield 与上下文切换
 *
 * 本文件只保留实验六新增和改写的代码；实验一至五的公共代码通过 exp1_5.h 引入。
 */
#include "exp1_5.h"

/* ============================================================================
 * 实验六 · 阶段 A（步骤 1–2）：用户堆的起点与按字节移动的堆尾
 * Space 的 heap_min/heap_break 与 space_new/elf_load 的初始化已在 exp1_5.h 中补上；
 * 这里新增 oslab_space_brk_init/oslab_space_brk，随后在 dispatch 接入 brk=214。
 * ========================================================================== */
int32_t oslab_space_brk_init(void *handle, uint64_t initial)
{
    Space *s = handle;
    /* 先查参数（含页对齐），再查“只初始化一次”；成功后只记两地址，不分配页。 */
    if (s == NULL || initial < UINT64_C(0x10000) ||
        initial > OSLAB_BRK_MAXIMUM || (initial & 4095) != 0)
        return -OSLAB_EINVAL;
    if (s->heap_min != 0)
        return -OSLAB_EEXIST;
    s->heap_min = initial;
    s->heap_break = initial;
    return 0;
}

uint64_t oslab_space_brk(void *handle, uint64_t requested)
{
    Space *s = handle;
    if (s == NULL || s->heap_min == 0) return 0;  /* 无效/未初始化：查询值 0 */
    uint64_t old = s->heap_break;
    if (requested == 0 || requested < s->heap_min || requested > OSLAB_BRK_MAXIMUM)
        return old;
    /* 映射范围是 [old_end,new_end) 的整页；旧/新堆尾按字节比较，页边界按 4096 向上取整。 */
    uint64_t old_end = (old + 4095) & ~UINT64_C(4095);
    uint64_t new_end = (requested + 4095) & ~UINT64_C(4095);
    if (new_end > old_end) {
        int32_t rc = oslab_space_map_zeroed_range(s, old_end,
            (new_end - old_end) / 4096,
            OSLAB_MEM_USER | OSLAB_MEM_READ | OSLAB_MEM_WRITE);
        if (rc != 0) return old;             /* map_zeroed_range 已回滚本次新页 */
    } else if (new_end < old_end) {
        for (uint64_t va = new_end; va < old_end; va += 4096) {
            uint64_t pa;
            /* 先撤映射（并同步 TLB），拿回所有权；再归还给页池。 */
            if (oslab_space_unmap(s, va, &pa) != 0 || oslab_page_free(pa) != 0)
                fatal("brk unmap");
        }
    }
    s->heap_break = requested;               /* 只有全部成功后才提交；同页内移动也更新 */
    return requested;
}


/* ============================================================================
 * 实验六 · 阶段 B（步骤 3）：任务自己的内核栈、yield 后从原现场继续
 * 共享的 struct context/struct task 已在 exp1_5.h 中按本阶段要求扩展；
 * 这里实现上下文切换、run_once、yield、task_syscall、dispatch 与入口。
 * ========================================================================== */
static struct context caller;               /* 唯一 run_once 调用者的内核现场 */

extern void oslab_task_switch(struct context *old, const struct context *next);
extern _Noreturn void oslab_task_enter(uint64_t entry, uint64_t sp,
                                       uint64_t kernel_sp, uint64_t argc);
static _Noreturn void enter(void)
{
    uint64_t kernel_sp;
    __asm__ volatile("mv %0, sp" : "=r"(kernel_sp)); /* 当前已是在 task.stack 内 */
    oslab_task_enter(task.program.entry, task.program.sp, kernel_sp, 0);
}

static void return_to_caller(void)
{
    task.current = false;                      /* 回到内核后不再属于当前任务 */
    oslab_space_activate(NULL);                 /* 切回启动页表（内核高半区映射相同） */
    oslab_task_switch(&task.context, &caller);  /* 保存任务内核现场，恢复 run_once 调用者 */
}
static void task_yield_current(void) { return_to_caller(); } /* 保留现场，下次从切出的地方继续 */
static _Noreturn void task_exit_current(int32_t status, uint32_t reason)
{
    task.status = status;                      /* 先写终态，join 才能在调用者栈上回收 */
    task.reason = reason;
    task.exited = true;
    return_to_caller();
    fatal("exited task resumed");               /* 已退出的任务不应再被调度 */
}
int32_t oslab_task_run_once(void)
{
    if (!task.present || task.current || task.exited) return -OSLAB_EBUSY;
    task.current = true;                        /* 任务已被选中 */
    oslab_space_activate(task.program.space);   /* 任务拿 CPU 时切它的根表 */
    oslab_task_switch(&caller, &task.context);  /* 保存 caller；恢复任务，返回 0 时已切回 */
    return 0;
}
int32_t oslab_task_run(void)
{
    if (!task.present || task.current || task.exited) return -OSLAB_EBUSY;
    while (!task.exited) {                      /* yield 仅一回合；持续跑到任务退出 */
        int32_t rc = oslab_task_run_once();
        if (rc != 0) return rc;
    }
    return 0;
}
static void task_syscall(struct frame *f)
{
    uint64_t number = f->x[17];
    int64_t result = 0;
    f->sepc += 4;                               /* 在切换/退出前只加一次，恢复后从 ecall 后继续 */
    switch (number) {
    case OSLAB_SYS_EXIT:
        task_exit_current((uint8_t)f->x[10], 1); /* 不返回；reason=1，状态低 8 位 */
    case OSLAB_SYS_WRITE:
        result = task_write(f->x[10], f->x[11], f->x[12]); /* 复用实验五整段验权+分批发送 */
        break;
    case OSLAB_SYS_BRK:
        result = (int64_t)oslab_space_brk(task_current_space(), f->x[10]); /* 返回实际堆尾 */
        break;
    case OSLAB_SYS_YIELD:
        result = 0;                             /* 下次恢复后用户读到 a0=0 */
        break;
    default:
        result = -OSLAB_ENOSYS;
        break;
    }
    f->x[10] = (uint64_t)result;                 /* 结果写回陷阱帧里的用户 a0 */
    if (number == OSLAB_SYS_YIELD) task_yield_current(); /* 只有 yield 在这里才离开 CPU */
}

void dispatch(struct frame *f)
{
    if (execution.active && (f->sstatus & 0x100) == 0) {
        if (f->scause == 8) {
            if (f->x[17] == OSLAB_SYS_EXIT) {
                uint64_t code = f->x[10];
                finish_user(f, code <= INT32_MAX ? (int64_t)code : -OSLAB_EINVAL);
            } else {
                f->x[10] = (uint64_t)(int64_t)-OSLAB_ENOSYS;
                f->sepc += 4;
            }
            return;
        }
        if (f->scause == CLOCK_TICK) {
            if (oslab_sbi_time_set_timer(UINT64_MAX).error != 0)
                fatal("cancel user clock failed");
            return;
        }
        if ((f->scause >> 63) == 0) {
            finish_user(f, -OSLAB_EFAULT);
            return;
        }
    } else if ((f->sstatus & 0x100) && f->scause == CLOCK_TICK) {
        supervisor_clock();
        return;
    }
    /* 由 run_once 切入的任务：不在 execute 中，SPP=0（来自 U），current 为真。 */
    if (!execution.active && task.current && (f->sstatus & 0x100) == 0) {
        if (f->scause == 8) { task_syscall(f); return; } /* 任务 ecall 统一走 task_syscall */
        if ((f->scause >> 63) == 0)                       /* 同步异常（非中断）→ reason=2 */
            task_exit_current(128 + (int32_t)(f->scause & 255), 2); /* 诊断状态=128+低8位原因码 */
    }
    fatal("unhandled trap");                    /* 本章单任务不启用时钟/等待 */
}

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) {
        oslab_printf("map pool failed\n");
    } else {
        int32_t rc = teaching_run("heap");       /* 先观察 sbrk 两页增长、全零、收缩 */
        if (rc != 0) oslab_printf("heap: %d\n", rc);
        oslab_judge_lab_6_testcase();            /* 再跑实验六总验收 */
    }
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
