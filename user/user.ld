/* 用户程序的链接脚本（参见 V9）。
 *
 * @brief 把用户程序排到固定装载地址，并在链接期守住两条上限：
 *         不得有 .bss，镜像末端不得越过镜像上限。
 *
 * @resp   决定用户程序的装载地址（固定 0x1_0000，与 `vm::USER_CODE_BASE` 一致）
 *         与段顺序，并用 ASSERT 把「不能有 .bss」「镜像不越上限」两条判据
 *         提前到链接期。
 * @nonresp 不装载镜像、不校验用户指针、不建用户页表 —— 那些都在内核侧。
 * @onfail 判据不成立时由链接器直接报错终止构建，不会产出能装载的镜像。
 *
 * @note 只放 .text / .rodata / .data：raw binary 不带 .bss，
 *       所以用户程序不能有未初始化的全局变量。
 */
ENTRY(_start)
SECTIONS
{
    . = 0x10000;

    .text   : { *(.text*) }
    .rodata : { *(.rodata*) }
    .data   : { *(.data*) }

    .bss : { *(.bss*) *(COMMON) }
    ASSERT(SIZEOF(.bss) == 0, "用户程序不得有 .bss —— raw binary 不会带上它")

    /* 镜像末端不得越过镜像上限（`USER_IMAGE_MAX` 为 8 MiB）。
     * 内核侧 `vm::load_elf` 有同一对检查（`Image_too_large` / `Image_overlaps_stack`），
     * 但那一条只有到 `execve` 时才报；放在这里可以让链接期就炸，
     * 改常量或加程序时立刻看得见。
     * 参见 V14 的重排：在那之前这条是 `<= 0x20000`，把镜像上限与用户栈基址
     * 混成了同一个数，于是 1.02 MiB 的静态 busybox 连装载都过不去（见 `vm/addr.hpp`）。 */
    ASSERT(. <= 0x800000, "用户镜像末端必须 <= USER_IMAGE_MAX(0x800000)")

    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) *(.note*) }
}
