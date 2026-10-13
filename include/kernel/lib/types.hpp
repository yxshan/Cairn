#ifndef KERNEL_LIB_TYPES_HPP
#define KERNEL_LIB_TYPES_HPP

/* lib：零依赖的基础类型（S4.1 / S4.7）。
 * freestanding ⇒ 不引入任何标准头。*/

namespace kernel::lib {

using u8    = unsigned char;
using u16   = unsigned short;
using u32   = unsigned int;
using u64   = unsigned long;

using i8    = signed char;
using i16   = short;
using i32   = int;
using i64   = long;

using usize = unsigned long;
using isize = long;

static_assert(sizeof(u64) == 8);
static_assert(sizeof(usize) == 8);

} // namespace kernel::lib

#endif
