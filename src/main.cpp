#include "bridge.hpp"
#include "usbip.hpp"
#include "port_name.hpp"
#include "usbip_setup.hpp"
#include "config.hpp"
#include "resource.h"
#include "ui_theme.hpp"
#include "ui_paint_buffer.hpp"
#include "input_bindings.hpp"
#include "binding_diagram.hpp"
#include "stick_pad.hpp"
#include "legacy_makcu.hpp"
#include "legacy_settings.hpp"
#include <windowsx.h>
#include <commctrl.h>
#include <setupapi.h>
#include <devguid.h>
#include <dbt.h>
#include <shellapi.h>
#include <cfgmgr32.h>
#include <algorithm>
#include <cwchar>
#include <deque>
#include <exception>
#include <future>
#include <richedit.h>

namespace {
Handle nameEditor, usbIpSetup;
std::future<DWORD> usbIpAttach;
std::wstring portBeforeEdit;
bool usbIpStartup = false, autoStartPending = false;
constexpr wchar_t resetInputsKey[] = L"StickResetInputs";
constexpr wchar_t resetModeKey[] = L"StickResetOnIdle";
constexpr wchar_t controllerPollKey[] = L"ControllerPollIntervalMs";
constexpr wchar_t restrictedSpeedKey[] = L"RestrictedMaxSpeed";
constexpr wchar_t mouseLimitKey[] = L"MousePixelLimit";
constexpr wchar_t mouseCommandKey[] = L"MouseMoveCommand";
constexpr wchar_t mouseCustomKey[] = L"MouseCustomCommand";
constexpr wchar_t mouseModeKey[] = L"MouseMode";
constexpr unsigned mouseButtonMask = 0x1f;
struct Port { std::wstring id, name, label; bool working; };
std::vector<Port> choices;
Port externalPort;
bool resumeAfterPortEdit = false;
std::wstring chosen, activeName;
HWND window;
HFONT mono;
HFONT pageFont, brandFont;
SIZE minimum{};
std::unique_ptr<UsbIpServer> usbIp;
enum class MakcuMode : DWORD { V4, Old, Net };
KmboxNetEndpoint netEndpoint;
KmboxNetEndpoint targetEndpoint{L"", 0, L""};
bool netTarget = false;
constexpr int targetFields[]{IDC_TARGET_IP_LABEL, IDC_TARGET_IP, IDC_TARGET_PORT_LABEL, IDC_TARGET_PORT,
    IDC_TARGET_UUID_LABEL, IDC_TARGET_UUID, IDC_TARGET_SAVE};
constexpr const wchar_t* targetTypeKey = L"TargetNet";
struct NetField { int caption, value, copy; LONG left, right; };
constexpr NetField netFields[]{
    {IDC_NET_IP_LABEL, IDC_NET_IP, IDC_NET_COPY_IP, 130, 274},
    {IDC_NET_PORT_LABEL, IDC_NET_PORT, IDC_NET_COPY_PORT, 282, 416},
    {IDC_NET_UUID_LABEL, IDC_NET_UUID, IDC_NET_COPY_UUID, 424, 568},
};
constexpr UINT_PTR netCopyTimer = 3;
int copiedNetField = 0;
MakcuMode makcuMode = MakcuMode::V4;
constexpr int modeIds[]{IDC_MODE_V4, IDC_MODE_OLD, IDC_MODE_NET};
Bridge bridge;
InputBindings inputBindings;
InputBindings mouseBindings(sendBoundInput, mouseButtonMask);
bool mouseMode = false;
MouseMotion mouseMotion;
std::wstring mouseCustomCommand = L"move(x,y)";
constexpr const wchar_t* mouseCommands[]{L"km.move_now", L"km.move"};
int mouseCommandChoice = 1;
std::optional<uint64_t> shownMouseButtons;
bool capturingBinding = false, bindingDeliveryFailed = false;
uint64_t selectedResetInputs = ControllerState::defaultResetInputs;
bool resetOnIdle = true;
int displayedMotionInterval = -1;
bool scanNeeded = false;
WNDPROC commandProc = nullptr;
struct LogRow {
    long long us;
    TracePath path;
    std::string bytes;
    std::wstring message;
    std::string decoded;

    static constexpr size_t overhead = 64;
    size_t cost() const { return overhead + 4 * bytes.size() + message.size() + decoded.size(); }
};
struct LogStream {
    std::optional<size_t> row;
    unsigned long long nextOffset = 0;
};
std::deque<LogRow> logRows;
std::array<LogStream, 4> logStreams;
size_t logCost = 0, dirtyLogRow = 0;
// Rich Edit character offsets for the rendered prefix, including rows hidden by the filters.
std::vector<size_t> logOffsets{0};
enum class LogFormat { Both, Ascii, Hex };
enum class LogDirection { All, ToDevice, ToClient, ClientInput };
LogFormat logFormat = LogFormat::Ascii;
LogDirection logDirection = LogDirection::All;
enum class Page { Exchange, Settings, Stick, Bind };
Page page = Page::Exchange;
constexpr UINT_PTR controllerTimer = 2;
constexpr UINT defaultControllerPollMs = USER_TIMER_MINIMUM;
constexpr UINT maxControllerPollMs = 1000;
UINT controllerPollIntervalMs = defaultControllerPollMs;
constexpr DWORD standardBaud = 115200, highBaud = 4000000;
std::wstring shownBoundKeys;
constexpr int navIds[]{IDC_NAV_EXCHANGE, IDC_NAV_SETTINGS, IDC_NAV_STICK, IDC_NAV_BIND};
constexpr const wchar_t* pageTitles[]{L"Обмен", L"Настройки", L"Стик", L"Бинд"};
constexpr Ui::Icon navIcons[]{Ui::Icon::Exchange, Ui::Icon::Settings, Ui::Icon::Stick, Ui::Icon::Link};
std::future<bool> additiveTask;
std::optional<bool> additiveState;
std::wstring additiveDevice;
bool additiveWriting = false;
bool closeWhenSettingsFinish = false;

void updateAdditiveControls();
void layout();
void beginUsbIpSetup();
void appendLogMessage(const std::wstring& message);
void readAdditive(std::optional<bool> wanted = {});

std::wstring textValue(HKEY key, const wchar_t* sub, const wchar_t* name) {
    wchar_t buf[1024]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(key, sub, name, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}
void saveNumber(const wchar_t* name, DWORD n) { setConfigNumber(name, n); }

DWORD setting(const wchar_t* name, DWORD fallback) {
    const auto value = configNumber(name, fallback);
    return value <= MAXDWORD ? static_cast<DWORD>(value) : fallback;
}

DWORD savedBaud() { return setting(L"Baud", highBaud) == standardBaud ? standardBaud : highBaud; }
unsigned savedOldBaud() {
    return setting(L"OldClientBaud", standardBaud) == highBaud ? highBaud : standardBaud;
}

DWORD preferredCom() {
    const auto value = setting(L"VirtualCom", 4);
    return value >= 1 && value <= 256 ? value : 4;
}

bool usbIpBusy() { return usbIpAttach.valid() || usbIpSetup.value; }
void saveConnection(DWORD baud) {
    if (!netTarget) {
        setConfigText(L"Device", chosen);
        saveNumber(L"Baud", baud);
    }
    saveNumber(L"Enabled", 1);
}
HWND control(int id) { return GetDlgItem(window, id); }
void label(int id, const std::wstring& text) {
    const auto child = control(id);
    SetWindowTextW(child, text.c_str());
    if (id == IDC_STATUS) InvalidateRect(child, nullptr, FALSE);
}

std::wstring targetText(int id) {
    wchar_t value[32]{};
    GetDlgItemTextW(window, id, value, _countof(value));
    const std::wstring_view text(value);
    const auto begin = text.find_first_not_of(L" \t");
    if (begin == text.npos) return {};
    return std::wstring(text.substr(begin, text.find_last_not_of(L" \t") - begin + 1));
}

void saveTargetEndpoint() {
    const auto port = targetText(IDC_TARGET_PORT);
    const auto number = !port.empty() && port.find_first_not_of(L"0123456789") == port.npos
        ? wcstoul(port.c_str(), nullptr, 10) : 0;
    auto target = KmboxNetEndpoint{targetText(IDC_TARGET_IP), static_cast<unsigned>(number), targetText(IDC_TARGET_UUID)};
    validateKmboxNetEndpoint(target);
    auto status = setConfigText(L"TargetNetIp", target.ip);
    if (!status) status = setConfigNumber(L"TargetNetPort", target.port);
    if (!status) status = setConfigText(L"TargetNetUuid", target.uuid);
    if (status) throw Failure{L"Не удалось сохранить параметры Kmbox NET. " + systemMessage(status)};
    targetEndpoint = std::move(target);
}

void clearNetCopyFeedback() {
    if (!copiedNetField) return;
    const auto button = copiedNetField;
    copiedNetField = 0;
    label(button, L"Копировать");
    InvalidateRect(control(button), nullptr, FALSE);
}

void copyNetValue(const NetField& field) {
    const auto edit = control(field.value);
    const auto length = GetWindowTextLengthW(edit);
    if (!length) return;
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<size_t>(length) + 1) * sizeof(wchar_t));
    auto* value = memory ? static_cast<wchar_t*>(GlobalLock(memory)) : nullptr;
    bool copied = false;
    if (value) {
        const auto size = GetWindowTextW(edit, value, length + 1);
        GlobalUnlock(memory);
        if (size == length && OpenClipboard(window)) {
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
            CloseClipboard();
        }
    }
    if (!copied) {
        if (memory) GlobalFree(memory);
        MessageBoxW(window, L"Не удалось скопировать значение. Повторите попытку.", L"Копирование", MB_OK | MB_ICONWARNING);
        return;
    }
    clearNetCopyFeedback();
    copiedNetField = field.copy;
    label(field.copy, L"Скопировано");
    InvalidateRect(control(field.copy), nullptr, FALSE);
    if (!SetTimer(window, netCopyTimer, 1450, nullptr)) clearNetCopyFeedback();
}
void enable(int id, bool on) { EnableWindow(control(id), on); }

DWORD selectedBaud() {
    const auto index = SendMessageW(control(IDC_BAUD), CB_GETCURSEL, 0, 0);
    if (index == CB_ERR) return savedBaud();
    return static_cast<DWORD>(SendMessageW(control(IDC_BAUD), CB_GETITEMDATA, index, 0));
}

void loadBaud() {
    const auto saved = savedBaud();
    const auto combo = control(IDC_BAUD);
    for (const auto value : {standardBaud, highBaud}) {
        const auto text = std::to_wstring(value);
        const auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        if (index < 0) continue;
        SendMessageW(combo, CB_SETITEMDATA, index, value);
        if (value == saved) SendMessageW(combo, CB_SETCURSEL, index, 0);
    }
}

void refreshOldRates(bool afterStop = false) {
    if (const auto saved = bridge.oldBaudToSave.exchange(0)) {
        if (setConfigNumber(L"OldClientBaud", saved) != ERROR_SUCCESS)
            appendLogMessage(L"Не удалось сохранить скорость клиента old в INI.");
        else if (usbIp && makcuMode == MakcuMode::Old) usbIp->setDefaultBaud(saved);
    }
    if (makcuMode != MakcuMode::Old || (!bridge.active && !afterStop)) return;
    const auto baud = bridge.oldPhysicalBaud.load();
    if (!baud || baud == selectedBaud()) return;
    const auto combo = control(IDC_BAUD);
    const auto count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    for (LRESULT row = 0; row < count; ++row) {
        if (SendMessageW(combo, CB_GETITEMDATA, row, 0) != baud) continue;
        SendMessageW(combo, CB_SETCURSEL, row, 0);
        break;
    }
}

const wchar_t* controllerInputName(unsigned id) {
    static constexpr const wchar_t* names[]{
        L"A / ×", L"B / ○", L"X / □", L"Y / △", L"Крестовина ↑", L"Крестовина ↓",
        L"Крестовина ←", L"Крестовина →", L"LB / L1", L"RB / R1", L"LT / L2", L"RT / R2",
        L"Нажатие левого стика (LS / L3)", L"Нажатие правого стика (RS / R3)",
    };
    // Canonical IDs 12–15 are stick axes. The next button starts at ID 16.
    return names[id < 12 ? id : id - 4];
}

constexpr wchar_t leftBindingKey[] = L"LeftMouseGamepadInput";

std::wstring bindSetting(unsigned source, bool mouse) {
    return (mouse ? L"MouseInputBind" : L"InputBind") + std::to_wstring(source);
}

struct BindCard {
    unsigned source;
    Ui::GamepadIcon glyph;
};
constexpr BindCard bindCards[]{
    {10, Ui::GamepadIcon::Trigger}, {11, Ui::GamepadIcon::Trigger},
    {8, Ui::GamepadIcon::Bumper}, {9, Ui::GamepadIcon::Bumper},
    {16, Ui::GamepadIcon::Stick}, {3, Ui::GamepadIcon::Y},
    {4, Ui::GamepadIcon::Up}, {2, Ui::GamepadIcon::X},
    {6, Ui::GamepadIcon::Left}, {1, Ui::GamepadIcon::B},
    {7, Ui::GamepadIcon::Right}, {0, Ui::GamepadIcon::A},
    {5, Ui::GamepadIcon::Down}, {17, Ui::GamepadIcon::Stick},
};
constexpr int firstBindControl = IDC_BIND_LT;
static_assert(_countof(bindCards) == IDC_BIND_RS - firstBindControl + 1);
size_t controllerBindCard = IDC_BIND_A - firstBindControl;
size_t mouseBindCard = 0;
size_t& selectedBindCard() { return mouseMode ? mouseBindCard : controllerBindCard; }
constexpr const wchar_t* mouseButtonNames[]{L"Левая кнопка", L"Правая кнопка", L"Колесо", L"Боковая 1", L"Боковая 2"};
size_t bindCardCount() { return mouseMode ? std::size(mouseButtonNames) : std::size(bindCards); }
InputBindings& activeBindings() { return mouseMode ? mouseBindings : inputBindings; }
unsigned bindSource(size_t card) { return mouseMode ? static_cast<unsigned>(card) : bindCards[card].source; }

int bindControlId(size_t card) { return firstBindControl + static_cast<int>(card); }
unsigned selectedBindSource() { return bindSource(selectedBindCard()); }

const wchar_t* bindCardName(unsigned source) {
    if (mouseMode) return mouseButtonNames[source];
    if (source >= 4 && source <= 7) {
        constexpr const wchar_t* directions[]{L"Вверх", L"Вниз", L"Влево", L"Вправо"};
        return directions[source - 4];
    }
    if (source == 16) return L"LS / L3";
    if (source == 17) return L"RS / R3";
    return controllerInputName(source);
}

void updateBindButtons() {
    enable(IDC_BIND_REMOVE, activeBindings().target(selectedBindSource()) != 0);
}

void selectBindCard(size_t card) {
    if (card >= bindCardCount() || card == selectedBindCard()) return;
    InvalidateRect(control(bindControlId(selectedBindCard())), nullptr, FALSE);
    selectedBindCard() = card;
    InvalidateRect(control(bindControlId(card)), nullptr, FALSE);
    InvalidateRect(control(IDC_BIND_DIAGRAM), nullptr, FALSE);
    updateBindButtons();
}

LRESULT CALLBACK bindCardKeys(HWND button, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (message == WM_GETDLGCODE)
        return DefSubclassProc(button, message, w, l) | DLGC_WANTARROWS;
    if (message == WM_KEYDOWN) {
        const int card = GetDlgCtrlID(button) - firstBindControl;
        const int count = static_cast<int>(bindCardCount());
        int next = card;
        switch (w) {
        case VK_LEFT: if (card % 2 == 1) --next; break;
        case VK_RIGHT: if (card % 2 == 0 && card + 1 < count) ++next; break;
        case VK_UP: if (card >= 2) next -= 2; break;
        case VK_DOWN: if (card + 2 < count) next += 2; break;
        default: return DefSubclassProc(button, message, w, l);
        }
        if (next != card) SetFocus(control(bindControlId(next)));
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, bindCardKeys, id);
    return DefSubclassProc(button, message, w, l);
}

void paintBindDiagram(HWND diagram, HDC dc) {
    RECT bounds{};
    GetClientRect(diagram, &bounds);
    if (mouseMode) {
        Ui::drawMouseDiagram(dc, bounds, 0, static_cast<int>(selectedBindSource()), false);
        return;
    }
    Ui::BindingCallout callouts[_countof(bindCards)]{};
    for (size_t i = 0; i < _countof(bindCards); ++i) {
        RECT button{};
        GetWindowRect(control(bindControlId(i)), &button);
        MapWindowPoints(nullptr, diagram, reinterpret_cast<POINT*>(&button), 2);
        const auto source = bindCards[i].source;
        const auto padding = Ui::px(diagram, 3);
        callouts[i] = {source, {i % 2 ? button.left - padding : button.right + padding,
                              (button.top + button.bottom) / 2}, inputBindings.target(source) != 0};
    }
    Ui::drawBindingDiagram(dc, bounds, selectedBindSource(), callouts, _countof(callouts));
}

LRESULT CALLBACK bindDiagramProc(HWND diagram, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    if (message == WM_ERASEBKGND) return TRUE; // The buffered paint covers the entire diagram.
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(diagram, &paint);
        paintBindDiagram(diagram, dc);
        EndPaint(diagram, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        paintBindDiagram(diagram, reinterpret_cast<HDC>(w));
        return 0;
    }
    if (message == WM_LBUTTONDOWN || message == WM_SETCURSOR) {
        RECT bounds{};
        GetClientRect(diagram, &bounds);
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (message == WM_SETCURSOR) {
            GetCursorPos(&point);
            ScreenToClient(diagram, &point);
        }
        const int source = mouseMode ? Ui::mouseDiagramHit(bounds, point) : Ui::bindingDiagramHit(bounds, point);
        if (source >= 0) {
            if (message == WM_SETCURSOR) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            if (mouseMode) {
                selectBindCard(source);
                SetFocus(control(bindControlId(source)));
                return 0;
            }
            const auto card = std::find_if(std::begin(bindCards), std::end(bindCards),
                [source](const BindCard& item) { return item.source == static_cast<unsigned>(source); });
            if (card != std::end(bindCards)) {
                const auto index = static_cast<size_t>(card - std::begin(bindCards));
                selectBindCard(index);
                SetFocus(control(bindControlId(index)));
            }
            return 0;
        }
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(diagram, bindDiagramProc, id);
    return DefSubclassProc(diagram, message, w, l);
}

void refreshBindCard(size_t card) {
    const auto source = bindSource(card);
    const auto target = activeBindings().target(source);
    label(bindControlId(card), std::wstring(mouseMode ? bindCardName(source) : controllerInputName(source)) +
        (mouseMode ? L"   ·   " + bindingTargetName(target, true)
                   : L": " + (target ? bindingTargetName(target) : L"нет назначения")));
    InvalidateRect(control(bindControlId(card)), nullptr, FALSE);
}

void loadInputBindings() {
    for (const auto& card : bindCards)
        inputBindings.set(card.source, setting(bindSetting(card.source, false).c_str(), 0));
    for (unsigned source = 0; source < std::size(mouseButtonNames); ++source)
        mouseBindings.set(source, setting(bindSetting(source, true).c_str(), 0));
    for (size_t card = 0; card < bindCardCount(); ++card) refreshBindCard(card);
    updateBindButtons();
}

void updateBindingOutput() {
    const bool read = !capturingBinding && activeBindings().hasMappings() && !bridge.error.load();
    const bool mouseOk = mouseBindings.updateButtons(read && mouseMode ? bridge.readMouseButtons() : std::nullopt);
    const bool controllerOk = inputBindings.update(read && !mouseMode ? bridge.readControllerState() : std::nullopt);
    const bool failed = !mouseOk || !controllerOk;
    if (failed == bindingDeliveryFailed) return;
    bindingDeliveryFailed = failed;
    label(IDC_BIND_STATUS, failed ? L"Windows не приняла событие клавиши или мыши." : L"");
}

void saveInputBinding(size_t card, unsigned target) {
    const auto source = bindSource(card);
    const auto key = bindSetting(source, mouseMode);
    const auto status = setConfigNumber(key.c_str(), target);
    if (status != ERROR_SUCCESS) {
        label(IDC_BIND_STATUS, L"Не удалось сохранить бинд. " + systemMessage(status));
        return;
    }
    activeBindings().set(source, target);
    refreshBindCard(card);
    InvalidateRect(control(IDC_BIND_DIAGRAM), nullptr, FALSE);
    updateBindButtons();
    label(IDC_BIND_STATUS, target ? L"Бинд сохранён." : L"Бинд удалён.");
    updateBindingOutput();
}

LRESULT CALLBACK bindCaptureInput(HWND capture, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR result) {
    unsigned target = 0;
    switch (message) {
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (w == VK_ESCAPE) { EndDialog(GetParent(capture), IDCANCEL); return 0; }
        if (l & (1L << 30)) return 0;
        target = capturedKeyboardTarget(w, l);
        break;
    case WM_KEYUP:
        if (w == VK_SNAPSHOT) target = capturedKeyboardTarget(w, l);
        break;
    case WM_LBUTTONDOWN: target = VK_LBUTTON; break;
    case WM_RBUTTONDOWN: target = VK_RBUTTON; break;
    case WM_MBUTTONDOWN: target = VK_MBUTTON; break;
    case WM_XBUTTONDOWN: target = GET_XBUTTON_WPARAM(w) == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2; break;
    case WM_NCDESTROY: RemoveWindowSubclass(capture, bindCaptureInput, id); break;
    }
    if (!target) return DefSubclassProc(capture, message, w, l);
    *reinterpret_cast<unsigned*>(result) = target;
    EndDialog(GetParent(capture), IDOK);
    return message == WM_XBUTTONDOWN ? TRUE : 0;
}

INT_PTR CALLBACK bindCaptureDialog(HWND h, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_INITDIALOG: {
        Ui::windowFrame(h);
        Ui::styleButton(GetDlgItem(h, IDCANCEL));
        const auto capture = GetDlgItem(h, IDC_BIND_CAPTURE);
        SetWindowTextW(capture, L"Нажмите клавишу или щёлкните мышью здесь");
        if (!SetWindowSubclass(capture, bindCaptureInput, 1, static_cast<DWORD_PTR>(l))) {
            EndDialog(h, -1);
            return TRUE;
        }
        SetFocus(capture);
        return FALSE;
    }
    case WM_CLOSE: EndDialog(h, IDCANCEL); return TRUE;
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) { EndDialog(h, IDCANCEL); return TRUE; }
        break;
    case WM_DRAWITEM:
        Ui::drawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(l), Ui::background, false);
        return TRUE;
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(w);
        const auto child = reinterpret_cast<HWND>(l);
        const bool capture = GetDlgCtrlID(child) == IDC_BIND_CAPTURE;
        const auto brush = Ui::controlColor(message, dc, child, capture ? Ui::accentTint : Ui::background);
        if (capture) SetTextColor(dc, Ui::text);
        return brush;
    }
    }
    return FALSE;
}

void captureInputBinding() {
    const auto card = selectedBindCard();
    unsigned target = 0;
    capturingBinding = true;
    updateBindingOutput();
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_BIND_CAPTURE),
        window, bindCaptureDialog, reinterpret_cast<LPARAM>(&target));
    capturingBinding = false;
    if (result == IDOK && target) saveInputBinding(card, target);
    else if (result == -1) label(IDC_BIND_STATUS, L"Не удалось открыть окно назначения.");
}

void loadLeftBinding() {
    const HWND list = control(IDC_LEFT_BINDING);
    const DWORD saved = setting(leftBindingKey,
                                    ControllerOutput::noBinding);
    auto add = [list](const wchar_t* name, unsigned id) {
        const auto index = SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        if (index >= 0) SendMessageW(list, CB_SETITEMDATA, index, id);
        return index;
    };
    auto selected = add(L"Мышь (без переназначения)", ControllerOutput::noBinding);
    unsigned binding = ControllerOutput::noBinding;
    for (unsigned id = 0; id < ControllerState::inputCount; ++id) {
        if (!(ControllerState::resettableInputs & (uint64_t{1} << id))) continue;
        const auto index = add(controllerInputName(id), id);
        if (id == saved && index >= 0) {
            selected = index;
            binding = id;
        }
    }
    SendMessageW(list, CB_SETCURSEL, selected, 0);
    bridge.setLeftBinding(binding);
}

void selectLeftBinding() {
    const HWND list = control(IDC_LEFT_BINDING);
    const auto index = SendMessageW(list, CB_GETCURSEL, 0, 0);
    if (index == CB_ERR) return;
    const auto binding = SendMessageW(list, CB_GETITEMDATA, index, 0);
    if (binding == CB_ERR) return;
    saveNumber(leftBindingKey, static_cast<DWORD>(binding));
    bridge.setLeftBinding(static_cast<unsigned>(binding));
}

void updateResetInputs() {
    bridge.setResetInputs(selectedResetInputs);
    if (resetOnIdle) return;
    std::wstring summary;
    unsigned count = 0;
    for (unsigned id = 0; id < ControllerState::inputCount; ++id) {
        if (!(selectedResetInputs & (uint64_t{1} << id))) continue;
        if (++count > 4) continue;
        if (!summary.empty()) summary += L", ";
        summary += controllerInputName(id);
    }
    if (count > 4) summary += L" · ещё " + std::to_wstring(count - 4);
    label(IDC_RESET_INPUTS_VALUE, count ? summary : L"Сброс отключён");
}

void showMotionInterval() {
    const int interval = bridge.motionInterval();
    if (displayedMotionInterval == interval) return;
    displayedMotionInterval = interval;
    wchar_t status[128]{};
    if (!interval) {
        const auto initialDelay = MotionCadence::resetDelay(MotionCadence::initialInterval);
        swprintf_s(status, L"Сброс через 1,5× интервал. До замера: %.1f мс.", initialDelay.count() / 1000.0);
    } else {
        const auto delay = MotionCadence::resetDelay(MotionCadence::Interval{interval});
        swprintf_s(status, L"Средний интервал %.1f мс · сброс через %.1f мс", interval / 1000.0, delay.count() / 1000.0);
    }
    label(IDC_RESET_INPUTS_VALUE, status);
}

void updateResetMode() {
    bridge.setResetOnIdle(resetOnIdle);
    enable(IDC_RESET_INPUTS_EDIT, !resetOnIdle);
    if (resetOnIdle) {
        displayedMotionInterval = -1;
        showMotionInterval();
    }
    updateResetInputs();
}

INT_PTR CALLBACK resetInputsDialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    HWND list = GetDlgItem(h, IDC_RESET_INPUTS_LIST);
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(h, DWLP_USER, l);
        Ui::windowFrame(h);
        for (int id : {IDOK, IDCANCEL}) Ui::styleButton(GetDlgItem(h, id));
        SendMessageW(h, DM_SETDEFID, IDOK, 0);
        SendMessageW(list, LB_SETITEMHEIGHT, 0, Ui::px(h, 16));
        const uint64_t inputs = *reinterpret_cast<const uint64_t*>(l);
        for (unsigned id = 0; id < ControllerState::inputCount; ++id) {
            const uint64_t bit = uint64_t{1} << id;
            if (!(ControllerState::resettableInputs & bit)) continue;
            const auto name = controllerInputName(id);
            const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
            if (row < 0 || SendMessageW(list, LB_SETITEMDATA, row, id) == LB_ERR) {
                EndDialog(h, IDCANCEL);
                return TRUE;
            }
            if (inputs & bit) SendMessageW(list, LB_SETSEL, TRUE, row);
        }
        return TRUE;
    }
    if (msg == WM_DRAWITEM) {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (item.CtlType == ODT_BUTTON) {
            Ui::drawButton(item, Ui::background, item.CtlID == IDOK);
            return TRUE;
        }
        if (item.CtlID != IDC_RESET_INPUTS_LIST) return FALSE;
        const bool selected = (item.itemState & ODS_SELECTED) != 0;
        auto rect = item.rcItem;
        Ui::fill(item.hDC, rect, selected ? Ui::accentTint : Ui::field);
        if (item.itemID != static_cast<UINT>(-1)) {
            const auto name = controllerInputName(static_cast<unsigned>(item.itemData));
            const int x = rect.left + Ui::px(h, 10);
            const int size = Ui::px(h, 13);
            const int y = (rect.top + rect.bottom - size) / 2;
            const COLORREF boxColor = selected ? Ui::accent : Ui::field;
            Ui::panel(item.hDC, {x, y, x + size, y + size}, boxColor,
                selected ? Ui::accent : Ui::muted);
            SetBkMode(item.hDC, TRANSPARENT);
            if (selected) {
                RECT box{x, y, x + size, y + size};
                SetTextColor(item.hDC, Ui::background);
                DrawTextW(item.hDC, L"✓", -1, &box, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
            }
            rect.left = x + size + Ui::px(h, 9);
            SetTextColor(item.hDC, Ui::text);
            DrawTextW(item.hDC, name, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        if ((item.itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS)
            DrawFocusRect(item.hDC, &item.rcItem);
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORLISTBOX) {
        return Ui::controlColor(msg, reinterpret_cast<HDC>(w), reinterpret_cast<HWND>(l),
            msg == WM_CTLCOLORLISTBOX ? Ui::field : Ui::background);
    }
    if (msg == WM_CLOSE || (msg == WM_COMMAND && LOWORD(w) == IDCANCEL)) {
        EndDialog(h, IDCANCEL);
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(w) == IDOK) {
        auto& result = *reinterpret_cast<uint64_t*>(GetWindowLongPtrW(h, DWLP_USER));
        result = 0;
        const auto count = SendMessageW(list, LB_GETCOUNT, 0, 0);
        for (LRESULT row = 0; row < count; ++row) {
            if (SendMessageW(list, LB_GETSEL, row, 0) <= 0) continue;
            const auto id = SendMessageW(list, LB_GETITEMDATA, row, 0);
            if (id >= 0 && id < static_cast<LRESULT>(ControllerState::inputCount)) result |= uint64_t{1} << id;
        }
        EndDialog(h, IDOK);
        return TRUE;
    }
    return FALSE;
}

void editResetInputs() {
    uint64_t inputs = selectedResetInputs;
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_RESET_INPUTS),
        window, resetInputsDialog, reinterpret_cast<LPARAM>(&inputs));
    if (result != IDOK) return;
    const auto status = setConfigNumber(resetInputsKey, inputs);
    if (status != ERROR_SUCCESS) {
        const auto message = L"Не удалось сохранить выбранные кнопки. " + systemMessage(status);
        MessageBoxW(window, message.c_str(), L"Кнопки сброса стика", MB_OK | MB_ICONWARNING);
        return;
    }
    selectedResetInputs = inputs;
    updateResetInputs();
}

UINT readSetting(int id, UINT minimumValue, UINT maximumValue, const wchar_t* message) {
    wchar_t input[32]{};
    int length = GetWindowTextLengthW(control(id));
    if (!length || length >= static_cast<int>(_countof(input))) throw Failure{message};
    GetDlgItemTextW(window, id, input, _countof(input));
    if (wcsspn(input, L"0123456789") != static_cast<size_t>(length)) throw Failure{message};
    auto value = wcstoul(input, nullptr, 10);
    if (value < minimumValue || value > maximumValue) throw Failure{message};
    return value;
}
bool portName(const std::wstring& value) {
    return value.size() > 3 && value.compare(0, 3, L"COM") == 0 &&
           value.find_first_not_of(L"0123456789", 3) == std::wstring::npos;
}
UINT restrictedSpeedPercent() {
    return static_cast<UINT>(SendMessageW(control(IDC_RESTRICTED_SPEED), TBM_GETPOS, 0, 0));
}
void updateRestrictedSpeedLabel() {
    const auto limit = restrictedSpeedPercent();
    const auto unit = mouseMode ? L" пикс." : L"%";
    label(IDC_RESTRICTED_SPEED_HINT, std::to_wstring(limit) + unit + (limit ? L"" : L" · без лимита"));
}
std::string parseCustomMouseCommand(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t");
    if (first == std::wstring_view::npos) return {};
    value = value.substr(first, value.find_last_not_of(L" \t") - first + 1);
    constexpr std::wstring_view suffix = L"(x,y)";
    if (value.size() >= suffix.size() && value.substr(value.size() - suffix.size()) == suffix)
        value.remove_suffix(suffix.size());
    std::string name;
    for (const auto c : value) {
        if (c > 127) return {};
        name += static_cast<char>(c);
    }
    return MouseMotion::validCommand(name) ? name : std::string{};
}
void showMovementSettings() {
    label(IDC_RESTRICTED_SPEED_LABEL, mouseMode ? L"Лимит смещения по оси" : L"Restricted max speed");
    const auto limit = mouseMode ? static_cast<unsigned>(mouseMotion.limit) : bridge.restrictedMaxSpeed.load();
    SendMessageW(control(IDC_RESTRICTED_SPEED), TBM_SETPOS, TRUE, limit);
    SendMessageW(control(IDC_MOUSE_COMMAND), CB_SETCURSEL, mouseCommandChoice, 0);
    label(IDC_MOUSE_CUSTOM, mouseCustomCommand);
    updateRestrictedSpeedLabel();
    label(IDC_SETTINGS_STATUS, L"");
}
void loadSettings() {
    DWORD scale = setting(L"MoveSettings", MoveRewriter::defaultScale);
    if (scale > MoveRewriter::limit) scale = MoveRewriter::defaultScale;
    bridge.moveScale.store(static_cast<int>(scale));
    SetDlgItemInt(window, IDC_MOVE_SCALE, scale, FALSE);
    const DWORD interval = setting(controllerPollKey, defaultControllerPollMs);
    controllerPollIntervalMs = interval >= USER_TIMER_MINIMUM && interval <= maxControllerPollMs
        ? interval : defaultControllerPollMs;
    SetDlgItemInt(window, IDC_CONTROLLER_POLL, controllerPollIntervalMs, FALSE);
    const auto percent = configNumber(restrictedSpeedKey, 0);
    const auto restricted = percent <= 100 ? static_cast<UINT>(percent) : 0u;
    bridge.setRestrictedMaxSpeed(restricted);
    const auto limit = setting(mouseLimitKey, 0);
    mouseMotion.limit = limit <= 100 ? static_cast<int>(limit) : 0;
    const auto choice = setting(mouseCommandKey, 1);
    mouseCommandChoice = choice <= 2 ? static_cast<int>(choice) : 1;
    auto custom = configText(mouseCustomKey);
    auto customName = parseCustomMouseCommand(custom);
    if (!customName.empty()) mouseCustomCommand = std::move(custom);
    else customName = "move";
    mouseMotion.command = mouseCommandChoice == 2 ? customName : mouseCommandChoice == 0 ? "km.move_now" : "km.move";
    bridge.setMouseMotion(mouseMotion);
    showMovementSettings();
}
void applySettings() {
    try {
        const DWORD interval = readSetting(IDC_CONTROLLER_POLL, USER_TIMER_MINIMUM, maxControllerPollMs,
                                          L"Введите интервал опроса от 10 до 1000 мс.");
        const auto restricted = restrictedSpeedPercent();
        if (mouseMode) {
            const auto selection = static_cast<int>(SendMessageW(control(IDC_MOUSE_COMMAND), CB_GETCURSEL, 0, 0));
            if (selection < 0 || selection > 2) throw Failure{L"Выберите команду движения."};
            std::wstring custom = mouseCustomCommand;
            std::string name = selection == 0 ? "km.move_now" : "km.move";
            if (selection == 2) {
                wchar_t value[80]{};
                GetDlgItemTextW(window, IDC_MOUSE_CUSTOM, value, _countof(value));
                custom = value;
                name = parseCustomMouseCommand(custom);
                if (name.empty()) throw Failure{L"Введите имя команды, например move(x,y)."};
            }
            DWORD status = ERROR_SUCCESS;
            if (selection == 2) status = setConfigText(mouseCustomKey, custom);
            if (status == ERROR_SUCCESS) status = setConfigNumber(mouseLimitKey, restricted);
            if (status == ERROR_SUCCESS) status = setConfigNumber(mouseCommandKey, selection);
            if (status != ERROR_SUCCESS) throw Failure{L"Не удалось сохранить настройки мыши. " + systemMessage(status)};
            mouseCommandChoice = selection;
            mouseCustomCommand = std::move(custom);
            mouseMotion = {std::move(name), static_cast<int>(restricted)};
            bridge.setMouseMotion(mouseMotion);
        } else {
            const DWORD scale = readSetting(IDC_MOVE_SCALE, 0, MoveRewriter::limit,
                                           L"Введите целый Move scale от 0 до 32750.");
            const auto err = setConfigNumber(L"MoveSettings", scale);
            if (err != ERROR_SUCCESS) throw Failure{L"Не удалось сохранить настройки. " + systemMessage(err)};
            bridge.moveScale.store(static_cast<int>(scale));
        }
        if (interval != controllerPollIntervalMs) {
            if (!SetTimer(window, controllerTimer, interval, nullptr))
                throw Failure{L"Не удалось изменить интервал опроса кнопок."};
            const auto status = setConfigNumber(controllerPollKey, interval);
            if (status != ERROR_SUCCESS) {
                SetTimer(window, controllerTimer, controllerPollIntervalMs, nullptr);
                throw Failure{L"Не удалось сохранить интервал опроса. " + systemMessage(status)};
            }
            controllerPollIntervalMs = interval;
        }
        if (!mouseMode && restricted != bridge.restrictedMaxSpeed.load()) {
            const auto status = setConfigNumber(restrictedSpeedKey, restricted);
            if (status != ERROR_SUCCESS)
                throw Failure{L"Не удалось сохранить ограничение правого стика. " + systemMessage(status)};
            bridge.setRestrictedMaxSpeed(restricted);
        }
        label(IDC_SETTINGS_STATUS, L"Настройки применены.");
    } catch (const Failure& e) {
        label(IDC_SETTINGS_STATUS, e.message);
    }
}
void formatLogRow(std::wstring& text, const LogRow& row) {
    if (!row.message.empty()) {
        text += row.message;
        text += L'\r';
        return;
    }
    if ((logDirection == LogDirection::ToDevice && row.path != TracePath::ToDevice) ||
        (logDirection == LogDirection::ToClient && row.path != TracePath::FromDevice && row.path != TracePath::BridgeReply) ||
        (logDirection == LogDirection::ClientInput && row.path != TracePath::ClientInput &&
         row.path != TracePath::NetClientInput)) return;
    constexpr const wchar_t* routes[]{L"Мост → устройство", L"устройство → ПК",
        L"Клиент → виртуальный COM", L"RezoBridge → ПК", L"Клиент → KMBox NET"};
    wchar_t prefix[128];
    swprintf_s(prefix, L"%lld.%03lld   %s   ", row.us / 1000000, row.us / 1000 % 1000,
        routes[static_cast<size_t>(row.path)]);
    text += prefix;
    if (logFormat != LogFormat::Hex) {
        if (!row.decoded.empty()) text.append(row.decoded.begin(), row.decoded.end());
        else for (unsigned char byte : row.bytes) {
            if (byte != '\r' && byte != '\n')
                text += byte >= 32 && byte <= 126 ? static_cast<wchar_t>(byte) : L'.';
        }
    }
    if (logFormat == LogFormat::Both) text += L"  |  ";
    if (logFormat != LogFormat::Ascii) {
        constexpr wchar_t hex[] = L"0123456789ABCDEF";
        for (unsigned char byte : row.bytes) {
            text += hex[byte >> 4];
            text += hex[byte & 15];
            text += L' ';
        }
    }
    text += L'\r';
}

void displayLog() {
    if (dirtyLogRow == logRows.size() && logOffsets.size() == logRows.size() + 1) return;
    HWND edit = control(IDC_LOG);
    const size_t start = logOffsets[dirtyLogRow];
    logOffsets.resize(dirtyLogRow + 1);
    std::wstring suffix;
    for (size_t i = dirtyLogRow; i < logRows.size(); ++i) {
        formatLogRow(suffix, logRows[i]);
        logOffsets.push_back(start + suffix.size());
    }
    dirtyLogRow = logRows.size();
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    if (suffix.empty() && start == static_cast<size_t>(SendMessageW(edit, EM_GETTEXTLENGTHEX,
            reinterpret_cast<WPARAM>(&length), 0))) return;

    SCROLLINFO scroll{sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS};
    const bool following = !GetScrollInfo(edit, SB_VERT, &scroll) ||
        scroll.nPos + static_cast<int>(scroll.nPage) > scroll.nMax;
    CHARRANGE selection{}, tail{static_cast<LONG>(start), -1};
    SendMessageW(edit, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&tail));
    SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(suffix.c_str()));
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    if (following && selection.cpMin == selection.cpMax) SendMessageW(edit, WM_VSCROLL, SB_BOTTOM, 0);
}

void clearLog() {
    logRows.clear();
    logStreams = {};
    logCost = dirtyLogRow = 0;
    if (page == Page::Exchange) displayLog();
}

void trimLog() {
    constexpr size_t maxLogCost = 240000;
    if (logCost <= maxLogCost) return;
    size_t removed = 0;
    while (logCost > maxLogCost / 2) {
        logCost -= logRows.front().cost();
        logRows.pop_front();
        ++removed;
    }
    for (auto& direction : logStreams) {
        if (!direction.row) continue;
        if (*direction.row < removed) direction.row.reset();
        else *direction.row -= removed;
    }
    dirtyLogRow = 0;
}

void appendLogMessage(const std::wstring& message) {
    logRows.push_back({0, TracePath::ToDevice, {}, message, {}});
    logCost += logRows.back().cost();
    trimLog();
    if (page == Page::Exchange) displayLog();
}

bool logRowEnded(const LogRow& row, char next) {
    constexpr size_t maxRowBytes = 16 * 1024;
    const std::string_view bytes = row.bytes;
    if (bytes.size() >= maxRowBytes) return true;
    if (row.path == TracePath::ClientInput) {
        const bool aio = bytes.substr(0, 2) == "\xde\xad";
        const bool v2Baud = bytes.substr(0, 2) == "\x50\xb1";
        if (aio || v2Baud) {
            const size_t header = aio ? 5 : 4;
            if (bytes.size() < header) return false;
            size_t payload = static_cast<unsigned char>(bytes[2]) | (size_t{static_cast<unsigned char>(bytes[3])} << 8);
            if (aio && static_cast<unsigned char>(bytes[4]) == 0xa5 && payload == 5) payload = 4;
            return bytes.size() >= header + payload;
        }
    }
    return bytes.back() == '\n' || (bytes.back() == '\r' && next != '\n');
}

void appendLogRecord(const Trace& record) {
    if (record.path == TracePath::NetClientInput) {
        logRows.push_back({record.us, record.path,
            {reinterpret_cast<const char*>(record.bytes.data()), record.size}, {},
            {record.decoded.data(), record.decodedSize}});
        logCost += logRows.back().cost();
        trimLog();
        return;
    }
    auto& stream = logStreams[static_cast<size_t>(record.path)];
    if (record.startsCommand || record.offset != stream.nextOffset) stream.row.reset();
    stream.nextOffset = record.offset + record.size;
    for (DWORD i = 0; i < record.size; ++i) {
        const char byte = static_cast<char>(record.bytes[i]);
        if (stream.row && logRowEnded(logRows[*stream.row], byte)) stream.row.reset();
        if (!stream.row) {
            stream.row = logRows.size();
            logRows.push_back({record.us, record.path, {}, {}, {}});
            logCost += LogRow::overhead;
        }
        logRows[*stream.row].bytes += byte;
        dirtyLogRow = (std::min)(dirtyLogRow, *stream.row);
        logCost += 4;
    }
    if (record.endsCommand) stream.row.reset();
    trimLog();
}
void refreshStickView() {
    if (mouseMode) {
        const auto buttons = bridge.readMouseButtons();
        if (buttons != shownMouseButtons) {
            shownMouseButtons = buttons;
            InvalidateRect(control(IDC_MOUSE_PAD), nullptr, FALSE);
        }
        std::wstring pressed;
        for (unsigned source = 0; source < std::size(mouseButtonNames); ++source) {
            if (!(buttons.value_or(0) & (uint64_t{1} << source))) continue;
            if (!pressed.empty()) pressed += L", ";
            pressed += mouseButtonNames[source];
        }
        label(IDC_STICK_PHYSICAL, buttons ? (pressed.empty() ? L"—" : pressed)
            : !bridge.active ? L"Мост выключен" : netTarget ? L"Нет данных от Kmbox NET" : L"Нет данных от MAKCU");
    } else {
        refreshStickPad(control(IDC_STICK_PAD), bridge.readControllerState(), bridge.active);
    }
    std::wstring keys;
    std::array<unsigned, ControllerState::inputCount> added{};
    size_t count = 0;
    for (size_t card = 0; card < bindCardCount(); ++card) {
        const auto target = activeBindings().target(bindSource(card));
        if (!target || !activeBindings().outputHeld(target) ||
            std::find(added.begin(), added.begin() + count, target) != added.begin() + count) continue;
        added[count++] = target;
        if (!keys.empty()) keys += L", ";
        keys += bindingTargetName(target, true);
    }
    if (keys.empty()) keys = L"—";
    if (shownBoundKeys == keys) return;
    label(IDC_STICK_KEYS, keys);
    shownBoundKeys = std::move(keys);
}

LRESULT CALLBACK mousePadProc(HWND pad, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    static POINT previous{};
    switch (message) {
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT:
    case WM_PRINTCLIENT: {
        PAINTSTRUCT paint{};
        const auto dc = message == WM_PAINT ? BeginPaint(pad, &paint) : reinterpret_cast<HDC>(w);
        RECT bounds{};
        GetClientRect(pad, &bounds);
        Ui::drawMouseDiagram(dc, bounds, static_cast<unsigned>(shownMouseButtons.value_or(0)), -1, true);
        if (message == WM_PAINT) EndPaint(pad, &paint);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (bridge.active && static_cast<ULONG_PTR>(GetMessageExtraInfo()) != boundInputMarker) {
            previous = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            SetCapture(pad);
        }
        return 0;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (GetCapture() == pad) {
            if (message == WM_LBUTTONUP) ReleaseCapture();
            if (static_cast<ULONG_PTR>(GetMessageExtraInfo()) == boundInputMarker) return 0;
            const POINT position{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            const auto x = position.x - previous.x, y = position.y - previous.y;
            if (x || y) {
                const auto line = "km.move(" + std::to_string(x) + "," + std::to_string(y) + ")\r\n";
                if (bridge.sendCommand(std::vector<BYTE>(line.begin(), line.end()))) previous = position;
            }
        }
        return 0;
    case WM_CANCELMODE:
        if (GetCapture() == pad) ReleaseCapture();
        return 0;
    case WM_NCDESTROY: RemoveWindowSubclass(pad, mousePadProc, id); break;
    }
    return DefSubclassProc(pad, message, w, l);
}

void cancelManualInput() {
    SendMessageW(control(IDC_STICK_PAD), WM_CANCELMODE, 0, 0);
    SendMessageW(control(IDC_MOUSE_PAD), WM_CANCELMODE, 0, 0);
}

void setPageVisibility(Page next) {
    const auto visit = [](auto set) {
        for (int id : {IDC_LOG_LABEL, IDC_LOG_FORMAT_LABEL, IDC_LOG_FORMAT, IDC_LOG_DIRECTION_LABEL, IDC_LOG_DIRECTION,
                  IDC_LOG, IDC_CLEAR, IDC_STATS, IDC_SEND_HINT, IDC_COMMAND, IDC_ENDING, IDC_SEND})
            set(id, Page::Exchange);
        for (int id : {IDC_SCALE_LABEL, IDC_MOVE_SCALE, IDC_SCALE_HINT, IDC_APPLY, IDC_SETTINGS_STATUS,
                   IDC_CONTROLLER_POLL_LABEL, IDC_CONTROLLER_POLL, IDC_CONTROLLER_POLL_RANGE,
                   IDC_RESTRICTED_SPEED_LABEL, IDC_RESTRICTED_SPEED, IDC_RESTRICTED_SPEED_HINT,
                   IDC_RESET_INPUTS_LABEL, IDC_RESET_INPUTS_VALUE, IDC_RESET_MODE, IDC_RESET_INPUTS_EDIT,
                   IDC_LEFT_BINDING_LABEL, IDC_LEFT_BINDING,
                   IDC_ADDITIVE_LABEL, IDC_ADDITIVE_HINT, IDC_ADDITIVE_READ, IDC_ADDITIVE_SWITCH, IDC_ADDITIVE_STATUS})
            set(id, Page::Settings);
        for (int id : {IDC_MOUSE_COMMAND_LABEL, IDC_MOUSE_COMMAND, IDC_MOUSE_CUSTOM}) set(id, Page::Settings);
        for (int id : {IDC_STICK_HINT, IDC_STICK_PAD, IDC_STICK_VALUES, IDC_STICK_PHYSICAL, IDC_STICK_BUTTONS, IDC_STICK_KEYS,
                   IDC_STICK_RESET, IDC_STICK_PHYSICAL_LABEL, IDC_STICK_MANUAL_LABEL, IDC_STICK_KEYS_LABEL, IDC_MOUSE_PAD})
            set(id, Page::Stick);
        for (int id : {IDC_BIND_HINT, IDC_BIND_DIAGRAM, IDC_BIND_ASSIGN, IDC_BIND_REMOVE, IDC_BIND_STATUS})
            set(id, Page::Bind);
        for (size_t card = 0; card < _countof(bindCards); ++card)
            set(bindControlId(card), Page::Bind);
    };
    const auto visibleOnPage = [next](int id, Page owner) {
        if (owner != next) return false;
        switch (id) {
        case IDC_SCALE_LABEL: case IDC_MOVE_SCALE: case IDC_SCALE_HINT:
        case IDC_RESET_INPUTS_LABEL: case IDC_RESET_INPUTS_VALUE: case IDC_RESET_MODE: case IDC_RESET_INPUTS_EDIT:
        case IDC_LEFT_BINDING_LABEL: case IDC_LEFT_BINDING:
        case IDC_ADDITIVE_LABEL: case IDC_ADDITIVE_HINT: case IDC_ADDITIVE_READ: case IDC_ADDITIVE_SWITCH:
        case IDC_ADDITIVE_STATUS: case IDC_STICK_PAD: case IDC_STICK_VALUES: case IDC_STICK_BUTTONS:
        case IDC_STICK_RESET: case IDC_STICK_MANUAL_LABEL:
            return !mouseMode;
        case IDC_MOUSE_CUSTOM:
            return mouseMode && SendMessageW(control(IDC_MOUSE_COMMAND), CB_GETCURSEL, 0, 0) == 2;
        case IDC_MOUSE_COMMAND_LABEL: case IDC_MOUSE_COMMAND: case IDC_MOUSE_PAD:
            return mouseMode;
        default:
            return id < firstBindControl || id > IDC_BIND_RS ||
                static_cast<size_t>(id - firstBindControl) < bindCardCount();
        }
    };
    const auto focus = GetFocus();
    visit([&](int id, Page owner) {
        if (visibleOnPage(id, owner) || !focus) return;
        const auto child = control(id);
        if (focus == child || IsChild(child, focus)) SetFocus(control(navIds[static_cast<int>(next)]));
    });

    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_DEFERERASE;
    const auto visibility = [&](int id, Page owner) -> UINT {
        const bool show = visibleOnPage(id, owner);
        const bool visible = (GetWindowLongPtrW(control(id), GWL_STYLE) & WS_VISIBLE) != 0;
        return visible == show ? 0 : show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW;
    };
    auto changes = BeginDeferWindowPos(32);
    visit([&](int id, Page owner) {
        if (!changes) return;
        if (const auto change = visibility(id, owner))
            changes = DeferWindowPos(changes, control(id), nullptr, 0, 0, 0, 0, flags | change);
    });
    if (changes && EndDeferWindowPos(changes)) return;
    visit([&](int id, Page owner) {
        if (const auto change = visibility(id, owner))
            SetWindowPos(control(id), nullptr, 0, 0, 0, 0, flags | change);
    });
}

void showPage(Page next) {
    const auto previous = page;
    page = next;
    const bool settings = page == Page::Settings;
    setPageVisibility(next);
    if (previous == Page::Stick && page != Page::Stick) cancelManualInput();
    if (page == Page::Stick) refreshStickView();
    SendMessageW(window, DM_SETDEFID, settings ? IDC_APPLY : page == Page::Bind ? IDC_BIND_ASSIGN : IDC_TOGGLE, 0);
    label(IDC_PAGE_TITLE, mouseMode && page == Page::Stick ? L"Mouse" : pageTitles[static_cast<int>(page)]);
    if (page == Page::Exchange) displayLog();
    if (settings && !mouseMode) {
        updateAdditiveControls();
        if (!additiveState) readAdditive();
    }
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE | RDW_UPDATENOW);
}
std::vector<Port> enumerate() {
    std::vector<Port> found;
    auto devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return found;
    SP_DEVINFO_DATA dev{sizeof(dev)};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &dev); ++i) {
        wchar_t id[512]{}, friendly[512]{};
        if (!SetupDiGetDeviceInstanceIdW(devices, &dev, id, 512, nullptr)) continue;
        HKEY key = SetupDiOpenDevRegKey(devices, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE) continue;
        auto name = textValue(key, nullptr, L"PortName");
        RegCloseKey(key);
        if (!portName(name)) continue;
        SetupDiGetDeviceRegistryPropertyW(devices, &dev, SPDRP_FRIENDLYNAME, nullptr,
            reinterpret_cast<BYTE*>(friendly), sizeof(friendly), nullptr);
        ULONG flags{}, problem{};
        bool working = CM_Get_DevNode_Status(&flags, &problem, dev.DevInst, 0) == CR_SUCCESS && !problem;
        found.push_back({id, name, friendly[0] ? std::wstring(friendly) : name, working});
    }
    SetupDiDestroyDeviceInfoList(devices);
    std::sort(found.begin(), found.end(), [](const Port& a, const Port& b) {
        return wcstoul(a.name.c_str()+3, nullptr, 10) < wcstoul(b.name.c_str()+3, nullptr, 10);
    });
    return found;
}
void selectPorts() {
    externalPort = {};
    choices.clear();
    HWND list = control(IDC_DEVICE);
    SendMessageW(list, CB_RESETCONTENT, 0, 0);
    for (auto& p : enumerate()) {
        if (!_wcsicmp(p.id.c_str(), rezoUsbIpDeviceId)) { externalPort = p; continue; }
        if (!_wcsnicmp(p.id.c_str(), L"COM0COM\\", 8)) continue;
        auto description = p.label;
        const auto suffix = L" (" + p.name + L")";
        if (description.size() >= suffix.size() &&
            description.compare(description.size() - suffix.size(), suffix.size(), suffix) == 0)
            description.resize(description.size() - suffix.size());
        const auto displayName = description == p.name ? p.name : p.name + L" · " + description;
        auto index = SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(displayName.c_str()));
        choices.push_back(p);
        if (!_wcsicmp(p.id.c_str(), chosen.c_str())) SendMessageW(list, CB_SETCURSEL, index, 0);
    }
    if (autoStartPending && chosen.empty()) {
        constexpr wchar_t makcu[] = L"USB\\VID_1A86&PID_55D3\\";
        int candidate = -1;
        for (size_t i = 0; i < choices.size(); ++i) {
            if (!choices[i].working || _wcsnicmp(choices[i].id.c_str(), makcu, _countof(makcu) - 1)) continue;
            if (candidate != -1) return;
            candidate = static_cast<int>(i);
        }
        if (candidate != -1) {
            chosen = choices[candidate].id;
            SendMessageW(list, CB_SETCURSEL, candidate, 0);
        }
    }
}
void controls() {
    const bool netMode = makcuMode == MakcuMode::Net;
    const bool canSwitch = !nameEditor.value && !additiveTask.valid() && !usbIpBusy();
    const bool idle = !bridge.active && !nameEditor.value && !additiveTask.valid();
    enable(IDC_DEVICE, idle);
    enable(IDC_BAUD, idle);
    enable(IDC_REFRESH, idle);
    enable(IDC_TARGET_TYPE, idle && canSwitch);
    enable(IDC_TOGGLE, canSwitch);
    for (const auto id : modeIds) enable(id, canSwitch);
    for (int id : {IDC_MODE_CONTROLLER, IDC_MODE_MOUSE}) enable(id, canSwitch);
    enable(IDC_MODE_CONTROLLER, canSwitch && !netTarget);
    for (const int id : {IDC_DEVICE_LABEL, IDC_DEVICE, IDC_BAUD_LABEL, IDC_BAUD, IDC_REFRESH})
        ShowWindow(control(id), netTarget ? SW_HIDE : SW_SHOWNA);
    for (const int id : targetFields) {
        ShowWindow(control(id), netTarget ? SW_SHOWNA : SW_HIDE);
        enable(id, idle);
    }
    ShowWindow(control(IDC_OLD_OPTIONS), makcuMode == MakcuMode::Old ? SW_SHOWNA : SW_HIDE);
    for (const auto& field : netFields)
        for (const auto id : {field.caption, field.value, field.copy})
            ShowWindow(control(id), netMode && !netTarget ? SW_SHOWNA : SW_HIDE);
    ShowWindow(control(IDC_RENAME), netMode || netTarget ? SW_HIDE : SW_SHOWNA);
    ShowWindow(control(IDC_EXTERNAL_PORT), !netMode ? SW_SHOWNA : SW_HIDE);
    enable(IDC_EXTERNAL_PORT, !netMode && !usbIpBusy() && !nameEditor.value &&
        !additiveTask.valid());
    enable(IDC_RENAME, !netMode && !additiveTask.valid() && !nameEditor.value && physicalPortId(chosen) &&
        SendMessageW(control(IDC_DEVICE), CB_GETCURSEL, 0, 0) != CB_ERR);
    label(IDC_TOGGLE, bridge.active ? L"Выключить" : L"Включить");
    enable(IDC_COMMAND, bridge.active);
    enable(IDC_STICK_PAD, bridge.active);
    enable(IDC_MOUSE_PAD, bridge.active);
    label(IDC_STICK_PHYSICAL_LABEL, mouseMode ? L"Физические кнопки мыши" : L"Физический геймпад");
    label(IDC_STICK_HINT, mouseMode
        ? (bridge.active ? L"Зажмите ЛКМ в поле и перетаскивайте, чтобы двигать мышь."
            : L"Включите мост, чтобы проверить движение и состояние кнопок мыши.")
        : bridge.active
        ? L"ЛКМ: перетащить стик или удержать кнопку. ПКМ во время перетаскивания: зафиксировать стик.\r\nПКМ по стику: LS / RS. Зелёный — физический ввод, голубой — экранный."
        : L"Включите мост для управления мышью и просмотра состояния геймпада.");
    if (page == Page::Stick) refreshStickView();
    enable(IDC_ENDING, bridge.active && makcuMode != MakcuMode::Old);
    label(IDC_SEND_HINT, makcuMode == MakcuMode::Old ? L"Команда old · текст или HEX · Enter — отправить"
        : L"Команда устройству · UTF-8 · Enter — отправить");
    enable(IDC_SEND, bridge.active && GetWindowTextLengthW(control(IDC_COMMAND)) > 0);
    InvalidateRect(control(IDC_STATUS), nullptr, FALSE);
    updateAdditiveControls();
}

const Port* selectedDevice() {
    const auto index = SendMessageW(control(IDC_DEVICE), CB_GETCURSEL, 0, 0);
    if (index < 0 || static_cast<size_t>(index) >= choices.size()) return nullptr;
    return &choices[static_cast<size_t>(index)];
}
void updateAdditiveControls() {
    const auto* port = netTarget ? nullptr : selectedDevice();
    if (!port || port->id != additiveDevice) {
        additiveState.reset();
        additiveDevice = port ? port->id : L"";
        label(IDC_ADDITIVE_STATUS, L"");
    }
    const bool available = port && port->working && !bridge.active &&
        !nameEditor.value && !additiveTask.valid();
    enable(IDC_ADDITIVE_READ, available);
    enable(IDC_ADDITIVE_SWITCH, available && additiveState.has_value());
    if (bridge.active)
        label(IDC_ADDITIVE_STATUS, L"Выключите мост, чтобы изменить настройку устройства.");
    else if (!port)
        label(IDC_ADDITIVE_STATUS, L"Выберите MAKCU в списке подключённых устройств.");
    InvalidateRect(control(IDC_ADDITIVE_SWITCH), nullptr, FALSE);
}
void readAdditive(std::optional<bool> wanted) {
    if (mouseMode || netTarget) return;
    const auto* port = selectedDevice();
    if (!port || !IsWindowEnabled(control(IDC_ADDITIVE_READ))) return;
    try {
        const DWORD baud = selectedBaud();
        additiveTask = std::async(std::launch::async, stickAdditiveMode, port->name, baud, wanted);
        additiveWriting = wanted.has_value();
        label(IDC_ADDITIVE_STATUS, wanted ? L"Сохранение настройки на MAKCU…" : L"Чтение настройки MAKCU…");
        controls();
    } catch (const Failure& e) {
        label(IDC_ADDITIVE_STATUS, e.message);
    } catch (const std::exception&) {
        label(IDC_ADDITIVE_STATUS, L"Не удалось запустить чтение настроек.");
    }
}
void finishAdditive() {
    if (!additiveTask.valid() || additiveTask.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    try {
        additiveState = additiveTask.get();
        std::wstring message = *additiveState ? L"Режим включён." : L"Режим выключен.";
        if (additiveWriting) message += L" Настройка сохранена на MAKCU.";
        label(IDC_ADDITIVE_STATUS, message);
    } catch (const Failure& e) {
        additiveState.reset();
        label(IDC_ADDITIVE_STATUS, e.message);
    } catch (const std::exception&) {
        additiveState.reset();
        label(IDC_ADDITIVE_STATUS, L"Ошибка при обмене настройками MAKCU.");
    }
    controls();
}

void sendCommand() {
    if (!bridge.active) return;
    const int length = GetWindowTextLengthW(control(IDC_COMMAND));
    if (!length) return;
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    GetDlgItemTextW(window, IDC_COMMAND, text.data(), length + 1);
    text.resize(length);
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        length, nullptr, 0, nullptr, nullptr);
    if (!count) {
        MessageBoxW(window, L"Не удалось преобразовать команду в UTF-8.", L"Отправка", MB_OK | MB_ICONWARNING);
        return;
    }
    std::vector<BYTE> bytes(count);
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
        reinterpret_cast<char*>(bytes.data()), count, nullptr, nullptr);
    const auto ending = SendMessageW(control(IDC_ENDING), CB_GETCURSEL, 0, 0);
    try {
        if (makcuMode != MakcuMode::Old) {
            if (ending == 0 || ending == 2) bytes.push_back('\r');
            if (ending == 0 || ending == 1) bytes.push_back('\n');
        }
        if (!bridge.sendCommand(std::move(bytes))) {
            MessageBoxW(window, L"Команда не принята: соединение недоступно или очередь заполнена. Повторите отправку после проверки журнала.",
                L"Отправка", MB_OK | MB_ICONWARNING);
            return;
        }
    } catch (const std::exception&) {
        MessageBoxW(window, L"Не удалось добавить команду в очередь отправки.", L"Отправка", MB_OK | MB_ICONWARNING);
        return;
    }
    // Keep the command for convenient repeated sends; the log shows actual writes.
    SetFocus(control(IDC_COMMAND));
    SendMessageW(control(IDC_COMMAND), EM_SETSEL, 0, -1);
}

LRESULT CALLBACK commandInput(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_GETDLGCODE) {
        auto result = CallWindowProcW(commandProc, h, msg, w, l);
        const auto key = reinterpret_cast<const MSG*>(l);
        if (key && key->wParam == VK_RETURN) result |= DLGC_WANTALLKEYS;
        return result;
    }
    if (msg == WM_KEYDOWN && w == VK_RETURN) {
        if (!(l & (1LL << 30))) sendCommand();
        return 0;
    }
    if (msg == WM_CHAR && w == L'\r') return 0;
    return CallWindowProcW(commandProc, h, msg, w, l);
}
void showIdle() {
    label(IDC_STATUS, netTarget ? L"Введите IP, порт и UUID устройства Kmbox NET."
        : makcuMode == MakcuMode::Net ? L"Выберите COM-порт и нажмите «Включить»."
        : !usbIp ? L"Выберите устройство. Виртуальный порт настроится при включении."
        : L"Мост выключен. Выберите устройство и нажмите «Включить».");
}
void showTraffic() {
    std::vector<Trace> batch;
    Trace record{};
    unsigned long long omitted = 0;
    for (auto& q : bridge.queues) {
        omitted += q.omitted.load();
        unsigned bytes = 0, rows = 0;
        while (rows < 160 && bytes < 8192 && q.pop(record)) {
            bytes += record.size; ++rows; batch.push_back(record);
        }
    }
    std::stable_sort(batch.begin(), batch.end(), [](const Trace& a, const Trace& b) { return a.us < b.us; });
    for (const auto& r : batch) appendLogRecord(r);
    if (page != Page::Exchange) return;
    displayLog();
    label(IDC_STATS, L"К устройству: " + std::to_wstring(bridge.sent[0].load()) + L" Б     К клиенту: " +
        std::to_wstring(bridge.sent[1].load()) + L" Б     Пропущено в журнале: " +
        std::to_wstring(omitted) + L" Б");
}

HANDLE launchElevated(const std::wstring& arguments, int show) {
    wchar_t exe[32768]{};
    if (!GetModuleFileNameW(nullptr, exe, 32768)) throw Failure{systemMessage(GetLastError())};
    SHELLEXECUTEINFOW sh{sizeof(sh)};
    sh.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sh.hwnd = window; sh.lpVerb = L"runas"; sh.lpFile = exe;
    sh.lpParameters = arguments.c_str(); sh.nShow = show;
    if (!ShellExecuteExW(&sh)) {
        DWORD err = GetLastError();
        if (err == ERROR_CANCELLED) throw Failure{L"Действие отменено. Для изменения параметров Windows нужны права администратора."};
        throw Failure{systemMessage(err)};
    }
    return sh.hProcess;
}
void showActivePort() {
    if (makcuMode == MakcuMode::Net) {
        label(IDC_STATUS, L"KMBox NET слушает UDP   ↔   " + activeName);
        return;
    }
    const auto source = externalPort.name.empty() ? L"USB/IP" : externalPort.name + L" (USB/IP)";
    label(IDC_STATUS, L"Мост включён   ·   " + source + L"   ↔   " + activeName);
}
void turnOn(bool allowSetup = true) {
    if (bridge.active) return;
    try {
        if (netTarget) {
            saveTargetEndpoint();
            activeName = targetEndpoint.ip + L":" + std::to_wstring(targetEndpoint.port);
        } else {
            const auto index = SendMessageW(control(IDC_DEVICE), CB_GETCURSEL, 0, 0);
            if (index < 0 || static_cast<size_t>(index) >= choices.size())
                throw Failure{L"Выберите подключённый COM-порт."};
            chosen = choices[index].id;
            selectPorts(); // Check identity again before opening a reusable COM number.
            const auto current = std::find_if(choices.begin(), choices.end(), [&](const Port& p) { return p.id == chosen; });
            if (current == choices.end()) throw Failure{L"Выбранное устройство отключено."};
            activeName = current->name;
        }
        const DWORD baud = selectedBaud();
        const bool netMode = makcuMode == MakcuMode::Net;
        if (!netMode && (!usbIp || rezoUsbIpPort().empty())) {
            if (!allowSetup) throw Failure{L"Виртуальный COM недоступен. Нажмите «Включить» для настройки."};
            autoStartPending = true;
            beginUsbIpSetup();
            return;
        }
        bridge.start(activeName, baud, netMode ? nullptr : usbIp.get(),
            makcuMode == MakcuMode::Old ? savedOldBaud() : 0, netMode ? &netEndpoint : nullptr,
            mouseMode, netTarget ? &targetEndpoint : nullptr);
        saveConnection(baud);
        clearLog();
        showActivePort();
    } catch (const Failure& e) {
        label(IDC_STATUS, e.message);
    } catch (const std::exception&) {
        label(IDC_STATUS, L"Не удалось запустить мост.");
    }
    controls();
}
void turnOff() {
    autoStartPending = false;
    cancelManualInput();
    inputBindings.update(std::nullopt);
    mouseBindings.updateButtons(std::nullopt);
    bridge.stop();
    refreshOldRates(true);
    saveNumber(L"Enabled", 0);
    controls(); showIdle();
}

void tryAutoStart() {
    if (!autoStartPending || bridge.active || usbIpBusy()) return;
    if (netTarget ? targetEndpoint.ip.empty() || !targetEndpoint.port || targetEndpoint.uuid.empty()
                  : chosen.empty() || SendMessageW(control(IDC_DEVICE), CB_GETCURSEL, 0, 0) == CB_ERR) return;
    if (makcuMode != MakcuMode::Net && (!usbIp || rezoUsbIpPort().empty())) return;
    autoStartPending = false;
    turnOn(false);
}

void beginUsbIpSetup() {
    if (makcuMode == MakcuMode::Net || usbIpBusy()) return;
    try {
        if (!usbIp)
            usbIp = std::make_unique<UsbIpServer>(makcuMode == MakcuMode::Old ? savedOldBaud() : savedBaud());
        usbIpAttach = std::async(std::launch::async, attachRezoUsbIp);
        usbIpStartup = true;
        if (!bridge.active) label(IDC_STATUS, L"Подключение виртуального COM-порта…");
    } catch (const Failure& failure) {
        label(IDC_STATUS, failure.message);
        appendLogMessage(failure.message);
    } catch (const std::exception&) {
        label(IDC_STATUS, L"Не удалось запустить проверку виртуального порта.");
    }
    controls();
}

void chooseMakcuMode(MakcuMode next) {
    if (next == makcuMode || nameEditor.value || additiveTask.valid() || usbIpBusy()) return;
    const auto persisted = setConfigNumber(L"MakcuMode", static_cast<DWORD>(next));
    if (persisted != ERROR_SUCCESS) {
        label(IDC_STATUS, L"Не удалось сохранить режим. " + systemMessage(persisted));
        return;
    }
    const bool resume = bridge.active;
    if (bridge.active) turnOff();
    makcuMode = next;
    clearNetCopyFeedback();
    autoStartPending = false;
    if (usbIp && next != MakcuMode::Net) usbIp->setDefaultBaud(next == MakcuMode::Old ? savedOldBaud() : savedBaud());
    for (const auto id : modeIds) InvalidateRect(control(id), nullptr, FALSE);
    controls();
    layout();
    showIdle();
    if (next != MakcuMode::Net && (!usbIp || rezoUsbIpPort().empty())) {
        autoStartPending = resume;
        beginUsbIpSetup();
    } else if (resume) turnOn(false);
}

void refreshInputMode() {
    label(IDC_NAV_STICK, mouseMode ? L"Mouse" : L"Стик");
    showMovementSettings();
    for (size_t card = 0; card < bindCardCount(); ++card) refreshBindCard(card);
    updateBindButtons();
    label(IDC_BIND_STATUS, L"");
    controls();
    layout();
    showPage(page);
}

void chooseTarget(bool next) {
    if (next == netTarget || bridge.active) return;
    if (const auto status = setConfigNumber(targetTypeKey, next ? 1 : 0)) {
        SendMessageW(control(IDC_TARGET_TYPE), CB_SETCURSEL, netTarget ? 1 : 0, 0);
        label(IDC_STATUS, L"Не удалось сохранить тип устройства. " + systemMessage(status));
        return;
    }
    netTarget = next;
    mouseMode = netTarget || setting(mouseModeKey, 0) == 1;
    autoStartPending = false;
    refreshInputMode();
    showIdle();
}

void chooseInputMode(bool mouse) {
    if (netTarget || mouse == mouseMode || !IsWindowEnabled(control(IDC_MODE_MOUSE))) return;
    const auto status = setConfigNumber(mouseModeKey, mouse ? 1 : 0);
    if (status != ERROR_SUCCESS) {
        label(IDC_STATUS, L"Не удалось сохранить режим. " + systemMessage(status));
        return;
    }
    const bool resume = bridge.active;
    if (resume) {
        cancelManualInput();
        inputBindings.update(std::nullopt);
        mouseBindings.updateButtons(std::nullopt);
        bridge.stop();
    }
    mouseMode = mouse;
    refreshInputMode();
    if (resume) turnOn(false);
}

void finishUsbIpSetup(DWORD result) {
    usbIpStartup = false;
    selectPorts();
    controls();
    if (bridge.active) showActivePort();
    else showIdle();
    if (!result || result == ERROR_ALREADY_ASSIGNED || result == ERROR_SHARING_VIOLATION)
        tryAutoStart();
    if (!result) return;
    std::wstring message;
    if (result == ERROR_SUCCESS_REBOOT_REQUIRED)
        message = L"Перезагрузите Windows, чтобы завершить установку USB/IP, затем снова запустите RezoBridge.";
    else if (!externalPort.name.empty() && (result == ERROR_ALREADY_ASSIGNED || result == ERROR_SHARING_VIOLATION))
        message = L"Выбранный номер занят или зарезервирован. Windows назначила " + externalPort.name + L".";
    else message = L"Не удалось настроить виртуальный COM-порт. " + systemMessage(result);
    appendLogMessage(message);
    MessageBoxW(window, message.c_str(), L"Виртуальный COM", MB_OK | MB_ICONWARNING);
}

void pollUsbIpSetup() {
    if (usbIpAttach.valid() && usbIpAttach.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        DWORD result = ERROR_GEN_FAILURE;
        try { result = usbIpAttach.get(); } catch (const std::exception&) {}
        const auto current = rezoUsbIpPort();
        const auto wanted = L"COM" + std::to_wstring(preferredCom());
        if (!result && current == wanted) { finishUsbIpSetup(ERROR_SUCCESS); return; }
        if (!current.empty() && current != wanted) {
            wchar_t target[512]{};
            if (QueryDosDeviceW(wanted.c_str(), target, _countof(target))) {
                finishUsbIpSetup(ERROR_ALREADY_ASSIGNED);
                return;
            }
        }
        try {
            usbIpSetup.value = launchElevated(L"--prepare-usbip " + std::to_wstring(preferredCom()), SW_HIDE);
            if (!bridge.active) label(IDC_STATUS, L"Настройка виртуального COM-порта…");
        } catch (const Failure& failure) {
            finishUsbIpSetup(ERROR_SUCCESS);
            appendLogMessage(failure.message);
            if (!bridge.active) label(IDC_STATUS, failure.message);
        }
        controls();
    }
    if (usbIpSetup.value && WaitForSingleObject(usbIpSetup.value, 0) == WAIT_OBJECT_0) {
        DWORD result = ERROR_GEN_FAILURE;
        GetExitCodeProcess(usbIpSetup.value, &result);
        usbIpSetup.close();
        finishUsbIpSetup(result);
    }
}

RECT dialogRect(RECT bounds) {
    MapDialogRect(window, &bounds);
    return bounds;
}
SIZE extraSpace() {
    RECT area{};
    GetClientRect(window, &area);
    const auto base = dialogRect({0, 0, 592, 369});
    return {area.right - base.right, area.bottom - base.bottom};
}
struct SettingsLayout {
    RECT motion, input;
    LONG extraWidth;
};

SettingsLayout settingsLayout(SIZE more) {
    auto motion = dialogRect({124, 122, 576, mouseMode ? 221 : 193});
    auto input = dialogRect({124, 204, 576, 331});
    const auto extraWidth = (std::min)((std::max)(0L, more.cx), dialogRect({0, 0, 144, 0}).right);
    motion.right += extraWidth;
    input.right += extraWidth;
    return {motion, input, extraWidth};
}

void layout() {
    const auto more = extraSpace();
    auto place = [](int id, RECT bounds, LONG dx = 0, LONG dy = 0, LONG dw = 0, LONG dh = 0) {
        const auto r = dialogRect(bounds);
        SetWindowPos(control(id), nullptr, r.left + dx, r.top + dy,
            (std::max)(1L, r.right - r.left + dw), (std::max)(1L, r.bottom - r.top + dh),
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
    };
    place(IDC_NAV_EXCHANGE, {8, 68, 102, 88});
    place(IDC_NAV_SETTINGS, {8, 93, 102, 113});
    place(IDC_NAV_STICK, {8, 118, 102, 138});
    place(IDC_NAV_BIND, {8, 143, 102, 163});
    place(IDC_MODE_CONTROLLER, {8, 343, 54, 359}, 0, more.cy);
    place(IDC_MODE_MOUSE, {58, 343, 104, 359}, 0, more.cy);
    place(IDC_TARGET_TYPE_LABEL, {130, 45, 248, 56});
    place(IDC_TARGET_TYPE, {130, 58, 250, 126});
    place(IDC_DEVICE_LABEL, {258, 45, 385, 56}, 0, 0, more.cx);
    place(IDC_DEVICE, {258, 58, 370, 126}, 0, 0, more.cx);
    place(IDC_REFRESH, {377, 58, 427, 74}, more.cx);
    place(IDC_BAUD_LABEL, {433, 45, 483, 56}, more.cx);
    place(IDC_BAUD, {433, 58, 483, 103}, more.cx);
    place(IDC_TOGGLE, {489, 58, 568, 74}, more.cx);
    place(IDC_RENAME, {130, 81, 238, 97});
    place(IDC_EXTERNAL_PORT, netTarget ? RECT{258, 58, 377, 74} : RECT{244, 81, 333, 97});
    const bool upperStatus = netTarget || makcuMode == MakcuMode::Net;
    place(IDC_PAGE_TITLE, {130, 13, upperStatus ? 337 : 562, 40});
    place(IDC_STATUS, upperStatus ? RECT{344, 22, 568, 43} : RECT{344, 81, 568, 104}, 0, 0, more.cx);
    if (netTarget) {
        place(IDC_TARGET_IP_LABEL, {130, 80, 245, 90});
        place(IDC_TARGET_IP, {132, 92, 244, 103});
        place(IDC_TARGET_PORT_LABEL, {261, 80, 327, 90});
        place(IDC_TARGET_PORT, {263, 92, 326, 103});
        place(IDC_TARGET_UUID_LABEL, {347, 80, 466, 90});
        place(IDC_TARGET_UUID, {349, 92, 465, 103}, 0, 0, more.cx);
        place(IDC_TARGET_SAVE, {489, 86, 568, 103}, more.cx);
    } else if (makcuMode == MakcuMode::Net) {
        for (size_t i = 0; i < std::size(netFields); ++i) {
            const auto& field = netFields[i];
            const LONG start = more.cx * static_cast<LONG>(i) / 3;
            const LONG end = more.cx * static_cast<LONG>(i + 1) / 3;
            place(field.caption, {field.left + 6, 80, field.right - 64, 90}, start, 0, end - start);
            place(field.value, {field.left + 5, 91, field.right - 64, 103}, start, 0, end - start);
            place(field.copy, {field.right - 62, 83, field.right - 5, 100}, end);
        }
    }

    place(IDC_LOG_LABEL, {130, 125, 221, 138});
    place(IDC_LOG_FORMAT_LABEL, {228, 125, 270, 138}, more.cx);
    place(IDC_LOG_FORMAT, {273, 122, 348, 179}, more.cx);
    place(IDC_LOG_DIRECTION_LABEL, {360, 125, 424, 138}, more.cx);
    place(IDC_LOG_DIRECTION, {427, 122, 506, 179}, more.cx);
    place(IDC_CLEAR, {516, 122, 568, 138}, more.cx);
    place(IDC_LOG, {132, 145, 566, 293}, 0, 0, more.cx, more.cy);
    place(IDC_STATS, {130, 298, 568, 311}, 0, more.cy, more.cx);
    place(IDC_SEND_HINT, {130, 319, 568, 329}, 0, more.cy, more.cx);
    place(IDC_COMMAND, {132, 335, 453, 352}, 0, more.cy, more.cx);
    place(IDC_ENDING, {464, 335, 508, 389}, more.cx, more.cy);
    place(IDC_SEND, {516, 335, 568, 351}, more.cx, more.cy);

    const auto settings = settingsLayout(more);
    const auto right = settings.extraWidth;
    const auto middle = right / 2;
    place(IDC_SCALE_LABEL, {139, 136, 260, 149});
    place(IDC_MOVE_SCALE, {142, 156, 177, 165});
    place(IDC_SCALE_HINT, {186, 156, 277, 169});
    place(IDC_MOUSE_COMMAND_LABEL, {139, 136, 278, 149});
    place(IDC_MOUSE_COMMAND, {139, 151, 262, 223});
    place(IDC_MOUSE_CUSTOM, {275, 152, 403, 167}, 0, 0, middle);
    place(IDC_CONTROLLER_POLL_LABEL, mouseMode ? RECT{139, 178, 260, 190} : RECT{284, 136, 409, 149}, mouseMode ? 0 : middle);
    place(IDC_CONTROLLER_POLL, mouseMode ? RECT{142, 195, 177, 204} : RECT{287, 156, 321, 165}, mouseMode ? 0 : middle);
    place(IDC_CONTROLLER_POLL_RANGE, mouseMode ? RECT{186, 195, 256, 208} : RECT{330, 156, 404, 169}, mouseMode ? 0 : middle);
    place(IDC_RESTRICTED_SPEED_LABEL, {416, 136, 561, 149}, right);
    place(IDC_RESTRICTED_SPEED, mouseMode ? RECT{416, 151, 561, 170} : RECT{416, 151, 502, 170}, right);
    place(IDC_RESTRICTED_SPEED_HINT, mouseMode ? RECT{416, 173, 561, 188} : RECT{505, 156, 561, 169}, right);
    place(IDC_APPLY, mouseMode ? RECT{500, 196, 561, 213} : RECT{500, 171, 561, 188}, right);
    place(IDC_SETTINGS_STATUS, mouseMode ? RECT{263, 196, 490, 216} : RECT{139, 175, 490, 190}, 0, 0, right);

    place(IDC_RESET_INPUTS_LABEL, {139, 217, 361, 229}, 0, 0, right);
    place(IDC_RESET_INPUTS_VALUE, {139, 231, 388, 243}, 0, 0, right);
    place(IDC_RESET_MODE, {396, 219, 490, 264}, right);
    place(IDC_RESET_INPUTS_EDIT, {500, 219, 561, 235}, right);
    place(IDC_LEFT_BINDING_LABEL, {139, 257, 365, 270}, 0, 0, right);
    place(IDC_LEFT_BINDING, {396, 255, 561, 339}, right);
    place(IDC_ADDITIVE_LABEL, {139, 284, 410, 296}, 0, 0, right);
    place(IDC_ADDITIVE_HINT, {139, 298, 452, 311}, 0, 0, right);
    place(IDC_ADDITIVE_READ, {464, 286, 532, 302}, right);
    place(IDC_ADDITIVE_SWITCH, {536, 286, 561, 302}, right);
    place(IDC_ADDITIVE_STATUS, {139, 313, 561, 327}, 0, 0, right);

    place(IDC_STICK_HINT, {130, 121, 568, 150}, 0, 0, more.cx);
    place(IDC_STICK_PAD, {130, 155, 415, 342}, 0, 0, more.cx, more.cy);
    place(IDC_MOUSE_PAD, {130, 155, 415, 342}, 0, 0, more.cx, more.cy);
    place(IDC_STICK_PHYSICAL_LABEL, {432, 155, 568, 166}, more.cx);
    place(IDC_STICK_PHYSICAL, {432, 170, 568, 205}, more.cx);
    place(IDC_STICK_MANUAL_LABEL, {432, 210, 568, 221}, more.cx);
    place(IDC_STICK_VALUES, {432, 225, 568, 249}, more.cx);
    place(IDC_STICK_BUTTONS, {432, 253, 568, 283}, more.cx);
    place(IDC_STICK_KEYS_LABEL, {432, 287, 568, 298}, more.cx);
    place(IDC_STICK_KEYS, {432, 301, 568, 327}, more.cx);
    place(IDC_STICK_RESET, {486, 333, 568, 349}, more.cx);
    place(IDC_BIND_HINT, {130, 121, 568, 136}, 0, 0, more.cx);
    place(IDC_BIND_DIAGRAM, mouseMode ? RECT{252, 140, 446, 307} : RECT{226, 140, 472, 303}, 0, 0, more.cx);
    for (size_t card = 0; card < bindCardCount(); ++card) {
        const LONG width = mouseMode ? 122 : 96;
        const LONG x = card % 2 ? 568 - width : 130;
        const LONG y = (mouseMode ? 164 : 142) + (mouseMode ? 34 : 23) * static_cast<LONG>(card / 2);
        place(bindControlId(card), {x, y, x + width, y + 19}, card % 2 ? more.cx : 0);
    }
    place(IDC_BIND_REMOVE, {413, 321, 476, 337}, more.cx);
    place(IDC_BIND_ASSIGN, {485, 321, 568, 337}, more.cx);
    place(IDC_BIND_STATUS, {130, 323, 405, 351}, 0, 0, more.cx);
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}
void paintMain(HWND h) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(h, &ps);
    RECT area{};
    GetClientRect(h, &area);
    Ui::fill(dc, area, Ui::background);

    const int side = dialogRect({0, 0, 110, 0}).right;
    Ui::fill(dc, {0, 0, side, area.bottom}, Ui::sidebar);
    Ui::fill(dc, {side, 0, side + 1, area.bottom}, Ui::divider);
    const auto badge = dialogRect({13, 33, 35, 54});
    Ui::panel(dc, badge, Ui::accentTint, Ui::accentTint);
    const int mark = Ui::px(h, 21);
    const int x = (badge.left + badge.right - mark) / 2;
    const int y = (badge.top + badge.bottom - mark) / 2;
    Ui::icon(dc, {x, y, x + mark, y + mark}, Ui::Icon::Link, Ui::accent);

    const int lowerToolbar = dialogRect({0, 0, 0, 108}).bottom;
    Ui::fill(dc, {side + 1, 0, area.right, lowerToolbar}, Ui::toolbar);
    Ui::fill(dc, {side + 1, lowerToolbar, area.right, lowerToolbar + 1}, Ui::divider);
    const auto more = extraSpace();
    const bool netMode = makcuMode == MakcuMode::Net;
    if (netTarget) {
        for (const int id : {IDC_TARGET_IP, IDC_TARGET_PORT, IDC_TARGET_UUID})
            Ui::inputFrame(h, dc, id, Ui::field, 1);
    } else if (netMode) {
        for (size_t i = 0; i < std::size(netFields); ++i) {
            const auto& field = netFields[i];
            auto card = dialogRect({field.left, 77, field.right, 106});
            card.left += more.cx * static_cast<LONG>(i) / 3;
            card.right += more.cx * static_cast<LONG>(i + 1) / 3;
            Ui::panel(dc, card, Ui::surface, Ui::divider);
        }
    }
    if (page == Page::Exchange) {
        Ui::inputFrame(h, dc, IDC_LOG, Ui::well);
        Ui::inputFrame(h, dc, IDC_COMMAND, Ui::field, 3);
        auto separator = dialogRect({130, 313, 568, 313});
        separator.top += more.cy;
        separator.right += more.cx;
        separator.bottom = separator.top + 1;
        Ui::fill(dc, separator, Ui::divider);
    } else if (page == Page::Settings) {
        const auto settings = settingsLayout(more);
        Ui::panel(dc, settings.motion, Ui::surface, Ui::divider);
        Ui::inputFrame(h, dc, IDC_CONTROLLER_POLL, Ui::field, 3);
        if (mouseMode) {
            if (IsWindowVisible(control(IDC_MOUSE_CUSTOM))) Ui::inputFrame(h, dc, IDC_MOUSE_CUSTOM, Ui::field, 2);
        } else {
            Ui::panel(dc, settings.input, Ui::surface, Ui::divider);
            Ui::inputFrame(h, dc, IDC_MOVE_SCALE, Ui::field, 3);
            for (int dividerY : {249, 276}) {
                auto separator = dialogRect({139, dividerY, 561, dividerY});
                separator.right += settings.extraWidth;
                separator.bottom = separator.top + 1;
                Ui::fill(dc, separator, Ui::divider);
            }
        }
    }
    EndPaint(h, &ps);
}

void drawConnectionStatus(const DRAWITEMSTRUCT& item) {
    const auto h = item.hwndItem;
    const auto& bounds = item.rcItem;
    Ui::PaintBuffer buffer(item.hDC, bounds);
    const auto dc = buffer.dc();
    Ui::fill(dc, bounds, Ui::toolbar);

    const auto diameter = Ui::px(h, 7);
    const LONG x = bounds.left + Ui::px(h, 3);
    const LONG y = bounds.top + (bounds.bottom - bounds.top - diameter) / 2;
    const bool busy = usbIpBusy();
    const auto indicator = bridge.active ? Ui::live : busy ? Ui::accent : Ui::muted;
    Ui::circle(dc, {x, y, x + diameter, y + diameter}, bridge.active || busy ? indicator : Ui::toolbar, indicator);

    const auto capacity = GetWindowTextLengthW(h) + 1;
    std::wstring text(capacity, L'\0');
    const auto length = GetWindowTextW(h, text.data(), capacity);
    const auto saved = SaveDC(dc);
    if (const auto font = SendMessageW(h, WM_GETFONT, 0, 0)) SelectObject(dc, reinterpret_cast<HFONT>(font));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, bridge.active ? Ui::text : Ui::muted);
    auto area = bounds;
    area.left = x + diameter + Ui::px(h, 8);
    auto measured = area;
    constexpr UINT flags = DT_LEFT | DT_WORDBREAK | DT_NOPREFIX;
    DrawTextW(dc, text.data(), length, &measured, flags | DT_CALCRECT);
    area.top += (std::max)(0L, (area.bottom - measured.bottom) / 2);
    DrawTextW(dc, text.data(), length, &area, flags | DT_END_ELLIPSIS);
    if (saved) RestoreDC(dc, saved);
}

INT_PTR mainControlColor(UINT message, HDC dc, HWND child) {
    const int id = GetDlgCtrlID(child);
    const bool toolbarLabel = id == IDC_PAGE_TITLE || id == IDC_DEVICE_LABEL || id == IDC_BAUD_LABEL ||
        id == IDC_TARGET_TYPE_LABEL || id == IDC_TARGET_IP_LABEL || id == IDC_TARGET_PORT_LABEL ||
        id == IDC_TARGET_UUID_LABEL;
    COLORREF backdrop = page == Page::Settings ? Ui::surface : Ui::background;
    if (toolbarLabel) backdrop = Ui::toolbar;
    if (id == IDC_BRAND || id == IDC_BRAND_DETAIL) backdrop = Ui::sidebar;
    if (id == IDC_LOG) backdrop = Ui::well;
    if (message == WM_CTLCOLORLISTBOX) backdrop = Ui::field;
    if (message == WM_CTLCOLOREDIT && id != IDC_LOG)
        backdrop = IsWindowEnabled(child) ? Ui::field : Ui::surface;
    for (const auto& field : netFields)
        if (id == field.caption || id == field.value) backdrop = Ui::surface;
    auto brush = Ui::controlColor(message, dc, child, backdrop);
    if (id == IDC_PAGE_TITLE || id == IDC_BRAND || id == IDC_LOG ||
        id == IDC_LOG_LABEL || id == IDC_SCALE_LABEL || id == IDC_STICK_VALUES || id == IDC_ADDITIVE_LABEL ||
        id == IDC_RESET_INPUTS_LABEL || id == IDC_LEFT_BINDING_LABEL || id == IDC_CONTROLLER_POLL_LABEL ||
        id == IDC_RESTRICTED_SPEED_LABEL || id == IDC_MOUSE_COMMAND_LABEL ||
        id == IDC_STICK_PHYSICAL_LABEL || id == IDC_STICK_MANUAL_LABEL || id == IDC_STICK_KEYS_LABEL ||
        id == IDC_NET_IP || id == IDC_NET_PORT || id == IDC_NET_UUID)
        SetTextColor(dc, Ui::text);
    return brush;
}
RECT restrictedSpeedTrack(HWND slider) {
    RECT track{};
    SendMessageW(slider, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&track));
    return track;
}

void setRestrictedSpeedPosition(HWND slider, int position, UINT action) {
    position = std::clamp(position, 0, 100);
    if (static_cast<UINT>(position) == restrictedSpeedPercent()) return;
    SendMessageW(slider, TBM_SETPOS, FALSE, position);
    SendMessageW(GetParent(slider), WM_HSCROLL, MAKEWPARAM(action, position), reinterpret_cast<LPARAM>(slider));
}

void moveRestrictedSpeedThumb(HWND slider, int pointerX) {
    const auto track = restrictedSpeedTrack(slider);
    const auto width = track.right - track.left;
    if (width <= 0) return;
    const auto position = MulDiv(std::clamp<LONG>(pointerX, track.left, track.right) - track.left, 100, width);
    setRestrictedSpeedPosition(slider, position, TB_THUMBTRACK);
}

LRESULT CALLBACK restrictedSpeedInput(HWND slider, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR) {
    static int wheelRemainder = 0;
    switch (msg) {
    case WM_MOUSEWHEEL: {
        wheelRemainder += GET_WHEEL_DELTA_WPARAM(w);
        const auto steps = wheelRemainder / WHEEL_DELTA;
        wheelRemainder %= WHEEL_DELTA;
        if (steps) setRestrictedSpeedPosition(slider, static_cast<int>(restrictedSpeedPercent()) + steps, TB_THUMBPOSITION);
        return 0;
    }
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        SetFocus(slider);
        SetCapture(slider);
        moveRestrictedSpeedThumb(slider, GET_X_LPARAM(l));
        return 0;
    case WM_MOUSEMOVE:
        if (GetCapture() == slider && (w & MK_LBUTTON)) {
            moveRestrictedSpeedThumb(slider, GET_X_LPARAM(l));
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (GetCapture() == slider) {
            moveRestrictedSpeedThumb(slider, GET_X_LPARAM(l));
            ReleaseCapture();
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        SendMessageW(GetParent(slider), WM_HSCROLL, TB_ENDTRACK, reinterpret_cast<LPARAM>(slider));
        break;
    case WM_CANCELMODE:
        if (GetCapture() == slider) ReleaseCapture();
        break;
    case WM_ERASEBKGND: return TRUE;
    case WM_NCDESTROY:
        wheelRemainder = 0;
        RemoveWindowSubclass(slider, restrictedSpeedInput, id);
        break;
    }
    return DefSubclassProc(slider, msg, w, l);
}

void paintRestrictedSpeed(const NMCUSTOMDRAW& item) {
    const auto slider = item.hdr.hwndFrom;
    RECT area{};
    GetClientRect(slider, &area);
    const auto track = restrictedSpeedTrack(slider);
    const auto percent = restrictedSpeedPercent();
    const LONG radius = Ui::px(slider, 5);
    const LONG thickness = Ui::px(slider, 2);
    const LONG x = track.left + MulDiv(track.right - track.left, percent, 100);
    const LONG y = (area.top + area.bottom) / 2;
    Ui::fill(item.hdc, area, Ui::surface);
    Ui::fill(item.hdc, {track.left, y - thickness, track.right, y + thickness}, Ui::border);
    if (percent)
        Ui::fill(item.hdc, {track.left, y - thickness, x, y + thickness}, Ui::accent);
    const RECT dot{x - radius, y - radius, x + radius, y + radius};
    Ui::circle(item.hdc, dot, Ui::accent, Ui::accent);
    if (GetFocus() == slider && !(SendMessageW(slider, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
        DrawFocusRect(item.hdc, &area);
}

INT_PTR CALLBACK dialog(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
    case WM_INITDIALOG: {
        window = h;
        netTarget = setting(targetTypeKey, 0) == 1;
        mouseMode = netTarget || setting(mouseModeKey, 0) == 1;
        targetEndpoint.ip = configText(L"TargetNetIp");
        const auto targetPort = configNumber(L"TargetNetPort", 0);
        targetEndpoint.port = targetPort <= 65535 ? static_cast<unsigned>(targetPort) : 0;
        targetEndpoint.uuid = configText(L"TargetNetUuid");
        label(IDC_NAV_STICK, mouseMode ? L"Mouse" : L"Стик");
        Ui::windowFrame(h);
        for (const auto id : modeIds) Ui::styleButton(control(id));
        for (int id : {IDC_MODE_CONTROLLER, IDC_MODE_MOUSE}) Ui::styleButton(control(id));
        Ui::styleButton(control(IDC_OLD_OPTIONS));
        bridge.setOldVersionReply(savedOldVersionReply());
        for (int id : {IDC_NAV_EXCHANGE, IDC_NAV_SETTINGS, IDC_NAV_STICK, IDC_NAV_BIND, IDC_REFRESH, IDC_RENAME, IDC_EXTERNAL_PORT,
                       IDC_TOGGLE, IDC_CLEAR, IDC_SEND, IDC_APPLY, IDC_RESET_INPUTS_EDIT,
                       IDC_ADDITIVE_READ, IDC_ADDITIVE_SWITCH, IDC_BIND_ASSIGN, IDC_BIND_REMOVE, IDC_STICK_RESET,
                       IDC_TARGET_SAVE})
            Ui::styleButton(control(id));
        for (size_t card = 0; card < _countof(bindCards); ++card) {
            const auto button = control(bindControlId(card));
            Ui::styleButton(button);
            SetWindowSubclass(button, bindCardKeys, 1, 0);
        }
        SetWindowSubclass(control(IDC_BIND_DIAGRAM), bindDiagramProc, 1, 0);
        SetWindowSubclass(control(IDC_MOUSE_PAD), mousePadProc, 1, 0);
        const auto comboHeight = dialogRect({0, 0, 0, 15}).bottom;
        Ui::styleCombo(control(IDC_DEVICE), comboHeight, Ui::toolbar);
        Ui::styleCombo(control(IDC_TARGET_TYPE), comboHeight, Ui::toolbar);
        for (const auto* name : {L"Kmbox B | Makcu", L"Kmbox NET"})
            SendMessageW(control(IDC_TARGET_TYPE), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        SendMessageW(control(IDC_TARGET_TYPE), CB_SETCURSEL, netTarget ? 1 : 0, 0);
        Ui::styleCombo(control(IDC_BAUD), comboHeight, Ui::toolbar, Ui::ComboContent::CenteredText);
        Ui::styleCombo(control(IDC_ENDING), comboHeight, Ui::background);
        for (int id : {IDC_LOG_FORMAT, IDC_LOG_DIRECTION}) Ui::styleCombo(control(id), comboHeight, Ui::background);
        Ui::styleCombo(control(IDC_RESET_MODE), comboHeight, Ui::surface);
        Ui::styleCombo(control(IDC_MOUSE_COMMAND), comboHeight, Ui::surface);
        for (const auto* command : {L"km.move_now(x,y)", L"km.move(x,y)", L"Custom"})
            SendMessageW(control(IDC_MOUSE_COMMAND), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(command));
        Ui::styleEdit(control(IDC_MOUSE_CUSTOM));
        SendMessageW(control(IDC_MOUSE_CUSTOM), EM_SETLIMITTEXT, 72, 0);
        Ui::styleCombo(control(IDC_LEFT_BINDING), comboHeight, Ui::surface, Ui::ComboContent::ControllerButtons);
        pageFont = CreateFontW(-Ui::px(h, 29), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        brandFont = CreateFontW(-Ui::px(h, 19), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        SendMessageW(control(IDC_PAGE_TITLE), WM_SETFONT, reinterpret_cast<WPARAM>(pageFont), FALSE);
        SendMessageW(control(IDC_BRAND), WM_SETFONT, reinterpret_cast<WPARAM>(brandFont), FALSE);
        initStickPad(control(IDC_STICK_PAD), bridge);
        RECT rect{}; GetWindowRect(h, &rect);
        minimum = {rect.right - rect.left, rect.bottom - rect.top};
        mono = CreateFontW(-MulDiv(9, GetDpiForWindow(h), 72), 0,0,0, FW_NORMAL, FALSE,FALSE,FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
        const HWND log = control(IDC_LOG);
        SendMessageW(log, EM_SETTEXTMODE, TM_PLAINTEXT, 0);
        SendMessageW(log, WM_SETFONT, reinterpret_cast<WPARAM>(mono), FALSE);
        CHARFORMAT2W logText{};
        logText.cbSize = sizeof(logText);
        logText.dwMask = CFM_COLOR;
        logText.crTextColor = Ui::text;
        SendMessageW(log, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&logText));
        SendMessageW(log, EM_SETBKGNDCOLOR, FALSE, Ui::well);
        // A null target and a width of 1 disable Rich Edit word wrap.
        SendMessageW(log, EM_SETTARGETDEVICE, 0, 1);
        SendMessageW(log, EM_EXLIMITTEXT, 0, 400000);
        SendMessageW(control(IDC_COMMAND), EM_SETLIMITTEXT, 4096, 0);
        SendMessageW(control(IDC_COMMAND), WM_SETFONT, reinterpret_cast<WPARAM>(mono), TRUE);
        commandProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(control(IDC_COMMAND),
            GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(commandInput)));
        for (int id : {IDC_LOG, IDC_COMMAND, IDC_MOVE_SCALE, IDC_CONTROLLER_POLL})
            Ui::styleEdit(control(id));
        for (const auto& field : netFields) {
            const auto edit = control(field.value);
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(mono), FALSE);
            Ui::styleEdit(edit);
            SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
            Ui::styleButton(control(field.copy));
        }
        label(IDC_NET_IP, netEndpoint.ip);
        label(IDC_NET_PORT, std::to_wstring(netEndpoint.port));
        label(IDC_NET_UUID, netEndpoint.uuid);
        for (const auto id : {IDC_TARGET_IP, IDC_TARGET_PORT, IDC_TARGET_UUID}) {
            const auto edit = control(id);
            Ui::styleEdit(edit);
            SendMessageW(edit, EM_SETLIMITTEXT, id == IDC_TARGET_PORT ? 5 : 24, 0);
        }
        label(IDC_TARGET_IP, targetEndpoint.ip);
        label(IDC_TARGET_PORT, targetEndpoint.port ? std::to_wstring(targetEndpoint.port) : L"");
        label(IDC_TARGET_UUID, targetEndpoint.uuid);
        SendMessageW(control(IDC_RESTRICTED_SPEED), TBM_SETRANGE, FALSE, MAKELPARAM(0, 100));
        SendMessageW(control(IDC_RESTRICTED_SPEED), TBM_SETPAGESIZE, 0, 1);
        SetWindowSubclass(control(IDC_RESTRICTED_SPEED), restrictedSpeedInput, 1, 0);
        for (auto s : {L"CRLF", L"LF", L"CR", L"Нет"})
            SendMessageW(control(IDC_ENDING), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
        SendMessageW(control(IDC_ENDING), CB_SETCURSEL, std::min(setting(L"CommandEnding", 0), 3UL), 0);
        for (auto format : {L"ASCII + HEX", L"ASCII", L"HEX"})
            SendMessageW(control(IDC_LOG_FORMAT), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(format));
        logFormat = static_cast<LogFormat>(std::min(setting(L"LogFormat", static_cast<DWORD>(LogFormat::Ascii)), 2UL));
        SendMessageW(control(IDC_LOG_FORMAT), CB_SETCURSEL, static_cast<WPARAM>(logFormat), 0);
        for (auto direction : {L"Все", L"К устройству", L"К клиенту", L"От клиента"})
            SendMessageW(control(IDC_LOG_DIRECTION), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(direction));
        logDirection = static_cast<LogDirection>(std::min(setting(L"LogDirection", 0), 3UL));
        SendMessageW(control(IDC_LOG_DIRECTION), CB_SETCURSEL, static_cast<WPARAM>(logDirection), 0);
        loadBaud();
        loadSettings();
        selectedResetInputs = configNumber(resetInputsKey, ControllerState::defaultResetInputs) &
            ControllerState::resettableInputs;
        resetOnIdle = setting(resetModeKey, 1) != 0;
        for (const auto* mode : {L"По паузе", L"По кнопкам"})
            SendMessageW(control(IDC_RESET_MODE), CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(mode));
        SendMessageW(control(IDC_RESET_MODE), CB_SETCURSEL, resetOnIdle ? 0 : 1, 0);
        updateResetMode();
        loadLeftBinding();
        loadInputBindings();
        showPage(Page::Exchange);
        chosen = configText(L"Device");
        autoStartPending = setting(L"Enabled", 1) != 0;
        selectPorts(); showIdle(); controls(); showTraffic(); layout();
        SetTimer(h, 1, 80, nullptr);
        SetTimer(h, controllerTimer, controllerPollIntervalMs, nullptr);
        if (makcuMode != MakcuMode::Net) beginUsbIpSetup();
        else tryAutoStart();
        SetFocus(control(netTarget && IsWindowEnabled(control(IDC_TARGET_IP)) ? IDC_TARGET_IP :
            IsWindowEnabled(control(IDC_DEVICE)) && !netTarget ? IDC_DEVICE : IDC_NAV_EXCHANGE));
        return FALSE;
    }
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: paintMain(h); return TRUE;
    case WM_NOTIFY: {
        const auto& info = *reinterpret_cast<const NMHDR*>(l);
        if (info.idFrom != IDC_RESTRICTED_SPEED || info.code != NM_CUSTOMDRAW) return FALSE;
        const auto& item = *reinterpret_cast<const NMCUSTOMDRAW*>(l);
        if (item.dwDrawStage != CDDS_PREPAINT) return FALSE;
        paintRestrictedSpeed(item);
        SetWindowLongPtrW(h, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
        return TRUE;
    }
    case WM_HSCROLL: {
        if (reinterpret_cast<HWND>(l) != control(IDC_RESTRICTED_SPEED)) return FALSE;
        const auto limit = restrictedSpeedPercent();
        const auto previous = mouseMode ? static_cast<unsigned>(mouseMotion.limit) : bridge.restrictedMaxSpeed.load();
        if (limit != previous) {
            const auto status = setConfigNumber(mouseMode ? mouseLimitKey : restrictedSpeedKey, limit);
            if (status == ERROR_SUCCESS) {
                if (mouseMode) {
                    mouseMotion.limit = static_cast<int>(limit);
                    bridge.setMouseMotion(mouseMotion);
                } else bridge.setRestrictedMaxSpeed(limit);
            } else {
                SendMessageW(control(IDC_RESTRICTED_SPEED), TBM_SETPOS, TRUE, previous);
                label(IDC_SETTINGS_STATUS, L"Не удалось сохранить лимит. " + systemMessage(status));
            }
            updateRestrictedSpeedLabel();
            InvalidateRect(reinterpret_cast<HWND>(l), nullptr, FALSE);
            return TRUE;
        }
        if (LOWORD(w) != TB_ENDTRACK) {
            // The native thumb can invalidate a smaller area than the custom track needs.
            InvalidateRect(reinterpret_cast<HWND>(l), nullptr, FALSE);
            updateRestrictedSpeedLabel();
        }
        return TRUE;
    }
    case WM_CTLCOLORDLG: return Ui::controlColor(msg, reinterpret_cast<HDC>(w), h, Ui::background);
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
        return mainControlColor(msg, reinterpret_cast<HDC>(w), reinterpret_cast<HWND>(l));
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(l);
        if (item.CtlID == IDC_STATUS) {
            drawConnectionStatus(item);
            return TRUE;
        }
        if (item.CtlID >= firstBindControl && item.CtlID <= IDC_BIND_RS) {
            const auto card = item.CtlID - firstBindControl;
            if (mouseMode) {
                Ui::drawButton(item, Ui::background, false, card == selectedBindCard());
                return TRUE;
            }
            const auto& button = bindCards[card];
            const auto target = inputBindings.target(button.source);
            Ui::drawBindingButton(item, button.glyph, bindCardName(button.source),
                bindingTargetName(target, true).c_str(), target != 0, card == selectedBindCard());
            return TRUE;
        }
        if (item.CtlType == ODT_COMBOBOX) { Ui::drawComboItem(item); return TRUE; }
        if (item.CtlType != ODT_BUTTON) return FALSE;
        if (item.CtlID >= IDC_MODE_V4 && item.CtlID <= IDC_MODE_NET) {
            Ui::drawButton(item, Ui::sidebar, item.CtlID - IDC_MODE_V4 == static_cast<UINT>(makcuMode));
            return TRUE;
        }
        if (item.CtlID == IDC_MODE_CONTROLLER || item.CtlID == IDC_MODE_MOUSE) {
            Ui::drawButton(item, Ui::sidebar, (item.CtlID == IDC_MODE_MOUSE) == mouseMode);
            return TRUE;
        }
        if (item.CtlID == IDC_OLD_OPTIONS) {
            Ui::drawButton(item, Ui::sidebar, false);
            return TRUE;
        }
        for (int i = 0; i < static_cast<int>(_countof(navIds)); ++i) {
            if (item.CtlID != static_cast<UINT>(navIds[i])) continue;
            Ui::drawButton(item, Ui::sidebar, false, static_cast<int>(page) == i, navIcons[i]);
            return TRUE;
        }
        if (item.CtlID == IDC_ADDITIVE_SWITCH) {
            Ui::drawSwitch(item, additiveState.value_or(false));
            return TRUE;
        }
        for (const auto& field : netFields) {
            if (item.CtlID != static_cast<UINT>(field.copy)) continue;
            Ui::drawButton(item, Ui::surface, false, field.copy == copiedNetField);
            return TRUE;
        }
        const bool toolbarButton = item.CtlID == IDC_TOGGLE || item.CtlID == IDC_REFRESH ||
            item.CtlID == IDC_RENAME || item.CtlID == IDC_EXTERNAL_PORT;
        const auto backdrop = toolbarButton ? Ui::toolbar :
            page == Page::Settings ? Ui::surface : Ui::background;
        const bool primary = (item.CtlID == IDC_TOGGLE && !bridge.active) ||
            item.CtlID == IDC_APPLY || item.CtlID == IDC_SEND || item.CtlID == IDC_BIND_ASSIGN;
        Ui::drawButton(item, backdrop, primary);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) >= firstBindControl && LOWORD(w) <= IDC_BIND_RS) {
            const auto action = HIWORD(w);
            if (capturingBinding) return TRUE;
            if (action == BN_CLICKED || action == BN_SETFOCUS || action == BN_DBLCLK)
                selectBindCard(LOWORD(w) - firstBindControl);
            if (action == BN_DBLCLK) captureInputBinding();
            return TRUE;
        }
        if (HIWORD(w) == CBN_DROPDOWN) {
            Ui::fitComboList(reinterpret_cast<HWND>(l));
            return TRUE;
        }
        switch (LOWORD(w)) {
        case IDC_MODE_V4: chooseMakcuMode(MakcuMode::V4); break;
        case IDC_MODE_OLD: chooseMakcuMode(MakcuMode::Old); break;
        case IDC_MODE_NET: chooseMakcuMode(MakcuMode::Net); break;
        case IDC_MODE_CONTROLLER: chooseInputMode(false); break;
        case IDC_MODE_MOUSE: chooseInputMode(true); break;
        case IDC_TARGET_TYPE:
            if (HIWORD(w) == CBN_SELCHANGE)
                chooseTarget(SendMessageW(control(IDC_TARGET_TYPE), CB_GETCURSEL, 0, 0) == 1);
            break;
        case IDC_TARGET_SAVE:
            if (netTarget && !bridge.active && HIWORD(w) == BN_CLICKED) {
                try {
                    saveTargetEndpoint();
                    label(IDC_STATUS, L"Параметры Kmbox NET сохранены.");
                } catch (const Failure& e) { label(IDC_STATUS, e.message); }
            }
            break;
        case IDC_NET_COPY_IP:
        case IDC_NET_COPY_PORT:
        case IDC_NET_COPY_UUID:
            if (makcuMode == MakcuMode::Net && HIWORD(w) == BN_CLICKED)
                for (const auto& field : netFields)
                    if (field.copy == LOWORD(w)) copyNetValue(field);
            break;
        case IDC_OLD_OPTIONS:
            if (makcuMode == MakcuMode::Old && editOldVersionReply(window)) bridge.setOldVersionReply(savedOldVersionReply());
            break;
        case IDC_NAV_EXCHANGE: showPage(Page::Exchange); break;
        case IDC_NAV_SETTINGS: showPage(Page::Settings); break;
        case IDC_NAV_STICK: showPage(Page::Stick); break;
        case IDC_STICK_RESET: cancelManualInput(); break;
        case IDC_NAV_BIND: showPage(Page::Bind); break;
        case IDC_BIND_ASSIGN: captureInputBinding(); break;
        case IDC_BIND_REMOVE: saveInputBinding(selectedBindCard(), 0); break;
        case IDC_MOUSE_COMMAND:
            if (HIWORD(w) == CBN_SELCHANGE) {
                setPageVisibility(page);
                label(IDC_SETTINGS_STATUS, L"Нажмите «Применить», чтобы сохранить изменения.");
                RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_NOERASE);
            }
            break;
        case IDC_LOG_FORMAT:
        case IDC_LOG_DIRECTION:
            if (HIWORD(w) == CBN_SELCHANGE) {
                const auto selection = SendDlgItemMessageW(h, LOWORD(w), CB_GETCURSEL, 0, 0);
                if (selection == CB_ERR) break;
                if (LOWORD(w) == IDC_LOG_FORMAT) {
                    logFormat = static_cast<LogFormat>(selection);
                    saveNumber(L"LogFormat", static_cast<DWORD>(selection));
                } else {
                    logDirection = static_cast<LogDirection>(selection);
                    saveNumber(L"LogDirection", static_cast<DWORD>(selection));
                }
                dirtyLogRow = 0;
                displayLog();
            }
            break;
        case IDC_RESET_MODE:
            if (HIWORD(w) == CBN_SELCHANGE) {
                resetOnIdle = SendMessageW(control(IDC_RESET_MODE), CB_GETCURSEL, 0, 0) == 0;
                saveNumber(resetModeKey, resetOnIdle ? 1 : 0);
                updateResetMode();
            }
            break;
        case IDC_RESET_INPUTS_EDIT: editResetInputs(); break;
        case IDC_LEFT_BINDING:
            if (HIWORD(w) == CBN_SELCHANGE) selectLeftBinding();
            break;
        case IDC_ADDITIVE_READ: readAdditive(); break;
        case IDC_ADDITIVE_SWITCH:
            if (additiveState && IsWindowEnabled(control(IDC_ADDITIVE_SWITCH))) readAdditive(!*additiveState);
            break;
        case IDC_APPLY: applySettings(); break;
        case IDC_MOVE_SCALE:
        case IDC_MOUSE_CUSTOM:
        case IDC_CONTROLLER_POLL:
            if (HIWORD(w) == EN_CHANGE) label(IDC_SETTINGS_STATUS, L"Нажмите «Применить», чтобы сохранить изменения.");
            break;
        case IDC_COMMAND:
            if (HIWORD(w) == EN_CHANGE)
                enable(IDC_SEND, bridge.active && GetWindowTextLengthW(control(IDC_COMMAND)) > 0);
            break;
        case IDC_SEND: sendCommand(); break;
        case IDC_ENDING:
            if (HIWORD(w) == CBN_SELCHANGE) {
                const auto selection = SendMessageW(control(IDC_ENDING), CB_GETCURSEL, 0, 0);
                if (selection != CB_ERR) saveNumber(L"CommandEnding", static_cast<DWORD>(selection));
            }
            break;
        case IDC_BAUD:
            if (!netTarget && HIWORD(w) == CBN_SELCHANGE) saveNumber(L"Baud", selectedBaud());
            break;
        case IDC_DEVICE:
            if (HIWORD(w) == CBN_SELCHANGE) {
                int i = static_cast<int>(SendMessageW(control(IDC_DEVICE), CB_GETCURSEL, 0, 0));
                if (i >= 0 && static_cast<size_t>(i) < choices.size()) {
                    chosen = choices[i].id;
                    autoStartPending = false;
                    setConfigText(L"Device", chosen);
                }
                controls();
            }
            break;
        case IDC_REFRESH: if (IsWindowEnabled(control(IDC_REFRESH))) { selectPorts(); controls(); showIdle(); } break;
        case IDC_RENAME:
        case IDC_EXTERNAL_PORT:
            if (IsWindowEnabled(control(LOWORD(w)))) {
                const bool external = LOWORD(w) == IDC_EXTERNAL_PORT;
                if (external && !externalPort.working) {
                    if (const auto number = chooseVirtualCom(GetModuleHandleW(nullptr), h, preferredCom())) {
                        const auto status = setConfigNumber(L"VirtualCom", *number);
                        if (status == ERROR_SUCCESS) beginUsbIpSetup();
                        else MessageBoxW(h, systemMessage(status).c_str(), L"Виртуальный COM", MB_OK | MB_ICONWARNING);
                    }
                    break;
                }
                const auto& id = external ? externalPort.id : chosen;
                portBeforeEdit = external ? externalPort.name : L"";
                try { nameEditor.value = launchElevated(L"--edit-port-name " + id, SW_SHOWNORMAL); }
                catch (const Failure& e) { MessageBoxW(h, e.message.c_str(), L"COM-порт", MB_OK | MB_ICONINFORMATION); }
                controls();
            }
            break;
        case IDC_TOGGLE:
            if (IsWindowEnabled(control(IDC_TOGGLE))) { if (bridge.active) turnOff(); else turnOn(); }
            break;
        case IDC_CLEAR: clearLog(); break;
        case IDCANCEL: SendMessageW(h, WM_CLOSE, 0, 0); break;
        }
        return TRUE;
    case WM_COPYDATA: {
        const auto* request = reinterpret_cast<const COPYDATASTRUCT*>(l);
        DWORD sender = 0;
        GetWindowThreadProcessId(reinterpret_cast<HWND>(w), &sender);
        if (!sender || !request || request->dwData != pauseForPortChange || request->cbData || !nameEditor.value ||
            sender != GetProcessId(nameEditor.value)) return FALSE;
        if (bridge.active) {
            resumeAfterPortEdit = true;
            cancelManualInput();
            inputBindings.update(std::nullopt);
            mouseBindings.updateButtons(std::nullopt);
            bridge.stop();
            controls();
            label(IDC_STATUS, L"Переподключение физического порта…");
        }
        SetWindowLongPtrW(h, DWLP_MSGRESULT, TRUE);
        return TRUE;
    }
    case WM_DEVICECHANGE: if (w == DBT_DEVNODES_CHANGED) scanNeeded = true; return FALSE;
    case WM_TIMER: {
        if (w == netCopyTimer) {
            KillTimer(h, netCopyTimer);
            clearNetCopyFeedback();
            return TRUE;
        }
        if (w == controllerTimer) {
            if ((!mouseMode && !resetOnIdle) || page == Page::Stick || (activeBindings().hasMappings() && !capturingBinding))
                bridge.requestControllerState();
            if (activeBindings().hasMappings() || bindingDeliveryFailed) updateBindingOutput();
            if (page == Page::Stick) refreshStickView();
            return TRUE;
        }
        finishAdditive();
        pollUsbIpSetup();
        refreshOldRates();
        if (closeWhenSettingsFinish && !additiveTask.valid()) {
            SendMessageW(h, WM_CLOSE, 0, 0);
            return TRUE;
        }
        if (nameEditor.value && WaitForSingleObject(nameEditor.value, 0) == WAIT_OBJECT_0) {
            DWORD result = ERROR_GEN_FAILURE;
            GetExitCodeProcess(nameEditor.value, &result);
            nameEditor.close();
            selectPorts();
            if (!portBeforeEdit.empty() && !externalPort.name.empty() && externalPort.name != portBeforeEdit)
                saveNumber(L"VirtualCom", wcstoul(externalPort.name.c_str() + 3, nullptr, 10));
            portBeforeEdit.clear();
            if (resumeAfterPortEdit) {
                resumeAfterPortEdit = false;
                turnOn(false);
            } else if (bridge.active) showActivePort();
            controls();
            if (result) MessageBoxW(h, systemMessage(result).c_str(), L"COM-порт", MB_OK | MB_ICONWARNING);
        }
        if (scanNeeded) {
            scanNeeded = false;
            selectPorts();
            controls();
            if (!netTarget && bridge.active &&
                std::none_of(choices.begin(), choices.end(), [](const Port& p) { return p.id == chosen; })) {
                turnOff(); label(IDC_STATUS, L"Устройство отключено. Мост выключен.");
            } else if (bridge.active) showActivePort();
            else tryAutoStart();
        }
        if (bridge.active && bridge.error.load()) {
            auto err = bridge.error.load();
            turnOff(); label(IDC_STATUS, L"Обмен остановлен: " + systemMessage(err));
        }
        showTraffic();
        if (!mouseMode && page == Page::Settings && resetOnIdle) showMotionInterval();
        return TRUE;
    }
    case WM_SIZE: if (window && control(IDC_LOG) && w != SIZE_MINIMIZED) layout(); return FALSE;
    case WM_GETMINMAXINFO:
        if (minimum.cx) { auto m = reinterpret_cast<MINMAXINFO*>(l); m->ptMinTrackSize = {minimum.cx,minimum.cy}; return TRUE; }
        break;
    case WM_CLOSE:
        if (nameEditor.value || usbIpStartup) return TRUE;
        if (additiveTask.valid()) { closeWhenSettingsFinish = true; return TRUE; }
        cancelManualInput();
        inputBindings.update(std::nullopt);
        mouseBindings.updateButtons(std::nullopt);
        KillTimer(h, 1); KillTimer(h, controllerTimer); bridge.stop(); refreshOldRates(); EndDialog(h, 0); return TRUE;
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE && window) cancelManualInput();
        return FALSE;
    }
    return FALSE;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command, int) {
    constexpr wchar_t setupPrefix[] = L"--prepare-usbip ";
    if (wcsncmp(command, setupPrefix, _countof(setupPrefix) - 1) == 0) {
        const auto* input = command + _countof(setupPrefix) - 1;
        if (!*input || wcsspn(input, L"0123456789") != wcslen(input)) return ERROR_INVALID_PARAMETER;
        const auto number = wcstoul(input, nullptr, 10);
        return number >= 1 && number <= 256 ? static_cast<int>(prepareRezoUsbIp(number)) : ERROR_INVALID_PARAMETER;
    }
    constexpr wchar_t editPrefix[] = L"--edit-port-name ";
    if (wcsncmp(command, editPrefix, _countof(editPrefix) - 1) == 0) {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
        Ui::Runtime theme;
        return editDeviceName(instance, command + _countof(editPrefix) - 1);
    }
    if (*command && wcscmp(command, L"--net") != 0) return ERROR_INVALID_PARAMETER;
    Handle singleton;
    singleton.value = CreateMutexW(nullptr, FALSE, L"Local\\Rezo.SerialBridge.1");
    if (!singleton.value || GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"#32770", rezoWindowTitle);
        if (existing) { ShowWindow(existing, SW_RESTORE); SetForegroundWindow(existing); }
        return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    Ui::Runtime theme;
    try {
        initializeConfig();
        const auto storedMode = setting(L"MakcuMode", 0);
        if (storedMode <= static_cast<DWORD>(MakcuMode::Net)) makcuMode = static_cast<MakcuMode>(storedMode);
        if (wcscmp(command, L"--net") == 0) makcuMode = MakcuMode::Net;
        if (const auto ip = configText(L"KmboxNetIp"); !ip.empty()) netEndpoint.ip = ip;
        if (const auto uuid = configText(L"KmboxNetUuid"); !uuid.empty()) netEndpoint.uuid = uuid;
        const auto netPort = configNumber(L"KmboxNetPort", netEndpoint.port);
        netEndpoint.port = netPort <= 65535 ? static_cast<unsigned>(netPort) : 0;
    } catch (const Failure& failure) {
        MessageBoxW(nullptr, failure.message.c_str(), rezoWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    } catch (const std::exception&) {
        MessageBoxW(nullptr, L"Не удалось запустить RezoBridge.", rezoWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    HMODULE richEdit = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!richEdit) {
        MessageBoxW(nullptr, L"Не удалось загрузить компонент журнала Windows.", rezoWindowTitle, MB_OK | MB_ICONERROR);
        return 1;
    }
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_BAR_CLASSES};
    InitCommonControlsEx(&common);
    auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_MAIN), nullptr, dialog, 0);
    Ui::releaseMouseImage();
    FreeLibrary(richEdit);
    bridge.stop();
    usbIp.reset();
    if (mono) DeleteObject(mono);
    if (pageFont) DeleteObject(pageFont);
    if (brandFont) DeleteObject(brandFont);
    return result == -1 ? 1 : 0;
}
