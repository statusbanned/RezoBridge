#pragma once
#include "controller_output.hpp"
#include "motion_cadence.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>
#include <optional>

struct StickPosition {
    int x, y;
    bool operator==(const StickPosition& other) const { return x == other.x && y == other.y; }
    static constexpr int limit = 32750;
    static constexpr int physicalLimit = 32767;
    static StickPosition withinRadius(int64_t x, int64_t y, int maxRadius) {
        const auto fx = static_cast<float>(x), fy = static_cast<float>(y);
        const auto radius = std::sqrt(fx * fx + fy * fy);
        if (radius <= maxRadius) return {static_cast<int>(x), static_cast<int>(y)};

        const auto factor = static_cast<float>(maxRadius) / radius;
        return {static_cast<int>(fx * factor), static_cast<int>(fy * factor)};
    }
    static StickPosition restricted(int64_t x, int64_t y, unsigned percent) {
        const int radius = percent ? physicalLimit * static_cast<int>(percent) / 100 : physicalLimit;
        return withinRadius(x, y, radius);
    }

    static StickPosition fromMove(int x, int y, int scale) {
        const auto axis = [scale](int value) {
            return std::clamp(std::clamp(value, -250, 250) * scale, -physicalLimit, physicalLimit);
        };
        return {axis(x), axis(y)};
    }
};

struct MouseMotion {
    std::string command = "km.move";
    int limit = 0;

    static bool validCommand(std::string_view name) {
        constexpr std::string_view letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_";
        return !name.empty() && name.size() <= 64 && letters.find(name.front()) != std::string_view::npos &&
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789.") ==
                std::string_view::npos && name.back() != '.' && name.find("..") == std::string_view::npos;
    }

    void append(int x, int y, std::string& out, std::string_view ending = "\r\n") const {
        if (limit) {
            x = std::clamp(x, -limit, limit);
            y = std::clamp(y, -limit, limit);
        }
        out += command + '(' + std::to_string(x) + ',' + std::to_string(y) + ')';
        out += ending;
    }
};

// The serial port can split a text line or a binary MAK_API frame at any byte.
class MoveRewriter {
    static constexpr std::string_view movePrefix = "km.move(";
    static constexpr std::string_view moveNowPrefix = "km.move_now(";
    std::string candidate;
    std::string stateText;
    bool passthrough = false;
    bool skipLF = false;
    bool discarding = false;
    bool stateTextRejected = false, binaryState = false;
    unsigned headerBytes = 0, payloadLeft = 0;
    static constexpr std::string_view statePrefix = "km.controller_state(";
    static constexpr std::string_view leftPrefix = "km.left(";
    std::array<unsigned char, 20> binaryPayload{};
    ControllerOutput lastOutput;
    ControllerOutput manualOutput;
    bool canRefreshRightStick = false;
    struct RightStickSettings {
        unsigned percent = 0;
        int scale = defaultScale;
    } rightStick, nextRightStick;
    unsigned leftBinding = ControllerOutput::noBinding;
    bool leftHeld = false;
    bool mouseMode;
    MouseMotion mouse;
    std::string mousePrefix;
    bool binaryMouseMove = false;

    static void spaces(std::string_view& text) {
        text.remove_prefix((std::min)(text.find_first_not_of(" \t"), text.size()));
    }

    static bool coordinate(std::string_view& text, int& value) {
        spaces(text);
        if (!text.empty() && text.front() == '+') {
            text.remove_prefix(1);
            if (text.empty() || text.front() == '-') return false;
        }
        auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{}) return false;
        text.remove_prefix(parsed.ptr - text.data());
        spaces(text);
        return true;
    }

    void rememberStateText(char c) {
        if (stateTextRejected) return;
        if (stateText.empty() && (c == ' ' || c == '\t')) return;
        constexpr std::string_view controllerPrefix = "km.controller";
        if ((stateText.size() < controllerPrefix.size() && c != controllerPrefix[stateText.size()]) ||
            stateText.size() == 256) {
            stateTextRejected = true;
            return;
        }
        stateText += c;
    }

    static bool changesController(std::string_view text) {
        spaces(text);
        return text.substr(0, 14) == "km.controller(" ||
            text.substr(0, 20) == "km.controller_clear(";
    }

    static std::optional<ControllerOutput> parseState(std::string_view input) {
        spaces(input);
        if (input.substr(0, statePrefix.size()) != statePrefix) return {};
        input.remove_prefix(statePrefix.size());
        ControllerOutput result;
        for (size_t field = 0; field < result.values.size(); ++field) {
            spaces(input);
            if (input.empty()) return {};
            if (input.front() == '+') input.remove_prefix(1);
            if (input.empty()) return {};
            auto& value = result.values[field];
            const auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
            if (parsed.ec != std::errc{}) return {};
            input.remove_prefix(parsed.ptr - input.data());
            spaces(input);
            if (input.empty() || input.front() != (field == 7 ? ')' : ',')) return {};
            input.remove_prefix(1);
            if (field >= 4 ? (value < -32768 || value > 32767)
                           : (value < 0 || value > (field < 2 ? 0xFFFFFFFFLL : 1023))) return {};
        }
        spaces(input);
        if (!input.empty()) return {};
        return result;
    }

    static std::optional<bool> parseLeft(std::string_view input) {
        spaces(input);
        if (input.substr(0, leftPrefix.size()) != leftPrefix) return {};
        input.remove_prefix(leftPrefix.size());
        spaces(input);
        if (input.empty() || (input.front() != '0' && input.front() != '1')) return {};
        bool push = input.front() == '1';
        input.remove_prefix(1);
        spaces(input);
        if (input.empty() || input.front() != ')') return {};
        input.remove_prefix(1);
        spaces(input);
        return input.empty() ? std::optional<bool>{push} : std::nullopt;
    }

    bool matchesPrefix(std::string_view prefixText, char next) const {
        std::string_view text = candidate;
        spaces(text);
        if (text.empty() && (next == ' ' || next == '\t')) return true;
        return text.size() < prefixText.size()
            ? text == prefixText.substr(0, text.size()) && next == prefixText[text.size()]
            : text.substr(0, prefixText.size()) == prefixText;
    }

    void setPixelMovement(int x, int y) {
        const auto stick = StickPosition::fromMove(x, y, rightStick.scale);
        lastOutput = ControllerOutput{{0, 0, 0, 0, 0, 0, stick.x, stick.y}};
        canRefreshRightStick = true;
    }

    ControllerOutput mappedOutput() const {
        auto output = lastOutput.withManual(manualOutput).withButton(leftHeld ? leftBinding : ControllerOutput::noBinding);
        const auto stick = StickPosition::restricted(output.values[6], output.values[7], rightStick.percent);
        output.values[6] = stick.x;
        output.values[7] = stick.y;
        return output;
    }

    bool needsMapping() const { return leftHeld || manualOutput.active(); }

    void appendMappedState(std::string& out, std::string_view ending = "\r\n") const {
        mappedOutput().appendText(out, ending);
    }

public:
    explicit MoveRewriter(bool mouseMode = false) : mouseMode(mouseMode), mousePrefix("km.move(") {}
    void setMouseMotion(const MouseMotion& settings) {
        if (mouse.command != settings.command) mousePrefix = settings.command + '(';
        mouse = settings;
    }

    unsigned controllerQueries = 0;
    MotionUpdate motion = MotionUpdate::None;

    bool atCommandBoundary() const {
        return candidate.empty() && !passthrough && !headerBytes && !payloadLeft;
    }

    bool hasMappedHold() const { return leftHeld; }
    bool hasManualState() const { return manualOutput.active(); }
    bool hasExternalMotion() const { return lastOutput.moving(); }

    void setRightStickSettings(unsigned percent, int scale, std::string& update) {
        // Keep the same settings across all fragments of a command.
        nextRightStick = {(std::min)(percent, 100u), std::clamp(scale, 0, StickPosition::limit)};
        if (!atCommandBoundary()) return;
        const bool refresh = canRefreshRightStick && rightStick.percent != nextRightStick.percent;
        const auto previous = refresh ? mappedOutput() : ControllerOutput{};
        rightStick = nextRightStick;
        if (refresh) {
            const auto current = mappedOutput();
            if (current.values != previous.values) current.appendText(update);
        }
    }

    void changeLeftBinding(unsigned id, std::string& out) {
        if (id == leftBinding) return;
        if (leftHeld) {
            leftHeld = false;
            appendMappedState(out);
        }
        leftBinding = id;
    }

    void writeManualState(const ControllerOutput& manual, std::string& out) {
        manualOutput = manual;
        canRefreshRightStick = true;
        appendMappedState(out);
    }

    void resetController(std::string& out, bool releaseAll) {
        lastOutput = {};
        if (releaseAll) {
            leftHeld = false;
            manualOutput = {};
        }
        canRefreshRightStick = true;
        appendMappedState(out);
    }

    void writeManualCommand(std::string_view command, std::string& out) {
        const auto length = command.find_last_not_of("\r\n");
        if (length == std::string_view::npos) { out += command; return; }
        const auto body = command.substr(0, length + 1);
        const auto suffix = command.substr(length + 1);
        const auto ending = suffix.empty() ? std::string_view{"\r\n"} : suffix;
        if (mouseMode) {
            if (!rewriteMouse(body, out, suffix)) out += command;
            return;
        }
        int x, y;
        if (parseMove(body, x, y)) {
            setPixelMovement(x, y);
            appendMappedState(out, suffix);
            return;
        }
        if (leftBinding != ControllerOutput::noBinding) {
            if (const auto pressed = parseLeft(body)) {
                if (leftHeld != *pressed) {
                    leftHeld = *pressed;
                    appendMappedState(out, ending);
                }
                return;
            }
        }
        if (const auto state = parseState(body)) {
            lastOutput = *state;
            canRefreshRightStick = true;
            if (needsMapping()) {
                appendMappedState(out, ending);
                return;
            }
            const auto restricted = mappedOutput();
            if (restricted.values != state->values) {
                restricted.appendText(out, suffix);
                return;
            }
        } else if (changesController(body)) {
            canRefreshRightStick = false;
        }
        out += command;
    }

    static bool parseMove(std::string_view args, int& x, int& y, std::string_view custom = {}) {
        spaces(args);
        if (args.substr(0, movePrefix.size()) == movePrefix) args.remove_prefix(movePrefix.size());
        else if (args.substr(0, moveNowPrefix.size()) == moveNowPrefix) args.remove_prefix(moveNowPrefix.size());
        else if (!custom.empty() && args.substr(0, custom.size()) == custom) args.remove_prefix(custom.size());
        else return false;
        if (!coordinate(args, x) || args.empty() || args.front() != ',') return false;
        args.remove_prefix(1);
        if (!coordinate(args, y) || args.empty() || args.front() != ')') return false;
        args.remove_prefix(1);
        spaces(args);
        return args.empty();
    }

    bool rewriteMouse(std::string_view input, std::string& out, std::string_view ending = "\r\n") const {
        int x, y;
        if (!parseMove(input, x, y, mousePrefix)) return false;
        mouse.append(x, y, out, ending);
        return true;
    }

    static constexpr int limit = StickPosition::limit;
    static constexpr int defaultScale = 327;
    void append(std::string_view input, std::string& out, bool discardNewCommands = false) {
        motion = MotionUpdate::None;
        for (char c : input) {
            if (skipLF) {
                skipLF = false;
                if (c == '\n') continue;
            }
            // Once a command has started, keep its forwarding decision until its end.
            if (atCommandBoundary()) {
                discarding = discardNewCommands;
                rightStick = nextRightStick;
            }
            unsigned byte = static_cast<unsigned char>(c);
            if (headerBytes) {
                if (!discarding && !mouseMode) out += c;
                if (mouseMode) binaryPayload[headerBytes] = static_cast<unsigned char>(c);
                switch (headerBytes++) {
                case 1:
                    if (byte != 0xad) {
                        if (mouseMode && !discarding) out.append(reinterpret_cast<const char*>(binaryPayload.data()), 2);
                        headerBytes = 0;
                        passthrough = c != '\r' && c != '\n';
                        if (discarding && c == '\r') skipLF = true;
                    }
                    break;
                case 2: payloadLeft = byte; break;
                case 3: payloadLeft |= byte << 8; break;
                case 4:
                    if (!discarding && byte == (mouseMode ? 0x55u : 0x54u) && payloadLeft == 0) ++controllerQueries;
                    binaryState = !mouseMode && !discarding && byte == 0x40 && payloadLeft == 20;
                    if (!mouseMode && !discarding && (byte == 0x71 || byte == 0x72))
                        canRefreshRightStick = false;
                    binaryMouseMove = mouseMode && !discarding && (byte == 0x18 || byte == 0x67) && payloadLeft == 4;
                    if (mouseMode && !discarding && !binaryMouseMove)
                        out.append(reinterpret_cast<const char*>(binaryPayload.data()), 5);
                    if (byte == 0xa5 && payloadLeft == 5) payloadLeft = 4;
                    headerBytes = 0;
                    break;
                }
                continue;
            }
            if (payloadLeft) {
                if (binaryMouseMove) binaryPayload[4 - payloadLeft] = static_cast<unsigned char>(c);
                else if (binaryState) {
                    binaryPayload[binaryPayload.size() - payloadLeft] = static_cast<unsigned char>(c);
                }
                --payloadLeft;
                if (!discarding && !binaryMouseMove && !binaryState) out += c;
                if (!payloadLeft && binaryMouseMove) {
                    const auto axis = [&](unsigned offset) {
                        int value = binaryPayload[offset] | (binaryPayload[offset + 1] << 8);
                        return value < 32768 ? value : value - 65536;
                    };
                    mouse.append(axis(0), axis(2), out);
                    binaryMouseMove = false;
                }
                if (!payloadLeft && binaryState) {
                    lastOutput = ControllerOutput::fromBinary(binaryPayload);
                    canRefreshRightStick = true;
                    motion = lastOutput.moving() ? MotionUpdate::Moving : MotionUpdate::Neutral;
                    mappedOutput().appendBinary(out);
                }
                continue;
            }
            if (c == '\r' || c == '\n') {
                int x, y;
                const auto mapped = leftBinding == ControllerOutput::noBinding ? std::nullopt : parseLeft(candidate);
                if (mapped) {
                    if (leftHeld != *mapped) {
                        leftHeld = *mapped;
                        appendMappedState(out);
                    }
                    skipLF = c == '\r';
                } else if (discarding) skipLF = c == '\r';
                else if (mouseMode && rewriteMouse(candidate, out)) skipLF = c == '\r';
                else if (!mouseMode && parseMove(candidate, x, y)) {
                    setPixelMovement(x, y);
                    appendMappedState(out);
                    motion = x || y ? MotionUpdate::Moving : MotionUpdate::Neutral;
                    skipLF = c == '\r';
                } else {
                    const auto state = mouseMode || stateTextRejected ? std::nullopt : parseState(stateText);
                    if (state) {
                        lastOutput = *state;
                        canRefreshRightStick = !passthrough;
                        motion = state->moving() ? MotionUpdate::Moving : MotionUpdate::Neutral;
                    } else if (changesController(stateText)) canRefreshRightStick = false;
                    if (state && needsMapping() && !passthrough) {
                        appendMappedState(out);
                        skipLF = c == '\r';
                    } else {
                        const auto restricted = state && !passthrough ? mappedOutput() : ControllerOutput{};
                        if (state && !passthrough && restricted.values != state->values)
                            restricted.appendText(out, {&c, 1});
                        else {
                            out += candidate;
                            out += c;
                        }
                    }
                }
                candidate.clear();
                stateText.clear();
                stateTextRejected = false;
                passthrough = false;
            } else if (passthrough) {
                if (!discarding) out += c;
                rememberStateText(c);
            } else if (candidate.empty() && byte == 0xde) {
                if (mouseMode) binaryPayload[0] = static_cast<unsigned char>(c);
                else if (!discarding) out += c;
                headerBytes = 1;
            } else if (candidate.size() >= 256 || (byte < 32 && c != '\t') || byte > 126 ||
                       !(matchesPrefix(movePrefix, c) || matchesPrefix(moveNowPrefix, c) ||
                         (mouseMode && matchesPrefix(mousePrefix, c)) ||
                         (leftBinding != ControllerOutput::noBinding && matchesPrefix(leftPrefix, c)) ||
                         (!mouseMode && matchesPrefix(statePrefix, c)))) {
                if (!discarding) { out += candidate; out += c; }
                candidate.clear();
                passthrough = true;
                rememberStateText(c);
            } else {
                candidate += c;
                rememberStateText(c);
            }
        }
    }
};
