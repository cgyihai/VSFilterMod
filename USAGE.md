# VSFilterMod Effect Tag Usage Guide

> **Applies to**: v1.33.0+ (cross-platform) / v2.34.0.0+ (Windows)
> **Renderer**: this fork adds **40+ effect tags** on top of VSFilterMod (66 extended tags total)
>
> 📖 **Tips**
> * Jump via the table of contents; every section ends with a "back to top" link
> * The [cheat sheet](#cheat-sheet) lists everything; the [recipe book](#recipe-book) has copy-paste complete effects
> * Tags marked 🆕 are new in this fork; the rest are classic VSFilterMod extensions

---

## Contents

* [Quick start](#quick-start)
* [Glow](#glow) — glow / iglow / glowc / glowa
* [Gradients and colour](#gradients-and-colour) — vgrad / rgrad / mgrad / hue / posterize / vc / va
* [Blur and softening](#blur-and-softening) — shadblur / bordblur / mblur
* [3D and perspective](#3d-and-perspective) — extrude / echo / persp / pin / bevel
* [Layout and paths](#layout-and-paths) — arc / wave / path / cyl
* [Image textures](#image-textures) — 1img-4img / imgscale / grain / erode
* [Screen and signal](#screen-and-signal) — crt / reflect / glitch / rgb
* [Displacement and distortion](#displacement-and-distortion) — ripple / fur / mesh
* [Transitions](#transitions) — tear / dissolve / assemble
* [Mattes and clipping](#mattes-and-clipping) — matte / imatte / clipf
* [Classic VSMod tags](#classic-vsmod-tags)
* [Recipe book](#recipe-book)
* [FAQ](#faq)
* [General parameter rules](#general-parameter-rules)
* [Cheat sheet](#cheat-sheet)

---

## Quick start

### Your first effect in 30 seconds

Add override tags to any line in Aegisub:

```ass
Dialogue: 0,0:00:00.00,0:00:05.00,Default,,0,0,0,,{\pos(640,360)\fs80\glow(12,1.5)}Hello World
```

The text gains a soft bloom halo instantly. **All effect tags go inside `{ }`, before or within the text.**

### Three syntax forms

| Form | Written | Meaning |
|---|---|---|
| Parenthesised | `\glow(12,1.5)` | all parameters explicit |
| Compact numeric | `\glow12` | single-parameter tags may drop the parentheses |
| Off | `\glow0` or `\glow(0)` | zero disables the effect |

### Animation

Almost all numeric parameters animate with `\t`:

```ass
{\glow(0)\t(0,1000,\glow(15,2))}fades up glowing
{\tear(0)\t(500,1500,\tear(50))}tears apart
```

---

## Glow

### 🆕 `\glow(radius[,strength])` — outer bloom

Cinematic bloom: 16-bit linear-light planes, three-radius gaussian stack, Reinhard tone mapping — highlights roll off naturally instead of clipping.

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| radius | px | — | glow radius in output pixels |
| strength | factor | 1.0 | exposure, applied before tone mapping |

```ass
{\glow(15)}          ← 15px default glow
{\glow(20,2.5)}      ← hot overexposed title flash
{\glow0}             ← off
```

### 🆕 `\glowc&HBBGGRR&` / `\glowa&HAA&` — glow colour / alpha

```ass
{\glow(15)\glowc&H00FFFF&}   ← yellow glow (ASS colours are BGR!)
{\glow(15)\glowa&H40&}       ← more transparent glow
```

### 🆕 `\iglow(radius[,strength])` — inner glow

The halo is clipped to the glyph interior — neon tube look. Same parameters as `\glow`; `\iglowc` / `\iglowa` override colour and alpha.

```ass
{\iglow(8,2)\1a&HFF&}        ← hide the fill, keep the inner-glow tube
{\iglow(5)\iglowc&H0000FF&}  ← red neon
```

[⬆ back to contents](#contents)

---

## Gradients and colour

### 🆕 `\vgrad(angle)` — linear gradient at any angle

Interpolates the four corner colours (see `\1vc` below) along the given angle.

```ass
{\1vc&H0000FF&,&H0000FF&,&H00FFFF&,&H00FFFF&\vgrad(90)}  ← red top, yellow bottom
```

### 🆕 `\rgrad(scale[,cx,cy])` — radial gradient

Interpolates outward from a centre point. `scale` scales the radius (>1 reaches outside the box), `cx/cy` the centre in UV (0.5 = centre).

### 🆕 `\mgrad(c1,c2[,c3,...])` — multi-stop gradient

2-8 colour stops spread along the active gradient direction (`\vgrad` angle or `\rgrad` radial; horizontal when neither is set).

```ass
{\mgrad(&HFF0000&,&H00FF00&,&H0000FF&)}        ← blue-green-red horizontal
{\mgrad(&H0000FF&,&HFFFFFF&,&H00FFFF&)\vgrad(90)}  ← vertical three-stop
```

### 🆕 `\hue(deg)` — hue rotation

Per-pixel hue rotation; saturation and lightness untouched. `\hue120` turns red green, `\hue-120` blue. Animate for rainbow flow:

```ass
{\hue(0)\t(\hue(360))}     ← full colour wheel over the line duration
```

### 🆕 `\posterize(levels)` — posterize

Quantises colours to `levels` steps (2-16) — retro poster / cel look.

### `\1vc(c1,c2,c3,c4)` / `\1va(a1,a2,a3,a4)` — corner colours / alphas (classic)

Four-corner interpolation for primary/secondary/border/shadow (`\2vc`-`\4vc`, `\2va`-`\4va`), order [TL, TR, BL, BR]. These feed `\vgrad`/`\rgrad`/`\mgrad`.

[⬆ back to contents](#contents)

---

## Blur and softening

### 🆕 `\shadblur(radius)` / `\bordblur(radius)` — per-layer feathering

Blurs **only** the shadow layer or the border layer while the body stays crisp — layered control the stock `\blur` cannot do. Additive with `\blur`.

```ass
{\bord3\shad4\bordblur(3)}        ← soft border, crisp body
{\shadblur(6)\shad3}              ← diffused drop shadow
```

### 🆕 `\mblur(angle,length)` — directional motion blur

```ass
{\mblur(0,30)}           ← horizontal speed smear
{\mblur(90,20)}          ← vertical fall
```

[⬆ back to contents](#contents)

---

## 3D and perspective

### 🆕 `\extrude(depth[,angle[,color[,fade]]])` — 3D extrusion

Stacks glyph copies at 1px steps along the direction, forming solid side faces.

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| depth | px | — | extrusion thickness, `\extrude0` off |
| angle | deg | 45 | direction (0=right, 90=down, screen coords) |
| color | ASS hex | -1 (shadow) | side colour override, e.g. `&H0000C0&` |
| fade | 0-100 | 100 | far-end brightness percent: 100=uniform, lower = darker far end |

```ass
{\extrude(12)}                        ← 45° shadow-colour extrusion
{\extrude(16,90,&H000080&,30)}        ← straight down, dark red, far end fades to 30% — classic shaded 3D side
{\extrude(0)\t(\extrude(20))}         ← growing extrusion
```

### 🆕 `\echo(count,dx,dy[,falloff])` — motion trail

Composites the fully rendered event (every effect included) at stepped integer offsets, alpha scaled by `falloff` per copy, behind the main copy.

```ass
{\echo(5,-8,0,0.6)\move(200,360,1080,360)}   ← trailing echoes while moving
```

### 🆕 `\persp(dist)` — true-perspective camera distance

Camera distance (output pixels) for `\frx`/`\fry` rotation projection. **Smaller = stronger perspective**; omitted keeps the stock near-orthogonal default.

```ass
{\fry60\persp(300)}        ← strong wide-angle distortion
```

### 🆕 `\pin(x1,y1,...,x4,y4)` — four-corner pin

Pins the line's four corners (clockwise from top-left) to four screen points via exact homography — **the correct way to match corner-pin tracked footage**.

```ass
{\pin(100,200,540,180,560,400,80,420)}   ← stick onto any quad plane
```

### 🆕 `\bevel(size[,strength])` — smooth bevel

Edge-slope highlight/shadow relief.

[⬆ back to contents](#contents)

---

## Layout and paths

### 🆕 `\arc(radius[,angle])` — arc text

Typesets along a circular arc. Positive radius arches upward, negative sag downward; `angle` the starting angle.

### 🆕 `\wave(amp,freq[,phase])` — sine wave baseline

`amp` amplitude px, `freq` wavelength px, `phase` degrees. Animate phase for flowing waves:

```ass
{\wave(8,150)\t(\wave(8,150,360))}   ← rolling wave
```

### 🆕 `\path(drawing)` — path text

Typesets along **any ASS vector drawing path** — the generalisation of `\arc`/`\wave`. `drawing` uses standard ASS draw commands (`m/l/b`) in output-pixel semantics. Glyph orientation follows the path tangent.

```ass
{\path(m 0 0 b 100 -80 200 80 300 0)}   ← along a bezier curve
```

### 🆕 `\cyl(radius[,angle[,speed]])` — cylinder text

Wraps the text around a cylinder: per-glyph depth bend + perspective shrink — **the cylinder-tracking solution**.

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| radius | px | — | cylinder radius |
| angle | deg | 0 | current rotation (animate this one number for manual tracking) |
| speed | deg/s | 0 | automatic constant spin — no per-frame splitting needed |

```ass
{\cyl(200,0,90)}              ← auto-spin at 90°/s
{\cyl(150,23.5)}              ← manual tracking: change one number per frame
{\cyl(180)\persp(400)}        ← combine with strong perspective
```

[⬆ back to contents](#contents)

## Image textures

### 🆕 `\1img(file[,x,y[,angle]])` — `\4img` — image fill

Fills text layers with a PNG instead of a flat colour (1=primary 2=secondary 3=border 4=shadow). **Line-level screen-space sampling**: the pattern stays fixed while text moves — correct texture semantics.

```ass
{\1img(texture.png)}              ← textured fill
{\1img(gold.png,0,0,45)}          ← rotated 45°
```

Relative paths resolve against the subtitle file's directory. `\imgscale(sx[,sy])` scales the sampling.

### 🆕 `\grain([amount])` — film grain

Per-pixel noise grain, analog film texture. amount 0-100 (bare tag = 20).

### 🆕 `\erode([amount[,seed]])` — erosion

Noise eats the glyph edges — moth-eaten / distressed print look. `seed` picks a different pattern.

[⬆ back to contents](#contents)

---

## Screen and signal

### 🆕 `\crt([mask[,scanline]])` — CRT tube

RGB aperture grille + scanlines — retro monitor texture.

```ass
{\crt()}               ← defaults
{\crt(0,100)}          ← pure scanlines
```

### 🆕 `\reflect([strength[,gap[,fade]]])` — reflection

Mirror reflection below the text. `strength` opacity percent, `gap` spacing px, `fade` falloff speed.

### 🆕 `\glitch([intensity[,speed]])` — signal glitch

Modern glitch: horizontal slice displacement + **red/blue chromatic split** (red leads, blue lags). `speed` controls jump frequency (0 = frozen frame).

```ass
{\glitch(80,12)}              ← heavy jumpy glitch
{\glitch(50,0)}               ← frozen glitch moment (poster look)
```

### 🆕 `\rgb(distance)` — RGB split

Whole-line red/blue channel offset — 3D-glasses / impact-frame energy.

[⬆ back to contents](#contents)

---

## Displacement and distortion

### 🆕 `\ripple([amp[,freq[,speed[,cx,cy]]]])` — water ripple

Sine shear: rows displace sideways as the wave travels — water-surface wobble. `speed` is **waves per second** (0 freezes, use 0.5~3). **Passing cx,cy (event-box UV 0~1) switches to radial mode**: circular ripples emanate from any center point.

```ass
\ripple(10,80,1.5)              <- fast large waves
\ripple(8,60,1,0.5,0.5)         <- radial: emanate from text center
\ripple(8,60,1,0,0)             <- radial: emanate from top-left corner
```

### 🆕 `\fur([amount[,speed]])` — fur edges

Edge fuzz — the interior stays intact, only the boundary goes hairy (edge-anchored displacement). `speed` > 0 makes the fur crawl.

### 🆕 `\mesh([amount[,cx,cy[,radius]]])` — radial lens distortion

Convex magnify / pinch lens — liquify, magnifying glass, funhouse mirror.

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| amount | number | 50 | positive = bulge magnify, negative = pinch, 0 = off |
| cx,cy | UV | 0.5,0.5 | lens centre inside the text box |
| radius | px | half the smaller box dimension | lens radius |

```ass
{\mesh(80)}                        ← centre bulge
{\mesh(-60)}                       ← centre pinch
{\mesh(0)\t(\mesh(100))}           ← lens appearing
```

[⬆ back to contents](#contents)

---

## Transitions

All three share the "amount is progress" semantics: **animating amount is the transition** — programmatic MV-title transitions.

### 🆕 `\particles([amount[,shape[,size[,angle[,spread[,stagger[,sizeend[,fade[,seed]]]]]]]]])` — particle system

Text turns into flying/gathering particles — a true particle engine
(unlike assemble's rigid grid shards). **Gather and scatter are the same
engine**: animating amount down to zero gathers, up scatters.

| Parameter | Type | Default | Meaning |
|---|---|---|---|
| amount | px | 60 | travel distance (0 = formed/off), `\t`-animated for transitions |
| shape | 0-3 | 0 | particle shape: 0 square, 1 circle, 2 star, 3 triangle |
| size | px | 4 | particle size at spawn |
| angle | deg | 90 | flight direction (0 = right, 90 = down) |
| spread | deg | 60 | direction fan (±spread/2) |
| stagger | 0-100 | 50 | vanish-time spread: higher = more staggered disappearing |
| sizeend | px | 2 | far-end size (shrinks/grows over travel) |
| fade | px | 30 | vanish window width (0 = never fade) |
| seed | number | 0 | particle randomness seed |

```ass
{\particles()}                                        ← default frozen scatter (poster look)
{\particles(80,2,5,90,60,50,2,30)\t(\particles(0,2,5,90,60,50,2,30))}   ← star particles gather in
{\particles(0,1,4)\t(\particles(120,1,4))}          ← circle particle scatter-out
{\particles(60,0,6,0,20)}                             ← square jet to the right
```

**Note**: repeat the design parameters at both ends of `\t` (ASS convention);
a static amount gives a frozen particle poster.

### 🆕 `\tear([amount[,seed[,count]]])` — paper tear

`count` jagged noise seams (1-8, default 1) cut the text into count+1 pieces fanning apart by `amount` pixels.

```ass
{\tear(30)}                              ← split down the middle
{\tear(40,0,3)}                          ← three seams, four pieces
{\tear(0)\t(500,1200,\tear(60))}         ← tears open after 0.5s
```

### 🆕 `\dissolve([amount[,seed[,size]]])` — block dissolve

Blocks vanish in noise order up to `amount` percent, with a soft edge band for an organic feel. `size` is the block edge in px.

```ass
{\dissolve(0)\t(\dissolve(100))}         ← full dissolve-out transition
```

### 🆕 `\assemble([amount[,seed[,size]]])` — shard scatter

Shatters the text into a grid of shards scattered up to `amount` pixels. **Animate down to zero for the classic gather-in opening**:

```ass
{\assemble(80)\t(\assemble(0))}          ← shards fly in and form the text
```

[⬆ back to contents](#contents)

---

## Mattes and clipping

### 🆕 `\matte[N]` / `\imatte[N]` — track matte

Marks the line as a **hidden matte source** clipping lines on layer+N (default +1) — cut one line's content with another line's shape.

```ass
Dialogue: 0,...,{\1img(texture.png)}content line (layer 0)
Dialogue: 1,...,{\matte1}MASK SHAPE (layer 1, invisible, clips the line below)
```

`\matte` keeps the inside, `\imatte` keeps the outside.

### 🆕 `\clipf(radius)` — feathered clip

`\clip` with a soft edge: the boundary feathers over `radius` px. Works with rectangle/vector/inverse clips.

[⬆ back to contents](#contents)

---

## Classic VSMod tags

Available in stock VSFilterMod as well (not new in this fork):

* `\jitter(left,right,up,down,period[,seed])` — per-glyph random jitter
* `\distort(x1,y1,x2,y2,x3,y3)` — triangle distortion (older, simplified `\pin`)
* `\mover(...)` — `\move` with alpha and rotation interpolation
* `\moves3` / `\moves4` / `\movevc` — multi-point / vector-path movement
* `\rnd` / `\rndx` / `\rndy` / `\rndz(val)` — per-glyph randomisation
* `\z(val)` / `\frs(deg)` / `\fsc(pct)` — depth / rotation / uniform scale
* `\kk(charcount[,d1...])` — character-granularity karaoke timing
* `\5img` / `\6img` / `\7img` — additional image fill layers

[⬆ back to contents](#contents)

---

## Recipe book

Copy-paste complete effects:

### 🎬 MV opening title

```ass
{\pos(640,360)\an5\fs72\bord2\3c&H000000&\assemble(120)\t(0,1200,\assemble(0))\glow(10)\t(1200,1800,\glow(18,2))}shards gather + glow rises
```

### 💥 Tear-apart exit

```ass
{\an5\pos(640,360)\fs80\tear(0)\t(800,1800,\tear(70))\t(1800,2400,\alpha&HFF&)}tear then fade
```

### 📺 Retro CRT surveillance

```ass
{\crt(70,60)\grain(15)\hue(-10)\glitch(30,6)}security footage texture
```

### 🌊 Water reflection lyrics

```ass
{\pos(640,500)\an5\reflect(50,2,60)\ripple(4,120,60)}reflection + gentle ripple
```

### 🎸 Glitch rock title

```ass
{\fs90\b1\glitch(70,10)\rgb(5)\posterize(5)}heavy glitch + split + posterize
```

### 🔮 3D extruded metal

```ass
{\fs80\b1\1img(brushed.png)\extrude(14,90,&H202020&,25)\bevel(2)\glow(4,0.8)}brushed metal + dark extrusion + bevel
```

### 🌀 Cylinder crawl (cylinder tracking)

```ass
{\pos(640,360)\cyl(220,0,60)\persp(500)}auto-spinning cylinder text
```

### 🌈 Rainbow flow gradient

```ass
{\mgrad(&H0000FF&,&H00FFFF&,&HFFFFFF&)\vgrad(45)\hue(0)\t(\hue(360))}flowing multi-colour gradient
```

[⬆ back to contents](#contents)

---

## FAQ

**Q: My tag does nothing?**
A: Check three things: ① braces must be **balanced** — an unclosed `{` disables the whole override block; ② a zero main parameter means off; ③ compact `\hue120` equals `\hue(120)`, but `\hue 120` (with a space) is invalid.

**Q: Which parameters animate with `\t`?**
A: Almost all numeric main parameters (amount/depth/radius/angle…). **Colour parameters do not** (same as stock `\c`). For tear/dissolve/assemble the amount animation *is* the transition progress.

**Q: What do omitted parameters mean?**
A: Omitted optional parameters **reset to defaults**, not to current values (the bevel/mblur convention). `\extrude(16)` resets angle to 45, colour to shadow, fade to 100.

**Q: Can effects stack?**
A: Yes. Displacement (ripple/fur/mesh), colour (hue/posterize) and glow effects stack freely; canvas effects (tear/dissolve/assemble/glitch/reflect/crt) composite in a fixed pipeline order.

**Q: Nothing shows in the Aegisub preview?**
A: Aegisub must be configured to use this renderer. Other renderers (libass etc.) ignore these private tags — the subtitle still displays, just without effects.

**Q: Performance?**
A: All effects are optimised for real-time per-frame rendering (noise caching, zero-displacement shortcuts, squared-radius early-outs). Per-pixel effects (crt/grain) cost the most at very large font sizes.

[⬆ back to contents](#contents)

---

## General parameter rules

1. **Colours are always ASS format** `&HBBGGRR&` (blue-green-red order! red is `&H0000FF&`); alphas `&HAA&` (00 = opaque, FF = transparent).
2. **Pixels**: lengths are **output pixels** (final video resolution), consistent with `\pos`/`\bord`.
3. **Angles**: degrees in screen coordinates (0 = right, 90 = down) unless noted.
4. **UV coordinates**: 0-1 relative (0.5 = centre) for in-box positioning like lens centres.
5. **Omitted means default**: optional parameters fall back to defaults; bare tags use built-in intensities.
6. **Zero means off**: a zero main parameter disables the effect bit-exactly.
7. **Compact form**: single-number tags accept `\tag123` for `\tag(123)`.

---

## Cheat sheet

### New in this fork (🆕 v1.6.0 – v1.33.0)

| Tag | Effect | One-liner |
|---|---|---|
| `\glow(radius[,strength])` | outer glow | cinematic bloom |
| `\glowc/\glowa` | glow colour/alpha | override glow tint |
| `\iglow(radius[,strength])` | inner glow | neon tube |
| `\vgrad(angle)` | linear gradient | any-angle four-corner |
| `\rgrad(scale[,cx,cy])` | radial gradient | centre-out |
| `\mgrad(c1,c2,...)` | multi-stop gradient | 2-8 stops |
| `\hue(deg)` | hue rotation | rainbow flow |
| `\posterize(levels)` | posterize | retro poster |
| `\shadblur/\bordblur(r)` | per-layer feather | blur only shadow/border |
| `\mblur(angle,len)` | motion blur | speed smear |
| `\extrude(d[,a[,c[,f]]])` | 3D extrusion | sides + colour + fade |
| `\echo(n,dx,dy[,fall])` | motion trail | ghost copies |
| `\persp(dist)` | true perspective | camera distance |
| `\pin(8 points)` | corner pin | homography tracking |
| `\bevel(size[,str])` | bevel | edge relief |
| `\arc(radius[,angle])` | arc text | circular layout |
| `\wave(amp,freq[,ph])` | wave text | sine baseline |
| `\path(drawing)` | path text | any bezier path |
| `\cyl(r[,a[,spd]])` | cylinder text | cylinder tracking |
| `\1img-\4img(f[,x,y[,a]])` | image fill | texture text |
| `\imgscale(sx[,sy])` | texture scale | sampling ratio |
| `\grain(amount)` | film grain | analog noise |
| `\erode(amount[,seed])` | erosion | distressed print |
| `\crt([m[,s]])` | CRT tube | grille + scanlines |
| `\reflect([s[,g[,f]]])` | reflection | mirror image |
| `\glitch([i[,spd]])` | glitch | slices + chromatic |
| `\rgb(dist)` | RGB split | channel offset |
| `\ripple([a[,f[,s]]])` | water ripple | row sine shear |
| `\fur([amt[,spd]])` | fur edges | edge fuzz |
| `\mesh([amt[,cx,cy[,r]]])` | lens distortion | bulge / pinch |
| `\particles(amt[,...])` | particles | shaped gather/scatter |
| `\tear([amt[,seed[,n]]])` | tear | multi-seam paper rip |
| `\dissolve([amt[,seed[,sz]]])` | dissolve | block vanish |
| `\assemble([amt[,seed[,sz]]])` | assemble | shard gather transition |
| `\matte[N]`/`\imatte[N]` | track matte | line clips line |
| `\clipf(radius)` | feathered clip | soft clip edge |

### Classic stock VSMod extensions

| Tag | Effect |
|---|---|
| `\jitter(l,r,u,d,period[,seed])` | per-glyph jitter |
| `\distort(x1,y1,x2,y2,x3,y3)` | triangle distortion |
| `\mover(...)` `\moves3/4(...)` `\movevc(...)` | extended movement |
| `\rnd/\rndx/\rndy/\rndz(val)` | randomisation |
| `\z(val)` `\frs(deg)` `\fsc(pct)` | depth / rotation / scale |
| `\kk(n[,d1...])` | character karaoke |
| `\1vc-\4vc` `\1va-\4va` | corner colours/alphas |
| `\5img-\7img` | extra image layers |

[⬆ back to contents](#contents)

---

> **Version**: this guide covers v1.33.0 (cross-platform) / v2.34.0.0 (Windows). Both editions are feature-identical and bit-exact synchronised.
> **Projects**: [cgyihai/VSFilterMod](https://github.com/cgyihai/VSFilterMod) · [cgyihai/VSFilterMod-Windows](https://github.com/cgyihai/VSFilterMod-Windows)


### 🆕 `\fill([prog[,dir[,mode[,speed[,feather]]]]])` — directional fill

Text fills progressively along a direction. `prog` percent filled (0-100);
`dir` 0 left-to-right / 1 right-to-left / 2 top-to-bottom / 3 bottom-to-top;
`mode` 0 colour sweep (filled part takes the secondary colour `\2c`, karaoke-style)
or 1 reveal (unfilled part hidden); `speed` auto-advance in percent/second
(0 = static, drive prog with `\t` instead); `feather` soft edge in pixels.
Bare `\fill` = sweep mode auto-fill (speed 25). `\fill(0)` disables.

```ass
{\fill()}                    <- karaoke-style auto sweep
{\fill(50,0,1)}              <- left half revealed
{\fill(0,2,1,40)}            <- auto reveal top-down at 40%/s
{\fill(0,0,1)\t(0,1000,\fill(100,0,1))}   <- \t-driven 1s reveal
{\fill(60,1,0,0,8)}          <- right-to-left sweep, 8px soft edge
```

The fill covers the whole event (body + border + shadow together).
`\t` interpolation is smooth per frame.

### 🆕 `\flip([dur[,stagger[,dir]]])` — per-character rotate-in

Characters flip in from edge-on to front one at a time (classic MV title entrance). dur per-character rotation time in centiseconds (default 30), stagger inter-character delay (cs, default 15), dir entry edge: 0 left / 1 right (vertical axis), 2 up / 3 down (horizontal axis). `\flip(0)` disables.

```ass
{\flip()}             <- default rotate-in from the left
{\flip(50,20,1)}      <- slow, from the right
{\flip(30,10,2)}      <- flip down from the top
```

### 🆕 `\cfade([dur[,stagger[,mode[,dir]]]])` — per-character fade

Characters fade in (mode 0, default) or out (mode 1) one at a time, sweeping left-to-right (dir 0) or right-to-left (dir 1). dur/stagger in centiseconds. `\cfade(0)` disables.

```ass
{\cfade()}              <- fade in one at a time
{\cfade(30,15,0,1)}     <- fade in sweeping right-to-left
{\cfade(25,12,1)}       <- fade out one at a time
```

### \inkbleed — Watercolor Ink Bleed 🆕

Ink bleeds outward along noise channels like watercolor on wet paper —
tendril edges that thin with distance.

| Parameter | Default | Description |
|---|---|---|
| amount | 10 | bleed radius px (0=off) |
| dir | 0 | tendril direction degrees |
| size | 8 | noise feature scale px |
| speed | 0 | auto-spread px/s (0 static) |
| seed | 0 | noise seed |

```
{\inkbleed(8)}ink         ← static bleed
{\inkbleed(2,0,8,15)}    ← spreads at 15px/s
```

### \smoke — Smoke Dissipate/Gather 🆕

Text breaks up and drifts downwind like smoke; animating amount with `\t`
rising dissipates, falling gathers. The wind constraint is the angle.

| Parameter | Default | Description |
|---|---|---|
| amount | 50 | percent dissolved (0 intact, 100 gone) |
| angle | 0 | wind direction degrees |
| speed | 20 | wind drift strength |
| turb | 8 | turbulence amplitude px |
| seed | 0 | noise seed |

```
{\smoke(50,90,30)}Smoke       ← half dissolved, drifting down
{\smoke(0)\t(\smoke(100))}   ← full dissipation animation
{\smoke(100)\t(\smoke(0))}   ← gathering from smoke
```

### \halftone — Print Halftone 🆕

Re-renders the ink as a rotated dot grid: each dot's AREA is proportional to
the local coverage (correct halftone area law) — solid ink prints near-solid
while anti-aliased edges break into shrinking dots.

| Parameter | Default | Description |
|---|---|---|
| size | 6 | cell pitch px (0=off) |
| angle | 45 | grid rotation degrees |
| shape | 0 | 0 circle, 1 square, 2 diamond, 3 line |
| density | 100 | dot area scale % (<100 thins, >100 overprints) |
| seed | 0 | per-cell size jitter seed |

```
{\halftone(5,45,0)}Hello       ← classic 45-degree round dots
{\halftone(6,15,1,70)}         ← square dots thinned
{\halftone(4,0,3)}             ← horizontal line screen
```

### \bevel enhanced — directional tinted emboss 🆕

`\bevel(size,strength[,angle[,hicol[,shcol]]])` adds angle (light direction deg, default 45), hicol/shcol (highlight/shadow tints, ASS hex).

### \ishad — inner shadow 🆕

| param | default | description |
|---|---|---|
| depth | - | depth 0-100 (0=off) |
| angle | 135 | shadow direction deg |
| dist | 3 | probe distance px |
| soft | 2 | softness px |

```
{\ishad(70,135,6,3)}Hello      ← inner shadow
```

### \contour — Nested contour lines 🆕

Reconstructs text as repeated contour lines following the outer silhouette.
Enclosed counters are treated as part of the silhouette, so O/0 becomes true
nested rings; interior reconstructed rings use the primary colour. Contour distances are supersampled to keep curved edges smooth rather than stair-stepped. The maximum
number of visible lines is geometrically limited by the glyph thickness.

| Parameter | Default | Description |
|---|---|---|
| width | 2 | line thickness px (0 disables; `\contour0` shorthand) |
| gap | 2 | transparent spacing between lines px |
| count | 4 | number of contour lines; 0 = unlimited |

```
{\contour(3,3,5)}2024       ← nested contour-line digits
{\contour(2,1,0)}TEXT       ← dense unlimited contours
{\contour(1,2,2)\t(\contour(4,2,2))}  ← animate line thickness
{\contour0}TEXT             ← disable (bit-exact normal text)
```

### \stripe — Parallel stripe fill 🆕

Fills the text silhouette with repeated parallel lines. Angle 0 makes
horizontal lines, 90 vertical lines, 45 diagonal lines. Count can limit the
number of centred stripes; mode selects transparent gaps or a solid
secondary-colour base for the classic two-colour striped-letter look.
Mode 1 samples `\2c` when `\stripe` is parsed, so place `\2c` before `\stripe` inside the override block.

| Parameter | Default | Description |
|---|---|---|
| width | 4 | stripe thickness px (0 disables; `\stripe0` shorthand) |
| gap | 4 | spacing between stripes px |
| angle | 45 | stripe direction degrees (0 horizontal, 90 vertical) |
| count | 0 | centred stripe count; 0 = unlimited |
| mode | 1 | 0 transparent gaps, 1 fill gaps with the secondary colour `\2c`; `\2a` controls base transparency |

```
{\2c&H000000&\stripe(5,4,45,0,1)}LINE   ← yellow stripes on black base if primary is yellow
{\stripe(6,6,0,0,0)}LINE                ← horizontal transparent-cut stripes
{\stripe(4,6,90,3,0)}LINE               ← three centred vertical stripes
{\stripe0}LINE                          ← disable (bit-exact normal text)
```

### \led — LED lamp-bead matrix 🆕

Reconstructs the event as discrete lamp beads, unlike `\crt` scanline modulation.
The captured ink is integrated over a cols×rows lattice spanning the event box;
each sufficiently covered cell lights one bead. Bead brightness follows the cell
coverage and its hue follows the local ink. A compact halo is built in.

| Parameter | Default | Description |
|---|---|---|
| cols | 32 | horizontal bead count across the event |
| rows | 16 | vertical bead count across the event |
| size | 0 (auto) | bead diameter px; smaller than the pitch leaves black gaps |
| shape | 0 | 0 round, 1 square |
| glow | -1 (auto) | built-in halo radius px; 0 disables it; `\glowc` tints it |
| edge | 0 | bead edge softness px; 0 is a hard edge, positive values restore a soft transition |

```
{\led(32,16,5,0)}LED       ← round beads, automatic halo
{\led(48,12,4,1)}LED       ← square beads, denser horizontally
{\led(24,16,4,0,0)}LED     ← halo disabled
{\led(24,16,4,0)\t(\led(24,16,8,0))}  ← animate bead size
{\led0}LED                 ← disable (bit-exact normal text)
```

### \pixel — Flat pixel-block mosaic 🆕

Reconstructs the event as crisp flat blocks rather than continuous ink. The
captured event is integrated over a lattice; each cell whose ink coverage reaches
`threshold` lights one uniformly coloured block. There is no halo, hot centre or
brightness shaping, so the result is the clean pixel-art/dot-matrix look rather
than an LED lamp.

| Parameter | Default | Description |
|---|---|---|
| size | 4 | block edge/diameter px; 0 disables (`\pixel0` shorthand) |
| shape | 1 | 0 round, 1 square (square is the default) |
| gap | 1 | minimum clear spacing px between blocks |
| cols | 0 (auto) | horizontal block count across the event ink box |
| rows | 0 (auto) | vertical block count across the event ink box |
| threshold | 20 | minimum cell ink coverage percent that lights a block |

With automatic counts the lattice pitch is exactly `size+gap`. With fixed
`cols`/`rows` the lattice is distributed across the event ink box and the drawn
block is shrunk when necessary to preserve the requested gap. Numeric parameters
support `\t` animation.

```
{\pixel}PIXEL                         ← square 4px blocks, automatic lattice
{\pixel(6,0,1)}PIXEL                  ← round blocks
{\pixel(4,1,2,24,8)}PIXEL             ← fixed 24x8 block count
{\pixel(3,1,1,0,0,5)\t(\pixel(7,1,1,0,0,5))}  ← animate block size
{\pixel0}PIXEL                        ← disable (bit-exact normal text)
```
