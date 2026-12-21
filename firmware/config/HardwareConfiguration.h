#pragma once

#include <Arduino.h>

namespace HardwareConfiguration
{
    // Physical tile size (pixels per 128x64 for recommended panel)
    static const uint16_t DISPLAY_TILE_PIXEL_W = 128;
    static const uint16_t DISPLAY_TILE_PIXEL_H = 64;

    // Tile arrangement (number of tiles horizontally and vertically)
    static const uint8_t DISPLAY_TILES_X = 1; // e.g., 2 tiles wide -> 256px
    static const uint8_t DISPLAY_TILES_Y = 1;  // e.g., 2 tiles high -> 128px

    // Bits of brightness per colour channel in the HUB75 DMA buffer (library default 8, 2 to 12).  The buffer
    // is allocated from the 8-bit heap and grows with this number, and that heap is also what TLS needs: a
    // session wants two 16.8 KB blocks and the heap has ~58 KB free at boot.  Fewer bits free memory but give
    // coarser dimming steps and less smooth gradients.  6 was tried on 2026-12-21: it freed ~30 KB and stopped the
    // TLS failures, but the airline logos looked considerably worse, so it stays at 8.
    static const uint8_t DISPLAY_COLOR_DEPTH_BITS = 8;

    // Derived matrix dimensions
    static const uint16_t DISPLAY_MATRIX_WIDTH = DISPLAY_TILE_PIXEL_W * DISPLAY_TILES_X;
    static const uint16_t DISPLAY_MATRIX_HEIGHT = DISPLAY_TILE_PIXEL_H * DISPLAY_TILES_Y;
}
