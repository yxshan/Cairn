/** @brief 用户程序的最小运行时：`-nostdlib` 下编译器仍可能为零初始化与结构体复制生成 `memset`/`memcpy` 调用。
 * @resp    提供这两个符号。抽成共享文件是因为所有用户程序都链它，免得每加一个程序就重复踩同一脚。
 * @nonresp 不提供其它 libc 符号：缺哪个符号就直接链接失败，这是有意的（本层只补编译器自发调用的那两个）。
 * @onfail  无失败路径：不分配、不检查边界，只做逐字节搬运。
 * @note    M0-17 实测：init 与 echo 都各踩过一次"编译器自发调 memset / memcpy"。 */
// @brief 把 `[dst, dst+n)` 的每个字节写成 `c`，返回 `dst`。必须 `extern "C"`：编译器自发调用时按 C 符号名发 call。
extern "C" void* memset(void* dst, int c, unsigned long n) noexcept
{
    auto* p = static_cast<unsigned char*>(dst);
    for (unsigned long i = 0; i < n; ++i) { p[i] = static_cast<unsigned char>(c); }
    return dst;
}
// @brief 把 `[src, src+n)` 逐字节拷到 `dst`，返回 `dst`。要求 `extern "C"` 的理由同 `memset`。
extern "C" void* memcpy(void* dst, const void* src, unsigned long n) noexcept
{
    auto* d = static_cast<unsigned char*>(dst);
    const auto* s = static_cast<const unsigned char*>(src);
    for (unsigned long i = 0; i < n; ++i) { d[i] = s[i]; }
    return dst;
}
