/* arch：trap 入口（真正的向量，取代引导早期那个无栈版本）
 *
 * 帧布局必须与 `arch/trap.hpp` 的 `Trap_frame` 逐字节一致：
 *     x[0..31]  → 偏移   0 .. 255
 *     sepc      → 偏移 256
 *     sstatus   → 偏移 264
 *     合计 272 B
 *
 * **本文件处理的是"已经在用户态（U）之后"的陷入** —— V8 起用户态就是常态，
 * 所以这里**必须**用 `sscratch` 换栈：U 陷入时 `sp` 是**用户的**栈，绝不能直接
 * 往上压 `Trap_frame`（那会写进用户栈）。约定见下面 `arch_trap_entry` 的第一段：
 *   · `sscratch` 在 S 模式期间恒为 **0**，在 U 模式期间是**本进程 trap 栈顶**
 *     （`proc::trap_stack_top`，共 `proc::Trap_stack_pages` 页连续帧）；
 *   · 每次换回/进入 U 态前重新写好它（`trap.S` 恢复段与 `arch_enter_user`）。
 *
 * trap 栈是**每个进程一份**（`proc` 的 `frame_va` / `trap_stack_pa`），
 * 帧落在 `ttop - 272`；从 S 陷入（内核自己出错/时钟中断）时 `sscratch` 是 0，
 * 走"第一次交换把 sp 变成 0、再换回来"那条路，用的是当前内核栈。*/

.section .text, "ax"
.globl arch_trap_entry
.align 4
arch_trap_entry:
    /* **换到内核 trap 栈**。
     * 约定：`sscratch` 在 S 模式期间恒为 **0**，在 U 模式期间是 **trap 栈顶**。
     *   · 从 U 陷入：sp 换成 trap 栈顶，sscratch 变成用户 sp
     *   · 从 S 陷入：sscratch 是 0 ⇒ 第一次交换把 sp 变成 0，再换回来 */
    csrrw   sp, sscratch, sp
    bnez    sp, .Lhave_stack
    csrrw   sp, sscratch, sp
.Lhave_stack:
    addi    sp, sp, -272

    /* ★★ **先保存 x5（t0），再用它当临时寄存器。**
     *   下面是"算出陷入前的 sp"这段，唯一的临时寄存器就是 t0 = x5。
     *   原来的顺序把 `sd x5,40(sp)` 放在保存序列的中间（在用了 x5 **之后**），
     *   于是**用户的 t0 被静默改写成"陷入时的用户 sp"**：
     *     · 用户侧 `sys.hpp` 的包装只声明 a0 + memory 被破坏，编译器**有权**
     *       让活值跨 `ecall` 留在 t0；
     *     · `init` 的 clone 子进程正是这样拼 `argv[0]` 的
     *       （`lui t0,0x6f686` → 一次 write 的 ecall → `addi a2,t0,869`），
     *       于是 argv[0] 变成乱码，而 argv[1] 正常。
     *   纪律：**任何临时寄存器只能在它自己被保存之后使用**。
     *   （在此之前动 t2/t3 的那次改动违反了同一条，直接 PANIC。） */
    sd      x5,  40(sp)

    /* x[2]（陷入前的 sp）取值随来源不同 */
    csrr    t0, sstatus
    andi    t0, t0, 0x100                 /* SPP：1 = 来自 S，0 = 来自 U */
    bnez    t0, .Lsp_from_s
    csrr    t0, sscratch                  /* 来自 U：用户 sp 刚才被换进 sscratch */
    /* ★★ **立刻**恢复"S 模式期间 sscratch = 0"这个不变量。
     *    不恢复的话，整个处理期间 sscratch 里都留着**用户 sp** ——
     *    于是处理期间发生的任何 S 模式陷入都会把 sp 换成一个用户地址，
     *    接着在自己的入口里触发存储页错误。
     *    （M0-12 实测：症状是 scause=0xf、stval 是一个用户栈地址、
     *      sepc 落在 arch_trap_entry **内部** —— 极难从现象推出根因。） */
    csrw    sscratch, x0
    j       .Lstore_sp
.Lsp_from_s:
    addi    t0, sp, 272
.Lstore_sp:
    sd      t0, 16(sp)

    sd      x1,   8(sp)
    /* x2 已在上方处理 */
    sd      x3,  24(sp)
    sd      x4,  32(sp)
    /* x5 已在入口最前面保存（见上）—— 这里**不能**再存一次：
     * 此刻 t0 里装的是刚算出来的 x[2]，再存一次就等于把用户 t0 又踩一遍。 */
    sd      x6,  48(sp)
    sd      x7,  56(sp)
    sd      x8,  64(sp)
    sd      x9,  72(sp)
    sd      x10, 80(sp)
    sd      x11, 88(sp)
    sd      x12, 96(sp)
    sd      x13,104(sp)
    sd      x14,112(sp)
    sd      x15,120(sp)
    sd      x16,128(sp)
    sd      x17,136(sp)
    sd      x18,144(sp)
    sd      x19,152(sp)
    sd      x20,160(sp)
    sd      x21,168(sp)
    sd      x22,176(sp)
    sd      x23,184(sp)
    sd      x24,192(sp)
    sd      x25,200(sp)
    sd      x26,208(sp)
    sd      x27,216(sp)
    sd      x28,224(sp)
    sd      x29,232(sp)
    sd      x30,240(sp)
    sd      x31,248(sp)

    csrr    t0, sepc
    sd      t0, 256(sp)
    csrr    t0, sstatus
    sd      t0, 264(sp)

    mv      a0, sp
    call    arch_dispatch_trap

    /* ---- 恢复 ----
     * 先算 `sscratch`：返回 U 时要重新记下 trap 栈顶（供下次陷入），
     * 返回 S 时要清 0。**必须在改 sp 之前算**，因为要用帧基址。 */
    ld      t0, 264(sp)
    andi    t1, t0, 0x100                 /* SPP */
    beqz    t1, .Lret_to_u
    csrw    sscratch, x0
    j       .Lset_csrs
.Lret_to_u:
    addi    t1, sp, 272
    csrw    sscratch, t1
.Lset_csrs:
    ld      t0, 256(sp)
    csrw    sepc, t0
    ld      t0, 264(sp)
    csrw    sstatus, t0

    ld      x1,   8(sp)
    ld      x3,  24(sp)
    ld      x4,  32(sp)
    ld      x5,  40(sp)
    ld      x6,  48(sp)
    ld      x7,  56(sp)
    ld      x8,  64(sp)
    ld      x9,  72(sp)
    ld      x10, 80(sp)
    ld      x11, 88(sp)
    ld      x12, 96(sp)
    ld      x13,104(sp)
    ld      x14,112(sp)
    ld      x15,120(sp)
    ld      x16,128(sp)
    ld      x17,136(sp)
    ld      x18,144(sp)
    ld      x19,152(sp)
    ld      x20,160(sp)
    ld      x21,168(sp)
    ld      x22,176(sp)
    ld      x23,184(sp)
    ld      x24,192(sp)
    ld      x25,200(sp)
    ld      x26,208(sp)
    ld      x27,216(sp)
    ld      x28,224(sp)
    ld      x29,232(sp)
    ld      x30,240(sp)
    ld      x31,248(sp)

    /* **最后**恢复 sp —— 之后不再需要帧基址 */
    ld      sp, 16(sp)
    sret

/* 进入用户态：把 `frame_va` 处的 `Trap_frame` "恢复"出去（`sstatus.SPP = 0` ⇒ 回 U）。
 * `void arch_enter_user(u64 frame_va)`，不返回。
 * **frame_va 必须是 trap 栈顶 - 272** —— 见 trap.hpp 的说明。 */
.globl arch_enter_user
.align 4
arch_enter_user:
    mv      sp, a0                        /* a0 = 帧的虚拟地址（不是指针） */
    addi    t1, sp, 272
    csrw    sscratch, t1                  /* U 期间 sscratch = trap 栈顶 */
    ld      t0, 256(sp)
    csrw    sepc, t0
    ld      t0, 264(sp)
    csrw    sstatus, t0
    ld      x1,   8(sp)
    ld      x3,  24(sp)
    ld      x4,  32(sp)
    ld      x5,  40(sp)
    ld      x6,  48(sp)
    ld      x7,  56(sp)
    ld      x8,  64(sp)
    ld      x9,  72(sp)
    ld      x10, 80(sp)
    ld      x11, 88(sp)
    ld      x12, 96(sp)
    ld      x13,104(sp)
    ld      x14,112(sp)
    ld      x15,120(sp)
    ld      x16,128(sp)
    ld      x17,136(sp)
    ld      x18,144(sp)
    ld      x19,152(sp)
    ld      x20,160(sp)
    ld      x21,168(sp)
    ld      x22,176(sp)
    ld      x23,184(sp)
    ld      x24,192(sp)
    ld      x25,200(sp)
    ld      x26,208(sp)
    ld      x27,216(sp)
    ld      x28,224(sp)
    ld      x29,232(sp)
    ld      x30,240(sp)
    ld      x31,248(sp)
    ld      sp, 16(sp)
    sret
