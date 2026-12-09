// g6_module_path.hpp: where a plugin DLL lives, for the example plugins (the Mods menu's glyph folder, the settings
// demo's first-run files). Settings themselves go through the SDK (gta6mod/settings.hpp), not through these.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace g6path {

// Full path of the module that contains `address` (a function of the calling DLL), or "".
inline std::wstring module_file(const void* address) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &m))
        return {};
    wchar_t path[MAX_PATH * 2] = {};
    const DWORD n = GetModuleFileNameW(m, path, static_cast<DWORD>(sizeof path / sizeof path[0]));
    if (n == 0 || n >= sizeof path / sizeof path[0]) return {};
    return std::wstring(path, n);
}

// The folder of that module, with a trailing backslash.
inline std::wstring module_dir(const void* address) {
    const std::wstring s = module_file(address);
    const std::size_t cut = s.find_last_of(L"\\/");
    return cut == std::wstring::npos ? std::wstring() : s.substr(0, cut + 1);
}

// Its name without folder and extension ("g6settingsdemo").
inline std::wstring module_stem(const void* address) {
    std::wstring s = module_file(address);
    const std::size_t slash = s.find_last_of(L"\\/");
    if (slash != std::wstring::npos) s = s.substr(slash + 1);
    const std::size_t dot = s.find_last_of(L'.');
    return dot == std::wstring::npos ? s : s.substr(0, dot);
}

inline std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Writes a new file; false when it exists already or cannot be written.
inline bool write_new_file(const std::wstring& path, const std::string& text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const bool ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &put, nullptr) && put == text.size();
    CloseHandle(h);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

}  // namespace g6path
