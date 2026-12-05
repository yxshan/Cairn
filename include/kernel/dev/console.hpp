#ifndef KERNEL_DEV_CONSOLE_HPP
#define KERNEL_DEV_CONSOLE_HPP

/**
 * @brief 单串口字符设备能力、有界接收和行输入。
 * @resp 发布 CharDevice 对象类型，提供输入状态、属性和可读取的数据。
 * @nonresp 不处理前台会话、用户内存或调度。
 * @onfail 取样不等待设备，当前无可读数据时读取返回空。
 */

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_optional.hpp>
#include <kernel/lib/core_span.hpp>

namespace kernel::dev {

inline constexpr lib::u64 Console_object = 0;

struct Console {
    enum class R : lib::u16 { Read = 1, Write = 2, Foreground = 4 };
    struct Spec {
        lib::u16 mask = 0;
    };

    static constexpr Spec full() noexcept { return Spec{7}; }
    static constexpr Spec only(R right) noexcept { return Spec{static_cast<lib::u16>(right)}; }
    static constexpr Spec intersect(Spec a, Spec b) noexcept
    {
        return Spec{static_cast<lib::u16>(a.mask & b.mask)};
    }
    static constexpr bool permits(Spec s, R right) noexcept
    {
        return (s.mask & static_cast<lib::u16>(right)) != 0;
    }
    static constexpr cap::Kind kind = cap::Kind::CharDevice;

    struct CapFactory {
        template <lib::GenericSet G, auto S>
        static constexpr lib::Cap<Console, G, S> make(lib::Slot_id id,
                                                     cap::Mint_token const&) noexcept
        {
            return lib::Cap<Console, G, S>{id};
        }
    };
};

enum class Console_input { Disabled, Raw, Terminal };

struct Console_settings {
    bool canonical = true;
    bool echo = true;
    bool echo_erase = true;
    bool cr_to_nl = true;
    lib::u8 erase = 0x7f;
    lib::u8 eof = 4;
    bool signals = false;
    lib::u8 interrupt = 0;
};

// 以下全在单 hart 关中断的现场调用。组合根在运行输入会话前置状态。
void console_set_input(Console_input input) noexcept;
[[nodiscard]] bool console_input_enabled() noexcept;
[[nodiscard]] Console_settings console_settings() noexcept;
void console_set_settings(Console_settings settings) noexcept;
// 从不可读转为可读时返回 true，包括一条可读的 EOF。调用者负责通知。
[[nodiscard]] bool console_sample() noexcept;
// 读取并清除刚收到的终端中断事件，不消费普通输入。
[[nodiscard]] bool console_take_interrupt() noexcept;
[[nodiscard]] bool console_readable() noexcept;
// 空 Optional 表示待输入，0 表示 EOF；调用者提供非空缓冲。
[[nodiscard]] lib::Optional<lib::usize> console_read(lib::Span<lib::u8> out) noexcept;

} // namespace kernel::dev

#endif
