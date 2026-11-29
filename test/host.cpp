// host.cpp - minimal stand-in for Total Commander's Lister: loads the plugin, opens a file, dumps what the ListView shows.
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <string>

typedef HWND(__stdcall* LoadW)(HWND, WCHAR*, int);
typedef void(__stdcall* Close)(HWND);
typedef int(__stdcall* SearchW)(HWND, WCHAR*, int);
typedef int(__stdcall* SendCmd)(HWND, int, int);
typedef void(__stdcall* Detect)(char*, int);

static void out(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string b(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &b[0], n, nullptr, nullptr);
    fwrite(b.data(), 1, b.size(), stdout);
    fflush(stdout);
}

static std::wstring winText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize(n);
    return s;
}

static std::wstring statusText(HWND sb) {
    wchar_t b[2048] = {};
    SendMessageW(sb, SB_GETTEXTW, 0, (LPARAM)b);
    return b;
}

static void pump(DWORD ms) {
    DWORD end = GetTickCount() + ms;
    while ((int)(end - GetTickCount()) > 0) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(10);
    }
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 3) { printf("host <plugin> <file> [search] [maxrows]\n"); return 1; }
    HMODULE m = LoadLibraryW(argv[1]);
    if (!m) { printf("LoadLibrary failed %lu\n", GetLastError()); return 1; }
    auto load = (LoadW)GetProcAddress(m, "ListLoadW");
    auto close = (Close)GetProcAddress(m, "ListCloseWindow");
    auto search = (SearchW)GetProcAddress(m, "ListSearchTextW");
    auto cmd = (SendCmd)GetProcAddress(m, "ListSendCommand");
    auto det = (Detect)GetProcAddress(m, "ListGetDetectString");
    char d[256]; det(d, 256); printf("detect: %s\n", d);
    WNDCLASSW wc = {}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"Host";
    RegisterClassW(&wc);
    HWND host = CreateWindowExW(0, L"Host", L"host", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 1200, 700, nullptr, nullptr, wc.hInstance, nullptr);
    DWORD t0 = GetTickCount();
    HWND lw = load(host, argv[2], 0);
    if (!lw) { printf("ListLoadW returned NULL\n"); return 1; }
    printf("ListLoadW returned in %lu ms\n", GetTickCount() - t0);
    HWND list = FindWindowExW(lw, nullptr, L"SysListView32", nullptr);
    HWND sb = FindWindowExW(lw, nullptr, L"msctls_statusbar32", nullptr);
    std::wstring st;
    for (int i = 0; i < 600; ++i) { // up to 60 s
        pump(100);
        st = statusText(sb);
        if (st.find(L"indexing") == std::wstring::npos && st.find(L"Reading") == std::wstring::npos) break;
    }
    printf("ready after %lu ms\n", GetTickCount() - t0);
    out(L"status: " + st + L"\n");
    HWND edit = FindWindowExW(lw, nullptr, L"Edit", nullptr);
    if (edit) { std::wstring t = winText(edit); out(L"ERROR VIEW:\n" + t.substr(0, 3000) + L"\n"); close(lw); return 2; }
    wchar_t sortEnv[64] = {};
    if (GetEnvironmentVariableW(L"BCP_SORT", sortEnv, 64)) { // "col,clicks"
        int scol = _wtoi(sortEnv), clicks = wcschr(sortEnv, L',') ? _wtoi(wcschr(sortEnv, L',') + 1) : 1;
        for (int k = 0; k < clicks; ++k) {
            NMLISTVIEW nm = {}; nm.hdr.hwndFrom = list; nm.hdr.idFrom = 1; nm.hdr.code = LVN_COLUMNCLICK; nm.iSubItem = scol;
            DWORD s0 = GetTickCount();
            SendMessageW(lw, WM_NOTIFY, 1, (LPARAM)&nm);
            for (int i = 0; i < 600; ++i) { pump(50); if (statusText(sb).find(L"sorting by") == std::wstring::npos) break; }
            printf("click %d done in %lu ms\n", k + 1, GetTickCount() - s0);
        }
        out(L"status: " + statusText(sb) + L"\n");
    }
    HWND hdr = (HWND)SendMessageW(list, LVM_GETHEADER, 0, 0);
    int ncol = (int)SendMessageW(hdr, HDM_GETITEMCOUNT, 0, 0);
    int nrow = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
    int maxRows = argc > 4 ? _wtoi(argv[4]) : 20;
    printf("columns=%d rows=%d\n", ncol, nrow);
    if (GetEnvironmentVariableW(L"BCP_WIDTHS", nullptr, 0)) {
        printf("widths:");
        for (int c = 0; c < ncol && c < 8; ++c) printf(" %d", (int)SendMessageW(list, LVM_GETCOLUMNWIDTH, c, 0));
        printf("\n");
    }
    std::wstring line;
    for (int c = 0; c < ncol; ++c) {
        wchar_t b[256] = {}; LVCOLUMNW col = {}; col.mask = LVCF_TEXT; col.pszText = b; col.cchTextMax = 256;
        SendMessageW(list, LVM_GETCOLUMNW, c, (LPARAM)&col);
        line += (c ? L"\t" : L"") + std::wstring(b);
    }
    out(L"HDR\t" + line + L"\n");
    for (int r = 0; r < nrow && r < maxRows; ++r) {
        line.clear();
        for (int c = 0; c < ncol; ++c) {
            wchar_t b[2048] = {}; LVITEMW it = {}; it.iSubItem = c; it.pszText = b; it.cchTextMax = 2048;
            SendMessageW(list, LVM_GETITEMTEXTW, r, (LPARAM)&it);
            line += (c ? L"\t" : L"") + std::wstring(b);
        }
        out(L"ROW\t" + line + L"\n");
    }
    if (argc > 3 && argv[3][0]) {
        int res = search(lw, argv[3], 1);
        int foc = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED);
        out(L"search '" + std::wstring(argv[3]) + L"': " + (res == 0 ? L"found" : L"not found"));
        printf(" focused=%d\n", foc);
        res = search(lw, argv[3], 0);
        foc = (int)SendMessageW(list, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_FOCUSED);
        printf("search next: %s focused=%d\n", res == 0 ? "found" : "not found", foc);
    }
    if (nrow <= 10) {
        cmd(lw, 3, 0); // select all
        cmd(lw, 1, 0); // copy
        if (OpenClipboard(host)) {
            HANDLE h = GetClipboardData(CF_UNICODETEXT);
            if (h) { std::wstring s((wchar_t*)GlobalLock(h)); GlobalUnlock(h); out(L"CLIPBOARD:\n" + s.substr(0, 4000) + L"\n"); }
            else printf("clipboard empty\n");
            CloseClipboard();
        }
    }
    if (argc > 8) { // save test: row col path raw
        typedef int(__stdcall* SaveCell)(HWND, int, int, const WCHAR*, int);
        auto sc = (SaveCell)GetProcAddress(m, "BcpViewSaveCell");
        int r = sc(lw, _wtoi(argv[5]), _wtoi(argv[6]), argv[7], _wtoi(argv[8]));
        printf("savecell -> %d\n", r);
    }
    wchar_t viewEnv[64] = {};
    if (GetEnvironmentVariableW(L"BCP_VIEW", viewEnv, 64)) { // "row,col"
        typedef HWND(__stdcall* OpenValue)(HWND, int, int);
        auto ov = (OpenValue)GetProcAddress(m, "BcpViewOpenValue");
        HWND vw = ov(lw, _wtoi(viewEnv), _wtoi(wcschr(viewEnv, L',') + 1));
        pump(300);
        HWND ed = vw ? FindWindowExW(vw, nullptr, L"Edit", nullptr) : nullptr;
        out(L"VIEW title: " + (vw ? winText(vw) : std::wstring(L"(none)")) + L"\n" + (ed ? winText(ed) : std::wstring()) + L"\nENDVIEW\n");
    }
    t0 = GetTickCount();
    close(lw);
    printf("closed in %lu ms\n", GetTickCount() - t0);
    return 0;
}
