#include "bridge.hpp"
#include "resource.h"
#include <shlobj.h>
#include <setupapi.h>
#include <newdev.h>
#include <cfgmgr32.h>
#include "port_name.hpp"
#include "usbip_setup.hpp"
#include <filesystem>

namespace fs = std::filesystem;

static bool unpack(int id, const fs::path& path) {
    auto res = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!res) return false;
    auto data = LockResource(LoadResource(nullptr, res));
    DWORD size = SizeofResource(nullptr, res), written{};
    if (!data || !size) return false;
    Handle file;
    file.value = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    return file.value != INVALID_HANDLE_VALUE && WriteFile(file.value, data, size, &written, nullptr) && written == size;
}

namespace {
constexpr wchar_t usbIpInstallerName[] = L"USBip-0.9.8.1-x64.exe";
struct DriverResource { int id; const wchar_t* name; };
constexpr DriverResource wchPackage[]{
    {IDR_WCH_INF, L"ch343ser.inf"},
    {IDR_WCH_CAT, L"CH343SER.CAT"},
    {IDR_WCH_SYS, L"CH343S64.SYS"},
    {IDR_WCH_PORTS_DLL, L"CH343PORTSA64.DLL"},
    {IDR_WCH_COMPAT_DLL, L"CH343PT.DLL"},
    {IDR_WCH_DLL, L"CH343PTA64.DLL"},
};

fs::path programFiles64() {
    PWSTR path{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesX64, 0, nullptr, &path))) return {};
    fs::path result(path);
    CoTaskMemFree(path);
    return result;
}

DWORD runUsbIpTool(const fs::path& exe, const std::wstring& args, DWORD timeout) {
    std::wstring command = L"\"" + exe.wstring() + L"\" " + args;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, exe.parent_path().c_str(), &startup, &process)) return GetLastError();
    Handle child, thread;
    child.value = process.hProcess;
    thread.value = process.hThread;
    DWORD code = ERROR_GEN_FAILURE;
    if (WaitForSingleObject(child.value, timeout) == WAIT_OBJECT_0) {
        GetExitCodeProcess(child.value, &code);
    } else {
        code = ERROR_TIMEOUT;
        TerminateProcess(child.value, code);
        WaitForSingleObject(child.value, 5000);
    }
    return code;
}

bool startedController() {
    constexpr wchar_t service[] = L"usbip2_ude";
    constexpr ULONG filter = CM_GETIDLIST_FILTER_SERVICE | CM_GETIDLIST_FILTER_PRESENT;
    ULONG length = 0;
    if (CM_Get_Device_ID_List_SizeW(&length, service, filter) != CR_SUCCESS || length < 2) return false;
    std::vector<wchar_t> ids(length);
    if (CM_Get_Device_ID_ListW(service, ids.data(), length, filter) != CR_SUCCESS) return false;
    for (wchar_t* id = ids.data(); *id; id += wcslen(id) + 1) {
        DEVINST dev{};
        ULONG flags = 0, problem = 0;
        if (CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
            CM_Get_DevNode_Status(&flags, &problem, dev, 0) == CR_SUCCESS && (flags & DN_STARTED) && !problem)
            return true;
    }
    return false;
}

bool wchInstalled() {
    HKEY key{};
    const auto status = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\CH343SER_A64", 0, KEY_QUERY_VALUE, &key);
    if (status != ERROR_SUCCESS) return false;
    RegCloseKey(key);
    return true;
}

struct Stage {
    fs::path dir;
    explicit Stage(const fs::path& programFiles) {
        GUID guid{};
        wchar_t unique[40]{};
        if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, unique, _countof(unique))) return;
        auto path = programFiles / (std::wstring(L"RezoBridge-USBip-") + unique);
        if (CreateDirectoryW(path.c_str(), nullptr)) dir = std::move(path);
    }
    ~Stage() {
        if (dir.empty()) return;
        DeleteFileW((dir / usbIpInstallerName).c_str());
        for (const auto& item : wchPackage) DeleteFileW((dir / item.name).c_str());
        RemoveDirectoryW(dir.c_str());
    }
};

struct UsbIpDevice {
    HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    SP_DEVINFO_DATA device{sizeof(device)};
    ~UsbIpDevice() { if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set); }
    bool open() {
        return set != INVALID_HANDLE_VALUE && SetupDiOpenDeviceInfoW(set, rezoUsbIpDeviceId, nullptr, 0, &device);
    }
    bool started() const {
        DEVINST present{};
        wchar_t id[_countof(rezoUsbIpDeviceId)]{};
        wcscpy_s(id, rezoUsbIpDeviceId);
        ULONG flags = 0, problem = 0;
        return CM_Locate_DevNodeW(&present, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
            CM_Get_DevNode_Status(&flags, &problem, present, 0) == CR_SUCCESS && (flags & DN_STARTED) && !problem;
    }
    bool usesUsbser() const {
        wchar_t service[64]{};
        return SetupDiGetDeviceRegistryPropertyW(set, const_cast<SP_DEVINFO_DATA*>(&device), SPDRP_SERVICE, nullptr,
            reinterpret_cast<BYTE*>(service), sizeof(service), nullptr) && !_wcsicmp(service, L"usbser");
    }
};

bool usbIpDevicePresent() {
    wchar_t id[_countof(rezoUsbIpDeviceId)]{};
    wcscpy_s(id, rezoUsbIpDeviceId);
    DEVINST dev{};
    return CM_Locate_DevNodeW(&dev, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS;
}

DWORD bindUsbser(const fs::path& system) {
    UsbIpDevice target;
    if (!target.open()) return GetLastError();
    if (target.started() && target.usesUsbser()) return ERROR_SUCCESS;
    const auto inf = system.parent_path() / L"INF" / L"usbser.inf";
    SP_DEVINSTALL_PARAMS_W params{sizeof(params)};
    if (!SetupDiGetDeviceInstallParamsW(target.set, &target.device, &params)) return GetLastError();
    params.Flags |= DI_ENUMSINGLEINF;
    if (wcscpy_s(params.DriverPath, inf.c_str())) return ERROR_BUFFER_OVERFLOW;
    if (!SetupDiSetDeviceInstallParamsW(target.set, &target.device, &params) ||
        !SetupDiBuildDriverInfoList(target.set, &target.device, SPDIT_COMPATDRIVER)) return GetLastError();
    SP_DRVINFO_DATA_W driver{sizeof(driver)};
    if (!SetupDiEnumDriverInfoW(target.set, &target.device, SPDIT_COMPATDRIVER, 0, &driver)) return GetLastError();
    BOOL reboot = FALSE;
    if (!DiInstallDevice(nullptr, target.set, &target.device, &driver, 0, &reboot)) return GetLastError();
    return reboot ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_SUCCESS;
}

template<class Predicate>
bool awaitDevice(Predicate ready) {
    for (unsigned i = 0; i < 60; ++i) {
        if (ready()) return true;
        Sleep(100);
    }
    return ready();
}
}

std::wstring rezoUsbIpPort() {
    UsbIpDevice target;
    if (!target.open() || !target.started() || !target.usesUsbser()) return {};
    HKEY key = SetupDiOpenDevRegKey(target.set, &target.device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
    if (key == INVALID_HANDLE_VALUE) return {};
    wchar_t name[32]{}, mapping[512]{};
    DWORD bytes = sizeof(name);
    const auto status = RegGetValueW(key, nullptr, L"PortName", RRF_RT_REG_SZ, nullptr, name, &bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || wcsncmp(name, L"COM", 3) || !name[3] ||
        name[3 + wcsspn(name + 3, L"0123456789")] ||
        !QueryDosDeviceW(name, mapping, _countof(mapping))) return {};
    return name;
}

DWORD attachRezoUsbIp() {
    if (!rezoUsbIpPort().empty()) return ERROR_SUCCESS;
    if (usbIpDevicePresent()) return ERROR_BAD_DRIVER;
    const auto programFiles = programFiles64();
    if (programFiles.empty() || !startedController()) return ERROR_NOT_READY;
    const auto exe = programFiles / L"USBip" / L"usbip.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return ERROR_FILE_NOT_FOUND;
    const auto result = runUsbIpTool(exe, L"attach --once -r 127.0.0.1 -b 1-1", 12000);
    if (result && !usbIpDevicePresent()) return result;
    if (!awaitDevice(usbIpDevicePresent)) return ERROR_DEVICE_NOT_CONNECTED;
    return awaitDevice([] { return !rezoUsbIpPort().empty(); }) ? ERROR_SUCCESS : ERROR_BAD_DRIVER;
}

DWORD prepareRezoUsbIp(unsigned preferred) {
    Handle mutex;
    mutex.value = CreateMutexW(nullptr, FALSE, L"Global\\RezoBridge.UsbIpSetup.v1");
    if (!mutex.value) return GetLastError();
    const auto acquired = WaitForSingleObject(mutex.value, 120000);
    if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) return ERROR_BUSY;
    const auto programFiles = programFiles64();
    wchar_t systemPath[MAX_PATH]{};
    if (programFiles.empty() || !GetSystemDirectoryW(systemPath, _countof(systemPath))) return ERROR_PATH_NOT_FOUND;
    const fs::path system(systemPath);
    bool rebootPending = false;
    const auto exe = programFiles / L"USBip" / L"usbip.exe";
    if (!startedController() || GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES || !wchInstalled()) {
        Stage stage(programFiles);
        if (stage.dir.empty()) return ERROR_ACCESS_DENIED;
        if (!wchInstalled()) {
            for (const auto& item : wchPackage)
                if (!unpack(item.id, stage.dir / item.name)) return ERROR_WRITE_FAULT;
            const auto inf = stage.dir / wchPackage[0].name;
            const auto args = L"/add-driver \"" + inf.wstring() + L"\" /install";
            const auto result = runUsbIpTool(system / L"pnputil.exe", args, 90000);
            if (result && result != ERROR_SUCCESS_REBOOT_REQUIRED) return result;
            rebootPending = result == ERROR_SUCCESS_REBOOT_REQUIRED;
        }
        if (!startedController() || GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
            const auto installer = stage.dir / usbIpInstallerName;
            if (!unpack(IDR_USBIP_INSTALLER, installer)) return ERROR_WRITE_FAULT;
            const auto args = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RESTARTEXITCODE=3010 "
                L"/NOCLOSEAPPLICATIONS /NORESTARTAPPLICATIONS /TYPE=compact /TASKS=vcredist /DIR=\"" +
                (programFiles / L"USBip").wstring() + L"\"";
            const auto result = runUsbIpTool(installer, args, 300000);
            if (result && result != ERROR_SUCCESS_REBOOT_REQUIRED) return result;
            rebootPending |= result == ERROR_SUCCESS_REBOOT_REQUIRED;
            if (!awaitDevice(startedController)) return rebootPending ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_NOT_READY;
        }
    }
    const auto attached = attachRezoUsbIp();
    if (attached && !usbIpDevicePresent()) return rebootPending ? ERROR_SUCCESS_REBOOT_REQUIRED : attached;
    if (rezoUsbIpPort().empty()) {
        const auto result = bindUsbser(system);
        if (result) return result;
        if (!awaitDevice([] { return !rezoUsbIpPort().empty(); })) return ERROR_BAD_DRIVER;
    }
    return preferred ? setRezoUsbIpNumber(preferred) : ERROR_SUCCESS;
}
