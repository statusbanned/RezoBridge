#pragma once
#include "bridge.hpp"
#include <bitset>

bool sendBoundInput(unsigned target, bool down);
unsigned capturedKeyboardTarget(WPARAM key, LPARAM details);
bool isBindingTarget(unsigned target);
std::wstring bindingTargetName(unsigned target, bool compact = false);
constexpr ULONG_PTR boundInputMarker = 0x52657A6Fu;

class InputBindings {
    using Send = bool (*)(unsigned, bool);
    static constexpr size_t targetCount = 512;
    std::array<unsigned, ControllerState::inputCount> targets{};
    std::bitset<targetCount> sent;
    uint64_t mapped = 0, held = 0, suppressed = 0;
    bool haveSnapshot = false;
    Send send;
    uint64_t allowedSources;

public:
    explicit InputBindings(Send callback = sendBoundInput, uint64_t allowed = ControllerState::resettableInputs)
        : send(callback), allowedSources(allowed) {}
    unsigned target(unsigned source) const { return targets[source]; }
    bool outputHeld(unsigned target) const { return target < targetCount && sent[target]; }
    bool hasMappings() const { return mapped != 0; }
    void set(unsigned source, unsigned target);
    bool update(const std::optional<ControllerState>& state);
    bool updateButtons(const std::optional<uint64_t>& buttons);
};
