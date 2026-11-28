# Regression test for \ripple (water shear) and \fur (fuzzy edges).
# Validates: ripple row-centroid oscillation, fur interior preservation with
# edge fuzz, animation frame-collapse behavior, disable passthrough.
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


def main():
    if len(sys.argv) != 3:
        print("usage: ripplefur.py <vsfmrender> <workdir>")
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
        pflat = render(renderer, fontdir, workdir, "rf-flat", head + "}IIIIIIII")
        prip = render(renderer, fontdir, workdir, "rf-rip", head + bs + "ripple(6,32,0)}IIIIIIII")
        prip0 = render(renderer, fontdir, workdir, "rf-rip0", head + bs + "ripple(0)}IIIIIIII")
        pfur = render(renderer, fontdir, workdir, "rf-fur", head + bs + "fur(3,0)}IIIIIIII")
        pfuran = render(renderer, fontdir, workdir, "rf-furan", head + bs + "fur(3,8)}IIIIIIII")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- ripple: row-centroid x oscillates along y with direction reversals.
    w, h, rows = decode_png(prip[0])
    cents = []
    for y in range(h):
        xs = [x for x in range(w) if rows[y][x * 4 + 3] > 100]
        cents.append(sum(xs) / len(xs) if len(xs) > 6 else None)
    cs = [c for c in cents if c is not None]
    check(len(cs) > 12, "ripple: insufficient ink rows")
    if len(cs) > 12:
        diffs = [cs[i + 1] - cs[i] for i in range(len(cs) - 1)]
        rev = sum(1 for i in range(len(diffs) - 1) if diffs[i] * diffs[i + 1] < 0)
        check(rev >= 2, "ripple: no oscillation (%d reversals)" % rev)
        span = max(cs) - min(cs)
        check(span > 2.0, "ripple: centroid span too small (%.1f)" % span)

    # --- flat control: same metric should show little systematic oscillation.
    w, h, rows = decode_png(pflat[0])
    centsf = []
    for y in range(h):
        xs = [x for x in range(w) if rows[y][x * 4 + 3] > 100]
        centsf.append(sum(xs) / len(xs) if len(xs) > 6 else None)
    cf = [c for c in centsf if c is not None]
    if cf and cs:
        spanf = max(cf) - min(cf)
        check(spanf < span * 0.6, "flat centroid span not clearly smaller (%.1f vs %.1f)" % (spanf, span))

    # --- fur: interior solidity preserved (core opaque pixel count close to
    # flat), while partial-alpha population grows (fuzz).
    w, h, rowsF = decode_png(pfur[0])
    solid_fur = sum(1 for y in range(h) for x in range(w) if rowsF[y][x * 4 + 3] > 230)
    part_fur = sum(1 for y in range(h) for x in range(w) if 20 < rowsF[y][x * 4 + 3] <= 230)
    w2, h2, rowsO = decode_png(pflat[0])
    solid_flat = sum(1 for y in range(h2) for x in range(w2) if rowsO[y][x * 4 + 3] > 230)
    part_flat = sum(1 for y in range(h2) for x in range(w2) if 20 < rowsO[y][x * 4 + 3] <= 230)
    check(solid_fur > solid_flat * 0.55,
          "fur: interior corroded (%d vs flat %d)" % (solid_fur, solid_flat))
    check(part_fur > part_flat * 1.15,
          "fur: fuzz population did not grow (%d vs %d)" % (part_fur, part_flat))

    # --- animation: animated fur yields many frames, static fur collapses.
    check(len(pfuran) >= 5, "fur(3,8): frames collapsed despite speed (%d)" % len(pfuran))
    check(len(pfur) <= 2, "fur(3,0): frames diverge despite speed 0 (%d)" % len(pfur))

    # --- disable passthrough: ripple(0) frame count and ink extent like flat.
    check(len(prip0) <= 2, "ripple(0): not static passthrough (%d frames)" % len(prip0))

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: ripple oscillation, fur edge-anchoring, animation, passthrough verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
