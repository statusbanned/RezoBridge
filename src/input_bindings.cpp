#include "input_bindings.hpp"

namespace {
constexpr unsigned extendedKey = 0x100;
struct MouseButton {
    unsigned key;
    DWORD down, up, data;
    const wchar_t* name;
    const wchar_t* shortName;
};
constexpr MouseButton mouseButtons[]{
    {VK_LBUTTON, MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0, L"Мышь · левая", L"ЛКМ"},
    {VK_RBUTTON, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0, L"Мышь · правая", L"ПКМ"},
    {VK_MBUTTON, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0, L"Мышь · средняя", L"СКМ"},
    {VK_XBUTTON1, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1, L"Мышь · боковая 1", L"Мышь 4"},
    {VK_XBUTTON2, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2, L"Мышь · боковая 2", L"Мышь 5"},
};

const MouseButton* mouseButton(unsigned target) {
    for (const auto& button : mouseButtons)
        if (button.key == target) return &button;
    return nullptr;
}
}

bool isBindingTarget(unsigned target) {
    const auto key = target & 0xff;
    return mouseButton(target) || (target < 512 && key >= VK_BACK && key < 0xff && key != VK_PACKET);
}

unsigned capturedKeyboardTarget(WPARAM key, LPARAM details) {
    const bool extended = (details & (1L << 24)) != 0;
    if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU) {
        const auto scan = ((static_cast<UINT>(details) >> 16) & 0xff) | (extended ? 0xE000u : 0);
        const auto specific = MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX);
        if (specific) key = specific;
    }
    const auto target = static_cast<unsigned>(key) | (extended ? extendedKey : 0);
    return isBindingTarget(target) ? target : 0;
}

std::wstring bindingTargetName(unsigned target, bool compact) {
    if (!target) return L"—";
    if (const auto* button = mouseButton(target)) return compact ? button->shortName : button->name;
    const auto key = target & 0xff;
    const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX) & 0xff;
    wchar_t name[64]{};
    if (GetKeyNameTextW((scan << 16) | ((target & extendedKey) << 16), name, _countof(name)))
        return (compact ? L"" : L"Клавиша · ") + std::wstring(name);
    return (compact ? L"VK " : L"Клавиша ") + std::to_wstring(key);
}

bool sendBoundInput(unsigned target, bool down) {
    INPUT input{};
    if (const auto* button = mouseButton(target)) {
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = down ? button->down : button->up;
        input.mi.mouseData = button->data;
        input.mi.dwExtraInfo = boundInputMarker;
    } else {
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = static_cast<WORD>(target & 0xff);
        input.ki.dwExtraInfo = boundInputMarker;
        if (target & extendedKey) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (!down) input.ki.dwFlags |= KEYEVENTF_KEYUP;
    }
    return SendInput(1, &input, sizeof(input)) == 1;
}

void InputBindings::set(unsigned source, unsigned value) {
    if (source >= targets.size() || !(allowedSources & (uint64_t{1} << source))) return;
    const uint64_t bit = uint64_t{1} << source;
    targets[source] = isBindingTarget(value) ? value : 0;
    if (targets[source]) mapped |= bit;
    else mapped &= ~bit;
    suppressed |= held & bit;
}

bool InputBindings::update(const std::optional<ControllerState>& state) {
    return updateButtons(state ? std::optional<uint64_t>{state->activeInputs(held)} : std::nullopt);
}

bool InputBindings::updateButtons(const std::optional<uint64_t>& buttons) {
    const auto next = buttons.value_or(0);
    // After reconnecting or assigning a bind, wait for a fresh press.
    suppressed = haveSnapshot ? suppressed & next : next;
    held = next;
    haveSnapshot = buttons.has_value();
    const uint64_t active = held & mapped & ~suppressed;
    std::bitset<targetCount> desired;
    for (unsigned source = 0; source < targets.size(); ++source)
        if (active & (uint64_t{1} << source)) desired.set(targets[source]);
    if (desired == sent) return true;
    // A shared key stays down until the last source mapped to it is released.
    for (size_t target = 1; target < targetCount; ++target)
        if (sent[target] && !desired[target] && send(static_cast<unsigned>(target), false)) sent.reset(target);
    for (size_t target = 1; target < targetCount; ++target)
        if (desired[target] && !sent[target] && send(static_cast<unsigned>(target), true)) sent.set(target);
    return desired == sent;
}
