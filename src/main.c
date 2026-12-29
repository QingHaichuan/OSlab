/**
 * @file
 * @brief 实验九：MiniFS 挂载、查找、卸载与整文件操作
 *
 * 本文件只保留实验九新增的 MiniFS 镜像校验、挂载/换根/卸载、lookup、文件
 * 读写与目录操作、教学演示和验收入口；实验一至八的公共代码通过
 * exp1_8.h 引入。实验九在原结构上保留的文件系统调用接入点已在 exp1_8.h
 * 的 task_syscall 处注明。
 */
#include "exp1_8.h"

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

/* 1035 与 1036 共用 56 字节输出格式。先准备完整副本，不能暴露槽偏移、容量。 */
static int64_t copy_file_info(void *space, const uint8_t *e, uint64_t dst)
{
    struct oslab_file_info info = {
        .name_length = e[ST_NAME_LEN],
        .file_length = read_le32(e + ST_FILE_LEN)
    };
    memcpy(info.name, e + ST_NAME, info.name_length);
    int64_t rc = oslab_space_copy_out(space, dst, &info, sizeof info);
    return rc < 0 ? rc : 0;
}

static int64_t file_next(void *space, uint64_t cursor, uint64_t dst)
{
    if (cursor > fs.count) return -OSLAB_EINVAL;
    for (uint64_t i = cursor; i < fs.count; ++i) {
        const uint8_t *e = entry_at(i);
        if (!e[ST_STATE]) continue;  /* 空文件仍然需要列出。 */
        int64_t rc = copy_file_info(space, e, dst);
        return rc < 0 ? rc : (int64_t)(i + 1);
    }
    return 0;  /* 到达末尾，无需访问用户输出地址。 */
}

static int64_t copy_file_name(void *space, uint64_t src, uint64_t n, uint8_t name[48])
{
    if (!n) return -OSLAB_EINVAL;
    if (n > 48) return -OSLAB_ENAMETOOLONG;
    int64_t rc = oslab_space_copy_in(space, name, src, n);
    if (rc < 0) return rc;
    return name_ok(name, n) ? 0 : -OSLAB_EINVAL;
}

/* 两个名字都通过校验后才查旧名。只改原目录项，满盘也能改名。 */
static int64_t file_rename(void *space, const uint8_t *name, uint64_t n,
                           uint64_t new_src, uint64_t new_len)
{
    uint8_t new_name[48];
    int64_t rc = copy_file_name(space, new_src, new_len, new_name);
    if (rc < 0) return rc;
    uint8_t *e = find_entry(name, n);
    if (!e) return -OSLAB_ENOENT;
    if (n == new_len && memcmp(name, new_name, (size_t)n) == 0) return 0;
    if (find_entry(new_name, new_len)) return -OSLAB_EEXIST;

    e[ST_NAME_LEN] = (uint8_t)new_len;
    memcpy(e + ST_NAME, new_name, (size_t)new_len);
    memset(e + ST_NAME + new_len, 0, 48 - new_len);
    return 0;
}

static int64_t minifs_syscall(struct frame *f)
{
    if (!fs.image) return -OSLAB_ENOENT;
    void *space = task_current_space();
    uint64_t number = f->x[17];
    /* next 的 a0/a1 是游标和输出地址，其余调用在这里传名字和长度。 */
    if (number == OSLAB_SYS_FILE_NEXT)
        return file_next(space, f->x[10], f->x[11]);

    uint8_t name[48];
    uint64_t n = f->x[11];
    int64_t rc = copy_file_name(space, f->x[10], n, name);
    if (rc < 0) return rc;
    if (number == OSLAB_SYS_FILE_RENAME)
        return file_rename(space, name, n, f->x[12], f->x[13]);

    uint8_t *e = find_entry(name, n);
    switch (number) {
    case OSLAB_SYS_FILE_CREATE:
        return file_create(name, n, e);
    case OSLAB_SYS_FILE_DELETE:
        if (!e) return -OSLAB_ENOENT;
        file_delete(e);
        return 0;
    case OSLAB_SYS_FILE_READ:
        return e ? file_read(space, e, f->x[12], f->x[13]) : -OSLAB_ENOENT;
    case OSLAB_SYS_FILE_WRITE:
        return e ? file_write(space, e, f->x[12], f->x[13]) : -OSLAB_ENOENT;
    case OSLAB_SYS_FILE_STAT:
        return e ? copy_file_info(space, e, f->x[12]) : -OSLAB_ENOENT;
    default:
        return -OSLAB_ENOSYS;
    }
}

/* 指导书图 182。链接脚本中 used_end 才是镜像实际末端。 */
extern uint8_t __ramdisk_start[], __ramdisk_used_end[];

static int32_t mount_course(void)
{
    uintptr_t start = (uintptr_t)__ramdisk_start;
    uintptr_t end = (uintptr_t)__ramdisk_used_end;
    if (end < start) return -OSLAB_EINVAL;
    return oslab_minifs_mount(__ramdisk_start, end - start);
}

static void show_cat(void)
{
    const uint8_t *file = NULL;
    uint64_t bytes = 0;
    int32_t rc = oslab_minifs_lookup((const uint8_t *)"cat", 3, &file, &bytes);
    oslab_printf("cat lookup=%d bytes=%u\n", rc, (unsigned)bytes);
    if (rc == 0 && file && bytes >= 4)
        oslab_printf("%x %x %x %x\n", (unsigned)file[0], (unsigned)file[1],
                     (unsigned)file[2], (unsigned)file[3]);
}

static void demo_minifs(void)
{
    int32_t rc = mount_course();
    oslab_printf("mount=%d\n", rc);
    if (rc != 0) return;
    show_cat();

    /* 图 187、189、186 共用一次挂载。先把 notes 改成 hello.txt，
     * 再让 files 创建 notes，避免两个教学程序重复创建同名文件。 */
    static const char *const steps[] = {
        "files-rw", "cat-notes", "stat-notes", "ls", "rename-notes", "ls", "files"
    };
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; ++i) {
        rc = teaching_run(steps[i]);
        if (rc != 0) {
            oslab_printf("%s: %d\n", steps[i], rc);
            break;
        }
    }
    rc = oslab_minifs_unmount();
    oslab_printf("unmount=%d\n", rc);
}

__attribute__((noreturn)) void oslab_main(void)
{
    trap_install();
    if (teaching_map_pool() != 0) {
        oslab_printf("map pool failed\n");
    } else {
        timer_start();
        demo_minifs();
        /* 基础入口已经包含挂载组。演示盘卸载后，再由各用例挂载自己的镜像。 */
        oslab_judge_lab_9_testcase();
        oslab_judge_lab_9_group_extensions_testcase();
    }
    oslab_uart_flush();
    (void)oslab_sbi_system_reset(0, 0);
    for (;;) __asm__ volatile("wfi");
}
