/* arch：trap 入口（真正的向量，取代引导早期那个无栈版本）
 *
 * @brief 陷入入口：换到内核 trap 栈、保存 544 B 的陷入帧、调用 C++ 分发，返回时恢复现场。
 * @resp   换栈（sscratch 约定）、保存与恢复全部整数与浮点寄存器、在返回前算好
 *         sscratch 与 sepc/sstatus，以及"进入用户态"那条恢复路径。
 * @nonresp 不判 scause（分发是 arch_dispatch_trap 的事）、不决定调度与返回目标
 *         （返回目标就是帧里的 sepc/sstatus 写出来的）。
 * @onfail 这一层没有失败路径：唯一会出事的地方是浮点单元没开，那里按下面写的方式
 *         静默跳过浮点保存，让真正的故障点（用户程序的第一条 FP 指令）能被日志干净地报出来。
 *
 * 寄存器记号：下面一律按编号写（x5、x6、x10…）。ABI 别名与项目内部的编号同形，
 * 混用会让读者分不清"寄存器"与"任务号"，所以别名只在引用别处的原文时出现。
 * @see 别名对照：x1=ra、x2=sp、x5=t0、x6=t1、x7=t2、x10=a0、x12=a2、x28=t3。
 *
 * 顺序纪律（本文件踩过的坑都在这条上，务必逐条对照下面的注释）：
 *   · 临时寄存器只能在它自己被保存之后使用 —— 入口处的 x5 就是这条的代价（见下）；
 *   · 浮点保存必须在全部 x 保存完之后、call arch_dispatch_trap 之前；
 *   · 恢复的顺序与保存相反：先算 sscratch、再写 CSR、再恢复浮点、最后恢复 x 与 sp。
 *
 * 帧布局必须与 arch/trap.hpp 的 Trap_frame 逐字节一致（@see ADR-0020，浮点进入 trap 帧，
 *   参见 docs/adr/0020-浮点进入trap帧.md）：
 *     x[0..31]  在偏移   0 .. 255
 *     sepc      在偏移 256
 *     sstatus   在偏移 264
 *     f[0..31]  在偏移 272 .. 527      ← 追加在 sstatus 之后，既有偏移全不变
 *     fcsr      在偏移 528
 *     padding   在偏移 536 .. 543
 *     合计 544 B（16 的倍数，所以 frame_va 仍然对齐）
 *
 * 本文件处理的是"已经在用户态（U）之后"的陷入 —— V8 起用户态就是常态（参见 docs/v1/verify/V8.md），
 * 所以这里必须用 sscratch 换栈：U 陷入时 sp 是用户的栈，
 * 绝不能直接往上压 Trap_frame（那会写进用户栈）。约定见下面 arch_trap_entry 的第一段：
 *   · sscratch 在 S 模式期间恒为 0，在 U 模式期间是本进程 trap 栈顶
 *     （proc::trap_stack_top，共 proc::Trap_stack_pages 页连续帧）；
 *   · 每次换回/进入 U 态前重新写好它（trap.S 恢复段与 arch_enter_user）。
 *
 * trap 栈是每个进程一份（proc 的 frame_va / trap_stack_pa），
 * 帧落在 ttop - 544；从 S 陷入（内核自己出错/时钟中断）时 sscratch 是 0，
 * 走"第一次交换把 sp 变成 0、再换回来"那条路，用的是当前内核栈。*/

.section .text, "ax"
.globl arch_trap_entry
.align 4
arch_trap_entry:
    /* 换到内核 trap 栈。
     * 约定：sscratch 在 S 模式期间恒为 0，在 U 模式期间是 trap 栈顶。
     *   · 从 U 陷入：sp 换成 trap 栈顶，sscratch 变成用户 sp
     *   · 从 S 陷入：sscratch 是 0，所以第一次交换把 sp 变成 0，再换回来 */
    csrrw   sp, sscratch, sp
    bnez    sp, .Lhave_stack
    csrrw   sp, sscratch, sp
.Lhave_stack:
    addi    sp, sp, -544

    /* 先保存 x5（x5 在 ABI 里的别名是 t0，参见本文件头的记号说明），再用它当临时寄存器。
     *   为什么必须放在最前面：下面"算出陷入前的 sp"这段，唯一的临时寄存器就是 x5。
     *   原来的顺序把 sd x5,40(sp) 放在保存序列的中间（在用了 x5 之后），
     *   于是用户的 x5 被静默改写成"陷入时的用户 sp"，内核单方面破坏了
     *   "syscall 只改 a0"这条 ABI 契约：
     *     · 用户侧 sys.hpp 的包装只声明 a0 与 memory 被破坏，编译器有权
     *       让活值跨 ecall 留在 x5；
     *     · init 的 clone 子进程正是这样拼 argv[0] 的（下面这两条按原文的别名写法引用，
     *       反汇编与数值闭环参见 docs/v1/子代理-t4-修复说明.md）：`lui t0,0x6f686`、
     *       一次 write 的 ecall、然后 `addi a2,t0,869`（同上，参见该文件的数值闭环）；
     *       于是 argv[0] 变成乱码，而 argv[1] 正常。
     *   纪律：任何临时寄存器只能在它自己被保存之后使用。
     *   （在此之前动 x7 与 x28 的那次改动违反了同一条，直接 PANIC。） */
    sd      x5,  40(sp)

    /* x[2]（陷入前的 sp）取值随来源不同 */
    csrr    t0, sstatus
    andi    t0, t0, 0x100                 /* SPP：1 = 来自 S，0 = 来自 U */
    bnez    t0, .Lsp_from_s
    csrr    t0, sscratch                  /* 来自 U：用户 sp 刚才被换进 sscratch */
    /* 立刻恢复"S 模式期间 sscratch = 0"这个不变量。
     *    不恢复的话，整个处理期间 sscratch 里都留着用户 sp ——
     *    于是处理期间发生的任何 S 模式陷入都会把 sp 换成一个用户地址，
     *    接着在自己的入口里触发存储页错误。
     *    （M0-12 实测：症状是 scause=0xf、stval 是一个用户栈地址、
     *      sepc 落在 arch_trap_entry 内部 —— 极难从现象推出根因。） */
    csrw    sscratch, x0
    j       .Lstore_sp
.Lsp_from_s:
    addi    t0, sp, 544
.Lstore_sp:
    sd      t0, 16(sp)

    sd      x1,   8(sp)
    /* x2 已在上方处理 */
    sd      x3,  24(sp)
    sd      x4,  32(sp)
    /* x5 已在入口最前面保存（见上）—— 这里不能再存一次：
     * 此刻 x5 里装的是刚算出来的 x[2]，再存一次就等于把用户 x5 又踩一遍。 */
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

    /* ---- 浮点（ADR-0020，参见 docs/adr/0020-浮点进入trap帧.md）----
     * 插入点有讲究：必须在全部 x 保存完之后（x5 此刻已安全，可当 scratch），
     * 且在 call arch_dispatch_trap 之前。用 sp 当基址，不需要额外临时寄存器。
     * fsd 是 FP 指令，因此要求 sstatus.FS != Off；引导期已置 FS=Dirty（boot.S）。
     *
     * 先查 FS 再动 FP：若 FS 是 Off（配置错误、或有人又把 boot.S 改回去），
     *   直接 fsd 会再次触发非法指令 —— 而那条异常又会回到本入口、又 fsd……
     *   结果是"陷入套陷入"向下吃内存直到挂死，日志里什么也看不到。
     *   加了这道门之后，FS=Off 时这里静默跳过，真正的故障点（用户程序的第一条
     *   FP 指令）就能在日志里干净地报出来。 */
    csrr    t0, sstatus
    srli    t0, t0, 13
    andi    t0, t0, 3
    beqz    t0, .Lno_fp_save
    fsd     f0, 272(sp)
    fsd     f1, 280(sp)
    fsd     f2, 288(sp)
    fsd     f3, 296(sp)
    fsd     f4, 304(sp)
    fsd     f5, 312(sp)
    fsd     f6, 320(sp)
    fsd     f7, 328(sp)
    fsd     f8, 336(sp)
    fsd     f9, 344(sp)
    fsd     f10,352(sp)
    fsd     f11,360(sp)
    fsd     f12,368(sp)
    fsd     f13,376(sp)
    fsd     f14,384(sp)
    fsd     f15,392(sp)
    fsd     f16,400(sp)
    fsd     f17,408(sp)
    fsd     f18,416(sp)
    fsd     f19,424(sp)
    fsd     f20,432(sp)
    fsd     f21,440(sp)
    fsd     f22,448(sp)
    fsd     f23,456(sp)
    fsd     f24,464(sp)
    fsd     f25,472(sp)
    fsd     f26,480(sp)
    fsd     f27,488(sp)
    fsd     f28,496(sp)
    fsd     f29,504(sp)
    fsd     f30,512(sp)
    fsd     f31,520(sp)
    csrr    t0, fcsr
    sd      t0, 528(sp)
.Lno_fp_save:

    csrr    t0, sepc
    sd      t0, 256(sp)
    csrr    t0, sstatus
    sd      t0, 264(sp)

    /* 唯一进入 C++ 的地方：a0 = 帧基址。帧的偏移与 Trap_frame 一致，
     * 所以分发侧可以直接按结构体访问。 */
    mv      a0, sp
    call    arch_dispatch_trap

    /* ---- 恢复 ----
     * 先算 sscratch：返回 U 时要重新记下 trap 栈顶（供下次陷入），
     * 返回 S 时要清 0。必须在改 sp 之前算，因为要用帧基址。 */
    ld      t0, 264(sp)
    andi    t1, t0, 0x100                 /* SPP */
    beqz    t1, .Lret_to_u
    csrw    sscratch, x0
    j       .Lset_csrs
.Lret_to_u:
    addi    t1, sp, 544
    csrw    sscratch, t1
.Lset_csrs:
    ld      t0, 256(sp)
    csrw    sepc, t0
    ld      t0, 264(sp)
    csrw    sstatus, t0

    /* ---- 浮点恢复（ADR-0020，参见 docs/adr/0020-浮点进入trap帧.md）----
     * 必须在 csrw sstatus 之后（此刻 sstatus 已是这一帧的 FS 档位），
     * 且在恢复任何 x 寄存器之前（x5 可自由当 scratch）。
     * 不恢复的话，用户会看到上一个执行体的 F 寄存器。
     * 同样先查 FS（见保存段的理由）：FS=Off 时跳过而不是陷入套陷入。 */
    csrr    t0, sstatus
    srli    t0, t0, 13
    andi    t0, t0, 3
    beqz    t0, .Lno_fp_restore
    ld      t0, 528(sp)
    csrw    fcsr, t0
    fld     f0, 272(sp)
    fld     f1, 280(sp)
    fld     f2, 288(sp)
    fld     f3, 296(sp)
    fld     f4, 304(sp)
    fld     f5, 312(sp)
    fld     f6, 320(sp)
    fld     f7, 328(sp)
    fld     f8, 336(sp)
    fld     f9, 344(sp)
    fld     f10,352(sp)
    fld     f11,360(sp)
    fld     f12,368(sp)
    fld     f13,376(sp)
    fld     f14,384(sp)
    fld     f15,392(sp)
    fld     f16,400(sp)
    fld     f17,408(sp)
    fld     f18,416(sp)
    fld     f19,424(sp)
    fld     f20,432(sp)
    fld     f21,440(sp)
    fld     f22,448(sp)
    fld     f23,456(sp)
    fld     f24,464(sp)
    fld     f25,472(sp)
    fld     f26,480(sp)
    fld     f27,488(sp)
    fld     f28,496(sp)
    fld     f29,504(sp)
    fld     f30,512(sp)
    fld     f31,520(sp)
.Lno_fp_restore:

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

    /* 最后恢复 sp —— 之后不再需要帧基址 */
    ld      sp, 16(sp)
    sret

/* 进入用户态：把 frame_va 处的 Trap_frame "恢复"出去（sstatus.SPP = 0，则 sret 回 U）。
 * void arch_enter_user(u64 frame_va)，不返回。
 * frame_va 必须是 trap 栈顶 - 544 —— 见 trap.hpp 的说明。 */
.globl arch_enter_user
.align 4
arch_enter_user:
    mv      sp, a0                        /* a0 = 帧的虚拟地址（不是指针） */
    /* 先记下 trap 栈顶：U 期间 sscratch 就是它，用户一陷入就换到这个栈顶。 */
    addi    t1, sp, 544
    csrw    sscratch, t1                  /* U 期间 sscratch = trap 栈顶 */
    ld      t0, 256(sp)
    csrw    sepc, t0
    ld      t0, 264(sp)
    csrw    sstatus, t0
    /* ---- 浮点恢复（ADR-0020，参见 docs/adr/0020-浮点进入trap帧.md）----
     * 与陷入返回路径同样的插入点：csrw sstatus 之后、恢复 x 之前。
     * 少了这一段，新进程/execve 后 F 寄存器是上一个执行体的残值。
     * 也先查 FS：Off 时跳过（理由同保存段）。 */
    csrr    t0, sstatus
    srli    t0, t0, 13
    andi    t0, t0, 3
    beqz    t0, .Lno_fp_enter
    ld      t0, 528(sp)
    csrw    fcsr, t0
    fld     f0, 272(sp)
    fld     f1, 280(sp)
    fld     f2, 288(sp)
    fld     f3, 296(sp)
    fld     f4, 304(sp)
    fld     f5, 312(sp)
    fld     f6, 320(sp)
    fld     f7, 328(sp)
    fld     f8, 336(sp)
    fld     f9, 344(sp)
    fld     f10,352(sp)
    fld     f11,360(sp)
    fld     f12,368(sp)
    fld     f13,376(sp)
    fld     f14,384(sp)
    fld     f15,392(sp)
    fld     f16,400(sp)
    fld     f17,408(sp)
    fld     f18,416(sp)
    fld     f19,424(sp)
    fld     f20,432(sp)
    fld     f21,440(sp)
    fld     f22,448(sp)
    fld     f23,456(sp)
    fld     f24,464(sp)
    fld     f25,472(sp)
    fld     f26,480(sp)
    fld     f27,488(sp)
    fld     f28,496(sp)
    fld     f29,504(sp)
    fld     f30,512(sp)
    fld     f31,520(sp)
.Lno_fp_enter:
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
