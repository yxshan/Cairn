/* initramfs 的字节载体：把构建期生成的 CPIO 归档原样嵌进内核镜像。
 *
 * @brief 用 .incbin 把归档文件放进 .initramfs 段，并给出它的一对边界符号。
 *
 * @resp    定义 __initramfs_start / __initramfs_end 两个符号，
 *          让 fs 模块能在编译期外的运行期拿到这段数据的起止地址。
 * @nonresp 不解释归档内容，不做任何解析与边界检查 ——
 *          内核只把它当数据，fs 模块在它上面做只读查找。
 * @onfail  没有失败路径：归档不存在时构建就失败（.incbin 找不到文件），
 *          不会生成一个「空归档但符号齐全」的镜像。
 *
 * @note 归档由 tools/mkcpio.py 生成，内容与内核里内嵌的用户程序同源，
 *       所以「镜像里的程序」与「归档里的程序」不可能漂移。
 * @see ADR-0019
 */

.section .initramfs, "a"
.globl __initramfs_start
__initramfs_start:
.incbin "build/initramfs.cpio"
.globl __initramfs_end
__initramfs_end:
