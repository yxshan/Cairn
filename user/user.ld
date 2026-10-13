/* 用户程序的链接脚本（V9）。
 *
 * 装载地址固定 0x1_0000（与 `vm::USER_CODE_BASE` 一致）。
 * **只放 .text/.rodata/.data** —— raw binary 不带 `.bss`，
 * 所以这个程序**不能有未初始化的全局变量**。 */
ENTRY(_start)
SECTIONS
{
    . = 0x10000;

    .text   : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data   : { *(.data*) }

    .bss : { *(.bss*) *(COMMON) }
    ASSERT(SIZEOF(.bss) == 0, "用户程序不得有 .bss —— raw binary 不会带上它")

    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) *(.note*) }
}
