/* 实验十二：先映射 Virtio 窗口，再按构建选项进入验收或手动演示。 */
#include "graphics.h"
#include <oslab/judge.h>

enum lab12_mode {
    demo_judge, demo_mmio, demo_draw, demo_frame, demo_keys, demo_shell,
    demo_dma, demo_solid, demo_minimum, demo_empty, demo_press, demo_overflow, demo_mgba
};
#if __has_include("../build/lab12_mode.h")
#include "../build/lab12_mode.h"
#else
#define LAB12_MODE demo_judge
#endif

/* 第 316 页。BGRA 顺序，蓝底右上方是一个 16 × 16 的黄色方块。 */
static int32_t draw(void)
{
    static uint8_t pixels[48][80][4];
    for (size_t y = 0; y < 48; ++y) {
        for (size_t x = 0; x < 80; ++x) {
            bool yellow = x >= 56 && x < 72 && y >= 4 && y < 20;
            pixels[y][x][0] = yellow ? 0 : 255;
            pixels[y][x][1] = yellow ? 255 : 0;
            pixels[y][x][2] = yellow ? 255 : 0;
            pixels[y][x][3] = 255;
        }
    }
    return oslab_display_present((const uint8_t *)pixels, sizeof pixels, 80, 48);
}

static int32_t show_picture(enum lab12_mode mode)
{
    /* frame 让用户程序提交蓝图后把原数组改红。graphics 还会演示空读与按键。 */
    int32_t rc = mode == demo_draw ? draw() :
                 teaching_run(mode == demo_frame ? "frame" : "graphics");
    oslab_printf("draw=%d\n", rc);
    if (!rc) {
        oslab_printf("看完后，在串口终端按回车。\n");
        int32_t key;
        do { key = oslab_uart_try_get(); } while (key != '\r' && key != '\n');
    }
    return rc;
}

static int32_t shell_session(void)
{
    int32_t rc = mount_course();
    if (rc) return rc;
    /* play move 和课程盘自带的 mgba 都经由实验十的前台任务机制启动。 */
    rc = teaching_run("install-play");
    if (!rc) {
        oslab_printf("[实验十二] 在串口输入命令，在图形窗口按键，exit 退出 shell。\n");
        rc = run_shell();
    }
    int32_t end = oslab_minifs_unmount();
    return rc ? rc : end;
}

static void manual_demo(enum lab12_mode mode)
{
    int32_t start = oslab_display_start();
    oslab_printf("start=%d\n", start);
    if (start) return;
    int32_t rc = mode == demo_shell ? shell_session() : show_picture(mode);
    /* 即使用户程序或挂载出错，仍然要让设备复位并收回已借出的 DMA 页。 */
    int32_t stop = oslab_display_stop();
    if (mode == demo_shell) oslab_printf("session=%d stop=%d\n", rc, stop);
    else oslab_printf("stop=%d\n", stop);
}

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) fatal("map pool failed");
    map_devices();
    scan_devices();
    timer_start();

    const enum lab12_mode mode = LAB12_MODE;
    /* 键盘会占用两张 DMA 页。只在涉及输入的演示和测试前启动。 */
    if (mode == demo_judge || mode == demo_keys || mode == demo_shell ||
        mode == demo_empty || mode == demo_press || mode == demo_overflow || mode == demo_mgba) {
        keyboard_ready = keyboard_window && oslab_input_start(&keyboard, keyboard_window, 1);
        if (!keyboard_ready) oslab_printf("keyboard start failed\n");
    }

    /* 第 343 页。验收自带镜像、显示和自动输入，测试返回后直接关机。
       单项入口对应第 312、326、345–347 页的分步检查，不需要改源码。 */
    switch (mode) {
    case demo_judge:
        oslab_judge_lab_12_testcase();
        break;
    case demo_dma:
        oslab_judge_lab_12_case_graphics_dma_alignment_translation_oom_testcase();
        break;
    case demo_solid:
        oslab_judge_lab_12_case_graphics_frame_solid_copy_testcase();
        break;
    case demo_minimum:
        oslab_judge_lab_12_case_graphics_frame_minimum_testcase();
        break;
    case demo_empty:
        oslab_judge_lab_12_case_graphics_input_empty_testcase();
        break;
    case demo_press:
        oslab_judge_lab_12_case_graphics_input_keyboard_a_press_release_testcase();
        break;
    case demo_overflow:
        oslab_judge_lab_12_case_graphics_input_overflow_recover_testcase();
        break;
    case demo_mgba:
        oslab_judge_lab_12_case_graphics_mgba_rom_load_display_input_testcase();
        break;
    case demo_mmio:
        break;  /* 只看扫描结果。 */
    case demo_draw:
    case demo_frame:
    case demo_keys:
    case demo_shell:
        manual_demo(mode);
        break;
    }
    /* 启动失败时驱动也可能已发布队列，保留原对象直到确认复位。 */
    if (keyboard.ops && !oslab_input_stop(&keyboard)) oslab_printf("keyboard stop failed\n");
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
