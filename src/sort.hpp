// sort.hpp - column sorting. Included by plugin.cpp (single translation unit).
// Header click: 1st = descending, 2nd = ascending, 3rd = file order. Clicking '#' restores file order.
// Keys are built and sorted in a background thread; the result is a display->file row permutation.
#pragma once

struct SortKey {
    uint8_t cls = 1;      // 0 = NULL, 1 = value, 2 = damage marker / unreadable (always last)
    long double num = 0;  // numeric columns
    std::wstring s;       // everything else (prefix)
};

struct SortJob {
    Viewer* v;
    size_t col;
    bool desc;
    uint64_t rows;
    std::vector<Checkpoint> cps;
};

enum SortMode { SM_NUMERIC, SM_TEXT, SM_ORDINAL };

static SortMode sortMode(bcp::Kind k) {
    using namespace bcp;
    if (isNumericKind(k)) return SM_NUMERIC;
    if (k == K_CHAR || k == K_NCHAR || k == K_TEXT || k == K_NTEXT || k == K_XML) return SM_TEXT;
    return SM_ORDINAL; // dates format as yyyy-mm-dd..., so text order is chronological
}

static DWORD WINAPI sortWorker(LPVOID arg) {
    SortJob* j = (SortJob*)arg;
    Viewer* v = j->v;
    const bcp::Column& c = v->cols[j->col];
    SortMode mode = sortMode(c.kind);
    std::vector<SortKey> keys((size_t)j->rows);
    std::vector<bcp::Field> f;
    std::string err;
    for (size_t k = 0; k < j->cps.size() && !v->sortCancel.load(); ++k) {
        const Checkpoint& cp = j->cps[k];
        uint64_t end = k + 1 < j->cps.size() ? j->cps[k + 1].row : j->rows;
        if (end > j->rows) end = j->rows;
        if (cp.row >= j->rows) break;
        if (cp.kind != RK_NORMAL) { keys[(size_t)cp.row].cls = 2; continue; }
        uint64_t off = cp.off, next;
        for (uint64_t r = cp.row; r < end; ++r) {
            SortKey& key = keys[(size_t)r];
            if (!bcp::parseRow(v->base, v->size, off, v->cols, f, next, err)) { for (; r < end; ++r) keys[(size_t)r].cls = 2; break; }
            off = next;
            const bcp::Field& fd = f[j->col];
            if (fd.null) { key.cls = 0; continue; }
            std::wstring s = bcp::format(v->base, c, fd, v->codepage, mode == SM_ORDINAL ? 64 : 512);
            if (mode == SM_NUMERIC) key.num = wcstold(s.c_str(), nullptr);
            else { if (s.size() > 96) s.resize(96); key.s.swap(s); }
            if ((r & 4095) == 0 && v->sortCancel.load()) break;
        }
    }
    auto* order = new std::vector<uint32_t>();
    if (!v->sortCancel.load()) {
        order->resize((size_t)j->rows);
        for (size_t i = 0; i < order->size(); ++i) (*order)[i] = (uint32_t)i;
        bool desc = j->desc;
        auto cmp3 = [&](const SortKey& x, const SortKey& y) -> int {
            if (x.cls != y.cls) return x.cls < y.cls ? -1 : 1; // NULL sorts below values
            if (x.cls == 0) return 0;
            if (mode == SM_NUMERIC) return x.num < y.num ? -1 : x.num > y.num ? 1 : 0;
            if (mode == SM_TEXT) {
                int r = CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, x.s.data(), (int)x.s.size(),
                                        y.s.data(), (int)y.s.size(), nullptr, nullptr, 0);
                if (r) return r - 2;
            }
            int r = x.s.compare(y.s);
            return r < 0 ? -1 : r > 0 ? 1 : 0;
        };
        std::stable_sort(order->begin(), order->end(), [&](uint32_t a, uint32_t b) {
            const SortKey &x = keys[a], &y = keys[b];
            if (x.cls == 2 || y.cls == 2) return x.cls != 2 && y.cls == 2; // markers always last
            int r = cmp3(x, y);
            return desc ? r > 0 : r < 0;
        });
    }
    logw(L"sort: column %ls %ls, %llu rows%ls", c.name.c_str(), j->desc ? L"descending" : L"ascending", (unsigned long long)j->rows,
         v->sortCancel.load() ? L" (cancelled)" : L"");
    PostMessageW(v->hwnd, WM_APP_SORTED, 0, (LPARAM)order);
    delete j;
    return 0;
}

static void setSortArrows(Viewer* v) {
    HWND hdr = (HWND)SendMessageW(v->list, LVM_GETHEADER, 0, 0);
    int n = (int)SendMessageW(hdr, HDM_GETITEMCOUNT, 0, 0);
    for (int i = 0; i < n; ++i) {
        HDITEMW hi = {};
        hi.mask = HDI_FORMAT;
        SendMessageW(hdr, HDM_GETITEMW, i, (LPARAM)&hi);
        hi.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (v->sortCol >= 0 && i == v->sortCol + 1) hi.fmt |= v->sortDesc ? HDF_SORTDOWN : HDF_SORTUP;
        SendMessageW(hdr, HDM_SETITEMW, i, (LPARAM)&hi);
    }
}

static void applyOrderChange(Viewer* v) {
    ListView_SetItemState(v->list, -1, 0, LVIS_SELECTED);
    if (v->shown) {
        ListView_SetItemState(v->list, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        ListView_EnsureVisible(v->list, 0, FALSE);
    }
    setSortArrows(v);
    InvalidateRect(v->list, nullptr, FALSE);
    updateStatus(v);
}

static void startSort(Viewer* v, int col, bool desc) {
    if (v->sortThread) { v->sortCancel.store(true); WaitForSingleObject(v->sortThread, INFINITE); CloseHandle(v->sortThread); v->sortThread = nullptr; }
    v->sortCancel.store(false);
    SortJob* j = new SortJob{v, (size_t)col, desc, v->shown, {}};
    EnterCriticalSection(&v->cs);
    j->cps = v->checkpoints;
    LeaveCriticalSection(&v->cs);
    v->sortPendingCol = col;
    v->sortPendingDesc = desc;
    v->sorting = true;
    updateStatus(v);
    v->sortThread = CreateThread(nullptr, 0, sortWorker, j, 0, nullptr);
}

static void onColumnClick(Viewer* v, int sub) {
    if (!v->schemaReady || v->edit) return;
    if (!v->done.load()) { v->statusNote = L"Sorting is available once indexing has finished"; updateStatus(v); return; }
    int col = sub - 1;
    if (col < 0 || (col == v->sortCol && !v->sortDesc)) { // '#' or third click: back to file order
        if (v->sortThread) { v->sortCancel.store(true); WaitForSingleObject(v->sortThread, INFINITE); CloseHandle(v->sortThread); v->sortThread = nullptr; v->sorting = false; }
        v->order.clear();
        v->order.shrink_to_fit();
        v->sortCol = -1;
        applyOrderChange(v);
        return;
    }
    bool desc = col != v->sortCol; // first click on a column: descending; second: ascending
    startSort(v, col, desc);
}

static void onSorted(Viewer* v, std::vector<uint32_t>* order) {
    if (v->sortThread) { WaitForSingleObject(v->sortThread, INFINITE); CloseHandle(v->sortThread); v->sortThread = nullptr; }
    v->sorting = false;
    if (!v->sortCancel.load() && order->size() == v->shown) {
        v->order.swap(*order);
        v->sortCol = v->sortPendingCol;
        v->sortDesc = v->sortPendingDesc;
        applyOrderChange(v);
    } else updateStatus(v);
    delete order;
}
