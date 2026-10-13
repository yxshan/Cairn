#ifndef KERNEL_LIB_ASSERT_HPP
#define KERNEL_LIB_ASSERT_HPP

/* lib：内部不变式的检查（S4.5）。
 *
 * 与 `Result<T,E>` 的分工（S4.5 的表）：
 *   可预期失败 → `Result`；**内部不变式被破坏 → 本文件**。*/

#include <kernel/lib/console.hpp>

#define KASSERT(cond)                                                          \
    do {                                                                       \
        if (!(cond)) { ::kernel::lib::panic("ASSERT failed: " #cond); }         \
    } while (0)

#endif
