# Changelog

**English** | [简体中文](CHANGELOG.zh-CN.md) | [日本語](CHANGELOG.ja.md) | [한국어](CHANGELOG.ko.md)

## v1.50.0

- **fractional \fscx / \fscy / \fs** -- these tags were parsed as integers, so \fscx103.47 silently became 103 and tracking data scaled in whole-percent steps (the classic jerky zoom). They now accept decimals, \t-animated values included; the old \fscx1000 workaround is no longer needed

## v1.49.0

- **`\pixel(size[,shape[,gap[,cols[,rows[,threshold]]]]])` flat pixel-block mosaic** — crisp square-by-default pixel/dot-matrix reconstruction with adjustable block size, round/square shape, spacing, horizontal/vertical counts, coverage threshold and `\t` animation; editor completion and effect-panel schema included

## v1.47.0

- **`\pin` multi-line blocks warp as one unit** -- the layout box now spans every visual line of a `\N`-broken block instead of each line pinning its own box into the quad; single-line behaviour unchanged
- **`\pin` survives `\r` style resets** -- corner pinning is a block-level geometric transform, not a glyph style; mixed-style multi-line blocks stay pinned

## v1.46.0

- **LED hard-edge cores + optional edge softness** — `\led` gains a sixth `edge` parameter; default 0 is hard-edged, positive values restore a controlled transition fringe
- **smoother `\contour`** — contour distance reconstruction is supersampled to reduce stair-stepping on curved glyphs
- **`\stripe` secondary alpha** — mode 1 now honours `\2a`; fully transparent secondary colour leaves transparent gaps

## v1.45.0

- **`\contour(width[,gap[,count]])` nested contour lines** — outer-silhouette distance-field reconstruction with configurable thickness/spacing/count; enclosed counters become true nested rings
- **`\stripe(width[,gap[,angle[,count[,mode]]]])` parallel stripe fill** — configurable line thickness, spacing, direction and centred count; transparent gaps or secondary-colour two-colour base

## v1.44.0

- **`\led(cols,rows[,size[,shape[,glow]]])` LED lamp-bead matrix** — independent horizontal/vertical bead counts, round/square beads, configurable diameter and built-in halo tintable by `\glowc`
- **`\warp(x0,y0,x1,y1,cols,rows,nodes...)` mesh warp** — piecewise-bilinear grid warp validated and integrated from the workspace patch

## v1.43.0

- Removed `\tex`, `\glass`, `\erase` and `\write` per user testing; preserved the shared per-character splitting infrastructure used by arc/wave/kk/flip/cfade

## v1.42.0

- **vertical `\write` geometry fix** — line ascent/descent are pixel units vs the eighth-pixel pen position; the vertical wipe was off by 8x. **Demo.ass** extended to 59 events showcasing every effect tag

## v1.41.0

- **`\inkbleed(amount,dir,size,speed,seed)` watercolor ink bleed** — noise-channel tendril diffusion; **`\smoke(amount,angle,speed,turb,seed)` smoke dissipate/gather** — wind-driven breakup+drift, `\t` amount direction picks dissipate vs gather

## v1.39.0

- **`\bevel` angle/tint extension + `\ishad` inner shadow + `\glass` material** — directional lighting, highlight/shadow colors, softness control

## v1.38.0

- **`\tex(type,density,scale,angle,speed,seed)` procedural texture fill** — rock/bark/seal noise textures inside ink with drift animation

## v1.37.0

- **`\write(dur,stagger,dir)` per-character write-on** — text wipes in one character at a time along a direction (vertical approximate)
- **`\erase(prog,dir,speed,size,feather,seed)` noise-edge eraser** — directional erasure with irregular rubber-like edge, auto speed and `\t` animation

## 1.36.0

### New effect tags

- \fill([prog[,dir[,mode[,speed[,feather]]]]]) -- directional fill:
  prog percent filled, dir 0 L-to-R / 1 R-to-L / 2 T-to-B / 3 B-to-T,
  mode 0 colour sweep toward the secondary colour (karaoke-style) or
  1 reveal, speed auto-advance in percent/second (0 = static, drive
  prog with \t), feather soft edge. Covers body+border+shadow.

### Animation correctness

- \hue, \posterize, \grain, \erode, \crt now interpolate
  under \t instead of snapping: every effect parameter that carries a
  dynamic transform is evaluated per frame (CalcAnimation coverage).

## 1.35.0

### New effect tags

- \flip([dur[,stagger[,dir]]]) -- per-character rotate-in: characters
  flip in from edge-on to front one at a time (the classic MV title
  entrance). dur is the per-character rotation time in centiseconds
  (default 30), stagger the inter-character delay (cs, default 15),
  dir the entry edge: 0 left / 1 right (vertical axis), 2 up / 3 down
  (horizontal axis).
- \cfade([dur[,stagger[,mode[,dir]]]]) -- per-character fade: characters
  fade in (mode 0, default) or out (mode 1) one at a time, sweeping
  left-to-right (dir 0) or right-to-left (dir 1).

## 1.34.0

### New effect tags

- \particles([amount[,shape[,size[,angle[,spread[,stagger[,sizeend[,fade[,seed]]]]]]]]]) --
  forward-scatter particle system: the event is sampled on a grid and
  inked cells fly apart as square/circle/star/triangle particles.
  `amount` is the travel distance in px (bare = 60, 0 = formed,
  \t-animatable: animate down to zero for gather-in, up for
  scatter-out). `angle`/`spread` steer the flight direction fan in
  degrees, `stagger` spreads the per-particle vanish thresholds,
  `size`/`sizeend` the spawn and far sizes, `fade` the vanish window
  (0 = never fade). Static amounts give a frozen poster look.

## 1.33.0


### Enhanced effect tags

- \extrude(depth[,angle[,color[,fade]]]) -- the extrusion colour is now
  independent of the shadow colour: `color` is an ASS hex override
  (default -1 = shadow colour) and `fade` scales brightness from 100% at
  the body down to `fade` percent at the far end, the classic shaded 3D
  side. `angle` (degrees, 0 = right, 90 = down) already existed.
- \tear([amount[,seed[,count]]]) -- `count` (1-8, default 1) jagged
  noise seams cut the event into count+1 pieces that fan apart; the
  single-centre-seam behaviour is count=1.

## 1.32.0


### Effect quality and performance audit

- \glitch rewritten as backward-gather resampling with chromatic
  aberration: displaced bands split channels horizontally (red leads,
  blue lags) — the signature modern glitch look; forward-scatter hole
  artifacts eliminated.
- \dissolve gains a soft edge transition band: blocks near the
  threshold erode partially instead of popping binary.
- \tear seams use longer noise coherence for natural paper fibres.
- Fixed: \ripple negative-amplitude rounding bias, \mesh centre
  pinhole, \dissolve negative-amount semantics.
- Performance: block-constant noise caching in \assemble/\dissolve
  (up to 256x fewer hashes per pixel), zero-displacement shortcut in \fur,
  squared-radius early-out in \mesh, transparent passthrough skipping.

## 1.31.0

### New effect tags

- \mesh([amount[,cx,cy[,radius]]]) -- radial lens distortion: positive
  `amount` magnifies like a convex lens (bulge), negative pinches, 0
  disables (bare tag = 50). `cx`/`cy` position the lens centre in
  bbox-relative UV (default 0.5/0.5), `radius` is the lens radius in
  output pixels (0 = half the smaller bbox dimension). Content outside
  the lens passes through unchanged; the amount is `\t`-animatable.

## 1.30.0

### New effect tags

- \tear([amount[,seed]]) -- paper tear: the event splits along a jagged
  vertical noise seam into two pieces that separate by `amount` output
  pixels (bare tag = 20, `\tear(0)` closes the tear). Fractional offsets
  resample through the displacement engine; the seam is event-intrinsic and
  the amount is `\t`-animatable.
- \dissolve([amount[,seed[,size]]]) -- block dissolve: pixels vanish in
  noise order as `amount` percent of blocks drop out (bare tag = 50, 0 =
  intact). `size` is the block edge in output pixels (default 4).
- \assemble([amount[,seed[,size]]]) -- shard gather: the event shatters
  into a grid of shards scattered outward by noise up to `amount` output
  pixels (bare tag = 60, 0 = fully assembled, `size` shard edge default 16).
  Animate amount down to zero for the gather-in transition.

## 1.29.0

### New effect tags

- \ripple([amp[,freq[,speed]]]) -- water ripple: horizontal shear displacement
  `amp*sin(2*pi*(y/freq + phase))` resampled through the new bilinear
  displacement engine. amp/freq are output pixels, speed is waves per second
  (bare tag = 4/32/1, `\ripple(0)` disables).
- \fur([amount[,speed]]) -- fur edges: two-axis noise displacement with edge
  anchoring — fully opaque interior pixels stay put (no corrosion holes)
  while edges fuzz outward into hairs. amount is the maximum displacement in
  output pixels (bare tag = 2, `\fur(0)` disables), speed the noise
  quantisation steps per second (default 8, 0 = static).

### Infrastructure

- UV displacement engine: backward-gather bilinear resampling of the event
  canvas in integer fixed point (Q8 displacements), bit-exact across
  platforms. This is the foundation the mesh warp will build on.

## 1.28.0

### New effect tags

- \cyl(radius[,angle[,speed]]) -- cylinder text: wraps the line baseline onto a
  vertical-axis cylinder of the given radius in output pixels. Each glyph
  rides the cylinder by its advance position, rotated about its own vertical
  axis so the orientation and foreshortening match the curved surface.
  `angle` sets the initial roll in degrees and `speed` rolls the cylinder
  continuously in degrees per second (0 = static), soconstant-speed rolling needs no
  per-frame splitting. Combine with \persp for camera depth.
  `\cyl(0)` disables; all three parameters are \t-animatable.

## 1.27.0

### New effect tags

- \path(drawing) -- curved baseline text: lays the line baseline along an
  arbitrary ASS vector drawing path. Supported drawing commands are m (move),
  l (line) and b (cubic bezier, flattened with fixed subdivisions); coordinates
  are output pixels (same discipline as \pin). Glyph midpoints ride
  the path by arc length with tangent rotation; horizontal alignment
  distributes the line along the path. Empty argument disables. The
  cross-platform build computes tangent angles through a deterministic atan2
  so both trees stay bit-exact for the same path.

### Infrastructure

- det_math gains DetAtan2/DetAtan01 (series-based, deterministic across
  platforms) for path tangent angles.

## 1.26.0

### New effect tags

- \glitch([intensity[,speed]]) -- signal interference: horizontal slice
  displacement and line dropout driven by time-quantised noise. Rows are
  grouped in 2-pixel bands that jump sideways or drop out; the noise seed
  advances speed steps per second (default 12, 0 = static), producing the
  classic jumpy interference. intensity in percent (default 30,
  \glitch(0) disables). Combine with \rgb for channel-separation glitch.

## 1.25.0

### New effect tags

- \grain([amount]) -- film grain: per-pixel deterministic hash noise
  modulates brightness multiplicatively (hue-preserving), amount the depth
  in percent. Bare \grain uses 30; \grain(0) disables.
- \erode([amount[,seed]]) -- worm-eaten erosion: low-frequency value
  noise punches holes into the text alpha, amount the threshold percent,
  seed the field variation. Bare \erode uses 30; \erode(0) disables.

Both are evaluated in draw coordinates with bit-exact integer noise
(vnoise.h), so output is platform-independent.

## 1.24.0

### New effect tags

- \reflect([strength[,gap[,fade]]]) -- reflection: a vertically mirrored
  copy of the event composited below its bounding box, fading linearly over
  the fade length. strength is the opacity percent at the mirror line
  (default 40, 0 disables), gap the pixel distance below the event
  (default 2), fade the fade-out length in pixels (default 0 = auto, the
  event height). Animatable with \t.

## 1.23.0

### New effect tags

- \crt([mask[,scanline]]) -- CRT screen emulation: a vertical
  aperture-grille triplet modulates the colour channels per column (x%%3
  keeps blue/green/red at full strength in turn) and every third row is
  scanline-darkened. Strengths in percent, phase-continuous across the
  overlays of a line. Bare \crt uses mask 60 / scanline 40;
  \crt(0) disables.

## 1.22.0

### New effect tags

- \hue(deg) -- hue rotation in degrees, applied per pixel to body,
  outline and shadow colours. Rotates around the luminance axis (the
  ffmpeg/CSS hue-rotate matrix) as a fixed-point integer transform, so
  output stays bit-exact across platforms. \hue(0) disables.
- \posterize(levels) -- colour-posterising quantisation: each channel
  collapses to the given number of levels (2-255), for retro/cel-shaded
  looks. 0 or 1 disables.

### Fixes

- Latent colour-fallback repair: text with flat colours forced down the
  gradient rendering path (which the new tags do) exposed a never-exercised
  fallback that produced fully transparent, byte-swapped output. The
  fallback now uses the correct inverted-alpha encoding and channel order.

## 1.21.0

### New effect tags

- \kk(charcount[,d1[,d2...]]) -- typewriter reveal compatible with the
  AssRocket VSFilterMod extension. Characters pop in one at a time at their
  cumulative centisecond delays: character i appears once d1+...+d(i+1)
  centiseconds of the event have elapsed, empty or missing delays default
  to 100cs, and characters beyond charcount all appear together with the
  last controlled one. Spaces count as characters, \N/\n do not.
  Timing matches the reference renderer exactly (verified frame-step by
  frame-step in a dual-dll probe).

## 1.20.0

### New effect tags

- \5img(file[,x,y]), \6img(file[,x,y]), \7img(file[,x,y]) -- image fit modes for
  the primary fill channel, compatible with the AssRocket VSFilterMod
  extension of the same name. Unlike \1img the image is not tiled 1:1 but
  scaled against the overlay's own bounding box:
  - \5img stretch: scales each axis independently to exactly fill the
    box (the aspect ratio distorts)
  - \6img cover: scales uniformly until the box is fully covered,
    centered, cropping the overflow
  - \7img contain: scales uniformly until the image fits inside the
    box, centered, leaving the remaining margins transparent
  The reference frame is the per-overlay (per-word) bounding box including
  rasterisation padding, matching the reference renderer: separate words or
  drawing runs each restart the fit. The optional x/y offsets still shift
  the image in output pixels; out-of-range samples stay transparent instead
  of wrapping; \imgscale does not apply to the fit modes.

## 1.19.2

### Packaging

- Release archives now include `vsfiltermod-tags.json` beside the plugin
  and `vsfmrender`, so the editor tag manifest ships with every platform
  binary (including the macOS universal bundle).

## 1.19.1

### Bug fixes

- `\1img`–`\4img` file arguments now resolve relative to the subtitle's
  directory on every platform. The lookup previously split the script path
  only on `\\`, so on Linux, macOS and MinGW a bare filename such as
  `\1img(tex.png)` fell back to the process working directory and silently
  rendered the fill color instead of the image.
- The `typesub-tags` test skips its ctypes end-to-end check under
  AddressSanitizer/MemorySanitizer, where an instrumented plugin cannot be
  dlopen'ed into the uninstrumented interpreter.

## 1.19.0

### Line-continuous image fills and `\imgscale`

- `\1img`–`\4img` PNG fills now sample in line-level screen coordinates,
  so textures flow continuously across word boundaries instead of restarting
  at each word's overlay box. Sampling preserves eighth-pixel word positions,
  rectangular clipping keeps the texture anchored, and the legacy image
  argument order `file,xoffset,yoffset[,angle]` is unchanged.
- Added `\imgscale(sx[,sy])`: texture sample coordinates are divided by the
  scale before wrapping. `2` magnifies the texture twofold, `0.5` shrinks it
  twofold; omitting `sy` uses `sx` for both axes. Negative values use their
  magnitude, zero or invalid input restores 1:1, values clamp to
  [1/256,256], `\imgscale0` is the compact reset form, and `\t` animation is
  supported. TypeSub tag metadata includes the new tag. Regression suite
  tests/img.py verifies cross-word continuity, line anchoring, scaling,
  legacy offsets, rectangular clipping and deterministic output.

### Output-preserving performance and memory work

- Decoded PNG fills now use one contiguous shared pixel allocation instead of
  independently allocated rows. The subtitle image cache uses ordinary C++
  container ownership, embedded PNG input is bounds-checked, and closing or
  emptying a subtitle instance drops its references to decoded image memory.
- The image sampler precomputes invariant horizontal and vertical texture
  coordinates once per overlay axis and uses exact integer/single-axis
  bilinear fast paths. Coordinate arithmetic, rounding, alpha compositing and
  clipping order are unchanged.
- Matte/echo event canvases and glow/inner-glow plane buffers reuse
  renderer-owned scratch storage while those effects are active. Scratch
  memory is released when the effects become inactive or the renderer is
  deinitialized.
- Fixed Windows-only compact `\imgscale2` parsing so it matches the
  parenthesized form and the cross-platform renderer.
- In a 640x360 development stress probe with twenty overlapping full-frame
  events, median `\1img` rendering time fell from about 2.68 s to 0.61 s and
  `\imgscale2` from about 2.73 s to 0.91 s; results are workload-dependent.
  Seven image/effect scenarios remained bit-identical, the full cross-platform
  suite passed 25 tests with one environment-dependent VapourSynth skip, and
  seven cross-tree CSRI image/effect frames were byte-identical.

### Editor tag metadata file

- Builds now emit `vsfiltermod-tags.json` next to the renderer outputs:
  the same UTF-8 JSON document the plugin exports through
  `csri_typesub_tags_json()`, written as a plain file so editors can merge
  this build's extension tags into autocompletion with simple file IO
  instead of plugin symbol lookup. Either channel only has to be
  implemented once; adding or updating a tag never requires a synchronous
  editor release. The embedded document is validated at build time, and
  the typesub-tags test byte-compares the file against the built plugin's
  actual export.
- Fixed Windows-only corruption of the exported document: the BOM-less
  UTF-8 source was being compiled with the system codepage, so individual
  non-ASCII help characters in the JSON became '?' in the DLL export.
  csriapi.cpp now compiles with /utf-8.

### New renderer feature

- Added the \rgb subtitle override tag: chromatic aberration that shifts the
  red and blue channels of the sentence in opposite directions. \rgb4 and
  \rgb(4) are equivalent, \t animation is supported and \rgb0 disables it.

- Added the \glow subtitle override tag. \glow20 and \glow(20) draw a
  primary-colour halo with a radius of 20 output pixels; \glow(20,1.5) also
  sets a linear strength multiplier. The effect includes body and outline shapes but
  not the shadow, follows subtitle alpha/fading and clipping, supports \t
  animation, and is disabled by \glow0. Radius and strength are capped at 4096
  output pixels and 64 respectively. The effect is rendered with a bloom-style
  multi-scale pipeline: Gaussian approximations at three radii are accumulated
  in 16-bit linear light and compressed with a Reinhard tone curve, so the halo
  keeps a smooth gradient instead of saturating into a flat cloud; strength
  acts as exposure before tone mapping. TypeSub tag metadata includes the new tag.
  The regression suite checks syntax equivalence, strength, colour,
  transparency, \t animation and rectangular/vector/inverse/moving-vector
  clipping.

### Arbitrary-angle gradient

- \vgrad(angle): when a \1vc-style gradient is active, the bilinear
  four-corner interpolation is replaced by a linear two-colour gradient along
  the given direction in degrees. The first two vc colours act as start and
  end; angle 0 runs left to right, 90 top to bottom. \vgrad45 shorthand form
  works, \t animation is supported, and removing the tag restores the
  classic bilinear mix. Regression suite tests/vgrad.py verifies direction,
  reversal and syntax equivalence.

### Radial gradient

- \rgrad(scale[,cx,cy]): with a \1vc-style gradient active, colours radiate
  from a centre point: the first vc colour sits at the centre and blends
  linearly into the second at the cap radius, which is the scaled distance
  from the centre to the farthest box corner (CSS farthest-corner semantics).
  cx/cy position the centre as a UV fraction of the glyph box in screen
  orientation (0.5/0.5, the default, is the box centre; values outside [0,1]
  are allowed). \rgrad1 is the shorthand, \rgrad0 disables, \t animation is
  supported, and \vgrad/\rgrad are mutually exclusive with the later tag
  winning. Regression suite tests/rgrad.py verifies the centre/edge falloff,
  scale, centre orientation, syntax equivalence, mode exclusion and reset.

### Arc text

- `\arc(radius[,angle])`: wraps the line baseline onto a circle of
  `radius` output pixels centred on the line anchor (the `\pos` point for
  positioned lines). At angle zero the centre of the line sits on top of
  the circle and glyphs proceed clockwise, so short text forms a
  rainbow-like arch while long text wraps around the circle disc-style.
  Positive radius puts the text outside the circle, negative inside;
  the angle parameter rotates the whole arrangement, `\arc120` is
  shorthand for `\arc(120)`, `\t` animation is supported and `\arc0`
  disables the effect. Text is split into single characters for
  layout, so Latin ligatures/kerning are lost while CJK text is
  unaffected; `\fsp` spacing still applies along the arc. TypeSub tag
  metadata includes the new tag.

### Track matte

- \matte[offset] / \imatte[offset]: the tagged event becomes a hidden alpha
  matte whose rendered silhouette (shadow, outline and body) masks events on
  layer (matte layer + offset, default 1), After Effects style. Matted events
  paint into an offscreen canvas and composite into the frame modulated
  per-pixel by the matte coverage, so every effect - glow, gradients, motion
  blur - stays inside the mask. \imatte inverts the mask; several matte
  events on one layer union into a single mask; \matte0 disables.
  Regression suite tests/matte.py.

### Effect package

- \glowc&HBBGGRR& and \glowa&HAA&: optional glow colour and alpha
  overrides. The colour replaces the default primary-colour emission and the
  alpha uses the ASS convention (00 opaque, FF transparent); both support \t
  animation and reset with the style.

- \iglow inner glow: \iglow8 and \iglow(8[,strength]) draw light that
  bleeds inward from the glyph edges, limited to the glyph interior and
  composited after the body. \iglowc/\iglowa override colour and alpha
  (default white, opaque). \iglow0 disables.

- \mblur(angle,length) directional motion blur: spreads the finished
  bitmap along the given direction (degrees, output pixels) with deterministic
  integer sampling. \mblur45,10 or the shorthand suffix form.

- \bevel(size[,strength]) smooth bevel/emboss relief derived from the
  glyph coverage, composited as highlight/shadow shading.

- \clipf(radius) feathered clipping: softens rectangular and vector
  clip edges (including inverse clips) by the given radius; \clipf15 is the
  shorthand. Vector clip masks are blurred once after parsing so all drawing
  and glow paths inherit the soft edge.

- New regression suite tests/fxpackage.py covers all of the above.

### Upstream alignment

- Carried over upstream's non-blocking unknown-style diagnostic: distinct
  missing styles are collected into one warning rather than reported by a
  modal prompt. `vsfmrender` prints the warning and the VapourSynth filter
  logs it as a warning; rendering is unchanged.

## 1.4.0

### CSRI

- New: the plugin exports `csri_typesub_tags_json()`, a self-description of
  the extension tags this renderer understands (`\1img`..`\4img`, the
  `\1vc`/`\1va` gradient colors and alphas, `\jitter`, `\distort`,
  `\mover`/`\moves3`/`\moves4`/`\movevc`, the `\rnd` family, `\z`,
  `\frs`, `\fsc`) as a static UTF-8 JSON document. Editors (TypeSub) look
  the symbol up after loading the plugin and merge the table into
  autocompletion, so adding a tag here no longer requires an editor release.
  The symbol is optional: hosts that do not know it are unaffected.

### Fixes

- The VFR timecode reader parsed the fps column with the C locale's `%f`:
  on systems whose locale uses a comma decimal separator the values misread
  and frame timing drifted. Parsing is locale-independent now.
- `\wave(amp,freq[,phase])`: displaces each glyph vertically on a sine
  wave running along the line advance direction and rotates it to the
  wave tangent, pivoting on the displaced baseline midpoint. `amp` and
  `freq` are output pixels (`freq` is the full wavelength), `phase` is
  in degrees; `\wave0` disables the effect and `\t` animation is
  supported on all three parameters. Text is split per character like
  the arc layout (same ligature caveat; CJK unaffected), UTF-16
  surrogate pairs are kept whole, and the wave shape is intrinsic to
  the line: it does not depend on screen position. TypeSub tag
  metadata includes the new tag.

- `\extrude(depth[,angle])`: 3D extrusion -- shadow-colour copies of
  each glyph at 1px steps along the extrusion direction (default 45
  degrees in screen coordinates: 0 = right, 90 = down), forming the
  solid side faces of the text. The copies reuse the rasterized word
  (pure compositing, no re-transform), render even with zero shadow
  depth, take their colour and alpha from the shadow style (`\4c`/`\4a`),
  support `\t` animation, and `\extrude0` disables the effect.

- `\echo(count,dx,dy[,falloff])`: motion-trail copies of the whole event.
  The event renders into an offscreen canvas which is composited
  once per copy at stepped integer offsets with alpha scaled by
  `falloff` per step (default 0.5), then once more at full alpha;
  every effect (glow, gradients, blur, transforms) is captured
  exactly. `count` caps at 32 copies, `\t` animation is supported,
  `\echo0` disables the effect. The effect is event-level: the
  parameters of the last override block apply to the whole line,
  and a track-matte consumption takes precedence over echo when
  both apply to the same event. TypeSub tag metadata includes the
  new tags.

- `\pin(x1,y1,x2,y2,x3,y3,x4,y4)`: corner-pin perspective warping.
  The four corners of the line layout box (clockwise from top-left)
  are mapped through a projective transform (homography) onto the
  four given output-pixel points, so text can be fitted onto
  arbitrarily tilted rectangular surfaces -- signboards, screens,
  book covers -- with true perspective foreshortening rather than
  the orthogonal approximations of `\frx`/`\fry`/`\fax`. The warp
  applies to the fully transformed glyph paths (rotation, scaling,
  arc and wave compose underneath), solving an 8x8 linear system
  per word in IEEE double arithmetic that is bit-identical across
  platforms. `\pin0` or a single zero parameter disables the effect
  and `\t` animation is supported on all eight coordinates. Unlike
  the legacy `\distort` tag (three-point bilinear, bounding-box
  relative), `\pin` is a true perspective transform in absolute
  output-pixel coordinates. TypeSub tag metadata includes the new
  tag.

- `\mgrad(c1,c2[,c3,...])`: multi-stop gradients. Two to eight
  colour stops in ASS hex order (`&HBBGGRR`), evenly spaced along the
  active gradient direction: the `\vgrad` angle or the `\rgrad`
  radius when one is set, horizontal otherwise. The stops apply to
  the body channel and interpolate piecewise-linearly in IEEE double
  arithmetic (bit-identical across platforms); `\mgrad0` or fewer
  than two colours disables the effect. TypeSub tag metadata
  includes the new tag.

- `\shadblur(radius)` / `\bordblur(radius)`: per-layer gaussian
  blur. The shadow / outline pass re-rasterizes the word overlay
  with the layer-specific radius added to the base `\blur` value,
  so the body can stay crisp while the shadow diffuses (or vice
  versa). Both forms support compact syntax (`\shadblur4`), `\t`
  animation, and zero disables the extra blur. TypeSub tag metadata
  includes the new tags.

- `\persp(dist)`: true-perspective camera distance for the
  `\frx`/`\fry` rotations, in output pixels. The legacy projection
  uses a fixed weak distance (about 312 px at unit scale); smaller
  distances produce dramatic foreshortening -- near-end expansion
  and far-end compression -- while large distances approach the
  orthogonal limit. The projected line width follows the
  homographic width law cos(t) d^2 / (d^2 - (W/2 sin(t))^2), which
  the regression test validates analytically. `\persp0` restores
  the legacy projection, `\t` animation is supported. TypeSub tag
  metadata includes the new tag.

- `csri_open_file`/`csri_open_mem` share one instance-setup path; remaining
  POSIX portability and build documentation work.

## 1.3.0

### VapourSynth

- New: the plugin is also a VapourSynth plugin, `vsfm.TextSubMod(clip, file,
  charset, fps, vfr, accurate)`, with the identifier, namespace and arguments
  of upstream's, written against API 4 (VapourSynth R55 and later).
- YUV420P8 and RGB24 render exactly as upstream's filter did. 9- to 16-bit
  YUV 4:2:0 and 4:2:2, YUV422P8, Gray and high-bit-depth RGB are blended with
  the same arithmetic at the clip's own precision, instead of upstream's
  split into two 8-bit halves; `accurate=` is accepted and has no effect.
- CI loads it into VapourSynth on Linux, macOS and Windows and checks the
  output against one `tests/vsplugin/expected.txt`.
- The AviSynth+ and VapourSynth entry points share one render path
  (`src/vsfilter/sub_source.cpp`); AviSynth output is unchanged.

### Fixes

- A glyph stretched to hundreds of thousands of pixels (`\fscy10000000`,
  or a style's ScaleY) could take minutes and gigabytes to outline. Shapes
  wider or taller than 131,072 pixels are no longer drawn (the limit was
  2^20), and widening an outline is capped at a cost about 45 times that of
  a full-frame 1080p glyph with `\bord100`. Found by the fuzzer.
- A header line with no value -- `YCbCr Matrix:`, `Collisions:`,
  `ScaledBorderAndShadow:` -- threw an exception out of the parser and
  crashed Aegisub (upstream does the same). The field keeps its default.
- A `\clip` / `\iclip` line reaching the bottom row of the frame read one
  row past the end of the clip mask (a heap over-read; upstream's bug, found
  by the fuzzer under AddressSanitizer). Upstream's one-row offset of the
  mask is kept, so clipped lines look as before; at the bottom edge the last
  row is used.
- No C++ exception can escape into a host any more: the CSRI, AviSynth and
  VapourSynth entry points catch them, and a format reader that throws fails
  like one that finds a syntax error.
- `tests/regressions/`: scripts that once crashed or hung, each rendered by
  a test of its own and used as fuzzer seeds.
- `fuzz_render` reports inputs that take 5 s or more by iteration number, and
  `VSFM_FUZZ_DUMP=N` saves iteration N's input.

## 1.2.0

### Identical output on every platform

Given the same fonts, Windows, Linux and macOS — on x86 and ARM, 32- and
64-bit — now render every subtitle to the same pixels. CI checks this on
every platform on every change.

- No FMA contraction (`-ffp-contract=off`): ARM builds rounded `a * b + c`
  differently from x86 and moved animated lines by a fraction of a pixel.
- One glyph-transform path instead of an SSE and a C one that disagreed under
  `\distort` and drew `\rnd` jitter in a different order. Upstream's
  approximate reciprocal (RCPPS), which differs between Intel and AMD CPUs, is
  reproduced bit for bit as Intel computes it.
- One set of blend routines instead of SSE2 and C copies that had drifted
  apart (`\1vc` gradients, `\kf` colour switching under clips).
- `sin`, `cos`, `exp`, `log` and `pow` are computed by built-in, bit-exact
  implementations instead of each platform's C library.
- `\c&H80FF00FF&` and other out-of-range values parse as on Windows (32-bit
  `long`) everywhere; numbers are read with `.` as the decimal point whatever
  the host application's locale.
- Signed integer overflow on extreme values wraps, as it did upstream, instead
  of being undefined.
- Out-of-range float-to-integer conversion of font sizes follows x86.

### Fonts

- `[Fonts]` attachments are found by every name GDI would find them by: the
  Windows family name, the typographic family, the full name, localized names
  in every language, and GBK/Big5/Shift-JIS-encoded names in older CJK fonts.
- Several attached faces of one family: the one matching the requested weight
  and slant is used (previously the last attached won).
- Named instances of attached variable fonts are listed as GDI lists them.
- Glyph fallback tries attached fonts before the platform's own fallback.
- New: a shared font folder — `vsfmrender --fontdir DIR`, or the
  `VSFM_FONT_DIRS` environment variable for Aegisub and AviSynth.
- New: font diagnostics — `vsfmrender --font-report`, `--strict-fonts`, and
  `VSFM_FONT_LOG=1`.

### Fixes

- A malformed SubViewer-style line could hang the parser (and Aegisub) in an
  infinite loop.
- A Scroll effect fell through into the moving-vector-clip code (an upstream
  VSFilterMod bug).
- Reads of an uninitialized rasterizer flag; undefined shifts of negative
  values.
- vsfmrender confirms identical frames by comparing pixels, not only a hash.

### Builds

- New platforms: Windows x86 (32-bit) and Windows ARM64; macOS universal
  (arm64 + x86_64).
- macOS builds are self-contained (FreeType and libpng linked in) and run on
  macOS 11+ (Apple Silicon) and 10.15+ (Intel). Linux builds link FreeType and
  libpng in privately too and run on glibc 2.35+ (Ubuntu 22.04 and later).
- Every platform uses the same pinned FreeType.
- sse2neon is no longer used.
- `vsfmrender --version`; Windows binaries carry version information.
- Release archives come with a `SHA256SUMS` file.

### Testing

- `tests/consistency`: text and drawing fixtures covering the mod tags,
  rendered with bundled fonts and compared pixel for pixel against a single
  `expected.txt` on every platform.
- Generated test fonts for font lookup (`tests/consistency/fonts`).
- AddressSanitizer / UndefinedBehaviorSanitizer CI job and a fuzzer for the
  script parser and renderer (`tests/fuzz_render.cpp`).
