#ifndef OSLAB_LAB12_GRAPHICS_H
#define OSLAB_LAB12_GRAPHICS_H

#include "devices.h"

/* 1033，指导书第 323 页。按寄存器原宽度检查，不能先把 64 位实参截成 32 位。 */
static int64_t display_submit(uint64_t src, uint64_t bytes, uint64_t width,
                              uint64_t height, uint64_t format)
{
    /* 先限制尺寸，后面的乘积最大为 3686400，不会溢出。 */
    if (format != 1 || !width || width > OSLAB_VGPU_MAX_WIDTH ||
        !height || height > OSLAB_VGPU_MAX_HEIGHT || bytes != width * height * 4)
        return -OSLAB_EINVAL;

    void *space = task_current_space();
    int32_t rc = user_range_check(space, src, bytes, false);
    if (rc) return rc;
    /* 用户数组、临时副本、显卡 DMA 页各自独立。校验失败不碰上一帧。 */
    uint8_t *frame_copy = oslab_heap_alloc(bytes, 0);
    if (!frame_copy) return -OSLAB_ENOMEM;
    int64_t copied = oslab_space_copy_in(space, frame_copy, src, bytes);
    if (copied == (int64_t)bytes) {
        /* 驱动负责不足 16 行或列时的补边，不能多读用户数据。 */
        rc = oslab_display_present(frame_copy, bytes, (uint32_t)width, (uint32_t)height);
    } else {
        rc = copied < 0 ? (int32_t)copied : -OSLAB_EFAULT;
    }
    oslab_heap_free(frame_copy);
    return rc;
}

/* 1034，指导书第 331–333 页。串口 read 和图形窗口的键盘有不同的输入源。 */
static int64_t input_read(uint64_t dst, uint64_t capacity, uint64_t flags)
{
    struct oslab_input_record batch[16];
    if (capacity > UINT64_MAX / sizeof batch[0]) return -OSLAB_EOVERFLOW;
    if (!capacity || capacity > 16 || flags) return -OSLAB_EINVAL;
    if (!keyboard_ready) return -OSLAB_ENODEV;

    /* poll 收集原始事件，peek 只挑完整的按键和 SYN。队首放不下时原样保留。 */
    (void)oslab_input_poll(&keyboard, &events);
    size_t count = oslab_input_peek(&events, batch, capacity);
    if (count == 0) return 0;  /* 空读不检查地址，也不写用户缓冲区。 */

    /* 先验证声明的全部空间，再只写实际条数。失败时不消费记录，允许换地址重读。 */
    void *space = task_current_space();
    int32_t rc = user_range_check(space, dst, capacity * sizeof batch[0], true);
    if (rc) return rc;
    if (dst % _Alignof(struct oslab_input_record)) return -OSLAB_EINVAL;
    size_t bytes = count * sizeof batch[0];
    int64_t copied = oslab_space_copy_out(space, dst, batch, bytes);
    if (copied < 0) return copied;
    if ((size_t)copied != bytes || !oslab_input_commit(&events, count)) return -OSLAB_EIO;
    return (int64_t)count;
}

static int64_t graphics_syscall(const struct frame *f)
{
    if (f->x[17] == OSLAB_SYS_DISPLAY_SUBMIT)
        return display_submit(f->x[10], f->x[11], f->x[12], f->x[13], f->x[14]);
    return input_read(f->x[10], f->x[11], f->x[12]);
}

#endif /* OSLAB_LAB12_GRAPHICS_H */
