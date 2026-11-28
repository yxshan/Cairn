/* boot.S：M0-2 的引导入口 —— higher-half 蹦床（@see ADR-0011，参见 docs/adr/0011-地址窗口划分.md）
 *
 * @brief 从物理地址起步：重设 stvec、建页表、切 satp、跳到内核高地址，并在这之前打开浮点单元。
 * @resp   建立引导期页表（恒等映射 + 直映射 + MMIO 窗口）、打开浮点单元、清 .bss 与页表区、
 *         跳到高地址后卸掉低地址恒等映射，再把控制权交给 kernel_main。
 * @nonresp 不初始化任何设备、不建进程、不处理陷入（这里只有一个无栈的 panic 向量，
 *          真正的向量由 arch::install_trap_vector 在 C++ 侧装上）。
 * @onfail 这一层没有任何恢复手段：出不来就停住（.Lpark 的 wfi 循环），
 *         能做的只是把那一次陷入的 scause/sepc 打到控制台。
 *
 * 时间线：
 *   ① 进入时 satp=0（Bare），PC 是物理地址 0x8020_0000
 *   ② 建页表、写 satp、sfence.vma
 *   ③ 跳转到高地址（VMA）
 *   ④ 卸掉低地址恒等映射
 *
 * 为什么第 ③ 步要用"绝对 VMA"而不是 la：
 *   la 是 PC 相对的。此刻 PC 是 LMA，所以 la high_entry 算出的是
 *   high_entry 的 LMA，跳过去等于没切。故把 VMA 存进一个字面量再 ld。
 *
 * 为什么恒等映射必须存在：
 *   csrw satp 之后的下一次取指仍发生在低 PC。那一页必须已映射，
 *   否则会触发指令页错误——而此时连 trap 向量都在未映射区。
 *
 * 注意 06-entry 的 P9：OpenSBI 留下 stvec = 入口地址，故第一条实质指令
 *   就是重设 stvec，且目标必须不依赖栈（sp 尚未建立）。
 */

.section .text.boot, "ax"
.globl _start

_start:
    /* ① 第一件事：设 stvec（此刻 PC=LMA，故 la 给出物理地址，Bare 下可用） */
    la      t0, boot_trap_vector
    csrw    stvec, t0

    /* ② 只留 hart 0；其余 hart 直接去停机循环（v1 是单 hart 系统） */
    bnez    a0, .Lpark

    /* ③ 引导栈（此刻 LMA 即物理地址，恒等映射区） */
    la      sp, __stack_top

    /* ④ 清 .bss + 页表区 + 栈（一直清到镜像尾，最省事且安全） */
    la      t0, __bss_start
    la      t1, __kernel_end
.Lbss:
    bgeu    t0, t1, .Lbss_done
    sd      zero, 0(t0)
    addi    t0, t0, 8
    j       .Lbss
.Lbss_done:

    /* ⑤ 打开浮点单元（参见 ADR-0020：浮点进入 trap 帧，docs/adr/0020-浮点进入trap帧.md）。
     *
     * 原来是 csrc sstatus, (3<<13) —— 显式把 FS 清成 Off，而 OpenSBI v1.7 进 S 模式前
     * 本来已置 mstatus.FS = Initial（t1 审计 §1.2，参见 docs/v1/子代理-t1-审计.md），
     * 所以 FS=Off 是本内核自己造成的。
     * 后果（实测，P1）：U 态第一条 FP 指令就是非法指令。t2 交付的静态 busybox（参见
     * docs/v1/子代理-v14-A1-浮点审计.md 的逐助记符复核）是硬浮点：1686 条 FP 指令，
     * FS=Off 时它一条都跑不了。
     *
     * 现在显式置 FS = Dirty(3)：S 模式与 U 模式都能执行 F/D 指令，且
     * trap.S 的 fsd/fld 保存/恢复本身也依赖它（FS=Off 时那些指令同样会陷入）。
     * boot_seq.cpp 的 sstatus_user 里再显式写一次 —— 不依赖"它会不会沿 sstatus 传播"。 */
    li      t0, (3 << 13)
    csrs    sstatus, t0

    /* ================= 建页表 ================= */
    la      t0, boot_root_pt
    la      t1, boot_l1_boot
    la      t2, boot_l1_ram

    /* root[2] = &l1_boot | V   —— 蹦床的恒等映射（U=0），跳过 satp 后即卸掉 */
    srli    t3, t1, 12
    slli    t3, t3, 10
    ori     t3, t3, 0x1
    sd      t3, 16(t0)                      /* 2 * 8 */

    /* root[256] = 1 GiB 叶，映射到 PA 0x0，U=0 / R+W / G / A / D  —— MMIO 窗口 */
    li      t3, 0xE7
    li      t4, 2048                        /* 256 * 8，超出 sd 的 12 位立即数范围 */
    add     t4, t0, t4
    sd      t3, 0(t4)

    /* root[386] = &l1_ram | V  —— RAM 直映射 */
    srli    t3, t2, 12
    slli    t3, t3, 10
    ori     t3, t3, 0x1
    li      t4, 386*8
    add     t4, t0, t4
    sd      t3, 0(t4)

    /* l1_boot[1] = 2 MiB 叶，映射到 PA 0x8020_0000，U=0 / R+W+X / G / A / D
     * 覆盖镜像 + .bss + 页表 + 栈（同处前 2 MiB） */
    li      t3, 0x80200000
    srli    t3, t3, 12
    slli    t3, t3, 10
    ori     t3, t3, 0xEF
    sd      t3, 8(t1)                       /* 1 * 8 */

    /* 直映射：2 MiB 叶，映射到 PA 0x8000_0000 + k*2MiB，条目数由 RAM 大小算出。
     *
     * 这里原来是写死的 64（= 128 MiB）。改内存大小之后忘了改它，
     *    症状是"访问直映射里超过 128 MiB 的部分触发存储页错误" ——
     *    而 stval 是个看着完全正常的直映射地址，非常难从现象推回"这张表少了一半"。
     *    条目数必须跟着 CAIRN_RAM_MB 走（ASFLAGS 里带进来了）。 */
    li      t3, 0x80000000
    li      t5, (CAIRN_RAM_MB / 2)
.Lram:
    srli    t4, t3, 12
    slli    t4, t4, 10
    ori     t4, t4, 0xEF
    sd      t4, 0(t2)
    addi    t2, t2, 8
    li      t6, 0x200000
    add     t3, t3, t6
    addi    t5, t5, -1
    bnez    t5, .Lram

    /* ================= 切 satp ================= */
    la      t0, boot_root_pt
    srli    t0, t0, 12                      /* PPN */
    li      t1, 8
    slli    t1, t1, 60                      /* mode = Sv39 */
    or      t0, t0, t1
    csrw    satp, t0
    sfence.vma

    /* ================= 跳转到高地址 ================= */
    la      t1, .Lhigh_va_ptr               /* PC 相对，所以仍是 LMA */
    ld      t0, 0(t1)                       /* 装载的是链接期算出的 VMA */
    jr      t0

.align 3
.Lhigh_va_ptr:
    .quad .Lhigh_entry

/* ---- 以下运行在高地址 ---- */
.Lhigh_entry:
    /* 重设 stvec：此刻 PC 是高地址，故 la 给出 VMA（已由直映射覆盖） */
    la      t0, boot_trap_vector
    csrw    stvec, t0

    /* 栈改用高地址 */
    la      sp, __stack_top

    /* 卸掉低地址恒等映射：清 root[2]，于是下半天不再有内核映射 */
    la      t0, boot_root_pt
    sd      zero, 16(t0)
    sfence.vma

    call    kernel_main

.Lpark:
    wfi
    j       .Lpark

/* 无栈 trap 向量：PC 相对，故在 LMA（Bare）与 VMA（Sv39）下都成立。
 * 一旦走到这里就不再返回，因此不保存任何寄存器，也不建立栈。 */
.align 4
boot_trap_vector:
    csrr    a0, scause
    csrr    a1, sepc
    la      a2, msg_trap_scause
    mv      a0, a1
    call    arch_early_puthex
    la      a0, msg_trap_scause
    call    arch_early_putstr
    la      a0, msg_trap_newline
    call    arch_early_putstr
    j       .Lpark

/* ================= 引导期静态页表 ================= */
.section .bss.boot_pt, "aw", @nobits
.align 12
.globl boot_root_pt
boot_root_pt:   .skip 4096
.globl boot_l1_boot
boot_l1_boot:   .skip 4096
.globl boot_l1_ram
boot_l1_ram:    .skip 4096

.section .rodata
msg_trap_scause:
    .asciz "PANIC: unexpected trap, sepc="
msg_trap_newline:
    .asciz "\n"
