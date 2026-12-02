#include "stick_pad.hpp"
#include "binding_diagram.hpp"
#include "input_bindings.hpp"
#include "resource.h"
#include <commctrl.h>
#include <windowsx.h>

namespace {
struct PadState {
    Bridge* bridge{};
    std::optional<ControllerState> physical;
    uint64_t physicalHeld = 0;
    int leftSource = -1, rightSource = -1;
    StickPosition drag{}, fixed[2]{};
    bool locked = false, connected = false;
    ControllerOutput sent{};
};
PadState pad; // The main dialog owns a single gamepad control.

constexpr bool isStick(int source) { return source == 16 || source == 17; }

RECT bounds(HWND h) {
    RECT area{};
    GetClientRect(h, &area);
    return area;
}

Ui::GamepadView inputState() {
    Ui::GamepadView state{};
    state.physicalButtons = pad.physicalHeld;
    if (pad.physical) {
        state.physicalSticks[0] = pad.physical->leftStick;
        state.physicalSticks[1] = pad.physical->rightStick;
    }
    if (pad.leftSource >= 0 && !isStick(pad.leftSource)) state.manualButtons |= uint64_t{1} << pad.leftSource;
    if (pad.rightSource >= 0) state.manualButtons |= uint64_t{1} << pad.rightSource;
    for (int side = 0; side < 2; ++side) {
        const bool dragging = pad.leftSource == 16 + side;
        state.manualSticks[side] = dragging ? pad.drag : pad.fixed[side];
        state.manualStickActive[side] = dragging || pad.fixed[side].x || pad.fixed[side].y;
    }
    return state;
}

Ui::GamepadView displayedState(Ui::GamepadView state) {
    const auto percent = pad.bridge->restrictedMaxSpeed.load(std::memory_order_relaxed);
    auto& right = state.manualSticks[1];
    right = StickPosition::restricted(right.x, right.y, percent);
    return state;
}

ControllerOutput controllerOutput(const Ui::GamepadView& state) {
    const auto buttons = state.manualButtons;
    return ControllerOutput{{static_cast<int64_t>(buttons & ControllerState::digitalInputs), 0,
        buttons & (uint64_t{1} << ControllerState::leftTriggerId) ? 1023 : 0,
        buttons & (uint64_t{1} << ControllerState::rightTriggerId) ? 1023 : 0,
        state.manualSticks[0].x, state.manualSticks[0].y, state.manualSticks[1].x, state.manualSticks[1].y}};
}

std::wstring pressedNames(uint64_t mask) {
    constexpr const wchar_t* names[]{L"A", L"B", L"X", L"Y", L"↑", L"↓", L"←", L"→",
        L"LB", L"RB", L"LT", L"RT", L"", L"", L"", L"", L"LS", L"RS"};
    std::wstring text;
    for (unsigned id = 0; id < _countof(names); ++id) {
        if (!(mask & (uint64_t{1} << id)) || !*names[id]) continue;
        if (!text.empty()) text += L", ";
        text += names[id];
    }
    return text.empty() ? L"—" : text;
}

void putLabel(HWND h, int id, const wchar_t* text) { SetDlgItemTextW(GetParent(h), id, text); }

void updateReadout(HWND h, const Ui::GamepadView& state) {
    wchar_t text[128]{};
    if (pad.physical) {
        const auto left = state.physicalSticks[0], right = state.physicalSticks[1];
        swprintf_s(text, L"L  %d, %d\r\nR  %d, %d\r\nLT  %u    RT  %u",
            left.x, left.y, right.x, right.y, pad.physical->leftTrigger, pad.physical->rightTrigger);
        putLabel(h, IDC_STICK_PHYSICAL, text);
    } else {
        putLabel(h, IDC_STICK_PHYSICAL, pad.connected ? L"Ожидание данных" : L"Мост выключен");
    }
    const auto left = state.manualSticks[0], right = state.manualSticks[1];
    swprintf_s(text, L"L  %d, %d\r\nR  %d, %d", left.x, left.y, right.x, right.y);
    putLabel(h, IDC_STICK_VALUES, text);
    const auto buttons = L"Геймпад: " + pressedNames(state.physicalButtons) +
        L"\r\nС экрана: " + pressedNames(state.manualButtons);
    putLabel(h, IDC_STICK_BUTTONS, buttons.c_str());
    const auto reset = GetDlgItem(GetParent(h), IDC_STICK_RESET);
    const bool canReset = pad.bridge->active && (pad.sent.active() || state.manualStickActive[0] || state.manualStickActive[1]);
    if ((IsWindowEnabled(reset) != FALSE) != canReset) EnableWindow(reset, canReset);
}

void publish(HWND h) {
    const auto state = inputState();
    const auto output = controllerOutput(state);
    if (output.values != pad.sent.values) {
        pad.bridge->setManualController(output);
        pad.sent = output;
    }
    updateReadout(h, displayedState(state));
    InvalidateRect(h, nullptr, FALSE);
}

void clearPointer(HWND h) {
    if (pad.leftSource < 0 && pad.rightSource < 0) return;
    pad.leftSource = pad.rightSource = -1;
    pad.locked = false;
    pad.drag = {};
    publish(h);
}

void releasePointerIfIdle(HWND h) {
    if (pad.leftSource < 0 && pad.rightSource < 0 && GetCapture() == h) ReleaseCapture();
}

void resetPad(HWND h) {
    pad.leftSource = pad.rightSource = -1;
    pad.locked = false;
    pad.drag = {};
    pad.fixed[0] = pad.fixed[1] = {};
    publish(h);
    releasePointerIfIdle(h);
}

void paintPad(HWND h, HDC dc) { Ui::drawGamepadState(dc, bounds(h), displayedState(inputState())); }

LRESULT CALLBACK padProc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    const POINT pointer{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (msg) {
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        if (!pad.bridge->active || !IsWindowEnabled(h) ||
            static_cast<ULONG_PTR>(GetMessageExtraInfo()) == boundInputMarker) return 0;
        if (msg == WM_RBUTTONDOWN && isStick(pad.leftSource)) {
            pad.fixed[pad.leftSource - 16] = pad.drag;
            pad.locked = true;
            publish(h);
            return 0;
        }
        const auto area = bounds(h);
        const int source = Ui::bindingDiagramHit(area, pointer);
        if (source < 0) return 0;
        SetFocus(h);
        SetCapture(h);
        if (GetCapture() != h) return 0;
        if (msg == WM_RBUTTONDOWN) pad.rightSource = source;
        else {
            pad.leftSource = source;
            pad.locked = false;
            if (isStick(source)) {
                pad.fixed[source - 16] = {};
                pad.drag = Ui::bindingStickPosition(area, static_cast<unsigned>(source), pointer);
            }
        }
        publish(h);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (!pad.locked && isStick(pad.leftSource) && (w & MK_LBUTTON)) {
            const auto position = Ui::bindingStickPosition(bounds(h), static_cast<unsigned>(pad.leftSource), pointer);
            if (!(position == pad.drag)) {
                pad.drag = position;
                publish(h);
            }
        }
        return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        if (static_cast<ULONG_PTR>(GetMessageExtraInfo()) == boundInputMarker) return 0;
        auto& source = msg == WM_LBUTTONUP ? pad.leftSource : pad.rightSource;
        if (source >= 0) {
            source = -1;
            if (msg == WM_LBUTTONUP) { pad.drag = {}; pad.locked = false; }
            publish(h);
        }
        releasePointerIfIdle(h);
        return 0;
    }
    case WM_CAPTURECHANGED:
        clearPointer(h);
        return 0;
    case WM_CANCELMODE: case WM_KILLFOCUS:
        if (msg == WM_CANCELMODE) resetPad(h);
        else {
            clearPointer(h);
            releasePointerIfIdle(h);
        }
        return 0;
    case WM_ENABLE:
        if (!w) resetPad(h);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && pad.bridge->active) {
            POINT position{};
            GetCursorPos(&position);
            ScreenToClient(h, &position);
            if (Ui::bindingDiagramHit(bounds(h), position) >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(h, &paint);
        paintPad(h, dc);
        EndPaint(h, &paint);
        return 0;
    }
    case WM_PRINTCLIENT: paintPad(h, reinterpret_cast<HDC>(w)); return 0;
    case WM_ERASEBKGND: return TRUE;
    case WM_NCDESTROY: RemoveWindowSubclass(h, padProc, id); break;
    }
    return DefSubclassProc(h, msg, w, l);
}
}

void initStickPad(HWND h, Bridge& bridge) {
    pad = {};
    pad.bridge = &bridge;
    SetWindowSubclass(h, padProc, 1, 0);
}

void refreshStickPad(HWND h, const std::optional<ControllerState>& physical, bool connected) {
    if (pad.physical == physical && pad.connected == connected) return;
    pad.physical = physical;
    pad.physicalHeld = physical ? physical->activeInputs(pad.physicalHeld) : 0;
    pad.connected = connected;
    publish(h);
}
