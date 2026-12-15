#include "iot_kit/ssd1306_oled_canvas.h"

#include <algorithm>

namespace rodakos {
namespace {

// Standard 5x7 column-major ASCII bitmap font for 0x20..0x7E (bit 0 = top row, bit 6 = bottom row).
constexpr uint8_t kFont5x7[95][5] = {
    {0x00, 0x00, 0x00, 0x00, 0x00},  // ' '
    {0x00, 0x00, 0x5F, 0x00, 0x00},  // '!'
    {0x00, 0x07, 0x00, 0x07, 0x00},  // '"'
    {0x14, 0x7F, 0x14, 0x7F, 0x14},  // '#'
    {0x24, 0x2A, 0x7F, 0x2A, 0x12},  // '$'
    {0x23, 0x13, 0x08, 0x64, 0x62},  // '%'
    {0x36, 0x49, 0x55, 0x22, 0x50},  // '&'
    {0x00, 0x05, 0x03, 0x00, 0x00},  // '\''
    {0x00, 0x1C, 0x22, 0x41, 0x00},  // '('
    {0x00, 0x41, 0x22, 0x1C, 0x00},  // ')'
    {0x14, 0x08, 0x3E, 0x08, 0x14},  // '*'
    {0x08, 0x08, 0x3E, 0x08, 0x08},  // '+'
    {0x00, 0x50, 0x30, 0x00, 0x00},  // ','
    {0x08, 0x08, 0x08, 0x08, 0x08},  // '-'
    {0x00, 0x60, 0x60, 0x00, 0x00},  // '.'
    {0x20, 0x10, 0x08, 0x04, 0x02},  // '/'
    {0x3E, 0x51, 0x49, 0x45, 0x3E},  // '0'
    {0x00, 0x42, 0x7F, 0x40, 0x00},  // '1'
    {0x42, 0x61, 0x51, 0x49, 0x46},  // '2'
    {0x21, 0x41, 0x45, 0x4B, 0x31},  // '3'
    {0x18, 0x14, 0x12, 0x7F, 0x10},  // '4'
    {0x27, 0x45, 0x45, 0x45, 0x39},  // '5'
    {0x3C, 0x4A, 0x49, 0x49, 0x30},  // '6'
    {0x01, 0x71, 0x09, 0x05, 0x03},  // '7'
    {0x36, 0x49, 0x49, 0x49, 0x36},  // '8'
    {0x06, 0x49, 0x49, 0x29, 0x1E},  // '9'
    {0x00, 0x36, 0x36, 0x00, 0x00},  // ':'
    {0x00, 0x56, 0x36, 0x00, 0x00},  // ';'
    {0x08, 0x14, 0x22, 0x41, 0x00},  // '<'
    {0x14, 0x14, 0x14, 0x14, 0x14},  // '='
    {0x00, 0x41, 0x22, 0x14, 0x08},  // '>'
    {0x02, 0x01, 0x51, 0x09, 0x06},  // '?'
    {0x32, 0x49, 0x79, 0x41, 0x3E},  // '@'
    {0x7E, 0x11, 0x11, 0x11, 0x7E},  // 'A'
    {0x7F, 0x49, 0x49, 0x49, 0x36},  // 'B'
    {0x3E, 0x41, 0x41, 0x41, 0x22},  // 'C'
    {0x7F, 0x41, 0x41, 0x22, 0x1C},  // 'D'
    {0x7F, 0x49, 0x49, 0x49, 0x41},  // 'E'
    {0x7F, 0x09, 0x09, 0x09, 0x01},  // 'F'
    {0x3E, 0x41, 0x49, 0x49, 0x7A},  // 'G'
    {0x7F, 0x08, 0x08, 0x08, 0x7F},  // 'H'
    {0x00, 0x41, 0x7F, 0x41, 0x00},  // 'I'
    {0x20, 0x40, 0x41, 0x3F, 0x01},  // 'J'
    {0x7F, 0x08, 0x14, 0x22, 0x41},  // 'K'
    {0x7F, 0x40, 0x40, 0x40, 0x40},  // 'L'
    {0x7F, 0x02, 0x0C, 0x02, 0x7F},  // 'M'
    {0x7F, 0x04, 0x08, 0x10, 0x7F},  // 'N'
    {0x3E, 0x41, 0x41, 0x41, 0x3E},  // 'O'
    {0x7F, 0x09, 0x09, 0x09, 0x06},  // 'P'
    {0x3E, 0x41, 0x51, 0x21, 0x5E},  // 'Q'
    {0x7F, 0x09, 0x19, 0x29, 0x46},  // 'R'
    {0x46, 0x49, 0x49, 0x49, 0x31},  // 'S'
    {0x01, 0x01, 0x7F, 0x01, 0x01},  // 'T'
    {0x3F, 0x40, 0x40, 0x40, 0x3F},  // 'U'
    {0x1F, 0x20, 0x40, 0x20, 0x1F},  // 'V'
    {0x3F, 0x40, 0x38, 0x40, 0x3F},  // 'W'
    {0x63, 0x14, 0x08, 0x14, 0x63},  // 'X'
    {0x07, 0x08, 0x70, 0x08, 0x07},  // 'Y'
    {0x61, 0x51, 0x49, 0x45, 0x43},  // 'Z'
    {0x00, 0x7F, 0x41, 0x41, 0x00},  // '['
    {0x02, 0x04, 0x08, 0x10, 0x20},  // '\\'
    {0x00, 0x41, 0x41, 0x7F, 0x00},  // ']'
    {0x04, 0x02, 0x01, 0x02, 0x04},  // '^'
    {0x40, 0x40, 0x40, 0x40, 0x40},  // '_'
    {0x00, 0x01, 0x02, 0x04, 0x00},  // '`'
    {0x20, 0x54, 0x54, 0x54, 0x78},  // 'a'
    {0x7F, 0x48, 0x44, 0x44, 0x38},  // 'b'
    {0x38, 0x44, 0x44, 0x44, 0x20},  // 'c'
    {0x38, 0x44, 0x44, 0x48, 0x7F},  // 'd'
    {0x38, 0x54, 0x54, 0x54, 0x18},  // 'e'
    {0x08, 0x7E, 0x09, 0x01, 0x02},  // 'f'
    {0x0C, 0x52, 0x52, 0x52, 0x3E},  // 'g'
    {0x7F, 0x08, 0x04, 0x04, 0x78},  // 'h'
    {0x00, 0x44, 0x7D, 0x40, 0x00},  // 'i'
    {0x20, 0x40, 0x44, 0x3D, 0x00},  // 'j'
    {0x7F, 0x10, 0x28, 0x44, 0x00},  // 'k'
    {0x00, 0x41, 0x7F, 0x40, 0x00},  // 'l'
    {0x7C, 0x04, 0x18, 0x04, 0x78},  // 'm'
    {0x7C, 0x08, 0x04, 0x04, 0x78},  // 'n'
    {0x38, 0x44, 0x44, 0x44, 0x38},  // 'o'
    {0x7C, 0x14, 0x14, 0x14, 0x08},  // 'p'
    {0x08, 0x14, 0x14, 0x18, 0x7C},  // 'q'
    {0x7C, 0x08, 0x04, 0x04, 0x08},  // 'r'
    {0x48, 0x54, 0x54, 0x54, 0x20},  // 's'
    {0x04, 0x3F, 0x44, 0x40, 0x20},  // 't'
    {0x3C, 0x40, 0x40, 0x20, 0x7C},  // 'u'
    {0x1C, 0x20, 0x40, 0x20, 0x1C},  // 'v'
    {0x3C, 0x40, 0x30, 0x40, 0x3C},  // 'w'
    {0x44, 0x28, 0x10, 0x28, 0x44},  // 'x'
    {0x0C, 0x50, 0x50, 0x50, 0x3C},  // 'y'
    {0x44, 0x64, 0x54, 0x4C, 0x44},  // 'z'
    {0x00, 0x08, 0x36, 0x41, 0x00},  // '{'
    {0x00, 0x00, 0x7F, 0x00, 0x00},  // '|'
    {0x00, 0x41, 0x36, 0x08, 0x00},  // '}'
    {0x10, 0x08, 0x08, 0x10, 0x08},  // '~'
};

}  // namespace

size_t BuildSsd1306ConfigCommandStream(uint8_t height,
                                       uint8_t contrast,
                                       bool flip_horizontal,
                                       bool flip_vertical,
                                       std::span<uint8_t> out) noexcept {
    if (height != kSsd1306MaxHeight && height != kSsd1306MinHeight) {
        return 0;
    }
    const uint8_t com_pins = (height == kSsd1306MinHeight) ? 0x02u : 0x12u;
    const uint8_t seg_remap = flip_horizontal ? 0xA0u : 0xA1u;
    const uint8_t com_scan = flip_vertical ? 0xC0u : 0xC8u;

    const uint8_t seq[] = {
        kSsd1306ControlCommandStream,
        0x20u, 0x02u,                         // Page Addressing Mode (SSD1306 & SH1106 compatible)
        0x40u,                                // Display start line = 0
        seg_remap,                            // Segment remap
        0xA8u, static_cast<uint8_t>(height - 1u),  // Multiplex ratio
        com_scan,                             // COM output scan direction
        0xD3u, 0x00u,                         // Display offset = 0
        0xDAu, com_pins,                      // COM pins hardware configuration
        0xD5u, 0x80u,                         // Display clock divide ratio / oscillator freq
        0xD9u, 0xF1u,                         // Pre-charge period
        0xDBu, 0x20u,                         // VCOMH deselect level
        0x81u, contrast,                      // Contrast control
        0xA4u,                                // Resume to RAM content display
        0xA6u,                                // Normal (non-inverted) display
        0x2Eu,                                // Deactivate scroll
        0x8Du, 0x14u,                         // Enable internal DC-DC charge pump
    };
    if (out.size() < sizeof(seq)) {
        return 0;
    }
    std::copy_n(seq, sizeof(seq), out.data());
    return sizeof(seq);
}

size_t BuildSsd1306InitCommandStream(uint8_t height,
                                     uint8_t contrast,
                                     bool flip_horizontal,
                                     bool flip_vertical,
                                     std::span<uint8_t> out) noexcept {
    std::array<uint8_t, kSsd1306InitSequenceMaxBytes> cfg{};
    const size_t cfg_len =
        BuildSsd1306ConfigCommandStream(height, contrast, flip_horizontal, flip_vertical, cfg);
    if (cfg_len < 2u || out.size() < cfg_len + 2u) {
        return 0;
    }
    out[0] = kSsd1306ControlCommandStream;
    out[1] = 0xAEu;  // Display OFF
    std::copy_n(cfg.data() + 1, cfg_len - 1u, out.data() + 2);
    out[cfg_len + 1u] = 0xAFu;  // Display ON
    return cfg_len + 2u;
}

std::array<uint8_t, 4> BuildSsd1306PageSelectCommand(uint8_t page,
                                                     uint8_t column_offset) noexcept {
    const uint8_t clamped_page = static_cast<uint8_t>(page & 0x07u);
    const uint8_t low_col = static_cast<uint8_t>(0x00u | (column_offset & 0x0Fu));
    const uint8_t high_col = static_cast<uint8_t>(0x10u | ((column_offset >> 4u) & 0x0Fu));
    return {
        kSsd1306ControlCommandStream,
        static_cast<uint8_t>(0xB0u | clamped_page),
        low_col,
        high_col,
    };
}

void Ssd1306OledCanvas::SetHeight(uint8_t height) noexcept {
    const uint8_t normalized = NormalizeHeight(height);
    if (normalized != height_) {
        height_ = normalized;
        buffer_.fill(0);
        dirty_pages_ = AllPagesMask(height_);
    }
}

std::span<const uint8_t> Ssd1306OledCanvas::PageBytes(uint8_t page) const noexcept {
    if (page >= page_count()) {
        return {};
    }
    return {buffer_.data() + static_cast<size_t>(page) * kSsd1306Width, kSsd1306Width};
}

void Ssd1306OledCanvas::Clear(bool lit) noexcept {
    const uint8_t fill_byte = lit ? 0xFFu : 0x00u;
    const uint8_t pages = page_count();
    for (uint8_t page = 0; page < pages; ++page) {
        const size_t base = static_cast<size_t>(page) * kSsd1306Width;
        bool page_changed = false;
        for (size_t col = 0; col < kSsd1306Width; ++col) {
            if (buffer_[base + col] != fill_byte) {
                buffer_[base + col] = fill_byte;
                page_changed = true;
            }
        }
        if (page_changed) {
            dirty_pages_ = static_cast<uint8_t>(dirty_pages_ | static_cast<uint8_t>(1u << page));
        }
    }
}

void Ssd1306OledCanvas::SetPixel(int x, int y, bool lit) noexcept {
    if (x < 0 || x >= static_cast<int>(kSsd1306Width) || y < 0 || y >= static_cast<int>(height_)) {
        return;
    }
    const uint8_t page = static_cast<uint8_t>(y / kSsd1306PageHeight);
    const uint8_t mask = static_cast<uint8_t>(1u << (y % kSsd1306PageHeight));
    const size_t idx = static_cast<size_t>(page) * kSsd1306Width + static_cast<size_t>(x);
    const uint8_t prev = buffer_[idx];
    const uint8_t next =
        lit ? static_cast<uint8_t>(prev | mask) : static_cast<uint8_t>(prev & ~mask);
    if (next != prev) {
        buffer_[idx] = next;
        dirty_pages_ = static_cast<uint8_t>(dirty_pages_ | static_cast<uint8_t>(1u << page));
    }
}

bool Ssd1306OledCanvas::GetPixel(int x, int y) const noexcept {
    if (x < 0 || x >= static_cast<int>(kSsd1306Width) || y < 0 || y >= static_cast<int>(height_)) {
        return false;
    }
    const uint8_t page = static_cast<uint8_t>(y / kSsd1306PageHeight);
    const uint8_t mask = static_cast<uint8_t>(1u << (y % kSsd1306PageHeight));
    const size_t idx = static_cast<size_t>(page) * kSsd1306Width + static_cast<size_t>(x);
    return (buffer_[idx] & mask) != 0;
}

void Ssd1306OledCanvas::DrawHLine(int x, int y, int w, bool lit) noexcept {
    if (w <= 0 || y < 0 || y >= static_cast<int>(height_)) {
        return;
    }
    const int x0 = std::max(0, x);
    const int x1 = std::min(static_cast<int>(kSsd1306Width), x + w);
    for (int cx = x0; cx < x1; ++cx) {
        SetPixel(cx, y, lit);
    }
}

void Ssd1306OledCanvas::DrawVLine(int x, int y, int h, bool lit) noexcept {
    if (h <= 0 || x < 0 || x >= static_cast<int>(kSsd1306Width)) {
        return;
    }
    const int y0 = std::max(0, y);
    const int y1 = std::min(static_cast<int>(height_), y + h);
    for (int cy = y0; cy < y1; ++cy) {
        SetPixel(x, cy, lit);
    }
}

void Ssd1306OledCanvas::DrawRect(int x, int y, int w, int h, bool lit) noexcept {
    if (w <= 0 || h <= 0) {
        return;
    }
    DrawHLine(x, y, w, lit);
    if (h > 1) {
        DrawHLine(x, y + h - 1, w, lit);
    }
    if (h > 2) {
        DrawVLine(x, y + 1, h - 2, lit);
        if (w > 1) {
            DrawVLine(x + w - 1, y + 1, h - 2, lit);
        }
    }
}

void Ssd1306OledCanvas::FillRect(int x, int y, int w, int h, bool lit) noexcept {
    if (w <= 0 || h <= 0) {
        return;
    }
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(static_cast<int>(kSsd1306Width), x + w);
    const int y1 = std::min(static_cast<int>(height_), y + h);
    for (int cy = y0; cy < y1; ++cy) {
        for (int cx = x0; cx < x1; ++cx) {
            SetPixel(cx, cy, lit);
        }
    }
}

void Ssd1306OledCanvas::DrawChar(int x, int y, char ch, uint8_t scale, bool lit) noexcept {
    if (scale == 0) {
        return;
    }
    const unsigned char uch = static_cast<unsigned char>(ch);
    const size_t glyph_index = (uch >= 0x20u && uch <= 0x7Eu) ? (uch - 0x20u) : ('?' - 0x20u);
    const uint8_t* cols = kFont5x7[glyph_index];
    const int s = static_cast<int>(scale);
    for (int col = 0; col < 5; ++col) {
        const uint8_t bits = cols[col];
        if (bits == 0) {
            continue;
        }
        for (int row = 0; row < 7; ++row) {
            if ((bits & static_cast<uint8_t>(1u << row)) != 0) {
                if (s == 1) {
                    SetPixel(x + col, y + row, lit);
                } else {
                    FillRect(x + col * s, y + row * s, s, s, lit);
                }
            }
        }
    }
}

int Ssd1306OledCanvas::DrawText(int x,
                                int y,
                                std::string_view text,
                                uint8_t scale,
                                bool lit) noexcept {
    if (scale == 0) {
        return x;
    }
    const int advance = 6 * static_cast<int>(scale);
    int cursor_x = x;
    for (char ch : text) {
        if (cursor_x >= static_cast<int>(kSsd1306Width)) {
            break;
        }
        if (cursor_x + 5 * static_cast<int>(scale) > 0) {
            DrawChar(cursor_x, y, ch, scale, lit);
        }
        cursor_x += advance;
    }
    return cursor_x;
}

int Ssd1306OledCanvas::DrawTextRightAligned(int right_x,
                                            int y,
                                            std::string_view text,
                                            uint8_t scale,
                                            bool lit) noexcept {
    const int text_w = MeasureTextWidth(text, scale);
    return DrawText(right_x - text_w, y, text, scale, lit);
}

int Ssd1306OledCanvas::DrawTextCentered(int center_x,
                                        int y,
                                        std::string_view text,
                                        uint8_t scale,
                                        bool lit) noexcept {
    const int text_w = MeasureTextWidth(text, scale);
    return DrawText(center_x - text_w / 2, y, text, scale, lit);
}

int Ssd1306OledCanvas::DrawInvertedBadge(int x, int y, std::string_view text) noexcept {
    const int text_w = MeasureTextWidth(text, 1);
    const int badge_w = text_w + 6;
    const int badge_h = 9;
    FillRect(x, y, badge_w, badge_h, true);
    SetPixel(x, y, false);
    SetPixel(x + badge_w - 1, y, false);
    SetPixel(x, y + badge_h - 1, false);
    SetPixel(x + badge_w - 1, y + badge_h - 1, false);
    DrawText(x + 3, y + 1, text, 1, false);
    return badge_w;
}

void Ssd1306OledCanvas::DrawProgressBar(int x, int y, int w, int h, uint8_t percent) noexcept {
    if (w < 4 || h < 3) {
        return;
    }
    const uint8_t clamped = percent > 100u ? 100u : percent;
    FillRect(x, y, w, h, false);
    DrawRect(x, y, w, h, true);
    const int inner_max = w - 4;
    if (inner_max <= 0 || h <= 4) {
        const int simple_w = ((w - 2) * static_cast<int>(clamped)) / 100;
        if (simple_w > 0) {
            FillRect(x + 1, y + 1, simple_w, h - 2, true);
        }
        return;
    }
    const int fill_w = (inner_max * static_cast<int>(clamped)) / 100;
    if (fill_w > 0) {
        FillRect(x + 2, y + 2, fill_w, h - 4, true);
    }
}

}  // namespace rodakos
