#include "assets.h"
#include "model.h"

#include <objidl.h>
#include <gdiplus.h>
#include <shlwapi.h>
#include <wrl/client.h>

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

bool draw_embedded_icon(Gdiplus::Graphics& canvas, int id, int x, int y, int side) {
    using namespace Gdiplus;
    const auto module = GetModuleHandleW(nullptr);
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) return false;
    const auto data = static_cast<const BYTE*>(LockResource(LoadResource(module, resource)));
    const auto size = SizeofResource(module, resource);
    if (!data || !size) return false;

    Microsoft::WRL::ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(data, size));
    if (!stream) return false;
    Bitmap image(stream.Get());
    if (image.GetLastStatus() != Ok) return false;
    const auto width = static_cast<int>(image.GetWidth());
    const auto height = static_cast<int>(image.GetHeight());
    if (width <= 0 || height <= 0) return false;

    const auto largest = std::max(width, height);
    const auto w = std::max(1, MulDiv(width, side, largest));
    const auto h = std::max(1, MulDiv(height, side, largest));
    const Rect target(x + (side - w) / 2, y + (side - h) / 2, w, h);
    return canvas.DrawImage(&image, target, 0, 0, width, height, UnitPixel) == Ok;
}
}

bool graphics_available() {
    static const GraphicsSession session;
    return session.token != 0;
}

void draw_provider_icon(Gdiplus::Graphics& canvas, std::size_t provider, int x, int y, int side, Gdiplus::Color text) {
    using namespace Gdiplus;
    constexpr std::array ids{ID_PNG_CLAUDE, ID_PNG_CODEX, ID_PNG_ANTIGRAVITY};
    constexpr std::array marks{L"C", L"X", L"A"};
    static_assert(ids.size() == provider_count && marks.size() == provider_count);
    if (provider >= provider_count || side <= 0) return;
    if (draw_embedded_icon(canvas, ids[provider], x, y, side)) return;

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
