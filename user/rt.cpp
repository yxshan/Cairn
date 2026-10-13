/* 用户程序的最小运行时。
 *
 * `-nostdlib` 下编译器仍可能为零初始化 / 结构体复制生成 `memset` / `memcpy` 调用
 * （M0-17 实测：init 和 echo 都各踩过一次）。抽成共享文件，所有用户程序都链它，
 * 免得每加一个程序就重复踩同一脚。*/

extern "C" void* memset(void* dst, int c, unsigned long n) noexcept
{
    auto* p = static_cast<unsigned char*>(dst);
    for (unsigned long i = 0; i < n; ++i) { p[i] = static_cast<unsigned char>(c); }
    return dst;
}

extern "C" void* memcpy(void* dst, const void* src, unsigned long n) noexcept
{
    auto* d = static_cast<unsigned char*>(dst);
    const auto* s = static_cast<const unsigned char*>(src);
    for (unsigned long i = 0; i < n; ++i) { d[i] = s[i]; }
    return dst;
}
