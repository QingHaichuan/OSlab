/**
 * @file
 * @brief 实验八：普通消息队列的创建、发送、接收、删除与阻塞唤醒
 *
 * 本文件只保留实验八新增的消息队列实现与实验入口；实验一至七的公共代码通过
 * exp1_7.h 引入。实验八对任务状态、退出清理和系统调用分发的扩展接入点保留在
 * exp1_7.h 中并已注明。
 */
#include "exp1_7.h"

/* ============================================================================
 * 实验八 · 阶段 A/B（步骤 1–2）：普通消息队列
 * 阶段 A：16 个常驻槽、每槽一个环形记录区（最多 16 条），用 64 位队列号建/发/收/删。
 * 阶段 B：队空时登记等待并让出 CPU；发送唤醒一人，删除/owner 退出唤醒全部等待者。
 * ========================================================================== */
#define MQ_SLOTS   OSLAB_MQ_QUEUE_SLOTS
#define MQ_RECORDS OSLAB_MQ_RECORDS_PER_QUEUE
#define MQ_MAXGEN  OSLAB_MQ_QUEUE_GENERATION_MAX

/* 一个常驻槽：generation 识别复用，records/head/count 是环形记录区，waiters 是等待名单。 */
struct queue_slot {
    uint32_t generation;    /* 0=从未使用；每次成功分配前 +1，首次为 1 */
    bool active;            /* 槽内是否有一条有效队列 */
    uint64_t owner;         /* 创建者任务号；0 为内核 */
    struct oslab_mq_record records[MQ_RECORDS];
    unsigned head, count;   /* 下一次读的位置、当前条数（0..16） */
    uint64_t waiters[TASK_SLOTS];  /* 等待接收的任务号，按登记顺序；上限是任务槽数 */
    unsigned waiter_count;         /* 前 waiter_count 项有效；发送只移走并唤醒队头 */
};
static struct queue_slot queues[MQ_SLOTS];

/* 队列号 = 代次在高 32 位、槽号在低 32 位；代次从 1 起且最高位留 0。 */
static uint64_t queue_id(unsigned slot)
{
    return ((uint64_t)queues[slot].generation << 32) | slot;
}
/* 先判编码合法性（-22），再查槽是否活跃且代次相等（-43）；旧号不会命中复用后的槽。 */
static int queue_lookup(uint64_t id, unsigned *out_slot)
{
    uint32_t slot = (uint32_t)id, gen = (uint32_t)(id >> 32);
    if ((id >> 63) != 0 || gen == 0 || gen > MQ_MAXGEN || slot >= MQ_SLOTS)
        return -OSLAB_EINVAL;
    if (!queues[slot].active || queues[slot].generation != gen)
        return -OSLAB_EIDRM;
    *out_slot = slot;
    return 0;
}
int32_t oslab_mq_create(uint64_t owner, uint64_t *out)
{
    if (out == NULL) return -OSLAB_EINVAL;
    *out = 0;
    if (owner != 0 && !task_live(owner)) return -OSLAB_EINVAL;
    /* 按下标从小到大取首个空闲槽；失败把输出置 0，成功分配前才递增代次。 */
    for (unsigned i = 0; i < MQ_SLOTS; i++) {
        struct queue_slot *q = &queues[i];
        if (q->active || q->generation == MQ_MAXGEN) continue;
        q->generation++;
        q->active = true;
        q->owner = owner;
        q->head = q->count = q->waiter_count = 0;
        *out = queue_id(i);
        return 0;
    }
    return -OSLAB_ENOSPC;
}
/* 阶段 B：只把仍处于 T_WAIT_QUEUE 的指定任务改成就绪并入队，防止重复入队。 */
static void task_wake_queue(uint64_t id)
{
    for (unsigned i = 0; i < TASK_SLOTS; i++)
        if (tasks[i].id == id && tasks[i].state == T_WAIT_QUEUE) {
            tasks[i].state = T_READY;
            ready_push(i);
            return;
        }
}
/* 内部删除：公共入口和 owner 退出都走这里，调用前负责确认身份。 */
static int destroy_queue(uint64_t owner, uint64_t id)
{
    unsigned slot;
    int rc = queue_lookup(id, &slot);
    if (rc != 0) return rc;
    struct queue_slot *q = &queues[slot];
    if (q->owner != owner) return -OSLAB_EPERM;  /* 只有创建者能删 */
    /* 先复制待唤醒名单，再把旧号失效并清空，之后唤醒的接收者会看到 -43。 */
    uint64_t waiters[TASK_SLOTS];
    unsigned n = q->waiter_count;
    memcpy(waiters, q->waiters, n * sizeof(waiters[0]));
    q->active = false;
    q->owner = 0;
    q->head = q->count = q->waiter_count = 0;
    for (unsigned i = 0; i < n; i++) task_wake_queue(waiters[i]);
    return 0;
}
int32_t oslab_mq_destroy(uint64_t owner, uint64_t id)
{
    if (owner != 0 && !task_live(owner)) return -OSLAB_EINVAL;
    return destroy_queue(owner, id);
}
static int enqueue_message(unsigned slot, uint64_t source,
                           const struct oslab_mq_message *msg)
{
    struct queue_slot *q = &queues[slot];
    if (msg->requested_kind != 0 || msg->payload_length > OSLAB_MQ_PAYLOAD_BYTES)
        return -OSLAB_EINVAL;
    /* 有效前缀之后必须全零；前缀内部可以有零字节。 */
    for (unsigned i = msg->payload_length; i < OSLAB_MQ_PAYLOAD_BYTES; i++)
        if (msg->payload[i] != 0) return -OSLAB_EINVAL;
    if (q->count == MQ_RECORDS) return -OSLAB_EAGAIN; /* 容量检查在格式之后 */
    /* 从全零记录开始，只填 kind=1、长度、来源和载荷；完成字段保持 0。 */
    struct oslab_mq_record rec = {0};
    rec.kind = OSLAB_MQ_RECORD_KIND_ORDINARY;
    rec.payload_length = msg->payload_length;
    rec.source_task_id = source;
    memcpy(rec.payload, msg->payload, sizeof rec.payload);
    /* 环形数组的新尾下标；队首下标只在接收成功后前进。 */
    unsigned tail = (q->head + q->count) % MQ_RECORDS;
    q->records[tail] = rec;
    q->count++;
    /* 记录已入队，再摘下队头的一个等待者并唤醒；只移走这一人。 */
    if (q->waiter_count != 0) {
        uint64_t waiter = q->waiters[0];
        q->waiter_count--;
        memmove(q->waiters, q->waiters + 1, q->waiter_count * sizeof(q->waiters[0]));
        task_wake_queue(waiter);
    }
    return 0;
}
int32_t oslab_mq_send(uint64_t source, uint64_t id,
                      const struct oslab_mq_message *msg)
{
    if (msg == NULL || (source != 0 && !task_live(source))) return -OSLAB_EINVAL;
    unsigned slot;
    int rc = queue_lookup(id, &slot);
    if (rc != 0) return rc;
    return enqueue_message(slot, source, msg);
}
/* 先查队列号并验证完整 96 字节目的区；有记录则复制成功才出队，否则登记等待。 */
static int64_t receive_record(uint64_t receiver, uint64_t id, uint64_t user_va)
{
    for (;;) {
        unsigned slot;
        int rc = queue_lookup(id, &slot);       /* 每次醒来都从完整编号重查 */
        if (rc != 0) return rc;
        int v = user_range_check(task_current_space(), user_va,
                                 sizeof(struct oslab_mq_record), true);
        if (v != 0) return v;                   /* 空队也先验整段地址 */
        struct queue_slot *q = &queues[slot];
        if (q->count != 0) {
            int64_t n = oslab_space_copy_out(task_current_space(), user_va,
                                              &q->records[q->head],
                                              sizeof(struct oslab_mq_record));
            if (n < 0) return n;                /* 复制失败，队首和条数都不动 */
            q->head = (q->head + 1) % MQ_RECORDS;
            q->count--;
            return 0;
        }
        /* 空队：先登记当前接收者再阻塞；系统调用期间不会切走，登记与睡眠无竞态。 */
        q->waiters[q->waiter_count++] = receiver;
        block(T_WAIT_QUEUE, 0);
    }
}
/* 用户系统调用的 owner/source 只取当前任务号；发送先验队列号，再复制 72 字节请求。 */
static int64_t mq_syscall(struct frame *f)
{
    uint64_t owner = task_current_id(), id = f->x[10], va = f->x[11];
    unsigned slot;
    int rc;
    switch (f->x[17]) {
    case OSLAB_SYS_MQ_CREATE: {
        uint64_t new_id = 0;
        rc = oslab_mq_create(owner, &new_id);
        return rc != 0 ? rc : (int64_t)new_id; /* 成功直接返回正队列号 */
    }
    case OSLAB_SYS_MQ_DESTROY:
        return oslab_mq_destroy(owner, id);
    case OSLAB_SYS_MQ_RECV:
        return receive_record(owner, id, va);
    case OSLAB_SYS_MQ_SEND: {
        rc = queue_lookup(id, &slot);          /* 先查号，再验证用户指针 */
        if (rc != 0) return rc;
        struct oslab_mq_message msg;
        int64_t n = oslab_space_copy_in(task_current_space(), &msg, va, sizeof msg);
        if (n < 0) return n;
        return enqueue_message(slot, owner, &msg);
    }
    default:
        return -OSLAB_ENOSYS;
    }
}

/* 阶段 B：任务退出先从所有等待名单移除自己，再删除自己拥有的有效队列。 */
static void mq_task_exit(uint64_t id)
{
    for (unsigned i = 0; i < MQ_SLOTS; i++) {
        struct queue_slot *q = &queues[i];
        for (unsigned j = 0; j < q->waiter_count;) {
            if (q->waiters[j] != id) { j++; continue; }
            q->waiter_count--;
            memmove(q->waiters + j, q->waiters + j + 1,
                    (q->waiter_count - j) * sizeof(q->waiters[0]));
        }
        /* 退出者已是 EXITED，不能过公共 task_live 检查，直接调用内部删除。 */
        if (q->active && q->owner == id)
            (void)destroy_queue(id, queue_id(i));
    }
}
__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) {
        oslab_printf("map pool failed\n");
    } else {
        timer_start();
        // if (teaching_run("mq-fifo") != 0) oslab_printf("mq-fifo failed\n"); 
        // if (teaching_run("mq") != 0) oslab_printf("mq failed\n"); 
        oslab_judge_lab_8_testcase();              /* 6 项，C/Rust 共 12 条记录 */
    }
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
