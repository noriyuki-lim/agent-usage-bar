#include "assets.h"
#include "model.h"

#include <objidl.h>
#include <gdiplus.h>

namespace {
struct GraphicsSession {
    ULONG_PTR token{};

    GraphicsSession() {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) token = 0;
    }

    ~GraphicsSession() {
        if (token) Gdiplus::GdiplusShutdown(token);
    }
};
}

bool graphics_available() {
    static const GraphicsSession session;
    return session.token != 0;
}

void draw_provider_icon(Gdiplus::Graphics& canvas, std::size_t provider, int x, int y, int side, Gdiplus::Color text) {
    using namespace Gdiplus;
    constexpr std::array marks{L"C", L"X", L"A"};
    const Font font(L"Segoe UI", side * 0.77f, FontStyleBold, UnitPixel);
    StringFormat format;
    format.SetAlignment(StringAlignmentCenter);
    format.SetLineAlignment(StringAlignmentCenter);
    canvas.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    const SolidBrush brush(text);
    canvas.DrawString(marks[provider], 1, &font,
                      RectF(static_cast<REAL>(x), static_cast<REAL>(y),
                            static_cast<REAL>(side), static_cast<REAL>(side)), &format, &brush);
}
