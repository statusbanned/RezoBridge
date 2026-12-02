#pragma once
#include <windows.h>
#include <string>

std::wstring rezoUsbIpPort();
DWORD attachRezoUsbIp();
DWORD prepareRezoUsbIp(unsigned preferred);
