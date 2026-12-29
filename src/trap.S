/*
 * 实验三（陷阱与用户态）的汇编部分。
 * 阶段 A 的 S 态 trap_entry 在阶段 B 的步骤 6 被下面这份双态入口替换；
 * 阶段 B 另增 enter_user（步骤 5）和 resume（步骤 7）。
 * 实验五 · 阶段 B：进入无参 ELF 前补 a1=sp+8（argv），a0 仍为 0。
 * 实验六 · 阶段 B：追加 oslab_task_switch/oslab_task_enter，保存任务内核现场并首次 sret。
 */

/* ============================================================================
 * 实验三 · 阶段 B · 步骤 6：同时处理 S 态和 U 态的 trap_entry
 * 约定：S 态时 sscratch=0；U 态时 sscratch=独立陷阱栈顶 T。
 * 从 U 来先换到 T 再保存；从 S 来继续用当前内核栈。
 * 调用 dispatch 前恢复内核 gp/tp；出口写回 sscratch，最后 sret。
 * ========================================================================== */
    .section .text.trap,"ax",@progbits
    .option push
    .option norelax
    .option norvc
    .balign 4
    .globl trap_entry

    .equ FRAME_SIZE, 304

trap_entry:
    csrrw sp, sscratch, sp          # U：sp=T；S：sp=0
    beqz sp, .Lfrom_s
    addi sp, sp, -FRAME_SIZE
    sd t0, 40(sp)
    csrr t0, sscratch
    sd t0, 16(sp)                    # 用户原 sp，即使是 0 也存
    csrw sscratch, zero
    addi t0, sp, FRAME_SIZE
    sd t0, 288(sp)                   # kernel_sp=T
    j .Lcommon
.Lfrom_s:
    csrrw sp, sscratch, sp           # 换回内核 sp，sscratch=0
    addi sp, sp, -FRAME_SIZE
    sd t0, 40(sp)
    addi t0, sp, FRAME_SIZE
    sd t0, 16(sp)
    sd zero, 288(sp)
.Lcommon:
    sd zero, 0(sp)
    .irp n,1,3,4,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        sd x\n, (\n * 8)(sp)
    .endr
    csrr t0, sstatus
    sd t0, 256(sp)
    csrr t0, sepc
    sd t0, 264(sp)
    csrr t0, scause
    sd t0, 272(sp)
    csrr t0, stval
    sd t0, 280(sp)
    lla gp, __global_pointer$
    mv tp, zero
    mv a0, sp
    call dispatch
    ld t0, 256(sp)
    csrw sstatus, t0
    ld t0, 264(sp)
    csrw sepc, t0
    ld t0, 288(sp)
    csrw sscratch, t0
    .irp n,1,3,4,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld x\n, (\n * 8)(sp)
    .endr
    ld t0, 40(sp)
    ld sp, 16(sp)
    sret
    .option pop
    .section .note.GNU-stack,"",@progbits

/* ============================================================================
 * 实验三 · 阶段 B · 步骤 5、7：enter_user 与 resume
 * 先保存内核通用寄存器、sstatus 和 satp；根不同才换 satp 并 sfence.vma。
 * fence.i 让刚写入的指令可见；设置 sepc/sscratch 后清通用寄存器并 sret 到 U。
 * resume 是 finish_user 指定的返回地址，ret 回到 oslab_space_execute 的调用处。
 * ========================================================================== */
    .section .text.enter_user,"ax",@progbits
    .option push
    .option norelax
    .option norvc
    .balign 4
    .globl enter_user
    .globl resume
enter_user:                           # a0=satp, a1=entry, a2=sp, a3=T, a4=saved
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        sd x\n, (\n * 8)(a4)
    .endr
    csrrci t0, sstatus, 2
    sd t0, 256(a4)
    csrr t0, satp
    sd t0, 264(a4)
    beq t0, a0, .Lready
    csrw satp, a0
    sfence.vma
.Lready:
    fence.i
    csrw sepc, a1
    csrw sscratch, a3
    li t0, 0x100
    csrc sstatus, t0                 # 清 SPP，sret 去 U
    li t0, 0x20
    csrs sstatus, t0                 # SPIE=1
    mv sp, a2
    .irp n,1,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        mv x\n, zero
    .endr
    addi a1, sp, 8       # 无参 ELF：a1=argv=sp+8，指向 argv[0]=0；a0 仍为 0
    sret
resume:
    ret
    .option pop
    .section .note.GNU-stack,"",@progbits

/* ============================================================================
 * 实验六 · 阶段 B（步骤 3）：单任务 yield 的内核现场切换与首次进入
 * oslab_task_switch 保存 ra/sp/s0~s11；oslab_task_enter 设置 sscratch/sepc 并 sret。
 * 本块自带可执行段 .text.task_switch，接在实验五的 trap.S 末尾即可。
 * ========================================================================== */
    .section .text.task_switch,"ax",@progbits
    .option push
    .option norelax
    .option norvc
    .balign 4
    .globl oslab_task_switch
oslab_task_switch:
    sd ra, 0(a0)                    /* old->ra：返回地址（调用后的下一条） */
    sd sp, 8(a0)
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11
        sd s\n, ((\n + 2) * 8)(a0)
    .endr
    ld ra, 0(a1)
    ld sp, 8(a1)
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11
        ld s\n, ((\n + 2) * 8)(a1)
    .endr
    ret                             /* 换到 next 的内核栈后，沿 next->ra 继续 */
    .balign 4
    .globl oslab_task_enter
oslab_task_enter:
    csrw sscratch, a2               /* U 态陷阱从这张任务内核栈顶开始压 304 字节帧 */
    csrw sepc, a0
    li t0, 0x100
    csrc sstatus, t0                /* SPP=0：sret 去 U */
    li t0, 0x20
    csrs sstatus, t0                /* SPIE=1：sret 时 SIE=1 */
    mv sp, a1                       /* 用户栈 */
    mv a0, a3                       /* 用户 a0 = argc，a1 指向栈上的 argv */
    addi a1, sp, 8
    .irp n,1,3,4,5,6,7,8,9,12,13,14,15
        mv x\n, zero
    .endr
    .irp n,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        mv x\n, zero
    .endr
    fence.i                         /* 新装入的代码对本 hart 的取指可见 */
    sret
    .option pop
    .section .note.GNU-stack,"",@progbits
