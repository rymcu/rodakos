#pragma once

#include "phone_os/app_actor_loop.h"
#include "rodakos_adapters/board_device_adapter.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace rodak {

inline constexpr bool IsBootButtonId(std::string_view button_id) noexcept {
    return button_id == "boot_button" || button_id == "boot";
}

// Assigns source_id = 0 to boot_button / boot, and deterministic 1-based ordinals (1, 2, ...)
// to every additional discovered Board Manager button in board/amend declaration order.
inline std::optional<uint16_t> ResolveStandardButtonSourceId(
    std::span<const rodakos::BoardButtonDevice> buttons,
    std::string_view button_id) noexcept {
    if (button_id.empty()) {
        return std::nullopt;
    }
    if (IsBootButtonId(button_id)) {
        return uint16_t{0};
    }
    uint16_t next_custom_id = 1;
    for (const auto& button : buttons) {
        if (IsBootButtonId(button.id)) {
            continue;
        }
        if (button.id == button_id) {
            return next_custom_id;
        }
        if (next_custom_id == UINT16_MAX) {
            return std::nullopt;
        }
        ++next_custom_id;
    }
    return std::nullopt;
}

inline std::string_view FindStandardButtonIdBySourceId(
    std::span<const rodakos::BoardButtonDevice> buttons,
    uint16_t source_id) noexcept {
    uint16_t next_custom_id = 1;
    for (const auto& button : buttons) {
        if (IsBootButtonId(button.id)) {
            if (source_id == 0) {
                return button.id;
            }
            continue;
        }
        if (next_custom_id == source_id) {
            return button.id;
        }
        if (next_custom_id == UINT16_MAX) {
            break;
        }
        ++next_custom_id;
    }
    return source_id == 0 ? std::string_view{"boot_button"} : std::string_view{};
}

enum class StandardButtonActionKind : uint8_t {
    kIgnore = 0,
    kBootSingleClick = 1,
    kBootFactoryReset = 2,
    kPostButtonEvent = 3,
};

struct StandardButtonRouteDecision {
    StandardButtonActionKind action = StandardButtonActionKind::kIgnore;
    Event event{};
};

// Routes boot_button single-click to sensor sample + Event(source_id=0) and 5 s long-press to
// factory reset, while forwarding boot double-click and all custom button events directly to
// UserApp::on_event without ever triggering factory reset from a custom button.
inline StandardButtonRouteDecision ClassifyStandardButtonEvent(
    std::span<const rodakos::BoardButtonDevice> buttons,
    std::string_view button_id,
    rodakos::BoardButtonEvent button_event,
    uint32_t sequence) noexcept {
    const auto resolved_id = ResolveStandardButtonSourceId(buttons, button_id);
    if (!resolved_id.has_value()) {
        return {};
    }
    const uint16_t source_id = *resolved_id;
    if (source_id == 0) {
        if (button_event == rodakos::BoardButtonEvent::kSingleClick) {
            return StandardButtonRouteDecision{
                .action = StandardButtonActionKind::kBootSingleClick,
                .event = Event{
                    .kind = EventKind::kButton,
                    .subkind = static_cast<uint8_t>(button_event),
                    .source_id = 0,
                    .sequence = sequence,
                },
            };
        }
        if (button_event == rodakos::BoardButtonEvent::kLongPressStart) {
            return StandardButtonRouteDecision{
                .action = StandardButtonActionKind::kBootFactoryReset,
            };
        }
    }
    return StandardButtonRouteDecision{
        .action = StandardButtonActionKind::kPostButtonEvent,
        .event = Event{
            .kind = EventKind::kButton,
            .subkind = static_cast<uint8_t>(button_event),
            .source_id = source_id,
            .sequence = sequence,
        },
    };
}

}  // namespace rodak

namespace rodakos {
using rodak::ClassifyStandardButtonEvent;
using rodak::FindStandardButtonIdBySourceId;
using rodak::IsBootButtonId;
using rodak::ResolveStandardButtonSourceId;
using rodak::StandardButtonActionKind;
using rodak::StandardButtonRouteDecision;
}  // namespace rodakos
