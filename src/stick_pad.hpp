#pragma once
#include "bridge.hpp"

void initStickPad(HWND h, Bridge& bridge);
void refreshStickPad(HWND h, const std::optional<ControllerState>& physical, bool connected);
