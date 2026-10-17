/* 探针核的入口：只在 S 模式（OpenSBI 跳进来，satp=Bare）下起一个栈，
 * 清一遍 .bss，然后调 probe_main。不建页表 —— 这次实验要的是 MMIO 与 SBI
 * 的可用性，不是地址空间。
 *
 * 由 docs/research/开发时检查系统-参考实现与可行性.md 的"实验"一节引用。
 */
.section .text.boot, "ax"
.globl _start

_start:
    la      sp, probe_stack_top
    /* 清 .bss：静态描述符表/环形队列必须是零，不然 used.idx 之类的初值不确定。 */
    la      t0, __bss_start
    la      t1, __bss_end
1:  bgeu    t0, t1, 2f
    sd      zero, 0(t0)
    addi    t0, t0, 8
    j       1b
2:  call    probe_main
3:  wfi
    j       3b

.section .bss
.align 4
probe_stack:
    .skip 16384
probe_stack_top:

/* S 模式的 trap 向量：只做"把 scause/stval/sepc 交出去"，不返回。 */
.section .text
.globl probe_trap_vector
probe_trap_vector:
    csrr    a0, scause
    csrr    a1, stval
    csrr    a2, sepc
    call    probe_trap_c
1:  wfi
    j       1b
