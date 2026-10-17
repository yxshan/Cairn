/* 内核的 higher-half 链接脚本（参见 ADR-0011）。
 *
 * @brief 把内核映像排到上半天的直映射窗口，并钉住各段的对齐与符号。
 *
 * @resp   决定 .text / .rodata / .initramfs / .data / .bss 与引导页表、引导栈的
 *         虚拟地址布局，并给出 __initramfs_start、__bss_start、__stack_top、
 *         __kernel_end 这些被汇编与 C++ 共同引用的符号。
 * @nonresp 不分配物理内存、不建页表（引导页表由 boot.S 填，运行期页表由 vm 建）；
 *         不决定映像大小上限（那是构建与装载侧的判据）。
 * @onfail 布局自相矛盾时由链接器报错终止构建（例如段重叠、符号重复定义），
 *         不会产出可引导的镜像。
 *
 * @note 虚拟地址在上半天（内核直映射窗口），加载地址仍是 OpenSBI 跳转的物理地址。
 *       分离二者正是 higher-half 的代价：需要一个按物理地址寻址的蹦床（boot.S）。
 */
ENTRY(_start)

DIRECT_BASE = 0xFFFFFFE000000000;
LMA_BASE    = 0x80200000;

SECTIONS
{
    . = DIRECT_BASE + LMA_BASE;          /* 内核运行的虚拟地址 */

    .text : AT(ADDR(.text) - DIRECT_BASE) ALIGN(4) {
        KEEP(*(.text.boot))              /* _start 必须最先 */
        *(.text .text.*)
    }

    .rodata : AT(ADDR(.rodata) - DIRECT_BASE) ALIGN(8) {
        *(.rodata .rodata.*) *(.srodata .srodata.*)
    }

    /* initramfs：内核只把它当数据（参见 V11，这是只读文件系统镜像的来源）。 */
    .initramfs : AT(ADDR(.initramfs) - DIRECT_BASE) ALIGN(4) {
        __initramfs_start = .;
        KEEP(*(.initramfs))
        __initramfs_end = .;
    }

    .data : AT(ADDR(.data) - DIRECT_BASE) ALIGN(8) {
        *(.data .data.*) *(.sdata .sdata.*)
    }

    .bss : AT(ADDR(.bss) - DIRECT_BASE) ALIGN(8) {
        __bss_start = .;
        *(.bss .bss.*) *(.sbss .sbss.*) *(COMMON)
        __bss_end = .;
    }

    /* 引导期的静态页表（由 boot.S 填充）。
     * 必须 4 KiB 对齐——satp 的低 44 位是根表的 PPN。 */
    . = ALIGN(4096);
    .bss.boot_pt (NOLOAD) : AT(ADDR(.bss.boot_pt) - DIRECT_BASE) {
        __boot_pt_start = .;
        *(.bss.boot_pt)
        __boot_pt_end = .;
    }

    . = ALIGN(16);
    . += 0x4000;                         /* 16 KiB 引导栈 */
    __stack_top = .;

    __kernel_end = .;

    /DISCARD/ : { *(.eh_frame) *(.comment) *(.riscv.attributes) }
}
