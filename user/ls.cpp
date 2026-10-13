/* B2：最小的目录列举 —— 判据是"能列出 initramfs"。
 *
 * 走的是标准路径：`openat` 拿到目录 fd → `getdents64` 反复读。
 * **不假设任何内核内部结构** —— 目录项就是 `struct linux_dirent64`。*/

#include "sys.hpp"

extern "C" void _start(long argc, char** argv) noexcept
{
    const char* dir = (argc > 1 && argv[1] != nullptr) ? argv[1] : "/";

    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100) /* AT_FDCWD */,
                             reinterpret_cast<u64>(dir), 0, 0);
    if (fd < 0) {
        usr::write_str("ls: open FAILED: ");
        usr::write_str(dir);
        usr::write_str("\n");
        (void)usr::sys1(usr::Nr_exit, 1);
    }

    unsigned char buf[256]{};
    for (;;) {
        const i64 n = usr::sys3(usr::Nr_getdents64, static_cast<u64>(fd),
                                reinterpret_cast<u64>(buf), sizeof(buf));
        if (n <= 0) { break; }
        i64 off = 0;
        while (off + 19 <= n) {
            const unsigned char* rec = buf + off;
            const u64 reclen = static_cast<u64>(rec[16]) |
                               (static_cast<u64>(rec[17]) << 8);
            if (reclen == 0) { break; }
            /* **按 `d_reclen` 定界**，不依赖记录之外的字节 */
            const char* nm = reinterpret_cast<const char*>(rec + 19);
            u64 nlen = 0;
            while (19 + nlen < reclen && nm[nlen] != 0) { ++nlen; }
            if (!(nlen == 1 && nm[0] == '.')) {
                char nb[260]{};
                for (u64 k = 0; k < nlen && k < sizeof(nb) - 1; ++k) { nb[k] = nm[k]; }
                usr::write_str(nb);
                usr::write_str(rec[18] == 4 ? "/\n" : "\n");
            }
            off += static_cast<i64>(reclen);
        }
    }
    (void)usr::sys1(usr::Nr_close, static_cast<u64>(fd));
    usr::write_str("ls: done\n");
    (void)usr::sys1(usr::Nr_exit, 0);
    for (;;) { }
}
