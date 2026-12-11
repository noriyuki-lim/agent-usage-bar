#pragma once

#define ID_PNG_CLAUDE 101
#define ID_PNG_CODEX 102
#define ID_PNG_ANTIGRAVITY 103

#ifdef __cplusplus
#include <cstddef>

namespace Gdiplus {
class Color;
class Graphics;
}

bool graphics_available();
void draw_provider_icon(Gdiplus::Graphics& canvas, std::size_t provider, int x, int y, int side, Gdiplus::Color text);
#endif
