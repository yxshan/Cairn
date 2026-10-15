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

    /* ★★ 镜像末端不得进入用户栈窗口 `[USER_STACK_BASE=0x20000, …)`。
     *    内核侧 `vm::load_elf` 也有同一条检查（返回 `Image_overlaps_stack`），
     *    但那条只有到 `execve` 时才报；放在这里让**链接期**就炸，改常量/加程序时立刻看得见。 */
    ASSERT(. <= 0x20000, "用户镜像末端必须 <= USER_STACK_BASE(0x20000)：程序太长会占掉用户栈窗口")

    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) *(.note*) }
}
