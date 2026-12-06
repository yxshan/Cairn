# 构建入口：把 src/ 与 user/ 编成可引导镜像，并提供测试与门禁的快捷目标。
#
# @brief v1 内核的构建入口（M0 里程碑的构建脚本）。
#
# @resp   编译并链接内核与用户程序，产出 build/kernel.bin；
#         生成 initramfs 归档与 virtio 磁盘镜像；
#         提供 run / test / checks / gates / gate-audit 这些快捷目标，
#         并把「内存大小」这一个量同时喂给编译器与 QEMU。
# @nonresp 不实现任何门禁规则本身 —— 规则在 tools/gates.py 与 tools/gate_audit.py 里，
#         本文件只负责调用；也不决定测试判据，判据就是 test-l2 配方里那一串 grep。
# @onfail 编译或链接失败时由编译器与链接器的退出码终止 make（不产出半成品镜像）；
#         测试目标的失败由配方里的 grep 判据累积成非零退出码，本文件不做重试。
#
# @note 工具链：编译用 Homebrew LLVM（Apple clang 无法生成 riscv64）；
#       链接用已装的 GNU riscv64-elf-ld（ld.lld 在本机 macOS 14 不可得）。
# @see ADR-0008
# @see ADR-0009
# @see S4.8

LLVM_DIR := /opt/homebrew/opt/llvm/bin
CXX      := $(LLVM_DIR)/clang++
HOSTCXX  := $(LLVM_DIR)/clang++
LD       := riscv64-elf-ld
OBJCOPY  := riscv64-elf-objcopy
OBJDUMP  := riscv64-elf-objdump
# L1 门禁的引擎：和编译器同一个 LLVM 目录，路径同样写死（参见 S4.8 与 S6.7 的门禁表）。
CLANG_TIDY := $(LLVM_DIR)/clang-tidy

TARGET    := riscv64-unknown-elf
ARCHFLAGS := --target=$(TARGET) -march=rv64gc -mabi=lp64 -mcmodel=medany -mno-relax

# 旗标集合：逐条对照标准写成（参见 S4.1），勿随意增删。
# 内存大小：唯一权威来源。同时喂给 QEMU 的 -m 与编译器的 -DCAIRN_RAM_MB，
# 所以"内核以为有多少内存"与"机器真有多少内存"不可能漂移。
# 取 512 MiB 是为了满足验收判据里的「单个 128 MiB 分配」（参见 S6.4 的 V9）：
# 128 MiB 的机器装不下这一条。
RAM_MB   := 512

# 归档条目在 cpio 头里写下的 mtime。用【固定值】而不是"现在"：
# ① 可复现构建（同一份源码两次构建的 initramfs 逐字节相同）；
# ② 判据才能写精确值（`ls -l` 的日期列不再是 0，也不是每次变）。
ARCHIVE_MTIME ?= 1600000000

N3_SERIAL ?= 0
DATA_BOOT ?= 0
KERNEL_LOG ?= $(if $(filter 2,$(N3_SERIAL)),0,1)
BUILD    := build

CXXFLAGS := $(ARCHFLAGS) -std=c++20 -ffreestanding \
            -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit \
            -nostdlib -nostdinc++ \
            -Wall -Wextra -Werror -Wvla -Wframe-larger-than=4096 \
            -Iinclude -O2 -g -ffunction-sections -fdata-sections \
            -DCAIRN_RAM_MB=$(RAM_MB) -DCAIRN_N3_SERIAL=$(N3_SERIAL) \
            -DCAIRN_ARCHIVE_MTIME=$(ARCHIVE_MTIME) -DCAIRN_DATA_BOOT=$(DATA_BOOT) \
            -DCAIRN_KERNEL_LOG=$(KERNEL_LOG) \
	            -MMD -MP

ASFLAGS  := $(ARCHFLAGS) -Iinclude -DCAIRN_RAM_MB=$(RAM_MB) \
            -DCAIRN_INITRAMFS_PATH='"$(BUILD)/initramfs.cpio"'
LDFLAGS  := -T linker.ld -nostdlib --no-relax -Map $(BUILD)/kernel.map

# L1（AST）门禁的旗标：与真实构建同源（直接取自 CXXFLAGS），只去掉两处：
#   · `-MMD -MP` —— 那是给 -c 用的依赖生成，clang-tidy 会顺手写出 .d 文件，不属它的职责；
#   · `-Werror`  —— 这一层的判据是 F11 与 F4（参见 S4.7），编译器警告的门禁在 make 本身。
L1_CXXFLAGS := $(filter-out -MMD -MP -Werror,$(CXXFLAGS))

# L1（宿主）用：纯核心在宿主编译，static_assert 在此求值（参见 F2 的纯粹性判据）
HOSTCFLAGS := -std=c++20 -ffreestanding -fno-exceptions -fno-rtti -nostdinc++ \
              -Iinclude -Wall -Wextra -Werror -DCAIRN_RAM_MB=$(RAM_MB)

# L1 的测试文件是 hosted 的（它们用 <cstdio> 之类），而被测的纯核心是 freestanding 的。
# 两者旗标必须分开：混成一套会让测试文件找不到标准头（M0-12 实测踩到）。
HOSTTESTFLAGS := -std=c++20 -Iinclude -Wall -Wextra -Werror -DCAIRN_RAM_MB=$(RAM_MB)

# 用户程序（参见 V9 的判据）：独立编译与链接，产出 raw binary 供 `src/user/blob.S` 内嵌。
# 它们不放在 `src/` 下，因为 `tools/gates.py` 扫 `src/`，
# 而用户态做 `reinterpret_cast` 是正常的（`reinterpret_cast` 的禁令只管内核代码，
# 参见 ADR-0015）。
# `make FAST=1` 会跳过 `memtest` 的 128 MiB 逐字节测试（那是整个启动最慢的一段）。
# 它只影响迭代速度：默认 0 表示完整，所以 `make test` 的判据不变。
FAST     ?= 0


USERFLAGS := $(ARCHFLAGS) -std=c++20 -ffreestanding -fno-exceptions -fno-rtti \
             -fno-threadsafe-statics -nostdlib -nostdinc++ -Wall -Wextra -Werror \
             -O2 -ffunction-sections -fdata-sections -MMD -MP \
             -DCAIRN_MEMTEST_FAST=$(FAST)

DISK     := $(BUILD)/disk.img
ELF      := $(BUILD)/kernel.elf
BIN      := $(BUILD)/kernel.bin

CSRCS    := $(shell find src -name '*.cpp' | sort)
ASRCS    := $(shell find src -name '*.S'   | sort)
# 目标名要带源文件扩展名（`trap.cpp.o` / `trap.S.o`）。
# 不这样做的话 `trap.S` 与 `trap.cpp` 会产出同一个 `trap.o`，
# 后者静默覆盖前者，症状是"汇编里定义的符号未定义"（M0-8 实测踩到）。
# 另外要用 `addsuffix`，不能用 `$(patsubst ...).o`：后者在多元素展开时
# 只会给最后一个元素加后缀（M0-8 实测踩到的第二个构建坑）。
OBJS     := $(addsuffix .o,$(patsubst src/%,$(BUILD)/%,$(CSRCS))) \
            $(addsuffix .o,$(patsubst src/%,$(BUILD)/%,$(ASRCS)))
CORES    := $(shell find src -name 'core_*.cpp' | sort)

# 头文件依赖：`-MMD -MP` 产出 .d，这里引入。
# 少了这一步，改头文件不会触发重编译，症状是"改了看不到效果"，
# 或者更糟：链接到旧的函数签名（M0-17 实测踩到）。这也是前面几次
# "陈旧二进制导致追不存在的 bug"的根因之一。
DEPS     := $(OBJS:.o=.d) $(BUILD)/user_rt.d $(BUILD)/user_memtest.d $(BUILD)/user_init.d $(BUILD)/user_echo.d $(BUILD)/user_ls.d $(BUILD)/user_chain.d $(BUILD)/user_fp.d $(BUILD)/user_b3.d $(BUILD)/user_fault.d $(BUILD)/user_cloexec.d $(BUILD)/user_n1.d $(BUILD)/user_n2.d $(BUILD)/user_n3_serial.d $(BUILD)/user_n3_shell.d $(BUILD)/user_n3_job.d $(BUILD)/user_n4.d $(BUILD)/user_n52.d $(BUILD)/user_n6.d $(BUILD)/user_cairn_run.d $(BUILD)/user_cairn_sync.d $(BUILD)/user_cairn_workspace.d
-include $(DEPS)

QEMU     := qemu-system-riscv64
# 块设备走 virtio-mmio（参见 V12 与 04-dev 的 D13：不用 PCIe 主桥）
# L3 的出口：virtio-serial 的 emerg_wr 把事件流送到宿主文件（阶段 1 的唯一通路）。
# `-global virtio-mmio.force-legacy=false` 对它是功能性的：emerg_wr 的偏移是 modern 布局。
# 加这个设备不影响内核启动（实测过：块设备仍能从 8 个槽位里找到），见 docs/v1/检查系统-L3L2.md。
QEMUFLAGS:= -machine virt -m $(RAM_MB)M -nographic -bios default -kernel $(BIN) \
            -drive if=none,file=$(DISK),format=raw,id=hd0 \
            -device virtio-blk-device,drive=hd0 \
            -global virtio-mmio.force-legacy=false \
            -chardev file,id=trace,path=$(BUILD)/trace.out \
            -device virtio-serial-device -device virtconsole,chardev=trace
# L3 宿主 dump 的时间窗：要等事件通道初始化之后（引导早期就初始化了，12 秒足够）。
TRACE_SECS ?= 12
# 启动时限。这是 QEMU 的固定等待，不是性能断言：跑满这么久再 kill，然后查日志。
# 数值是历次实测逼出来的：引导加全部 L2 检查约 4 秒；此后用户程序要做 128 MiB 的
# 字节级遍历，4 秒太贴边（慢机器上会被截断，表现成"断言缺失"），于是放宽到 10。
# 再往后还要多跑一遍用户态（fork + exec + wait），整体约 50 秒，于是放宽到 120。
# M0-17 又提到 180：加了信号测试之后整个用户程序超过了原来的 120。
# 每一次都是同一条教训 —— 被截断的表现是"断言缺失"，很难查，宁可等久一点。
RUNSECS  := 180

# 必须显式指定默认目标。
# `-include $(DEPS)` 把 .d 文件里的规则也读了进来 —— 如果那些规则出现在 `all:` 之前，
# make 的默认目标就会变成 .d 里的第一个目标（.o 文件），于是
# `make` 报成功却什么都不建。M0-17 实测踩到：内核镜像压根没生成，
# 而我以为构建是好的，对着陈旧二进制追了半天幽灵。
.DEFAULT_GOAL := all

.PHONY: all run shell shell-run test test-l1 test-l2 checks gates gates-lex gates-l1 gates-l1-baseline gates-ledger gates-trace gate-audit doc-numbers trace-dump trace-stream dump clean

all: $(BIN)

$(BUILD)/%.cpp.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD)/.n3-serial-$(N3_SERIAL)-data-$(DATA_BOOT)-log-$(KERNEL_LOG):
	@mkdir -p $(BUILD)
	@rm -f $(BUILD)/.n3-serial-*
	@touch $@

$(BUILD)/syscall/boot_seq.cpp.o: $(BUILD)/.n3-serial-$(N3_SERIAL)-data-$(DATA_BOOT)-log-$(KERNEL_LOG)

$(BUILD)/%.S.o: src/%.S
	@mkdir -p $(dir $@)
	$(CXX) $(ASFLAGS) -c $< -o $@

$(ELF): $(OBJS) linker.ld
	$(LD) $(LDFLAGS) -o $@ $(OBJS)
	@echo "  ✓ 链接完成：$@"

# 分两步、显式用 `$(LD)`：直接让 clang++ 链接会调宿主的 ld（Apple 那个），
# 它不认 `-Bstatic` 之类的 RISC-V 选项（M0-12 实测踩到）。
# 用户程序走同一条流水线：先编译，再用 riscv64-elf-ld 链接，最后内嵌进内核镜像。
# `chain` 是"同一进程连续 execve 两次"的最小载体（参见 t6 的 trap 栈越界判据）。
USER_PROGS := memtest init echo ls chain fp b3 fault cloexec n1 n2 n3_serial n3_shell n3_job n4 n52 n6 cairn_run cairn_sync cairn_workspace

$(BUILD)/user_%.elf: $(BUILD)/user_%.o $(BUILD)/user_rt.o user/user.ld
	$(LD) -T user/user.ld -nostdlib --no-relax -o $@ 	  $(BUILD)/user_$*.o $(BUILD)/user_rt.o

$(BUILD)/user_%.o: user/%.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(USERFLAGS) -c $< -o $@

# FAST 变化时必须强制重建 `memtest`。
# 否则 `.o` 会被当成"最新"，`make`（FAST=0）沿用上次 FAST=1 编出来的二进制，
# 于是 `make test` 会静默地用一个跳过 128 MiB 的 memtest 并报错（实测踩到）。
$(BUILD)/.fast$(FAST):
	@rm -f $(BUILD)/.fast*
	@mkdir -p $(BUILD)
	@touch $@

$(BUILD)/user_memtest.o: $(BUILD)/.fast$(FAST)

$(BUILD)/user_rt.o: user/rt.cpp
	@mkdir -p $(BUILD)
	$(CXX) $(USERFLAGS) -c $< -o $@
	@mkdir -p $(BUILD)
	$(CXX) $(USERFLAGS) -c $< -o $@

# `blob.S` 里 `.incbin` 的就是那个 ELF，所以汇编之前它必须先存在。
# （参见 V10：从那时起不再转成裸二进制，内核改用 `vm::load_elf` 按程序头装载。）
$(BUILD)/user/blob.S.o: $(addsuffix .elf,$(addprefix $(BUILD)/user_,$(USER_PROGS)))

# ---- initramfs（参见 V11）：CPIO newc 归档 ----
# 内容来自同一个用户程序列表，所以"内核里内嵌的程序"与"initramfs 里的程序"
# 不可能漂移 —— 这一点由下面那条 blob.S 的依赖关系保证。
INITRAMFS_ITEMS := /init=$(BUILD)/user_init.elf /bin/echo=$(BUILD)/user_echo.elf \
                   /bin/ls=$(BUILD)/user_ls.elf /bin/chain=$(BUILD)/user_chain.elf \
                   /bin/fp=$(BUILD)/user_fp.elf /bin/b3=$(BUILD)/user_b3.elf \
                   /bin/fault=$(BUILD)/user_fault.elf /bin/cloexec=$(BUILD)/user_cloexec.elf \
                   /bin/n3-serial=$(BUILD)/user_n3_serial.elf /bin/n3-shell=$(BUILD)/user_n3_shell.elf \
                   /bin/n3-job=$(BUILD)/user_n3_job.elf /bin/n4=$(BUILD)/user_n4.elf \
                   /bin/n6=$(BUILD)/user_n6.elf /bin/cairn-run=$(BUILD)/user_cairn_run.elf \
                   /bin/cairn-sync=$(BUILD)/user_cairn_sync.elf /bin/cairn-workspace=$(BUILD)/user_cairn_workspace.elf \
                   /bin/n52=$(BUILD)/user_n52.elf \
                   /bin/n2=$(BUILD)/user_n2.elf /bin/n1=$(BUILD)/user_n1.elf /bin/busybox=user/busybox@755 \
                   /memtest=$(BUILD)/user_memtest.elf /hello.txt=user/hello.txt

# `user/busybox` 是外部交付的产物（参见 t2 的交付说明）：它没有 `.elf` 后缀、
# 不会被上面的规则误编译，所以必须作为显式依赖出现 ——
# 否则删掉 build/ 之后 make 不知道要不要重建归档。
$(BUILD)/initramfs.cpio: $(addsuffix .elf,$(addprefix $(BUILD)/user_,$(USER_PROGS))) \
                         user/hello.txt user/busybox tools/mkcpio.py
	@python3 tools/mkcpio.py $@ $(INITRAMFS_ITEMS)

$(BUILD)/fs/initramfs.S.o: $(BUILD)/initramfs.cpio

# 1 MiB 的磁盘镜像（够放一个扇区的超块，也够看出"是不是同一块盘"）
$(DISK):
	@mkdir -p $(BUILD)
	@dd if=/dev/zero of=$@ bs=512 count=2048 2>/dev/null
	@printf "  ✓ 磁盘镜像：%s（%s 字节，已清零）\n" "$@" "$$(wc -c < $@ | tr -d ' ')"

$(BIN): $(ELF)
	$(OBJCOPY) -O binary $< $@
	@printf "  ✓ 裸镜像：%s（%s 字节）\n" "$@" "$$(wc -c < $@ | tr -d ' ')"

## 启动并显示输出（QEMU 会一直跑，故限时后杀掉）
# `run` 必须依赖 `$(DISK)`：它是 virtio-blk 的持久盘，而 `make clean` 会删掉它。
# 不依赖的话，`make clean && make run` 会让 QEMU 直接起不来（实测踩到），
# 手敲 qemu 命令时更容易踩 —— 表现为"运行了但什么都没有"。
run: $(BIN) $(DISK)
	@$(QEMU) $(QEMUFLAGS) > $(BUILD)/run.log 2>&1 & \
	pid=$$!; sleep $(RUNSECS); kill $$pid 2>/dev/null || true; wait $$pid 2>/dev/null || true; \
	cat $(BUILD)/run.log

## 在当前宿主终端直接操作 Cairn，使用独立构建目录和测试盘。
shell:
	@$(MAKE) --silent --no-print-directory BUILD=build/shell FAST=1 N3_SERIAL=2 shell-run

shell-run: $(BIN) $(DISK)
	@test "$(N3_SERIAL)" = "2"
	@exec $(QEMU) $(QEMUFLAGS)

## 验收口径（参见 S6.2）：make test 等于 make test-l1 加 make test-l2
test: test-l1 test-l2
	@test "$(FAST)" = "0" || { \
	  echo "  ✗ make test 需要完整构建（FAST=$(FAST) 的 memtest 跳过 128 MiB）"; \
	  echo "    请先 make clean，再用默认的 FAST=0"; exit 1; }

## L1 hosted：纯核心在宿主编译（static_assert 在此求值，参见 F2），再加运行期格式化测试
test-l1:
	@echo "=== L1（hosted）==="
	@for f in $(CORES); do \
	  $(HOSTCXX) $(HOSTCFLAGS) -fsyntax-only $$f || exit 1; \
	  printf "  ✓ %-30s static_assert 全部成立\n" "$$f"; \
	done
	@mkdir -p $(BUILD)
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/lib/core_fmt.cpp -o $(BUILD)/host_core_fmt.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/fmt_test.cpp -o $(BUILD)/fmt_test.o
	@$(HOSTCXX) $(BUILD)/fmt_test.o $(BUILD)/host_core_fmt.o -o $(BUILD)/fmt_test
	@$(BUILD)/fmt_test
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/vm/core_phys.cpp -o $(BUILD)/host_core_phys.o
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/vm/phys.cpp -o $(BUILD)/host_phys.o
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/lib/console.cpp -o $(BUILD)/host_console.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/phys_test.cpp -o $(BUILD)/phys_test.o
	@$(HOSTCXX) $(BUILD)/phys_test.o $(BUILD)/host_core_phys.o $(BUILD)/host_phys.o \
	           $(BUILD)/host_console.o $(BUILD)/host_core_fmt.o -o $(BUILD)/phys_test
	@$(BUILD)/phys_test
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/cap/core_rights.cpp -o $(BUILD)/host_core_rights.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/cap_test.cpp -o $(BUILD)/cap_test.o
	@$(HOSTCXX) $(BUILD)/cap_test.o $(BUILD)/host_core_rights.o -o $(BUILD)/cap_test
	@$(BUILD)/cap_test
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/cap/core_slot.cpp -o $(BUILD)/host_core_slot.o
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/cap/space.cpp -o $(BUILD)/host_space.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/cap_table_test.cpp -o $(BUILD)/cap_table_test.o
	@$(HOSTCXX) $(BUILD)/cap_table_test.o $(BUILD)/host_space.o $(BUILD)/host_core_slot.o \
	           $(BUILD)/host_core_rights.o -o $(BUILD)/cap_table_test
	@$(BUILD)/cap_table_test
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/vm/core_map.cpp -o $(BUILD)/host_core_map.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/vm_map_test.cpp -o $(BUILD)/vm_map_test.o
	@$(HOSTCXX) $(BUILD)/vm_map_test.o $(BUILD)/host_core_map.o -o $(BUILD)/vm_map_test
	@$(BUILD)/vm_map_test
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/vm/core_argblock.cpp -o $(BUILD)/host_core_argblock.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/argblock_test.cpp -o $(BUILD)/argblock_test.o
	@$(HOSTCXX) $(BUILD)/argblock_test.o $(BUILD)/host_core_argblock.o -o $(BUILD)/argblock_test
	@$(BUILD)/argblock_test
	@$(HOSTCXX) $(HOSTCFLAGS) -c src/proc/ofd.cpp -o $(BUILD)/host_ofd.o
	@$(HOSTCXX) $(HOSTTESTFLAGS) -c test/l1/ofd_test.cpp -o $(BUILD)/ofd_test.o
	@$(HOSTCXX) $(BUILD)/ofd_test.o $(BUILD)/host_ofd.o $(BUILD)/host_console.o $(BUILD)/host_core_fmt.o -o $(BUILD)/ofd_test
	@$(BUILD)/ofd_test

## L2 端到端：QEMU 启动 + 串口匹配
test-l2: $(BIN)
	@test "$(N3_SERIAL)" = "0" && test "$(DATA_BOOT)" = "0" && test "$(KERNEL_LOG)" = "1" || { echo "make test needs the selftest boot profile"; exit 1; }
	@echo "=== L2（QEMU 端到端）==="
	@disk=$$(mktemp "$(BUILD)/test-disk.XXXXXX") || exit 1; \
	trap 'rm -f "$$disk"' EXIT; \
	dd if=/dev/zero of="$$disk" bs=512 count=2048 2>/dev/null || exit 1; \
	$(QEMU) $(subst file=$(DISK),file="$$disk",$(QEMUFLAGS)) > $(BUILD)/run.log 2>&1 & \
	pid=$$!; sleep $(RUNSECS); kill $$pid 2>/dev/null || true; wait $$pid 2>/dev/null || true; \
	ok=1; \
	for want in 'V0 reached' 'higher-half OK' 'pte asm<->cpp agreement OK' 'vm core OK' 'lib core OK' 'phys frames OK' 'cap table OK' 'sstc OK' 'direct map OK' 'vm map OK' 'timer OK' 'sched OK' 'chan OK' 'blk OK' 'fs OK' 'user OK' 'proc OK'; do \
	  grep -q "$$want" $(BUILD)/run.log || { echo "  ✗ 缺：$$want"; ok=0; }; \
	done; \
	grep -q 'hello from U-mode' $(BUILD)/run.log || { echo "  ✗ 用户程序没有输出"; ok=0; }; \
	grep -q 'memtest OK' $(BUILD)/run.log || { echo "  ✗ 内存系统调用判据未通过"; ok=0; }; \
	grep -q 'blk: flush OK' $(BUILD)/run.log || { echo "  ✗ 块设备刷新判据未通过"; ok=0; }; \
	grep -q 'child: execve' $(BUILD)/run.log || { echo "  ✗ 子进程没有 exec"; ok=0; }; \
	grep -q 'echo: hello from exec' $(BUILD)/run.log || { echo "  ✗ exec 出来的程序没跑"; ok=0; }; \
	grep -q 'echo: argv = echo hello-from-execve' $(BUILD)/run.log \
	  || { echo "  ✗ exec 出来的程序 argv 不对（trap 入口踩了用户的 t0 ⇒ argv[0] 乱码）"; ok=0; }; \
	grep -q 'chain: 第 1 个镜像' $(BUILD)/run.log \
	  || { echo "  ✗ 同一进程的第 2 次 execve 没发生（trap 栈越界判据的前提）"; ok=0; }; \
	grep -q 'fp: f8 + fcsr survived a trap OK' $(BUILD)/run.log \
	  || { echo "  ✗ f8/fcsr 没能跨 trap 存活（ADR-0020：FP 保存/恢复或帧缺 fcsr）"; ok=0; }; \
	grep -q 'child inherited f8=42.0 OK' $(BUILD)/run.log \
	  || { echo "  ✗ fork 没有继承 FP 环境（ADR-0020：clone 的帧拷贝必须 68 个字）"; ok=0; }; \
	grep -q 'fp: execve reset f8=0x0000000000000000 -> RESET OK' $(BUILD)/run.log \
	  || { echo "  ✗ execve 没有重置 FP 环境（ADR-0020：exec_into 必须复位 f/fcsr）"; ok=0; }; \
	grep -q 'fp: fork child exit=0 U-mode FP OK' $(BUILD)/run.log \
	  || { echo "  ✗ U 态浮点总判据没通过（ADR-0020）"; ok=0; }; \
	grep -q 'hostile: read(kernel addr) -> .* (EFAULT) OK' $(BUILD)/run.log \
	  || { echo "  ✗ 用户指针校验缺了内核地址那一格（P0-6）"; ok=0; }; \
	grep -q 'hostile: read(unmapped) -> .* (EFAULT) OK' $(BUILD)/run.log \
	  || { echo "  ✗ 用户指针校验缺了未映射地址那一格（P0-6）"; ok=0; }; \
	grep -q 'hostile: read(valid buf) -> 4 OK' $(BUILD)/run.log \
	  || { echo "  ✗ 合法指针被误挡（P0-6 的门禁把好路径也挡了）"; ok=0; }; \
	grep -q '\[n3\] grant lifecycle OK' $(BUILD)/run.log \
	  || { echo "  ✗ N3 终端授权失败回收自检未通过"; ok=0; }; \
	grep -q '\[n3\] foreground lifecycle OK' $(BUILD)/run.log \
	  || { echo "  ✗ N3 前台进程组生命周期自检未通过"; ok=0; }; \
	grep -q 'N1 lifecycle OK' $(BUILD)/run.log \
	  || { echo "  ✗ N1 资源所有权自检未完成"; ok=0; }; \
	grep -q 'N2 waits: .*active=0 timer-switches=[1-4]' $(BUILD)/run.log \
	  || { echo "  ✗ N2 阻塞与回收自检未通过"; ok=0; }; \
	grep -q 'n2: DONE checks=[1-9][0-9]* fails=0' $(BUILD)/run.log \
	  || { echo "  ✗ N2 等待回归未全部通过"; ok=0; }; \
	grep -q 'n2: child status=0' $(BUILD)/run.log \
	  || { echo "  ✗ N2 用户程序没有正常退出"; ok=0; }; \
	grep -q 'n1: DONE checks=[1-9][0-9]* fails=0' $(BUILD)/run.log \
	  || { echo "  ✗ N1 打开描述回归未全部通过"; ok=0; }; \
	grep -q 'n1: child status=0' $(BUILD)/run.log \
	  || { echo "  ✗ N1 用户程序没有正常退出"; ok=0; }; \
	grep -q '^n4: child status=0' $(BUILD)/run.log \
	  || { echo "  ✗ N4 文件身份回归未通过"; ok=0; }; \
	grep -q '^n6: child status=0' $(BUILD)/run.log \
	  || { echo "  ✗ N6 受限启动回归未通过"; ok=0; }; \
	grep -q '^n6: resource accounting OK' $(BUILD)/run.log \
	  || { echo "  ✗ N6 启动前后资源未回到基线"; ok=0; }; \
	grep -q 'child: sched::spawn 失败（在册 16/16' $(BUILD)/run.log \
	  || { echo "  ✗ N6 未触发调度容量导致的启动回收"; ok=0; }; \
	grep -q 'b3: 全部系统调用语义判据通过' $(BUILD)/run.log \
	  || { echo "  ✗ /bin/b3 的系统调用语义判据没全过（V14/B3-1）"; ok=0; }; \
	grep -q 'b3: child exit=0' $(BUILD)/run.log \
	  || { echo "  ✗ /bin/b3 自己没以 0 退出（V14/B3-1）"; ok=0; }; \
	grep -q 'dup 共享文件偏移.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ dup/dup3 没有共享文件偏移（F3：POSIX 的打开文件描述）"; ok=0; }; \
	grep -q 'wait4(9999) == -ECHILD（按 pid 过滤）.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ wait4 没有按 pid 过滤（F4）"; ok=0; }; \
	grep -q 'wait4(存在的子进程, WNOHANG) 未阻塞且回 0.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ wait4 的 WNOHANG 语义不对（F4）"; ok=0; }; \
	grep -q 'wait4: options=0x3' $(BUILD)/run.log \
	  || { echo "  ✗ wait4 的 a2 其它位没有在日志里登记（F4）"; ok=0; }; \
	grep -q 'openat(已存在文件, O_WRONLY) == -EROFS.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ openat 没有读 flags（F5：只读 fs 上的写意图应回 -EROFS）"; ok=0; }; \
	grep -q 'busybox rm -rf /bin 非 0 退出.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 范围外的 rm -rf 假成功（F6）"; ok=0; }; \
	grep -q 'rm -rf 之后 /bin/echo 仍然打得开.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 只读 fs 被删了内容（F6 的「东西还在」判据）"; ok=0; }; \
	grep -q 'rm -r 之后 /bin/echo 仍然打得开.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ rm -r（无 -f）之后没有检查「东西还在」（F6 的第 4 条门禁）"; ok=0; }; \
	grep -q 'dup3(2,1) == 1（把标准输出接回控制台）.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ fd 0/1/2 不是真表项（G2：dup3(2,1) 失败）"; ok=0; }; \
	grep -q 'dup3(1,2) == 2（shell 的 2>&1）.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ shell 的 2>&1（dup3(1,2)）不可用（G2）"; ok=0; }; \
	grep -q 'read(0) == 0（EOF；旧行为是 -EBADF）.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ read(0) 不是 EOF（G2：fd 0 没有真表项）"; ok=0; }; \
	grep -q 'close(1) 之后 write(1) == -EBADF（没有串口回落）.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ close(1) 之后 write(1) 还在偷偷写串口（G2 的假成功）"; ok=0; }; \
	grep -q 'FD_CLOEXEC 在 execve 时兑现.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ FD_CLOEXEC 没有在 execve 时兑现（G5）"; ok=0; }; \
	grep -q 'H1-fcntl F_DUPFD_CLOEXEC 返回 >=10 的 fd.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ fcntl(F_DUPFD_CLOEXEC) 未实现（H1）"; ok=0; }; \
	grep -q 'H1-F_DUPFD_CLOEXEC 的新 fd 带 FD_CLOEXEC.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ F_DUPFD_CLOEXEC 没有给新 fd 置 CLOEXEC（H1）"; ok=0; }; \
	grep -q 'H1-F_DUPFD 的新 fd 不带 FD_CLOEXEC（对照）.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ F_DUPFD 与 F_DUPFD_CLOEXEC 没区分开（H1 的对照）"; ok=0; }; \
	grep -q 'H1-未实现的 fcntl 命令回 EINVAL.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 未实现的 fcntl 命令没有回 EINVAL（H1）"; ok=0; }; \
	grep -q 'fcntl: fd=.* cmd=0x7ff' $(BUILD)/run.log \
	  || { echo "  ✗ 未实现的 fcntl 命令没有在日志里登记（H1 的可见性）"; ok=0; }; \
	grep -q 'H1-单层 2>&1 送进管道.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 单层 2>&1 没进管道（H1）"; ok=0; }; \
	grep -q 'H1-嵌套 2>&1 送进管道.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 嵌套 shell 的 2>&1 没进管道（H1：t13 只覆盖单层）"; ok=0; }; \
	grep -q 'H1-嵌套对照（显式 stderr，无 2>&1）管道为空.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 嵌套对照不为空（H1 的判据可能空转）"; ok=0; }; \
	grep -q 'H1-嵌套 2>&1 把显式 stderr 改道进管道.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ 嵌套 2>&1 没有把显式 stderr 改道（H1）"; ok=0; }; \
	[ "$$(grep -c 'caps: 继承 ' $(BUILD)/run.log)" = "0" ] \
	  || { echo "  ✗ 能力继承出现异常（H3：槽位被占或代数不一致）"; ok=0; }; \
	grep -q 'busybox sleep 1 比同构 exec 多花 >=1 秒.*OK' $(BUILD)/run.log \
	  || { echo "  ✗ busybox sleep 1 没睡（F8：墙钟判据）"; ok=0; }; \
	grep -q 'b3: INFO busybox rm -r /bin.*只看退出码会\*\*假通过\*\*' $(BUILD)/run.log \
	  || { echo "  ✗ 没有留下「rm -r 退出码不可作判据」的证据行（F6）"; ok=0; }; \
	grep -q 'execve: pid=.* -> /bin/busybox' $(BUILD)/run.log \
	  || { echo "  ✗ 静态 busybox 没有被 execve（V14/B6 的最小判据）"; ok=0; }; \
	grep -q 'hi-from-busybox-sh' $(BUILD)/run.log \
	  || { echo "  ✗ busybox sh -c 'echo' 没有输出（V14/B6）"; ok=0; }; \
	grep -q 'busybox: 现在跑 applet' $(BUILD)/run.log \
	  || { echo "  ✗ 没有跑 busybox 的基础 applet（V14/B6 的后半句）"; ok=0; }; \
	grep -q '^riscv64' $(BUILD)/run.log \
	  || { echo "  ✗ busybox 的 uname applet 没有输出 riscv64（uname(160) 没生效）"; ok=0; }; \
	grep -q 'busybox: applet uname child exit=0' $(BUILD)/run.log \
	  || { echo "  ✗ busybox 的 applet 没有以 0 退出"; ok=0; }; \
	grep -q 'T16-OK-NEW' $(BUILD)/run.log \
	  || { echo "  ✗ t16: 重定向到新文件没有成立（可写 fs 的创建路径）"; ok=0; }; \
	grep -q 'T16-OK-APP' $(BUILD)/run.log \
	  || { echo "  ✗ t16: 追加重定向没有成立（O_APPEND 或写路径）"; ok=0; }; \
	grep -q 'T16-OK-TRUNC' $(BUILD)/run.log \
	  || { echo "  ✗ t16: 截断重定向没有成立（O_TRUNC 或既有文件写路径）"; ok=0; }; \
	grep -q 'T16-OK-TOUCH' $(BUILD)/run.log \
	  || { echo "  ✗ t16: touch 没有成立（utimensat 或内容保持）"; ok=0; }; \
	grep -q 't16: T16-OK-UTIM-OVERLAY' $(BUILD)/run.log \
	  || { echo "  ✗ t16: 覆盖层条目的 utimensat 没有回 0（正对照）"; ok=0; }; \
	grep -q 't16: T16-OK-UTIM-ARCHIVE' $(BUILD)/run.log \
	  || { echo "  ✗ t16: 归档条目的 utimensat 没有回 -EROFS（假成功回来了）"; ok=0; }; \
	grep -q 'T18-OK-MTIME' $(BUILD)/run.log \
	  || { echo "  ✗ t18: mtime 写得进读不回（utimensat 假成功）"; ok=0; }; \
	grep -q 'T18-OK-LONGARG' $(BUILD)/run.log \
	  || { echo "  ✗ t18: 长脚本被截断（单条 argv 上限太小）"; ok=0; }; \
	grep -q 'T18-OK-CMDSUB-abc' $(BUILD)/run.log \
	  || { echo "  ✗ t18: 命令替换取不到内容（通道读没有阻塞语义）"; ok=0; }; \
	grep -q 'T20-OK-EOF-CLOSED' $(BUILD)/run.log \
	  || { echo "  ✗ t20: 写端已关时 read 没有立刻回 0（K2/K3）"; ok=0; }; \
	grep -q 'T20-OK-BLOCK-WAIT' $(BUILD)/run.log \
	  || { echo "  ✗ t20: 写端活着、数据稍后到时 read 没有等到（K2/K3：阻塞语义丢失）"; ok=0; }; \
	grep -q 'T20-OK-EOF-ZOMBIE' $(BUILD)/run.log \
	  || { echo "  ✗ t20: 僵尸写端没有被当成「没有活写端」（K2/K3）"; ok=0; }; \
	grep -q 'T20-CMDSUB-SLOW-is-abc' $(BUILD)/run.log \
	  || { echo "  ✗ t20: 慢生产者的命令替换拿不到数据（K1：只有快生产者路径测不到阻塞语义）"; ok=0; }; \
	grep -q 't20: T20-OK-E2BIG' $(BUILD)/run.log \
	  || { echo "  ✗ t20: 超长 argv 没有可检出的拒绝（K4：静默截断又回来了）"; ok=0; }; \
	grep -q 'echo: argv = echo a1 a2 a3 a4 a5 a6 a7 a8 a9 a10' $(BUILD)/run.log \
	  || { echo "  ✗ t20: argv 条数上限太小（K5：10 个参数被静默丢掉）"; ok=0; }; \
	grep -q 'fault: 全部判据通过（内核没有被用户故障打死）' $(BUILD)/run.log \
	  || { echo "  ✗ U 态故障打死了内核或没投 SIGSEGV/SIGILL（F1 / t8 的 blocker）"; ok=0; }; \
	grep -q 'fault: child exit=0' $(BUILD)/run.log \
	  || { echo "  ✗ /bin/fault 自己没以 0 退出"; ok=0; }; \
	[ "$$(grep -c PANIC $(BUILD)/run.log)" = "0" ] \
	  || { echo "  ✗ 运行日志里出现了 PANIC（内核不该 panic）"; ok=0; }; \
	grep -q 'file: read' $(BUILD)/run.log || { echo "  ✗ 用户程序没有读文件"; ok=0; }; \
	grep -q 'pipe: read' $(BUILD)/run.log || { echo "  ✗ 管道没通"; ok=0; }; \
	grep -q 'fdpass: child read the file it never opened' $(BUILD)/run.log \
	  || { echo "  ✗ fd 没有跨主体传递成功"; ok=0; }; \
	grep -q 'KILLED BY SIGTERM' $(BUILD)/run.log || { echo "  ✗ 信号默认动作没终止进程"; ok=0; }; \
	grep -q 'SURVIVED' $(BUILD)/run.log || { echo "  ✗ SIG_IGN 没生效"; ok=0; }; \
	grep -q 'child continued AFTER the handler' $(BUILD)/run.log \
	  || { echo "  ✗ 信号处理器/rt_sigreturn 没跑通"; ok=0; }; \
	grep -q 'code=7' $(BUILD)/run.log || { echo "  ✗ 退出码没有穿过 wait4"; ok=0; }; \
	grep -qE 'fork inherited [1-9]' $(BUILD)/run.log || { echo "  ✗ 能力继承复制了 0 个槽位"; ok=0; }; \
	for n in 1 16 128; do grep -q "^$$n MiB" $(BUILD)/run.log || { echo "  ✗ 缺 $$n MiB 的字节级校验"; ok=0; }; done; \
	grep -E '^\[m0\] [AB][0-9]' $(BUILD)/run.log | awk '{ if (NR>1 && substr($$2,1,1)==prev) bad=1; prev=substr($$2,1,1) } END { if (NR!=6 || bad) exit 1 }' \
	  || { echo "  ✗ 两个执行体没有交替输出"; ok=0; }; \
	grep -q 't22: T22-OK-SAFLAGS' $(BUILD)/run.log \
	  || { echo "  ✗ t22: rt_sigaction 没按真实布局读 sa_flags（P0-9）"; ok=0; }; \
	grep -q 't22: T22-OK-SIGSETSIZE' $(BUILD)/run.log \
	  || { echo "  ✗ t22: sigsetsize != 8 没有回 -EINVAL（P0-9）"; ok=0; }; \
	grep -q 'T22-OK-TRAMPOLINE' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 信号处理器没跑（内核蹦床页缺失或 ra 没接到它上面）"; ok=0; }; \
	grep -q 't22: T22-OK-TKILL' $(BUILD)/run.log \
	  || { echo "  ✗ t22: tkill(self, sig) 失败（musl 的 raise() 路径）"; ok=0; }; \
	grep -q 't22: T22-OK-AFTER-HANDLER' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 处理器返回之后没有继续执行（rt_sigreturn 没跑通）"; ok=0; }; \
	grep -q 't22: T22-OK-TKILL-ERRNO' $(BUILD)/run.log \
	  || { echo "  ✗ t22: tkill 的失败路径 errno 不对（ESRCH/EINVAL）"; ok=0; }; \
	grep -q 't22: T22-OK-SIGPIPE' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 向无读者的管道写没有投 SIGPIPE（静默丢数据）"; ok=0; }; \
	grep -q 't22: T22-OK-EPIPE' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 忽略 SIGPIPE 之后 write 没有回 -EPIPE"; ok=0; }; \
	grep -q 't22: T22-OK-CHAN-FULL' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 通道表用完没有回明确错误（-ENFILE），或通道被泄漏"; ok=0; }; \
	grep -q 't22: T22-OK-CHAN-RECLAIM' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 关闭管道端之后通道没有回收（槽位永久泄漏）"; ok=0; }; \
	grep -q 't22: T22-OK-LSL' $(BUILD)/run.log \
	  || { echo "  ✗ t22: busybox ls -l 没有跑起来或以非 0 退出"; ok=0; }; \
	grep -qE '^-rw-r--r-- +1 +0 +0 +[0-9]+ .*2020' $(BUILD)/run.log \
	  || { echo "  ✗ t22: ls -l 的权限段或日期列不对（归档 mtime 固定值对应 2020）"; ok=0; }; \
	grep -q 't22: T22-OK-NO-LINKAT' $(BUILD)/run.log \
	  || { echo "  ✗ t22: ln 的运行时证据缺失（未实现 applet 必须失败且造不出目标）"; ok=0; }; \
	grep -q 't22: T22-OK-NESTED-SUBST' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 三层嵌套命令替换没有正常结束"; ok=0; }; \
	grep -q 'T22-NESTED-DEEP-OK' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 嵌套命令替换的输出没回流（令牌没出现）"; ok=0; }; \
	grep -q 'echo: argv = echo b1 b2 .*b31' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 恰好 32 条 argv 被误拒或截断（Max_args 边界没修）"; ok=0; }; \
	grep -q 't22: T22-OK-ARGV32' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 32 条参数的 execve 没有跑起来"; ok=0; }; \
	grep -q 'execve: argv 超限（条数太多）' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 超限日志没说清是哪一侧越界（O1：条数太多那一侧）"; ok=0; }; \
	grep -q 't22: T22-OK-ARGC-MANY' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 条数超限没有回 -E2BIG（或日志没用到）"; ok=0; }; \
	grep -q 't22: T22-OK-MKDIRAT' $(BUILD)/run.log \
	  || { echo "  ✗ t22: mkdirat 的语义/errno 不对（EEXIST / 父不存在）"; ok=0; }; \
	grep -q 't22: T22-OK-CHDIR' $(BUILD)/run.log \
	  || { echo "  ✗ t22: chdir/getcwd/相对路径解析不对"; ok=0; }; \
	grep -q 't22: T22-OK-RENAMEAT2' $(BUILD)/run.log \
	  || { echo "  ✗ t22: renameat2 的语义/errno 不对"; ok=0; }; \
	grep -q 't22: T22-OK-UNLINKAT' $(BUILD)/run.log \
	  || { echo "  ✗ t22: unlinkat 的语义/errno 不对（EISDIR/EROFS/ENOENT）"; ok=0; }; \
	grep -q 't22: T22-OK-MPROTECT' $(BUILD)/run.log \
	  || { echo "  ✗ t22: mprotect 没有真的改页权限（子进程写只读页没被 SIGSEGV 打死）"; ok=0; }; \
	grep -q 'T22-OK-FOR-c' $(BUILD)/run.log \
	  || { echo "  ✗ t22: shell 的 for 循环不成立（真实 busybox）"; ok=0; }; \
	grep -q 'T22-OK-WHILE-2' $(BUILD)/run.log \
	  || { echo "  ✗ t22: shell 的 while + test + 算术不成立（真实 busybox）"; ok=0; }; \
	grep -q 'T22-OK-IF-THEN' $(BUILD)/run.log \
	  || { echo "  ✗ t22: shell 的 if/elif 不成立（真实 busybox）"; ok=0; }; \
	grep -q 'T22-OK-READ-pipe-x' $(BUILD)/run.log \
	  || { echo "  ✗ t22: `echo x | while read l` 不成立（管道读 + read 内建 + ppoll）"; ok=0; }; \
	grep -q 'T22-OK-CD-/bin' $(BUILD)/run.log \
	  || { echo "  ✗ t22: shell 的 cd/pwd（内建 + chdir + getcwd）不成立"; ok=0; }; \
	grep -q 'T22-OK-SH-TRAP-AFTER' $(BUILD)/run.log \
	  || { echo "  ✗ t22: 真实 busybox 的 trap 不成立（musl 布局信号 + 蹦床）"; ok=0; }; \
	[ "$$(grep -cE 't22: (MISS|BAD)|T22-BAD' $(BUILD)/run.log)" = "0" ] \
	  || { echo "  ✗ t22: 出现了 MISS/BAD 行（上面某条判据没成立）"; ok=0; }; \
	  echo "=== 持久化（V12 的 L3 判据：**重启后数据仍在**）==="; \
	  grep -q '超块无效' $(BUILD)/run.log || { echo "  ✗ 第 1 趟本应是全新磁盘"; ok=0; }; \
	  $(QEMU) $(subst file=$(DISK),file="$$disk",$(QEMUFLAGS)) > $(BUILD)/run2.log 2>&1 & \
	  p2=$$!; sleep $(RUNSECS); kill $$p2 2>/dev/null || true; wait $$p2 2>/dev/null || true; \
	  grep -q '这是第 1 次开机' $(BUILD)/run2.log \
	    || { echo "  ✗ 第 2 趟没读到第 1 趟写下的计数器"; ok=0; }; \
	  [ $$ok -eq 1 ] && echo "  ✓ 重启后数据仍在：第 1 趟留下的计数器被第 2 趟读到（1 → 2）"; \
	if [ $$ok -eq 1 ]; then echo "  ✓ V0 + higher-half + pte 一致性 + vm core + lib + 帧分配 + 能力表 + sstc + 页表映射 + 时钟 + 调度 + 通道 + 用户态 + 内存系统调用 + 进程 + 文件系统 + 块设备 + 管道与能力传递 + 信号 + 目录（内核侧）"; \
	echo "  ✓ V14 新增：U 态浮点（ADR-0020 544 B 帧）+ 用户指针校验（P0-6）+ 18 个系统调用语义（/bin/b3）+ 静态 busybox 的 sh -c 真实跑通"; \
	else echo "  —— 实际输出："; sed -n '/\[m0\]/p' $(BUILD)/run.log; exit 1; fi

## 二进制体检（参见 S4.2）：标准要求每次构建都做
checks: $(ELF)
	@echo "=== S4.2 二进制体检（三项均应为 0）==="
	@cx=$$($(OBJDUMP) -t $(ELF) | grep -c '__cxa_' || true); \
	 eh=$$($(OBJDUMP) -h $(ELF) | grep -c 'eh_frame' || true); \
	 un=$$($(OBJDUMP) -t $(ELF) | grep -c '^\*UND\*' || true); \
	 printf "  __cxa_* 符号     : %s\n  .eh_frame 段     : %s\n  未解析符号       : %s\n" "$$cx" "$$eh" "$$un"; \
	 if [ "$$cx" != 0 ] || [ "$$eh" != 0 ] || [ "$$un" != 0 ]; then echo "  ✗ 体检未通过"; exit 1; fi; \
	 echo "  ✓ 体检通过"

## 门禁（参见 S6.7；归属为 lib 的构建脚本）。词法级见 tools/gates.py，AST 级见 tools/l1_ast.py
# 两条子目标的顺序是有意的：先把快的词法门禁跑完（它覆盖 F1/F2 的近似、C4、注释、K6，参见 S6.7），
# 再跑需要 clang-tidy 的 L1。任一子目标非零都会让 make gates 非零。
gates: gates-lex gates-f1 gates-l1 gates-ledger gates-trace gates-registry

gates-lex:
	@python3 tools/gates.py

## 纯核心的符号级门禁（对应 F1，参见 docs/v1/检查系统-L1L4.md）：目标文件里不得有 arch:: / dev:: 的未解析引用
# 为什么不止词法：`using namespace kernel::arch;` 之后的裸 read_time() 在源码里
# 看不到 arch:: 前缀，词法门禁会漏（已用 A/B 实测：词法 0、本门禁 1）。
# 依赖 $(BIN)：没有目标文件时脚本会显式失败，不会静默通过。
gates-f1: $(BIN)
	@python3 tools/f1_symbols.py

## L1（编译器层）门禁：F11 与 F4 的 AST 判定，带存量基线棘轮（参见 docs/v1/检查系统-L1L4.md）
# 存量越线函数登记在 tools/l1_baseline.tsv：只准变短，不准新增、不准变长。
gates-l1:
	@python3 tools/l1_ast.py --tidy $(CLANG_TIDY) --flags "$(L1_CXXFLAGS)"

## L4（数据层）门禁：结构化 bug 台账的自证（形状 / 出处 / 编号 / 42 份报告全覆盖）
# 台账本身是人从 docs/v1 的散文报告里搬的，这条门禁守的是"搬得可追溯"，不是重新判定。
gates-ledger:
	@python3 tools/bug_ledger_check.py

## L3（结构化事件通道）的源码级门禁：四条形状契约 + 宿主解码器的自检
# 四条契约：崩溃路径不碰队列、先 emerg_wr 再 console、记录里不放字符串、记录 16 字节。
# 解码器自检用同一份 tools/trace_dump.py 的解码代码，避免"解码器自己写错还全绿"。
## 系统调用登记表的一致性门禁（G-A / G-B，参见 docs/v1/检查系统-L1L4.md）：
# 编号 / 分发表 / syscall_name 三者交叉校验。抓的是【能编译、能过其它门禁、却在运行期
# 静默出错】的两类：编号重复占用、编号与名字错配。
gates-registry:
	@python3 tools/syscall_registry.py

gates-trace:
	@python3 tools/trace_check.py
	@python3 tools/trace_dump.py --selftest

## L3 的宿主 dump：内核运行中经 QMP 的 pmemsave 取环形缓冲与崩溃记录，按 16 B 解码
# `--require-live` 把"seq 仍为 0（.bss 初值）"当成失败：这条判据能区分
# "读到的是运行期写过的值"与"读到的是还没被写过的零"。
trace-dump: $(BIN) $(DISK)
	@rm -f $(BUILD)/trace.out $(BUILD)/qmp.sock $(BUILD)/trace-ring.bin \
	       $(BUILD)/trace-panic.bin $(BUILD)/trace-seq.bin
	@$(QEMU) $(QEMUFLAGS) -qmp unix:$(BUILD)/qmp.sock,server=on,wait=off \
	    > $(BUILD)/run-trace.log 2>&1 & \
	pid=$$!; sleep $(TRACE_SECS); \
	python3 tools/trace_dump.py --elf $(ELF) --qmp $(BUILD)/qmp.sock \
	    --raw $(BUILD)/trace-ring.bin --panic-raw $(BUILD)/trace-panic.bin --require-live; \
	rc=$$?; kill $$pid 2>/dev/null || true; wait $$pid 2>/dev/null || true; exit $$rc

## L3 的 emerg_wr 分帧流解码（build/trace.out 由任何一次 QEMU 运行写出）
trace-stream:
	@python3 tools/trace_dump.py --stream $(BUILD)/trace.out

## 重新登记 L1 基线。只在确实要把某个存量偏离写进台账时手工运行 ——
# 它按当前实测整体重写 tools/l1_baseline.tsv，等于"接受现状"，因此不进 gates 依赖链。
gates-l1-baseline:
	@python3 tools/l1_ast.py --tidy $(CLANG_TIDY) --flags "$(L1_CXXFLAGS)" --write-baseline

# 门禁体检（L1）：对 test-l2 的全部 grep 门禁做绿 / 红双向体检。
# 脚本受版本控制（tools/gate_audit.py），日志默认取 build/run.log —— 可随时复跑。
# 文档数字自检：README 与验收记录里由 tools/doc_numbers.py 生成的块，必须与计算值一致。
# 为什么不并进 gates：并入会让"六段"变成七段，而"六段"这个说法本身写在多处文档里；
# 它是一条需要人记得跑的检查，这一点在 README 与验收记录里都写明了。
doc-numbers:
	python3 tools/doc_numbers.py --check

gate-audit:
	@python3 tools/gate_audit.py $(BUILD)/run.log


dump: $(ELF)
	@$(OBJDUMP) -d $(ELF) | head -60

clean:
	@rm -rf $(BUILD)
	@echo "  ✓ 已清理"
