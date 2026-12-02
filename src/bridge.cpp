#include <winsock2.h>
#include <ws2tcpip.h>
#include "bridge.hpp"
#include "usbip.hpp"
#include "legacy_makcu.hpp"
#include <cstring>
#include <algorithm>

namespace {
constexpr const char* mouseButtons[]{"left", "right", "middle", "side1", "side2"};
constexpr uint32_t netConnect = 0xaf3c2828, netMouseAll = 0xffeead38, netMonitor = 0x27388020;
constexpr size_t netHeaderSize = 16, netMouseSize = 72;

struct NetAddress {
    sockaddr_in address{};
    uint32_t uuid;
    explicit NetAddress(const KmboxNetEndpoint& endpoint) {
        address.sin_family = AF_INET;
        if (InetPtonW(AF_INET, endpoint.ip.c_str(), &address.sin_addr) != 1 || !address.sin_addr.s_addr)
            throw Failure{L"Укажите корректный IPv4-адрес."};
        if (!endpoint.port || endpoint.port > 65535)
            throw Failure{L"UDP-порт должен быть в диапазоне 1–65535."};
        address.sin_port = htons(static_cast<u_short>(endpoint.port));
        if (endpoint.uuid.size() != 8 || endpoint.uuid.find_first_not_of(L"0123456789ABCDEFabcdef") != std::wstring::npos)
            throw Failure{L"UUID должен содержать восемь шестнадцатеричных цифр."};
        uuid = wcstoul(endpoint.uuid.c_str(), nullptr, 16);
    }
};

uint32_t netWord(const BYTE* data) {
    return uint32_t{data[0]} | (uint32_t{data[1]} << 8) |
        (uint32_t{data[2]} << 16) | (uint32_t{data[3]} << 24);
}

void writeNetWord(BYTE* data, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) data[i] = static_cast<BYTE>(value >> (8 * i));
}

void appendMouseCommands(std::string& output, unsigned buttons, unsigned mask, std::string_view separator) {
    for (unsigned i = 0; i < std::size(mouseButtons); ++i) {
        const unsigned bit = 1u << i;
        if (!(mask & bit)) continue;
        output += "km.";
        output += mouseButtons[i];
        output += buttons & bit ? "(1)" : "(0)";
        output += separator;
    }
}
}

void validateKmboxNetEndpoint(const KmboxNetEndpoint& endpoint) { (void)NetAddress(endpoint); }

class KmboxNetServer {
    static constexpr int headerSize = static_cast<int>(netHeaderSize);
    static constexpr int mousePacketSize = static_cast<int>(netMouseSize), encryptedSize = 128;
    static constexpr uint32_t leftCommand = 0x9823ae8d, rightCommand = 0x238d8212;
    static constexpr uint32_t middleCommand = 0x97a3ae8d, wheelCommand = netMouseAll;
    SOCKET socketHandle = INVALID_SOCKET;
    WSAEVENT readEvent = WSA_INVALID_EVENT;
    bool winsockStarted = false;
    uint32_t uuid = 0;
    std::optional<sockaddr_in> client;
    uint32_t lastSequence = 0;
    unsigned lastButtons = 0;

    static uint32_t word(const BYTE* data) {
        return netWord(data);
    }

    static int coordinate(const BYTE* data) {
        const auto bits = word(data);
        return static_cast<int>(bits < 0x80000000u ? int64_t{bits} : int64_t{bits} - 0x100000000LL);
    }

    void decrypt(const BYTE* input, BYTE* output) const {
        // KMBox NET SDK uses six rounds of XXTEA on 32 little-endian words.
        constexpr uint32_t delta = 2654435769u;
        const std::array<uint32_t, 4> key{
            (uuid >> 24) | ((uuid >> 8) & 0xff00u) | ((uuid << 8) & 0xff0000u) | (uuid << 24), 0, 0, 0};
        std::array<uint32_t, encryptedSize / 4> words;
        for (size_t i = 0; i < words.size(); ++i) words[i] = word(input + i * 4);
        uint32_t next = words.front();
        for (uint32_t sum = delta * 6u; sum != 0; sum -= delta) {
            for (size_t i = words.size(); i-- > 0;) {
                const auto previous = words[i ? i - 1 : words.size() - 1];
                const auto mixed = ((previous >> 5) ^ (next << 2)) + ((next >> 3) ^ (previous << 4));
                const auto keyed = (sum ^ next) + (key[(i & 3) ^ ((sum >> 2) & 3)] ^ previous);
                words[i] -= mixed ^ keyed;
                next = words[i];
            }
        }
        for (size_t i = 0; i < words.size(); ++i)
            for (unsigned j = 0; j < 4; ++j) output[i * 4 + j] = static_cast<BYTE>(words[i] >> (8 * j));
    }

public:
    struct Report {
        unsigned buttons = 0;
        bool move = false, reconnect = false;
        int x = 0, y = 0, wheel = 0;
    };
    struct Packet {
        std::array<BYTE, Trace::capacity> bytes;
        std::array<BYTE, headerSize> reply;
        std::string decoded;
        sockaddr_in sender{};
        int size = 0;
    };

    void open(const KmboxNetEndpoint& endpoint) {
        const auto [address, addressUuid] = NetAddress(endpoint);
        uuid = addressUuid;

        WSADATA data{};
        const auto result = WSAStartup(MAKEWORD(2, 2), &data);
        if (result) throw Failure{systemMessage(result)};
        winsockStarted = true;
        socketHandle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (socketHandle == INVALID_SOCKET) throw Failure{systemMessage(WSAGetLastError())};
        const BOOL exclusive = TRUE;
        if (setsockopt(socketHandle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) == SOCKET_ERROR ||
            bind(socketHandle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
            throw Failure{L"KMBox NET: " + endpoint.ip + L":" + std::to_wstring(endpoint.port) +
                L" · " + systemMessage(WSAGetLastError())};
        readEvent = WSACreateEvent();
        if (readEvent == WSA_INVALID_EVENT || WSAEventSelect(socketHandle, readEvent, FD_READ) == SOCKET_ERROR)
            throw Failure{systemMessage(WSAGetLastError())};
    }

    ~KmboxNetServer() {
        if (socketHandle != INVALID_SOCKET) closesocket(socketHandle);
        if (readEvent != WSA_INVALID_EVENT) WSACloseEvent(readEvent);
        if (winsockStarted) WSACleanup();
    }

    HANDLE inputEvent() const { return readEvent; }

    DWORD receive(Packet& packet) {
        WSANETWORKEVENTS events{};
        if (WSAEnumNetworkEvents(socketHandle, readEvent, &events) == SOCKET_ERROR) return WSAGetLastError();
        int addressSize = sizeof(packet.sender);
        packet.size = recvfrom(socketHandle, reinterpret_cast<char*>(packet.bytes.data()),
            static_cast<int>(packet.bytes.size()), 0, reinterpret_cast<sockaddr*>(&packet.sender), &addressSize);
        if (packet.size != SOCKET_ERROR) return ERROR_SUCCESS;
        packet.size = 0;
        const auto error = WSAGetLastError();
        return error == WSAEWOULDBLOCK || error == WSAEMSGSIZE || error == WSAECONNRESET ? ERROR_SUCCESS : error;
    }

    bool decode(Packet& packet, std::optional<Report>& report) {
        const bool fromClient = client && client->sin_addr.s_addr == packet.sender.sin_addr.s_addr &&
            client->sin_port == packet.sender.sin_port;
        const bool encrypted = packet.size == encryptedSize;
        std::array<BYTE, encryptedSize> decrypted;
        const auto* bytes = packet.bytes.data();
        if (encrypted) {
            if (!fromClient) return false;
            decrypt(bytes, decrypted.data());
            bytes = decrypted.data();
        }
        if (packet.size < headerSize || word(bytes) != uuid) return false;
        const auto sequence = word(bytes + 8);
        const auto command = word(bytes + 12);
        if (command == netConnect && packet.size == headerSize) {
            client = packet.sender;
            lastSequence = sequence;
            lastButtons = 0;
            report = Report{};
            report->reconnect = true;
            packet.decoded = "kmNet.init()";
            std::copy_n(bytes, headerSize, packet.reply.begin());
            return true;
        }
        if (!fromClient || (!encrypted && packet.size != mousePacketSize)) return false;

        Report decoded{};
        decoded.buttons = word(bytes + 16) & 0x1f;
        switch (command) {
        case 0xaede7345: // mouse_move
        case 0xaede7346: // mouse_automove
        case 0xa238455a: // mouse_bezier
            decoded.move = true;
            break;
        case wheelCommand: // mouse_wheel and mouse_all
            decoded.wheel = coordinate(bytes + 28);
            decoded.move = coordinate(bytes + 20) != 0 || coordinate(bytes + 24) != 0;
            break;
        case leftCommand:
        case middleCommand:
        case rightCommand:
            break;
        default: return false;
        }
        // A retransmitted or out-of-order datagram must not repeat movement or restore a released button.
        const uint32_t advance = sequence - lastSequence;
        if (advance && advance < 0x80000000u) {
            lastSequence = sequence;
            decoded.x = coordinate(bytes + 20);
            decoded.y = coordinate(bytes + 24);
            report = decoded;
            unsigned changed = lastButtons ^ decoded.buttons;
            if (command == leftCommand) changed |= 1u;
            if (command == middleCommand) changed |= 4u;
            // The SDK uses the right-button opcode for both side buttons.
            if (command == rightCommand && !changed) changed = 2u;
            appendMouseCommands(packet.decoded, decoded.buttons, changed, " ");
            if (decoded.move)
                packet.decoded += "km.move(" + std::to_string(decoded.x) + "," + std::to_string(decoded.y) + ") ";
            if (command == wheelCommand && (decoded.wheel || packet.decoded.empty()))
                packet.decoded += "km.wheel(" + std::to_string(decoded.wheel) + ") ";
            if (!packet.decoded.empty()) packet.decoded.pop_back();
            lastButtons = decoded.buttons;
        }
        std::copy_n(bytes, headerSize, packet.reply.begin());
        return true;
    }

    int acknowledge(const Packet& packet) {
        return sendto(socketHandle, reinterpret_cast<const char*>(packet.reply.data()), headerSize, 0,
            reinterpret_cast<const sockaddr*>(&packet.sender), sizeof(packet.sender));
    }
};

class KmboxNetClient {
    SOCKET command = INVALID_SOCKET, monitor = INVALID_SOCKET;
    WSAEVENT monitorReady = WSA_INVALID_EVENT;
    sockaddr_in remote{};
    bool winsockStarted = false;
    uint32_t uuid = 0, sequence = 0;
    unsigned buttons = 0;
    std::string line;
    bool discardLine = false;
    unsigned frameBytes = 0, frameSize = 0, frameOpcode = 0, payloadLeft = 0;
    unsigned wheelLow = 0;

    DWORD sendPacket(uint32_t opcode, uint32_t parameter, int x = 0, int y = 0, int wheel = 0,
                     bool wait = true, DWORD timeout = 300) {
        std::array<BYTE, netMouseSize> request{};
        const bool mouse = opcode == netMouseAll;
        writeNetWord(request.data(), uuid);
        writeNetWord(request.data() + 4, parameter);
        const auto index = sequence++;
        writeNetWord(request.data() + 8, index);
        writeNetWord(request.data() + 12, opcode);
        if (mouse) {
            writeNetWord(request.data() + 16, buttons);
            writeNetWord(request.data() + 20, static_cast<uint32_t>(x));
            writeNetWord(request.data() + 24, static_cast<uint32_t>(y));
            writeNetWord(request.data() + 28, static_cast<uint32_t>(wheel));
        }
        const auto size = static_cast<int>(mouse ? netMouseSize : netHeaderSize);
        if (send(command, reinterpret_cast<const char*>(request.data()), size, 0) == SOCKET_ERROR)
            return WSAGetLastError();
        if (!wait) return ERROR_SUCCESS;
        const auto deadline = GetTickCount64() + timeout;
        for (auto now = GetTickCount64(); now < deadline; now = GetTickCount64()) {
            const auto left = static_cast<DWORD>(deadline - now);
            if (setsockopt(command, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&left), sizeof(left)) == SOCKET_ERROR)
                return WSAGetLastError();
            std::array<BYTE, Trace::capacity> reply{};
            const auto count = recv(command, reinterpret_cast<char*>(reply.data()), static_cast<int>(reply.size()), 0);
            if (count == SOCKET_ERROR) return WSAGetLastError();
            if (count >= static_cast<int>(netHeaderSize) && netWord(reply.data() + 8) == index &&
                netWord(reply.data() + 12) == opcode) return ERROR_SUCCESS;
        }
        return ERROR_TIMEOUT;
    }

    void closeMonitor() {
        if (monitor != INVALID_SOCKET) closesocket(monitor);
        if (monitorReady != WSA_INVALID_EVENT) WSACloseEvent(monitorReady);
        monitor = INVALID_SOCKET;
        monitorReady = WSA_INVALID_EVENT;
    }

    void openMonitor() {
        monitor = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (monitor == INVALID_SOCKET) return;
        sockaddr_in local{};
        local.sin_family = AF_INET;
        int size = sizeof(local);
        if (getsockname(command, reinterpret_cast<sockaddr*>(&local), &size) == SOCKET_ERROR) {
            closeMonitor();
            return;
        }
        local.sin_port = 0;
        if (bind(monitor, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR ||
            getsockname(monitor, reinterpret_cast<sockaddr*>(&local), &size) == SOCKET_ERROR) {
            closeMonitor();
            return;
        }
        monitorReady = WSACreateEvent();
        if (monitorReady == WSA_INVALID_EVENT || WSAEventSelect(monitor, monitorReady, FD_READ) == SOCKET_ERROR ||
            sendPacket(netMonitor, 0xaa550000u | ntohs(local.sin_port))) closeMonitor();
    }

    DWORD button(unsigned id, int value) {
        if (value < 0 || value > 2) return ERROR_SUCCESS;
        if (value == 1) buttons |= 1u << id;
        else buttons &= ~(1u << id);
        return sendPacket(netMouseAll, 0);
    }

    DWORD writeLine(std::string_view name, std::string_view movement) {
        int x, y;
        if (MoveRewriter::parseMove(name, x, y, movement)) return sendPacket(netMouseAll, 0, x, y);
        const auto open = name.find('(');
        if (open == name.npos || name.back() != ')' || open <= 3 || name.substr(0, 3) != "km.")
            return ERROR_SUCCESS;
        const auto args = name.substr(open + 1, name.size() - open - 2);
        int value;
        const auto parsed = std::from_chars(args.data(), args.data() + args.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != args.data() + args.size()) return ERROR_SUCCESS;
        const auto function = name.substr(3, open - 3);
        if (function == "wheel") return sendPacket(netMouseAll, 0, 0, 0, value);
        for (unsigned i = 0; i < std::size(mouseButtons); ++i)
            if (function == mouseButtons[i]) return button(i, value);
        return ERROR_SUCCESS;
    }

public:
    void open(const KmboxNetEndpoint& endpoint) {
        const NetAddress address(endpoint);
        remote = address.address;
        uuid = address.uuid;
        WSADATA data{};
        if (const auto status = WSAStartup(MAKEWORD(2, 2), &data)) throw Failure{systemMessage(status)};
        winsockStarted = true;
        command = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (command == INVALID_SOCKET ||
            connect(command, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) == SOCKET_ERROR)
            throw Failure{systemMessage(WSAGetLastError())};
        if (const auto status = sendPacket(netConnect, GetTickCount(), 0, 0, 0, true, 700))
            throw Failure{L"Kmbox NET " + endpoint.ip + L":" + std::to_wstring(endpoint.port) +
                L" · не получено подтверждение подключения. " + systemMessage(status)};
        openMonitor();
    }

    ~KmboxNetClient() {
        if (command != INVALID_SOCKET) {
            if (buttons) {
                buttons = 0;
                sendPacket(netMouseAll, 0, 0, 0, 0, false);
            }
            if (monitorReady != WSA_INVALID_EVENT) sendPacket(netMonitor, 0, 0, 0, 0, false);
            closesocket(command);
        }
        closeMonitor();
        if (winsockStarted) WSACleanup();
    }

    HANDLE inputEvent() const { return monitorReady; }

    std::optional<uint64_t> receiveButtons() {
        WSANETWORKEVENTS events{};
        if (WSAEnumNetworkEvents(monitor, monitorReady, &events) == SOCKET_ERROR) return {};
        std::array<BYTE, Trace::capacity> report{};
        sockaddr_in sender{};
        int size = sizeof(sender);
        const int count = recvfrom(monitor, reinterpret_cast<char*>(report.data()),
            static_cast<int>(report.size()), 0, reinterpret_cast<sockaddr*>(&sender), &size);
        if (count < 8 || sender.sin_addr.s_addr != remote.sin_addr.s_addr) return {};
        return report[1] & 0x1fu;
    }

    DWORD write(std::string_view bytes, const std::string& commandName, bool endOfCommand) {
        const auto movement = commandName + '(';
        for (const unsigned char byte : bytes) {
            if (payloadLeft) {
                if (frameOpcode == 0x19 && frameSize == 2) {
                    if (payloadLeft == 2) wheelLow = byte;
                    else {
                        const int wheel = static_cast<int>(wheelLow | (static_cast<unsigned>(byte) << 8));
                        if (const auto err = sendPacket(netMouseAll, 0, 0, 0, wheel < 32768 ? wheel : wheel - 65536))
                            return err;
                    }
                } else if (frameSize == 1 && frameOpcode >= 0x11 && frameOpcode <= 0x15) {
                    if (const auto err = button(frameOpcode - 0x11, byte)) return err;
                }
                --payloadLeft;
            } else if (frameBytes) {
                switch (frameBytes++) {
                case 1: if (byte != 0xad) { frameBytes = 0; discardLine = byte != '\r' && byte != '\n'; } break;
                case 2: frameSize = byte; break;
                case 3: frameSize |= static_cast<unsigned>(byte) << 8; break;
                case 4:
                    frameOpcode = byte;
                    payloadLeft = byte == 0xa5 && frameSize == 5 ? 4 : frameSize;
                    frameBytes = 0;
                    break;
                }
            } else if (byte == '\r' || byte == '\n') {
                if (!discardLine && !line.empty())
                    if (const auto err = writeLine(line, movement)) return err;
                line.clear();
                discardLine = false;
            } else if (!discardLine && line.empty() && byte == 0xde) {
                frameBytes = 1;
            } else if (!discardLine) {
                discardLine = line.size() >= 256 || (byte < 32 && byte != '\t') || byte > 126;
                if (!discardLine) line += static_cast<char>(byte);
            }
        }
        if (!endOfCommand || frameBytes || payloadLeft) return ERROR_SUCCESS;
        const auto err = !discardLine && !line.empty() ? writeLine(line, movement) : ERROR_SUCCESS;
        line.clear();
        discardLine = false;
        return err;
    }
};

Bridge::Bridge() = default;
Bridge::~Bridge() { stop(); }

std::wstring systemMessage(DWORD code) {
    wchar_t text[512]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, text, 512, nullptr);
    std::wstring result(text);
    result.erase(result.find_last_not_of(L" \r\n\t") + 1);
    return result + L" (" + std::to_wstring(code) + L")";
}

void TraceQueue::push(const BYTE* bytes, DWORD n, TracePath path, long long us, unsigned long long offset,
                      bool startsCommand, bool endsCommand, std::string_view decoded) {
    unsigned pos = head.load(std::memory_order_relaxed);
    if (pos - tail.load(std::memory_order_acquire) == slots) {
        omitted.fetch_add(n, std::memory_order_relaxed);
        return;
    }
    auto& r = records[pos % slots];
    r.us = us;
    r.offset = offset;
    r.size = n;
    r.path = path;
    r.startsCommand = startsCommand;
    r.endsCommand = endsCommand;
    std::memcpy(r.bytes.data(), bytes, n);
    r.decodedSize = (std::min)(r.decoded.size(), decoded.size());
    if (r.decodedSize) std::memcpy(r.decoded.data(), decoded.data(), r.decodedSize);
    head.store(pos + 1, std::memory_order_release);
}

bool TraceQueue::pop(Trace& out) {
    unsigned pos = tail.load(std::memory_order_relaxed);
    if (pos == head.load(std::memory_order_acquire)) return false;
    out = records[pos % slots];
    tail.store(pos + 1, std::memory_order_release);
    return true;
}

void TraceQueue::reset() {
    head = 0; tail = 0; omitted = 0;
}

void openSerialPort(Handle& handle, const std::wstring& name, DWORD baud, bool overlapped) {
    handle.value = CreateFileW((L"\\\\.\\" + name).c_str(), GENERIC_READ | GENERIC_WRITE,
        0, nullptr, OPEN_EXISTING, overlapped ? FILE_FLAG_OVERLAPPED : 0, nullptr);
    auto fail = [&] {
        DWORD err = GetLastError();
        throw Failure{name + L" — " + systemMessage(err)};
    };
    if (handle.value == INVALID_HANDLE_VALUE) fail();
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(handle.value, &dcb)) fail();
    dcb.BaudRate = baud;
    dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE; dcb.fParity = FALSE;
    dcb.fInX = dcb.fOutX = dcb.fOutxCtsFlow = dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = dcb.fNull = dcb.fErrorChar = dcb.fAbortOnError = FALSE;
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    if (!SetCommState(handle.value, &dcb)) fail();
    // Return the first available bytes without waiting to fill the buffer.
    COMMTIMEOUTS timeouts{MAXDWORD, MAXDWORD, 25, 0, overlapped ? 0u : 2000u};
    if (!SetCommTimeouts(handle.value, &timeouts)) fail();
}

static DWORD writePort(HANDLE port, const BYTE* bytes, DWORD count,
                      HANDLE cancel, HANDLE event, DWORD& done) {
    OVERLAPPED op{};
    op.hEvent = event;
    ResetEvent(event);
    BOOL ok = WriteFile(port, bytes, count, &done, &op);
    if (ok) return ERROR_SUCCESS;
    DWORD err = GetLastError();
    if (err != ERROR_IO_PENDING) return err;
    HANDLE events[]{cancel, event};
    DWORD signaled = WaitForMultipleObjects(2, events, FALSE, INFINITE);
    if (signaled != WAIT_OBJECT_0 + 1) {
        err = signaled == WAIT_FAILED ? GetLastError() : ERROR_OPERATION_ABORTED;
        CancelIoEx(port, &op);
        GetOverlappedResult(port, &op, &done, TRUE);
        return err;
    }
    return GetOverlappedResult(port, &op, &done, FALSE) ? ERROR_SUCCESS : GetLastError();
}

static DWORD changeSerialBaud(HANDLE port, HANDLE cancel, DWORD baud) {
    const auto deadline = GetTickCount64() + 500;
    for (;;) {
        DWORD errors = 0;
        COMSTAT status{};
        if (!ClearCommError(port, &errors, &status)) return GetLastError();
        if (!status.cbOutQue) break;
        if (GetTickCount64() >= deadline) return ERROR_TIMEOUT;
        if (WaitForSingleObject(cancel, 2) != WAIT_TIMEOUT) return ERROR_OPERATION_ABORTED;
    }
    // The driver queue can be empty while the adapter finishes the short UART frame.
    if (WaitForSingleObject(cancel, 10) != WAIT_TIMEOUT) return ERROR_OPERATION_ABORTED;
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(port, &dcb)) return GetLastError();
    dcb.BaudRate = baud;
    return SetCommState(port, &dcb) ? ERROR_SUCCESS : GetLastError();
}

namespace {
constexpr BYTE controllerOpcode = 0x54;
constexpr std::array<BYTE, 5> snapshotQuery{0xDE, 0xAD, 0, 0, controllerOpcode};
constexpr BYTE mouseButtonsOpcode = 0x55;
constexpr std::array<BYTE, 5> mouseQuery{0xDE, 0xAD, 0, 0, mouseButtonsOpcode};
constexpr ULONGLONG snapshotTimeoutMs = 300;
constexpr auto resetQuietPeriod = std::chrono::milliseconds(10);

uint64_t readLittleEndian(const BYTE* bytes, unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) value |= uint64_t{bytes[i]} << (8 * i);
    return value;
}

// Keep framed replies intact across serial reads. Only 0x54 needs to be inspected.
class DeviceFrames {
    std::array<BYTE, 5> header{};
    unsigned headerSize = 0, remaining = 0;
    std::vector<BYTE> snapshot;
public:
    template<class Snapshot>
    void append(const BYTE* data, size_t size, std::vector<BYTE>& forwarded, bool mouse, Snapshot onSnapshot) {
        if (!size && headerSize && !remaining) {
            forwarded.insert(forwarded.end(), header.begin(), header.begin() + headerSize);
            headerSize = 0;
        }
        for (size_t i = 0; i < size; ++i) {
            const BYTE byte = data[i];
            if (remaining) {
                if (snapshot.empty()) forwarded.push_back(byte);
                else snapshot.push_back(byte);
                if (--remaining == 0 && !snapshot.empty()) {
                    if (!onSnapshot(snapshot.data() + header.size(), snapshot.size() - header.size()))
                        forwarded.insert(forwarded.end(), snapshot.begin(), snapshot.end());
                    snapshot.clear();
                }
                continue;
            }
            if (headerSize == 1 && byte != 0xAD) {
                forwarded.push_back(header[0]);
                headerSize = 0;
            }
            if (!headerSize && byte != 0xDE) { forwarded.push_back(byte); continue; }
            header[headerSize++] = byte;
            if (headerSize != header.size()) continue;
            headerSize = 0;
            remaining = static_cast<unsigned>(readLittleEndian(header.data() + 2, 2));
            if (mouse ? header[4] == mouseButtonsOpcode && remaining == 1
                      : header[4] == controllerOpcode && (remaining == 1 || (remaining >= 20 && remaining <= 256)))
                snapshot.assign(header.begin(), header.end());
            else
                forwarded.insert(forwarded.end(), header.begin(), header.end());
        }
    }
};
}

bool Bridge::enqueueControllerRequests(bool internal, unsigned count) {
    std::lock_guard<std::mutex> lock(controllerMutex);
    const auto now = GetTickCount64();
    while (!controllerRequests.empty() && controllerRequests.front().expires <= now)
        controllerRequests.pop_front();
    if (internal && (!controllerRequests.empty() || now < controllerBlockedUntil)) return false;
    if (controllerRequests.size() + count > 256) {
        controllerRequests.clear();
        controllerBlockedUntil = now + snapshotTimeoutMs;
        return false;
    }
    for (unsigned i = 0; i < count; ++i)
        controllerRequests.push_back({internal, now + snapshotTimeoutMs});
    return true;
}

uint64_t ControllerState::activeInputs(uint64_t previous) const {
    constexpr uint64_t lt = uint64_t{1} << leftTriggerId, rt = uint64_t{1} << rightTriggerId;
    // A trigger must travel 32 units to arm and return to 8 or below to release.
    auto triggerActive = [previous](unsigned value, uint64_t bit) {
        return (previous & bit) ? value > 8 : value >= 32;
    };
    uint64_t result = buttons & digitalInputs;
    if (triggerActive(leftTrigger, lt)) result |= lt;
    if (triggerActive(rightTrigger, rt)) result |= rt;
    return result;
}

std::optional<ControllerState> ControllerState::fromPhysicalFrame(const BYTE* payload, size_t size) {
    std::array<unsigned char, 20> bytes{};
    if (size < bytes.size()) return {};
    std::copy_n(payload, bytes.size(), bytes.begin());
    const auto values = ControllerOutput::fromBinary(bytes).values;
    if (values[2] > 1023 || values[3] > 1023) return {};
    return ControllerState{static_cast<uint64_t>(values[0]) & digitalInputs,
        static_cast<unsigned>(values[2]), static_cast<unsigned>(values[3]),
        {static_cast<int>(values[4]), static_cast<int>(values[5])},
        {static_cast<int>(values[6]), static_cast<int>(values[7])}};
}

bool Bridge::receiveControllerReply(const BYTE* payload, size_t size) {
    std::lock_guard<std::mutex> lock(controllerMutex);
    if (controllerRequests.empty()) return false;
    const bool internal = controllerRequests.front().internal;
    controllerRequests.pop_front();
    if (mouseMode) {
        mouseButtons = size == 1 && payload[0] <= 0x1f ? std::optional<uint64_t>{payload[0]} : std::nullopt;
        controllerReceivedAt = GetTickCount64();
        return internal;
    }
    if (const auto next = ControllerState::fromPhysicalFrame(payload, size)) {
        const auto now = GetTickCount64();
        const uint64_t previous = controllerState && now - controllerReceivedAt <= snapshotTimeoutMs
            ? controllerHeldInputs : 0;
        controllerHeldInputs = next->activeInputs(previous);
        if ((previous & ~controllerHeldInputs & resetInputs) != 0) {
            std::lock_guard<std::mutex> commandLock(commandMutex);
            if (!resetOnIdle.load(std::memory_order_relaxed)) {
                resetStickPending = true;
                stickOutstanding = true;
                SetEvent(commandReady.value);
            }
        }
        controllerState = next;
        controllerReceivedAt = now;
    } else {
        controllerState.reset();
        controllerHeldInputs = 0;
    }
    return internal;
}

void Bridge::pump(unsigned dir) {
    if (dir == 1 && netDevice) {
        const HANDLE events[]{cancel.value, netDevice->inputEvent()};
        while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            if (const auto buttons = netDevice->receiveButtons()) {
                std::lock_guard<std::mutex> lock(controllerMutex);
                mouseButtons = buttons;
            }
        }
        return;
    }
    const bool netInput = kmboxNet && dir == 0;
    const bool usbInput = usbIp && dir == 0;
    const bool oldMode = oldInitialBaud != 0;
    unsigned oldBaud = oldInitialBaud;
    LegacyMakcu::Parser oldClientParser(mouseMode);
    std::vector<LegacyMakcu::Action> oldActions;
    BYTE bytes[Trace::capacity];
    MoveRewriter rewriter(mouseMode);
    std::shared_ptr<const MouseMotion> currentMouseMotion;
    auto refreshMouseMotion = [&] {
        const auto settings = std::atomic_load(&mouseMotion);
        if (settings != currentMouseMotion) {
            rewriter.setMouseMotion(*settings);
            currentMouseMotion = settings;
        }
    };
    std::string rewritten;
    DeviceFrames deviceFrames;
    std::vector<BYTE> forwarded;
    Handle readReady, writeReady, motionTimer;
    const bool serialInput = dir == 1;
    if (serialInput) readReady.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD err = !serialInput || readReady.value ? ERROR_SUCCESS : GetLastError();
    if (!err && dir == 0 && !netDevice) {
        writeReady.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!writeReady.value) err = GetLastError();
    }
    OVERLAPPED read{};
    read.hEvent = readReady.value;
    const HANDLE inputReady = netInput ? kmboxNet->inputEvent() : usbInput ? usbIp->inputEvent() : read.hEvent;
    bool readIssued = false, preferInput = false;
    MotionCadence cadence;
    using Clock = MotionCadence::Clock;
    using Time = MotionCadence::Time;
    Time quietUntil{};
    std::string bindingRelease;
    unsigned netNativeButtons = 0;
    unsigned currentLeftBinding = ControllerOutput::noBinding;
    bool adaptive = !mouseMode && resetOnIdle.load(std::memory_order_relaxed);
    if (dir == 0 && !mouseMode) {
        motionTimer.value = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (!motionTimer.value) motionTimer.value = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    auto armMotionTimer = [&] {
        if (!motionTimer.value) return;
        if (cadence.deadline() == Time{}) { CancelWaitableTimer(motionTimer.value); return; }
        const auto left = std::chrono::duration_cast<MotionCadence::Interval>(cadence.deadline() - Clock::now());
        LARGE_INTEGER due{};
        due.QuadPart = -(std::max)(1LL, left.count() * 10);
        if (!SetWaitableTimer(motionTimer.value, &due, 0, nullptr, nullptr, FALSE)) motionTimer.close();
    };
    unsigned long long clientReadOffset = 0;
    auto transmit = [&](unsigned direction, const BYTE* data, DWORD size,
                        bool trace, bool framed, bool local = false) -> DWORD {
        for (DWORD offset = 0; offset < size;) {
            DWORD done = 0;
            const auto chunk = (std::min)(size - offset, static_cast<DWORD>(Trace::capacity));
            if (netDevice && direction == 0) {
                const std::string_view text(reinterpret_cast<const char*>(data + offset), chunk);
                if (const auto result = netDevice->write(text, currentMouseMotion->command,
                                                        framed && offset + chunk == size)) return result;
                done = chunk;
            } else if (direction == 1) {
                if (!usbIp) return ERROR_NOT_SUPPORTED;
                usbIp->write(data + offset, chunk);
                done = chunk;
            } else if (const auto result = writePort(physical.value, data + offset, chunk, cancel.value, writeReady.value, done)) {
                return result;
            }
            if (!done) return ERROR_WRITE_FAULT;
            if (trace) {
                const auto traceOffset = sent[direction].fetch_add(done, std::memory_order_relaxed);
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
                const auto path = direction == 0 ? TracePath::ToDevice : local ? TracePath::BridgeReply : TracePath::FromDevice;
                queues[direction].push(data + offset, done, path, us, traceOffset,
                    framed && offset == 0, framed && offset + done == size);
            }
            offset += done;
        }
        return ERROR_SUCCESS;
    };
    auto oldSend = [&](unsigned direction, std::string_view text) {
        return transmit(direction, reinterpret_cast<const BYTE*>(text.data()),
                        static_cast<DWORD>(text.size()), true, direction == 1, direction == 1);
    };
    auto writeNetButtons = [&](unsigned buttons, std::string& output) {
        appendMouseCommands(output, buttons, buttons ^ netNativeButtons, "\r\n");
        netNativeButtons = buttons;
    };
    auto traceClient = [&](const BYTE* data, DWORD size, TracePath path, std::string_view decoded = {}) {
        const bool datagram = path == TracePath::NetClientInput;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
        queues[static_cast<unsigned>(TracePath::ClientInput)].push(data, size, path, us,
            clientReadOffset, datagram, datagram, decoded);
        clientReadOffset += size;
    };
    KmboxNetServer::Packet packet;
    while (!err && WaitForSingleObject(cancel.value, 0) == WAIT_TIMEOUT) {
        if (dir == 0 && !mouseMode && adaptive != resetOnIdle.load(std::memory_order_relaxed)) {
            adaptive = !adaptive;
            cadence = {};
            quietUntil = {};
            motionIntervalUs.store(0, std::memory_order_relaxed);
            armMotionTimer();
        }
        bindingRelease.clear();
        if (dir == 0 && rewriter.atCommandBoundary() && !mouseMode) {
            if (!adaptive || !cadence.expired(Clock::now()))
                rewriter.setRightStickSettings(restrictedMaxSpeed.load(std::memory_order_relaxed), moveScale.load(), bindingRelease);
            currentLeftBinding = leftBinding.load(std::memory_order_relaxed);
            if (netInput && currentLeftBinding != ControllerOutput::noBinding && (netNativeButtons & 1))
                writeNetButtons(netNativeButtons & ~1u, bindingRelease);
            rewriter.changeLeftBinding(currentLeftBinding, bindingRelease);
        }
        // Keep an outstanding read intact while the writer services the GUI.
        if (serialInput && !readIssued) {
            ResetEvent(read.hEvent);
            if (ReadFile(physical.value, bytes, sizeof(bytes), nullptr, &read)) SetEvent(read.hEvent);
            else {
                DWORD status = GetLastError();
                if (status != ERROR_IO_PENDING) { err = status; break; }
            }
            readIssued = true;
        }
        // Rotate priority when both sources are ready so neither starves.
        const bool uiFirst = dir == 0 && !preferInput;
        HANDLE events[]{cancel.value, uiFirst ? commandReady.value : inputReady,
                        uiFirst ? inputReady : commandReady.value, motionTimer.value};
        const auto now = Clock::now();
        const bool expired = dir == 0 && adaptive && cadence.expired(now);
        const bool idleReset = expired && rewriter.atCommandBoundary() && bindingRelease.empty();
        const bool waitingForMotion = dir == 0 && adaptive && cadence.deadline() != Time{} && !expired;
        DWORD wait = INFINITE;
        if (waitingForMotion && !motionTimer.value)
            wait = static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(cadence.deadline() - now).count());
        const DWORD count = dir == 0 ? (waitingForMotion && motionTimer.value ? 4u : 3u) : 2u;
        DWORD signaled = (idleReset || !bindingRelease.empty()) ? WAIT_OBJECT_0 + 4
            : WaitForMultipleObjects(count, events, FALSE, wait);
        if (signaled == WAIT_OBJECT_0) break;
        if (signaled == WAIT_FAILED) { err = GetLastError(); break; }
        if (signaled == WAIT_TIMEOUT || signaled == WAIT_OBJECT_0 + 3) continue;
        if (dir == 0) {
            if (mouseMode && rewriter.atCommandBoundary()) refreshMouseMotion();
            if (!mouseMode && !idleReset)
                rewriter.setRightStickSettings(restrictedMaxSpeed.load(std::memory_order_relaxed), moveScale.load(), bindingRelease);
        }
        const bool ui = dir == 0 && bindingRelease.empty() && signaled == WAIT_OBJECT_0 + (uiFirst ? 1u : 2u);
        preferInput = ui;
        std::vector<BYTE> command;
        std::optional<ControllerOutput> manual;
        bool controllerPoll = false, resetController = false, rbReset = false, releaseController = false;
        MotionUpdate movement = MotionUpdate::None;
        Time movementAt{};
        auto runOldActions = [&] {
            using namespace LegacyMakcu;
            for (const auto& action : oldActions) {
                std::string reply;
                switch (action.type) {
                case ActionType::Move:
                case ActionType::ControllerState: {
                    rewritten.clear();
                    if (mouseMode) {
                        rewriter.writeManualCommand(action.movement + "\r\n", rewritten);
                        err = oldSend(0, rewritten);
                        break;
                    }
                    int x, y;
                    if (action.type == ActionType::Move && !MoveRewriter::parseMove(action.movement, x, y)) break;
                    movementAt = Clock::now();
                    rewriter.append(action.movement + "\r\n", rewritten, movementAt < quietUntil);
                    movement = rewriter.motion;
                    err = oldSend(0, rewritten);
                    break;
                }
                case ActionType::Version: {
                    std::lock_guard<std::mutex> lock(commandMutex);
                    reply = oldVersionReply;
                    break;
                }
                case ActionType::ReadBaud: reply = baudQueryReply(oldBaud, action.protocol); break;
                case ActionType::SetBaud:
                    if (action.baud) {
                        if (!netDevice) {
                            err = oldSend(0, physicalBaudFrame(action.baud, action.protocol));
                            if (!err && oldPhysicalBaud.load() != action.baud)
                                err = changeSerialBaud(physical.value, cancel.value, action.baud);
                        }
                        if (!err) {
                            oldBaud = action.baud;
                            if (!netDevice) oldPhysicalBaud = action.baud;
                            if (action.protocol == BaudProtocol::V2) oldBaudToSave = oldBaud;
                        }
                    }
                    if (action.protocol == BaudProtocol::V2) reply = v2SetReply(action.baud != 0 && !err);
                    break;
                }
                if (!reply.empty()) {
                    const auto responseError = oldSend(1, reply);
                    if (!err) err = responseError;
                }
                if (err) break;
            }
            oldActions.clear();
        };
        if (idleReset) {
            resetController = true;
            cadence.observe(MotionUpdate::Neutral, now);
            armMotionTimer();
        } else if (ui) {
            std::lock_guard<std::mutex> lock(commandMutex);
            const bool atBoundary = rewriter.atCommandBoundary();
            const bool quiet = std::chrono::steady_clock::now() < quietUntil;
            if (releaseControllerPending) {
                if (!stickOutstanding && !rewriter.hasMappedHold() && !rewriter.hasManualState() &&
                    !netNativeButtons && !(netInput && rewriter.hasExternalMotion()))
                    releaseController = true;
                else if (atBoundary) {
                    resetController = true;
                    releaseController = true;
                }
            } else if (resetStickPending) {
                // Finish a client command already being forwarded before writing the reset.
                if (atBoundary) {
                    resetController = true;
                    resetStickPending = false;
                    rbReset = true;
                }
            } else if (!manualStates.empty() && atBoundary) {
                manual = manualStates.front();
                manualStates.pop_front();
            } else if (!commands.empty() && atBoundary) {
                commandBytes -= commands.front().size();
                if (!quiet || oldMode) command = std::move(commands.front());
                commands.pop_front();
            } else if (pollController) {
                controllerPoll = atBoundary && !quiet;
                pollController = false;
            }
            if (!atBoundary ||
                (!releaseControllerPending && !resetStickPending && manualStates.empty() && commands.empty() && !pollController))
                ResetEvent(commandReady.value);
        }
        DWORD n = static_cast<DWORD>(command.size());
        const BYTE* data = command.empty() ? bytes : command.data();
        bool replyToNet = false;
        if (!bindingRelease.empty()) {
            n = static_cast<DWORD>(bindingRelease.size());
            data = reinterpret_cast<const BYTE*>(bindingRelease.data());
        } else if (controllerPoll && enqueueControllerRequests(true)) {
            const auto& query = mouseMode ? mouseQuery : snapshotQuery;
            n = static_cast<DWORD>(query.size());
            data = query.data();
        } else if (resetController || manual) {
            rewritten.clear();
            if (resetController) {
                if (releaseController && netInput) writeNetButtons(0, rewritten);
                if (!mouseMode) rewriter.resetController(rewritten, releaseController);
            }
            else rewriter.writeManualState(*manual, rewritten);
            data = reinterpret_cast<const BYTE*>(rewritten.data());
            n = static_cast<DWORD>(rewritten.size());
        } else if (!command.empty() && oldMode) {
            LegacyMakcu::Parser manualParser(mouseMode);
            const std::string_view text(reinterpret_cast<const char*>(command.data()), command.size());
            const auto binary = LegacyMakcu::manualHexFrame(text);
            manualParser.append(binary.empty() ? text : std::string_view(binary), oldActions);
            if (binary.empty()) manualParser.append("\n", oldActions);
            runOldActions();
            n = 0;
        } else if (!command.empty()) {
            rewritten.clear();
            rewriter.writeManualCommand({reinterpret_cast<const char*>(command.data()), command.size()}, rewritten);
            data = reinterpret_cast<const BYTE*>(rewritten.data());
            n = static_cast<DWORD>(rewritten.size());
        } else if (!ui && netInput) {
            n = 0;
            packet.decoded.clear();
            err = kmboxNet->receive(packet);
            std::optional<KmboxNetServer::Report> report;
            replyToNet = !err && kmboxNet->decode(packet, report);
            if (packet.size) traceClient(packet.bytes.data(), static_cast<DWORD>(packet.size),
                TracePath::NetClientInput, packet.decoded);
            if (report) {
                rewritten.clear();
                const bool mappedLeft = currentLeftBinding != ControllerOutput::noBinding;
                writeNetButtons(mappedLeft ? report->buttons & ~1u : report->buttons, rewritten);
                if (mappedLeft) rewriter.writeManualCommand(report->buttons & 1 ? "km.left(1)" : "km.left(0)", rewritten);
                if (report->move || (report->reconnect && rewriter.hasExternalMotion())) {
                    movementAt = Clock::now();
                    const auto line = "km.move(" + std::to_string(report->x) + "," + std::to_string(report->y) + ")\r\n";
                    rewriter.append(line, rewritten, !report->reconnect && movementAt < quietUntil);
                    movement = rewriter.motion;
                }
                if (report->wheel) rewritten += "km.wheel(" +
                    std::to_string(std::clamp(report->wheel, -32768, 32767)) + ")\r\n";
                data = reinterpret_cast<const BYTE*>(rewritten.data());
                n = static_cast<DWORD>(rewritten.size());
            }
        } else if (!ui) {
            readIssued = false;
            if (usbInput) n = usbIp->read(bytes, sizeof(bytes));
            else if (!GetOverlappedResult(physical.value, &read, &n, FALSE)) { err = GetLastError(); break; }
            if (n && dir == 0) traceClient(bytes, n, TracePath::ClientInput);
            if (n && dir == 0 && oldMode) {
                oldClientParser.append({reinterpret_cast<const char*>(bytes), n}, oldActions);
                runOldActions();
                n = 0;
            } else if (n && dir == 0) {
                movementAt = Clock::now();
                rewritten.clear();
                rewriter.append({reinterpret_cast<const char*>(bytes), n}, rewritten, movementAt < quietUntil);
                movement = rewriter.motion;
                if (rewriter.controllerQueries) {
                    if (!netDevice) enqueueControllerRequests(false, rewriter.controllerQueries);
                    rewriter.controllerQueries = 0;
                }
                if (rewriter.atCommandBoundary()) {
                    std::lock_guard<std::mutex> lock(commandMutex);
                    if (resetStickPending || releaseControllerPending || !manualStates.empty() || !commands.empty())
                        SetEvent(commandReady.value);
                }
                data = reinterpret_cast<const BYTE*>(rewritten.data());
                n = static_cast<DWORD>(rewritten.size());
            } else if (dir == 1) {
                forwarded.clear();
                deviceFrames.append(bytes, n, forwarded, mouseMode, [this](const BYTE* payload, size_t size) {
                    return receiveControllerReply(payload, size);
                });
                data = forwarded.data();
                // Emulated devices answer with their own protocol.
                n = oldMode || kmboxNet ? 0 : static_cast<DWORD>(forwarded.size());
            }
        }
        if (!err) err = transmit(dir, data, n, !controllerPoll, !command.empty() || replyToNet);
        if (!err && replyToNet) {
            const auto size = kmboxNet->acknowledge(packet);
            if (size > 0) {
                const auto offset = sent[1].fetch_add(size, std::memory_order_relaxed);
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - started).count();
                queues[1].push(packet.reply.data(), size, TracePath::BridgeReply, us, offset, true, true);
            }
        }
        if (!err && releaseController) {
            SetEvent(cancel.value);
            std::lock_guard<std::mutex> lock(commandMutex);
            releaseControllerPending = false;
            stickReleased.notify_one();
            break;
        }
        if (!err && rbReset) quietUntil = std::chrono::steady_clock::now() + resetQuietPeriod;
        if (!err && dir == 0 && adaptive) {
            if (movement != MotionUpdate::None) {
                cadence.observe(movement, movementAt);
                motionIntervalUs.store(static_cast<int>(cadence.average().count()), std::memory_order_relaxed);
                armMotionTimer();
                std::lock_guard<std::mutex> lock(commandMutex);
                if (movement == MotionUpdate::Moving) stickOutstanding = true;
                else if (manualStates.empty() && !resetStickPending && !rewriter.hasManualState()) {
                    stickOutstanding = false;
                    stickReleased.notify_one();
                }
            } else if (resetController && !idleReset) {
                cadence.observe(MotionUpdate::Neutral, Clock::now());
                armMotionTimer();
            }
        }
        if (!err && (resetController || manual) && !rewriter.hasManualState() && !rewriter.hasExternalMotion()) {
            std::lock_guard<std::mutex> lock(commandMutex);
            if (manualStates.empty() && !resetStickPending) {
                stickOutstanding = false;
                stickReleased.notify_one();
            }
        }
    }
    if (readIssued) {
        DWORD ignored = 0;
        CancelIoEx(physical.value, &read);
        GetOverlappedResult(physical.value, &read, &ignored, TRUE);
    }
    if (err && WaitForSingleObject(cancel.value, 0) == WAIT_TIMEOUT) {
        DWORD expected = 0;
        error.compare_exchange_strong(expected, err);
        SetEvent(cancel.value);
    }
}

bool Bridge::sendCommand(std::vector<BYTE> bytes) {
    if (!active || error.load() || bytes.empty() || bytes.size() > 65536 ||
        WaitForSingleObject(cancel.value, 0) != WAIT_TIMEOUT) return false;
    std::lock_guard<std::mutex> lock(commandMutex);
    if (commands.size() >= 64 || commandBytes + bytes.size() > 65536) return false;
    const auto size = bytes.size();
    commands.push_back(std::move(bytes));
    commandBytes += size;
    SetEvent(commandReady.value);
    return true;
}

void Bridge::setOldVersionReply(std::string reply) {
    std::lock_guard<std::mutex> lock(commandMutex);
    oldVersionReply = std::move(reply);
}

void Bridge::setManualController(const ControllerOutput& output) {
    if (!active || mouseMode || error.load()) return;
    std::lock_guard<std::mutex> lock(commandMutex);
    // Coalesce motion while retaining button-down and button-up transitions.
    if (!manualStates.empty() && manualStates.back().sameButtons(output)) manualStates.back() = output;
    else {
        if (manualStates.size() == 64) manualStates.pop_front();
        manualStates.push_back(output);
    }
    stickOutstanding = true;
    SetEvent(commandReady.value);
}

void Bridge::requestControllerState() {
    if (!active || netDevice || error.load()) return;
    std::lock_guard<std::mutex> lock(commandMutex);
    pollController = true;
    SetEvent(commandReady.value);
}

std::optional<ControllerState> Bridge::readControllerState() {
    std::lock_guard<std::mutex> lock(controllerMutex);
    if (!active || GetTickCount64() - controllerReceivedAt > snapshotTimeoutMs) return {};
    return controllerState;
}

void Bridge::setRestrictedMaxSpeed(unsigned percent) {
    if (restrictedMaxSpeed.exchange(percent, std::memory_order_relaxed) == percent || !active) return;
    std::lock_guard<std::mutex> lock(commandMutex);
    SetEvent(commandReady.value);
}

std::optional<uint64_t> Bridge::readMouseButtons() {
    std::lock_guard<std::mutex> lock(controllerMutex);
    if (!active || error.load() || (!netDevice && GetTickCount64() - controllerReceivedAt > snapshotTimeoutMs)) return {};
    return mouseButtons;
}

void Bridge::setMouseMotion(MouseMotion settings) {
    std::atomic_store(&mouseMotion, std::make_shared<const MouseMotion>(std::move(settings)));
}

void Bridge::setResetInputs(uint64_t mask) {
    std::lock_guard<std::mutex> lock(controllerMutex);
    resetInputs = mask & ControllerState::resettableInputs;
}

void Bridge::setResetOnIdle(bool enabled) {
    std::lock_guard<std::mutex> lock(commandMutex);
    if (resetOnIdle.exchange(enabled, std::memory_order_relaxed) == enabled) return;
    resetStickPending = false;
    if (commandReady.value) SetEvent(commandReady.value);
}

void Bridge::setLeftBinding(unsigned binding) {
    std::lock_guard<std::mutex> lock(commandMutex);
    leftBinding.store(binding, std::memory_order_relaxed);
    if (commandReady.value) SetEvent(commandReady.value);
}

void Bridge::start(const std::wstring& port, DWORD baud, UsbIpServer* server,
                   unsigned oldClientBaud, const KmboxNetEndpoint* net, bool mouse, const KmboxNetEndpoint* target) {
    stop();
    mouseMode = mouse || target;
    for (auto& queue : queues) queue.reset();
    for (auto& count : sent) count = 0;
    error = 0;
    oldInitialBaud = oldClientBaud;
    oldPhysicalBaud = oldInitialBaud && !target ? baud : 0;
    try {
        if (target) {
            netDevice = std::make_unique<KmboxNetClient>();
            netDevice->open(*target);
        } else openSerialPort(physical, port, baud);
        usbIp = server;
        if (net) {
            kmboxNet = std::make_unique<KmboxNetServer>();
            kmboxNet->open(*net);
        }
        cancel.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!cancel.value) throw Failure{systemMessage(GetLastError())};
        commandReady.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!commandReady.value) throw Failure{systemMessage(GetLastError())};
        started = std::chrono::steady_clock::now();
        threads[0] = std::thread(&Bridge::pump, this, 0);
        if (!netDevice || netDevice->inputEvent() != WSA_INVALID_EVENT)
            threads[1] = std::thread(&Bridge::pump, this, 1);
        if (usbIp) usbIp->setBridgeEnabled(true);
        active = true;
    } catch (...) { stop(); throw; }
}

void Bridge::stop() {
    if (active && !error.load()) {
        std::unique_lock<std::mutex> lock(commandMutex);
        releaseControllerPending = true;
        SetEvent(commandReady.value);
        stickReleased.wait_for(lock, std::chrono::milliseconds(300), [this] { return !releaseControllerPending; });
    }
    if (cancel.value) SetEvent(cancel.value);
    if (usbIp) usbIp->setBridgeEnabled(false);
    for (auto& t : threads) if (t.joinable()) t.join();
    kmboxNet.reset();
    netDevice.reset();
    usbIp = nullptr;
    motionIntervalUs.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(commandMutex);
        commands.clear();
        commandBytes = 0;
        manualStates.clear();
        stickOutstanding = false;
        resetStickPending = false;
        releaseControllerPending = false;
        pollController = false;
    }
    {
        std::lock_guard<std::mutex> lock(controllerMutex);
        controllerRequests.clear();
        controllerState.reset();
        mouseButtons.reset();
        controllerHeldInputs = 0;
        controllerBlockedUntil = controllerReceivedAt = 0;
    }
    physical.close(); cancel.close(); commandReady.close();
    active = false;
}
