#include "bridge.hpp"
#include "config.hpp"
#include "port_name.hpp"
#include <cerrno>
#include <filesystem>

namespace {
std::filesystem::path configPath;
constexpr wchar_t section[] = L"RezoBridge";
constexpr wchar_t legacyKey[] = L"Software\\Rezo\\SerialBridge";

std::wstring legacyText(HKEY hive, const wchar_t* path, const wchar_t* name) {
    wchar_t value[1024]{};
    DWORD bytes = sizeof(value);
    return RegGetValueW(hive, path, name, RRF_RT_REG_SZ, nullptr, value, &bytes) == ERROR_SUCCESS ?
        value : L"";
}

void migrate(const wchar_t* name, DWORD type) {
    uint64_t value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, legacyKey, name, type, nullptr, &value, &bytes) == ERROR_SUCCESS)
        setConfigNumber(name, value);
}
}

void initializeConfig() {
    wchar_t exe[32768]{};
    const auto size = GetModuleFileNameW(nullptr, exe, _countof(exe));
    if (!size || size >= _countof(exe)) throw Failure{L"Не удалось определить папку RezoBridge."};
    configPath = std::filesystem::path(exe).parent_path() / L"RezoBridge.ini";

    Handle file;
    file.value = CreateFileW(configPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_EXISTS && !(GetFileAttributesW(configPath.c_str()) & FILE_ATTRIBUTE_DIRECTORY))
            return;
        throw Failure{L"Не удалось создать RezoBridge.ini. " + systemMessage(error)};
    }
    DWORD written = 0;
    const WORD unicodeBom = 0xfeff;
    if (!WriteFile(file.value, &unicodeBom, sizeof(unicodeBom), &written, nullptr) || written != sizeof(unicodeBom))
        throw Failure{L"Не удалось записать RezoBridge.ini. " + systemMessage(GetLastError())};
    file.close();
    const auto device = legacyText(HKEY_CURRENT_USER, legacyKey, L"Device");
    if (!device.empty()) setConfigText(L"Device", device);
    for (const auto* key : {L"Baud", L"Enabled", L"MoveSettings", L"StickResetOnIdle",
                            L"ControllerPollIntervalMs", L"LeftMouseGamepadInput"}) migrate(key, RRF_RT_REG_DWORD);
    migrate(L"StickResetInputs", RRF_RT_REG_QWORD);
    if (configText(L"MoveSettings").empty()) {
        DWORD previous[2]{}, bytes = sizeof(previous);
        if (RegGetValueW(HKEY_CURRENT_USER, legacyKey, L"MoveSettings", RRF_RT_REG_BINARY,
                nullptr, previous, &bytes) == ERROR_SUCCESS && bytes == sizeof(previous) && previous[0])
            setConfigNumber(L"MoveSettings", previous[0]);
        else {
            DWORD scale = 0;
            bytes = sizeof(scale);
            if (RegGetValueW(HKEY_CURRENT_USER, legacyKey, L"MoveScale", RRF_RT_REG_DWORD,
                    nullptr, &scale, &bytes) == ERROR_SUCCESS)
                setConfigNumber(L"MoveSettings", scale);
        }
    }
    const auto key = std::wstring(L"SYSTEM\\CurrentControlSet\\Enum\\") + rezoUsbIpDeviceId + L"\\Device Parameters";
    const auto port = legacyText(HKEY_LOCAL_MACHINE, key.c_str(), L"RezoBridge.PreferredPort");
    unsigned number = 4;
    if (port.size() > 3 && port.compare(0, 3, L"COM") == 0 &&
        port.find_first_not_of(L"0123456789", 3) == std::wstring::npos) {
        const auto previous = wcstoul(port.c_str() + 3, nullptr, 10);
        if (previous >= 1 && previous <= 256) number = previous;
    }
    setConfigNumber(L"VirtualCom", number);
    if (configText(L"Baud").empty()) setConfigNumber(L"Baud", 4000000);
    if (configText(L"Enabled").empty()) setConfigNumber(L"Enabled", 1);
}

std::wstring configText(const wchar_t* key) {
    wchar_t value[1024]{};
    const auto length = GetPrivateProfileStringW(section, key, L"", value, _countof(value), configPath.c_str());
    return length >= _countof(value) - 1 ? std::wstring{} : std::wstring(value, length);
}

uint64_t configNumber(const wchar_t* key, uint64_t fallback) {
    const auto text = configText(key);
    if (text.empty() || text.find_first_not_of(L"0123456789") != std::wstring::npos) return fallback;
    errno = 0;
    const auto value = wcstoull(text.c_str(), nullptr, 10);
    return errno ? fallback : value;
}

DWORD setConfigText(const wchar_t* key, const std::wstring& value) {
    return WritePrivateProfileStringW(section, key, value.c_str(), configPath.c_str()) ?
        ERROR_SUCCESS : GetLastError();
}

DWORD setConfigNumber(const wchar_t* key, uint64_t value) {
    return setConfigText(key, std::to_wstring(value));
}
