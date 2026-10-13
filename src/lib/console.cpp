#include <kernel/lib/console.hpp>
#include <kernel/lib/core_fmt.hpp>

namespace kernel::lib {

namespace {

/* F4 允许的"单一命名的所有者"：内部链接 + `constinit`（S4.1），
 * 只能经本文件的 set_* 接口写入。 */
constinit void (*g_console_sink)(char) = nullptr;
constinit void (*g_halt_sink)() = nullptr;

void write_u64(u64 v, bool hex) noexcept
{
    char buf[24]{};
    const auto r = hex ? to_hex(Span<char>{ buf, sizeof(buf) }, v)
                       : to_dec(Span<char>{ buf, sizeof(buf) }, v);
    for (usize i = 0; i < r.written; ++i) { putc(buf[i]); }
}

void write_i64(i64 v) noexcept
{
    char buf[24]{};
    const auto r = to_i64_dec(Span<char>{ buf, sizeof(buf) }, v);
    for (usize i = 0; i < r.written; ++i) { putc(buf[i]); }
}

} // namespace

void set_console_sink(void (*sink)(char)) noexcept { g_console_sink = sink; }
void set_halt_sink(void (*sink)()) noexcept { g_halt_sink = sink; }

void putc(char c) noexcept
{
    if (g_console_sink != nullptr) { g_console_sink(c); }
}

void puts(const char* s) noexcept
{
    if (s == nullptr) { return; }
    for (; *s != '\0'; ++s) { putc(*s); }
}

void kprintf(const char* fmt, ...) noexcept
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);

    for (const char* p = fmt; *p != '\0'; ++p) {
        if (*p != '%') { putc(*p); continue; }

        ++p;
        switch (*p) {
        case 's': {
            const char* s = __builtin_va_arg(ap, const char*);
            puts(s != nullptr ? s : "(null)");
            break;
        }
        case 'd': write_i64(__builtin_va_arg(ap, i64)); break;
        case 'u': write_u64(__builtin_va_arg(ap, u64), false); break;
        case 'x': write_u64(__builtin_va_arg(ap, u64), true); break;
        /* 没有 'p'：见 console.hpp 的说明（ADR-0015 禁止 arch 之外的 reinterpret_cast）。 */
        case '%': putc('%'); break;
        case '\0': __builtin_va_end(ap); return;   // 格式串以 '%' 结尾
        default:  putc('%'); putc(*p); break;      // 未知转换：字面输出
        }
    }

    __builtin_va_end(ap);
}

void panic(const char* msg) noexcept
{
    puts("PANIC: ");
    puts(msg);
    putc('\n');
    if (g_halt_sink != nullptr) { g_halt_sink(); }
    __builtin_trap();     // 兜底：sink 未安装时也不返回（无需头文件、无需内联汇编）
}

} // namespace kernel::lib
