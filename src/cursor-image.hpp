// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <memory>
#include <vector>
namespace amwc {
// Windows SDK cursor image only: never a desktop/window image or a capture session.
struct CursorImage {
    uint32_t width=0,height=0,hot_x=0,hot_y=0;
    bool monochrome=false;
    std::vector<uint32_t> pixels, inversion;
};
struct CursorSnapshot {
    HWND window{};
    POINT position{};
    uint64_t sampled_ms=0;
    std::shared_ptr<const CursorImage> image;
};
std::shared_ptr<const CursorImage> read_cursor_image(HCURSOR cursor);
}
