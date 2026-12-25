#!/usr/bin/env python3
"""Excel workbooks: dates, empty sheets, and what other writers produce.

  1. Random workbooks written by openpyxl (dates, times, booleans, text,
     missing cells, both date systems) print what openpyxl reads back.
  2. Workbooks written by hand: prefixed element names, inline strings,
     cells without references, rich text with a phonetic run, escapes, a
     chart sheet, no styles, formula results, and damaged ones.

Usage: xlsx_check.py VV SCRATCH_DIR [SEED]
"""
import csv
import datetime as dt
import io
import os
import random
import subprocess
import sys
import zipfile

import openpyxl
from openpyxl.utils.datetime import CALENDAR_MAC_1904

VV, TMP = os.path.abspath(sys.argv[1]), sys.argv[2]
SEED = int(sys.argv[3]) if len(sys.argv) > 3 else 1
os.makedirs(TMP, exist_ok=True)
os.chdir(TMP)
rnd = random.Random(SEED)
bad = checks = 0


def vv(*args):
    p = subprocess.run([VV, *args], capture_output=True, timeout=120)
    return p.returncode, p.stdout.decode().replace("\r\n", "\n"), p.stderr.decode()


def check(name, got, want):
    global bad, checks
    checks += 1
    if got != want:
        bad += 1
        print(f"{name}: got {got!r}, want {want!r}"[:600])


# ── 1. against openpyxl ──
def shown(v, column):
    """The text vv prints for a cell openpyxl read, given its column's cells."""
    if v is None:
        return ""
    if isinstance(v, bool):
        return "true" if v else "false"
    if isinstance(v, dt.datetime):
        dates_only = all(c is None or c.time() == dt.time(0) for c in column)
        text = v.strftime("%Y-%m-%d") if dates_only else v.strftime("%Y-%m-%d %H:%M:%S")
        return text
    if isinstance(v, dt.time):
        return v.strftime("%H:%M:%S")
    return str(v)


DATE_FORMATS = ["yyyy-mm-dd", "dd/mm/yyyy", "mm-dd-yy", "d mmm yyyy", '[$-409]d" de "mmmm;@', "yyyy\\-mm\\-dd"]
STAMP_FORMATS = ["yyyy-mm-dd hh:mm:ss", "m/d/yy h:mm", "[$-F800]dddd, mmmm dd, yyyy h:mm AM/PM"]
NUMBER_FORMATS = ["General", "0", "0.00", "#,##0", '0.0" days"', "[Red]0;[Blue]-0", '"$"#,##0', "0%", "@", "0.00E+00",
                  '0 "h"', "_-* #,##0_-", "\\d0"]


def make_column(kind, n):
    r = rnd.random
    if kind == "date":
        f = rnd.choice(DATE_FORMATS)
        return [(dt.datetime(1905, 1, 1) + dt.timedelta(days=rnd.randrange(60000)), f) for _ in range(n)]
    if kind == "stamp":
        f = rnd.choice(STAMP_FORMATS)
        return [(dt.datetime(1905, 1, 1) + dt.timedelta(seconds=rnd.randrange(60000 * 86400) | 1), f) for _ in range(n)]
    if kind == "time":
        return [(dt.time(rnd.randrange(24), rnd.randrange(60), rnd.randrange(1, 60)), rnd.choice(["h:mm:ss", "hh:mm", "h:mm AM/PM"]))
                for _ in range(n)]
    if kind == "int":
        f = rnd.choice(NUMBER_FORMATS)
        return [(rnd.randrange(-10**6, 10**12), f) for _ in range(n)]
    if kind == "real":
        f = rnd.choice(NUMBER_FORMATS)
        return [(rnd.randrange(1, 10**6) + rnd.choice([0.25, 0.1, 0.7]), f) for _ in range(n)]
    if kind == "bool":
        return [(r() < 0.5, "General") for _ in range(n)]
    if kind == "code":
        return [("%05d" % rnd.randrange(100000), "General") for _ in range(n - 1)] + [("00007", "@")]
    words = ["alpha", "b,c", 'say "x"', "line\nbreak", "été 漢字", " space ", "_x_", "a & b < c"]
    return [("t" + rnd.choice(words) + str(rnd.randrange(99)), "General") for _ in range(n)]


for case in range(25):
    wb = openpyxl.Workbook()
    if rnd.random() < 0.4:
        wb.epoch = CALENDAR_MAC_1904
    ws = wb.active
    ws.title = "first"
    if rnd.random() < 0.3:
        ws.sheet_properties.tabColor = "FF0000"        # an empty first sheet
        ws["C3"].font = openpyxl.styles.Font(bold=True)  # a styled cell without a value
        ws = wb.create_sheet("second & last")
    n = rnd.choice([1, 5, 40, 400])
    kinds = [rnd.choice(["date", "stamp", "time", "int", "real", "bool", "code", "text"]) for _ in range(rnd.randrange(1, 8))]
    for c, kind in enumerate(kinds, 1):
        ws.cell(1, c, f"{kind}{c}")
        for r, (v, f) in enumerate(make_column(kind, n), 2):
            if len(kinds) > 1 and c > 1 and rnd.random() < 0.15 and r > 2 and r != n + 1:
                continue
            cell = ws.cell(r, c, v)
            cell.number_format = f
    name = f"case{case}.xlsx"
    wb.save(name)
    back = openpyxl.load_workbook(name, data_only=True)[ws.title]
    cols = [[cell.value for cell in col] for col in back.iter_cols()]
    want = [[str(col[0])] + [shown(v, col[1:]) for v in col[1:]] for col in cols]
    rc, out, err = vv("--csv", name)
    got = [list(c) for c in zip(*csv.reader(io.StringIO(out, newline="")))]
    checks += 1
    if rc != 0 or len(got) != len(want):
        bad += 1
        print(f"seed {SEED} {name}: rc {rc}, {len(got)} columns for {len(want)}: {err[:200]}")
        continue
    for g, w in zip(got, want):
        if g != w and not (w[0].startswith("real") and [float(x or 0) for x in g[1:]] == [float(x or 0) for x in w[1:]]):
            bad += 1
            at = next(i for i in range(max(len(g), len(w))) if g[i:i + 1] != w[i:i + 1])
            print(f"seed {SEED} {name} {w[0]} row {at}: got {g[at:at + 1]}, want {w[at:at + 1]}")
            break

# ── 2. by hand ──
NS = 'xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" ' \
     'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships"'
REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/"


def write(name, sheets, strings=None, styles=None, book_attr="", prefix="", dirs="xl/", absolute=False):
    """`sheets`: (name, sheetData XML or None for a chart sheet)."""
    p = prefix + ":" if prefix else ""
    ns = NS if not prefix else NS.replace("xmlns=", f"xmlns:{prefix}=")
    rels, tabs = "", ""
    with zipfile.ZipFile(name, "w", zipfile.ZIP_DEFLATED) as z:
        main = "application/vnd.openxmlformats-officedocument.spreadsheetml."
        parts = [("workbook.xml", "sheet.main"), ("strings.xml", "sharedStrings"), ("styles.xml", "styles")]
        parts += [(f"ws/s{i}.xml", "worksheet") for i in range(1, len(sheets) + 1)]
        z.writestr("[Content_Types].xml", '<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                   '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
                   + "".join(f'<Override PartName="/{dirs}{f}" ContentType="{main}{k}+xml"/>' for f, k in parts) + "</Types>")
        z.writestr("_rels/.rels", f'<Relationships><Relationship Id="a" Type="{REL}officeDocument" Target="{dirs}workbook.xml"/></Relationships>')
        for i, (sheet, body) in enumerate(sheets, 1):
            kind = "worksheet" if body is not None else "chartsheet"
            target = f"/{dirs}ws/s{i}.xml" if absolute else f"ws/s{i}.xml"
            rels += f'<Relationship Id="r{i}" Type="{REL}{kind}" Target="{target}"/>'
            tabs += f'<{p}sheet name="{sheet}" sheetId="{i}" r:id="r{i}"/>'
            z.writestr(f"{dirs}ws/s{i}.xml", f'<{p}worksheet {ns}><{p}sheetData>{body or ""}</{p}sheetData><{p}mergeCells/></{p}worksheet>')
        if strings is not None:
            rels += f'<Relationship Id="st" Type="{REL}sharedStrings" Target="strings.xml"/>'
            z.writestr(dirs + "strings.xml", f"<{p}sst {ns}>{strings}</{p}sst>")
        if styles is not None:
            rels += f'<Relationship Id="sy" Type="{REL}styles" Target="styles.xml"/>'
            z.writestr(dirs + "styles.xml", f"<{p}styleSheet {ns}>{styles}</{p}styleSheet>")
        z.writestr(dirs + "_rels/workbook.xml.rels", f"<Relationships>{rels}</Relationships>")
        z.writestr(dirs + "workbook.xml", f"<{p}workbook {ns}><{p}workbookPr {book_attr}/><{p}sheets>{tabs}</{p}sheets></{p}workbook>")


def tsv(name, *args):
    rc, out, err = vv("--tsv", *args, name)
    return out if rc == 0 else f"rc {rc}: {err}"


T = '<c t="inlineStr"><is><t>%s</t></is></c>'
write("inline.xlsx", [("s", "<row>" + T % "a" + T % "b" + "</row><row><c><v>1</v></c><c><v>2.5</v></c></row>")])
check("inline strings, no references, no styles", tsv("inline.xlsx"), "a\tb\n1\t2.5\n")

write("prefix.xlsx", [("s", '<x:row r="1"><x:c r="A1" t="s"><x:v>0</x:v></x:c><x:c r="C1" t="s"><x:v>1</x:v></x:c></x:row>'
                            '<x:row r="9"><x:c r="A9"><x:v>5</x:v></x:c><x:c r="C9" t="str"><x:f>A1</x:f><x:v>z</x:v></x:c></x:row>')],
      strings="<x:si><x:t>id</x:t></x:si><x:si><x:r><x:t>ri</x:t></x:r><x:r><x:t>ch</x:t></x:r><x:rPh sb='0' eb='1'><x:t>NO</x:t></x:rPh></x:si>",
      prefix="x", dirs="data/", absolute=True)
check("prefixes, rich text, gaps, another folder", tsv("prefix.xlsx"), "id\t\trich\n5\t\tz\n")

write("esc.xlsx", [("s", "<row>" + T % "a" + "</row><row>" + T % "x_x0041_y_x005F_x0042__x12" + "</row>")])
check("escapes", tsv("esc.xlsx"), "a\nxAy_x0042__x12\n")

HEAD = "<row>" + T % "v" + "</row>"
STYLES = ('<numFmts><numFmt numFmtId="170" formatCode="[h]:mm"/><numFmt numFmtId="171" formatCode="yyyy\\-mm\\-dd\\ hh:mm:ss.000"/></numFmts>'
          '<cellStyleXfs><xf numFmtId="14"/></cellStyleXfs>'
          '<cellXfs><xf numFmtId="0"/><xf numFmtId="14"/><xf numFmtId="170"/><xf numFmtId="171"/><xf numFmtId="20"/></cellXfs>')


def styled(name, cells, attr=""):
    write(name, [("s", HEAD + "".join(f'<row><c s="{s}"><v>{v}</v></c></row>' for s, v in cells))], styles=STYLES, book_attr=attr)
    return tsv(name)


check("the 1900 system", styled("e1900.xlsx", [(1, 1), (1, 59), (1, 61), (1, 45350), (1, 2958465)]),
      "v\n1900-01-01\n1900-02-28\n1900-03-01\n2024-02-28\n9999-12-31\n")
check("the 1904 system", styled("e1904.xlsx", [(1, 0), (1, 43888)], 'date1904="1"'), "v\n1904-01-01\n2024-02-28\n")
check("elapsed hours", styled("elapsed.xlsx", [(2, 1.5), (2, 0.25)]), "v\n36:00:00\n06:00:00\n")
check("milliseconds", styled("ms.xlsx", [(3, 45350.5000057870)]).split(".")[1][:3], "500")
check("no such date", styled("neg.xlsx", [(1, -5), (1, 3000000)]), "v\n-5\n3000000\n")
check("a style past the table", styled("past.xlsx", [(9, 7)]), "v\n7\n")
write("r.xlsx", [("s", HEAD + "<row><c><v>5.0999999999999996</v></c></row><row>" + T % "x" + "</row>")])
check("5.1 as Excel stores it, in a mixed column", tsv("r.xlsx"), "v\n5.1\nx\n")
write("wide.xlsx", [("s", '<row r="1"><c r="XFD1"><v>1</v></c></row>' + "<row><c><v>1</v></c></row>" * 70000)])
rc, out, err = vv("--tsv", "wide.xlsx")
check("a stray cell in the last column", (rc, "16384 columns" in err), (1, True))

ONE = HEAD + "<row><c><v>1</v></c></row>"
write("empty.xlsx", [("none", ""), ("chart", None), ("data", ONE), ("gap", '<row><c r="B2" s="1"/></row>'), ("more", ONE.replace("1<", "2<"))])
check("empty sheets and a chart sheet", tsv("empty.xlsx"), "v\n1\n")
check("the sheet after an empty one", tsv("empty.xlsx", "--tab", "more"), "v\n2\n")
check("the sheet count", "+1 more sheet" in vv("--schema", "empty.xlsx")[1], True)
write("all_empty.xlsx", [("none", "")])
rc, out, err = vv("--tsv", "all_empty.xlsx")
check("only empty sheets", (rc, out, "empty" in err), (1, "", True))

codes = "".join(f"<row>{T % i}</row>" for i in list(range(1000, 1400)) + ["007", "12345678901234567890"])
write("codes.xlsx", [("s", HEAD + codes)])
check("codes stay text", tsv("codes.xlsx").split()[-2:], ["007", "12345678901234567890"])

# A column is text when a text cell of it would not survive the conversion,
# wherever the cell is; text that would (12, 2.5, a date) does not hold it back.
def column(*cells):
    write("col.xlsx", [("s", HEAD + "".join(f"<row>{c}</row>" for c in cells))])
    rc, out, err = vv("--schema", "col.xlsx")
    return tsv("col.xlsx").split("\n")[1:-1], next((x.split()[1] for x in out.split("\n") if x.startswith("v ")), err)


N = "<c><v>%s</v></c>"
for text in ("2310009E13", "1.10", "007", "TRUE", "10:30", "0x1F", "+5", "12345678901234567", "2024-01-05T10:30:00"):
    check(f"text {text} is kept", column(T % text, T % text), ([text, text], "string"))
check("kept after 400 numbers", column(*[N % i for i in range(400)], T % "0010")[1], "string")
for text, kind in (("12", "int64"), ("-3", "int64"), ("2.5", "double"), ("2024-01-05", "date32[day]"), ("true", "bool"),
                   ("2024-01-05 10:30:00", "timestamp[s]"), ("10:30:00", "time32[s]")):
    check(f"text {text} is typed", column(T % text, T % text), ([text, text], kind))
check("numbers and a text number", column(N % "1", T % "2"), (["1", "2"], "int64"))

# A header with a line break, and two columns of one name: only the second
# holds codes.
write("header.xlsx", [("s", "<row>" + T % "a&#10;b" + T % "d" + T % "d" + "</row><row>" + T % "1" + T % "5" + T % "007" + "</row>")])
check("a line break in a header", tsv("header.xlsx"), '"a\nb"\td\td\n1\t5\t007\n')
write("only_header.xlsx", [("s", HEAD)])
check("a header alone", tsv("only_header.xlsx"), "v\n")

# Conditional formatting (<dxf>) lists number formats whose ids may be a cell's.
write("dxf.xlsx", [("s", HEAD + '<row><c s="1"><v>45350</v></c></row>')],
      styles='<numFmts><numFmt numFmtId="164" formatCode="0.0"/></numFmts><cellXfs><xf numFmtId="0"/><xf numFmtId="164"/></cellXfs>'
             '<dxfs><dxf><numFmt numFmtId="164" formatCode="yyyy-mm-dd"/></dxf></dxfs>')
check("a number format of a <dxf>", tsv("dxf.xlsx"), "v\n45350\n")

for name, body, word in (
    ("bad_string.xlsx", '<row><c t="s"><v>9</v></c></row>', "shared string"),
    ("bad_column.xlsx", '<row><c r="ZZZZZZZ1"><v>9</v></c></row>', "XFD"),
    ("bad_xml.xlsx", "<row><c><v>1</v></row>", "mismatched"),
):
    write(name, [("s", body)])
    rc, out, err = vv("--tsv", name)
    check(name, (rc, out, word in err), (1, "", True))
data = bytearray(open("codes.xlsx", "rb").read())
at = data.find(b"ws/s1.xml") + 9
data[at + 300] ^= 0x55
open("damaged.xlsx", "wb").write(data)
check("a damaged part", vv("--tsv", "damaged.xlsx")[0], 1)
open("nozip.xlsx", "wb").write(b"\xd0\xcf\x11\xe0" + bytes(600))
check("not a zip", vv("--tsv", "nozip.xlsx")[0], 1)

if bad:
    sys.exit(f"xlsx: {bad} of {checks} checks failed (seed {SEED})")
print(f"xlsx: {checks} checks passed")
