#pragma once
#include "move_rewriter.hpp"
#include <windows.h>
#include <cstddef>

namespace Ui {
struct BindingCallout {
    unsigned source;
    POINT anchor;
    bool assigned;
};
struct GamepadView {
    uint64_t physicalButtons = 0, manualButtons = 0;
    StickPosition physicalSticks[2]{}, manualSticks[2]{};
    bool manualStickActive[2]{};
};

void drawBindingDiagram(HDC target, const RECT& bounds, unsigned selected,
                        const BindingCallout* callouts, std::size_t count);
void drawGamepadState(HDC target, const RECT& bounds, const GamepadView& state);
int bindingDiagramHit(const RECT& bounds, POINT point);
StickPosition bindingStickPosition(const RECT& bounds, unsigned source, POINT point);
void drawMouseDiagram(HDC target, const RECT& bounds, unsigned active, int selected, bool pad);
int mouseDiagramHit(const RECT& bounds, POINT point);
void releaseMouseImage();
}
