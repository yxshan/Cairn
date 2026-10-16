#ifndef KERNEL_LIB_ASSERT_HPP
#define KERNEL_LIB_ASSERT_HPP

/**
 * @brief lib：内部不变式的检查（参见 S4.5）。
 *
 * @resp    提供 `KASSERT`：条件不成立时打印失败的表达式并 panic。
 * @nonresp 不处理可预期失败：那种情形要用 `Result<T,E>` 把错误交给调用方
 *          （分工见 S4.5 的表，参见之）。
 * @onfail  失败即停机：`panic` 不返回，所以宏之后的代码不可达。
 *
 * @note 只在"继续跑下去已经没有意义"的地方用它：拿它当普通错误处理，
 *       会把可恢复的失败变成整个系统停摆。
 * @warning 传入的条件会被字符串化后打印，所以它必须是能写成表达式的形式；
 *          宏在所有构建里都生效，没有 release 版本。
 */

#include <kernel/lib/console.hpp>

#define KASSERT(cond)                                                          \
    do {                                                                       \
        if (!(cond)) { ::kernel::lib::panic("ASSERT failed: " #cond); }         \
    } while (0)

#endif
