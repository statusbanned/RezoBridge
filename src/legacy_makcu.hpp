#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace LegacyMakcu {
constexpr unsigned initialBaud = 115200;
constexpr unsigned fastBaud = 4000000;
constexpr std::string_view presetVersion = "kmbox:\t15.0.0 Jun 30 2026 13:25:00";
enum class VersionSuffix { Prompt, CrLf, None };
enum class ActionType { Move, ControllerState, Version, ReadBaud, SetBaud };
enum class BaudProtocol { Text, Aio4, Aio5, V2 };
struct Action {
    ActionType type;
    BaudProtocol protocol = BaudProtocol::Text;
    unsigned baud = 0;
    std::string movement;
};

class Parser {
    enum class State { Text, Magic, LegacyHeader, V2Header, Payload };
    State state = State::Text;
    std::string line;
    bool discardLine = false, skipLf = false;
    unsigned headerBytes = 0, size = 0, remaining = 0, opcode = 0;
    unsigned payload = 0, payloadBytes = 0;
    bool v2 = false, shortAio = false;
    bool mouseMode;
    void finishLine(std::vector<Action>& out);
    void finishFrame(std::vector<Action>& out);
public:
    explicit Parser(bool mouseMode = false) : mouseMode(mouseMode) {}
    void append(std::string_view bytes, std::vector<Action>& out);
};

unsigned validBaud(unsigned baud);
std::string versionReply(std::string_view text, VersionSuffix suffix);
std::string decodeCustomVersion(std::string_view text);
std::string manualHexFrame(std::string_view text);
std::string physicalBaudFrame(unsigned baud, BaudProtocol protocol);
std::string baudQueryReply(unsigned baud, BaudProtocol protocol);
std::string v2SetReply(bool succeeded);
}
