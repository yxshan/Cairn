/**
 * @brief syscall 各子系统 TU 之间的内部声明（不是对外接口）。
 * @resp   提供跨 TU 共用的短类型别名、inline 小工具，以及各子系统 TU 导出给分发表的入口声明。
 * @nonresp 不定义对外接口 —— 对外接口只有 `include/kernel/syscall/syscall.hpp` 里那两条。
 * @onfail 某个 TU 的签名与这里的声明不一致时由编译器报错；不静默、不降级为警告。
 * @note   为什么 `install_fd` 在这里：它是模板（`create<T, GAll, S>`），
 *         模板定义必须对被实例化的 TU 可见，放 .cpp 里编不过。
 * @note   本文件的东西不是稳定接口：改它只需同步本目录内的 TU。
 */
#pragma once

#include <kernel/arch/csr.hpp>     // 崩溃记录的 CSR 字段（scause / stval / sepc / satp）
#include <kernel/arch/mem.hpp>
#include <kernel/arch/timer.hpp>   // `AT_RANDOM` 的熵源（read_time）
#include <kernel/dev/trace.hpp>    // 结构化事件与崩溃记录（L3 / L2）
#include <kernel/lib/assert.hpp>
#include <kernel/lib/console.hpp>
#include <kernel/sched/sched.hpp>
#include <kernel/fs/fs.hpp>
#include <kernel/proc/proc.hpp>
#include <kernel/vm/address_space.hpp>
#include <kernel/vm/core_argblock.hpp>
#include <kernel/vm/elf.hpp>
#include <kernel/syscall/syscall.hpp>
#include <kernel/vm/addr.hpp>

namespace kernel::syscall {

// 原文件在匿名命名空间里有一行 `using lib::u64;`，新 TU 看不到它，这里补上。
using lib::u64;
using lib::i64;
using lib::usize;
using lib::u8;
using lib::u16;
using lib::u32;

/* ---- 跨 TU 共用的小工具 ---- */

template <class T, auto S>
[[nodiscard]] lib::u64 install_fd(proc::Pid me, lib::u8 kind, lib::u64 object, bool cloexec,
                                  lib::u64 init_offset, bool use_ofd) noexcept
{
    auto& sp = proc::space_of(me);
    const auto minted = sp.create<T, lib::GAll, S>(object);
    if (!minted.has_value()) { return 0; }                        // 能力表满

    lib::u64 fd = 0;
    for (lib::u64 k = 3; k < proc::Max_fds; ++k) {                // 0/1/2 留给标准流
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && !d.value().used) { fd = k; break; }
    }
    if (fd == 0) { (void)sp.release(minted.value().id()); return 0; }   // fd 表满：归还刚铸的能力

    // 先全部装好 `File_desc` 再一次性 `fd_set`：中途失败就归还能力与 ofd，
    // 不让"半个表项"在 fd 表里存活 —— 那会让 close_fd 释放一个没配过对的能力。
    proc::File_desc nd{};
    nd.used    = true;
    nd.kind    = kind;
    nd.object  = object;
    nd.cap     = minted.value().id();
    nd.cloexec = cloexec;
    nd.offset  = init_offset;

    if (use_ofd) {
        const lib::u64 od = proc::ofd_alloc(me);
        if (od == 0) { (void)sp.release(minted.value().id()); return 0; }
        nd.ofd = od;
        proc::ofd_set(me, od, proc::Ofd{ true, init_offset });
    }
    proc::fd_set(me, fd, nd);
    return fd;
}

[[nodiscard]] inline bool fd_has_cap(proc::File_desc const& d) noexcept
{
    return d.kind == proc::Fd_kind_file || d.kind == proc::Fd_kind_channel
        || d.kind == proc::Fd_kind_dir;
}

inline lib::u64 rd_le64(const lib::u8* p) noexcept
{
    lib::u64 v = 0;
    for (int i = 7; i >= 0; --i) { v = (v << 8) | p[i]; }
    return v;
}

inline lib::u32 rd_le32(const lib::u8* p) noexcept
{
    return static_cast<lib::u32>(p[0]) | (static_cast<lib::u32>(p[1]) << 8) |
           (static_cast<lib::u32>(p[2]) << 16) | (static_cast<lib::u32>(p[3]) << 24);
}

inline void wr_le64(lib::u8* p, lib::u64 v) noexcept
{
    for (int i = 0; i < 8; ++i) { p[i] = static_cast<lib::u8>(v >> (i * 8)); }
}

inline void wr_le32(lib::u8* p, lib::u32 v) noexcept
{
    for (int i = 0; i < 4; ++i) { p[i] = static_cast<lib::u8>(v >> (i * 8)); }
}

inline lib::u16 rd_le16(const lib::u8* p) noexcept
{
    return static_cast<lib::u16>(static_cast<lib::u16>(p[0])
                                 | (static_cast<lib::u16>(p[1]) << 8));
}

inline void wr_le16(lib::u8* p, lib::u16 v) noexcept
{
    p[0] = static_cast<lib::u8>(v & 0xFF);
    p[1] = static_cast<lib::u8>((v >> 8) & 0xFF);
}

/* ---- ipc 子系统内的类型：分发表与其它 TU 都要看到 ---- */

struct Two_fds
{
    lib::u64 a = 0;
    lib::u64 b = 0;
    [[nodiscard]] bool ok() const noexcept { return a != 0 && b != 0; }
};

struct Sendmsg_hdr { lib::u64 iov_ptr, iov_cnt, ctl_ptr, ctl_len; };

struct Recvmsg_out { lib::u64 iov_ptr, iov_cnt, ctl_ptr; };


/* ---- 由各子系统 TU 提供、供分发表调用的入口 ---- */

[[nodiscard]] bool channel_has_writer(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept;

[[nodiscard]] bool channel_has_reader(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept;

[[nodiscard]] lib::i64 channel_full_errno(const char* what) noexcept;

[[nodiscard]] Two_fds find_two_free_fds(proc::Pid me) noexcept;

[[nodiscard]] lib::i64 do_socketpair(lib::u64 a3) noexcept;

[[nodiscard]] lib::i64 pipe2_install(proc::Pid me, lib::u64 fd_r, lib::u64 fd_w) noexcept;

[[nodiscard]] lib::i64 do_pipe2(lib::u64 a0) noexcept;

[[nodiscard]] lib::Optional<Sendmsg_hdr> sendmsg_read_hdr(lib::u64 a1) noexcept;

[[nodiscard]] lib::i64 sendmsg_fill_iov(const Sendmsg_hdr& h, ipc::Message& msg) noexcept;

[[nodiscard]] lib::i64 sendmsg_one_fd(proc::Pid me, lib::u32 fd, ipc::Message& msg) noexcept;

[[nodiscard]] lib::i64 sendmsg_take_ctrl(proc::Pid me, const Sendmsg_hdr& h, ipc::Message& msg) noexcept;

[[nodiscard]] lib::i64 do_sendmsg(lib::u64 a0, lib::u64 a1) noexcept;

[[nodiscard]] lib::Optional<Recvmsg_out> recvmsg_read_hdr(lib::u64 a1) noexcept;

[[nodiscard]] lib::i64 recvmsg_write_iov(const Recvmsg_out& o, const ipc::Message& r) noexcept;

[[nodiscard]] lib::i64 recvmsg_install_cap(proc::Pid me, const ipc::Message& r, lib::u64 ctl_ptr) noexcept;

[[nodiscard]] lib::i64 do_recvmsg(lib::u64 a0, lib::u64 a1) noexcept;



/* ---- misc ---- */
[[nodiscard]] lib::i64 do_nanosleep(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_clock_gettime(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_uname(lib::u64 a0) noexcept;
[[nodiscard]] lib::i64 do_cap_rights_limit(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_cap_rights_get(lib::u64 a0) noexcept;
[[nodiscard]] lib::i64 do_ioctl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 ioctl_tcgets(lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 ioctl_tcsets(lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 ioctl_winsize(lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 ioctl_pgrp(proc::Pid me, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 ioctl_fionread(lib::u64 a2) noexcept;

} // namespace kernel::syscall
