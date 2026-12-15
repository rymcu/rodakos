#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace rodakos {

inline constexpr uint8_t kSsd1306Width = 128;
inline constexpr uint8_t kSsd1306MaxHeight = 64;
inline constexpr uint8_t kSsd1306MinHeight = 32;
inline constexpr uint8_t kSsd1306PageHeight = 8;
inline constexpr uint8_t kSsd1306MaxPages = kSsd1306MaxHeight / kSsd1306PageHeight;
inline constexpr size_t kSsd1306MaxBufferBytes =
    static_cast<size_t>(kSsd1306Width) * static_cast<size_t>(kSsd1306MaxPages);

inline constexpr uint8_t kSsd1306PrimaryI2cAddress = 0x3C;
inline constexpr uint8_t kSsd1306SecondaryI2cAddress = 0x3D;
inline constexpr uint8_t kSsd1306ControlCommandStream = 0x00;
inline constexpr uint8_t kSsd1306ControlDataStream = 0x40;
inline constexpr size_t kSsd1306InitSequenceMaxBytes = 32;

// Builds the SSD1306 / SH1106 cold-init I2C command stream (prefixed with 0x00 control byte),
// bracketing configuration with Display OFF (0xAE) and Display ON (0xAF) in Page Addressing Mode
// so dirty 8-row pages can be flushed individually with an optional column offset.
// Returns the number of bytes written to `out` (0 if parameters or buffer capacity are invalid).
size_t BuildSsd1306InitCommandStream(uint8_t height,
                                     uint8_t contrast,
                                     bool flip_horizontal,
                                     bool flip_vertical,
                                     std::span<uint8_t> out) noexcept;

// Builds the non-destructive SSD1306 / SH1106 register-configuration stream without 0xAE/0xAF.
// Used during periodic sync so an already-healthy panel does not flicker while a silently-reset
// panel regains addressing mode, geometry, contrast, and charge-pump enable before GDDRAM refresh
// and a trailing Display ON (0xAF).
size_t BuildSsd1306ConfigCommandStream(uint8_t height,
                                       uint8_t contrast,
                                       bool flip_horizontal,
                                       bool flip_vertical,
                                       std::span<uint8_t> out) noexcept;

// Builds the 4-byte I2C command stream {0x00, 0xB0|page, low_col, high_col} selecting `page` and
// starting at `column_offset`.
std::array<uint8_t, 4> BuildSsd1306PageSelectCommand(uint8_t page,
                                                     uint8_t column_offset = 0) noexcept;

// Zero-heap 1 KiB monochrome framebuffer with built-in 5x7 ASCII glyphs (1x and 2x scale), UI
// primitives, and per-page dirty tracking for 128x64 and 128x32 OLED panels.
class Ssd1306OledCanvas {
public:
    explicit constexpr Ssd1306OledCanvas(uint8_t height = kSsd1306MaxHeight) noexcept
        : height_(NormalizeHeight(height)),
          dirty_pages_(AllPagesMask(NormalizeHeight(height))) {}

    constexpr uint8_t width() const noexcept { return kSsd1306Width; }
    constexpr uint8_t height() const noexcept { return height_; }
    constexpr uint8_t page_count() const noexcept { return height_ / kSsd1306PageHeight; }
    constexpr size_t active_buffer_bytes() const noexcept {
        return static_cast<size_t>(kSsd1306Width) * page_count();
    }

    void SetHeight(uint8_t height) noexcept;

    uint8_t dirty_pages() const noexcept { return dirty_pages_; }
    bool IsPageDirty(uint8_t page) const noexcept {
        return page < page_count() && ((dirty_pages_ & static_cast<uint8_t>(1u << page)) != 0);
    }
    void MarkAllDirty() noexcept { dirty_pages_ = AllPagesMask(height_); }
    void ClearDirtyPages() noexcept { dirty_pages_ = 0; }
    void ClearDirtyPage(uint8_t page) noexcept {
        if (page < page_count()) {
            dirty_pages_ = static_cast<uint8_t>(dirty_pages_ & ~static_cast<uint8_t>(1u << page));
        }
    }

    std::span<const uint8_t> PageBytes(uint8_t page) const noexcept;
    std::span<const uint8_t> Buffer() const noexcept {
        return {buffer_.data(), active_buffer_bytes()};
    }

    void Clear(bool lit = false) noexcept;
    void SetPixel(int x, int y, bool lit = true) noexcept;
    bool GetPixel(int x, int y) const noexcept;

    void DrawHLine(int x, int y, int w, bool lit = true) noexcept;
    void DrawVLine(int x, int y, int h, bool lit = true) noexcept;
    void DrawRect(int x, int y, int w, int h, bool lit = true) noexcept;
    void FillRect(int x, int y, int w, int h, bool lit = true) noexcept;

    // Draws printable ASCII text (unknown bytes render as '?'). Cell advance is 6*scale x 8*scale.
    // Returns the ending X cursor coordinate.
    int DrawText(int x, int y, std::string_view text, uint8_t scale = 1, bool lit = true) noexcept;
    int DrawTextRightAligned(int right_x,
                             int y,
                             std::string_view text,
                             uint8_t scale = 1,
                             bool lit = true) noexcept;
    int DrawTextCentered(int center_x,
                         int y,
                         std::string_view text,
                         uint8_t scale = 1,
                         bool lit = true) noexcept;

    // Draws an inverted filled pill badge (e.g. "ONLINE" or "P1/3") and returns its pixel width.
    int DrawInvertedBadge(int x, int y, std::string_view text) noexcept;

    // Draws a bordered horizontal progress bar clamped to 0..100%.
    void DrawProgressBar(int x, int y, int w, int h, uint8_t percent) noexcept;

    static constexpr int MeasureTextWidth(std::string_view text, uint8_t scale = 1) noexcept {
        if (text.empty() || scale == 0) {
            return 0;
        }
        return static_cast<int>(text.size()) * 6 * static_cast<int>(scale) -
               static_cast<int>(scale);
    }

private:
    static constexpr uint8_t NormalizeHeight(uint8_t h) noexcept {
        return h <= kSsd1306MinHeight ? kSsd1306MinHeight : kSsd1306MaxHeight;
    }
    static constexpr uint8_t AllPagesMask(uint8_t h) noexcept {
        return h <= kSsd1306MinHeight ? 0x0Fu : 0xFFu;
    }

    void DrawChar(int x, int y, char ch, uint8_t scale, bool lit) noexcept;

    uint8_t height_ = kSsd1306MaxHeight;
    uint8_t dirty_pages_ = 0xFFu;
    std::array<uint8_t, kSsd1306MaxBufferBytes> buffer_{};
};

}  // namespace rodakos
