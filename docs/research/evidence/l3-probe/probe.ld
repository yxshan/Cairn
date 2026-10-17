/* 探针核的链接脚本：只要一个平坦的 0x8020_0000 布局。
 * 与内核的 linker.ld 不同，这里不做 higher-half —— 实验中要的是
 * "静态缓冲的物理地址 = 数组地址"，这样宿主侧 gdb/pmemsave 才能直接对准它。
 */
ENTRY(_start)

SECTIONS
{
    . = 0x80200000;

    .text : {
        KEEP(*(.text.boot))
        *(.text .text.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata .rodata.*) *(.srodata .srodata.*)
    }

    .data : ALIGN(16) {
        *(.data .data.*) *(.sdata .sdata.*)
    }

    .bss : ALIGN(16) {
        __bss_start = .;
        *(.bss .bss.*) *(.sbss .sbss.*) *(COMMON)
        __bss_end = .;
    }

    /DISCARD/ : { *(.eh_frame) *(.comment) *(.riscv.attributes) }
}
