#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

struct ControllerOutput {
    static constexpr unsigned noBinding = 255;
    std::array<int64_t, 8> values{};

    bool moving() const { return values[4] || values[5] || values[6] || values[7]; }
    bool active() const { return moving() || values[0] || values[1] || values[2] || values[3]; }
    bool sameButtons(const ControllerOutput& other) const {
        return std::equal(values.begin(), values.begin() + 4, other.values.begin());
    }

    ControllerOutput withManual(const ControllerOutput& manual) const {
        auto result = *this;
        result.values[0] |= manual.values[0];
        result.values[1] |= manual.values[1];
        for (size_t i : {2u, 3u}) result.values[i] = (std::max)(values[i], manual.values[i]);
        for (size_t i : {4u, 6u}) {
            if (!manual.values[i] && !manual.values[i + 1]) continue;
            result.values[i] = manual.values[i];
            result.values[i + 1] = manual.values[i + 1];
        }
        return result;
    }

    ControllerOutput withButton(unsigned binding) const {
        auto result = *this;
        if (binding < 10 || binding == 16 || binding == 17) result.values[0] |= int64_t{1} << binding;
        if (binding == 10 || binding == 11) result.values[binding - 8] = 1023;
        return result;
    }

    void appendText(std::string& out, std::string_view ending = "\r\n") const {
        out += "km.controller_state(";
        for (size_t i = 0; i < values.size(); ++i) {
            if (i) out += ',';
            out += std::to_string(values[i]);
        }
        out += ')';
        out += ending;
    }

    static ControllerOutput fromBinary(const std::array<unsigned char, 20>& bytes) {
        ControllerOutput result;
        size_t offset = 0;
        for (size_t i = 0; i < result.values.size(); ++i) {
            uint32_t value = 0;
            const unsigned width = i < 2 ? 4 : 2;
            for (unsigned j = 0; j < width; ++j) value |= uint32_t{bytes[offset++]} << (8 * j);
            result.values[i] = i >= 4 && value >= 0x8000
                ? static_cast<int64_t>(value) - 0x10000 : value;
        }
        return result;
    }

    void appendBinary(std::string& out) const {
        for (size_t i = 0; i < values.size(); ++i) {
            const auto bits = static_cast<uint32_t>(values[i]);
            const unsigned width = i < 2 ? 4 : 2;
            for (unsigned byte = 0; byte < width; ++byte)
                out += static_cast<char>((bits >> (byte * 8)) & 0xff);
        }
    }
};
