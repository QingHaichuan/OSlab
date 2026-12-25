/** @file
 * @brief exp2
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

/* 向内核堆借 32 字节 */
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

/* SBI + 设一次闹钟*/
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

static void show_platform(void)
{
    oslab_printf("RAM=[0x%x,0x%x) UART=0x%x Hz=%u\n", (unsigned)OSLAB_RAM_BASE, (unsigned)OSLAB_RAM_END, (unsigned)OSLAB_UART0_BASE, (unsigned)OSLAB_TIMEBASE_FREQUENCY_HZ);
}

/* 从内核里读文件 */
extern unsigned char __ramdisk_start[];
extern const unsigned char __ramdisk_used_end[];

static void read_version(void)
{
    uintptr_t start = (uintptr_t)__ramdisk_start;
    uintptr_t end = (uintptr_t)__ramdisk_used_end;
    if (end >= start && end - start > 8)
        oslab_printf("version byte=%u\n", (unsigned)__ramdisk_start[8]);
}

/*  */
static void try_course_input(void)
{
    size_t count = oslab_course_input_count();
    size_t i = 0;
    while (i < count && oslab_course_input_size(i) == 0) ++i;
    if (i == count) { oslab_printf("no course input\n"); return; }

    const char *name = oslab_course_input_name(i);
    size_t n = oslab_course_input_size(i);
    uint8_t *buf = oslab_heap_alloc(n, 16);
    if (name == NULL || buf == NULL) { oslab_printf("input alloc failed\n"); return; }

    for (size_t k = 0; k < n; ++k) buf[k] = 0x5a;   /* 先填统一的标记值 */
    int64_t short_rc = oslab_course_input_copy(name, buf, n - 1);
    int unchanged = 1;
    for (size_t k = 0; k < n; ++k)
        if (buf[k] != 0x5a) unchanged = 0;
    int64_t full_rc = oslab_course_input_copy(name, buf, n);

    oslab_printf("input=%s size=%u short=%d unchanged=%d copy=%d\n",
                 name, (unsigned)n, (int)short_rc, unchanged, (int)full_rc);
    oslab_heap_free(buf);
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
    oslab_printf("heap=%u\n", (unsigned)oslab_heap_usable_bytes());  /* 16777216 */
    read_version();
    try_course_input();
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
