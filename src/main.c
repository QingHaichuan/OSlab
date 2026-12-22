/** @file
 * @brief exp1
 */
#include <oslab/framework.h>
#include <oslab/judge.h>
#include <oslab/lab_api.h>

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
    oslab_judge_lab_1_testcase();          /* 六项串口测试 */
    oslab_printf("Hello,World!\n");        /* 确认回到了调用点 */
    oslab_uart_flush();                    /* 关机前排空串口 */
    (void)oslab_sbi_system_reset(0, 0);    /* 关机 */

    /* 实验一在循环前用串口打印 Hello,World! */
    for (;;) {
        __asm__ volatile("wfi" ::: "memory");
    }
}
