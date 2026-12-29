/* 实验十：从 MiniFS 启动前台任务，由消息队列把退出结果交还给 shell。 */
#include "exp1_9.h"

/* 只检查，不占队列。中途任一步失败，原任务仍可用同一队列重试。 */
static int32_t completion_target(uint64_t owner, uint64_t id, uint64_t child,
                                 struct queue_slot **out)
{
    unsigned slot;
    int rc = queue_lookup(id, &slot);
    if (rc) return rc;
    struct queue_slot *q = &queues[slot];
    if (q->owner != owner) return -OSLAB_EPERM;
    if (q->count) return -OSLAB_EBUSY;
    for (unsigned i = 0; i < MQ_SLOTS; ++i) {
        const struct queue_slot *other = &queues[i];
        if (!other->active || !other->child) continue;
        /* 一名父任务不能同时等两份通知，同一子任务也只能报告一次。 */
        if (other->owner == owner || other->child == child) return -OSLAB_EBUSY;
    }
    *out = q;
    return 0;
}

/* 内核直接创建的任务也可以单独绑定通知，仍然由 join 回收。 */
int32_t oslab_task_bind_completion(uint64_t owner, uint64_t queue, uint64_t child)
{
    struct task *t = find_slot(child);
    if (!task_live(owner) || !t || t->state != T_READY) return -OSLAB_EINVAL;
    struct queue_slot *q;
    int32_t rc = completion_target(owner, queue, child, &q);
    if (!rc) q->child = child;
    return rc;
}

/* 两种执行次序都成立：父任务先睡下，或子任务先把完整的 96 字节通知留下。 */
static void complete_foreground(const struct task *child)
{
    for (unsigned i = 0; i < MQ_SLOTS; ++i) {
        struct queue_slot *q = &queues[i];
        if (!q->active || q->child != child->id) continue;
        if (stdin_owner == child->id) change_stdin_owner(q->owner);

        /* 不在记录里保存任务指针。子任务槽可以在调度器栈上立刻复用。 */
        struct oslab_mq_record record = {0};
        record.kind = OSLAB_MQ_RECORD_KIND_TASK_COMPLETION;
        record.source_task_id = child->id;
        record.completion_reason = child->reason;
        record.completion_status = child->reason == OSLAB_MQ_COMPLETION_REASON_NORMAL_EXIT
                                 ? (int32_t)(uint8_t)child->status
                                 : OSLAB_SPAWN_TASK_TRAP_COMPLETION_STATUS;
        push_record(q, &record);
        return;  /* 接收者完整取走后才解除预约。 */
    }
    /* shell 自己退出，或父任务先退出取消了通知。 */
    if (stdin_owner == child->id) change_stdin_owner(0);
}

/* a3 包含程序名，a2 只指向其余 argc-1 个描述符。所有字符串都复制到内核栈。 */
static int64_t spawn_syscall(struct frame *f)
{
    uint64_t len = f->x[11], desc = f->x[12], argc = f->x[13];
    if (argc > OSLAB_USER_ARGC_MAX) return -OSLAB_E2BIG;
    if (!argc || (argc == 1 && desc != 0)) return -OSLAB_EINVAL;

    void *space = task_current_space();
    struct oslab_argument args[OSLAB_USER_ARGC_MAX];
    uint8_t text[OSLAB_USER_ARG_TOTAL_BYTES_MAX];
    int64_t rc = copy_file_name(space, f->x[10], len, text);
    if (rc < 0) return rc;
    args[0] = (struct oslab_argument){text, len};
    text[len] = 0;
    uint64_t used = len + 1;
    for (uint64_t i = 1; i < argc; ++i) {
        struct oslab_spawn_arg arg;
        uint64_t off = (i - 1) * sizeof arg;
        if (desc > UINT64_MAX - off) return -OSLAB_EOVERFLOW;
        rc = oslab_space_copy_in(space, &arg, desc + off, sizeof arg);
        if (rc < 0) return rc;
        if (arg.reserved_zero) return -OSLAB_EINVAL;
        if (arg.length > OSLAB_USER_ARG_BYTES_MAX) return -OSLAB_ENAMETOOLONG;
        if ((uint64_t)arg.length + 1 > sizeof text - used) return -OSLAB_E2BIG;
        /* 空串只占一个结束符，不访问用户给出的字节指针。 */
        uint8_t *dst = text + used;
        if (arg.length) {
            rc = oslab_space_copy_in(space, dst, arg.bytes, arg.length);
            if (rc < 0) return rc;
            if (!valid_utf8(dst, arg.length)) return -OSLAB_EINVAL;
        }
        dst[arg.length] = 0;
        args[i] = (struct oslab_argument){dst, arg.length};
        used += (uint64_t)arg.length + 1;
    }
    /* 最多 32 项、4096 字节正文，加 argc、两个空指针和对齐也小于 8192。 */
    _Static_assert(OSLAB_USER_ARG_TOTAL_BYTES_MAX + (OSLAB_USER_ARGC_MAX + 3) * 8 + 15
                   <= OSLAB_SPAWN_MAXIMUM_INITIAL_FRAME_BYTES, "spawn frame too large");

    uint64_t owner = task_current_id();
    struct queue_slot *q;
    rc = completion_target(owner, f->x[14], next_id, &q);
    if (rc) return rc;
    if (owner != stdin_owner) return -OSLAB_EBUSY;

    const uint8_t *elf;
    uint64_t bytes, child;
    rc = oslab_minifs_lookup(text, len, &elf, &bytes);
    if (rc) return rc;  /* 名字不存在返回 -2，装载器另行判断 ELF 是否有效。 */
    /* 单核系统调用期间不会被切走。装载成功后才写 q->child、交出输入并入队。 */
    rc = create_common(elf, bytes, argc, args, &child, &q->child);
    if (rc == -OSLAB_EAGAIN) return -OSLAB_ENOMEM;  /* spawn 把任务槽不足也报告为 -12。 */
    return rc ? rc : (int64_t)child;
}

/* 挂载成功后从课程盘读取真实的 shell ELF。初始任务没有父任务，直接由内核等待。 */
static int32_t run_shell(void)
{
    static const uint8_t name[] = "shell";
    struct oslab_argument arg = {name, sizeof name - 1};
    const uint8_t *elf;
    uint64_t bytes, id;
    int32_t rc = oslab_minifs_lookup(name, arg.length, &elf, &bytes);
    if (rc) return rc;
    rc = oslab_task_create_args(elf, bytes, 1, &arg, &id);
    if (rc) return rc;
    int32_t owner_rc = oslab_task_set_stdin_owner(id);
    int32_t status;
    uint32_t reason;
    rc = oslab_task_join(id, &status, &reason);
    if (rc) return rc;
    oslab_printf("shell reason=%u status=%d\n", reason, status);
    return owner_rc;
}

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) fatal("map pool failed");
    timer_start();

    /* 公开测试使用独立镜像，自动发送输入。返回后再开始手动演示。 */
    oslab_judge_lab_10_testcase();
    int32_t rc = mount_course();
    if (!rc) {
        /* files 最后重建 notes，留给同一镜像上的 cat 和 rm。 */
        rc = teaching_run("files");
        if (!rc) {
            oslab_printf("[实验十] 手动演示开始，请在 oslab> 后输入命令，exit 退出。\n");
            rc = run_shell();
        }
        int32_t end = oslab_minifs_unmount();
        if (!rc) rc = end;
    }
    if (rc) oslab_printf("session error=%d\n", rc);
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
