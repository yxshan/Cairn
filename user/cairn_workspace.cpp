/**
 * @brief 预览工作空间清单并以明确的标准句柄运行固定工具。
 * @resp 校验清单、显示资源、确认授权、独占创建结果并在工具成功后同步。
 * @nonresp 授权、同步与引用回收由现有进程和文件接口执行。
 * @onfail 准备和确认失败时不创建结果。创建后的失败报告保留的新结果。
 */
#include "restricted_launch.hpp"

namespace {

constexpr u64 Cwd = static_cast<u64>(-100);
constexpr u64 Path_limit = 256;  // 包括 NUL，与 fs 的路径入口一致。
constexpr u64 Manifest_limit = 1024;
constexpr u64 Open_directory = 0x10000;
constexpr u64 Create_exclusive_write = 1 | 0x40 | 0x80;
constexpr char Image[] = "/bin/busybox";

struct Workspace {
    const char* input = nullptr;
    const char* output_dir = nullptr;
};

u64 address(const void* p) noexcept { return reinterpret_cast<u64>(p); }

u64 length(const char* s) noexcept
{
    u64 n = 0;
    while (s[n] != 0) { ++n; }
    return n;
}

bool equal(const char* a, const char* b) noexcept
{
    while (*a == *b) {
        if (*a == 0) { return true; }
        ++a;
        ++b;
    }
    return false;
}

bool print(u64 fd, const char* text) noexcept
{
    const auto n = length(text);
    return usr::sys3(usr::Nr_write, fd, address(text), n) == static_cast<i64>(n);
}

// 引用标记和字节转义确保显示的路径可区分空格、引号和控制序列。
bool print_path(u64 fd, const char* prefix, const char* path) noexcept
{
    constexpr char hex[] = "0123456789abcdef";
    constexpr u64 Prefix_limit = 64;
    char line[Prefix_limit + Path_limit * 4 + 3]{};
    u64 out = length(prefix);
    if (out >= Prefix_limit) { return false; }
    for (u64 i = 0; i < out; ++i) { line[i] = prefix[i]; }
    line[out++] = '"';
    for (const char* p = path; *p != 0; ++p) {
        const auto byte = static_cast<u8>(*p);
        if (byte < 32 || byte >= 127 || byte == '"' || byte == '\\') {
            line[out++] = '\\';
            line[out++] = 'x';
            line[out++] = hex[byte >> 4];
            line[out++] = hex[byte & 15];
        } else {
            line[out++] = *p;
        }
    }
    line[out++] = '"';
    line[out++] = '\n';
    return print(fd, line);
}

class Open_fd {
public:
    explicit Open_fd(const char* path, u64 flags = 0, u64 directory = Cwd) noexcept
        : number_(usr::sys4(usr::Nr_openat, directory, address(path), flags, 0644)) {}
    Open_fd(const Open_fd&) = delete;
    Open_fd& operator=(const Open_fd&) = delete;
    ~Open_fd() { if (opened()) { (void)usr::sys1(usr::Nr_close, number()); } }
    bool opened() const noexcept { return number_ >= 0; }
    u64 number() const noexcept { return static_cast<u64>(number_); }
    i64 error() const noexcept { return number_; }

private:
    i64 number_;
};

bool ordinary_file(const Open_fd& fd) noexcept
{
    alignas(8) u8 stat[128]{};
    return fd.opened() && usr::sys2(usr::Nr_fstat, fd.number(), address(stat)) == 0
        && (stat[17] & 0xF0) == 0x80;
}

enum class Manifest_status { Ok, Unreadable, Invalid };

i64 read_manifest(const char* path, char (&file)[Manifest_limit + 1]) noexcept
{
    const Open_fd fd(path);
    if (!ordinary_file(fd)) { return -1; }
    u64 used = 0;
    while (used <= Manifest_limit) {
        const auto n = usr::sys3(usr::Nr_read, fd.number(), address(file + used), sizeof(file) - used);
        if (n <= 0) { return n < 0 ? -1 : static_cast<i64>(used); }
        used += static_cast<u64>(n);
    }
    return static_cast<i64>(used);
}

bool absolute_path(const char* path) noexcept
{
    return path[0] == '/' && length(path) < Path_limit;
}

bool store_field(Workspace& workspace, unsigned& fields, const char* key, const char* value) noexcept
{
    unsigned bit = 0;
    if (equal(key, "version") && equal(value, "1")) { bit = 1; }
    if (equal(key, "tool") && equal(value, "copy")) { bit = 2; }
    if (equal(key, "input") && absolute_path(value)) { bit = 4; workspace.input = value; }
    if (equal(key, "output_dir") && absolute_path(value)) { bit = 8; workspace.output_dir = value; }
    if (bit == 0 || (fields & bit) != 0) { return false; }
    fields |= bit;
    return true;
}

bool parse_manifest(char* file, u64 size, Workspace& workspace) noexcept
{
    unsigned fields = 0;
    char* line = file;
    char* field_end = nullptr;
    for (u64 i = 0; i <= size; ++i) {
        const auto byte = static_cast<u8>(file[i]);
        if (i == size && file + i == line) { break; }
        if (i == size || byte == '\n') {
            if (field_end == nullptr) { return false; }
            *field_end = 0;
            file[i] = 0;
            if (!store_field(workspace, fields, line, field_end + 1)) { return false; }
            line = file + i + 1;
            field_end = nullptr;
        } else if (byte < 32 || byte == 127) {
            return false;
        } else if (byte == '=' && field_end == nullptr) {
            field_end = file + i;
        }
    }
    return fields == 15;
}

Manifest_status load(const char* path, char (&file)[Manifest_limit + 1],
                      Workspace& workspace) noexcept
{
    const auto size = read_manifest(path, file);
    if (size < 0) { return Manifest_status::Unreadable; }
    if (size > static_cast<i64>(Manifest_limit)
        || !parse_manifest(file, static_cast<u64>(size), workspace)) { return Manifest_status::Invalid; }
    return Manifest_status::Ok;
}

bool result_path(const char* dir, const char* name, char (&path)[Path_limit]) noexcept
{
    if (*name == 0 || equal(name, ".") || equal(name, "..")) { return false; }
    const auto dir_len = length(dir);
    const auto sep = dir[dir_len - 1] == '/' ? 0u : 1u;
    const auto name_len = length(name);
    if (dir_len + sep + name_len >= sizeof(path)) { return false; }
    for (const char* p = name; *p != 0; ++p) {
        const auto byte = static_cast<u8>(*p);
        if (byte < 32 || byte == 127 || byte == '/') { return false; }
    }
    for (u64 i = 0; i < dir_len; ++i) { path[i] = dir[i]; }
    if (sep != 0) { path[dir_len] = '/'; }
    for (u64 i = 0; i <= name_len; ++i) { path[dir_len + sep + i] = name[i]; }
    return true;
}

bool preview(const Workspace& workspace) noexcept
{
    return print(1, "Tool /bin/busybox cat\n")
        && print_path(1, "Input (read) ", workspace.input)
        && print_path(1, "Output directory ", workspace.output_dir)
        && print(1, "Diagnostics (write) fd 2\n");
}

bool foreground_console() noexcept
{
    constexpr u64 Get_foreground = 0x540F;
    u32 input_group{};
    u32 output_group{};
    u8 termios[36]{};
    const auto group = usr::sys1(usr::Nr_getpgid, 0);
    return group > 0 && usr::sys3(usr::Nr_ioctl, 0, Get_foreground, address(&input_group)) == 0
        && usr::sys3(usr::Nr_ioctl, 1, Get_foreground, address(&output_group)) == 0
        && input_group == group && output_group == group
        && usr::sys3(usr::Nr_ioctl, 0, usr::TCGETS, address(termios)) == 0
        && (termios[12] & 2u) != 0; // ICANON
}

bool confirm() noexcept
{
    // 读一整条规范行，避免拒绝后的尾部字符成为下一条 Shell 命令。
    char reply[512]{};
    const auto count = usr::sys3(usr::Nr_read, 0, address(reply), sizeof(reply));
    return count == 4 && reply[0] == 'y' && reply[1] == 'e' && reply[2] == 's' && reply[3] == '\n';
}

int error(const char* message, int status = 1) noexcept
{
    (void)print(2, message);
    return status;
}

int save_result(const Open_fd& output, const Open_fd& directory, const char* path) noexcept
{
    if (usr::sys1(usr::Nr_fsync, output.number()) != 0) {
        (void)print_path(1, "File sync failed. Result left at ", path);
        return 1;
    }
    if (usr::sys1(usr::Nr_fsync, directory.number()) != 0) {
        (void)print_path(1, "Directory sync failed after file sync. Result left at ", path);
        return 1;
    }
    return print_path(1, "Result saved ", path) ? 0 : 1;
}

int launch_result(const Open_fd& image, const Open_fd& input, const Open_fd& directory,
                  const char* name, const char* path) noexcept
{
    const Open_fd output(name, Create_exclusive_write, directory.number());
    if (!output.opened()) {
        return error(output.error() == -17 ? "Result already exists\n" : "Cannot create result\n");
    }

    const char* argv[]{Image, "cat", nullptr};
    const auto pid = usr::spawn_with_stdio(image.number(), argv, {input.number(), output.number(), 2});
    if (pid < 0) {
        (void)print_path(1, "Launch failed. Result left at ", path);
        return 125;
    }
    const auto status = usr::wait_for_exit(pid);
    if (status < 0) {
        (void)print_path(1, "Wait failed. Result left at ", path);
        return 125;
    }
    if (status != 0) {
        (void)print_path(1, "Tool failed. Partial result may remain at ", path);
        return static_cast<int>(status);
    }
    return save_result(output, directory, path);
}

int run(const Workspace& workspace, const char* name) noexcept
{
    char target[Path_limit]{};
    if (!result_path(workspace.output_dir, name, target)) { return error("Invalid result name or path\n", 2); }
    if (!foreground_console()) { return error("Run requires a foreground console\n"); }
    const Open_fd image(Image);
    if (!image.opened()) { return error("Cannot open tool image\n"); }
    const Open_fd input(workspace.input);
    if (!ordinary_file(input)) { return error("Cannot open regular input file\n"); }
    const Open_fd directory(workspace.output_dir, Open_directory);
    if (!directory.opened()) { return error("Cannot open output directory\n"); }
    if (!preview(workspace) || !print_path(1, "Requested result (write) ", target)
        || !print(1, "Save syncs the result and pending entries in its output directory.\n")
        || !print(1, "Type yes to run: ")) { return error("Cannot display confirmation\n"); }
    if (!confirm()) { (void)print(1, "\nRun cancelled\n"); return 1; }
    return launch_result(image, input, directory, name, target);
}

int command(long argc, char** argv) noexcept
{
    const bool inspect = argc == 3 && equal(argv[1], "inspect");
    const bool execute = argc == 4 && equal(argv[1], "run");
    if (!inspect && !execute) {
        return error("Usage: cairn-workspace inspect MANIFEST | run MANIFEST RESULT_NAME\n", 2);
    }
    char file[Manifest_limit + 1]{};
    Workspace workspace{};
    const auto status = load(argv[2], file, workspace);
    if (status == Manifest_status::Unreadable) { return error("Cannot read workspace manifest\n"); }
    if (status == Manifest_status::Invalid) { return error("Invalid workspace manifest\n", 2); }
    if (inspect) { return preview(workspace) ? 0 : 1; }
    return run(workspace, argv[3]);
}

} // namespace

extern "C" void _start(long argc, char** argv) noexcept
{
    (void)usr::sys1(usr::Nr_exit_group, static_cast<u64>(command(argc, argv)));
    for (;;) {}
}
