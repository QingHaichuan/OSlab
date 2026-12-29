/* 实验十一：在同一个 shell 里编辑文件、连续启动命令并从失败中恢复。 */
#include "exp1_10.h"

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) fatal("map pool failed");
    timer_start();

    /* 五组综合测试自带镜像和按键。先测编辑、异常恢复、并发、生命周期和长跑，
       等测试释放完自己的资源，再挂载本次手动演示用的课程盘。 */
    oslab_judge_lab_11_testcase();
    int32_t rc = mount_course();
    if (!rc) {
        /* 跳过实验十的 files，第一次 editor notes 应创建空文件。
           选做的 play 只安装到本次内存镜像，安装失败仍允许用其他命令。 */
        int32_t play_rc = teaching_run("install-play");
        if (play_rc) oslab_printf("install-play error=%d\n", play_rc);

        oslab_printf("[实验十一] 手动演示开始，请在 oslab> 后输入命令，exit 退出。\n");
        rc = run_shell();
        /* 等 shell 退出后再卸载。同一会话的 editor、cat 和 rm 共享这份镜像。 */
        int32_t end = oslab_minifs_unmount();
        if (!rc) rc = end;
    }
    if (rc) oslab_printf("session error=%d\n", rc);
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
