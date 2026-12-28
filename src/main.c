/**
 * @file
 * @brief exp3\exp4\exp5\exp6\exp7\exp8\exp9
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
 * 实验五 · 阶段 B（步骤 3–4）：按页装入 PT_LOAD、建立用户栈和初始帧
 * 实验四没有 space_new_page，本阶段补上；parse_elf → load_segment → 栈 → elf_load。
 * ========================================================================== */
struct loaded_program { Space *space; uint64_t entry, sp, argc; };  /* 一次装载的结果 */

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
 * 实验七 · 阶段 A（步骤 1–2）：带参任务、任务表与轮转基础
 * 每个任务拥有自己的程序映像、内核现场和 32 KiB 内核栈；就绪队列按 FIFO 存槽号，
 * yield 时当前任务回到队尾，run_once 在一次交回后返回，join 等到目标退出再回收。
 * 本阶段还没有时钟抢占、sleep 或输入等待。
 * ========================================================================== */
#define TASK_SLOTS 4U
#define TASK_KSTACK (32U * 1024U)
#define NO_EVENT UINT64_MAX
#define QUANTUM_TICKS UINT64_C(10000)       /* time 10 MHz：1 ms = 10000 拍 */
enum task_state { T_FREE, T_READY, T_RUNNING, T_SLEEPING, T_WAIT_INPUT, T_WAIT_QUEUE, T_EXITED };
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
static void mq_task_exit(uint64_t id);
static int64_t minifs_syscall(struct frame *f);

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
        if (tasks[i].state == T_SLEEPING || tasks[i].state == T_WAIT_INPUT ||
            tasks[i].state == T_WAIT_QUEUE) return true;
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
    mq_task_exit(t->id);                       /* 删除自己拥有的队列并清理等待名单 */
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

/* ============================================================================
 * 实验五/六留下的用户缓冲区读写：write 先整段验权再分批发送，供 task_syscall 调用。
 * ========================================================================== */
static int32_t user_range_check(void *space, uint64_t va, uint64_t length, bool to_user)
{
    return user_validate((Space *)space, va, length, to_user);
}
static int64_t task_write(uint64_t fd, uint64_t va, uint64_t count)
{
    if (fd != 1 && fd != 2) return -OSLAB_EBADF;
    if (count == 0) return 0;
    void *space = task_current_space();
    int32_t rc = user_range_check(space, va, count, false);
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
    return (int64_t)count;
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
    case OSLAB_SYS_MQ_CREATE:
    case OSLAB_SYS_MQ_SEND:
    case OSLAB_SYS_MQ_RECV:
    case OSLAB_SYS_MQ_DESTROY:
        result = mq_syscall(f);
        break;
    case OSLAB_SYS_FILE_CREATE:
    case OSLAB_SYS_FILE_DELETE:
    case OSLAB_SYS_FILE_READ:
    case OSLAB_SYS_FILE_WRITE:
        result = minifs_syscall(f);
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

/* ============================================================================
 * 实验九 · 阶段 A（步骤 1）：MiniFS 挂载、换根、卸载与 lookup
 * 阶段 A 只读内存镜像、不写镜像：先只读校验完整头/目录项/数据槽布局，最后才
 * 替换当前根；lookup 按长度和字节找文件名，返回镜像内部起始地址与实际长度。
 * ========================================================================== */
struct minifs {
    uint8_t *image;      /* NULL 表示未挂载 */
    uint32_t count;      /* entry_count，含空闲项 */
    uint32_t slot_size;  /* 普通槽容量：创建普通文件时用 */
};
static struct minifs fs;

/* 64 字节目录项内的固定偏移；名称按“长度 + 字节”处理，不当作 C 字符串。 */
enum { ST_STATE = 0, ST_NAME_LEN = 1, ST_FILE_LEN = 4, ST_NAME = 8,
       ST_SLOT = 56, ST_CAP = 60 };

/* 保留区、目录表对齐填充和名称尾部必须全零。 */
static bool all_zero(const uint8_t *p, uint64_t n)
{
    for (uint64_t i = 0; i < n; ++i)
        if (p[i]) return false;
    return true;
}
/* MiniFS 名称只认 ASCII 字母和数字，不依赖 locale。 */
static bool alnum(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
}
/* 首字节只能为字母数字；其余还可用 . _ -；长度 1..48 字节。 */
static bool name_ok(const uint8_t *name, uint64_t n)
{
    if (n == 0 || n > 48 || !alnum(name[0])) return false;
    for (uint64_t i = 1; i < n; ++i)
        if (!alnum(name[i]) && name[i] != '.' && name[i] != '_' && name[i] != '-')
            return false;
    return true;
}
/* 第 i 个目录项 = 64 字节镜像头 + i * 64，空项也占等宽位置。 */
static uint8_t *entry_at(uint64_t i)
{
    return fs.image + 64 + i * 64;
}

/* 挂载是事务：只用局部值验证候选镜像，最后一次性提交当前根，失败不改 fs/镜像。 */
int32_t oslab_minifs_mount(void *image, uint64_t image_bytes)
{
    uint8_t *p = image;
    static const uint8_t magic[8] = OSLAB_MINIFS_MAGIC_INITIALIZER;
    if (!p || image_bytes < 64) return -22;
    if (image_bytes > INT64_MAX || image_bytes > UINT64_MAX - (uintptr_t)p)
        return -22;                 /* 长度或首尾地址越界，不能开始读镜像 */
    /* 魔数、版本、头/项/名称宽度、表起点和 flags/保留字段逐项核对。 */
    if (memcmp(p, magic, 8) != 0 || read_le16(p + 8) != 2 ||
        read_le16(p + 10) != 64 || read_le16(p + 12) != 64 ||
        read_le16(p + 14) != 48 || read_le64(p + 24) != 64 ||
        read_le32(p + 48) != 0 || read_le32(p + 52) != 0 ||
        read_le64(p + 56) != 0)
        return -22;

    uint64_t count = read_le32(p + 16), ordinary = read_le32(p + 20);
    /* 目录不能为空；普通槽容量必须为非零的 4096 倍数。 */
    if (count == 0 || ordinary == 0 || ordinary % 4096 != 0) return -22;
    /* 目录表末尾向上按页对齐得到数据区起点，声明的偏移/总长必须一致。 */
    uint64_t table_end = 64 + count * 64;
    if (table_end > image_bytes) return -22;
    uint64_t data = (table_end + 4095) & ~(uint64_t)4095;
    if (data > image_bytes || read_le64(p + 32) != data ||
        read_le64(p + 40) != image_bytes ||
        !all_zero(p + table_end, data - table_end))
        return -22;

    /* 从数据起点逐项走：每个槽必须紧接上一槽，最后恰好走到 image_bytes。 */
    uint64_t next = data;
    for (uint64_t i = 0; i < count; ++i) {
        uint8_t *e = p + 64 + i * 64;
        uint64_t start = read_le32(e + ST_SLOT), cap = read_le32(e + ST_CAP);
        /* 先验槽起点、容量非零/页对齐/不越界，再读该项状态。 */
        if (start != next || cap == 0 || cap % 4096 != 0 ||
            cap > image_bytes - start)
            return -22;
        next = start + cap;
        /* 空闲项仍占一个槽：仅前 56 字节必须全零，最后 8 字节保留槽布局。 */
        if (e[ST_STATE] == 0) {
            if (!all_zero(e, 56)) return -22;
            continue;
        }

        /* 已用项只允许 state=1；验保留字节、长度不超容量、名称/尾零和重名。 */
        uint64_t n = e[ST_NAME_LEN];
        if (e[ST_STATE] != 1 || e[2] != 0 || e[3] != 0 ||
            read_le32(e + ST_FILE_LEN) > cap || !name_ok(e + ST_NAME, n) ||
            !all_zero(e + ST_NAME + n, 48 - n))
            return -22;
        for (uint64_t j = 0; j < i; ++j) {
            uint8_t *q = p + 64 + j * 64;
            if (q[ST_STATE] == 1 && q[ST_NAME_LEN] == n &&
                memcmp(q + ST_NAME, e + ST_NAME, (size_t)n) == 0)
                return -22;         /* 重名 */
        }
    }
    /* 槽必须刚好铺到镜像末尾：短一字节或多一字节（哪怕为零）都拒绝。 */
    if (next != image_bytes) return -22;

    /* 全部检查通过后才提交当前根；之前任何失败都没有改 fs，也没有写镜像。 */
    fs.image = p;
    fs.count = (uint32_t)count;
    fs.slot_size = (uint32_t)ordinary;
    return 0;
}

/* 只解除借用并清当前根；镜像内存归调用者，不释放、不清文件内容。 */
int32_t oslab_minifs_unmount(void)
{
    memset(&fs, 0, sizeof fs);
    return 0;
}
/* 只比较已用项，先比长度再按字节 memcmp；不依赖 NUL 终止。 */
static uint8_t *find_entry(const uint8_t *name, uint64_t n)
{
    for (uint64_t i = 0; i < fs.count; ++i) {
        uint8_t *e = entry_at(i);
        if (e[ST_STATE] == 1 && e[ST_NAME_LEN] == n &&
            memcmp(e + ST_NAME, name, (size_t)n) == 0)
            return e;
    }
    return NULL;
}
/* 先验输出指针非空并清成 NULL/0，再验名称；未挂载或找不到统一 -2。 */
int32_t oslab_minifs_lookup(const uint8_t *name, uint64_t n,
                            const uint8_t **out_file, uint64_t *out_bytes)
{
    if (!out_file || !out_bytes) return -22;
    *out_file = NULL;
    *out_bytes = 0;
    if (!name || !name_ok(name, n)) return -22;

    /* 名称已通过校验；按长度和字节查找，未挂载或找不到都返回 -2。 */
    uint8_t *e = find_entry(name, n);
    if (!e) return -2;
    *out_file = fs.image + read_le32(e + ST_SLOT);
    *out_bytes = read_le32(e + ST_FILE_LEN);  /* 实际长度，不是 capacity */
    return 0;
}

/* ============================================================================
 * 实验九 · 阶段 B（步骤 2）：用户程序的整文件创建、删除、读取与覆盖写
 * 系统调用 1028–1031 通过 minifs_syscall 分派；先验挂载/名称/文件项，再检查
 * 容量和真正要访问的用户数据区。所有检查通过后才改镜像，失败不留下半个文件。
 * ========================================================================== */
/* 写回目录项的 file_length 时用；按小端逐字节写，不要求指针对齐。 */
static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* 重名先返回 -17；否则取编号最小、空闲且容量等于普通槽容量的项。 */
static int64_t file_create(const uint8_t *name, uint64_t n, uint8_t *existing)
{
    if (existing) return -17;
    for (uint64_t i = 0; i < fs.count; ++i) {
        uint8_t *e = entry_at(i);
        if (e[ST_STATE] == 0 && read_le32(e + ST_CAP) == fs.slot_size) {
            e[ST_STATE] = 1;                /* 建成空文件：长度清零，名称尾部补零 */
            e[ST_NAME_LEN] = (uint8_t)n;
            write_le32(e + ST_FILE_LEN, 0);
            memcpy(e + ST_NAME, name, (size_t)n);
            memset(e + ST_NAME + n, 0, 48 - n);
            return 0;
        }
    }
    return -28;
}
/* 只清目录项前 56 字节；最后 8 字节的槽偏移和容量保留，供以后复用。 */
static void file_delete(uint8_t *e)
{
    memset(e, 0, 56);
}
/* 按 file_length 而非 capacity 读；容量不足 -90 时不触碰用户缓冲。 */
static int64_t file_read(void *space, uint8_t *e, uint64_t dst, uint64_t capacity)
{
    uint64_t n = read_le32(e + ST_FILE_LEN);
    if (capacity < n) return -90;
    /* 只写入实际文件长度；空文件时 n==0，copy_out 不访问 dst。 */
    int64_t rc = oslab_space_copy_out(space, dst,
                                      fs.image + read_le32(e + ST_SLOT), n);
    return rc < 0 ? rc : (int64_t)n;
}
/* 先比槽容量（-27），再整段复制用户源区；只有复制成功后才发布新 file_length。 */
static int64_t file_write(void *space, uint8_t *e, uint64_t src, uint64_t n)
{
    if (n > read_le32(e + ST_CAP)) return -27;
    uint8_t *dst = fs.image + read_le32(e + ST_SLOT);
    int64_t rc = oslab_space_copy_in(space, dst, src, n);
    if (rc < 0) return rc;                  /* 复制失败保留原文件与原长度 */
    write_le32(e + ST_FILE_LEN, (uint32_t)n);
    return 0;
}

/* 用户文件调用顺序：已挂载 → 名称长度 → 复制/字符 → 查找 → 具体操作；错误原样返回。 */
static int64_t minifs_syscall(struct frame *f)
{
    if (!fs.image) return -2;               /* 未挂载先于名称检查 */
    uint64_t n = f->x[11];
    /* 名称按字节计数、不含结尾 NUL：空名 -22，超过 48 字节 -36。 */
    if (n == 0) return -22;
    if (n > 48) return -36;

    /* 先在栈上复制一份名称再判字符；地址错误（-14/-75）优先保留。 */
    uint8_t name[48];
    void *space = task_current_space();
    int64_t copied = oslab_space_copy_in(space, name, f->x[10], n);
    if (copied < 0) return copied;
    if (!name_ok(name, n)) return -22;

    /* 创建用已存在项判重名；删除/读写找不到都为 -2；其余错误由具体操作返回。 */
    uint8_t *e = find_entry(name, n);
    switch (f->x[17]) {
    case OSLAB_SYS_FILE_CREATE:
        return file_create(name, n, e);
    case OSLAB_SYS_FILE_DELETE:
        if (!e) return -2;
        file_delete(e);
        return 0;
    case OSLAB_SYS_FILE_READ:
        return e ? file_read(space, e, f->x[12], f->x[13]) : -2;
    case OSLAB_SYS_FILE_WRITE:
        return e ? file_write(space, e, f->x[12], f->x[13]) : -2;
    default:
        return -38;                         /* 1035–1037 选做调用未实现 */
    }
}

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) {
        oslab_printf("map pool failed\n");
    } else {
        timer_start();
        oslab_judge_lab_9_testcase();              /* 基础 35 项：挂载 26 + 文件操作 9 */
    }
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
