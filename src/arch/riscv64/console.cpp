#include <kernel/arch/console.hpp>
#include <kernel/arch/sbi.hpp>
#include <kernel/lib/core_fmt.hpp>

namespace kernel::arch {

void console_putc(char c) noexcept
{
    (void)sbi_call(Sbi_eid_console_putchar, 0,
                   static_cast<lib::u64>(static_cast<unsigned char>(c)));
}

void console_write(const char* s) noexcept
{
    for (; *s != '\0'; ++s) { console_putc(*s); }
}

/* arch → lib 的依赖（S3.2 允许）：纯格式化在 lib，效果在本模块。 */
void console_write_hex(unsigned long v) noexcept
{
    char buf[20]{};
    const auto r = lib::to_hex(lib::Span<char>{ buf, sizeof(buf) }, v);
    console_write("0x");
    for (lib::usize i = 0; i < r.written; ++i) { console_putc(buf[i]); }
}

[[noreturn]] void halt() noexcept
{
    for (;;) { asm volatile("wfi"); }
}

/* boot.S 的无栈 trap 向量用这两个入口。
 * ⚠️ 直接走 SBI，不经过 lib 的 sink —— 因为它们可能在任何初始化之前被调用。 */
extern "C" void arch_early_putstr(const char* s) noexcept { console_write(s); }
extern "C" void arch_early_puthex(unsigned long v) noexcept { console_write_hex(v); }

} // namespace kernel::arch
