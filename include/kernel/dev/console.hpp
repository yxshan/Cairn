#ifndef KERNEL_DEV_CONSOLE_HPP
#define KERNEL_DEV_CONSOLE_HPP

/**
 * @brief 单串口字符设备能力与有界原始字节接收。
 * @resp 发布 CharDevice 对象类型，向组合根提供输入状态及字节。
 * @nonresp 不处理行规程、前台会话、用户内存或调度。
 * @onfail 无字节时取样返回空，取样不等待设备。
 */

#include <kernel/cap/space.hpp>
#include <kernel/lib/core_optional.hpp>

namespace kernel::dev {

inline constexpr lib::u64 Console_object = 0;

struct Console {
    enum class R : lib::u16 { Read = 1, Write = 2 };
    struct Spec {
        lib::u16 mask = 0;
    };

    static constexpr Spec full() noexcept { return Spec{3}; }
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

// 以下全在单 hart 关中断的现场调用。组合根在运行输入会话前置状态。
void console_set_input(bool enabled) noexcept;
[[nodiscard]] bool console_input_enabled() noexcept;
// 有新字节已入队才返回 true。调用者负责通知。
[[nodiscard]] bool console_sample() noexcept;
[[nodiscard]] bool console_readable() noexcept;
[[nodiscard]] lib::Optional<lib::u8> console_take_byte() noexcept;

} // namespace kernel::dev

#endif
