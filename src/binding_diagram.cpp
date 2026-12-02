#include "binding_diagram.hpp"
#include "resource.h"
#include "ui_theme.hpp"
#include "ui_glyph.hpp"
#include "ui_paint_buffer.hpp"
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <objbase.h>

namespace Ui {
namespace {
using namespace Gdiplus;
constexpr float drawingWidth = 440.f, drawingHeight = 266.f;

struct Spot {
    unsigned source;
    float x, y, rx, ry;
    const wchar_t* label;
};
constexpr Spot spots[]{
    {0, 328, 125, 13, 13, L"A"}, {1, 356, 97, 13, 13, L"B"},
    {2, 300, 97, 13, 13, L"X"}, {3, 328, 69, 13, 13, L"Y"},
    {4, 164, 137, 11, 11, L""}, {5, 164, 181, 11, 11, L""},
    {6, 142, 159, 11, 11, L""}, {7, 186, 159, 11, 11, L""},
    {8, 110, 36, 31, 10, L"LB"}, {9, 330, 36, 31, 10, L"RB"},
    {10, 106, 13, 29, 10, L"LT"}, {11, 334, 13, 29, 10, L"RT"},
    {16, 108, 91, 24, 24, L"L"}, {17, 270, 164, 24, 24, L"R"},
};
constexpr COLORREF faceInks[]{live, RGB(255, 153, 162), accent, RGB(251, 207, 124)};

Color paint(COLORREF source, BYTE alpha = 255) {
    return Color(alpha, GetRValue(source), GetGValue(source), GetBValue(source));
}

struct DiagramFrame {
    float x, y, scale;

    explicit DiagramFrame(const RECT& bounds)
        : scale((std::min)((bounds.right - bounds.left - 12.f) / drawingWidth,
                           (bounds.bottom - bounds.top - 12.f) / drawingHeight)) {
        x = (bounds.left + bounds.right - drawingWidth * scale) / 2;
        y = (bounds.top + bounds.bottom - drawingHeight * scale) / 2;
    }

    PointF local(POINT p) const { return {(p.x - x) / scale, (p.y - y) / scale}; }
};

void drawShell(Graphics& gfx) {
    GraphicsPath shell;
    shell.StartFigure();
    shell.AddBezier(132.f, 24.f, 157.f, 31.f, 173.f, 34.f, 196.f, 34.f);
    shell.AddLine(196.f, 34.f, 244.f, 34.f);
    shell.AddBezier(244.f, 34.f, 267.f, 34.f, 283.f, 31.f, 308.f, 24.f);
    shell.AddBezier(308.f, 24.f, 357.f, 12.f, 390.f, 40.f, 401.f, 79.f);
    shell.AddBezier(401.f, 79.f, 418.f, 133.f, 447.f, 213.f, 424.f, 245.f);
    shell.AddBezier(424.f, 245.f, 390.f, 289.f, 355.f, 239.f, 329.f, 206.f);
    shell.AddBezier(329.f, 206.f, 307.f, 180.f, 287.f, 196.f, 264.f, 198.f);
    shell.AddBezier(264.f, 198.f, 241.f, 201.f, 199.f, 201.f, 176.f, 198.f);
    shell.AddBezier(176.f, 198.f, 153.f, 196.f, 133.f, 180.f, 111.f, 206.f);
    shell.AddBezier(111.f, 206.f, 85.f, 239.f, 50.f, 289.f, 16.f, 245.f);
    shell.AddBezier(16.f, 245.f, -7.f, 213.f, 22.f, 133.f, 39.f, 79.f);
    shell.AddBezier(39.f, 79.f, 50.f, 40.f, 83.f, 12.f, 132.f, 24.f);
    shell.CloseFigure();
    LinearGradientBrush material(PointF(220, 20), PointF(220, 263), paint(RGB(49, 66, 88)), paint(RGB(22, 30, 43)));
    Pen edge(paint(muted, 190), 1.45f), detail(paint(RGB(111, 136, 164), 125), 1.f);
    gfx.FillPath(&material, &shell);
    gfx.DrawPath(&edge, &shell);

    GraphicsPath deck;
    deck.AddBezier(70.f, 56.f, 91.f, 38.f, 125.f, 33.f, 158.f, 43.f);
    deck.AddBezier(158.f, 43.f, 191.f, 54.f, 249.f, 54.f, 282.f, 43.f);
    deck.AddBezier(282.f, 43.f, 315.f, 33.f, 349.f, 38.f, 370.f, 56.f);
    deck.AddBezier(370.f, 56.f, 390.f, 74.f, 392.f, 103.f, 374.f, 129.f);
    deck.AddBezier(374.f, 129.f, 355.f, 155.f, 329.f, 167.f, 313.f, 193.f);
    deck.AddBezier(313.f, 193.f, 300.f, 184.f, 281.f, 192.f, 263.f, 195.f);
    deck.AddBezier(263.f, 195.f, 236.f, 200.f, 204.f, 200.f, 177.f, 195.f);
    deck.AddBezier(177.f, 195.f, 159.f, 192.f, 140.f, 184.f, 127.f, 193.f);
    deck.AddBezier(127.f, 193.f, 111.f, 167.f, 85.f, 155.f, 66.f, 129.f);
    deck.AddBezier(66.f, 129.f, 48.f, 103.f, 50.f, 74.f, 70.f, 56.f);
    deck.CloseFigure();
    LinearGradientBrush deckMaterial(PointF(220, 44), PointF(220, 200), paint(RGB(39, 52, 70)), paint(sidebar));
    gfx.FillPath(&deckMaterial, &deck);
    gfx.DrawPath(&detail, &deck);

    Pen grip(paint(well, 140), 1.4f), highlight(paint(RGB(136, 163, 194), 80), 1.f);
    gfx.DrawBezier(&grip, 65.f, 127.f, 52.f, 158.f, 28.f, 201.f, 27.f, 239.f);
    gfx.DrawBezier(&grip, 375.f, 127.f, 388.f, 158.f, 412.f, 201.f, 413.f, 239.f);
    gfx.DrawBezier(&highlight, 42.f, 86.f, 28.f, 133.f, 4.f, 197.f, 20.f, 233.f);
    gfx.DrawBezier(&highlight, 398.f, 86.f, 412.f, 133.f, 436.f, 197.f, 420.f, 233.f);

    SolidBrush inset(paint(well));
    gfx.FillEllipse(&inset, 199.f, 60.f, 42.f, 34.f);
    gfx.DrawEllipse(&detail, 199.f, 60.f, 42.f, 34.f);
    Pen emblem(paint(muted, 190), 1.5f);
    emblem.SetLineJoin(LineJoinRound);
    PointF mark[]{{211.f, 77.f}, {217.f, 70.f}, {224.f, 77.f}, {229.f, 77.f}, {223.f, 84.f}, {217.f, 77.f}};
    gfx.DrawLines(&emblem, mark, _countof(mark));
    SolidBrush led(paint(accent, 185));
    gfx.FillEllipse(&led, 218.f, 103.f, 4.f, 4.f);

    SolidBrush dpadBase(paint(well));
    gfx.FillEllipse(&dpadBase, 127.f, 122.f, 74.f, 74.f);
    gfx.DrawEllipse(&detail, 127.f, 122.f, 74.f, 74.f);
    PointF cross[]{{153, 129}, {175, 129}, {175, 148}, {194, 148}, {194, 170}, {175, 170},
                   {175, 189}, {153, 189}, {153, 170}, {134, 170}, {134, 148}, {153, 148}};
    SolidBrush rocker(paint(field));
    gfx.FillPolygon(&rocker, cross, _countof(cross));
    gfx.DrawPolygon(&detail, cross, _countof(cross));
}

void roundedKey(GraphicsPath& path, const RectF& box) {
    const float d = 9.f;
    path.AddArc(box.X, box.Y, d, d, 180.f, 90.f);
    path.AddArc(box.GetRight() - d, box.Y, d, d, 270.f, 90.f);
    path.AddArc(box.GetRight() - d, box.GetBottom() - d, d, d, 0.f, 90.f);
    path.AddArc(box.X, box.GetBottom() - d, d, d, 90.f, 90.f);
    path.CloseFigure();
}

constexpr float stickTravel = 18.f;

void drawSpot(Graphics& gfx, const Spot& spot, bool selected, bool assigned, bool liveView = false) {
    const auto source = spot.source;
    const bool face = source <= 3, dpad = source >= 4 && source <= 7;
    const auto ink = selected ? accent : assigned ? live : face && !liveView ? faceInks[source] : muted;
    Pen edge(paint(ink, selected || assigned || face ? 255 : 158), selected ? 2.f : 1.3f);
    Pen detail(paint(ink), 1.6f);
    detail.SetLineJoin(LineJoinRound);
    detail.SetStartCap(LineCapRound);
    detail.SetEndCap(LineCapRound);
    const auto keyFill = selected ? accentTint : liveView && assigned ? RGB(28, 61, 50) : well;
    SolidBrush fill(paint(keyFill)), lettering(paint(ink));
    const RectF box(spot.x - spot.rx, spot.y - spot.ry, 2 * spot.rx, 2 * spot.ry);
    if (source >= 16) {
        gfx.FillEllipse(&fill, box);
        gfx.DrawEllipse(&edge, box);
        const RectF cap(spot.x - 16.f, spot.y - 16.f, 32.f, 32.f);
        LinearGradientBrush rubber(PointF(spot.x, cap.Y), PointF(spot.x, cap.GetBottom()),
            paint(selected ? accentTint : field), paint(well));
        gfx.FillEllipse(&rubber, cap);
        gfx.DrawEllipse(&edge, cap);
        Pen rim(paint(muted, 75), 1.f);
        gfx.DrawArc(&rim, cap.X + 3.f, cap.Y + 3.f, 26.f, 26.f, 208.f, 120.f);
    } else if (face) {
        gfx.FillEllipse(&fill, box);
        gfx.DrawEllipse(&edge, box);
    } else if (!dpad || selected || assigned) {
        GraphicsPath cap;
        const RectF key = dpad ? RectF(box.X + 2.f, box.Y + 2.f, box.Width - 4.f, box.Height - 4.f) : box;
        roundedKey(cap, key);
        gfx.FillPath(&fill, &cap);
        gfx.DrawPath(&edge, &cap);
    }
    if (dpad) {
        const float dx = source == 6 ? -1.f : source == 7 ? 1.f : 0.f;
        const float dy = source == 4 ? -1.f : source == 5 ? 1.f : 0.f;
        PointF arrow[]{
            {spot.x - dx * 1.f - dy * 4.f, spot.y - dy * 1.f + dx * 4.f},
            {spot.x + dx * 4.f, spot.y + dy * 4.f},
            {spot.x - dx * 1.f + dy * 4.f, spot.y - dy * 1.f - dx * 4.f},
        };
        gfx.DrawLines(&detail, arrow, _countof(arrow));
    } else {
        drawCenteredGlyph(gfx, spot.label, face ? 14.f : 12.f, {spot.x, spot.y}, lettering);
    }
}

void drawMovingStick(Graphics& gfx, const Spot& spot, const GamepadView& state) {
    const unsigned side = spot.source - 16;
    const auto bit = uint64_t{1} << spot.source;
    const auto active = state.manualStickActive[side];
    const auto manual = state.manualSticks[side], physical = state.physicalSticks[side];
    const auto position = active ? manual : physical;
    const float x = spot.x + position.x * stickTravel / StickPosition::limit;
    const float y = spot.y + position.y * stickTravel / StickPosition::limit;
    const auto ink = (state.manualButtons & bit) || active ? accent :
        (state.physicalButtons & bit) || position.x || position.y ? live : muted;
    SolidBrush wellFill(paint(well));
    Pen track(paint(border), 1.4f), rim(paint(ink), 1.5f);
    gfx.FillEllipse(&wellFill, spot.x - 27.f, spot.y - 27.f, 54.f, 54.f);
    gfx.DrawEllipse(&track, spot.x - 27.f, spot.y - 27.f, 54.f, 54.f);
    gfx.DrawEllipse(&track, spot.x - stickTravel, spot.y - stickTravel, stickTravel * 2, stickTravel * 2);
    LinearGradientBrush rubber(PointF(x, y - 14.f), PointF(x, y + 14.f), paint(field), paint(well));
    gfx.FillEllipse(&rubber, x - 14.f, y - 14.f, 28.f, 28.f);
    gfx.DrawEllipse(&rim, x - 14.f, y - 14.f, 28.f, 28.f);
    SolidBrush letters(paint(ink));
    drawCenteredGlyph(gfx, spot.label, 11.f, {x, y}, letters);
    if (active && (physical.x || physical.y)) {
        const float px = spot.x + physical.x * stickTravel / StickPosition::limit;
        const float py = spot.y + physical.y * stickTravel / StickPosition::limit;
        SolidBrush physicalDot(paint(live));
        gfx.FillEllipse(&physicalDot, px - 2.f, py - 2.f, 4.f, 4.f);
    }
}
}

void drawBindingDiagram(HDC target, const RECT& bounds, unsigned selected,
                        const BindingCallout* callouts, std::size_t count) {
    PaintBuffer buffer(target, bounds);
    const auto dc = buffer.dc();
    fill(dc, bounds, background);
    const DiagramFrame frame(bounds);
    if (frame.scale <= 0) return;
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    gfx.TranslateTransform(frame.x, frame.y);
    gfx.ScaleTransform(frame.scale, frame.scale);
    drawShell(gfx);

    for (const auto& spot : spots) {
        const auto callout = std::find_if(callouts, callouts + count,
            [&spot](const BindingCallout& value) { return value.source == spot.source; });
        if (callout == callouts + count) continue;
        const bool current = spot.source == selected;
        if (!current && !callout->assigned) continue;
        const auto start = frame.local(callout->anchor);
        const float side = start.X < drawingWidth / 2 ? -1.f : 1.f;
        const float endX = spot.x + side * spot.rx;
        const float bend = (std::min)(24.f, std::abs(start.Y - spot.y));
        const PointF line[]{{start.X, start.Y}, {endX + side * (14.f + bend), start.Y},
                            {endX + side * 14.f, spot.y}, {endX, spot.y}};
        Pen wire(paint(current ? accent : live, current ? 255 : 181), current ? 1.65f : 1.15f);
        wire.SetLineJoin(LineJoinRound);
        gfx.DrawLines(&wire, line, _countof(line));
        SolidBrush endpoint(paint(current ? accent : live));
        gfx.FillEllipse(&endpoint, start.X - 2.f, start.Y - 2.f, 4.f, 4.f);
    }
    for (const auto& spot : spots) {
        const auto callout = std::find_if(callouts, callouts + count,
            [&spot](const BindingCallout& value) { return value.source == spot.source; });
        drawSpot(gfx, spot, spot.source == selected, callout != callouts + count && callout->assigned);
    }
}

int bindingDiagramHit(const RECT& bounds, POINT point) {
    const DiagramFrame frame(bounds);
    if (frame.scale <= 0) return -1;
    const auto local = frame.local(point);
    for (const auto& spot : spots) {
        if (std::abs(local.X - spot.x) <= spot.rx && std::abs(local.Y - spot.y) <= spot.ry)
            return static_cast<int>(spot.source);
    }
    return -1;
}

StickPosition bindingStickPosition(const RECT& bounds, unsigned source, POINT point) {
    const DiagramFrame frame(bounds);
    if (frame.scale <= 0) return {};
    const auto spot = std::find_if(std::begin(spots), std::end(spots),
        [source](const Spot& item) { return item.source == source; });
    if (spot == std::end(spots) || source < 16) return {};
    const auto local = frame.local(point);
    const double x = local.X - spot->x, y = local.Y - spot->y;
    const auto scale = StickPosition::limit / (std::max)(static_cast<double>(stickTravel), std::hypot(x, y));
    return {static_cast<int>(x * scale), static_cast<int>(y * scale)};
}

void drawGamepadState(HDC target, const RECT& bounds, const GamepadView& state) {
    PaintBuffer buffer(target, bounds);
    const auto dc = buffer.dc();
    fill(dc, bounds, background);
    const DiagramFrame frame(bounds);
    if (frame.scale <= 0) return;
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.TranslateTransform(frame.x, frame.y);
    gfx.ScaleTransform(frame.scale, frame.scale);
    drawShell(gfx);
    for (const auto& spot : spots) {
        if (spot.source >= 16) continue;
        const auto bit = uint64_t{1} << spot.source;
        drawSpot(gfx, spot, (state.manualButtons & bit) != 0, (state.physicalButtons & bit) != 0, true);
    }
    drawMovingStick(gfx, spots[_countof(spots) - 2], state);
    drawMovingStick(gfx, spots[_countof(spots) - 1], state);
}

namespace {
constexpr float imageWidth = 1055.f, imageHeight = 1491.f;
const RectF artworkBounds(173.f, 150.f, 709.f, 1180.f);

struct MouseFrame {
    float scale, x, y;
    explicit MouseFrame(const RECT& bounds) {
        scale = (std::min)((bounds.right - bounds.left) / artworkBounds.Width,
                           (bounds.bottom - bounds.top) / artworkBounds.Height) * 0.92f;
        x = (bounds.left + bounds.right - artworkBounds.Width * scale) * 0.5f - artworkBounds.X * scale;
        y = (bounds.top + bounds.bottom - artworkBounds.Height * scale) * 0.5f - artworkBounds.Y * scale;
    }
    PointF local(POINT point) const { return {(point.x - x) / scale, (point.y - y) / scale}; }
};

struct MouseImage {
    IStream* stream = nullptr;
    std::unique_ptr<Bitmap> bitmap;

    MouseImage() {
        const auto module = GetModuleHandleW(nullptr);
        const auto resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_MOUSE_IMAGE), RT_RCDATA);
        if (!resource) return;
        const auto size = SizeofResource(module, resource);
        const auto bytes = LockResource(LoadResource(module, resource));
        if (!size || !bytes) return;
        const auto memory = GlobalAlloc(GMEM_MOVEABLE, size);
        if (!memory) return;
        const auto buffer = GlobalLock(memory);
        if (!buffer) { GlobalFree(memory); return; }
        std::memcpy(buffer, bytes, size);
        GlobalUnlock(memory);
        if (FAILED(CreateStreamOnHGlobal(memory, TRUE, &stream))) { GlobalFree(memory); return; }
        bitmap.reset(Bitmap::FromStream(stream));
        if (bitmap && bitmap->GetLastStatus() != Ok) bitmap.reset();
    }
    ~MouseImage() {
        bitmap.reset();
        if (stream) stream->Release();
    }
};
std::unique_ptr<MouseImage> mouseImage;

void mouseOutline(GraphicsPath& outline) {
    // Allow a narrow margin around the photographed outline to preserve its edges.
    outline.AddBezier(528.f, 151.f, 424.f, 145.f, 312.f, 202.f, 223.f, 291.f);
    outline.AddBezier(223.f, 291.f, 184.f, 331.f, 200.f, 408.f, 198.f, 515.f);
    outline.AddBezier(198.f, 515.f, 176.f, 518.f, 184.f, 534.f, 185.f, 555.f);
    outline.AddBezier(185.f, 555.f, 199.f, 840.f, 208.f, 832.f, 197.f, 858.f);
    outline.AddBezier(197.f, 858.f, 105.f, 1079.f, 331.f, 1328.f, 528.f, 1328.f);
    outline.AddBezier(528.f, 1328.f, 722.f, 1328.f, 935.f, 1100.f, 868.f, 873.f);
    outline.AddBezier(868.f, 873.f, 850.f, 800.f, 836.f, 758.f, 841.f, 727.f);
    outline.AddBezier(841.f, 727.f, 860.f, 569.f, 869.f, 325.f, 831.f, 291.f);
    outline.AddBezier(831.f, 291.f, 742.f, 202.f, 630.f, 145.f, 528.f, 151.f);
    outline.CloseFigure();
}

void mouseKeyPath(GraphicsPath& path, unsigned button) {
    if (button <= 1) {
        path.AddBezier(520.f, 162.f, 421.f, 164.f, 318.f, 211.f, 232.f, 297.f);
        path.AddBezier(232.f, 297.f, 229.f, 469.f, 235.f, 633.f, 258.f, 781.f);
        path.AddLine(258.f, 781.f, 473.f, 683.f);
        path.AddLine(473.f, 683.f, 459.f, 260.f);
        path.AddBezier(459.f, 260.f, 458.f, 230.f, 481.f, 227.f, 520.f, 222.f);
        path.CloseFigure();
        if (button == 1) {
            Matrix mirror(-1.f, 0.f, 0.f, 1.f, 1056.f, 0.f);
            path.Transform(&mirror);
        }
    } else if (button == 2) {
        constexpr float x = 483.f, y = 269.f, width = 89.f, height = 169.f, corner = 42.f;
        path.AddArc(x, y, corner, corner, 180.f, 90.f);
        path.AddArc(x + width - corner, y, corner, corner, 270.f, 90.f);
        path.AddArc(x + width - corner, y + height - corner, corner, corner, 0.f, 90.f);
        path.AddArc(x, y + height - corner, corner, corner, 90.f, 90.f);
        path.CloseFigure();
    } else {
        const float x = button == 3 ? 191.f : 203.f;
        const float y = button == 3 ? 523.f : 687.f;
        path.AddBezier(x + 24, y, x + 5, y - 4, x, y + 3, x + 1, y + 18);
        path.AddLine(x + 1, y + 18, x + 8, y + 134);
        path.AddBezier(x + 8, y + 134, x + 7, y + 153, x + 31, y + 165, x + 35, y + 149);
        path.CloseFigure();
    }
}
}

void releaseMouseImage() { mouseImage.reset(); }

int mouseDiagramHit(const RECT& bounds, POINT point) {
    const MouseFrame frame(bounds);
    if (frame.scale <= 0) return -1;
    const auto local = frame.local(point);
    for (const unsigned button : {3u, 4u, 0u, 1u, 2u}) {
        GraphicsPath path;
        mouseKeyPath(path, button);
        if (path.IsVisible(local)) return static_cast<int>(button);
        if (button >= 3) {
            Pen padding(paint(accent), 22.f);
            if (path.IsOutlineVisible(local, &padding)) return static_cast<int>(button);
        }
    }
    return -1;
}

void drawMouseDiagram(HDC target, const RECT& bounds, unsigned active, int selected, bool pad) {
    PaintBuffer buffer(target, bounds);
    const auto dc = buffer.dc();
    if (pad) panel(dc, bounds, well, divider);
    else fill(dc, bounds, background);
    const MouseFrame frame(bounds);
    if (frame.scale <= 0) return;
    if (!mouseImage) mouseImage = std::make_unique<MouseImage>();
    if (!mouseImage->bitmap) return;
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    gfx.TranslateTransform(frame.x, frame.y);
    gfx.ScaleTransform(frame.scale, frame.scale);

    GraphicsPath shell;
    mouseOutline(shell);
    const auto imageState = gfx.Save();
    gfx.SetClip(&shell);
    gfx.DrawImage(mouseImage->bitmap.get(), RectF(0, 0, imageWidth, imageHeight));
    gfx.Restore(imageState);

    for (unsigned i = 0; i < 5; ++i) {
        const bool held = (active & (1u << i)) != 0;
        const bool focused = static_cast<int>(i) == selected;
        if (!held && !focused) continue;
        GraphicsPath path;
        mouseKeyPath(path, i);
        const auto tint = held ? live : accent;
        SolidBrush brush(paint(tint, held ? 104 : 62));
        Pen edge(paint(tint, 225), 6.f);
        edge.SetLineJoin(LineJoinRound);
        gfx.FillPath(&brush, &path);
        gfx.DrawPath(&edge, &path);
    }
}
}
