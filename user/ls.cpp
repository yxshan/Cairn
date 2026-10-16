/** @brief 最小的目录列举程序：判据是"能列出 initramfs"（@see docs/v1/待完成清单.md §2.5）。
 * @resp    走标准路径：`openat` 拿目录 fd，再反复 `getdents64`（@see docs/abi/riscv64-syscalls.tsv）解码打印。
 * @nonresp 不假设任何内核内部结构：目录项就是 `struct linux_dirent64`（@see 同上）；不排序、不解析选项。
 * @onfail  `openat` 失败就打印 FAILED 并以 1 退出；`n <= 0` 视为读完，正常收尾。
 * @note    本程序已实测可用，但暂不接回 `init` 的门禁流程（见 §2.5 的入口栈缺陷），所以输出不进 make test。 */
#include "sys.hpp"
// @brief 入口：可选参数 `argv[1]` 是要列举的目录（缺省 `/`）；逐项打到串口，结束时打印 `ls: done`。
extern "C" void _start(long argc, char** argv) noexcept
{
    const char* dir = (argc > 1 && argv[1] != nullptr) ? argv[1] : "/";
// dirfd 参数必须显式给：AT_FDCWD(-100) 表示"按调用方的 cwd 解析这个绝对路径"。
    const i64 fd = usr::sys4(usr::Nr_openat, static_cast<u64>(-100) /* AT_FDCWD */,
                             reinterpret_cast<u64>(dir), 0, 0);
    if (fd < 0) {
        usr::write_str("ls: open FAILED: ");
        usr::write_str(dir);
        usr::write_str("\n");
        (void)usr::sys1(usr::Nr_exit, 1);
    }
// 只读 256 字节：目录项长度可变，所以必须"边读边解"，不能假设一次 getdents64 就拿到全部。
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
            // 用记录自己报的 `d_reclen` 定界，不读记录之外的字节（那之外是下一条记录，或缓冲区里未定义的内容）。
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
