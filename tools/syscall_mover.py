"""把 src/syscall/syscall.cpp 里的顶层定义按【函数名】搬到指定 TU（名字驱动，不用行号）。

@brief L2 拆文件的搬移器：按名字定位顶层定义、连同类型一起搬到目标 TU，并从原文件删除。
@resp   定位（名字 + 花括号配平）、把类型与需要共享的助手提升进 syscall_internal.hpp、
        把子系统实现写进新 TU、从原文件倒序删除；任何一步定位失败就整体不写。
@nonresp 不判断"该搬哪些" —— 分组由人给（本文件末尾的 __main__ 只是当前一批的配置）。
@onfail 定位命中数不等于 1、或花括号不平衡时打印原因并退出，不写任何文件。
@note   为什么不用行号：上一批搬完之后所有行号都失效，第二次就踩了。
        为什么头文件里的函数体要 inline：否则每个包含它的 TU 各定义一份 => 重复定义。
        为什么类型也进头文件：头文件里的入口声明引用了它们。
"""
import re, pathlib, sys

SRC = pathlib.Path('src/syscall/syscall.cpp')

def load():
    return SRC.read_text(encoding='utf-8').split('\n')

def locate(lines, name):
    """返回 (起, 止) 1-based；要求顶层定义（行首无缩进）且签名里含该名字。"""
    # 名字后面必须紧跟 ( 或 <（模板调用），且整行是顶层签名。不需要精确匹配返回类型 —— 
    # 上一版把返回类型写进正则，结果 `lib::i64` 里的数字 6 不在字符类里，全部 0 命中。
    pat = re.compile(r'(?<![A-Za-z0-9_])(?:struct\s+)?' + re.escape(name) + r'\s*[(<{]')
    hits = []
    for i, line in enumerate(lines):
        if not line or line[0].isspace() or line.startswith(('#', '//', '/*', '*', '}')):
            continue
        if pat.search(line):
            hits.append(i)
    if len(hits) != 1:
        return None, f'{name}: 命中 {len(hits)} 处（应为 1）'
    start = hits[0]
    j = start
    while j < len(lines) and '{' not in lines[j]:
        j += 1
    depth = 0
    k = j
    while k < len(lines):
        depth += lines[k].count('{') - lines[k].count('}')
        if depth == 0:
            return (start+1, k+1), None
        k += 1
    return None, f'{name}: 花括号不平衡'

def head_of(lines, a):
    out = []; j = a-1
    while j < len(lines) and '{' not in lines[j]:
        out.append(lines[j].strip()); j += 1
    return ' '.join(out)

def strip_static(t):
    return re.sub(r'^(\[\[nodiscard\]\]\s+)?static\s+', r'\1', t, flags=re.M)

def as_inline(t):
    if t.lstrip().startswith(('template', 'inline')):
        return t
    if t.lstrip().startswith('[[nodiscard]]'):
        return re.sub(r'^(\[\[nodiscard\]\]\s+)', r'\1inline ', t, count=1, flags=re.M)
    return 'inline ' + t

def main(cfg_name, move, promote, tu_name, brief, resp, nonresp, types=()):
    lines = load()
    ranges = {}
    errs = []
    for n in list(move) + list(promote) + list(types):
        r, e = locate(lines, n)
        if e: errs.append(e)
        else: ranges[n] = r
    if errs:
        print('  ✗ 定位失败:', errs); sys.exit(1)
    print(f'  ✓ {len(ranges)} 个函数定位成功')

    hdr_p = pathlib.Path('src/syscall/syscall_internal.hpp')
    hdr = hdr_p.read_text(encoding='utf-8')
    # 本批搬走的类型定义也要进头文件：头文件里的入口声明引用了它们。
    if types:
        tb = []
        for n in types:
            a, b = ranges[n]
            tb.append('\n'.join(lines[a-1:b]) + '\n')
        marker_t = '/* ---- 由各子系统 TU 提供、供分发表调用的入口 ---- */'
        assert marker_t in hdr
        hdr = hdr.replace(marker_t, '/* ---- %s 子系统内的类型 ---- */\n' % cfg_name + '\n'.join(tb) + '\n' + marker_t, 1)
    # promote 的函数体之间可能互相调用（如 exec_into 调 push_arg_block），所以先统一发前向声明，
    # 否则头文件里出现"先用后定义"（本批 proc 组踩过）。
    fwd = []
    for n in promote:
        a, b = ranges[n]
        head = strip_static(head_of(lines, a)).rstrip()
        fwd.append(re.sub(r'\\s*=\\s*[^,)]+', '', head) + ';\n')  # 默认值只能在定义处出现一次
    ipc_hdr_needed = [n for n in promote]
    add = []
    for n in promote:
        a, b = ranges[n]
        body = strip_static('\n'.join(lines[a-1:b]))
        add.append(as_inline(body) + '\n')
    # 插入到"由各子系统 TU 提供"这一行之前
    marker = '/* ---- 由各子系统 TU 提供、供分发表调用的入口 ---- */'
    assert marker in hdr
    hdr = hdr.replace(marker, '\n'.join(fwd) + '\n' + '\n'.join(add) + '\n' + marker, 1)
    # 追加本批的入口声明
    decls = []
    for n in move:
        a, b = ranges[n]
        head = strip_static(head_of(lines, a)).rstrip()
        decls.append(head + (';' if head.endswith('noexcept') else ' noexcept;') + '\n')
    hdr = hdr.rstrip('\n') .rsplit('} // namespace kernel::syscall', 1)
    hdr = hdr[0] + '\n/* ---- %s ---- */\n' % cfg_name + ''.join(decls) + '\n} // namespace kernel::syscall\n'
    hdr_p.write_text(hdr, encoding='utf-8')

    tu = ['/**',
          f' * @brief {brief}',
          f' * @resp   {resp}',
          f' * @nonresp {nonresp}',
          ' * @onfail 语义不符时由 b3 的系统调用判据与 `make test` 报红，不降级为警告。',
          ' * @note   单独成文件是为了消掉 `syscall.cpp` 的 Divergent Change（一个文件因多种无关原因被改）。',
          ' */',
          '#include "syscall_internal.hpp"', '', 'namespace kernel::syscall {']
    for n in list(move):
        a, b = ranges[n]
        tu.append('\n' + strip_static('\n'.join(lines[a-1:b])) + '\n')
    tu.append('\n} // namespace kernel::syscall\n')
    pathlib.Path('src/syscall/' + tu_name).write_text('\n'.join(tu), encoding='utf-8')

    drop = sorted({ranges[n] for n in list(move) + list(promote) + list(types)}, reverse=True)
    keep = list(lines)
    for a, b in drop: del keep[a-1:b]
    SRC.write_text('\n'.join(keep), encoding='utf-8')
    print(f'  ✓ 写出 {tu_name}；syscall.cpp {len(lines)} -> {len(keep)} 行')

if __name__ == '__main__':
    PROC = ['do_clone',
            'clone_snapshot','clone_copy_pages','clone_trap_stack','clone_copy_frame',
            'clone_inherit','clone_schedule','clone_fd_table',
            'do_wait4','wait4_parse_opts','wait4_write_status','wait4_reclaim','wait4_reap_one','wait4_scan',
            'do_rt_sigaction','sigaction_validate','sigaction_write_old','sigaction_install',
            'do_kill','do_rt_sigprocmask','do_prlimit64']
    PROC_PROMOTE = ['exec_into','push_arg_block','read_arg_list','deliver_signal']
    PROC_TYPES = ['Arg_list','Wait4_opts']
    main('proc', PROC, PROC_PROMOTE, 'syscall_proc.cpp',
         '进程与信号子系统的 syscall 实现（clone、wait4、kill、sigaction、prlimit64、execve 的装配）。',
         '实现 clone / wait4 / kill / rt_sigaction / rt_sigprocmask / prlimit64 的语义与错误码，'
         '以及 execve 的用户栈装配与信号投递。',
         '不做分派 —— 分表调度仍留在 `syscall.cpp` 的 `on_user_ecall` 里。',
         types=PROC_TYPES)
