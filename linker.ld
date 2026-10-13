/* M0-2：higher-half 链接脚本（ADR-0011）。
 *
 * VMA 在上半天（内核直映射窗口），LMA 仍是 OpenSBI 跳转的物理地址。
 * 分离二者正是 higher-half 的代价：需要一个 phys 寻址的蹦床（boot.S）。 */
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

    /* initramfs：内核只把它当**数据**（V11 的只读文件系统镜像）。 */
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
