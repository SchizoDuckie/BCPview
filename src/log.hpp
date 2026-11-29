// log.hpp - small diagnostic log next to the plugin DLL (fallback %LOCALAPPDATA%), UTF-8, reset when > 1 MB.
#pragma once
#include <windows.h>
#include <cstdarg>
#include <cwchar>
#include <string>

static HINSTANCE logModule();
static std::wstring g_logPath;

static bool canWrite(const std::wstring& p) {
    HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

// Log file: next to bcpview.wlx64; if that folder is not writable, %LOCALAPPDATA%\bcpview.log.
static const std::wstring& logPath() {
    if (!g_logPath.empty()) return g_logPath;
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(logModule(), buf, MAX_PATH * 2);
    std::wstring p = buf;
    size_t sl = p.find_last_of(L"\\/");
    if (sl != std::wstring::npos) p = p.substr(0, sl + 1) + L"bcpview.log";
    if (sl == std::wstring::npos || !canWrite(p)) {
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
        p = (n && n < MAX_PATH * 2) ? std::wstring(buf) + L"\\bcpview.log" : std::wstring();
    }
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!p.empty() && GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) && (a.nFileSizeHigh || a.nFileSizeLow > (1u << 20))) DeleteFileW(p.c_str());
    g_logPath = p.empty() ? L"(no writable location)" : p;
    return g_logPath;
}

static void logw(const wchar_t* fmt, ...) {
    const std::wstring& path = logPath();
    if (path[0] == L'(') return;
    wchar_t msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vswprintf(msg, 2048, fmt, ap);
    va_end(ap);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[2200];
    swprintf(line, 2200, L"%04d-%02d-%02d %02d:%02d:%02d.%03d [%5lu] %ls\r\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond, t.wMilliseconds, GetCurrentThreadId(), msg);
    int bn = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
    std::string b(bn, '\0');
    WideCharToMultiByte(CP_UTF8, 0, line, -1, &b[0], bn, nullptr, nullptr);
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(h, b.data(), (DWORD)(bn - 1), &w, nullptr);
    CloseHandle(h);
}

static std::wstring sysError(DWORD e) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, (LPWSTR)&buf, 0, nullptr);
    std::wstring s = buf ? buf : L"";
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    wchar_t c[32];
    swprintf(c, 32, L" (error %lu)", e);
    return s + c;
}
