/**
 * @file
 * @brief exp3\exp4\exp5\exp6
 *
 */
#include <oslab/framework.h>
#include <oslab/lab_api.h>
#include <oslab/abi.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <pages-c.h>
#include "teaching.h"

/* ============================================================================
 * 实验四 · 阶段 A（步骤 1–2）：页池、归属与物理页分配
 * 把页池映到内核可访问的高半区，用 owners[] 记录每页归属，
 * 再实现 oslab_page_alloc / oslab_page_free。
 * ========================================================================== */
#define PAGE_BYTES UINT64_C(4096)
#define POOL_FIRST UINT64_C(0x86023000)
#define POOL_END   UINT64_C(0x90000000)
#define POOL_PAGES ((POOL_END - POOL_FIRST) / PAGE_BYTES)
#define KERNEL_OFFSET UINT64_C(0xffffffbf80000000)
#define PAGE_CALLER 1u
#define PAGE_TABLE  2u
#define PTE_V UINT64_C(1)
#define PTE_R UINT64_C(2)
#define PTE_W UINT64_C(4)
#define PTE_X UINT64_C(8)
#define PTE_U UINT64_C(16)
#define PTE_A UINT64_C(64)
#define PTE_D UINT64_C(128)
#define PTE_LEAF (PTE_R | PTE_W | PTE_X)
#define PPN_MASK ((UINT64_C(1) << 44) - 1)
#define ACCESS (OSLAB_MEM_READ | OSLAB_MEM_WRITE | OSLAB_MEM_EXEC)
#define USER_LOW  UINT64_C(0x10000)
#define USER_HIGH UINT64_C(0x3fffff0000)
_Static_assert(POOL_PAGES == 40925, "page pool size");

/* 实验六 · 阶段 A：在实验四的 Space 上原位增加用户堆的两个字段。
 * heap_min==0 表示尚未初始化；堆尾按字节移动，实际映射按 4096 字节页取整。 */
typedef struct space {
    uint64_t root;
    uint64_t heap_min;     /* initial；0 表示还没初始化 */
    uint64_t heap_break;   /* 当前堆尾（堆外第一字节） */
} Space;
static uint32_t owners[POOL_PAGES];
static size_t next_page;

/* 页首物理地址 → 内核可读写指针；越界或未对齐返回 NULL。 */
static void *kernel_ptr(uint64_t pa)
{
    if (pa < POOL_FIRST || pa >= POOL_END || (pa & (PAGE_BYTES - 1))) return NULL;
    return (void *)(uintptr_t)(pa + KERNEL_OFFSET);
}
static size_t index_of(uint64_t pa) { return (size_t)((pa - POOL_FIRST) / PAGE_BYTES); }
static uint32_t user_owner(const Space *s) { return 3u + (uint32_t)(s->root / PAGE_BYTES); }
static bool physical_owned(uint64_t pa, uint32_t owner)
{
    return pa >= POOL_FIRST && pa < POOL_END && (pa & (PAGE_BYTES - 1)) == 0 && owners[index_of(pa)] == owner;
}
/* 以下分配器接收 owner 参数：调用者、页表页或某个地址空间。 */
static int32_t physical_free(uint64_t pa, uint32_t owner)
{
    if (!physical_owned(pa, owner)) return -22;
    next_page = index_of(pa); owners[next_page] = 0; return 0;
}
static int32_t physical_alloc(uint32_t owner, uint64_t *out)
{
    for (size_t checked = 0; checked < POOL_PAGES; ++checked) {
        size_t i = next_page;
        next_page = (next_page + 1) % POOL_PAGES;
        if (owners[i] != 0) continue;
        uint64_t pa = POOL_FIRST + i * PAGE_BYTES;
        owners[i] = owner; memset(kernel_ptr(pa), 0, PAGE_BYTES); *out = pa; return 0;
    }
    return -12;
}
int32_t oslab_page_alloc(uint64_t *physical)
{ return physical == NULL ? -22 : physical_alloc(PAGE_CALLER, physical); }
int32_t oslab_page_free(uint64_t physical) { return physical_free(physical, PAGE_CALLER); }

/* ============================================================================
 * 实验四 · 阶段 B（步骤 3–5）：地址翻译、权限与地址空间
 * 步骤 3 用 walk 记录三级页表路径；步骤 4 编码 PTE 并实现 lookup；
 * 步骤 5 建立私有根表，实现空间的创建、切换和销毁。
 * ========================================================================== */
/* 步骤 3：PTE 里的页号左移 10 位存放；VPN 每级取 9 位。 */
static uint64_t table_pa(uint64_t pte) { return (pte >> 10) << 12; }
static unsigned vpn(uint64_t va, unsigned level) { return (unsigned)((va >> (12 + 9 * level)) & 511); }
static volatile uint64_t *table_ptr(uint64_t pa) { return (volatile uint64_t *)(uintptr_t)(pa + KERNEL_OFFSET); }
struct path_entry { uint64_t table, pte; unsigned slot; };
static int walk(Space *s, uint64_t va, struct path_entry path[3])
{
    if (va < USER_LOW || va >= USER_HIGH) return -22;
    uint64_t table = s->root;
    for (int level = 2; level >= 0; --level) {
        unsigned slot = vpn(va, (unsigned)level);
        uint64_t pte = table_ptr(table)[slot];
        if ((pte & PTE_V) == 0) return -2;
        path[level] = (struct path_entry){table, pte, slot};
        if (level > 0) table = table_pa(pte);
    }
    return 0;
}

/* 步骤 4：非叶项只指向下一级表；叶项的 R/W/X 要从课程位左移一位。 */
static uint64_t pointer_pte(uint64_t pa) { return ((pa >> 12) << 10) | PTE_V; }
static uint64_t user_bits(uint64_t flags) { return ((flags & ACCESS) << 1) | PTE_U; }
static bool user_page(uint64_t va) { return va >= USER_LOW && va < USER_HIGH && (va & (PAGE_BYTES - 1)) == 0; }
static bool valid_flags(uint64_t flags)
{
    return (flags & ~(ACCESS | OSLAB_MEM_USER)) == 0 && (flags & OSLAB_MEM_USER) != 0 &&
           (flags & ACCESS) != 0 && ((flags & OSLAB_MEM_WRITE) == 0 || (flags & OSLAB_MEM_READ) != 0);
}
/* 只查页表、不分配：把叶项还原成 physical / permissions / page_bytes。 */
int32_t oslab_space_lookup(void *handle, uint64_t va, struct oslab_mapping *out)
{
    Space *s = (Space *)handle;
    if (s == NULL || out == NULL) return -22;
    struct path_entry path[3];
    int rc = walk(s, va, path);
    if (rc != 0) return rc;
    uint64_t pte = path[0].pte;
    out->physical = table_pa(pte) | (va & (PAGE_BYTES - 1));
    out->permissions = ((pte & PTE_LEAF) >> 1) | ((pte & PTE_U) != 0 ? OSLAB_MEM_USER : 0);
    out->page_bytes = PAGE_BYTES;
    return 0;
}
/* 修改页表或换根后要 sfence.vma；根没变时保持已有翻译，不额外刷新。 */
static inline uint64_t satp_read(void) { uint64_t v; __asm__ volatile("csrr %0, satp" : "=r"(v)); return v; }
static inline void flush_tlb(void) { __asm__ volatile("sfence.vma" ::: "memory"); }
static void space_activate_satp(uint64_t next)
{
    if (satp_read() != next) {
        __asm__ volatile("csrw satp, %0" :: "r"(next) : "memory"); flush_tlb();
    }
}

extern uint64_t __boot_page_tables_start[];

/* 步骤 5：先确认缺哪几级，再全部分配并挂接；失败不留半张表。 */
static int map_leaf(Space *s, uint64_t va, uint64_t pa, uint64_t bits)
{
    volatile uint64_t *e = &table_ptr(s->root)[vpn(va, 2)];
    uint64_t table = s->root;
    if (*e & PTE_V) {
        if (*e & PTE_LEAF) return -17;
        table = table_pa(*e);
        e = &table_ptr(table)[vpn(va, 1)];
        if (*e & PTE_V) {
            if (*e & PTE_LEAF) return -17;
            table = table_pa(*e);
        } else {
            uint64_t l0;
            if (physical_alloc(PAGE_TABLE, &l0) != 0) return -12;
            *e = pointer_pte(l0);
            table = l0;
        }
    } else {
        uint64_t l1, l0;
        if (physical_alloc(PAGE_TABLE, &l1) != 0) return -12;
        if (physical_alloc(PAGE_TABLE, &l0) != 0) {
            (void)physical_free(l1, PAGE_TABLE);
            return -12;
        }
        *e = pointer_pte(l1);
        table_ptr(l1)[vpn(va, 1)] = pointer_pte(l0);
        table = l0;
    }
    e = &table_ptr(table)[vpn(va, 0)];
    if (*e & PTE_V) return -17;
    *e = pointer_pte(pa) | bits | PTE_A | ((bits & PTE_W) ? PTE_D : 0);
    flush_tlb();
    return 0;
}

/* 销毁：先清共享的内核根项，再递归归还本空间的叶项和私有页表（设备页除外）。 */
static void reclaim(Space *s, uint64_t table)
{
    volatile uint64_t *e = table_ptr(table);
    for (size_t i = 0; i < 512; ++i) {
        uint64_t pte = e[i];
        if ((pte & PTE_V) == 0) continue;
        uint64_t pa = table_pa(pte);
        e[i] = 0;
        if ((pte & PTE_LEAF) != 0) {
            if (pa != OSLAB_RTC_BASE && pa != OSLAB_UART0_BASE)
                (void)physical_free(pa, user_owner(s));
        } else {
            reclaim(s, pa);
            (void)physical_free(pa, PAGE_TABLE);
        }
    }
}
/* 当前根不能销毁；销毁后归还根表、所有私有表页、数据页和句柄对象。 */
static int space_destroy(Space *s)
{
    if (s == NULL) return -22;
    if ((satp_read() & PPN_MASK) == (s->root >> 12)) return -16;
    for (size_t i = 256; i < 260; ++i) table_ptr(s->root)[i] = 0;
    reclaim(s, s->root);
    (void)physical_free(s->root, PAGE_TABLE);
    oslab_heap_free(s);
    return 0;
}
/* 建根表，给 RTC/UART 各建一张 S 态设备映射，再共享内核高半区。 */
static int space_new(Space **out)
{
    Space *s = oslab_heap_alloc(sizeof *s, 0);
    if (s == NULL) return -12;
    uint64_t root;
    int rc = physical_alloc(PAGE_TABLE, &root);
    if (rc != 0) { oslab_heap_free(s); return rc; }
    s->root = root;
    /* 实验六 · 阶段 A：新空间还没有初始化用户堆。 */
    s->heap_min = 0;
    s->heap_break = 0;
    if (rc == 0) rc = map_leaf(s, OSLAB_RTC_BASE, OSLAB_RTC_BASE, PTE_R | PTE_W);
    if (rc == 0) rc = map_leaf(s, OSLAB_UART0_BASE, OSLAB_UART0_BASE, PTE_R | PTE_W);
    if (rc == 0)
        for (size_t i = 256; i < 260; ++i) table_ptr(s->root)[i] = __boot_page_tables_start[i];
    if (rc != 0) { (void)space_destroy(s); return rc; }
    *out = s;
    return 0;
}
int32_t oslab_space_create(void **space)
{
    if (space == NULL) return -22;
    Space *s;
    int rc = space_new(&s);
    if (rc == 0) *space = s;
    return rc;
}
/* 实验五 · 阶段 C：oslab_space_destroy 改为拒绝销毁任务借出的空间，新定义见下方。 */
int32_t oslab_space_activate(void *handle)
{
    Space *s = (Space *)handle;
    uint64_t root = s == NULL ? (uint64_t)(uintptr_t)__boot_page_tables_start - KERNEL_OFFSET
                              : s->root;
    space_activate_satp((UINT64_C(8) << 60) | (root >> 12));
    return 0;
}

/* ============================================================================
 * 实验四 · 阶段 C（步骤 6–7）：公开映射族与跨页复制
 * 步骤 6 实现 map / unmap / map_zeroed_range 及其失败回滚；
 * 步骤 7 先整段验权，再按页边界逐页复制。
 * ========================================================================== */
/* 步骤 6：清掉叶项后，空的 L0/L1 也要剪掉，否则页表页会泄漏。 */
static bool table_empty(uint64_t pa)
{
    volatile uint64_t *e = table_ptr(pa);
    for (size_t i = 0; i < 512; ++i) if (e[i] != 0) return false;
    return true;
}
/* 清叶并同步 TLB；剪掉空页表后，才把物理页首交回调用者。 */
static int unmap_user(Space *s, uint64_t va, uint64_t *out)
{
    if (!user_page(va)) return -22;
    struct path_entry p[3];
    int rc = walk(s, va, p);
    if (rc != 0) return rc;
    if ((p[0].pte & PTE_U) == 0) return -2;
    table_ptr(p[0].table)[p[0].slot] = 0;
    flush_tlb();
    for (int level = 0; level < 2 && table_empty(p[level].table); ++level) {
        table_ptr(p[level + 1].table)[p[level + 1].slot] = 0;
        flush_tlb();
        (void)physical_free(p[level].table, PAGE_TABLE);
    }
    *out = table_pa(p[0].pte);
    return 0;
}
/* 成功后才把页的归属从调用者转给空间；映射失败仍归调用者。 */
int32_t oslab_space_map(void *handle, uint64_t va, uint64_t pa, uint64_t flags)
{
    Space *s = (Space *)handle;
    if (s == NULL || !valid_flags(flags) || !user_page(va) || !physical_owned(pa, PAGE_CALLER))
        return -22;
    owners[index_of(pa)] = user_owner(s);
    int rc = map_leaf(s, va, pa, user_bits(flags));
    if (rc != 0) owners[index_of(pa)] = PAGE_CALLER;
    return rc;
}
int32_t oslab_space_unmap(void *handle, uint64_t va, uint64_t *physical)
{
    if (handle == NULL || physical == NULL) return -22;
    uint64_t pa;
    int rc = unmap_user((Space *)handle, va, &pa);
    if (rc == 0) { owners[index_of(pa)] = PAGE_CALLER; *physical = pa; }
    return rc;
}
/* 逐页分配零页并映射；中途失败按逆序撤销本次已建映射和页表。 */
int32_t oslab_space_map_zeroed_range(void *handle, uint64_t va, uint64_t pages, uint64_t flags)
{
    Space *s = (Space *)handle;
    if (s == NULL || !valid_flags(flags)) return -22;
    if (pages == 0) return 0;
    if (!user_page(va) || pages > (USER_HIGH - va) / PAGE_BYTES) return -22;
    uint64_t at = va, end = va + pages * PAGE_BYTES;
    while (at < end) {
        uint64_t pa;
        int rc = physical_alloc(user_owner(s), &pa);
        if (rc == 0) {
            rc = map_leaf(s, at, pa, user_bits(flags));
            if (rc != 0) (void)physical_free(pa, user_owner(s));
        }
        if (rc != 0) {
            while (at > va) {
                at -= PAGE_BYTES;
                uint64_t old;
                (void)unmap_user(s, at, &old);
                (void)physical_free(old, user_owner(s));
            }
            return rc;
        }
        at += PAGE_BYTES;
    }
    return 0;
}

/* 步骤 7：第一遍只查整段地址、U 位和方向权限，不改任何内存。 */
static int user_validate(Space *s, uint64_t va, uint64_t length, bool to_user)
{
    if (length == 0) return 0;
    uint64_t end;
    if (__builtin_add_overflow(va, length, &end)) return -75;
    if (s == NULL || va < USER_LOW || end > USER_HIGH) return -14;
    uint64_t need = to_user ? OSLAB_MEM_WRITE : OSLAB_MEM_READ;
    for (uint64_t at = va & ~(PAGE_BYTES - 1); at < end; at += PAGE_BYTES) {
        struct oslab_mapping m;
        if (oslab_space_lookup(s, at, &m) != 0 || (m.permissions & OSLAB_MEM_USER) == 0 ||
            (m.permissions & need) == 0)
            return -14;
    }
    return 0;
}
/* 第二遍每到一个页面边界就重新 lookup；两页物理上不必相邻。 */
static int64_t copy_user(void *handle, uint64_t va, void *buffer, uint64_t length, bool to_user)
{
    if (handle == NULL) return -22;
    if (length == 0) return 0;
    if (length > INT64_MAX) return -75;
    if (buffer == NULL) return -22;
    int rc = user_validate((Space *)handle, va, length, to_user);
    if (rc != 0) return rc;
    uint64_t done = 0;
    while (done < length) {
        struct oslab_mapping m;
        if (oslab_space_lookup((Space *)handle, va + done, &m) != 0) return -14;
        size_t offset = (size_t)(m.physical & (PAGE_BYTES - 1));
        size_t n = (size_t)(PAGE_BYTES - offset);
        if (n > length - done) n = (size_t)(length - done);
        uint8_t *page = (uint8_t *)kernel_ptr(m.physical - offset);
        if (to_user) memcpy(page + offset, (uint8_t *)buffer + done, n);
        else         memcpy((uint8_t *)buffer + done, page + offset, n);
        done += n;
    }
    return (int64_t)length;
}
int64_t oslab_space_copy_in(void *s, void *dst, uint64_t user_va, uint64_t n)
{ return copy_user(s, user_va, dst, n, false); }
int64_t oslab_space_copy_out(void *s, uint64_t user_va, const void *src, uint64_t n)
{ return copy_user(s, user_va, (void *)src, n, true); }

/* ============================================================================
 * 实验三 · 阶段 A（步骤 1–3）：陷阱帧与 S 态时钟
 * 304 字节的 trap frame、stvec 安装、fatal/read_time，以及 S 态时钟处理。
 * ========================================================================== */
struct frame {
    uint64_t x[32];       /* +0，x[n] 在 8*n */
    uint64_t sstatus;     /* +256，第 8 位 SPP：1 来自 S，0 来自 U */
    uint64_t sepc;        /* +264，返回或继续执行的指令地址 */
    uint64_t scause;      /* +272，第63位为 1 表示中断，低63位给原因号 */
    uint64_t stval;       /* +280，原样保存；缺页时通常是故障地址 */
    uint64_t kernel_sp;   /* +288，从 U 陷入时保存的陷阱栈顶；回 S 时为 0 */
} __attribute__((aligned(16)));
/* 检查偏移断言 */
_Static_assert(offsetof(struct frame, sstatus) == 256, "frame sstatus offset");
_Static_assert(offsetof(struct frame, sepc) == 264, "frame sepc offset");
_Static_assert(offsetof(struct frame, scause) == 272, "frame scause offset");
_Static_assert(offsetof(struct frame, stval) == 280, "frame stval offset");
_Static_assert(offsetof(struct frame, kernel_sp) == 288, "frame kernel_sp offset");
_Static_assert(sizeof(struct frame)==304,"trap frame size");
extern void trap_entry(void);
void dispatch(struct frame *f);
static void trap_install(void) 
{ 
    __asm__ volatile("csrw stvec, %0\ncsrw sscratch, zero" :: "r"(trap_entry) : "memory"); 
}

static _Noreturn void fatal(const char *why)
{
    oslab_printf("[fatal] %s\n", why); 
    oslab_uart_flush(); 
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
static inline uint64_t read_time(void)
{
    uint64_t now; __asm__ volatile("rdtime %0" : "=r"(now)); 
    return now;
}

#define CLOCK_TICK ((UINT64_C(1) << 63) | UINT64_C(5))
static volatile unsigned ticks;       /* 只有陷阱处理会加它；主循环只读 */
static void supervisor_clock(void)
{
    ticks++;
    if (ticks < 3) {
        uint64_t now = read_time();
        (void)oslab_sbi_time_set_timer(now + UINT64_C(10000));
    } else {
        (void)oslab_sbi_time_set_timer(UINT64_MAX);
    }
}

/* ============================================================================
 * 实验三 · 阶段 B（步骤 5–7）：进入用户态并处理陷阱
 * 步骤 5 保存内核现场、写 satp 并用 sret 进入 U 态；
 * 步骤 6 的 trap_entry（trap.S）按 SPP 区分 U 态/S 态；步骤 7 处理 exit 与故障。
 * 步骤 4 的临时代码只用于验证，正式入口不保留。
 * ========================================================================== */
struct return_state {
    uint64_t x[32], sstatus, satp;   /* 原通用寄存器、原状态、原根，共 272 字节 */
};
_Static_assert(sizeof(struct return_state) == 272, "return state size");
static struct {
    bool active;                     /* 防止嵌套 execute */
    struct return_state saved;
    _Alignas(16) uint8_t stack[16384];
} execution;
extern int64_t enter_user(uint64_t satp, uint64_t entry, uint64_t sp,
                          uint64_t kernel_sp, struct return_state *saved);
extern void resume(void);

/* 步骤 7：把当前 frame 改成“回到内核调用者”的现场，a0 带 result。 */
static void finish_user(struct frame *f, int64_t result)
{
    space_activate_satp(execution.saved.satp);
    for (unsigned i = 0; i < 32; ++i)
        f->x[i] = execution.saved.x[i];
    f->x[10] = (uint64_t)result;
    f->sstatus = (execution.saved.sstatus & ~UINT64_C(0x122))
               | UINT64_C(0x100) | ((execution.saved.sstatus & 2) << 4);
    f->sepc = (uint64_t)(uintptr_t)resume;
    f->kernel_sp = 0;
}

/* dispatch 的最终版本见下方“实验六 · 阶段 B”：实验五阶段 C 先加入任务的 write/exit，
 * 实验六阶段 B 再改为统一的 task_syscall，并恢复短程序只处理 exit 的路径。 */

/* 步骤 5：检查用户入口与栈，保存内核状态后进入用户态，返回时写 reason/status。 */
int32_t oslab_space_execute(void *space, uint64_t entry, uint64_t sp,
                            struct oslab_user_result *out)
{
    /* 进入用户态前检查；失败不改 out。 */
    if (space == NULL || out == NULL || ((uintptr_t)out & 7) ||
        entry < UINT64_C(0x10000) || entry >= UINT64_C(0x3fffff0000) ||
        (entry & 1) || sp < UINT64_C(0x10000) || sp > UINT64_C(0x3fffff0000) ||
        (sp & 15))
        return -(int32_t)OSLAB_EINVAL;
    if (execution.active)
        return -(int32_t)OSLAB_EBUSY;
    execution.active = true;
    uint64_t root = ((Space *)space)->root;
    uint64_t satp = (UINT64_C(8) << 60) | (root >> 12);
    uint64_t top = (uint64_t)(uintptr_t)execution.stack + sizeof execution.stack;
    int64_t status = enter_user(satp, entry, sp, top, &execution.saved);
    out->status = status;                   /* 已进入过用户态：负值是故障错误码 */
    out->reason = status >= 0 ? 1U : 2U;
    execution.active = false;
    return 0;
}

void oslab_uart_put(uint8_t byte)
{
    volatile uint8_t *uart = (volatile uint8_t *)(uintptr_t)OSLAB_UART0_BASE;
    while ((uart[5] & 0x20u) == 0) { }   /* 等 THRE */
    uart[0] = byte;                      /* 写 THR */
}

int32_t oslab_uart_try_get(void)
{
    volatile uint8_t *uart = (volatile uint8_t *)(uintptr_t)OSLAB_UART0_BASE;
    if ((uart[5] & 0x01u) == 0) return -1;   /* DR=0：立即返回 -1 */
    return (int32_t)uart[0];                 /* 只读一次 RBR */
}

void oslab_uart_flush(void)
{
    volatile uint8_t *uart = (volatile uint8_t *)(uintptr_t)OSLAB_UART0_BASE;
    while ((uart[5] & 0x40u) == 0) { }   /* 等 TEMT */
}

/* ============================================================================
 * 实验五 · 阶段 A（步骤 1–2）：小端读取、溢出检查与 ELF 校验
 * 只读文件头和程序头表，把各 PT_LOAD 收进 img.loads[]；本阶段不分配任何页。
 * ========================================================================== */
/* 小端：低地址字节是低位；先扩成无符号的较宽类型再移位，不依赖文件对齐。 */
static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (uint16_t)p[1] << 8);
}
static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)read_le16(p) | (uint32_t)read_le16(p + 2) << 16;
}
static uint64_t read_le64(const uint8_t *p)
{
    return (uint64_t)read_le32(p) | (uint64_t)read_le32(p + 4) << 32;
}
/* 无符号加法回绕检查：a+b 小于 a 就说明溢出；false 时 out 不可用。 */
static bool add_ok(uint64_t a, uint64_t b, uint64_t *out)
{
    *out = a + b;
    return *out >= a;
}
/* ELF 的权限位（R=4/RX=5/RW=6）只作判断；段表保存装载所需的最小信息。 */
enum { PT_LOAD = 1, ELF_R = 4, ELF_RX = 5, ELF_RW = 6 };
struct segment { uint64_t offset, filesz, va, page_end; uint32_t flags; };
struct image { uint64_t entry; unsigned count; struct segment loads[16]; };

/* 只读：文件头/程序头/段/入口全查完才返回 true */
static bool parse_elf(const uint8_t *f, uint64_t size, struct image *img)
{
    /* ① 64 位小端 ELF、RISC-V、可执行文件、64 字节文件头、56 字节程序头。 */
    static const uint8_t magic[7] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    if (f == NULL || size < 64 || memcmp(f, magic, sizeof magic) != 0) return false;
    if (read_le16(f + 16) != 2 || read_le16(f + 18) != 243 ||
        read_le32(f + 20) != 1 || read_le16(f + 52) != 64 ||
        read_le16(f + 54) != 56) return false;

    /* ② 先从文件头数出整张程序头表，表格本身必须完整位于文件内。 */
    uint64_t phoff = read_le64(f + 32), phnum = read_le16(f + 56), phend;
    if (phnum == 0 || phnum > 16 || phoff < 64 ||
        !add_ok(phoff, phnum * 56, &phend) || phend > size) return false;

    img->entry = read_le64(f + 24);
    img->count = 0;
    bool entry_ok = false;                 /* 等全部程序头查完，才决定入口是否有效 */
    for (uint64_t i = 0; i < phnum; ++i) {
        const uint8_t *p = f + phoff + i * 56;   /* 程序头内字段从这里数，不再加 phoff */
        uint32_t type = read_le32(p);
        if (type == 0 || type == 6 || type == 0x6474e551) continue; /* NULL/PHDR/GNU_STACK */
        if (type != PT_LOAD) return false;                 /* INTERP/DYNAMIC/TLS/未知 */

        uint32_t flags = read_le32(p + 4);
        uint64_t off = read_le64(p + 8), va = read_le64(p + 16);
        uint64_t filesz = read_le64(p + 32), memsz = read_le64(p + 40);
        uint64_t align = read_le64(p + 48), fend, vend;
        /* ③ 文件区间和内存区间都用加法溢出检查；BSS 允许 filesz<memsz。 */
        if (filesz > memsz || memsz == 0 || !add_ok(off, filesz, &fend) ||
            fend > size || !add_ok(va, memsz, &vend) ||
            va < UINT64_C(0x10000) || vend > UINT64_C(0x3ffffdf000) ||
            (va & 4095) != 0 ||
            (flags != ELF_R && flags != ELF_RX && flags != ELF_RW)) return false;
        /* p_align 为 0/1 不约束；否则须为 2 的幂，且文件偏移与虚址模它同余。 */
        if (align > 1 && ((align & (align - 1)) != 0 || va % align != off % align))
            return false;

        /* ④ 向上取整到页界；按原顺序比较，后一段只能从前一段的页界或更高处开始。 */
        uint64_t page_end = (vend + 4095) & ~UINT64_C(4095);
        if ((va <= OSLAB_RTC_BASE && OSLAB_RTC_BASE < page_end) ||
            (va <= OSLAB_UART0_BASE && OSLAB_UART0_BASE < page_end)) return false;
        if (img->count > 0 && img->loads[img->count - 1].page_end > va) return false;

        struct segment *s = &img->loads[img->count++];
        s->offset = off; s->filesz = filesz; s->va = va;
        s->page_end = page_end; s->flags = flags;
        /* ⑤ 入口必须为偶数，且落在某个可执行段“来自文件”的字节内。 */
        if (flags == ELF_RX && img->entry >= va && img->entry - va < filesz)
            entry_ok = true;
    }
    return img->count > 0 && entry_ok && (img->entry & 1) == 0;
}



/* ============================================================================
 * 实验五 · 阶段 B（步骤 3–4）：按页装入 PT_LOAD、建立用户栈和初始帧
 * 实验四没有 space_new_page，本阶段补上；parse_elf → load_segment → 栈 → elf_load。
 * ========================================================================== */
struct loaded_program { Space *space; uint64_t entry, sp; };  /* 一次装载的结果 */

/* 本章新增：分配清零页 → 经 kernel_ptr 填本页文件字节 → 按最终权限映射。
 * n==0 时不碰 source（BSS/页尾就是零）；映射失败时页仍归调用者，要归还。 */
static int32_t space_new_page(Space *space, uint64_t va, uint64_t flags,
                              const void *source, size_t n)
{
    uint64_t pa;
    int32_t rc = oslab_page_alloc(&pa);
    if (rc != 0) return rc;
    if (n != 0) memcpy(kernel_ptr(pa), source, n);
    rc = oslab_space_map(space, va, pa, flags);
    if (rc != 0) (void)oslab_page_free(pa);   /* 没交给空间，这张页还归调用者 */
    return rc;
}
static int32_t load_segment(Space *space, const uint8_t *file, const struct segment *s)
{
    /* ELF 的 4/5/6 与课程内存接口的 U|R/W/X 位值不同，只能按白名单翻译。 */
    uint64_t flags = OSLAB_MEM_USER | OSLAB_MEM_READ;
    if (s->flags == ELF_RX) flags |= OSLAB_MEM_EXEC;
    if (s->flags == ELF_RW) flags |= OSLAB_MEM_WRITE;
    /* 按 p_memsz 的页界循环；每页只抄它自己落在 p_filesz 内的那一段。 */
    for (uint64_t va = s->va; va < s->page_end; va += 4096) {
        uint64_t within = va - s->va;             /* 页首在段内的偏移 */
        uint64_t n = within < s->filesz ? s->filesz - within : 0;  /* BSS 页为 0 */
        if (n > 4096) n = 4096;                   /* 一页最多只抄 4096 字节 */
        int32_t rc = space_new_page(space, va, flags,
                                    n ? file + s->offset + within : NULL, (size_t)n);
        if (rc != 0) return rc;
    }
    return 0;
}
static int32_t elf_load(const uint8_t *file, uint64_t size, struct loaded_program *out)
{
    struct image img;
    if (!parse_elf(file, size, &img)) return -OSLAB_ENOEXEC;  /* 先只读校验，不占页 */
    Space *space;
    int32_t rc = space_new(&space);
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
    uint64_t sp = OSLAB_USER_STACK_TOP - 32;   /* 0x3ffffeffe0，16 字节对齐 */
    uint64_t frame[3] = {0, 0, 0};               /* argc、argv[0]、envp[0] 三个 0 */
    if (oslab_space_copy_out(space, sp, frame, sizeof frame) != (int64_t)sizeof frame) {
        rc = -OSLAB_EIO;
        goto fail;
    }
    /* 实验六 · 阶段 A：最高段按 va 排序，最后一段的 page_end 就是堆起点；
     * 只算 PT_LOAD 的 p_memsz 页界，不把用户栈算进去（hello-c 为 0x13000）。 */
    rc = oslab_space_brk_init(space, img.loads[img.count - 1].page_end);
    if (rc != 0) goto fail;
    out->space = space;
    out->entry = img.entry;
    out->sp = sp;
    return 0;
fail:
    space_destroy(space);                       /* 已映进空间的页/页表一并回收；未映射页在 space_new_page 已还 */
    return rc;
}



/* ============================================================================
 * 实验六 · 阶段 A（步骤 1–2）：用户堆的起点与按字节移动的堆尾
 * Space 的 heap_min/heap_break 与 space_new/elf_load 的初始化已在上方原处补上；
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
 * 实验五 · 阶段 C（步骤 5–6）：单槽任务、write/exit 与回收
 * 单槽 task 和 create/address_space/run/join、write/exit 处理由本阶段引入。
 * ========================================================================== */
/* ============================================================================
 * 实验六 · 阶段 B（步骤 3）：任务自己的内核栈、yield 后从原现场继续
 * 在上一阶段的 task 上原位扩展：加 context/stack，把 running 改名为 current，
 * create 补初始 context；新增 enter/return_to_caller/run_once/task_syscall，
 * 并把 run 改为循环 run_once。以下保留两阶段完成后的最终形态。
 * ========================================================================== */
#define TASK_KSTACK (32U * 1024U)          /* 仅一个槽；yield 时陷阱帧+调用栈都留在它上面 */
struct context { uint64_t ra, sp, s[12]; }; /* 112 字节：ra@0，sp@8，s0..s11@16..104 */
struct task {
    bool present, current, exited;          /* 槽被占 / 正在用 CPU / 已有终态 */
    uint64_t id;
    int32_t status;
    uint32_t reason;
    struct loaded_program program;
    struct context context;                 /* 内核现场；第一次 ra=enter、sp=stack高端 */
    _Alignas(16) uint8_t stack[TASK_KSTACK];/* 任务内核栈向低地址长，16 字节对齐 */
};
static struct task task;
static uint64_t next_id = 1;                /* 实验五已有；清槽时不清它 */
static struct context caller;               /* 唯一 run_once 调用者的内核现场 */
static void *task_current_space(void) { return task.current ? task.program.space : NULL; }

extern void oslab_task_switch(struct context *old, const struct context *next);
extern _Noreturn void oslab_task_enter(uint64_t entry, uint64_t sp,
                                       uint64_t kernel_sp, uint64_t argc);
static _Noreturn void enter(void)
{
    uint64_t kernel_sp;
    __asm__ volatile("mv %0, sp" : "=r"(kernel_sp)); /* 当前已是在 task.stack 内 */
    oslab_task_enter(task.program.entry, task.program.sp, kernel_sp, 0);
}
int32_t oslab_task_create(const uint8_t *elf, uint64_t elf_bytes, uint64_t *out_task)
{
    if (out_task == NULL) return -OSLAB_EINVAL;
    *out_task = 0;
    if (elf == NULL || elf_bytes > INT64_MAX) return -OSLAB_EINVAL;
    if (task.present) return -OSLAB_EAGAIN;
    if (next_id > INT64_MAX) return -OSLAB_EOVERFLOW;
    struct loaded_program p;
    int32_t rc = elf_load(elf, elf_bytes, &p);
    if (rc != 0) return rc;
    memset(&task, 0, sizeof task);
    task.present = true;
    task.id = next_id++;
    task.program = p;
    task.context.ra = (uintptr_t)enter;        /* 首次 switch 的 ret 跳到 enter */
    task.context.sp = (uintptr_t)task.stack + sizeof task.stack; /* 栈从高地址向低地址用 */
    *out_task = task.id;
    return 0;
}

int32_t oslab_task_address_space(uint64_t id, void **out_space)
{
    if (out_space == NULL) return -OSLAB_EINVAL;
    if (!task.present || task.id != id) return -OSLAB_ENOENT;  /* 不命中不改 out */
    *out_space = task.program.space;           /* 借出，仍归任务所有 */
    return 0;
}
int32_t oslab_task_join(uint64_t id, int32_t *out_status, uint32_t *out_reason)
{
    if (out_status == NULL || out_reason == NULL) return -OSLAB_EINVAL;
    if (!task.present || task.id != id) return -OSLAB_ENOENT;
    if (!task.exited) {
        int32_t rc = oslab_task_run();          /* 没跑过就先跑到结束；已退出可直接回收 */
        if (rc != 0) return rc;
    }
    int32_t rc = space_destroy((Space *)task.program.space);  /* 内部接口，不走禁止借用的包装 */
    if (rc != 0) return rc;
    *out_status = task.status;                  /* 回收成功后才写输出并清槽 */
    *out_reason = task.reason;
    memset(&task, 0, sizeof task);
    return 0;
}
int32_t oslab_space_destroy(void *handle)
{
    if (handle == NULL) return -OSLAB_EINVAL;
    if (task.present && handle == task.program.space) return -OSLAB_EPERM; /* 任务空间只能 join 回收 */
    return space_destroy((Space *)handle);
}
static int32_t user_range_check(void *space, uint64_t va, uint64_t length, bool to_user)
{
    return user_validate((Space *)space, va, length, to_user); /* 只是一行短别名 */
}
static int64_t task_write(uint64_t fd, uint64_t va, uint64_t count)
{
    if (fd != 1 && fd != 2) return -OSLAB_EBADF;
    if (count == 0) return 0;                  /* 0 字节不访问 va */
    void *space = task_current_space();
    int32_t rc = user_range_check(space, va, count, false);   /* 整段先验：-75 回绕，-14 不可读 */
    if (rc != 0) return rc;
    uint8_t buf[128];
    for (uint64_t done = 0; done < count;) {
        uint64_t n = count - done;
        if (n > sizeof buf) n = sizeof buf;
        if (oslab_space_copy_in(space, buf, va + done, n) != (int64_t)n)
            fatal("write copy_in");
        for (uint64_t i = 0; i < n; ++i) oslab_uart_put(buf[i]);
        done += n;
    }
    return (int64_t)count;                     /* 整段发完才返回 count */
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
