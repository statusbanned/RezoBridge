#include "legacy_settings.hpp"
#include "legacy_makcu.hpp"
#include "config.hpp"
#include "resource.h"
#include "ui_theme.hpp"

namespace {
constexpr wchar_t versionKey[] = L"OldVersionReply";
constexpr size_t maxReplyBytes = 480;
constexpr std::string_view makcuReply = "km.MAKCU";
enum class Profile { Kmbox = 0, Custom = 1, Makcu = 2 };
struct Options {
    Profile profile = Profile::Kmbox;
    LegacyMakcu::VersionSuffix suffix = LegacyMakcu::VersionSuffix::Prompt;
    std::string text;
};

int hexValue(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

Options loadOptions() {
    const auto saved = configText(versionKey);
    if (saved.size() < 2 || saved.size() % 2 || saved[0] < L'0' || saved[0] > L'2' ||
        saved[1] < L'0' || saved[1] > L'2') return {};
    Options options{static_cast<Profile>(saved[0] - L'0'), static_cast<LegacyMakcu::VersionSuffix>(saved[1] - L'0'), {}};
    for (size_t i = 2; i < saved.size(); i += 2) {
        const int high = hexValue(saved[i]), low = hexValue(saved[i + 1]);
        if (high < 0 || low < 0) return {};
        options.text += static_cast<char>(16 * high + low);
    }
    return options;
}

DWORD saveOptions(const Options& options) {
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring value{static_cast<wchar_t>(L'0' + static_cast<unsigned>(options.profile)),
        static_cast<wchar_t>(L'0' + static_cast<unsigned>(options.suffix))};
    for (unsigned char byte : options.text) {
        value += hex[byte >> 4];
        value += hex[byte & 15];
    }
    return setConfigText(versionKey, value);
}

std::wstring widen(std::string_view text) {
    if (text.empty()) return {};
    const int bytes = static_cast<int>(text.size());
    const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    if (!chars) return {};
    std::wstring wide(chars, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, wide.data(), chars);
    return wide;
}

Profile selectedProfile(HWND h) {
    const auto row = SendDlgItemMessageW(h, IDC_OLD_PRESET, CB_GETCURSEL, 0, 0);
    if (row == CB_ERR) return Profile::Kmbox;
    return static_cast<Profile>(SendDlgItemMessageW(h, IDC_OLD_PRESET, CB_GETITEMDATA, row, 0));
}

void updateFields(HWND h) {
    const bool custom = selectedProfile(h) == Profile::Custom;
    EnableWindow(GetDlgItem(h, IDC_OLD_REPLY), custom);
    SetDlgItemTextW(h, IDC_OLD_REPLY_NOTE, custom
        ? L"Поддерживаются \\r, \\n, \\t и \\\\."
        : L"");
}

INT_PTR CALLBACK optionsDialog(HWND h, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_INITDIALOG: {
        const auto options = loadOptions();
        Ui::windowFrame(h);
        RECT height{0, 0, 0, 15};
        MapDialogRect(h, &height);
        for (int id : {IDC_OLD_PRESET, IDC_OLD_SUFFIX})
            Ui::styleCombo(GetDlgItem(h, id), height.bottom, Ui::background);
        auto kmbox = widen(LegacyMakcu::presetVersion);
        const auto tab = kmbox.find(L'\t');
        if (tab != kmbox.npos) kmbox.replace(tab, 1, L"\\t");
        const auto makcu = widen(makcuReply);
        const struct { Profile profile; const wchar_t* name; } profiles[]{
            {Profile::Kmbox, kmbox.c_str()}, {Profile::Makcu, makcu.c_str()}, {Profile::Custom, L"Custom"}
        };
        for (const auto& item : profiles) {
            const auto row = SendDlgItemMessageW(h, IDC_OLD_PRESET, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item.name));
            if (row < 0) continue;
            SendDlgItemMessageW(h, IDC_OLD_PRESET, CB_SETITEMDATA, row, static_cast<LPARAM>(item.profile));
            if (item.profile == options.profile) SendDlgItemMessageW(h, IDC_OLD_PRESET, CB_SETCURSEL, row, 0);
        }
        for (const auto suffix : {L"\\r\\n>>>", L"\\r\\n", L"none"})
            SendDlgItemMessageW(h, IDC_OLD_SUFFIX, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(suffix));
        SendDlgItemMessageW(h, IDC_OLD_SUFFIX, CB_SETCURSEL, static_cast<WPARAM>(options.suffix), 0);
        Ui::styleEdit(GetDlgItem(h, IDC_OLD_REPLY));
        SendDlgItemMessageW(h, IDC_OLD_REPLY, EM_SETLIMITTEXT, maxReplyBytes, 0);
        SetDlgItemTextW(h, IDC_OLD_REPLY, widen(options.text).c_str());
        for (int id : {IDOK, IDCANCEL}) Ui::styleButton(GetDlgItem(h, id));
        SendMessageW(h, DM_SETDEFID, IDOK, 0);
        updateFields(h);
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case IDC_OLD_PRESET:
            if (HIWORD(w) == CBN_SELCHANGE) updateFields(h);
            return TRUE;
        case IDOK: {
            wchar_t wide[maxReplyBytes + 1]{};
            const int length = GetDlgItemTextW(h, IDC_OLD_REPLY, wide, _countof(wide));
            const int bytes = length ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, length,
                nullptr, 0, nullptr, nullptr) : 0;
            const auto suffix = SendDlgItemMessageW(h, IDC_OLD_SUFFIX, CB_GETCURSEL, 0, 0);
            if ((length && !bytes) || bytes > static_cast<int>(maxReplyBytes) || suffix == CB_ERR) {
                SetDlgItemTextW(h, IDC_OLD_REPLY_NOTE, L"Ответ должен занимать не более 480 байт UTF-8.");
                return TRUE;
            }
            Options options{selectedProfile(h), static_cast<LegacyMakcu::VersionSuffix>(suffix), std::string(bytes, '\0')};
            if (bytes) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, length,
                options.text.data(), bytes, nullptr, nullptr);
            if (saveOptions(options) != ERROR_SUCCESS) {
                SetDlgItemTextW(h, IDC_OLD_REPLY_NOTE, L"Windows не удалось сохранить настройки в INI.");
                return TRUE;
            }
            EndDialog(h, IDOK);
            return TRUE;
        }
        case IDCANCEL: EndDialog(h, IDCANCEL); return TRUE;
        }
        break;
    case WM_CLOSE: EndDialog(h, IDCANCEL); return TRUE;
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(l);
        if (item.CtlType == ODT_COMBOBOX) Ui::drawComboItem(item);
        else if (item.CtlType == ODT_BUTTON) Ui::drawButton(item, Ui::background, item.CtlID == IDOK);
        else return FALSE;
        return TRUE;
    }
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(h, &paint);
        RECT area{};
        GetClientRect(h, &area);
        Ui::fill(dc, area, Ui::background);
        Ui::inputFrame(h, dc, IDC_OLD_REPLY, Ui::field);
        EndPaint(h, &paint);
        return TRUE;
    }
    case WM_CTLCOLORDLG: case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN: {
        const auto child = reinterpret_cast<HWND>(l);
        const auto id = GetDlgCtrlID(child);
        const auto backdrop = id == IDC_OLD_REPLY ? (IsWindowEnabled(child) ? Ui::field : Ui::surface) :
            message == WM_CTLCOLORLISTBOX ? Ui::field : Ui::background;
        return Ui::controlColor(message, reinterpret_cast<HDC>(w), child, backdrop);
    }
    }
    return FALSE;
}
}

std::string savedOldVersionReply() {
    const auto options = loadOptions();
    switch (options.profile) {
    case Profile::Custom: return LegacyMakcu::versionReply(LegacyMakcu::decodeCustomVersion(options.text), options.suffix);
    case Profile::Makcu: return LegacyMakcu::versionReply(makcuReply, options.suffix);
    case Profile::Kmbox: return LegacyMakcu::versionReply(LegacyMakcu::presetVersion, options.suffix);
    }
    return {};
}

bool editOldVersionReply(HWND owner) {
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_OLD_OPTIONS), owner, optionsDialog, 0) == IDOK;
}
