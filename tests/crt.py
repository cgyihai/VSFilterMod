# Regression test for the \crt([mask[,scanline]]) CRT emulation tag.
# Validates the aperture-grille channel triplet phase pattern and scanline
# darkening on white text through vsfmrender BDN output.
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
Style: Default,Caladea,60,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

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
    pngs = sorted(fn for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return decode_png(os.path.join(workdir, pngs[0]))


def main():
    if len(sys.argv) != 3:
        print("usage: crt.py <vsfmrender> <workdir>")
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

    try:
        head = "{" + bs + "an7" + bs + "pos(30,30)" + bs + "bord0" + bs + "shad0"
        grille = render(renderer, fontdir, workdir, "crt-grille", head + bs + "crt(60,0)}WWWW")
        scan = render(renderer, fontdir, workdir, "crt-scan", head + bs + "crt(0,80)}WWWW")
        plain = render(renderer, fontdir, workdir, "crt-plain", head + "}WWWW")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- aperture grille on white text: inside a thick stroke row the kept
    # channel must follow the x%3 triplet (0->blue,1->green,2->red) at nearly
    # full strength while the other two are attenuated.
    w, h, rows = grille
    best_y, best_n = 0, 0
    for y in range(h):
        n = sum(1 for x in range(w) if rows[y][x * 4 + 3] > 200)
        if n > best_n:
            best_n, best_y = n, y
    # BDN output is cropped per-event, so the PNG-space phase is shifted by an
    # unknown offset: verify the rotational structure instead of the absolute
    # channel mapping. Group stroke pixels by x%3, find the dominant channel of
    # each group, and require the three groups to rotate through R/G/B with the
    # kept channel near full strength and the others attenuated.
    groups = {0: [], 1: [], 2: []}
    for x in range(w):
        o = x * 4
        if rows[best_y][o + 3] > 200:
            groups[x % 3].append((rows[best_y][o], rows[best_y][o + 1], rows[best_y][o + 2]))
    doms = {}
    grp_ok = 0
    for xm3, pix in groups.items():
        if len(pix) < 2:
            continue
        tally = [0, 0, 0]
        strong = 0
        for r, g, b in pix:
            v = (r, g, b)
            dom = v.index(max(v))
            tally[dom] += 1
            if max(v) > 200 and min(v) < max(v) * 0.75:
                strong += 1
        doms[xm3] = tally.index(max(tally))
        if max(tally) >= len(pix) * 0.9 and strong >= len(pix) * 0.9:
            grp_ok += 1
    check(len(doms) == 3 and len(set(doms.values())) == 3 and grp_ok == 3,
          "grille: channel rotation structure broken (doms=%s consistent_groups=%d)"
          % (doms, grp_ok))

    # --- scanline-only: rows with ty%3==2 must be darker than other rows.
    w, h, rows = scan
    rowmeans = {}
    for y in range(h):
        vals = []
        for x in range(w):
            o = x * 4
            if rows[y][o + 3] > 200:
                vals.append(rows[y][o] + rows[y][o + 1] + rows[y][o + 2])
        if len(vals) > 4:
            rowmeans[y] = sum(vals) / len(vals)
    # phase-independent: group rows by y%3, the darkest residue class must be
    # significantly darker than the other two classes.
    byres = {0: [], 1: [], 2: []}
    for y, m in rowmeans.items():
        byres[y % 3].append(m)
    resmean = {k: (sum(v) / len(v)) for k, v in byres.items() if v}
    if len(resmean) == 3:
        darkest = min(resmean, key=lambda k: resmean[k])
        others = [resmean[k] for k in resmean if k != darkest]
        bmean = sum(others) / len(others)
        check(resmean[darkest] < bmean * 0.85,
              "scanline: dark rows not dark enough (%.0f vs %.0f)" % (resmean[darkest], bmean))
    else:
        check(False, "scanline: insufficient row coverage for comparison")

    # --- control: plain white stays full white inside strokes
    w, h, rows = plain
    best_val = 0
    for y in range(h):
        for x in range(w):
            o = x * 4
            if rows[y][o + 3] > 200:
                best_val = max(best_val, min(rows[y][o], rows[y][o + 1], rows[y][o + 2]))
    check(best_val > 200, "plain: expected strong white interior, got %d" % best_val)

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: CRT aperture grille phase pattern, scanline darkening and passthrough verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
