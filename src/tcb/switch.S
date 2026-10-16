/* tcb 的上下文切换：真正的栈切换。
 *
 * @brief void tcb_switch(u64* save_sp, Tcb* next)
 *
 * @param[in]  a0 指向「当前执行体的 sp 字段」的指针，返回时被写入当前 sp。
 * @param[in]  a1 下一个执行体的指针，其首字段必须是 sp。
 *
 * @resp    保存当前执行体的被调用者保存寄存器与栈指针，装入下一个执行体的栈指针
 *          并恢复它的寄存器，最后返回到下一个执行体上次中断的地方。
 * @nonresp 不修改任何执行体记录里的其它字段，不知道调度策略，
 *          也不处理浮点寄存器（浮点进入陷阱帧，与本切换无关）。
 * @onfail  没有失败路径可返回：参数非法或初始栈布置错误时不会报错，只会跑飞 ——
 *          所以这里没有任何校验，正确性完全由调用方与 tcb.cpp 的布置保证。
 *
 * 保存与恢复的是 RISC-V 调用约定里的被调用者保存集合：
 *   ra + s0..s11 共 13 个寄存器 = 104 字节。
 * 调用者保存的那些已经由 C++ 侧的调用约定处理掉了，这里不必碰。
 *
 * @warning 这段代码切错不会报错，只会跑飞。所以初始栈的布置（tcb.cpp）
 *          必须与本文件的恢复顺序逐字段一致：偏移与顺序都不能改。
 */

.section .text, "ax"
.globl tcb_switch
.align 4
tcb_switch:
    /* 先把本帧让出来，再往里存：保存区的 13 个字都在这 104 字节之内。 */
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

    /* 保存与取栈必须成对且紧邻：在取到新 sp 之前不能再碰栈，
     * 否则就是在新栈上读写旧执行体的帧。 */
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
