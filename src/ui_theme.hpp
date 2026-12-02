#pragma once
#include <windows.h>

namespace Ui {
constexpr COLORREF background = RGB(19, 24, 32);
constexpr COLORREF sidebar = RGB(23, 30, 41);
constexpr COLORREF toolbar = RGB(22, 28, 38);
constexpr COLORREF surface = RGB(25, 33, 45);
constexpr COLORREF well = RGB(13, 19, 28);
constexpr COLORREF field = RGB(32, 42, 57);
constexpr COLORREF hover = RGB(43, 56, 74);
constexpr COLORREF divider = RGB(43, 55, 71);
constexpr COLORREF border = RGB(62, 76, 94);
constexpr COLORREF text = RGB(237, 242, 250);
constexpr COLORREF muted = RGB(174, 188, 208);
constexpr COLORREF dim = RGB(126, 145, 168);
constexpr COLORREF accent = RGB(163, 205, 255);
constexpr COLORREF accentHover = RGB(190, 221, 255);
constexpr COLORREF accentPressed = RGB(134, 184, 243);
constexpr COLORREF accentTint = RGB(36, 57, 83);
constexpr COLORREF live = RGB(112, 216, 163);

enum class Icon { None, Link, Exchange, Settings, Stick };
enum class GamepadIcon { A, B, X, Y, Up, Down, Left, Right, Bumper, Trigger, Stick, Mouse };
enum class ComboContent { Text, CenteredText, ControllerButtons };
class Runtime {
public:
    Runtime();
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
private:
    ULONG_PTR token{};
};

int px(HWND window, int logical);
void fill(HDC dc, const RECT& rect, COLORREF color);
void panel(HDC dc, const RECT& rect, COLORREF fillColor, COLORREF edgeColor);
void circle(HDC dc, const RECT& bounds, COLORREF fillColor, COLORREF edgeColor);
void icon(HDC dc, const RECT& rect, Icon glyph, COLORREF color);
void windowFrame(HWND window);
void styleButton(HWND button);
void styleCombo(HWND combo, int height, COLORREF backdrop, ComboContent content = ComboContent::Text);
void fitComboList(HWND combo);
void styleEdit(HWND edit);
void inputFrame(HWND dialog, HDC dc, int id, COLORREF fillColor, int paddingY = 4);
INT_PTR controlColor(UINT message, HDC dc, HWND control, COLORREF backdrop);
void drawButton(const DRAWITEMSTRUCT& item, COLORREF backdrop, bool primary,
                bool selected = false, Icon glyph = Icon::None);
void drawBindingButton(const DRAWITEMSTRUCT& item, GamepadIcon glyph, const wchar_t* source,
                       const wchar_t* target, bool assigned, bool selected);
void drawComboItem(const DRAWITEMSTRUCT& item);
void drawSwitch(const DRAWITEMSTRUCT& item, bool on);
}
