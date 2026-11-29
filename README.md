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
- **Sorting:** click a column header. The first click sorts descending (newest first for dates), the second ascending, the third returns to file order; clicking `#` also returns to file order. Sorting runs in the background once indexing has finished and takes about a second per million rows. Numbers and dates sort by value, and text sorts case-insensitively with numbers inside text in numeric order. NULLs count as lowest, and damage markers always go last. The `#` column keeps showing each row's original position in the file.
- NULLs are shown in gray. Newlines in text are shown as ↵. Binary data is shown as `0x…`.
- **Ctrl+C** copies the selected rows as TSV with a header row, using full untruncated values. Fields containing tabs or newlines are quoted, so the result pastes cleanly into Excel. **Ctrl+A** selects all rows.
- **F7 / F3** use Lister's search (case and whole-word options work). It searches all cell values and selects the matching row.
- **Working with values and blobs:** right-click any cell, or press the menu key, for:
  - **View value…** (also double-click or Enter): opens the full value in its own window. Text columns show the text; binary columns show a hex dump (first 1 MB). The View menu can also show the bytes as UTF-8 or UTF-16 text, with optional word wrap. **JSON and XML values open formatted with indentation**; F2 switches between formatted and plain, and File → Save formatted… writes the formatted version. XML is parsed by MSXML6, and the plugin only re-indents the parsed tree, so namespaces, CDATA and comments are kept. JSON is re-indented without being parsed, so values are never altered and broken or truncated JSON still comes out readable. XML that isn't well-formed is shown unchanged, with MSXML's error message.
  - **Copy value**: copies the full, untruncated value.
  - **Save value to file…**: binary columns are written as the exact raw bytes. Text columns are saved as UTF-8, or as the raw bytes as stored (UTF-16 for nvarchar). The suggested extension comes from the content: `.png`, `.jpg`, `.pdf`, `.zip`, `.json`, `.xml`, and so on.
  - **Export all '<column>' values to folder…**: writes one file per non-NULL row, named `<row>_<first column value><ext>`. For example, this dumps every image in Sitecore's `Blobs` table at once. Note that Sitecore splits large media across several `Blobs` rows (same `BlobId`, increasing `Index`), so such files come out as separate parts.
- Binary cells are labelled with their detected type and size, for example `[PNG, 34,512 bytes] 0x8950…`.
- Esc, N/P, 1-7 and other Lister keys work as usual.
- The status bar shows the table, column count, row count, and any decode error with its row and byte offset.
- If a file can't be decoded (for example, no `model.xml`), the plugin shows the reason plus a hex dump of the start of the file.

## Damaged or truncated files

The plugin shows whatever can be read:
- **Corrupt region in the middle:** it searches ahead for the next point where rows decode cleanly and carries on from there. The skipped bytes appear as one red marker row, for example `⚠ 312 corrupt bytes skipped at offset 4,992`.
- **File cut short:** the last row shows its complete fields, plus the incomplete field's available bytes, labelled `[cut off: 599,834 of 1,048,576 bytes]`. A partial blob like that can still be saved.
- **No column layout fits cleanly:** it uses the layout that decodes the furthest.

The status bar summarizes what was skipped. Marker rows are left out of copies and exports.

## Troubleshooting

The plugin writes a short log to `bcpview.log` in its own folder, next to `bcpview.wlx64`. If that folder isn't writable, the log goes to `%LOCALAPPDATA%\bcpview.log` instead, and the plugin's error screen shows the exact path. The log covers each file opened, the `model.xml` and table it resolved, the column layout chosen, the rows indexed, and any errors or crashes inside the plugin. If a file doesn't show, that log says why.

If the file itself can't be opened, the plugin now shows the reason instead of silently falling back to Lister's text view.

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
- `src/blob.hpp`: the value viewer, save to file, column export and file-type detection.
- `src/sort.hpp`: column sorting.
- `src/log.hpp`: the diagnostic log.

Test tools:

- `test/gen.py <dir> [rows]`: generates a synthetic extracted bacpac.
- `test/host.cpp` + `test/run.sh`: run the plugin headless under Wine.
