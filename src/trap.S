    .section .text.trap,"ax"
    .balign 4
    .globl trap_entry

    .equ FRAME_SIZE, 304

trap_entry:
    addi sp, sp, -FRAME_SIZE       # 留出整帧；sp 仍按 16 字节对齐
    sd t0, 40(sp)                  # 还没用 t0 前先保存它
    addi t0, sp, FRAME_SIZE        # 用临时寄存器算减法前的 sp
    sd t0, 16(sp)                  # x[2] 保存原 sp
    sd zero, 0(sp)                 # x[0] 也占一格
    
    # x1 x3 x4 和 x6 到 x31 依次保存
    .irp n,1,3,4,6,7,8,9,10,11,12,13,14,15,16,17    
        sd x\n, (\n * 8)(sp)   # 跳过已保存的 x2 和 x5
    .endr
    .irp n,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        sd x\n, (\n * 8)(sp)   # 同样的规则一直用到 x31
    .endr
    
    csrr t0, sstatus
    sd t0, 256(sp)
    csrr t0, sepc
    sd t0, 264(sp)
    csrr t0, scause
    sd t0, 272(sp)
    csrr t0, stval
    sd t0, 280(sp)
    sd zero, 288(sp)               # 这次从内核来，没换用户栈
    mv a0, sp                      # 第一个 C 参数：帧的地址
    call dispatch                  # dispatch 可改写帧
    
    ld t0, 256(sp)
    csrw sstatus, t0               # sret 从这恢复 SPP/SPIE
    ld t0, 264(sp)
    csrw sepc, t0                  # sret 去这里取下一条指令
    
    # x1 x3 x4 和 x6 到 x31 依次恢复
    .irp n,1,3,4,6,7,8,9,10,11,12,13,14,15,16,17
        ld x\n, (\n * 8)(sp)
    .endr
    .irp n,18,19,20,21,22,23,24,25,26,27,28,29,30,31
        ld x\n, (\n * 8)(sp)
    .endr
        
    ld t0, 40(sp)                  # t0 最后一次当临时寄存器用完，再恢复它
    ld sp, 16(sp)                  # 必须在所有以 sp 为基址的 ld 之后
    sret                           # 不是 ret：由 sstatus.SPP 选特权级
    
    
    
    
