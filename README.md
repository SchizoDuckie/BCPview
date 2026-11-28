# bcpview: Total Commander Lister plugin for .bacpac table data

Press F3 (or Ctrl+Q) on a `TableData-xxx-xxxxx.BCP` file from an extracted `.bacpac` to see its rows as a table.

## Install

- **Automatic:** open `bcpview.zip` in Total Commander (Enter on the zip) and confirm the plugin install prompt.
- **Manual:** Configuration → Options → Plugins → Lister plugins (WLX) → Add, then select `bcpview.wlx64`.

The plugin is 64-bit only. It detects files by the extension `BCP`.

## Requirement: extract the whole bacpac

A `.BCP` file has no header, no delimiters and no type information, so the column layout comes from `model.xml`. A `.bacpac` is a zip file. Extract it with the folder structure intact:

```
model.xml
_rels/.rels
Data/dbo.Users/TableData-000-00000.BCP   <- press F3 here
```

The plugin walks up from the `.BCP` file to find `model.xml`. It uses `_rels/.rels` to map the file to its table, and falls back to the folder name (`schema.table`) if `.rels` is missing. The parsed model is cached, so opening other tables from the same bacpac is instant.

## Using it

- Rows are shown in a virtual list. The file is memory-mapped and indexed in the background, so large tables open immediately and the row count grows as indexing proceeds.
- NULLs are shown in gray. Newlines in text are shown as ↵. Binary data is shown as `0x…`.
- **Ctrl+C** copies the selected rows as TSV with a header row, using full untruncated values. Fields containing tabs or newlines are quoted, so the result pastes cleanly into Excel. **Ctrl+A** selects all rows.
- **F7 / F3** use Lister's search (case and whole-word options work). It searches all cell values and selects the matching row.
- Esc, N/P, 1-7 and other Lister keys work as usual.
- The status bar shows the table, column count, row count, and any decode error with its row and byte offset.
- If a file can't be decoded (for example, no `model.xml`), the plugin shows the reason plus a hex dump of the start of the file.

## Dependencies

There are none to install. The plugin is one static DLL that uses only Windows system DLLs. `model.xml` is parsed with **MSXML6** (DOM + XPath, namespace-aware), which is part of Windows.

## Format notes

The data files use SQL Server's bcp *native* format: fields are written back to back, each with a length prefix whose size depends on the type and nullability (Microsoft's "prefix lengths for bulk export" table):

| type | NOT NULL | NULL |
|---|---|---|
| int/bigint/smallint/tinyint/bit/real/float/money/smallmoney/datetime/smalldatetime | raw bytes | 1-byte prefix, `FF` = NULL |
| decimal/numeric, uniqueidentifier, date/time/datetime2/datetimeoffset | 1-byte prefix | 1-byte prefix |
| (n)char/(n)varchar/(var)binary | 2-byte prefix (`FFFF` = NULL) | same |
| text/ntext/image | 4-byte prefix | same |
| (max) types, xml, sql_variant, CLR types | 8-byte prefix (also supports chunked `…FE` form) | same |

Columns are the table's `SqlSimpleColumn`s in model order. Computed columns are skipped. Rowversion and GENERATED ALWAYS columns are excluded unless the data only parses with them included: the plugin tries the candidate layouts against the first 2000 rows, and strict prefix checks reject wrong layouts.

## How it was tested

- **Your sample bacpac:** both tables decode byte-exact, ending exactly at end of file, including NULL vs empty string.
- **Synthetic files** (`test/gen.py`) cover every type below, plus NULLs, edge values (min money, 0001-01-01, 9999-12-31, negative offsets), chunked varchar(max), alias types, a computed column, a rowversion column, and a table name containing `]` and `.`. These were checked value-by-value against expectations computed independently in Python.
- **1,000,000 rows (58 MB):** indexing takes about 0.2 s.
- The real DLL was run under Wine with a small host program (`test/host.cpp`) that drives the plugin the way Lister does.

**Caveat:** the synthetic files follow the documented format. They were not produced by DacFx, because there was no SQL Server to export from. The types in your sample (int, nvarchar, datetime, bit) are confirmed against real data. For the date/time family and decimal, the plugin accepts both encodings bcp is known to use, distinguished by the length prefix. If a real file of yours shows `implausible length` or garbage in a column, send me a sample and I'll adjust.

**Shown as hex:** sql_variant, geography/geometry/hierarchyid and other CLR types, vector, and binary XML.

**Not supported:** opening the `.bacpac` zip directly (extract it first). A table split across several `TableData-000-0000N.BCP` files is viewed one file at a time.

## Building

```sh
sudo apt install g++-mingw-w64-x86-64     # WSL / Linux
./src/build.sh                            # -> bcpview.wlx64
```

Source files:

- `src/bcpcore.hpp`: portable row decoder and value formatting.
- `src/model.cpp`: MSXML6 model.xml reader, table resolution, and layout candidates.
- `src/plugin.cpp`: the Lister UI (virtual ListView, background indexer, copy and search).

Test tools:

- `test/gen.py <dir> [rows]`: generates a synthetic extracted bacpac.
- `test/host.cpp` + `test/run.sh`: run the plugin headless under Wine.
