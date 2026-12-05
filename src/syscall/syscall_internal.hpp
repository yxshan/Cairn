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
#include <kernel/dev/console.hpp>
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
        const lib::u64 od = proc::ofd_alloc();
        if (od == 0) { (void)sp.release(minted.value().id()); return 0; }
        nd.ofd = od;
        proc::ofd_set(od, proc::Ofd{ true, init_offset });
    }
    proc::fd_set(me, fd, nd);
    if (nd.ofd != 0) { proc::ofd_release(nd.ofd); } // fd_set 已取得自己的引用
    return fd;
}

[[nodiscard]] inline bool fd_has_cap(proc::File_desc const& d) noexcept
{
    return d.kind == proc::Fd_kind_file || d.kind == proc::Fd_kind_channel
        || d.kind == proc::Fd_kind_dir || d.kind == proc::Fd_kind_console;
}

[[nodiscard]] inline bool console_permits(proc::Pid me, const proc::File_desc& fd,
                                          dev::Console::R right) noexcept
{
    return fd.kind == proc::Fd_kind_console && fd.object == dev::Console_object
        && proc::space_of(me).usable_raw(fd.cap, cap::Kind::CharDevice,
                                         static_cast<lib::u16>(right), 0);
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

/*  解析一对「起点 + 路径」：`AT_FDCWD`、绝对路径、当前工作目录、目录 fd 都在这里处理，
 *  并按【起点能力】判定父目录上的各项权利。
 * @param[out] out 解析结果；失败时 `out.err` 是负 errno。
 * @return 成功为真。
 * @note 定义在 `syscall.cpp`，声明放这里是为了让各子系统共用同一套解析。
 *       各写一套的结果是口径分裂：`newfstatat` 曾经绕过它，等于不持有任何目录能力
 *       也能按绝对路径拿到任意文件的元数据（参见 ADR-0027）。
 */
[[nodiscard]] bool resolve_path(proc::Pid me, lib::u64 dirfd, const char* rel, Path_res& out) noexcept;

struct Openat_req {                     // 解析后的请求
    bool wr = false, want_creat = false, want_excl = false, want_trunc = false,
         want_append = false, want_dir = false, o_cloexec = false;
    //  访问模式（`O_ACCMODE` 的低两位）：0 只读 / 1 只写 / 2 读写。
    //  `wr` 只说"要不要写授权"，分不清只写与读写；实际授予要按这一项区分（参见 ADR-0026）。
    lib::u64 acc = 0;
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

/* 取用户地址处的一个字节：跨页时先校验该页可读。
 *
 * 返回 false 表示那一页不可读（调用方要把它当成 EFAULT 处理）。
 * `page` 是调用方持有的"上一次校验过的页号"缓存 —— 逐字节读时不能每读一个字节
 * 就调一次 `user_ok`（那是 O(n) 次页表校验），只在跨页时校验。
 * 抽出来的原因是：主循环与"超长判定"两处都需要同一套"跨页先校验"的纪律，
 * 抄两遍就会有一遍被漏掉。 */
[[nodiscard]] inline bool user_byte_at(lib::u64 a, lib::u64& page, lib::u8& out) noexcept
{
    if ((a >> vm::PAGE_SHIFT) != page) {
        page = a >> vm::PAGE_SHIFT;
        if (!vm::user_ok(a, 1, false)) { return false; }
    }
    arch::copy_from_user(&out, a, 1);
    return true;
}

/*  把一个用户态 C 字符串读进内核缓冲。
 * @param[in]  cap 内核缓冲的容量（含结尾 NUL；最多放 cap-1 个字符）。
 * @return 0 成功；-36 超长（放不下）；-14 某字节不可读。
 *
 * @note 为什么返回 errno 而不是 bool：以前它回 bool、超长只写进一个可选出参，
 *       而【所有调用方都不传那个出参】—— 于是超长路径被静默截断后当成合法路径用，
 *       最坏情况是 `execve` 执行了另一个文件。超长的 errno 与不可读不同，必须分开。
 */
[[nodiscard]] inline lib::i64 read_user_cstr_checked(lib::u64 uva, char* out, lib::usize cap) noexcept
{
    lib::usize n = 0;
    lib::u64 page = ~lib::u64{ 0 };
    while (n + 1 < cap) {
        lib::u8 c = 0;
        if (!user_byte_at(uva + n, page, c)) { out[n] = 0; return -14; }
        if (c == 0) { out[n] = 0; return 0; }
        out[n] = static_cast<char>(c);
        ++n;
    }
    //  填满 cap-1 个字符之后仍有非 NUL 字节，说明放不下。恰好 cap-1 个字符加 NUL 是合法的。
    lib::u8 c = 0;
    if (!user_byte_at(uva + n, page, c)) { out[n] = 0; return -14; }
    out[n] = 0;
    return (c == 0) ? 0 : -36;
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

/* 分发表与各子系统共用的规模常量（原在 syscall.cpp 内，`Arg_list` 搬上来后必须在这里）。 */
inline constexpr lib::usize Max_args = 32;
inline constexpr lib::usize Arg_max_len = 1024;  // 单个 argv/envp 字符串的上限（`sh -c` 的长脚本要装得下）

/* ---- proc 子系统内的类型 ---- */
struct Arg_list {
    const char* item[Max_args]{};   // F14
    lib::u64    len[Max_args]{};
    lib::u64    count = 0;
};

struct Wait4_opts { lib::i64 err; proc::Pid target; bool nohang; };

/* proc 组的入口前向声明：`exec_into` 的定义里调用 `push_arg_block`，而后者定义在后面
 * 因此必须先声明，否则头文件内顺序出错（mover 的已知边界）。签名从定义处原样抄，不要手写。 */
/* 「跑起来一张新地址空间」需要带出来的东西：空间本身、入口、用户栈顶，
 * 以及 auxv 需要的四个装载器输出。 */
struct Exec_space {
    vm::Address_space as{};
    lib::u64 entry     = 0;
    lib::u64 stack_top = 0;
    lib::u64 phdr      = 0;
    lib::u64 phent     = 0;
    lib::u64 phnum     = 0;
};

/* execve 第一阶段：建一张全新的用户地址空间，把镜像、用户栈、信号蹦床页都装进去。
 * 任何一步失败都自己回收半装的地址空间 —— 不回收就是每次失败的 execve 泄漏一整张空间。 */
[[nodiscard]] inline lib::Optional<Exec_space> exec_build_space(lib::Span<const lib::u8> img) noexcept
{
    auto fresh = vm::create_user_address_space();
    if (!fresh.has_value()) { return lib::Optional<Exec_space>{}; }

    const auto loaded = vm::load_elf(fresh.value(), img);
    if (!loaded.has_value()) {
        // 失败时明确报出原因：静默 `return false` 只让 `execve` 回 -ENOEXEC，
        // 从用户侧根本看不出是"镜像末端压到了用户栈窗口"还是别的。
        // 同时把这份半装好的地址空间还回去 —— 不还就是每次失败泄漏一整张地址空间。
        lib::kprintf("[m0] execve: ELF 装载失败 err=%u（镜像末端必须 <= USER_STACK_BASE=0x%x）\n",
                     static_cast<unsigned long>(static_cast<unsigned>(loaded.error())),
                     static_cast<unsigned long>(vm::USER_STACK_BASE));
        proc::free_user_pages(fresh.value());
        return lib::Optional<Exec_space>{};
    }

    const auto stop = vm::map_user_stack(fresh.value());
    if (!stop.has_value()) {
        lib::kprintf("[m0] execve: 用户栈映射失败 err=%u\n",
                     static_cast<unsigned long>(static_cast<unsigned>(stop.error())));
        proc::free_user_pages(fresh.value());
        return lib::Optional<Exec_space>{};
    }

    // 信号返回蹦床页：新地址空间必须重新映射它（旧空间上的那张映射随它一起被回收）。
    // 不映射的话，信号处理器返回时 `ra` 会指向未映射的地址，取指就页错误，进程被打死。
    // 这一点在选择"用内核蹦床"时就已经定死（musl 的内核信号结构里没有 `sa_restorer`）。
    {
        const auto tr = vm::map_signal_trampoline(fresh.value());
        if (!tr.has_value()) {
            lib::kprintf("[m0] execve: 蹦床页映射失败 err=%u\n",
                         static_cast<unsigned long>(static_cast<unsigned>(tr.error())));
            proc::free_user_pages(fresh.value());
            return lib::Optional<Exec_space>{};
        }
    }
    return lib::Optional<Exec_space>{ Exec_space{ fresh.value(), loaded.value().entry, stop.value(),
                                                  loaded.value().phdr, loaded.value().phent,
                                                  loaded.value().phnum } };
}

/* execve 第二阶段：内核栈水位自检，然后切 satp 并回收旧地址空间。
 * 顺序是先切 satp、再回收旧空间，两步之间不能有别的动作 —— 否则会留下
 * "satp 仍指向已归还的帧"的窗口。 */
[[nodiscard]] inline bool exec_switch_space(proc::Pid me, const proc::Snapshot& snap,
                                            const Exec_space& built) noexcept
{
    // 内核栈水位自检 —— trap 栈够用这件事的守门人。
    // `execve` 是内核里最深的一条调用链：到这里为止已经压了
    // `arch_trap_entry` 的 544 B 帧 + `arch_dispatch_trap` 16 B +
    // `on_user_ecall` 约 2976 B + 本函数的帧 —— 而 trap 栈只有 `Trap_stack_pages` 页。
    // 这不是"探测症状"，而是把"trap 栈够用"变成每次 execve 都检查的不变式：
    // 真不够时立刻死在这里，而不是悄悄地改写下面那一帧（可能是页表）。
    // 判据写成 `+ sizeof(arch::Trap_frame)` 而不是写死字节数，是为了让帧再变大时
    // 这个账自动跟着走 —— 帧从 272 改成 544 字节就是一次实例。
    // @see ADR-0020
    KASSERT(arch::read_sp() >= snap.frame_va + sizeof(arch::Trap_frame)
                                  - proc::Trap_stack_pages * vm::PAGE_SIZE);

    // 顺序必须先切 `satp`，再回收旧地址空间，两步之间不能有别的动作。
    // `free_user_pages` 连旧空间的根表一起还回帧池（不还的话每个进程永久泄漏
    // 3 张页表帧，帧池前沿被抬高，下一个 clone 的 trap 栈地址就会漂移），
    // 因此不能留下"`satp` 仍指向已归还的帧"这种窗口 —— 哪怕期间恰好不分配内存。
    auto old_as = snap.as;

    auto s = snap;
    s.as = built.as;
    s.entry = built.entry;
    s.stack_top = built.stack_top;
    proc::update(me, s);

    vm::install_user_space(built.as);     // 切 satp（内核半张是克隆来的）
    proc::free_user_pages(old_as);             // 旧空间（含它的根表）此刻已不在 satp 上
    return true;
}

[[nodiscard]] inline bool exec_into(lib::Span<const lib::u8> img, arch::Trap_frame& f,
                             const Arg_list& args, const Arg_list& envs) noexcept;
[[nodiscard]] inline bool push_arg_block(lib::u64 stack_top, const Arg_list& args, const Arg_list& envs,
                                  vm::Auxv_inputs const& aux_in_base,
                                  arch::Trap_frame& f) noexcept;
[[nodiscard]] inline bool read_arg_list(lib::u64 uptr, Arg_list& out, char (*store)[Arg_max_len],
                                 bool* too_big, bool* too_many) noexcept;
[[nodiscard]] inline bool deliver_signal(proc::Pid pid) noexcept;

[[nodiscard]] inline bool exec_into(lib::Span<const lib::u8> img, arch::Trap_frame& f,
                             const Arg_list& args, const Arg_list& envs) noexcept
{
    const auto me = proc::current();
    auto snap = proc::get(me);                 // 非 const：free_user_pages 要改页表
    if (!snap.has_value()) { return false; }

    const auto built = exec_build_space(img);
    if (!built.has_value()) { return false; }
    if (!exec_switch_space(me, snap.value(), built.value())) { return false; }

    f.sepc = built.value().entry;

    // POSIX 与浮点上下文那条 ADR 都要求：`execve` 必须重置浮点环境（不复位就是脏状态）。
    // 整份 `Trap_frame`（含 f0–f31 与 fcsr）就是"进程上下文"，`sret` 会把它们恢复出去，
    // 不复位的话新映像会继承上一个映像的 F 寄存器与舍入模式。
    // Linux 的 `flush_thread()` 做的正是清零整个浮点状态。
    // 这一处漏掉的症状是"exec 之后浮点值诡异"，而且只在 FP 上看得见，极难归因。
    for (lib::u64 i = 0; i < 32; ++i) { f.f[i] = 0; }
    f.fcsr = 0;

    // auxv 的来源就是这一次 `load_elf` 的结果（`AT_PHDR`/`PHNUM`/`PHENT`/`ENTRY`
    // 都由装载器给出）；`AT_RANDOM` 与 `AT_EXECFN` 由 `push_arg_block` 补。
    vm::Auxv_inputs aux_in{};
    aux_in.phdr  = built.value().phdr;
    aux_in.phent = built.value().phent;
    aux_in.phnum = built.value().phnum;
    aux_in.entry = built.value().entry;

    // 真的摆 argv/envp + auxv —— 旧实现这里写死 `argc = 0`，于是 exec 出来的程序
    // 一个参数都收不到（`argv[0]` 乱码那条门禁就是靠这一步才成立的）。
    if (!push_arg_block(built.value().stack_top, args, envs, aux_in, f)) { return false; }

    return true;
}

/* 参数块"字符串区"的结果：放完字符串之后的栈指针 + 两个指针数组。 */
struct Arg_strings {
    lib::u64 sp = 0;
    lib::u64 arg_ptr[Max_args]{};
    lib::u64 env_ptr[Max_args]{};
};

/* 参数块第 1 步：把 argv/envp 的字符串从栈顶往下放。
 * 之所以先放字符串，是因为指针数组要指向它们，而指针数组在更低的地址上、
 * 必须最后才对齐定址（见第 3 步）。 */
[[nodiscard]] inline Arg_strings push_arg_strings(lib::u64 stack_top, const Arg_list& args,
                                                  const Arg_list& envs) noexcept
{
    Arg_strings r;
    r.sp = stack_top;
    for (lib::u64 i = 0; i < args.count; ++i) {
        const lib::u64 n = args.len[i] + 1;      // 含结尾的 0
        r.sp -= n;
        arch::copy_to_user(r.sp, args.item[i], args.len[i]);
        const lib::u8 z = 0;
        arch::copy_to_user(r.sp + args.len[i], &z, 1);
        r.arg_ptr[i] = r.sp;
    }
    for (lib::u64 i = 0; i < envs.count; ++i) {
        const lib::u64 n = envs.len[i] + 1;
        r.sp -= n;
        arch::copy_to_user(r.sp, envs.item[i], envs.len[i]);
        const lib::u8 z = 0;
        arch::copy_to_user(r.sp + envs.len[i], &z, 1);
        r.env_ptr[i] = r.sp;
    }
    return r;
}

/* 参数块第 2 步：AT_RANDOM 的 16 字节（返回放完之后的栈指针与它的地址）。
 *
 * musl 的 `__init_ssp` 拿它做 stack canary。先 `-= 16` 再按 16 对齐掩掉低位，
 * 是为了保证整个 16 字节块落在同一个 16 字节边界内；只做减法不掩低位、
 * 或只掩低位不预留空间，都可能让它跨边界。
 * 时间戳是唯一可用的熵源（无 RDRAND、也没有实现 getrandom）—— 这不是密码学随机，
 * 只用于"每个进程的 canary 不同"这一目的；这一点写在交付说明里，不假装它是随机数。 */
struct Arg_random { lib::u64 sp = 0; lib::u64 va = 0; };

[[nodiscard]] inline Arg_random push_arg_random(lib::u64 sp) noexcept
{
    sp -= 16;
    sp &= ~static_cast<lib::u64>(0xF);
    Arg_random r;
    r.sp = sp;
    r.va = sp;

    const lib::u64 t = arch::read_time();
    lib::u8 rnd[16]{};
    lib::u64 mix = t * 6364136223846793005ull + 1442695040888963407ull;
    for (int i = 0; i < 16; ++i) {
        mix = mix * 6364136223846793005ull + 1ull;
        rnd[i] = static_cast<lib::u8>((mix >> 33) & 0xFFu);
    }
    arch::copy_to_user(r.va, rnd, sizeof(rnd));
    return r;
}

/* 参数块第 3 步：把 argc / argv / NULL / envp / NULL / auxv 这些 8 字节字写进栈。
 * auxv 就摆在 envp 的 NULL 之后 —— 旧实现到此为止，libc 因此拿不到起动所需的那几项。 */
[[nodiscard]] inline bool push_arg_words(lib::u64 base, const Arg_list& args, const Arg_list& envs,
                                         const Arg_strings& strs, const vm::Auxv_table& auxv) noexcept
{
    lib::u64 at = base;
    lib::u8 w[8]{};
    const auto put = [&at, &w](lib::u64 v) noexcept {
        wr_le64(w, v);
        arch::copy_to_user(at, w, 8);
        at += 8;
    };
    put(args.count);
    for (lib::u64 i = 0; i < args.count; ++i) { put(strs.arg_ptr[i]); }
    put(0);                                       // argv 结束
    for (lib::u64 i = 0; i < envs.count; ++i) { put(strs.env_ptr[i]); }
    put(0);                                       // envp 结束
    for (lib::usize i = 0; i < auxv.count; ++i) {
        put(auxv.item[i].key);
        put(auxv.item[i].val);
    }
    return true;
}

[[nodiscard]] inline bool push_arg_block(lib::u64 stack_top, const Arg_list& args, const Arg_list& envs,
                                  vm::Auxv_inputs const& aux_in_base,
                                  arch::Trap_frame& f) noexcept
{
    const Arg_strings strs = push_arg_strings(stack_top, args, envs);
    const Arg_random rnd = push_arg_random(strs.sp);

    // auxv 的来源就是这一次 `load_elf` 的结果（`AT_PHDR`/`PHNUM`/`PHENT`/`ENTRY`
    // 都由装载器给出）；`AT_RANDOM` 与 `AT_EXECFN` 由这里补。
    // 顺序上：auxv 的项数不是常量（由 `build_auxv` 给出），所以先算表、再算槽位
    // 总数 —— 顺序反了会写出界。
    vm::Auxv_inputs aux_in = aux_in_base;
    aux_in.random_va = rnd.va;
    aux_in.execfn_va = (args.count > 0) ? strs.arg_ptr[0] : 0;
    const vm::Auxv_table auxv = vm::build_auxv(aux_in);

    //  1(argc) + args + 1(NULL) + envs + 1(NULL) + 2*auxv.count 个字
    // （auxv 每项是 key/value 两个 8 字节字，最后以 AT_NULL 收尾，已含在 count 里）
    //
    // 注意这里不再留"16 字节余量"（原来算的是 `sp - slots*8 - 16`）。那段代码最初
    // 是为了躲开一个现象：「入口的 `sp` 比 `&argc` 高 16 字节」，于是程序自己的栈帧
    // 会压掉 `argc` / `argv[0]` 两个 slot。现在根因已定，而且那个现象是测量假象：
    //   · 真根因是陷入入口在保存那个临时寄存器（`x5`）之前就先用它，把用户传进的
    //     寄存器值踩成了"陷入时的用户 sp"（这就是 `argv[0]` 乱码与"高 16 字节"的来源）；
    //   · "高 16 字节"是在 `_start` 的序言之后读 `sp` 得到的，把自己的栈帧算了进去。
    // 帧里的 `x[2]` 一直是准确的 `base`（`a1` 也一直对），所以这里本来就不需要余量。
    // 去掉它才能让"参数块就压在当前 `sp` 上、程序的帧往下长"这个不变量可判别：
    // 若哪天入口 `sp` 再偏，argv 门禁会立刻炸，而不是被这 16 字节悄悄吃掉。
    const lib::u64 slots = 1 + args.count + 1 + envs.count + 1 + auxv.count * 2;
    const lib::u64 base = (rnd.sp - slots * 8) & ~0xFull;
    (void)push_arg_words(base, args, envs, strs, auxv);

    // 指针数组的地址直接用 `base`（就是上面 `put` 用的同一个值）。
    // 原来这里用 `at` 反推 `argv_va`，等于把已经算对的东西再算一遍，多一个出错的机会，
    // 实测也确实错了。同一份真值只算一次，是这里唯一要守的纪律。
    f.x[2]  = base;                               // sp 指向 argc
    f.x[10] = args.count;                         // a0 = argc
    f.x[11] = base + 8;                           // a1 = argv
    f.x[12] = base + (args.count + 2) * 8;        // a2 = envp
    return true;
}

/* 读 argv/envp 数组里的一格，三种结局用枚举表达（不用输出参数，参见 F9）。
 *
 * 指针数组本身也要校验：旧实现直接把 `uptr + i*8` 交给 copy_from_user，
 * 于是用户可以用"起头可读、后面是内核地址"的指针让内核替它越界读。
 * 字符串逐字节读到 NUL 为止（且跨页时先校验），不是"固定读 N 字节"：
 * 固定读会越过用户字符串的末尾 —— 字符串正好在栈顶附近时，多读的那几十字节
 * 越过了栈的最后一页，得到 `scause=0xd stval=0x24000`（load page fault）。 */
enum class Arg_read : lib::u8 {
    Done,      // 读到一条
    Stop,      // 数组在此结束（NULL 或读不到）
    Bad,       // 字符串不可读 ⇒ -EFAULT
    Too_big,   // 单条超长
};

[[nodiscard]] inline Arg_read read_arg_one(lib::u64 uptr, lib::u64 i, Arg_list& out,
                                           char (*store)[Arg_max_len]) noexcept
{
    lib::u8 p[8]{};
    if (!vm::user_ok(uptr + i * 8, 8, false)) { return Arg_read::Stop; }
    arch::copy_from_user(p, uptr + i * 8, 8);
    const lib::u64 str_va = rd_le64(p);
    if (str_va == 0) { return Arg_read::Stop; }                 // NULL 结束

    const lib::i64 cs = read_user_cstr_checked(str_va, store[i], Arg_max_len);
    if (cs == -36) { return Arg_read::Too_big; }
    if (cs != 0) { return Arg_read::Bad; }

    lib::u64 n = 0;
    while (n + 1 < Arg_max_len && store[i][n] != 0) { ++n; }
    out.item[i] = store[i];
    out.len[i] = n;
    out.count = i + 1;
    return Arg_read::Done;
}

/* 走满 `Max_args` 条不一定是超限：数组的第 Max_args+1 格是终止 NULL
 * 时，恰好 `Max_args` 条是合法的（Linux 的 `MAX_ARG_STRINGS` 也是这样）。
 * 不探这一格的话，"恰好 32 条"会被当成超限而误拒 —— 所以这里多读一格指针
 * （仍然是数组内的合法位置，不会读出数组之外）。
 * 那一格读不到、或数组没有终止 NULL，两者都只能说明条目数超限。 */
[[nodiscard]] inline bool arg_list_has_terminator(lib::u64 uptr) noexcept
{
    if (!vm::user_ok(uptr + Max_args * 8, 8, false)) { return false; }
    lib::u8 p[8]{};
    arch::copy_from_user(p, uptr + Max_args * 8, 8);
    return rd_le64(p) == 0;
}

/* 置"某条超长"标志。单独成函数是为了把 `if (too_big != nullptr)` 那一层
 * 从 `read_arg_list` 的循环里挪出去 —— 它让那个循环的嵌套超了规定的上限（参见 F11）。 */
[[nodiscard]] inline bool arg_too_big(bool* too_big) noexcept
{
    if (too_big != nullptr) { *too_big = true; }
    return true;
}

[[nodiscard]] inline bool read_arg_list(lib::u64 uptr, Arg_list& out, char (*store)[Arg_max_len],
                                 bool* too_big = nullptr, bool* too_many = nullptr) noexcept
{
    if (too_big != nullptr) { *too_big = false; }
    if (too_many != nullptr) { *too_many = false; }
    if (uptr == 0) { return true; }
    for (lib::u64 i = 0; i < Max_args; ++i) {
        const Arg_read r = read_arg_one(uptr, i, out, store);
        // 数组中途断了则当结束；一个都没有则是 -EFAULT。这一条区分是旧实现的语义。
        if (r == Arg_read::Stop) { return i > 0; }
        if (r == Arg_read::Bad) { return false; }
        if (r == Arg_read::Too_big) { return arg_too_big(too_big); }
    }
    if (out.count != Max_args) { return true; }
    if (arg_list_has_terminator(uptr)) { return true; }
    if (too_many != nullptr) { *too_many = true; }
    return arg_too_big(too_big);
}

/* 调用用户注册的处理器：把当前上下文压到用户栈，再让 `sret` 落到处理器。
 *
 * 单独成段的理由：这一段有 5 处对 trap 帧的固定偏移写入（`+8` ra、`+16` sp、
 * `+80` a0、`+256` sepc、以及按字遍历整份上下文），而"偏移写错"是信号路径上
 * 最容易出、又最难归因的一类错。让它单独成段，核对偏移的人只需要看这一处。
 *
 * `ra` 指向内核提供的蹦床页（`USER_TRAMPOLINE`），它执行 `ecall rt_sigreturn`。
 * 为什么用户侧没有蹦床：musl 传过来的内核信号结构里没有 `sa_restorer` 字段
 * （实测得来），所以 `ra` 只能由内核给。
 *
 * 返回 false 表示这一条信号让进程终止（用户栈不可写时按默认动作终止）。
 */
[[nodiscard]] inline bool deliver_call_handler(proc::Pid pid, lib::u64 fv, lib::u32 sig,
                                               lib::u64 h, lib::u64 flags) noexcept
{
    const lib::u64 old_sp = arch::load_u64(fv + 16);
    // 新栈顶 = 旧 sp 之下留出整份上下文，再向下对齐到 16 字节 —— 上下文本身
    // 必须是 8 字节对齐的整块，而 psABI 要求过程入口的 sp 16 字节对齐。
    const lib::u64 new_sp = (old_sp - sizeof(arch::Trap_frame)) & ~0xFull;   // 16 字节对齐

    lib::u8 ctx[sizeof(arch::Trap_frame)]{};
    for (lib::u64 i = 0; i < sizeof(arch::Trap_frame) / 8; ++i) {
        wr_le64(ctx + i * 8, arch::load_u64(fv + i * 8));
    }
    // 信号帧要写进用户栈，所以先校验那一段。用户把 sp 掰到不可写处时，
    // 内核不能替它写坏内存 —— 旧实现直接 `copy_to_user`，那就是一条系统调用打死内核。
    if (!vm::user_ok(new_sp, sizeof(ctx), true)) {
        lib::kprintf("[m0] sig: pid=%u 的用户栈不可写（sp=0x%x），按默认动作终止\n",
                     static_cast<unsigned long>(pid), static_cast<unsigned long>(old_sp));
        proc::mark_signalled(pid, sig);
        return false;
    }
    arch::copy_to_user(new_sp, ctx, sizeof(ctx));            // 存到用户栈

    arch::store_u64(fv + 16, new_sp);                        // sp  = 上下文之上
    arch::store_u64(fv + 80, sig);                           // a0  = 信号号
    // ra = 蹦床页的地址。这一点是信号返回的要害：用户给的蹦床在 musl 上不存在，
    // 设成 0 或用户结构里的垃圾，处理器一 `ret` 就飞进未映射地址。
    arch::store_u64(fv + 8, vm::USER_TRAMPOLINE);            // ra  = 内核蹦床
    arch::store_u64(fv + 256, h);                            // sepc = 处理器
    lib::kprintf("[m0] sig: pid=%u -> handler 0x%x (sig %u, ra=trampoline 0x%x, flags 0x%x)\n",
                 static_cast<unsigned long>(pid), static_cast<unsigned long>(h),
                 static_cast<unsigned long>(sig),
                 static_cast<unsigned long>(vm::USER_TRAMPOLINE),
                 static_cast<unsigned long>(flags));
    return true;
}

[[nodiscard]] inline bool deliver_signal(proc::Pid pid) noexcept
{
    const auto snap = proc::get(pid);
    if (!snap.has_value() || snap.value().state != proc::State::Live) { return true; }

    const lib::u32 sig = proc::take_pending(pid);
    if (sig == 0) { return true; }

    lib::u64 h = 0, flags = 0;
    proc::handler_of(pid, sig, h, flags);

    if (h == proc::Sig_ign) { return true; }                 // 显式忽略：什么都不做
    if (h == proc::Sig_dfl) {
        if (!proc::sig_default_terminates(sig)) { return true; }   // 默认忽略（SIGCHLD 等）
        lib::kprintf("[m0] sig: pid=%u terminated by signal %u (default action)\n",
                     static_cast<unsigned long>(pid), static_cast<unsigned long>(sig));
        proc::mark_signalled(pid, sig);
        return false;
    }

    return deliver_call_handler(pid, snap.value().frame_va, sig, h, flags);
}

/* fd 组的跨 TU 助手：proc 组（clone / execve）要释放子进程或自己的 fd 表。
 * 这些函数目前仍定义在 `syscall.cpp`，等 fd 组搬走时一起进 `syscall_fd.cpp`。 */
void close_fd(proc::Pid me, lib::u64 fd) noexcept;
void close_cloexec_fds(proc::Pid me) noexcept;
void release_all_fds(proc::Pid me) noexcept;
[[nodiscard]] lib::u64 alloc_fd(proc::Pid me, lib::u64 from) noexcept;



/* 退出状态由 trap 侧（src/trap/trap_entry.cpp）持有，但 exit_group 的 case 要写它。 */
extern bool     g_exited;
extern lib::u64 g_exit_code;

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
[[nodiscard]] lib::i64 wait_deadline(lib::u64 address, lib::u64& deadline) noexcept;
[[nodiscard]] lib::i64 wait_event(sched::Wait_key key, lib::u64 epoch, lib::u64 deadline) noexcept;
[[nodiscard]] lib::i64 do_ppoll(lib::u64 ufds, lib::u64 nfds, lib::u64 timeout,
                               lib::u64 sigmask, lib::u64 sigsize) noexcept;
[[nodiscard]] lib::i64 do_nanosleep(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_clock_gettime(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_uname(lib::u64 a0) noexcept;
[[nodiscard]] lib::i64 do_cap_rights_limit(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_cap_rights_get(lib::u64 a0) noexcept;
[[nodiscard]] lib::i64 do_ioctl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_getpgid(lib::u64 pid) noexcept;
[[nodiscard]] lib::i64 do_setpgid(lib::u64 pid, lib::u64 pgid) noexcept;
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
[[nodiscard]] lib::i64 do_newfstatat(lib::u64 dirfd, lib::u64 upath, lib::u64 ustat,
                                     lib::u64 flags) noexcept;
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


/* ---- proc ---- */
[[nodiscard]] lib::i64 do_clone(lib::u64 sepc) noexcept;
[[nodiscard]] lib::Optional<proc::Snapshot> clone_snapshot(proc::Pid me) noexcept;
[[nodiscard]] lib::Result<vm::Address_space, vm::Map_err> clone_copy_pages(const proc::Snapshot& s0) noexcept;
[[nodiscard]] lib::Optional<vm::Phys_addr> clone_trap_stack() noexcept;
void clone_copy_frame(const proc::Snapshot& s0, lib::u64 frame_va, lib::u64 sepc) noexcept;
void clone_inherit(proc::Pid me, proc::Pid cpid) noexcept;
[[nodiscard]] bool clone_schedule(proc::Pid cpid) noexcept;
void clone_fd_table(proc::Pid me, proc::Pid cpid) noexcept;
[[nodiscard]] lib::i64 do_wait4(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
Wait4_opts wait4_parse_opts(lib::u64 a0, lib::u64 a2) noexcept;
lib::i64 wait4_write_status(lib::u64 status_va, lib::u64 code) noexcept;
void wait4_reclaim(proc::Pid z) noexcept;
lib::i64 wait4_reap_one(proc::Pid z, lib::u64 status_va) noexcept;
lib::i64 wait4_scan(proc::Pid me, proc::Pid target, bool nohang, lib::u64 status_va) noexcept;
[[nodiscard]] lib::i64 do_rt_sigaction(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept;
[[nodiscard]] lib::i64 sigaction_validate(lib::u64 sig_w, lib::u64 sigsetsize) noexcept;
[[nodiscard]] lib::i64 sigaction_write_old(lib::u64 a2, lib::u64 oh, lib::u64 ofl) noexcept;
[[nodiscard]] lib::i64 sigaction_install(proc::Pid me, lib::u32 sig, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_kill(lib::u64 a0, lib::u64 a1) noexcept;
[[nodiscard]] lib::i64 do_rt_sigprocmask(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_prlimit64(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept;


/* ---- fd ---- */
[[nodiscard]] lib::i64 fd_read(proc::Pid me, lib::u64 fd, lib::u64 uva, lib::u64 len) noexcept;
[[nodiscard]] lib::i64 fd_write(proc::Pid me, lib::u64 fd, lib::u64 uva, lib::u64 len) noexcept;
[[nodiscard]] lib::i64 read_channel(proc::Pid me, lib::u64 fd, const lib::Optional<proc::File_desc>& d, lib::u64 uva, lib::u64 len) noexcept;
[[nodiscard]] lib::i64 read_file(proc::Pid me, const lib::Optional<proc::File_desc>& d, lib::u64 uva, lib::u64 len) noexcept;
[[nodiscard]] lib::i64 write_channel(proc::Pid me, lib::u64 fd, const lib::Optional<proc::File_desc>& d, lib::u64 uva, lib::u64 len) noexcept;
[[nodiscard]] lib::i64 write_file(proc::Pid me, const lib::Optional<proc::File_desc>& d, lib::u64 uva, lib::u64 len) noexcept;
[[nodiscard]] lib::i64 write_console(lib::u64 uva, lib::u64 len) noexcept;
void advance_offset(lib::u64 id, proc::Ofd value, lib::u64 done) noexcept;
[[nodiscard]] lib::u16 ppoll_revents(proc::Pid me, lib::i32 raw_fd, lib::u16 want) noexcept;
[[nodiscard]] lib::i64 do_read(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_write(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_close(lib::u64 a0) noexcept;
[[nodiscard]] lib::i64 do_dup(lib::u64 a0) noexcept;
[[nodiscard]] lib::i64 do_dup3(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_readv(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_writev(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 fcntl_dup_fd(proc::Pid me, proc::File_desc d, bool want_cloexec, lib::u64 from) noexcept;
[[nodiscard]] lib::i64 fcntl_unsupported(lib::u64 fd, lib::u64 cmd) noexcept;
[[nodiscard]] lib::i64 do_fcntl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 lseek_base_of(lib::u64 whence, lib::u64 cur, lib::u64 size) noexcept;
[[nodiscard]] lib::i64 do_lseek(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept;
[[nodiscard]] lib::i64 do_fstat(lib::u64 a0, lib::u64 a1) noexcept;
void close_fd(proc::Pid me, lib::u64 fd) noexcept;
void close_cloexec_fds(proc::Pid me) noexcept;
void release_all_fds(proc::Pid me) noexcept;
[[nodiscard]] lib::u64 alloc_fd(proc::Pid me, lib::u64 from) noexcept;

} // namespace kernel::syscall
