/* tcb：上下文切换（真正的栈切换）
 *
 * `void tcb_switch(u64* save_sp, Tcb* next)`
 *   a0 = 指向"当前执行体的 sp 字段"的指针
 *   a1 = 下一个执行体的指针（**首字段必须是 sp**）
 *
 * 保存/恢复的是 RISC-V 调用约定里的**被调用者保存**集合：
 *   ra + s0..s11 = 13 个寄存器 = 104 字节
 * 调用者保存的那些已经由 C++ 侧的调用约定处理掉了。
 *
 * ⚠️ 这段代码切错不会报错 —— 只会跑飞。所以初始栈的布置（`tcb.cpp`）
 *    必须与本文件的**恢复顺序**逐字段一致。 */

.section .text, "ax"
.globl tcb_switch
.align 4
tcb_switch:
    addi    sp, sp, -104

    sd      ra,   0(sp)
    sd      s0,   8(sp)
    sd      s1,  16(sp)
    sd      s2,  24(sp)
    sd      s3,  32(sp)
    sd      s4,  40(sp)
    sd      s5,  48(sp)
    sd      s6,  56(sp)
    sd      s7,  64(sp)
    sd      s8,  72(sp)
    sd      s9,  80(sp)
    sd      s10, 88(sp)
    sd      s11, 96(sp)

    sd      sp, 0(a0)      /* 当前执行体：sp 存回去 */
    ld      sp, 0(a1)      /* 下一个执行体：取它的 sp */

    ld      ra,   0(sp)
    ld      s0,   8(sp)
    ld      s1,  16(sp)
    ld      s2,  24(sp)
    ld      s3,  32(sp)
    ld      s4,  40(sp)
    ld      s5,  48(sp)
    ld      s6,  56(sp)
    ld      s7,  64(sp)
    ld      s8,  72(sp)
    ld      s9,  80(sp)
    ld      s10, 88(sp)
    ld      s11, 96(sp)

    addi    sp, sp, 104
    ret
