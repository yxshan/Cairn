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


/* ---- fs 子系统内的类型 ---- */
struct Path_res {
    char       full[fs::Cpio_max_name]{};   // 规范化后的绝对路径
    char       parent[fs::Cpio_max_name]{}; // 父目录
    char       base[fs::Cpio_max_name]{};   // 最后一段
    lib::Slot_id parent_cap{};   // 给父目录授权用的能力槽位
    bool       lookup  = false;  // 父目录上有 Lookup
    bool       write   = false;  // 父目录上有 Write（且没跨目录降级）
    bool       create  = false;  // 父目录上有 Create（同上）
    bool       unlink  = false;  // 父目录上有 Unlink（同上）
    bool       rn_src  = false;  // 父目录上有 RenameSource（同上）
    bool       rn_tgt  = false;  // 父目录上有 RenameTarget（同上）
    lib::i64   err     = 0;      // 非 0 表示失败，值是负 errno
};

struct Openat_req {                     // 解析后的请求
    bool wr = false, want_creat = false, want_excl = false, want_trunc = false,
         want_append = false, want_dir = false, o_cloexec = false;
};

struct Openat_where {                   // 从哪开始解析、拼出的绝对路径
    char base_dir[fs::Cpio_max_name]{};
    char full[fs::Cpio_max_name]{};
    lib::Slot_id dir_cap{};
    bool base_derived = false;
    lib::i64 err = 0;
};

struct Openat_perm {                    // 父目录上的三项授权
    lib::Slot_id parent_cap{};
    bool derived = false;
    bool p_lookup = false, p_write = false, p_create = false;
    lib::i64 err = 0;
};

struct Openat_cwd {                    // 相对路径的起点（cwd）与"是否派生"标记
    char path[fs::Cpio_max_name]{};
    bool derived = false;
};

struct Openat_entry {
    lib::u64 entry = 0;
    lib::i64 err = 0;
};

struct Dent_where {
    char path[fs::Cpio_max_name];
    lib::u64 offset;
};

struct Utimens_times { bool want_time; lib::u64 mtime_sec; lib::i64 err; };

struct Utimens_entry { lib::u64 entry; lib::i64 err; };

inline void fill_stat(lib::u8* st, lib::u64 ino, lib::u32 mode, lib::u64 nlink,
               lib::u64 size, lib::u64 mtime_sec) noexcept
{
    for (lib::u64 k = 0; k < 128; ++k) { st[k] = 0; }
    wr_le64(st + 0, 1);                        // st_dev：合成的"这一个"设备
    wr_le64(st + 8, ino);
    wr_le32(st + 16, mode);
    wr_le32(st + 20, static_cast<lib::u32>(nlink));
    wr_le64(st + 32, 1);                       // st_rdev
    wr_le64(st + 48, size);
    wr_le32(st + 56, 4096);                    // st_blksize
    wr_le64(st + 64, (size + 511) / 512);      // st_blocks
    // 三个时间戳取同一个值：本内核没有区分 atime/mtime/ctime 的语义，
    // 但必须与"条目上记着的那个时间"一致 —— 否则 `utimensat` 就成了假成功
    // （写进去、读不回来，症状与"写到 0"是同一种病）。
    const lib::u64 t = mtime_sec;
    for (unsigned k = 0; k < 3; ++k) { wr_le64(st + 72 + k * 16, t); }   // atime/mtime/ctime（秒）
}

[[nodiscard]] inline bool read_user_cstr_checked(lib::u64 uva, char* out, lib::usize cap,
                                          bool* too_long = nullptr) noexcept
{
    if (too_long != nullptr) { *too_long = false; }
    lib::usize n = 0;
    lib::u64 page = ~lib::u64{ 0 };
    bool terminated = false;
    while (n + 1 < cap) {
        const lib::u64 a = uva + n;
        if ((a >> vm::PAGE_SHIFT) != page) {
            page = a >> vm::PAGE_SHIFT;
            if (!vm::user_ok(a, 1, false)) { out[n] = 0; return false; }
        }
        lib::u8 c = 0;
        arch::copy_from_user(&c, a, 1);
        if (c == 0) { terminated = true; break; }
        out[n] = static_cast<char>(c);
        ++n;
    }
    if (!terminated && too_long != nullptr) {
        const lib::u64 a = uva + n;
        if ((a >> vm::PAGE_SHIFT) != page && !vm::user_ok(a, 1, false)) {
            out[n] = 0;
            return false;
        }
        lib::u8 c = 0;
        arch::copy_from_user(&c, a, 1);
        *too_long = (c != 0);
    }
    out[n] = 0;
    return true;
}

[[nodiscard]] inline bool str_eq(const char* a, const char* b) noexcept
{
    lib::usize i = 0;
    while (a[i] != 0 && b[i] != 0) { if (a[i] != b[i]) { return false; } ++i; }
    return a[i] == b[i];
}

[[nodiscard, gnu::noinline]] inline const char* cwd_into(proc::Pid me, char* out,
                                                   lib::usize cap) noexcept
{
    out[0] = '/';
    out[1] = 0;
    (void)proc::get_cwd(me, out, cap);
    out[cap - 1] = 0;
    return out;
}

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


/* ---- fs ---- */
[[nodiscard]] lib::i64 do_openat(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept;
void openat_copy_dir(char* dst, lib::usize cap, const char* src) noexcept;
[[nodiscard]] Openat_cwd openat_cwd_base(proc::Pid me, const char* rel) noexcept;
[[nodiscard]] Openat_where openat_where(proc::Pid me, lib::u64 a0, const char* rel) noexcept;
[[nodiscard]] Openat_perm openat_perm_of(proc::Pid me, const Openat_where& w) noexcept;
[[nodiscard]] lib::i64 openat_truncate(lib::u64 entry) noexcept;
[[nodiscard]] Openat_entry openat_file_entry(const Openat_where& w, const Openat_req& req, const lib::Result<lib::u64, fs::Fs_err>& ov) noexcept;
[[nodiscard]] lib::i64 openat_existing_dir(proc::Pid me, const Openat_where& w, const Openat_req& req) noexcept;
[[nodiscard]] lib::i64 openat_existing(proc::Pid me, const Openat_where& w, const Openat_req& req, const Openat_perm& p, bool target_is_dir, const lib::Result<lib::u64, fs::Fs_err>& ov) noexcept;
[[nodiscard]] lib::i64 openat_create(proc::Pid me, const Openat_where& w, const Openat_req& req, const Openat_perm& p, lib::u64 mode) noexcept;
[[nodiscard]] lib::i64 do_newfstatat(lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_getcwd(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_getdents64(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::Optional<Dent_where> dent_where_of(proc::Pid me, lib::u64 fd) noexcept;
[[nodiscard]] lib::u64 dent_fill_record(bool is_dir, const char* name, lib::u64 cursor, lib::u64 nlen, lib::u8* rec) noexcept;
[[nodiscard]] lib::i64 rename_check_pair(const Path_res& po, const Path_res& pn) noexcept;
[[nodiscard]] lib::i64 do_utimensat(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept;
Utimens_times utimens_parse_times(lib::u64 times_va) noexcept;
Utimens_entry utimens_entry_from_fd(proc::Pid me, lib::u64 fd) noexcept;
Utimens_entry utimens_entry_from_path(proc::Pid me, lib::u64 dirfd, const char* rel) noexcept;
lib::i64 utimens_apply(lib::u64 entry, bool want_time, lib::u64 mtime_sec) noexcept;
[[nodiscard]] bool path_norm(const char* src, char* dst, lib::usize cap) noexcept;
[[nodiscard]] bool path_join(const char* dir, const char* rel, char* dst, lib::usize cap) noexcept;
[[nodiscard]] bool path_split(const char* abs, char* parent, lib::usize pcap, char* base, lib::usize bcap) noexcept;
[[nodiscard]] bool dir_id_of(const char* path, lib::u64* out) noexcept;

} // namespace kernel::syscall
