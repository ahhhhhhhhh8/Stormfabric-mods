// SPDX-License-Identifier: Apache-2.0 OR MIT
// Copyright (C) 2026 ahhhhhhhhh8
//
#pragma once
// Lightweight reusable RGBA8 bitmap UI panel helper for StormFabric SwImageApi overlays.
// Zero external fonts or dependencies; crisp integer-scaled 5x7 ASCII font.

#include "sw_mod_sdk.h"

#include <algorithm>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

namespace swqol_ui {

constexpr uint32_t RGBA(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return (static_cast<uint32_t>(a) << 24) |
           (static_cast<uint32_t>(b) << 16) |
           (static_cast<uint32_t>(g) << 8) |
           static_cast<uint32_t>(r);
}

// Theme colors (R, G, B, A packed little-endian for SW_IMAGE_RGBA8).
constexpr uint32_t kColBg         = RGBA(18, 22, 28, 232);
constexpr uint32_t kColTitleBg    = RGBA(28, 35, 44, 245);
constexpr uint32_t kColBorder     = RGBA(56, 68, 84, 255);
constexpr uint32_t kColAccent     = RGBA(64, 156, 220, 255);
constexpr uint32_t kColText       = RGBA(232, 238, 244, 255);
constexpr uint32_t kColDim        = RGBA(148, 160, 174, 255);
constexpr uint32_t kColBtn        = RGBA(40, 50, 62, 255);
constexpr uint32_t kColBtnHover   = RGBA(56, 70, 88, 255);
constexpr uint32_t kColBtnActive  = RGBA(48, 108, 156, 255);
constexpr uint32_t kColInputBg    = RGBA(12, 16, 20, 255);
constexpr uint32_t kColInputFocus = RGBA(72, 168, 236, 255);
constexpr uint32_t kColCheckOn    = RGBA(62, 196, 108, 255);
constexpr uint32_t kColWarn       = RGBA(235, 168, 62, 255);

// Compact 5x7 font for ASCII 32..126. Each byte is one column (bit 0 = top row, bit 6 = bottom).
inline const uint8_t* Glyph5x7(char c) {
    static const uint8_t kFont[95][5] = {
        {0x00,0x00,0x00,0x00,0x00}, // ' '
        {0x00,0x00,0x5F,0x00,0x00}, // '!'
        {0x00,0x07,0x00,0x07,0x00}, // '"'
        {0x14,0x7F,0x14,0x7F,0x14}, // '#'
        {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
        {0x23,0x13,0x08,0x64,0x62}, // '%'
        {0x36,0x49,0x55,0x22,0x50}, // '&'
        {0x00,0x05,0x03,0x00,0x00}, // '\''
        {0x00,0x1C,0x22,0x41,0x00}, // '('
        {0x00,0x41,0x22,0x1C,0x00}, // ')'
        {0x14,0x08,0x3E,0x08,0x14}, // '*'
        {0x08,0x08,0x3E,0x08,0x08}, // '+'
        {0x00,0x50,0x30,0x00,0x00}, // ','
        {0x08,0x08,0x08,0x08,0x08}, // '-'
        {0x00,0x60,0x60,0x00,0x00}, // '.'
        {0x20,0x10,0x08,0x04,0x02}, // '/'
        {0x3E,0x51,0x49,0x45,0x3E}, // '0'
        {0x00,0x42,0x7F,0x40,0x00}, // '1'
        {0x42,0x61,0x51,0x49,0x46}, // '2'
        {0x21,0x41,0x45,0x4B,0x31}, // '3'
        {0x18,0x14,0x12,0x7F,0x10}, // '4'
        {0x27,0x45,0x45,0x45,0x39}, // '5'
        {0x3C,0x4A,0x49,0x49,0x30}, // '6'
        {0x01,0x71,0x09,0x05,0x03}, // '7'
        {0x36,0x49,0x49,0x49,0x36}, // '8'
        {0x06,0x49,0x49,0x29,0x1E}, // '9'
        {0x00,0x36,0x36,0x00,0x00}, // ':'
        {0x00,0x56,0x36,0x00,0x00}, // ';'
        {0x08,0x14,0x22,0x41,0x00}, // '<'
        {0x14,0x14,0x14,0x14,0x14}, // '='
        {0x00,0x41,0x22,0x14,0x08}, // '>'
        {0x02,0x01,0x51,0x09,0x06}, // '?'
        {0x32,0x49,0x79,0x41,0x3E}, // '@'
        {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
        {0x7F,0x49,0x49,0x49,0x36}, // 'B'
        {0x3E,0x41,0x41,0x41,0x22}, // 'C'
        {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
        {0x7F,0x49,0x49,0x49,0x41}, // 'E'
        {0x7F,0x09,0x09,0x09,0x01}, // 'F'
        {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
        {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
        {0x00,0x41,0x7F,0x41,0x00}, // 'I'
        {0x20,0x40,0x41,0x3F,0x01}, // 'J'
        {0x7F,0x08,0x14,0x22,0x41}, // 'K'
        {0x7F,0x40,0x40,0x40,0x40}, // 'L'
        {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
        {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
        {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
        {0x7F,0x09,0x09,0x09,0x06}, // 'P'
        {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
        {0x7F,0x09,0x19,0x29,0x46}, // 'R'
        {0x46,0x49,0x49,0x49,0x31}, // 'S'
        {0x01,0x01,0x7F,0x01,0x01}, // 'T'
        {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
        {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
        {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
        {0x63,0x14,0x08,0x14,0x63}, // 'X'
        {0x07,0x08,0x70,0x08,0x07}, // 'Y'
        {0x61,0x51,0x49,0x45,0x43}, // 'Z'
        {0x00,0x7F,0x41,0x41,0x00}, // '['
        {0x02,0x04,0x08,0x10,0x20}, // '\'
        {0x00,0x41,0x41,0x7F,0x00}, // ']'
        {0x04,0x02,0x01,0x02,0x04}, // '^'
        {0x40,0x40,0x40,0x40,0x40}, // '_'
        {0x00,0x01,0x02,0x04,0x00}, // '`'
        {0x20,0x54,0x54,0x54,0x78}, // 'a'
        {0x7F,0x48,0x44,0x44,0x38}, // 'b'
        {0x38,0x44,0x44,0x44,0x20}, // 'c'
        {0x38,0x44,0x44,0x48,0x7F}, // 'd'
        {0x38,0x54,0x54,0x54,0x18}, // 'e'
        {0x08,0x7E,0x09,0x01,0x02}, // 'f'
        {0x0C,0x52,0x52,0x52,0x3E}, // 'g'
        {0x7F,0x08,0x04,0x04,0x78}, // 'h'
        {0x00,0x44,0x7D,0x40,0x00}, // 'i'
        {0x20,0x40,0x44,0x3D,0x00}, // 'j'
        {0x7F,0x10,0x28,0x44,0x00}, // 'k'
        {0x00,0x41,0x7F,0x40,0x00}, // 'l'
        {0x7C,0x04,0x18,0x04,0x78}, // 'm'
        {0x7C,0x08,0x04,0x04,0x78}, // 'n'
        {0x38,0x44,0x44,0x44,0x38}, // 'o'
        {0x7C,0x14,0x14,0x14,0x08}, // 'p'
        {0x08,0x14,0x14,0x18,0x7C}, // 'q'
        {0x7C,0x08,0x04,0x04,0x08}, // 'r'
        {0x48,0x54,0x54,0x54,0x20}, // 's'
        {0x04,0x3F,0x44,0x40,0x20}, // 't'
        {0x3C,0x40,0x40,0x20,0x7C}, // 'u'
        {0x1C,0x20,0x40,0x20,0x1C}, // 'v'
        {0x3C,0x40,0x30,0x40,0x3C}, // 'w'
        {0x44,0x28,0x10,0x28,0x44}, // 'x'
        {0x0C,0x50,0x50,0x50,0x3C}, // 'y'
        {0x44,0x64,0x54,0x4C,0x44}, // 'z'
        {0x00,0x08,0x36,0x41,0x00}, // '{'
        {0x00,0x00,0x7F,0x00,0x00}, // '|'
        {0x00,0x41,0x36,0x08,0x00}, // '}'
        {0x10,0x08,0x08,0x10,0x08}, // '~'
    };
    if (c < 32 || c > 126) return kFont[0];
    return kFont[c - 32];
}

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
    bool Contains(float px, float py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct Canvas {
    int w = 0;
    int h = 0;
    std::vector<uint32_t> pixels;

    void Resize(int width, int height) {
        w = width;
        h = height;
        pixels.assign(static_cast<size_t>(w) * static_cast<size_t>(h), 0);
    }

    void Clear(uint32_t color) {
        std::fill(pixels.begin(), pixels.end(), color);
    }

    void PutPixel(int x, int y, uint32_t color) {
        if (x >= 0 && x < w && y >= 0 && y < h) {
            pixels[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = color;
        }
    }

    void FillRect(int x, int y, int rw, int rh, uint32_t color) {
        const int x0 = std::max(0, x);
        const int y0 = std::max(0, y);
        const int x1 = std::min(w, x + rw);
        const int y1 = std::min(h, y + rh);
        for (int yy = y0; yy < y1; ++yy) {
            uint32_t* row = pixels.data() + static_cast<size_t>(yy) * static_cast<size_t>(w);
            for (int xx = x0; xx < x1; ++xx) row[xx] = color;
        }
    }

    void FillRect(const Rect& r, uint32_t color) { FillRect(r.x, r.y, r.w, r.h, color); }

    void StrokeRect(int x, int y, int rw, int rh, uint32_t color) {
        FillRect(x, y, rw, 1, color);
        FillRect(x, y + rh - 1, rw, 1, color);
        FillRect(x, y, 1, rh, color);
        FillRect(x + rw - 1, y, 1, rh, color);
    }

    void StrokeRect(const Rect& r, uint32_t color) { StrokeRect(r.x, r.y, r.w, r.h, color); }

    static int TextWidth(const char* s, int scale = 2) {
        if (!s || !*s) return 0;
        const int len = static_cast<int>(strlen(s));
        return len * 6 * scale - scale;
    }

    void Text(int x, int y, const char* s, uint32_t color, int scale = 2) {
        if (!s) return;
        int cx = x;
        for (const char* p = s; *p; ++p) {
            const uint8_t* g = Glyph5x7(*p);
            for (int col = 0; col < 5; ++col) {
                const uint8_t bits = g[col];
                for (int row = 0; row < 7; ++row) {
                    if (bits & (1u << row)) {
                        FillRect(cx + col * scale, y + row * scale, scale, scale, color);
                    }
                }
            }
            cx += 6 * scale;
        }
    }

    void DrawTextCentered(const Rect& r, const char* s, uint32_t color, int scale = 2) {
        const int tw = TextWidth(s, scale);
        const int th = 7 * scale;
        Text(r.x + (r.w - tw) / 2, r.y + (r.h - th) / 2, s, color, scale);
    }

    void DrawButton(const Rect& r, const char* label, bool hovered, bool active = false, int scale = 2) {
        FillRect(r, active ? kColBtnActive : (hovered ? kColBtnHover : kColBtn));
        StrokeRect(r, active ? kColAccent : kColBorder);
        DrawTextCentered(r, label, kColText, scale);
    }

    void DrawCheckbox(const Rect& r, const char* label, bool checked, bool hovered, int scale = 2) {
        const int boxSz = r.h - 6;
        const Rect box = {r.x + 2, r.y + 3, boxSz, boxSz};
        FillRect(box, checked ? kColCheckOn : kColInputBg);
        StrokeRect(box, hovered ? kColAccent : kColBorder);
        if (checked) {
            // Simple crisp checkmark inside box
            const int x0 = box.x + 3;
            const int y0 = box.y + boxSz / 2;
            for (int i = 0; i < boxSz / 3; ++i) {
                FillRect(x0 + i, y0 + i, 2, 2, kColBg);
            }
            for (int i = 0; i < boxSz / 2; ++i) {
                FillRect(x0 + boxSz / 3 + i, y0 + boxSz / 3 - i, 2, 2, kColBg);
            }
        }
        const int th = 7 * scale;
        Text(box.x + box.w + 8, r.y + (r.h - th) / 2, label,
             hovered ? kColText : kColDim, scale);
    }

    void DrawInputBox(const Rect& r, const char* text, bool focused, bool hovered, int scale = 2) {
        FillRect(r, kColInputBg);
        StrokeRect(r, focused ? kColInputFocus : (hovered ? kColAccent : kColBorder));
        const int th = 7 * scale;
        Text(r.x + 6, r.y + (r.h - th) / 2, text, kColText, scale);
    }

    bool Upload(const SwModHost* host, SwHandle image) const {
        if (!host || !image || !host->api || !host->api->image || !host->api->image->update) {
            return false;
        }
        return host->api->image->update(host, image, nullptr, pixels.data(),
                                        static_cast<uint32_t>(w) * 4u) == SW_OK;
    }
};

}  // namespace swqol_ui
