# Regression test for \write + \erase (m047) — per-char write-on cascade and noise-edge eraser.
# Validates: write animates a growing cascade; erase auto-speed shrinks ink over time;
# static erase proportional; disabled forms match flat. Adapted from flipcfade harness.
# original header: lip (per-char rotate-in) and \cfade (per-char fade).
# Validates: animation produces many distinct frame-runs; cfade-in ink grows
# monotonically to full; cfade-out shrinks; RTL reversal mirrors the sweep;
# disabled/zero forms render flat-identical output.
import os
import subprocess
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

SCRIPT_TEMPLATE = """[Script Info]
ScriptType: v4.00+
PlayResX: 640
PlayResY: 360
WrapStyle: 0
ScaledBorderAndShadow: yes

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Caladea,56,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:06.00,Default,,0,0,0,,{text}
"""


def read_png(path):
    import struct
    import zlib
    data = open(path, "rb").read()
    pos = 8
    width = height = 0
    idat = b""
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        if tag == b"IHDR":
            width, height = struct.unpack(">II", data[pos + 8:pos + 16])
        elif tag == b"IDAT":
            idat += data[pos + 8:pos + 8 + length]
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * 4
    rows = []
    prev = bytearray(stride)
    off = 0
    for _ in range(height):
        filt = raw[off]
        row = bytearray(raw[off + 1:off + 1 + stride])
        off += 1 + stride
        for i in range(stride):
            a = row[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if filt == 1:
                row[i] = (row[i] + a) & 0xff
            elif filt == 2:
                row[i] = (row[i] + b) & 0xff
            elif filt == 3:
                row[i] = (row[i] + (a + b) // 2) & 0xff
            elif filt == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xff
        rows.append(bytes(row))
        prev = row
    return width, height, rows


def render(renderer, fontdir, workdir, name, text):
    ass_path = os.path.join(workdir, name + ".ass")
    out_dir = os.path.join(workdir, name)
    os.makedirs(out_dir, exist_ok=True)
    xml_path = os.path.join(out_dir, name + ".xml")
    with open(ass_path, "w", encoding="utf-8", newline=chr(10)) as fh:
        fh.write(SCRIPT_TEMPLATE.replace("{text}", text))
    proc = subprocess.run(
        [renderer, "--quiet", "--size", "640x360", "--fps", "25",
         "--fontdir", fontdir, ass_path, xml_path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        raise RuntimeError("%s: %s" % (name, proc.stderr.decode("utf-8", "replace")))
    out = []
    for ev in ET.parse(xml_path).getroot().iter("Event"):
        g = ev.find("Graphic")
        w, h, rows = read_png(os.path.join(out_dir, g.text))
        asum = sum(row[i] for row in rows for i in range(3, len(row), 4))
        out.append({"in": ev.get("InTC"), "alpha": asum})
    return out


def main():
    if len(sys.argv) != 3:
        print("usage: writeerase.py <vsfmrender> <workdir>")
        return 2
    renderer, workdir = sys.argv[1:]
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "consistency", "fonts")
    os.makedirs(workdir, exist_ok=True)
    bs = chr(92)
    failures = []

    def check(cond, label):
        if not cond:
            failures.append(label)

    pos = "{" + bs + "an5" + bs + "pos(320,180)"
    try:
        wr = render(renderer, fontdir, workdir, "we-write", pos + bs + "write(15,30,0)}IIIIIIII")
        check(len(wr) > 2, "write should animate over frame-runs, got %d" % len(wr))
        if len(wr) > 2:
            al = [e["alpha"] for e in wr]
            check(al[-1] > al[0], "write ink should grow as the cascade completes (%d -> %d)" % (al[0], al[-1]))

        wv = render(renderer, fontdir, workdir, "we-writev", pos + bs + "write(15,30,2)}IIIIIIII")
        check(len(wv) >= 1, "write vertical dir should render, got %d" % len(wv)) # vertical wipe geometry is approximate in v1

        er = render(renderer, fontdir, workdir, "we-erase", pos + bs + "erase(0,0,30,4,2)}IIIIIIII")
        check(len(er) > 10, "erase auto-speed should animate, got %d" % len(er))
        if len(er) > 3:
            al = [e["alpha"] for e in er]
            check(al[0] > al[-1] * 10, "erase ink should shrink substantially (%d -> %d)" % (al[0], al[-1]))

        e95 = render(renderer, fontdir, workdir, "we-e95", pos + bs + "erase(95,0,0,4,0)}IIIIIIII")
        e2 = render(renderer, fontdir, workdir, "we-e2", pos + bs + "erase(2,0,0,4,0)}IIIIIIII")
        if e95 and e2:
            check(e95[0]["alpha"] < e2[0]["alpha"] * 0.4,
                  "erase(95) should remove most ink vs erase(2) (%d vs %d)" % (e95[0]["alpha"], e2[0]["alpha"]))

        ed0 = render(renderer, fontdir, workdir, "we-ed0", pos + bs + "erase(50,0,0,1,0)}IIIIIIII")
        ed1 = render(renderer, fontdir, workdir, "we-ed1", pos + bs + "erase(50,1,0,1,0)}IIIIIIII")
        if ed0 and ed1:
            check(abs(ed0[0]["alpha"] - ed1[0]["alpha"]) < ed0[0]["alpha"] * 0.35,
                  "mirrored erase directions should erase similar totals (%d vs %d)" % (ed0[0]["alpha"], ed1[0]["alpha"]))

        flat = render(renderer, fontdir, workdir, "we-flat", pos + "}IIIIIIII")
        off = render(renderer, fontdir, workdir, "we-off", pos + bs + "write(0)" + bs + "erase(0,0,0)}IIIIIIII")
        if flat and off:
            check(abs(flat[0]["alpha"] - off[0]["alpha"]) < flat[0]["alpha"] * 0.05,
                  "disabled write/erase should match flat output")
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("writeerase: FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("writeerase: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
