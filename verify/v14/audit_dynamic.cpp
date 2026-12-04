/**
 * @brief 独立回归探针：IPC 的字节数与接收缓冲长度语义，以及 mmap 的超大长度边界。
 *
 * 为什么值得单独成文件：这三条都是「返回值或边界看起来对、实际不对」的形状，
 * 主判据（用户态那套验收程序）里没有覆盖。探针只依赖 probe.hpp 的 begin/mark/finish，
 * 结果以进程退出码体现。
 *
 * 四条判据：
 *   一、mmap 的超大长度必须失败（页对齐时加法回绕会让它「成功」且不映射任何页）；
 *   二、sendmsg 成功时返回的是字节数（不是消息内容）；
 *   三、recvmsg 遵守接收向量的长度（用户给一字节缓冲时，缓冲后面不得被写）；
 *   四、recvmsg 的坏指针回错误码，且这一趟不当场丢消息。
 *
 * @resp   起一个 socketpair，按上面的顺序打四条判据，把失败条数作为退出码。
 * @nonresp 不测 ELF 类型、不测进程创建失败时的回收，也不覆盖「消息内容为零」的载荷。
 * @onfail 任何一条不成立就把失败计数加一，退出码非零；不重试、不降级。
 * @note 本文件目前没有接进构建脚本与运行脚本，要手工编进初始内存盘才能跑；
 *       接入是另一件事，这里只保证它与注释门禁相容。
 */
#include "probe.hpp"

extern "C" void _start(long, char**) noexcept
{
    using namespace v14v;
    begin("audit dynamic");
    const i64 huge = usr::sys6(usr::Nr_mmap, 0, ~u64{0}, 3, 0x22, ~u64{0}, 0);
    mark("mmap huge length must fail", huge < 0, huge);
    int sv[2] = {-1, -1};
    const i64 pair = usr::sys4(usr::Nr_socketpair, 1, 1, 0, reinterpret_cast<u64>(sv));
    mark("socketpair", pair == 0, pair);
    if (pair == 0) {
        char input[16] = {'A'};
        u64 siov[2] = {reinterpret_cast<u64>(input), 1};
        u64 sh[7] = {0, 0, reinterpret_cast<u64>(siov), 1, 0, 0, 0};
        char out[16];
        for (int i = 0; i < 16; ++i) { out[i] = 'Z'; }
        u64 riov[2] = {reinterpret_cast<u64>(out), 1};
        u64 rh[7] = {0, 0, reinterpret_cast<u64>(riov), 1, 0, 0, 0};
        const i64 s = usr::sys3(usr::Nr_sendmsg, sv[0], reinterpret_cast<u64>(sh), 0);
        mark("sendmsg returns byte count", s == 1, s);
        const i64 r = usr::sys3(usr::Nr_recvmsg, sv[1], reinterpret_cast<u64>(rh), 0);
        mark("recvmsg returns byte count", r == 1, r);
        bool intact = out[0] == 'A';
        for (int i = 1; i < 16; ++i) { intact = intact && out[i] == 'Z'; }
        mark("recvmsg respects iov length", intact, out[1]);
        (void)usr::sys3(usr::Nr_sendmsg, sv[0], reinterpret_cast<u64>(sh), 0);
        const i64 bad = usr::sys3(usr::Nr_recvmsg, sv[1], Unmapped_va, 0);
        mark("recvmsg bad header EFAULT", bad == -14, bad);
        const i64 again = usr::sys3(usr::Nr_recvmsg, sv[1], reinterpret_cast<u64>(rh), 0);
        mark("recvmsg preserves message on EFAULT", again != -11, again);
    }
    const int result = finish();
    (void)usr::sys1(usr::Nr_exit_group, static_cast<u64>(result));
    for (;;) {}
}
