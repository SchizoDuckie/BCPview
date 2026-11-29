// model.hpp - read bacpac model.xml (MSXML6 + XPath) and resolve which table a .BCP file belongs to.
#pragma once
#include "bcpcore.hpp"
#include <string>
#include <vector>

struct TableDef {
    std::wstring name;               // e.g. [dbo].[Users]
    std::vector<bcp::Column> cols;   // all SqlSimpleColumn columns, in table order
};

struct Model {
    std::wstring path;
    int codepage = 1252;             // database default code page for char data
    std::wstring collation;
    std::vector<TableDef> tables;
};

// Must be called on a thread where COM is initialized.
bool loadModel(const std::wstring& path, Model& m, std::wstring& err);

// From a .BCP path: locate model.xml (walking up), load (cached), and find the table.
// Returns false with err on failure. 'tableOut' is a copy of the table definition.
bool resolveTable(const std::wstring& bcpPath, std::wstring& modelPath, int& codepage, TableDef& tableOut, std::wstring& err);

// Candidate column layouts to try against the data (first = most likely).
std::vector<std::vector<bcp::Column>> layoutCandidates(const TableDef& t);

// Pretty-print XML with MSXML6 (SAX reader -> MXXMLWriter with indentation). COM must be initialized.
bool formatXml(const std::wstring& in, std::wstring& out, std::wstring& err);
