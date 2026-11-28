#!/usr/bin/env python3
"""Generate a synthetic extracted bacpac (model.xml, _rels/.rels, Data/*.BCP) in bcp native layout,
plus expected display strings computed independently with datetime/Decimal/uuid."""
import datetime as dt, decimal, os, struct, sys, uuid, math
from xml.sax.saxutils import quoteattr

out = sys.argv[1]
NS = "http://schemas.microsoft.com/sqlserver/dac/Serialization/2012/02"
D1900, D0001 = dt.date(1900, 1, 1), dt.date(1, 1, 1)

# ---------- encoders (bcp native) ----------
def nfix(fmt, v, nullable=True):
    if v is None: return b"\xff"
    b = struct.pack("<" + fmt, v)
    return (bytes([len(b)]) if nullable else b"") + b
def p1(b): return b"\xff" if b is None else bytes([len(b)]) + b
def p2(b): return b"\xff\xff" if b is None else struct.pack("<H", len(b)) + b
def p4(b): return b"\xff\xff\xff\xff" if b is None else struct.pack("<I", len(b)) + b
def p8(b): return b"\xff" * 8 if b is None else struct.pack("<Q", len(b)) + b
def p8chunks(chunks):
    return b"\xfe" + b"\xff" * 7 + b"".join(struct.pack("<I", len(c)) + c for c in chunks) + b"\0\0\0\0"
def datetime_(v):
    if v is None: return b"\xff"
    days = (v.date() - D1900).days
    secs = v.hour * 3600 + v.minute * 60 + v.second + v.microsecond / 1e6
    return b"\x08" + struct.pack("<iI", days, round(secs * 300))
def smalldt(v):
    if v is None: return b"\xff"
    return b"\x04" + struct.pack("<HH", (v.date() - D1900).days, v.hour * 60 + v.minute)
def dec19(v, prec, scale):
    if v is None: return b"\xff"
    m = int((abs(v) * (10 ** scale)).to_integral_value())
    return b"\x13" + bytes([prec, scale, 0 if v < 0 else 1]) + m.to_bytes(16, "little")
def money(v):
    if v is None: return b"\xff"
    i = int(v * 10000) & 0xFFFFFFFFFFFFFFFF
    return b"\x08" + struct.pack("<II", i >> 32, i & 0xFFFFFFFF)
def smallmoney(v): return b"\xff" if v is None else b"\x04" + struct.pack("<i", int(v * 10000))
def date3(v): return None if v is None else ((v - D0001).days).to_bytes(3, "little")
def time_units(t, scale): # t: (h,m,s,frac_str)
    h, m, s, frac = t
    return (h * 3600 + m * 60 + s) * 10 ** scale + int(frac.ljust(scale, "0")[:scale] or 0)
def tlen(scale): return 3 if scale <= 2 else 4 if scale <= 4 else 5

# ---------- table definitions ----------
# col: (name, type, nullable, props dict)
ALL = [("Id","int",False,{}),("Tiny","tinyint",True,{}),("Small","smallint",True,{}),("Big","bigint",True,{}),
       ("R","real",True,{}),("F","float",True,{}),("M","money",True,{}),("SM","smallmoney",True,{}),
       ("SDT","smalldatetime",True,{}),("Dt","datetime",True,{}),("Dec","decimal",True,{"Precision":18,"Scale":4}),
       ("Guid","uniqueidentifier",True,{}),("D","date",True,{}),("T","time",True,{"Scale":7}),
       ("DT2","datetime2",True,{"Scale":3}),("DTO","datetimeoffset",True,{}),  # no Scale -> inferred 7
       ("V","varchar",True,{"Length":50}),("VMax","varchar",True,{"IsMax":"True"}),("NMax","nvarchar",True,{"IsMax":"True"}),
       ("Bin","varbinary",True,{"Length":16}),("X","xml",True,{}),("Txt","text",True,{}),
       ("Qty","[dbo].[Qty]",None,{}),("RV","timestamp",False,{}),("Flag","bit",False,{})]

rows_all = [
  dict(Id=1,Tiny=7,Small=-123,Big=1234567890123,R=0.1,F=math.pi,M=decimal.Decimal("-1234.5678"),SM=decimal.Decimal("214748.3647"),
       SDT=dt.datetime(2024,2,29,23,59),Dt=dt.datetime(2024,2,29,13,45,30,500000),Dec=decimal.Decimal("12345.6789"),
       Guid=uuid.UUID("6F9619FF-8B86-D011-B42D-00C04FC964FF"),D=dt.date(2024,2,29),T=(13,45,30,"1234567"),
       DT2=(dt.date(2024,2,29),(13,45,30,"123")),DTO=(dt.datetime(2024,6,1,10,0,0),120,"0000000"),
       V="Café".encode("cp1252"),VMax=[b"chunk-one|",b"chunk-two"],NMax="Ünïcödé ✓ 𝄞",Bin=bytes.fromhex("DEADBEEF"),
       X='<a x="1">hi</a>',Txt=b"legacy text",Qty=42,Flag=1),
  dict(Id=2,Qty=0,Flag=0),
  dict(Id=3,Tiny=255,Small=-32768,Big=-9223372036854775808,R=-2.5,F=1e-300,M=decimal.Decimal("-922337203685477.5808"),
       SM=decimal.Decimal("-214748.3648"),SDT=dt.datetime(1900,1,1,0,0),Dt=dt.datetime(1753,1,1),Dec=decimal.Decimal("-0.0001"),
       Guid=uuid.UUID(int=0),D=dt.date(9999,12,31),T=(23,59,59,"9999999"),DT2=(dt.date(1,1,1),(0,0,0,"000")),
       DTO=(dt.datetime(1,1,1,0,30,0),-300,"0000000"),V=b"",VMax=b"x",NMax="",Bin=b"",X=b"<b/>",Txt=b"multi\r\nline",Qty=-1,Flag=1),
]

def enc_all(r):
    g = r.get
    b = struct.pack("<i", r["Id"])
    b += nfix("B", g("Tiny")) + nfix("h", g("Small")) + nfix("q", g("Big")) + nfix("f", g("R")) + nfix("d", g("F"))
    b += money(g("M")) + smallmoney(g("SM")) + smalldt(g("SDT")) + datetime_(g("Dt")) + dec19(g("Dec"), 18, 4)
    b += p1(None if g("Guid") is None else g("Guid").bytes_le) + p1(date3(g("D")))
    b += p1(None if g("T") is None else time_units(g("T"), 7).to_bytes(5, "little"))
    if g("DT2") is None: b += b"\xff"
    else:
        d, t = g("DT2"); b += p1(time_units(t, 3).to_bytes(4, "little") + date3(d))
    if g("DTO") is None: b += b"\xff"
    else:
        local, off, frac = g("DTO"); utc = local - dt.timedelta(minutes=off)
        b += p1(time_units((utc.hour, utc.minute, utc.second, frac), 7).to_bytes(5, "little") + date3(utc.date()) + struct.pack("<h", off))
    b += p2(g("V"))
    vm = g("VMax"); b += p8(None) if vm is None else p8chunks(vm) if isinstance(vm, list) else p8(vm)
    b += p8(None if g("NMax") is None else g("NMax").encode("utf-16-le")) + p2(g("Bin"))
    x = g("X"); b += p8(None if x is None else x if isinstance(x, bytes) else x.encode("utf-16-le"))
    b += p4(g("Txt")) + struct.pack("<i", r["Qty"]) + struct.pack("<B", r["Flag"])  # RV not exported
    return b

def exp_all(r):
    g = r.get; N = "NULL"
    def f(k, fn): return N if g(k) is None else fn(g(k))
    def dtfmt(v): return v.strftime("%Y-%m-%d %H:%M:%S.") + "%03d" % (v.microsecond // 1000)
    def tfmt(t, sc): h, m, s, fr = t; return "%02d:%02d:%02d" % (h, m, s) + ("." + fr.ljust(sc, "0")[:sc] if sc else "")
    def d(v): return "%04d-%02d-%02d" % (v.year, v.month, v.day)
    def dto(v):
        local, off, fr = v; sign = "+" if off >= 0 else "-"
        return d(local) + " " + tfmt((local.hour, local.minute, local.second, fr), 7) + " %s%02d:%02d" % (sign, abs(off) // 60, abs(off) % 60)
    def bfmt(b): return "0x" + b.hex().upper()
    def vm(v): return (b"".join(v) if isinstance(v, list) else v).decode("cp1252")
    return [str(r["Id"]), f("Tiny", str), f("Small", str), f("Big", str), f("R", lambda v: "%.7g" % v), f("F", repr),
            f("M", lambda v: "%.4f" % v), f("SM", lambda v: "%.4f" % v), f("SDT", lambda v: v.strftime("%Y-%m-%d %H:%M:%S")),
            f("Dt", dtfmt), f("Dec", lambda v: "%.4f" % v), f("Guid", lambda v: str(v).upper()), f("D", d),
            f("T", lambda v: tfmt(v, 7)), f("DT2", lambda v: d(v[0]) + " " + tfmt(v[1], 3)), f("DTO", dto),
            f("V", lambda v: v.decode("cp1252")), f("VMax", vm), f("NMax", str), f("Bin", bfmt),
            f("X", lambda v: v.decode() if isinstance(v, bytes) else v), f("Txt", lambda v: v.decode("cp1252").replace("\r\n", "↵")),
            str(r["Qty"]), str(r["Flag"])]

WEIRD = [("Id","int",False,{}),("Note","nvarchar",True,{"Length":20}),("Qty","[dbo].[Qty]",None,{})]
rows_weird = [(1, "first", 5), (2, None, -3)]
BIG = [("Id","int",False,{}),("Name","nvarchar",False,{"Length":50}),("Created","datetime",True,{}),
       ("Amount","decimal",True,{"Precision":18,"Scale":2}),("Flag","bit",True,{})]

# ---------- model.xml ----------
def col_xml(table, c):
    name, typ, nullable, props = c
    full = "%s.[%s]" % (table, name)
    s = '<Element Type="SqlSimpleColumn" Name=%s>' % quoteattr(full)
    if nullable is False: s += '<Property Name="IsNullable" Value="False" />'
    s += '<Relationship Name="TypeSpecifier"><Entry><Element Type="SqlTypeSpecifier">'
    for k, v in props.items(): s += '<Property Name="%s" Value="%s" />' % (k, v)
    ref = '<References ExternalSource="BuiltIns" Name="[%s]" />' % typ if not typ.startswith("[") else '<References Name="%s" />' % typ
    s += '<Relationship Name="Type"><Entry>%s</Entry></Relationship></Element></Entry></Relationship></Element>' % ref
    return "<Entry>" + s + "</Entry>"

def table_xml(name, cols, computed=False):
    s = '<Element Type="SqlTable" Name=%s><Property Name="IsAnsiNullsOn" Value="True" /><Relationship Name="Columns">' % quoteattr(name)
    for i, c in enumerate(cols):
        s += col_xml(name, c)
        if computed and i == 0:
            s += ('<Entry><Element Type="SqlComputedColumn" Name=%s><Property Name="ExpressionScript"><Value><![CDATA[[Id]*2]]></Value></Property>'
                  '</Element></Entry>') % quoteattr(name + ".[Twice]")
    return s + '</Relationship></Element>'

T_ALL, T_WEIRD, T_BIG = "[dbo].[AllTypes]", "[sales].[Order]]Lines.2024]", "[dbo].[Big]"
model = ('<?xml version="1.0" encoding="utf-8"?>\n<DataSchemaModel FileFormatVersion="1.2" SchemaVersion="3.3" xmlns="%s"><Model>'
         '<Element Type="SqlDatabaseOptions"><Property Name="Collation" Value="SQL_Latin1_General_CP1_CI_AS" /></Element>'
         '<Element Type="SqlUserDefinedDataType" Name="[dbo].[Qty]"><Property Name="IsNullable" Value="False" />'
         '<Relationship Name="Type"><Entry><References ExternalSource="BuiltIns" Name="[int]" /></Entry></Relationship></Element>'
         % NS) + table_xml(T_ALL, ALL, computed=True) + table_xml(T_WEIRD, WEIRD) + table_xml(T_BIG, BIG) + "</Model></DataSchemaModel>"

os.makedirs(out + "/_rels", exist_ok=True)
open(out + "/model.xml", "w", encoding="utf-8").write(model)
files = {("dbo", "AllTypes"): "dbo.AllTypes", ("sales", "Order]Lines.2024"): "sales.Order]Lines.2024", ("dbo", "Big"): "dbo.Big"}
rels = '<?xml version="1.0" encoding="utf-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
for i, ((sch, tab), folder) in enumerate(files.items()):
    tgt = "/Data/%s/TableData-000-00000.BCP" % folder.replace("]", "%5D")
    rels += '<Relationship Type=%s Target="%s" Id="Ra%d" /><Relationship Type="schema=%s" Target="%s" Id="Rb%d" />' % (quoteattr("table=" + tab), tgt, i, sch, tgt, i)
    os.makedirs(out + "/Data/" + folder, exist_ok=True)
open(out + "/_rels/.rels", "w", encoding="utf-8").write(rels + "</Relationships>")

open(out + "/Data/dbo.AllTypes/TableData-000-00000.BCP", "wb").write(b"".join(enc_all(r) for r in rows_all))
with open(out + "/expected_alltypes.tsv", "w", encoding="utf-8") as fh:
    for r in rows_all: fh.write("\t".join(exp_all(r)) + "\n")
open(out + "/Data/sales.Order]Lines.2024/TableData-000-00000.BCP", "wb").write(
    b"".join(struct.pack("<i", i) + p2(None if n is None else n.encode("utf-16-le")) + struct.pack("<i", q) for i, n, q in rows_weird))

nbig = int(sys.argv[2]) if len(sys.argv) > 2 else 1000000
with open(out + "/Data/dbo.Big/TableData-000-00000.BCP", "wb") as fh:
    base = dt.datetime(2020, 1, 1)
    buf = []
    for i in range(1, nbig + 1):
        buf.append(struct.pack("<i", i) + p2(("name-%d" % i).encode("utf-16-le")) + datetime_(base + dt.timedelta(minutes=i))
                   + dec19(decimal.Decimal(i) / 100, 18, 2) + (b"\xff" if i % 3 == 0 else b"\x01" + bytes([i & 1])))
        if len(buf) == 50000: fh.write(b"".join(buf)); buf = []
    fh.write(b"".join(buf))
print("generated", out)
