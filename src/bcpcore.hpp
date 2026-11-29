// bcpcore.hpp - decoder for SQL Server "native" bcp data files (as found in .bacpac Data/ folders)
// Portable: no Windows dependencies except optional code-page conversion under _WIN32.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace bcp {

enum Kind {
    K_UNKNOWN, K_TINYINT, K_SMALLINT, K_INT, K_BIGINT, K_BIT, K_REAL, K_FLOAT, K_MONEY, K_SMALLMONEY,
    K_DATETIME, K_SMALLDATETIME, K_DECIMAL, K_GUID, K_DATE, K_TIME, K_DATETIME2, K_DATETIMEOFFSET,
    K_CHAR, K_NCHAR, K_BINARY, K_TEXT, K_NTEXT, K_IMAGE, K_XML, K_VARIANT, K_UDT, K_TIMESTAMP, K_VECTOR
};

struct Column {
    std::wstring name;        // column name (unbracketed)
    std::wstring typeName;    // e.g. L"nvarchar"
    Kind kind = K_UNKNOWN;
    bool nullable = true;
    bool isMax = false;
    bool generatedAlways = false; // temporal period column
    int length = 0, precision = 0, scale = -1;
    int codepage = 0;         // for char/varchar/text; 0 = use table default
    int prefix = 0;           // bytes of length prefix in the data file
    int fixedSize = 0;        // data size for fixed-width types
};

struct Field {
    uint64_t off = 0;   // offset of data (or of first chunk header if chunked)
    uint64_t len = 0;   // payload length in bytes
    bool null = false;
    bool chunked = false;
};

inline std::wstring lower(std::wstring s) {
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = c - L'A' + L'a';
    return s;
}

inline Kind kindFromType(const std::wstring& tIn) {
    std::wstring t = lower(tIn);
    if (!t.empty() && t.front() == L'[') t = t.substr(1);
    if (!t.empty() && t.back() == L']') t.pop_back();
    struct M { const wchar_t* n; Kind k; };
    static const M map[] = {
        {L"tinyint", K_TINYINT}, {L"smallint", K_SMALLINT}, {L"int", K_INT}, {L"bigint", K_BIGINT},
        {L"bit", K_BIT}, {L"real", K_REAL}, {L"float", K_FLOAT}, {L"money", K_MONEY},
        {L"smallmoney", K_SMALLMONEY}, {L"datetime", K_DATETIME}, {L"smalldatetime", K_SMALLDATETIME},
        {L"decimal", K_DECIMAL}, {L"numeric", K_DECIMAL}, {L"uniqueidentifier", K_GUID},
        {L"date", K_DATE}, {L"time", K_TIME}, {L"datetime2", K_DATETIME2},
        {L"datetimeoffset", K_DATETIMEOFFSET}, {L"char", K_CHAR}, {L"varchar", K_CHAR},
        {L"nchar", K_NCHAR}, {L"nvarchar", K_NCHAR}, {L"sysname", K_NCHAR}, {L"binary", K_BINARY},
        {L"varbinary", K_BINARY}, {L"text", K_TEXT}, {L"ntext", K_NTEXT}, {L"image", K_IMAGE},
        {L"xml", K_XML}, {L"sql_variant", K_VARIANT}, {L"timestamp", K_TIMESTAMP},
        {L"rowversion", K_TIMESTAMP}, {L"hierarchyid", K_UDT}, {L"geometry", K_UDT},
        {L"geography", K_UDT}, {L"vector", K_VECTOR},
    };
    for (auto& m : map) if (t == m.n) return m.k;
    return K_UNKNOWN;
}

// Compute prefix/fixedSize from kind + nullability (per Microsoft's bcp native prefix-length table).
inline void finalize(Column& c) {
    if (c.kind == K_FLOAT && c.precision > 0 && c.precision <= 24) c.kind = K_REAL; // float(1..24) is real
    int fs = 0;
    switch (c.kind) {
    case K_TINYINT: case K_BIT: fs = 1; break;
    case K_SMALLINT: fs = 2; break;
    case K_INT: case K_REAL: case K_SMALLMONEY: case K_SMALLDATETIME: fs = 4; break;
    case K_BIGINT: case K_FLOAT: case K_MONEY: case K_DATETIME: fs = 8; break;
    default: break;
    }
    c.fixedSize = fs;
    if (fs) { c.prefix = c.nullable ? 1 : 0; return; }
    switch (c.kind) {
    case K_DECIMAL: case K_GUID: case K_TIMESTAMP: case K_DATE: case K_TIME: case K_DATETIME2:
    case K_DATETIMEOFFSET: c.prefix = 1; break;
    case K_CHAR: case K_NCHAR: case K_BINARY: c.prefix = c.isMax ? 8 : 2; break;
    case K_VECTOR: c.prefix = 2; break;
    case K_TEXT: case K_NTEXT: case K_IMAGE: c.prefix = 4; break;
    case K_XML: case K_VARIANT: case K_UDT: c.prefix = 8; break;
    default: c.prefix = -1; break; // unknown: cannot parse
    }
}

inline std::wstring typeLabel(const Column& c) {
    std::wstring s = c.typeName;
    wchar_t b[64];
    if (c.kind == K_CHAR || c.kind == K_NCHAR || c.kind == K_BINARY) {
        if (c.isMax) s += L"(max)";
        else if (c.length) { swprintf(b, 64, L"(%d)", c.length); s += b; }
    } else if (c.kind == K_DECIMAL) {
        swprintf(b, 64, L"(%d,%d)", c.precision, c.scale < 0 ? 0 : c.scale); s += b;
    }
    if (!c.nullable) s += L" not null";
    return s;
}

static inline uint64_t rdLE(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

// Parse one row starting at 'off'. On success fills 'out' and sets 'next'.
// strict: also reject lengths above the declared column size (used when re-synchronizing after damage).
// good (optional): receives the number of fields fully parsed when parsing fails.
inline bool parseRow(const uint8_t* base, uint64_t size, uint64_t off, const std::vector<Column>& cols,
                     std::vector<Field>& out, uint64_t& next, std::string& err, bool strict = false, size_t* good = nullptr) {
    out.resize(cols.size());
    char eb[256];
    size_t i = 0;
    struct G { size_t& i; size_t* g; ~G() { if (g) *g = i; } } guard{i, good};
    for (; i < cols.size(); ++i) {
        const Column& c = cols[i];
        Field& f = out[i];
        f = Field();
        if (c.prefix < 0) { err = "unsupported column type"; return false; }
        if (c.prefix == 0) {
            if (off + c.fixedSize > size) { err = "unexpected end of file"; return false; }
            f.off = off; f.len = c.fixedSize; off += c.fixedSize; continue;
        }
        if (off + c.prefix > size) { err = "unexpected end of file in length prefix"; return false; }
        uint64_t L = rdLE(base + off, c.prefix);
        off += c.prefix;
        uint64_t allFF = c.prefix == 8 ? ~0ULL : ((1ULL << (8 * c.prefix)) - 1);
        if (L == allFF) { f.null = true; f.off = off; continue; }
        if (c.prefix == 8 && L == 0xFFFFFFFFFFFFFFFEULL) { // PLP, unknown length: chunks
            f.chunked = true; f.off = off; uint64_t tot = 0;
            for (;;) {
                if (off + 4 > size) { err = "unexpected end of file in chunk"; return false; }
                uint64_t cl = rdLE(base + off, 4); off += 4;
                if (cl == 0) break;
                if (off + cl > size) { err = "unexpected end of file in chunk data"; return false; }
                off += cl; tot += cl;
            }
            f.len = tot; continue;
        }
        bool ok = true;
        switch (c.kind) {
        case K_TINYINT: case K_SMALLINT: case K_INT: case K_BIGINT: case K_BIT: case K_REAL: case K_FLOAT:
        case K_MONEY: case K_SMALLMONEY: case K_DATETIME: case K_SMALLDATETIME: ok = L == (uint64_t)c.fixedSize; break;
        case K_DECIMAL: ok = L == 19 || L == 5 || L == 9 || L == 13 || L == 17; break;
        case K_GUID: ok = L == 16; break;
        case K_TIMESTAMP: ok = L == 8; break;
        case K_DATE: ok = L == 3 || L == 6; break;
        case K_TIME: ok = (L >= 3 && L <= 5) || L == 10 || L == 12; break;
        case K_DATETIME2: ok = (L >= 6 && L <= 8) || L == 16; break;
        case K_DATETIMEOFFSET: ok = (L >= 8 && L <= 10) || L == 20; break;
        default: break;
        }
        if (ok && strict && !c.isMax && c.length > 0 && (c.kind == K_CHAR || c.kind == K_NCHAR || c.kind == K_BINARY))
            ok = L <= (uint64_t)(c.kind == K_BINARY ? c.length : 2 * c.length);
        if (!ok) {
            snprintf(eb, sizeof eb, "column %u: implausible length %llu for type", (unsigned)i + 1, (unsigned long long)L);
            err = eb; return false;
        }
        if (L > size - off) { err = "unexpected end of file in field data"; return false; }
        f.off = off; f.len = L; off += L;
    }
    next = off;
    return true;
}

// ---------- formatting ----------

inline void putCp(std::wstring& s, uint32_t cp) {
    if (sizeof(wchar_t) == 2 && cp > 0xFFFF) {
        cp -= 0x10000;
        s.push_back((wchar_t)(0xD800 + (cp >> 10)));
        s.push_back((wchar_t)(0xDC00 + (cp & 0x3FF)));
    } else s.push_back((wchar_t)cp);
}

inline std::wstring fromUtf16(const uint8_t* p, size_t n) {
    std::wstring s; s.reserve(n / 2);
    for (size_t i = 0; i + 1 < n; i += 2) {
        uint32_t u = p[i] | (p[i + 1] << 8);
        if (sizeof(wchar_t) == 2) { s.push_back((wchar_t)u); continue; }
        if (u >= 0xD800 && u < 0xDC00 && i + 3 < n) {
            uint32_t u2 = p[i + 2] | (p[i + 3] << 8);
            if (u2 >= 0xDC00 && u2 < 0xE000) { putCp(s, 0x10000 + ((u - 0xD800) << 10) + (u2 - 0xDC00)); i += 2; continue; }
        }
        putCp(s, u);
    }
    return s;
}

inline std::wstring fromUtf8(const uint8_t* p, size_t n) {
    std::wstring s; s.reserve(n);
    for (size_t i = 0; i < n;) {
        uint32_t c = p[i];
        if (c < 0x80) { s.push_back((wchar_t)c); ++i; continue; }
        int extra = (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (extra < 0 || i + extra >= n) { putCp(s, 0xFFFD); ++i; continue; }
        uint32_t cp = c & (0x3F >> extra);
        bool bad = false;
        for (int k = 1; k <= extra; ++k) {
            if ((p[i + k] & 0xC0) != 0x80) { bad = true; break; }
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        if (bad) { putCp(s, 0xFFFD); ++i; continue; }
        putCp(s, cp); i += extra + 1;
    }
    return s;
}

inline std::wstring fromCodepage(const uint8_t* p, size_t n, int cp) {
    if (cp == 65001) return fromUtf8(p, n);
#ifdef _WIN32
    if (n == 0) return std::wstring();
    int wn = MultiByteToWideChar(cp ? cp : 1252, 0, (const char*)p, (int)n, nullptr, 0);
    if (wn > 0) {
        std::wstring s(wn, L'\0');
        MultiByteToWideChar(cp ? cp : 1252, 0, (const char*)p, (int)n, &s[0], wn);
        return s;
    }
#endif
    std::wstring s; s.reserve(n);
    for (size_t i = 0; i < n; ++i) s.push_back((wchar_t)p[i]); // latin-1 fallback
    return s;
}

// Character data written as UTF-16 contains NUL high bytes; real single-byte text never contains NULs.
inline bool looksUtf16(const uint8_t* p, size_t n) {
    if (n < 2 || (n & 1)) return false;
    for (size_t i = 1; i < n; i += 2) if (p[i] == 0) return true;
    return false;
}

inline std::wstring hex(const uint8_t* p, size_t n, size_t total) {
    static const wchar_t* H = L"0123456789ABCDEF";
    std::wstring s = L"0x"; s.reserve(2 + n * 2 + 32);
    for (size_t i = 0; i < n; ++i) { s.push_back(H[p[i] >> 4]); s.push_back(H[p[i] & 15]); }
    if (total > n) { wchar_t b[64]; swprintf(b, 64, L"\x2026 (%llu bytes)", (unsigned long long)total); s += b; }
    return s;
}

inline void civil(int64_t z, int& y, unsigned& m, unsigned& d) { // days since 1970-01-01
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = (int)(yy + (m <= 2));
}
static const int64_t DAYS_1900 = -25567;   // 1900-01-01 relative to 1970-01-01
static const int64_t DAYS_0001 = -719162;  // 0001-01-01 relative to 1970-01-01

inline std::wstring fmtDate(int64_t days1970) {
    int y; unsigned m, d; civil(days1970, y, m, d);
    wchar_t b[32]; swprintf(b, 32, L"%04d-%02u-%02u", y, m, d); return b;
}
inline std::wstring fmtFrac(uint64_t frac, int digits) {
    if (digits <= 0) return std::wstring();
    wchar_t b[32]; swprintf(b, 32, L".%0*llu", digits, (unsigned long long)frac); return b;
}
// units = time of day in 10^-scale seconds
inline std::wstring fmtTime(uint64_t units, int scale) {
    uint64_t p = 1; for (int i = 0; i < scale; ++i) p *= 10;
    uint64_t secs = units / p, frac = units % p;
    wchar_t b[32]; swprintf(b, 32, L"%02u:%02u:%02u", (unsigned)(secs / 3600), (unsigned)(secs / 60 % 60), (unsigned)(secs % 60));
    return std::wstring(b) + fmtFrac(frac, scale);
}

inline std::wstring fmtDouble(double v, bool single) {
    char b[64];
    int lo = single ? 7 : 15, hi = single ? 9 : 17;
    for (int pr = lo; pr <= hi; ++pr) {
        snprintf(b, sizeof b, "%.*g", pr, v);
        if (single ? (float)strtod(b, nullptr) == (float)v : strtod(b, nullptr) == v) break;
    }
    std::wstring s; for (char* q = b; *q; ++q) s.push_back((wchar_t)*q); return s;
}

inline std::wstring fmtScaledInt(bool neg, const uint32_t limbsIn[4], int scale) {
    uint32_t l[4] = {limbsIn[0], limbsIn[1], limbsIn[2], limbsIn[3]};
    std::wstring digits;
    for (;;) {
        bool zero = !(l[0] | l[1] | l[2] | l[3]);
        if (zero) break;
        uint64_t rem = 0;
        for (int i = 3; i >= 0; --i) { uint64_t cur = (rem << 32) | l[i]; l[i] = (uint32_t)(cur / 10); rem = cur % 10; }
        digits.push_back((wchar_t)(L'0' + rem));
    }
    if (scale < 0) scale = 0;
    while ((int)digits.size() <= scale) digits.push_back(L'0');
    std::wstring s;
    if (neg) s.push_back(L'-');
    for (int i = (int)digits.size() - 1; i >= 0; --i) {
        s.push_back(digits[i]);
        if (i == scale && scale > 0) s.push_back(L'.');
    }
    return s;
}

// Scale for TDS-layout time values: the byte count bounds it (3:0-2, 4:3-4, 5:5-7). model.xml omits
// default-valued properties, so a missing/inconsistent scale is inferred from the length.
inline int timeScale(int modelScale, int tlen) {
    int lo = tlen <= 3 ? 0 : tlen == 4 ? 3 : 5, hi = tlen <= 3 ? 2 : tlen == 4 ? 4 : 7;
    if (modelScale >= lo && modelScale <= hi) return modelScale;
    return tlen <= 3 ? 0 : tlen == 4 ? 4 : 7;
}

static const size_t DISPLAY_CAP_BYTES = 64 * 1024;

// Return pointer/length to the payload (gathering chunks into tmp if needed), capped to 'cap' bytes.
inline const uint8_t* payload(const uint8_t* base, const Field& f, size_t cap, std::vector<uint8_t>& tmp, size_t& n) {
    if (!f.chunked) { n = (size_t)(f.len < cap ? f.len : cap); return base + f.off; }
    tmp.clear();
    uint64_t off = f.off;
    for (;;) {
        uint32_t cl = (uint32_t)rdLE(base + off, 4); off += 4;
        if (!cl) break;
        size_t take = cl;
        if (tmp.size() + take > cap) take = cap - tmp.size();
        tmp.insert(tmp.end(), base + off, base + off + take);
        off += cl;
        if (tmp.size() >= cap) break;
    }
    n = tmp.size();
    return tmp.data();
}

// Format a field as text. cap = max payload bytes considered (display truncation).
inline std::wstring format(const uint8_t* base, const Column& c, const Field& f, int defaultCp, size_t cap = DISPLAY_CAP_BYTES) {
    if (f.null) return L"NULL";
    std::vector<uint8_t> tmp; size_t n;
    const uint8_t* p = payload(base, f, cap, tmp, n);
    wchar_t b[96];
    int scale = c.scale;
    switch (c.kind) {
    case K_TINYINT: swprintf(b, 96, L"%u", p[0]); return b;
    case K_BIT: return p[0] ? L"1" : L"0";
    case K_SMALLINT: swprintf(b, 96, L"%d", (int)(int16_t)rdLE(p, 2)); return b;
    case K_INT: swprintf(b, 96, L"%d", (int)(int32_t)rdLE(p, 4)); return b;
    case K_BIGINT: swprintf(b, 96, L"%lld", (long long)(int64_t)rdLE(p, 8)); return b;
    case K_REAL: { float v; memcpy(&v, p, 4); return fmtDouble(v, true); }
    case K_FLOAT: { double v; memcpy(&v, p, 8); return fmtDouble(v, false); }
    case K_MONEY: case K_SMALLMONEY: {
        int64_t v = c.kind == K_MONEY ? (int64_t)(((uint64_t)(uint32_t)rdLE(p, 4) << 32) | (uint32_t)rdLE(p + 4, 4))
                                      : (int64_t)(int32_t)rdLE(p, 4);
        uint64_t a = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        swprintf(b, 96, L"%ls%llu.%04llu", v < 0 ? L"-" : L"", (unsigned long long)(a / 10000), (unsigned long long)(a % 10000));
        return b;
    }
    case K_DATETIME: {
        int32_t days = (int32_t)rdLE(p, 4); uint32_t ticks = (uint32_t)rdLE(p + 4, 4);
        uint64_t ms = ((uint64_t)ticks * 10 + 1) / 3;
        return fmtDate(DAYS_1900 + days) + L" " + fmtTime(ms, 3);
    }
    case K_SMALLDATETIME: {
        uint16_t days = (uint16_t)rdLE(p, 2), mins = (uint16_t)rdLE(p + 2, 2);
        return fmtDate(DAYS_1900 + days) + L" " + fmtTime((uint64_t)mins * 60, 0);
    }
    case K_DECIMAL: {
        uint32_t l[4] = {0, 0, 0, 0}; bool neg; int sc = scale;
        if (n == 19) { // SQL_NUMERIC_STRUCT: precision, scale, sign(1=+), 16-byte LE mantissa
            sc = (int8_t)p[1]; neg = p[2] == 0;
            for (int i = 0; i < 4; ++i) l[i] = (uint32_t)rdLE(p + 3 + 4 * i, 4);
        } else {        // TDS layout: sign(1=+), mantissa
            neg = p[0] == 0;
            for (size_t i = 0; i < (n - 1) / 4; ++i) l[i] = (uint32_t)rdLE(p + 1 + 4 * i, 4);
        }
        return fmtScaledInt(neg, l, sc);
    }
    case K_GUID:
        swprintf(b, 96, L"%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", (unsigned)rdLE(p, 4),
                 (unsigned)rdLE(p + 4, 2), (unsigned)rdLE(p + 6, 2), p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15]);
        return b;
    case K_DATE:
        if (n == 3) return fmtDate(DAYS_0001 + (int64_t)rdLE(p, 3));
        swprintf(b, 96, L"%04d-%02u-%02u", (int)(int16_t)rdLE(p, 2), (unsigned)rdLE(p + 2, 2), (unsigned)rdLE(p + 4, 2));
        return b;
    case K_TIME:
        if (n <= 5) return fmtTime(rdLE(p, (int)n), timeScale(scale, (int)n));
        if (scale < 0) scale = 7;
        { // SQL_SS_TIME2_STRUCT: hour, minute, second (u16), pad, fraction (u32 ns)
            uint32_t fr = n >= 12 ? (uint32_t)rdLE(p + 8, 4) : (uint32_t)rdLE(p + 6, 4);
            uint64_t div = 1; for (int i = scale; i < 9; ++i) div *= 10;
            swprintf(b, 96, L"%02u:%02u:%02u", (unsigned)rdLE(p, 2), (unsigned)rdLE(p + 2, 2), (unsigned)rdLE(p + 4, 2));
            return std::wstring(b) + fmtFrac(fr / div, scale);
        }
    case K_DATETIME2: case K_DATETIMEOFFSET: {
        if (scale < 0) scale = 7;
        bool dto = c.kind == K_DATETIMEOFFSET;
        if (n == 16 || n == 20) { // ODBC SQL_TIMESTAMP_STRUCT / SQL_SS_TIMESTAMPOFFSET_STRUCT (local time)
            uint64_t div = 1; for (int i = scale; i < 9; ++i) div *= 10;
            swprintf(b, 96, L"%04d-%02u-%02u %02u:%02u:%02u", (int)(int16_t)rdLE(p, 2), (unsigned)rdLE(p + 2, 2),
                     (unsigned)rdLE(p + 4, 2), (unsigned)rdLE(p + 6, 2), (unsigned)rdLE(p + 8, 2), (unsigned)rdLE(p + 10, 2));
            std::wstring s = std::wstring(b) + fmtFrac((uint32_t)rdLE(p + 12, 4) / div, scale);
            if (dto) {
                int th = (int16_t)rdLE(p + 16, 2), tm = (int16_t)rdLE(p + 18, 2);
                int tot = th * 60 + (th < 0 ? -abs(tm) : abs(tm));
                swprintf(b, 96, L" %c%02d:%02d", tot < 0 ? L'-' : L'+', abs(tot) / 60, abs(tot) % 60); s += b;
            }
            return s;
        }
        int tlen = (int)n - 3 - (dto ? 2 : 0);
        scale = timeScale(c.scale, tlen);
        uint64_t units = rdLE(p, tlen);
        int64_t days = (int64_t)rdLE(p + tlen, 3);
        int offMin = dto ? (int16_t)rdLE(p + tlen + 3, 2) : 0;
        uint64_t pw = 1; for (int i = 0; i < scale; ++i) pw *= 10;
        uint64_t perDay = 86400ULL * pw;
        int64_t total = days * (int64_t)perDay + (int64_t)units + (int64_t)offMin * 60 * (int64_t)pw; // UTC -> local
        int64_t d = total / (int64_t)perDay, r = total % (int64_t)perDay;
        if (r < 0) { r += perDay; --d; }
        std::wstring s = fmtDate(DAYS_0001 + d) + L" " + fmtTime((uint64_t)r, scale);
        if (dto) { swprintf(b, 96, L" %c%02d:%02d", offMin < 0 ? L'-' : L'+', abs(offMin) / 60, abs(offMin) % 60); s += b; }
        return s;
    }
    case K_CHAR: case K_TEXT:
        if (looksUtf16(p, n)) return fromUtf16(p, n);
        return fromCodepage(p, n, c.codepage ? c.codepage : defaultCp);
    case K_NCHAR: case K_NTEXT: return fromUtf16(p, n);
    case K_XML:
        if (n >= 2 && p[0] == 0xDF && p[1] == 0xFF) {
            swprintf(b, 96, L"[binary XML, %llu bytes] ", (unsigned long long)f.len);
            return b + hex(p, n < 64 ? n : 64, f.len);
        }
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) return fromUtf16(p + 2, n - 2);
        if (looksUtf16(p, n)) return fromUtf16(p, n);
        if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return fromUtf8(p + 3, n - 3);
        return fromUtf8(p, n);
    default:
        return hex(p, n, f.len);
    }
}

// Map a SQL collation name to a Windows ANSI code page (for char/varchar data).
inline int codepageFromCollation(const std::wstring& coll) {
    std::wstring c = lower(coll);
    if (c.empty()) return 1252;
    if (c.find(L"_utf8") != std::wstring::npos) return 65001;
    struct M { const wchar_t* k; int cp; };
    static const M map[] = {
        {L"cyrillic", 1251}, {L"ukrainian", 1251}, {L"macedonian", 1251}, {L"kazakh", 1251}, {L"tatar", 1251},
        {L"bosnian_cyrillic", 1251}, {L"serbian_cyrillic", 1251}, {L"azeri_cyrillic", 1251},
        {L"uzbek_latin", 1254}, {L"greek", 1253}, {L"turkish", 1254}, {L"azeri_latin", 1254},
        {L"hebrew", 1255}, {L"arabic", 1256}, {L"urdu", 1256}, {L"persian", 1256}, {L"pashto", 1256}, {L"dari", 1256},
        {L"estonian", 1257}, {L"latvian", 1257}, {L"lithuanian", 1257}, {L"vietnamese", 1258},
        {L"polish", 1250}, {L"czech", 1250}, {L"hungarian", 1250}, {L"romanian", 1250}, {L"croatian", 1250},
        {L"slovak", 1250}, {L"slovenian", 1250}, {L"albanian", 1250}, {L"bosnian_latin", 1250},
        {L"serbian_latin", 1250}, {L"turkmen", 1250}, {L"japanese", 932}, {L"chinese_prc", 936},
        {L"chinese_simplified", 936}, {L"korean", 949}, {L"chinese_taiwan", 950}, {L"chinese_hong_kong", 950},
        {L"chinese_traditional", 950}, {L"thai", 874},
    };
    for (auto& m : map) if (c.find(m.k) != std::wstring::npos) return m.cp;
    return 1252;
}

} // namespace bcp
