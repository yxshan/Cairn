#include <kernel/arch/console.hpp>
#include <kernel/arch/sbi.hpp>
#include <kernel/lib/core_fmt.hpp>

/**
 * @brief arch：控制台的早期出口（当前实现走 SBI legacy console）。
 *
 * @resp   逐字符把字节交给 SBI 输出、按 NUL 结尾输出字符串、输出带前缀的十六进制，
 *         以及停机；另有两个给引导期无栈 trap 向量用的 C 入口。
 * @nonresp 不做缓冲、不做格式化策略（十六进制由 lib 的纯格式化算，本模块只负责把
 *          算出来的字节送出去），也不认识 UART 的地址。
 * @onfail SBI 调用不返回错误码：写不出去就静默丢掉，因为这是最早期的出口，
 *         此时没有任何可以报错的地方（连日志本身都要靠它）。
 *
 * @note 为什么走 SBI（ADR-0017 §3，参见 docs/adr/0017-接口形状的七条裁决.md）：
 *       早期控制台由 M 模式的 OpenSBI 代劳，arch 因此不必知道 UART 的地址；
 *       dev 就绪后 console_putc 转发给 dev，不保留第二条写入路径。
 * @note 与 lib 的关系：arch 是 sink 的提供方，lib 是 sink 的持有方，
 *       方向 arch 到 lib（S3.2 允许，参见 docs/OS制作标准.md 的依赖矩阵）。
 */
namespace kernel::arch {

/**
 * @brief 输出一个字节。
 *
 * @param[in] c 要输出的字符（按无符号字节解释，避免符号扩展把高位带进 SBI 参数）。
 *
 * @post 字节已交给 SBI（实际何时上屏由 OpenSBI 决定）。
 * @note 逐个字符是 SBI legacy console 接口本身的形状（它只给 putchar），
 *       不是这里的取舍。
 */
void console_putc(char c) noexcept
{
    (void)sbi_call(Sbi_eid_console_putchar, 0,
                   static_cast<lib::u64>(static_cast<unsigned char>(c)));
}

/**
 * @brief 输出以 NUL 结尾的字符串。
 *
 * @param[in] s 字符串指针；必须是内核可直接访问的地址（本函数不做校验）。
 *
 * @post 从 s 起、到 NUL 之前的每个字节都已输出。
 */
void console_write(const char* s) noexcept
{
    for (; *s != '\0'; ++s) { console_putc(*s); }
}

/**
 * @brief 以十六进制输出一个值，带 0x 前缀。
 *
 * @param[in] v 要输出的值。
 *
 * @post 输出的形式是 "0x" 加若干位十六进制（不含前导零到固定宽度）。
 * @note 纯格式化在 lib（lib::to_hex），效果在本模块 —— 这条 arch 到 lib 的依赖
 *       是 S3.2 允许的方向，参见 docs/OS制作标准.md。
 */
void console_write_hex(unsigned long v) noexcept
{
    /* 20 字节够用：64 位值最多 16 位十六进制，加上可能的 "0x" 与结尾的 NUL。 */
    char buf[20]{};
    const auto r = lib::to_hex(lib::Span<char>{ buf, sizeof(buf) }, v);
    console_write("0x");
    /* 只输出真正写进 buf 的那几个字节（r.written），不扫到 NUL ——
     * 这样即使 to_hex 的缓冲区语义将来变了，输出长度也由它自己报出来。 */
    for (lib::usize i = 0; i < r.written; ++i) { console_putc(buf[i]); }
}

/**
 * @brief 停机：不再返回。
 *
 * @post 不再有指令流出本函数（wfi 循环）。
 * @note 作为 lib 的 halt sink 被安装；用 wfi 而不是死循环，是为了让 QEMU 不必空转。
 */
[[noreturn]] void halt() noexcept
{
    for (;;) { asm volatile("wfi"); }
}

/* boot.S 的无栈 trap 向量用这两个入口。
 * 直接走 SBI、不经过 lib 的 sink —— 因为它们可能在任何初始化之前被调用：
 * sink 由组合根安装，安装之前 lib 的输出是静默丢弃的，而引导期的 panic
 * 信息必须真的打出来。 */

/** @brief 早期字符串输出（引导期无栈 trap 向量专用；不依赖 lib 的 sink）。 */
extern "C" void arch_early_putstr(const char* s) noexcept { console_write(s); }

/** @brief 早期十六进制输出（引导期无栈 trap 向量专用；不依赖 lib 的 sink）。 */
extern "C" void arch_early_puthex(unsigned long v) noexcept { console_write_hex(v); }

} // namespace kernel::arch
