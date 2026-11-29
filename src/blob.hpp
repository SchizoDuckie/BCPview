// blob.hpp - value viewer, save-to-file and column export. Included by plugin.cpp (single translation unit).
#pragma once
#include <commdlg.h>
#include <shobjidl.h>

// ---------- value helpers ----------

static bool isBinaryKind(bcp::Kind k) {
    using namespace bcp;
    return k == K_BINARY || k == K_IMAGE || k == K_UDT || k == K_VARIANT || k == K_TIMESTAMP || k == K_VECTOR;
}

// Recognize common file formats by their first bytes. Returns extension (with dot) and a short label.
static bool sniff(const uint8_t* p, size_t n, const wchar_t*& ext, const wchar_t*& label) {
    struct M { const char* magic; size_t len, at; const wchar_t* ext; const wchar_t* label; };
    static const M m[] = {
        {"\x89PNG\r\n\x1a\n", 8, 0, L".png", L"PNG"}, {"\xFF\xD8\xFF", 3, 0, L".jpg", L"JPEG"},
        {"GIF8", 4, 0, L".gif", L"GIF"}, {"%PDF", 4, 0, L".pdf", L"PDF"}, {"PK\x03\x04", 4, 0, L".zip", L"ZIP"},
        {"\x1F\x8B", 2, 0, L".gz", L"GZIP"}, {"BM", 2, 0, L".bmp", L"BMP"}, {"WEBP", 4, 8, L".webp", L"WEBP"},
        {"\x00\x00\x01\x00", 4, 0, L".ico", L"ICO"}, {"ftyp", 4, 4, L".mp4", L"MP4"}, {"ID3", 3, 0, L".mp3", L"MP3"},
        {"OggS", 4, 0, L".ogg", L"OGG"}, {"7z\xBC\xAF\x27\x1C", 6, 0, L".7z", L"7Z"}, {"Rar!", 4, 0, L".rar", L"RAR"},
        {"\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8, 0, L".doc", L"OLE (doc/xls)"}, {"II*\x00", 4, 0, L".tif", L"TIFF"},
        {"MM\x00*", 4, 0, L".tif", L"TIFF"}, {"MZ", 2, 0, L".exe", L"EXE/DLL"}, {"wOFF", 4, 0, L".woff", L"WOFF"},
        {"wOF2", 4, 0, L".woff2", L"WOFF2"}, {"\x00\x01\x00\x00", 4, 0, L".ttf", L"TTF"},
    };
    for (auto& x : m)
        if (n >= x.at + x.len && memcmp(p + x.at, x.magic, x.len) == 0) {
            if (x.ext[1] == L'b' && x.ext[2] == L'm' && n < 14) continue; // "BM" needs a real header
            ext = x.ext; label = x.label; return true;
        }
    size_t i = 0;
    while (i < n && i < 64 && (p[i] == ' ' || p[i] == '\r' || p[i] == '\n' || p[i] == '\t')) ++i;
    if (n > 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) i = 3;
    if (i < n && p[i] == '<') { ext = L".xml"; label = L"XML/HTML text"; return true; }
    if (i < n && (p[i] == '{' || p[i] == '[')) { ext = L".json"; label = L"JSON text"; return true; }
    return false;
}

static std::vector<uint8_t> rawBytes(Viewer* v, size_t col) { // of cached row, full payload
    std::vector<uint8_t> tmp;
    size_t n;
    const uint8_t* p = bcp::payload(v->base, v->cacheFields[col], (size_t)-1, tmp, n);
    if (p == tmp.data()) return tmp;
    return std::vector<uint8_t>(p, p + n);
}

static std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static bool writeFile(const std::wstring& path, const void* data, size_t n) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const uint8_t* p = (const uint8_t*)data;
    bool ok = true;
    while (n && ok) {
        DWORD chunk = n > (1u << 30) ? (1u << 30) : (DWORD)n, w = 0;
        ok = WriteFile(h, p, chunk, &w, nullptr) && w == chunk;
        p += chunk; n -= chunk;
    }
    CloseHandle(h);
    return ok;
}

static std::wstring safeName(const std::wstring& s, size_t maxLen = 60) {
    std::wstring r;
    for (wchar_t c : s) {
        if (r.size() >= maxLen) break;
        r.push_back((c < 32 || wcschr(L"<>:\"/\\|?*{}", c)) ? L'_' : c);
    }
    while (!r.empty() && (r.back() == L'.' || r.back() == L' ')) r.pop_back();
    return r;
}

static std::wstring shortTable(Viewer* v) {
    std::wstring t = v->tableName;
    size_t p = t.rfind(L"].[");
    if (p != std::wstring::npos) t = t.substr(p + 3);
    if (!t.empty() && t.front() == L'[') t.erase(0, 1);
    if (!t.empty() && t.back() == L']') t.pop_back();
    return safeName(t);
}

// Default extension for a value of column 'col' in the cached row.
static std::wstring valueExt(Viewer* v, size_t col, const std::vector<uint8_t>& raw) {
    const bcp::Column& c = v->cols[col];
    const wchar_t *ext, *label;
    if (isBinaryKind(c.kind)) return sniff(raw.data(), raw.size(), ext, label) ? ext : L".bin";
    if (c.kind == bcp::K_XML) return L".xml";
    std::string head = toUtf8(fullValue(v, col).substr(0, 64));
    if (sniff((const uint8_t*)head.data(), head.size(), ext, label) && (ext[1] == L'x' || ext[1] == L'j')) return ext;
    return L".txt";
}

// Write the cached row's column to a file: binary kinds raw; text kinds as UTF-8 (asRaw = bytes as stored).
static bool saveCell(Viewer* v, size_t col, const std::wstring& path, bool asRaw) {
    if (isBinaryKind(v->cols[col].kind) || asRaw) {
        std::vector<uint8_t> raw = rawBytes(v, col);
        return writeFile(path, raw.data(), raw.size());
    }
    std::string s = toUtf8(bcp::format(v->base, v->cols[col], v->cacheFields[col], v->codepage, (size_t)-1));
    return writeFile(path, s.data(), s.size());
}

static void errorBox(Viewer* v, const std::wstring& msg) { MessageBoxW(v->hwnd, msg.c_str(), L"bcpview", MB_OK | MB_ICONWARNING); }

static bool askSavePath(HWND owner, std::wstring& path, bool textOption, int& filterIndex) {
    wchar_t buf[MAX_PATH * 4];
    lstrcpynW(buf, path.c_str(), MAX_PATH * 4);
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof of;
    of.hwndOwner = owner;
    of.lpstrFile = buf;
    of.nMaxFile = MAX_PATH * 4;
    of.lpstrFilter = textOption ? L"Text, UTF-8\0*.*\0Raw bytes as stored in the file\0*.*\0" : L"Raw bytes\0*.*\0";
    of.nFilterIndex = 1;
    of.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetSaveFileNameW(&of)) return false;
    path = buf;
    filterIndex = (int)of.nFilterIndex;
    return true;
}

static void saveCellDialog(Viewer* v, int row, int col) {
    if (!getRow(v, row)) return;
    if (v->cacheFields[col].null) { errorBox(v, L"This value is NULL; there is nothing to save."); return; }
    std::vector<uint8_t> raw = rawBytes(v, col);
    std::wstring path = shortTable(v) + L"_" + safeName(v->cols[col].name) + L"_row" + std::to_wstring(row + 1) + valueExt(v, col, raw);
    int fi = 1;
    bool textOpt = !isBinaryKind(v->cols[col].kind);
    if (!askSavePath(v->hwnd, path, textOpt, fi)) return;
    if (!getRow(v, row) || !saveCell(v, col, path, textOpt && fi == 2)) errorBox(v, L"Could not write " + path);
}

static bool pickFolder(HWND owner, std::wstring& folder) {
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, (void**)&dlg))) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dlg->SetTitle(L"Export values to folder");
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->Show(owner)) && SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) { folder = p; CoTaskMemFree(p); ok = true; }
            item->Release();
        }
        dlg->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

// Export every non-NULL value of a column, one file per row: <row>_<first column value><ext>
static void exportColumn(Viewer* v, int col) {
    std::wstring folder;
    if (!pickFolder(v->hwnd, folder)) return;
    HCURSOR oc = SetCursor(LoadCursor(nullptr, IDC_WAIT));
    size_t written = 0, nulls = 0, failed = 0;
    int digits = (int)std::to_wstring(v->shown).size();
    for (uint64_t r = 0; r < v->shown; ++r) {
        if (!getRow(v, (int64_t)r)) { ++failed; continue; }
        if (v->cacheFields[col].null) { ++nulls; continue; }
        std::vector<uint8_t> raw = rawBytes(v, col);
        wchar_t num[32];
        swprintf(num, 32, L"%0*llu", digits, (unsigned long long)dataRow(v, (int64_t)r) + 1);
        std::wstring name = num;
        if (col != 0 && !v->cacheFields[0].null) name += L"_" + safeName(fullValue(v, 0), 40);
        if (!getRow(v, (int64_t)r)) { ++failed; continue; }
        std::wstring path = folder + L"\\" + name + valueExt(v, col, raw);
        if (saveCell(v, col, path, false)) ++written; else ++failed;
        if ((r & 255) == 0) {
            MSG m; // keep the window responsive-ish
            while (PeekMessageW(&m, nullptr, WM_PAINT, WM_PAINT, PM_REMOVE)) DispatchMessageW(&m);
        }
    }
    SetCursor(oc);
    wchar_t b[256];
    swprintf(b, 256, L"Exported %llu files to\n%ls\n\n%llu NULL values skipped%ls", (unsigned long long)written, folder.c_str(),
             (unsigned long long)nulls, failed ? L", some files could not be written." : L".");
    MessageBoxW(v->hwnd, b, L"bcpview", MB_OK | (failed ? MB_ICONWARNING : MB_ICONINFORMATION));
}

// Label prepended to binary cells in the list, e.g. "[PNG, 12,345 bytes] 0x8950..."
static std::wstring binaryLabel(Viewer* v, size_t col) {
    const bcp::Field& f = v->cacheFields[col];
    if (f.null || !isBinaryKind(v->cols[col].kind)) return std::wstring();
    std::vector<uint8_t> tmp;
    size_t n;
    const uint8_t* p = bcp::payload(v->base, f, 64, tmp, n);
    const wchar_t *ext, *label;
    if (!sniff(p, n, ext, label)) return f.len > 64 ? L"[" + thousands(f.len) + L" bytes] " : std::wstring();
    return L"[" + std::wstring(label) + L", " + thousands(f.len) + L" bytes] ";
}

// ---------- value viewer window ----------

enum { VM_TEXT = 100, VM_HEX, VM_UTF8, VM_UTF16, VM_FORMAT, VM_SAVE, VM_SAVERAW, VM_SAVEFMT, VM_COPY, VM_WRAP, VM_CLOSE };
enum { FK_NONE, FK_JSON, FK_XML };
static const size_t HEX_VIEW_CAP = 1u << 20; // hex view shows the first 1 MB

struct ValueWin {
    std::vector<uint8_t> raw;   // bytes as stored
    std::wstring text;          // formatted value (text kinds)
    bool binary = false;
    std::wstring defName, ext, title;
    int mode = VM_TEXT;
    bool wrap = true;
    int fmtKind = FK_NONE;      // JSON/XML detected
    std::wstring formatted;     // cached pretty-printed text
    bool formattedDone = false;
    HWND hwnd = nullptr, edit = nullptr;
    HFONT font = nullptr;
    WNDPROC oldEdit = nullptr;
    Viewer* owner = nullptr;
};

static std::wstring hexDumpFull(const std::vector<uint8_t>& d) {
    size_t n = d.size() < HEX_VIEW_CAP ? d.size() : HEX_VIEW_CAP;
    std::wstring s = hexDump(d.data(), n);
    if (d.size() > n) s += L"\r\n\x2026 showing the first " + thousands(n) + L" of " + thousands(d.size()) + L" bytes; Save writes everything.\r\n";
    return s;
}

// Text of the value for formatting: text columns as decoded; binary columns decoded as UTF-16 or UTF-8.
static std::wstring sourceText(const ValueWin* w) {
    if (!w->binary) return w->text;
    const uint8_t* p = w->raw.data();
    size_t n = w->raw.size();
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) return bcp::fromUtf16(p + 2, n - 2);
    if (bcp::looksUtf16(p, n)) return bcp::fromUtf16(p, n);
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return bcp::fromUtf8(p + 3, n - 3);
    return bcp::fromUtf8(p, n);
}

static int detectFormat(const std::wstring& s) {
    size_t i = s.find_first_not_of(L" \t\r\n\xFEFF");
    if (i == std::wstring::npos) return FK_NONE;
    if (s[i] == L'{' || s[i] == L'[') return FK_JSON;
    if (s[i] == L'<') return FK_XML;
    return FK_NONE;
}

// JSON re-indenter: only whitespace outside strings is changed, so values are never altered and
// invalid or truncated JSON still comes out readable.
static std::wstring formatJson(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + s.size() / 4);
    int depth = 0;
    bool inStr = false, esc = false;
    auto nl = [&]() { out += L"\r\n"; out.append((size_t)(depth > 0 ? depth : 0) * 2, L' '); };
    for (size_t i = 0; i < s.size(); ++i) {
        wchar_t c = s[i];
        if (inStr) {
            out += c;
            if (esc) esc = false;
            else if (c == L'\\') esc = true;
            else if (c == L'"') inStr = false;
            continue;
        }
        switch (c) {
        case L'"': inStr = true; out += c; break;
        case L'{': case L'[': {
            size_t j = s.find_first_not_of(L" \t\r\n", i + 1);
            if (j != std::wstring::npos && s[j] == (c == L'{' ? L'}' : L']')) { out += c; out += s[j]; i = j; break; } // {} / []
            out += c; ++depth; nl();
            break;
        }
        case L'}': case L']': --depth; nl(); out += c; break;
        case L',': out += c; nl(); break;
        case L':': out += L": "; break;
        case L' ': case L'\t': case L'\r': case L'\n': break;
        default: out += c; break;
        }
    }
    return out;
}

static const std::wstring& formattedText(ValueWin* w) {
    if (w->formattedDone) return w->formatted;
    w->formattedDone = true;
    std::wstring src = sourceText(w), err;
    if (w->fmtKind == FK_JSON) { w->formatted = formatJson(src); return w->formatted; }
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = formatXml(src, w->formatted, err);
    if (SUCCEEDED(init)) CoUninitialize();
    if (!ok) w->formatted = L"\x2039XML could not be formatted: " + err + L"; showing it unchanged\x203A\r\n\r\n" + src;
    return w->formatted;
}

static std::wstring crlf(const std::wstring& s) { // EDIT controls need CRLF
    std::wstring r;
    r.reserve(s.size() + s.size() / 32);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\n' && (i == 0 || s[i - 1] != L'\r')) r += L'\r';
        if (s[i] == L'\0') { r += L' '; continue; }
        r += s[i];
    }
    return r;
}

static void vwRecreateEdit(ValueWin* w);

static void vwRefresh(ValueWin* w) {
    std::wstring s;
    switch (w->mode) {
    case VM_HEX: s = hexDumpFull(w->raw); break;
    case VM_UTF8: s = bcp::fromUtf8(w->raw.data(), w->raw.size()); break;
    case VM_UTF16: s = bcp::fromUtf16(w->raw.data(), w->raw.size()); break;
    case VM_FORMAT: s = formattedText(w); break;
    default: s = w->text; break;
    }
    if (w->mode != VM_HEX) s = crlf(s);
    SendMessageW(w->edit, EM_SETLIMITTEXT, 0, 0);
    SetWindowTextW(w->edit, s.c_str());
    HMENU m = GetMenu(w->hwnd);
    CheckMenuRadioItem(m, VM_TEXT, VM_FORMAT, w->mode, MF_BYCOMMAND);
    CheckMenuItem(m, VM_WRAP, w->wrap ? MF_CHECKED : MF_UNCHECKED);
    std::wstring t = w->title + L"  (" + thousands(w->raw.size()) + L" bytes)";
    SetWindowTextW(w->hwnd, t.c_str());
}

static void vwSaveFormatted(ValueWin* w) {
    std::wstring path = w->defName + (w->fmtKind == FK_JSON ? L".json" : L".xml");
    int fi = 1;
    if (!askSavePath(w->hwnd, path, false, fi)) return;
    std::string s = toUtf8(crlf(formattedText(w)));
    if (!writeFile(path, s.data(), s.size())) MessageBoxW(w->hwnd, (L"Could not write " + path).c_str(), L"bcpview", MB_OK | MB_ICONWARNING);
}

static void vwSave(ValueWin* w, bool raw) {
    std::wstring path = w->defName + (raw && !w->binary ? L".bin" : w->ext);
    int fi = 1;
    if (!askSavePath(w->hwnd, path, false, fi)) return;
    bool ok;
    if (raw || w->binary) ok = writeFile(path, w->raw.data(), w->raw.size());
    else { std::string s = toUtf8(w->text); ok = writeFile(path, s.data(), s.size()); }
    if (!ok) MessageBoxW(w->hwnd, (L"Could not write " + path).c_str(), L"bcpview", MB_OK | MB_ICONWARNING);
}

static LRESULT CALLBACK vwEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    ValueWin* w = (ValueWin*)GetPropW(h, L"bcpvw");
    if (msg == WM_KEYDOWN) {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (wp == VK_ESCAPE) { DestroyWindow(w->hwnd); return 0; }
        if (ctrl && wp == 'A') { SendMessageW(h, EM_SETSEL, 0, -1); return 0; }
        if (ctrl && wp == 'S') { vwSave(w, false); return 0; }
        if (wp == VK_F2 && w->fmtKind) { w->mode = w->mode == VM_FORMAT ? (w->binary ? VM_HEX : VM_TEXT) : VM_FORMAT; vwRecreateEdit(w); return 0; }
    }
    if (msg == WM_CHAR && (wp == 1 || wp == 19 || wp == 27)) return 0; // no beep for Ctrl+A/Ctrl+S/Esc
    return CallWindowProcW(w->oldEdit, h, msg, wp, lp);
}

static void vwRecreateEdit(ValueWin* w) {
    if (w->edit) DestroyWindow(w->edit);
    DWORD style = WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL;
    if (!w->wrap || w->mode == VM_HEX) style |= WS_HSCROLL | ES_AUTOHSCROLL;
    RECT rc; GetClientRect(w->hwnd, &rc);
    w->edit = CreateWindowExW(0, L"EDIT", L"", style, 0, 0, rc.right, rc.bottom, w->hwnd, nullptr, g_inst, nullptr);
    SendMessageW(w->edit, WM_SETFONT, (WPARAM)w->font, FALSE);
    SetPropW(w->edit, L"bcpvw", w);
    w->oldEdit = (WNDPROC)SetWindowLongPtrW(w->edit, GWLP_WNDPROC, (LONG_PTR)vwEditProc);
    vwRefresh(w);
    SetFocus(w->edit);
}

static void unregisterValueWin(Viewer* v, HWND h);

static LRESULT CALLBACK vwProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    ValueWin* w = (ValueWin*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_SIZE: if (w && w->edit) MoveWindow(w->edit, 0, 0, LOWORD(lp), HIWORD(lp), TRUE); return 0;
    case WM_SETFOCUS: if (w && w->edit) SetFocus(w->edit); return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case VM_TEXT: case VM_HEX: case VM_UTF8: case VM_UTF16: case VM_FORMAT: w->mode = LOWORD(wp); vwRecreateEdit(w); return 0;
        case VM_SAVEFMT: vwSaveFormatted(w); return 0;
        case VM_WRAP: w->wrap = !w->wrap; vwRecreateEdit(w); return 0;
        case VM_SAVE: vwSave(w, false); return 0;
        case VM_SAVERAW: vwSave(w, true); return 0;
        case VM_COPY: {
            int n = GetWindowTextLengthW(w->edit);
            std::wstring s(n + 1, L'\0');
            GetWindowTextW(w->edit, &s[0], n + 1);
            if (OpenClipboard(h)) {
                EmptyClipboard();
                HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (n + 1) * sizeof(wchar_t));
                if (g) { memcpy(GlobalLock(g), s.c_str(), (n + 1) * sizeof(wchar_t)); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
                CloseClipboard();
            }
            return 0;
        }
        case VM_CLOSE: DestroyWindow(h); return 0;
        }
        break;
    case WM_DESTROY:
        if (w) {
            if (w->owner) unregisterValueWin(w->owner, h);
            DeleteObject(w->font);
            SetWindowLongPtrW(h, GWLP_USERDATA, 0);
            delete w;
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void unregisterValueWin(Viewer* v, HWND h) {
    for (size_t i = 0; i < v->valueWins.size(); ++i)
        if (v->valueWins[i] == h) { v->valueWins.erase(v->valueWins.begin() + i); break; }
}

static void viewValue(Viewer* v, int row, int col) {
    if (!getRow(v, row)) return;
    static bool reg = false;
    if (!reg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = vwProc; wc.hInstance = g_inst; wc.lpszClassName = L"BcpViewValue";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
        RegisterClassW(&wc);
        reg = true;
    }
    ValueWin* w = new ValueWin();
    const bcp::Column& c = v->cols[col];
    w->owner = v;
    w->binary = isBinaryKind(c.kind);
    w->raw = v->cacheFields[col].null ? std::vector<uint8_t>() : rawBytes(v, col);
    w->text = v->cacheFields[col].null ? L"NULL" : bcp::format(v->base, c, v->cacheFields[col], v->codepage, 64u << 20);
    w->ext = v->cacheFields[col].null ? L".txt" : valueExt(v, col, w->raw);
    w->defName = shortTable(v) + L"_" + safeName(c.name) + L"_row" + std::to_wstring(row + 1);
    w->title = v->tableName + L"." + c.name + L"  row " + thousands(row + 1);
    w->fmtKind = v->cacheFields[col].null ? FK_NONE : detectFormat(sourceText(w).substr(0, 4096));
    w->mode = w->fmtKind ? VM_FORMAT : w->binary ? VM_HEX : VM_TEXT;
    w->wrap = !w->binary || w->fmtKind;
    LOGFONTW lf = {};
    GetObjectW(v->mono, sizeof lf, &lf);
    w->font = CreateFontIndirectW(&lf);

    HMENU bar = CreateMenu(), file = CreatePopupMenu(), view = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, VM_SAVE, w->binary ? L"&Save as\x2026\tCtrl+S" : L"&Save as text (UTF-8)\x2026\tCtrl+S");
    if (!w->binary) AppendMenuW(file, MF_STRING, VM_SAVERAW, L"Save &raw bytes as stored\x2026");
    if (w->fmtKind) AppendMenuW(file, MF_STRING, VM_SAVEFMT, w->fmtKind == FK_JSON ? L"Save &formatted JSON\x2026" : L"Save &formatted XML\x2026");
    AppendMenuW(file, MF_STRING, VM_COPY, L"&Copy shown text");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, VM_CLOSE, L"Close\tEsc");
    if (!w->binary) AppendMenuW(view, MF_STRING, VM_TEXT, L"&Value");
    AppendMenuW(view, MF_STRING, VM_HEX, L"&Hex dump");
    AppendMenuW(view, MF_STRING, VM_UTF8, L"Bytes as UTF-&8 text");
    AppendMenuW(view, MF_STRING, VM_UTF16, L"Bytes as UTF-1&6 text");
    if (w->fmtKind) AppendMenuW(view, MF_STRING, VM_FORMAT, w->fmtKind == FK_JSON ? L"&Formatted JSON\tF2" : L"&Formatted XML\tF2");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING, VM_WRAP, L"&Word wrap");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"&View");

    HWND top = GetAncestor(v->hwnd, GA_ROOT);
    RECT pr; GetWindowRect(top, &pr);
    w->hwnd = CreateWindowExW(0, L"BcpViewValue", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, pr.left + 60, pr.top + 60,
                              (pr.right - pr.left) * 3 / 4, (pr.bottom - pr.top) * 3 / 4, top, bar, g_inst, nullptr);
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, (LONG_PTR)w);
    v->valueWins.push_back(w->hwnd);
    vwRecreateEdit(w);
}

// ---------- context menu ----------

enum { CM_VIEW = 200, CM_COPYVAL, CM_SAVE, CM_EXPORT, CM_COPYROWS };

static void copyText(HWND h, const std::wstring& s) {
    if (!OpenClipboard(h)) return;
    EmptyClipboard();
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t));
    if (g) { memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t)); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
    CloseClipboard();
}

static void cellMenu(Viewer* v, int row, int sub, POINT screen) {
    if (row < 0 || (uint64_t)row >= v->shown) return;
    int col = sub - 1; // list column 0 is the row number
    bool cell = col >= 0 && (size_t)col < v->cols.size();
    std::wstring cname = cell ? v->cols[col].name : L"";
    HMENU m = CreatePopupMenu();
    UINT en = cell ? MF_STRING : MF_STRING | MF_GRAYED;
    AppendMenuW(m, en | MF_DEFAULT, CM_VIEW, L"&View value\x2026\tEnter");
    AppendMenuW(m, en, CM_COPYVAL, L"&Copy value");
    AppendMenuW(m, en, CM_SAVE, L"&Save value to file\x2026");
    AppendMenuW(m, en, CM_EXPORT, (L"&Export all '" + cname + L"' values to folder\x2026").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, CM_COPYROWS, L"Copy selected &rows\tCtrl+C");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, v->hwnd, nullptr);
    DestroyMenu(m);
    switch (cmd) {
    case CM_VIEW: viewValue(v, row, col); break;
    case CM_COPYVAL: if (getRow(v, row)) copyText(v->hwnd, fullValue(v, col)); break;
    case CM_SAVE: saveCellDialog(v, row, col); break;
    case CM_EXPORT: exportColumn(v, col); break;
    case CM_COPYROWS: copyRows(v, false); break;
    }
}
