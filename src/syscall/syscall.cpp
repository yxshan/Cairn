/**
 * @brief 系统调用面的组合根：U 态 `ecall` 的分派表 + U 态故障的处理策略。
 *
 * 这里同时是若干约定的落地处，那些约定是跨模块的，写在一个调用点上就会各写各的：
 *   · 用户内存的校验口径（`vm::user_ok`，见 `fd_write`/`fd_read`）；
 *   · fd 表语义（0/1/2 是真表项、`dup` 共享打开文件描述、`FD_CLOEXEC` 的兑现时机）；
 *   · `execve` 的地址空间更替顺序与 `argv`/`envp`/`auxv` 的栈上布局；
 *   · errno 的取值来源（为什么是这一个 errno，而不是"随便一个失败"）。
 *
 * @resp    分派 `ecall` 的编号到具体实现；实现进程启动与替换、等待子进程、信号投递
 *          与整套文件描述符操作；
 *          把内核侧的失败翻译成 errno；在返回用户态之前投递待决信号。
 * @nonresp 页表的构造与映射规则、ELF 的解析、调度策略、进程表本身的增删、
 *          文件系统与通道的内部语义 —— 本模块只调用它们。
 * @onfail  用户侧的失败一律以负 errno 回到 a0，不 panic 内核；无法在用户态解决的
 *          异常（如 U 态页错误）投信号并终止该进程，内核继续跑。
 *          内核自身的不变式（如 trap 栈水位）用 `KASSERT` 当场失败，不静默降级。
 * @irq     只允许在陷入上下文调用：本文件的函数会读写陷入帧，并且可能让出执行体。
 * @see ADR-0021
 */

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

namespace {

using lib::u64;

/**
 * @brief 单次 `read`/`write` 的分块大小。
 *
 * @note 这里有意不把它当作系统调用的语义上限：`write(fd, buf, 1000)` 是合法的，
 *       POSIX 允许短写。旧实现把"内核一次能搬多少"记成了"用户能请求多少"，
 *       超过就回 `-EFAULT`，于是 busybox 的长 `echo`、`ls -l` 的多行输出、
 *       错误消息（都可能一次超过 256 B）全部失败。
 *       现在两个方向都是分块流式：没有上限，只有块大小，留出内核栈余量。
 * @see docs/adr/0021-代码注释规范.md
 */
constexpr u64 kChunk = 512;

/**
 * @brief `execve` 的实质：换掉当前进程的地址空间与程序。
 * @return 成功返回 `true`；调用方直接走 `sret` 路径（`sepc`/`sp` 已改好）。
 */
/**
 * @brief 从用户内存读一个 C 字符串：逐字节读到 NUL，不是"固定读 N 字节"。
 *
 * @param[in]  uva      用户虚拟地址（字符串起点）。
 * @param[out] out      内核侧缓冲，写完总是补 NUL。
 * @param[in]  cap      `out` 的容量。
 * @param[out] too_long 可选出参，见下。
 * @return 指针可读返回 `true`；不可读返回 `false`（调用点回 `-EFAULT`）。
 *
 * @warning 固定读 `cap-1` 字节会在字符串靠近页尾时越过映射末尾。实测：
 *          `ls` 把 `"/"` 放在用户栈顶，读 63 字节直接撞上 `0x24000`，
 *          得到 `scause=0xd stval=0x24000 sepc=<copy_from_user 里的 lbu> spp=1`。
 *          所有从用户内存读路径的地方都必须走这里。
 *
 * @note 每跨一页先做一次 `vm::user_ok` 的原因：用户给一个"起头可读、
 *       下一页不可读"的指针时，内核会在 `copy_from_user` 里触发 `scause=0xd`，
 *       然后 panic —— 一条系统调用就此打死内核。
 * @note 出参 `too_long` 把"字符串长过 `cap`"与"正常读到 NUL"分开。修前两者走同一条
 *       `return true`，调用方无从知道自己拿到的是被截断的前缀；有了它，调用点可以
 *       回明确错误（`execve` 的 argv 上是 `-E2BIG`），而不是静默截断。
 *       边界：字符串恰好 `cap-1` 字符 + NUL 是合法的，所以在越界处再探一个字节，
 *       避免把它误判成超长。
 */
[[nodiscard]] bool read_user_cstr_checked(lib::u64 uva, char* out, lib::usize cap,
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


// 两个 C 字符串是否逐字节相等（含结尾的 NUL）。
[[nodiscard]] bool str_eq(const char* a, const char* b) noexcept
{
    lib::usize i = 0;
    while (a[i] != 0 && b[i] != 0) { if (a[i] != b[i]) { return false; } ++i; }
    return a[i] == b[i];
}

// 用户结构体里的整数一律是小端（RISC-V 的 psABI），这里手工拼字节。
// 不用 `reinterpret_cast` 取未对齐的 u64：那既是 UB，也违反"类型转换只许出现在 arch"的禁令。
// @see ADR-0015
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

/**
 * @brief `execve` 的参数：一组已经拷进内核的字符串。
 *
 * @note 为什么必须提前拷进内核缓冲：`exec_into` 会释放调用方的地址空间，
 *       那之后再也读不到用户内存里的字符串了。
 * @note 这里的裸指针是文件内类型 —— `Arg_list` 与 `exec_into` 都不出这个翻译单元，
 *       所以不违反"模块接口不用裸指针"的规矩。
 */
/**
 * @brief argv/envp 的条数上限（8 改成 32，本轮修复）。
 *
 * @note 修前 `/bin/echo` 带 10 个参数只回显 7 个：`read_arg_list` 的 `for (i < Max_args)`
 *       到上限就 `return true`，多余的 argv 被静默丢掉（shell 的 `$@`、长命令行都会踩到）。
 *       Linux 没有这么小的条数上限。
 * @note 上限留着的理由是资源：每条字符串有一条 `Arg_max_len` 的静态缓冲，于是
 *       `32 × 1024 × 2`（argv + envp）= 64 KiB `.bss`（512 MiB 机器上无关紧要），
 *       而 `push_arg_block` 里那两个 8 字节数组只多占 `2 × 24 × 8 = 384 B` 内核栈。
 *       超限一律不再是静默：见 `read_arg_list` 的 `too_big`（回 `-E2BIG`）。
 */
inline constexpr lib::usize Max_args = 32;
inline constexpr lib::usize Arg_max_len = 1024;  // 单个 argv/envp 字符串的上限（`sh -c` 的长脚本要装得下）

struct Arg_list {
    const char* item[Max_args]{};   // F14
    lib::u64    len[Max_args]{};
    lib::u64    count = 0;
};

// 参数/环境字符串的静态缓冲（单一命名的所有者；`constinit` 保证无动态初始化）。
// 为什么不放栈上：`32 × 1024 × 2` = 64 KiB，而 `on_user_ecall` 的帧已经在
// `-Wframe-larger-than=4096` 的边缘（帧里还有 `ctx[544]`、`path[256]`、读缓冲）。
// 为什么不担心并发：v1 是单 hart，且 `execve` 不会嵌套 —— `exec_into` 同步跑完，
// 那些字符串在返回之前就已经搬到新栈上了。
constinit char g_arg_store[Max_args][Arg_max_len]{};
constinit char g_env_store[Max_args][Arg_max_len]{};

/**
 * @brief 把 `argv`/`envp`/`auxv` 写进新栈，并按 psABI 摆好入口布局：
 *
 *     高地址  [ 字符串们 ]
 *             [ 16 字节 AT_RANDOM 区 ]
 *             [ auxv[] , AT_NULL ]
 *             [ envp[] , NULL ]
 *             [ argv[] , NULL ]
 *     低地址  [ argc ]                 ← sp（同时也是 a1 指向的位置）
 *
 * @param[in]  stack_top  新进程用户栈的栈顶地址。
 * @param[in]  args       已经拷进内核的 argv（见 `Arg_list`）。
 * @param[in]  envs       已经拷进内核的 envp。
 * @param[in]  aux_in_base 辅助向量（auxv）的输入，由 `load_elf` 的结果给出。
 * @param[out] f          陷入帧：这里改 `sp` 与 `a0`/`a1`/`a2`。
 * @return 成功返回 `true`。
 *
 * @post `a0 = argc`、`a1 = argv`、`a2 = envp`。
 * @note `auxv` 是 libc 起动的必需输入（`AT_PAGESZ`/`AT_RANDOM`/`AT_PHDR`…）。
 *       旧实现停在 envp 的 NULL。表的内容由纯核心 `vm::build_auxv` 给出（有 L1 测试），
 *       这里只负责按 16 字节一项把它摆到栈上。
 */
[[nodiscard]] bool push_arg_block(lib::u64 stack_top, const Arg_list& args, const Arg_list& envs,
                                  vm::Auxv_inputs const& aux_in_base,
                                  arch::Trap_frame& f) noexcept
{
    lib::u64 arg_ptr[Max_args]{};
    lib::u64 env_ptr[Max_args]{};
    lib::u64 sp = stack_top;

    // 1. 字符串：从栈顶往下放。之所以先放字符串，是因为指针数组要指向它们，
    //    而指针数组在更低的地址上、必须最后才对齐定址（见下面第 2 步）。
    for (lib::u64 i = 0; i < args.count; ++i) {
        const lib::u64 n = args.len[i] + 1;      // 含结尾的 0
        sp -= n;
        arch::copy_to_user(sp, args.item[i], args.len[i]);
        const lib::u8 z = 0;
        arch::copy_to_user(sp + args.len[i], &z, 1);
        arg_ptr[i] = sp;
    }
    for (lib::u64 i = 0; i < envs.count; ++i) {
        const lib::u64 n = envs.len[i] + 1;
        sp -= n;
        arch::copy_to_user(sp, envs.item[i], envs.len[i]);
        const lib::u8 z = 0;
        arch::copy_to_user(sp + envs.len[i], &z, 1);
        env_ptr[i] = sp;
    }

    // AT_RANDOM 的 16 字节：musl 的 `__init_ssp` 拿它做 stack canary。
    // 这里先 `-= 16` 再按 16 对齐掩掉低位，是为了保证整个 16 字节块落在同一个
    // 16 字节边界内；只做减法不掩低位、或只掩低位不预留空间，都可能让它跨边界。
    // 时间戳是唯一可用的熵源（无 RDRAND、也没有实现 getrandom）—— 这不是密码学随机，
    // 只用于"每个进程的 canary 不同"这一目的；这一点写在交付说明里，不假装它是随机数。
    sp -= 16;
    sp &= ~static_cast<lib::u64>(0xF);
    const lib::u64 random_va = sp;
    {
        const lib::u64 t = arch::read_time();
        lib::u8 rnd[16]{};
        lib::u64 mix = t * 6364136223846793005ull + 1442695040888963407ull;
        for (int i = 0; i < 16; ++i) {
            mix = mix * 6364136223846793005ull + 1ull;
            rnd[i] = static_cast<lib::u8>((mix >> 33) & 0xFFu);
        }
        arch::copy_to_user(random_va, rnd, sizeof(rnd));
    }

    // 2. 指针数组 + argc + auxv，整体 16 字节对齐。
    //
    // 注意这里不再留"16 字节余量"（原来算的是 `sp - slots*8 - 16`）。那段代码最初
    // 是为了躲开一个现象：「入口的 `sp` 比 `&argc` 高 16 字节」，于是程序自己的栈帧
    // 会压掉 `argc` / `argv[0]` 两个 slot。现在根因已定，而且那个现象是测量假象：
    //   · 真根因是陷入入口在保存那个临时寄存器（`x5`）之前就先用它，把用户传进的
    //     寄存器值
    //     踩成了"陷入时的用户 sp"（这就是 `argv[0]` 乱码与"高 16 字节"的来源）；
    //   · "高 16 字节"是在 `_start` 的序言之后读 `sp` 得到的，把自己的栈帧算了进去。
    // 帧里的 `x[2]` 一直是准确的 `base`（`a1` 也一直对），所以这里本来就不需要余量。
    // 去掉它才能让"参数块就压在当前 `sp` 上、程序的帧往下长"这个不变量可判别：
    // 若哪天入口 `sp` 再偏，argv 门禁会立刻炸，而不是被这 16 字节悄悄吃掉。
    //
    // 顺序上：auxv 的项数不是常量（由 `build_auxv` 给出），所以先算表、再算槽位
    // 总数 —— 顺序反了会写出界。
    const u64 execfn_va = (args.count > 0) ? arg_ptr[0] : 0;
    vm::Auxv_inputs aux_in = aux_in_base;
    aux_in.random_va = random_va;
    aux_in.execfn_va = execfn_va;
    const vm::Auxv_table auxv = vm::build_auxv(aux_in);

    //  1(argc) + args + 1(NULL) + envs + 1(NULL) + 2*auxv.count 个字
    // （auxv 每项是 key/value 两个 8 字节字，最后以 AT_NULL 收尾，已含在 count 里）
    const lib::u64 slots = 1 + args.count + 1 + envs.count + 1 + auxv.count * 2;
    const lib::u64 base = (sp - slots * 8) & ~0xFull;
    lib::u64 at = base;

    lib::u8 w[8]{};
    const auto put = [&at, &w](lib::u64 v) noexcept {
        wr_le64(w, v);
        arch::copy_to_user(at, w, 8);
        at += 8;
    };
    put(args.count);
    for (lib::u64 i = 0; i < args.count; ++i) { put(arg_ptr[i]); }
    put(0);                                       // argv 结束
    for (lib::u64 i = 0; i < envs.count; ++i) { put(env_ptr[i]); }
    put(0);                                       // envp 结束
    // auxv 就摆在 envp 的 NULL 之后 —— 旧实现到此为止，libc 因此拿不到起动所需的那几项。
    for (lib::usize i = 0; i < auxv.count; ++i) {
        put(auxv.item[i].key);
        put(auxv.item[i].val);
    }

    // 指针数组的地址直接用 `base`（就是上面 `put` 用的同一个值）。
    // 原来这里用 `at` 反推 `argv_va`，等于把已经算对的东西再算一遍，多一个出错的机会，
    // 实测也确实错了。同一份真值只算一次，是这里唯一要守的纪律。
    f.x[2]  = base;                               // sp 指向 argc
    f.x[10] = args.count;                         // a0 = argc
    f.x[11] = base + 8;                           // a1 = argv
    f.x[12] = base + (args.count + 2) * 8;        // a2 = envp
    return true;
}

/**
 * @brief 从用户内存读一个 `char*[]`（`argv` / `envp`）到内核缓冲。
 *
 * @param[in]  uptr      用户侧的指针数组起点（`0` 表示空表，直接成功）。
 * @param[out] out       内核侧的条目索引（指针指向 `store` 里的字符串）。
 * @param[in]  store     内核侧字符串缓冲，形状是 `char[Max_args][Arg_max_len]`。
 * @param[out] too_big   可选出参：某条字符串超 `Arg_max_len`，或条数超 `Max_args`。
 * @param[out] too_many  可选出参：进一步说明越界的是条数那一侧。
 * @return 指针可读返回 `true`；指针不可读返回 `false`（调用点回 `-EFAULT`）。
 *
 * @pre 必须在调用方的地址空间里调用 —— `exec_into` 随后会把它释放掉。
 * @note `too_big`/`too_many` 把两条静默截断都变成可检出的拒绝：单条字符串过长
 *       （来自 `read_user_cstr_checked` 的 `too_long`）与条数超限。分开报告是因为
 *       两者的修法完全不同，而读日志的人看不到用户的那块内存。
 *       调用点（`execve`）据此回 `-E2BIG`(-7) 并打一条自解释日志。
 */
[[nodiscard]] bool read_arg_list(lib::u64 uptr, Arg_list& out, char (*store)[Arg_max_len],
                                 bool* too_big = nullptr, bool* too_many = nullptr) noexcept
{
    if (too_big != nullptr) { *too_big = false; }
    if (too_many != nullptr) { *too_many = false; }
    if (uptr == 0) { return true; }
    for (lib::u64 i = 0; i < Max_args; ++i) {
        lib::u8 p[8]{};
        // 指针数组本身也要校验：旧实现直接把 `uptr + i*8` 交给 copy_from_user，
        // 于是用户可以用"起头可读、后面是内核地址"的指针让内核替它越界读。
        if (!vm::user_ok(uptr + i * 8, 8, false)) {
            return i > 0;                       // 数组中途断了 则 当结束；一个都没有 则 -EFAULT
        }
        arch::copy_from_user(p, uptr + i * 8, 8);
        const lib::u64 str_va = rd_le64(p);
        if (str_va == 0) { break; }                    // NULL 结束

        // 逐字节读到 NUL 为止（且跨页时先校验），不是"固定读 N 字节"。
        // 固定读会越过用户字符串的末尾：字符串正好在栈顶附近时，多读的那几十字节
        // 越过了栈的最后一页，得到 `scause=0xd stval=0x24000`（load page fault）。
        bool long_str = false;
        if (!read_user_cstr_checked(str_va, store[i], Arg_max_len, &long_str)) { return false; }
        if (long_str) {
            if (too_big != nullptr) { *too_big = true; }
            return true;
        }
        lib::u64 n = 0;
        while (n + 1 < Arg_max_len && store[i][n] != 0) { ++n; }
        out.item[i] = store[i];
        out.len[i] = n;
        out.count = i + 1;
    }
    //  走满 `Max_args` 条不一定是超限：数组的第 Max_args+1 格是终止 NULL
    // 时，恰好 `Max_args` 条是合法的（Linux 的 `MAX_ARG_STRINGS` 也是这样）。
    // 不探这一格的话，"恰好 32 条"会被当成超限而误拒 —— 所以这里多读一格指针
    // （仍然是数组内的合法位置，不会读出数组之外）。
    if (out.count == Max_args) {
        bool terminator = false;
        if (vm::user_ok(uptr + Max_args * 8, 8, false)) {
            lib::u8 p[8]{};
            arch::copy_from_user(p, uptr + Max_args * 8, 8);
            terminator = (rd_le64(p) == 0);
        }
        //  那一格读不到，或数组没有终止 NULL —— 两者都只能说明条目数超限
        // （这是这里唯一能给出的判断）。
        if (!terminator) {
            if (too_big != nullptr) { *too_big = true; }
            if (too_many != nullptr) { *too_many = true; }
        }
    }
    return true;
}

/**
 * @brief 在一个新地址空间里装好 ELF、用户栈、蹦床页与参数块，然后把它装进 satp。
 *
 * @param[in]  img  内核内存里的 ELF 镜像（来自 `fs::entry_span`）。
 * @param[out] f    陷入帧：这里改 `sepc`、`sp`、`a0`/`a1`/`a2` 与浮点区。
 * @param[in]  args 已经拷进内核的 argv。
 * @param[in]  envs 已经拷进内核的 envp。
 * @return 成功返回 `true`（调用方直接 `sret`）；任何一步失败返回 `false`
 *         （调用点回 `-ENOEXEC`）。
 *
 * @post 成功时 `satp` 指向新地址空间，旧地址空间（含它的根表）已归还帧池，
 *       浮点环境已清零，`f` 里的入口布局已按 psABI 摆好。
 * @warning 调用者之后不能再使用旧地址空间里的用户内存 —— 它已经被释放。
 */
[[nodiscard]] bool exec_into(lib::Span<const lib::u8> img, arch::Trap_frame& f,
                             const Arg_list& args, const Arg_list& envs) noexcept
{
    const auto me = proc::current();
    auto snap = proc::get(me);                 // 非 const：free_user_pages 要改页表
    if (!snap.has_value()) { return false; }

    auto fresh = vm::create_user_address_space();
    if (!fresh.has_value()) { return false; }

    const auto loaded = vm::load_elf(fresh.value(), img);
    if (!loaded.has_value()) {
        // 失败时明确报出原因：静默 `return false` 只让 `execve` 回 -ENOEXEC，
        // 从用户侧根本看不出是"镜像末端压到了用户栈窗口"还是别的。
        // 同时把这份半装好的地址空间还回去 —— 不还就是每次失败泄漏一整张地址空间。
        lib::kprintf("[m0] execve: ELF 装载失败 err=%u（镜像末端必须 <= USER_STACK_BASE=0x%x）\n",
                     static_cast<unsigned long>(static_cast<unsigned>(loaded.error())),
                     static_cast<unsigned long>(vm::USER_STACK_BASE));
        proc::free_user_pages(fresh.value());
        return false;
    }

    const auto stop = vm::map_user_stack(fresh.value());
    if (!stop.has_value()) {
        lib::kprintf("[m0] execve: 用户栈映射失败 err=%u\n",
                     static_cast<unsigned long>(static_cast<unsigned>(stop.error())));
        proc::free_user_pages(fresh.value());
        return false;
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
            return false;
        }
    }

    // 内核栈水位自检 —— trap 栈够用这件事的守门人。
    // `execve` 是内核里最深的一条调用链：到这里为止已经压了
    // `arch_trap_entry` 的 544 B 帧 + `arch_dispatch_trap` 16 B +
    // `on_user_ecall` 约 2976 B + 本函数的帧 —— 而 trap 栈只有 `Trap_stack_pages` 页。
    // 这不是"探测症状"，而是把"trap 栈够用"变成每次 execve 都检查的不变式：
    // 真不够时立刻死在这里，而不是悄悄地改写下面那一帧（可能是页表）。
    // 判据写成 `+ sizeof(arch::Trap_frame)` 而不是写死字节数，是为了让帧再变大时
    // 这个账自动跟着走 —— 帧从 272 改成 544 字节就是一次实例。
    // @see ADR-0020
    KASSERT(arch::read_sp() >= snap.value().frame_va + sizeof(arch::Trap_frame)
                                  - proc::Trap_stack_pages * vm::PAGE_SIZE);

    // 顺序必须先切 `satp`，再回收旧地址空间，两步之间不能有别的动作。
    // `free_user_pages` 连旧空间的根表一起还回帧池（不还的话每个进程永久泄漏
    // 3 张页表帧，帧池前沿被抬高，下一个 clone 的 trap 栈地址就会漂移），
    // 因此不能留下"`satp` 仍指向已归还的帧"这种窗口 —— 哪怕期间恰好不分配内存。
    auto old_as = snap.value().as;

    auto s = snap.value();
    s.as = fresh.value();
    s.entry = loaded.value().entry;
    s.stack_top = stop.value();
    proc::update(me, s);

    vm::install_user_space(fresh.value());     // 切 satp（内核半张是克隆来的）
    proc::free_user_pages(old_as);             // 旧空间（含它的根表）此刻已不在 satp 上

    f.sepc = loaded.value().entry;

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
    aux_in.phdr  = loaded.value().phdr;
    aux_in.phent = loaded.value().phent;
    aux_in.phnum = loaded.value().phnum;
    aux_in.entry = loaded.value().entry;

    // 真的摆 argv/envp + auxv —— 旧实现这里写死 `argc = 0`，于是 exec 出来的程序
    // 一个参数都收不到（`argv[0]` 乱码那条门禁就是靠这一步才成立的）。
    if (!push_arg_block(stop.value(), args, envs, aux_in, f)) { return false; }

    return true;
}

/**
 * @brief 在"要回用户态"之前投递一个信号。
 *
 * @param[in] pid 目标进程（除它之外不需要别的上下文 —— 见下）。
 * @return `false` 表示进程已被这个信号终止，调用方要处理它的执行体（`sched::exit_current`）；
 *         返回 `true` 表示"没有待决信号 / 被忽略 / 默认动作不终止"或处理器已装好。
 *
 * @note 按进程自己的 trap 帧操作（`snapshot.frame_va`），所以它只需要 pid：
 *       调用点可以是调度切换钩子，也可以是系统调用的收尾。
 * @note `Sig_ign` 与"默认动作不终止"（如 `SIGCHLD`）在这里直接返回：它们不改任何上下文，
 *       但已经消费掉待决位（`take_pending`），所以不会在下次调用里重复出现。
 */
[[nodiscard]] bool deliver_signal(proc::Pid pid) noexcept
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

    // ---- 调用处理器 ----
    // 把当前上下文（`sizeof(Trap_frame)` = 544 字节，含 FP）压到用户栈上，
    // 然后让 `sret` 落到处理器；`ra` 指向内核提供的蹦床页（`USER_TRAMPOLINE`），
    // 它执行 `ecall rt_sigreturn`。
    // 为什么用户侧没有蹦床：musl 传过来的内核信号结构里没有 `sa_restorer` 字段
    // （实测得来），所以 `ra` 只能由内核给。

    const lib::u64 fv = snap.value().frame_va;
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

/**
 * @brief 让 `ENOSYS` 日志自解释：编号翻译成人能读的名字。
 * @note 依据是 B3 的 §0.3 与 §8.1：日志要能自证「哪个编号没实现」，
 *       否则排查只能靠数编号。
 *
 * @param[in] nr 系统调用编号。
 * @return 名字；表里没有的返回 `"?"`。
 *
 * @note 只印编号的话，读日志的人还要回去查表 —— 而"读日志决定下一个做什么"
 *       正是本内核补系统调用的方法。表里是被点过名的那些编号
 *       （承诺集，以及范围外但实测确有调用点的）。
 */
[[nodiscard]] const char* syscall_name(lib::u64 nr) noexcept
{
    switch (nr) {
    case 48:  return "faccessat";
    case 33:  return "mknodat";
    case 34:  return "mkdirat";
    case 35:  return "unlinkat";
    case 36:  return "symlinkat";
    case 37:  return "linkat";
    case 39:  return "umount2";
    case 40:  return "mount";
    case 71:  return "sendfile";
    case 73:  return "ppoll";
    case 88:  return "utimensat";
    case 78:  return "readlinkat";
    case 98:  return "futex";
    case 101: return "nanosleep";
    case 116: return "syslog";
    case 123: return "sched_getaffinity";
    case 130: return "tkill";
    case 131: return "tgkill";
    case 153: return "times";
    case 154: return "setpgid";
    case 157: return "setsid";
    case 160: return "uname";
    case 163: return "getrlimit";
    case 164: return "setrlimit";
    case 167: return "prctl";
    case 174: return "getuid";
    case 175: return "geteuid";
    case 176: return "getgid";
    case 177: return "getegid";
    case 179: return "sysinfo";
    case 226: return "mprotect";
    case 276: return "renameat2";
    default:  return "?";
    }
}

//  ================= 可复用的 fd 读写与 stat =================
//
// `write`/`read` 与 `writev`/`readv` 必须共用同一份语义（短写、分块、
// 管道/文件/控制台三条分派、能力运行期检查）—— 复制第二份就是"第二份真相"，
// 本项目反复踩过。这两个 helper 返回"写了/读了多少字节"，或负的 errno。

/**
 * @brief 这条通道还有活着的写端吗？（跨进程看，而且只认 `Live` 进程）
 *
 * @param[in] me 调用者自己：它自己那个 fd 不参与计数（否则自己就是写端）。
 * @param[in] fd 调用者要排除的 fd（配合 `me` 一起用）。
 * @param[in] ch 通道号。
 * @return 还有别的活进程持有它的 `Send` 端则 `true`。
 *
 * @note 僵尸进程的 fd 表还没回收，但它的写端已经等于关了 —— 所以状态必须是 `Live`。
 * @note 为什么要问这个：shell 的 `$( )` 与 `a | b` 都靠"读到 0 表示写端关完"来判断
 *       子进程写完了。通道读本身是非阻塞的（空就回 0），若不区分"空"与"写端已关"，
 *       命令替换会在子进程写入之前就拿到 0，`$( )` 永远取到空串。
 * @note 还要过能力运行期检查（`usable_raw`）：光有表项不算有写端，
 *       权利被收窄掉的表项写不进去，不能算活着。
 */
[[nodiscard]] bool channel_has_writer(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept
{
    for (lib::u64 p = 1; p <= proc::Max_procs; ++p) {
        const auto pid = static_cast<proc::Pid>(p);
        const auto snap = proc::get(pid);
        if (!snap.has_value() || snap.value().state != proc::State::Live) { continue; }
        auto& sp = proc::space_of(pid);
        for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
            if (pid == me && k == fd) { continue; }
            const auto x = proc::fd_get(pid, k);
            if (!x.has_value() || !x.value().used) { continue; }
            if (x.value().kind != proc::Fd_kind_channel) { continue; }
            if (x.value().object != ch) { continue; }
            if (sp.usable_raw(x.value().cap, cap::Kind::Channel,
                              static_cast<lib::u16>(ipc::Channel::R::Send),
                              lib::GAll.mask)) { return true; }
        }
    }
    return false;
}

/**
 * @brief 这条通道还有活着的读端吗？与 `channel_has_writer` 同一套口径
 *        （跨进程、只认活着的进程、还要过能力运行期检查）。
 *
 * @param[in] me 调用者自己：它自己那个 fd 不参与计数。
 * @param[in] fd 调用者要排除的 fd。
 * @param[in] ch 通道号。
 * @return 还有别的活进程持有它的 `Recv` 端则 `true`。
 *
 * @note `write` 靠它判"SIGPIPE 该不该投"：向一个没有读者的管道写是错误
 *       （POSIX 回 `-EPIPE` 并投 `SIGPIPE`），而不是"写进去了但没人收"。
 */
[[nodiscard]] bool channel_has_reader(proc::Pid me, lib::u64 fd, lib::u64 ch) noexcept
{
    for (lib::u64 p = 1; p <= proc::Max_procs; ++p) {
        const auto pid = static_cast<proc::Pid>(p);
        const auto snap = proc::get(pid);
        if (!snap.has_value() || snap.value().state != proc::State::Live) { continue; }
        auto& sp = proc::space_of(pid);
        for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
            if (pid == me && k == fd) { continue; }
            const auto x = proc::fd_get(pid, k);
            if (!x.has_value() || !x.value().used) { continue; }
            if (x.value().kind != proc::Fd_kind_channel) { continue; }
            if (x.value().object != ch) { continue; }
            if (sp.usable_raw(x.value().cap, cap::Kind::Channel,
                              static_cast<lib::u16>(ipc::Channel::R::Recv),
                              lib::GAll.mask)) { return true; }
        }
    }
    return false;
}

/**
 * @brief 通道创建失败的 errno，并且说清是哪一侧不够。
 *
 * @param[in] what 调用点名字（用来打日志：`pipe2` / `socketpair`）。
 * @return 通道槽位耗尽返回 `-ENFILE`；仍有空槽位则返回 `-EMFILE`。
 *
 * @note `Max_channels` 用完与"本进程 fd 表满"是两件不同的事：前者是系统级资源
 *       （`-ENFILE`），后者是每进程资源（`-EMFILE`）。回同一个 errno 就等于把
 *       "通道表满"这条本来最该被看见的边界症状藏起来 —— 而它正是要判的那条语义。
 */
[[nodiscard]] lib::i64 channel_full_errno(const char* what) noexcept
{
    if (ipc::channels_free() == 0) {
        // 两个 errno 都留日志：看不到日志时，"通道表满"与"fd 表满"长得一模一样。
        lib::kprintf("[m0] %s: 通道表满（Max_channels=%u 个槽位全在用）⇒ -ENFILE(-23)\n",
                     what, static_cast<unsigned long>(ipc::Max_channels));
        return -23;                                                  // -ENFILE
    }
    lib::kprintf("[m0] %s: 通道创建失败（仍有空槽位，见 cap::Space 的槽位上限）⇒ -EMFILE(-24)\n",
                 what);
    return -24;                                                      // -EMFILE
}

/**
 * @brief `write(2)` 的实现主体：按 fd 的后端分派到管道 / 文件 / 控制台。
 *
 * @param[in] me 调用者 pid。
 * @param[in] fd 文件描述符（0/1/2 也可以是真表项）。
 * @param[in] uva 用户缓冲地址。
 * @param[in] len 请求写入的字节数。
 * @return 已写入的字节数（允许短写），或负 errno：
 *         `-EFAULT`（缓冲不可写）、`-EBADF`（表里没有这个 fd / 缺 Send 权利）、
 *         `-EPIPE`（管道没有读者，同时挂上 SIGPIPE）、`-EACCES`（fd 的授权上限里没有写）、
 *         `-EROFS`（目标是只读的归档条目）、`-EFBIG`/`-EIO`（存储层拒绝）。
 *
 * @pre  `uva` 指向的 `len` 字节要么完全在用户映射内，要么 `vm::user_ok` 会否掉它。
 * @note 顺序是"先整体校验用户范围、再分块搬运"：分块只在内核与通道/存储之间，
 *       用户可见的语义仍然是"一次调用"。
 * @note `writev` 共用它，语义因此只有一份（第二份真相是本项目反复踩过的坑）。
 * @see docs/adr/0021-代码注释规范.md
 */
/* 把本次读/写的字节数推进到偏移上：有打开文件描述就改它，否则改 fd 的私有偏移。
 * 读与写共用这一份 —— "推进量必须与返回值一致"这条语义只写一次（参见 ADR-0010）。
 * 为什么不用输出参数：偏移是副作用，用返回值表达会让调用点多一个哑变量。 */
void advance_offset(proc::Pid me, lib::u64 fd, const proc::File_desc& d,
                    const lib::Optional<proc::Ofd>& ofd, lib::u64 done) noexcept
{
    if (done == 0) { return; }
    if (ofd.has_value()) {
        auto o = ofd.value();
        o.offset += done;
        proc::ofd_set(me, d.ofd, o);
        return;
    }
    auto nd = d;
    nd.offset += done;
    proc::fd_set(me, fd, nd);
}

/* 写方向的通道分支：先过 `Send` 权利、再判有没有读者、最后分块搬运。 */
[[nodiscard]] lib::i64 write_channel(proc::Pid me, lib::u64 fd,
                                     const lib::Optional<proc::File_desc>& d,
                                     lib::u64 uva, lib::u64 len) noexcept
{
    // 先过通道的权利，再看读者：缺 `Send` 是 `-EBADF`（这个 fd 根本不能写），
    // 而"能写但没有读者"才是 `-EPIPE`。两个 errno 不能合并。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                       static_cast<lib::u16>(ipc::Channel::R::Send),
                                       lib::GAll.mask)) {
        return -9;                                                 // -EBADF
    }
    //  POSIX：向没有读者的管道写是错误 —— 投 SIGPIPE（默认动作终止本进程）
    // 并回 `-EPIPE`。缺了这一条，"写进一个没人读的管道"会静默成功，
    // 而 `a | true` 这类命令会看起来正常（数据掉进黑洞）。
    // 信号在此刻只是挂上待决位，真正的投递在系统调用的收尾（`deliver_signal`）。
    if (!channel_has_reader(me, fd, d.value().object)) {
        lib::kprintf("[m0] write: pid=%u 向无读者的通道 %u 写 %u 字节"
                     " ⇒ 投 SIGPIPE(13) 并回 -EPIPE(-32)\n",
                     static_cast<unsigned long>(me),
                     static_cast<unsigned long>(d.value().object),
                     static_cast<unsigned long>(len));
        (void)proc::raise_signal(me, 13);
        return -32;                                                // -EPIPE
    }
    lib::u8 chunk[kChunk]{};
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        arch::copy_from_user(chunk, uva + done, static_cast<lib::usize>(n));
        const auto w = ipc::pipe_write(static_cast<lib::usize>(d.value().object), chunk,
                                       static_cast<lib::usize>(n));
        if (!w.has_value()) { return (done > 0) ? static_cast<lib::i64>(done) : -5; }
        done += w.value();
        if (w.value() < n) { break; }                              // 短写
    }
    return static_cast<lib::i64>(done);
}

/* 写方向的文件分支：先过 `Write` 权利、再判是不是只读归档、最后分块写并推进偏移。 */
[[nodiscard]] lib::i64 write_file(proc::Pid me, lib::u64 fd,
                                  const lib::Optional<proc::File_desc>& d,
                                  lib::u64 uva, lib::u64 len) noexcept
{
    //  先过权利，再看存储。缺 `File::Write` 说明这个 fd 的授权上限里就没有写
    // （例如它在没有 `Dir::Write` 的目录里被打开）—— 那是 `-EACCES`，
    // 与"存储是只读的"是两件事。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Write),
                                       lib::GAll.mask)) {
        return -13;                                                // -EACCES
    }
    // 归档条目在内核镜像里，改它就是改代码段 —— 所以是 `-EROFS`，
    // 不是 ENOSYS，更不是假成功。
    if (!fs::overlay_is(d.value().object)) { return -30; }         // -EROFS

    const auto ofd = proc::ofd_get(me, d.value().ofd);
    const lib::u64 start = ofd.has_value() ? ofd.value().offset : d.value().offset;

    lib::u8 chunk[kChunk]{};
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        arch::copy_from_user(chunk, uva + done, static_cast<lib::usize>(n));
        const auto w = fs::overlay_write(d.value().object, start + done, chunk,
                                         static_cast<lib::usize>(n));
        // 一次都没写进去时把 errno 透出去（容量上限是 `-EFBIG`）；
        // 已经写了若干字节就是短写，按 POSIX 返回累计值。
        if (!w.has_value() && done == 0) {
            return (w.error() == fs::Fs_err::Too_big) ? -27 : -5;  // -EFBIG / -EIO
        }
        if (!w.has_value()) { break; }                              // 短写
        done += w.value();
        if (w.value() < n) { break; }                              // 短写
    }
    // 偏移只在真的写了东西时才推进，而且推进量与返回值一致 ——
    // 短写时如果按请求长度推进，下一次写就会跳过一段没写过的位置。
    advance_offset(me, fd, d.value(), ofd, done);
    return static_cast<lib::i64>(done);
}

/* 写方向的控制台分支：逐字节 putc，不整块搬（串口没有 DMA）。 */
[[nodiscard]] lib::i64 write_console(lib::u64 uva, lib::u64 len) noexcept
{
    lib::u8 chunk[kChunk]{};
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        arch::copy_from_user(chunk, uva + done, static_cast<lib::usize>(n));
        for (lib::u64 k = 0; k < n; ++k) { lib::putc(static_cast<char>(chunk[k])); }
        done += n;
    }
    return static_cast<lib::i64>(done);
}

[[nodiscard]] lib::i64 fd_write(proc::Pid me, lib::u64 fd, lib::u64 uva, lib::u64 len) noexcept
{
    if (len == 0) { return 0; }
    if (!vm::user_ok(uva, len, false)) { return -14; }                 // -EFAULT

    const auto d = proc::fd_get(me, fd);
    const bool table_used = d.has_value() && d.value().used;

    // 先看 fd 表：0/1/2 可以是真表项（`dup3` 把文件/管道接上去），
    // 只有"表里没有"时才回落到"1/2 = 控制台"这个 v1 默认。
    // （"fd 0/1/2 成为真表项"正是这一步；重定向 `> file` 依赖它。）
    if (table_used && d.value().kind == 2) { return write_channel(me, fd, d, uva, len); }
    if (table_used && d.value().kind == proc::Fd_kind_file) { return write_file(me, fd, d, uva, len); }
    if (table_used && d.value().kind == proc::Fd_kind_console) { return write_console(uva, len); }
    // 不再"表里没有也往控制台写"。0/1/2 现在有真表项，所以 `close(1)` 之后
    // `write(1, …)` 必须回 `-EBADF`（Linux 语义），而不是悄悄写到串口 ——
    // 那会让"关掉了还能写"变成一个假成功。
    return -9;                                                         // -EBADF
}

/**
 * @brief 通道读在"空 + 写端仍活着"时的墙钟上限（`time` CSR = 10 MHz）。
 *
 * @note 为什么是墙钟而不是"让出次数"：次数与真实时间不成比例（实测 20'000 次让出
 *       只够几毫秒，而 `sleep 1` 要 1 秒），于是慢生产者的数据会被上界当成 EOF 丢掉。
 *       30 秒是"比任何合法生产者都长、又不至于让测试挂死"的值；
 *       超时打日志并回 `-EAGAIN`（明确错误），不假装成 EOF。
 */
inline constexpr lib::u64 kChannel_read_wait_secs = 30;
inline constexpr lib::u64 kChannel_read_wait_ticks = kChannel_read_wait_secs * 10'000'000ull;

/**
 * @brief `read(2)` 的实现主体：按 fd 的后端分派到控制台 / 管道 / 目录 / 文件。
 *
 * @param[in] me 调用者 pid。
 * @param[in] fd 文件描述符；0/1/2 必须也是真表项，表里没有就是 `-EBADF`。
 * @param[in] uva 用户缓冲地址。
 * @param[in] len 请求读取的字节数。
 * @return 已读到的字节数（0 表示 EOF），或负 errno：
 *         `-EFAULT`、`-EBADF`、`-EISDIR`、`-EAGAIN`（管道等不到数据但写端还活着）、
 *         `-EIO`（通道读失败）。
 *
 * @note 控制台（fd 0）回 `0`（EOF）而不是 `-EBADF`：v1 没有输入源，而"fd 没打开"
 *       是一种非 Linux 语义，busybox 会因此走错分支。
 * @note `readv` 共用它，语义只有一份。
 */
/* 读方向的通道分支：先过 `Recv` 权利，再在"空但写端还活着"时按墙钟等待。 */
[[nodiscard]] lib::i64 read_channel(proc::Pid me, lib::u64 fd,
                                    const lib::Optional<proc::File_desc>& d,
                                    lib::u64 uva, lib::u64 len) noexcept
{
    lib::u8 buf[kChunk]{};
        if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                           static_cast<lib::u16>(ipc::Channel::R::Recv),
                                           lib::GAll.mask)) {
            return -9;
        }
        const lib::u64 n = (len < kChunk) ? len : kChunk;
        // 空且仍有活着的写端时等到有数据；写端全没了才是 EOF（POSIX）。
        //
        // 曾经这里是"最多让出 20'000 次，到上界就按 EOF 返回 0"，慢生产者的输出因此被
        // 静默丢掉（实测 `X=$(busybox sleep 1; echo abc)` 打出 `S4=[]`；系统调用层里写者
        // 延后 40'000 次让出就收不到数据）。0 是 EOF 的意思，用它表示"还没等到"
        // 就是把谎话说成流结束。
        //
        // 所以上界换成墙钟（30 秒），超时打一条日志并回 `-EAGAIN`（明确错误，不再回 0）。
        // 判据顺序不变：先探一次读，再判"写端已关"就立刻回 0（僵尸写端不算活写端，
        // 见 `channel_has_writer`），既不挂住也不误判。
        const lib::u64 deadline = arch::read_time() + kChannel_read_wait_ticks;
        for (;;) {
            const auto r = ipc::pipe_read(static_cast<lib::usize>(d.value().object), buf,
                                          static_cast<lib::usize>(n));
            if (!r.has_value()) { return -5; }
            if (r.value() > 0) {
                arch::copy_to_user(uva, buf, r.value());
                return static_cast<lib::i64>(r.value());
            }
            // 顺序要紧：先判写端是否已关，再判超时。反过来的话，写端刚关的那一瞬间
            // 会被当成超时而回 EAGAIN，读循环就永远收不到 EOF。
            if (!channel_has_writer(me, fd, d.value().object)) { return 0; }   // 真 EOF
            if (arch::read_time() >= deadline) {
                lib::kprintf("[m0] read: 通道读等待超时（写端仍活着、%u 秒无数据）⇒ -EAGAIN，"
                             "不当作 EOF（fd=%u ch=%u）\n",
                             static_cast<unsigned long>(kChannel_read_wait_secs),
                             static_cast<unsigned long>(fd),
                             static_cast<unsigned long>(d.value().object));
                return -11;                                                    // -EAGAIN
            }
            sched::yield();
        }
}

/* 读方向的文件分支：先过 `Read` 权利，再分块读并推进偏移。 */
[[nodiscard]] lib::i64 read_file(proc::Pid me, lib::u64 fd,
                                 const lib::Optional<proc::File_desc>& d,
                                 lib::u64 uva, lib::u64 len) noexcept
{
    lib::u8 buf[kChunk]{};
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Read),
                                       lib::GAll.mask)) {
        return -9;
    }
    // 偏移的真正宿主是打开文件描述（ofd）。`dup` 出来的 fd 与原来那个共享同一个
    // `ofd`，所以在任一边 `read`/`lseek` 都会移动另一个 fd 看到的偏移（POSIX）。
    // `ofd == 0` 时退回 fd 的私有偏移：那是 SCM_RIGHTS 传进来的 fd，
    // 或"ofd 表满"时的降级路径，两者都不共享偏移。
    const auto ofd = proc::ofd_get(me, d.value().ofd);
    const lib::u64 start = ofd.has_value() ? ofd.value().offset : d.value().offset;

    // 读循环与写循环同构：中途失败但已经读到东西就是短读，按 POSIX 返回累计值；
    // 一次都没读到才把 `-EIO` 透出去。`r == 0` 是 EOF，读循环在这里正常结束。
    lib::u64 done = 0;
    while (done < len) {
        const lib::u64 n = ((len - done) < kChunk) ? (len - done) : kChunk;
        const auto r = fs::read_at(d.value().object, start + done, buf,
                                   static_cast<lib::usize>(n));
        if (!r.has_value()) { return (done > 0) ? static_cast<lib::i64>(done) : -5; }
        if (r.value() == 0) { break; }                                 // EOF
        arch::copy_to_user(uva + done, buf, r.value());
        done += r.value();
        if (r.value() < n) { break; }
    }
    advance_offset(me, fd, d.value(), ofd, done);
    return static_cast<lib::i64>(done);
}

[[nodiscard]] lib::i64 fd_read(proc::Pid me, lib::u64 fd, lib::u64 uva, lib::u64 len) noexcept
{
    if (len == 0) { return 0; }
    if (!vm::user_ok(uva, len, true)) { return -14; }                  // -EFAULT

    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used) { return -9; }              // -EBADF（含 0/1/2 无表项）

    if (d.value().kind == 3) { return -21; }                           // -EISDIR
    // fd 0 是"控制台输入"，而 v1 没有输入源，所以回 `0`（EOF）。
    // 不能回 `-EBADF`：那会让 `read(0)` 变成"fd 没打开"这种非 Linux 语义，
    // 也是 busybox 的 `rm -r` 在没有 tty 时静默取默认答案的原因之一。
    if (d.value().kind == proc::Fd_kind_console) {
        return 0;
    }
    if (d.value().kind == 2) { return read_channel(me, fd, d, uva, len); }
    return read_file(me, fd, d, uva, len);
}

//  ---- 路径解析的小工具（只做字符串，不做授权）----
//
// 授权按目录能力判定，在各自的调用点（`openat`/`resolve_path`）里做；
// 这一组只负责把用户给的一串字节变成"一个规范化的绝对路径"，再拆成父目录与最后一段。

/**
 * @brief 把 `src` 规范化进 `dst`：去掉结尾的斜杠。
 *
 * @param[in]  src 输入路径。
 * @param[out] dst 输出缓冲。
 * @param[in]  cap `dst` 的容量。
 * @return 装得下返回 `true`；空串或超容量返回 `false`。
 *
 * @note 根路径 `/` 是例外，不被削成空串 —— 削掉之后它就变成一个非法路径了。
 *       父目录与文件名的比较全靠这个不变式（`/` 与 `/` 相等）。
 */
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

/**
 * @brief 把 `rel` 接到目录 `dir` 之后；`rel` 是绝对路径时直接规范化它。
 *
 * @param[in]  dir 起始目录（已规范化的绝对路径）。
 * @param[in]  rel 相对路径或绝对路径。
 * @param[out] dst 输出缓冲。
 * @param[in]  cap `dst` 的容量。
 * @return 装得下返回 `true`；超容量返回 `false`（调用点回 `-ENAMETOOLONG`）。
 *
 * @note 结果统一再走一次 `path_norm`（原地去尾斜杠），所以"`/d1/` + `f`"与
 *       "`/d1` + `f`"得到同一个路径 —— 否则同一份目录能力会因为写法的不同而分叉。
 */
[[nodiscard]] bool path_join(const char* dir, const char* rel, char* dst, lib::usize cap) noexcept
{
    if (rel[0] == '/') { return path_norm(rel, dst, cap); }

    lib::usize d = 0;
    while (dir[d] != 0) { ++d; }
    while (d > 1 && dir[d - 1] == '/') { --d; }

    lib::usize w = 0;
    // 起始目录是根时不要再写那个 `/`（否则得到 `//x`，与 `/x` 是两个字符串）。
    if (!(d == 1 && dir[0] == '/')) {
        for (lib::usize i = 0; i < d; ++i) { if (w + 1 >= cap) { return false; } dst[w++] = dir[i]; }
    }
    if (w + 1 >= cap) { return false; }
    dst[w++] = '/';
    for (lib::usize i = 0; rel[i] != 0; ++i) {
        if (w + 1 >= cap) { return false; }
        dst[w++] = rel[i];
    }
    dst[w] = 0;
    return path_norm(dst, dst, cap);
}

/**
 * @brief 拆出父目录与最后一段。
 *
 * @param[in]  abs   必须是规范化的绝对路径。
 * @param[out] parent 父目录。
 * @param[in]  pcap   `parent` 的容量。
 * @param[out] base  最后一段。
 * @param[in]  bcap   `base` 的容量。
 * @return 成功返回 `true`；不是绝对路径或缓冲不够返回 `false`。
 *
 * @note `/` 的父与最后一段都是它自己（这样"在根里创建/删除"不需要一条特例路径）。
 */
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

/**
 * @brief 目录路径对应的目录号。
 *
 * @param[in]  path 规范化的绝对目录路径。
 * @param[out] out  目录号（`fs::dir_path` 的枚举下标）。
 * @return 找到返回 `true`，否则 `false`（调用点回 `-ENOENT`）。
 *
 * @note 枚举口径必须与 `dir_path` 一致 —— 目录号是下标，
 *       对不上就会把 fd 指向另一个目录，而且看起来完全合法。
 */
[[nodiscard]] bool dir_id_of(const char* path, lib::u64* out) noexcept
{
    char d[fs::Cpio_max_name]{};
    for (lib::u64 k = 0; fs::dir_path(k, d, sizeof(d)); ++k) {
        if (str_eq(d, path)) { *out = k; return true; }
    }
    return false;
}

/**
 * @brief 取当前工作目录（`chdir` 落地的那个），写进调用者给的缓冲并返回它。
 *
 * @param[in]  me  进程 pid。
 * @param[out] out 调用者的缓冲。
 * @param[in]  cap `out` 的容量。
 * @return 永远是 `out` 本身（方便直接当参数用）。
 *
 * @post `out` 是一个以 NUL 结尾的绝对路径。
 * @note 有意不返回"指向 `Snapshot` 内部的指针"：`proc::get` 是按值返回的，
 *       那个临时量在本函数一返回就没了，指针会变成悬垂。
 * @note `noinline` 的第二个理由：它内部那份 `Optional<Snapshot>` 有近 1 KiB，
 *       内联进 `on_user_ecall` 会直接顶爆 `-Wframe-larger-than` 的帧上限。
 */
[[nodiscard, gnu::noinline]] const char* cwd_into(proc::Pid me, char* out,
                                                   lib::usize cap) noexcept
{
    out[0] = '/';
    out[1] = 0;
    (void)proc::get_cwd(me, out, cap);
    out[cap - 1] = 0;
    return out;
}

/**
 * @brief 一次路径解析的全部结果（解析 + 该有的权利）。
 *
 * @note 抽出它，是因为"从哪个目录开始解析"与"用谁的能力去授权"这两件事在
 *       打开、创建目录、删除、改名、改时间戳这几个入口里必须一字不差 ——
 *       各处各写一遍，迟早出现"能 open 但不能 mkdir"这类说不清的差。
 * @note 授权口径（目录能力的派生基线）：从根能力出发，在同一个目录里权利照原样；
 *       一旦跨进子目录（或者起点本身就是子目录，例如 `chdir` 之后的相对路径），
 *       拿到的只是派生的目录能力（`Lookup` + `Read`），在那里创建/改写会被拒。
 */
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

/**
 * @brief 解析 `dirfd` + `rel` 到父目录，并把父目录上那几项权利算出来。
 *
 * @param[in]  me    调用者 pid。
 * @param[in]  dirfd 起始目录（`AT_FDCWD` 或一个目录 fd）；`rel` 是绝对路径时被忽略。
 * @param[in]  rel   用户给的相对（或绝对）路径。
 * @param[out] out   解析结果与权利。
 * @return 成功返回 `true`；失败返回 `false`，此时 `out.err` 是负 errno。
 *
 * @pre  `rel` 已经在调用方那边从用户内存拷进内核（本函数不再读用户内存）。
 * @post 成功时 `out.full` 是规范化的绝对路径，`out.base` 是最后一段。
 */
[[nodiscard, gnu::noinline]] bool resolve_path(proc::Pid me, lib::u64 dirfd,
                                               const char* rel, Path_res& out) noexcept
{
    const auto snap = proc::get(me);

    /* ---- 1. 从哪里开始解析 ---- */
    char base_dir[fs::Cpio_max_name]{};
    lib::Slot_id dir_cap{};
    bool base_derived = false;
    if (dirfd == static_cast<lib::u64>(-100) || rel[0] == '/') {          // AT_FDCWD 或绝对路径
        base_dir[0] = '/'; base_dir[1] = 0;
        if (snap.has_value()) { dir_cap = snap.value().root_dir_cap; }
        // 相对路径从当前工作目录开始。它不在根上时按派生口径授权 ——
        // 与"直接写绝对路径 `/d1/f`"的判定必须一致，否则 `cd` 就成了一条提权路：
        // 先 `cd /d1`，再用裸文件名，就能绕开 `/d1/f` 上本该有的拒绝。
        if (rel[0] != '/') {
            char cbuf[fs::Cpio_max_name]{};
            const char* c = cwd_into(me, cbuf, sizeof(cbuf));
            if (!str_eq(c, "/")) {
                lib::usize k = 0;
                while (c[k] != 0 && k + 1 < sizeof(base_dir)) { base_dir[k] = c[k]; ++k; }
                base_dir[k] = 0;
                base_derived = true;
            }
        }
    } else {
        const auto d = proc::fd_get(me, dirfd);
        if (!d.has_value() || !d.value().used) { out.err = -9; return false; }     // -EBADF
        if (d.value().kind != proc::Fd_kind_dir) { out.err = -20; return false; }  // -ENOTDIR
        dir_cap = d.value().cap;
        if (!fs::dir_path(d.value().object, base_dir, sizeof(base_dir))) { out.err = -9; return false; }
    }

    if (!path_join(base_dir, rel, out.full, sizeof(out.full))) { out.err = -36; return false; }  // -ENAMETOOLONG
    if (!path_split(out.full, out.parent, sizeof(out.parent),
                    out.base, sizeof(out.base))) { out.err = -36; return false; }
    if (!fs::is_dir(out.parent)) { out.err = -2; return false; }                   // -ENOENT

    //  ---- 2. 用父目录的能力去授权 ----
    // 为什么是父目录而不是目标：创建/删除/改名改的都是"目录里的一项"，
    // 所以权利落在父目录上。目标本身只被读（`lookup`）。
    auto& sp = proc::space_of(me);
    const auto may_on = [&sp](lib::Slot_id c, fs::Dir_obj::R r) {
        return sp.usable_raw(c, cap::Kind::Dir, static_cast<lib::u16>(r), lib::GAll.mask);
    };
    const bool same_dir    = str_eq(out.parent, base_dir);
    const bool parent_root = str_eq(out.parent, "/");
    lib::Slot_id parent_cap = dir_cap;
    bool derived = base_derived;
    // 父目录与起点不同，说明路径跨了一层。跨层之后只剩派生能力（`Lookup`+`Read`），
    // 所以下面那些需要写权利的动作一律被否掉 —— 这就是"读子目录里的文件可以、
    // 在子目录里创建或改写不可以"的落点。唯一的例外是"父目录是根、起点也没走偏"：
    // 那时父目录就是根能力本身，权利照原样。
    if (!same_dir) {
        if (parent_root && snap.has_value() && !base_derived) {
            parent_cap = snap.value().root_dir_cap;
        } else {
            derived = true;
        }
    }
    out.parent_cap = parent_cap;
    out.lookup = may_on(parent_cap, fs::Dir_obj::R::Lookup);
    out.write  = !derived && may_on(parent_cap, fs::Dir_obj::R::Write);
    out.create = !derived && may_on(parent_cap, fs::Dir_obj::R::Create);
    out.unlink = !derived && may_on(parent_cap, fs::Dir_obj::R::Unlink);
    out.rn_src = !derived && may_on(parent_cap, fs::Dir_obj::R::RenameSource);
    out.rn_tgt = !derived && may_on(parent_cap, fs::Dir_obj::R::RenameTarget);
    return true;
}

/**
 * @brief 铸造一个能力并把它装进一个最小可用的 fd（下标从 3 起）。
 *
 * @note 模板参数 `T` 是能力对象的类型（`fs::File_obj` / `fs::Dir_obj` 等）。
 * @note 模板参数 `S` 是铸造时的权利上界（编译期常量，见能力模型的 `Cap` 形态）。
 * @param[in] me          进程 pid。
 * @param[in] kind        fd 的后端种类（文件 / 目录 / 通道）。
 * @param[in] object      后端对象标识（文件条目号 / 目录号 / 通道号）。
 * @param[in] cloexec     初始的 `FD_CLOEXEC` 位。
 * @param[in] init_offset 初始偏移（`O_APPEND` 时是文件当前大小）。
 * @param[in] use_ofd     为真时同时分配打开文件描述（`dup` 之后偏移才按 POSIX 共享）。
 * @return 新的 fd（0/1/2 之外的最小可用值）；失败返回 `0`。
 *
 * @post 失败时什么都不留下：能力表的槽位在任一后续步骤失败时都归还，
 *       否则反复失败的 `openat` 会把能力表耗光（那就是一条能把进程表拖死的泄漏）。
 * @note 0/1/2 有意留给标准流：`dup3` 之外没有任何路径自动占用它们，
 *       所以"重定向到 fd 1"永远是显式动作。
 */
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

/**
 * @brief 这个 `File_desc` 有没有后端能力？
 *
 * @param[in] d 要查的 fd 表项。
 * @return 文件/通道/目录返回 `true`；控制台返回 `false`。
 *
 * @warning 控制台由内核自带，不是能力空间里的槽位。凡是 `release`/`duplicate_slot`/
 *          `usable_raw` 之前都必须先问这一句，否则会拿空的 `Slot_id{0,0}` 去动能力表的
 *          第 0 号槽位 —— 那是一个真实存在的槽位，动它就是在破坏别人持有的能力。
 */
[[nodiscard]] bool fd_has_cap(proc::File_desc const& d) noexcept
{
    return d.kind == proc::Fd_kind_file || d.kind == proc::Fd_kind_channel
        || d.kind == proc::Fd_kind_dir;
}

/**
 * @brief 关闭一个 fd 的统一收尾：能力、通道引用计数、打开文件描述（ofd）三件事。
 *
 * @param[in] me 进程 pid。
 * @param[in] fd 要关闭的 fd（表里没有就什么都不做）。
 *
 * @post fd 表项被清成"没用"（`used = false`），三样引用各减一，最后一个是引用者的
 *       资源被回收。
 * @note `close`、`dup3` 覆盖目标、`execve` 的 `FD_CLOEXEC` 三处共用它。
 *       只做前两件（漏掉 ofd）会导致反复覆盖耗光 `Max_ofds=32`，
 *       并让 `dup` 静默失去 POSIX 的共享偏移语义。
 */
void close_fd(proc::Pid me, lib::u64 fd) noexcept
{
    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used) { return; }
    if (fd_has_cap(d.value())) { (void)proc::space_of(me).release(d.value().cap); }

    /* 若是管道/套接字端，且没有别的 fd 还指着同一个通道，就回收通道。 */
    if (d.value().kind == proc::Fd_kind_channel) {
        const lib::u64 ch = d.value().object;
        // 引用计数必须跨进程看：管道的两端常常分处两个进程（shell 的管道就是这样），
        // 只看本进程的 fd 表会在 shell 关掉自己那一份时把整条通道回收掉，
        // 另一端的 read/write 随即拿到 EIO —— 表现为"管道偶尔断在中间"。
        bool still = false;
        for (lib::u64 p = 1; p <= proc::Max_procs && !still; ++p) {
            const auto pid = static_cast<proc::Pid>(p);
            for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
                if (pid == me && k == fd) { continue; }
                const auto x = proc::fd_get(pid, k);
                if (x.has_value() && x.value().used && x.value().kind == proc::Fd_kind_channel &&
                    x.value().object == ch) { still = true; break; }
            }
        }
        if (!still) { ipc::release(static_cast<lib::usize>(ch)); }
    }
    // 打开文件描述：只在最后一个引用者消失时才回收。
    // 早了会让 `dup` 出来的另一个 fd 失去共享偏移；晚了就是泄漏槽位。
    if (d.value().ofd != 0) {
        bool still = false;
        for (lib::u64 k = 0; k < proc::Max_fds && !still; ++k) {
            if (k == fd) { continue; }
            const auto x = proc::fd_get(me, k);
            if (x.has_value() && x.value().used && x.value().ofd == d.value().ofd) { still = true; }
        }
        if (!still) { proc::ofd_set(me, d.value().ofd, proc::Ofd{}); }
    }
    proc::fd_set(me, fd, proc::File_desc{});          // used = false
}

/**
 * @brief `execve` 兑现 `FD_CLOEXEC`（POSIX）。
 *
 * @param[in] me 进程 pid。
 *
 * @warning 只在 `exec_into` 成功之后调用 —— 失败的 `execve` 不能关掉任何 fd
 *          （Linux 也是这么定义的）。调用顺序错了，一次失败的 exec 就会把
 *          调用者的 fd 全带走。
 */
void close_cloexec_fds(proc::Pid me) noexcept
{
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && d.value().used && d.value().cloexec) { close_fd(me, k); }
    }
}

/**
 * @brief 把一个进程的 fd 全部收掉（`exit` 与 `reap` 共用）。
 *
 * @param[in] me 进程 pid。
 *
 * @note 作用不只是"释放 fd 槽位"：通道的回收只挂在 `close` 这一条路径上，
 *       而退出/被杀的进程不会再自己 `close`。少了这一步，一个持有管道端的子进程
 *       死掉就等于永久吃掉一个通道槽位 —— 通道的引用查询看的是 fd 表，
 *       不看进程是否还活着（那处查询旧名叫 `channel_others_refer`，就是现在的
 *       `channel_has_writer`；见它里面"僵尸写端不算活写端"的口径）。
 */
void release_all_fds(proc::Pid me) noexcept
{
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && d.value().used) { close_fd(me, k); }
    }
}

/**
 * @brief 找一个最小可用的 fd（从 `from` 起）。
 *
 * @param[in] me   进程 pid。
 * @param[in] from 起始下标（`dup` 传 3，`F_DUPFD` 传调用者给的下界）。
 * @return 可用的 fd；没有空位返回 `0`。
 *
 * @note "最小可用"是 POSIX 的可判别要求（`dup` 的返回值必须是当前最小空闲 fd），
 *       也是 shell 保存/恢复 fd 时能对上号的前提。
 */
[[nodiscard]] lib::u64 alloc_fd(proc::Pid me, lib::u64 from) noexcept
{
    for (lib::u64 k = from; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (!d.has_value() || !d.value().used) { return k; }
    }
    return 0;
}

/**
 * @brief 填一份 `struct stat`（asm-generic/riscv64 的布局），`fstat` 与 `newfstatat` 共用。
 *
 * @param[out] st        128 字节的输出缓冲（用户内存的内核侧镜像）。
 * @param[in]  ino       对象标识。
 * @param[in]  mode      类型与权限位。
 * @param[in]  nlink     链接数。
 * @param[in]  size      大小。
 * @param[in]  mtime_sec 修改时间（秒）。
 *
 * @note 偏移依据（不许改）：dev@0 ino@8 mode@16 nlink@20 uid@24 gid@28 rdev@32
 *       pad@40 size@48 blksize@56 pad2@60 blocks@64
 *       atime@72 mtime@88 ctime@104。
 * @note 先把整块清零：未填的字段必须是 0 而不是上一批用户内存的残值 ——
 *       那些字节会直接回给用户态。
 */
void fill_stat(lib::u8* st, lib::u64 ino, lib::u32 mode, lib::u64 nlink,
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

constinit bool     g_exited = false;
constinit lib::u64 g_exit_code = 0;

//  用户指针校验的历史口径（保留结论，防止回退）：
// 早期版本的 `user_range_ok(uva,len)` 只查"数值在用户窗口内"，
// 于是 `read(fd, 0x4000_0000 以外的未映射地址, n)` 直接把内核写坏（U=0 的内核页
// 本来就允许 S 模式访问，`SUM` 拦不住它）。
// 现在一律走 `vm::user_ok(uva,len,write)`：逐页查叶 PTE，要求 U=1，
// 写访问还要求可写。不要在任何新代码里退回窗口范围检查。

//  ================= 目录面 / 页权限 / 线程信号的实现 =================
//
// 这几条没有内联进 `on_user_ecall` 的 `switch` —— 它们的局部量各有一个
// `Path_res`（三个 256 字节的路径缓冲），内联之后那一个函数的栈帧直接越过
// `-Wframe-larger-than=4096`（实测 4784 B）。`switch` 的分支共享同一帧，
// 所以"帧最大"由最大的那个分支决定；把它拆出来是唯一不靠调大限制的解法。

[[nodiscard, gnu::noinline]] lib::i64 do_chdir(lib::u64 uptr) noexcept
{
    char rel[fs::Cpio_max_name]{};
    if (!read_user_cstr_checked(uptr, rel, sizeof(rel))) { return -14; }      // -EFAULT
    const auto me = proc::current();

    char cbuf[fs::Cpio_max_name]{};
    char full[fs::Cpio_max_name]{};
    if (!path_join(cwd_into(me, cbuf, sizeof(cbuf)), rel, full, sizeof(full))) {
        return -36;                                                          // -ENAMETOOLONG
    }
    if (!fs::is_dir(full)) {
        //  区分"不存在"与"存在但不是目录"：POSIX 里这是两个 errno，
        // 而 `cd` 的失败路径正是拿它判别的。
        return (fs::archive_has(full) || fs::overlay_lookup(full, nullptr)) ? -20 : -2;
    }
    /* 授权：`cd` 是读操作，目标在根之下时需要的只是 `Lookup`。 */
    const bool at_root = str_eq(full, "/");
    const bool ok = at_root
        || proc::space_of(me).usable_raw(proc::root_dir_cap_of(me), cap::Kind::Dir,
                                         static_cast<lib::u16>(fs::Dir_obj::R::Lookup),
                                         lib::GAll.mask);
    if (!ok) { return -13; }                                                 // -EACCES
    proc::set_cwd(me, full);
    lib::kprintf("[m0] chdir: pid=%u -> %s\n", static_cast<unsigned long>(me), full);
    return 0;
}

[[nodiscard, gnu::noinline]] lib::i64 do_mkdirat(lib::u64 dirfd, lib::u64 uptr, lib::u64 mode) noexcept
{
    char rel[fs::Cpio_max_name]{};
    if (!read_user_cstr_checked(uptr, rel, sizeof(rel))) { return -14; }
    Path_res pr{};
    if (!resolve_path(proc::current(), dirfd, rel, pr)) { return pr.err; }

    const bool exists = str_eq(pr.full, "/") || fs::is_dir(pr.full)
                        || fs::archive_has(pr.full) || fs::overlay_lookup(pr.full, nullptr);
    if (exists) {
        lib::kprintf("[m0] mkdirat: %s 已存在 ⇒ -EEXIST(-17)\n", pr.full);
        return -17;
    }
    if (!pr.create) { return -13; }                                          // -EACCES
    const auto now = static_cast<lib::u32>(arch::read_time() / 10'000'000ull);
    const auto made = fs::overlay_mkdir(pr.full, static_cast<lib::u32>(mode), now);
    if (!made.has_value()) {
        const lib::i64 code = (made.error() == fs::Fs_err::No_space) ? -28 : -5;   // -ENOSPC
        lib::kprintf("[m0] mkdirat: %s 失败 err=%u ⇒ %d\n", pr.full,
                     static_cast<unsigned long>(static_cast<unsigned>(made.error())),
                     static_cast<long>(code));
        return code;
    }
    return 0;
}

[[nodiscard, gnu::noinline]] lib::i64 do_unlinkat(lib::u64 dirfd, lib::u64 uptr, lib::u64 flags) noexcept
{
    char rel[fs::Cpio_max_name]{};
    if (!read_user_cstr_checked(uptr, rel, sizeof(rel))) { return -14; }
    if (flags != 0) {
        lib::kprintf("[m0] unlinkat: flags=0x%x 未支持（AT_REMOVEDIR=0x200）⇒ -EINVAL(-22)\n",
                     static_cast<unsigned long>(flags));
        return -22;
    }
    Path_res pr{};
    if (!resolve_path(proc::current(), dirfd, rel, pr)) { return pr.err; }

    if (str_eq(pr.full, "/") || fs::is_dir(pr.full)) { return -21; }          // -EISDIR
    const auto ov = fs::overlay_open(pr.full);
    if (!ov.has_value()) {
        /* 归档条目删不掉：它在内核镜像里，改它就是改代码段。 */
        if (fs::archive_has(pr.full)) {
            lib::kprintf("[m0] unlinkat: %s 在只读归档里 ⇒ -EROFS(-30)\n", pr.full);
            return -30;
        }
        lib::kprintf("[m0] unlinkat: %s 不存在 ⇒ -ENOENT(-2)\n", pr.full);
        return -2;
    }
    if (!pr.unlink) {
        lib::kprintf("[m0] unlinkat: %s 缺 Dir::Unlink ⇒ -EACCES(-13)\n", pr.full);
        return -13;
    }
    const auto del = fs::overlay_unlink(pr.full);
    if (!del.has_value()) { return -39; }                                    // -ENOTEMPTY
    return 0;
}

/* renameat2 的前置校验：同目录 / 源不是目录 / 源在覆盖层里 / 权限 / 目标不是目录 / 目标不在归档。
 * 抽出来是把 43 行的 do_renameat2 降下来，顺序与判断一字不改。0 = 通过。 */
[[nodiscard]] static lib::i64 rename_check_pair(const Path_res& po, const Path_res& pn) noexcept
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
    return 0;
}

[[nodiscard, gnu::noinline]] lib::i64 do_renameat2(lib::u64 oldfd, lib::u64 oldp, lib::u64 newfd,
                                    lib::u64 newp, lib::u64 flags) noexcept
{
    char rold[fs::Cpio_max_name]{};
    char rnew[fs::Cpio_max_name]{};
    if (!read_user_cstr_checked(oldp, rold, sizeof(rold)) ||
        !read_user_cstr_checked(newp, rnew, sizeof(rnew))) {
        return -14;
    }
    if (flags != 0) {
        lib::kprintf("[m0] renameat2: flags=0x%x 未支持 ⇒ -EINVAL(-22)\n",
                     static_cast<unsigned long>(flags));
        return -22;
    }
    const auto me = proc::current();
    Path_res po{}, pn{};
    if (!resolve_path(me, oldfd, rold, po)) { return po.err; }
    if (!resolve_path(me, newfd, rnew, pn)) { return pn.err; }

    if (const lib::i64 pre = rename_check_pair(po, pn); pre != 0) { return pre; }
    const auto mv = fs::overlay_rename(po.full, pn.full);
    if (!mv.has_value()) {
        const lib::i64 code = (mv.error() == fs::Fs_err::Exists) ? -17 : -5;
        lib::kprintf("[m0] renameat2: %s -> %s 失败 err=%u ⇒ %d\n", po.full, pn.full,
                     static_cast<unsigned long>(static_cast<unsigned>(mv.error())),
                     static_cast<long>(code));
        return code;
    }
    lib::kprintf("[m0] renameat2: %s -> %s OK\n", po.full, pn.full);
    return 0;
}

//  `ppoll(fds, nfds, tmo_p, sigmask, sigsetsize)` 的 v1 最小实现。
//
// 只做一件被实测需要的事：报告每个 fd 当前的可读/可写状态（零超时的用法）。
// busybox 在管道循环里用零超时的 `ppoll` 判"这几个 fd 现在能不能读"，
// 而 B3-3 的 `echo x | while read l` 正落在那条路径上（实测它报 `ENOSYS nr=73`）。
//
// 已知偏离（如实登记，不假装支持）：不阻塞、超时被忽略。真正要睡就走
// `nanosleep`；v1 没有等待队列，假装阻塞只会在别处变成挂死。
/* 单个 pollfd 的 revents。抽出来是为了把 do_ppoll 的嵌套降下来，逻辑一字不改。
 * 控制台 / 文件 / 目录：v1 没有等待队列，如实报"随时可读可写"（不是猜：这三类在我们的
 * 实现里确实不会阻塞）。写端全关也算"可读"（`read` 立刻回 0 = EOF），顺带报 `POLLHUP`。 */
[[nodiscard]] static lib::u16 ppoll_revents(proc::Pid me, lib::i32 raw_fd, lib::u16 want) noexcept
{
    constexpr lib::u16 kPollin = 0x1, kPollout = 0x4, kPollhup = 0x10;
    if (raw_fd < 0) { return 0; }
    const auto d = proc::fd_get(me, static_cast<lib::u64>(raw_fd));
    if (!d.has_value() || !d.value().used || d.value().kind != proc::Fd_kind_channel) {
        //  want 为 0 时这个掩码自然也是 0，与原来的 `else if (want != 0)` 等价。
        return static_cast<lib::u16>(want & (kPollin | kPollout));
    }
    lib::u16 rev = 0;
    if ((want & kPollin) != 0) {
        rev |= kPollin;
        if (!channel_has_writer(me, static_cast<lib::u64>(raw_fd), d.value().object)) {
            rev |= kPollhup;
        }
    }
    if ((want & kPollout) != 0) { rev |= kPollout; }
    return rev;
}

[[nodiscard, gnu::noinline]] lib::i64 do_ppoll(lib::u64 ufds, lib::u64 nfds) noexcept
{
    if (nfds > 16) { return -22; }                                       // -EINVAL
    const auto me = proc::current();
    lib::u64 ready = 0;
    for (lib::u64 i = 0; i < nfds; ++i) {
        if (!vm::user_ok(ufds + i * 8, 8, true)) { return -14; }         // -EFAULT
        lib::u8 pb[8]{};
        arch::copy_from_user(pb, ufds + i * 8, sizeof(pb));
        const auto raw_fd = static_cast<lib::i32>(rd_le32(pb));
        const lib::u16 want = rd_le16(pb + 4);
        const lib::u16 rev = ppoll_revents(me, raw_fd, want);
        wr_le16(pb + 6, rev);
        arch::copy_to_user(ufds + i * 8, pb, sizeof(pb));
        if (rev != 0) { ++ready; }
    }
    return static_cast<lib::i64>(ready);
}

//  `brk`/`mmap`/`munmap` 必须改进程自己那份地址空间。
//
// 旧实现走 `vm::user_brk/user_mmap/user_munmap` —— 那三个入口改的是 `vm` 模块内部
// 持有的一份拷贝（`g_user`），进程记录里的 `as` 从不更新。后果不是慢而是错：
// `fork` 复制的是进程记录里的 `as.mmap_top`（= 0），于是子进程的第一次 `mmap`
// 又落到 `USER_MMAP_BASE`，撞上从父进程复制来的那一页  `Already_mapped`。
// 实测症状就是"父进程 mmap 成功、子进程 mmap 失败"（本轮 的 mprotect 判据踩到）。
[[nodiscard, gnu::noinline]] lib::i64 do_brk(lib::u64 new_brk) noexcept
{
    const auto me = proc::current();
    auto snap = proc::get(me);
    if (!snap.has_value()) { return -12; }
    auto ns = snap.value();
    const auto r = vm::brk_set(ns.as, new_brk);
    if (!r.has_value()) {
        lib::kprintf("[m0] brk(0x%x) 失败 err=%u ⇒ 断点保持原值 0x%x\n",
                     static_cast<unsigned long>(new_brk),
                     static_cast<unsigned long>(static_cast<unsigned>(r.error())),
                     static_cast<unsigned long>(ns.as.brk));
        return static_cast<lib::i64>(ns.as.brk == 0 ? vm::USER_HEAP_BASE : ns.as.brk);
    }
    proc::update(me, ns);
    return static_cast<lib::i64>(r.value());
}

[[nodiscard, gnu::noinline]] lib::i64 do_mmap(lib::u64 len) noexcept
{
    const auto me = proc::current();
    auto snap = proc::get(me);
    if (!snap.has_value()) { return -12; }
    auto ns = snap.value();
    const auto r = vm::mmap_anon(ns.as, len);
    if (!r.has_value()) { return -12; }
    proc::update(me, ns);
    return static_cast<lib::i64>(r.value());
}

[[nodiscard, gnu::noinline]] lib::i64 do_munmap(lib::u64 va, lib::u64 len) noexcept
{
    const auto me = proc::current();
    auto snap = proc::get(me);
    if (!snap.has_value()) { return -22; }
    auto ns = snap.value();
    const auto r = vm::munmap_anon(ns.as, va, len);
    if (!r.has_value()) { return -22; }
    proc::update(me, ns);
    return 0;
}

[[nodiscard, gnu::noinline]] lib::i64 do_mprotect(lib::u64 addr, lib::u64 len, lib::u64 prot) noexcept
{
    if (addr % vm::PAGE_SIZE != 0) { return -22; }                           // -EINVAL
    if (prot == 0 || (prot & ~7ull) != 0) { return -22; }
    if (len == 0) { return -22; }
    /* RISC-V 没有"只写"的页：W 而无 R 是非法组合（与 `map` 同一条判定）。 */
    if ((prot & 2) != 0 && (prot & 1) == 0) { return -22; }
    auto snap = proc::get(proc::current());
    if (!snap.has_value()) { return -3; }
    const auto plen = (len + vm::PAGE_SIZE - 1) & ~(vm::PAGE_SIZE - 1);
    const auto r = vm::protect(snap.value().as, addr, plen,
                               vm::Map_flags{ (prot & 1) != 0, (prot & 2) != 0,
                                              (prot & 4) != 0, true });
    if (!r.has_value()) {
        /* 段里有一页没有映射  Linux 也回 ENOMEM（不是 EFAULT）。 */
        const lib::i64 code = (r.error() == vm::Map_err::Not_mapped) ? -12 : -22;
        lib::kprintf("[m0] mprotect: 0x%x len=0x%x prot=0x%x 失败 err=%u ⇒ %d\n",
                     static_cast<unsigned long>(addr), static_cast<unsigned long>(plen),
                     static_cast<unsigned long>(prot),
                     static_cast<unsigned long>(static_cast<unsigned>(r.error())),
                     static_cast<long>(code));
        return code;
    }
    return 0;
}

[[nodiscard, gnu::noinline]] lib::i64 do_tkill(lib::u64 a0, lib::u64 a1) noexcept
{
    //  musl 的 `raise()` 走的就是它（从 TCB 读 tid）。授权与 `kill` 同一套：
    // 先取"自己那份 `Cap<Process,Signal>`"，再过运行期检查。
    const auto me = proc::current();
    const auto tid = static_cast<proc::Pid>(a0);
    const auto sig = static_cast<lib::u32>(a1);
    if (sig == 0 || sig >= proc::Nsig) { return -22; }                       // -EINVAL
    if (tid == 0 || tid > proc::Max_procs) { return -3; }                    // -ESRCH
    lib::Slot_id cap{};
    if (tid == me) {
        const auto c = proc::self_signal_cap(me);
        if (!c.has_value()) { return -3; }
        cap = c.value();
    } else {
        if (proc::find_child(me, tid) == proc::No_pid) { return -3; }
        const auto c = proc::signal_cap_for_child(me, tid);
        if (!c.has_value()) { return -3; }
        cap = c.value();
    }
    if (!proc::space_of(me).usable_raw(cap, cap::Kind::Process,
                                       static_cast<lib::u16>(proc::Process_obj::R::Signal),
                                       lib::GAll.mask)) {
        return -1;                                                           // -EPERM
    }
    if (!proc::raise_signal(tid, sig)) { return -3; }
    return 0;
}

} // namespace

/* @brief `read` 的 case 体（从 `on_user_ecall` 搬出；B 批次 1 的第一个）。
 * 搬运规则：只改形状 —— `f.x[10] = X; break;` 变成 `return X;`，
 * 判断、errno、顺序、日志文本一字未动。
 * a0 = fd、a1 = buf、a2 = count；分块流式与整段用户范围校验都在 `fd_read` 里。 */
[[nodiscard]] static lib::i64 do_read(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    return static_cast<lib::i64>(fd_read(proc::current(), a0, a1, a2));
}

/* @brief `write` 的 case 体（同上）。a0 = fd、a1 = buf、a2 = count。
 * 分块流式（不再有"256 字节上限就回 EFAULT"的语义错误），
 * 并且先做整段 `vm::user_ok` 校验；细节全在 `fd_write` 里。 */
[[nodiscard]] static lib::i64 do_write(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    return static_cast<lib::i64>(fd_write(proc::current(), a0, a1, a2));
}

/* @brief `close` 的 case 体。a0 = fd。
 * @return 0，或 -9（-EBADF）。
 * @note 0/1/2 也是合法 fd：重定向靠 `dup3` 把文件/管道接上去，接上去之后当然要能 `close`；
 *       无条件拒绝 a0 < 3 会让"重定向过 fd 1"变成关不掉的状态（验收程序实测踩到过）。
 * @note 等价性：本 case 原有 2 个 break，都在 switch 级（没有循环、没有内层 switch），
 *       逐一改成 return；判断、errno、顺序、日志一字未动。
 */
[[nodiscard]] static lib::i64 do_close(lib::u64 a0) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) {
        return static_cast<lib::i64>(-9);                            // -EBADF
    }
    close_fd(me, a0);            // 能力 + 通道引用计数 + ofd（三件事在同一处）
    return 0;
}

/* @brief `dup` 的 case 体。a0 = 旧 fd。
 * @return 新 fd，或 -9（-EBADF）/-24（-EMFILE）。
 * @note 等价性：本 case 原有 4 个 break，都在 switch 级（第 3 个虽嵌在 if 里，
 *       但那个 if 不是循环也不是 switch），逐一改成 return；其余一字未动。
 */
[[nodiscard]] static lib::i64 do_dup(lib::u64 a0) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    const lib::u64 nfd = alloc_fd(me, 3);
    if (nfd == 0) { return static_cast<lib::i64>(-24); }        // -EMFILE
    auto nd = d.value();
    if (fd_has_cap(d.value())) {              // G2：控制台没有能力可复制
        const auto copy = proc::space_of(me).duplicate_slot(d.value().cap);
        if (!copy.has_value()) { return static_cast<lib::i64>(-24); }
        nd.cap = copy.value();
    }
    nd.cloexec = false;                       // `dup` 恒清 CLOEXEC（POSIX）
    proc::fd_set(me, nfd, nd);
    return static_cast<lib::i64>(nfd);
}

/* @brief `dup3` 的 case 体。a0 = 旧 fd、a1 = 新 fd、a2 = flags。
 * @return 成功返回 a1，或 -9（-EBADF）/-22（-EINVAL）/-24（-EMFILE）。
 * @note 等价性：本 case 原有 6 个 break，都在 switch 级（第 5 个嵌在 if 里，
 *       但不是循环也不是 switch），逐一改成 return；其余一字未动。
 */
[[nodiscard]] static lib::i64 do_dup3(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    const auto me = proc::current();
    if ((a2 & ~0x8'0000ull) != 0) { return static_cast<lib::i64>(-22); }   // -EINVAL
    if (a0 == a1) { return static_cast<lib::i64>(-22); }                    // -EINVAL
    if (a1 >= proc::Max_fds) { return static_cast<lib::i64>(-9); }          // -EBADF
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }

    //  先把新描述符准备好，成功之后才动目标：Linux 的 dup2/dup3 在失败时
    // 不改变 newfd（do_dup2 直到最后一步才 fd_install）。先把目标关掉会让一次
    // 失败的 dup3(x, 1) 静默丢掉 fd 1。
    // @see docs/v1/子代理-t15-修复说明.md
    auto nd = d.value();
    if (fd_has_cap(d.value())) {              // 控制台没有能力可复制
        const auto copy = proc::space_of(me).duplicate_slot(d.value().cap);
        if (!copy.has_value()) { return static_cast<lib::i64>(-24); }       // -EMFILE
        nd.cap = copy.value();
    }
    nd.cloexec = (a2 & 0x8'0000ull) != 0;

    //  目标已被占用时，用与 close 完全同一条收尾路径释放被覆盖者：
    // 能力、通道引用计数、以及打开文件描述（ofd）。
    close_fd(me, a1);
    proc::fd_set(me, a1, nd);
    return static_cast<lib::i64>(a1);
}

/* @brief `writev` 的 case 体。a0 = fd、a1 = iov 数组、a2 = iovcnt。
 * @return 累计写入字节数，或 -22（-EINVAL，iovcnt 过大）/-14（-EFAULT）。
 * @note 等价性：本 case 原有 5 个 break —— ① a2 > 8 的提前退出（switch 级 => return）；
 *       ②③④ 都在 for 循环里（循环 break，原样保留）；⑤ 收尾（switch 级 => return）。
 *       判断、errno、顺序、日志一字未动。
 */
[[nodiscard]] static lib::i64 do_writev(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    /* writev(fd, iov, iovcnt) —— 逐项写，返回累计字节数（POSIX 允许短写） */
    const auto me = proc::current();
    if (a2 > 8) { return static_cast<lib::i64>(-22); }              // -EINVAL
    lib::i64 total = 0;
    for (lib::u64 i = 0; i < a2; ++i) {
        if (!vm::user_ok(a1 + i * 16, 16, false)) { total = -14; break; }
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, a1 + i * 16, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 len  = rd_le64(iov + 8);
        const lib::i64 r = fd_write(me, a0, base, len);
        if (r < 0) { total = (total > 0) ? total : r; break; }
        total += r;
        if (r < static_cast<lib::i64>(len)) { break; }                   // 短写
    }
    return total;
}

/* @brief `readv` 的 case 体。a0 = fd、a1 = iov 数组、a2 = iovcnt。
 * @return 累计读出字节数，或 -22（-EINVAL）/-14（-EFAULT）。
 * @note 等价性：同 `do_writev` —— 1 个 switch 级（a2 > 8）与 1 个收尾改成 return，
 *       循环里的 3 个 break 原样保留；其余一字未动。
 */
[[nodiscard]] static lib::i64 do_readv(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    const auto me = proc::current();
    if (a2 > 8) { return static_cast<lib::i64>(-22); }
    lib::i64 total = 0;
    for (lib::u64 i = 0; i < a2; ++i) {
        if (!vm::user_ok(a1 + i * 16, 16, false)) { total = -14; break; }
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, a1 + i * 16, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 len  = rd_le64(iov + 8);
        const lib::i64 r = fd_read(me, a0, base, len);
        if (r < 0) { total = (total > 0) ? total : r; break; }
        total += r;
        if (r < static_cast<lib::i64>(len)) { break; }                   // 短读/EOF
    }
    return total;
}

/* @brief `fcntl` 的 case 体。a0 = fd、a1 = cmd、a2 = arg。
 * @return 0 或新 fd，或 -9（-EBADF）/-22（-EINVAL）/-24（-EMFILE）。
 * @note 等价性：原有 10 个 break。内层 `switch (a1)` 的每个分支都先写 `f.x[10]` 再
 *       break，而内层 break 之后只剩外层那个 `break;`（不写 f.x[10]）—— 所以把它们
 *       逐一改成 return 是等价的。`case 0:` 落到 `case 1030:` 的结构原样保留。
 */
/* F_DUPFD / F_DUPFD_CLOEXEC：分配最小可用 fd（≥ from）、复制能力槽、置 CLOEXEC。
 * 抽出来是因为它是 fcntl 里最大的一块，且与其余命令无关（只共享已查到的 fd 表项）。 */
[[nodiscard]] static lib::i64 fcntl_dup_fd(proc::Pid me, proc::File_desc d, bool want_cloexec,
                                           lib::u64 from) noexcept
{
    const lib::u64 nfd = alloc_fd(me, from);
    if (nfd == 0) { return static_cast<lib::i64>(-24); }        // -EMFILE
    auto nd = d;
    if (fd_has_cap(d)) {                                        // 控制台没有能力可复制
        const auto copy = proc::space_of(me).duplicate_slot(d.cap);
        if (!copy.has_value()) { return static_cast<lib::i64>(-24); }
        nd.cap = copy.value();
    }
    nd.cloexec = want_cloexec;
    proc::fd_set(me, nfd, nd);
    return static_cast<lib::i64>(nfd);
}

/* 未实现的 fcntl 命令：日志里必须可见（静默的 EINVAL 会让「busybox 到底要什么」无从读起）。 */
[[nodiscard]] static lib::i64 fcntl_unsupported(lib::u64 fd, lib::u64 cmd) noexcept
{
    lib::kprintf("[m0] fcntl: fd=%u cmd=0x%x -> EINVAL\n",
                 static_cast<unsigned>(fd), static_cast<unsigned>(cmd));
    return static_cast<lib::i64>(-22);      // -EINVAL
}

/* @brief `fcntl` 的 case 体。a0 = fd、a1 = cmd、a2 = arg。
 * @return 0 或新 fd，或 -9（-EBADF）/-22（-EINVAL）/-24（-EMFILE）。
 * @note 等价性：原有 10 个 break。内层 `switch (a1)` 的每个分支都先写 `f.x[10]` 再
 *       break，而内层 break 之后只剩外层那个 `break;`（不写 f.x[10]）—— 所以把它们
 *       逐一改成 return 是等价的。`case 0:` 落到 `case 1030:` 的结构原样保留。
 */
[[nodiscard]] static lib::i64 do_fcntl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    //  fcntl(fd, cmd, arg) —— v1 只做与 fd 生命周期有关的那几条（busybox 实测调用 23 次）：
    // F_DUPFD(0) / F_GETFD(1) / F_SETFD(2) / F_GETFL(3) / F_SETFL(4)；
    // 其余（F_GETLK/F_SETLK/F_SETLKW/F_GETOWN…）则 `-EINVAL`，不假装支持锁。
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    switch (a1) {
    case 0:                                     // F_DUPFD：最小可用 fd ≥ arg
    case 1030:                                  // F_DUPFD_CLOEXEC：同上，且新 fd 置 CLOEXEC
        //  busybox 的 shell 保存 fd 时用 1030（反汇编里 5 处），缺了它嵌套层的
        // 重定向会直接失败。两者只差一个 CLOEXEC 位。
        // @see docs/v1/子代理-t15-修复说明.md
        return fcntl_dup_fd(me, d.value(), a1 == 1030, (a2 >= 3) ? a2 : 3);
    case 1:                                     // F_GETFD
        return static_cast<lib::i64>(d.value().cloexec ? 1u : 0u);  // FD_CLOEXEC
    case 2: {                                   // F_SETFD
        auto nd = d.value();
        nd.cloexec = (a2 & 1u) != 0;
        proc::fd_set(me, a0, nd);
        return 0;
    }
    case 3:                                     // F_GETFL：v1 只有"读/写"两种能力
        return static_cast<lib::i64>((d.value().kind == 2) ? 0x800u   /* O_NONBLOCK（管道是非阻塞的） */
                                     : ((d.value().kind == 1) ? 0u : 0u));
    case 4:                                     // F_SETFL：接受并忽略（非阻塞恒真）
        return 0;
    default:
        return fcntl_unsupported(a0, a1);
    }
}

/* @brief `lseek` 的 case 体。a0 = fd、a1 = 偏移（有符号）、a2 = whence。
 * @return 新偏移，或 -9/-29/-13/-22。
 * @note 等价性：原有 10 个 break，其中 4 个必须保留 —— 内层 `switch (a2)` 里的
 *       `case 0/1/2/default: base = …; break;` 不写 `f.x[10]`，它们只是选基准并把
 *       控制权交回本函数体；改成 return 会错。其余 6 个（3 个提前退出、2 个 -22、
 *       1 个收尾）都写了 `f.x[10]`，逐一改成 return。
 */
/* SEEK_SET/CUR/END 的基准。非法 whence 回 -1（调用方据此判 EINVAL）。 */
[[nodiscard]] static lib::i64 lseek_base_of(lib::u64 whence, lib::u64 cur, lib::u64 size) noexcept
{
    switch (whence) {
    case 0: return 0;                                                     // SEEK_SET
    case 1: return static_cast<lib::i64>(cur);                            // SEEK_CUR
    case 2: return static_cast<lib::i64>(size);                           // SEEK_END
    default: return -1;
    }
}

[[nodiscard]] static lib::i64 do_lseek(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    if (d.value().kind == 2 || d.value().kind == 3 || d.value().kind == 4) {
        return static_cast<lib::i64>(-29);                                  // -ESPIPE
    }
    // 收窄必须在这里生效：Seek 是文件的专属权利（参见 ADR-0024）。
    // 能走到这里的 kind 必然是文件 —— 上面已把通道、目录、控制台挡成 ESPIPE。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Seek),
                                       lib::GAll.mask)) {
        return static_cast<lib::i64>(-13);                                  // -EACCES
    }
    const auto sz = fs::size_of(d.value().object);
    const lib::u64 size = sz.has_value() ? sz.value() : 0;
    const auto off = static_cast<lib::i64>(a1);                                  // 有符号
    // `SEEK_CUR` 的基准与结果的落点都必须是共享的打开文件描述：
    // 用 fd 的私有偏移会让 `dup` 出来的另一个 fd 看不到这次移动。
    const auto ofd = proc::ofd_get(me, d.value().ofd);
    const lib::u64 cur = ofd.has_value() ? ofd.value().offset : d.value().offset;
    const lib::i64 base = lseek_base_of(a2, cur, size);
    if (base < 0) { return static_cast<lib::i64>(-22); }                     // -EINVAL
    const lib::i64 nv = base + off;
    if (nv < 0) { return static_cast<lib::i64>(-22); }
    if (ofd.has_value()) {
        auto o = ofd.value();
        o.offset = static_cast<lib::u64>(nv);
        proc::ofd_set(me, d.value().ofd, o);
    } else {
        auto nd = d.value();
        nd.offset = static_cast<lib::u64>(nv);
        proc::fd_set(me, a0, nd);
    }
    return nv;
}

/* @brief `fstat` 的 case 体。a0 = fd、a1 = 用户 stat 缓冲。
 * @return 0，或 -9（-EBADF）/-13（-EACCES）/-14（-EFAULT）。
 * @note 等价性：原有 4 个 break，每一个都先写了 `f.x[10]`（含 else 分支里的 -9），
 *       所以全部改成 return，不需要传"原 f.x[10] 初值"。任务说明里"有一个 break
 *       前面没有赋值"的前提经实测不成立（那一行是先写 -9 再 break）。
 */
[[nodiscard]] static lib::i64 do_fstat(lib::u64 a0, lib::u64 a1) noexcept
{
    const auto me = proc::current();
    if (a1 == 0 || !vm::user_ok(a1, 128, true)) { return static_cast<lib::i64>(-14); }
    const lib::u64 now = arch::read_time() / 10'000'000ull;      // 10 MHz 则 秒
    lib::u8 st[128]{};
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) {
        //  G2：0/1/2 现在有真表项（`Fd_kind_console`，走下面的 kind 分支）则
        // 这里不再给 0/1/2 兜底；没表项就是 `-EBADF`（Linux 语义）。
        return static_cast<lib::i64>(-9);                          // -EBADF
    }
    if (d.value().kind == 1) {                               // 文件
        // GetAttr 同理：收窄到 0 之后 fstat 不该再成功（参见 ADR-0024）。
        // 只对文件生效：目录与控制台没有 GetAttr 权利，加在这里会误伤 ls。
        if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                           static_cast<lib::u16>(fs::File_obj::R::GetAttr),
                                           lib::GAll.mask)) {
            return static_cast<lib::i64>(-13);                              // -EACCES
        }
        const auto sz = fs::size_of(d.value().object);
        fill_stat(st, d.value().object, 0o100644u, 1,
                  sz.has_value() ? sz.value() : 0, fs::mtime_of(d.value().object));
    } else if (d.value().kind == 3) {                        // 目录
        fill_stat(st, d.value().object, 0o040755u, 1, 0, now);
    } else if (d.value().kind == 4) {                        // 控制台（字符设备）
        fill_stat(st, a0, 0o020600u, 1, 0, now);
    } else {                                                 // 管道
        fill_stat(st, d.value().object, 0o010600u, 1, 0, now);
    }
    arch::copy_to_user(a1, st, 128);
    return 0;
}


/* @brief 从分发表搬出的 Nr_nanosleep case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_nanosleep(lib::u64 a0, lib::u64 a1) noexcept
{
    // `busybox sleep 1` 曾以 exit 0 结束却根本没睡（`nanosleep` 回了 ENOSYS）。
    // 这不是"范围外就可以不管"：`sleep` 被用作门禁或节拍时会静默假通过。
    // v1 的实现是"让出 + 看 `time` CSR"（10 MHz）：它真的等到墙上时间过去，
    // 而且 `sched::yield()` 让时钟中断与别的进程照常跑（不是忙等独占 hart）。
    if (a0 == 0 || !vm::user_ok(a0, 16, false)) { return -14; }
    lib::u8 ts[16]{};
    arch::copy_from_user(ts, a0, sizeof(ts));
    const lib::u64 sec  = rd_le64(ts + 0);
    const lib::u64 nsec = rd_le64(ts + 8);
    /* 上限 1 小时 + nsec 合法域检查：挡住"回绕成 584 年"的输入 */
    if (nsec >= 1'000'000'000ull || sec > 3600ull) { return -22; }
    const lib::u64 ticks = sec * 10'000'000ull + nsec / 100ull;     // 10 MHz 则 100 ns/tick
    const lib::u64 until = arch::read_time() + ticks;
    while (arch::read_time() < until) { sched::yield(); }
    //  没睡满也回 0？——不：v1 不用信号打断睡眠，所以走到这里就是睡满了。
    // `rem`（a1）只在被信号打断时才有意义，这里显式清零。
    if (a1 != 0 && vm::user_ok(a1, 16, true)) {
        const lib::u8 z[16]{};
        arch::copy_to_user(a1, z, sizeof(z));
    }
    return static_cast<lib::i64>(0);
}

/* @brief 从分发表搬出的 Nr_clock_gettime case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_clock_gettime(lib::u64 a0, lib::u64 a1) noexcept
{
    //  A7：没有 RTC，所以只有一个时间源 —— `time` CSR（10 MHz）。
    // REALTIME 从 0 起（= 1970 纪元），MONOTONIC/BOOTTIME/RAW 同源。
    const lib::u64 c = a0;
    if (c != 0 && c != 1 && c != 4 && c != 7) { return -22; }  // -EINVAL
    if (a1 == 0 || !vm::user_ok(a1, 16, true)) { return -14; }
    const lib::u64 ns = arch::read_time() * 100ull;              // 10 MHz 则 100 ns/tick
    lib::u8 ts[16]{};
    wr_le64(ts + 0, ns / 1'000'000'000ull);
    wr_le64(ts + 8, ns % 1'000'000'000ull);
    arch::copy_to_user(a1, ts, sizeof(ts));
    return static_cast<lib::i64>(0);
}

/* @brief 从分发表搬出的 Nr_uname case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_uname(lib::u64 a0) noexcept
{
    //  A7/§9 D3 的"合成视图"：libc 与 applet 用它做显示与分支判断。
    // ⚠️ 明确标注：这是一份合成的 utsname（v1 不是 Linux），
    // `sysname` 取 "Linux" 是因为很多 applet 以它分支（与 `AT_UID=0` 同一类）。
    if (a0 == 0 || !vm::user_ok(a0, 390, true)) { return -14; }
    lib::u8 u[390]{};
    const char* fields[6] = { "Linux", "dsh", "1.0.0-v14", "#1 v1", "riscv64", "(none)" };
    for (unsigned i = 0; i < 6; ++i) {
        lib::u64 n = 0;
        while (fields[i][n] != 0 && n < 64) { u[i * 65 + n] = static_cast<lib::u8>(fields[i][n]); ++n; }
    }
    arch::copy_to_user(a0, u, sizeof(u));
    return static_cast<lib::i64>(0);
}

/* @brief 从分发表搬出的 Nr_cap_rights_limit case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_cap_rights_limit(lib::u64 a0, lib::u64 a1) noexcept
{
    /* 单调收窄一个 fd 的能力权利（参见 ADR-0024）。掩码打包格式见 syscall.hpp。 */
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return -9; }   // -EBADF
    // 控制台 fd 没有能力对象（见 fd_has_cap）：EPERM，不假装收窄成功。
    if (!fd_has_cap(d.value())) { return -1; }              // -EPERM
    const auto packed  = static_cast<lib::u32>(a1);
    const auto rights  = static_cast<lib::u16>(packed & 0xFFFFu);
    const auto generic = static_cast<lib::u8>((packed >> 16) & 0xFFu);
    // 单调性由 narrow 自己保证：放大时返回 false 且不改任何状态。
    if (!proc::space_of(me).narrow(d.value().cap, rights, generic)) {
        return -1;                                                 // -EPERM
    }
    return static_cast<lib::i64>(0);
}

/* @brief 从分发表搬出的 Nr_cap_rights_get case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_cap_rights_get(lib::u64 a0) noexcept
{
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used) { return -9; }   // -EBADF
    if (!fd_has_cap(d.value())) { return -1; }              // -EPERM
    const auto m = proc::space_of(me).mask_of(d.value().cap);
    return static_cast<lib::i64>(m.has_value() ? static_cast<u64>(m.value()) : static_cast<u64>(-1));
}

/* @brief 从分发表搬出的 Nr_kill case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_kill(lib::u64 a0, lib::u64 a1) noexcept
{
    // kill(pid, sig) 也必须过能力（第 647 行的规则，参见 S5.3）：
    // `pid` 只在该调用者已持有的
    // `Cap<Process>` 里解析，非子进程一律回 `ESRCH`（不靠猜 pid 来授权）。
    const auto me = proc::current();
    const auto target = static_cast<proc::Pid>(a0);
    const auto sig = static_cast<lib::u32>(a1);
    if (sig == 0 || sig >= proc::Nsig) { return -22; }  // -EINVAL

    lib::Slot_id cap{};
    if (target == me) {
        const auto c = proc::self_signal_cap(me);
        if (!c.has_value()) { return -3; }               // -ESRCH
        cap = c.value();
    } else {
        if (proc::find_child(me, target) == proc::No_pid) {
            return -3;                                  // -ESRCH
        }
        const auto c = proc::signal_cap_for_child(me, target);
        if (!c.has_value()) { return -3; }
        cap = c.value();
    }
    // 运行期检查：必须在槽位层真的持有带 `Signal` 的 `Cap<Process>`
    // （静态类型只给权利上界；跨主体传过之后，实际授予可能更窄）。
    if (!proc::space_of(me).usable_raw(cap, cap::Kind::Process,
                                       static_cast<lib::u16>(proc::Process_obj::R::Signal),
                                       lib::GAll.mask)) {
        return -1;                                      // -EPERM
    }
    if (!proc::raise_signal(target, sig)) { return -3; }
    return static_cast<lib::i64>(0);
}

/* @brief 从分发表搬出的 Nr_newfstatat case 体（只搬不改：判断 / errno / 顺序 / 日志文本一字未动）。
 * @note 等价性：原 case 里所有 break 都是 switch 退出 —— 无循环内 break、无内层 switch、
 *       无贯穿（fallthrough），因此逐一改成 return 与原语义等价。 */
[[nodiscard]] static lib::i64 do_newfstatat(lib::u64 a1, lib::u64 a2) noexcept
{
    //  newfstatat(dirfd, path, statbuf, flags) —— v1 只填 mode/size/ino，
    // 其余留 0（`struct stat` 布局按 asm-generic）。
    char path[fs::Cpio_max_name]{};
    if (!read_user_cstr_checked(a1, path, sizeof(path)) || a2 == 0) {
        return -14;                           // -EFAULT
    }
    if (!vm::user_ok(a2, 128, true)) { return -14; }

    const bool dir = fs::is_dir(path);
    if (!dir && !fs::open(path).has_value()) {
        return -2;                           // -ENOENT
    }
    lib::u8 st[128]{};
    wr_le32(st + 16, dir ? 0x41EDu : 0x81A4u);                           // 040755 / 0100644
    wr_le32(st + 20, 1);                                                 // st_nlink
    if (!dir) {
        const auto e = fs::open(path);
        wr_le64(st + 8, e.value());                                      // st_ino
        const auto sz = fs::size_of(e.value());
        wr_le64(st + 48, sz.has_value() ? sz.value() : 0);               // st_size
        //  时间戳同样从条目来：`utimensat` 写进去的值必须在这里读得回来，
        // 否则那条系统调用就是假成功（写到 0 与 1970 是同一种病）。
        const lib::u64 mt = fs::mtime_of(e.value());
        for (unsigned k = 0; k < 3; ++k) { wr_le64(st + 72 + k * 16, mt); }
    }
    arch::copy_to_user(a2, st, sizeof(st));
    return static_cast<lib::i64>(0);
}
/* getcwd 的 case 体（批次 4）。等价性：4 个 break 全是 switch 退出——
 * 其中一个在裸 { } 块里（那个块不是循环也不是 switch），while 里没有 break。 */
[[nodiscard]] static lib::i64 do_getcwd(lib::u64 a0, lib::u64 a1) noexcept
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

/* rt_sigprocmask 的 case 体（批次 4）。等价性：3 个 break 全在 if 里、
 * 都退出 switch（两个 if 都不是循环），无循环 break、无内层 switch。 */
[[nodiscard]] static lib::i64 do_rt_sigprocmask(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    /* rt_sigprocmask(how, set*, oldset*, sigsetsize) */
    const auto me = proc::current();
    const lib::u32 old = proc::blocked_of(me);
    lib::u32 set = 0;
    if (a1 != 0) {
        if (!vm::user_ok(a1, 8, false)) { return static_cast<lib::i64>(-14); }
        lib::u8 sb[8]{};
        arch::copy_from_user(sb, a1, sizeof(sb));
        set = rd_le32(sb);
    }
    proc::set_blocked(me, set, static_cast<lib::u32>(a0));
    if (a2 != 0) {
        if (!vm::user_ok(a2, 8, true)) { return static_cast<lib::i64>(-14); }
        lib::u8 ob[8]{};
        wr_le32(ob, old);
        arch::copy_to_user(a2, ob, sizeof(ob));
    }
    return 0;
}

/* socketpair 的 case 体（批次 4）。等价性：4 个 break 全是 switch 退出；
 * 那个 for 循环里没有 break（只有 if/else 给 fd_a/fd_b 赋值）。 */
/* 在 fd 表里找两个空位（从 3 号起）。找不到时 a/b 保持 0，由调用方回各自的 errno。
 * 为什么抽出来：pipe2 与 socketpair 各写了一份逐字相同的 for 扫描；socketpair 那份
 * 嵌在深层 if 里，搬成函数后被函数长度检查登记成一笔"新债"（参见 S4.7 的 F11 条目）——抽掉这段扫描就消掉它。
 * 两处的顺序不同（pipe2 先占 fd 再造通道、socketpair 先造对再找 fd），这里只管找，不管顺序。 */
struct Two_fds
{
    lib::u64 a = 0;
    lib::u64 b = 0;
    [[nodiscard]] bool ok() const noexcept { return a != 0 && b != 0; }
};

[[nodiscard]] static Two_fds find_two_free_fds(proc::Pid me) noexcept
{
    Two_fds out{};
    for (lib::u64 k = 3; k < proc::Max_fds && !out.ok(); ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && !d.value().used) {
            if (out.a == 0) { out.a = k; } else { out.b = k; }
        }
    }
    return out;
}

[[nodiscard]] static lib::i64 do_socketpair(lib::u64 a3) noexcept
{
    /* socketpair(domain, type, protocol, sv[2]) —— v1 忽略前三个参数 */
    const auto me = proc::current();
    // 同 pipe2：校验必须在分配之前（参见 docs/v1/调研-管道端能力.md）。
    if (!vm::user_ok(a3, sizeof(lib::u32) * 2, true)) {
        return static_cast<lib::i64>(-14);                              // -EFAULT
    }

    const auto ends = ipc::create_socketpair(proc::space_of(me));
    if (!ends.has_value()) {
        return static_cast<lib::i64>(channel_full_errno("socketpair"));
    }

    const Two_fds fds = find_two_free_fds(me);
    if (!fds.ok()) { return static_cast<lib::i64>(-24); }
    const lib::u64 fd_a = fds.a;
    const lib::u64 fd_b = fds.b;
    const lib::u64 ch = ipc::channel_of_slot(proc::space_of(me), ends.value().a.id());
    proc::File_desc da{};
    da.used = true; da.kind = 2; da.object = ch; da.cap = ends.value().a.id();
    proc::fd_set(me, fd_a, da);
    proc::File_desc db{};
    db.used = true; db.kind = 2; db.object = ch; db.cap = ends.value().b.id();
    proc::fd_set(me, fd_b, db);

    const lib::u32 sv[2] = { static_cast<lib::u32>(fd_a), static_cast<lib::u32>(fd_b) };
    /* copy_to_user 是 void —— 它没有失败通道，这是有意的：
     * 上面那条 user_ok 已经把整段范围验过，所以这里不可能 fault。
     * 因此不要给这里加返回值检查（加了只能得到假的分支）。 */
    arch::copy_to_user(a3, sv, sizeof(sv));
    return 0;
}

/* prlimit64 的 case 体（批次 4）。等价性：外层三个 break 在 if 里、末尾一个，
 * 都退出 switch；内层 switch (a1) 的六个 break 只选 cur/max，必须原样保留。 */
[[nodiscard]] static lib::i64 do_prlimit64(lib::u64 a0, lib::u64 a1, lib::u64 a2,
                                           lib::u64 a3) noexcept
{
    /* 资源上限查询：v1 只做只读，改上限的请求回 `-EPERM`（不假装能改）。 */
    // `new != 0`（想改上限）回 `-EPERM` —— 不假装能改。
    if (a0 != 0 && a0 != static_cast<lib::u64>(proc::current())) {
        return static_cast<lib::i64>(-3);                               // -ESRCH
    }
    if (a2 != 0) { return static_cast<lib::i64>(-1); }                  // -EPERM
    if (a3 == 0 || !vm::user_ok(a3, 16, true)) { return static_cast<lib::i64>(-14); }
    lib::u64 cur = ~0ull, max = ~0ull;
    switch (a1) {
    case 2:  cur = max = vm::USER_HEAP_MAX - vm::USER_HEAP_BASE; break;   // RLIMIT_DATA
    case 3:  cur = max = vm::USER_STACK_PAGES * vm::PAGE_SIZE; break;     // RLIMIT_STACK
    case 4:  cur = max = 0; break;                                        // RLIMIT_CORE
    case 7:  cur = max = proc::Max_fds; break;                            // RLIMIT_NOFILE
    case 9:  cur = max = vm::USER_LIMIT; break;                           // RLIMIT_AS
    default: break;                                                       // 其余 = 无限
    }
    lib::u8 rl[16]{};
    wr_le64(rl + 0, cur);
    wr_le64(rl + 8, max);
    arch::copy_to_user(a3, rl, sizeof(rl));
    return 0;
}

/* pipe2 的 case 体（批次 5）。等价性：4 个 break 全退出 switch —— 找空位的 for 循环体里
 * 没有 break（靠条件退出）、无内层 switch、无贯穿，所以全部可改 return。
 * 顺序不动：先占 fd 再造通道（见函数内的说明）。 */
/* 造好通道并把两端各装一个 fd（调用方已占好 fd 号并校验过用户缓冲）。 */
[[nodiscard]] static lib::i64 pipe2_install(proc::Pid me, lib::u64 fd_r, lib::u64 fd_w) noexcept
{
    const auto ends = ipc::create_pipe(proc::space_of(me));
    if (!ends.has_value()) { return static_cast<lib::i64>(channel_full_errno("pipe2")); }

    if (!ends.has_value()) { return static_cast<lib::i64>(channel_full_errno("pipe2")); }

    /* 读端 = `recv` 那一边；写端 = `send` 那一边（管道是单向通道） */
    proc::File_desc dr{};
    dr.used = true; dr.kind = 2; dr.cap = ends.value().recv.id();
    dr.object = ipc::channel_of_slot(proc::space_of(me), ends.value().recv.id());
    proc::fd_set(me, fd_r, dr);

    proc::File_desc dw{};
    dw.used = true; dw.kind = 2; dw.cap = ends.value().send.id();
    dw.object = dr.object;                       // 两端指向同一个通道
    proc::fd_set(me, fd_w, dw);
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 do_pipe2(lib::u64 a0) noexcept
{
    //  `pipe2(fds, flags)` —— `fds` 是用户内存里的 int[2]。
    // v1 忽略 flags（没有 O_NONBLOCK / O_CLOEXEC 的语义）。
    //
    // 顺序有意是"先占 fd，再造通道"：反过来的话，fd 表满时那条刚造好的
    // 通道没有任何 fd 指着它  永远回收不掉（`close` 是唯一的回收路径），
    // 于是失败一次就永久吃掉一个通道槽位。
    const auto me = proc::current();
    const Two_fds fds = find_two_free_fds(me);
    if (!fds.ok()) {
        lib::kprintf("[m0] pipe2: 本进程 fd 表没有两个空位（Max_fds=%u）⇒ -EMFILE(-24)\n",
                     static_cast<unsigned long>(proc::Max_fds));
        return static_cast<lib::i64>(-24);
    }
    const lib::u64 fd_r = fds.a;
    const lib::u64 fd_w = fds.b;

    /* user_ok 必须在【分配任何资源之前】：放到 fd_set 之后的话，指针一非法就回 -EFAULT，
     * 而两个 fd 与两个通道端已经装上表了 —— 调用方连号都不知道，泄漏无从回收。
     * 只修顺序：copy_to_user 是 void，它没有失败通道（见下面的说明）。
     * （参见 docs/v1/调研-管道端能力.md） */
    if (!vm::user_ok(a0, sizeof(lib::u32) * 2, true)) {
        return static_cast<lib::i64>(-14);                  // -EFAULT
    }

    const lib::i64 pc = pipe2_install(me, fd_r, fd_w);
    if (pc != 0) { return pc; }

    const lib::u32 pair[2] = { static_cast<lib::u32>(fd_r), static_cast<lib::u32>(fd_w) };
    /* copy_to_user 是 void —— 它没有失败通道，这是有意的：
     * 上面那条 user_ok 已经把【整段】范围验过，所以这里不可能 fault。
     * 因此不要给这里加返回值检查（加了只能得到假的分支）。 */
    arch::copy_to_user(a0, pair, sizeof(pair));
    return 0;
}

/* getdents64 的 case 体（批次 5）。等价性：7 个 break 里 5 个退出 switch（改 return）、
 * 2 个是 for(;;) 的退出（原样保留 —— 循环一起搬走，它们仍指向同一个循环）；
 * 无内层 switch、无贯穿。 */
/* getdents64 的前导：取 fd、查 kind、查 Dir::Read、取目录路径与当前偏移。
 * 抽出来是把 57 行的 do_getdents64 降下来，逻辑一字不改。三种失败都回空（调用方统一 -EBADF）：
 * 不是目录 fd / 缺 Dir::Read 权利 / 取不到路径 —— 与原实现一致。 */
struct Dent_where {
    char path[fs::Cpio_max_name];
    lib::u64 offset;
};

[[nodiscard]] static lib::Optional<Dent_where> dent_where_of(proc::Pid me, lib::u64 fd) noexcept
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

/* 把一条目录项写成 linux_dirent64 记录（19 字节头 + 名字 + 8 字节对齐填充）。
 * 抽出来是把 do_getdents64 降到 40 行以内；字段布局与原来一字不改。
 * 注意：原实现是先算 reclen、过界检查、再填记录；这里改成先填记录再过界检查 ——
 * 填的过程没有副作用（只是写进一个随后被丢弃的栈缓冲），所以等价。 */
[[nodiscard]] static lib::u64 dent_fill_record(bool is_dir, const char* name, lib::u64 cursor,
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

[[nodiscard]] static lib::i64 do_getdents64(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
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

/* rt_sigaction 的三段（本函数拆分而来；行到阶段的映射见提交信息）。
 * 拆它是因为原函数 45 行，而 F11（参见 docs/v1/检查系统-L1L4.md）要求新函数不超过 40 行。
 * 校验段：sig 合法性与 sigsetsize 一起查 —— 顺序与原函数一致。 */
[[nodiscard]] static lib::i64 sigaction_validate(lib::u64 sig_w, lib::u64 sigsetsize) noexcept
{
    const auto sig = static_cast<lib::u32>(sig_w);
    if (sig == 0 || sig >= proc::Nsig || proc::sig_uncatchable(sig)) {
        return static_cast<lib::i64>(-22);                                     // -EINVAL
    }
    //  `sigsetsize` 必须是 sigset_t 的大小（实测 musl 传 8）。Linux 同样校验，
    // 不校验就等于接受任意布局的指针。
    if (sigsetsize != 8) {
        lib::kprintf("[m0] rt_sigaction: sigsetsize=%u != 8 ⇒ -EINVAL\n",
                     static_cast<unsigned long>(sigsetsize));
        return static_cast<lib::i64>(-22);                                     // -EINVAL
    }
    return static_cast<lib::i64>(0);
}

/* 回写旧动作（与安装新动作同一布局）。a2 == 0 表示调用方不要旧值。 */
[[nodiscard]] static lib::i64 sigaction_write_old(lib::u64 a2, lib::u64 oh, lib::u64 ofl) noexcept
{
    constexpr lib::u64 kKsa_size = 24;
    if (a2 == 0) { return static_cast<lib::i64>(0); }
    if (!vm::user_ok(a2, kKsa_size, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 ob[kKsa_size]{};
    wr_le64(ob + 0, oh);
    wr_le64(ob + 8, ofl);                         // sa_flags
    wr_le64(ob + 16, 0);                          // sa_mask（v1 不保存掩码）
    arch::copy_to_user(a2, ob, sizeof(ob));
    return static_cast<lib::i64>(0);
}

/* 安装新动作。a1 == 0 表示调用方不改。 */
[[nodiscard]] static lib::i64 sigaction_install(proc::Pid me, lib::u32 sig, lib::u64 a1) noexcept
{
    constexpr lib::u64 kKsa_size = 24;
    if (a1 == 0) { return static_cast<lib::i64>(0); }
    if (!vm::user_ok(a1, kKsa_size, false)) { return static_cast<lib::i64>(-14); }
    lib::u8 nb[kKsa_size]{};
    arch::copy_from_user(nb, a1, sizeof(nb));
    proc::set_handler(me, sig, rd_le64(nb + 0), rd_le64(nb + 8));
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 do_rt_sigaction(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept
{
    //  rt_sigaction(sig, act*, oldact*, sigsetsize)。
    //
    // 布局是 musl 实际传过来的那个内核结构（实测得来，不是照抄某份文档）：
    // handler@0（8 B）、sa_flags@8（8 B）、sa_mask@16（8 B，因为 sigsetsize = 8）
    // 一共 24 字节。没有 `sa_restorer` —— 返回地址由内核的蹦床页给。
    //
    // 佐证（`riscv64-elf-objdump -d user/busybox`，`__libc_sigaction` @0xb9bbe）：
    // `lw a4,136(a5)`  读用户态结构的 sa_flags（136 = 8 + 128 的 sa_mask）
    // `sd a3,0(sp)` / `sd a4,8(sp)` / memcpy(sp+16, a5+8, 8)   内核结构 24 B
    // `li a3,8`        sigsetsize
    // 旧实现按 `{handler@0, sa_mask@8, sa_flags@16, sa_restorer@24}` 读
    // `sa_flags` 落在掩码中段、`sa_restorer` 是垃圾（handler 的偏移恰好相同，
    // 所以老的信号判据"碰巧过"）。
    const auto sig = static_cast<lib::u32>(a0);
    const lib::i64 bad = sigaction_validate(a0, a3);
    if (bad != 0) { return bad; }
    const auto me = proc::current();
    lib::u64 oh = 0, ofl = 0;
    proc::handler_of(me, sig, oh, ofl);

    const lib::i64 w = sigaction_write_old(a2, oh, ofl);
    if (w != 0) { return w; }
    return sigaction_install(me, sig, a1);
}

struct Sendmsg_hdr { lib::u64 iov_ptr, iov_cnt, ctl_ptr, ctl_len; };

/* sendmsg 的 msghdr 解析段（本函数拆分而来）。user_ok 失败回空。 */
[[nodiscard]] static lib::Optional<Sendmsg_hdr> sendmsg_read_hdr(lib::u64 a1) noexcept
{
    if (!vm::user_ok(a1, 56, false)) { return lib::Optional<Sendmsg_hdr>{}; }
    lib::u8 hdr[56]{};
    arch::copy_from_user(hdr, a1, sizeof(hdr));
    Sendmsg_hdr h{};
    h.iov_ptr = rd_le64(hdr + 16);
    h.iov_cnt = rd_le64(hdr + 24);
    h.ctl_ptr = rd_le64(hdr + 32);
    h.ctl_len = rd_le64(hdr + 40);
    return lib::Optional<Sendmsg_hdr>{h};
}

/* 把第一个 iovec 的内容读进 msg（v1 只认第一个 iovec，最多 16 字节）。 */
[[nodiscard]] static lib::i64 sendmsg_fill_iov(const Sendmsg_hdr& h, ipc::Message& msg) noexcept
{
    if (h.iov_cnt > 0 && h.iov_ptr != 0 && vm::user_ok(h.iov_ptr, 16, false)) {
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, h.iov_ptr, sizeof(iov));
        const lib::u64 base = rd_le64(iov + 0);
        const lib::u64 len  = rd_le64(iov + 8);
        const lib::u64 n = (len < 16) ? len : 16;
        lib::u8 tmp[16]{};
        if (n > 0 && !vm::user_ok(base, n, false)) { return static_cast<lib::i64>(-14); }
        arch::copy_from_user(tmp, base, n);
        msg.w0 = rd_le64(tmp);
        if (n > 8) { msg.w1 = rd_le64(tmp + 8); }
    }
    return static_cast<lib::i64>(0);
}

/* SCM_RIGHTS：`cmsghdr { size_t len; int level; int type; }` + int fd[] */
/* SCM_RIGHTS 里那一个 fd：先查表、再判它有没有能力对象、最后复制一份（POSIX 的复制语义）。 */
[[nodiscard]] static lib::i64 sendmsg_one_fd(proc::Pid me, lib::u32 fd, ipc::Message& msg) noexcept
{
    const auto pd = proc::fd_get(me, fd);
    if (!pd.has_value() || !pd.value().used) { return static_cast<lib::i64>(-9); }   // -EBADF
    // 控制台没有能力对象，所以没有东西可传：不能拿空的 `Slot_id` 去复制。
    if (!fd_has_cap(pd.value())) { return static_cast<lib::i64>(-9); }
    // 复制一份再送：POSIX 的 `SCM_RIGHTS` 是复制语义（发送方保留自己的
    // fd），而 `ipc::send_at` 会消耗送出去的那一份。
    const auto copy = proc::space_of(me).duplicate_slot(pd.value().cap);
    if (!copy.has_value()) { return static_cast<lib::i64>(-9); }
    msg.has_cap = true;
    msg.cap = copy.value();
    return static_cast<lib::i64>(0);
}

/* SCM_RIGHTS：`cmsghdr { size_t len; int level; int type; }` + int fd[]。
 * 用早返回代替嵌套：不成立就当作"没有控制消息"，与原函数 fall through 到 return 0 等价。 */
[[nodiscard]] static lib::i64 sendmsg_take_ctrl(proc::Pid me, const Sendmsg_hdr& h,
                                                ipc::Message& msg) noexcept
{
    if (h.ctl_len < 20 || h.ctl_ptr == 0 || !vm::user_ok(h.ctl_ptr, 20, false)) {
        return static_cast<lib::i64>(0);
    }
    lib::u8 ctl[32]{};
    arch::copy_from_user(ctl, h.ctl_ptr, sizeof(ctl));
    if (rd_le64(ctl + 0) < 20 || rd_le32(ctl + 8) != 1 /*SOL_SOCKET*/ ||
        rd_le32(ctl + 12) != 1 /*SCM_RIGHTS*/) {
        return static_cast<lib::i64>(0);
    }
    return sendmsg_one_fd(me, rd_le32(ctl + 16), msg);
}

[[nodiscard]] static lib::i64 do_sendmsg(lib::u64 a0, lib::u64 a1) noexcept
{
    /* sendmsg(sockfd, msghdr*, flags) —— v1 只认第一个 iovec 与一个 SCM_RIGHTS fd */
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used || d.value().kind != 2) {
        return static_cast<lib::i64>(-9);                           // -EBADF
    }

    const auto h = sendmsg_read_hdr(a1);
    if (!h.has_value()) { return static_cast<lib::i64>(-14); }

    ipc::Message msg{};
    const lib::i64 f = sendmsg_fill_iov(h.value(), msg);
    if (f != 0) { return f; }
    const lib::i64 c = sendmsg_take_ctrl(me, h.value(), msg);
    if (c != 0) { return c; }

    const auto r = ipc::send_at(proc::space_of(me), d.value().cap, msg);
    if (!r.has_value()) {
    }
    if (!r.has_value()) {
    }
    return static_cast<lib::i64>(r.has_value() ? msg.w0 : static_cast<u64>(-11));   // -EAGAIN
}

struct Recvmsg_out { lib::u64 iov_ptr, iov_cnt, ctl_ptr; };

/* recvmsg 的 msghdr 解析段（本函数拆分而来）。user_ok 失败回空。 */
[[nodiscard]] static lib::Optional<Recvmsg_out> recvmsg_read_hdr(lib::u64 a1) noexcept
{
    if (!vm::user_ok(a1, 56, false)) { return lib::Optional<Recvmsg_out>{}; }
    lib::u8 hdr[56]{};
    arch::copy_from_user(hdr, a1, sizeof(hdr));
    Recvmsg_out o{};
    o.iov_ptr = rd_le64(hdr + 16);
    o.iov_cnt = rd_le64(hdr + 24);
    o.ctl_ptr = rd_le64(hdr + 32);
    return lib::Optional<Recvmsg_out>{o};
}

/* 把收到的两个字写回第一个 iovec。 */
[[nodiscard]] static lib::i64 recvmsg_write_iov(const Recvmsg_out& o, const ipc::Message& r) noexcept
{
    if (o.iov_cnt > 0 && o.iov_ptr != 0 && vm::user_ok(o.iov_ptr, 16, false)) {
        lib::u8 iov[16]{};
        arch::copy_from_user(iov, o.iov_ptr, sizeof(iov));
        lib::u8 tmp[16]{};
        wr_le64(tmp + 0, r.w0);
        wr_le64(tmp + 8, r.w1);
        // `iov[0].base` 也要校验：不校验就等于让用户指定"内核往哪儿写 16 字节"。
        if (!vm::user_ok(rd_le64(iov + 0), 16, true)) { return static_cast<lib::i64>(-14); }
        arch::copy_to_user(rd_le64(iov + 0), tmp, 16);
    }
    return static_cast<lib::i64>(0);
}

/* 收到能力就在接收方的 fd 表里装一个新 fd —— 这一步就是"fd 传递"的本体。 */
[[nodiscard]] static lib::i64 recvmsg_install_cap(proc::Pid me, const ipc::Message& r,
                                                  lib::u64 ctl_ptr) noexcept
{
    if (!r.has_cap || ctl_ptr == 0 || !vm::user_ok(ctl_ptr, 20, true)) {
        return static_cast<lib::i64>(0);
    }
    lib::u64 fd = 0;
    for (lib::u64 k = 3; k < proc::Max_fds; ++k) {
        const auto x = proc::fd_get(me, k);
        if (x.has_value() && !x.value().used) { fd = k; break; }
    }
    if (fd == 0) { return static_cast<lib::i64>(-24); }         // -EMFILE

    proc::File_desc nd{};
    nd.used = true;
    nd.kind = (r.cap_kind == cap::Kind::File) ? 1 : 2;
    nd.object = r.cap_object;
    nd.cap = r.cap;
    proc::fd_set(me, fd, nd);

    lib::u8 ctl[20]{};
    wr_le64(ctl + 0, 20);
    wr_le32(ctl + 8, 1);                    // SOL_SOCKET
    wr_le32(ctl + 12, 1);                   // SCM_RIGHTS
    wr_le32(ctl + 16, static_cast<lib::u32>(fd));
    arch::copy_to_user(ctl_ptr, ctl, sizeof(ctl));
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 do_recvmsg(lib::u64 a0, lib::u64 a1) noexcept
{
    /* recvmsg(sockfd, msghdr*, flags) */
    const auto me = proc::current();
    const auto d = proc::fd_get(me, a0);
    if (!d.has_value() || !d.value().used || d.value().kind != 2) {
        return static_cast<lib::i64>(-9);                           // -EBADF
    }
    // 收窄必须在这里生效：sendmsg 一直有这条检查而 recvmsg 没有 —— 复核查出的不对称。
    // 缺 Recv 说明这个通道 fd 的授权上限里就没有收，那是 -EBADF（这个 fd 不能用于收）。
    // 注意位置：必须在【上面那个 if 块之外】。放进块里的话，只有 fd 非法时才跑得到，
    // 对合法 fd 永远不生效 —— 我第一版就是这么写错的（判据只断言 "< 0" 也没发现）。
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::Channel,
                                       static_cast<lib::u16>(ipc::Channel::R::Recv),
                                       lib::GAll.mask)) {
        return static_cast<lib::i64>(-9);                                  // -EBADF
    }
    const auto r = ipc::recv_at(proc::space_of(me), d.value().cap);
    if (!r.has_value()) { return static_cast<lib::i64>(-11); }      // -EAGAIN

    const auto h = recvmsg_read_hdr(a1);
    if (!h.has_value()) { return static_cast<lib::i64>(-14); }

    const lib::i64 w = recvmsg_write_iov(h.value(), r.value());
    if (w != 0) { return w; }
    const lib::i64 i = recvmsg_install_cap(me, r.value(), h.value().ctl_ptr);
    if (i != 0) { return i; }
    return static_cast<lib::i64>(r.value().w0);
}

/* ioctl 的白名单分支（本函数拆分而来）。每个分支只读/写用户内存，不碰 fd 表。 */
[[nodiscard]] static lib::i64 ioctl_tcgets(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 60, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 t[60]{};
    wr_le32(t + 12, 0x800Bu);
    arch::copy_to_user(a2, t, sizeof(t));
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 ioctl_tcsets(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 60, false)) { return static_cast<lib::i64>(-14); }
    return 0;             // 接受：v1 不建模终端属性（控制台就是控制台）
}

[[nodiscard]] static lib::i64 ioctl_winsize(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 8, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 ws[8]{};
    ws[0] = 24; ws[2] = 80;
    arch::copy_to_user(a2, ws, sizeof(ws));
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 ioctl_pgrp(proc::Pid me, lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 4, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 pg[4]{};
    wr_le32(pg, static_cast<lib::u32>(me));
    arch::copy_to_user(a2, pg, sizeof(pg));
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 ioctl_fionread(lib::u64 a2) noexcept
{
    if (!vm::user_ok(a2, 4, true)) { return static_cast<lib::i64>(-14); }
    lib::u8 z[4]{};
    arch::copy_to_user(a2, z, sizeof(z));
    return static_cast<lib::i64>(0);
}

[[nodiscard]] static lib::i64 do_ioctl(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    //  B3 §6：白名单。没列入的一律 `-ENOTTY` 并留日志 —— A3 是测量项，
    // 日志里的 `req=` 就是"busybox 到底要什么"的一手答案。
    const auto me = proc::current();
    /* G2：所有 fd（含 0/1/2）都必须有真表项 */
    {
        const auto d = proc::fd_get(me, a0);
        if (!d.has_value() || !d.value().used) { return static_cast<lib::i64>(-9); }
    }
    const lib::u32 req = static_cast<lib::u32>(a1);
    switch (req) {
    case 0x5401u: return ioctl_tcgets(a2);          // TCGETS：零化的 termios
    case 0x5402u:                                   // TCSETS
    case 0x5403u:                                   // TCSETSW
    case 0x5404u:                                   // TCSETSF
        return ioctl_tcsets(a2);
    case 0x5413u: return ioctl_winsize(a2);         // TIOCGWINSZ：24x80
    case 0x540Fu: return ioctl_pgrp(me, a2);        // TIOCGPGRP：前台进程组 = 自己
    case 0x5410u:                                   // TIOCSPGRP：接受（无会话模型）
    case 0x540Eu:                                   // TIOCSCTTY
    case 0x5422u:                                   // TIOCNOTTY
        return static_cast<lib::i64>(0);
    case 0x541Bu: return ioctl_fionread(a2);        // FIONREAD：v1 不报告可读字节数
    default:
        lib::kprintf("[m0] ioctl: fd=%u req=0x%x -> ENOTTY\n",
                     static_cast<unsigned long>(a0), static_cast<unsigned long>(a1));
        return static_cast<lib::i64>(-25);
    }
    return 0;   // 不可达：上面每条路径都已 return
}

/* utimensat 的三个阶段（本函数拆分而来；行到阶段的映射见提交信息）。
 * 拆它是因为原函数 93 行、嵌套 4 层，而 F11（参见 docs/v1/检查系统-L1L4.md）
 * 要求每个新函数不超过 40 行、嵌套不超过 3 层；本批拆完后它的越线登记已删。
 * 行为一行未改：只是把同一批语句重新分组，errno 与判断顺序保持原样。 */

struct Utimens_times { bool want_time; lib::u64 mtime_sec; lib::i64 err; };

/* 阶段一：解析 times（0 = 现在；否则两项 timespec，只看第 16/24 字节的修改时间）。 */
static Utimens_times utimens_parse_times(lib::u64 times_va) noexcept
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

struct Utimens_entry { lib::u64 entry; lib::i64 err; };

/* 阶段二之一：`futimens(fd, …)` —— 对已打开的文件描述操作。 */
static Utimens_entry utimens_entry_from_fd(proc::Pid me, lib::u64 fd) noexcept
{
    Utimens_entry r{ 0, 0 };
    const auto d = proc::fd_get(me, fd);
    if (!d.has_value() || !d.value().used) { r.err = -9; return r; }
    if (d.value().kind == proc::Fd_kind_dir) { r.err = -21; return r; }
    if (d.value().kind != proc::Fd_kind_file) { r.err = -22; return r; }
    if (!proc::space_of(me).usable_raw(d.value().cap, cap::Kind::File,
                                       static_cast<lib::u16>(fs::File_obj::R::Write),
                                       lib::GAll.mask)) {
        r.err = -13; return r;                                            // -EACCES
    }
    r.entry = d.value().object;
    return r;
}

/* 阶段二之二：按路径解析目标条目（含目录 fd 与根目录两路，再查覆盖层/归档）。 */
static Utimens_entry utimens_entry_from_path(proc::Pid me, lib::u64 dirfd, const char* rel) noexcept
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
                                       lib::GAll.mask)) {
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

/* 阶段三：应用。归档条目不可写，所以只对覆盖层条目记修改时间。 */
static lib::i64 utimens_apply(lib::u64 entry, bool want_time, lib::u64 mtime_sec) noexcept
{
    if (fs::overlay_is(entry) && want_time) {
        const auto r = fs::overlay_set_mtime(entry, static_cast<lib::u32>(mtime_sec));
        if (!r.has_value()) { return -5; }
    }
    return 0;
}

/* 编排：解析 times -> 校验 flags -> 解析条目 -> 应用。 */
[[nodiscard]] static lib::i64 do_utimensat(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept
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
        if (!read_user_cstr_checked(a1, rel, sizeof(rel))) { return -14; }
        e = utimens_entry_from_path(me, a0, rel);
    }
    if (e.err != 0) { return e.err; }
    return utimens_apply(e.entry, t.want_time, t.mtime_sec);
}

/* wait4 的四个阶段（本函数拆分而来；行到阶段的映射见提交信息）。
 * 拆它是因为原函数 66 行、嵌套 4 层（for -> if -> if -> if），而 F11（参见 docs/v1/检查系统-L1L4.md）
 * 要求每个新函数不超过 40 行、嵌套不超过 3 层。 */

struct Wait4_opts { lib::i64 err; proc::Pid target; bool nohang; };

/* 阶段一：解析 pid 与 options，并把"接受但忽略"的位登记到日志。 */
static Wait4_opts wait4_parse_opts(lib::u64 a0, lib::u64 a2) noexcept
{
    Wait4_opts r{ 0, proc::No_pid, false };
    const auto want = static_cast<lib::i64>(a0);
    const lib::u64 opts = a2;
    if (want < -1 || (opts & ~(1ull | 2ull | 8ull)) != 0) {
        r.err = -22;                                                      // -EINVAL
        return r;
    }
    r.target = (want > 0) ? static_cast<proc::Pid>(want) : proc::No_pid;
    r.nohang = (opts & 1ull) != 0;
    // `a2` 的其它位要在日志里显式登记，而不只是写在代码注释里：
    // `WUNTRACED(2)`/`WCONTINUED(8)` 在 v1 不可能有可报告的状态变化
    // （我们从不停止/继续子进程），所以"接受并忽略"是语义等价 ——
    // 但它必须在日志里看得见，否则"未支持"与"没有变化"就分不清了。
    if ((opts & (2ull | 8ull)) != 0) {
        lib::kprintf("[m0] wait4: options=0x%x（WUNTRACED/WCONTINUED：v1 从不停止子进程"
                     " ⇒ 无可报告的状态变化，按等价语义处理）\n",
                     static_cast<unsigned long>(opts));
    }
    return r;
}

/* 阶段二：把 wait 状态写回用户内存（0 表示成功，-14 表示用户指针不可写）。 */
static lib::i64 wait4_write_status(lib::u64 status_va, lib::u64 code) noexcept
{
    if (status_va == 0) { return 0; }
    if (!vm::user_ok(status_va, 4, true)) { return -14; }
    const lib::u8 st[4] = { static_cast<lib::u8>(code & 0xFF),
                            static_cast<lib::u8>((code >> 8) & 0xFF), 0, 0 };
    arch::copy_to_user(status_va, st, 4);
    return 0;
}

/* 阶段三：收尸 + 回收它持有的 fd 与已死的执行体槽位。 */
static void wait4_reclaim(proc::Pid z) noexcept
{
    //  收尸之前先把它的 fd 收掉：被信号杀死的进程走不到 `exit`
    // 系统调用（它由 `deliver_signal` 直接 `sched::exit_current`），
    // 于是它持有的管道端只能在这里回收。
    release_all_fds(z);
    proc::reap(z);
    // 收尸之后立刻回收已死的执行体槽位：不然一个批次里 fork
    // 超过 `Max_entities` 就开始失败（容量探针实测卡在第 15 次）。
    const lib::usize freed = sched::reclaim_dead();
    if (freed != 0) {
        lib::kprintf("[m0] sched: 回收 %u 个已死执行体（在册 %u/%u，峰值 %u）\n",
                     static_cast<unsigned long>(freed),
                     static_cast<unsigned long>(sched::entities_in_use()),
                     static_cast<unsigned long>(sched::Max_entities),
                     static_cast<unsigned long>(sched::entities_peak()));
    }
}

/* 阶段四之一：收到一个僵尸（写回状态 + 收尸），返回它的 pid；失败返回负 errno。 */
static lib::i64 wait4_reap_one(proc::Pid z, lib::u64 status_va) noexcept
{
    //  POSIX 的 wait 状态统一由 `exit_status_of` 给出：
    // 正常退出时退出码在 8..15 位；被信号杀死时低 7 位是信号号（WIFSIGNALED）。
    const u64 code = proc::exit_status_of(z);
    const lib::i64 w = wait4_write_status(status_va, code);
    if (w != 0) { return w; }
    wait4_reclaim(z);
    return static_cast<lib::i64>(z);
}

/* 阶段四之二：扫描可回收的子进程；`nohang` 为假时让出并重试，这就是 v1 的"阻塞"。 */
static lib::i64 wait4_scan(proc::Pid me, proc::Pid target, bool nohang, lib::u64 status_va) noexcept
{
    for (;;) {
        const auto z = proc::find_zombie_child(me, target);
        if (z.has_value()) { return wait4_reap_one(z.value(), status_va); }
        if (!proc::has_children(me)) { return static_cast<lib::i64>(-10); }  // -ECHILD
        if (nohang) { return 0; }                // F4：WNOHANG 不阻塞，无事回 0
        sched::yield();                         // v1 的"阻塞"：让出，稍后再看
    }
}

/* 编排：解析参数 -> 校验子进程归属 -> 扫描。 */
[[nodiscard]] static lib::i64 do_wait4(lib::u64 a0, lib::u64 a1, lib::u64 a2) noexcept
{
    // 必须读第一个参数（pid）与第三个参数（options）：两个都不读的实现会让
    // 带具体 pid 的等待（`wait4(9999)`）返回别的子进程（实测回到 2）、
    // 让 `WNOHANG` 阻塞。语义（Linux）：
    //   · `a0 > 0`：只等那个 pid；不是自己的孩子回 `-ECHILD`；已经收过也回 `-ECHILD`；
    //   · `a0 == -1` 或 `0`：任意子进程（v1 没有进程组，`0` 与 `-1` 等价）；
    //   · `a0 < -1`：进程组等待，v1 不支持，回 `-EINVAL`（不假装支持）；
    //   · `a2 & WNOHANG(1)`：有僵尸立刻收，没有立刻回 `0`（不阻塞）；
    //     `WUNTRACED(2)`/`WCONTINUED(8)` v1 接受并忽略（我们从不停止/继续子进程，
    //     语义上等价于"没有可报告的状态变化"）；其它位回 `-EINVAL`。
    const auto me = proc::current();
    const auto o = wait4_parse_opts(a0, a2);
    if (o.err != 0) { return o.err; }
    if (o.target != proc::No_pid && proc::find_child(me, o.target) == proc::No_pid) {
        return static_cast<lib::i64>(-10);                              // -ECHILD
    }
    return wait4_scan(me, o.target, o.nohang, a1);
}

/* ---- clone 的阶段（批次 12 拆出）----
 * 原为一个 117 行的 case。拆成 7 个函数后，判断、errno、顺序、日志文本一字未改，
 * 只是把「构造」与「失败时回收」分开写。失败路径的回收顺序仍是原顺序：
 * 地址空间 -> trap 栈（进程表满时）-> abandon（调度实体登记失败时）。
 * 行号映射见本批次提交信息。
 */

[[nodiscard]] static lib::Optional<proc::Snapshot> clone_snapshot(proc::Pid me) noexcept
{
    // 原第 8-14 行。取快照；失败时打日志，-EAGAIN 由调用方回。
    auto ms = proc::get(me);
    if (!ms.has_value()) {
        lib::kprintf("[m0] clone: pid=%u 无快照\n", static_cast<unsigned long>(me));
    }
    return ms;
}

[[nodiscard]] static lib::Result<vm::Address_space, vm::Map_err> clone_copy_pages(const proc::Snapshot& s0) noexcept
{
    // 原第 16-23 行。
    auto as = proc::copy_user_pages(s0.as);
    if (!as.has_value()) {
        lib::kprintf("[m0] clone: 复制用户页失败（frames_free=%u）\n",
                     static_cast<unsigned long>(vm::frames_free()));
    }
    return as;
}

[[nodiscard]] static lib::Optional<vm::Phys_addr> clone_trap_stack() noexcept
{
    // 原第 25-34 行：分配连续帧并【先清零】（防御性清零，代价 2 页）。
    const auto tstack = vm::alloc_frame_run(proc::Trap_stack_pages);
    if (tstack.has_value()) {
        for (lib::usize i = 0; i < proc::Trap_stack_pages; ++i) {
            arch::zero_page_pa(tstack.value().raw + i * vm::PAGE_SIZE);
        }
    }
    return tstack;
}

static void clone_copy_frame(const proc::Snapshot& s0, lib::u64 frame_va, lib::u64 sepc) noexcept
{
    // 原第 44-58 行。抄的必须是 sizeof(Trap_frame) 字节（68 个字）而不是只抄到 sstatus：
    // fork 要继承 FP 状态（POSIX），少抄那 34 个字会让子进程的 f0-f31 全是新帧残值。
    // @see ADR-0020
    for (lib::u64 k = 0; k < sizeof(arch::Trap_frame) / 8; ++k) {
        arch::store_u64(frame_va + k * 8, arch::load_u64(s0.frame_va + k * 8));
    }
    arch::store_u64(frame_va + 80, 0);              // a0 = 0：子进程从 clone 返回 0
    //  子进程必须从 ecall 的下一条指令恢复（照抄会让它把 clone 再执行一遍）。
    arch::store_u64(frame_va + 256, sepc + 4);
}

[[nodiscard]] static proc::Pid clone_register(proc::Pid me, const proc::Snapshot& s0,
                                              vm::Address_space as, lib::u64 frame_va,
                                              vm::Phys_addr tstack) noexcept
{
    // 原第 60-69 行。失败回 No_pid，回收由调用方做（登记本身也失败了，没有 dtor）。
    const auto cpid = proc::create_child(me, as, s0.entry, s0.stack_top, frame_va, tstack.raw);
    if (cpid == proc::No_pid) {
        lib::kprintf("[m0] clone: 进程表满（Max_procs=%u）\n",
                     static_cast<unsigned long>(proc::Max_procs));
    }
    return cpid;
}

static void clone_inherit(proc::Pid me, proc::Pid cpid) noexcept
{
    // 原第 71-86 行。顺序：先镜像父空间，再铸自己的；cwd 随 fork 继承（POSIX）。
    proc::inherit_caps(me, cpid);
    proc::mint_self_cap(cpid);
    proc::copy_cwd(me, cpid);
    const auto ist = proc::last_inherit_stat();
    if (ist.blocked != 0 || ist.gen_kept != 0) {
        lib::kprintf("[m0] caps: 继承 %u 项，其中目标被占 %u 项、代数不一致 %u 项"
                     "（不一致的 Slot_id 在子进程里会失效）\n",
                     static_cast<unsigned>(ist.copied),
                     static_cast<unsigned>(ist.blocked),
                     static_cast<unsigned>(ist.gen_kept));
    }
}

[[nodiscard]] static bool clone_schedule(proc::Pid cpid) noexcept
{
    // 原第 88-101 行。失败时已 abandon 子进程（否则 has_children 恒为真，父进程空转）。
    const auto ent = sched::spawn(&user_entry_fn, "user");
    if (!ent.has_value()) {
        lib::kprintf("[m0] clone: sched::spawn 失败（在册 %u/%u，峰 %u）\n",
                     static_cast<unsigned long>(sched::entities_in_use()),
                     static_cast<unsigned long>(sched::Max_entities),
                     static_cast<unsigned long>(sched::entities_peak()));
        proc::abandon(cpid);
        return false;
    }
    proc::bind(ent.value(), cpid);
    return true;
}

static void clone_fd_table(proc::Pid me, proc::Pid cpid) noexcept
{
    // 原第 103-111 行。fd 表随 fork 过去（POSIX）；能力继承已由 inherit_caps 做过。
    // @see ADR-0012
    for (lib::u64 k = 0; k < proc::Max_fds; ++k) {
        const auto d = proc::fd_get(me, k);
        if (d.has_value() && d.value().used) { proc::fd_set(cpid, k, d.value()); }
    }
}

[[nodiscard]] static lib::i64 do_clone(lib::u64 sepc) noexcept
{
    const auto me = proc::current();
    const auto ms = clone_snapshot(me);
    if (!ms.has_value()) { return -11; }                     // -EAGAIN
    const auto s0 = ms.value();

    //  复制用户页（含栈），因此子进程的栈已经是副本了，不能再 map_user_stack：
    // 那会往同一个 USER_STACK_BASE 再映射一次，必然失败（Already_mapped）。
    auto as = clone_copy_pages(s0);
    if (!as.has_value()) { return -12; }                     // -ENOMEM

    const auto tstack = clone_trap_stack();
    if (!tstack.has_value()) {
        lib::kprintf("[m0] clone: trap 栈分配失败（frames_free=%u）\n",
                     static_cast<unsigned long>(vm::frames_free()));
        proc::free_user_pages(as.value());                   // 刚复制出来的地址空间不能泄漏
        return -12;
    }
    //  子进程的 trap 栈：Trap_stack_pages 页连续帧，帧放在栈顶之下 sizeof(Trap_frame) 字节。
    const lib::u64 ttop     = proc::trap_stack_top(tstack.value());
    const lib::u64 frame_va = ttop - sizeof(arch::Trap_frame);

    clone_copy_frame(s0, frame_va, sepc);

    const auto cpid = clone_register(me, s0, as.value(), frame_va, tstack.value());
    if (cpid == proc::No_pid) {
        proc::free_user_pages(as.value());
        vm::free_frame_run(tstack.value(), proc::Trap_stack_pages);
        return -11;                                          // -EAGAIN
    }

    clone_inherit(me, cpid);
    if (!clone_schedule(cpid)) { return -11; }

    clone_fd_table(me, cpid);
    return static_cast<lib::i64>(cpid);                      // 父进程拿到子进程 pid
}


/* ---- openat 的阶段（批次 12 拆出）----
 * 原为一个 176 行的 case。拆成 9 个函数后，判断、errno、顺序、日志文本一字未改；
 * 状态用四个小 struct 传（不用输出参数，参见 S4.7 的 F9）。
 * 行号映射见本批次提交信息。
 */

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

/* 把 src 拷进 dst（不超过 cap-1 字节并补零）。原第 44-45 行的循环内联在那里。 */
static void openat_copy_dir(char* dst, lib::usize cap, const char* src) noexcept
{
    lib::usize k = 0;
    while (src[k] != 0 && k + 1 < cap) { dst[k] = src[k]; ++k; }
    dst[k] = 0;
}

/* 原第 36-48 行：相对路径从当前工作目录开始；起点不在根上时按派生口径授权。 */
[[nodiscard]] static Openat_cwd openat_cwd_base(proc::Pid me, const char* rel) noexcept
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

/* 原第 29-62 行：确定"从哪个目录开始"，并拼出绝对路径。 */
[[nodiscard]] static Openat_where openat_where(proc::Pid me, lib::u64 a0, const char* rel) noexcept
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

/* 原第 64-93 行：父目录必须存在，而且要用父目录的能力去授权。 */
[[nodiscard]] static Openat_perm openat_perm_of(proc::Pid me, const Openat_where& w) noexcept
{
    Openat_perm p;
    char parent[fs::Cpio_max_name]{}, base[fs::Cpio_max_name]{};
    if (!path_split(w.full, parent, sizeof(parent), base, sizeof(base))) {
        p.err = -36; return p;
    }
    if (!fs::is_dir(parent)) { p.err = -2; return p; }                    // -ENOENT

    auto& sp = proc::space_of(me);
    const auto may_on = [&sp](lib::Slot_id c, fs::Dir_obj::R r) {
        return sp.usable_raw(c, cap::Kind::Dir, static_cast<lib::u16>(r), lib::GAll.mask);
    };
    //  路径每走一层就要那一层的能力。起点那份是调用者的（根能力或 dirfd 的能力）；
    // 一旦跨进子目录，能拿到的只是派生出来的目录能力，按派生基线它只有
    // `Lookup` 与 `Read` —— 于是"读子目录里的文件"可以，"在子目录里创建或改写"
    // 不可以。这条正好是"未持 `Dir::Write` 时写既有文件回 EACCES"的落点。
    const auto snap = proc::get(me);
    const bool same_dir    = str_eq(parent, w.base_dir);
    const bool parent_root = str_eq(parent, "/");
    lib::Slot_id parent_cap = w.dir_cap;
    bool derived = w.base_derived;
    if (!same_dir) {
        if (parent_root && snap.has_value() && !w.base_derived) {
            parent_cap = snap.value().root_dir_cap;
        } else {
            derived = true;
        }
    }
    p.parent_cap = parent_cap;
    p.derived    = derived;
    p.p_lookup   = may_on(parent_cap, fs::Dir_obj::R::Lookup);
    p.p_write    = !derived && may_on(parent_cap, fs::Dir_obj::R::Write);
    p.p_create   = !derived && may_on(parent_cap, fs::Dir_obj::R::Create);
    return p;
}

/* 原第 132-135 行：截断（只在覆盖层条目上）。返回 0 或负 errno。 */
[[nodiscard]] static lib::i64 openat_truncate(lib::u64 entry) noexcept
{
    const auto t = fs::overlay_truncate(entry);
    return t.has_value() ? 0 : -5;                                       // -EIO
}

/* 原第 129-140 行：拿到既有条目的号。返回 >= 0 是条目号，< 0 是 errno。 */
/* 原第 129-140 行：拿到既有条目的号。
 * 注意：条目号不能用"负数即错误"的哨兵 —— overlay_open 返回的是 Overlay_tag | idx
 * （带高位标签），转成有符号数就是负数，会把合法条目误判成 errno。本批次第一次提交
 * 正是踩了这个，被 b3 的 openat 判据抓到。所以用结构体把条目号与错误分开。 */
struct Openat_entry {
    lib::u64 entry = 0;
    lib::i64 err = 0;
};

[[nodiscard]] static Openat_entry openat_file_entry(const Openat_where& w, const Openat_req& req,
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

/* 原第 107-118 行：目标是目录。 */
[[nodiscard]] static lib::i64 openat_existing_dir(proc::Pid me, const Openat_where& w,
                                                  const Openat_req& req) noexcept
{
    if (req.wr || req.want_trunc) { return -21; }                         // -EISDIR
    //  目录 fd 拿到的是派生的目录能力：派生基线只给 `Lookup` 与 `Read`，
    // 于是拿这个 fd 去创建或改写子项会被拒 —— 那正是模型在工作。
    lib::u64 did = 0;
    if (!dir_id_of(w.full, &did)) { return -2; }
    const lib::u64 fd = install_fd<fs::Dir_obj, fs::Dir_lookup_read>(
        me, proc::Fd_kind_dir, did, req.o_cloexec, 0, false);
    if (fd == 0) { return -24; }                                          // -EMFILE
    return static_cast<lib::i64>(fd);
}

/* 原第 103-157 行：目标已存在（非目录）。 */
[[nodiscard]] static lib::i64 openat_existing(proc::Pid me, const Openat_where& w,
                                              const Openat_req& req, const Openat_perm& p,
                                              bool target_is_dir,
                                              const lib::Result<lib::u64, fs::Fs_err>& ov) noexcept
{
    if (req.want_creat && req.want_excl) { return -17; }
    if (!p.p_lookup) { return -13; }
    if (target_is_dir) { return openat_existing_dir(me, w, req); }
    if (req.want_dir) { return -20; }
    /* 写意图先过权利：缺 Write 是 -EACCES，与存储是不是只读无关。 */
    if (req.wr && !p.p_write) { return -13; }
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
    const bool can_write = p.p_write;
    const lib::u64 fd = can_write
        ? install_fd<fs::File_obj, fs::File_read_write>(me, proc::Fd_kind_file, entry,
                                                        req.o_cloexec, init_off, true)
        : install_fd<fs::File_obj, fs::File_read_only>(me, proc::Fd_kind_file, entry,
                                                       req.o_cloexec, init_off, true);
    if (fd == 0) { return -24; }
    return static_cast<lib::i64>(fd);
}

/* 原第 159-175 行：新建，需要 `Dir::Create`。 */
[[nodiscard]] static lib::i64 openat_create(proc::Pid me, const Openat_where& w,
                                            const Openat_req& req, const Openat_perm& p,
                                            lib::u64 mode) noexcept
{
    if (!req.want_creat) { return -2; }                                   // -ENOENT
    if (!p.p_create) { return -13; }                                      // -EACCES
    const auto now = static_cast<lib::u32>(arch::read_time() / 10'000'000ull);
    const auto made = fs::overlay_create(w.full, static_cast<lib::u32>(mode), now);
    if (!made.has_value()) {
        return (made.error() == fs::Fs_err::No_space) ? -28 : -5;         // -ENOSPC / -EIO
    }
    /* 新建的对象拿该类型的全部权利（派生基线里唯一不受上限约束的一行）。 */
    const lib::u64 fd = install_fd<fs::File_obj, fs::File_obj::full()>(
        me, proc::Fd_kind_file, made.value(), req.o_cloexec, 0, true);
    if (fd == 0) { return -24; }
    return static_cast<lib::i64>(fd);
}

/* 原第 1-176 行：编排。flags 解析留在本函数（它是 case 的第一段）。 */
[[nodiscard]] static lib::i64 do_openat(lib::u64 a0, lib::u64 a1, lib::u64 a2, lib::u64 a3) noexcept
{
    constexpr lib::u64 kO_WRONLY = 1, kO_RDWR = 2, kO_CREAT = 0x40, kO_EXCL = 0x80,
                      kO_TRUNC = 0x200, kO_APPEND = 0x400, kO_DIRECTORY = 0x1'0000;
    const lib::u64 acc = a2 & 3;
    if (acc == 3) { return -22; }
    Openat_req req;
    req.wr          = (acc == kO_WRONLY || acc == kO_RDWR);
    req.want_creat  = (a2 & kO_CREAT) != 0;
    req.want_excl   = (a2 & kO_EXCL) != 0;
    req.want_trunc  = (a2 & kO_TRUNC) != 0;
    req.want_append = (a2 & kO_APPEND) != 0;
    req.want_dir    = (a2 & kO_DIRECTORY) != 0;
    req.o_cloexec   = (a2 & 0x8'0000ull) != 0;

    char rel[fs::Cpio_max_name]{};
    if (!read_user_cstr_checked(a1, rel, sizeof(rel))) { return -14; }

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


void on_user_ecall(arch::Trap_frame& f) noexcept
{
    const u64 nr = f.x[17];                     // a7 = 系统调用号
    const u64 a0 = f.x[10];
    const u64 a1 = f.x[11];
    const u64 a2 = f.x[12];
    const u64 a3 = f.x[13];
    const u64 a4 = f.x[14];

    switch (nr) {
    case Nr_execve: {
        char path[fs::Cpio_max_name]{};
        if (!read_user_cstr_checked(a0, path, sizeof(path))) {
            f.x[10] = static_cast<u64>(-14); break;                          // -EFAULT
        }

        const auto e = fs::open(path);
        if (!e.has_value()) { f.x[10] = static_cast<u64>(-2); break; }        // -ENOENT
        const auto span = fs::entry_span(e.value());
        if (!span.has_value()) { f.x[10] = static_cast<u64>(-8); break; }     // -ENOEXEC

        //  B1：真的把 `argv`/`envp` 读进来 —— 必须趁现在（旧地址空间还在）
        //
        // `too_big` 覆盖两条静默截断（单条字符串超 `Arg_max_len`、条数超 `Max_args`）。
        // 修前两者都只表现为"多出来的部分不见了"，用户侧拿不到任何信号；这里按 Linux 回
        // `-E2BIG`(-7) 并打一条自解释日志（哪一侧、上限是多少）。
        Arg_list args{};
        Arg_list envs{};
        bool args_big = false;
        bool envs_big = false;
        bool args_many = false;
        bool envs_many = false;
        if (!read_arg_list(a1, args, g_arg_store, &args_big, &args_many)) {
            f.x[10] = static_cast<u64>(-14); break;
        }
        if (!read_arg_list(a2, envs, g_env_store, &envs_big, &envs_many)) {
            f.x[10] = static_cast<u64>(-14); break;
        }
        if (args_big || envs_big) {
            //  日志必须说清是哪一侧越界（条数太多 / 单条太长）：
            // 两种越界的修法完全不同，而读日志的人看不到用户的那块内存。
            const bool mny = args_big ? args_many : envs_many;
            lib::kprintf("[m0] execve: %s 超限（%s）：已读 %u 条、条数上限 %u；单条上限 %u 字节"
                         " ⇒ -E2BIG(-7)（不静默截断）\n",
                         args_big ? "argv" : "envp",
                         mny ? "条数太多" : "单条太长",
                         static_cast<unsigned long>(args_big ? args.count : envs.count),
                         static_cast<unsigned long>(Max_args),
                         static_cast<unsigned long>(Arg_max_len));
            f.x[10] = static_cast<u64>(-7);                       // -E2BIG
            break;
        }

        if (!exec_into(span.value(), f, args, envs)) { f.x[10] = static_cast<u64>(-8); break; }
        // 兑现 `FD_CLOEXEC`（POSIX）：只在成功之后。
        // 失败路径不关任何 fd —— 与 Linux 一致，否则一次失败的 exec 会带走调用者的 fd。
        close_cloexec_fds(proc::current());
        // 自解释日志：哪条路径被 exec、进了哪个入口、argc 是多少。
        lib::kprintf("[m0] execve: pid=%u -> %s (entry=0x%x argc=%u)\n",
                     static_cast<unsigned long>(proc::current()), path,
                     static_cast<unsigned long>(f.sepc),
                     static_cast<unsigned long>(args.count));
        return;                                     // 成功：sepc/sp 已改，正常 sret
    }

    case Nr_write: {
        f.x[10] = static_cast<u64>(do_write(a0, a1, a2)); break;
    }
    case Nr_writev: {
        f.x[10] = static_cast<u64>(do_writev(a0, a1, a2)); break;
    }
    case Nr_readv: {
        f.x[10] = static_cast<u64>(do_readv(a0, a1, a2)); break;
    }
    case Nr_brk:
        f.x[10] = static_cast<u64>(do_brk(a0));
        break;

    case Nr_mmap:
        //  mmap(addr, len, prot, flags, fd, off) —— v1 只做匿名映射：
        // 其余参数一律忽略（没有文件映射、没有共享）。
        f.x[10] = static_cast<u64>(do_mmap(a1));
        break;

    case Nr_munmap:
        f.x[10] = static_cast<u64>(do_munmap(a0, a1));
        break;

    case Nr_clone: {
        f.x[10] = static_cast<u64>(do_clone(f.sepc)); break;
    }


    case Nr_openat: {
        f.x[10] = static_cast<u64>(do_openat(a0, a1, a2, a3)); break;
    }
    case Nr_read: {
        f.x[10] = static_cast<u64>(do_read(a0, a1, a2)); break;
    }
    case Nr_pipe2: {
        f.x[10] = static_cast<u64>(do_pipe2(a0));
        break;
    }
    case Nr_socketpair: {
        f.x[10] = static_cast<u64>(do_socketpair(a3));
        break;
    }

    case Nr_sendmsg: {
        f.x[10] = static_cast<u64>(do_sendmsg(a0, a1)); break;
    }
    case Nr_recvmsg: {
        f.x[10] = static_cast<u64>(do_recvmsg(a0, a1)); break;
    }
    case Nr_sched_yield:
        //  主动让出。v1 的阻塞式原语（`recvmsg` 空队列）返回 `-EAGAIN`，
        // 所以要"等"就得让出后重试 —— 这正是 `sched_yield` 的用处。
        sched::yield();
        f.x[10] = 0;
        break;
    case Nr_kill: {
        f.x[10] = static_cast<u64>(do_kill(a0, a1)); break;
    }
    case Nr_rt_sigaction: {
        f.x[10] = static_cast<u64>(do_rt_sigaction(a0, a1, a2, a3)); break;
    }
    case Nr_rt_sigprocmask: {
        f.x[10] = static_cast<u64>(do_rt_sigprocmask(a0, a1, a2));
        break;
    }

    case Nr_rt_sigreturn: {
        // 信号返回的唯一路径（第 633 行的原文，参见 S5.3）。
        // 恢复的上下文就是一个 `Trap_frame`（`sizeof` = 544 字节，含 FP），
        // 所以这里只是整份抄回去 —— 不需要任何地址换算，也没有第二套布局要维护。
        lib::u8 ctx[sizeof(arch::Trap_frame)]{};
        // 上下文指针来自用户栈上的 `sp`，必须先校验：不然用户可以指着内核内存，
        // 让内核替它把那 544 字节"恢复"进寄存器。
        if (!vm::user_ok(f.x[2], sizeof(ctx), false)) { f.x[10] = static_cast<u64>(-14); break; }
        arch::copy_from_user(ctx, f.x[2], sizeof(ctx));      // 从用户栈读
        for (lib::u64 i = 0; i < 32; ++i) { f.x[i] = rd_le64(ctx + i * 8); }
        f.sepc    = rd_le64(ctx + 256);
        // 净化 `sstatus`：只接受"回 U 模式"这一种结果。
        // 原样写回的话用户能把 SPP 置 1，于是 `sret` 落到 S 模式，也就是特权逃逸。
        // Linux 的 `restore_sigcontext` 同样重整 `mstatus`，只接受用户可见的位。
        {
            // 纵深防御：这里是白名单掩码，不是"只清 SPP"。
            // `ss & ~SPP` 那种写法会把用户写回的任意 sstatus 位（例如 `SUM`）
            // 照单全收；Linux 的 `restore_sigcontext` 只接受用户可见的那几位。
            // 这里承诺的子集：SPIE(1<<5)、FS(3<<13)、SUM(1<<18)、MXR(1<<19)、UXL(3<<32)。
            // `SPP` 不在掩码里，恒为 0，因此 `sret` 必回 U 模式 —— 那是特权逃逸的根因。
            constexpr lib::u64 k_user_visible = (1ull << 5) | (3ull << 13) | (1ull << 18)
                                              | (1ull << 19) | (3ull << 32);
            lib::u64 ss = rd_le64(ctx + 264) & k_user_visible;
            ss |= (1ull << 5);                               // SPIE：回到 U 后 S 模式中断仍开着
            ss |= (3ull << 13);                              // FS = Dirty（ADR-0020）
            f.sstatus = ss;
        }
        // FP 也属于"被保存/恢复的上下文"，跟着帧长一起搬。
        // @see ADR-0020
        for (lib::u64 i = 0; i < 32; ++i) { f.f[i] = rd_le64(ctx + 272 + i * 8); }
        f.fcsr = rd_le64(ctx + 528);
        return;                                              // 不推进 sepc
    }
    case Nr_utimensat: {
        f.x[10] = static_cast<u64>(do_utimensat(a0, a1, a2, a3)); break;
    }
    case Nr_getdents64: {
        f.x[10] = static_cast<u64>(do_getdents64(a0, a1, a2));
        break;
    }
    case Nr_newfstatat: {
        f.x[10] = static_cast<u64>(do_newfstatat(a1, a2)); break;
    }
    case Nr_close: {
        f.x[10] = static_cast<u64>(do_close(a0)); break;
    }
    case Nr_wait4: {
        f.x[10] = static_cast<u64>(do_wait4(a0, a1, a2)); break;
    }
    /* ================= 由 busybox 的 ENOSYS 报告驱动补上的一批系统调用 ================= */

    case Nr_getpid:
        f.x[10] = proc::current();
        break;

    case Nr_getppid:
        {
            const auto snap = proc::get(proc::current());
            f.x[10] = snap.has_value() ? snap.value().parent : 0;
        }
        break;

    case Nr_set_tid_address:
        //  返回当前 tid（不是 0）：musl 的 `__init_tp` 把返回值存进 TCB 的 `td->tid`，
        // 随后 `raise()` 从 `tp-168` 读它再发 `tkill`。回 0 会让信号路径断掉。
        f.x[10] = proc::current();
        break;

    case Nr_getcwd:
        f.x[10] = static_cast<u64>(do_getcwd(a0, a1));
        break;

    case Nr_chdir:
        f.x[10] = static_cast<u64>(do_chdir(a0));
        break;

    case Nr_mkdirat:
        f.x[10] = static_cast<u64>(do_mkdirat(a0, a1, a2));
        break;

    case Nr_unlinkat:
        f.x[10] = static_cast<u64>(do_unlinkat(a0, a1, a2));
        break;

    case Nr_renameat2:
        f.x[10] = static_cast<u64>(do_renameat2(a0, a1, a2, a3, a4));
        break;

    case Nr_mprotect:
        f.x[10] = static_cast<u64>(do_mprotect(a0, a1, a2));
        break;

    case Nr_tkill:
        f.x[10] = static_cast<u64>(do_tkill(a0, a1));
        break;

    case Nr_ppoll:
        f.x[10] = static_cast<u64>(do_ppoll(a0, a1));
        break;

    case Nr_dup: {
        f.x[10] = static_cast<u64>(do_dup(a0)); break;
    }

    case Nr_cap_rights_limit: {
        f.x[10] = static_cast<u64>(do_cap_rights_limit(a0, a1)); break;
    }

    case Nr_cap_rights_get: {
        f.x[10] = static_cast<u64>(do_cap_rights_get(a0)); break;
    }

    case Nr_dup3: {
        f.x[10] = static_cast<u64>(do_dup3(a0, a1, a2)); break;
    }

    case Nr_fcntl: {
        f.x[10] = static_cast<u64>(do_fcntl(a0, a1, a2)); break;
    }

    case Nr_lseek: {
        f.x[10] = static_cast<u64>(do_lseek(a0, a1, a2)); break;
    }

    case Nr_fstat: {
        f.x[10] = static_cast<u64>(do_fstat(a0, a1)); break;
    }

    case Nr_ioctl: {
        f.x[10] = static_cast<u64>(do_ioctl(a0, a1, a2)); break;
    }

    case Nr_nanosleep: {
        f.x[10] = static_cast<u64>(do_nanosleep(a0, a1)); break;
    }

    case Nr_clock_gettime: {
        f.x[10] = static_cast<u64>(do_clock_gettime(a0, a1)); break;
    }

    case Nr_uname: {
        f.x[10] = static_cast<u64>(do_uname(a0)); break;
    }

    case Nr_prlimit64: {
        f.x[10] = static_cast<u64>(do_prlimit64(a0, a1, a2, a3));
        break;
    }

    //  ---- `Deny` 表（06-entry §3 的三态：Route / Deny / Unknown）----
    // `-EPERM` 而不是 `ENOSYS`：这些调用永远不会在本内核里成立，
    // 把它们混进 `ENOSYS` 统计会掩盖真缺口，也会让 busybox 走错分支
    // （"系统调用不存在" vs "权限不允许"）。
    case 53:   // fchmodat
    case 54:   // fchownat
    case 55:   // fchown
    case 143:  // setregid
    case 144:  // setgid
    case 145:  // setreuid
    case 146:  // setuid
    case 147:  // setresuid
    case 149:  // setresgid
    case 51:   // chroot
    case 161:  // sethostname
    case 162:  // setdomainname
    case 166:  // umask
        f.x[10] = static_cast<u64>(-1);          // -EPERM
        break;

    case Nr_exit_group:
        // 单线程下它与 `exit` 的语义完全相同（busybox 的 musl 出口走的是这条）。
        // 必须紧挨着 `case Nr_exit:`：它靠 fallthrough 落到同一份实现上，
        // 中间隔了别的 case 就会静默变成"返回别的值" —— 曾经把它插在
        // `case Nr_getpid` 前面，于是 `exit_group` 变成了"返回 pid"，
        // 症状是子进程永远不退出、父进程的等待循环无限自旋。
    case Nr_exit:
        g_exited = true;
        g_exit_code = a0;
        proc::mark_zombie(proc::current(), a0);     // 让父进程的 wait4 能看到
        //  退出前把自己的 fd 收干净。管道端必须在这里回收：
        // `close` 是通道唯一的回收路径，而退出的进程不会再调 `close` ——
        // 不回收的话它持有的每一个管道端都永久占住一个通道槽位
        // （实测：跑完十几条带管道的命令之后 `pipe2` 开始回 `-ENFILE`，
        // 而"通道表满"本来只在极端情形下才该出现）。
        release_all_fds(proc::current());
        lib::kprintf("[m0] user: exit(%u), ecalls=%u, exceptions=%u\n",
                     static_cast<unsigned long>(a0),
                     static_cast<unsigned long>(arch::ecall_count()),
                     static_cast<unsigned long>(arch::exception_count()));
        sched::exit_current();              // 不返回
        break;
    default:
        // 未知编号必须回 `-ENOSYS`（不能改成 EINVAL/EPERM）：libc 的降级路径
        // 依赖它 —— `clone3` 回落到 `clone`、`statx` 回落到 `newfstatat`、
        // `openat2` 回落到 `openat`：带版本号或新变体的那些调用会各自回落到
        // 更老的一个，都是靠这个信号驱动的。
        lib::kprintf("[m0] user: ENOSYS nr=%u (%s)\n", static_cast<unsigned long>(nr),
                     syscall_name(nr));
        f.x[10] = static_cast<u64>(-38);    // ENOSYS
        break;
    }

    /* `ecall` 是 4 字节指令：不推进 `sepc` 就会原地打转 */
    f.sepc += 4;

    //  信号的唯一投递点：系统调用的收尾，且在所有 `f.x[…]` 写入之后。
    //
    // 为什么不能放在调度切换钩子里（M0-17 实测踩到）：被投递的进程当时正停在系统调用中间，
    // 它被换回来后会继续跑完收尾，那里写 `f.x[10] = <返回值>` —— 把刚设好的
    // `a0 = 信号号` 覆盖掉。症状是处理器收到的信号号变成系统调用的返回值（实测为 0）。
    //
    // 放这里就同时覆盖两种情况：自送信号（同一次系统调用内），
    // 以及被别的进程在挂起期间杀掉（它下次从系统调用返回时在此投递）。
    if (!deliver_signal(proc::current())) {
        sched::exit_current();          // 不返回
    }
}

//  崩溃路径的机器可读出口（L2 的"失败时吐什么"）。
// 由 `lib::panic` 的 sink 调用，因此它必须在任何控制台输出之前跑完：
// 先落地 80 字节的 panic_rec（宿主可用 QMP 直接取），再经 virtio-serial 的
// emerg_wr 送一行文本 —— 那条通路不需要 virtqueue（崩溃时队列不可信）。
void on_panic() noexcept
{
    dev::Panic_rec r;
    r.scause  = arch::read_scause();
    r.stval   = arch::read_stval();
    r.sepc    = arch::read_sepc();
    r.sstatus = arch::read_sstatus();
    r.satp    = arch::read_satp();
    r.pid     = static_cast<lib::u32>(proc::current());
    r.tid     = static_cast<lib::u32>(tcb::current());
    //  hart 恒为 0，这不是读硬件读出来的：`mhartid` 是 M 模式的 CSR，S 模式读不到；
    // OpenSBI v1.7 的 base 扩展也没有"取 hart id"这个功能（FID 3 是 probe_extension，
    // 实测返回 1，不是 hart 号）。而本内核是单 hart 的：boot.S 在入口处对 a0（hart id）
    // 判过 "bnez a0, .Lpark"，非 0 的 hart 走停机循环。所以这里是"已被引导代码证明的常量"。
    r.hart    = 0;
    r.trap_count = arch::trap_count();
    r.trace_seq  = dev::trace::seq();
    dev::trace::panic(r);
}

//  U 态故障的处理策略：投信号 + 终止该进程，不 panic 内核。
// 由 `arch` 的 `Fault_hook` 调用（组合根在 `boot_seq` 里注册）。
void on_user_fault(arch::Trap_frame& f, lib::u64 scause, lib::u64 stval) noexcept
{
    const auto me = proc::current();

    //  结构化事件（调用点在这里是安全的：寄存器已经由 trap.S 保存）。
    //  stval 的高位会在记录里被截掉，完整值在日志行与 panic_rec 里。
    dev::trace::event(dev::Trace_id::Fault, static_cast<lib::u32>(scause),
                      static_cast<lib::u32>(stval));

    //  Linux 的映射：页错误/访问故障得到 SIGSEGV；非法指令得到 SIGILL；
    // `ebreak` 得到 SIGTRAP；未对齐得到 SIGBUS。
    lib::u32 sig = 11;                                      // SIGSEGV
    switch (scause) {
    case 2:  sig = 4;  break;                               // SIGILL
    case 3:  sig = 5;  break;                               // SIGTRAP
    case 0: case 4: case 6: sig = 7; break;                 // SIGBUS（取指/未对齐）
    default: sig = 11; break;                               // 12/13/14/15/1/5/7 则 SIGSEGV
    }

    lib::kprintf("[m0] user: pid=%u 的 U 态故障 scause=0x%x stval=0x%x sepc=0x%x"
                 " ⇒ 投 SIG%u 并终止该进程（内核继续）\n",
                 static_cast<unsigned long>(me), static_cast<unsigned long>(scause),
                 static_cast<unsigned long>(stval), static_cast<unsigned long>(f.sepc),
                 static_cast<unsigned long>(sig));

    proc::mark_signalled(me, sig);      // 父进程的 wait4 会看到"被信号杀死"
    sched::exit_current();              // 不返回
}

bool exit_happened() noexcept { return g_exited; }
lib::u64 last_exit_code() noexcept { return g_exit_code; }

//  切换执行体时：只有真的换了地址空间才动 `satp`。
// （每次系统调用都 `sfence.vma` 太贵，而且没必要。）
void switch_to_process(tcb::Id next) noexcept
{
    // 目标执行体绑定的 pid；内核实体没有 pid，于是 `No_pid`、于是不动 `satp`。
    const auto pid = static_cast<proc::Pid>(tcb::user_data(next));
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return; }

    if (vm::user_space_root() == snap.value().as.root.raw) { return; }   // 没变就不动
    //  结构化事件：只有真的换了地址空间才记一条（切换钩子每次调度都跑，
    //  全记会在几秒内把 512 条的环形缓冲绕好几圈，把引导期的事件挤掉）。
    dev::trace::event(dev::Trace_id::Switch, static_cast<lib::u32>(pid),
                      static_cast<lib::u32>(next));
    vm::install_user_space(snap.value().as);
}

void user_entry_fn() noexcept
{
    const auto pid = proc::current();
    const auto snap = proc::get(pid);
    if (!snap.has_value()) { return; }
    vm::install_user_space(snap.value().as);
    arch::arch_enter_user(snap.value().frame_va);   // 不返回
}

} // namespace kernel::syscall
