# VSFilterMod — cross-platform

[![CI](https://github.com/cgyihai/VSFilterMod/actions/workflows/ci.yml/badge.svg)](https://github.com/cgyihai/VSFilterMod/actions/workflows/ci.yml)
[![License: GPL v2+](https://img.shields.io/badge/license-GPL--2.0--or--later-blue.svg)](LICENSE)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20macOS-lightgrey.svg)

**English** | [简体中文](README.zh-CN.md) | [日本語](README.ja.md) | [한국어](README.ko.md)

📖 **[Effect Tag Usage Guide](USAGE.md)** | [特效标签使用文档](USAGE.zh-CN.md)

A port of the VSFilterMod subtitle renderer to **Windows, Linux and macOS**.
It ships as one library that is a **CSRI** plugin for Aegisub, an
**AviSynth+** plugin (`TextSubMod` / `MaskSubMod`) and a **VapourSynth**
plugin (`vsfm.TextSubMod`), plus `vsfmrender`, a command line tool that
renders subtitles to **BDN+XML** for Blu-ray authoring.

The ASS parser and the rasterizer are VSFilterMod's own, so the whole mod tag
set renders as it always did: `\pngimg` picture backgrounds, `\glow` text glow, gradients,
moveable vector clips, `\rnd` jitter, distort, `\frs` symbol rotation,
Z-coordinates and vertical spacing.

## Contents

- [Features](#features)
- [Downloads](#downloads)
- [Usage](#usage)
- [Building](#building)
- [Fidelity to upstream](#fidelity-to-upstream)
- [How this differs from upstream](#how-this-differs-from-upstream)
- [Known issues](#known-issues)
- [Credits and licence](#credits-and-licence)

## Features

- **One renderer on three platforms.** Glyphs come from FreeType everywhere,
  so Windows, Linux and macOS render the same script the same way.
- **Upstream look, measured.** Where VSFilterMod's layout depends on GDI —
  cell-height font sizes, synthetic bold and italic, `\frs`, `@` vertical
  fonts, glyph fallback — the engine reproduces GDI's behaviour, worked out by
  probing GDI directly and checked pixel by pixel against upstream.
- **Aegisub plugin** (CSRI) for live preview.
- **AviSynth+ plugin** with upstream's `TextSubMod` / `MaskSubMod`
  signatures, so existing scripts and avs2bdnxml keep working.
- **VapourSynth plugin** (API 4) with upstream's `vsfm.TextSubMod`
  signature: 8-bit output as upstream's, 9–16-bit YUV and RGB blended at
  full precision, also 4:2:2 and Gray.
- **BDN+XML output** through `vsfmrender`, byte-identical to what avs2bdnxml
  produces from this plugin's `MaskSubMod`.
- **Embedded fonts** (`[Fonts]` attachments) work, through CSRI too.
- **Machine-independent output**: DPI and code pages are fixed, not read from
  the host.

## Downloads

Every push is built by GitHub Actions on all platforms. Tagged versions are
published on the [Releases](https://github.com/cgyihai/VSFilterMod/releases) page; builds
of any commit are under the run's *Artifacts* on the
[Actions](https://github.com/cgyihai/VSFilterMod/actions) page.

| Platform | Archive | Contents |
| --- | --- | --- |
| Windows x86_64 | `vsfiltermod-windows-x86_64-msvc` | `vsfiltermod.dll`, `vsfmrender.exe` |
| Windows x86 (32-bit) | `vsfiltermod-windows-x86-msvc` | `vsfiltermod.dll`, `vsfmrender.exe` — for 32-bit Aegisub, AviSynth+ and avs2bdnxml |
| Windows ARM64 | `vsfiltermod-windows-arm64-msvc` | `vsfiltermod.dll`, `vsfmrender.exe` |
| Linux x86_64 | `vsfiltermod-linux-x86_64` | `vsfiltermod.so`, `vsfmrender` |
| Linux aarch64 | `vsfiltermod-linux-aarch64` | `vsfiltermod.so`, `vsfmrender` |
| macOS universal | `vsfiltermod-macos-universal` | `vsfiltermod.dylib`, `vsfmrender` — Apple Silicon and Intel in one |
| macOS Apple Silicon | `vsfiltermod-macos-arm64` | `vsfiltermod.dylib`, `vsfmrender` |
| macOS Intel | `vsfiltermod-macos-x86_64` | `vsfiltermod.dylib`, `vsfmrender` |

Every build has FreeType and libpng linked in, all at the same pinned version,
so they render identically. The Windows builds need no extra DLLs. The macOS
builds need nothing outside macOS and run on macOS 11 or later (Apple
Silicon) and 10.15 or later (Intel). The Linux builds need only fontconfig and
zlib, which every desktop distribution has, and run on glibc 2.35 or later
(Ubuntu 22.04, Debian 12, Fedora 36 and newer). Each release has a
`SHA256SUMS` file.

## Usage

### Aegisub

**Windows:** put `vsfiltermod.dll` in the `csri` folder next to
`aegisub.exe`, restart Aegisub, and choose **CSRI/vsfiltermod_textsub** under
*Preferences → Advanced → Video → Subtitle renderer*.

**Linux / macOS:** stock Aegisub does not load CSRI plugins on these
platforms. Apply [`docs/aegisub-csri-posix.patch`](docs/aegisub-csri-posix.patch)
to Aegisub and rebuild it, then:

```bash
mkdir -p ~/.csri
cp vsfiltermod.so ~/.csri/          # vsfiltermod.dylib on macOS
chmod +x ~/.csri/vsfiltermod.so     # the loader skips files without +x
```

See [BUILD.md](BUILD.md#installing-into-aegisub) for details.

### AviSynth+ and avs2bdnxml

The same library is an AviSynth+ plugin:

```avs
LoadPlugin("vsfiltermod.dll")
MaskSubMod("subtitle.ass", 1920, 1080, 23.976, 3000)   # RGBA, for avs2bdnxml
# or, over a clip:
# TextSubMod("subtitle.ass")
```

Any avs2bdnxml that loads scripts through AviSynth+ can use it: take the
32-bit (`windows-x86`) build for a 32-bit avs2bdnxml or AviSynth+, the
64-bit one otherwise.

### VapourSynth

The same library is a VapourSynth plugin (API 4, VapourSynth R55 or later),
with the namespace and arguments of upstream's:

```python
import vapoursynth as vs
core = vs.core
core.std.LoadPlugin("vsfiltermod.dll")      # unless it is in the plugin folder
clip = core.vsfm.TextSubMod(clip, "subtitle.ass")
# TextSubMod(clip, file, charset=1, fps=..., vfr="timecodes.txt")
```

Clips may be YUV 4:2:0 or 4:2:2, Gray or RGB, 8 to 16 bits per sample.
YUV420P8 and RGB24 come out exactly as from upstream's filter. Upstream drew
10- and 16-bit clips as two 8-bit halves; here every depth is blended at its
own precision, so `accurate=` is accepted but no longer needed. For 4:4:4,
convert to RGB.

### vsfmrender

Renders a script straight to BDN+XML, without AviSynth:

```bash
vsfmrender --size 1920x1080 --fps 23.976 input.ass output.xml
```

| Option | Meaning |
| --- | --- |
| `-s, --size WxH` | Frame size (default `1920x1080`) |
| `-f, --fps RATE` | `23.976`, `24`, `25`, `29.97`, `50`, `59.94`, or an exact rational |
| `-l, --lang CODE` | ISO 639-2 language code (default `und`) |
| `-t, --title TEXT` | Title recorded in the index |
| `--first N` / `--last N` | Frame range to export |
| `--no-crop` | Full-frame images (avs2bdnxml `-a0`) |
| `--fontdir DIR` | Use the fonts in `DIR` (recursively) ahead of installed ones; repeatable |
| `--font-report` | List what every font the script uses resolved to |
| `--strict-fonts` | Exit with status 3 if any font had to be substituted |
| `-q, --quiet` | No progress output |

### Editor integration (tag metadata)

Subtitle editors can discover this renderer's extension tags (`\glow`,
`\imgscale`, `\matte`, ...) without a synchronous editor release, through
two equivalent channels:

- **File**: every build writes `vsfiltermod-tags.json` next to the renderer
  outputs (beside `VSFilterMod.dll` on Windows). The file is a UTF-8 JSON
  document `{ "version": 1, "renderer": ..., "tags": [...] }` where each tag
  carries `name`, `signature` and a one-line `help` string. An editor can
  merge the array into its autocompletion with plain file IO.
- **Plugin export**: the library also exports
  `const char *csri_typesub_tags_json(void)`, returning the identical
  document for editors that prefer `GetProcAddress`/`dlsym` lookup after
  loading the plugin.

Both channels are byte-identical (verified by the test suite), so an editor
only has to implement whichever one is more convenient — once. When a later
renderer build adds or updates tags, dropping in the new binary (or the new
JSON file) is enough; the editor never needs a matching update. Unknown or
missing metadata should simply be ignored: the file and the export symbol
are both optional, and `version` allows format evolution.

### `\contour(width[,gap[,count]])` / `\stripe(width[,gap[,angle[,count[,mode]]]])` — line effects

`\contour` rebuilds text as nested contour lines with adjustable thickness,
spacing and count (counters such as O/0 become true nested rings). `\stripe`
fills text with parallel horizontal, vertical or diagonal lines; thickness,
gap, direction and centred count are adjustable, and gaps can be transparent
or filled with the secondary colour for two-colour striped lettering.

### `\led(cols,rows[,size[,shape[,glow[,edge]]]])` — LED lamp matrix

Turns text into a traffic-light-style matrix of round or square lamp beads.
`cols`/`rows` choose the horizontal and vertical bead counts across the event,
`size` is the bead diameter in output pixels (0 = automatic), and the built-in
halo can be tinted with `\glowc` or disabled with glow 0. This is a discrete
bead reconstruction, distinct from `\crt` scanlines. `\led0` disables.


### `\pixel(size[,shape[,gap[,cols[,rows[,threshold]]]]])` — flat pixel blocks

Rebuilds text as a crisp mosaic of flat square or round blocks. `size` is the
block edge/diameter in output pixels, `shape` is 0 round / 1 square (square by
default), `gap` is the minimum clear spacing, `cols`/`rows` optionally fix the
horizontal and vertical block counts (0 = automatic), and `threshold` controls
how much ink coverage lights a block. Unlike `\led` there is no halo or hot
centre; this is the clean dot-matrix/pixel-art look. `\pixel0` disables.

### Effect package (\glowc, \glowa, \iglow, \mblur, \bevel, \clipf)

Optional companions to \glow plus four new effects; everything supports \t
animation and a zero value disables:

```ass
{\glowc&HBBGGRR&}    glow colour override (default follows primary colour)
{\glowa&HAA&}        glow alpha override (ASS alpha: 00 opaque, FF transparent)
{\iglow8}            inner glow, radius 8: light bleeding inward from glyph edges
{\iglow(8,1.5)}      with strength; \iglowc / \iglowa override colour/alpha (default white)
{\mblur45,10}        directional motion blur, 45 degrees over 10 output pixels
{\bevel2}            smooth bevel/emboss relief of size 2
{\clipf15}           feathered clip edges, radius 15: rect, vector and inverse clips
```

\iglow is composited after the glyph body and restricted to the interior, so
it never spills outside. \mblur samples the finished bitmap with deterministic
integer arithmetic. \clipf softens the line's clip: rectangular clips expand
their raster region and fade outside the nominal rectangle, while vector clip
masks are blurred once after parsing so every drawing and glow path inherits
the soft edge. The regression suite tests/fxpackage.py covers the package.

### Gradients (\1vc, \vgrad, \rgrad)

The classic \1vc/\2vc/\3vc/\4vc tags interpolate four corner colours
bilinearly across each word. Two modifiers reshape that interpolation; both
use the first two vc colours as start and end, support \t animation and are
mutually exclusive — the later tag wins:

```ass
{\1vc(&H0000FF&,&HFF0000&,&H0000FF&,&HFF0000&)\vgrad45}linear gradient along 45 degrees
{\1vc(&H0000FF&,&HFF0000&,&H0000FF&,&HFF0000&)\rgrad1}radial gradient, centred
{\rgrad(1.5,0.5,0.2)}scaled 1.5x, centre at 50% width / 20% height
{\rgrad0}back to the bilinear corner mix
```

\vgrad(angle) projects the glyph box onto a direction in degrees (0 runs left
to right, 90 top to bottom). \rgrad(scale[,cx,cy]) radiates from a centre
point: the first vc colour sits at the centre and blends into the second at
the cap radius, which is the scaled distance from the centre to the farthest
box corner; cx/cy are the centre as a UV fraction of the box in screen
orientation and default to the box centre. The regression suites
tests/vgrad.py and tests/rgrad.py pin the semantics.

### Arc text

`\arc(radius[,angle])` wraps the line baseline onto a circle of `radius`
output pixels centred on the line anchor (the `\pos` point for positioned
lines). At angle zero the centre of the line sits on top of the circle and
glyphs proceed clockwise: short text forms a rainbow arch, long text wraps
around the full circle disc-style. Positive radius puts text outside the
circle, negative inside; `\arc120` is shorthand, `\t` animation is
supported and `\arc0` disables the effect. Text is laid out per character,
so Latin ligatures/kerning are lost (CJK unaffected); `\fsp` spacing still
applies along the arc.

### `\wave(amp,freq[,phase])` — sine-wave text

Lays the line baseline onto a sine wave: each glyph is displaced
vertically by `amp*sin` of its advance position and rotated to the
wave tangent. `amp` and `freq` are output pixels (`freq` is the full
wavelength), `phase` is in degrees. `\wave0` disables the effect;
`\t` can animate all three parameters (animating `phase` makes the
wave flow). Text is split into single characters like `\arc`
(Latin ligatures are lost, CJK unaffected). Combines with `\arc`
and all bitmap effects.

### Track mattes (\matte, \imatte)

A track matte uses one event's silhouette to mask events on a layer above it,
After Effects style. The matte event itself is hidden; events on the target
layer render fully - body, outline, shadow, glow and every post-effect - but
only where the matte is opaque:

```ass
Dialogue: 0,...,{\pos(320,180)}TEXT        visible base layer
Dialogue: 1,...,{\pos(320,180)\matte}TEXT  hidden matte copy, masks layer 2
Dialogue: 2,...,{\pos(320,180)\1vc(...)\rgrad1}WWWWW  gradient shows inside TEXT only
```

- `\matte` / `\matte1` / `\matte(1)` masks events on layer+1; `\matte2`
  reaches layer+2 for sparse layer numbering; `\matte0` disables.
- `\imatte` inverts: the effect shows everywhere except inside the matte.
- Several matte events on one layer union into a single mask.
- The mask is the matte's rendered silhouette (shadow, outline and body
  included); a blur or glow on the matte softens the mask edge accordingly.
- Everything animates per frame as usual, so moving or \t-transformed mattes
  and effects stay in sync.

The regression suite tests/matte.py pins containment, inversion, layer
offsets, hiding and the syntax variants.

### `\extrude(depth[,angle[,color[,fade]]])` — 3D extrusion

Paints shadow-colour copies of each glyph at 1px steps along the
extrusion direction (default 45 degrees in screen coordinates),
forming solid side faces. Colour/alpha follow the shadow style
(`\4c`/`\4a`); works with zero shadow depth. `\extrude0` disables;
`\t` animates depth and angle.

### `\echo(count,dx,dy[,falloff])` — motion trail

Composites the fully rendered event at stepped integer offsets,
alpha scaled by `falloff` per copy (default 0.5), behind the main
copy. Every effect is captured exactly (glow, gradients, blur).
`count` caps at 32. `\echo0` disables; `\t` animates all
parameters. Event-level: the last override block wins for the line.

### `\persp(dist)` — true-perspective camera distance

Camera distance in output pixels for the `\frx`/`\fry` 3D
rotations. Small distances give dramatic foreshortening (near end
expands, far end compresses); large distances approach the
orthogonal look of legacy ASS. `\persp0` restores the legacy
projection; `\t` animates.

### Line-continuous image fills and `\imgscale(sx[,sy])`

`\1img`–`\4img` PNG fills now sample in line-level screen
coordinates rather than restarting the texture at every word's
overlay box, so a tiled image flows continuously across all words on
the line and remains stable under rectangular clipping. The legacy
image argument order `file,xoffset,yoffset[,angle]` is unchanged.

`\imgscale(sx[,sy])` divides texture sample coordinates before
wrapping: `2` magnifies the texture twofold, `0.5` shrinks it
twofold. Omitting `sy` uses `sx` for both axes; negative values use
their magnitude, zero or invalid input restores 1:1, and values are
clamped to [1/256,256]. `\imgscale0` is the compact reset form;
`\t` animation is supported.

Image storage and sampling are optimized without changing output pixels:
decoded PNG rows share one contiguous allocation, texture coordinates are
cached per overlay row/column, and exact integer or single-axis interpolation
uses equivalent fast paths.

### `\5img` / `\6img` / `\7img` — image fit modes

Image fill modes compatible with the AssRocket VSFilterMod extension,
scaling the PNG against the overlay's own bounding box instead of tiling
it 1:1. `\5img` stretches each axis independently to exactly fill the
box (distorting the aspect ratio), `\6img` scales uniformly to cover the
box and center-crops the overflow, and `\7img` scales uniformly to fit
inside the box and leaves the remaining margins transparent. The reference
frame is the per-overlay (per-word) box, so separate words or drawing runs
restart the fit; the optional `x,y` offsets still shift the image in output
pixels, out-of-range samples render transparent instead of wrapping, and
`\imgscale` does not apply to the fit modes.


### `\kk(charcount[,d1[,d2...]])` — typewriter reveal

Characters pop in one at a time, compatible with the AssRocket
VSFilterMod extension. Character i appears once the cumulative
centisecond delays d1+...+d(i+1) of the event have elapsed; empty or
missing delays default to 100cs, and characters beyond charcount all
appear together with the last controlled one. Spaces count as
characters, `\N`/`\n` do not. Timing matches the reference
renderer exactly.


### `\mesh([amount[,cx,cy[,radius]]])` — radial lens distortion

`\mesh` bends the event through a radial lens: positive `amount` magnifies
like a convex lens (bulge), negative pinches towards the centre, 0 disables
(bare tag = 50). `cx`/`cy` position the lens centre in bbox-relative UV
(default 0.5/0.5), `radius` is the lens radius in output pixels
(0 = half the smaller bbox dimension). Content outside the lens passes
through unchanged and the amount is `\t`-animatable — animate it for
liquid zoom-in/out transitions.

### `\flip([dur[,stagger[,dir]]])` — per-character rotate-in

Characters flip in from edge-on to front one at a time (the classic MV title
entrance). `dur` per-character rotation time in centiseconds (default 30),
`stagger` inter-character delay (cs, default 15), `dir` entry edge:
0 left / 1 right (vertical axis), 2 up / 3 down (horizontal axis).

### `\cfade([dur[,stagger[,mode[,dir]]]])` — per-character fade

Characters fade in (mode 0, default) or out (mode 1) one at a time, sweeping
left-to-right (dir 0) or right-to-left (dir 1). `dur`/`stagger` in centiseconds.

### `\particles(amount[,shape[,size[,angle[,spread[,stagger[,sizeend[,fade[,seed]]]]]]]]])` — particle system

Text scatters or gathers as square/circle/star/triangle particles (shape 0-3).
`amount` is the travel distance in px (bare = 60, 0 = formed); `angle`/`spread`
the direction fan in degrees, `stagger` the vanish-time spread, `size`/`sizeend`
the spawn and far sizes, `fade` the vanish window (0 = never), `seed` the noise.
Gather and scatter are one engine — animating amount down to zero gathers in.
See the [usage guide](USAGE.md).

### `\tear([amount[,seed[,count]]])` / `\dissolve([amount[,seed[,size]]])` / `\assemble([amount[,seed[,size]]])` — tear/dissolve/assemble

`\tear` splits the event along `count` jagged vertical noise
seams (1-8, default 1) into count+1 pieces that fan apart by
`amount` output pixels (bare tag = 20,
`\tear(0)` closes the tear). `\dissolve` drops blocks in noise order as
`amount` percent of them vanish (bare tag = 50, 0 = intact, `size` block
edge default 4 px). `\assemble` shatters the event into a grid of shards
scattered outward by noise up to `amount` output pixels (bare tag = 60,
0 = fully assembled, `size` shard edge default 16). All amounts are
`\t`-animatable — animate down to zero for assemble-in / tear-close
transitions, up for tear-apart / dissolve-out.

### `\ripple([amp[,freq[,speed]]])` / `\fur([amount[,speed]])` — displacement effects

`\ripple` applies a horizontal water shear: rows displace sideways by
`amp*sin(2*pi*(y/freq + phase))`, resampled through a bit-exact bilinear
displacement engine. `amp`/`freq` are output pixels, `speed` waves per
second (bare tag = 4/32/1, `\ripple(0)` disables).
`\fur` fuzzes edges with two-axis noise displacement; edge anchoring keeps
the opaque interior intact while edges fuzz outward into hairs. `amount` is
the maximum displacement in output pixels (bare tag = 2, `\fur(0)`
disables), `speed` the noise quantisation steps per second (default 8,
0 = static). Both composite everything drawn into the event canvas,
including borders and shadows.


### `\cyl(radius[,angle[,speed]])` — cylinder text

Wraps the line baseline onto a vertical-axis cylinder of `radius` output
pixels. Each glyph rides the cylinder surface by its advance position and
rotates about its own vertical axis, so orientation and perspective
foreshortening match the curved surface. `angle` is the initial roll in
degrees, `speed` rolls continuously in degrees per second (0 = static) —
constant-speed rolling needs no per-frame event splitting, and manual
tracking only needs one angle value per frame. Combine with `\persp` for
camera depth. `\cyl(0)` disables; all parameters are `\t`-animatable.


### `\path(drawing)` — curved baseline text

Lays the line baseline along an arbitrary ASS vector drawing path. Supported
drawing commands are `m` (move), `l` (line) and `b` (cubic bezier, flattened
with fixed subdivisions); coordinates are output pixels (same discipline as
`\pin`). Glyph midpoints ride the path by arc length and rotate with the
local tangent; the horizontal alignment (1/4/7 left, 2/5/8 center, 3/6/9
right) distributes the line along the path. Example:
`{\path(m 30 150 b 160 40 320 150 480 40)}`. Empty argument disables.
Combines naturally with `\kk` for write-on effects along the curve.


### `\glitch([intensity[,speed]])` — signal interference

Horizontal slice displacement and line dropout driven by time-quantised
noise: rows grouped in 2-pixel bands jump sideways or drop out, and the
noise seed advances `speed` steps per second (default 12; 0 = static) for
jumpy interference. `intensity` in percent (bare `\glitch` = 30,
`\glitch(0)` disables). Combine with `\rgb` for channel separation.


### `\grain([amount])` / `\erode([amount[,seed]])` — noise textures

`\grain` modulates brightness with deterministic per-pixel hash noise,
multiplicatively on all channels (hue-preserving); `amount` is the depth in
percent (bare `\grain` = 30, `\grain(0)` disables).
`\erode` punches worm-eaten holes into the text alpha with
low-frequency value noise; `amount` is the threshold percent, `seed` the
field variation (bare `\erode` = 30/0, `\erode(0)` disables).
Both use bit-exact integer noise, so output is identical across platforms.


### `\reflect([strength[,gap[,fade]]])` — reflection

Vertically mirrored copy of the event composited below its bounding box.
`strength` is the opacity percent at the mirror line (default 40;
`\reflect(0)` disables), `gap` the pixel distance below the event
(default 2), `fade` the length in pixels over which the reflection fades
out (default 0 = auto, the event height). Animatable with `\t`.


### `\crt([mask[,scanline]])` — CRT screen emulation

Vertical aperture-grille triplet: column x%%3 keeps its matching channel
(blue/green/red in turn) at full strength while the other two are
attenuated by `mask` percent; every third row is darkened by `scanline`
percent. The phase is continuous across the per-word overlays of a line.
Bare `\crt` uses mask 60 / scanline 40; `\crt(0)` disables.


### `\hue(deg)` / `\posterize(levels)` — colour distortion

`\hue` rotates the hue of body, outline and shadow colours by the
given degrees around the luminance axis (the ffmpeg/CSS hue-rotate
matrix) as a bit-exact fixed-point transform; `\hue(0)` disables.
`\posterize` quantises each channel to the given number of levels
(2-255) for retro/cel-shaded looks; 0 or 1 disables.


### `\shadblur(radius)` / `\bordblur(radius)` — per-layer blur

Gaussian blur applied to one layer only: the shadow / outline pass
re-rasterizes the overlay with the layer radius added to the base
`\blur`. Crisp body with diffused shadow, or soft border over sharp
fill. Compact form `\shadblur4`, `\t` animation, zero disables.

### `\mgrad(c1,c2[,c3,...])` — multi-stop gradient

Two to eight colour stops in ASS hex order, evenly spaced along the
active gradient direction: the `\vgrad` angle or `\rgrad` radius
when set, horizontal otherwise. Piecewise-linear interpolation,
body channel. `\mgrad0` disables.

### `\pin(x1,y1,x2,y2,x3,y3,x4,y4)` — corner-pin perspective

Projective (homography) warp that fits the line onto any four-point
quad: the corners of the line layout box, clockwise from top-left,
map onto the four given output-pixel corner points. Text can be
pinned onto tilted signboards, screens or book covers with true
perspective foreshortening. The warp applies on top of all other
transforms (rotation, arc, wave compose underneath). `\pin0`
disables; `\t` animates all eight coordinates. Unlike legacy
`\distort` (three-point bilinear, box-relative), `\pin` is true
perspective in absolute output pixels.

### RGB split (\rgb)

The \rgb tag shifts the red and blue channels of the text in opposite
directions, a chromatic-aberration / glitch effect. These forms are equivalent:

```ass
{\rgb4}Text
{\rgb(4)}Text
```

The distance is measured in output pixels, may be negative to swap the fringe
directions, supports \t animation, is capped at 4096 and disabled by \rgb0.
The split applies to the whole sentence; when words disagree the largest
magnitude wins.

### Text glow (\glow)

The \glow tag draws a soft halo behind the text. These forms are equivalent:

```ass
{\glow20}Text
{\glow(20)}Text
```

A second number is the linear strength multiplier (the default is `1`):

```ass
{\glow(20,1.5)}Stronger glow
{\glow0}Glow disabled
```

The radius is measured in output pixels, like \blur. The glow normally uses
the primary text colour; gradient and image fills keep their own fill colours,
the outline contributes its shape, and the shadow does not glow. Text
transparency, \fade/\fad, rectangular/vector/moving \clip/\iclip, and \t
animation are respected. The radius is limited to 4096 output pixels and the
strength multiplier to 64.

The glow is a bloom-style multi-scale effect: the emitter shape is blurred
at three radii (tight core, mid, wide halo) in a 16-bit linear-light pipeline
and accumulated additively, then compressed with a Reinhard tone curve so the
halo keeps a smooth brightness gradient instead of saturating into a flat
cloud. The strength multiplier acts as exposure: it scales the linear emission
before tone mapping. It is still an alpha-blended raster effect rather than a
true HDR additive reconstruction of After Effects Deep Glow, and separate glow
colour/alpha controls such as \glowc and \glowa are reserved as possible
future extensions and are not implemented yet.

### Same fonts on every machine

A script that names a font the machine does not have gets whatever the
platform substitutes — a different font on Windows, macOS and Linux. Three
ways to rule that out:

- **Embed the fonts** in the script (`[Fonts]`, e.g. Aegisub's *Attachments*).
- **Share a font folder.** Fonts in it are found exactly like embedded ones,
  ahead of installed fonts. `vsfmrender --fontdir DIR`; for Aegisub and
  AviSynth set the `VSFM_FONT_DIRS` environment variable (several folders
  separated by `;` on Windows, `:` elsewhere).
- **Check.** `vsfmrender` names every substituted font after rendering, and
  `--strict-fonts` makes that an error. For Aegisub and AviSynth, set
  `VSFM_FONT_LOG=1` to print each font as it is resolved.

## Building

```bash
meson setup build
meson compile -C build
meson test -C build
```

Requirements: Meson ≥ 0.59, Ninja, a C++17 compiler, FreeType ≥ 2.8,
libpng ≥ 1.6, and fontconfig on Linux. On Windows FreeType, libpng and zlib
are fetched as Meson subprojects. Full instructions, options and the CI
matrix: [BUILD.md](BUILD.md).

## Fidelity to upstream

Measured on Windows against upstream VSFilterMod's CSRI plugin: the overlap
(IoU) of the two renders' glyph coverage, per line. 1.000 is pixel-identical.

| Test script | Covers | IoU |
| --- | --- | --- |
| `tests/smoke.ass` | Basic styles and positioning | 1.000 |
| `tests/frs.ass` | `\frs` all round the circle; CJK, `\fsp`, bold, italic, wrapping | 0.977–0.999 |
| `tests/vertical.ass` | `@` vertical fonts; punctuation, pinyin, Greek, fullwidth | 0.967–1.000 |
| `tests/fallback.ass` | CJK and Hangul in Latin fonts | 0.985–0.999 |
| `tests/bold.ass` | Synthetic bold, with italic, `\frs` and fallback | 0.977–1.000 |

Event timing follows `MaskSubMod`'s clock exactly, single-precision rounding
included, so BDN+XML events start and end on the same frames as upstream's.
The remaining differences are antialiasing at glyph edges, a fraction of a
pixel.

**Across platforms the output is identical, not merely close.** Given the
same font files, every build — Windows, Linux and macOS, x86-64 and ARM —
produces the same pixels: there is no SIMD-, CPU- or compiler-dependent code
path, and CI renders `tests/consistency/` on every platform and fails if any
pixel differs from the shared `expected.txt`. What can still differ between
machines is which fonts are installed (see *Known issues*).

## How this differs from upstream

**Glyphs come from FreeType, not GDI.** The engine emulates GDI where the
layout code depends on it: a positive `LOGFONT` height is a cell height, not
an em size (the usual reason a VSFilter script comes out the wrong size
elsewhere); under `\frs` GDI changes the font's metrics and spaces, pivots
and measures glyphs by undocumented rules; `@` faces lay CJK glyphs on their
side in their GSUB `vert` forms. All of these are reproduced — see
`src/font/font_engine.cpp`. Font *lookup* stays native: DirectWrite, CoreText
or fontconfig.

**Missing glyphs fall back as GDI's do.** A character the style's face lacks
is taken from the face's Windows SystemLink list, then from SimSun and Malgun
Gothic, then the macOS and Linux CJK faces, then the platform's own fallback.
Sizing, baseline and the kerning GDI applies to such runs follow GDI.

**Synthetic bold follows GDI's rule**, measured point by point, including the
heavier strokes it uses for rotated text.

**Embedded fonts work** through CSRI and on every platform: attachments go to
FreeType instead of being installed into the OS. They are found by every name
GDI would find them by — the Windows family name ("Source Han Sans SC
Medium"), the typographic family, the full name, and the localized names of
any language, including GBK/Big5/Shift-JIS-encoded names in older CJK fonts —
and when several attached faces share a family, the one matching the
requested weight and slant is used, as GDI picks it. Named instances of an
attached variable font are listed the way GDI lists them ("Family Black").
A character none of the usual fallback fonts has is looked up in the attached
fonts (and a `--fontdir` folder) before the platform's own fallback, so it
comes out the same on every machine.

**DirectShow is gone.** The DirectShow filter, its property pages, the
VobSub/DVB/HDMV/CC/USF/SSF/RealText parsers and the DirectX subpicture
backends were removed; none is reachable from Aegisub, AviSynth or BDN+XML
output. `VobSub()` is not carried over, in AviSynth or VapourSynth.

**The VapourSynth plugin targets API 4** (upstream's used the retired API 3)
and blends high bit depths properly instead of splitting samples in two.

**Rendering does not depend on the machine.** DPI is pinned at 96 and
charset-to-code-page mapping uses a fixed table. The one exception is glyph
fallback on Windows, which follows that machine's SystemLink lists, as GDI
does.

## Known issues

- A vertical `@` face that is OpenType-CFF (`@Source Han Sans`) renders in
  that face here. Upstream's GDI cannot open CFF faces vertically and
  silently substitutes a system font (SimSun on a Chinese Windows); copying
  that would make output depend on the Windows locale.
- `@MS Gothic` and `@Malgun Gothic` leave Greek and Cyrillic upright where
  the port lays them on their side; SimSun and SimHei space a `\frs` run of
  kana differently from other faces. Both come from GDI tables that could
  not be recovered.
- A face name GDI does not know, such as `@Arial`, makes GDI substitute
  SimSun for the whole line, Latin included; here the Latin stays in the
  style face.
- The Linux and macOS builds render bit-for-bit like the Windows build (CI
  checks this), but when a script names a font the machine does not have,
  each platform substitutes its own. Embed the fonts in the script
  (`[Fonts]`) to rule that out.

## Credits and licence

Based on **VSFilter** by Gabest (Guliverkli) and **VSFilterMod**. The
AviSynth+ C API headers in `include/avisynth` come from the AviSynth+ project;
`include/vapoursynth/VapourSynth4.h` comes from VapourSynth (LGPL 2.1).

Licensed under the [GNU General Public License v2.0 or later](LICENSE), as
upstream.
