#pragma once

#include <cstddef>
#include <memory>

class UsbIpServer {
    struct State;
    std::unique_ptr<State> state;
public:
    explicit UsbIpServer(unsigned baud);
    ~UsbIpServer();
    UsbIpServer(const UsbIpServer&) = delete;
    UsbIpServer& operator=(const UsbIpServer&) = delete;

    void setBridgeEnabled(bool enabled);
    void setDefaultBaud(unsigned baud);
    void* inputEvent() const;
    unsigned read(unsigned char* data, unsigned capacity);
    void write(const unsigned char* data, unsigned count);
};
