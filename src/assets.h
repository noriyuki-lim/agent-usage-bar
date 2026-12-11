#pragma once

#include <cstddef>

namespace Gdiplus {
class Color;
class Graphics;
}

bool graphics_available();
void draw_provider_icon(Gdiplus::Graphics& canvas, std::size_t provider, int x, int y, int side, Gdiplus::Color text);
