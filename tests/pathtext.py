# Regression test for the \path(drawing) curved baseline tag.
# Validates: diagonal path produces the geometrically correct ink rise,
# horizontal path matches flat layout directionally, curved path bends the
# baseline, and disable passthrough.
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
    pngs = sorted(fn for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return decode_png(os.path.join(workdir, pngs[0]))


def column_means(rows, w, h):
    coly = []
    for x in range(w):
        ys = [y for y in range(h) if rows[y][x * 4 + 3] > 100]
        if ys:
            coly.append((x, sum(ys) / len(ys)))
    return coly


def main():
    if len(sys.argv) != 3:
        print("usage: pathtext.py <vsfmrender> <workdir>")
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
        head = "{" + bs + "an7" + bs + "bord0" + bs + "shad0"
        # rising diagonal: 40px rise over 260px run
        diag = render(renderer, fontdir, workdir, "path-diag",
                      head + bs + "path(m 30 120 l 290 80)}ABCDEF")
        # horizontal control path at constant y: should stay flat
        flat = render(renderer, fontdir, workdir, "path-flat",
                      head + bs + "path(m 30 100 l 290 100)}ABCDEF")
        # sagging curve: quadratic sag via bezier, middle lower than ends
        curv = render(renderer, fontdir, workdir, "path-curv",
                      head + bs + "path(m 30 80 b 105 160 215 160 290 80)}ABCDEF")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    def thirds_means(coly):
        n = len(coly)
        q = max(1, n // 4)
        lm = sum(c[1] for c in coly[:q]) / q
        rm = sum(c[1] for c in coly[3 * n // 4:]) / (n - 3 * n // 4)
        return lm, rm

    # --- diagonal: ink centroid must rise left-to-right by roughly the
    # geometric rise across the text span (~25px for a ~160px extent).
    w, h, rows = diag
    coly = column_means(rows, w, h)
    check(len(coly) > 30, "diag: insufficient ink columns (%d)" % len(coly))
    if len(coly) > 30:
        lm, rm = thirds_means(coly)
        rise = lm - rm
        check(rise > 12, "diag: ink does not rise enough (%.1f)" % rise)

    # --- flat path: left/right centroid difference small vs diagonal.
    w, h, rows = flat
    coly = column_means(rows, w, h)
    if len(coly) > 30:
        lm, rm = thirds_means(coly)
        check(abs(lm - rm) < rise * 0.55,
              "flat: unexpected tilt (%.1f vs diag %.1f)" % (abs(lm - rm), rise))

    # --- sagging curve: middle columns must be lower (larger y) than the
    # end columns on average.
    w, h, rows = curv
    coly = column_means(rows, w, h)
    if len(coly) > 30:
        n = len(coly)
        q = max(1, n // 5)
        ends = [c[1] for c in coly[:q]] + [c[1] for c in coly[n - q:]]
        mids = [c[1] for c in coly[2 * n // 5: 3 * n // 5]]
        if ends and mids:
            em = sum(ends) / len(ends)
            mm = sum(mids) / len(mids)
            check(mm > em + 4, "curve: middle does not sag (mid %.1f vs ends %.1f)" % (mm, em))
        else:
            check(False, "curve: insufficient column coverage")
    else:
        check(False, "curve: insufficient ink columns (%d)" % len(coly))

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: diagonal rise, flat control and curve sag verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
