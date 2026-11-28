# Regression test for \hue(deg) and \posterize(levels) colour transforms.
# Renders single-event scripts through vsfmrender BDN output and inspects the
# dominant pixel colours of the cropped event bitmaps.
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
Style: Default,Caladea,60,&H000000FF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{text}
"""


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
        raise RuntimeError("%s: no output bitmaps (event invisible)" % name)
    return decode_png(os.path.join(workdir, pngs[0]))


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
    pixels = []
    for y in range(h):
        for x in range(w):
            o = x * 4
            if rows[y][o + 3] > 200:
                pixels.append((rows[y][o], rows[y][o + 1], rows[y][o + 2]))
    return pixels


def dominant(pixels):
    cnt = {}
    for p in pixels:
        cnt[p] = cnt.get(p, 0) + 1
    return sorted(cnt.items(), key=lambda kv: -kv[1])


def main():
    if len(sys.argv) != 3:
        print("usage: hueposterize.py <vsfmrender> <workdir>")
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
        plain = render(renderer, fontdir, workdir, "hp-plain", head + "}WW")
        hue120 = render(renderer, fontdir, workdir, "hp-hue120", head + bs + "hue(120)}WW")
        hue360 = render(renderer, fontdir, workdir, "hp-hue360", head + bs + "hue(360)}WW")
        gray = "{" + bs + "an7" + bs + "pos(30,30)" + bs + "bord0" + bs + "shad0" + bs + "1c&H646464&"
        post2 = render(renderer, fontdir, workdir, "hp-post2", gray + bs + "posterize(2)}WW")
        nopost = render(renderer, fontdir, workdir, "hp-nopost", gray + "}WW")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # plain red text: dominant channel is red and strong
    top = dominant(plain)
    check(len(top) > 0 and top[0][0][0] > 200 and top[0][0][1] < 40 and top[0][0][2] < 40,
          "plain: expected strong red, got %s" % (top[0] if top else "none",))

    # hue(120) rotates red into the green sector: green dominates clearly
    top = dominant(hue120)
    check(len(top) > 0 and top[0][0][1] > 3 * max(top[0][0][0], 1) and top[0][0][1] > 3 * max(top[0][0][2], 1),
          "hue120: expected green-dominant rotation, got %s" % (top[0] if top else "none",))

    # hue(360) is a full turn: must be (near-)identical to plain red
    top = dominant(hue360)
    check(len(top) > 0 and top[0][0][0] > 200 and top[0][0][1] < 40 and top[0][0][2] < 40,
          "hue360: expected red again, got %s" % (top[0] if top else "none",))

    # posterize(2) on flat grey 100: q = 100*2/256 = 0, so every channel
    # quantises to 0 (black); the unposterised control stays grey 100.
    top = dominant(post2)
    check(len(top) > 0 and max(top[0][0]) <= 2,
          "posterize: expected black-ish quantised grey, got %s" % (top[0] if top else "none",))
    top = dominant(nopost)
    check(len(top) > 0 and abs(top[0][0][0] - 100) < 8 and abs(top[0][0][1] - 100) < 8,
          "posterize control: expected grey 100, got %s" % (top[0] if top else "none",))

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: hue rotation direction/identity and posterize quantisation verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
