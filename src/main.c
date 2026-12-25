/** @file
 * @brief exp3
 */
#include <oslab/framework.h>
#include <oslab/judge.h>
#include <oslab/lab_api.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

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

/* 记下 scause 和 sepc */
static void report_trap(const struct frame *f)
{
    oslab_printf("[%s trap] scause=0x", (f->sstatus & 0x100) ? "S" : "U");
    oslab_printf(" sepc=0x");
    oslab_printf(" stval=0x");
    oslab_uart_put('\n');
}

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

void dispatch(struct frame* f)
{
    if ((f->sstatus & 0x100) && f->scause == 0x8000000000000005) {
        supervisor_clock();
        return ;
    }
    report_trap(f);
    fatal("unexpected trap");   /* 停止这次练习 */
}

static int timer_exercise(void)
{
    uint64_t saved_status, saved_sie;
    __asm__ volatile("csrrci %0, sstatus, 2\ncsrr %1, sie" : "=r"(saved_status), "=r"(saved_sie) :: "memory");
    trap_install();
    ticks = 0;
    oslab_printf("ticks=%u\n", (unsigned)ticks);
    uint64_t start = read_time();
    OslabSbiRet set = oslab_sbi_time_set_timer(start + UINT64_C(10000));
    if (set.error != 0) fatal("TIME set failed");
    /* sie 低5位立即数放不下 32=STIE；先开 sie，最后才开 sstatus.SIE。 */
    __asm__ volatile("csrw sie, %0\ncsrsi sstatus, 2" :: "r"(UINT64_C(32)) : "memory");
    while (ticks < 3 && read_time() - start < UINT64_C(10000000)) ; /* 循环体故意不写 ticks++ */
    __asm__ volatile("csrci sstatus, 2" ::: "memory");
    OslabSbiRet off = oslab_sbi_time_set_timer(UINT64_MAX);
    if (off.error != 0) fatal("TIME cancel failed"); /* 中断保持关闭 */
    __asm__ volatile("csrw sie, %0" :: "r"(saved_sie) : "memory");
    if (saved_status & 2)
        __asm__ volatile("csrsi sstatus, 2" ::: "memory");
    oslab_printf("ticks=%u\n", (unsigned)ticks);
    return ticks == 3 ? 0 : -1;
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

__attribute__((noreturn)) void oslab_main(void)
{
    if (timer_exercise() != 0)
        fatal("timer exercise failed");
    oslab_uart_flush();                    /* 关机前排空串口 */
    (void)oslab_sbi_system_reset(0, 0);    /* 关机 */

    for (;;) {
        __asm__ volatile("wfi" ::: "memory");
    }
}
