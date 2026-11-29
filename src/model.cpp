// model.cpp - model.xml reader built on MSXML6 (DOM + XPath with namespaces).
#define WIN32_LEAN_AND_MEAN
#include "model.hpp"
#include <windows.h>
#include <objbase.h>
#include <msxml2.h>  // same interfaces as msxml6.h (MinGW's msxml6.h does not compile as C++); CLSID is DOMDocument60
#include <map>
#include <memory>
#include <set>

static const CLSID kCLSID_DOMDocument60 = {0x88d96a05, 0xf192, 0x11d4, {0xa6, 0x5f, 0x00, 0x40, 0x96, 0x32, 0x51, 0xe5}};
static const IID kIID_IXMLDOMDocument2 = {0x2933bf95, 0x7b36, 0x11d2, {0xb2, 0x0e, 0x00, 0xc0, 0x4f, 0x98, 0x3e, 0x60}};

template <class T> struct CP {
    T* p = nullptr;
    CP() = default;
    CP(const CP&) = delete;
    CP& operator=(const CP&) = delete;
    ~CP() { if (p) p->Release(); }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

struct Bstr {
    BSTR b;
    explicit Bstr(const wchar_t* s) : b(SysAllocString(s)) {}
    explicit Bstr(const std::wstring& s) : b(SysAllocStringLen(s.data(), (UINT)s.size())) {}
    ~Bstr() { SysFreeString(b); }
};

static std::wstring takeBstr(BSTR b) {
    std::wstring s = b ? std::wstring(b, SysStringLen(b)) : std::wstring();
    SysFreeString(b);
    return s;
}

static std::wstring xtext(IXMLDOMNode* ctx, const wchar_t* xp) {
    CP<IXMLDOMNode> n;
    if (ctx->selectSingleNode(Bstr(xp).b, &n.p) != S_OK || !n) return std::wstring();
    BSTR t = nullptr;
    n->get_text(&t);
    return takeBstr(t);
}

template <class F> static void forEach(IXMLDOMNode* ctx, const wchar_t* xp, F fn) {
    CP<IXMLDOMNodeList> list;
    if (ctx->selectNodes(Bstr(xp).b, &list.p) != S_OK || !list) return;
    long len = 0;
    list->get_length(&len);
    for (long i = 0; i < len; ++i) {
        CP<IXMLDOMNode> n;
        if (list->get_item(i, &n.p) == S_OK && n) fn(n.p);
    }
}

static bool setProp(IXMLDOMDocument2* d, const wchar_t* name, const VARIANT& v) {
    return SUCCEEDED(d->setProperty(Bstr(name).b, v));
}

// Load an XML file and bind prefix 'pfx' to the root element's namespace.
static bool openXml(const std::wstring& path, const wchar_t* pfx, CP<IXMLDOMDocument2>& doc, CP<IXMLDOMElement>& root,
                    std::wstring& err) {
    HRESULT hr = CoCreateInstance(kCLSID_DOMDocument60, nullptr, CLSCTX_INPROC_SERVER, kIID_IXMLDOMDocument2, (void**)&doc.p);
    if (FAILED(hr) || !doc) { err = L"Could not create MSXML6 DOMDocument60 (is msxml6.dll registered?)"; return false; }
    doc->put_async(VARIANT_FALSE);
    doc->put_validateOnParse(VARIANT_FALSE);
    doc->put_resolveExternals(VARIANT_FALSE);
    VARIANT v; VariantInit(&v);
    v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
    setProp(doc.p, L"ProhibitDTD", v);
    setProp(doc.p, L"NewParser", v); // faster parser on real MSXML6; harmless if unsupported
    VARIANT src; VariantInit(&src);
    src.vt = VT_BSTR; src.bstrVal = SysAllocString(path.c_str());
    VARIANT_BOOL ok = VARIANT_FALSE;
    hr = doc->load(src, &ok);
    VariantClear(&src);
    if (FAILED(hr) || ok != VARIANT_TRUE) {
        err = L"Could not parse " + path;
        CP<IXMLDOMParseError> pe;
        if (doc->get_parseError(&pe.p) == S_OK && pe) {
            BSTR r = nullptr; long line = 0;
            pe->get_reason(&r); pe->get_line(&line);
            wchar_t b[64]; swprintf(b, 64, L" (line %ld): ", line);
            err += b + takeBstr(r);
        }
        return false;
    }
    if (doc->get_documentElement(&root.p) != S_OK || !root) { err = L"Empty XML document: " + path; return false; }
    BSTR ns = nullptr;
    root->get_namespaceURI(&ns);
    std::wstring nsDecl = std::wstring(L"xmlns:") + pfx + L"='" + takeBstr(ns) + L"'";
    v.vt = VT_BSTR; v.bstrVal = SysAllocString(L"XPath");
    setProp(doc.p, L"SelectionLanguage", v);
    VariantClear(&v);
    v.vt = VT_BSTR; v.bstrVal = SysAllocString(nsDecl.c_str());
    setProp(doc.p, L"SelectionNamespaces", v);
    VariantClear(&v);
    return true;
}

// Split "[a].[b].[c]" into parts (handles ]] escapes). Unbracketed parts are split on '.'.
static std::vector<std::wstring> splitName(const std::wstring& s) {
    std::vector<std::wstring> parts;
    size_t i = 0;
    while (i < s.size()) {
        std::wstring cur;
        if (s[i] == L'[') {
            ++i;
            while (i < s.size()) {
                if (s[i] == L']') {
                    if (i + 1 < s.size() && s[i + 1] == L']') { cur.push_back(L']'); i += 2; continue; }
                    ++i; break;
                }
                cur.push_back(s[i++]);
            }
        } else {
            while (i < s.size() && s[i] != L'.') cur.push_back(s[i++]);
        }
        parts.push_back(cur);
        if (i < s.size() && s[i] == L'.') ++i;
    }
    return parts;
}

static std::wstring bracket(const std::wstring& s) {
    std::wstring r = L"[";
    for (wchar_t c : s) { r.push_back(c); if (c == L']') r.push_back(L']'); }
    return r + L"]";
}

static bool ieq(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

struct TypeInfo { std::wstring base; int length = 0, precision = 0, scale = -1; bool isMax = false; int nullable = -1; };

static void readTypeProps(IXMLDOMNode* n, TypeInfo& t) {
    std::wstring v;
    if (!(v = xtext(n, L"d:Property[@Name='Length']/@Value")).empty()) t.length = _wtoi(v.c_str());
    if (!(v = xtext(n, L"d:Property[@Name='Precision']/@Value")).empty()) t.precision = _wtoi(v.c_str());
    if (!(v = xtext(n, L"d:Property[@Name='Scale']/@Value")).empty()) t.scale = _wtoi(v.c_str());
    if (ieq(xtext(n, L"d:Property[@Name='IsMax']/@Value"), L"True")) t.isMax = true;
}

bool loadModel(const std::wstring& path, Model& m, std::wstring& err) {
    CP<IXMLDOMDocument2> doc;
    CP<IXMLDOMElement> rootEl;
    if (!openXml(path, L"d", doc, rootEl, err)) return false;
    IXMLDOMNode* root = rootEl.p; // IXMLDOMElement derives from IXMLDOMNode
    m.path = path;
    m.collation = xtext(root, L"d:Model/d:Element[@Type='SqlDatabaseOptions']/d:Property[@Name='Collation']/@Value");
    m.codepage = bcp::codepageFromCollation(m.collation);

    std::map<std::wstring, TypeInfo> uddt; // alias types: name -> base builtin
    forEach(root, L"d:Model/d:Element[@Type='SqlUserDefinedDataType']", [&](IXMLDOMNode* n) {
        TypeInfo t;
        t.base = xtext(n, L"d:Relationship[@Name='Type']/d:Entry/d:References/@Name");
        readTypeProps(n, t);
        std::wstring nl = xtext(n, L"d:Property[@Name='IsNullable']/@Value");
        if (!nl.empty()) t.nullable = ieq(nl, L"False") ? 0 : 1;
        uddt[bcp::lower(xtext(n, L"@Name"))] = t;
    });

    forEach(root, L"d:Model/d:Element[@Type='SqlTable']", [&](IXMLDOMNode* tn) {
        TableDef td;
        td.name = xtext(tn, L"@Name");
        forEach(tn, L"d:Relationship[@Name='Columns']/d:Entry/d:Element[@Type='SqlSimpleColumn']", [&](IXMLDOMNode* cn) {
            bcp::Column c;
            auto parts = splitName(xtext(cn, L"@Name"));
            c.name = parts.empty() ? L"?" : parts.back();
            CP<IXMLDOMNode> ts;
            TypeInfo ti;
            std::wstring tref, tsrc;
            if (cn->selectSingleNode(Bstr(L"d:Relationship[@Name='TypeSpecifier']/d:Entry/d:Element").b, &ts.p) == S_OK && ts) {
                readTypeProps(ts.p, ti);
                tref = xtext(ts.p, L"d:Relationship[@Name='Type']/d:Entry/d:References/@Name");
                tsrc = xtext(ts.p, L"d:Relationship[@Name='Type']/d:Entry/d:References/@ExternalSource");
            }
            int uddtNullable = -1;
            if (!ieq(tsrc, L"BuiltIns")) {
                auto it = uddt.find(bcp::lower(tref));
                if (it != uddt.end()) {
                    const TypeInfo& u = it->second;
                    if (!ti.length) ti.length = u.length;
                    if (!ti.precision) ti.precision = u.precision;
                    if (ti.scale < 0) ti.scale = u.scale;
                    ti.isMax = ti.isMax || u.isMax;
                    uddtNullable = u.nullable;
                    tref = u.base;
                } else {
                    c.kind = bcp::K_UDT; // CLR type (or unknown alias): serialized as length-prefixed bytes
                }
            }
            auto tparts = splitName(tref);
            c.typeName = tparts.empty() ? tref : tparts.back();
            if (c.kind != bcp::K_UDT) c.kind = bcp::kindFromType(c.typeName);
            c.length = ti.length; c.precision = ti.precision; c.scale = ti.scale; c.isMax = ti.isMax;
            std::wstring nl = xtext(cn, L"d:Property[@Name='IsNullable']/@Value");
            c.nullable = nl.empty() ? (uddtNullable != 0) : !ieq(nl, L"False");
            std::wstring ga = xtext(cn, L"d:Property[@Name='GeneratedAlwaysType']/@Value");
            c.generatedAlways = !ga.empty() && ga != L"0";
            std::wstring coll = xtext(cn, L"d:Property[@Name='Collation']/@Value");
            if (!coll.empty()) c.codepage = bcp::codepageFromCollation(coll);
            bcp::finalize(c);
            td.cols.push_back(c);
        });
        m.tables.push_back(std::move(td));
    });
    if (m.tables.empty()) { err = L"No tables found in " + path; return false; }
    return true;
}

// ---------------- resolution + cache ----------------

static CRITICAL_SECTION g_cs;
static struct CsInit { CsInit() { InitializeCriticalSection(&g_cs); } } g_csInit;
static std::shared_ptr<Model> g_model;
static FILETIME g_modelTime;
static ULONGLONG g_modelSize;

static bool fileInfo(const std::wstring& p, FILETIME& t, ULONGLONG& sz) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    t = a.ftLastWriteTime;
    sz = ((ULONGLONG)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    return true;
}

static std::shared_ptr<Model> getModel(const std::wstring& path, std::wstring& err) {
    FILETIME t; ULONGLONG sz;
    if (!fileInfo(path, t, sz)) { err = L"Cannot read " + path; return nullptr; }
    EnterCriticalSection(&g_cs);
    std::shared_ptr<Model> cached = g_model;
    bool hit = cached && ieq(cached->path, path) && CompareFileTime(&t, &g_modelTime) == 0 && sz == g_modelSize;
    LeaveCriticalSection(&g_cs);
    if (hit) return cached;
    auto m = std::make_shared<Model>();
    if (!loadModel(path, *m, err)) return nullptr;
    EnterCriticalSection(&g_cs);
    g_model = m; g_modelTime = t; g_modelSize = sz;
    LeaveCriticalSection(&g_cs);
    return m;
}

static std::wstring percentDecode(const std::wstring& s) {
    std::string bytes;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'%' && i + 2 < s.size() && iswxdigit(s[i + 1]) && iswxdigit(s[i + 2])) {
            wchar_t h[3] = {s[i + 1], s[i + 2], 0};
            bytes.push_back((char)wcstol(h, nullptr, 16)); i += 2;
        } else if (s[i] < 0x80) bytes.push_back((char)s[i]);
        else { // re-encode as UTF-8
            int n = WideCharToMultiByte(CP_UTF8, 0, &s[i], 1, nullptr, 0, nullptr, nullptr);
            std::string tmp(n, '\0');
            WideCharToMultiByte(CP_UTF8, 0, &s[i], 1, &tmp[0], n, nullptr, nullptr);
            bytes += tmp;
        }
    }
    return bcp::fromUtf8((const uint8_t*)bytes.data(), bytes.size());
}

// Use _rels/.rels (authoritative Target -> table/schema mapping written by DacFx).
static std::wstring tableFromRels(const std::wstring& root, const std::wstring& relPath) {
    std::wstring relsPath = root + L"\\_rels\\.rels", err;
    FILETIME t; ULONGLONG sz;
    if (!fileInfo(relsPath, t, sz)) return std::wstring();
    CP<IXMLDOMDocument2> doc;
    CP<IXMLDOMElement> rootEl;
    if (!openXml(relsPath, L"r", doc, rootEl, err)) return std::wstring();
    std::wstring table, schema;
    forEach(rootEl.p, L"r:Relationship", [&](IXMLDOMNode* n) {
        std::wstring target = percentDecode(xtext(n, L"@Target"));
        for (auto& ch : target) if (ch == L'\\') ch = L'/';
        if (!ieq(target, relPath)) return;
        std::wstring type = xtext(n, L"@Type");
        if (type.compare(0, 6, L"table=") == 0) table = type.substr(6);
        else if (type.compare(0, 7, L"schema=") == 0) schema = type.substr(7);
    });
    if (table.empty()) return std::wstring();
    return bracket(schema.empty() ? L"dbo" : schema) + L"." + bracket(table);
}

bool resolveTable(const std::wstring& bcpPath, std::wstring& modelPath, int& codepage, TableDef& tableOut, std::wstring& err) {
    std::wstring dir = bcpPath;
    size_t sl = dir.find_last_of(L"\\/");
    if (sl == std::wstring::npos) { err = L"Bad path"; return false; }
    dir.resize(sl);
    std::wstring folder = dir.substr(dir.find_last_of(L"\\/") + 1);
    std::wstring root = dir;
    modelPath.clear();
    for (int lvl = 0; lvl < 6 && !root.empty(); ++lvl) {
        FILETIME t; ULONGLONG sz;
        if (fileInfo(root + L"\\model.xml", t, sz)) { modelPath = root + L"\\model.xml"; break; }
        size_t p = root.find_last_of(L"\\/");
        if (p == std::wstring::npos) break;
        root.resize(p);
    }
    if (modelPath.empty()) {
        err = L"model.xml not found next to this file or in any of its parent folders.\r\n"
              L"Extract the whole .bacpac (it is a zip) so that model.xml sits above the Data folder.";
        return false;
    }
    auto m = getModel(modelPath, err);
    if (!m) return false;
    codepage = m->codepage;

    std::wstring rel = bcpPath.substr(root.size());
    for (auto& ch : rel) if (ch == L'\\') ch = L'/';
    std::wstring want = tableFromRels(root, rel);
    for (auto& t : m->tables) {
        bool match = false;
        if (!want.empty()) match = ieq(t.name, want);
        else {
            auto parts = splitName(t.name);
            if (parts.size() >= 2) match = ieq(parts[parts.size() - 2] + L"." + parts.back(), folder);
        }
        if (match) { tableOut = t; return true; }
    }
    err = L"Table for this file not found in model.xml (looked for " + (want.empty() ? folder : want) + L").";
    return false;
}

std::vector<std::vector<bcp::Column>> layoutCandidates(const TableDef& t) {
    // DacFx cannot insert into rowversion / GENERATED ALWAYS columns, so they are probably not in the data,
    // but try the alternatives too; the parser's strict prefix checks reject wrong layouts quickly.
    std::vector<std::vector<bcp::Column>> out;
    auto add = [&](bool dropTs, bool dropGen) {
        std::vector<bcp::Column> v;
        for (auto& c : t.cols) {
            if (dropTs && c.kind == bcp::K_TIMESTAMP) continue;
            if (dropGen && c.generatedAlways) continue;
            v.push_back(c);
        }
        for (auto& o : out) {
            if (o.size() != v.size()) continue;
            bool same = true;
            for (size_t i = 0; i < v.size() && same; ++i) same = o[i].name == v[i].name;
            if (same) return;
        }
        out.push_back(v);
    };
    add(true, false);
    add(false, false);
    add(true, true);
    add(false, true);
    return out;
}

// ---------------- XML pretty printer ----------------
// MSXML6 parses (DOMDocument60.loadXML); this code only walks the resulting tree and writes it back
// with indentation. Elements with text content keep their content inline, so mixed content is unchanged.

static void escapeXml(std::wstring& out, const std::wstring& s, bool attr) {
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': if (attr) { out += L"&quot;"; break; } out += c; break;
        case L'\r': if (attr) { out += L"&#13;"; break; } out += c; break;
        case L'\n': if (attr) { out += L"&#10;"; break; } out += c; break;
        case L'\t': if (attr) { out += L"&#9;"; break; } out += c; break;
        default: out += c;
        }
    }
}

static std::wstring nodeName(IXMLDOMNode* n) { BSTR b = nullptr; n->get_nodeName(&b); return takeBstr(b); }
static std::wstring nodeValue(IXMLDOMNode* n) {
    VARIANT v; VariantInit(&v);
    n->get_nodeValue(&v);
    std::wstring s = v.vt == VT_BSTR && v.bstrVal ? std::wstring(v.bstrVal, SysStringLen(v.bstrVal)) : std::wstring();
    VariantClear(&v);
    return s;
}

template <class F> static void forChildren(IXMLDOMNode* n, F fn) {
    CP<IXMLDOMNodeList> kids;
    if (n->get_childNodes(&kids.p) != S_OK || !kids) return;
    long len = 0;
    kids->get_length(&len);
    for (long i = 0; i < len; ++i) {
        CP<IXMLDOMNode> k;
        if (kids->get_item(i, &k.p) == S_OK && k) fn(k.p);
    }
}

static void serialize(IXMLDOMNode* n, int depth, bool inl, std::wstring& out) {
    DOMNodeType t = NODE_INVALID;
    n->get_nodeType(&t);
    auto indent = [&](int d) { if (!inl) { if (!out.empty()) out += L"\r\n"; out.append((size_t)d * 2, L' '); } };
    switch (t) {
    case NODE_ELEMENT: {
        std::wstring name = nodeName(n);
        indent(depth);
        out += L"<" + name;
        CP<IXMLDOMNamedNodeMap> attrs;
        if (n->get_attributes(&attrs.p) == S_OK && attrs) {
            long len = 0;
            attrs->get_length(&len);
            for (long i = 0; i < len; ++i) {
                CP<IXMLDOMNode> a;
                if (attrs->get_item(i, &a.p) != S_OK || !a) continue;
                out += L" " + nodeName(a.p) + L"=\"";
                BSTR b = nullptr; a->get_text(&b);
                escapeXml(out, takeBstr(b), true);
                out += L"\"";
            }
        }
        bool any = false, mixed = false;
        forChildren(n, [&](IXMLDOMNode* k) {
            any = true;
            DOMNodeType kt = NODE_INVALID; k->get_nodeType(&kt);
            if (kt == NODE_TEXT || kt == NODE_CDATA_SECTION || kt == NODE_ENTITY_REFERENCE) {
                std::wstring v = nodeValue(k);
                if (kt != NODE_TEXT || v.find_first_not_of(L" \t\r\n") != std::wstring::npos) mixed = true;
            }
        });
        if (!any) { out += L"/>"; break; }
        out += L">";
        bool childInline = inl || mixed;
        forChildren(n, [&](IXMLDOMNode* k) { serialize(k, depth + 1, childInline, out); });
        if (!childInline) indent(depth);
        out += L"</" + name + L">";
        break;
    }
    case NODE_TEXT: {
        std::wstring v = nodeValue(n);
        if (!inl) { // whitespace-only text between elements: drop
            if (v.find_first_not_of(L" \t\r\n") == std::wstring::npos) break;
            indent(depth);
        }
        escapeXml(out, v, false);
        break;
    }
    case NODE_CDATA_SECTION: indent(depth); out += L"<![CDATA[" + nodeValue(n) + L"]]>"; break;
    case NODE_COMMENT: indent(depth); out += L"<!--" + nodeValue(n) + L"-->"; break;
    case NODE_PROCESSING_INSTRUCTION: indent(depth); out += L"<?" + nodeName(n) + L" " + nodeValue(n) + L"?>"; break;
    case NODE_DOCUMENT_TYPE: { indent(depth); BSTR b = nullptr; n->get_xml(&b); out += takeBstr(b); break; }
    case NODE_ENTITY_REFERENCE: indent(depth); out += L"&" + nodeName(n) + L";"; break;
    case NODE_DOCUMENT: forChildren(n, [&](IXMLDOMNode* k) { serialize(k, 0, false, out); }); break;
    default: break;
    }
}

bool formatXml(const std::wstring& in, std::wstring& out, std::wstring& err) {
    CP<IXMLDOMDocument2> doc;
    if (FAILED(CoCreateInstance(kCLSID_DOMDocument60, nullptr, CLSCTX_INPROC_SERVER, kIID_IXMLDOMDocument2, (void**)&doc.p)) || !doc) {
        err = L"MSXML6 is not available";
        return false;
    }
    doc->put_async(VARIANT_FALSE);
    doc->put_validateOnParse(VARIANT_FALSE);
    doc->put_resolveExternals(VARIANT_FALSE);
    doc->put_preserveWhiteSpace(VARIANT_FALSE);
    VARIANT v; VariantInit(&v);
    v.vt = VT_BOOL; v.boolVal = VARIANT_FALSE;
    setProp(doc.p, L"ProhibitDTD", v); // allow an inline DOCTYPE; external resources are never fetched
    size_t first = in.find_first_not_of(L" \t\r\n\xFEFF");
    std::wstring src = first == std::wstring::npos ? in : in.substr(first);
    // loadXML rejects an encoding declaration that does not match a string source; drop it.
    if (src.compare(0, 5, L"<?xml") == 0) {
        size_t e = src.find(L"?>");
        size_t enc = src.find(L"encoding", 0);
        if (e != std::wstring::npos && enc != std::wstring::npos && enc < e) {
            size_t q1 = src.find_first_of(L"\"'", enc), q2 = q1 == std::wstring::npos ? q1 : src.find(src[q1], q1 + 1);
            if (q2 != std::wstring::npos && q2 < e) {
                size_t start = enc;
                while (start > 0 && src[start - 1] == L' ') --start;
                src.erase(start, q2 + 1 - start);
            }
        }
    }
    VARIANT_BOOL ok = VARIANT_FALSE;
    if (FAILED(doc->loadXML(Bstr(src).b, &ok)) || ok != VARIANT_TRUE) {
        err = L"not well-formed XML";
        CP<IXMLDOMParseError> pe;
        if (doc->get_parseError(&pe.p) == S_OK && pe) {
            BSTR r = nullptr; long line = 0, pos = 0;
            pe->get_reason(&r); pe->get_line(&line); pe->get_linepos(&pos);
            std::wstring reason = takeBstr(r);
            while (!reason.empty() && (reason.back() == L'\n' || reason.back() == L'\r' || reason.back() == L' ')) reason.pop_back();
            wchar_t b[64] = {};
            if (line > 0) swprintf(b, 64, L" (line %ld, position %ld)", line, pos);
            if (!reason.empty() && reason != L"error") err = reason + b;
        }
        return false;
    }
    out.clear();
    serialize(doc.p, 0, false, out);
    return true;
}
