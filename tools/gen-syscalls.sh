#!/bin/sh
# =============================================================================
# tools/gen-syscalls.sh — 生成 riscv64 syscall 编号表（docs/abi/riscv64-syscalls.tsv）
#
# @brief 从 ABI 权威来源生成 riscv64 系统调用的编号表，并核对几份承诺名单。
#
# @resp   产出 docs/abi/riscv64-syscalls.tsv：表头（来源、快照日期、校验和）、
#         全部系统调用的编号与名字、以及承诺集与 A2 名单的逐项落行；
#         --check 模式下只比对生成结果与磁盘产物的差异。
# @nonresp 不决定编号本身（编号的唯一权威是内核 ABI 头文件，或脚本内嵌的编号快照）；
#         也不改 docs/OS制作标准.md 里的条款 —— 条款与产物的对账失败只会报出来。
# @onfail 退出码分工：0 成功 / 1 漂移或格式不符 / 2 用法错误 / 3 缺少 C 预处理器 /
#         4 承诺项（或 --extra-name）在 ABI 中不存在 / 5 A2 名单意外存在。
#         不静默跳过任何一项：缺失项必须显式成行（编号写破折号）。
#
#   依据：docs/OS制作标准.md 的条款（参见 S5.3；自 v2.10 起：「编号不手写在本标准里。
#         权威来源是内核 ABI 头文件，由脚本生成」）；另有
#         docs/adr/0013-S5.3的syscall清单修订.md 记录该清单的历次修订。
#
#   权威来源：Linux kernel UAPI  include/uapi/asm-generic/unistd.h  @ KERNEL_TAG
#             取得方式：curl -sSL '<下面的 KERNEL_URL 常量>'
#   riscv 私有号：258 riscv_hwprobe / 259 riscv_flush_icache（来源见 README A5）
#   交叉核对：musl arch/riscv64/bits/syscall.h.in、libc crate 0.2.180 riscv64/mod.rs
#
#   离线可重复：默认使用本脚本内嵌的编号快照，不联网、输出确定（生成日期默认取
#               快照日期，故同一快照的两次运行逐字节相同）。
#               --from-kernel=FILE 用本机的真实头文件经 C 预处理器重算（这是快照
#               的原始产生方式；结果与内嵌快照不一致时报告差异）。
#   不使用 /tmp：临时目录建在仓库根下，退出时删除（trap EXIT）。
#
#   退出码另见文件头的 @onfail（承诺项口径以 S5.3 的清单为准，参见 S5.3；A2 名单见下）。
# =============================================================================
set -eu
LC_ALL=C
export LC_ALL

SELF=$0
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$SELF")" && pwd -P)
ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd -P)
OUT_DEFAULT=$ROOT/docs/abi/riscv64-syscalls.tsv

SNAP_DATE='2026-10-12'
KERNEL_TAG='v6.18'
KERNEL_URL='https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/plain/include/uapi/asm-generic/unistd.h?h=v6.18'
KERNEL_SHA='3e926f0eb23613d1293a8cae1db5a58dcdd575304e9ac75e5b492a8bf205c13f'
MUSL_URL='https://git.musl-libc.org/cgit/musl/plain/arch/riscv64/bits/syscall.h.in'
MUSL_SHA='8768925c6a0ab18e181513211f2a1eddff11da689eac3b23e39fdb1943189760'
CRATE_URL='https://static.crates.io/crates/libc/libc-0.2.180.crate'
CRATE_SHA='bcc35a38544a891a5f7c865aca548a982ccb3b8650a5b06d0fd33a10283c56fc'

OUT=$OUT_DEFAULT
CHECK=0
TO_STDOUT=0
QUIET=0
GEN_DATE=$SNAP_DATE
FROM_KERNEL=''
CPP_CMD=''
EXTRA_NAMES=''

usage() {
    cat <<'USAGE'
用法: tools/gen-syscalls.sh [选项]

  --out=FILE            输出路径（默认 docs/abi/riscv64-syscalls.tsv）
  --stdout              输出到标准输出，不写文件
  --check               只比对：生成结果与磁盘上的产物逐行比较（仅忽略「# 生成日期:」行），有差异则退出 1
  --date=YYYY-MM-DD     覆盖表头「生成日期」（默认取内嵌快照日期，保证离线确定性）
  --from-kernel=FILE    用本机的 include/uapi/asm-generic/unistd.h 重算编号，替代内嵌快照
  --cpp=CMD             指定 C 预处理器命令（默认自动探测 cc/gcc/clang/cpp；macOS 的 /usr/bin/cpp 是坏的 shim）
  --extra-name=NAME     额外要求 NAME 必须存在于 ABI 表（可重复；用于 CI/人工核查）
  -q, --quiet           不打印进度，只输出错误
  -h, --help            本帮助

产物格式（制表符分隔，5 列）:
  编号 <TAB> ABI 名 <TAB> 用途 <TAB> 在S5.3承诺集 <TAB> 备注
USAGE
}

while [ $# -gt 0 ]; do
    case $1 in
        --out=*)        OUT=${1#--out=} ;;
        --stdout)       TO_STDOUT=1 ;;
        --check)        CHECK=1 ;;
        --date=*)       GEN_DATE=${1#--date=} ;;
        --from-kernel=*) FROM_KERNEL=${1#--from-kernel=} ;;
        --cpp=*)        CPP_CMD=${1#--cpp=} ;;
        --extra-name=*) EXTRA_NAMES="$EXTRA_NAMES
${1#--extra-name=}" ;;
        -q|--quiet)     QUIET=1 ;;
        -h|--help)      usage; exit 0 ;;
        *) echo "错误：未知参数 $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

say() { [ "$QUIET" = 1 ] || printf '%s\n' "$*" >&2; }

TMP=$ROOT/.tmp-gen-syscalls.$$
mkdir -p "$TMP"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT
trap 'exit 130' INT TERM

# -----------------------------------------------------------------------------
# 1. 内嵌快照（编号 <TAB> ABI 名；由 KERNEL_TAG 的头文件经 C 预处理器导出）
# -----------------------------------------------------------------------------
cat > "$TMP/snapshot.tsv" <<'SNAPSHOT_EOF'
0	io_setup
1	io_destroy
2	io_submit
3	io_cancel
4	io_getevents
5	setxattr
6	lsetxattr
7	fsetxattr
8	getxattr
9	lgetxattr
10	fgetxattr
11	listxattr
12	llistxattr
13	flistxattr
14	removexattr
15	lremovexattr
16	fremovexattr
17	getcwd
18	lookup_dcookie
19	eventfd2
20	epoll_create1
21	epoll_ctl
22	epoll_pwait
23	dup
24	dup3
25	fcntl
26	inotify_init1
27	inotify_add_watch
28	inotify_rm_watch
29	ioctl
30	ioprio_set
31	ioprio_get
32	flock
33	mknodat
34	mkdirat
35	unlinkat
36	symlinkat
37	linkat
39	umount2
40	mount
41	pivot_root
42	nfsservctl
43	statfs
44	fstatfs
45	truncate
46	ftruncate
47	fallocate
48	faccessat
49	chdir
50	fchdir
51	chroot
52	fchmod
53	fchmodat
54	fchownat
55	fchown
56	openat
57	close
58	vhangup
59	pipe2
60	quotactl
61	getdents64
62	lseek
63	read
64	write
65	readv
66	writev
67	pread64
68	pwrite64
69	preadv
70	pwritev
71	sendfile
72	pselect6
73	ppoll
74	signalfd4
75	vmsplice
76	splice
77	tee
78	readlinkat
79	newfstatat
80	fstat
81	sync
82	fsync
83	fdatasync
84	sync_file_range
85	timerfd_create
86	timerfd_settime
87	timerfd_gettime
88	utimensat
89	acct
90	capget
91	capset
92	personality
93	exit
94	exit_group
95	waitid
96	set_tid_address
97	unshare
98	futex
99	set_robust_list
100	get_robust_list
101	nanosleep
102	getitimer
103	setitimer
104	kexec_load
105	init_module
106	delete_module
107	timer_create
108	timer_gettime
109	timer_getoverrun
110	timer_settime
111	timer_delete
112	clock_settime
113	clock_gettime
114	clock_getres
115	clock_nanosleep
116	syslog
117	ptrace
118	sched_setparam
119	sched_setscheduler
120	sched_getscheduler
121	sched_getparam
122	sched_setaffinity
123	sched_getaffinity
124	sched_yield
125	sched_get_priority_max
126	sched_get_priority_min
127	sched_rr_get_interval
128	restart_syscall
129	kill
130	tkill
131	tgkill
132	sigaltstack
133	rt_sigsuspend
134	rt_sigaction
135	rt_sigprocmask
136	rt_sigpending
137	rt_sigtimedwait
138	rt_sigqueueinfo
139	rt_sigreturn
140	setpriority
141	getpriority
142	reboot
143	setregid
144	setgid
145	setreuid
146	setuid
147	setresuid
148	getresuid
149	setresgid
150	getresgid
151	setfsuid
152	setfsgid
153	times
154	setpgid
155	getpgid
156	getsid
157	setsid
158	getgroups
159	setgroups
160	uname
161	sethostname
162	setdomainname
163	getrlimit
164	setrlimit
165	getrusage
166	umask
167	prctl
168	getcpu
169	gettimeofday
170	settimeofday
171	adjtimex
172	getpid
173	getppid
174	getuid
175	geteuid
176	getgid
177	getegid
178	gettid
179	sysinfo
180	mq_open
181	mq_unlink
182	mq_timedsend
183	mq_timedreceive
184	mq_notify
185	mq_getsetattr
186	msgget
187	msgctl
188	msgrcv
189	msgsnd
190	semget
191	semctl
192	semtimedop
193	semop
194	shmget
195	shmctl
196	shmat
197	shmdt
198	socket
199	socketpair
200	bind
201	listen
202	accept
203	connect
204	getsockname
205	getpeername
206	sendto
207	recvfrom
208	setsockopt
209	getsockopt
210	shutdown
211	sendmsg
212	recvmsg
213	readahead
214	brk
215	munmap
216	mremap
217	add_key
218	request_key
219	keyctl
220	clone
221	execve
222	mmap
223	fadvise64
224	swapon
225	swapoff
226	mprotect
227	msync
228	mlock
229	munlock
230	mlockall
231	munlockall
232	mincore
233	madvise
234	remap_file_pages
235	mbind
236	get_mempolicy
237	set_mempolicy
238	migrate_pages
239	move_pages
240	rt_tgsigqueueinfo
241	perf_event_open
242	accept4
243	recvmmsg
244	arch_specific_syscall
258	riscv_hwprobe
259	riscv_flush_icache
260	wait4
261	prlimit64
262	fanotify_init
263	fanotify_mark
264	name_to_handle_at
265	open_by_handle_at
266	clock_adjtime
267	syncfs
268	setns
269	sendmmsg
270	process_vm_readv
271	process_vm_writev
272	kcmp
273	finit_module
274	sched_setattr
275	sched_getattr
276	renameat2
277	seccomp
278	getrandom
279	memfd_create
280	bpf
281	execveat
282	userfaultfd
283	membarrier
284	mlock2
285	copy_file_range
286	preadv2
287	pwritev2
288	pkey_mprotect
289	pkey_alloc
290	pkey_free
291	statx
292	io_pgetevents
293	rseq
294	kexec_file_load
424	pidfd_send_signal
425	io_uring_setup
426	io_uring_enter
427	io_uring_register
428	open_tree
429	move_mount
430	fsopen
431	fsconfig
432	fsmount
433	fspick
434	pidfd_open
435	clone3
436	close_range
437	openat2
438	pidfd_getfd
439	faccessat2
440	process_madvise
441	epoll_pwait2
442	mount_setattr
443	quotactl_fd
444	landlock_create_ruleset
445	landlock_add_rule
446	landlock_restrict_self
447	memfd_secret
448	process_mrelease
449	futex_waitv
450	set_mempolicy_home_node
451	cachestat
452	fchmodat2
453	map_shadow_stack
454	futex_wake
455	futex_wait
456	futex_requeue
457	statmount
458	listmount
459	lsm_get_self_attr
460	lsm_set_self_attr
461	lsm_list_modules
462	mseal
463	setxattrat
464	getxattrat
465	listxattrat
466	removexattrat
467	open_tree_attr
468	file_getattr
469	file_setattr
SNAPSHOT_EOF

# -----------------------------------------------------------------------------
# 2. 承诺集（41 项；名字 <TAB> 用途，用途取自 S5.3 的分组。参见 S5.3）
# -----------------------------------------------------------------------------
cat > "$TMP/s53.tsv" <<'S53_EOF'
read	文件 I/O 与打开
write	文件 I/O 与打开
close	文件 I/O 与打开
lseek	文件 I/O 与打开
fsync	文件与目录同步
openat	文件 I/O 与打开
getdents64	目录与元数据
newfstatat	目录与元数据
fstat	目录与元数据
mkdirat	目录与改名
unlinkat	目录与改名
renameat2	目录与改名
getcwd	工作目录
chdir	工作目录
brk	内存
mmap	内存
munmap	内存
mprotect	内存
clone	进程生命周期
execve	进程生命周期
exit	进程生命周期
exit_group	进程生命周期
wait4	进程生命周期
getpgid	前台进程组
setpgid	前台进程组
getpid	进程生命周期
getppid	进程生命周期
set_tid_address	进程生命周期
rt_sigaction	信号
rt_sigprocmask	信号
rt_sigreturn	信号
kill	信号
tkill	信号
pipe2	管道与复制
dup	管道与复制
dup3	管道与复制
ioctl	设备控制（仅白名单项）
sendmsg	能力的通道传递（SCM_RIGHTS）
recvmsg	能力的通道传递（SCM_RIGHTS）
clock_gettime	时间
nanosleep	时间
S53_EOF

# -----------------------------------------------------------------------------
# 3. A2 名单：POSIX 名（预期在 riscv64 ABI 中不存在；这两处编号约定的来历
#    参见 S5.2 与 ADR-0013）
#    名字 <TAB> 实际 ABI 名（'-' 表示无变体）
# -----------------------------------------------------------------------------
cat > "$TMP/a2.tsv" <<'A2_EOF'
fork	clone
open	openat
pipe	pipe2
dup2	dup3
mkdir	mkdirat
unlink	unlinkat
stat	newfstatat
lstat	newfstatat
rename	renameat2
renameat	renameat2
chmod	fchmodat
chown	fchownat
seteuid	setresuid
rmdir	-
umount	umount2
link	linkat
symlink	symlinkat
A2_EOF

cat > "$TMP/notes.tsv" <<'NOTES_EOF'
244	保留：体系结构专用号段起点（riscv 私有号 = 244+14 / +15）
258	riscv 私有（riscv_hwprobe）；v1 不实现
259	riscv 私有（riscv_flush_icache）；v1 不实现，见 README A5
NOTES_EOF

# -----------------------------------------------------------------------------
# 4. --from-kernel：用真实头文件重算快照（快照的原始产生方式）
#    模型：riscv64 = LP64 + !__SYSCALL_COMPAT，且 arch/riscv/include/asm/unistd.h
#    为 LP64 定义 __ARCH_WANT_NEW_STAT / __ARCH_WANT_SET_GET_RLIMIT /
#    __ARCH_WANT_MEMFD_SECRET / __ARCH_WANT_SYS_CLONE（CONFIG_COMPAT 关闭，
#    故不带 __ARCH_WANT_COMPAT_*）。__ARCH_WANT_RENAMEAT 未被 riscv 定义
#    因此 __NR_renameat(38) 不存在（与 musl / libc crate 一致）。
# -----------------------------------------------------------------------------
if [ -n "$FROM_KERNEL" ]; then
    [ -f "$FROM_KERNEL" ] || { echo "错误：$FROM_KERNEL 不存在" >&2; exit 2; }
    if [ -z "$CPP_CMD" ]; then
        # 注意：macOS 的 /usr/bin/cpp 是参数解析怪异的 shim，不会正确展开 -dM；
        # 故优先 cc/gcc/clang，cpp 放最后。
        for c in cc gcc clang cpp; do
            if command -v "$c" >/dev/null 2>&1; then CPP_CMD=$c; break; fi
        done
    fi
    [ -n "$CPP_CMD" ] || { echo "错误：找不到 C 预处理器（用 --cpp=CMD 指定）" >&2; exit 3; }
    D=$TMP/derive
    mkdir -p "$D/inc/asm" "$D/inc/asm-generic"
    printf '#define __BITS_PER_LONG 64\n' > "$D/inc/asm/bitsperlong.h"
    cp "$FROM_KERNEL" "$D/inc/asm-generic/unistd.h"
    cat > "$D/probe.c" <<'PROBE_EOF'
#define __LP64__ 1
#define __ARCH_WANT_NEW_STAT 1
#define __ARCH_WANT_SET_GET_RLIMIT 1
#define __ARCH_WANT_SYS_CLONE 1
#define __ARCH_WANT_MEMFD_SECRET 1
#include <asm-generic/unistd.h>
PROBE_EOF
    # 第一遍：列出所有 __NR_* 宏名
    "$CPP_CMD" -E -I "$D/inc" -dM "$D/probe.c" 2>/dev/null > "$D/macros.txt" || true
    awk '$2 ~ /^__NR_/ {print $2}' "$D/macros.txt" | sort -u > "$D/names.txt" || true
    NAMES_N=$(wc -l < "$D/names.txt" | tr -d ' ')
    if [ "$NAMES_N" -lt 100 ]; then
        echo "错误：$CPP_CMD 未导出 __NR_* 宏（得到 $NAMES_N 个）；改用 --cpp=cc" >&2
        exit 3
    fi
    # 第二遍：把每个宏名展开成数值（裸记号在预处理后即为数值）
    # 注意：必须带上 probe.c 的 #include 行，否则裸 __NR_* 记号不会被展开
    {
        cat "$D/probe.c"
        cat "$D/names.txt"
    } > "$D/eval.c"
    "$CPP_CMD" -E -I "$D/inc" -P "$D/eval.c" 2>/dev/null > "$D/values.raw" || true
    grep -v '^$' "$D/values.raw" > "$D/values.txt" || true
    paste "$D/names.txt" "$D/values.txt" \
        | awk -F'\t' -v OFS='\t' '$2 ~ /^[0-9]+$/ {n=$1; sub(/^__NR_/,"",n); if (n != "syscalls") print $2, n}' \
        | sort -n -k1,1 > "$TMP/snapshot.derived.tsv"
    # riscv 私有号（不在 asm-generic 中，见 README A5 的来源说明）
    printf '258\triscv_hwprobe\n259\triscv_flush_icache\n' >> "$TMP/snapshot.derived.tsv"
    DERIVED_N=$(wc -l < "$TMP/snapshot.derived.tsv" | tr -d ' ')
    if [ "$DERIVED_N" -lt 100 ]; then
        echo "错误：--from-kernel 只导出 $DERIVED_N 个编号，头文件或预处理器有问题（不覆盖内嵌快照）" >&2
        exit 3
    fi
    sort -n -k1,1 -o "$TMP/snapshot.derived.tsv" "$TMP/snapshot.derived.tsv"
    if diff -u "$TMP/snapshot.tsv" "$TMP/snapshot.derived.tsv" > "$TMP/derive.diff" 2>&1; then
        say "与内嵌快照一致：--from-kernel 重算结果逐行相同"
    else
        say "注意：--from-kernel 重算结果与内嵌快照不同（差异前 20 行）："
        [ "$QUIET" = 1 ] || sed -n '1,20p' "$TMP/derive.diff" >&2
        cp "$TMP/snapshot.derived.tsv" "$TMP/snapshot.tsv"
    fi
fi

# -----------------------------------------------------------------------------
# 5. 存在性检查
# -----------------------------------------------------------------------------
# 5a. 承诺集的 38 项（清单参见 S5.3）：缺失项必须显式成行（编号写破折号），
#     不得静默跳过
awk -F'\t' -v OFS='\t' '
    NR==FNR { have[$2] = 1; next }
    !($1 in have) { print "—", $1, "MISSING: 不在 riscv64 ABI 表中", "yes", "S5.3 承诺项在 ABI 中不存在（见 README A2）" }
' "$TMP/snapshot.tsv" "$TMP/s53.tsv" > "$TMP/missing.tsv"
S53_TOTAL=$(wc -l < "$TMP/s53.tsv" | tr -d ' ')
S53_MISS=$(wc -l < "$TMP/missing.tsv" | tr -d ' ')

# 5b. --extra-name：额外要求存在的名字
: > "$TMP/extra.tsv"
if [ -n "$EXTRA_NAMES" ]; then
    printf '%s\n' "$EXTRA_NAMES" | sed '/^$/d' > "$TMP/extra.tsv"
fi
awk -F'\t' -v OFS='\t' '
    NR==FNR { have[$2] = 1; next }
    !($1 in have) { print "—", $1, "MISSING: 不在 riscv64 ABI 表中", "no", "由 --extra-name 要求存在" }
' "$TMP/snapshot.tsv" "$TMP/extra.tsv" > "$TMP/extra_missing.tsv"
EXTRA_MISS=$(wc -l < "$TMP/extra_missing.tsv" | tr -d ' ')

# 5c. A2 名单：预期不存在。缺失属于预期；存在则是意外，会让 A2 名单的口径失效
#     （该名单的口径见 S5.2，参见 S5.2）
awk -F'\t' -v OFS='\t' '
    NR==FNR { num[$2] = $1; next }
    {
        nm = $1; fb = $2
        if (nm in num) {
            print "#   PRESENT\t" nm "\t编号 " num[nm] "\t意外：S5.2 口径假定它不存在"
            present++
        } else if (fb == "-") {
            print "#   MISSING\t" nm "\t（ABI 中无此名，也无变体；S5.3 已列为范围外）"
        } else {
            print "#   MISSING\t" nm "\t→ " fb "\t" (fb in num ? num[fb] : "?")
        }
    }
    END { if (present > 0) print "#   PRESENT_COUNT=" present }
' "$TMP/snapshot.tsv" "$TMP/a2.tsv" > "$TMP/a2check.txt"
A2_PRESENT=$(awk -F= '/PRESENT_COUNT=/{print $2}' "$TMP/a2check.txt" | tail -1)
[ -n "$A2_PRESENT" ] || A2_PRESENT=0
A2_MISS=$(awk '/MISSING/{n++} END{print n+0}' "$TMP/a2check.txt")
grep -v 'PRESENT_COUNT=' "$TMP/a2check.txt" > "$TMP/a2check.clean" || true
mv "$TMP/a2check.clean" "$TMP/a2check.txt"

# -----------------------------------------------------------------------------
# 6. 表格主体
# -----------------------------------------------------------------------------
awk -F'\t' -v OFS='\t' '
    NR==FNR { cat[$1] = $2; next }
    { if ($2 in cat) print $1, $2, cat[$2], "yes"; else print $1, $2, "范围外", "no" }
' "$TMP/s53.tsv" "$TMP/snapshot.tsv" > "$TMP/rows.tsv"

awk -F'\t' -v OFS='\t' '
    NR==FNR { note[$1] = $2; next }
    { if ($1 in note) print $1, $2, $3, $4, note[$1]; else print $1, $2, $3, $4, "—" }
' "$TMP/notes.tsv" "$TMP/rows.tsv" > "$TMP/body.tsv"

# -----------------------------------------------------------------------------
# 7. 组装（表头写明来源 / 取得方式 / 生成日期）
# -----------------------------------------------------------------------------
{
    echo "# riscv64 syscall 编号表 — 生成产物，请勿手改；重新生成见 docs/abi/README.md"
    echo "# 生成器: tools/gen-syscalls.sh     生成日期: $GEN_DATE"
    echo "# 权威来源: Linux kernel UAPI include/uapi/asm-generic/unistd.h @ $KERNEL_TAG"
    echo "# 取得方式: curl -sSL '$KERNEL_URL'"
    echo "# 来源 SHA-256: $KERNEL_SHA"
    echo "# 交叉核对: musl arch/riscv64/bits/syscall.h.in (SHA-256 $MUSL_SHA)"
    echo "#           libc crate 0.2.180 riscv64/mod.rs   (SHA-256 $CRATE_SHA)"
    echo "# 补充来源: riscv 私有号 258/259 —— musl 的 __NR_riscv_flush_icache=+15 / __NR_riscv_hwprobe=+14（基址 244）"
    echo "# 表头: 编号 <TAB> ABI 名 <TAB> 用途 <TAB> 在S5.3承诺集 <TAB> 备注"
    echo "# 说明: 已排除 __NR_syscalls（计数而非调用）；编号升序；编号唯一"
    echo "# S5.3 承诺集存在性: $((S53_TOTAL - S53_MISS))/$S53_TOTAL 存在，$S53_MISS 缺失"
    echo "# A2 名字检查（S5.2/ADR-0013 记录的 POSIX 名，预期不存在）: $A2_MISS 项按预期不存在，$A2_PRESENT 项意外存在"
    cat "$TMP/a2check.txt"
    printf '编号\tABI 名\t用途\t在S5.3承诺集\t备注\n'
    cat "$TMP/body.tsv"
    cat "$TMP/missing.tsv"
    cat "$TMP/extra_missing.tsv"
} > "$TMP/out.tsv"

# -----------------------------------------------------------------------------
# 8. 输出 / 比对
# -----------------------------------------------------------------------------
# 比对时忽略「生成日期」行（默认取快照日期；--date 覆盖会造成预期差异），
# 其余行（含来源与 SHA 注释、数据行）全部比对：来源变更与数据漂移都要被发现。
strip_for_check() { grep -v '^# 生成日期:' "$1" || true; }

if [ "$CHECK" = 1 ]; then
    if [ ! -f "$OUT" ]; then
        echo "失败：$OUT 不存在（先运行不带 --check 的本脚本生成）" >&2
        exit 1
    fi
    strip_for_check "$TMP/out.tsv" > "$TMP/out.data"
    strip_for_check "$OUT" > "$TMP/disk.data"
    if diff -u "$TMP/disk.data" "$TMP/out.data" > "$TMP/check.diff"; then
        say "OK：$OUT 与生成结果一致（仅忽略「生成日期」行）"
    else
        echo "漂移：$OUT 与生成结果不一致（仅忽略「生成日期」行）——不要手改产物，重新生成或修脚本" >&2
        sed -n '1,40p' "$TMP/check.diff" >&2
        exit 1
    fi
elif [ "$TO_STDOUT" = 1 ]; then
    cat "$TMP/out.tsv"
else
    mkdir -p "$(dirname -- "$OUT")"
    cat "$TMP/out.tsv" > "$OUT"
    say "已写入 $OUT"
    say "  S5.3: $((S53_TOTAL - S53_MISS))/$S53_TOTAL 存在；A2: $A2_MISS 项按预期不存在；表行数 $(( $(wc -l < "$TMP/body.tsv" | tr -d ' ') + S53_MISS + EXTRA_MISS ))"
fi

[ "$S53_MISS" = 0 ] || { echo "失败：$S53_MISS 个 S5.3 承诺项在 ABI 中不存在（见产物表尾 MISSING 行）" >&2; exit 4; }
[ "$EXTRA_MISS" = 0 ] || { echo "失败：$EXTRA_MISS 个 --extra-name 指定的名字在 ABI 中不存在" >&2; exit 4; }
[ "$A2_PRESENT" = 0 ] || { echo "失败：A2 名单中有 $A2_PRESENT 项意外存在（S5.2 的名字→编号口径需要复核）" >&2; exit 5; }
exit 0
