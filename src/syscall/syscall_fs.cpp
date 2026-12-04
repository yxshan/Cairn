/**
 * @brief fs 子系统的 syscall 实现（路径解析、openat、目录项、时间戳、改名、fstatat、getcwd）。
 * @resp   实现 openat / newfstatat / getdents64 / utimensat / renameat2 / getcwd 的语义与错误码。
 * @nonresp 不做分派 —— 分表调度仍留在 `syscall.cpp` 的 `on_user_ecall` 里。
 * @onfail 语义不符时由 b3 的系统调用判据与 `make test` 报红，不降级为警告。
 * @note   单独成文件是为了消掉 `syscall.cpp` 的 Divergent Change（一个文件因多种无关原因被改）。
 */
#include "syscall_internal.hpp"

namespace kernel::syscall {

/*  三种访问模式各自该得到的【实际授予】（参见 ADR-0026）。
 * 只读与读写直接复用派生基线的两个上限常量；只写没有现成常量，在这里定义。
 * 位序以 fs.hpp 的 File_obj::R 为准：Read 1 / Seek 2 / GetAttr 4 / Execute 8 / Write 16 / Truncate 32。 */
/*  访问模式（`O_ACCMODE` 的低两位）。放在命名空间作用域，因为三个授予点都要用。
 * 只列前两种：三目链的最后一个分支就是"其余即读写"（`acc == 3` 在 do_openat 里已经回 -EINVAL）。 */
constexpr lib::u64 kAcc_read_only = 0, kAcc_write_only = 1;

constexpr fs::File_obj::Spec kGrant_read_only { 0x0F };   // Read|Seek|GetAttr|Execute
constexpr fs::File_obj::Spec kGrant_write_only{ 0x36 };   // Write|Truncate|Seek|GetAttr
constexpr fs::File_obj::Spec kGrant_read_write{ 0x3F };   // 上述两类之并

[[nodiscard]] lib::i64 do_openat(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept
{
    constexpr lib::u64 kO_WRONLY = 1, kO_RDWR = 2, kO_CREAT = 0x40, kO_EXCL = 0x80,
                      kO_TRUNC = 0x200, kO_APPEND = 0x400, kO_DIRECTORY = 0x1'0000;
    const lib::u64 acc = a2 & 3;
    if (acc == 3) { return -22; }
    Openat_req req;
    req.acc         = acc;
    req.wr          = (acc == kO_WRONLY || acc == kO_RDWR);
    req.want_creat  = (a2 & kO_CREAT) != 0;
    req.want_excl   = (a2 & kO_EXCL) != 0;
    req.want_trunc  = (a2 & kO_TRUNC) != 0;
    req.want_append = (a2 & kO_APPEND) != 0;
    req.want_dir    = (a2 & kO_DIRECTORY) != 0;
    req.o_cloexec   = (a2 & 0x8'0000ull) != 0;

    char rel[fs::Cpio_max_name]{};
    const lib::i64 cstr_err = read_user_cstr_checked(a1, rel, sizeof(rel));
    if (cstr_err != 0) { return cstr_err; }

    const auto me = proc::current();
    const auto w = openat_where(me, a0, rel);
    if (w.err != 0) { return w.err; }
    const auto p = openat_perm_of(me, w);
    if (p.err != 0) { return p.err; }

    /* ---- 3. 目标存在吗？覆盖层优先，然后归档 ---- */
    const bool target_is_dir = str_eq(w.full, "/") || fs::is_dir(w.full);
    const auto ov = fs::overlay_open(w.full);
    const bool in_overlay = ov.has_value();
    bool in_archive = false;
    if (!in_overlay && !target_is_dir) { in_archive = fs::archive_has(w.full); }
    const bool exists = target_is_dir || in_overlay || in_archive;

    if (exists) { return openat_existing(me, w, req, p, target_is_dir, ov); }
    return openat_create(me, w, req, p, a3);
}


void openat_copy_dir(char* dst, lib::usize cap, const char* src) noexcept
{
    lib::usize k = 0;
    while (src[k] != 0 && k + 1 < cap) { dst[k] = src[k]; ++k; }
    dst[k] = 0;
}


[[nodiscard]] Openat_cwd openat_cwd_base(proc::Pid me, const char* rel) noexcept
{
    Openat_cwd r;
    if (rel[0] == '/') { return r; }
    char cbuf[fs::Cpio_max_name]{};
    const char* c = cwd_into(me, cbuf, sizeof(cbuf));
    if (str_eq(c, "/")) { return r; }
    lib::usize k = 0;
    while (c[k] != 0 && k + 1 < sizeof(r.path)) { r.path[k] = c[k]; ++k; }
    r.path[k] = 0;
    r.derived = true;
    return r;
}


[[nodiscard]] Openat_where openat_where(proc::Pid me, lib::u64 a0, const char* rel) noexcept
{
    Openat_where w;
    const auto snap = proc::get(me);
    if (a0 == static_cast<lib::u64>(-100) || rel[0] == '/') {              // AT_FDCWD 或绝对路径
        w.base_dir[0] = '/'; w.base_dir[1] = 0;
        if (snap.has_value()) { w.dir_cap = snap.value().root_dir_cap; }
        //  相对路径从当前工作目录开始；起点不在根上时按派生口径授权，与直接写绝对
        // 路径的判定一致 —— 否则 `cd /d1; echo x > f` 会绕过 `/d1/f` 上本该有的拒绝。
        const auto cwd = openat_cwd_base(me, rel);
        if (cwd.derived) {
            openat_copy_dir(w.base_dir, sizeof(w.base_dir), cwd.path);
            w.base_derived = true;
        }
    } else {
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used) { w.err = -9; return w; }   // -EBADF
        if (d.value().kind != proc::Fd_kind_dir) { w.err = -20; return w; } // -ENOTDIR
        w.dir_cap = d.value().cap;
        if (!fs::dir_path(d.value().object, w.base_dir, sizeof(w.base_dir))) {
            w.err = -9; return w;
        }
    }
    if (!path_join(w.base_dir, rel, w.full, sizeof(w.full))) {
        w.err = -36;                                                      // -ENAMETOOLONG
    }
    return w;
}


[[nodiscard]] Openat_perm openat_perm_of(proc::Pid me, const Openat_where& w) noexcept
{
    Openat_perm p;
    char parent[fs::Cpio_max_name]{}, base[fs::Cpio_max_name]{};
    if (!path_split(w.full, parent, sizeof(parent), base, sizeof(base))) {
        p.err = -36; return p;
    }
    if (!fs::is_dir(parent)) { p.err = -2; return p; }                    // -ENOENT

    auto& sp = proc::space_of(me);
    const auto may_on = [&sp](lib::Slot_id c, fs::Dir_obj::R r) {
        return sp.usable_raw(c, cap::Kind::Dir, static_cast<lib::u16>(r), 0);
    };
    /* 同 resolve_path：权威来自起点能力，不按路径深浅清零（参见 ADR-0027）。
     * 上界仍是调用者持有的那份 —— 它没有 Write/Create 时下面照样判否。 */
    p.parent_cap = w.dir_cap;
    p.derived    = false;
    p.p_lookup   = may_on(w.dir_cap, fs::Dir_obj::R::Lookup);
    p.p_write    = may_on(w.dir_cap, fs::Dir_obj::R::Write);
    p.p_create   = may_on(w.dir_cap, fs::Dir_obj::R::Create);
    return p;
}


[[nodiscard]] lib::i64 openat_truncate(lib::u64 entry) noexcept
{
    const auto t = fs::overlay_truncate(entry);
    return t.has_value() ? 0 : -5;                                       // -EIO
}


[[nodiscard]] Openat_entry openat_file_entry(const Openat_where& w, const Openat_req& req,
                                                    const lib::Result<lib::u64, fs::Fs_err>& ov) noexcept
{
    Openat_entry r;
    if (!ov.has_value()) {
        const auto e = fs::open(w.full);
        if (!e.has_value()) { r.err = -2; return r; }
        r.entry = e.value();
        return r;
    }
    r.entry = ov.value();
    if (req.want_trunc) {
        const lib::i64 e = openat_truncate(r.entry);
        if (e != 0) { r.err = e; }
    }
    return r;
}


[[nodiscard]] lib::i64 openat_existing_dir(proc::Pid me, const Openat_where& w,
                                                  const Openat_req& req) noexcept
{
    if (req.wr || req.want_trunc) { return -21; }                         // -EISDIR
    /* 目录 fd 的权利 = 派生上限 ∩ 源能力的权利（参见 ADR-0027 决策二）：
     * 源能力带 Lookup+Write+Create 时，派生出来的目录能力是可写的；否则只剩读。
     * 且【不随 open 的访问模式收窄】（参见同 ADR 决策三）：POSIX 下只读 dirfd
     * 仍可 mkdirat/unlinkat，判的是目录本身的写权限。 */
    auto& sp = proc::space_of(me);
    const auto src = sp.mask_of(w.dir_cap);
    lib::u64 did = 0;
    if (!dir_id_of(w.full, &did)) { return -2; }
    const lib::u64 fd = install_fd<fs::Dir_obj, fs::Dir_obj::full()>(
        me, proc::Fd_kind_dir, did, req.o_cloexec, 0, false);
    if (fd == 0) { return -24; }                                          // -EMFILE
    if (src.has_value()) {
        const auto nd = proc::fd_get(me, fd);
        if (nd.has_value()) {
            const auto rights  = static_cast<lib::u16>(src.value() & 0xFFFFu);
            const auto generic = static_cast<lib::u8>((src.value() >> 16) & 0xFFu);
            (void)sp.narrow(nd.value().cap, rights, generic);
        }
    }
    return static_cast<lib::i64>(fd);
}


[[nodiscard]] lib::i64 openat_existing(proc::Pid me, const Openat_where& w,
                                              const Openat_req& req, const Openat_perm& p,
                                              bool target_is_dir,
                                              const lib::Result<lib::u64, fs::Fs_err>& ov) noexcept
{
    if (req.want_creat && req.want_excl) { return -17; }
    if (!p.p_lookup) { return -13; }
    if (target_is_dir) { return openat_existing_dir(me, w, req); }
    if (req.want_dir) { return -20; }
    /* 写意图先过权利：缺 Write 是 -EACCES，与存储是不是只读无关。
     * `O_TRUNC` 也改文件内容，所以一并要求写授权（参见 ADR-0026）。 */
    if ((req.wr || req.want_trunc) && !p.p_write) { return -13; }
    if (!ov.has_value()) {
        //  归档条目是只读存储：写意图与截断都在这里回 -EROFS，
        // 而不是先给一个看起来能写的 fd、等 write 时才失败。
        if (req.wr || req.want_trunc) { return -30; }
    }
    const auto got = openat_file_entry(w, req, ov);
    if (got.err != 0) { return got.err; }
    const lib::u64 entry = got.entry;

    lib::u64 init_off = 0;
    if (req.want_append) {
        const auto sz = fs::size_of(entry);
        if (sz.has_value()) { init_off = sz.value(); }
    }
    /*  授予 = 派生上限 ∩ 请求的访问模式（参见 ADR-0026）。上限只说"最多能给什么"，
     * 实际授予还要按调用方申请的读/写模式收窄 —— 否则 `open(O_RDONLY)` 会拿到可写能力。 */
    const lib::u64 fd = (req.acc == kAcc_read_only)
        ? install_fd<fs::File_obj, kGrant_read_only>(me, proc::Fd_kind_file, entry,
                                                     req.o_cloexec, init_off, true)
        : (req.acc == kAcc_write_only)
            ? install_fd<fs::File_obj, kGrant_write_only>(me, proc::Fd_kind_file, entry,
                                                          req.o_cloexec, init_off, true)
            : install_fd<fs::File_obj, kGrant_read_write>(me, proc::Fd_kind_file, entry,
                                                          req.o_cloexec, init_off, true);
    if (fd == 0) { return -24; }
    return static_cast<lib::i64>(fd);
}


[[nodiscard]] lib::i64 openat_create(proc::Pid me, const Openat_where& w,
                                            const Openat_req& req, const Openat_perm& p,
                                            lib::u64 mode) noexcept
{
    if (!req.want_creat) { return -2; }                                   // -ENOENT
    if (!p.p_create) { return -13; }                                      // -EACCES
    /* 父目录若只存在于归档（只读下层），就不能在它里面新增名字 —— 那会在覆盖层里
     * 造一个同名影子，把归档里的系统文件顶掉。以前这条被"跨层即只读"顺带挡住，
     * 拆掉那条之后必须在这里明写（参见 ADR-0027 的不变式 3）。 */
    {
        char pdir[fs::Cpio_max_name]{}, pbase[fs::Cpio_max_name]{};
        if (path_split(w.full, pdir, sizeof(pdir), pbase, sizeof(pbase))
            && !str_eq(pdir, "/")            // 根是覆盖层的挂载点，本身可写
            && !fs::overlay_lookup(pdir, nullptr)
            && (fs::is_dir(pdir) || fs::archive_has(pdir))) {
            return -30;                                                   // -EROFS
        }
    }
    const auto now = static_cast<lib::u32>(arch::read_time() / 10'000'000ull);
    const auto made = fs::overlay_create(w.full, static_cast<lib::u32>(mode), now);
    if (!made.has_value()) {
        return (made.error() == fs::Fs_err::No_space) ? -28 : -5;         // -ENOSPC / -EIO
    }
    /*  新建的对象先拿"该类型的全部权利"作为上限（派生基线里唯一不受上限约束的一行），
     * 再与请求的访问模式取交集 —— 新建时也不该给多了（参见 ADR-0026）。 */
    const lib::u64 fd = (req.acc == kAcc_read_only)
        ? install_fd<fs::File_obj, kGrant_read_only>(me, proc::Fd_kind_file, made.value(),
                                                     req.o_cloexec, 0, true)
        : (req.acc == kAcc_write_only)
            ? install_fd<fs::File_obj, kGrant_write_only>(me, proc::Fd_kind_file, made.value(),
                                                          req.o_cloexec, 0, true)
            : install_fd<fs::File_obj, kGrant_read_write>(me, proc::Fd_kind_file, made.value(),
                                                          req.o_cloexec, 0, true);
    if (fd == 0) { return -24; }
    return static_cast<lib::i64>(fd);
}


/*  填 `newfstatat` 的 `struct stat`：目录只填 mode 与 nlink，
 *  文件另填 ino / size / mtime。
 * @param[out] st    128 字节的内核侧缓冲。
 * @param[in]  full  规范化后的绝对路径。
 * @return 目标存在为真；不存在为假（调用方回 -ENOENT）。
 * @note 时间戳从条目来：`utimensat` 写进去的值必须在这里读得回来，
 *       否则那条系统调用就是假成功（写到 0 与 1970 是同一种病）。
 */
[[nodiscard]] static bool fstatat_fill(lib::u8* st, const char* full) noexcept
{
    const bool dir = fs::is_dir(full);
    if (!dir) {
        const auto e = fs::open(full);
        if (!e.has_value()) { return false; }
        wr_le64(st + 8, e.value());                                          // st_ino
        const auto sz = fs::size_of(e.value());
        wr_le64(st + 48, sz.has_value() ? sz.value() : 0);                   // st_size
        const lib::u64 mt = fs::mtime_of(e.value());
        for (unsigned k = 0; k < 3; ++k) { wr_le64(st + 72 + k * 16, mt); }
    }
    wr_le32(st + 16, dir ? 0x41EDu : 0x81A4u);                               // 040755 / 0100644
    wr_le32(st + 20, 1);                                                     // st_nlink
    return true;
}

[[nodiscard]] lib::i64 do_newfstatat(lib::u64 dirfd, lib::u64 upath, lib::u64 ustat,
                                     lib::u64 flags) noexcept
{
    //  newfstatat(dirfd, path, statbuf, flags) —— v1 只填 mode/size/ino 与时间。
    const auto me = proc::current();
    if (ustat == 0 || !vm::user_ok(ustat, 128, true)) { return -14; }        // -EFAULT

    /*  flags 只接受在本内核里必然成立的位：默认的 0、
     *  `AT_SYMLINK_NOFOLLOW`（没有符号链接，"不跟随"与默认等价）、
     *  `AT_NO_AUTOMOUNT`（没有挂载，同样等价）。
     *  其余位一律 -EINVAL，不静默忽略；例如 `AT_EMPTY_PATH` 的真实语义是
     *  "stat dirfd 自己"，忽略它就会去 stat 一个空路径。 */
    constexpr lib::u64 kAt_symlink_nofollow = 0x100;
    constexpr lib::u64 kAt_no_automount = 0x800;
    if ((flags & ~(kAt_symlink_nofollow | kAt_no_automount)) != 0) { return -22; }  // -EINVAL

    char rel[fs::Cpio_max_name]{};
    const lib::i64 cstr_err = read_user_cstr_checked(upath, rel, sizeof(rel));
    if (cstr_err != 0) { return cstr_err; }    // -EFAULT

    /*  走 openat 同一套解析：`AT_FDCWD`、绝对路径、cwd、目录 fd 都在
     *  resolve_path 里，授权按【起点能力】判定。以前这里拿裸字符串查文件系统，
     *  既不认 dirfd 也不查能力（参见 ADR-0027）。 */
    Path_res pr{};
    if (!resolve_path(me, dirfd, rel, pr)) { return pr.err; }
    if (!pr.lookup) { return -13; }                                         // -EACCES

    lib::u8 st[128]{};
    if (!fstatat_fill(st, pr.full)) { return -2; }                           // -ENOENT
    arch::copy_to_user(ustat, st, sizeof(st));
    return static_cast<lib::i64>(0);
}


[[nodiscard]] lib::i64 do_getcwd(lib::u64 a0, lib::u64 a1) noexcept
{
    //  cwd 由 `chdir` 维护（没设过就是 `/`）。`buf == 0` 在 Linux 上是"内核分配"，
    // v1 不支持  `-EINVAL`（不假装支持）。
    if (a0 == 0) { return static_cast<lib::i64>(-22); }                  // -EINVAL
    if (!vm::user_ok(a0, a1, true)) { return static_cast<lib::i64>(-14); }
    char cbuf[fs::Cpio_max_name]{};
    const char* c = cwd_into(proc::current(), cbuf, sizeof(cbuf));
    lib::usize n = 0;
    while (c[n] != 0) { ++n; }
    if (a1 < n + 1) { return static_cast<lib::i64>(-34); }               // -ERANGE
    arch::copy_to_user(a0, c, n + 1);
    return static_cast<lib::i64>(a0);
}


[[nodiscard]] lib::i64 do_getdents64(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    /* 目录项读取：按 Linux 的 `linux_dirent64` 布局逐条写出，每条按 8 字节对齐。 */
    // 每条按 8 字节对齐（内核与 libc 都按这个步长往后走）。
    const auto me = proc::current();
    auto w = dent_where_of(me, a0);
    if (!w.has_value()) { return static_cast<lib::i64>(-9); }        // -EBADF（含权利不足）
    const char* dpath = w.value().path;

    lib::u8 out[512]{};
    lib::u64 used = 0;
    lib::u64 cursor = w.value().offset;
    for (;;) {
        const auto it = fs::dir_item(dpath, cursor);
        if (!it.valid) { break; }
        lib::u64 nlen = 0;
        while (nlen < fs::Cpio_max_name && it.name[nlen] != 0) { ++nlen; }
        lib::u8 rec[300]{};
        const lib::u64 reclen = dent_fill_record(it.is_dir, it.name, cursor, nlen, rec);
        if (used + reclen > a2 || used + reclen > sizeof(out)) { break; }
        for (lib::u64 k = 0; k < reclen; ++k) { out[used + k] = rec[k]; }
        used += reclen;
        ++cursor;
    }
    if (used > 0) {
        if (!vm::user_ok(a1, used, true)) { return static_cast<lib::i64>(-14); }
        arch::copy_to_user(a1, out, used);
    }
    //  偏移要写回表项：下一次 getdents64 从 cursor 继续（原实现如此）。
    auto nd = proc::fd_get(me, a0).value();
    nd.offset = cursor;
    proc::fd_set(me, a0, nd);
    return static_cast<lib::i64>(used);
}


[[nodiscard]] lib::Optional<Dent_where> dent_where_of(proc::Pid me, lib::u64 fd) noexcept
{
    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used || d.value().kind != proc::Fd_kind_dir) {
        return lib::Optional<Dent_where>{};
    }
    /* 列目录要 Dir::Read。缺这道检查的话，"收窄到只剩 Lookup" 的目录能力
     * 仍然能列目录 —— 收窄就形同虚设。依据见 ADR-0014 §2.2 的派生基线（参见 ADR-0014）：
     * Dir::Lookup 派生的子目录上限是 {Lookup, Read}，两者分工不同。
     */
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Dir,
                                       static_cast<lib::u16>(fs::Dir_obj::R::Read), 0)) {
        return lib::Optional<Dent_where>{};
    }
    Dent_where w{};
    if (!fs::dir_path(d.value().object, w.path, sizeof(w.path))) {
        return lib::Optional<Dent_where>{};
    }
    w.offset = d.value().offset;
    return lib::Optional<Dent_where>{ w };
}


[[nodiscard]] lib::u64 dent_fill_record(bool is_dir, const char* name, lib::u64 cursor,
                                               lib::u64 nlen, lib::u8* rec) noexcept
{
    const lib::u64 reclen = (19 + nlen + 1 + 7) & ~static_cast<lib::u64>(7);
    wr_le64(rec + 0, cursor + 1);                    // d_ino
    wr_le64(rec + 8, cursor + 1);                    // d_off
    rec[16] = static_cast<lib::u8>(reclen & 0xFF);   // d_reclen（小端 16 位）
    rec[17] = static_cast<lib::u8>((reclen >> 8) & 0xFF);
    rec[18] = is_dir ? 4 : 8;                        // DT_DIR / DT_REG
    for (lib::u64 k = 0; k < nlen; ++k) {
        rec[19 + k] = static_cast<lib::u8>(name[k]);
    }
    return reclen;
}


[[nodiscard]] lib::i64 rename_check_pair(const Path_res& po, const Path_res& pn) noexcept
{
    if (!str_eq(po.parent, pn.parent)) {
        lib::kprintf("[m0] renameat2: %s -> %s 跨目录 ⇒ -EXDEV(-18)\n", po.full, pn.full);
        return -18;
    }
    if (fs::is_dir(po.full)) { return -21; }                                 // -EISDIR
    if (!fs::overlay_open(po.full).has_value()) {
        if (fs::archive_has(po.full)) {
            lib::kprintf("[m0] renameat2: %s 在只读归档里 ⇒ -EROFS(-30)\n", po.full);
            return -30;
        }
        return -2;                                                           // -ENOENT
    }
    if (!po.rn_src || !pn.rn_tgt) { return -13; }                            // -EACCES
    if (fs::is_dir(pn.full)) { return -21; }                                 // -EISDIR
    /* 目标是归档条目：覆盖层不能把它盖掉（那会让"东西还在"这条判据失真）。 */
    if (!fs::overlay_lookup(pn.full, nullptr) && fs::archive_has(pn.full)) { return -30; }
    /* 目标的父目录若只存在于归档（只读下层），同样不能在它里面新增名字 —— 与
     * openat_create 的那条保护同源（参见 ADR-0027 的不变式 3）。
     * 注意：这一格目前【从用户态不可达】—— rename 只允许同目录（跨目录回 -EXDEV），
     * 而同目录意味着源也在这个归档目录里，源只可能是归档条目，上一段已经拦掉。
     * 保留它是纵深防御：将来若放开跨目录 rename，它就是唯一拦"造影子顶掉系统文件"的一道。 */
    {
        char pdir[fs::Cpio_max_name]{}, pbase[fs::Cpio_max_name]{};
        if (path_split(pn.full, pdir, sizeof(pdir), pbase, sizeof(pbase))
            && !str_eq(pdir, "/")            // 根是覆盖层的挂载点，本身可写
            && !fs::overlay_lookup(pdir, nullptr)
            && (fs::is_dir(pdir) || fs::archive_has(pdir))) {
            return -30;                                                   // -EROFS
        }
    }
    return 0;
}


[[nodiscard]] lib::i64 do_utimensat(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept
{
    const auto t = utimens_parse_times(a2);
    if (t.err != 0) { return t.err; }
    if (a3 != 0) { return -22; }                                          // -EINVAL

    const auto me = proc::current();
    Utimens_entry e{ 0, 0 };
    if (a1 == 0) {
        /* `futimens(fd, …)`：对打开的文件描述操作 */
        e = utimens_entry_from_fd(me, a0);
    } else {
        char rel[fs::Cpio_max_name]{};
        const lib::i64 cstr_err = read_user_cstr_checked(a1, rel, sizeof(rel));
        if (cstr_err != 0) { return cstr_err; }
        e = utimens_entry_from_path(me, a0, rel);
    }
    if (e.err != 0) { return e.err; }
    return utimens_apply(e.entry, t.want_time, t.mtime_sec);
}


Utimens_times utimens_parse_times(lib::u64 times_va) noexcept
{
    constexpr lib::u64 kUtimens_omit = 0x3FFF'FFFEull;
    Utimens_times t{ true, static_cast<lib::u64>(arch::read_time() / 10'000'000ull), 0 };
    if (times_va == 0) { return t; }
    if (!vm::user_ok(times_va, 32, false)) { t.err = -14; return t; }
    lib::u8 ts[32]{};
    arch::copy_from_user(ts, times_va, sizeof(ts));
    const lib::u64 mt_sec = rd_le64(ts + 16);
    const lib::u64 mt_ns  = rd_le64(ts + 24);
    if (mt_ns == kUtimens_omit) { t.want_time = false; }
    else { t.mtime_sec = mt_sec; }
    return t;
}


Utimens_entry utimens_entry_from_fd(proc::Pid me, lib::u64 fd) noexcept
{
    Utimens_entry r{ 0, 0 };
    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used) { r.err = -9; return r; }
    if (d.value().kind == proc::Fd_kind_dir) { r.err = -21; return r; }
    if (d.value().kind != proc::Fd_kind_file) { r.err = -22; return r; }
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Write),
                                       0)) {
        r.err = -13; return r;                                            // -EACCES
    }
    r.entry = d.value().object;
    return r;
}


Utimens_entry utimens_entry_from_path(proc::Pid me, lib::u64 dirfd, const char* rel) noexcept
{
    Utimens_entry r{ 0, 0 };
    const auto snap = proc::get(me);
    char base_dir[fs::Cpio_max_name]{};
    lib::Slot_id dir_cap{};
    if (dirfd == static_cast<u64>(-100) || rel[0] == '/') {
        base_dir[0] = '/'; base_dir[1] = 0;
        if (snap.has_value()) { dir_cap = snap.value().root_dir_cap; }
    } else {
        const auto d = proc::fd_get(me, dirfd);
        if (!d.has_value() || !d.value().used) { r.err = -9; return r; }
        if (d.value().kind != proc::Fd_kind_dir) { r.err = -20; return r; }
        dir_cap = d.value().cap;
        if (!fs::dir_path(d.value().object, base_dir, sizeof(base_dir))) { r.err = -9; return r; }
    }
    char full[fs::Cpio_max_name]{};
    if (!path_join(base_dir, rel, full, sizeof(full))) { r.err = -36; return r; }
    char parent[fs::Cpio_max_name]{}, base[fs::Cpio_max_name]{};
    if (!path_split(full, parent, sizeof(parent), base, sizeof(base))) { r.err = -36; return r; }
    if (!fs::is_dir(parent)) { r.err = -2; return r; }                    // -ENOENT
    if (!str_eq(parent, base_dir)) {
        if (!str_eq(parent, "/")) { r.err = -13; return r; }
        if (snap.has_value()) { dir_cap = snap.value().root_dir_cap; }
    }
    /* 改的是既有对象的元数据，所以要 `Dir::Write`（缺它回 EACCES）。 */
    if (!proc::space_of(me).usable_raw(dir_cap, cap::Kind::Dir,
                                       static_cast<lib::u16>(fs::Dir_obj::R::Write),
                                       0)) {
        r.err = -13; return r;                                            // -EACCES
    }
    const auto ovp = fs::overlay_open(full);
    if (ovp.has_value()) {
        r.entry = ovp.value();
    } else {
        const auto e = fs::open(full);
        if (!e.has_value()) { r.err = -2; return r; }                     // -ENOENT
        r.entry = e.value();
    }
    return r;
}


lib::i64 utimens_apply(lib::u64 entry, bool want_time, lib::u64 mtime_sec) noexcept
{
    /* UTIME_OMIT 表示"这一格不要改"，没有要写的东西，所以只读存储上也算成功。 */
    if (!want_time) { return 0; }
    /* 归档条目在只读下层：改它的时间戳必须明说改不了，不能"接受但不记"。
     * 那种假成功会让调用方以为时间戳已经生效（POSIX 在只读文件系统上回 EROFS）。 */
    if (!fs::overlay_is(entry)) { return -30; }                          // -EROFS
    const auto r = fs::overlay_set_mtime(entry, static_cast<lib::u32>(mtime_sec));
    if (!r.has_value()) { return -5; }
    return 0;
}


[[nodiscard]] bool path_norm(const char* src, char* dst, lib::usize cap) noexcept
{
    lib::usize n = 0;
    while (src[n] != 0) { ++n; }
    while (n > 1 && src[n - 1] == '/') { --n; }
    if (n == 0 || n + 1 > cap) { return false; }
    for (lib::usize i = 0; i < n; ++i) { dst[i] = src[i]; }
    dst[n] = 0;
    return true;
}


/* 往 `dst` 里追加的结果：写到哪个位置、成功与否（容量不够就失败）。
 * 用返回值而不是输出参数，是因为调用方要连做三次追加，输出参数会变成三处可写别名。 */
struct Join_pos { lib::usize w = 0; bool ok = true; };

/* 把 `src` 的前 `n` 个字节追加到 `dst[w]`，每写一个字节前检查容量（留出结尾的 0）。
 * 抽出来的原因：`path_join` 里这段"边写边查容量"的循环出现了三次，
 * 抄三遍就有一遍会把 `w + 1 >= cap` 写成 `w >= cap`（那就是一个字节的越界写）。 */
/* 往 `dst` 写一个字符（同样带容量检查）。单独写一个字符版本，是为了不把字符常量
 * 写成单字符字符串 —— 那会凭空多出一个字符串字面量，字符串集合比对会报差异。 */
[[nodiscard]] Join_pos append_char(char* dst, lib::usize w, char c, lib::usize cap) noexcept
{
    if (w + 1 >= cap) { return Join_pos{ w, false }; }
    dst[w] = c;
    return Join_pos{ w + 1, true };
}

[[nodiscard]] Join_pos append_chars(char* dst, lib::usize w, const char* src, lib::usize n,
                                    lib::usize cap) noexcept
{
    for (lib::usize i = 0; i < n; ++i) {
        if (w + 1 >= cap) { return Join_pos{ w, false }; }
        dst[w++] = src[i];
    }
    return Join_pos{ w, true };
}

[[nodiscard]] bool path_join(const char* dir, const char* rel, char* dst, lib::usize cap) noexcept
{
    if (rel[0] == '/') { return path_norm(rel, dst, cap); }

    lib::usize d = 0;
    while (dir[d] != 0) { ++d; }
    while (d > 1 && dir[d - 1] == '/') { --d; }

    lib::usize w = 0;
    // 起始目录是根时不要再写那个 `/`（否则得到 `//x`，与 `/x` 是两个字符串）。
    if (!(d == 1 && dir[0] == '/')) {
        const Join_pos p = append_chars(dst, w, dir, d, cap);
        if (!p.ok) { return false; }
        w = p.w;
    }
    const Join_pos slash = append_char(dst, w, '/', cap);
    if (!slash.ok) { return false; }

    lib::usize n = 0;
    while (rel[n] != 0) { ++n; }
    const Join_pos tail = append_chars(dst, slash.w, rel, n, cap);
    if (!tail.ok) { return false; }
    dst[tail.w] = 0;
    return path_norm(dst, dst, cap);
}


[[nodiscard]] bool path_split(const char* abs, char* parent, lib::usize pcap,
                              char* base, lib::usize bcap) noexcept
{
    lib::usize n = 0;
    while (abs[n] != 0) { ++n; }
    if (n == 0 || abs[0] != '/') { return false; }
    if (n == 1) {
        if (pcap < 2 || bcap < 2) { return false; }
        parent[0] = '/'; parent[1] = 0;
        base[0] = '/'; base[1] = 0;
        return true;
    }
    lib::usize cut = n;
    while (cut > 1 && abs[cut - 1] != '/') { --cut; }
    lib::usize plen = (cut > 1) ? (cut - 1) : 1;
    if (plen + 1 > pcap) { return false; }
    for (lib::usize i = 0; i < plen; ++i) { parent[i] = abs[i]; }
    parent[plen] = 0;

    const lib::usize blen = n - cut;
    if (blen + 1 > bcap) { return false; }
    for (lib::usize i = 0; i < blen; ++i) { base[i] = abs[cut + i]; }
    base[blen] = 0;
    return true;
}


[[nodiscard]] bool dir_id_of(const char* path, lib::u64* out) noexcept
{
    char d[fs::Cpio_max_name]{};
    for (lib::u64 k = 0; fs::dir_path(k, d, sizeof(d)); ++k) {
        if (str_eq(d, path)) { *out = k; return true; }
    }
    return false;
}


} // namespace kernel::syscall
