#include "legacy_makcu.hpp"
#include <charconv>

namespace LegacyMakcu {
namespace {
bool printable(unsigned byte) { return byte >= 32 && byte <= 126; }

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(" \t") - first + 1);
}

void appendLe32(std::string& out, uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) out += static_cast<char>((value >> shift) & 0xff);
}
}

unsigned validBaud(unsigned baud) {
    if (baud == 0 || baud == initialBaud) return initialBaud;
    return baud == fastBaud ? fastBaud : 0;
}

void Parser::finishLine(std::vector<Action>& out) {
    const auto text = trim(line);
    if (!discardLine) {
        if (text == "km.version()") out.push_back({ActionType::Version, BaudProtocol::Text, 0, {}});
        else if (text.substr(0, 8) == "km.baud(" && text.back() == ')') {
            const auto arg = trim(text.substr(8, text.size() - 9));
            if (arg.empty()) out.push_back({ActionType::ReadBaud, BaudProtocol::Text, 0, {}});
            else {
                unsigned rate = 0;
                const auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), rate);
                if (parsed.ec == std::errc{} && parsed.ptr == arg.data() + arg.size())
                    if (const auto baud = validBaud(rate)) out.push_back({ActionType::SetBaud, BaudProtocol::Text, baud, {}});
            }
        } else if (!mouseMode && text.substr(0, 20) == "km.controller_state(") {
            out.push_back({ActionType::ControllerState, BaudProtocol::Text, 0, std::string(text)});
        } else if ((mouseMode && !text.empty()) || text.substr(0, 8) == "km.move(" ||
                   text.substr(0, 12) == "km.move_now(") {
            out.push_back({ActionType::Move, BaudProtocol::Text, 0, std::string(text)});
        }
    }
    line.clear();
    discardLine = false;
}

void Parser::finishFrame(std::vector<Action>& out) {
    if (v2 && opcode == 0xb1) {
        if (size == 0) out.push_back({ActionType::ReadBaud, BaudProtocol::V2, 0, {}});
        else out.push_back({ActionType::SetBaud, BaudProtocol::V2, size == 4 ? validBaud(payload) : 0, {}});
    } else if (!v2 && opcode == 0xa5 && (size == 4 || size == 5)) {
        if (const auto baud = validBaud(payload))
            out.push_back({ActionType::SetBaud, shortAio ? BaudProtocol::Aio4 : BaudProtocol::Aio5, baud, {}});
    } else if (mouseMode && !v2 && size == 4 && (opcode == 0x18 || opcode == 0x67)) {
        const auto axis = [](unsigned word) {
            const int value = static_cast<int>(word & 0xffff);
            return value < 32768 ? value : value - 65536;
        };
        auto movement = "km.move(" + std::to_string(axis(payload)) + "," + std::to_string(axis(payload >> 16)) + ")";
        out.push_back({ActionType::Move, BaudProtocol::Text, 0, std::move(movement)});
    }
    state = State::Text;
}

void Parser::append(std::string_view bytes, std::vector<Action>& out) {
    for (const unsigned char byte : bytes) {
        switch (state) {
        case State::Text:
            if (skipLf) { skipLf = false; if (byte == '\n') break; }
            if (byte == '\r' || byte == '\n') {
                finishLine(out);
                skipLf = byte == '\r';
            } else if (line.empty() && !discardLine && (byte == 0xde || byte == 0x50)) {
                state = byte == 0xde ? State::Magic : State::V2Header;
                headerBytes = size = opcode = 0;
                payload = payloadBytes = 0;
                shortAio = false;
                v2 = byte == 0x50;
            } else if (byte != '\t' && !printable(byte)) discardLine = true;
            else if (line.size() == 256) discardLine = true;
            else if (!discardLine) line += static_cast<char>(byte);
            break;
        case State::Magic:
            if (byte == 0xad) state = State::LegacyHeader;
            else if (byte != 0xde) {
                state = State::Text;
                discardLine = byte != '\r' && byte != '\n';
                skipLf = byte == '\r';
            }
            break;
        case State::LegacyHeader:
        case State::V2Header:
            if ((v2 && headerBytes == 0) || (!v2 && headerBytes == 2)) opcode = byte;
            else size |= static_cast<unsigned>(byte) << (8 * (v2 ? headerBytes - 1 : headerBytes));
            if (++headerBytes == 3) {
                // A rejected ASCII line beginning with P must not consume subsequent commands as a binary payload.
                const unsigned first = size & 0xff, second = size >> 8;
                if (v2 && opcode != 0xb1 && printable(second) &&
                    (printable(first) || first == '\r' || first == '\n')) {
                    state = State::Text;
                    const bool ended = opcode == '\r' || opcode == '\n' || first == '\r' || first == '\n';
                    discardLine = !ended;
                    if (ended) {
                        if (printable(first)) line += static_cast<char>(first);
                        line += static_cast<char>(second);
                    }
                    break;
                }
                remaining = size;
                if (!v2 && opcode == 0xa5 && (size == 4 || size == 5)) {
                    shortAio = size == 4;
                    remaining = 4;
                }
                if (remaining) state = State::Payload;
                else finishFrame(out);
            }
            break;
        case State::Payload:
            if (payloadBytes < 4) payload |= static_cast<unsigned>(byte) << (8 * payloadBytes++);
            if (--remaining == 0) finishFrame(out);
            break;
        }
    }
}

std::string versionReply(std::string_view text, VersionSuffix suffix) {
    std::string reply(text);
    if (suffix != VersionSuffix::None) reply += "\r\n";
    if (suffix == VersionSuffix::Prompt) reply += ">>>";
    return reply;
}

std::string decodeCustomVersion(std::string_view text) {
    std::string result;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            const auto next = text[i + 1];
            switch (next) {
            case 'r': result += '\r'; ++i; continue;
            case 'n': result += '\n'; ++i; continue;
            case 't': result += '\t'; ++i; continue;
            case '\\': result += '\\'; ++i; continue;
            }
        }
        result += text[i];
    }
    return result;
}

std::string manualHexFrame(std::string_view text) {
    std::string binary;
    int high = -1;
    for (const char c : text) {
        if (c == ' ' || c == '\t') continue;
        int value = -1;
        if (c >= '0' && c <= '9') value = c - '0';
        else if (c >= 'A' && c <= 'F') value = c - 'A' + 10;
        else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
        else return {};
        if (high < 0) high = value;
        else {
            binary += static_cast<char>(16 * high + value);
            high = -1;
        }
    }
    if (high >= 0) return {};
    if (binary.size() == 9 && binary.compare(0, 2, "\xde\xad", 2) == 0) return binary;
    if ((binary.size() == 4 || binary.size() == 8) && binary.compare(0, 2, "\x50\xb1", 2) == 0) return binary;
    return {};
}

std::string physicalBaudFrame(unsigned baud, BaudProtocol protocol) {
    std::string out{"\xde\xad", 2};
    out += protocol == BaudProtocol::Aio4 ? '\x04' : '\x05';
    out += '\0';
    out += '\xa5';
    appendLe32(out, baud);
    return out;
}

std::string baudQueryReply(unsigned baud, BaudProtocol protocol) {
    if (protocol == BaudProtocol::V2) {
        std::string out{"\x50\xb1\x04\0", 4};
        appendLe32(out, baud);
        return out;
    }
    return "km.baud(" + std::to_string(baud) + ")\r\n>>>";
}

std::string v2SetReply(bool succeeded) {
    std::string out{"\x50\xb1\x01\0", 4};
    out += succeeded ? '\0' : '\x01';
    return out;
}
}
