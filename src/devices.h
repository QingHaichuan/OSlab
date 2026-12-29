#ifndef OSLAB_LAB12_DEVICES_H
#define OSLAB_LAB12_DEVICES_H

#include "exp1_10.h"
#include <oslab/graphics.h>
#include <oslab/input.h>

/* 实验十二，指导书第 305–308 页。启动根表第 258 项的八页只允许 S 态访问。
   实验四创建用户页表时共享第 256–259 项，处理 ecall 时仍能访问设备。 */
#define VIRTIO_BASE UINT64_C(0xffffffc080000000)
#define VIRTIO_PHYS UINT64_C(0x10001000)
#define VIRTIO_SLOTS 8u

static volatile uint32_t *gpu_window;
static volatile uint32_t *keyboard_window;
static struct oslab_input keyboard;
static struct oslab_input_events events;
static bool keyboard_ready;

static void map_devices(void)
{
    static _Alignas(4096) uint64_t l1[512], l0[512];
    if (__boot_page_tables_start[258]) fatal("virtio mapping conflict");
    for (unsigned i = 0; i < VIRTIO_SLOTS; ++i) {
        uint64_t pa = VIRTIO_PHYS + i * PAGE_BYTES;
        l0[i] = pointer_pte(pa) | PTE_R | PTE_W | PTE_A | PTE_D;
    }
    l1[0] = pointer_pte((uintptr_t)l0 - KERNEL_OFFSET);
    __asm__ volatile("fence rw, rw" ::: "memory");
    __boot_page_tables_start[258] = pointer_pte((uintptr_t)l1 - KERNEL_OFFSET);
    __asm__ volatile("sfence.vma zero, zero" ::: "memory");
}

static void scan_devices(void)
{
    for (unsigned i = 0; i < VIRTIO_SLOTS; ++i) {
        volatile uint32_t *r = (volatile uint32_t *)(uintptr_t)(VIRTIO_BASE + i * PAGE_BYTES);
        uint32_t magic = r[0];
        uint32_t version = r[1];
        uint32_t id = r[2];
        oslab_printf("slot=%u magic=%x version=%u id=%u\n", i, magic, version, id);
        if (magic != UINT32_C(0x74726976) || version != 2) continue;
        if (id == 16 && !gpu_window) gpu_window = r;
        /* 键盘和平板都报告 18，只有键盘支持键码 30（A）。 */
        if (id == 18 && !keyboard_window && oslab_vinput_has_key(r, 30))
            keyboard_window = r;
    }
}

volatile uint32_t *oslab_gpu_mmio(void)
{
    return gpu_window;
}

/* DMA 与实验四共用 owners[]，普通页、页表页和用户页均不得分给设备。
   只在连续区首张页上记载租约。cookie 是递增编号，绝不当作指针解引用。 */
#define PAGE_DMA UINT32_MAX
struct dma_run {
    uintptr_t token;
    uint32_t bytes;
    bool pinned;
};
static struct {
    struct dma_run runs[POOL_PAGES];
    uintptr_t last_token;
} dma_pool;

static bool dma_allocate(void *context, size_t bytes, size_t alignment,
                         struct oslab_vgpu_lease *out)
{
    /* 限制在整个页池大小以内，也就保证了向上取整时不会溢出。 */
    if (context != &dma_pool || !out || !bytes || bytes > POOL_END - POOL_FIRST ||
        alignment < PAGE_BYTES || (alignment & (alignment - 1)) ||
        dma_pool.last_token == UINTPTR_MAX) return false;
    size_t pages = (bytes + PAGE_BYTES - 1) / PAGE_BYTES;
    for (size_t i = 0; i <= POOL_PAGES - pages; ) {
        uint64_t pa = POOL_FIRST + i * PAGE_BYTES;
        if (pa & (alignment - 1)) { ++i; continue; }
        size_t free_pages = 0;
        while (free_pages < pages && !owners[i + free_pages]) ++free_pages;
        if (free_pages != pages) {
            /* 跨不过这张已占用的页，直接从它的下一页继续找。 */
            i += free_pages + 1;
            continue;
        }
        /* 找齐后才修改归属。清零物理页，租约仅允许访问请求的字节。 */
        for (size_t j = 0; j < pages; ++j) owners[i + j] = PAGE_DMA;
        void *cpu = kernel_ptr(pa);
        memset(cpu, 0, pages * PAGE_BYTES);
        uintptr_t token = ++dma_pool.last_token;
        dma_pool.runs[i] = (struct dma_run){token, (uint32_t)bytes, false};
        *out = (struct oslab_vgpu_lease){
            .owner = context, .cookie = (void *)token, .cpu = cpu, .bytes = bytes, .gpa = pa
        };
        return true;
    }
    return false;
}

/* 物理页可能刚刚被重新借出。即便首址和长度都一样，旧编号也不能再操作它。 */
static struct dma_run *dma_find(void *context, const struct oslab_vgpu_lease *lease)
{
    if (context != &dma_pool || !lease || lease->owner != context ||
        !physical_owned(lease->gpa, PAGE_DMA)) return NULL;
    struct dma_run *run = &dma_pool.runs[index_of(lease->gpa)];
    if (!run->token || run->token != (uintptr_t)lease->cookie ||
        run->bytes != lease->bytes || lease->cpu != kernel_ptr(lease->gpa)) return NULL;
    return run;
}

static bool dma_gpa(void *context, const struct oslab_vgpu_lease *lease,
                    size_t offset, size_t bytes, uint64_t *out)
{
    /* 先做减法再比较，避免 offset + bytes 回绕。失败不能改输出。 */
    if (!out || !dma_find(context, lease) || !bytes || offset >= lease->bytes ||
        bytes > lease->bytes - offset) return false;
    *out = lease->gpa + offset;
    return true;
}

static bool dma_pin(void *context, struct oslab_vgpu_lease *lease)
{
    struct dma_run *run = dma_find(context, lease);
    if (!run || run->pinned) return false;
    run->pinned = true;
    return true;
}

static void dma_unpin(void *context, struct oslab_vgpu_lease *lease)
{
    struct dma_run *run = dma_find(context, lease);
    if (run) run->pinned = false;
}

static bool dma_release(void *context, struct oslab_vgpu_lease *lease)
{
    struct dma_run *run = dma_find(context, lease);
    /* 设备未完成传输或队列尚未复位时，驱动仍持有 pin。 */
    if (!run || run->pinned) return false;
    size_t pages = (lease->bytes + PAGE_BYTES - 1) / PAGE_BYTES;
    size_t first = index_of(lease->gpa);
    for (size_t j = 0; j < pages; ++j) owners[first + j] = 0;
    next_page = first;
    *run = (struct dma_run){0};
    *lease = (struct oslab_vgpu_lease){0};
    return true;
}

static void dma_wait(void *context)
{
    (void)context;
    /* 单核驱动正独占队列，轮询时不切换任务，避免重入。 */
    __asm__ volatile("nop" ::: "memory");
}

const struct oslab_vgpu_dma_ops *oslab_dma_ops(void **out_context)
{
    static const struct oslab_vgpu_dma_ops ops = {
        .allocate = dma_allocate, .pin = dma_pin, .unpin = dma_unpin,
        .gpa = dma_gpa, .release = dma_release, .yield = dma_wait
    };
    if (!out_context) return NULL;
    *out_context = &dma_pool;
    return &ops;
}

#endif /* OSLAB_LAB12_DEVICES_H */
