/* 内嵌的 initramfs（CPIO newc 归档，由 `tools/mkcpio.py` 生成）。
 * 内核只把它当**数据** —— `fs` 模块在它上面做只读查找。*/

.section .initramfs, "a"
.globl __initramfs_start
__initramfs_start:
.incbin "build/initramfs.cpio"
.globl __initramfs_end
__initramfs_end:
