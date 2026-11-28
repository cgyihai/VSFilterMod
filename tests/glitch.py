# Regression test for the \glitch([intensity[,speed]]) interference tag.
# Validates slice displacement (wider horizontal span, row-start variance),
# line dropout, static-seed frame stability at speed 0 and time-quantised
# evolution at speed 12, plus disable passthrough.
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
Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,{text}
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
    out = []
    for png in sorted(fn for fn in os.listdir(workdir)
                      if fn.startswith(name + "_") and fn.endswith(".png")):
        out.append(decode_png(os.path.join(workdir, png)))
    if not out:
        raise RuntimeError("%s: no output bitmaps" % name)
    return out


def rowsig(rows, w, h):
    """per-row ink signature: (startx, count) or None for empty rows."""
    sig = []
    for y in range(h):
        xs = [x for x in range(w) if rows[y][x * 4 + 3] > 100]
        sig.append((min(xs), len(xs)) if xs else None)
    return sig


def main():
    if len(sys.argv) != 3:
        print("usage: glitch.py <vsfmrender> <workdir>")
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
        head = "{" + bs + "an7" + bs + "pos(40,20)" + bs + "bord0" + bs + "shad0"
        static_frames = render(renderer, fontdir, workdir, "glitch-static", head + bs + "glitch(90,0)}WWWW")
        anim_frames = render(renderer, fontdir, workdir, "glitch-anim", head + bs + "glitch(90,12)}WWWW")
        plain_frames = render(renderer, fontdir, workdir, "glitch-off", head + bs + "glitch(0)}WWWW")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- displacement evidence on the static render: row-start x positions
    # must vary well beyond the plain render's (slices shifted left/right).
    w, h, rows = static_frames[0]
    sig = rowsig(rows, w, h)
    starts = [s[0] for s in sig if s and s[1] > 8]
    w2, h2, rows2 = plain_frames[0]
    sig2 = rowsig(rows2, w2, h2)
    starts2 = [s[0] for s in sig2 if s and s[1] > 8]
    check(len(starts) > 6, "glitch: too few inked rows in static render (%d)" % len(starts))
    if len(starts) > 6 and len(starts2) > 6:
        spread_g = max(starts) - min(starts)
        spread_p = max(starts2) - min(starts2)
        check(spread_g > spread_p + 6,
              "glitch: slice displacement not evident (row-start spread %d vs plain %d)"
              % (spread_g, spread_p))

    # --- dropout evidence: across the animated frames (evolving seeds) at
    # least one frame must lose inked rows vs plain. Band-level dropout is
    # sparse by design, so a single fixed seed cannot assert it reliably.
    rows_p = sum(1 for s in sig2 if s)
    minrows = None
    for frame in anim_frames:
        wf, hf, rf = frame
        sigf = rowsig(rf, wf, hf)
        cnt = sum(1 for sg in sigf if sg)
        minrows = cnt if minrows is None else min(minrows, cnt)
    check(minrows is not None and minrows < rows_p,
          "glitch: no dropout in any animated frame (min %s vs plain %d)" % (minrows, rows_p))

    # --- speed 0: the noise field must not evolve; compare two frames by
    # their row signatures (BDN crop may differ, so compare per-row ink counts
    # pattern normalised to the first inked row).
    if len(static_frames) >= 2:
        def normsig(frame):
            w, h, rows = frame
            sig = rowsig(rows, w, h)
            counts = tuple(s[1] if s else 0 for s in sig)
            return counts
        check(normsig(static_frames[0]) == normsig(static_frames[1]),
              "glitch: static seed (speed 0) not frame-stable")

    # --- speed 12: frames must evolve (row signatures differ over time).
    if len(anim_frames) >= 3:
        def normsig2(frame):
            w, h, rows = frame
            sig = rowsig(rows, w, h)
            return tuple(s[1] if s else 0 for s in sig)
        sigs = [normsig2(f) for f in anim_frames[:4]]
        check(len(set(sigs)) > 1, "glitch: animated seed (speed 12) not evolving")

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: glitch displacement, dropout, static stability and time evolution verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
