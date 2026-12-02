#include "ui_theme.hpp"
#include "ui_glyph.hpp"
#include "ui_paint_buffer.hpp"
#include "controller_output.hpp"
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <gdiplus.h>
#include <algorithm>
#include <string>
#include <optional>

namespace Ui {
namespace {
using namespace Gdiplus;

Color color(COLORREF c) { return Color(GetRValue(c), GetGValue(c), GetBValue(c)); }

void print(HDC dc, HWND control, const wchar_t* value, RECT rect, COLORREF ink, UINT align) {
    auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    auto old = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, value, -1, &rect, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (old) SelectObject(dc, old);
}

std::wstring comboText(HWND combo, WPARAM index) {
    auto len = SendMessageW(combo, CB_GETLBTEXTLEN, index, 0);
    if (len == CB_ERR) return {};
    std::wstring value(static_cast<size_t>(len) + 1, L'\0');
    SendMessageW(combo, CB_GETLBTEXT, index, reinterpret_cast<LPARAM>(value.data()));
    value.resize(static_cast<size_t>(len));
    return value;
}

void squareWindow(HWND h) {
    constexpr DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
}

void trackHover(HWND h) {
    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, h, 0};
    TrackMouseEvent(&track);
}

constexpr UINT_PTR buttonSubclass = 1;
constexpr DWORD_PTR buttonHot = 1, buttonDefault = 2;
LRESULT CALLBACK buttonProc(HWND h, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR state) {
    switch (message) {
    case WM_ERASEBKGND: return TRUE;
    case BM_SETSTYLE:
        if (w == BS_PUSHBUTTON || w == BS_DEFPUSHBUTTON) {
            state = (state & ~buttonDefault) | (w == BS_DEFPUSHBUTTON ? buttonDefault : 0);
            SetWindowSubclass(h, buttonProc, id, state);
            if (l) InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_GETDLGCODE:
        return DLGC_BUTTON | (state & buttonDefault ? DLGC_DEFPUSHBUTTON : DLGC_UNDEFPUSHBUTTON);
    case WM_MOUSEMOVE:
        if (!(state & buttonHot)) {
            trackHover(h);
            SetWindowSubclass(h, buttonProc, id, state | buttonHot);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        SetWindowSubclass(h, buttonProc, id, state & ~buttonHot);
        InvalidateRect(h, nullptr, FALSE);
        break;
    case WM_NCDESTROY: RemoveWindowSubclass(h, buttonProc, id); break;
    }
    return DefSubclassProc(h, message, w, l);
}

constexpr DWORD_PTR comboCentered = DWORD_PTR{1} << 24;
constexpr DWORD_PTR comboControllerButtons = DWORD_PTR{1} << 25;
constexpr DWORD_PTR comboContentFlags = comboCentered | comboControllerButtons;
constexpr UINT_PTR comboSubclass = 1;
constexpr int controllerChoiceInset = 26;

void drawFacePair(HDC dc, RECT bounds, GamepadIcon glyph);
void drawGamepadIcon(HDC dc, RECT bounds, GamepadIcon glyph);

std::optional<GamepadIcon> controllerChoiceIcon(LRESULT source) {
    if (source >= 0 && source <= 7) return static_cast<GamepadIcon>(source);
    switch (source) {
    case 8: case 9: return GamepadIcon::Bumper;
    case 10: case 11: return GamepadIcon::Trigger;
    case 16: case 17: return GamepadIcon::Stick;
    case ControllerOutput::noBinding: return GamepadIcon::Mouse;
    default: return {};
    }
}

void drawControllerChoice(HDC dc, HWND combo, WPARAM row, const wchar_t* name, RECT label, COLORREF ink) {
    const auto glyph = controllerChoiceIcon(SendMessageW(combo, CB_GETITEMDATA, row, 0));
    if (glyph) {
        const auto size = (std::min)(static_cast<LONG>(px(combo, 17)), label.bottom - label.top - px(combo, 2));
        if (size > 0) {
            const auto y = (label.top + label.bottom - size) / 2;
            const RECT iconBounds{label.left, y, label.left + size, y + size};
            if (*glyph <= GamepadIcon::Y) {
                drawFacePair(dc, iconBounds, *glyph);
                return;
            }
            drawGamepadIcon(dc, iconBounds, *glyph);
            label.left += px(combo, controllerChoiceInset);
        }
    }
    print(dc, combo, name, label, ink, DT_LEFT);
}

void drawCombo(HWND combo, HDC target, DWORD_PTR style) {
    RECT rect{};
    GetClientRect(combo, &rect);
    PaintBuffer buffer(target, rect);
    HDC dc = buffer.dc();
    COMBOBOXINFO info{sizeof(info)};
    GetComboBoxInfo(combo, &info);
    bool enabled = IsWindowEnabled(combo);
    HWND focused = GetFocus();
    bool active = enabled && (focused == combo || focused == info.hwndItem ||
        SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0));
    panel(dc, rect, enabled ? field : static_cast<COLORREF>(style & ~comboContentFlags), active ? muted : border);
    if ((GetWindowLongPtrW(combo, GWL_STYLE) & 3) == CBS_DROPDOWNLIST) {
        RECT label = rect;
        label.left += px(combo, 5);
        label.right = info.rcButton.left;
        auto index = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        auto value = comboText(combo, index);
        const bool empty = index == CB_ERR;
        if (empty) value = L"Выбрать…";
        const auto ink = enabled && !empty ? text : muted;
        if (!empty && (style & comboControllerButtons))
            drawControllerChoice(dc, combo, index, value.c_str(), label, ink);
        else
            print(dc, combo, value.c_str(), label, ink, style & comboCentered ? DT_CENTER : DT_LEFT);
    }
    const float x = static_cast<float>(info.rcButton.left + info.rcButton.right) / 2;
    const float y = static_cast<float>(rect.bottom) / 2;
    const float half = static_cast<float>(px(combo, 4));
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    Pen pen(color(enabled ? muted : dim), static_cast<float>(px(combo, 1)));
    PointF points[]{{x - half, y - half / 2}, {x, y + half / 2}, {x + half, y - half / 2}};
    gfx.DrawLines(&pen, points, _countof(points));
}

void centerComboEdit(HWND combo) {
    if ((GetWindowLongPtrW(combo, GWL_STYLE) & 3) != CBS_DROPDOWN) return;
    COMBOBOXINFO info{sizeof(info)};
    if (!GetComboBoxInfo(combo, &info) || !info.hwndItem) return;
    RECT rect{};
    GetClientRect(combo, &rect);
    const int height = px(combo, 18);
    const int x = px(combo, 9);
    SetWindowPos(info.hwndItem, nullptr, x, (rect.bottom - height) / 2,
        (std::max)(1L, info.rcButton.left - x - px(combo, 2)), height, SWP_NOACTIVATE | SWP_NOZORDER);
}

LRESULT CALLBACK comboProc(HWND h, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR style) {
    if (message == WM_PAINT) {
        PAINTSTRUCT ps{};
        drawCombo(h, BeginPaint(h, &ps), style);
        EndPaint(h, &ps);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        drawCombo(h, reinterpret_cast<HDC>(w), style);
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(h, comboProc, id);
    auto result = DefSubclassProc(h, message, w, l);
    switch (message) {
    case WM_SIZE: centerComboEdit(h); break;
    case WM_ENABLE: case WM_SETFOCUS: case WM_KILLFOCUS: case WM_SETTEXT:
    case CB_SETCURSEL: case CB_RESETCONTENT: case CB_SHOWDROPDOWN:
    case WM_COMMAND: case WM_KEYDOWN: case WM_LBUTTONDOWN: case WM_LBUTTONUP:
        InvalidateRect(h, nullptr, FALSE);
        break;
    }
    return result;
}

LRESULT CALLBACK editProc(HWND h, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(h, editProc, id);
    auto result = DefSubclassProc(h, message, w, l);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS || message == WM_ENABLE) {
        HWND parent = GetParent(h);
        RECT area{};
        GetWindowRect(h, &area);
        MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&area), 2);
        InflateRect(&area, px(parent, 6), px(parent, 10));
        InvalidateRect(parent, &area, FALSE);
    }
    return result;
}
}

Runtime::Runtime() {
    GdiplusStartupInput input;
    GdiplusStartup(&token, &input, nullptr);
}
Runtime::~Runtime() { if (token) GdiplusShutdown(token); }
int px(HWND window, int logical) { return MulDiv(logical, GetDpiForWindow(window), 96); }

void fill(HDC dc, const RECT& rect, COLORREF value) {
    SetDCBrushColor(dc, value);
    FillRect(dc, &rect, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void panel(HDC dc, const RECT& rect, COLORREF fillColor, COLORREF edgeColor) {
    fill(dc, rect, fillColor);
    if (edgeColor != fillColor) {
        SetDCBrushColor(dc, edgeColor);
        FrameRect(dc, &rect, reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
}

void circle(HDC dc, const RECT& bounds, COLORREF fillColor, COLORREF edgeColor) {
    const float width = static_cast<float>(bounds.right - bounds.left - 1);
    const float height = static_cast<float>(bounds.bottom - bounds.top - 1);
    if (width <= 0 || height <= 0) return;
    const float x = bounds.left + 0.5f, y = bounds.top + 0.5f;
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    SolidBrush brush(color(fillColor));
    gfx.FillEllipse(&brush, x, y, width, height);
    if (edgeColor != fillColor) {
        Pen pen(color(edgeColor));
        gfx.DrawEllipse(&pen, x, y, width, height);
    }
}

void icon(HDC dc, const RECT& rect, Icon glyph, COLORREF ink) {
    if (glyph == Icon::None) return;
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.TranslateTransform(static_cast<float>(rect.left), static_cast<float>(rect.top));
    gfx.ScaleTransform((rect.right - rect.left) / 24.f, (rect.bottom - rect.top) / 24.f);
    Pen pen(color(ink), 1.55f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    switch (glyph) {
    case Icon::Link: {
        gfx.TranslateTransform(12.f, 12.f);
        gfx.RotateTransform(-38.f);
        gfx.TranslateTransform(-12.f, -12.f);
        gfx.DrawArc(&pen, 2.f, 8.f, 9.f, 8.f, 45.f, 270.f);
        gfx.DrawArc(&pen, 13.f, 8.f, 9.f, 8.f, 225.f, 270.f);
        gfx.DrawLine(&pen, 8.f, 12.f, 16.f, 12.f);
        break;
    }
    case Icon::Exchange: {
        Point up[]{{4, 8}, {20, 8}, {16, 4}};
        Point down[]{{20, 16}, {4, 16}, {8, 20}};
        gfx.DrawLines(&pen, up, _countof(up));
        gfx.DrawLines(&pen, down, _countof(down));
        break;
    }
    case Icon::Settings:
        for (int y : {5, 12, 19}) {
            int x = y == 12 ? 15 : 9;
            gfx.DrawLine(&pen, 3, y, x - 2, y);
            gfx.DrawLine(&pen, x + 2, y, 21, y);
            gfx.DrawEllipse(&pen, x - 2, y - 2, 4, 4);
        }
        break;
    case Icon::Stick:
        gfx.DrawEllipse(&pen, 3, 3, 18, 18);
        gfx.DrawEllipse(&pen, 10, 10, 4, 4);
        gfx.DrawLine(&pen, 12, 3, 12, 7); gfx.DrawLine(&pen, 12, 17, 12, 21);
        gfx.DrawLine(&pen, 3, 12, 7, 12); gfx.DrawLine(&pen, 17, 12, 21, 12);
        break;
    case Icon::None: break;
    }
}

void windowFrame(HWND h) {
    constexpr BOOL dark = TRUE;
    DwmSetWindowAttribute(h, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(h, 35, &toolbar, sizeof(toolbar));
    DwmSetWindowAttribute(h, 34, &border, sizeof(border));
    DwmSetWindowAttribute(h, 36, &text, sizeof(text));
    squareWindow(h);
}

void styleButton(HWND button) {
    SetWindowSubclass(button, buttonProc, buttonSubclass, 0);
}

void styleCombo(HWND combo, int height, COLORREF backdrop, ComboContent content) {
    auto style = GetWindowLongPtrW(combo, GWL_STYLE);
    SetWindowLongPtrW(combo, GWL_STYLE, style | WS_CLIPCHILDREN);
    SendMessageW(combo, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), height - px(combo, 6));
    const bool controllerButtons = content == ComboContent::ControllerButtons;
    SendMessageW(combo, CB_SETITEMHEIGHT, 0, px(combo, controllerButtons ? 24 : 16));
    COMBOBOXINFO info{sizeof(info)};
    if (GetComboBoxInfo(combo, &info) && info.hwndList) {
        SetWindowTheme(info.hwndList, L"DarkMode_Explorer", nullptr);
        squareWindow(info.hwndList);
    }
    const auto flags = controllerButtons ? comboControllerButtons :
        content == ComboContent::CenteredText ? comboCentered : 0;
    SetWindowSubclass(combo, comboProc, comboSubclass, backdrop | flags);
    centerComboEdit(combo);
}

void fitComboList(HWND combo) {
    HDC dc = GetDC(combo);
    if (!dc) return;
    const auto font = reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0));
    const auto oldFont = font ? SelectObject(dc, font) : nullptr;
    LONG width = 0;
    const auto count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (LRESULT row = 0; row < count; ++row) {
        const auto label = comboText(combo, row);
        SIZE extent{};
        if (GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &extent))
            width = (std::max)(width, extent.cx);
    }
    if (oldFont) SelectObject(dc, oldFont);
    ReleaseDC(combo, dc);
    DWORD_PTR style{};
    GetWindowSubclass(combo, comboProc, comboSubclass, &style);
    const auto inset = (style & comboControllerButtons) ? controllerChoiceInset : 0;
    SendMessageW(combo, CB_SETDROPPEDWIDTH, width + px(combo, 12 + inset) + GetSystemMetrics(SM_CXVSCROLL), 0);
}

void styleEdit(HWND edit) {
    SetWindowTheme(edit, L"DarkMode_Explorer", nullptr);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(edit, 3), px(edit, 3)));
    SetWindowSubclass(edit, editProc, 2, 0);
}

void inputFrame(HWND dialog, HDC dc, int id, COLORREF fillColor, int paddingY) {
    HWND edit = GetDlgItem(dialog, id);
    RECT rect{};
    GetWindowRect(edit, &rect);
    MapWindowPoints(nullptr, dialog, reinterpret_cast<POINT*>(&rect), 2);
    InflateRect(&rect, px(dialog, 4), px(dialog, paddingY));
    const auto bg = IsWindowEnabled(edit) ? fillColor : surface;
    panel(dc, rect, bg, GetFocus() == edit ? muted : border);
}

INT_PTR controlColor(UINT message, HDC dc, HWND control, COLORREF backdrop) {
    const auto brush = GetStockObject(DC_BRUSH);
    if (message == WM_CTLCOLORDLG) SetDCBrushColor(dc, backdrop);
    else {
        SetTextColor(dc, IsWindowEnabled(control) ? (message == WM_CTLCOLORSTATIC ? muted : text) : dim);
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, backdrop);
        SetDCBrushColor(dc, backdrop);
    }
    return reinterpret_cast<INT_PTR>(brush);
}

void drawButton(const DRAWITEMSTRUCT& item, COLORREF backdrop, bool primary, bool selected, Icon glyph) {
    HWND button = item.hwndItem;
    DWORD_PTR state{};
    GetWindowSubclass(button, buttonProc, buttonSubclass, &state);
    const bool hot = (state & buttonHot) != 0;
    const bool down = (item.itemState & ODS_SELECTED) != 0;
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
    const bool nav = glyph != Icon::None;
    COLORREF bg = nav ? backdrop : field, edge = nav ? backdrop : border;
    COLORREF ink = nav && !selected ? muted : text;
    if (disabled) { bg = backdrop; edge = divider; ink = dim; }
    else if (primary) {
        bg = down ? accentPressed : hot ? accentHover : accent;
        edge = bg;
        ink = well;
    } else if (selected) {
        bg = down ? border : accentTint;
        edge = bg;
    } else if (hot || down) { bg = down ? border : hover; edge = nav ? bg : border; }
    if (focused) edge = primary ? well : accent;

    PaintBuffer buffer(item.hDC, item.rcItem);
    HDC dc = buffer.dc();
    panel(dc, item.rcItem, bg, edge);
    if (nav && selected) {
        RECT marker = item.rcItem;
        marker.right = marker.left + px(button, 2);
        InflateRect(&marker, 0, -px(button, 4));
        fill(dc, marker, accent);
    }
    RECT label = item.rcItem;
    if (nav) {
        const int size = px(button, 16);
        const int x = label.left + px(button, 9);
        const int y = (label.top + label.bottom - size) / 2;
        icon(dc, {x, y, x + size, y + size}, glyph, selected ? accent : muted);
        label.left = x + size + px(button, 4);
        label.right -= px(button, 3);
    }
    wchar_t title[64]{};
    GetWindowTextW(button, title, _countof(title));
    print(dc, button, title, label, ink, nav ? DT_LEFT : DT_CENTER);
}

namespace {
void drawFacePair(HDC dc, RECT bounds, GamepadIcon glyph) {
    constexpr const wchar_t* letters[]{L"A", L"B", L"X", L"Y"};
    constexpr COLORREF xboxInks[]{live, RGB(255, 153, 162), accent, RGB(251, 207, 124)};
    const auto i = static_cast<unsigned>(glyph);
    const float scale = (bounds.right - bounds.left) / 24.f;
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    gfx.TranslateTransform(static_cast<float>(bounds.left), static_cast<float>(bounds.top));
    gfx.ScaleTransform(scale, scale);

    SolidBrush keyBackground(color(well)), letterInk(color(xboxInks[i]));
    Pen xboxRim(color(xboxInks[i]), 1.25f), psRim(color(border), 1.25f);
    gfx.FillEllipse(&keyBackground, 1.f, 1.f, 22.f, 22.f);
    gfx.FillEllipse(&keyBackground, 32.f, 1.f, 22.f, 22.f);
    gfx.DrawEllipse(&xboxRim, 1.f, 1.f, 22.f, 22.f);
    gfx.DrawEllipse(&psRim, 32.f, 1.f, 22.f, 22.f);
    drawCenteredGlyph(gfx, letters[i], 14.f, {12.f, 12.f}, letterInk);

    Pen symbol(color(text), 1.65f);
    symbol.SetStartCap(LineCapRound);
    symbol.SetEndCap(LineCapRound);
    symbol.SetLineJoin(LineJoinRound);
    switch (glyph) {
    case GamepadIcon::A:
        gfx.DrawLine(&symbol, 39.f, 8.f, 47.f, 16.f);
        gfx.DrawLine(&symbol, 47.f, 8.f, 39.f, 16.f);
        break;
    case GamepadIcon::B:
        gfx.DrawEllipse(&symbol, 38.f, 7.f, 10.f, 10.f);
        break;
    case GamepadIcon::X:
        gfx.DrawRectangle(&symbol, 38.5f, 7.5f, 9.f, 9.f);
        break;
    case GamepadIcon::Y: {
        PointF outline[]{{43.f, 6.5f}, {48.5f, 16.5f}, {37.5f, 16.5f}};
        gfx.DrawPolygon(&symbol, outline, _countof(outline));
        break;
    }
    default: break;
    }
}

void drawGamepadIcon(HDC dc, RECT bounds, GamepadIcon glyph) {
    const auto index = static_cast<unsigned>(glyph);
    Graphics gfx(dc);
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.TranslateTransform(static_cast<float>(bounds.left), static_cast<float>(bounds.top));
    gfx.ScaleTransform((bounds.right - bounds.left) / 24.f, (bounds.bottom - bounds.top) / 24.f);
    Pen outline(color(muted), 1.4f), highlight(color(accent), 1.6f);
    outline.SetLineJoin(LineJoinRound);
    highlight.SetLineJoin(LineJoinRound);
    highlight.SetStartCap(LineCapRound);
    highlight.SetEndCap(LineCapRound);

    if (glyph <= GamepadIcon::Right) {
        constexpr float angles[]{0.f, 180.f, -90.f, 90.f};
        Point cross[]{{8,2}, {16,2}, {16,8}, {22,8}, {22,16}, {16,16}, {16,22},
                      {8,22}, {8,16}, {2,16}, {2,8}, {8,8}, {8,2}};
        gfx.DrawLines(&outline, cross, _countof(cross));
        gfx.TranslateTransform(12.f, 12.f);
        gfx.RotateTransform(angles[index - static_cast<unsigned>(GamepadIcon::Up)]);
        Point arrow[]{{-3, -2}, {0, -5}, {3, -2}};
        gfx.DrawLines(&highlight, arrow, _countof(arrow));
        gfx.DrawLine(&highlight, 0, -5, 0, 4);
    } else if (glyph == GamepadIcon::Bumper) {
        Point body[]{{3,17}, {3,12}, {6,8}, {10,6}, {18,6}, {21,9}, {21,17}, {3,17}};
        gfx.DrawLines(&outline, body, _countof(body));
        gfx.DrawLine(&highlight, 7, 13, 17, 13);
    } else if (glyph == GamepadIcon::Trigger) {
        Point body[]{{4,6}, {18,6}, {21,9}, {19,15}, {13,19}, {6,19}, {4,6}};
        gfx.DrawLines(&outline, body, _countof(body));
        gfx.DrawLine(&highlight, 8, 10, 16, 10);
        gfx.DrawLine(&highlight, 9, 14, 13, 14);
    } else if (glyph == GamepadIcon::Mouse) {
        gfx.DrawArc(&outline, 5, 3, 14, 14, 180.f, 180.f);
        gfx.DrawLine(&outline, 5, 10, 5, 15);
        gfx.DrawLine(&outline, 19, 10, 19, 15);
        gfx.DrawArc(&outline, 5, 8, 14, 14, 0.f, 180.f);
        gfx.DrawLine(&highlight, 11, 6, 11, 10);
    } else {
        gfx.DrawEllipse(&outline, 2, 2, 20, 20);
        gfx.DrawEllipse(&highlight, 7, 7, 10, 10);
    }
}
}

void drawBindingButton(const DRAWITEMSTRUCT& item, GamepadIcon glyph, const wchar_t* source,
                       const wchar_t* target, bool assigned, bool selected) {
    const HWND button = item.hwndItem;
    DWORD_PTR state{};
    GetWindowSubclass(button, buttonProc, buttonSubclass, &state);
    const bool hot = (state & buttonHot) != 0;
    const bool down = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
    const auto backgroundColor = down ? border : selected ? accentTint : hot ? hover : background;

    PaintBuffer buffer(item.hDC, item.rcItem);
    const auto dc = buffer.dc();
    panel(dc, item.rcItem, backgroundColor, selected || focused ? accent : backgroundColor);
    const int iconSize = px(button, 22);
    const int iconLeft = item.rcItem.left + px(button, 7);
    const int iconTop = (item.rcItem.top + item.rcItem.bottom - iconSize) / 2;
    const RECT iconBounds{iconLeft, iconTop, iconLeft + iconSize, iconTop + iconSize};
    if (glyph <= GamepadIcon::Y) drawFacePair(dc, iconBounds, glyph);
    else drawGamepadIcon(dc, iconBounds, glyph);

    auto name = item.rcItem;
    auto value = item.rcItem;
    const LONG width = item.rcItem.right - item.rcItem.left;
    const LONG rightInset = px(button, 7);
    const LONG valueWidth = width * 2 / 5;
    value.right -= rightInset;
    value.left = value.right - valueWidth;
    name.left = iconLeft + iconSize + px(button, 5);
    name.right = value.left - px(button, 3);
    if (glyph > GamepadIcon::Y) print(dc, button, source, name, text, DT_LEFT);
    print(dc, button, target, value, assigned ? accent : dim, DT_RIGHT);
}

void drawComboItem(const DRAWITEMSTRUCT& item) {
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    fill(item.hDC, item.rcItem, selected ? accentTint : field);
    auto value = comboText(item.hwndItem, item.itemID);
    RECT rect = item.rcItem;
    rect.left += px(item.hwndItem, 7);
    rect.right -= px(item.hwndItem, 4);
    DWORD_PTR style{};
    GetWindowSubclass(item.hwndItem, comboProc, comboSubclass, &style);
    if (style & comboControllerButtons)
        drawControllerChoice(item.hDC, item.hwndItem, item.itemID, value.c_str(), rect, selected ? accent : text);
    else
        print(item.hDC, item.hwndItem, value.c_str(), rect, selected ? accent : text, DT_LEFT);
}

void drawSwitch(const DRAWITEMSTRUCT& item, bool on) {
    auto button = item.hwndItem;
    PaintBuffer buffer(item.hDC, item.rcItem);
    HDC dc = buffer.dc();
    fill(dc, item.rcItem, surface);
    const bool enabled = !(item.itemState & ODS_DISABLED);
    const bool focused = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
    const int width = px(button, 35), height = px(button, 17), margin = px(button, 3);
    const int x = (item.rcItem.left + item.rcItem.right - width) / 2;
    const int y = (item.rcItem.top + item.rcItem.bottom - height) / 2;
    const auto track = on && enabled ? accent : field;
    panel(dc, {x, y, x + width, y + height}, track, focused ? text : border);
    const int knob = height - 2 * margin;
    const int left = on ? x + width - knob - margin : x + margin;
    const auto ink = enabled ? (on ? field : muted) : dim;
    panel(dc, {left, y + margin, left + knob, y + margin + knob}, ink, ink);
}
}
