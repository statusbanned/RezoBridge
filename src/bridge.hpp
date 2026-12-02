#pragma once
#include "move_rewriter.hpp"
#include <windows.h>
#include <array>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#include <deque>
#include <mutex>
#include <memory>
#include <optional>
#include <condition_variable>
#include <cstdint>

struct Failure { std::wstring message; };
std::wstring systemMessage(DWORD code);

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { close(); }
    void close() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }
};
void openSerialPort(Handle& handle, const std::wstring& name, DWORD baud, bool overlapped = true);
bool stickAdditiveMode(const std::wstring& port, DWORD baud, std::optional<bool> wanted);

struct ControllerState {
    static constexpr unsigned inputCount = 18;
    static constexpr unsigned leftTriggerId = 10, rightTriggerId = 11;
    static constexpr uint64_t resettableInputs = ((uint64_t{1} << inputCount) - 1) & ~(uint64_t{0xF} << 12);
    static constexpr uint64_t digitalInputs = resettableInputs &
        ~((uint64_t{1} << leftTriggerId) | (uint64_t{1} << rightTriggerId));
    static constexpr uint64_t defaultResetInputs = uint64_t{1} << 9; // RB / R1

    uint64_t buttons;
    unsigned leftTrigger, rightTrigger;
    StickPosition leftStick{}, rightStick{};
    bool operator==(const ControllerState& other) const {
        return buttons == other.buttons && leftTrigger == other.leftTrigger && rightTrigger == other.rightTrigger &&
            leftStick == other.leftStick && rightStick == other.rightStick;
    }
    bool pressed(unsigned id) const { return (buttons & (uint64_t{1} << id)) != 0; }
    uint64_t activeInputs(uint64_t previous) const;
    static std::optional<ControllerState> fromPhysicalFrame(const BYTE* payload, size_t size);
};

enum class TracePath { ToDevice, FromDevice, ClientInput, BridgeReply, NetClientInput };

struct Trace {
    static constexpr unsigned capacity = 1024;
    long long us;
    unsigned long long offset;
    DWORD size;
    TracePath path;
    bool startsCommand, endsCommand;
    std::array<BYTE, capacity> bytes;
    std::array<char, 160> decoded;
    size_t decodedSize;
};

// One producer per direction. Only the UI thread consumes and formats records.
class TraceQueue {
    static constexpr unsigned slots = 128;
    std::array<Trace, slots> records{};
    std::atomic<unsigned> head{0}, tail{0};
public:
    std::atomic<unsigned long long> omitted{0};
    void push(const BYTE* bytes, DWORD n, TracePath path, long long us, unsigned long long offset,
              bool startsCommand, bool endsCommand, std::string_view decoded = {});
    bool pop(Trace& record);
    void reset();
};

class UsbIpServer;
class KmboxNetServer;
class KmboxNetClient;

struct KmboxNetEndpoint {
    std::wstring ip = L"127.0.0.1";
    unsigned port = 12345;
    std::wstring uuid = L"52455A4F";
};
void validateKmboxNetEndpoint(const KmboxNetEndpoint& endpoint);

class Bridge {
    Handle physical, cancel, commandReady;
    UsbIpServer* usbIp = nullptr;
    std::unique_ptr<KmboxNetServer> kmboxNet;
    std::unique_ptr<KmboxNetClient> netDevice;
    unsigned oldInitialBaud = 0;
    std::string oldVersionReply;
    std::thread threads[2];
    std::chrono::steady_clock::time_point started;
    std::mutex commandMutex;
    std::deque<std::vector<BYTE>> commands;
    size_t commandBytes = 0;
    std::deque<ControllerOutput> manualStates;
    std::condition_variable stickReleased;
    bool stickOutstanding = false;
    bool resetStickPending = false;
    bool releaseControllerPending = false;
    bool pollController = false;
    bool mouseMode = false;
    std::shared_ptr<const MouseMotion> mouseMotion = std::make_shared<MouseMotion>();
    std::atomic<bool> resetOnIdle{true};
    std::atomic<unsigned> leftBinding{ControllerOutput::noBinding};
    std::atomic<int> motionIntervalUs{0};
    std::mutex controllerMutex;
    struct ControllerRequest { bool internal; ULONGLONG expires; };
    std::deque<ControllerRequest> controllerRequests;
    ULONGLONG controllerBlockedUntil = 0, controllerReceivedAt = 0;
    std::optional<ControllerState> controllerState;
    std::optional<uint64_t> mouseButtons;
    uint64_t controllerHeldInputs = 0;
    uint64_t resetInputs = ControllerState::defaultResetInputs;
    bool enqueueControllerRequests(bool internal, unsigned count = 1);
    bool receiveControllerReply(const BYTE* payload, size_t size);
    void pump(unsigned direction);
public:
    Bridge();
    std::atomic<int> moveScale{MoveRewriter::defaultScale};
    std::atomic<unsigned> restrictedMaxSpeed{0};
    std::atomic<DWORD> error{0};
    std::atomic<unsigned> oldPhysicalBaud{0}, oldBaudToSave{0};
    std::atomic<unsigned long long> sent[2]{};
    TraceQueue queues[3];
    bool active = false; // UI thread only
    void start(const std::wstring& port, DWORD baud, UsbIpServer* server,
               unsigned oldClientBaud = 0, const KmboxNetEndpoint* net = nullptr, bool mouse = false,
               const KmboxNetEndpoint* target = nullptr);
    void stop();
    bool sendCommand(std::vector<BYTE> bytes);
    void setOldVersionReply(std::string reply);
    void setManualController(const ControllerOutput& output);
    void requestControllerState();
    std::optional<ControllerState> readControllerState();
    void setRestrictedMaxSpeed(unsigned percent);
    std::optional<uint64_t> readMouseButtons();
    void setMouseMotion(MouseMotion settings);
    void setResetInputs(uint64_t mask);
    void setResetOnIdle(bool enabled);
    void setLeftBinding(unsigned binding);
    int motionInterval() const { return motionIntervalUs.load(std::memory_order_relaxed); }
    ~Bridge();
};
