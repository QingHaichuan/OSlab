/** @file
 * @brief exp1
 */
#include <oslab/framework.h>
#include <oslab/judge.h>
#include <oslab/lab_api.h>

typedef uint64_t (*Callback)(uint64_t);
extern uint64_t oslab_linking_external_add(uint64_t x);
extern uint64_t oslab_linking_external_callback(uint64_t x, Callback f);

static unsigned calls;    /* 回调次数 */

static uint64_t triple(uint64_t x)
{
    ++calls;
    return x * 3;
}

static void try_input(uint64_t x)
{
    calls = 0;                          /* 每次输入重新计数 */
    uint64_t direct = oslab_linking_external_add(x);
    uint64_t back = oslab_linking_external_callback(x, triple);
    oslab_printf("x=%u direct=%u callback=%u calls=%u\n", (unsigned)x, (unsigned)direct, (unsigned)back, calls);
}

static void try_heap(void)
{
    uint8_t *p = oslab_heap_alloc(32, 16);   
    if (!p) {
        oslab_printf("alloc failed\n");
        return;
    }
    p[31] = 90;                              /* 末字节 */
    unsigned last = p[31];                   /* 释放前先抄出来 */
    unsigned low = (unsigned)((uintptr_t)p & 15u);
    oslab_heap_free(p);                      
    oslab_printf("low=%u last=%u\n", low, last);
}

static void show_platform(void)
{
    oslab_printf("RAM=[0x%x,0x%x) UART=0x%x Hz=%u\n", (unsigned)OSLAB_RAM_BASE, (unsigned)OSLAB_RAM_END, (unsigned)OSLAB_UART0_BASE, (unsigned)OSLAB_TIMEBASE_FREQUENCY_HZ);
}

static void try_sbi(void)
{
    OslabSbiRet v = oslab_sbi_base_get_spec_version();
    OslabSbiRet t = oslab_sbi_base_probe_extension(OSLAB_SBI_EID_TIME);
    OslabSbiRet s = oslab_sbi_base_probe_extension(OSLAB_SBI_EID_SRST);
    if (!v.error) {
        oslab_printf("SBI=0x%x\n", (unsigned)v.value);
    }
    if (!t.error && !s.error) {
        oslab_printf("TIME=%d SRST=%d\n", t.value != 0, s.value != 0);
    }
    uint64_t now;
    __asm__ volatile("rdtime %0" : "=r"(now));
    if (!t.error && t.value && now < UINT64_MAX - 50000) {
        OslabSbiRet set = oslab_sbi_time_set_timer(now + 50000);
        OslabSbiRet off = oslab_sbi_time_set_timer(UINT64_MAX);
        oslab_printf("set=%d cancel=%d\n", (int)set.error, (int)off.error);
    }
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
    try_input(7);
    try_input(9);
    try_heap();
    try_heap();
    show_platform();
    try_sbi();

    oslab_judge_lab_2_testcase();          /* exp2测试 */
    oslab_printf("Hello,World!\n");        /* 确认回到了调用点 */
    oslab_uart_flush();                    /* 关机前排空串口 */
    (void)oslab_sbi_system_reset(0, 0);    /* 关机 */

    for (;;) {
        __asm__ volatile("wfi" ::: "memory");
    }
}
