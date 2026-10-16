#ifndef KERNEL_LIB_TYPES_HPP
#define KERNEL_LIB_TYPES_HPP

/**
 * @brief lib：零依赖的基础类型别名（参见 S4.1 与 S4.7）。
 *
 * @resp    给出全库统一使用的定宽整数别名（u8…u64、i8…i64、usize/isize），
 *          并用 static_assert 钉住 64 位别名的宽度。
 * @nonresp 不定义任何行为：这里只有别名与断言，没有函数、没有策略、不认识任何对象。
 * @onfail  没有失败路径：别名宽度不对时由 static_assert 在编译期报错。
 *
 * @note freestanding，所以不引入任何标准头："u64 是 8 字节"这件事不能靠标准库的
 *       <cstdint> 保证，而靠本文件末尾的两条断言。
 */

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
