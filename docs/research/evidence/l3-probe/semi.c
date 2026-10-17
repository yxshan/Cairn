/* 半主机（semihosting）探针：只回答一件事 ——
 * QEMU 的 riscv64 virt 上，S 模式的 semihosting SYS_WRITE0 能不能把字节送出去？
 *
 * RISC-V semihosting 的调用序列是固定的三条指令（见 RISC-V semihosting 规范 /
 * QEMU semihosting 实现）：slli x0,x0,0x1f; ebreak; srai x0,x0,0x7
 * 编号：SYS_WRITE0 = 0x04，参数 a0 = 字符串指针。
 *
 * 由 docs/research/开发时检查系统-参考实现与可行性.md 的"实验三"引用。
 */

typedef unsigned char u8;
typedef unsigned long u64;

static void sbi_putc(char c)
{
    register u64 a0 asm("a0") = (u64)(u8)c;
    register u64 a7 asm("a7") = 1;
    asm volatile("ecall" : "+r"(a0) : "r"(a7) : "memory");
}

static void puts_(const char* s) { while (*s != '\0') { sbi_putc(*s++); } }

/* RISC-V 的调用号在 a0（不是 a7）：QEMU semihosting/arm-compat-semi.c 里
 * nr = cs->cc->semi_ops->arg(cs, 0)，而 riscv 的 arg(0) 就是 gpr[xA0]。
 * 用 -DBAD_CALL 编出来的变体故意把调用号放进 a7、指针放进 a0，
 * 第一次就是这么写错的 —— QEMU 把它当成 "SWI 0x80200119" 并 abort（见 logs/e3a-*）。 */
static void semi_write0(const char* s)
{
#ifdef BAD_CALL
    register u64 a0 asm("a0") = (u64)s;
    register u64 a7 asm("a7") = 4;          /* 错：调用号放这里没人看 */
    asm volatile(".option push\n"
                 ".option norvc\n"
                 "slli x0, x0, 0x1f\n"
                 "ebreak\n"
                 "srai x0, x0, 0x7\n"
                 ".option pop\n"
                 : "+r"(a0)
                 : "r"(a7)
                 : "memory");
#else
    register u64 a0 asm("a0") = 4;          /* SYS_WRITE0 */
    register u64 a1 asm("a1") = (u64)s;     /* 参数 0 = 字符串指针 */
    asm volatile(".option push\n"
                 ".option norvc\n"
                 "slli x0, x0, 0x1f\n"
                 "ebreak\n"
                 "srai x0, x0, 0x7\n"
                 ".option pop\n"
                 : "+r"(a0)
                 : "r"(a1)
                 : "memory");
#endif
}

void probe_main(void)
{
    puts_("\n=== SEMI PROBE START ===\n");
    puts_("S1 about-to-call-semihosting\n");
    semi_write0("S2 SEMIHOSTING-WRITE0-OK\n");
    puts_("S3 back-from-semihosting\n");
    puts_("=== SEMI PROBE END ===\n");
}

/* probe_start.S 的 trap 向量需要一个 C 入口（本探针不预期任何 trap）。 */
void probe_trap_c(unsigned long cause, unsigned long tval, unsigned long epc)
{
    (void)cause; (void)tval; (void)epc;
    puts_("TRAP in semi probe\n");
}
