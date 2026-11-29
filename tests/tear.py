# Regression test for \tear, \dissolve, \assemble.
# Validates: tear opens a central gap column band, dissolve removes blocks
# in noise order proportional to amount, assemble scatters shards beyond
# the assembled extent, disable/zero passthrough.
import os
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

SCRIPT_TEMPLATE = """[Script Info]
ScriptType: v4.00+
PlayResX: 320
PlayResY: 200
WrapStyle: 0
ScaledBorderAndShadow: yes

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Caladea,40,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{text}
"""


def decode_png(path):
    data = open(path, "rb").read()
    pos = 8
    idat = b""
    w = h = 0
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        if typ == b"IHDR":
            w, h = struct.unpack(">II", data[pos + 8:pos + 16])
        elif typ == b"IDAT":
            idat += data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
    raw = zlib.decompress(idat)
    stride = w * 4 + 1
    rows = []
    prev = bytearray(w * 4)
    for y in range(h):
        ft = raw[y * stride]
        line = bytearray(raw[y * stride + 1:(y + 1) * stride])
        if ft == 1:
            for i in range(4, len(line)):
                line[i] = (line[i] + line[i - 4]) & 0xff
        elif ft == 2:
            for i in range(len(line)):
                line[i] = (line[i] + prev[i]) & 0xff
        elif ft == 3:
            for i in range(len(line)):
                a = line[i - 4] if i >= 4 else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xff
        elif ft == 4:
            for i in range(len(line)):
                a = line[i - 4] if i >= 4 else 0
                b = prev[i]
                c = prev[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xff
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def render(renderer, fontdir, workdir, name, text):
    ass_path = os.path.join(workdir, name + ".ass")
    xml_path = os.path.join(workdir, name + ".xml")
    with open(ass_path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(SCRIPT_TEMPLATE.replace("{text}", text))
    for fn in os.listdir(workdir):
        if fn.startswith(name + "_") and fn.endswith(".png"):
            os.unlink(os.path.join(workdir, fn))
    proc = subprocess.run(
        [renderer, "--quiet", "--size", "320x200", "--fps", "25",
         "--fontdir", fontdir, ass_path, xml_path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        raise RuntimeError("%s: renderer failed: %s" %
                           (name, proc.stderr.decode("utf-8", "replace")))
    pngs = sorted(os.path.join(workdir, fn) for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return pngs


def inkcount(rows, w, h):
    return sum(1 for y in range(h) for x in range(w) if rows[y][x * 4 + 3] > 100)


def main():
    if len(sys.argv) != 3:
        print("usage: tear.py <vsfmrender> <workdir>")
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

    head = "{" + bs + "an7" + bs + "pos(160,100)" + bs + "bord0" + bs + "shad0"
    try:
        pflat = render(renderer, fontdir, workdir, "tr-flat", head + "}ABCDEFGH")
        ptear = render(renderer, fontdir, workdir, "tr-tear", head + bs + "tear(30)}ABCDEFGH")
        ptear0 = render(renderer, fontdir, workdir, "tr-tear0", head + bs + "tear(0)}ABCDEFGH")
        pd25 = render(renderer, fontdir, workdir, "tr-d25", head + bs + "dissolve(25)}ABCDEFGH")
        pd75 = render(renderer, fontdir, workdir, "tr-d75", head + bs + "dissolve(75)}ABCDEFGH")
        pasm = render(renderer, fontdir, workdir, "tr-asm", head + bs + "assemble(60)}ABCDEFGH")
        pasm0 = render(renderer, fontdir, workdir, "tr-asm0", head + bs + "assemble(0)}ABCDEFGH")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- tear: central gap — a vertical band near the canvas middle with
    # much less ink per column than the pieces; plus total ink preserved
    # (tear does not destroy pixels, only moves them).
    w, h, rows = decode_png(ptear[0])
    w2, h2, rowsf = decode_png(pflat[0])
    ink_t = inkcount(rows, w, h)
    ink_f = inkcount(rowsf, w2, h2)
    check(ink_t > ink_f * 0.75, "tear: ink lost (%.0f vs %.0f)" % (ink_t, ink_f))
    colink = [sum(1 for y in range(h) if rows[y][x * 4 + 3] > 100) for x in range(w)]
    if w > 30:
        midband = sum(colink[w // 2 - 3: w // 2 + 3])
        sideband = sum(colink[3:9]) + sum(colink[w - 9: w - 3])
        check(midband < sideband, "tear: no central gap (mid %d vs sides %d)" % (midband, sideband))

    # --- tear(0): closed — ink count close to flat.
    w3, h3, rows0 = decode_png(ptear0[0])
    ink_0 = inkcount(rows0, w3, h3)
    check(ink_0 > ink_f * 0.9, "tear(0): not closed (%.0f vs %.0f)" % (ink_0, ink_f))

    # --- dissolve: ink monotonic in amount.
    w, h, rows25 = decode_png(pd25[0])
    w, h, rows75 = decode_png(pd75[0])
    i25 = inkcount(rows25, w, h)
    i75 = inkcount(rows75, w, h)
    check(i25 > i75 * 1.4, "dissolve: not monotonic (25%%=%d vs 75%%=%d)" % (i25, i75))
    check(i75 < ink_f * 0.55, "dissolve(75): too much ink left (%d vs %.0f)" % (i75, ink_f))
    check(i25 < ink_f * 0.97, "dissolve(25): no blocks missing (%d vs %.0f)" % (i25, ink_f))

    # --- assemble(60): ink spread wider than flat (scattered beyond extent),
    # assemble(0): gathered — extent like flat.
    w, h, rowsA = decode_png(pasm[0])
    w4, h4, rowsA0 = decode_png(pasm0[0])
    xs_a = [x for x in range(w) for y in range(h) if rowsA[y][x * 4 + 3] > 100]
    ys_a = [y for x in range(w) for y in range(h) if rowsA[y][x * 4 + 3] > 100]
    xs_f = [x for x in range(w2) for y in range(h2) if rowsf[y][x * 4 + 3] > 100]
    check(xs_a and ys_a, "assemble: no ink")
    if xs_a and ys_a:
        spread = (max(xs_a) - min(xs_a)) + (max(ys_a) - min(ys_a))
        flatspread = (max(xs_f) - min(xs_f)) + h2
        check(spread > flatspread * 1.05,
              "assemble: no scatter spread (%d vs %d)" % (spread, flatspread))
    ink_a0 = inkcount(rowsA0, w4, h4)
    check(ink_a0 > ink_f * 0.9, "assemble(0): not gathered (%.0f vs %.0f)" % (ink_a0, ink_f))

    # --- multi-seam tear: count=3 cuts the event into four pieces with
    # three gap bands. count=1 reproduces the single-seam behaviour.
    try:
        ptear3 = render(renderer, fontdir, workdir, "tr-tear3", head + bs + "tear(30,0,3)}ABCDEFGH")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1
    w, h, rows3 = decode_png(ptear3[0])
    colink3 = [sum(1 for y in range(h) if rows3[y][x * 4 + 3] > 100) for x in range(w)]
    # count vertical gap columns (columns with zero ink surrounded by inked columns)
    gaps = 0
    inkgap = 0
    x = 2
    while x < w - 2:
        if colink3[x] == 0 and colink3[x - 1] == 0:
            x += 1
            continue
        if colink3[x] == 0 and (colink3[x - 1] > 0 or colink3[x - 2] > 0):
            gaps += 1
            while x < w - 2 and colink3[x] == 0:
                x += 1
        else:
            x += 1
    check(gaps >= 2, "tear(3): expected multiple gap bands, found %d" % gaps)

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: tear gap, dissolve monotonicity, assemble scatter verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
