#include <winsock2.h>
#include <ws2tcpip.h>
#include "bridge.hpp"
#include "usbip.hpp"
#include <algorithm>
#include <cstring>

namespace {
constexpr unsigned usbIpPort = 3240, usbIpVersion = 0x0111;
constexpr unsigned headerSize = 48, maxTransfer = 65536, maxBuffered = 4 * maxTransfer;
constexpr int handshakeTimeoutMs = 1000, sendTimeoutMs = 250;
constexpr char busId[] = "1-1";
constexpr char devicePath[] = "/sys/devices/virtual/rezo/usb1/1-1";
constexpr unsigned vid = 0x1A86, pid = 0x55D3;
constexpr BYTE deviceDescriptor[]{18, 1, 0, 2, 2, 2, 0, 64,
    vid & 255, vid >> 8, pid & 255, pid >> 8, 0, 1, 1, 2, 3, 1};
constexpr BYTE configDescriptor[]{
    9, 2, 67, 0, 2, 1, 0, 0x80, 50,
    9, 4, 0, 0, 1, 2, 2, 1, 0,
    5, 0x24, 0, 0x10, 1,
    5, 0x24, 1, 0, 1,
    4, 0x24, 2, 2,
    5, 0x24, 6, 0, 1,
    7, 5, 0x81, 3, 16, 0, 8,
    9, 4, 1, 0, 2, 0x0A, 0, 0, 0,
    7, 5, 0x02, 2, 0, 2, 0,
    7, 5, 0x82, 2, 0, 2, 0
};
static_assert(sizeof(configDescriptor) == configDescriptor[2]);
constexpr BYTE qualifier[]{10, 6, 0, 2, 2, 2, 0, 64, 1, 0};
constexpr BYTE notification[]{0xA1, 0x20, 0, 0, 0, 0, 2, 0, 3, 0};
constexpr BYTE languages[]{4, 3, 9, 4};

struct Winsock {
    Winsock() {
        WSADATA data{};
        const int error = WSAStartup(MAKEWORD(2, 2), &data);
        if (error) throw Failure{L"USB/IP — " + systemMessage(error)};
    }
    ~Winsock() { WSACleanup(); }
};
struct Socket {
    SOCKET value;
    explicit Socket(SOCKET value) : value(value) {}
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
};

unsigned readWord(const BYTE* data) {
    return (unsigned(data[0]) << 24) | (unsigned(data[1]) << 16) |
        (unsigned(data[2]) << 8) | data[3];
}

void writeWord(BYTE* data, unsigned word) {
    for (unsigned i = 0; i < 4; ++i) data[i] = static_cast<BYTE>(word >> (24 - 8 * i));
}

bool receive(SOCKET socket, BYTE* bytes, unsigned size, HANDLE stop) {
    while (size && WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
        const int received = recv(socket, reinterpret_cast<char*>(bytes), static_cast<int>(size), 0);
        if (received <= 0) return false;
        size -= received;
        bytes += received;
    }
    return !size;
}

bool sendAll(SOCKET socket, const BYTE* bytes, unsigned size) {
    while (size) {
        const int written = send(socket, reinterpret_cast<const char*>(bytes), static_cast<int>(size), 0);
        if (written <= 0) return false;
        size -= written;
        bytes += written;
    }
    return true;
}

void describeDevice(BYTE* data) {
    memcpy(data, devicePath, sizeof(devicePath));
    memcpy(data + 256, busId, sizeof(busId));
    writeWord(data + 288, 1); // Bus number
    writeWord(data + 292, 2); // Device number
    writeWord(data + 296, 3); // USB high speed
    const BYTE properties[]{vid >> 8, vid & 255, pid >> 8, pid & 255, 1, 0, 2, 2, 0, 1, 1, 2};
    memcpy(data + 300, properties, sizeof(properties));
}

struct Transfer {
    unsigned seq, device, direction, endpoint, length;
};

std::vector<BYTE> stringDescriptor(unsigned index) {
    if (index == 0) return {std::begin(languages), std::end(languages)};
    constexpr const char* strings[]{"RezoBridge", "RezoBridge USB Serial", "RezoUsbIpBridge01"};
    if (index > std::size(strings)) return {};
    const auto* name = strings[index - 1];
    std::vector<BYTE> reply(2 + 2 * strlen(name));
    reply[0] = static_cast<BYTE>(reply.size());
    reply[1] = 3;
    for (size_t i = 0; name[i]; ++i) reply[2 + 2 * i] = static_cast<BYTE>(name[i]);
    return reply;
}
}

struct UsbIpServer::State {
    Winsock winsock;
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    Handle stop, listening, input;
    std::thread acceptThread, transferThread;
    std::mutex mutex; // Owns the attachment, USB state, stream buffers and socket writes.
    SOCKET attached = INVALID_SOCKET;
    bool bridgeEnabled = false, notify = true;
    BYTE configuration = 0;
    std::array<BYTE, 7> line{}, initialLine{};
    std::deque<Transfer> pending;
    std::deque<BYTE> toDevice, toHost;

    explicit State(unsigned baud) {
        auto fail = [](DWORD error) { throw Failure{L"USB/IP (127.0.0.1:3240) — " + systemMessage(error)}; };
        if (listener.value == INVALID_SOCKET) fail(WSAGetLastError());
        for (auto* event : {&stop, &listening, &input}) {
            event->value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (!event->value) fail(GetLastError());
        }
        BOOL exclusive = TRUE;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(usbIpPort);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (setsockopt(listener.value, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<char*>(&exclusive),
                       sizeof(exclusive)) == SOCKET_ERROR ||
            bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
            listen(listener.value, SOMAXCONN) == SOCKET_ERROR ||
            WSAEventSelect(listener.value, listening.value, FD_ACCEPT) == SOCKET_ERROR) fail(WSAGetLastError());
        for (unsigned i = 0; i < 4; ++i) initialLine[i] = static_cast<BYTE>(baud >> (8 * i));
        initialLine[6] = 8;
        acceptThread = std::thread(&State::acceptConnections, this);
    }

    ~State() {
        SetEvent(stop.value);
        acceptThread.join();
        {
            std::lock_guard<std::mutex> lock(mutex);
            disconnect();
        }
        if (transferThread.joinable()) transferThread.join();
    }

    void disconnect() {
        if (attached != INVALID_SOCKET) shutdown(attached, SD_BOTH);
    }

    void clearStreams() {
        toDevice.clear();
        toHost.clear();
        ResetEvent(input.value);
    }

    void acceptConnections() {
        const HANDLE events[]{stop.value, listening.value};
        while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            WSANETWORKEVENTS network{};
            if (WSAEnumNetworkEvents(listener.value, listening.value, &network) == SOCKET_ERROR) break;
            Socket client(accept(listener.value, nullptr, nullptr));
            if (client.value == INVALID_SOCKET) continue;
            try { handshake(client); }
            catch (const std::exception&) {
                // The listener stays available if this connection could not be started.
            }
        }
    }

    void handshake(Socket& client) {
        const SOCKET socket = client.value;
        u_long blocking = 0;
        BOOL noDelay = TRUE;
        if (WSAEventSelect(socket, nullptr, 0) == SOCKET_ERROR ||
            ioctlsocket(socket, FIONBIO, &blocking) == SOCKET_ERROR ||
            setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&noDelay), sizeof(noDelay)) ||
            setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&handshakeTimeoutMs),
                       sizeof(handshakeTimeoutMs)) ||
            setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeoutMs),
                       sizeof(sendTimeoutMs))) return;
        BYTE request[8];
        if (!receive(socket, request, sizeof(request), stop.value) ||
            (readWord(request) >> 16) != usbIpVersion || readWord(request + 4)) return;
        switch (readWord(request) & 0xffff) {
        case 0x8005: { // Device list
            BYTE reply[12 + 312 + 8]{};
            writeWord(reply, (usbIpVersion << 16) | 5);
            writeWord(reply + 8, 1);
            describeDevice(reply + 12);
            const BYTE interfaces[]{2, 2, 1, 0, 10, 0, 0, 0};
            memcpy(reply + 12 + 312, interfaces, sizeof(interfaces));
            sendAll(socket, reply, sizeof(reply));
            break;
        }
        case 0x8003: { // Import
            BYTE requested[32], expected[32]{};
            memcpy(expected, busId, sizeof(busId));
            if (!receive(socket, requested, sizeof(requested), stop.value)) return;
            BYTE reply[8 + 312]{};
            writeWord(reply, (usbIpVersion << 16) | 3);
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (memcmp(expected, requested, sizeof(expected)) || attached != INVALID_SOCKET)
                    writeWord(reply + 4, 1);
            }
            if (readWord(reply + 4)) {
                sendAll(socket, reply, 8);
                return;
            }
            if (transferThread.joinable()) transferThread.join();
            int noTimeout = 0;
            if (setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&noTimeout),
                           sizeof(noTimeout))) return;
            describeDevice(reply + 8);
            if (!sendAll(socket, reply, sizeof(reply))) return;
            std::lock_guard<std::mutex> lock(mutex);
            configuration = 0;
            line = initialLine;
            notify = true;
            transferThread = std::thread(&State::processTransfers, this, socket);
            attached = socket;
            client.value = INVALID_SOCKET; // Ownership has moved to the transfer thread.
            break;
        }
        }
    }

    bool complete(BYTE* reply, const Transfer& transfer, unsigned size, int status, unsigned payloadSize = 0) {
        memset(reply, 0, headerSize);
        writeWord(reply, 3);
        writeWord(reply + 4, transfer.seq);
        writeWord(reply + 8, transfer.device);
        writeWord(reply + 12, transfer.direction);
        writeWord(reply + 16, transfer.endpoint);
        writeWord(reply + 20, static_cast<unsigned>(status));
        writeWord(reply + 24, size);
        return sendAll(attached, reply, headerSize + payloadSize);
    }

    bool flushInputTransfers() {
        for (auto item = pending.begin(); item != pending.end();) {
            const bool interrupt = item->endpoint == 1;
            if ((interrupt && !notify) || (!interrupt && toHost.empty())) {
                ++item;
                continue;
            }
            BYTE reply[headerSize + maxTransfer];
            const unsigned size = (std::min)(item->length,
                interrupt ? static_cast<unsigned>(sizeof(notification)) : static_cast<unsigned>(toHost.size()));
            BYTE* payload = reply + headerSize;
            if (interrupt) {
                memcpy(payload, notification, size);
                notify = false;
            } else {
                std::copy_n(toHost.begin(), size, payload);
                toHost.erase(toHost.begin(), toHost.begin() + size);
            }
            if (!complete(reply, *item, size, 0, size)) return false;
            item = pending.erase(item);
        }
        return true;
    }

    std::optional<std::vector<BYTE>> control(const BYTE* setup, const BYTE* payload, unsigned size) {
        const unsigned kind = setup[0], request = setup[1], value = setup[2] | (setup[3] << 8);
        const unsigned index = setup[4] | (setup[5] << 8), length = setup[6] | (setup[7] << 8);
        if (!(kind & 0x60)) {
            switch (request) {
            case 6:
                switch (value >> 8) {
                case 1: return std::vector<BYTE>(std::begin(deviceDescriptor), std::end(deviceDescriptor));
                case 2: return std::vector<BYTE>(std::begin(configDescriptor), std::end(configDescriptor));
                case 3: {
                    auto text = stringDescriptor(value & 255);
                    if (!text.empty()) return text;
                    break;
                }
                case 6: return std::vector<BYTE>(std::begin(qualifier), std::end(qualifier));
                }
                break;
            case 8: return std::vector<BYTE>{configuration};
            case 9:
                if (value <= 1) {
                    configuration = static_cast<BYTE>(value);
                    return std::vector<BYTE>{};
                }
                break;
            case 0: return std::vector<BYTE>{0, 0};
            case 10: return std::vector<BYTE>{0};
            case 1: case 3: case 5: case 11:
                if (!length) return std::vector<BYTE>{};
                break;
            }
        }
        if (kind == 0x21 && !index) {
            if (request == 0x20 && size == line.size()) {
                std::copy_n(payload, size, line.begin());
                return std::vector<BYTE>{};
            }
            if (request == 0x22 || request == 0x23) {
                notify = true;
                return std::vector<BYTE>{};
            }
        }
        if (kind == 0xA1 && request == 0x21 && !index) return std::vector<BYTE>(line.begin(), line.end());
        return {};
    }

    bool submit(const Transfer& transfer, const BYTE* setup, BYTE* packet) {
        if (!transfer.endpoint) {
            const auto result = control(setup, packet + headerSize, transfer.direction ? 0 : transfer.length);
            if (!result) return complete(packet, transfer, 0, -32);
            const unsigned size = transfer.direction ?
                (std::min)(transfer.length, static_cast<unsigned>(result->size())) : 0;
            if (size) memcpy(packet + headerSize, result->data(), size);
            return complete(packet, transfer, transfer.direction ? size : transfer.length, 0, size) &&
                flushInputTransfers();
        }
        if (transfer.direction && (transfer.endpoint == 1 || transfer.endpoint == 2)) {
            if (!transfer.length) return complete(packet, transfer, 0, 0);
            if (pending.size() >= 256) return complete(packet, transfer, 0, -12);
            pending.push_back(transfer);
            return flushInputTransfers();
        }
        if (!transfer.direction && transfer.endpoint == 2) {
            if (!bridgeEnabled) return complete(packet, transfer, 0, -5);
            if (toDevice.size() + transfer.length > maxBuffered) return complete(packet, transfer, 0, -12);
            const BYTE* payload = packet + headerSize;
            toDevice.insert(toDevice.end(), payload, payload + transfer.length);
            if (transfer.length) SetEvent(input.value);
            return complete(packet, transfer, transfer.length, 0);
        }
        return complete(packet, transfer, 0, -32);
    }

    bool transfers(SOCKET socket) {
        BYTE header[headerSize], packet[headerSize + maxTransfer];
        while (receive(socket, header, sizeof(header), stop.value)) {
            const unsigned kind = readWord(header), flagsOrTarget = readWord(header + 20);
            const Transfer transfer{readWord(header + 4), readWord(header + 8), readWord(header + 12),
                readWord(header + 16), readWord(header + 24)};
            if (kind == 2) {
                std::lock_guard<std::mutex> lock(mutex);
                const auto item = std::find_if(pending.begin(), pending.end(),
                    [&](const Transfer& entry) { return entry.seq == flagsOrTarget; });
                const bool canceled = item != pending.end();
                if (canceled) pending.erase(item);
                memset(header + 20, 0, headerSize - 20);
                writeWord(header, 4);
                if (canceled) writeWord(header + 20, static_cast<unsigned>(-104));
                if (!sendAll(socket, header, sizeof(header))) return false;
                continue;
            }
            const unsigned packets = readWord(header + 32);
            if (kind != 1 || transfer.direction > 1 || transfer.length > maxTransfer ||
                (packets != 0 && packets != 0xffffffff)) return false;
            if (!transfer.direction && !receive(socket, packet + headerSize, transfer.length, stop.value))
                return false;
            std::lock_guard<std::mutex> lock(mutex);
            if (!submit(transfer, header + 40, packet)) return false;
        }
        return true;
    }

    void processTransfers(SOCKET socket) {
        Socket client(socket);
        try { transfers(socket); }
        catch (const std::exception&) {
            // A failed session is discarded so the USB/IP client can attach again.
        }
        std::lock_guard<std::mutex> lock(mutex);
        attached = INVALID_SOCKET;
        pending.clear();
        clearStreams();
    }
};

UsbIpServer::UsbIpServer(unsigned baud) : state(std::make_unique<State>(baud)) {}
UsbIpServer::~UsbIpServer() = default;

void UsbIpServer::setBridgeEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->bridgeEnabled = enabled;
    if (!enabled) state->clearStreams();
}

void UsbIpServer::setDefaultBaud(unsigned baud) {
    std::lock_guard<std::mutex> lock(state->mutex);
    for (unsigned i = 0; i < 4; ++i) state->initialLine[i] = static_cast<BYTE>(baud >> (8 * i));
}

void* UsbIpServer::inputEvent() const { return state->input.value; }

unsigned UsbIpServer::read(BYTE* data, unsigned capacity) {
    std::lock_guard<std::mutex> lock(state->mutex);
    auto& input = state->toDevice;
    const auto size = (std::min)(capacity, static_cast<unsigned>(input.size()));
    std::copy_n(input.begin(), size, data);
    input.erase(input.begin(), input.begin() + size);
    if (input.empty()) ResetEvent(state->input.value);
    return size;
}

void UsbIpServer::write(const BYTE* data, unsigned count) {
    std::lock_guard<std::mutex> lock(state->mutex);
    if (state->attached == INVALID_SOCKET || !state->bridgeEnabled) return;
    auto& output = state->toHost;
    if (output.size() + count > maxBuffered) {
        state->disconnect();
        return;
    }
    output.insert(output.end(), data, data + count);
    if (!state->flushInputTransfers()) state->disconnect();
}
