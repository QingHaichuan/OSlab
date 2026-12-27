/**
 * @file
 * @brief exp3\exp4
 *
 */
#include <oslab/framework.h>
#include <oslab/lab_api.h>
#include <oslab/abi.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <pages-c.h>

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

typedef struct space { uint64_t root; } Space;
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
int32_t oslab_space_destroy(void *handle)
{ return handle == NULL ? -22 : space_destroy((Space *)handle); }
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

/* U 态只接受 exit、未知调用、时钟和同步异常；S 态时钟仍由阶段 A 处理。 */
void dispatch(struct frame *f)
{
    if (execution.active && (f->sstatus & 0x100) == 0) {
        if (f->scause == 8) {               /* U 态 ecall */
            if (f->x[17] == OSLAB_SYS_EXIT) {
                uint64_t code = f->x[10];
                finish_user(f, code <= INT32_MAX ? (int64_t)code : -OSLAB_EINVAL);
            } else {
                f->x[10] = (uint64_t)(int64_t)-OSLAB_ENOSYS;
                f->sepc += 4;               /* 只加一次 4，其它寄存器不动 */
            }
            return;
        }
        if (f->scause == CLOCK_TICK) {       /* U 态时钟：不计数，取消期限后回原 sepc */
            if (oslab_sbi_time_set_timer(UINT64_MAX).error != 0)
                fatal("cancel user clock failed");
            return;
        }
        if ((f->scause >> 63) == 0) {       /* U 态同步故障：结束本次执行 */
            finish_user(f, -OSLAB_EFAULT);
            return;
        }
    } else if ((f->sstatus & 0x100) && f->scause == CLOCK_TICK) {
        supervisor_clock();                 /* S 态时钟仍走阶段 A 的 0→3 逻辑 */
        return;
    }
    fatal("unhandled trap");
}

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
 * 实验四 · 运行与结果观察（手工演示，不计入判题）
 * A、B 在同一虚拟地址读自己的字母；A 撤销映射后用户态应缺页，
 * B 仍读到 B。演示结束会清理两个空间并把所有临时页还给页池。
 * ========================================================================== */
static const uint32_t ab_code[] = {
    0x000202b7u,   /* lui  t0, 0x20      → t0 = 0x20000 */
    0x0002c503u,   /* lbu  a0, 0(t0)     → 读 A 或 B */
    0x05d00893u,   /* addi a7, zero, 93  → exit */
    0x00000073u    /* ecall */
};

/* 代码页先 RWU 写入，再改成 RXU 映回；栈另占 0x30000 的一页。 */
static void demo_prepare(void *space)
{
    uint64_t pa;
    if (oslab_space_map_zeroed_range(space, 0x10000, 1, 11) != 0) fatal("demo: map code");
    if (oslab_space_copy_out(space, 0x10000, ab_code, sizeof ab_code) != (int64_t)sizeof ab_code)
        fatal("demo: copy code");
    if (oslab_space_unmap(space, 0x10000, &pa) != 0) fatal("demo: unmap code");
    if (oslab_space_map(space, 0x10000, pa, 13) != 0) fatal("demo: remap code RX");
    if (oslab_space_map_zeroed_range(space, 0x30000, 1, 11) != 0) fatal("demo: map stack");
}

/* 进入用户态后检查并打印 reason/status：exit 为 1，缺页等同步异常为 2。 */
static void demo_run(const char *name, void *space, uint64_t reason, int64_t status)
{
    struct oslab_user_result r = {0, 0};
    int32_t rc = oslab_space_execute(space, 0x10000, 0x31000, &r);
    oslab_printf("%s：execute=%d，reason=%u，status=%d\n", name, (int)rc,
                 (unsigned)r.reason, (int)r.status);
    if (rc != 0 || r.reason != reason || r.status != status)
        fatal("demo: unexpected execute result");
}

/* 先写两边的字母再读；切到 A 后在同一根下撤销，再次执行必须缺页。 */
static void lab4_demo(void)
{
    void *a = NULL, *b = NULL;
    if (oslab_space_create(&a) != 0 || oslab_space_create(&b) != 0)
        fatal("demo: create space");
    if (oslab_space_map_zeroed_range(a, 0x20000, 1, 11) != 0 ||
        oslab_space_map_zeroed_range(b, 0x20000, 1, 11) != 0)
        fatal("demo: map data");

    struct oslab_mapping ma, mb;
    if (oslab_space_lookup(a, 0x20000, &ma) != 0 || oslab_space_lookup(b, 0x20000, &mb) != 0 ||
        ma.physical == mb.physical)
        fatal("demo: A/B are not isolated");
    oslab_printf("A 的物理页=0x%x，B 的物理页=0x%x\n", (unsigned)ma.physical, (unsigned)mb.physical);

    uint8_t x = 'A', y = 'B', p = 0, q = 0;
    if (oslab_space_copy_out(a, 0x20000, &x, 1) != 1 ||
        oslab_space_copy_out(b, 0x20000, &y, 1) != 1 ||
        oslab_space_copy_in(a, &p, 0x20000, 1) != 1 ||
        oslab_space_copy_in(b, &q, 0x20000, 1) != 1)
        fatal("demo: copy letters");
    oslab_printf("A 读到 %c，B 读到 %c\n", p, q);
    if (p != 'A' || q != 'B') fatal("demo: copy letters wrong");

    demo_prepare(a);
    demo_prepare(b);
    demo_run("A 第一次", a, 1, 'A');
    demo_run("B 第一次", b, 1, 'B');
    if (oslab_space_activate(a) != 0) fatal("demo: activate A");
    demo_run("A 再次（同一根）", a, 1, 'A');

    uint64_t pa = 0;
    if (oslab_space_unmap(a, 0x20000, &pa) != 0) fatal("demo: unmap A data");
    demo_run("A 撤销映射后", a, 2, -OSLAB_EFAULT);
    demo_run("B 仍可读", b, 1, 'B');

    if (oslab_space_activate(NULL) != 0) fatal("demo: back to boot root");
    if (oslab_page_free(pa) != 0) fatal("demo: free unmapped page");
    if (oslab_space_destroy(b) != 0 || oslab_space_destroy(a) != 0)
        fatal("demo: destroy space");
    oslab_printf("手工演示结束\n");
}

/* ============================================================================
 * 最终入口：实验三阶段 B + 实验四
 * 先验完整页池，再做手工演示，最后联调实验三与 Sv39。
 * 当前预期：实验三 6/6；实验四 9/10 个用例、14/16 条记录。
 * ========================================================================== */
__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0)
        fatal("teaching_map_pool failed: use boot root with SIE=0");

    teaching_try_pages(kernel_ptr);              /* 阶段 A：两页写 A/B，先还一页再读另一页 */
    oslab_judge_lab_4_group_physical_pages_testcase();
    lab4_demo();                                 /* 手工演示：A/B 同址隔离与撤销映射 */
    oslab_judge_lab_3_testcase();                /* 回接实验三：用户态与 execute */
    oslab_judge_lab_4_group_sv39_testcase();

    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
