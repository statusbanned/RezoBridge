#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

void initializeConfig();
std::wstring configText(const wchar_t* key);
uint64_t configNumber(const wchar_t* key, uint64_t fallback);
DWORD setConfigText(const wchar_t* key, const std::wstring& value);
DWORD setConfigNumber(const wchar_t* key, uint64_t value);
