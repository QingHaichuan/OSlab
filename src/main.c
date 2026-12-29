/**
 * @file
 * @brief 实验七：带参任务、抢占式调度、sleep 与输入等待
 *
 * 本文件只保留实验七新增和改写的代码；实验一至六的公共代码通过 exp1_6.h 引入。
 * 为实验七在原结构上做的扩展（loaded_program.argc 与 task_write 的当前任务
 * 接入声明）留在 exp1_6.h 并已注明；带参 ELF 装载、多任务调度和系统调用留在本文件。
 */
#include "exp1_6.h"

/* ============================================================================
 * 实验七 · 阶段 A（步骤 1–2）：带参任务、任务表与轮转基础
 * 步骤 1 把 argv 复制到新任务用户栈并传入 argc；步骤 2 把单任务槽扩成任务表，
 * 用 FIFO 就绪队列和各自的现场/内核栈实现 yield 轮转，join 只等并回收目标任务。
 * 本阶段暂不启用时钟、睡眠和输入等待。
 * ========================================================================== */
/* 严格 UTF-8：拒绝 NUL、过长编码、代理区和越界码点，并限制单个参数长度。 */
static bool valid_utf8(const uint8_t *s, uint64_t n)
{
    if (n > OSLAB_USER_ARG_BYTES_MAX || (n != 0 && s == NULL)) return false;
    for (uint64_t i = 0; i < n;) {
        uint32_t c = s[i++], low;
        unsigned more;
        if (c == 0) return false;
        if (c < 0x80) continue;
        if (c >= 0xC2 && c <= 0xDF) { more = 1; c &= 0x1F; low = 0x80; }
        else if (c >= 0xE0 && c <= 0xEF) { more = 2; c &= 0x0F; low = 0x800; }
        else if (c >= 0xF0 && c <= 0xF4) { more = 3; c &= 0x07; low = 0x10000; }
        else return false;
        if (n - i < more) return false;
        while (more--) {
            uint32_t b = s[i++];
            if ((b & 0xC0) != 0x80) return false;
            c = (c << 6) | (b & 0x3F);
        }
        if (c < low || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return false;
    }
    return true;
}

/* words[0]=argc，words[1..argc]=argv，末尾两项为 argv/envp 的结尾 0。 */
struct arg_frame { uint64_t sp, words[OSLAB_USER_ARGC_MAX + 3]; };
static int32_t arg_frame_prepare(struct arg_frame *f, uint64_t argc,
                                 const struct oslab_argument *argv)
{
    if (argc > OSLAB_USER_ARGC_MAX || (argc != 0 && argv == NULL)) return -OSLAB_EINVAL;
    memset(f, 0, sizeof *f);
    f->words[0] = argc;
    uint64_t total = 0, cursor = OSLAB_USER_STACK_TOP;
    for (uint64_t i = 0; i < argc; i++)
        if (!valid_utf8(argv[i].bytes, argv[i].length)) return -OSLAB_EINVAL;
    /* 字符串从栈顶向下放，各补一个 NUL，连同 NUL 不超过 4096 字节。 */
    for (uint64_t i = argc; i > 0; i--) {
        uint64_t n = argv[i - 1].length + 1;
        if (n > OSLAB_USER_ARG_TOTAL_BYTES_MAX - total) return -OSLAB_EINVAL;
        total += n;
        cursor -= n;
        f->words[i] = cursor;
    }
    /* 指针表放在字符串下方，初始 sp 向下对齐到 16 字节。 */
    f->sp = (cursor - (argc + 3) * sizeof(uint64_t)) & ~UINT64_C(15);
    return 0;
}
static int32_t write_arg_frame(void *space, const struct arg_frame *f, uint64_t argc,
                               const struct oslab_argument *argv)
{
    int64_t rc = oslab_space_copy_out(space, f->sp, f->words,
                                      (argc + 3) * sizeof(uint64_t));
    if (rc < 0) return (int32_t)rc;
    for (uint64_t i = 0; i < argc; i++) {
        if (argv[i].length &&
            (rc = oslab_space_copy_out(space, f->words[i + 1], argv[i].bytes,
                                       argv[i].length)) < 0)
            return (int32_t)rc;
        uint8_t zero = 0;                          /* 空串也指向自己的结尾 NUL */
        if ((rc = oslab_space_copy_out(space, f->words[i + 1] + argv[i].length,
                                       &zero, 1)) < 0)
            return (int32_t)rc;
    }
    return 0;
}


/* ============================================================================
 * 实验七改写的带参 ELF 装载入口
 * parse_elf、space_new_page/load_segment 和 loaded_program（新增 argc）保留在
 * exp1_6.h；这里只改写参数栈帧写入、elf_load 签名与装载结果的提交。
 * ========================================================================== */
static int32_t elf_load(const uint8_t *file, uint64_t size, uint64_t argc,
                        const struct oslab_argument *argv, struct loaded_program *out)
{
    struct image img;
    if (!parse_elf(file, size, &img)) return -OSLAB_ENOEXEC;  /* 先只读校验，不占页 */
    struct arg_frame frame;
    int32_t rc = arg_frame_prepare(&frame, argc, argv);
    if (rc != 0) return rc;
    Space *space;
    rc = space_new(&space);
    if (rc != 0) return rc;
    /* 到这一步才开始分配；中途失败统一走 fail 回收这个新空间。 */
    for (unsigned i = 0; i < img.count; ++i) {
        rc = load_segment(space, file, &img.loads[i]);
        if (rc != 0) goto fail;
    }
    /* 16 页用户栈 [0x3ffffe0000, 0x3fffff0000)，U|R|W；下面一页不映射 */
    rc = oslab_space_map_zeroed_range(
        space, OSLAB_USER_STACK_TOP - OSLAB_USER_STACK_SIZE,
        OSLAB_USER_STACK_SIZE / 4096,
        OSLAB_MEM_USER | OSLAB_MEM_READ | OSLAB_MEM_WRITE);
    if (rc != 0) goto fail;
    rc = write_arg_frame(space, &frame, argc, argv);  /* 布局已算好，写入新栈 */
    if (rc != 0) goto fail;
    /* 实验六 · 阶段 A：最高段按 va 排序，最后一段的 page_end 就是堆起点；
     * 只算 PT_LOAD 的 p_memsz 页界，不把用户栈算进去（hello-c 为 0x13000）。 */
    rc = oslab_space_brk_init(space, img.loads[img.count - 1].page_end);
    if (rc != 0) goto fail;
    out->space = space;
    out->entry = img.entry;
    out->sp = frame.sp;
    out->argc = argc;
    return 0;
fail:
    space_destroy(space);                       /* 已映进空间的页/页表一并回收；未映射页在 space_new_page 已还 */
    return rc;
}

/* ============================================================================
 * 实验七 · 阶段 A（步骤 1–2）：带参任务、任务表与轮转基础
 * 每个任务拥有自己的程序映像、内核现场和 32 KiB 内核栈；就绪队列按 FIFO 存槽号，
 * yield 时当前任务回到队尾，run_once 在一次交回后返回，join 等到目标退出再回收。
 * 本阶段还没有时钟抢占、sleep 或输入等待。
 * ========================================================================== */
#define TASK_SLOTS 4U
#define TASK_KSTACK (32U * 1024U)
#define NO_EVENT UINT64_MAX
#define QUANTUM_TICKS UINT64_C(10000)       /* time 10 MHz：1 ms = 10000 拍 */
enum task_state { T_FREE, T_READY, T_RUNNING, T_SLEEPING, T_WAIT_INPUT, T_EXITED };
/* oslab_task_switch 保存 ra/sp/s0~s11，共 112 字节；首次切换到新任务时 ra 指向 enter。 */
struct context { uint64_t ra, sp, s[12]; };

/* 一个槽保存一份完整任务；槽号是内部下标，对外返回的是只增不复用的任务号 id。 */
struct task {
    uint64_t id, deadline;                  /* deadline 仅在 T_SLEEPING 时有效 */
    enum task_state state;
    int32_t status;
    uint32_t reason;
    struct loaded_program program;
    struct context context;
    _Alignas(16) uint8_t stack[TASK_KSTACK];
};
static struct task tasks[TASK_SLOTS];
/* 环形 FIFO 只存槽号；T_READY 的任务在队中出现且只出现一次。 */
static unsigned ready[TASK_SLOTS], ready_head, ready_len;
static struct context sched_context;          /* 调度器自己的内核现场 */
static int current = -1;                      /* 当前运行任务的槽下标，-1 表示在调度器 */
static uint64_t next_id = 1;                  /* 任务号只增不减，回收槽也不重置 */
static uint64_t quantum = NO_EVENT;           /* 当前时间片的绝对截止拍数 */
static uint64_t next_input = NO_EVENT;        /* 下一次轮询 UART 的绝对时刻 */
/* owner=0 表示无人读 stdin；generation 只在归属真正变化时加一，用于判废旧 read。 */
static uint64_t stdin_owner, stdin_generation;
static int32_t input_byte = -1;               /* 中断与 read 共用；0..255 都是有效字节 */

static void arm_timer(void);
static void new_quantum(void);
static bool has_input_waiters(void);
static void task_wake_input(uint64_t id);
static void task_yield_current(void);

static void ready_push(unsigned slot)
{
    ready[(ready_head + ready_len++) % TASK_SLOTS] = slot;
}
static unsigned ready_pop(void)
{
    unsigned slot = ready[ready_head];
    ready_head = (ready_head + 1) % TASK_SLOTS;
    ready_len--;
    return slot;
}
/* 已退出但未 join 的槽仍能查到；槽清零后旧任务号立即失效。 */
static struct task *find_slot(uint64_t id)
{
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].state != T_FREE && tasks[i].id == id) return &tasks[i];
    return NULL;
}
static void *task_current_space(void)
{
    return current >= 0 ? tasks[current].program.space : NULL;
}

extern void oslab_task_switch(struct context *old, const struct context *next);
extern _Noreturn void oslab_task_enter(uint64_t entry, uint64_t sp,
                                       uint64_t kernel_sp, uint64_t argc);
/* 首次切进新任务时先到这里，把该任务的内核栈顶交给汇编去 sret 进入用户态。 */
static _Noreturn void enter(void)
{
    uint64_t kernel_sp;
    __asm__ volatile("mv %0, sp" : "=r"(kernel_sp));  /* 此时已在新任务的内核栈上 */
    oslab_task_enter(tasks[current].program.entry, tasks[current].program.sp,
                     kernel_sp, tasks[current].program.argc);
}

/* 先找空槽并装载；全部成功才占用槽、分配任务号并入就绪队列。 */
static int32_t create_common(const uint8_t *elf, uint64_t bytes, uint64_t argc,
                             const struct oslab_argument *argv, uint64_t *out)
{
    unsigned slot = 0;
    while (slot < TASK_SLOTS && tasks[slot].state != T_FREE) slot++;
    if (slot == TASK_SLOTS) return -OSLAB_EAGAIN;
    if (next_id > INT64_MAX) return -OSLAB_EOVERFLOW;
    struct loaded_program p;
    int32_t rc = elf_load(elf, bytes, argc, argv, &p);
    if (rc != 0) return rc;
    struct task *t = &tasks[slot];
    memset(t, 0, sizeof *t);
    t->id = next_id++;
    t->state = T_READY;
    t->program = p;
    /* 新任务从未调用过 switch：第一次 ret 跳到 enter，并使用自己的内核栈顶。 */
    t->context = (struct context){ .ra = (uintptr_t)enter,
                                   .sp = (uintptr_t)t->stack + sizeof t->stack };
    ready_push(slot);
    *out = t->id;
    return 0;
}
int32_t oslab_task_create_args(const uint8_t *elf, uint64_t elf_bytes, uint64_t argc,
                               const struct oslab_argument *argv, uint64_t *out_task)
{
    if (out_task == NULL) return -OSLAB_EINVAL;
    *out_task = 0;
    if (elf == NULL || elf_bytes > INT64_MAX || argc < 1 ||
        argc > OSLAB_USER_ARGC_MAX || argv == NULL) return -OSLAB_EINVAL;
    return create_common(elf, elf_bytes, argc, argv, out_task);
}
int32_t oslab_task_create(const uint8_t *elf, uint64_t elf_bytes, uint64_t *out_task)
{
    if (out_task == NULL) return -OSLAB_EINVAL;
    *out_task = 0;
    if (elf == NULL || elf_bytes > INT64_MAX) return -OSLAB_EINVAL;
    return create_common(elf, elf_bytes, 0, NULL, out_task);  /* 无参：argc=0 */
}

/* ============================================================================
 * 实验七 · 阶段 B（步骤 3–5）：时钟抢占、定时睡眠与输入等待
 * 每片时间片是绝对期限；sleep 离开就绪队列由时钟到期唤醒；read 无字节时阻塞，
 * 时钟每 10 ms 轮询 UART，stdin owner 改变后旧读者以 -EBADF 结束。
 * ========================================================================== */
/* 无符号回绕下的“已到期”：只保证期限相差小于 2^63 的情形。 */
static bool reached(uint64_t now, uint64_t deadline)
{
    return now - deadline < (UINT64_C(1) << 63);
}
/* 两个绝对期限取最早；NO_EVENT 表示缺席，到期或已过归并到 now。 */
static uint64_t next_event(uint64_t now, uint64_t a, uint64_t b)
{
    if (b == NO_EVENT) return a;
    if (reached(now, b)) return now;
    if (a == NO_EVENT || b - now < a - now) return b;
    return a;
}
static bool has_blocked(void)
{
    /* 就绪队列空不一定要结束：还有睡眠或等输入的任务就要继续等事件。 */
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].state == T_SLEEPING || tasks[i].state == T_WAIT_INPUT) return true;
    return false;
}
static bool has_input_waiters(void)
{
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].state == T_WAIT_INPUT) return true;
    return false;
}
/* 只唤醒一个仍因输入而阻塞的指定任务，避免已经拿到数据的任务重复入队。 */
static void task_wake_input(uint64_t id)
{
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].id == id && tasks[i].state == T_WAIT_INPUT) {
            tasks[i].state = T_READY;
            ready_push(i);
            return;
        }
}
/* 同一 owner 重复设置不换代；真的易主就换代，并唤醒旧读者让它退出原来的 read。 */
static void change_stdin_owner(uint64_t id)
{
    uint64_t old = stdin_owner;
    if (old == id) return;
    stdin_owner = id;
    stdin_generation++;
    if (old != 0) task_wake_input(old);
}
/* 当前任务身份；调度器上下文没有任务，返回 0。 */
static uint64_t task_current_id(void)
{
    return current >= 0 ? tasks[current].id : 0;
}
/* 存活包括 READY/RUNNING/睡眠/等输入；EXITED 即使尚未 join 也不算。 */
static bool task_live(uint64_t id)
{
    struct task *t = find_slot(id);
    return t && t->state != T_EXITED;
}
int32_t oslab_task_set_stdin_owner(uint64_t task)
{
    if (task != 0 && !task_live(task)) return -OSLAB_ENOENT;
    change_stdin_owner(task);
    return 0;
}
/* 把最近的绝对期限交给 SBI：当前时间片、睡眠期限和下一次输入轮询取最早。 */
static void arm_timer(void)
{
    uint64_t now = read_time(), next = NO_EVENT;
    if (current >= 0) next = next_event(now, next, quantum);
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].state == T_SLEEPING)
            next = next_event(now, next, tasks[i].deadline);
    if (!has_input_waiters()) next_input = NO_EVENT;
    else if (next_input == NO_EVENT) next_input = now + UINT64_C(100000); /* 10 ms */
    next = next_event(now, next, next_input);
    if (oslab_sbi_time_set_timer(next).error != 0) fatal("set timer");
}
/* 每次真正分派到 CPU 才重设一整片；单纯唤醒其他任务不替它续期。 */
static void new_quantum(void)
{
    quantum = read_time() + QUANTUM_TICKS;
    arm_timer();
}
/* S 态 SIE 保持关闭，只开 sie.STIE 与 U 态读 time 的权限；时钟在 U 态才形成抢占。 */
static void timer_start(void)
{
    __asm__ volatile("csrci sstatus, 2\n\tcsrsi scounteren, 2\n\tcsrs sie, %0"
                     :: "r"(UINT64_C(32)) : "memory");
}
/* 按期限、再按任务号唤醒所有到期者；按这个顺序入就绪队列。 */
static void wake_due_sleepers(uint64_t now)
{
    for (;;) {
        int best = -1;
        for (unsigned i = 0; i < TASK_SLOTS; i++) {
            struct task *c = &tasks[i];
            if (c->state != T_SLEEPING || !reached(now, c->deadline)) continue;
            if (best < 0 || now - c->deadline > now - tasks[best].deadline ||
                (c->deadline == tasks[best].deadline && c->id < tasks[best].id))
                best = (int)i;
        }
        if (best < 0) break;
        tasks[best].state = T_READY;
        ready_push((unsigned)best);
    }
}
/* 时钟中断：先处理到期睡眠和输入轮询，再决定当前任务是否用完时间片。 */
static void task_timer(void)
{
    uint64_t now = read_time();
    wake_due_sleepers(now);
    if (next_input != NO_EVENT && reached(now, next_input)) {
        next_input = NO_EVENT;
        if (input_byte < 0 && has_input_waiters()) input_byte = oslab_uart_try_get();
        /* 只暂存一个字节并唤醒 owner；真正写用户页等它恢复后做。 */
        if (input_byte >= 0) task_wake_input(stdin_owner);
    }
    if (current >= 0 && quantum != NO_EVENT && reached(now, quantum)) {
        task_yield_current();
        return;
    }
    arm_timer();
}

/* 离开任务栈：清 current、撤销当前时间片，重设剩余事件后切回启动根保存现场。 */
static void switch_away(void)
{
    int slot = current;
    current = -1;
    quantum = NO_EVENT;
    arm_timer();
    oslab_space_activate(NULL);
    oslab_task_switch(&tasks[slot].context, &sched_context);
}
static void task_yield_current(void)
{
    /* 先把状态改成就绪并排到队尾，再切走，否则调度器找不到这个任务。 */
    tasks[current].state = T_READY;
    ready_push((unsigned)current);
    switch_away();
}
/* 登记等待原因与绝对期限后让出；再次被调度并返回时，所等事件已经满足。 */
static void block(enum task_state why, uint64_t deadline)
{
    tasks[current].state = why;
    tasks[current].deadline = deadline;
    switch_away();
}
/* 只能在调度器上下文调用；没有就绪任务时，有阻塞任务就 wfi 等事件，否则结束。 */
static int run_scheduler(bool once)
{
    if (current >= 0 || (ready_len == 0 && !has_blocked())) return -OSLAB_EBUSY;
    for (;;) {
        if (ready_len == 0) {
            oslab_space_activate(NULL);
            if (!has_blocked()) break;
            /* SIE=0 时先 wfi；紧接的临时开-关让挂起中断进入 S 态处理，再重新关。 */
            __asm__ volatile("wfi\n\tcsrsi sstatus, 2\n\tcsrci sstatus, 2" ::: "memory");
            continue;
        }
        unsigned slot = ready_pop();
        current = (int)slot;
        tasks[slot].state = T_RUNNING;
        oslab_space_activate(tasks[slot].program.space);
        uint64_t sie;
        __asm__ volatile("csrr %0, sie" : "=r"(sie));
        if ((sie & UINT64_C(32)) != 0) new_quantum();  /* 仅在开启 STIE 后启用时间片 */
        /* 切到任务栈；它让出、阻塞、被抢占或退出后才回到这一行。 */
        oslab_task_switch(&sched_context, &tasks[slot].context);
        if (once) break;
    }
    return 0;
}
int32_t oslab_task_run_once(void) { return run_scheduler(true); }
int32_t oslab_task_run(void) { return run_scheduler(false); }

/* 先写退出结果和终态，再交回调度器；退出者不能再入队。 */
static _Noreturn void task_exit_current(int32_t status, uint32_t reason)
{
    struct task *t = &tasks[current];
    t->status = status;
    t->reason = reason;
    t->state = T_EXITED;
    /* 退出者若拥有 stdin，先撤归属并换代，让旧 read 不能继续消费。 */
    if (stdin_owner == t->id) change_stdin_owner(0);
    switch_away();
    fatal("exited task resumed");
}
int32_t oslab_task_join(uint64_t task_id, int32_t *out_status, uint32_t *out_reason)
{
    if (out_status == NULL || out_reason == NULL) return -OSLAB_EINVAL;
    struct task *t = find_slot(task_id);
    if (t == NULL) return -OSLAB_ENOENT;
    /* 每次只推进一个回合，其他任务可能被调度；目标退出即可结束等待。 */
    while (t->state != T_EXITED) {
        int32_t rc = run_scheduler(true);
        if (rc != 0) return rc;
    }
    int32_t status = t->status;
    uint32_t reason = t->reason;
    unsigned slot = (unsigned)(t - tasks);
    /* 直接调实验四内部回收：公开 oslab_space_destroy 会拒绝任务仍持有的空间。 */
    int32_t rc = space_destroy((Space *)t->program.space);
    if (rc != 0) return rc;
    memset(&tasks[slot], 0, sizeof tasks[slot]);  /* 成功后旧任务号立即失效 */
    *out_status = status;
    *out_reason = reason;
    return 0;
}
int32_t oslab_task_address_space(uint64_t id, void **out_space)
{
    if (out_space == NULL) return -OSLAB_EINVAL;
    struct task *t = find_slot(id);
    if (t == NULL) return -OSLAB_ENOENT;
    *out_space = t->program.space;                 /* 借出，不转移所有权 */
    return 0;
}
/* 公开销毁入口拒绝仍登记在任务槽里的空间；任务空间只能经 join 的内部回收释放。 */
int32_t oslab_space_destroy(void *handle)
{
    if (handle == NULL) return -OSLAB_EINVAL;
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].state != T_FREE && handle == tasks[i].program.space)
            return -OSLAB_EPERM;
    return space_destroy((Space *)handle);
}

/* sleep=101：先验请求/余量地址和数值，向上取整到 100 ns 的拍数后登记绝对期限。 */
static int64_t task_sleep(struct frame *f)
{
    void *space = task_current_space();
    struct oslab_timespec req;
    int64_t rc = oslab_space_copy_in(space, &req, f->x[10], sizeof req);
    if (rc < 0) return rc;
    /* 基础版没有会打断睡眠的调用：非空余量只先验 16 字节可写，正常醒来不写回。 */
    if (f->x[11] != 0 &&
        (rc = user_range_check(space, f->x[11], sizeof req, true)) != 0)
        return rc;
    if (req.seconds < 0 || req.nanoseconds < 0 || req.nanoseconds > 999999999)
        return -OSLAB_EINVAL;
    if (req.seconds == 0 && req.nanoseconds == 0) return 0; /* 零时长立即成功 */
    uint64_t sec = (uint64_t)req.seconds, ns = (uint64_t)req.nanoseconds;
    uint64_t fraction = (ns + 99) / 100; /* 不足一拍向上取整，不能早醒 */
    if (sec > (UINT64_MAX - fraction) / UINT64_C(10000000)) return -OSLAB_EOVERFLOW;
    uint64_t duration = sec * UINT64_C(10000000) + fraction, now = read_time();
    if (duration >= (UINT64_C(1) << 63) || now > UINT64_MAX - duration)
        return -OSLAB_EOVERFLOW;
    /* 先离开就绪队列，等时钟按绝对期限唤醒；返回后本次 sleep 即成功。 */
    block(T_SLEEPING, now + duration);
    return 0;
}

/* read=63：只允许当前 stdin owner 读 fd 0，每次最多交付一个字节，无数据就等待。 */
static int64_t read_input(uint64_t fd, uint64_t address, uint64_t count)
{
    if (fd != 0 || stdin_owner != task_current_id()) return -OSLAB_EBADF;
    if (count == 0) return 0;
    uint64_t generation = stdin_generation; /* 在第一次可能阻塞前记住归属代次 */
    for (;;) {
        int rc = user_range_check(task_current_space(), address, count, true);
        if (rc != 0) return rc;             /* 先验完整目的区，失败不消费任何字节 */
        if (input_byte < 0) input_byte = oslab_uart_try_get();
        if (input_byte >= 0) {
            uint8_t byte = (uint8_t)input_byte; /* 0x00 也是有效数据 */
            int64_t n = oslab_space_copy_out(task_current_space(), address, &byte, 1);
            if (n < 0) return n;
            input_byte = -1;                /* 交给用户后，才清掉内核暂存 */
            return 1;                       /* 短读：不补 NUL，也不等填满 count */
        }
        /* 无字节才让出；时钟会轮询 UART。醒来后 owner 易主则旧请求必须结束。 */
        block(T_WAIT_INPUT, 0);
        if (generation != stdin_generation) return -OSLAB_EBADF;
    }
}

/* 任务 ecall 的统一出口；切换/退出前只推进一次 sepc，恢复后从 ecall 后继续。 */
static void task_syscall(struct frame *f)
{
    uint64_t number = f->x[17];
    int64_t result = 0;
    f->sepc += 4;
    switch (number) {
    case OSLAB_SYS_EXIT:
        task_exit_current((uint8_t)f->x[10], 1);   /* 不返回；reason=1，状态低 8 位 */
    case OSLAB_SYS_WRITE:
        result = task_write(f->x[10], f->x[11], f->x[12]);
        break;
    case OSLAB_SYS_BRK:
        result = (int64_t)oslab_space_brk(task_current_space(), f->x[10]);
        break;
    case OSLAB_SYS_YIELD:
        result = 0;                                /* 再次轮到本任务时用户读到的 a0 */
        break;
    case OSLAB_SYS_READ:
        result = read_input(f->x[10], f->x[11], f->x[12]);
        break;
    case OSLAB_SYS_SLEEP:
        result = task_sleep(f);
        break;
    default:
        result = -OSLAB_ENOSYS;
        break;
    }
    f->x[10] = (uint64_t)result;
    if (number == OSLAB_SYS_YIELD) task_yield_current();  /* 保存现场，排回队尾 */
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
        task_timer();                               /* 空闲 wfi 醒来：处理睡眠/输入并重设闹钟 */
        return;
    }
    /* 由调度器切入的任务：不在 execute 中，SPP=0（来自 U），current>=0。 */
    if (!execution.active && current >= 0 && (f->sstatus & 0x100) == 0) {
        if (f->scause == CLOCK_TICK) { task_timer(); return; } /* 不推进 sepc，恢复后继续原指令 */
        if (f->scause == 8) { task_syscall(f); return; }
        if ((f->scause >> 63) == 0)
            task_exit_current(128 + (int32_t)(f->scause & 255), 2);
    }
    fatal("unhandled trap");
}

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) {
        oslab_printf("map pool failed\n");
    } else {
        timer_start();                             /* 开启时钟抢占与 U 态读 time */
        // if (teaching_run("read") != 0) oslab_printf("read failed\n"); 
        oslab_judge_lab_7_testcase();              /* 7 项，C/Rust 共 14 条记录 */
        oslab_judge_lab_4_testcase();
    }
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
