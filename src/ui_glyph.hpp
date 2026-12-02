#pragma once
#include <windows.h>
#include <gdiplus.h>

namespace Ui {
inline void drawCenteredGlyph(Gdiplus::Graphics& graphics, const wchar_t* value, float size,
                              Gdiplus::PointF center, const Gdiplus::Brush& ink) {
    using namespace Gdiplus;
    FontFamily family(L"Segoe UI");
    GraphicsPath glyph;
    glyph.AddString(value, -1, &family, FontStyleBold, size, PointF(0.f, 0.f), StringFormat::GenericTypographic());
    RectF visible;
    if (glyph.GetBounds(&visible) != Ok || visible.IsEmptyArea()) return;
    Matrix offset;
    offset.Translate(center.X - visible.X - visible.Width / 2.f, center.Y - visible.Y - visible.Height / 2.f);
    glyph.Transform(&offset);
    graphics.FillPath(&ink, &glyph);
}
}
