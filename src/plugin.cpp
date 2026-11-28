// bcpview - Total Commander Lister plugin for .BCP data files extracted from a .bacpac
// Shows rows in a virtual ListView; the file is memory-mapped and indexed in a background thread.
#include "bcpcore.hpp"
#include "model.hpp"
#include <windows.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <atomic>
#include <string>
#include <vector>

#define EXPORT extern "C" __declspec(dllexport)

// ---- listplug.h subset ----
#define lc_copy 1
#define lc_newparams 2
#define lc_selectall 3
#define lc_setpercent 4
#define lcs_findfirst 1
#define lcs_matchcase 2
#define lcs_wholewords 4
#define lcs_backwards 8
#define itm_percent 0xFFFE
#define LISTPLUGIN_OK 0
#define LISTPLUGIN_ERROR 1
struct ListDefaultParamStruct { int size; DWORD PluginInterfaceVersionLow, PluginInterfaceVersionHi; char DefaultIniName[MAX_PATH]; };

static HINSTANCE g_inst;
static const wchar_t* kClass = L"BcpViewLister";
enum { WM_APP_SCHEMA = WM_APP + 1, WM_APP_FAIL, WM_APP_DONE };
enum { ID_LIST = 1, ID_STATUS, ID_EDIT, TIMER_ID = 1 };
static const int CHECKPOINT = 64;          // index every 64th row offset
static const size_t CELL_DISPLAY_CHARS = 1000;

struct Viewer {
    HWND hwnd = nullptr, parent = nullptr, list = nullptr, status = nullptr, edit = nullptr;
    HFONT font = nullptr, mono = nullptr;
    WNDPROC oldList = nullptr, oldEdit = nullptr;
    std::wstring path, modelPath, tableName, failText;
    HANDLE file = INVALID_HANDLE_VALUE, mapping = nullptr, thread = nullptr;
    const uint8_t* base = nullptr;
    uint64_t size = 0;
    std::vector<bcp::Column> cols;  // set by worker before WM_APP_SCHEMA, then read-only
    int codepage = 1252;
    CRITICAL_SECTION cs;
    std::vector<uint64_t> checkpoints; // guarded by cs
    std::wstring indexError;           // guarded by cs
    std::atomic<uint64_t> rowsIndexed{0};
    std::atomic<bool> cancel{false}, done{false};
    bool schemaReady = false, widthsSet = false;
    uint64_t shown = 0;
    int lastPercent = -1;
    // row cache (UI thread only)
    int64_t cacheRow = -1;
    uint64_t cacheNext = 0;
    std::vector<bcp::Field> cacheFields;
    std::vector<std::wstring> cacheText;
};

static void subclass(Viewer* v, HWND h);

// ---------------- helpers ----------------

static std::wstring thousands(uint64_t v) {
    static wchar_t sep = 0;
    if (!sep) {
        wchar_t b[8] = {};
        sep = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_STHOUSAND, b, 8) > 1 ? b[0] : L',';
    }
    std::wstring s = std::to_wstring(v), r;
    int n = 0;
    for (int i = (int)s.size() - 1; i >= 0; --i) { r.insert(r.begin(), s[i]); if (++n % 3 == 0 && i) r.insert(r.begin(), sep); }
    return r;
}

static std::wstring toW(const std::string& s) { return bcp::fromUtf8((const uint8_t*)s.data(), s.size()); }

static bool isNumeric(bcp::Kind k) {
    using namespace bcp;
    return k == K_TINYINT || k == K_SMALLINT || k == K_INT || k == K_BIGINT || k == K_REAL || k == K_FLOAT ||
           k == K_MONEY || k == K_SMALLMONEY || k == K_DECIMAL || k == K_BIT;
}

static std::wstring sanitize(const std::wstring& s) {
    std::wstring r;
    r.reserve(s.size() < CELL_DISPLAY_CHARS ? s.size() : CELL_DISPLAY_CHARS + 1);
    for (size_t i = 0; i < s.size(); ++i) {
        if (r.size() >= CELL_DISPLAY_CHARS) { r.push_back(0x2026); break; }
        wchar_t c = s[i];
        if (c == L'\r') { r.push_back(0x21B5); if (i + 1 < s.size() && s[i + 1] == L'\n') ++i; }
        else if (c == L'\n') r.push_back(0x21B5);
        else if (c < 0x20) r.push_back(L' ');
        else r.push_back(c);
    }
    return r;
}

static std::wstring hexDump(const uint8_t* p, uint64_t n) {
    std::wstring s;
    wchar_t b[16];
    for (uint64_t o = 0; o < n; o += 16) {
        swprintf(b, 16, L"%08llX  ", (unsigned long long)o); s += b;
        for (int i = 0; i < 16; ++i) {
            if (o + i < n) { swprintf(b, 16, L"%02X ", p[o + i]); s += b; } else s += L"   ";
            if (i == 7) s += L' ';
        }
        s += L" ";
        for (int i = 0; i < 16 && o + i < n; ++i) { uint8_t c = p[o + i]; s.push_back(c >= 32 && c < 127 ? (wchar_t)c : L'.'); }
        s += L"\r\n";
    }
    return s;
}

// ---------------- row access (UI thread) ----------------

static bool getRow(Viewer* v, int64_t row) {
    if (row == v->cacheRow) return true;
    uint64_t off; int64_t r;
    if (v->cacheRow >= 0 && row > v->cacheRow && row - v->cacheRow < CHECKPOINT) { off = v->cacheNext; r = v->cacheRow + 1; }
    else {
        EnterCriticalSection(&v->cs);
        size_t k = (size_t)(row / CHECKPOINT);
        bool ok = k < v->checkpoints.size();
        off = ok ? v->checkpoints[k] : 0;
        LeaveCriticalSection(&v->cs);
        if (!ok) return false;
        r = (int64_t)k * CHECKPOINT;
    }
    std::string err;
    uint64_t next = off;
    for (;; ++r) {
        if (!bcp::parseRow(v->base, v->size, off, v->cols, v->cacheFields, next, err)) { v->cacheRow = -1; return false; }
        if (r == row) break;
        off = next;
    }
    v->cacheRow = row; v->cacheNext = next;
    v->cacheText.resize(v->cols.size());
    for (size_t i = 0; i < v->cols.size(); ++i)
        v->cacheText[i] = sanitize(bcp::format(v->base, v->cols[i], v->cacheFields[i], v->codepage));
    return true;
}

static std::wstring fullValue(Viewer* v, size_t col) { // of cached row
    return bcp::format(v->base, v->cols[col], v->cacheFields[col], v->codepage, 16u << 20);
}

// ---------------- worker ----------------

static DWORD WINAPI worker(LPVOID arg) {
    Viewer* v = (Viewer*)arg;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    TableDef td;
    std::wstring err;
    if (!resolveTable(v->path, v->modelPath, v->codepage, td, err)) {
        v->failText = err;
        PostMessageW(v->hwnd, WM_APP_FAIL, 0, 0);
        CoUninitialize();
        return 0;
    }
    v->tableName = td.name;
    // Pick the first layout that parses the beginning of the file cleanly.
    auto cands = layoutCandidates(td);
    std::string perr, firstErr;
    int chosen = -1;
    for (size_t ci = 0; ci < cands.size() && chosen < 0; ++ci) {
        std::vector<bcp::Field> f;
        uint64_t off = 0, next;
        bool ok = !cands[ci].empty();
        for (int r = 0; ok && r < 2000 && off < v->size; ++r) {
            if (!bcp::parseRow(v->base, v->size, off, cands[ci], f, next, perr)) { ok = false; if (ci == 0) firstErr = perr; }
            off = next;
        }
        if (ok) chosen = (int)ci;
    }
    v->cols = cands[chosen < 0 ? 0 : chosen];
    if (v->cols.empty()) {
        v->failText = L"Table " + td.name + L" has no columns in model.xml.";
        PostMessageW(v->hwnd, WM_APP_FAIL, 0, 0);
        CoUninitialize();
        return 0;
    }
    PostMessageW(v->hwnd, WM_APP_SCHEMA, 0, 0);

    std::vector<bcp::Field> f;
    uint64_t off = 0, next, row = 0;
    std::vector<uint64_t> pending;
    while (off < v->size) {
        if (row % CHECKPOINT == 0) pending.push_back(off);
        if (!bcp::parseRow(v->base, v->size, off, v->cols, f, next, perr)) {
            wchar_t b[64]; swprintf(b, 64, L"stopped at row %llu (offset %llu): ", (unsigned long long)row + 1, (unsigned long long)off);
            EnterCriticalSection(&v->cs);
            v->indexError = b + toW(perr);
            LeaveCriticalSection(&v->cs);
            break;
        }
        off = next; ++row;
        if ((row & 4095) == 0) {
            EnterCriticalSection(&v->cs);
            v->checkpoints.insert(v->checkpoints.end(), pending.begin(), pending.end());
            LeaveCriticalSection(&v->cs);
            pending.clear();
            v->rowsIndexed.store(row);
            if (v->cancel.load()) break;
        }
    }
    EnterCriticalSection(&v->cs);
    v->checkpoints.insert(v->checkpoints.end(), pending.begin(), pending.end());
    LeaveCriticalSection(&v->cs);
    v->rowsIndexed.store(row);
    v->done.store(true);
    PostMessageW(v->hwnd, WM_APP_DONE, 0, 0);
    CoUninitialize();
    return 0;
}

// ---------------- UI ----------------

static void layout(Viewer* v) {
    RECT rc; GetClientRect(v->hwnd, &rc);
    SendMessageW(v->status, WM_SIZE, 0, 0);
    RECT sr; GetWindowRect(v->status, &sr);
    int sh = sr.bottom - sr.top;
    HWND main = v->edit ? v->edit : v->list;
    MoveWindow(main, 0, 0, rc.right, rc.bottom - sh, TRUE);
}

static void updateStatus(Viewer* v) {
    std::wstring s = v->tableName.empty() ? L"Reading model.xml\x2026" : v->tableName;
    if (v->schemaReady) {
        uint64_t n = v->rowsIndexed.load();
        s += L"   |   " + thousands(v->cols.size()) + L" columns   |   " + thousands(n) + (n == 1 ? L" row" : L" rows");
        if (!v->done.load()) s += L" (indexing\x2026)";
        EnterCriticalSection(&v->cs);
        std::wstring e = v->indexError;
        LeaveCriticalSection(&v->cs);
        if (!e.empty()) s += L"   |   \x26A0 " + e;
    }
    SendMessageW(v->status, SB_SETTEXTW, 0, (LPARAM)s.c_str());
}

static void setupColumns(Viewer* v) {
    LVCOLUMNW c = {};
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
    c.fmt = LVCFMT_LEFT; c.cx = 56; c.pszText = (LPWSTR)L"#";
    SendMessageW(v->list, LVM_INSERTCOLUMNW, 0, (LPARAM)&c);
    for (size_t i = 0; i < v->cols.size(); ++i) {
        c.fmt = isNumeric(v->cols[i].kind) ? LVCFMT_RIGHT : LVCFMT_LEFT;
        c.cx = 100;
        c.pszText = (LPWSTR)v->cols[i].name.c_str();
        SendMessageW(v->list, LVM_INSERTCOLUMNW, (WPARAM)(i + 1), (LPARAM)&c);
    }
}

static void autoWidths(Viewer* v) {
    HDC dc = GetDC(v->list);
    HGDIOBJ old = SelectObject(dc, v->font);
    auto w = [&](const std::wstring& s) { SIZE sz = {}; GetTextExtentPoint32W(dc, s.c_str(), (int)(s.size() < 200 ? s.size() : 200), &sz); return (int)sz.cx; };
    uint64_t n = v->rowsIndexed.load(); if (n > 200) n = 200;
    std::vector<int> width(v->cols.size());
    for (size_t i = 0; i < v->cols.size(); ++i) width[i] = w(v->cols[i].name) + 24;
    for (uint64_t r = 0; r < n; ++r) {
        if (!getRow(v, (int64_t)r)) break;
        for (size_t i = 0; i < v->cols.size(); ++i) { int x = w(v->cacheText[i]) + 16; if (x > width[i]) width[i] = x; }
    }
    int numW = w(thousands(v->rowsIndexed.load() < 1000 ? 1000 : v->rowsIndexed.load())) + 20;
    SendMessageW(v->list, LVM_SETCOLUMNWIDTH, 0, numW);
    for (size_t i = 0; i < v->cols.size(); ++i) SendMessageW(v->list, LVM_SETCOLUMNWIDTH, i + 1, width[i] > 400 ? 400 : width[i]);
    SelectObject(dc, old);
    ReleaseDC(v->list, dc);
    v->widthsSet = true;
}

static void refreshCount(Viewer* v) {
    uint64_t n = v->rowsIndexed.load();
    if (n > 0x7FFFFFFE) n = 0x7FFFFFFE;
    if (n != v->shown) {
        bool first = v->shown == 0;
        v->shown = n;
        SendMessageW(v->list, LVM_SETITEMCOUNT, (WPARAM)n, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        if (first) ListView_SetItemState(v->list, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
    }
    if (!v->widthsSet && (n >= 200 || v->done.load())) autoWidths(v);
    updateStatus(v);
}

static void showFailure(Viewer* v, const std::wstring& msg) {
    std::wstring text = L"bcpview could not decode this file.\r\n\r\n" + msg + L"\r\n\r\nFile: " + v->path;
    if (!v->modelPath.empty()) text += L"\r\nModel: " + v->modelPath;
    if (v->base) text += L"\r\n\r\nFirst bytes:\r\n\r\n" + hexDump(v->base, v->size < 4096 ? v->size : 4096);
    ShowWindow(v->list, SW_HIDE);
    v->edit = CreateWindowExW(0, L"EDIT", text.c_str(), WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE |
                              ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL, 0, 0, 10, 10, v->hwnd, (HMENU)ID_EDIT, g_inst, nullptr);
    SendMessageW(v->edit, WM_SETFONT, (WPARAM)v->mono, TRUE);
    subclass(v, v->edit);
    layout(v);
    SetFocus(v->edit);
    SendMessageW(v->status, SB_SETTEXTW, 0, (LPARAM)L"Could not decode");
}

static void copyRows(Viewer* v, bool all) {
    if (!v->schemaReady) return;
    HCURSOR oc = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    std::wstring out;
    for (size_t i = 0; i < v->cols.size(); ++i) { if (i) out += L'\t'; out += v->cols[i].name; }
    out += L"\r\n";
    auto quote = [](const std::wstring& s) {
        if (s.find_first_of(L"\t\r\n\"") == std::wstring::npos) return s;
        std::wstring r = L"\"";
        for (wchar_t c : s) { if (c == L'"') r += L'"'; r += c; }
        return r + L"\"";
    };
    int row = all ? 0 : ListView_GetNextItem(v->list, -1, LVNI_SELECTED);
    while (row >= 0 && (uint64_t)row < v->shown) {
        if (getRow(v, row)) {
            for (size_t i = 0; i < v->cols.size(); ++i) { if (i) out += L'\t'; out += quote(fullValue(v, i)); }
            out += L"\r\n";
        }
        row = all ? row + 1 : ListView_GetNextItem(v->list, row, LVNI_SELECTED);
    }
    if (OpenClipboard(v->hwnd)) {
        EmptyClipboard();
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (out.size() + 1) * sizeof(wchar_t));
        if (h) {
            memcpy(GlobalLock(h), out.c_str(), (out.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(h);
            if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
        }
        CloseClipboard();
    }
    SetCursor(oc);
}

static void selectAll(Viewer* v) {
    if (v->edit) { SendMessageW(v->edit, EM_SETSEL, 0, -1); return; }
    ListView_SetItemState(v->list, -1, LVIS_SELECTED, LVIS_SELECTED);
}

static void reportPercent(Viewer* v);

// Classic subclassing (works with comctl32 v5 and v6). Forwards keys we don't use to Lister.
static LRESULT CALLBACK childProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Viewer* v = (Viewer*)GetPropW(h, L"bcpview");
    WNDPROC old = h == v->list ? v->oldList : v->oldEdit;
    if (msg == WM_KEYDOWN) {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (ctrl && wp == 'C' && !v->edit) { copyRows(v, false); return 0; }
        if (ctrl && wp == 'A') { selectAll(v); return 0; }
        switch (wp) {
        case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: case VK_PRIOR: case VK_NEXT: case VK_HOME: case VK_END:
        case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_APPS: {
            LRESULT r = CallWindowProcW(old, h, msg, wp, lp);
            reportPercent(v);
            return r;
        }
        case 'C': if (ctrl) break; // Ctrl+C in the error text box: default copy
            // fall through
        default:
            PostMessageW(v->parent, WM_KEYDOWN, wp, lp); // let Lister handle Esc, N/P, 1-7, F-keys...
            return 0;
        }
    }
    if (msg == WM_CHAR) return 0; // no incremental-search beeps
    if (msg == WM_NCDESTROY) { RemovePropW(h, L"bcpview"); SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)old); }
    LRESULT r = CallWindowProcW(old, h, msg, wp, lp);
    if (msg == WM_VSCROLL || msg == WM_MOUSEWHEEL) reportPercent(v);
    return r;
}

static void subclass(Viewer* v, HWND h) {
    SetPropW(h, L"bcpview", v);
    WNDPROC old = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)childProc);
    if (h == v->list) v->oldList = old; else v->oldEdit = old;
}

static LRESULT onNotify(Viewer* v, NMHDR* nm) {
    if (nm->hwndFrom != v->list) return 0;
    if (nm->code == LVN_GETDISPINFOW) {
        LVITEMW& it = ((NMLVDISPINFOW*)nm)->item;
        if (!(it.mask & LVIF_TEXT) || !it.pszText || it.cchTextMax <= 0) return 0;
        std::wstring s;
        if (it.iSubItem == 0) s = thousands((uint64_t)it.iItem + 1);
        else if (getRow(v, it.iItem) && (size_t)it.iSubItem <= v->cols.size()) s = v->cacheText[it.iSubItem - 1];
        else s = L"<error>";
        lstrcpynW(it.pszText, s.c_str(), it.cchTextMax);
        return 0;
    }
    if (nm->code == NM_CUSTOMDRAW) {
        NMLVCUSTOMDRAW* cd = (NMLVCUSTOMDRAW*)nm;
        switch (cd->nmcd.dwDrawStage) {
        case CDDS_PREPAINT: return CDRF_NOTIFYITEMDRAW;
        case CDDS_ITEMPREPAINT: return CDRF_NOTIFYSUBITEMDRAW;
        case CDDS_ITEMPREPAINT | CDDS_SUBITEM: {
            bool gray = cd->iSubItem == 0;
            if (!gray && getRow(v, (int64_t)cd->nmcd.dwItemSpec) && (size_t)cd->iSubItem <= v->cols.size())
                gray = v->cacheFields[cd->iSubItem - 1].null;
            cd->clrText = GetSysColor(gray ? COLOR_GRAYTEXT : COLOR_WINDOWTEXT);
            return CDRF_DODEFAULT;
        }
        }
        return CDRF_DODEFAULT;
    }
    return 0;
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Viewer* v = (Viewer*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_SIZE: if (v) layout(v); return 0;
    case WM_SETFOCUS: if (v) SetFocus(v->edit ? v->edit : v->list); return 0;
    case WM_NOTIFY: if (v) return onNotify(v, (NMHDR*)lp); return 0;
    case WM_APP_SCHEMA:
        v->schemaReady = true;
        setupColumns(v);
        SetTimer(h, TIMER_ID, 150, nullptr);
        refreshCount(v);
        return 0;
    case WM_APP_DONE:
        KillTimer(h, TIMER_ID);
        refreshCount(v);
        if (v->shown == 0) {
            EnterCriticalSection(&v->cs);
            std::wstring e = v->indexError;
            LeaveCriticalSection(&v->cs);
            if (!e.empty()) showFailure(v, L"Table " + v->tableName + L": " + e);
        }
        return 0;
    case WM_APP_FAIL: showFailure(v, v->failText); return 0;
    case WM_TIMER:
        if (v && wp == TIMER_ID) refreshCount(v);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void reportPercent(Viewer* v) {
    if (!v->shown || v->edit) return;
    int top = ListView_GetTopIndex(v->list);
    int pct = (int)((uint64_t)top * 100 / v->shown);
    if (pct != v->lastPercent) { v->lastPercent = pct; PostMessageW(v->parent, WM_COMMAND, MAKELONG(pct, itm_percent), (LPARAM)v->hwnd); }
}

// ---------------- exports ----------------

EXPORT HWND __stdcall ListLoadW(HWND parent, WCHAR* fileToLoad, int /*showFlags*/) {
    static bool registered = false;
    if (!registered) {
        INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
        InitCommonControlsEx(&icc);
        WNDCLASSW wc = {};
        wc.lpfnWndProc = wndProc; wc.hInstance = g_inst; wc.lpszClassName = kClass;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        RegisterClassW(&wc);
        registered = true;
    }
    Viewer* v = new Viewer();
    InitializeCriticalSection(&v->cs);
    v->path = fileToLoad;
    v->parent = parent;
    v->file = CreateFileW(fileToLoad, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (v->file == INVALID_HANDLE_VALUE) { DeleteCriticalSection(&v->cs); delete v; return nullptr; }
    LARGE_INTEGER sz; GetFileSizeEx(v->file, &sz);
    v->size = (uint64_t)sz.QuadPart;
    std::wstring mapErr;
    if (v->size) {
        v->mapping = CreateFileMappingW(v->file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (v->mapping) v->base = (const uint8_t*)MapViewOfFile(v->mapping, FILE_MAP_READ, 0, 0, 0);
        if (!v->base) mapErr = sizeof(void*) == 4 ? L"Could not map the file into memory (too large for 32-bit Total Commander; use the 64-bit version)."
                                                  : L"Could not map the file into memory.";
    }
    RECT rc; GetClientRect(parent, &rc);
    v->hwnd = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, rc.right, rc.bottom, parent, nullptr, g_inst, nullptr);
    SetWindowLongPtrW(v->hwnd, GWLP_USERDATA, (LONG_PTR)v);
    NONCLIENTMETRICSW ncm = {}; ncm.cbSize = sizeof ncm;
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    v->font = CreateFontIndirectW(&ncm.lfMessageFont);
    LOGFONTW mf = ncm.lfMessageFont; lstrcpyW(mf.lfFaceName, L"Consolas"); mf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    v->mono = CreateFontIndirectW(&mf);
    v->status = CreateWindowExW(0, STATUSCLASSNAMEW, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, v->hwnd, (HMENU)ID_STATUS, g_inst, nullptr);
    SendMessageW(v->status, WM_SETFONT, (WPARAM)v->font, FALSE);
    v->list = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS,
                              0, 0, 10, 10, v->hwnd, (HMENU)ID_LIST, g_inst, nullptr);
    SendMessageW(v->list, WM_SETFONT, (WPARAM)v->font, FALSE);
    ListView_SetExtendedListViewStyle(v->list, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP | LVS_EX_LABELTIP);
    SetWindowTheme(v->list, L"Explorer", nullptr);
    subclass(v, v->list);
    layout(v);
    updateStatus(v);
    SetFocus(v->list);
    if (!mapErr.empty()) { showFailure(v, mapErr); return v->hwnd; }
    v->thread = CreateThread(nullptr, 0, worker, v, 0, nullptr);
    return v->hwnd;
}

EXPORT HWND __stdcall ListLoad(HWND parent, char* fileToLoad, int showFlags) {
    int n = MultiByteToWideChar(CP_ACP, 0, fileToLoad, -1, nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, fileToLoad, -1, &w[0], n);
    return ListLoadW(parent, &w[0], showFlags);
}

EXPORT void __stdcall ListCloseWindow(HWND listWin) {
    Viewer* v = (Viewer*)GetWindowLongPtrW(listWin, GWLP_USERDATA);
    if (!v) { DestroyWindow(listWin); return; }
    v->cancel.store(true);
    if (v->thread) { WaitForSingleObject(v->thread, INFINITE); CloseHandle(v->thread); }
    KillTimer(listWin, TIMER_ID);
    SetWindowLongPtrW(listWin, GWLP_USERDATA, 0);
    DestroyWindow(listWin);
    if (v->base) UnmapViewOfFile(v->base);
    if (v->mapping) CloseHandle(v->mapping);
    if (v->file != INVALID_HANDLE_VALUE) CloseHandle(v->file);
    if (v->font) DeleteObject(v->font);
    if (v->mono) DeleteObject(v->mono);
    DeleteCriticalSection(&v->cs);
    delete v;
}

EXPORT void __stdcall ListGetDetectString(char* detect, int maxlen) {
    lstrcpynA(detect, "EXT=\"BCP\"", maxlen);
}

EXPORT void __stdcall ListSetDefaultParams(ListDefaultParamStruct*) {}

EXPORT int __stdcall ListSendCommand(HWND listWin, int command, int parameter) {
    Viewer* v = (Viewer*)GetWindowLongPtrW(listWin, GWLP_USERDATA);
    if (!v) return LISTPLUGIN_ERROR;
    switch (command) {
    case lc_copy:
        if (v->edit) SendMessageW(v->edit, WM_COPY, 0, 0); else copyRows(v, false);
        return LISTPLUGIN_OK;
    case lc_selectall: selectAll(v); return LISTPLUGIN_OK;
    case lc_setpercent:
        if (v->shown && !v->edit) {
            int row = (int)((uint64_t)parameter * (v->shown - 1) / 100);
            ListView_EnsureVisible(v->list, row, FALSE);
            reportPercent(v);
        }
        return LISTPLUGIN_OK;
    }
    return LISTPLUGIN_ERROR;
}

static bool matchText(const std::wstring& hay, const std::wstring& needle, bool matchCase, bool whole) {
    std::wstring h = hay, n = needle;
    if (!matchCase) {
        if (!h.empty()) CharLowerBuffW(&h[0], (DWORD)h.size());
        if (!n.empty()) CharLowerBuffW(&n[0], (DWORD)n.size());
    }
    for (size_t p = h.find(n); p != std::wstring::npos; p = h.find(n, p + 1)) {
        if (!whole) return true;
        bool l = p == 0 || !IsCharAlphaNumericW(h[p - 1]);
        bool r = p + n.size() >= h.size() || !IsCharAlphaNumericW(h[p + n.size()]);
        if (l && r) return true;
    }
    return false;
}

EXPORT int __stdcall ListSearchTextW(HWND listWin, WCHAR* searchString, int flags) {
    Viewer* v = (Viewer*)GetWindowLongPtrW(listWin, GWLP_USERDATA);
    if (!v || v->edit || !v->schemaReady || !v->shown || !searchString || !*searchString) return LISTPLUGIN_ERROR;
    bool back = flags & lcs_backwards;
    int64_t n = (int64_t)v->shown;
    int64_t cur = ListView_GetNextItem(v->list, -1, LVNI_FOCUSED);
    int64_t row = (flags & lcs_findfirst) || cur < 0 ? (back ? n - 1 : 0) : (back ? cur - 1 : cur + 1);
    HCURSOR oc = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    std::wstring needle = searchString;
    for (; row >= 0 && row < n; row += back ? -1 : 1) {
        if (!getRow(v, row)) continue;
        for (size_t i = 0; i < v->cols.size(); ++i) {
            if (v->cacheFields[i].null) continue;
            if (matchText(fullValue(v, i), needle, flags & lcs_matchcase, flags & lcs_wholewords)) {
                ListView_SetItemState(v->list, -1, 0, LVIS_SELECTED);
                ListView_SetItemState(v->list, (int)row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EnsureVisible(v->list, (int)row, FALSE);
                SetCursor(oc);
                return LISTPLUGIN_OK;
            }
        }
    }
    SetCursor(oc);
    return LISTPLUGIN_ERROR;
}

EXPORT int __stdcall ListSearchText(HWND listWin, char* searchString, int flags) {
    int n = MultiByteToWideChar(CP_ACP, 0, searchString, -1, nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, searchString, -1, &w[0], n);
    return ListSearchTextW(listWin, &w[0], flags);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_inst = inst; DisableThreadLibraryCalls(inst); }
    return TRUE;
}
