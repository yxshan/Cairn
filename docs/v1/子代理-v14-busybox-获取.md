# 子代理 · V14 — 获取静态 riscv64 busybox（t2）

- 任务：`t2` — 获取静态 riscv64 busybox（多路尝试）
- 执行者：fetcher（attempt 1）
- 状态：**成功**。已取得静态链接的 riscv64 busybox 并放入 `user/busybox`。
- 结论一句话：**busybox.net 官方二进制目录里根本没有 riscv（已穷举全部 15 个子目录，0 命中）；
  真正可用的是 Alpine Linux 的 `busybox-static` 包 —— 从两个独立镜像拿到字节相同的 apk，
  里面是一个 997,192 字节、`EXEC` 型、无 `INTERP`、无 `PT_DYNAMIC`、无 `NEEDED` 的
  riscv64 ELF，已验收到 `user/busybox`。**

## 0. 交付物

| 项 | 值 |
|---|---|
| 路径 | `user/busybox`（仓库根相对） |
| 大小 | 997,192 字节 |
| sha256 | `8ab4863abdfdb5b997fc770ee57a8e03e2f5f957af82013c8275b4d5fe568481` |
| 来源包 | `busybox-static-1.36.1-r31.apk`（Alpine v3.20 `main/riscv64`，sha256 `53b1ca9a43d1af9f956faa32740ed50fd1eb972ca9c1ee9911c3e7ec5714bb2d`，689,951 字节） |
| 来源 URL | `https://dl-cdn.alpinelinux.org/alpine/v3.20/main/riscv64/busybox-static-1.36.1-r31.apk` |
| 交叉验证源 | `https://mirrors.tuna.tsinghua.edu.cn/alpine/v3.20/main/riscv64/busybox-static-1.36.1-r31.apk`（**与上者字节相同**） |
| 版本 | busybox 1.36.1（Alpine `pkgver=1.36.1-r31`，`arch=riscv64`） |
| 本机权限 | 已 `chmod 755` |
| 是否已执行 | **否**（本机 macOS，且任务明确禁止执行；只做静态检查） |

验证工具说明：macOS 没有 `readelf` / `ldd`。本机有 Homebrew 的 `riscv64-elf-binutils`
（`/opt/homebrew/bin/riscv64-elf-readelf`、`riscv64-elf-objdump`）与 `file`，全部证据由这两者产出。

---

## 1. 尝试记录（逐条）

### 1.1 busybox.net/downloads/binaries/ —— 穷举式否定

先取父目录完整列表（Apache autoindex，**无分页**；`?C=N;O=D` 那类只是排序链接）：

```
curl -s https://busybox.net/downloads/binaries/     → HTTP 200, 2663 字节
```

得到 **15 个子目录**，然后**逐个取完整列表并 grep `riscv`（大小写不敏感）**：

| 子目录 | 条目数 | 含 `riscv` |
|---|---|---|
| `1.16.1/` | 18 | 无 |
| `1.17.2/` | 18 | 无 |
| `1.18.4/` | 18 | 无 |
| `1.19.0/` | 17 | 无 |
| `1.20.0/` | 18 | 无 |
| `1.21.1/` | 19 | 无 |
| `1.26.2-defconfig-multiarch/` | 11 | 无 |
| `1.26.2-i686/` | 374 | 无 |
| `1.27.1-i686/` | 388 | 无 |
| `1.28.1-defconfig-multiarch/` | 36 | 无 |
| `1.30.0-i686/` | 397 | 无 |
| `1.31.0-defconfig-multiarch-musl/` | 36 | 无 |
| `1.31.0-i686-uclibc/` | 397 | 无 |
| `1.35.0-i686-linux-musl/` | 405 | 无 |
| `1.35.0-x86_64-linux-musl/` | 405 | 无 |

**结论：`busybox.net/downloads/binaries/` 里没有任何 riscv 二进制。** 这是穷举结论，不是抽样。

关于「多架构目录里往往有 `busybox_RISCV64`」这一猜测，实测**不成立**：
两个 `defconfig-multiarch` 目录的 36 个条目是完整的，架构集为

```
armv5l armv7l armv7m armv7r armv8l i486 i686 microblaze mips mips64 mipsel
powerpc powerpc64 s390x sh2eb sh4 x86_64   (+ 每架构一个 .log 与 build-cross.sh)
```

1.26.2 的更少（`armv4l armv4tl armv5l armv6l i686 mips mipsel powerpc sparc x86_64`）。
**没有任何 riscv 关键字**。命名风格确实是 `busybox-<arch>`、大小写敏感，但目录里就是没有这一项。

`1.35.0-x86_64-linux-musl/` 的 405 个条目是 `busybox` + 每 applet 一个 `busybox_XXX` 软链式条目
（`busybox_ASH` … `busybox_CTTYHACK` …），全部是 x86_64。

### 1.2 其它镜像 / 端点探测

| URL | HTTP | 结果 |
|---|---|---|
| `https://dl-cdn.alpinelinux.org/alpine/v3.20/main/riscv64/` | 200 | ★ **命中** `busybox-static-1.36.1-r31.apk` |
| `https://dl-cdn.alpinelinux.org/alpine/edge/main/riscv64/` | 200 | 有 `busybox-static-1.38.0-r7.apk`（备选，未取） |
| `https://mirrors.tuna.tsinghua.edu.cn/alpine/v3.20/main/riscv64/` | 200 | ★ 命中同一文件，用作交叉验证 |
| `https://deb.debian.org/debian/pool/main/b/busybox/` | 200 | 有 `busybox-static_1.38.0-3+b1_riscv64.deb`（备选，glibc，未取） |
| `http://ftp.ports.debian.org/debian-ports/pool-riscv64/main/b/busybox/` | **404** | 死路：riscv64 已进 Debian 主档案，`debian-ports` 下不再有 busybox 池 |
| `https://deb.debian.org/debian-ports/pool-riscv64/main/b/busybox/` | **404** | 同上 |
| `https://mirrors.tuna.tsinghua.edu.cn/debian-ports/pool-riscv64/main/b/busybox/` | **404** | 同上 |
| `http://ports.ubuntu.com/ubuntu-ports/dists/noble/universe/binary-riscv64/Packages.gz` | 超时 | 60 s 无响应，放弃（被移到后台任务后仍未返回） |
| `https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports/dists/noble/universe/binary-riscv64/Packages.gz` | 200 | 18,312,423 字节可达（说明 ubuntu-ports 镜像可用，但已不需要） |
| `https://github.com/` | **000** | 确认不通（与任务给出的侦察一致）⇒ 一切 GitHub Release 路线作废 |
| `https://cdn.kernel.org/` | 200 | 可达（未使用） |
| `https://landley.net/` | 200 | 可达（未使用；Aboriginal/mkroot 的预编译 rootfs 是潜在备选） |
| `https://busybox.net/downloads/binaries/` | 200 | 见 §1.1，无 riscv |

### 1.3 命中路径的具体动作

```
URL=https://dl-cdn.alpinelinux.org/alpine/v3.20/main/riscv64/busybox-static-1.36.1-r31.apk
curl -sS -o busybox-static.apk "$URL"     → HTTP 200, 689,951 字节
sha256 = 53b1ca9a43d1af9f956faa32740ed50fd1eb972ca9c1ee9911c3e7ec5714bb2d
```

`apk` 是 gzip 压缩的 tar（v2 格式），解开只有一个数据文件：

```
-rw-r--r--  0 0 0     256 .SIGN.RSA.alpine-devel@lists.alpinelinux.org-60ac2099.rsa.pub
-rw-r--r--  0 root root 606 .PKGINFO
drwxr-xr-x  0 root root   0 bin/
-rwxr-xr-x  0 root root 997192 bin/busybox.static
```

`.PKGINFO`（原文摘要）：

```
pkgname = busybox-static
pkgver  = 1.36.1-r31
pkgdesc = Statically linked Busybox
url     = https://busybox.net/
arch    = riscv64
commit  = 5842f00d25a8fd0ecce5429c5748a037e05507db
license = GPL-2.0-only
```

即包自身声明 `arch = riscv64`，与 ELF 头一致（双证据）。

---

## 2. 二进制验证证据（硬性要求）

### 2.1 `file`（原样输出）

```
user/busybox: ELF 64-bit LSB executable, UCB RISC-V, RVC, double-float ABI,
              version 1 (SYSV), statically linked,
              BuildID[sha1]=0eb3a8a5d2aeb2490ca40af35cbb7717bdf5f0f7, stripped
```

关键词全部命中：`ELF 64-bit`、`UCB RISC-V`、`statically linked`。

### 2.2 `riscv64-elf-readelf -h`（关键行）

```
  Class:                             ELF64
  Data:                              2's complement, little endian
  Type:                              EXEC (Executable file)
  Machine:                           RISC-V
  Entry point address:               0x101d4
  Flags:                             0x5, RVC, double-float ABI
```

- `Class: ELF64` + `Machine: RISC-V` ⇒ **RISC-V 64 位**，要求满足。
- `Type: EXEC`（**不是 `DYN`**）⇒ 不是 static-PIE，内核 `vm::load_elf` 直接按 `PT_LOAD` 装载即可，
  不需要自举重定位。
- `Flags: 0x5, RVC, double-float ABI` ⇒ 需要压缩指令（C）与 **硬浮点（F/D）**，见 §3。

### 2.3 `riscv64-elf-readelf -l`（程序头，证明无 `INTERP`）

```
Elf file type is EXEC (Executable file)
Entry point 0x101d4
There are 6 program headers, starting at offset 64

  Type           Offset   VirtAddr   PhysAddr   FileSiz  MemSiz  Flags  Align
  RISCV_ATTRIBUT 0x0f332d 0x0        0x0        0x57     0x0     R      0x1
  LOAD           0x000000 0x00010000 0x00010000 0x0ef570 0x0ef570 R E   0x1000
  LOAD           0x0f02e8 0x001002e8 0x001002e8 0x003045 0x004e10 RW    0x1000
  NOTE           0x000190 0x00010190 0x00010190 0x000024 0x000024 R     0x4
  GNU_STACK      0x000000 0x0        0x0        0x0      0x0      RW    0x10
  GNU_RELRO      0x0f02e8 0x001002e8 0x001002e8 0x002d18 0x002d18 R     0x1
```

**没有 `INTERP` 段**（`readelf -l | grep -c INTERP` → `0`）。只有 2 个 `LOAD`，
segment 映射为 `.text/.rodata/.eh_frame` 与 `.init_array/.fini_array/.data.rel.ro/.got/.data/.bss`。

### 2.4 `riscv64-elf-readelf -d`（证明无动态链接）

```
There is no dynamic section in this file.
```

`grep -c NEEDED` → `0`（无 `PT_DYNAMIC`，故无任何 `DT_NEEDED`）。

### 2.5 关于 `ldd`

本机 **没有 `ldd`**（`bash: ldd: command not found`），且 macOS 上也无法对 riscv64 ELF 运行 `ldd`。
等价且更强的判据已由 §2.3 / §2.4 给出：**无 `PT_INTERP`、无 `PT_DYNAMIC`、无 `DT_NEEDED`
⇒ 静态链接**，比 `ldd`（会照着解释器去跑）更可靠。

### 2.6 校验和（安装位置处复算）

```
sha256(user/busybox) = 8ab4863abdfdb5b997fc770ee57a8e03e2f5f957af82013c8275b4d5fe568481
size                 = 997,192 字节
```

与解包处所得**一致**（`tar xzOf tuna.apk bin/busybox.static | shasum -a 256` 得到同一个值）。

### 2.7 完整性交叉验证（两个独立来源）

| 来源 | apk sha256 | 大小 |
|---|---|---|
| `dl-cdn.alpinelinux.org` | `53b1ca9a…14bb2d` | 689,951 |
| `mirrors.tuna.tsinghua.edu.cn` | `53b1ca9a…14bb2d` | 689,951 |

`cmp` 判定 **IDENTICAL**。两个独立镜像字节级一致，且解出的 `busybox.static` sha256 与仓库中的
`user/busybox` 一致 ⇒ 传输与解包环节无损坏、无中间篡改迹象。

> 未做：Alpine apk 的 RSA 签名校验（本机没有 `alpine-devel@lists.alpinelinux.org-60ac2099.rsa.pub`）。
> 以「双独立镜像 sha256 一致 + ELF 自洽（BuildID 存在、程序头自洽）」替代。

---

## 3. ★ 关键发现：这个 busybox 是**硬浮点**的 —— 直接把 A1 从「风险」变成「硬性前置」

这一条不属于 t2 的原始交付范围，但它**立刻回答了团队待定风险 A1**，所以必须写下来。

`riscv64-elf-readelf -A`：

```
File Attributes
  Tag_RISCV_stack_align: 16-bytes
  Tag_RISCV_arch: "rv64i2p1_m2p0_a2p1_f2p2_d2p2_c2p0_zicsr2p0_zifencei2p0_zmmul1p0"
  Tag_RISCV_priv_spec: 1
  Tag_RISCV_priv_spec_minor: 11
```

`Tag_RISCV_arch` 里含 **`f2p2_d2p2`**（单精度 F + 双精度 D）。

`riscv64-elf-objdump -d user/busybox` 对 `.text` 的浮点指令普查（**1,674 条**浮点指令）：

| 指令 | 条数 | 指令 | 条数 |
|---|---|---|---|
| `fld` | **451** | `fadd.d` | **160** |
| `fsd` | **200** | `fsub.d` | **116** |
| `fmul.d` | **173** | `fdiv.d` | 32 |
| `fmv.d.x` | 112 | `fmv.d` | 104 |
| `fmv.x.d` | 71 | `flt.d` | 45 |
| `fcvt.d.w` | 35 | `fcvt.w.d` | 23 |
| `fneg.d` | 19 | `fcvt.d.lu` | 18 |
| `feq.d` | 15 | `fle.d` | 14 |
| `fmadd.d` | 13 | `fcvt.d.l` | 12 |
| `fcvt.l.d` | 9 | `fcvt.wu.d` | 9 |
| `fabs.d` | 4 | `fmv.w.x` | 4 |
| `fcvt.d.s` / `fcvt.s.d` | 3 / 2 | `fmsub.d` / `fnmsub.d` | 2 / 3 |
| `fsqrt.d` | 1 | `fmv.x.w` | 1 |
| `flw` / `fsw` | 2 / 2 | | |

最早的一条 FP 指令（`.text` 前部就出现，不是冷路径）：

```
   25d5e:  a2f517d3   flt.d  a5,fa0,fa5
   25d74:  d207b787   fld    fa5,-736(a5)
   25d78:  12f57553   fmul.d fa0,fa0,fa5
```

**推论（对内核的硬要求）：**

1. **`sstatus.FS` 必须在进入用户态之前置为 `Initial`（非 `Off`）。** 否则第一条 `fld`/`fadd.d`
   就触发非法指令异常；而按团队的 A1 描述，非法指令不委派到 S 模式 ⇒ 落 M 模式 ⇒ 不可诊断。
   **这不是猜测**：99 万字节里有 1,674 条 FP 指令、含 651 条访存型 `fld/fsd`，
   在 busybox 启动路径上必然命中，不存在「也许用不到浮点」的空间。
2. 硬件侧不是问题：QEMU `virt` 的 rv64 CPU 默认带 F/D，内核本身按 `-march=rv64gc` 编译。
   缺的只是**内核把 FS 打开**（以及若不只一个 FP 用户任务，还要做 FP 寄存器上下文切换；
   单进程跑 busybox 时后者不紧急，但 S 模式内核自己若也用 FP 则必须用 `f` 指令前后小心）。
3. 若刻意想**绕开**浮点依赖，只能换成 **soft-float（lp64/`rv64imac`）** 构建的静态 busybox。
   上面两个候选源（Alpine、Debian riscv64）**都是 lp64d 硬浮点**，现成镜像里拿不到 soft-float 版；
   要 soft-float 就得自己交叉编译（见 §4，成本高）。**建议不要绕，直接实现 FS 置位** ——
   它本来就是 RISC-V 上跑 Linux 用户态的必要条件。

附：`user/busybox` 里有 **244 个 `ecall` 位点**（信息性数据，供后续「让 busybox 自己报 ENOSYS」
那一步参考，非本任务结论）。

---

## 4. 源码自建可行性评估 —— **明确结论：本机不可行**

任务要求「给明确结论而非猜测」。结论是**否**，且证据是编译器的实际报错，不是推断。

本机唯一的 riscv 编译器是 Homebrew 的 `riscv64-elf-gcc` **16.1.0**（bare-metal 工具链）：

```
$ riscv64-elf-gcc -dumpmachine
riscv64-elf

$ echo | riscv64-elf-gcc -E -Wp,-v -x c -
ignoring nonexistent directory ".../../../../../riscv64-elf/sys-include"
ignoring nonexistent directory ".../../../../../riscv64-elf/include"
#include <...> search starts here:
 .../gcc/riscv64-elf/16.1.0/include
 .../gcc/riscv64-elf/16.1.0/include-fixed
End of search list.
```

即 `<...>` 搜索路径**只有 GCC 自带的 `include`**：没有 `riscv64-elf/sys-include`，
**没有 newlib**，`riscv64-elf/include` 根本不存在。实测编译：

```
$ cat t.c
#include <stdio.h>
#include <unistd.h>
#include <sys/mman.h>
int main(){return 0;}
$ riscv64-elf-gcc -static t.c -o t.elf
t.c:1:10: fatal error: stdio.h: No such file or directory
    1 | #include <stdio.h>
      |          ^~~~~~~~~
compilation terminated.
```

补充查明：

- `riscv64-elf-gcc -print-sysroot` → `riscv64-elf`（相对名，无实际 sysroot 树）；
  `/opt/homebrew/Cellar/riscv64-elf-gcc/16.1.0/` 下只有 `bin lib libexec share`，
  没有 `riscv64-elf/` 头文件或库树。
- `find /opt/homebrew -name 'libc.a'` → **全机零个**（更别说 riscv 的）。
- `ls /opt/homebrew/bin | grep riscv` → 只有 `riscv64-elf-*`，**没有任何 `riscv64-*-linux-gnu-*`**。

**判断：busybox 需要 libc（`fork`/`execve`/`mmap`/`ioctl` … 与 Linux 内核头），
而本机工具链连 `<stdio.h>` 都没有。用 `riscv64-elf-gcc` 直接构建 busybox 不可行 —— 无争议、非猜测。**

理论上仍存在一条「先交叉编译 musl + Linux 头文件，再用同一套 GCC 编 busybox」的路径，
但那是一个独立的、多小时的工程（且 `riscv64-elf` 目标名与 `--target=riscv64-linux-musl` 的
规格对齐需要额外处理）。**既然现成的静态 musl 二进制已经拿到且验证通过，这条路没有理由走。**

---

## 5. 已证实可达但**未使用**的备选源（留给后续需要时）

| 备选 | HTTP | 说明 |
|---|---|---|
| `https://dl-cdn.alpinelinux.org/alpine/edge/main/riscv64/busybox-static-1.38.0-r7.apk` | 200 | 更新（1.38.0），同样是 musl 静态。若 1.36.1 有 applet 缺失可换 |
| `https://deb.debian.org/debian/pool/main/b/busybox/busybox-static_1.38.0-3+b1_riscv64.deb` | 200 | **glibc 静态**。体积更大、启动时调用面更宽 ⇒ 对 22 个系统调用的内核**更不利**，列第二 |
| `https://landley.net/` | 200 | Aboriginal / mkroot 预编译 rootfs 传统发布地，未深挖 |
| `https://cdn.kernel.org/` | 200 | 仅对「自建源码路线」有意义 |

另：`mirrors.tuna.tsinghua.edu.cn/alpine/...` 全程可用，是 `dl-cdn` 失效时的镜像后备。

---

## 6. 与构建系统的对接（供下一步，非本任务改动）

读过 `Makefile` 后确认，新文件 `user/busybox` 不会误触发任何规则：

- 用户程序规则是 `$(BUILD)/user_%.o: user/%.cpp`，且 `USER_PROGS := memtest init echo ls chain`
  是**显式列表**（第 119 行），没有 `user/*` 通配 ⇒ `user/busybox`（无扩展名）不会被当作 C++ 源。
- `tools/gates.py` 只扫 `src/` ⇒ 也不受影响。

真正需要下一步做的是（**本任务未改任何 Makefile**，仅记录）：

1. `INITRAMFS_ITEMS`（第 153 行附近）加 ` /bin/busybox=user/busybox`；
2. `tools/mkcpio.py` 需能接受**非 ELF**的普通文件条目（目前条目全是 `user_*.elf`）；
3. `$(BUILD)/user/blob.S.o` 的依赖链是否也要带上 `user/busybox` —— 取决于内核是否仍要内嵌它；
4. 注意 `.gitignore` **不**包含 `user/busybox`（只有 `build/`、`*.o`、`*.elf`、`*.bin`），
   意味着这个 997 KB 二进制会被 `git add` 到库里。要不要 ignore 是 captain 的决定。

---

## 7. 复现命令（一键）

```bash
cd /Users/a1-6/Desktop/chat
URL=https://dl-cdn.alpinelinux.org/alpine/v3.20/main/riscv64/busybox-static-1.36.1-r31.apk
curl -sSL -o /tmp/busybox-static.apk "$URL"
shasum -a 256 /tmp/busybox-static.apk
# 期望 53b1ca9a43d1af9f956faa32740ed50fd1eb972ca9c1ee9911c3e7ec5714bb2d
tar xzOf /tmp/busybox-static.apk bin/busybox.static > user/busybox
chmod 755 user/busybox
# 期望 8ab4863abdfdb5b997fc770ee57a8e03e2f5f957af82013c8275b4d5fe568481
shasum -a 256 user/busybox
file user/busybox
riscv64-elf-readelf -h user/busybox | grep -E 'Class|Machine|Type|Flags'
riscv64-elf-readelf -d user/busybox      # 期望 "There is no dynamic section in this file."
```

---

## 8. 局限与未做（不夸大结论）

- **未执行**该二进制（本机 macOS 跑不了 riscv64；任务亦明令禁止），全部结论来自静态检查。
- **未验证** Alpine apk 的 RSA 签名（本机无 Alpine 公钥）；用双独立镜像 sha256 一致 + ELF 自洽替代。
- **未穷举** `landley.net`、`kernel.org`、`ports.ubuntu.com` 上的可能性 ——
  它们在已有验证通过的主结果后属于多余成本；其中 `dl-cdn` 与 `tuna` 两条 Alpine 路线已足够。
- **未尝试** Debian `busybox-static` 的 riscv64 deb 实际下载（仅 HEAD 200 确认存在且列出候选），
  因为它对 22 个系统调用的内核更不利（glibc）。
- `user/busybox` 的 applet 覆盖范围**未逐一核对**（例如 `sh`/`ash`、`mount`、`mdev` 是否在
  1.36.1 的 Alpine defconfig 中启用）。若后续 busybox 报「applet not found」，可改用
  `busybox` 包（动态）或 edge 的 1.38.0 静态包，或自行构建 —— 但那是另一个任务。
