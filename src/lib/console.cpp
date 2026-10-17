#include <kernel/lib/console.hpp>
#include <kernel/lib/core_fmt.hpp>

/**
 * @brief 控制台输出与 panic 的副作用外壳：把格式化后的字符交给安装好的 sink。
 *
 * @resp    持有两个输出 sink（逐字符输出、停机），并提供 printf 风格的格式化输出、
 *          字符串输出与 panic 终止路径。
 * @nonresp 不决定「输出到哪里」—— 那是 arch 的串口驱动；也不做内存分配。
 *          lib 不依赖任何模块，所以只能由组合根在引导时把 sink 装进来。
 * @onfail  sink 尚未安装时输出静默丢弃，不 panic（引导蹦床有自己的汇编 panic 路径，
 *          不会走到这里）；panic 本身不返回，sink 缺失时用编译器的 trap 兜底。
 *
 * @note 可变状态的形态：两个 sink 指针都是内部链接 + constinit 的单一命名所有者，
 *       只能经本文件的 set_console_sink / set_halt_sink 写入。
 * @note 没有打印指针的转换：C++ 里把指针转成整数必须用 reinterpret_cast，
 *       而那条转换被限制在 arch 目录内。打印地址请写 0x%x 并传 u64。
 * @see ADR-0015
 */

namespace kernel::lib {

namespace {

//  单一命名的所有者：内部链接 + constinit，只能经本文件的 set_* 接口写入。
// 这样 lib 不需要认识 arch 的串口驱动，依赖方向只保持「syscall 到 lib」与「arch 到 lib」。
constinit void (*g_console_sink)(char) = nullptr;
constinit void (*g_halt_sink)() = nullptr;
//  崩溃路径的机器可读出口：由组合根装进来（dev 的 trace 写 panic_rec 与 emerg_wr）。
//  lib 不认识 dev，所以这里只能是一个函数指针。
constinit void (*g_panic_sink)() = nullptr;

//  24 字节缓冲够放 u64 的十进制（最长 20 位）加符号，且刻意留了余量：
// 缓冲一旦偏小，下面的循环只写 r.written 个字节，截断由 core_fmt 报告。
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

//  安装副作用。由组合根在引导最早期调用，只调用一次；
// 之所以用函数而不是让调用方直接写全局：写入点只有这一处可检索。
void set_console_sink(void (*sink)(char)) noexcept { g_console_sink = sink; }
void set_halt_sink(void (*sink)()) noexcept { g_halt_sink = sink; }
void set_panic_sink(void (*sink)()) noexcept { g_panic_sink = sink; }

//  sink 未安装时静默丢弃，而不是 panic：panic 自己也要用 putc 输出，
// 在这里 panic 会递归。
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
        //  没有 'p'：见本文件头与 console.hpp 的说明
        // （把指针转成整数要 reinterpret_cast，而它被限制在 arch 目录内）。
        case '%': putc('%'); break;
        //  格式串以 '%' 结尾：必须先结束可变参数遍历再返回，
        // 否则 va_end 被跳过，后续在同一条栈上的格式化输出会读到错位的参数。
        case '\0': __builtin_va_end(ap); return;
        default:  putc('%'); putc(*p); break;      // 未知转换：字面输出，不 panic
        }
    }

    __builtin_va_end(ap);
}

//  内部不变式被破坏时的终止路径，不返回。
// 先输出再停机：顺序不能反，否则日志里看不到原因。
// 最后的 trap 是兜底 —— sink 未安装时也不能「返回」到一个已经不变量尽失的内核。
void panic(const char* msg) noexcept
{
    //  崩溃路径的第一条输出走机器可读的出口（panic_rec 加 emerg_wr），
    //  再走控制台。顺序是契约：交付报告里的 gate 检查守这一条，别对调。
    if (g_panic_sink != nullptr) { g_panic_sink(); }
    puts("PANIC: ");
    puts(msg);
    putc('\n');
    if (g_halt_sink != nullptr) { g_halt_sink(); }
    __builtin_trap();     // 兜底：sink 未安装时也不返回（无需头文件、无需内联汇编）
}

} // namespace kernel::lib
