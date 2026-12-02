#include "bridge.hpp"
#include "resource.h"
#include "ui_theme.hpp"
#include "port_name.hpp"
#include <setupapi.h>
#include <devguid.h>
#include <cfgmgr32.h>
#include <msports.h>
#include <algorithm>
#include <array>
#include <optional>

bool physicalPortId(const std::wstring& id) {
    return !id.empty() && _wcsnicmp(id.c_str(), L"COM0COM\\", 8) &&
           _wcsnicmp(id.c_str(), L"ROOT\\", 5) && _wcsnicmp(id.c_str(), L"SWD\\", 4);
}

namespace {
constexpr wchar_t backupName[] = L"RezoBridge.OriginalFriendlyName";
constexpr wchar_t preferredPort[] = L"RezoBridge.PreferredPort";
struct Devices {
    HDEVINFO set = SetupDiCreateDeviceInfoList(&GUID_DEVCLASS_PORTS, nullptr);
    ~Devices() { if (set != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(set); }
};
struct DeviceKey {
    HKEY key;
    ~DeviceKey() { if (key != INVALID_HANDLE_VALUE) RegCloseKey(key); }
};
std::optional<std::wstring> value(HKEY key, const wchar_t* name) {
    wchar_t buf[4096]{};
    DWORD size = sizeof(buf);
    LSTATUS status = RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, buf, &size);
    if (status == ERROR_FILE_NOT_FOUND) return {};
    if (status != ERROR_SUCCESS) throw static_cast<DWORD>(status);
    return buf;
}
void setValue(HKEY key, const wchar_t* name, const std::wstring& text) {
    LSTATUS status = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(text.c_str()),
        static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS) throw static_cast<DWORD>(status);
}

struct PortDatabase {
    HCOMDB db{};
    PortDatabase() {
        const auto status = ComDBOpen(&db);
        if (status != ERROR_SUCCESS) throw static_cast<DWORD>(status);
    }
    ~PortDatabase() { ComDBClose(db); }
};

enum class PortUse { Free, Occupied, Reserved, Current, Unknown };
constexpr unsigned maxSelectedPort = 256;

PortUse dosPortUse(const std::wstring& name) {
    wchar_t target[1024];
    if (QueryDosDeviceW(name.c_str(), target, _countof(target))) return PortUse::Occupied;
    const auto error = GetLastError();
    if (error == ERROR_INSUFFICIENT_BUFFER) return PortUse::Occupied;
    return error == ERROR_FILE_NOT_FOUND ? PortUse::Free : PortUse::Unknown;
}

bool portMapped(const std::wstring& name) { return dosPortUse(name) == PortUse::Occupied; }

std::wstring comName(unsigned number) { return L"COM" + std::to_wstring(number); }

PortUse classifyPort(bool current, PortUse dos, bool databaseRead, bool reserved) {
    if (current) return PortUse::Current;
    if (dos != PortUse::Free) return dos;
    if (!databaseRead) return PortUse::Unknown;
    return reserved ? PortUse::Reserved : PortUse::Free;
}

struct PortAvailability {
    std::array<PortUse, maxSelectedPort> uses{};
    unsigned current = 0;
    bool databaseRead = false;

    PortUse at(unsigned number) const {
        if (!number) return PortUse::Unknown;
        if (number == current) return PortUse::Current;
        return number <= uses.size() ? uses[number - 1] : PortUse::Unknown;
    }
    unsigned firstFree() const {
        const auto first = std::find(uses.begin(), uses.end(), PortUse::Free);
        return first == uses.end() ? 0 : static_cast<unsigned>(first - uses.begin() + 1);
    }
};

PortAvailability readPortAvailability(const std::wstring& current) {
    PortAvailability result;
    if (!current.empty()) result.current = wcstoul(current.c_str() + 3, nullptr, 10);
    std::array<BYTE, maxSelectedPort> reservations{};
    try {
        PortDatabase database;
        result.databaseRead = ComDBGetCurrentPortUsage(database.db, reservations.data(),
            static_cast<DWORD>(reservations.size()), CDB_REPORT_BYTES, nullptr) == ERROR_SUCCESS;
    } catch (DWORD) {
        // Still report ports with a live mapping when the reservation database is unavailable.
    }
    for (unsigned number = 1; number <= result.uses.size(); ++number)
        result.uses[number - 1] = classifyPort(number == result.current, dosPortUse(comName(number)),
            result.databaseRead, reservations[number - 1] != 0);
    return result;
}

std::wstring baseName(std::wstring name) {
    const auto suffix = name.rfind(L" (");
    if (suffix != name.npos && name.size() >= suffix + 7 && name.back() == L')' &&
        !_wcsnicmp(name.c_str() + suffix + 2, L"COM", 3) &&
        name.find_first_not_of(L"0123456789", suffix + 5) == name.size() - 1) {
        name.erase(suffix);
    }
    return name;
}
struct Editor {
    Devices devices;
    SP_DEVINFO_DATA dev{sizeof(dev)};
    std::wstring id, port, friendly;
    bool backedUp = false, external = false;
    bool planVirtual = false, saveError = false;
    unsigned preferred = 0;
    PortAvailability availability;
    SIZE minimumWindow{};

    std::wstring readFriendly() {
        wchar_t buf[4096]{};
        if (SetupDiGetDeviceRegistryPropertyW(devices.set, &dev, SPDRP_FRIENDLYNAME, nullptr,
            reinterpret_cast<BYTE*>(buf), sizeof(buf), nullptr)) return buf;
        DWORD err = GetLastError();
        if (err == ERROR_INVALID_DATA || err == ERROR_FILE_NOT_FOUND) return {};
        throw err;
    }
    void open(const wchar_t* instance) {
        id = instance;
        external = !_wcsicmp(id.c_str(), rezoUsbIpDeviceId);
        if (!external && !physicalPortId(id)) throw DWORD(ERROR_INVALID_PARAMETER);
        if (devices.set == INVALID_HANDLE_VALUE || !SetupDiOpenDeviceInfoW(devices.set, instance, nullptr, 0, &dev))
            throw GetLastError();
        if (!IsEqualGUID(dev.ClassGuid, GUID_DEVCLASS_PORTS)) throw DWORD(ERROR_INVALID_PARAMETER);
        DeviceKey key{SetupDiOpenDevRegKey(devices.set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE)};
        if (key.key == INVALID_HANDLE_VALUE) throw GetLastError();
        port = value(key.key, L"PortName").value_or(L"");
        if (port.size() < 4 || port.compare(0,3,L"COM") || port.find_first_not_of(L"0123456789",3) != port.npos)
            throw DWORD(ERROR_INVALID_PARAMETER);
        friendly = readFriendly();
        backedUp = value(key.key, backupName).has_value();
    }
    void setFriendly(const std::wstring& name) {
        const auto bytes = name.empty() ? nullptr : reinterpret_cast<const BYTE*>(name.c_str());
        const auto size = bytes ? static_cast<DWORD>((name.size() + 1) * sizeof(wchar_t)) : 0;
        if (!SetupDiSetDeviceRegistryPropertyW(devices.set, &dev, SPDRP_FRIENDLYNAME, bytes, size))
            throw GetLastError();
        if (readFriendly() != name) throw DWORD(ERROR_WRITE_FAULT);
    }

    void restart(HKEY key, const std::wstring& expected) {
        SP_PROPCHANGE_PARAMS change{};
        change.ClassInstallHeader = {sizeof(SP_CLASSINSTALL_HEADER), DIF_PROPERTYCHANGE};
        change.StateChange = DICS_PROPCHANGE;
        change.Scope = DICS_FLAG_GLOBAL;
        if (!SetupDiSetClassInstallParamsW(devices.set, &dev, &change.ClassInstallHeader, sizeof(change)) ||
            !SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, devices.set, &dev))
            throw GetLastError();
        SP_DEVINSTALL_PARAMS_W params{sizeof(params)};
        if (!SetupDiGetDeviceInstallParamsW(devices.set, &dev, &params)) throw GetLastError();
        if (params.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)) throw DWORD(ERROR_BUSY);
        for (unsigned attempt = 0; attempt < 40; ++attempt) {
            ULONG flags = 0, problem = 0;
            DEVINST current{};
            if (CM_Locate_DevNodeW(&current, id.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
                CM_Get_DevNode_Status(&flags, &problem, current, 0) == CR_SUCCESS &&
                (flags & DN_STARTED) && !problem && portMapped(expected) && value(key, L"PortName") == expected)
                return;
            Sleep(50);
        }
        throw DWORD(ERROR_DEVICE_NOT_CONNECTED);
    }

    void changePort(HWND dialog, HKEY key, const std::wstring& nextPort, const std::wstring& nextName) {
        const auto nextNumber = wcstoul(nextPort.c_str() + 3, nullptr, 10);
        const auto oldNumber = wcstoul(port.c_str() + 3, nullptr, 10);
        if (portMapped(nextPort)) throw DWORD(ERROR_ALREADY_ASSIGNED);
        PortDatabase database;
        LSTATUS status = ComDBClaimPort(database.db, nextNumber, FALSE, nullptr);
        if (status != ERROR_SUCCESS) throw static_cast<DWORD>(status);
        bool portWritten = false;
        try {
            if (portMapped(nextPort) || value(key, L"PortName") != port) throw DWORD(ERROR_RETRY);
            if (!external) {
                if (HWND parent = FindWindowW(L"#32770", rezoWindowTitle)) {
                    COPYDATASTRUCT request{pauseForPortChange, 0, nullptr};
                    DWORD_PTR acknowledged = 0;
                    if (!SendMessageTimeoutW(parent, WM_COPYDATA, reinterpret_cast<WPARAM>(dialog),
                            reinterpret_cast<LPARAM>(&request), SMTO_ABORTIFHUNG | SMTO_BLOCK, 3000, &acknowledged) ||
                        !acknowledged) throw DWORD(ERROR_BUSY);
                }
            }
            setValue(key, L"PortName", nextPort);
            portWritten = true;
            setFriendly(nextName);
            restart(key, nextPort);
            if (external) setValue(key, preferredPort, nextPort);
        } catch (DWORD error) {
            if (portWritten) {
                try {
                    setValue(key, L"PortName", port);
                    setFriendly(friendly);
                    restart(key, port);
                } catch (DWORD) { throw DWORD(ERROR_RECOVERY_FAILURE); }
            }
            ComDBReleasePort(database.db, nextNumber);
            throw error;
        }
        if (!portMapped(port)) ComDBReleasePort(database.db, oldNumber);
    }

    void save(HWND dialog, const std::wstring& input, unsigned number, bool restore) {
        DEVINST present{};
        if (CM_Locate_DevNodeW(&present, id.data(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS || present != dev.DevInst)
            throw DWORD(ERROR_DEVICE_NOT_CONNECTED);
        DeviceKey key{SetupDiOpenDevRegKey(devices.set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE | KEY_SET_VALUE)};
        if (key.key == INVALID_HANDLE_VALUE) throw GetLastError();
        if (value(key.key, L"PortName") != port || readFriendly() != friendly) throw DWORD(ERROR_RETRY);
        const auto backup = value(key.key, backupName);
        const auto nextPort = restore ? port : comName(number);
        std::wstring wanted;
        if (restore) {
            if (!backup) throw DWORD(ERROR_NOT_FOUND);
            wanted = *backup;
            auto base = baseName(wanted);
            if (base != wanted) wanted = base + L" (" + port + L")";
        } else {
            const auto first = input.find_first_not_of(L" \t");
            if (first == input.npos) throw DWORD(ERROR_INVALID_NAME);
            wanted = baseName(input.substr(first, input.find_last_not_of(L" \t") - first + 1));
            if (wanted.empty() || wanted.find_first_of(L"\r\n\t") != wanted.npos) throw DWORD(ERROR_INVALID_NAME);
            wanted += L" (" + nextPort + L")";
        }
        if (!restore && !backup && baseName(wanted) != baseName(friendly))
            setValue(key.key, backupName, friendly);
        if (nextPort != port) changePort(dialog, key.key, nextPort, wanted);
        else if (wanted != friendly) setFriendly(wanted);
        if (restore) {
            auto status = RegDeleteValueW(key.key, backupName);
            if (status != ERROR_SUCCESS) throw static_cast<DWORD>(status);
        }
    }
};

unsigned selectedPort(HWND dialog) {
    const auto combo = GetDlgItem(dialog, IDC_PORT_NUMBER);
    const auto row = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if (row == CB_ERR) return 0;
    const auto number = SendMessageW(combo, CB_GETITEMDATA, row, 0);
    return number > 0 ? static_cast<unsigned>(number) : 0;
}

bool selectPort(HWND dialog, unsigned number) {
    if (!number) return false;
    const auto combo = GetDlgItem(dialog, IDC_PORT_NUMBER);
    const auto count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (LRESULT row = 0; row < count; ++row) {
        if (SendMessageW(combo, CB_GETITEMDATA, row, 0) != number) continue;
        return SendMessageW(combo, CB_SETCURSEL, row, 0) != CB_ERR;
    }
    return false;
}

bool canChoose(PortUse use) { return use == PortUse::Free || use == PortUse::Current; }

void updatePortSelection(HWND dialog, Editor& editor) {
    const auto number = selectedPort(dialog);
    const auto use = editor.availability.at(number);
    const wchar_t* note = L"Выберите номер COM-порта.";
    switch (use) {
    case PortUse::Current: note = L"Этот номер уже назначен выбранному устройству."; break;
    case PortUse::Free: note = L"Этот номер можно назначить."; break;
    case PortUse::Occupied: note = L"Этот номер используется другим портом."; break;
    case PortUse::Reserved: note = L"Windows зарезервировала этот номер. Выберите свободный."; break;
    case PortUse::Unknown: if (number) note = L"Не удалось подтвердить, что этот номер свободен."; break;
    }
    editor.saveError = false;
    SetDlgItemTextW(dialog, IDC_PORT_NOTE, note);
    EnableWindow(GetDlgItem(dialog, IDOK), canChoose(use));
}

void renderPortList(HWND dialog, Editor& editor, unsigned requested) {
    const auto combo = GetDlgItem(dialog, IDC_PORT_NUMBER);
    const auto& available = editor.availability;
    constexpr const wchar_t* labels[]{L"Свободен", L"Занят", L"Зарезервирован", L"Текущий", L"Статус неизвестен"};
    SendMessageW(combo, WM_SETREDRAW, FALSE, 0);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    const auto add = [&](unsigned number) {
        const auto label = comName(number) + L"  ·  " + labels[static_cast<unsigned>(available.at(number))];
        const auto row = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        if (row >= 0) SendMessageW(combo, CB_SETITEMDATA, row, number);
    };
    for (unsigned number = 1; number <= maxSelectedPort; ++number) add(number);
    if (available.current > maxSelectedPort) add(available.current);
    if (!selectPort(dialog, requested) && !selectPort(dialog, available.current))
        selectPort(dialog, available.firstFree());
    SendMessageW(combo, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(combo, nullptr, FALSE);
    EnableWindow(GetDlgItem(dialog, IDC_PORT_FIRST_FREE), available.firstFree() != 0);
    if (available.databaseRead) {
        const auto total = [&](PortUse use) { return std::count(available.uses.begin(), available.uses.end(), use); };
        const auto summary = L"Свободно: " + std::to_wstring(total(PortUse::Free)) + L"    Занято: " +
            std::to_wstring(total(PortUse::Occupied)) + L"    Зарезервировано: " + std::to_wstring(total(PortUse::Reserved));
        SetDlgItemTextW(dialog, IDC_PORT_SUMMARY, summary.c_str());
    } else {
        SetDlgItemTextW(dialog, IDC_PORT_SUMMARY, L"Windows не предоставила список резервов. Нажмите «Обновить».");
    }
    updatePortSelection(dialog, editor);
}

void refreshPortList(HWND dialog, Editor& editor, unsigned requested) {
    editor.availability = readPortAvailability(editor.port);
    renderPortList(dialog, editor, requested);
}

SIZE portDialogExtra(HWND dialog) {
    RECT client{}, base{0, 0, 404, 215};
    GetClientRect(dialog, &client);
    MapDialogRect(dialog, &base);
    return {(std::max)(0L, client.right - base.right), (std::max)(0L, client.bottom - base.bottom)};
}

void layoutPortDialog(HWND dialog) {
    const auto extra = portDialogExtra(dialog);
    RECT widthLimit{0, 0, 165, 0};
    MapDialogRect(dialog, &widthLimit);
    const auto wider = (std::min)(extra.cx, widthLimit.right);
    const auto margin = (extra.cx - wider) / 2;
    auto place = [&](int id, RECT bounds, LONG shiftX, LONG shiftY, LONG width = 0) {
        MapDialogRect(dialog, &bounds);
        SetWindowPos(GetDlgItem(dialog, id), nullptr, bounds.left + shiftX, bounds.top + shiftY,
            bounds.right - bounds.left + width, bounds.bottom - bounds.top,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
    };
    place(IDC_NAME_CONTEXT, {18, 11, 386, 30}, margin, 0, wider);
    place(IDC_PORT_NAME_LABEL, {18, 45, 386, 57}, margin, 0, wider);
    place(IDC_PORT_NAME, {21, 64, 383, 77}, margin, 0, wider);
    place(IDC_PORT_SETUP_HINT, {18, 47, 386, 73}, margin, 0, wider);
    place(IDC_PORT_NUMBER_LABEL, {18, 91, 386, 103}, margin, 0, wider);
    place(IDC_PORT_NUMBER, {18, 109, 210, 254}, margin, 0, wider);
    place(IDC_PORT_FIRST_FREE, {217, 109, 312, 125}, margin + wider, 0);
    place(IDC_PORT_REFRESH, {320, 109, 386, 125}, margin + wider, 0);
    place(IDC_PORT_NOTE, {18, 135, 386, 155}, margin, 0, wider);
    place(IDC_PORT_SUMMARY, {18, 157, 386, 173}, margin, 0, wider);
    place(IDC_RESTORE_NAME, {18, 188, 131, 204}, margin, extra.cy);
    place(IDCANCEL, {228, 188, 293, 204}, margin + wider, extra.cy);
    place(IDOK, {301, 188, 386, 204}, margin + wider, extra.cy);
    RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE);
}

INT_PTR CALLBACK nameDialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    auto editor = reinterpret_cast<Editor*>(GetWindowLongPtrW(h, DWLP_USER));
    if (msg == WM_INITDIALOG) {
        Ui::windowFrame(h);
        Ui::styleEdit(GetDlgItem(h, IDC_PORT_NAME));
        RECT comboHeight{0, 0, 16, 16};
        MapDialogRect(h, &comboHeight);
        Ui::styleCombo(GetDlgItem(h, IDC_PORT_NUMBER), comboHeight.bottom, Ui::background);
        for (int id : {IDC_RESTORE_NAME, IDC_PORT_FIRST_FREE, IDC_PORT_REFRESH, IDOK, IDCANCEL})
            Ui::styleButton(GetDlgItem(h, id));
        SendMessageW(h, DM_SETDEFID, IDOK, 0);
        editor = reinterpret_cast<Editor*>(l);
        SetWindowLongPtrW(h, DWLP_USER, l);
        RECT bounds{};
        GetWindowRect(h, &bounds);
        editor->minimumWindow = {bounds.right - bounds.left, bounds.bottom - bounds.top};
        layoutPortDialog(h);
        const auto name = baseName(editor->friendly);
        auto context = name.empty() ? editor->port : name + L"  ·  " + editor->port;
        if (context.empty()) context = L"Виртуальный порт USB/IP";
        SetDlgItemTextW(h, IDC_NAME_CONTEXT, context.c_str());
        SendDlgItemMessageW(h, IDC_PORT_NAME, EM_SETLIMITTEXT, 160, 0);
        SetDlgItemTextW(h, IDC_PORT_NAME, baseName(editor->friendly).c_str());
        if (editor->external) SetWindowTextW(h, L"Виртуальный COM");
        if (editor->planVirtual) {
            for (int id : {IDC_PORT_NAME_LABEL, IDC_PORT_NAME, IDC_RESTORE_NAME}) ShowWindow(GetDlgItem(h, id), SW_HIDE);
            ShowWindow(GetDlgItem(h, IDC_PORT_SETUP_HINT), SW_SHOW);
            SetDlgItemTextW(h, IDOK, L"Подключить");
        }
        EnableWindow(GetDlgItem(h, IDC_RESTORE_NAME), editor->backedUp);
        refreshPortList(h, *editor, editor->preferred);
        const auto focus = GetDlgItem(h, editor->planVirtual ? IDC_PORT_NUMBER : IDC_PORT_NAME);
        SetFocus(focus);
        if (!editor->planVirtual) SendMessageW(focus, EM_SETSEL, static_cast<WPARAM>(-1), 0);
        return FALSE;
    }
    if (msg == WM_GETMINMAXINFO && editor) {
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {editor->minimumWindow.cx, editor->minimumWindow.cy};
        return TRUE;
    }
    if (msg == WM_SIZE && editor && w != SIZE_MINIMIZED) {
        layoutPortDialog(h);
        return TRUE;
    }
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(h, &ps);
        RECT client{};
        GetClientRect(h, &client);
        Ui::fill(dc, client, Ui::background);
        RECT sections{0, 38, 0, 177};
        MapDialogRect(h, &sections);
        sections.bottom += portDialogExtra(h).cy;
        Ui::fill(dc, {0, 0, client.right, sections.top}, Ui::toolbar);
        Ui::fill(dc, {0, sections.top, client.right, sections.top + 1}, Ui::divider);
        Ui::fill(dc, {0, sections.bottom, client.right, client.bottom}, Ui::toolbar);
        Ui::fill(dc, {0, sections.bottom, client.right, sections.bottom + 1}, Ui::divider);
        if (editor && !editor->planVirtual) Ui::inputFrame(h, dc, IDC_PORT_NAME, Ui::field, 4);
        EndPaint(h, &ps);
        return TRUE;
    }
    if (msg == WM_DRAWITEM) {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (item.CtlType == ODT_COMBOBOX) { Ui::drawComboItem(item); return TRUE; }
        if (item.CtlType != ODT_BUTTON) return FALSE;
        Ui::drawButton(item, Ui::toolbar, item.CtlID == IDOK);
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT ||
        msg == WM_CTLCOLORLISTBOX || msg == WM_CTLCOLORBTN) {
        const auto dc = reinterpret_cast<HDC>(w);
        const auto child = reinterpret_cast<HWND>(l);
        const bool header = child == GetDlgItem(h, IDC_NAME_CONTEXT);
        const bool darkField = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX;
        const auto backdrop = darkField ? Ui::field : header ? Ui::toolbar : Ui::background;
        const auto brush = Ui::controlColor(msg, dc, child, backdrop);
        if (header) SetTextColor(dc, Ui::text);
        if (editor && GetDlgCtrlID(child) == IDC_PORT_NOTE) {
            const auto use = editor->availability.at(selectedPort(h));
            const auto ink = editor->saveError ? RGB(251, 171, 164) :
                use == PortUse::Free ? Ui::live : use == PortUse::Current ? Ui::accent : Ui::muted;
            SetTextColor(dc, ink);
        }
        return brush;
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(w) == IDCANCEL)) {
        EndDialog(h, IDCANCEL); return TRUE;
    }
    if (msg == WM_COMMAND && editor) {
        switch (LOWORD(w)) {
        case IDC_PORT_NUMBER:
            if (HIWORD(w) == CBN_DROPDOWN) Ui::fitComboList(GetDlgItem(h, IDC_PORT_NUMBER));
            if (HIWORD(w) == CBN_SELCHANGE) updatePortSelection(h, *editor);
            return TRUE;
        case IDC_PORT_REFRESH:
            refreshPortList(h, *editor, selectedPort(h));
            return TRUE;
        case IDC_PORT_FIRST_FREE:
            selectPort(h, editor->availability.firstFree());
            updatePortSelection(h, *editor);
            return TRUE;
        }
    }
    if (msg == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDC_RESTORE_NAME)) {
        wchar_t input[4096]{};
        GetDlgItemTextW(h, IDC_PORT_NAME, input, 4096);
        const bool restore = LOWORD(w) == IDC_RESTORE_NAME;
        const auto number = selectedPort(h);
        if (!restore) {
            if (!canChoose(editor->availability.at(number))) return TRUE;
            const auto fresh = readPortAvailability(editor->port);
            if (!canChoose(fresh.at(number))) {
                editor->availability = fresh;
                renderPortList(h, *editor, number);
                SetFocus(GetDlgItem(h, IDC_PORT_NUMBER));
                return TRUE;
            }
            if (editor->planVirtual) {
                editor->preferred = number;
                EndDialog(h, IDOK);
                return TRUE;
            }
        }
        try {
            editor->save(h, input, number, restore);
            EndDialog(h, IDOK);
        } catch (DWORD err) {
            auto message = systemMessage(err);
            if (err == ERROR_INVALID_NAME) message = L"Введите название устройства.";
            if (err == ERROR_ALREADY_ASSIGNED || err == ERROR_SHARING_VIOLATION)
                message = L"Этот номер COM уже занят или зарезервирован.";
            if (err == ERROR_BUSY)
                message = L"Не удалось перезапустить порт. Закройте программы, использующие его, и повторите попытку.";
            if (err == ERROR_RECOVERY_FAILURE)
                message = L"Windows не восстановила прежний порт. Переподключите устройство и проверьте номер.";
            if (err == ERROR_ALREADY_ASSIGNED || err == ERROR_SHARING_VIOLATION || err == ERROR_RETRY)
                refreshPortList(h, *editor, number);
            editor->saveError = true;
            SetDlgItemTextW(h, IDC_PORT_NOTE, message.c_str());
        }
        return TRUE;
    }
    return FALSE;
}
}

int editDeviceName(HINSTANCE instance, const wchar_t* id) {
    try {
        Editor editor;
        editor.open(id);
        auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_PORT_NAME), nullptr, nameDialog,
                                      reinterpret_cast<LPARAM>(&editor));
        return result == -1 ? static_cast<int>(GetLastError()) : ERROR_SUCCESS;
    } catch (DWORD err) { return static_cast<int>(err); }
}

std::optional<unsigned> chooseVirtualCom(HINSTANCE instance, HWND owner, unsigned preferred) {
    Editor editor;
    DEVINST device{};
    auto id = std::wstring(rezoUsbIpDeviceId);
    if (CM_Locate_DevNodeW(&device, id.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
        try { editor.open(id.c_str()); }
        catch (DWORD) { editor.port.clear(); editor.friendly.clear(); }
    }
    editor.external = editor.planVirtual = true;
    editor.preferred = preferred;
    const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_PORT_NAME), owner, nameDialog,
        reinterpret_cast<LPARAM>(&editor));
    if (result == IDOK) return editor.preferred;
    return {};
}

DWORD setRezoUsbIpNumber(unsigned number) {
    if (!number || number > 256) return ERROR_INVALID_PARAMETER;
    try {
        Editor editor;
        editor.open(rezoUsbIpDeviceId);
        const auto port = L"COM" + std::to_wstring(number);
        if (editor.port == port) return ERROR_SUCCESS;
        DeviceKey key{SetupDiOpenDevRegKey(editor.devices.set, &editor.dev, DICS_FLAG_GLOBAL, 0,
            DIREG_DEV, KEY_QUERY_VALUE | KEY_SET_VALUE)};
        if (key.key == INVALID_HANDLE_VALUE) return GetLastError();
        const auto name = editor.friendly.empty() ? L"USB Serial Device" : baseName(editor.friendly);
        editor.changePort(nullptr, key.key, port, name + L" (" + port + L")");
        return ERROR_SUCCESS;
    } catch (DWORD error) { return error; }
}
