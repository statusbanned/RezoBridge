#include "bridge.hpp"
#include <algorithm>

namespace {
using Bytes = std::vector<BYTE>;
constexpr BYTE infoOpcode = 0x09, managementOpcode = 0x3E, settingsRecord = 0x1D;
constexpr BYTE controllerSection = 1, additiveBit = 4;
constexpr size_t imageSize = 400, behaviorOffset = 397, chunkSize = 96;
enum Operation : BYTE { Info, Read, Begin, Write, Apply, Save, Abort };

DWORD readLE(const Bytes& bytes, size_t start, unsigned count) {
    DWORD value = 0;
    for (unsigned i = 0; i < count; ++i) value |= DWORD(bytes[start + i]) << (8 * i);
    return value;
}

void appendLE(Bytes& bytes, DWORD value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<BYTE>(value >> (8 * i)));
}

Bytes exchange(HANDLE port, BYTE opcode, const Bytes& payload, DWORD timeout = 2000) {
    Bytes wire{0xDE, 0xAD};
    appendLE(wire, static_cast<DWORD>(payload.size()), 2);
    wire.push_back(opcode);
    wire.insert(wire.end(), payload.begin(), payload.end());
    if (!PurgeComm(port, PURGE_RXCLEAR)) throw Failure{systemMessage(GetLastError())};
    DWORD written{};
    if (!WriteFile(port, wire.data(), static_cast<DWORD>(wire.size()), &written, nullptr))
        throw Failure{systemMessage(GetLastError())};
    if (written != wire.size()) throw Failure{L"Команда MAKCU отправлена не полностью."};

    const auto deadline = GetTickCount64() + timeout;
    Bytes received;
    while (GetTickCount64() < deadline) {
        BYTE chunk[128];
        DWORD count{};
        if (!ReadFile(port, chunk, sizeof(chunk), &count, nullptr))
            throw Failure{systemMessage(GetLastError())};
        received.insert(received.end(), chunk, chunk + count);
        constexpr BYTE sync[]{0xDE, 0xAD};
        while (received.size() >= 5) {
            auto header = std::search(received.begin(), received.end(), std::begin(sync), std::end(sync));
            if (header == received.end()) {
                received.erase(received.begin(), received.end() - 1);
                break;
            }
            received.erase(received.begin(), header);
            if (received.size() < 5) break;
            auto length = readLE(received, 2, 2);
            if (length > 512) { received.erase(received.begin()); continue; }
            if (received.size() < 5 + length) break;
            auto end = received.begin() + 5 + length;
            if (received[4] == opcode) return Bytes(received.begin() + 5, end);
            received.erase(received.begin(), end);
        }
    }
    return {};
}

Bytes settings(HANDLE port, Operation op, const Bytes& data = {}) {
    Bytes request{settingsRecord, op};
    request.insert(request.end(), data.begin(), data.end());
    auto reply = exchange(port, managementOpcode, request);
    if (reply.size() < 3 || reply[0] != settingsRecord || reply[1] != op)
        throw Failure{L"MAKCU не подтвердил запрос настроек."};
    if (reply[2] != 0 && !(op == Save && reply[2] == 1))
        throw Failure{L"MAKCU отклонил запрос настроек. Код: " + std::to_wstring(reply[2]) + L"."};
    return reply;
}

struct SettingsInfo { DWORD revision; BYTE saveState; };
SettingsInfo readInfo(HANDLE port) {
    auto reply = settings(port, Info);
    if (reply.size() != 14 || reply[3] != 1 || !(reply[4] & controllerSection) ||
        readLE(reply, 12, 2) != imageSize)
        throw Failure{L"Эта прошивка не предоставляет настройки стика."};
    return {readLE(reply, 8, 4), reply[6]};
}

Bytes readImageChunk(HANDLE port, DWORD revision, size_t offset, size_t count) {
    Bytes request;
    appendLE(request, revision, 4);
    appendLE(request, static_cast<DWORD>(offset), 2);
    request.push_back(static_cast<BYTE>(count));
    auto reply = settings(port, Read, request);
    if (reply.size() != 9 + count || readLE(reply, 3, 4) != revision || readLE(reply, 7, 2) != offset)
        throw Failure{L"Настройки MAKCU изменились во время чтения. Считайте их ещё раз."};
    return Bytes(reply.begin() + 9, reply.end());
}

Bytes selection(DWORD revision) {
    Bytes bytes;
    appendLE(bytes, revision, 4);
    bytes.push_back(controllerSection);
    return bytes;
}

void writeImage(HANDLE port, DWORD revision, const Bytes& image) {
    auto begin = settings(port, Begin, selection(revision));
    if (begin.size() != 7) throw Failure{L"MAKCU вернул неверный токен записи."};
    Bytes token(begin.begin() + 3, begin.end());
    try {
        for (size_t offset = 0; offset < image.size(); offset += chunkSize) {
            const auto count = (std::min)(chunkSize, image.size() - offset);
            Bytes request = token;
            appendLE(request, static_cast<DWORD>(offset), 2);
            request.insert(request.end(), image.begin() + offset, image.begin() + offset + count);
            auto reply = settings(port, Write, request);
            if (reply.size() != 5 || readLE(reply, 3, 2) != offset + count)
                throw Failure{L"MAKCU не подтвердил запись блока настроек."};
        }
        settings(port, Apply, token);
    } catch (...) {
        try { settings(port, Abort, token); } catch (const Failure&) {}
        throw;
    }
}
}

bool stickAdditiveMode(const std::wstring& name, DWORD baud, std::optional<bool> wanted) {
    Handle port;
    DWORD version = 0;
    DWORD lastBaud = 0;
    for (DWORD rate : {baud, 4000000uL, 115200uL}) {
        if (rate == lastBaud || (lastBaud && rate == baud)) continue;
        port.close();
        openSerialPort(port, name, rate, false);
        lastBaud = rate;
        auto info = exchange(port.value, infoOpcode, {1}, 650);
        constexpr BYTE magic[]{'M', 'A', 'K', 'C', 'U'};
        if (info.size() >= 20 && std::equal(std::begin(magic), std::end(magic), info.begin())) {
            version = readLE(info, 8, 4);
            break;
        }
    }
    if (!version) throw Failure{L"Устройство не ответило на запрос управления MAKCU."};
    // The Toolkit enables editing on this firmware family.
    if (version < 4094 || version >= 4500)
        throw Failure{L"Эта версия прошивки не поддерживает переключение Stick additive mode."};

    const auto info = readInfo(port.value);
    const auto state = [&](DWORD revision) {
        return (readImageChunk(port.value, revision, behaviorOffset, 1)[0] & additiveBit) != 0;
    };
    const bool current = state(info.revision);
    if (!wanted || *wanted == current) return current;

    Bytes image;
    for (size_t offset = 0; offset < imageSize; offset += chunkSize) {
        auto part = readImageChunk(port.value, info.revision, offset, (std::min)(chunkSize, imageSize - offset));
        image.insert(image.end(), part.begin(), part.end());
    }
    image[behaviorOffset] = static_cast<BYTE>((image[behaviorOffset] & ~additiveBit) | (*wanted ? additiveBit : 0));
    writeImage(port.value, info.revision, image);
    auto applied = readInfo(port.value);
    if (state(applied.revision) != *wanted) throw Failure{L"MAKCU не подтвердил новое состояние переключателя."};
    settings(port.value, Save, selection(applied.revision));
    const auto deadline = GetTickCount64() + 15000;
    while (GetTickCount64() < deadline) {
        const auto saved = readInfo(port.value);
        if (saved.saveState == 0) {
            if (state(saved.revision) == *wanted) return *wanted;
            throw Failure{L"После записи MAKCU вернул другое состояние переключателя."};
        }
        if (saved.saveState != 1) break;
        Sleep(40);
    }
    throw Failure{L"Режим применён, но MAKCU не подтвердил запись в память."};
}
