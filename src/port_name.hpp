#pragma once
#include <windows.h>
#include <optional>
#include <string>

inline constexpr wchar_t rezoUsbIpDeviceId[] = L"USB\\VID_1A86&PID_55D3\\RezoUsbIpBridge01";
inline constexpr wchar_t rezoWindowTitle[] = L"Rezo · COM-мост";
inline constexpr ULONG_PTR pauseForPortChange = 0x525A434F;

bool physicalPortId(const std::wstring& id);
int editDeviceName(HINSTANCE instance, const wchar_t* id);
std::optional<unsigned> chooseVirtualCom(HINSTANCE instance, HWND owner, unsigned preferred);
DWORD setRezoUsbIpNumber(unsigned number);
