/*
 *	Copyright (C) 2003-2006 Gabest
 *	http://www.gabest.org
 *
 *  This Program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2, or (at your option)
 *  any later version.
 *
 *  This Program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with GNU Make; see the file COPYING.  If not, write to
 *  the Free Software Foundation, 675 Mass Ave, Cambridge, MA 02139, USA.
 *  http://www.gnu.org/copyleft/gpl.html
 *
 */

#include "../compat/vsfm_compat.h"
#include "../compat/det_float.h"
#include "../compat/det_math.h"
#include <cmath>
#include <math.h>
#include <time.h>
#include <algorithm>
#include <map>
#include <vector>
#include "RTS.h"
#include "vnoise.h"

/* There used to be a process-wide screen-compatible HDC here, with a refcount,
 * that every CMyFont was selected into -- the reason the header warned that
 * only one RTS could run at a time. Glyphs now come from vsfm::FontEngine,
 * which owns its own cache and locking. */

static long revcolor(long c)
{
    return ((c & 0xff0000) >> 16) + (c & 0xff00) + ((c & 0xff) << 16);
}

/* \glow is an output-pixel raster effect, like \blur: while it is parsed the
 * radius is in user pixels, and GetSubtitle scales it to the renderer's
 * eighth-pixel units. These helpers are only used after that scaling. */
static int EffectiveGlowRadius(const STSStyle& style)
{
    if(!(style.mod_glowRadius > 0) || !(style.mod_glowStrength > 0)) return 0;
    const double pixels = style.mod_glowRadius * (1.0 / 8.0);
    if(!(pixels > 0)) return 0;
    if(pixels >= 4096) return 4096;
    return (int)(pixels + 0.5);
}

static int GlowStrengthQ8(const STSStyle& style)
{
    if(!(style.mod_glowStrength > 0)) return 0;
    const double strength = style.mod_glowStrength > 64 ? 64 : style.mod_glowStrength;
    return (int)(strength * 256 + 0.5);
}

namespace
{

/* 8-bit emitter canvas. The rasterizer paints body/outline coverage into it
 * in the renderer's native inverted-alpha format; it is only the emitter
 * shape, the glow itself is computed in the 16-bit plane below. */
struct GlowCanvas
{
    int w = 0;
    int h = 0;
    std::vector<unsigned int>& pixels;
    SubPicDesc desc;

    GlowCanvas(int width, int height, std::vector<unsigned int>& storage)
        : w(width), h(height), pixels(storage)
    {
        pixels.assign((size_t)w * h, 0xff000000); // pixmix uses inverted alpha
        memset(&desc, 0, sizeof(desc));
        desc.w = w;
        desc.h = h;
        desc.bpp = 32;
        desc.pitch = w * 4;
        desc.bits = (BYTE*)pixels.data();
        desc.type = MSP_RGB32;
    }

    void ConvertToPremultipliedAlpha()
    {
        for(unsigned int& pixel : pixels)
        {
            const unsigned int alpha = 0xff - ((pixel >> 24) & 0xff);
            pixel = (pixel & 0x00ffffff) | (alpha << 24);
        }
    }
};

#ifdef _VSMOD // patch m016. track matte
/* Extract 6-bit coverage (0..64) from an inverted-alpha canvas, matching the
 * vector clip mask format so the matte can modulate per-pixel like any other
 * coverage source. Inverse mattes flip the coverage. */
static void ExtractMatteCoverage(const std::vector<unsigned int>& pixels, std::vector<BYTE>& coverage, bool inverse)
{
    const size_t n = pixels.size();
    coverage.resize(n);
    for(size_t i = 0; i < n; i++)
    {
        const unsigned int opacity = 0xff - (pixels[i] >> 24);
        unsigned int cov = (opacity + 2) >> 2;
        if(cov > 64) cov = 64;
        coverage[i] = (BYTE)(inverse ? 64 - cov : cov);
    }
}

/* Composite a matted event's offscreen canvas into the real frame, modulated
 * by the matte coverage. Both buffers are inverted-alpha premultiplied; the
 * matte scales both the color contribution and the coverage of each pixel,
 * which preserves the color ratio exactly for premultiplied content.
 * Clamped to bbox (the event's painted region) and the frame. */
/* \echo(count,dx,dy[,falloff]): composite the offscreen event canvas into the
 * frame shifted by an integer pixel offset with a uniform alpha scale. The
 * canvas is premultiplied with the inverted-alpha internal representation;
 * scaling both the colour contribution and the opacity preserves hue, exactly
 * like the matte modulation. scale256 is 0..256. */
static void CompositeEchoCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                int dx, int dy, int scale256, const CRect& bbox)
{
    if(bbox.IsRectEmpty() || scale256 <= 0) return;
    const int left = (std::max)(0, (int)bbox.left + dx);
    const int top = (std::max)(0, (int)bbox.top + dy);
    const int right = (std::min)((int)spd.w, (int)bbox.right + dx);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom + dy);
    for(int y = top; y < bottom; y++)
    {
        const unsigned int* srow = &scratch[(size_t)(y - dy) * spd.w];
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = left; x < right; x++)
        {
            const unsigned int spx = srow[x - dx];
            const unsigned int opacity = 0xff - (spx >> 24);
            if(!opacity) continue;
            const unsigned int sopacity = (opacity * scale256 + 128) >> 8;
            if(!sopacity) continue;
            const unsigned int sb = ((spx & 0xff) * scale256 + 128) >> 8;
            const unsigned int sg = (((spx >> 8) & 0xff) * scale256 + 128) >> 8;
            const unsigned int sr = (((spx >> 16) & 0xff) * scale256 + 128) >> 8;
            const unsigned int inv = 255 - sopacity;
            const unsigned int dpx = drow[x];
            unsigned int db = sb + ((dpx & 0xff) * inv + 127) / 255;
            unsigned int dg = sg + (((dpx >> 8) & 0xff) * inv + 127) / 255;
            unsigned int dr = sr + (((dpx >> 16) & 0xff) * inv + 127) / 255;
            unsigned int da = ((dpx >> 24) * inv + 127) / 255;
            if(db > 255) db = 255;
            if(dg > 255) dg = 255;
            if(dr > 255) dr = 255;
            drow[x] = db | (dg << 8) | (dr << 16) | (da << 24);
        }
    }
}

/* patch m037. displacement engine: backward-gather bilinear resampling of
 * the event canvas, composited over the frame with the same integer
 * premultiplied-over math as echo. du/dv are Q8 fixed-point displacements
 * (1/256 pixel) evaluated per pixel by the calling effect; out-of-bounds
 * samples read as transparent. All interpolation is integer fixed point,
 * bit-exact across platforms. */
static inline unsigned int GatherBilinear(const std::vector<unsigned int>& scratch,
                                          int w, int h, int sxq8, int syq8)
{
    const int ix = sxq8 >> 8;
    const int iy = syq8 >> 8;
    const int fx = sxq8 & 255;
    const int fy = syq8 & 255;
    unsigned int c00 = 0xff000000u, c10 = 0xff000000u, c01 = 0xff000000u, c11 = 0xff000000u;
    if(ix >= 0 && ix < w)
    {
        if(iy >= 0 && iy < h) c00 = scratch[(size_t)iy * w + ix];
        if(iy + 1 >= 0 && iy + 1 < h) c01 = scratch[(size_t)(iy + 1) * w + ix];
    }
    if(ix + 1 >= 0 && ix + 1 < w)
    {
        if(iy >= 0 && iy < h) c10 = scratch[(size_t)iy * w + ix + 1];
        if(iy + 1 >= 0 && iy + 1 < h) c11 = scratch[(size_t)(iy + 1) * w + ix + 1];
    }
    const unsigned int w00 = (256 - fx) * (256 - fy);
    const unsigned int w10 = fx * (256 - fy);
    const unsigned int w01 = (256 - fx) * fy;
    const unsigned int w11 = fx * fy;
    unsigned int out = 0;
    for(int ch = 0; ch < 4; ch++)
    {
        const unsigned int sh = ch * 8;
        const unsigned int v = ((c00 >> sh) & 0xff) * w00 + ((c10 >> sh) & 0xff) * w10
                             + ((c01 >> sh) & 0xff) * w01 + ((c11 >> sh) & 0xff) * w11;
        unsigned int b = (v + 32768) >> 16;
        if(b > 255) b = 255;
        out |= b << sh;
    }
    return out;
}

/* composite one resampled pixel over the frame pixel — echo math. */
static inline void OverPixel(unsigned int* drow, int dx, unsigned int spx)
{
    const unsigned int opacity = 0xff - (spx >> 24);
    if(!opacity) return;
    const unsigned int sb = spx & 0xff;
    const unsigned int sg = (spx >> 8) & 0xff;
    const unsigned int sr = (spx >> 16) & 0xff;
    const unsigned int inv = 255 - opacity;
    const unsigned int dpx = drow[dx];
    unsigned int db = sb + ((dpx & 0xff) * inv + 127) / 255;
    unsigned int dg = sg + (((dpx >> 8) & 0xff) * inv + 127) / 255;
    unsigned int dr = sr + (((dpx >> 16) & 0xff) * inv + 127) / 255;
    unsigned int da = ((dpx >> 24) * inv + 127) / 255;
    if(db > 255) db = 255;
    if(dg > 255) dg = 255;
    if(dr > 255) dr = 255;
    drow[dx] = db | (dg << 8) | (dr << 16) | (da << 24);
}

/* \ripple: horizontal shear displacement du = amp*sin(2*pi*(yrel/freq + phase)).
 * amp/freq are output pixels, phase in waves. The iteration region expands
 * by the amplitude so displaced ink is never clipped. */
static void CompositeRippleCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                  const CRect& bbox, double amp, double freq, double phaseWaves,
                                  double cxpx, double cypx)
{
    if(bbox.IsRectEmpty() || amp == 0 || freq == 0) return;
    const bool radial = cxpx > -1e300;
    const int margin = (int)(amp < 0 ? -amp : amp) + 2;
    const int left = (std::max)(0, (int)bbox.left - margin);
    const int right = (std::min)((int)spd.w, (int)bbox.right + margin);
    /* radial mode displaces vertically too, so the vertical margin must
     * match the horizontal one (linear shear keeps rows invariant). */
    const int vmargin = radial ? margin : 2;
    const int top = (std::max)(0, (int)bbox.top - vmargin);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom + vmargin);
    if(radial)
    {
        /* circular water ripple emanating from (cxpx,cypx): displacement
         * along the radial direction, magnitude amp*sin(2*pi*(r/freq - phase)).
         * sqrt and division are IEEE-exact; only sin needs the det wrapper. */
        for(int y = top; y < bottom; y++)
        {
            unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
            for(int x = left; x < right; x++)
            {
                const double dx = (double)x - cxpx;
                const double dy = (double)y - cypx;
                const double r = sqrt(dx * dx + dy * dy);
                unsigned int spx;
                if(r < 0.5)
                {
                    spx = GatherBilinear(scratch, spd.w, spd.h, x << 8, y << 8);
                }
                else
                {
                    const double theta = 2.0 * 3.14159265358979323846 * (r / freq - phaseWaves);
                    const double w = amp * vsfm::DetSin(theta) / r;
                    const int duq8 = (int)floor(dx * w * 256.0 + 0.5);
                    const int dvq8 = (int)floor(dy * w * 256.0 + 0.5);
                    spx = GatherBilinear(scratch, spd.w, spd.h, (x << 8) + duq8, (y << 8) + dvq8);
                }
                OverPixel(drow, x, spx);
            }
        }
        return;
    }
    for(int y = top; y < bottom; y++)
    {
        const double yrel = (double)(y - bbox.top);
        const double theta = 2.0 * 3.14159265358979323846 * (yrel / freq + phaseWaves);
        const double du = amp * vsfm::DetSin(theta);
        const int duq8 = (int)floor(du * 256.0 + 0.5);
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = left; x < right; x++)
        {
            const unsigned int spx = GatherBilinear(scratch, spd.w, spd.h, (x << 8) + duq8, y << 8);
            OverPixel(drow, x, spx);
        }
    }
}

/* \fur: noise-driven two-axis displacement with a 2-pixel lattice, the
 * shimmering edge fuzz emerging naturally because bilinear resampling of
 * the solid interior is a visual no-op. seed is time-quantised by caller. */
static void CompositeFurCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                               const CRect& bbox, int amountQ8, unsigned int seed)
{
    if(bbox.IsRectEmpty() || amountQ8 == 0) return;
    const int margin = (amountQ8 >> 8) + 2;
    const int left = (std::max)(0, (int)bbox.left - margin);
    const int right = (std::min)((int)spd.w, (int)bbox.right + margin);
    const int top = (std::max)(0, (int)bbox.top - margin);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom + margin);
    for(int y = top; y < bottom; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = left; x < right; x++)
        {
            /* edge anchoring: the displacement scales with the destination
             * pixel's non-solidness, so the fully opaque interior stays put
             * (no corrosion holes) while edges and the near exterior fuzz
             * outwards into hairs. */
            const unsigned int dorig = scratch[(size_t)y * spd.w + x];
            const unsigned int solidity = 0xff - (dorig >> 24); /* 255 solid interior */
            const unsigned int scale255 = 255 - solidity;
            if(scale255 == 0)
            {
                /* fully solid interior: zero displacement, exact identity. */
                OverPixel(drow, x, dorig);
                continue;
            }
            const int nx = vn_value(x, y, 1, seed);
            const int ny = vn_value(x, y, 1, seed + 0x9e37u);
            const int duq8 = (int)((nx - 128) * amountQ8 / 128 * (int)scale255 / 255);
            const int dvq8 = (int)((ny - 128) * amountQ8 / 128 * (int)scale255 / 255);
            const unsigned int spx = (duq8 == 0 && dvq8 == 0) ? dorig
                : GatherBilinear(scratch, spd.w, spd.h, (x << 8) + duq8, (y << 8) + dvq8);
            OverPixel(drow, x, spx);
        }
    }
}

/* \glitch: composite the event canvas with per-band horizontal slice
 * displacement, chromatic aberration and line dropout. Rows are grouped in
 * 2-pixel bands; a band is displaced when its noise passes the
 * intensity-scaled threshold, by a second noise channel scaled to
 * +/-maxdx, and dropped out entirely when a third channel falls below the
 * dropout threshold. Displaced bands split channels horizontally — red
 * leads the displacement direction, blue lags — the signature chromatic
 * aberration of modern glitch aesthetics. Backward-gather resampling
 * through the m037 displacement engine, so unshifted positions fall back
 * to the undisturbed source with no holes. seed is time-quantised by the
 * caller. */
static void CompositeGlitchCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                  const CRect& bbox, int intensity, unsigned int seed)
{
    if(bbox.IsRectEmpty() || intensity <= 0) return;
    const int maxdx = intensity * 40 / 100 > 0 ? intensity * 40 / 100 : 1;
    const int dthresh = 256 - intensity * 153 / 100;
    const int othresh = intensity * 30 / 100;
    /* chromatic aberration spread in Q8: scales with intensity, capped so
     * the fringes stay crisp rather than smearing into blur. */
    const int caq8 = intensity * 256 / 100 + 128; /* ~1-2 px at high intensity */
    const int margin = maxdx + 4;
    const int left = (std::max)(0, (int)bbox.left - margin);
    const int right = (std::min)((int)spd.w, (int)bbox.right + margin);
    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom);
    for(int y = top; y < bottom; y++)
    {
        const int band = y >> 1;
        if(vn_pixel(band, 7, seed) < othresh) continue; /* dropout line */
        int dxq8 = 0;
        if(vn_pixel(band, 0, seed) >= dthresh)
        {
            const int n2 = vn_pixel(band, 1, seed);
            dxq8 = ((n2 - 128) * maxdx / 128) << 8;
        }
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        const int yq8 = y << 8;
        if(dxq8 == 0)
        {
            /* undisplaced band: exact copy, no resampling cost. */
            for(int x = left; x < right; x++)
                OverPixel(drow, x, scratch[(size_t)y * spd.w + x]);
            continue;
        }
        const int sign = dxq8 >= 0 ? 1 : -1;
        const int cr_caq8 = caq8 * sign;
        for(int x = left; x < right; x++)
        {
            /* backward gather: the band content shifted by dxq8 lands here,
             * so sample the source at x+dx. chromatic split: red samples
             * slightly ahead of the shift, blue slightly behind. */
            const int base = (x << 8) + dxq8;
            const unsigned int spxG = GatherBilinear(scratch, spd.w, spd.h, base, yq8);
            const unsigned int spxR = GatherBilinear(scratch, spd.w, spd.h, base + cr_caq8, yq8);
            const unsigned int spxB = GatherBilinear(scratch, spd.w, spd.h, base - cr_caq8, yq8);
            /* merge: alpha/green from the centre sample, red/blue fringes
             * from the split samples. alpha uses the max so fringes do not
             * clip the silhouette. */
            unsigned int aG = spxG >> 24, aR = spxR >> 24, aB = spxB >> 24;
            unsigned int am = aG;
            if(aR < am) am = aR; /* inverted: smaller byte = more opaque */
            if(aB < am) am = aB;
            const unsigned int spx = (am << 24)
                | ((spxR & 0x00ff0000u))
                | (spxG & 0x0000ff00u)
                | (spxB & 0x000000ffu);
            OverPixel(drow, x, spx);
        }
    }
}

/* \mesh: radial lens distortion (bulge/pinch) through the displacement
 * engine. dst pixels inside the radius pull from positions displaced
 * towards/away from the centre by a smoothstep profile:
 *   positive amount = magnify (bulge), negative = pinch.
 * cx/cy are bbox-relative UV, radius output pixels (0 = half the smaller
 * bbox dimension). Pure radial symmetric field — the classic liquify
 * magnifier. */
static void CompositeMeshCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                const CRect& bbox, double amount, double cxu, double cyu, double radius)
{
    if(bbox.IsRectEmpty() || amount == 0) return;
    const double bw = (double)(bbox.right - bbox.left);
    const double bh = (double)(bbox.bottom - bbox.top);
    if(radius <= 0) radius = (bw < bh ? bw : bh) / 2.0;
    if(radius < 2) radius = 2;
    const double cxp = bbox.left + cxu * bw;
    const double cyp = bbox.top + cyu * bh;
    /* iterate the whole event bbox: the lens only bends inside its radius,
     * everything else passes through unchanged. */
    const int left = (std::max)(0, (int)bbox.left);
    const int right = (std::min)((int)spd.w, (int)bbox.right);
    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom);
    const double invr = 1.0 / radius;
    for(int y = top; y < bottom; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = left; x < right; x++)
        {
            const double dx = x - cxp;
            const double dy = y - cyp;
            const double r2 = dx * dx + dy * dy;
            if(r2 >= radius * radius)
            {
                /* outside the lens the event passes through unchanged. */
                const unsigned int dorig = scratch[(size_t)y * spd.w + x];
                if((dorig >> 24) != 0xff)
                    OverPixel(drow, x, dorig);
                continue;
            }
            const double r = sqrt(r2);
            /* smoothstep profile t = r/radius, k = amount scaled 0..1:
             * the source sample radius is r*(1 - k*(1-t)^2): positive k
             * pulls samples inward towards the centre so dst sees the
             * magnified interior. */
            const double t = r * invr;
            const double fall = (1.0 - t) * (1.0 - t);
            double k = amount * 0.01;
            if(k > 0.95) k = 0.95;
            if(k < -3.0) k = -3.0;
            const double scale = 1.0 - k * fall;
            const int srcq8x = (int)floor((cxp + dx * scale) * 256.0 + 0.5);
            const int srcq8y = (int)floor((cyp + dy * scale) * 256.0 + 0.5);
            const unsigned int spx = GatherBilinear(scratch, spd.w, spd.h, srcq8x, srcq8y);
            OverPixel(drow, x, spx);
        }
    }
}

/* patch m038. tear/dissolve/assemble — all composite the event canvas with
 * noise-driven piece decomposition. All are \t-animatable amount parameters:
 * the user controls the timing, the renderer evaluates the geometry. */

/* \tear: paper tear along jagged vertical seams. count seams sit at even
 * horizontal positions across the bbox, each jittered by value noise
 * (amplitude width/8 of the piece span, coherence lattice 5). The pieces
 * fan apart: seam gaps are amount/count each so the outermost pieces
 * separate by amount in total — piece i shifts (i - count/2)*amount/count
 * with count=1 reproducing the classic single-seam +/-amount/2. Display
 * intervals never overlap because shifts are monotonic in piece index;
 * backward gather walks the seam list per row. */
static void CompositeTearCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                const CRect& bbox, double amount, unsigned int seed, int count)
{
    if(bbox.IsRectEmpty() || amount == 0) return;
    if(count < 1) count = 1;
    if(count > 8) count = 8;
    const int bw = (int)(bbox.right - bbox.left);
    const int margin = (int)(amount < 0 ? -amount : amount) / 2 + 2;
    const int left = (std::max)(0, (int)bbox.left - margin);
    const int right = (std::min)((int)spd.w, (int)bbox.right + margin);
    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom);
    /* piece i shift in Q8: (i - count/2) * amount/count * 256 */
    int shiftq8[9];
    for(int i = 0; i <= count; i++)
        shiftq8[i] = (int)floor((i - count / 2.0) * amount / count * 256.0 + 0.5);
    const int halfq8_0 = shiftq8[0] < 0 ? -shiftq8[0] : shiftq8[0];
    (void)halfq8_0;
    for(int y = top; y < bottom; y++)
    {
        /* seam positions in source space: even spacing + noise jitter.
         * seam i (0..count-1) separates piece i from piece i+1. */
        int seams[8];
        for(int i = 0; i < count; i++)
        {
            const int bx = (int)bbox.left + (int)((long long)bw * (i + 1) / (count + 1));
            const int span = bw / (count + 1);
            const int noiseW = span / 8 > 2 ? span / 8 : 2;
            const int nv = vn_value(bx / 4 + i * 37, y, 5, seed + (unsigned int)i * 911u) - 128;
            seams[i] = bx + nv * noiseW / 128;
        }
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        const int yq8 = y << 8;
        for(int x = left; x < right; x++)
        {
            /* find the piece whose display interval covers x: piece i spans
             * source [seam[i-1], seam[i]) shifted by shiftq8[i]. boundary
             * sentinels: seam[-1] = -inf, seam[count] = +inf. */
            int piece = -1;
            int srcq8 = 0;
            for(int i = 0; i <= count; i++)
            {
                const int lo = (i == 0 ? left - (1 << 20) : ((seams[i - 1] << 8) + shiftq8[i]));
                const int hi = (i == count ? (1 << 20) : ((seams[i] << 8) + shiftq8[i]));
                const int xq8 = x << 8;
                if(xq8 >= lo && xq8 < hi)
                {
                    piece = i;
                    srcq8 = xq8 - shiftq8[i];
                    break;
                }
            }
            if(piece < 0) continue; /* the opened gap */
            const unsigned int spx = GatherBilinear(scratch, spd.w, spd.h, srcq8, yq8);
            OverPixel(drow, x, spx);
        }
    }
}

/* \particles: forward-scatter particle system. The event canvas is sampled
 * on a grid of `size` px cells; cells with ink spawn one particle carrying
 * the opacity-weighted average colour. Each particle flies from its home
 * cell centre along a noise-jittered direction fan (angle +/- spread/2) for
 * amount*reach pixels, shrinking from size toward sizeend over the first
 * 100px of travel and fading out inside a noise-staggered vanish window.
 * amount is the progress proxy in pixels: positive scatters, animating it
 * down to zero is the gather-in transition. Shapes: 0 square, 1 circle,
 * 2 four-point star, 3 triangle. All integer compositing; trig is confined
 * to one evaluation per particle per frame and rounded into Q8. */
static void CompositeParticlesCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                     const CRect& bbox, double amount, int shape, double size,
                                     double angle, double spread, double stagger, double sizeend,
                                     double fade, unsigned int seed)
{
    if(bbox.IsRectEmpty() || amount == 0) return;
    if(size < 1) size = 1;
    if(size > 32) size = 32;
    if(sizeend < 0.5) sizeend = 0.5;
    int g = (int)(size + 0.5);
    if(g < 1) g = 1;
    /* particle count cap: coarsen the grid past 8192 cells. */
    const int bw = (int)(bbox.right - bbox.left);
    const int bh = (int)(bbox.bottom - bbox.top);
    while(g < 64 && ((bw + g - 1) / g) * ((bh + g - 1) / g) > 8192)
        g++;
    const double erad = angle * (3.14159265358979323846 / 180.0);
    const double spreadrad = spread * (3.14159265358979323846 / 180.0);
    const int xmax = (int)spd.w, ymax = (int)spd.h;
    const double absamount = amount < 0 ? -amount : amount;
    for(int gy = 0; gy * g < bh; gy++)
    {
        for(int gx = 0; gx * g < bw; gx++)
        {
            /* average the cell in premultiplied space. */
            const int cx0 = (int)bbox.left + gx * g;
            const int cy0 = (int)bbox.top + gy * g;
            long long sb = 0, sg = 0, sr = 0, sa = 0;
            int cnt = 0;
            for(int yy = 0; yy < g; yy++)
            {
                const int sy = cy0 + yy;
                if(sy < 0 || sy >= ymax) continue;
                for(int xx = 0; xx < g; xx++)
                {
                    const int sx = cx0 + xx;
                    if(sx < 0 || sx >= xmax) continue;
                    const unsigned int px = scratch[(size_t)sy * xmax + sx];
                    const unsigned int opacity = 0xff - (px >> 24);
                    sb += (px & 0xff);
                    sg += ((px >> 8) & 0xff);
                    sr += ((px >> 16) & 0xff);
                    sa += opacity;
                    cnt++;
                }
            }
            if(!cnt || sa / cnt < 6) continue; /* empty cell: no particle */
            /* per-particle noise channels. */
            const int nDir = vn_pixel(gx * 7 + 1, gy * 7 + 3, seed);
            const int nReach = vn_pixel(gx * 5 + 11, gy * 5 + 7, seed + 0x51u);
            const int nTh = vn_pixel(gx * 3 + 5, gy * 3 + 13, seed + 0xa3u);
            const int nSpin = vn_pixel(gx * 9 + 2, gy * 9 + 6, seed + 0x39u);
            /* direction fan: angle +/- spread/2, jittered per particle. */
            const double theta = erad + ((double)(nDir - 128) / 128.0) * spreadrad * 0.5;
            const double dxu = vsfm::DetCos(theta), dyu = vsfm::DetSin(theta);
            const double reach = 0.35 + 0.65 * (double)nReach / 255.0;
            const double travel = amount * reach;
            const double hx = cx0 + g * 0.5, hy = cy0 + g * 0.5;
            const double px2 = hx + dxu * travel, py2 = hy + dyu * travel;
            /* size curve over the first 100px of travel. */
            double frac = (travel < 0 ? -travel : travel) / 100.0;
            if(frac > 1) frac = 1;
            const double csize = size + (sizeend - size) * frac;
            /* vanish window keyed on amount: visible until amount passes the
             * noise threshold within [0,stagger], then fades over `fade`
             * amount-units. fade<=0 never fades. */
            double alpha = 1.0;
            if(fade > 0)
            {
                const double th = (double)nTh / 255.0 * stagger;
                alpha = (th + fade - absamount) / fade;
                if(alpha > 1) alpha = 1;
                if(alpha <= 0) continue;
            }
            const int ascale = (int)(alpha * (double)(sa / cnt) + 0.5); /* 0..255 mean opacity x fade */
            if(ascale <= 0) continue;
            /* rasterize the shape with a 1px antialiased edge. per-pixel
             * math is double: only IEEE basic ops + sqrt, both correctly
             * rounded and bit-exact across platforms; the final coverage
             * is rounded once into integer compositing. */
            const double h = csize * 0.5;
            if(h < 0.6) continue;
            const int x0 = (int)floor(px2 - h - 1.0), x1 = (int)floor(px2 + h + 1.0);
            const int y0 = (int)floor(py2 - h - 1.0), y1 = (int)floor(py2 + h + 1.0);
            const int rot90 = nSpin & 3;
            const double pb = (double)sb / cnt, pg = (double)sg / cnt, pr = (double)sr / cnt;
            const double meanOp = (double)sa / cnt; /* 0..255 */
            for(int yy = y0; yy <= y1; yy++)
            {
                if(yy < 0 || yy >= ymax) continue;
                unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + yy * spd.pitch);
                for(int xx = x0; xx <= x1; xx++)
                {
                    if(xx < 0 || xx >= xmax) continue;
                    double dx = xx + 0.5 - px2;
                    double dy = yy + 0.5 - py2;
                    for(int r = 0; r < rot90; r++)
                    {
                        const double tmp = dx;
                        dx = -dy;
                        dy = tmp;
                    }
                    const double adx = dx < 0 ? -dx : dx;
                    const double ady = dy < 0 ? -dy : dy;
                    double edge; /* signed distance-ish to the shape boundary, px */
                    if(shape == 1)
                    {
                        edge = h - sqrt(dx * dx + dy * dy);
                    }
                    else if(shape == 2)
                    {
                        /* four-point star: radius modulated trig-free by
                         * |cos2theta| = |dx2-dy2|/(dx2+dy2); spikes on the
                         * axes, concave diagonals. */
                        const double d2 = dx * dx + dy * dy;
                        if(d2 < 1e-9)
                            edge = h;
                        else
                        {
                            double c2 = (dx * dx - dy * dy) / d2;
                            if(c2 < 0) c2 = -c2;
                            const double rr = h * (0.35 + 0.65 * c2);
                            edge = rr - sqrt(d2);
                        }
                    }
                    else if(shape == 3)
                    {
                        /* triangle, apex up: vertices (0,-h) (-0.9h,0.6h)
                         * (0.9h,0.6h); edge functions normalised to px. */
                        const double ax = 0.0, ay = -h;
                        const double bx = -0.9 * h, by = 0.6 * h;
                        const double cxv = 0.9 * h, cyv = 0.6 * h;
                        const double la = sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
                        const double lb = sqrt((cxv - bx) * (cxv - bx) + (cyv - by) * (cyv - by));
                        const double lc = sqrt((ax - cxv) * (ax - cxv) + (ay - cyv) * (ay - cyv));
                        const double c1 = ((bx - ax) * (dy - ay) - (by - ay) * (dx - ax)) / la;
                        const double c2 = ((cxv - bx) * (dy - by) - (cyv - by) * (dx - bx)) / lb;
                        const double c3 = ((ax - cxv) * (dy - cyv) - (ay - cyv) * (dx - cxv)) / lc;
                        /* winding-independent: inside when all signs agree. */
                        const double m1 = c1 < 0 ? -c1 : c1;
                        const double m2 = c2 < 0 ? -c2 : c2;
                        const double m3 = c3 < 0 ? -c3 : c3;
                        double mag = m1 < m2 ? m1 : m2;
                        if(m3 < mag) mag = m3;
                        const bool in1 = c1 >= 0, in2 = c2 >= 0, in3 = c3 >= 0;
                        edge = (in1 == in2 && in2 == in3) ? mag : -mag;
                    }
                    else
                    {
                        const double ex = h - adx;
                        const double ey = h - ady;
                        edge = ex < ey ? ex : ey;
                    }
                    double covf = edge + 0.5;
                    if(covf <= 0) continue;
                    if(covf > 1) covf = 1;
                    /* composite: premultiplied colour scales by coverage x
                     * travel alpha; opacity additionally by the cell mean. */
                    const double cscale = covf * alpha;
                    const unsigned int ob = (unsigned int)(pb * cscale + 0.5);
                    const unsigned int og = (unsigned int)(pg * cscale + 0.5);
                    const unsigned int orr = (unsigned int)(pr * cscale + 0.5);
                    const unsigned int opacity = (unsigned int)(meanOp * cscale + 0.5);
                    if(!opacity) continue;
                    const unsigned int spx = (ob > 255 ? 255 : ob) | ((og > 255 ? 255 : og) << 8)
                                           | ((orr > 255 ? 255 : orr) << 16) | ((0xff - opacity) << 24);
                    OverPixel(drow, xx, spx);
                }
            }
        }
    }
}

/* \dissolve: blocks vanish in noise order. amount is the percent dissolved:
 * a block is visible when its noise byte scaled to percent >= amount. */
/* patch m051. \inkbleed: watercolor bleed. Ink spreads outward through a
 * noise gate: iterative 3x3 dilation steps, each step only invading pixels
 * whose noise value falls below the step threshold, so the boundary advances
 * in organic tendrils rather than a uniform rim. Directional bias compresses
 * the noise across the bleed direction so tendrils run along it. Each step
 * attenuates opacity (water on paper thins the pigment). amount = bleed
 * radius in px, speed auto-grows the radius in px/s. */
static void ModulateInkbleedCanvas(std::vector<unsigned int>& canvas, int w, int h,
                                   const CRect& bbox, double amount, double dir,
                                   double bsize, double seed)
{
    if(bbox.IsRectEmpty() || amount < 0.5) return;
    if(amount > 48) amount = 48;
    const int pad = (int)amount + 3;
    const int x0 = (std::max)(0, (int)bbox.left - pad);
    const int x1 = (std::min)((int)w, (int)bbox.right + pad);
    const int y0 = (std::max)(0, (int)bbox.top - pad);
    const int y1 = (std::min)((int)h, (int)bbox.bottom + pad);
    const int rw = x1 - x0, rh = y1 - y0;
    if(rw <= 0 || rh <= 0) return;
    const unsigned int sd = 0x93e7u + (unsigned int)(seed + 0.5) * 131u;
    int shift = 1;
    while((1 << (shift + 1)) <= (int)(bsize < 2 ? 2 : bsize) && shift < 6) shift++;
    const double rad = dir * 3.14159265358979323846 / 180.0;
    const double ca = vsfm::DetCos(rad), sa = vsfm::DetSin(rad);
    /* copy the working region */
    std::vector<unsigned int> cur((size_t)rw * rh), nxt((size_t)rw * rh);
    for(int y = 0; y < rh; y++)
        for(int x = 0; x < rw; x++)
            cur[(size_t)y * rw + x] = canvas[(size_t)(y0 + y) * w + x0 + x];
    const int steps = (int)(amount + 0.5);
    for(int step = 0; step < steps; step++)
    {
        nxt = cur;
        /* opacity attenuation per step: later rings are thinner */
        const double ringfrac = 1.0 - (double)step / (steps > 0 ? steps : 1) * 0.55;
        for(int y = 1; y < rh - 1; y++)
        {
            for(int x = 1; x < rw - 1; x++)
            {
                unsigned int& dst = nxt[(size_t)y * rw + x];
                if((dst >> 24) != 0xff) continue; /* already has ink */
                /* noise gate: anisotropic coords — compress across the bleed
                 * direction so tendrils stretch along it. */
                const double ux = (x0 + x) * ca + (y0 + y) * sa;
                const double vx = -(x0 + x) * sa + (y0 + y) * ca;
                const int nv = vn_value((int)(ux), (int)(vx * 2.4), shift, sd);
                if(nv > 70 + step * 18) continue; /* tendrils advance along low-noise channels */
                /* invade from the strongest neighbour */
                unsigned int best = 0xff000000;
                int bestop = 0;
                for(int dy = -1; dy <= 1; dy++)
                    for(int dx = -1; dx <= 1; dx++)
                    {
                        const unsigned int spx = cur[(size_t)(y + dy) * rw + x + dx];
                        const int op = 0xff - (int)(spx >> 24);
                        if(op > bestop) { bestop = op; best = spx; }
                    }
                if(bestop <= 0) continue;
                const int so = (int)(bestop * ringfrac * 0.72);
                if(so <= 0) continue;
                const unsigned int r8 = (best & 0xff) * so / bestop;
                const unsigned int g8 = ((best >> 8) & 0xff) * so / bestop;
                const unsigned int b8 = ((best >> 16) & 0xff) * so / bestop;
                dst = ((0xff - (unsigned int)so) << 24) | (b8 << 16) | (g8 << 8) | r8;
            }
        }
        cur = nxt;
    }
    for(int y = 0; y < rh; y++)
        for(int x = 0; x < rw; x++)
        {
            const unsigned int npx = cur[(size_t)y * rw + x];
            if((npx >> 24) != 0xff)
                canvas[(size_t)(y0 + y) * w + x0 + x] = npx;
        }
}

/* patch m051. \smoke: wind-driven dissolution. Pixels are displaced along the
 * wind direction increasingly with amount plus turbulence wobble, and fade out
 * where a noise threshold passes — the body breaks up drifting downwind like
 * smoke. amount percent (0 intact, 100 fully gone): animate with \t — rising
 * dissipates, falling gathers. speed scales the wind drift, turb the turbulence
 * amplitude in px. */
static void ModulateSmokeCanvas(std::vector<unsigned int>& canvas, int w, int h,
                                const CRect& bbox, double amount, double angle,
                                double speed, double turb, double seed)
{
    if(bbox.IsRectEmpty() || amount <= 0) return;
    if(amount > 100) amount = 100;
    const int pad = (int)(speed * amount / 100.0 * 0.05 + turb + 4);
    const int x0 = (std::max)(0, (int)bbox.left - pad);
    const int x1 = (std::min)((int)w, (int)bbox.right + pad);
    const int y0 = (std::max)(0, (int)bbox.top - pad);
    const int y1 = (std::min)((int)h, (int)bbox.bottom + pad);
    const int rw = x1 - x0, rh = y1 - y0;
    if(rw <= 0 || rh <= 0) return;
    const unsigned int sd = 0x2b51u + (unsigned int)(seed + 0.5) * 131u;
    /* source copy */
    std::vector<unsigned int> srcpx((size_t)rw * rh);
    for(int y = 0; y < rh; y++)
        for(int x = 0; x < rw; x++)
            srcpx[(size_t)y * rw + x] = canvas[(size_t)(y0 + y) * w + x0 + x];
    /* clear the region then forward-scatter */
    for(int y = 0; y < rh; y++)
        for(int x = 0; x < rw; x++)
            canvas[(size_t)(y0 + y) * w + x0 + x] = 0xff000000;
    const double rad = angle * 3.14159265358979323846 / 180.0;
    const double wx = vsfm::DetCos(rad), wy = vsfm::DetSin(rad);
    const double drift = speed * amount / 100.0 * 0.05;
    const double fadebase = amount / 100.0;
    for(int y = 0; y < rh; y++)
    {
        for(int x = 0; x < rw; x++)
        {
            const unsigned int spx = srcpx[(size_t)y * rw + x];
            const unsigned int opacity = 0xff - (spx >> 24);
            if(!opacity) continue;
            /* noise-driven breakup: high-noise regions dissolve first */
            const int nv = vn_value(x0 + x, y0 + y, 3, sd);
            const double local = fadebase * (0.55 + nv / 255.0 * 0.9);
            if(local >= 1.0) continue; /* fully dissolved */
            double keep = 1.0 - local;
            if(keep <= 0) continue;
            /* displacement: wind drift scaled by noise + turbulence wobble */
            const double wob1 = (vn_value(x0 + x, y0 + y, 2, sd + 31u) - 128) / 128.0;
            const double wob2 = (vn_value(x0 + x, y0 + y, 2, sd + 77u) - 128) / 128.0;
            const double dx = wx * drift * (0.5 + nv / 255.0) + wob1 * turb * fadebase;
            const double dy = wy * drift * (0.5 + nv / 255.0) + wob2 * turb * fadebase;
            const int tx = x + (int)(dx + (dx >= 0 ? 0.5 : -0.5));
            const int ty = y + (int)(dy + (dy >= 0 ? 0.5 : -0.5));
            if(tx < 0 || tx >= rw || ty < 0 || ty >= rh) continue;
            const unsigned int so = (unsigned int)(opacity * keep + 0.5);
            if(!so) continue;
            const unsigned int r8 = (spx & 0xff) * so / opacity;
            const unsigned int g8 = ((spx >> 8) & 0xff) * so / opacity;
            const unsigned int b8 = ((spx >> 16) & 0xff) * so / opacity;
            const unsigned int out = ((0xff - so) << 24) | (b8 << 16) | (g8 << 8) | r8;
            unsigned int& dst = canvas[(size_t)(y0 + ty) * w + x0 + tx];
            /* over-composite onto whatever landed there already */
            const unsigned int da = dst >> 24;
            if(da == 0xff) { dst = out; continue; }
            const unsigned int dop = 0xff - da;
            const unsigned int nop = so + dop * (255 - so) / 255;
            const auto blend = [](unsigned int sc, unsigned int dc, unsigned int sa, unsigned int da2, unsigned int na) -> unsigned int
            {
                return na ? (sc * sa + dc * da2 * (255 - sa) / 255) / na : 0;
            };
            const unsigned int nr8 = blend(r8, dst & 0xff, so, dop, nop);
            const unsigned int ng8 = blend(g8, (dst >> 8) & 0xff, so, dop, nop);
            const unsigned int nb8 = blend(b8, (dst >> 16) & 0xff, so, dop, nop);
            dst = ((0xff - nop) << 24) | ((nb8 & 0xff) << 16) | ((ng8 & 0xff) << 8) | (nr8 & 0xff);
        }
    }
}

/* patch m050. \halftone: print halftone screening. The ink is re-rendered as
 * a rotated dot grid: each cell keeps ink inside a dot whose AREA is
 * proportional to the local coverage (the correct halftone area law), so solid
 * ink prints near-solid and anti-aliased edges break into shrinking dots.
 * shape 0 circle / 1 square / 2 diamond / 3 line. density scales the dot area
 * (above 100 overprints, below thins). seed jitters per-cell dot size. */
static void ModulateHalftoneCanvas(std::vector<unsigned int>& canvas, int w, int h,
                                   const CRect& bbox, double cell, double angle, int shape,
                                   double density, double seed)
{
    if(bbox.IsRectEmpty() || cell < 2) return;
    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)h, (int)bbox.bottom);
    const int left = (std::max)(0, (int)bbox.left);
    const int right = (std::min)((int)w, (int)bbox.right);
    const double rad = angle * 3.14159265358979323846 / 180.0;
    const double ca = vsfm::DetCos(rad), sa = vsfm::DetSin(rad);
    const double half = cell / 2.0;
    const double area_scale = density / 100.0;
    const unsigned int sd = 0x77c1u + (unsigned int)(seed + 0.5) * 131u;
    for(int y = top; y < bottom; y++)
    {
        for(int x = left; x < right; x++)
        {
            unsigned int& px = canvas[(size_t)y * w + x];
            const unsigned int alpha = px >> 24;
            if(alpha == 0xff) continue;
            /* rotate into grid space */
            const double gx = x * ca + y * sa;
            const double gy = -x * sa + y * ca;
            /* cell-local coordinates in [-half, half) */
            double u = gx - floor(gx / cell) * cell - half;
            double v = gy - floor(gy / cell) * cell - half;
            /* coverage-derived dot radius: area proportional to coverage */
            const unsigned int cov = 0xff - alpha;
            double frac = cov / 255.0 * area_scale;
            if(frac > 1) frac = 1;
            /* per-cell radius jitter */
            const int cellx = (int)floor(gx / cell), celly = (int)floor(gy / cell);
            const double jit = (vn_pixel(cellx, celly, sd) - 128) / 128.0 * 0.15;
            const double r = half * 1.42 * sqrt(frac) * (1.0 + jit);
            double inside;
            if(shape == 1)
            {
                const double d = (u < 0 ? -u : u) > (v < 0 ? -v : v) ? (u < 0 ? -u : u) : (v < 0 ? -v : v);
                inside = r - d;
            }
            else if(shape == 2)
            {
                inside = r - ((u < 0 ? -u : u) + (v < 0 ? -v : v)) * 0.72;
            }
            else if(shape == 3)
            {
                inside = r - (v < 0 ? -v : v);
            }
            else
            {
                inside = r - sqrt(u * u + v * v);
            }
            /* 1px anti-aliased boundary ramp */
            double keep;
            if(inside <= -0.5) keep = 0;
            else if(inside >= 0.5) keep = 1;
            else keep = inside + 0.5;
            if(keep <= 0)
            {
                px = 0xff000000;
                continue;
            }
            if(keep < 1)
            {
                const unsigned int opacity = 0xff - alpha;
                const unsigned int so = (unsigned int)(opacity * keep + 0.5);
                const unsigned int r8 = (px & 0xff) * so / (opacity ? opacity : 1);
                const unsigned int g8 = ((px >> 8) & 0xff) * so / (opacity ? opacity : 1);
                const unsigned int b8 = ((px >> 16) & 0xff) * so / (opacity ? opacity : 1);
                px = ((0xff - so) << 24) | (b8 << 16) | (g8 << 8) | r8;
            }
        }
    }
}


/* patch m056. \contour: repeated inward contour-line reconstruction. The
 * captured event silhouette is converted to an exact Euclidean distance field
 * (distance to the nearest transparent pixel), then only periodic depth bands
 * are kept. This produces nested lines that follow the outer contour and any
 * interior holes of the glyph. width/gap are output pixels; count is the
 * number of visible bands (0 = unlimited). */
static void ContourEdt1D(std::vector<double>& f, std::vector<double>& d,
                         std::vector<int>& v, std::vector<double>& z, int n)
{
    const double INF = 1.0e20;
    int k = 0;
    v[0] = 0;
    z[0] = -INF;
    z[1] = INF;
    for(int q = 1; q < n; q++)
    {
        double s;
        for(;;)
        {
            const int vk = v[k];
            const double numerator = (f[q] + (double)q * q) - (f[vk] + (double)vk * vk);
            s = numerator / (2.0 * q - 2.0 * vk);
            if(s > z[k]) break;
            k--;
        }
        k++;
        v[k] = q;
        z[k] = s;
        z[k + 1] = INF;
    }
    k = 0;
    for(int q = 0; q < n; q++)
    {
        while(z[k + 1] < q) k++;
        const double dq = (double)q - v[k];
        d[q] = dq * dq + f[v[k]];
    }
}

static void ScaleCanvasPixel(unsigned int& px, double keep)
{
    if(keep >= 1.0) return;
    if(keep <= 0.0)
    {
        px = 0xff000000;
        return;
    }
    const int k255 = (int)(keep * 255.0 + 0.5);
    if(k255 <= 0)
    {
        px = 0xff000000;
        return;
    }
    if(k255 >= 255) return;
    const unsigned int opacity = 0xff - (px >> 24);
    const unsigned int so = opacity * k255 / 255;
    const unsigned int sb = (px & 0xff) * k255 / 255;
    const unsigned int sg = ((px >> 8) & 0xff) * k255 / 255;
    const unsigned int sr = ((px >> 16) & 0xff) * k255 / 255;
    px = ((0xff - so) << 24) | (sr << 16) | (sg << 8) | sb;
}

static double LineBandCoverage(double pos, double width)
{
    /* Linear one-pixel coverage ramp at both ideal band edges. */
    const double c0 = pos + 0.5;
    const double c1 = width - pos + 0.5;
    double keep = c0 < c1 ? c0 : c1;
    if(keep < 0) keep = 0;
    if(keep > 1) keep = 1;
    return keep;
}

static void ModulateContourCanvas(std::vector<unsigned int>& canvas, int w, int h,
                                  const CRect& bbox, double width, double gap,
                                  int count, COLORREF primary, BYTE primaryAlpha)
{
    if(bbox.IsRectEmpty() || width <= 0) return;
    if(width > 64) width = 64;
    if(gap < 0) gap = 0;
    if(gap > 64) gap = 64;
    if(count < 0) count = 0;
    if(count > 256) count = 256;
    const double pitch = width + gap;
    if(pitch <= 0) return;

    const int x0 = (std::max)(0, (int)bbox.left - 2);
    const int x1 = (std::min)((int)w, (int)bbox.right + 2);
    const int y0 = (std::max)(0, (int)bbox.top - 2);
    const int y1 = (std::min)((int)h, (int)bbox.bottom + 2);
    const int rw = x1 - x0, rh = y1 - y0;
    if(rw <= 0 || rh <= 0) return;

    /* Anti-aliased contour reconstruction: rasterise the coverage silhouette
     * at twice output resolution, threshold the interpolated coverage there,
     * compute the EDT on that finer grid, then average the four subpixel band
     * coverage samples back into each output pixel. The old output-resolution
     * binary EDT produced stair-stepped ring edges on curved glyph strokes. */
    const int SS = 2;
    const int hrw = rw * SS, hrh = rh * SS;
    const size_t hpix = (size_t)hrw * hrh;
    std::vector<unsigned char> solid(hpix), outside(hpix, 0), filled(hpix, 0);

    const auto sourceOpacity = [&](double sx, double sy) -> double
    {
        if(sx < 0) sx = 0;
        if(sy < 0) sy = 0;
        if(sx > rw - 1) sx = rw - 1;
        if(sy > rh - 1) sy = rh - 1;
        const int ix = (int)floor(sx), iy = (int)floor(sy);
        const int ix1 = ix + 1 < rw ? ix + 1 : ix;
        const int iy1 = iy + 1 < rh ? iy + 1 : iy;
        const double fx = sx - ix, fy = sy - iy;
        const unsigned int p00 = canvas[(size_t)(y0 + iy) * w + x0 + ix];
        const unsigned int p10 = canvas[(size_t)(y0 + iy) * w + x0 + ix1];
        const unsigned int p01 = canvas[(size_t)(y0 + iy1) * w + x0 + ix];
        const unsigned int p11 = canvas[(size_t)(y0 + iy1) * w + x0 + ix1];
        const double a00 = 0xff - (p00 >> 24), a10 = 0xff - (p10 >> 24);
        const double a01 = 0xff - (p01 >> 24), a11 = 0xff - (p11 >> 24);
        const double top = a00 + (a10 - a00) * fx;
        const double bot = a01 + (a11 - a01) * fx;
        return top + (bot - top) * fy;
    };
    for(int y = 0; y < hrh; y++)
    {
        for(int x = 0; x < hrw; x++)
        {
            const double sx = (x + 0.5) / SS - 0.5;
            const double sy = (y + 0.5) / SS - 0.5;
            solid[(size_t)y * hrw + x] = sourceOpacity(sx, sy) >= 128.0 ? 1 : 0;
        }
    }

    /* Treat enclosed counters as part of the outer silhouette on the fine grid. */
    std::vector<int> stack;
    const auto seedOutside = [&](int x, int y)
    {
        const size_t idx = (size_t)y * hrw + x;
        if(!solid[idx] && !outside[idx])
        {
            outside[idx] = 1;
            stack.push_back((int)idx);
        }
    };
    for(int x = 0; x < hrw; x++)
    {
        seedOutside(x, 0);
        seedOutside(x, hrh - 1);
    }
    for(int y = 0; y < hrh; y++)
    {
        seedOutside(0, y);
        seedOutside(hrw - 1, y);
    }
    while(!stack.empty())
    {
        const int idx = stack.back();
        stack.pop_back();
        const int x = idx % hrw;
        const int y = idx / hrw;
        if(x > 0) seedOutside(x - 1, y);
        if(x + 1 < hrw) seedOutside(x + 1, y);
        if(y > 0) seedOutside(x, y - 1);
        if(y + 1 < hrh) seedOutside(x, y + 1);
    }
    for(size_t i = 0; i < hpix; i++)
        filled[i] = solid[i] || !outside[i];

    const double BIGDIST = 1.0e10;
    std::vector<double> dt(hpix, 0.0);
    const int maxn = hrw > hrh ? hrw : hrh;
    std::vector<double> f((size_t)maxn), d((size_t)maxn), z((size_t)maxn + 1);
    std::vector<int> v((size_t)maxn);
    for(int x = 0; x < hrw; x++)
    {
        for(int y = 0; y < hrh; y++)
            f[y] = filled[(size_t)y * hrw + x] ? BIGDIST : 0.0;
        ContourEdt1D(f, d, v, z, hrh);
        for(int y = 0; y < hrh; y++)
            dt[(size_t)y * hrw + x] = d[y];
    }
    for(int y = 0; y < hrh; y++)
    {
        for(int x = 0; x < hrw; x++)
            f[x] = dt[(size_t)y * hrw + x];
        ContourEdt1D(f, d, v, z, hrw);
        for(int x = 0; x < hrw; x++)
            dt[(size_t)y * hrw + x] = d[x];
    }

    const int baseR = primary & 0xff;
    const int baseG = (primary >> 8) & 0xff;
    const int baseB = (primary >> 16) & 0xff;
    const int baseOpacity = 0xff - (int)primaryAlpha;

    for(int y = 0; y < rh; y++)
    {
        for(int x = 0; x < rw; x++)
        {
            unsigned int& px = canvas[(size_t)(y0 + y) * w + x0 + x];
            double keep = 0;
            bool anyFilled = false;
            for(int sy = 0; sy < SS; sy++)
            {
                for(int sx = 0; sx < SS; sx++)
                {
                    const int hx = x * SS + sx;
                    const int hy = y * SS + sy;
                    const size_t hidx = (size_t)hy * hrw + hx;
                    if(!filled[hidx]) continue;
                    anyFilled = true;
                    double depth = sqrt(dt[hidx]) / SS - 0.5;
                    if(depth < 0) depth = 0;
                    const double ringf = floor(depth / pitch);
                    const int ring = (int)ringf;
                    if(count == 0 || ring < count)
                    {
                        const double pos = depth - ringf * pitch;
                        if(pos <= width + 0.5)
                            keep += LineBandCoverage(pos, width);
                    }
                }
            }
            keep /= (double)(SS * SS);
            const unsigned int opacity = 0xff - (px >> 24);
            if(opacity)
            {
                ScaleCanvasPixel(px, keep);
                continue;
            }
            if(!anyFilled)
            {
                if((px >> 24) != 0xff) px = 0xff000000;
                continue;
            }
            if(keep <= 0 || baseOpacity <= 0) continue;
            const int op = (int)(baseOpacity * keep + 0.5);
            if(op <= 0) continue;
            const unsigned int pb = (unsigned int)(baseB * op / 255);
            const unsigned int pg = (unsigned int)(baseG * op / 255);
            const unsigned int pr = (unsigned int)(baseR * op / 255);
            px = ((0xff - (unsigned int)op) << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }
}

/* patch m056. \stripe: parallel-line fill clipped by the event silhouette.
 * width/gap are output pixels, angle is the line direction in degrees (0
 * horizontal, 90 vertical), count limits the number of centred stripes
 * (0 = unlimited). mode 0 cuts transparent gaps; mode 1 keeps the silhouette
 * opaque and paints the gaps in the secondary colour, matching the classic
 * two-colour striped-sign lettering look. */
static void ModulateStripeCanvas(std::vector<unsigned int>& canvas, int w, int h,
                                 const CRect& bbox, double width, double gap,
                                 double angle, int count, int mode,
                                 COLORREF secondary, BYTE secondaryAlpha)
{
    if(bbox.IsRectEmpty() || width <= 0) return;
    if(width > 128) width = 128;
    if(gap < 0) gap = 0;
    if(gap > 128) gap = 128;
    if(count < 0) count = 0;
    if(count > 256) count = 256;
    const double pitch = width + gap;
    if(pitch <= 0) return;

    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)h, (int)bbox.bottom);
    const int left = (std::max)(0, (int)bbox.left);
    const int right = (std::min)((int)w, (int)bbox.right);
    if(left >= right || top >= bottom) return;

    const double rad = angle * 3.14159265358979323846 / 180.0;
    /* u is the line direction; n is the normal across which stripes repeat. */
    const double ux = vsfm::DetCos(rad), uy = vsfm::DetSin(rad);
    const double nx = -uy, ny = ux;
    const double pc = (bbox.left + bbox.right) * 0.5 * nx
                    + (bbox.top + bbox.bottom) * 0.5 * ny;
    const int secR = secondary & 0xff;
    const int secG = (secondary >> 8) & 0xff;
    const int secB = (secondary >> 16) & 0xff;

    for(int y = top; y < bottom; y++)
    {
        for(int x = left; x < right; x++)
        {
            unsigned int& px = canvas[(size_t)y * w + x];
            const unsigned int opacity = 0xff - (px >> 24);
            if(!opacity) continue;
            const double q = x * nx + y * ny - pc;
            double pos = 0;
            bool valid = true;
            if(count > 0)
            {
                const double start = -0.5 * (count - 1) * pitch;
                const double rel = q - start + width * 0.5;
                const double indexf = floor(rel / pitch);
                const int index = (int)indexf;
                if(index < 0 || index >= count) valid = false;
                else pos = rel - indexf * pitch;
            }
            else
            {
                const double rel = q + width * 0.5;
                const double indexf = floor(rel / pitch);
                pos = rel - indexf * pitch;
            }
            double keep = 0;
            if(valid && pos <= width + 0.5)
                keep = LineBandCoverage(pos, width);

            if(mode == 0)
            {
                ScaleCanvasPixel(px, keep);
                continue;
            }
            if(keep >= 1.0) continue;
            /* Two-colour mode: interpolate both premultiplied rgb and opacity
             * between the secondary base and the original stripe. The base
             * follows \2a, so a fully transparent secondary colour really
             * leaves the gaps transparent instead of painting them opaque. */
            const int secOpacity = 0xff - (int)secondaryAlpha;
            const int baseOp = opacity * secOpacity / 255;
            const int tb = secB * baseOp / 255;
            const int tg = secG * baseOp / 255;
            const int tr = secR * baseOp / 255;
            const int b0 = (int)(px & 0xff);
            const int g0 = (int)((px >> 8) & 0xff);
            const int r0 = (int)((px >> 16) & 0xff);
            int opn = (int)(baseOp + ((int)opacity - baseOp) * keep + 0.5);
            int bn = (int)(tb + (b0 - tb) * keep + 0.5);
            int gn = (int)(tg + (g0 - tg) * keep + 0.5);
            int rn = (int)(tr + (r0 - tr) * keep + 0.5);
            if(opn < 0) opn = 0; if(opn > 255) opn = 255;
            if(bn < 0) bn = 0; if(bn > 255) bn = 255;
            if(gn < 0) gn = 0; if(gn > 255) gn = 255;
            if(rn < 0) rn = 0; if(rn > 255) rn = 255;
            px = ((0xff - (unsigned int)opn) << 24) | ((unsigned int)rn << 16) | ((unsigned int)gn << 8) | (unsigned int)bn;
        }
    }
}

/* patch m055. LED matrix/lamp-bead reconstruction. The captured event is
 * integrated over a cols x rows lattice spanning its ink box; every cell that
 * carries enough coverage is redrawn as one round or square lamp bead. Bead
 * brightness follows the cell coverage, while the hue is the opacity-weighted
 * mean colour of that cell. A compact two-pass halo is drawn first and the hot
 * bead cores over it, giving the traffic-light LED look without routing the
 * effect through the continuous-tone \glow pipeline. */
static int LedGridCount(double v)
{
    int n = (int)floor(v + 0.5);
    if(v > 0 && n < 1) n = 1;
    if(n < 0) n = 0;
    if(n > 256) n = 256;
    return n;
}

static double LedBeadSize(const CRect& bbox, int cols, int rows, double size)
{
    if(size > 0)
    {
        if(size < 0.5) return 0.5;
        if(size > 128) return 128;
        return size;
    }
    const double cw = (double)(bbox.right - bbox.left) / (cols > 0 ? cols : 1);
    const double ch = (double)(bbox.bottom - bbox.top) / (rows > 0 ? rows : 1);
    double autoSize = (cw < ch ? cw : ch) * 0.72;
    if(autoSize < 1.0) autoSize = 1.0;
    if(autoSize > 128.0) autoSize = 128.0;
    return autoSize;
}

static double LedGlowRadius(double beadSize, double glow)
{
    if(glow < 0) return beadSize * 1.35; /* automatic built-in halo */
    if(glow <= 0) return 0;
    return glow > 128 ? 128 : glow;
}

static void ModulateLedCanvas(std::vector<unsigned int>& canvas, int w, int h,
                              const CRect& bbox, int cols, int rows,
                              double beadSize, int shape, double glowRadius, double edgeSoft,
                              bool useGlowColor, COLORREF glowColor)
{
    if(bbox.IsRectEmpty() || cols <= 0 || rows <= 0 || beadSize <= 0) return;
    const double bw = (double)(bbox.right - bbox.left);
    const double bh = (double)(bbox.bottom - bbox.top);
    if(bw <= 0 || bh <= 0) return;
    const double cellW = bw / cols;
    const double cellH = bh / rows;
    if(cellW <= 0 || cellH <= 0) return;

    const int pad = (int)ceil(beadSize * 0.5 + glowRadius + 2.0);
    const int x0 = (std::max)(0, (int)bbox.left - pad);
    const int x1 = (std::min)((int)w, (int)bbox.right + pad);
    const int y0 = (std::max)(0, (int)bbox.top - pad);
    const int y1 = (std::min)((int)h, (int)bbox.bottom + pad);
    if(x1 <= x0 || y1 <= y0) return;

    struct LedSample
    {
        LedSample() : sumA(0), sumB(0), sumG(0), sumR(0) {}
        double sumA, sumB, sumG, sumR;
    };
    struct LedCell
    {
        LedCell() : bright(0), b(0), g(0), r(0) {}
        double bright, b, g, r;
    };
    const size_t cellCount = (size_t)cols * rows;
    std::vector<LedSample> sums(cellCount);

    const int sx0 = (std::max)(0, (int)bbox.left);
    const int sx1 = (std::min)((int)w, (int)bbox.right);
    const int sy0 = (std::max)(0, (int)bbox.top);
    const int sy1 = (std::min)((int)h, (int)bbox.bottom);
    for(int y = sy0; y < sy1; y++)
    {
        int cj = (int)((y - bbox.top) * rows / bh);
        if(cj < 0) cj = 0;
        if(cj >= rows) cj = rows - 1;
        for(int x = sx0; x < sx1; x++)
        {
            const unsigned int spx = canvas[(size_t)y * w + x];
            const unsigned int op = 0xff - (spx >> 24);
            if(!op) continue;
            int ci = (int)((x - bbox.left) * cols / bw);
            if(ci < 0) ci = 0;
            if(ci >= cols) ci = cols - 1;
            LedSample& cell = sums[(size_t)cj * cols + ci];
            cell.sumA += op;
            cell.sumB += spx & 0xff;
            cell.sumG += (spx >> 8) & 0xff;
            cell.sumR += (spx >> 16) & 0xff;
        }
    }

    std::vector<LedCell> cells(cellCount);
    std::vector<int> active;
    const double cellArea = cellW * cellH;
    for(size_t i = 0; i < cellCount; i++)
    {
        const LedSample& s = sums[i];
        if(s.sumA <= 0) continue;
        double cov = s.sumA / (cellArea * 255.0);
        if(cov > 1) cov = 1;
        if(cov < 0.015) continue; /* tiny slivers do not light a lamp */
        LedCell out;
        out.bright = sqrt(cov);
        out.b = s.sumB * 255.0 / s.sumA;
        out.g = s.sumG * 255.0 / s.sumA;
        out.r = s.sumR * 255.0 / s.sumA;
        if(out.b > 255) out.b = 255;
        if(out.g > 255) out.g = 255;
        if(out.r > 255) out.r = 255;
        cells[i] = out;
        active.push_back((int)i);
    }

    /* LED is a replacement reconstruction: clear the continuous-tone source in
     * the whole affected region, then emit only beads and their halo. */
    for(int y = y0; y < y1; y++)
        for(int x = x0; x < x1; x++)
            canvas[(size_t)y * w + x] = 0xff000000;

    const auto emitPixel = [&](int x, int y, double opacity, double ub, double ug, double ur)
    {
        if(opacity <= 0) return;
        if(opacity > 255) opacity = 255;
        const unsigned int op = (unsigned int)(opacity + 0.5);
        if(!op) return;
        if(ub < 0) ub = 0; if(ub > 255) ub = 255;
        if(ug < 0) ug = 0; if(ug > 255) ug = 255;
        if(ur < 0) ur = 0; if(ur > 255) ur = 255;
        const unsigned int pb = (unsigned int)(ub * op / 255.0 + 0.5);
        const unsigned int pg = (unsigned int)(ug * op / 255.0 + 0.5);
        const unsigned int pr = (unsigned int)(ur * op / 255.0 + 0.5);
        const unsigned int spx = (pb > 255 ? 255 : pb)
                               | ((pg > 255 ? 255 : pg) << 8)
                               | ((pr > 255 ? 255 : pr) << 16)
                               | ((0xff - op) << 24);
        OverPixel(&canvas[(size_t)y * w], x, spx);
    };

    const double beadR = beadSize * 0.5;
    const bool square = (shape == 1);

    /* Pass 1: halo. It is deliberately simple and local: circular falloff from
     * each lamp, normally in the lamp colour, optionally tinted by \glowc. */
    if(glowRadius > 0)
    {
        const double totalR = beadR + glowRadius;
        for(size_t ai = 0; ai < active.size(); ai++)
        {
            const int idx = active[ai];
            const int ci = idx % cols;
            const int cj = idx / cols;
            const LedCell& cell = cells[(size_t)idx];
            const double cx = bbox.left + (ci + 0.5) * cellW;
            const double cy = bbox.top + (cj + 0.5) * cellH;
            double hb = cell.b, hg = cell.g, hr = cell.r;
            if(useGlowColor)
            {
                hr = glowColor & 0xff;
                hg = (glowColor >> 8) & 0xff;
                hb = (glowColor >> 16) & 0xff;
            }
            const int gx0 = (std::max)(x0, (int)floor(cx - totalR - 0.5));
            const int gx1 = (std::min)(x1, (int)ceil(cx + totalR + 0.5));
            const int gy0 = (std::max)(y0, (int)floor(cy - totalR - 0.5));
            const int gy1 = (std::min)(y1, (int)ceil(cy + totalR + 0.5));
            for(int y = gy0; y < gy1; y++)
            {
                const double dy = y + 0.5 - cy;
                for(int x = gx0; x < gx1; x++)
                {
                    const double dx = x + 0.5 - cx;
                    const double d = sqrt(dx * dx + dy * dy);
                    if(d >= totalR) continue;
                    const double t = d / totalR;
                    const double fall = (1.0 - t) * (1.0 - t);
                    emitPixel(x, y, cell.bright * fall * 132.0, hb, hg, hr);
                }
            }
        }
    }

    /* Pass 2: hot lamp cores. A small white-hot centre component keeps the
     * beads looking like emitted light rather than flat halftone ink. */
    for(size_t ai = 0; ai < active.size(); ai++)
    {
        const int idx = active[ai];
        const int ci = idx % cols;
        const int cj = idx / cols;
        const LedCell& cell = cells[(size_t)idx];
        const double cx = bbox.left + (ci + 0.5) * cellW;
        const double cy = bbox.top + (cj + 0.5) * cellH;
        const int bx0 = (std::max)(x0, (int)floor(cx - beadR - 0.5));
        const int bx1 = (std::min)(x1, (int)ceil(cx + beadR + 0.5));
        const int by0 = (std::max)(y0, (int)floor(cy - beadR - 0.5));
        const int by1 = (std::min)(y1, (int)ceil(cy + beadR + 0.5));
        for(int y = by0; y < by1; y++)
        {
            const double dy = y + 0.5 - cy;
            const double ady = dy < 0 ? -dy : dy;
            for(int x = bx0; x < bx1; x++)
            {
                const double dx = x + 0.5 - cx;
                const double adx = dx < 0 ? -dx : dx;
                const double dist = square ? (adx > ady ? adx : ady) : sqrt(dx * dx + dy * dy);
                const double edge = beadR - dist;
                double covf;
                if(edgeSoft <= 0)
                {
                    covf = edge >= 0 ? 1.0 : 0.0;
                }
                else
                {
                    covf = (edge + edgeSoft * 0.5) / edgeSoft;
                }
                if(covf <= 0) continue;
                if(covf > 1) covf = 1;
                double centreT = beadR > 0 ? dist / beadR : 1.0;
                if(centreT > 1) centreT = 1;
                double hot = 1.0 - centreT;
                hot *= hot;
                const double intensity = cell.bright * (0.72 + 0.28 * (1.0 - centreT));
                const double white = cell.bright * 0.30 * hot;
                const double ub = cell.b * intensity + 255.0 * white;
                const double ug = cell.g * intensity + 255.0 * white;
                const double ur = cell.r * intensity + 255.0 * white;
                const double opacity = 255.0 * covf * (0.65 + 0.35 * cell.bright);
                emitPixel(x, y, opacity, ub, ug, ur);
            }
        }
    }
}


/* patch m058. \pixel: flat pixel-block reconstruction. The captured event is
 * integrated over a lattice and every sufficiently covered cell is redrawn as
 * one flat square or round block. Unlike LED there is no halo, hot centre or
 * brightness shaping: the effect is the crisp mosaic/dot-matrix look. In the
 * automatic lattice the pitch is size+gap; fixed cols/rows instead distribute
 * the lattice across the event ink box, and the drawn block is shrunk when
 * necessary to preserve the requested clear gap. */
static void PixelLatticeAxis(double origin, double span, double basePitch, int fixedCount,
                             double& start, double& pitch, int& count)
{
    if(fixedCount > 0)
    {
        count = fixedCount;
        pitch = span / count;
        start = origin;
        return;
    }
    pitch = basePitch >= 1.0 ? basePitch : 1.0;
    count = (int)ceil(span / pitch);
    if(count < 1) count = 1;
    if(count > 256)
    {
        count = 256;
        pitch = span / count;
        start = origin;
        return;
    }
    /* Centre the exact-pitch lattice on the ink box. The first and last cell
     * centres stay inside the box while the lattice as a whole may overhang
     * the continuous ink slightly; that overhang is part of the replacement. */
    start = origin + (span - count * pitch) * 0.5;
}

static double PixelRectCoverage1D(double p0, double p1, double b0, double b1)
{
    const double lo = p0 > b0 ? p0 : b0;
    const double hi = p1 < b1 ? p1 : b1;
    const double cov = hi - lo;
    if(cov < 0) return 0;
    if(cov > 1) return 1;
    return cov;
}

static void ModulatePixelCanvas(std::vector<unsigned int>& canvas, int w, int h,
                                const CRect& bbox, double size, int shape,
                                double gap, double colsD, double rowsD,
                                double threshold)
{
    if(bbox.IsRectEmpty() || size <= 0) return;
    if(size < 0.5) size = 0.5;
    if(size > 128) size = 128;
    if(gap < 0) gap = 0;
    if(gap > 128) gap = 128;
    if(threshold < 0) threshold = 0;
    if(threshold > 100) threshold = 100;

    const double bw = (double)(bbox.right - bbox.left);
    const double bh = (double)(bbox.bottom - bbox.top);
    if(bw <= 0 || bh <= 0) return;

    const int fixedCols = LedGridCount(colsD);
    const int fixedRows = LedGridCount(rowsD);
    const double basePitch = size + gap;
    double startX = 0, startY = 0, pitchX = 0, pitchY = 0;
    int cols = 0, rows = 0;
    PixelLatticeAxis((double)bbox.left, bw, basePitch, fixedCols, startX, pitchX, cols);
    PixelLatticeAxis((double)bbox.top, bh, basePitch, fixedRows, startY, pitchY, rows);
    if(cols <= 0 || rows <= 0 || pitchX <= 0 || pitchY <= 0) return;

    double drawW = size, drawH = size;
    const double availW = pitchX - gap;
    const double availH = pitchY - gap;
    if(drawW > availW) drawW = availW;
    if(drawH > availH) drawH = availH;
    if(drawW < 0) drawW = 0;
    if(drawH < 0) drawH = 0;
    const double rx = drawW * 0.5;
    const double ry = drawH * 0.5;

    struct PixelSample
    {
        PixelSample() : sumA(0), sumB(0), sumG(0), sumR(0), maxA(0) {}
        double sumA, sumB, sumG, sumR;
        unsigned int maxA;
    };
    struct PixelCell
    {
        PixelCell() : opacity(0), b(0), g(0), r(0) {}
        unsigned int opacity;
        double b, g, r;
    };
    const size_t cellCount = (size_t)cols * rows;
    std::vector<PixelSample> sums(cellCount);

    const int sx0 = (std::max)(0, (int)bbox.left);
    const int sx1 = (std::min)((int)w, (int)bbox.right);
    const int sy0 = (std::max)(0, (int)bbox.top);
    const int sy1 = (std::min)((int)h, (int)bbox.bottom);
    for(int y = sy0; y < sy1; y++)
    {
        int cj = (int)floor((y + 0.5 - startY) / pitchY);
        if(cj < 0) cj = 0;
        if(cj >= rows) cj = rows - 1;
        for(int x = sx0; x < sx1; x++)
        {
            const unsigned int spx = canvas[(size_t)y * w + x];
            const unsigned int op = 0xff - (spx >> 24);
            if(!op) continue;
            int ci = (int)floor((x + 0.5 - startX) / pitchX);
            if(ci < 0) ci = 0;
            if(ci >= cols) ci = cols - 1;
            PixelSample& cell = sums[(size_t)cj * cols + ci];
            cell.sumA += op;
            cell.sumB += spx & 0xff;
            cell.sumG += (spx >> 8) & 0xff;
            cell.sumR += (spx >> 16) & 0xff;
            if(op > cell.maxA) cell.maxA = op;
        }
    }

    std::vector<PixelCell> cells(cellCount);
    std::vector<int> active;
    const double cellArea = pitchX * pitchY;
    for(size_t i = 0; i < cellCount; i++)
    {
        const PixelSample& s = sums[i];
        if(s.sumA <= 0 || !s.maxA) continue;
        double cov = s.sumA / (cellArea * 255.0);
        if(cov > 1) cov = 1;
        if(cov * 100.0 + 1.0e-9 < threshold) continue;
        PixelCell out;
        out.opacity = s.maxA;
        out.b = s.sumB * 255.0 / s.sumA;
        out.g = s.sumG * 255.0 / s.sumA;
        out.r = s.sumR * 255.0 / s.sumA;
        if(out.b > 255) out.b = 255;
        if(out.g > 255) out.g = 255;
        if(out.r > 255) out.r = 255;
        cells[i] = out;
        active.push_back((int)i);
    }

    /* Clear the union of the continuous source box and the lattice drawing
     * extent. Even cells that stay below threshold must lose their source ink:
     * this is a replacement reconstruction, not an overlay. */
    const double firstX = startX + pitchX * 0.5;
    const double lastX = startX + (cols - 0.5) * pitchX;
    const double firstY = startY + pitchY * 0.5;
    const double lastY = startY + (rows - 0.5) * pitchY;
    double clearL = (double)bbox.left;
    double clearT = (double)bbox.top;
    double clearR = (double)bbox.right;
    double clearB = (double)bbox.bottom;
    const double drawL = firstX - rx - 1.0;
    const double drawT = firstY - ry - 1.0;
    const double drawR = lastX + rx + 1.0;
    const double drawB = lastY + ry + 1.0;
    if(drawL < clearL) clearL = drawL;
    if(drawT < clearT) clearT = drawT;
    if(drawR > clearR) clearR = drawR;
    if(drawB > clearB) clearB = drawB;
    const int x0 = (std::max)(0, (int)floor(clearL));
    const int x1 = (std::min)((int)w, (int)ceil(clearR));
    const int y0 = (std::max)(0, (int)floor(clearT));
    const int y1 = (std::min)((int)h, (int)ceil(clearB));
    if(x1 <= x0 || y1 <= y0) return;
    for(int y = y0; y < y1; y++)
        for(int x = x0; x < x1; x++)
            canvas[(size_t)y * w + x] = 0xff000000;

    const auto emitPixel = [&](int x, int y, double opacity, double ub, double ug, double ur)
    {
        if(opacity <= 0) return;
        if(opacity > 255) opacity = 255;
        const unsigned int op = (unsigned int)(opacity + 0.5);
        if(!op) return;
        if(ub < 0) ub = 0; if(ub > 255) ub = 255;
        if(ug < 0) ug = 0; if(ug > 255) ug = 255;
        if(ur < 0) ur = 0; if(ur > 255) ur = 255;
        const unsigned int pb = (unsigned int)(ub * op / 255.0 + 0.5);
        const unsigned int pg = (unsigned int)(ug * op / 255.0 + 0.5);
        const unsigned int pr = (unsigned int)(ur * op / 255.0 + 0.5);
        const unsigned int spx = (pb > 255 ? 255 : pb)
                               | ((pg > 255 ? 255 : pg) << 8)
                               | ((pr > 255 ? 255 : pr) << 16)
                               | ((0xff - op) << 24);
        OverPixel(&canvas[(size_t)y * w], x, spx);
    };

    const bool square = (shape == 1);
    for(size_t ai = 0; ai < active.size(); ai++)
    {
        const int idx = active[ai];
        const int ci = idx % cols;
        const int cj = idx / cols;
        const PixelCell& cell = cells[(size_t)idx];
        const double cx = startX + (ci + 0.5) * pitchX;
        const double cy = startY + (cj + 0.5) * pitchY;
        const int bx0 = (std::max)(x0, (int)floor(cx - rx - 0.5));
        const int bx1 = (std::min)(x1, (int)ceil(cx + rx + 0.5));
        const int by0 = (std::max)(y0, (int)floor(cy - ry - 0.5));
        const int by1 = (std::min)(y1, (int)ceil(cy + ry + 0.5));
        for(int y = by0; y < by1; y++)
        {
            for(int x = bx0; x < bx1; x++)
            {
                double covf = 0;
                if(square)
                {
                    /* Exact rectangle area coverage: hard pixel edges, with only
                     * fractional edge pixels partially covered. */
                    const double cx0 = cx - rx, cx1 = cx + rx;
                    const double cy0 = cy - ry, cy1 = cy + ry;
                    covf = PixelRectCoverage1D((double)x, (double)x + 1, cx0, cx1)
                         * PixelRectCoverage1D((double)y, (double)y + 1, cy0, cy1);
                }
                else if(rx > 0 && ry > 0)
                {
                    /* 4x4 supersampled ellipse. This uses only multiplication,
                     * division and comparison, so it is platform-bit stable. */
                    int inside = 0;
                    for(int sy = 0; sy < 4; sy++)
                    {
                        const double dy = y + (sy + 0.5) / 4.0 - cy;
                        const double ny = dy / ry;
                        for(int sx = 0; sx < 4; sx++)
                        {
                            const double dx = x + (sx + 0.5) / 4.0 - cx;
                            const double nx = dx / rx;
                            if(nx * nx + ny * ny <= 1.0) inside++;
                        }
                    }
                    covf = inside / 16.0;
                }
                if(covf <= 0) continue;
                emitPixel(x, y, cell.opacity * covf, cell.b, cell.g, cell.r);
            }
        }
    }
}

/* patch m048. \tex: procedural texture inside the ink. type 0 rock (two-octave
 * value noise mottling), 1 bark (elongated streaks along angle), 2 seal
 * (blotchy ink density with dropout holes). density 0-100 scales modulation
 * depth; scale is the feature size in px (mapped to noise lattice shift);
 * angle rotates the streak/drift direction; speed drifts the texture in px/s;
 * seed reseeds the pattern. Only rgb scales (brightness) except seal dropout
 * which also scales opacity. */

/* patch m047. \erase: noise-edge eraser. prog percent erased; the front is
 * perturbed by block noise so the edge looks rubbed rather than machined.
 * Erased pixels scale to zero opacity; dir is the travel direction of the
 * eraser (the erased region lies behind the front). */

/* patch m046. \fill: modulate the isolated event capture in place before any
 * compositor runs, so every downstream copy (echo trails, reflections, the
 * geometric replacement effects and the plain main copy) carries the fill.
 * coverage is the filled-side fraction per pixel: mode 0 lerps rgb towards
 * the secondary colour (alpha untouched), mode 1 scales opacity+rgb (reveal).
 * dir 0 L->R, 1 R->L, 2 T->B, 3 B->T. feather softens the front in px. */
static void ModulateFillCanvas(std::vector<unsigned int>& canvas, int w, int h,
                               const CRect& bbox, double prog, int dir, int mode,
                               double feather, COLORREF secondary)
{
    if(bbox.IsRectEmpty()) return;
    if(prog < 0) prog = 0;
    if(prog > 100) prog = 100;
    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)h, (int)bbox.bottom);
    const int left = (std::max)(0, (int)bbox.left);
    const int right = (std::min)((int)w, (int)bbox.right);
    const double bw = (double)(bbox.right - bbox.left);
    const double bh = (double)(bbox.bottom - bbox.top);
    const double fx0 = bbox.left + prog / 100.0 * bw;
    const double fx1 = bbox.right - prog / 100.0 * bw;
    const double fy0 = bbox.top + prog / 100.0 * bh;
    const double fy1 = bbox.bottom - prog / 100.0 * bh;
    const int secR = secondary & 0xff;
    const int secG = (secondary >> 8) & 0xff;
    const int secB = (secondary >> 16) & 0xff;
    const double half = feather / 2.0;
    for(int y = top; y < bottom; y++)
    {
        for(int x = left; x < right; x++)
        {
            double d;
            if(dir == 1) d = x - fx1;
            else if(dir == 2) d = fy0 - y;
            else if(dir == 3) d = y - fy1;
            else d = fx0 - x;
            double cov;
            if(feather <= 0) cov = d >= 0 ? 1.0 : 0.0;
            else
            {
                cov = (d + half) / feather;
                if(cov < 0) cov = 0;
                if(cov > 1) cov = 1;
            }
            unsigned int& px = canvas[(size_t)y * w + x];
            if(mode == 1)
            {
                /* reveal: scale opacity and premultiplied rgb together. NOTE
                 * cov == 0 must actively hide the pixel (keep = 0), skipping
                 * it would leave the unfilled side visible. */
                const int keep = (int)(cov * 255.0 + 0.5);
                if(keep >= 255) continue;
                const unsigned int opacity = 0xff - (px >> 24);
                const unsigned int so = opacity * keep / 255;
                const unsigned int sb = (px & 0xff) * keep / 255;
                const unsigned int sg = ((px >> 8) & 0xff) * keep / 255;
                const unsigned int sr = ((px >> 16) & 0xff) * keep / 255;
                px = ((0xff - so) << 24) | (sr << 16) | (sg << 8) | sb;
            }
            else
            {
                /* colour sweep: lerp premultiplied rgb towards the premultiplied
                 * secondary colour so semi-transparent edge pixels stay correct. */
                if(cov <= 0) continue;
                const unsigned int opacity = 0xff - (px >> 24);
                if(!opacity) continue;
                const int tR = (int)(secR * opacity / 255);
                const int tG = (int)(secG * opacity / 255);
                const int tB = (int)(secB * opacity / 255);
                const int cov256 = (int)(cov * 256.0 + 0.5);
                const int b0 = (int)(px & 0xff);
                const int g0 = (int)((px >> 8) & 0xff);
                const int r0 = (int)((px >> 16) & 0xff);
                const int bn = b0 + ((tB - b0) * cov256 >> 8);
                const int gn = g0 + ((tG - g0) * cov256 >> 8);
                const int rn = r0 + ((tR - r0) * cov256 >> 8);
                px = (px & 0xff000000u) | ((unsigned int)rn << 16) | ((unsigned int)gn << 8) | (unsigned int)bn;
            }
        }
    }
}

static void CompositeDissolveCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                    const CRect& bbox, double amount, unsigned int seed, int bsize)
{
    if(bbox.IsRectEmpty()) return;
    if(bsize < 1) bsize = 4;
    const int top = (std::max)(0, (int)bbox.top);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom);
    const int left = (std::max)(0, (int)bbox.left);
    const int right = (std::min)((int)spd.w, (int)bbox.right);
    const int athresh = (int)(amount * 255.0 / 100.0 + 0.5);
    /* soft edge: blocks within +/-band of the threshold erode partially
     * instead of popping binary — the modern organic dissolve look. */
    const int band = 24;
    int cachedBx = -1, cachedBy = -1, cachedNoise = 0;
    for(int y = top; y < bottom; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        const int by = (y - (int)bbox.top) / bsize;
        for(int x = left; x < right; x++)
        {
            /* block coordinates in bbox-relative space so the field is
             * event-intrinsic. noise is block-constant: cache across the
             * scanline run instead of rehashing per pixel. */
            const int bx = (x - (int)bbox.left) / bsize;
            if(bx != cachedBx || by != cachedBy)
            {
                cachedNoise = vn_pixel(bx, by, seed);
                cachedBx = bx;
                cachedBy = by;
            }
            const int delta = cachedNoise - athresh;
            if(delta < -band) continue;
            unsigned int spx = scratch[(size_t)y * spd.w + x];
            if(delta < band)
            {
                /* transition zone: scale opacity linearly across the band. */
                const int keep = (delta + band) * 255 / (2 * band);
                const unsigned int opacity = 0xff - (spx >> 24);
                const unsigned int so = opacity * keep / 255;
                spx = (spx & 0x00ffffffu) | ((0xff - so) << 24);
                const unsigned int sb = (spx & 0xff) * keep / 255;
                const unsigned int sg = ((spx >> 8) & 0xff) * keep / 255;
                const unsigned int sr = ((spx >> 16) & 0xff) * keep / 255;
                spx = (spx & 0xff000000u) | (sr << 16) | (sg << 8) | sb;
            }
            OverPixel(drow, x, spx);
        }
    }
}

/* \assemble: grid shards scattered outward by noise, gathering as amount
 * decreases (0 = assembled). Each block flies in its own noise direction,
 * distance scaled by a second channel. Backward gather: dst in block b
 * pulls from the block's displaced source position. */
static void CompositeAssembleCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                    const CRect& bbox, double amount, unsigned int seed, int bsize)
{
    if(bbox.IsRectEmpty() || amount == 0) return;
    if(bsize < 2) bsize = 16;
    const int margin = (int)(amount + 0.5) + 2;
    const int left = (std::max)(0, (int)bbox.left - margin);
    const int right = (std::min)((int)spd.w, (int)bbox.right + margin);
    const int top = (std::max)(0, (int)bbox.top - margin);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom + margin);
    const int amountQ8 = (int)floor(amount * 256.0 + 0.5);
    /* block-constant direction/magnitude cached across the scanline run —
     * the hashes were the dominant cost at 3x per pixel. */
    int cachedBx = -0x7fffffff, cachedBy = -0x7fffffff;
    int cachedDu = 0, cachedDv = 0;
    for(int y = top; y < bottom; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        const int by = (y - (int)bbox.top) / bsize;
        for(int x = left; x < right; x++)
        {
            const int bx = (x - (int)bbox.left) / bsize;
            if(bx != cachedBx || by != cachedBy)
            {
                /* direction: full-circle unit-ish vector from noise angle.
                 * use two channels as dx/dy in [-1,1], no trig needed. */
                const int dxn = vn_pixel(bx * 3 + 11, by * 3 + 7, seed) - 128;
                const int dyn = vn_pixel(bx * 3 + 5, by * 3 + 13, seed + 0x77u) - 128;
                const int mag = vn_pixel(bx, by, seed + 0x3121u); /* 0..255 */
                cachedDu = dxn * mag * amountQ8 / (128 * 255);
                cachedDv = dyn * mag * amountQ8 / (128 * 255);
                cachedBx = bx;
                cachedBy = by;
            }
            const unsigned int spx = GatherBilinear(scratch, spd.w, spd.h,
                                                    (x << 8) + cachedDu, (y << 8) + cachedDv);
            OverPixel(drow, x, spx);
        }
    }
}

/* \reflect: composite a vertically mirrored copy of the event canvas below
 * the bbox. The mirror surface sits at row bbox.bottom+gap; source row sy
 * lands at 2*M-1-sy. Alpha is scaled by strength (percent at the mirror
 * line) and a linear fade over fadeLen pixels. Same premultiplied-over
 * integer math as the echo composite. */
static void CompositeReflectCanvas(const std::vector<unsigned int>& scratch, SubPicDesc& spd,
                                   const CRect& bbox, int strength256, int gap, int fadeLen)
{
    if(bbox.IsRectEmpty() || strength256 <= 0 || fadeLen <= 0) return;
    const int M = (int)bbox.bottom + gap;
    const int left = (std::max)(0, (int)bbox.left);
    const int right = (std::min)((int)spd.w, (int)bbox.right);
    for(int sy = (int)bbox.top; sy < (int)bbox.bottom; sy++)
    {
        const int my = 2 * M - 1 - sy;
        if(my < 0 || my >= spd.h) continue;
        const int d = my - M;
        if(d >= fadeLen) continue;
        const int scale256 = strength256 * (fadeLen - d) / fadeLen;
        if(scale256 <= 0) continue;
        const unsigned int* srow = &scratch[(size_t)sy * spd.w];
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + my * spd.pitch);
        for(int x = left; x < right; x++)
        {
            const unsigned int spx = srow[x];
            const unsigned int opacity = 0xff - (spx >> 24);
            if(!opacity) continue;
            const unsigned int sopacity = (opacity * scale256 + 128) >> 8;
            if(!sopacity) continue;
            const unsigned int sb = ((spx & 0xff) * scale256 + 128) >> 8;
            const unsigned int sg = (((spx >> 8) & 0xff) * scale256 + 128) >> 8;
            const unsigned int sr = (((spx >> 16) & 0xff) * scale256 + 128) >> 8;
            const unsigned int inv = 255 - sopacity;
            const unsigned int dpx = drow[x];
            unsigned int db = sb + ((dpx & 0xff) * inv + 127) / 255;
            unsigned int dg = sg + (((dpx >> 8) & 0xff) * inv + 127) / 255;
            unsigned int dr = sr + (((dpx >> 16) & 0xff) * inv + 127) / 255;
            unsigned int da = ((dpx >> 24) * inv + 127) / 255;
            if(db > 255) db = 255;
            if(dg > 255) dg = 255;
            if(dr > 255) dr = 255;
            drow[x] = db | (dg << 8) | (dr << 16) | (da << 24);
        }
    }
}

static void CompositeMattedCanvas(const std::vector<unsigned int>& scratch, const std::vector<BYTE>& coverage,
                                  SubPicDesc& spd, const CRect& bbox)
{
    if(bbox.IsRectEmpty()) return;
    const int left = (std::max)(0, (int)bbox.left);
    const int top = (std::max)(0, (int)bbox.top);
    const int right = (std::min)((int)spd.w, (int)bbox.right);
    const int bottom = (std::min)((int)spd.h, (int)bbox.bottom);
    for(int y = top; y < bottom; y++)
    {
        const unsigned int* srow = &scratch[(size_t)y * spd.w];
        const BYTE* crow = &coverage[(size_t)y * spd.w];
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = left; x < right; x++)
        {
            const unsigned int spx = srow[x];
            const unsigned int opacity = 0xff - (spx >> 24);
            if(!opacity) continue;
            const unsigned int scale = crow[x];
            if(!scale) continue;
            const unsigned int sopacity = (opacity * scale + 32) >> 6;
            if(!sopacity) continue;
            const unsigned int sb = ((spx & 0xff) * scale + 32) >> 6;
            const unsigned int sg = (((spx >> 8) & 0xff) * scale + 32) >> 6;
            const unsigned int sr = (((spx >> 16) & 0xff) * scale + 32) >> 6;
            const unsigned int inv = 255 - sopacity;
            const unsigned int dpx = drow[x];
            unsigned int db = sb + ((dpx & 0xff) * inv + 127) / 255;
            unsigned int dg = sg + (((dpx >> 8) & 0xff) * inv + 127) / 255;
            unsigned int dr = sr + (((dpx >> 16) & 0xff) * inv + 127) / 255;
            unsigned int da = ((dpx >> 24) * inv + 127) / 255;
            if(db > 255) db = 255;
            if(dg > 255) dg = 255;
            if(dr > 255) dr = 255;
            drow[x] = db | (dg << 8) | (dr << 16) | (da << 24);
        }
    }
}
#endif

/* Bloom-style emission plane in 16-bit premultiplied BGRA. Gaussian
 * approximations at three radii are accumulated additively: a hot tight
 * core, a mid component and a wide soft halo. The 16-bit pipeline keeps the
 * long faint tail smooth instead of quantizing it away the way the 8-bit
 * multi-pass blur did, which is what made the glow look like a flat sticker
 * outline. The plane covers only the glow region of interest, so memory
 * scales with the subtitle rather than the whole frame. */
struct GlowPlane16
{
    int ox = 0, oy = 0, w = 0, h = 0;
    std::vector<uint16_t>& pixels;
    std::vector<uint16_t>& work;
    std::vector<uint32_t>& acc;

    GlowPlane16(std::vector<uint16_t>& pixelStorage,
                std::vector<uint16_t>& workStorage,
                std::vector<uint32_t>& accStorage)
        : pixels(pixelStorage), work(workStorage), acc(accStorage)
    {
    }

    void Setup(int x, int y, int width, int height)
    {
        ox = x; oy = y; w = width; h = height;
        const size_t n = (size_t)w * h * 4;
        pixels.resize(n);
        work.resize(n);
        acc.assign(n, 0);
    }

    void LoadSource(const GlowCanvas& src)
    {
        for(int y = 0; y < h; y++)
        {
            const unsigned int* srow = &src.pixels[(size_t)(oy + y) * src.w + ox];
            uint16_t* dst = &pixels[(size_t)y * w * 4];
            for(int x = 0; x < w; x++)
            {
                const unsigned int p = srow[x];
                dst[x * 4 + 0] = (uint16_t)((p & 0xff) * 257);
                dst[x * 4 + 1] = (uint16_t)(((p >> 8) & 0xff) * 257);
                dst[x * 4 + 2] = (uint16_t)(((p >> 16) & 0xff) * 257);
                dst[x * 4 + 3] = (uint16_t)(((p >> 24) & 0xff) * 257);
            }
        }
    }

    /* Linear-light accumulation in 32-bit fixed point: blur output scaled by
     * the Q8 weight without reduction, so the full exposure range survives
     * for tone mapping. Maximum is 65535 x 16384 (strength 64), well within
     * uint32 range. */
    void Accumulate(int weightQ8)
    {
        for(size_t i = 0; i < acc.size(); i++)
            acc[i] += (uint32_t)pixels[i] * (uint32_t)weightQ8;
    }
};

static void BoxBlurHorizontal16(const std::vector<uint16_t>& src, std::vector<uint16_t>& dst,
                                int w, int h, int radius)
{
    if(radius <= 0)
    {
        for(size_t i = 0, n = (size_t)w * h * 4; i < n; i++) dst[i] = src[i];
        return;
    }

    const unsigned int divisor = (unsigned int)(radius * 2 + 1);
    for(int y = 0; y < h; y++)
    {
        const size_t row = (size_t)y * w;
        unsigned int sums[4] = {0, 0, 0, 0};
        for(int k = -radius; k <= radius; k++)
        {
            const int x = k;
            if(x >= 0 && x < w)
                for(int c = 0; c < 4; c++) sums[c] += src[(row + x) * 4 + c];
        }

        for(int x = 0; x < w; x++)
        {
            for(int c = 0; c < 4; c++)
                dst[(row + x) * 4 + c] = (uint16_t)((sums[c] + divisor / 2) / divisor);
            const int addX = x + radius + 1;
            const int removeX = x - radius;
            if(addX >= 0 && addX < w)
                for(int c = 0; c < 4; c++) sums[c] += src[(row + addX) * 4 + c];
            if(removeX >= 0 && removeX < w)
                for(int c = 0; c < 4; c++) sums[c] -= src[(row + removeX) * 4 + c];
        }
    }
}

static void BoxBlurVertical16(const std::vector<uint16_t>& src, std::vector<uint16_t>& dst,
                              int w, int h, int radius)
{
    if(radius <= 0)
    {
        for(size_t i = 0, n = (size_t)w * h * 4; i < n; i++) dst[i] = src[i];
        return;
    }

    const unsigned int divisor = (unsigned int)(radius * 2 + 1);
    for(int x = 0; x < w; x++)
    {
        unsigned int sums[4] = {0, 0, 0, 0};
        for(int k = -radius; k <= radius; k++)
        {
            const int y = k;
            if(y >= 0 && y < h)
                for(int c = 0; c < 4; c++) sums[c] += src[((size_t)y * w + x) * 4 + c];
        }

        for(int y = 0; y < h; y++)
        {
            for(int c = 0; c < 4; c++)
                dst[((size_t)y * w + x) * 4 + c] = (uint16_t)((sums[c] + divisor / 2) / divisor);
            const int addY = y + radius + 1;
            const int removeY = y - radius;
            if(addY >= 0 && addY < h)
                for(int c = 0; c < 4; c++) sums[c] += src[((size_t)addY * w + x) * 4 + c];
            if(removeY >= 0 && removeY < h)
                for(int c = 0; c < 4; c++) sums[c] -= src[((size_t)removeY * w + x) * 4 + c];
        }
    }
}

static void BlurGlowPlane16(GlowPlane16& plane, int radius)
{
    if(radius <= 0) return;

    /* Three zero-padded box blurs are a close integer approximation of a
     * Gaussian kernel. Their cost is independent of the blur radius. */
    const int radii[3] = {(radius + 2) / 3, (radius + 1) / 3, radius / 3};
    for(int pass = 0; pass < 3; pass++)
    {
        BoxBlurHorizontal16(plane.pixels, plane.work, plane.w, plane.h, radii[pass]);
        BoxBlurVertical16(plane.work, plane.pixels, plane.w, plane.h, radii[pass]);
    }
}

static BYTE GlowClipAlpha(const BYTE* pAlphaMask, int maskWidth, const MOD_MOVEVC& mod_vc, int x, int y)
{
    /* Rasterizer::Draw historically samples a vector clip one row lower than
     * the nominal frame coordinate. Use the same mapping here so the glow is
     * clipped to exactly the region in which its source text was allowed to
     * render. */
    if(!mod_vc.enable)
    {
        int rows = mod_vc.spd.cy;
        if(mod_vc.size.cy > 0 && mod_vc.size.cy < rows) rows = mod_vc.size.cy;
        if(rows <= 0) return 0;
        int my = y + 1;
        if(my >= rows) my = rows - 1;
        return pAlphaMask[(size_t)my * maskWidth + x];
    }

    const int mx = x - mod_vc.pos.x;
    const int my = y + 1 - mod_vc.pos.y;
    if(mx < 0 || mx >= mod_vc.size.cx || my < 0 || my >= mod_vc.size.cy)
        return mod_vc.isInverse ? 0x40 : 0;
    return pAlphaMask[(size_t)my * mod_vc.size.cx + mx];
}

static void CompositeGlowPlane(const GlowPlane16& plane, SubPicDesc& spd, const CRect& roi,
                               int strengthQ8, const BYTE* pAlphaMask, const MOD_MOVEVC& mod_vc)
{
    for(int y = roi.top; y < roi.bottom; y++)
    {
        unsigned int* dstrow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        const size_t lrow = (size_t)(y - plane.oy) * plane.w;
        for(int x = roi.left; x < roi.right; x++)
        {
            int pixelStrengthQ8 = strengthQ8;
            if(pAlphaMask)
            {
                /* Clipper masks use the rasterizer's 6-bit coverage scale. */
                pixelStrengthQ8 = (strengthQ8 * GlowClipAlpha(pAlphaMask, spd.w, mod_vc, x, y) + 32) >> 6;
                if(!pixelStrengthQ8) continue;
            }

            const size_t idx = (lrow + (x - plane.ox)) * 4;

            /* Reinhard tone mapping compresses the emission asymptotically
             * instead of clipping it, so the glow always keeps a visible
             * brightness gradient instead of saturating into a flat cloud.
             * GLOW_FULLSCALE is intensity 1.0 at strength 1; the shoulder
             * sits at a quarter of that. The hue-preserving scale factor of
             * the alpha channel is applied to the premultiplied colours. */
            const unsigned long long fullscale = 65535ull * 256ull;
            const unsigned long long shoulder = fullscale * 15 / 100;
            unsigned long long xa = plane.acc[idx + 3];
            unsigned long long xb = plane.acc[idx + 0];
            unsigned long long xg = plane.acc[idx + 1];
            unsigned long long xr = plane.acc[idx + 2];
            if(pixelStrengthQ8 < 256)
            {
                xa = xa * pixelStrengthQ8 >> 8;
                xb = xb * pixelStrengthQ8 >> 8;
                xg = xg * pixelStrengthQ8 >> 8;
                xr = xr * pixelStrengthQ8 >> 8;
            }
            if(!xa) continue;

            const int sa = (int)((xa * 255 + (xa + shoulder) / 2) / (xa + shoulder));
            if(!sa) continue;
            /* Blur rounding can make a colour channel exceed alpha by one
             * least-significant unit; clamp so packing never carries. */
            const int sb = (std::min)(255, (int)((xb * sa + xa / 2) / xa));
            const int sg = (std::min)(255, (int)((xg * sa + xa / 2) / xa));
            const int sr = (std::min)(255, (int)((xr * sa + xa / 2) / xa));

            unsigned int& dstpixel = dstrow[x];
            const unsigned int dst = dstpixel;
            const int invsa = 0xff - sa;
            const int b = (std::min)(255, (int)((dst & 0xff) * invsa >> 8) + sb);
            const int g = (std::min)(255, (int)(((dst >> 8) & 0xff) * invsa >> 8) + sg);
            const int r = (std::min)(255, (int)(((dst >> 16) & 0xff) * invsa >> 8) + sr);
            const int a = (int)(((dst >> 24) & 0xff) * invsa >> 8);
            dstpixel = (unsigned int)b | ((unsigned int)g << 8) | ((unsigned int)r << 16) | ((unsigned int)a << 24);
        }
    }
}


/* ---- patch m014. effect package helpers ---- */

static int EffectiveIglowRadius(const STSStyle& style)
{
    if(!(style.mod_iglowRadius > 0) || !(style.mod_iglowStrength > 0)) return 0;
    const double pixels = style.mod_iglowRadius * (1.0 / 8.0);
    if(!(pixels > 0)) return 0;
    if(pixels >= 4096) return 4096;
    return (int)(pixels + 0.5);
}

static int IglowStrengthQ8(const STSStyle& style)
{
    if(!(style.mod_iglowStrength > 0)) return 0;
    const double strength = style.mod_iglowStrength > 64 ? 64 : style.mod_iglowStrength;
    return (int)(strength * 256 + 0.5);
}

/* The composite-time inner glow colour in pixel byte order (blue in the low
 * byte), ready for blending. White is the default: the primary colour would
 * be invisible on a fill that is already that colour. */
static unsigned int IglowEmissionColor(const STSStyle& style)
{
    return (unsigned int)revcolor(style.mod_iglowColorOverride ? style.mod_iglowColor : 0xffffff) & 0xffffff;
}

static bool WordMatchesFilter(const STSStyle& style, const PaintPassFilter& filter)
{
    if(filter.radius < 0) return true;
    if(filter.inner)
    {
        return EffectiveIglowRadius(style) == filter.radius
               && IglowStrengthQ8(style) == filter.strengthQ8
               && IglowEmissionColor(style) == filter.colorKey
               && (int)style.mod_iglowAlpha == filter.alphaKey;
    }
    return EffectiveGlowRadius(style) == filter.radius
           && GlowStrengthQ8(style) == filter.strengthQ8;
}

/* Loads inverted coverage into the plane: zero inside the glyph shape, full
 * scale outside it. The canvas alpha byte is inverted alpha (255 where never
 * painted), which is exactly the inverted coverage, so this is a rescale. */
static void LoadInvertedCoverage16(GlowPlane16& plane, const GlowCanvas& src)
{
    for(int y = 0; y < plane.h; y++)
    {
        const unsigned int* srow = &src.pixels[(size_t)(plane.oy + y) * src.w + plane.ox];
        uint16_t* dst = &plane.pixels[(size_t)y * plane.w * 4];
        for(int x = 0; x < plane.w; x++)
            dst[x * 4 + 3] = dst[x * 4 + 0] = (uint16_t)(((srow[x] >> 24) & 0xff) * 257);
    }
}

/* Inner glow: light bleeding inward from the glyph edges. The classic formula
 * is coverage x blur(1 - coverage); the blurred inverted plane already holds
 * blur(1 - coverage). Zero padding beyond the region of interest cannot reach
 * the glyph because the margin exceeds the blur support, and outside the
 * coverage the mask is zero anyway. */
static void CompositeInnerGlowPlane(const GlowPlane16& plane, const GlowCanvas& src, SubPicDesc& spd,
                                    const CRect& roi, int strengthQ8, unsigned int color, int alphaKey,
                                    const BYTE* pAlphaMask, const MOD_MOVEVC& mod_vc)
{
    const int cb = color & 0xff;
    const int cg = (color >> 8) & 0xff;
    const int cr = (color >> 16) & 0xff;
    /* alphaKey is the ASS-style inverted alpha of the effect: 0 is opaque. */
    const int alphaScaleQ8 = 256 - ((alphaKey * 256 + 127) / 255);
    if(alphaScaleQ8 <= 0) return;

    const unsigned long long shoulder = 65535ull * 256ull / 2;

    for(int y = roi.top; y < roi.bottom; y++)
    {
        unsigned int* dstrow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        const size_t lrow = (size_t)(y - plane.oy) * plane.w;
        const unsigned int* crow = &src.pixels[(size_t)y * src.w];
        for(int x = roi.left; x < roi.right; x++)
        {
            const int cov = 0xff - ((crow[x] >> 24) & 0xff);
            if(!cov) continue;

            int scaleQ8 = 256;
            if(pAlphaMask)
            {
                scaleQ8 = (256 * GlowClipAlpha(pAlphaMask, spd.w, mod_vc, x, y) + 32) >> 6;
                if(!scaleQ8) continue;
            }

            const size_t idx = (lrow + (x - plane.ox)) * 4;
            unsigned long long xe = plane.pixels[idx + 3];
            if(!xe) continue;
            xe = xe * (unsigned int)strengthQ8;
            if(scaleQ8 < 256) xe = xe * scaleQ8 >> 8;

            /* Same Reinhard shaping as the outer glow, with the shoulder at
             * half scale: the edge of the glyph lights up strongly and the
             * intensity rolls off smoothly towards the interior. */
            const int t = (int)((xe * 255 + (xe + shoulder) / 2) / (xe + shoulder));
            if(!t) continue;

            int sa = (t * cov + 127) / 255;
            sa = (sa * alphaScaleQ8 + 128) >> 8;
            if(!sa) continue;

            unsigned int& dstpixel = dstrow[x];
            const unsigned int dst = dstpixel;
            const int invsa = 0xff - sa;
            const int b = (std::min)(255, (int)((dst & 0xff) * invsa >> 8) + ((cb * sa + 128) >> 8));
            const int g = (std::min)(255, (int)(((dst >> 8) & 0xff) * invsa >> 8) + ((cg * sa + 128) >> 8));
            const int r = (std::min)(255, (int)(((dst >> 16) & 0xff) * invsa >> 8) + ((cr * sa + 128) >> 8));
            const int a = (int)(((dst >> 24) & 0xff) * invsa >> 8);
            dstpixel = (unsigned int)b | ((unsigned int)g << 8) | ((unsigned int)r << 16) | ((unsigned int)a << 24);
        }
    }
}

struct IGlowPass
{
    int radius;
    int strengthQ8;
    unsigned int color;
    int alphaKey;

    bool operator==(const IGlowPass& other) const
    {
        return radius == other.radius && strengthQ8 == other.strengthQ8
               && color == other.color && alphaKey == other.alphaKey;
    }
};

static void CollectIGlowPasses(CSubtitle* subtitle, std::vector<IGlowPass>& passes)
{
    passes.clear();
    POSITION linepos = subtitle->GetHeadPosition();
    while(linepos)
    {
        CLine* line = subtitle->GetNext(linepos);
        POSITION wordpos = line->GetHeadPosition();
        while(wordpos)
        {
            CWord* word = line->GetNext(wordpos);
            const int radius = EffectiveIglowRadius(word->m_style);
            if(radius <= 0) continue;
            const IGlowPass pass = {radius, IglowStrengthQ8(word->m_style),
                                    IglowEmissionColor(word->m_style), (int)word->m_style.mod_iglowAlpha};
            if(std::find(passes.begin(), passes.end(), pass) == passes.end())
                passes.push_back(pass);
        }
    }
}

/* Directional motion blur as a bitmap post-process. The surface is
 * premultiplied with inverted alpha, so a straight per-channel average is
 * correct filtering in both colour and coverage. Taps sit on a line through
 * each pixel, bilinearly sampled in fixed point; the tap offsets and weights
 * are constant, so this is a shift-and-accumulate filter. */
static void ApplyMotionBlur(SubPicDesc& spd, const CRect& contentBox, double lengthPx, double angleDeg)
{
    if(!(lengthPx >= 0.5)) return;

    int taps = (int)(lengthPx * 2 + 0.5) + 1;
    if(taps < 3) taps = 3;
    if(taps > 95) taps = 95;
    if(!(taps & 1)) taps++;

    const double rad = angleDeg * (3.14159265358979323846 / 180.0);
    const double dx = vsfm::DetCos(rad);
    const double dy = vsfm::DetSin(rad);

    const int ex = (int)(fabs(dx) * lengthPx / 2 + 1.5);
    const int ey = (int)(fabs(dy) * lengthPx / 2 + 1.5);
    CRect rr(contentBox.left - ex, contentBox.top - ey, contentBox.right + ex, contentBox.bottom + ey);
    if(rr.left < 0) rr.left = 0;
    if(rr.top < 0) rr.top = 0;
    if(rr.right > spd.w) rr.right = spd.w;
    if(rr.bottom > spd.h) rr.bottom = spd.h;
    const int rw = rr.right - rr.left;
    const int rh = rr.bottom - rr.top;
    if(rw <= 0 || rh <= 0) return;

    std::vector<unsigned int> backup((size_t)rw * rh);
    for(int y = 0; y < rh; y++)
    {
        const unsigned int* srow = (const unsigned int*)((const BYTE*)spd.bits + (rr.top + y) * spd.pitch) + rr.left;
        memcpy(&backup[(size_t)y * rw], srow, rw * 4);
    }

    /* Per-tap offsets in Q16. The +4096 bias keeps the biased sample position
     * positive so the shift is a clean floor. */
    std::vector<int> oxs(taps), oys(taps);
    for(int i = 0; i < taps; i++)
    {
        const double t = -lengthPx / 2 + lengthPx * i / (taps - 1);
        oxs[i] = (int)(dx * t * 65536 + (dx * t >= 0 ? 0.5 : -0.5));
        oys[i] = (int)(dy * t * 65536 + (dy * t >= 0 ? 0.5 : -0.5));
    }

    for(int y = 0; y < rh; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + (rr.top + y) * spd.pitch) + rr.left;
        for(int x = 0; x < rw; x++)
        {
            unsigned int acc[4] = {0, 0, 0, 0};
            unsigned int weightSum = 0;
            for(int i = 0; i < taps; i++)
            {
                const int bx = ((x + 4096) << 16) + oxs[i];
                const int by = ((y + 4096) << 16) + oys[i];
                const int ix = (bx >> 16) - 4096;
                const int iy = (by >> 16) - 4096;
                const int fx = bx & 0xffff;
                const int fy = by & 0xffff;

                /* Bilinear weights; samples outside the backup are
                 * transparent black, which contributes nothing. */
                const int wx1 = fx >> 8, wx0 = 256 - wx1;
                const int wy1 = fy >> 8, wy0 = 256 - wy1;
                const int w00 = wx0 * wy0, w10 = wx1 * wy0, w01 = wx0 * wy1, w11 = wx1 * wy1;

                for(int corner = 0; corner < 4; corner++)
                {
                    const int cxx = ix + (corner & 1);
                    const int cyy = iy + (corner >> 1);
                    const int w = corner == 0 ? w00 : corner == 1 ? w10 : corner == 2 ? w01 : w11;
                    if(!w) continue;
                    weightSum += w;
                    unsigned int pxl = 0xff000000;
                    if(cxx >= 0 && cxx < rw && cyy >= 0 && cyy < rh)
                        pxl = backup[(size_t)cyy * rw + cxx];
                    acc[0] += (pxl & 0xff) * w;
                    acc[1] += ((pxl >> 8) & 0xff) * w;
                    acc[2] += ((pxl >> 16) & 0xff) * w;
                    acc[3] += ((pxl >> 24) & 0xff) * w;
                }
            }

            if(!weightSum)
            {
                drow[x] = backup[(size_t)y * rw + x];
                continue;
            }
            const unsigned int b = (acc[0] + weightSum / 2) / weightSum;
            const unsigned int g = (acc[1] + weightSum / 2) / weightSum;
            const unsigned int r = (acc[2] + weightSum / 2) / weightSum;
            const unsigned int a = (acc[3] + weightSum / 2) / weightSum;
            drow[x] = (b & 0xff) | ((g & 0xff) << 8) | ((r & 0xff) << 16) | ((a & 0xff) << 24);
        }
    }
}

/* Bevel/emboss lighting. The coverage gradient across a pair of pixels offset
 * along the fixed upper-left light direction drives a highlight/shadow term:
 * edges facing the light brighten towards white, edges facing away darken.
 * Colour-only modulation in the premultiplied surface keeps the coverage
 * invariant, so the alpha channel is never touched. */
/* patch m049. inner shadow: darken the interior near edges that face away
 * from the light. The shadow amount at a pixel is its own opacity times the
 * transparency of the coverage a distance away along the shadow direction —
 * deep interior stays clean, edge-adjacent pixels darken. A single-scale box
 * blur on the coverage map supplies the softness. */
static void ApplyInnerShadow(SubPicDesc& spd, const CRect& contentBox, int depthQ8,
                             int sdx, int sdy, int soft)
{
    if(depthQ8 <= 0) return;
    const int ext = (sdx > 0 ? sdx : -sdx) + (sdy > 0 ? sdy : -sdy) + soft + 2;
    CRect rr(contentBox.left - ext, contentBox.top - ext, contentBox.right + ext, contentBox.bottom + ext);
    if(rr.left < 0) rr.left = 0;
    if(rr.top < 0) rr.top = 0;
    if(rr.right > spd.w) rr.right = spd.w;
    if(rr.bottom > spd.h) rr.bottom = spd.h;
    const int rw = rr.right - rr.left;
    const int rh = rr.bottom - rr.top;
    if(rw <= 0 || rh <= 0) return;

    std::vector<BYTE> covm((size_t)rw * rh);
    for(int y = 0; y < rh; y++)
    {
        const unsigned int* srow = (const unsigned int*)((const BYTE*)spd.bits + (rr.top + y) * spd.pitch) + rr.left;
        for(int x = 0; x < rw; x++)
            covm[(size_t)y * rw + x] = (BYTE)(0xff - ((srow[x] >> 24) & 0xff));
    }
    /* box blur passes for softness (single-scale, horizontal then vertical) */
    if(soft > 0)
    {
        std::vector<BYTE> tmp((size_t)rw * rh);
        const int divisor = soft * 2 + 1;
        for(int y = 0; y < rh; y++)
        {
            BYTE* rowp = covm.data() + (size_t)y * rw;
            BYTE* orow = tmp.data() + (size_t)y * rw;
            unsigned int sum = 0;
            for(int k = 0; k <= soft && k < rw; k++) sum += rowp[k];
            for(int x = 0; x < rw; x++)
            {
                orow[x] = (BYTE)((sum + divisor / 2) / divisor);
                const int addX = x + soft + 1, removeX = x - soft;
                if(addX < rw) sum += rowp[addX];
                if(removeX >= 0) sum -= rowp[removeX];
            }
        }
        for(int x = 0; x < rw; x++)
        {
            unsigned int sum = 0;
            for(int k = 0; k <= soft && k < rh; k++) sum += tmp[(size_t)k * rw + x];
            for(int y = 0; y < rh; y++)
            {
                covm[(size_t)y * rw + x] = (BYTE)((sum + divisor / 2) / divisor);
                const int addY = y + soft + 1, removeY = y - soft;
                if(addY < rh) sum += tmp[(size_t)addY * rw + x];
                if(removeY >= 0) sum -= tmp[(size_t)removeY * rw + x];
            }
        }
    }
    const int ox = -rr.left, oy = -rr.top;
    for(int y = rr.top; y < rr.bottom; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = rr.left; x < rr.right; x++)
        {
            unsigned int pxl = drow[x];
            const int cov = 0xff - ((pxl >> 24) & 0xff);
            if(!cov) continue;
            /* coverage at the probe point along the shadow direction */
            int px2 = x + sdx + ox, py2 = y + sdy + oy;
            int there = 0;
            if(px2 >= 0 && px2 < rw && py2 >= 0 && py2 < rh)
                there = covm[(size_t)py2 * rw + px2];
            /* dark where the probe lands outside the ink (near edge) */
            const int shade = (255 - there) * cov / 255 * depthQ8 / 256;
            if(shade <= 0) continue;
            unsigned int out = pxl & 0xff000000;
            for(int c = 0; c < 3; c++)
            {
                int v = (pxl >> (c * 8)) & 0xff;
                v = v * (255 - shade > 0 ? 255 - shade : 0) / 255;
                out |= (unsigned int)v << (c * 8);
            }
            drow[x] = out;
        }
    }
}

/* patch m049. glass material: stylized thickness shading — body darkened by
 * thickness, rim brightened where the coverage gradient is steep (both edge
 * signs glow), plus a directional specular term for the light-facing side. */

static void ApplyBevel(SubPicDesc& spd, const CRect& contentBox, int size, int strengthQ8,
                        int dxv, int dyv, int hiCol, int shCol)
{
    if(size <= 0 || strengthQ8 <= 0) return;

    CRect rr(contentBox.left - size, contentBox.top - size, contentBox.right + size, contentBox.bottom + size);
    if(rr.left < 0) rr.left = 0;
    if(rr.top < 0) rr.top = 0;
    if(rr.right > spd.w) rr.right = spd.w;
    if(rr.bottom > spd.h) rr.bottom = spd.h;
    const int rw = rr.right - rr.left;
    const int rh = rr.bottom - rr.top;
    if(rw <= 0 || rh <= 0) return;

    std::vector<unsigned int> backup((size_t)rw * rh);
    for(int y = 0; y < rh; y++)
    {
        const unsigned int* srow = (const unsigned int*)((const BYTE*)spd.bits + (rr.top + y) * spd.pitch) + rr.left;
        memcpy(&backup[(size_t)y * rw], srow, rw * 4);
    }

    /* The lighting term comes from the gradient of a *smoothed* coverage map.
     * Raw coverage shifts sign at every anti-aliased edge within a couple of
     * pixels, which reads as speckle rather than a pillow; blurring the map
     * first spreads the gradient into wide smooth lighting zones. */
    std::vector<BYTE> covmask((size_t)rw * rh);
    for(int y = 0; y < rh; y++)
        for(int x = 0; x < rw; x++)
            covmask[(size_t)y * rw + x] = (BYTE)(0xff - ((backup[(size_t)y * rw + x] >> 24) & 0xff));
    {
        /* small single-scale blur, radix on the bevel size; scalar edition of
         * the vector mask feather blur, on a copy so the alpha channel in the
         * frame itself is never touched */
        std::vector<BYTE> wmask((size_t)rw * rh);
        const int br = (std::max)(1, size / 2);
        const int radii[3] = {(br + 2) / 3, (br + 1) / 3, br / 3};
        BYTE* mask = covmask.data();
        for(int pass = 0; pass < 3; pass++)
        {
            const int r = radii[pass];
            if(r <= 0) continue;
            const unsigned int divisor = (unsigned int)(r * 2 + 1);
            for(int y = 0; y < rh; y++)
            {
                BYTE* rowp = mask + (size_t)y * rw;
                BYTE* orow = wmask.data() + (size_t)y * rw;
                unsigned int sum = 0;
                for(int k = -r; k <= r; k++)
                    if(k >= 0 && k < rw) sum += rowp[k];
                for(int x = 0; x < rw; x++)
                {
                    orow[x] = (BYTE)((sum + divisor / 2) / divisor);
                    const int addX = x + r + 1, removeX = x - r;
                    if(addX >= 0 && addX < rw) sum += rowp[addX];
                    if(removeX >= 0 && removeX < rw) sum -= rowp[removeX];
                }
            }
            for(int x = 0; x < rw; x++)
            {
                unsigned int sum = 0;
                for(int k = -r; k <= r; k++)
                    if(k >= 0 && k < rh) sum += wmask[(size_t)k * rw + x];
                for(int y = 0; y < rh; y++)
                {
                    mask[(size_t)y * rw + x] = (BYTE)((sum + divisor / 2) / divisor);
                    const int addY = y + r + 1, removeY = y - r;
                    if(addY >= 0 && addY < rh) sum += wmask[(size_t)addY * rw + x];
                    if(removeY >= 0 && removeY < rh) sum -= wmask[(size_t)removeY * rw + x];
                }
            }
        }
    }

    const auto coverageAt = [&](int x, int y) -> int
    {
        if(x < 0 || x >= rw || y < 0 || y >= rh) return 0;
        return covmask[(size_t)y * rw + x];
    };

    for(int y = 0; y < rh; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + (rr.top + y) * spd.pitch) + rr.left;
        for(int x = 0; x < rw; x++)
        {
            const int emboss = coverageAt(x + dxv, y + dyv) - coverageAt(x - dxv, y - dyv);
            if(!emboss) continue;
            int light = (emboss * strengthQ8 + 128) >> 8;
            if(light > 255) light = 255;
            else if(light < -255) light = -255;
            if(!light) continue;

            const unsigned int pxl = backup[(size_t)y * rw + x];
            const int cov = 0xff - ((pxl >> 24) & 0xff);
            if(!cov) continue;

            unsigned int out = pxl & 0xff000000;
            for(int c = 0; c < 3; c++)
            {
                int v = (pxl >> (c * 8)) & 0xff;
                if(light > 0)
                {
                    /* brighten towards coverage-scaled white or the highlight tint */
                    int target = cov;
                    if(hiCol >= 0)
                        target = ((hiCol >> (c * 8)) & 0xff) * cov / 255;
                    v = v + ((target - v) * light + 127) / 255;
                    if(v > cov) v = cov;
                }
                else
                {
                    if(shCol >= 0)
                    {
                        /* darken towards the shadow tint scaled by coverage */
                        const int target = ((shCol >> (c * 8)) & 0xff) * cov / 255;
                        v = v + ((target - v) * (-light) + 127) / 255;
                    }
                    else
                        v = (v * (255 + light) + 127) / 255;
                }
                if(v < 0) v = 0;
                out |= (unsigned int)v << (c * 8);
            }
            drow[x] = out;
        }
    }
}

/* Feathered rectangular clipping: a smoothstep alpha ramp across the feather
 * zone. For a normal clip the painting rectangle is inflated by the feather
 * width and the ramp falls off outside the nominal edge, so everything inside
 * the user rectangle stays fully visible. For an inverse clip the ramp rises
 * away from the rectangle instead. The surface is premultiplied, so scaling
 * the opacity scales the colour channels and re-factors the inverted alpha. */
static void ApplyClipFeather(SubPicDesc& spd, const CRect& nominal, double feather, bool inverse)
{
    if(!(feather > 0)) return;

    const int fext = (int)(feather + 0.5) + 1;
    CRect rr(nominal.left - fext, nominal.top - fext, nominal.right + fext, nominal.bottom + fext);
    if(rr.left < 0) rr.left = 0;
    if(rr.top < 0) rr.top = 0;
    if(rr.right > spd.w) rr.right = spd.w;
    if(rr.bottom > spd.h) rr.bottom = spd.h;
    if(rr.IsRectEmpty()) return;

    for(int y = rr.top; y < rr.bottom; y++)
    {
        unsigned int* drow = (unsigned int*)((BYTE*)spd.bits + y * spd.pitch);
        for(int x = rr.left; x < rr.right; x++)
        {
            /* Signed distance outwards from the nominal rectangle in pixels. */
            const double dx = (std::max)((double)(nominal.left - x), (double)(x - nominal.right + 1));
            const double dy = (std::max)((double)(nominal.top - y), (double)(y - nominal.bottom + 1));
            double d;
            if(dx <= 0 && dy <= 0) d = (std::max)(dx, dy);
            else if(dx <= 0) d = dy;
            else if(dy <= 0) d = dx;
            else d = vsfm::DetPow(dx * dx + dy * dy, 0.5);

            if(d <= 0) continue;
            double t = d / feather;
            if(t > 1) t = 1;

            /* smoothstep in fixed point; for a normal clip the factor falls
             * from 1 at the nominal edge, for an inverse clip it rises.
             * Pixels at or beyond the feather width scale to zero, which is
             * what erases the inflated painting ring. */
            const double ss = t * t * (3 - 2 * t);
            const int f = inverse ? (int)(ss * 256 + 0.5) : (int)((1.0 - ss) * 256 + 0.5);
            if(f >= 256) continue;

            unsigned int& pxl = drow[x];
            const unsigned int p = pxl;
            const unsigned int inv = (p >> 24) & 0xff;
            const unsigned int cov = 0xff - inv;
            const unsigned int ncov = (cov * f + 128) >> 8;
            const unsigned int b = ((p & 0xff) * f + 128) >> 8;
            const unsigned int g = (((p >> 8) & 0xff) * f + 128) >> 8;
            const unsigned int r = (((p >> 16) & 0xff) * f + 128) >> 8;
            pxl = (b & 0xff) | ((g & 0xff) << 8) | ((r & 0xff) << 16) | ((0xff - ncov) << 24);
        }
    }
}

/* Gaussian-approximate blur of a vector clip mask in place. The mask uses the
 * rasterizer's 6-bit coverage scale; three box passes keep it in that scale. */
static void FeatherVectorMaskBlur(BYTE* mask, int w, int h, int radius)
{
    if(radius <= 0 || w <= 0 || h <= 0) return;

    std::vector<BYTE> work((size_t)w * h);
    const int radii[3] = {(radius + 2) / 3, (radius + 1) / 3, radius / 3};

    for(int pass = 0; pass < 3; pass++)
    {
        const int r = radii[pass];
        if(r <= 0) continue;
        const unsigned int divisor = (unsigned int)(r * 2 + 1);

        /* horizontal */
        for(int y = 0; y < h; y++)
        {
            BYTE* row = mask + (size_t)y * w;
            BYTE* orow = work.data() + (size_t)y * w;
            unsigned int sum = 0;
            for(int k = -r; k <= r; k++)
                if(k >= 0 && k < w) sum += row[k];
            for(int x = 0; x < w; x++)
            {
                orow[x] = (BYTE)((sum + divisor / 2) / divisor);
                const int addX = x + r + 1, removeX = x - r;
                if(addX >= 0 && addX < w) sum += row[addX];
                if(removeX >= 0 && removeX < w) sum -= row[removeX];
            }
        }
        /* vertical */
        for(int x = 0; x < w; x++)
        {
            unsigned int sum = 0;
            for(int k = -r; k <= r; k++)
                if(k >= 0 && k < h) sum += work[(size_t)k * w + x];
            for(int y = 0; y < h; y++)
            {
                mask[(size_t)y * w + x] = (BYTE)((sum + divisor / 2) / divisor);
                const int addY = y + r + 1, removeY = y - r;
                if(addY >= 0 && addY < h) sum += work[(size_t)addY * w + x];
                if(removeY >= 0 && removeY < h) sum -= work[(size_t)removeY * w + x];
            }
        }
    }
}

struct GlowPass
{
    int radius;
    int strengthQ8;

    bool operator==(const GlowPass& other) const
    {
        return radius == other.radius && strengthQ8 == other.strengthQ8;
    }
};

static void CollectGlowPasses(CSubtitle* subtitle, std::vector<GlowPass>& passes)
{
    passes.clear();
    POSITION linepos = subtitle->GetHeadPosition();
    while(linepos)
    {
        CLine* line = subtitle->GetNext(linepos);
        POSITION wordpos = line->GetHeadPosition();
        while(wordpos)
        {
            CWord* word = line->GetNext(wordpos);
            const int radius = EffectiveGlowRadius(word->m_style);
            if(radius <= 0) continue;
            const GlowPass pass = {radius, GlowStrengthQ8(word->m_style)};
            if(std::find(passes.begin(), passes.end(), pass) == passes.end())
                passes.push_back(pass);
        }
    }
    std::sort(passes.begin(), passes.end(), [](const GlowPass& a, const GlowPass& b)
    {
        if(a.radius != b.radius) return a.radius < b.radius;
        return a.strengthQ8 < b.strengthQ8;
    });
}

static CRect IntersectGlowRect(const CRect& a, const CRect& b)
{
    return CRect((std::max)(a.left, b.left), (std::max)(a.top, b.top),
                 (std::min)(a.right, b.right), (std::min)(a.bottom, b.bottom));
}

} // namespace


//////////////////////////////////////////////////////////////////////////////////////////////

// CMyFont

CMyFont::CMyFont(const STSStyle& style)
    : m_ascent(0), m_descent(0)
{
    vsfm::FontDesc desc;
    desc.faceName = (LPCWSTR)style.fontName;
    /* Positive height, i.e. a GDI character *cell* height. RTS has already
     * multiplied fontSize by 64; the ">> 3" below takes it back to the 8x
     * supersampled space the rasterizer works in. */
    desc.height = vsfm::CvtTruncSd(style.fontSize + 0.5);
    desc.weight = style.fontWeight;
    desc.charSet = style.charSet;
    desc.italic = !!style.fItalic;
    desc.underline = !!style.fUnderline;
    desc.strikeOut = !!style.fStrikeOut;
#ifdef _VSMOD // patch m007. symbol rotating
    desc.orientation = style.mod_fontOrient;
#endif

    m_face = vsfm::FontEngine::Get().OpenFont(desc);

    if(!m_face)
    {
        desc.faceName = L"Arial";
        m_face = vsfm::FontEngine::Get().OpenFont(desc);
    }

    if(m_face)
    {
        m_ascent = ((m_face->Metrics().ascent + 4) >> 3);
        m_descent = ((m_face->Metrics().descent + 4) >> 3);
    }
}

// CWord

CWord::CWord(const STSStyle& style, CStringW str, int ktype, int kstart, int kend, double scalex, double scaley)
    : m_style(style), m_str(str)
    , m_width(0), m_ascent(0), m_descent(0)
    , m_ktype(ktype), m_kstart(kstart), m_kend(kend), m_kkReveal(-1)
    , m_flipStart(-1), m_flipDurCS(0), m_flipDir(0)
    , m_cfadeStart(-1), m_cfadeDurCS(0), m_cfadeMode(0)
    , m_flipApplied(false), m_cfadeApplied(false)
    , m_scalex(scalex), m_scaley(scaley)
    , m_fDrawn(false), m_p(INT_MAX, INT_MAX)
    , m_fLineBreak(false), m_fWhiteSpaceChar(false)
    , m_pOpaqueBox(NULL), isOpaqueBox(false)
#ifdef _VSMOD
    , m_arcApplied(false)
    , m_pathApplied(false)
    , m_cylApplied(false)
    , m_waveApplied(false)
#endif
{
    if(str.IsEmpty())
    {
        m_fWhiteSpaceChar = m_fLineBreak = true;
    }

    CMyFont font(m_style);
    m_ascent = (int)(m_style.fontScaleY / 100 * font.m_ascent);
    m_descent = (int)(m_style.fontScaleY / 100 * font.m_descent);
    m_width = 0;
}

CWord::~CWord()
{
    if(m_pOpaqueBox) delete m_pOpaqueBox;
}

bool CWord::Append(CWord* w)
{
    if(!(m_style == w->m_style)
       || m_fLineBreak || w->m_fLineBreak
       || w->m_kstart != w->m_kend || m_ktype != w->m_ktype) return(false);

#ifdef _VSMOD // patch m017. arc text
    /* Arc layout assigns each glyph its own rotation from its horizontal
     * position, so single-character words must never be compacted back into
     * a run. */
    if(m_style.mod_arcRadius != 0 || m_style.mod_waveAmp != 0 || m_style.mod_pathEnabled || m_style.mod_cylRadius != 0) return(false);
#endif
#ifdef _VSMOD // patch m029. typewriter text
    /* Typewriter characters carry individual reveal times and must never be
     * compacted back into a run either. */
    if(m_kkReveal >= 0 || w->m_kkReveal >= 0) return(false);
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
    if(m_flipStart >= 0 || w->m_flipStart >= 0 || m_cfadeStart >= 0 || w->m_cfadeStart >= 0) return(false);
#endif

    m_fWhiteSpaceChar = m_fWhiteSpaceChar && w->m_fWhiteSpaceChar;
    m_str += w->m_str;
    m_width += w->m_width;

    m_fDrawn = false;
    m_p = CPoint(INT_MAX, INT_MAX);

    return(true);
}

#ifdef _VSMOD // patch m021. corner pin
/* Projective map from the unit square to the quad (qx,qy), corners clockwise
 * from top-left: x=(a u+b v+c)/(g u+h v+1), y=(d u+e v+f)/(g u+h v+1).
 * Solved as an 8x8 linear system by Gauss-Jordan elimination with partial
 * pivoting in IEEE double arithmetic; no transcendental functions are
 * involved, so the result is bit-identical across platforms. Returns false
 * for degenerate quads. */
static bool SolvePinHomography(const double qx[4], const double qy[4], double H[8])
{
    static const double uu[4] = {0.0, 1.0, 1.0, 0.0};
    static const double vv[4] = {0.0, 0.0, 1.0, 1.0};
    double A[8][9];
    for(int i = 0; i < 4; i++)
    {
        const double u = uu[i], v = vv[i];
        double* r0 = A[i * 2];
        double* r1 = A[i * 2 + 1];
        for(int k = 0; k < 9; k++) { r0[k] = 0.0; r1[k] = 0.0; }
        r0[0] = u; r0[1] = v; r0[2] = 1.0;
        r0[6] = -u * qx[i]; r0[7] = -v * qx[i];
        r0[8] = qx[i];
        r1[3] = u; r1[4] = v; r1[5] = 1.0;
        r1[6] = -u * qy[i]; r1[7] = -v * qy[i];
        r1[8] = qy[i];
    }
    for(int col = 0; col < 8; col++)
    {
        int piv = col;
        for(int r = col + 1; r < 8; r++)
            if(fabs(A[r][col]) > fabs(A[piv][col])) piv = r;
        if(fabs(A[piv][col]) < 1e-12) return false;
        if(piv != col)
            for(int k = col; k < 9; k++)
            {
                const double t = A[col][k];
                A[col][k] = A[piv][k];
                A[piv][k] = t;
            }
        for(int r = 0; r < 8; r++)
        {
            if(r == col) continue;
            const double f = A[r][col] / A[col][col];
            if(f == 0.0) continue;
            for(int k = col; k < 9; k++)
                A[r][k] -= f * A[col][k];
        }
    }
    for(int i = 0; i < 8; i++) H[i] = A[i][8] / A[i][i];
    return true;
}
#endif

void CWord::Paint(CPoint p, CPoint org)
{
    if(!m_str) return;

    if(!m_fDrawn)
    {
        if(!CreatePath()) return;

        Transform(CPoint((org.x - p.x) * 8, (org.y - p.y) * 8));

#ifdef _VSMOD // patch m021. corner pin
        /* Projective corner-pin warp, applied to the fully transformed path
         * in screen space: a path point q lands at screen position q + p
         * (eighth-pixel units), so normalise q + p into the line layout
         * box, push the unit-square coordinates through the homography and
         * re-relativise against p. Runs once per word inside the m_fDrawn
         * cache block, so no accumulation guard is needed. */
        if(m_style.mod_pinEnabled && m_style.mod_pinBbw != 0 && m_style.mod_pinBbh != 0)
        {
            /* Path points are in 1/64-pixel units while paint positions and
             * the line layout box are in 1/8 pixels (the pivot multiplication
             * in the Transform call above is the same conversion). Everything
             * is lifted to 64ths here; the pin corners are output pixels. */
            double qx[4], qy[4], H[8];
            for(int pi = 0; pi < 4; pi++)
            {
                qx[pi] = m_style.mod_pinX[pi] * 64.0;
                qy[pi] = m_style.mod_pinY[pi] * 64.0;
            }
            if(SolvePinHomography(qx, qy, H))
            {
                const double px64 = p.x * 8.0;
                const double py64 = p.y * 8.0;
                const double bx = m_style.mod_pinBbx * 8.0;
                const double by = m_style.mod_pinBby * 8.0;
                const double bw = m_style.mod_pinBbw * 8.0;
                const double bh = m_style.mod_pinBbh * 8.0;
                for(size_t i = 0; i < mPathPoints; i++)
                {
                    const double sx = mpPathPoints[i].x + px64;
                    const double sy = mpPathPoints[i].y + py64;
                    const double u = (sx - bx) / bw;
                    const double v = (sy - by) / bh;
                    const double den = H[6] * u + H[7] * v + 1.0;
                    if(!(fabs(den) > 1e-9)) continue;
                    const double wx = (H[0] * u + H[1] * v + H[2]) / den;
                    const double wy = (H[3] * u + H[4] * v + H[5]) / den;
                    mpPathPoints[i].x = (int)floor(wx - px64 + 0.5);
                    mpPathPoints[i].y = (int)floor(wy - py64 + 0.5);
                }
            }
        }
    #endif
#ifdef _VSMOD // patch m054. mesh warp
        /* Piecewise-bilinear mesh warp in screen space (64ths of a pixel, same
         * lifting as the corner pin above). Inside the grid every point is carried
         * by its cell; outside it follows the nearest border point rigidly so text
         * poking out of the mesh does not tear. */
        if(m_style.mod_warpEnabled && m_style.mod_warpCols >= 2 && m_style.mod_warpRows >= 2
           && m_style.mod_warpNodes.size() >= (size_t)(2 * m_style.mod_warpCols * m_style.mod_warpRows))
        {
            const int wc = m_style.mod_warpCols, wr = m_style.mod_warpRows;
            const double rx0 = m_style.mod_warpRect[0] * 64.0, ry0 = m_style.mod_warpRect[1] * 64.0;
            const double cw = (m_style.mod_warpRect[2] * 64.0 - rx0) / (wc - 1);
            const double ch = (m_style.mod_warpRect[3] * 64.0 - ry0) / (wr - 1);
            const double px64 = p.x * 8.0;
            const double py64 = p.y * 8.0;
            const double* nd = &m_style.mod_warpNodes[0];
            for(size_t i = 0; i < mPathPoints; i++)
            {
                const double sx = mpPathPoints[i].x + px64;
                const double sy = mpPathPoints[i].y + py64;
                double u = (sx - rx0) / cw, v = (sy - ry0) / ch;
                const double cu = u < 0 ? 0 : (u > wc - 1 ? wc - 1 : u);
                const double cv = v < 0 ? 0 : (v > wr - 1 ? wr - 1 : v);
                int ci = (int)floor(cu), cj = (int)floor(cv);
                if(ci > wc - 2) ci = wc - 2;
                if(cj > wr - 2) cj = wr - 2;
                const double fu = cu - ci, fv = cv - cj;
                const double* n00 = nd + 2 * (cj * wc + ci);
                const double* n10 = n00 + 2;
                const double* n01 = n00 + 2 * wc;
                const double* n11 = n01 + 2;
                const double mx = (1 - fv) * ((1 - fu) * n00[0] + fu * n10[0]) + fv * ((1 - fu) * n01[0] + fu * n11[0]);
                const double my = (1 - fv) * ((1 - fu) * n00[1] + fu * n10[1]) + fv * ((1 - fu) * n01[1] + fu * n11[1]);
                const double wx = mx * 64.0 + (sx - (rx0 + cu * cw));
                const double wy = my * 64.0 + (sy - (ry0 + cv * ch));
                mpPathPoints[i].x = (int)floor(wx - px64 + 0.5);
                mpPathPoints[i].y = (int)floor(wy - py64 + 0.5);
            }
        }
#endif


        if(!ScanConvert()) return;

        if(m_style.borderStyle == 0 && (m_style.outlineWidthX + m_style.outlineWidthY > 0))
        {
            if(!CreateWidenedRegion((int)(m_style.outlineWidthX + 0.5), (int)(m_style.outlineWidthY + 0.5))) return;
        }
        else if(m_style.borderStyle == 1)
        {
            if(!CreateOpaqueBox()) return;
        }

        m_fDrawn = true;

        if(!Rasterize(p.x & 7, p.y & 7, m_style.fBlur, m_style.fGaussianBlur)) return;
    }
    else if((m_p.x & 7) != (p.x & 7) || (m_p.y & 7) != (p.y & 7))
    {
        Rasterize(p.x & 7, p.y & 7, m_style.fBlur, m_style.fGaussianBlur);
    }

    m_p = p;

    if(m_pOpaqueBox)
        m_pOpaqueBox->Paint(p, org);
}

#include "../compat/det_float.h"
#include "../compat/det_math.h"

/* The path is moved to screen space in single precision with the operations
 * of upstream's SSE code, one point at a time; see compat/det_float.h for why
 * this gives the same result on every CPU. Nothing below may be contracted
 * into an FMA: meson.build turns that off for GCC and Clang, and these cover
 * the compilers that honour a pragma for it. */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

void CWord::Transform(CPoint org)
{
    using vsfm::MaxSs;
    using vsfm::MinSs;

    const double scalex = isOpaqueBox ? 1 : m_style.fontScaleX / 100;
    const double scaley = isOpaqueBox ? 1 : m_style.fontScaleY / 100;

    /* Upstream's angle conversion, 3.1415 and all; changing it would move
     * every rotated glyph. */
    const float caz = (float)vsfm::DetCos((3.1415 / 180) * m_style.fontAngleZ);
    const float saz = (float)vsfm::DetSin((3.1415 / 180) * m_style.fontAngleZ);
    const float cax = (float)vsfm::DetCos((3.1415 / 180) * m_style.fontAngleX);
    const float sax = (float)vsfm::DetSin((3.1415 / 180) * m_style.fontAngleX);
    const float cay = (float)vsfm::DetCos((3.1415 / 180) * m_style.fontAngleY);
    const float say = (float)vsfm::DetSin((3.1415 / 180) * m_style.fontAngleY);

    const float xscale = (float)scalex;
    const float yscale = (float)scaley;
    const float xshift = (float)m_style.fontShiftX;
    const float yshift = (float)m_style.fontShiftY;
    const float xorg = (float)org.x;
    const float yorg = (float)org.y;
    float xzoomf = (float)(m_scalex * 20000.0);
    float yzoomf = (float)(m_scaley * 20000.0);
#ifdef _VSMOD // patch m024. true perspective
    /* \persp(dist): user camera distance in output pixels. The projection
     * denominators below work in eighth-pixel units scaled by m_scale*,
     * which the legacy m_scale* * 20000 matches at distance 2500 eighths
     * (312 output px at scale 1/8); hence dist * 64 * m_scale*. When the
     * text crosses the camera plane the MaxSs clamp below bounds the
     * projection instead of inverting it, so distances smaller than half
     * the line width produce compressed artefacts rather than flips. */
    if(m_style.mod_perspDist > 0)
    {
        xzoomf = (float)(m_style.mod_perspDist * 64.0 * m_scalex);
        yzoomf = (float)(m_style.mod_perspDist * 64.0 * m_scaley);
    }
#endif

#ifdef _VSMOD
    const double xrnd = m_style.mod_rand.X * 100;
    const double yrnd = m_style.mod_rand.Y * 100;
    const double zrnd = m_style.mod_rand.Z * 100;
    const bool is_dist = m_style.mod_distort.enabled;
    const float z0 = (float)m_style.mod_z;

    vsfm_srand(m_style.mod_rand.Seed);
#else
    const double xrnd = 0, yrnd = 0, zrnd = 0;
    const bool is_dist = false;
    const float z0 = 0;
#endif
    const bool jitter = xrnd != 0 || yrnd != 0 || zrnd != 0;

    // patch m008. distort: P = P0 + (P1 - P0)u + (P3 - P0)v + (P0 + P2 - P1 - P3)uv
    float minx = 2147483648.0f, miny = 2147483648.0f;   // (float)INT_MAX
    float xsz = 0, ysz = 0, rxsz = 0, rysz = 0;
    float dst1x = 0, dst1y = 0, dst3x = 0, dst3y = 0, dst213x = 0, dst213y = 0;

#ifdef _VSMOD
    if(is_dist)
    {
        float maxx = -2147483648.0f, maxy = -2147483648.0f;
        for(size_t i = 0; i < mPathPoints; i++)
        {
            const float px = (float)mpPathPoints[i].x;
            const float py = (float)mpPathPoints[i].y;
            minx = MinSs(minx, px);
            miny = MinSs(miny, py);
            maxx = MaxSs(maxx, px);
            maxy = MaxSs(maxy, py);
        }

        xsz = MaxSs(maxx - minx, 0.0f);
        ysz = MaxSs(maxy - miny, 0.0f);

        /* Upstream multiplies by RCPSS's estimate of 1/size rather than
         * dividing. A shape with no width or height gets an infinite
         * reciprocal and its points become NaN, which CvtTruncSs maps to
         * INT32_MIN exactly as the instruction does. */
        rxsz = vsfm::RcpIntel(xsz);
        rysz = vsfm::RcpIntel(ysz);

        dst1x = (float)m_style.mod_distort.pointsx[0];
        dst1y = (float)m_style.mod_distort.pointsy[0];
        dst3x = (float)m_style.mod_distort.pointsx[2];
        dst3y = (float)m_style.mod_distort.pointsy[2];
        dst213x = ((float)m_style.mod_distort.pointsx[1] - dst1x) - dst3x;
        dst213y = ((float)m_style.mod_distort.pointsy[1] - dst1y) - dst3y;
    }
#endif

    /* patch m003. \rnd jitter is drawn four points at a time, as upstream's
     * SSE code did: x, y and z for each of four lanes, the lanes in reverse
     * point order, and a full four draws even for a final group of fewer
     * points. The pattern a given \rnds seed produces depends on this. */
    float rx[4] = {0, 0, 0, 0}, ry[4] = {0, 0, 0, 0}, rz[4] = {0, 0, 0, 0};

    for(size_t i = 0; i < mPathPoints; i++)
    {
        const size_t lane = 3 - (i & 3);

        if(jitter && (i & 3) == 0)
        {
            for(int k = 0; k < 4; k++)
            {
                rx[k] = xrnd > 0 ? (float)(xrnd - vsfm_rand() % (int)(xrnd * 2 + 1)) : 0;
                ry[k] = yrnd > 0 ? (float)(yrnd - vsfm_rand() % (int)(yrnd * 2 + 1)) : 0;
                rz[k] = zrnd > 0 ? (float)(zrnd - vsfm_rand() % (int)(zrnd * 2 + 1)) : 0;
            }
        }

        float px = (float)mpPathPoints[i].x;
        float py = (float)mpPathPoints[i].y;
        float pz = z0;

        if(is_dist)
        {
            const float u = (px - minx) * rxsz;
            const float v = (py - miny) * rysz;

            float x = dst213x * u;
            x = x * v;
            x = x + dst3x * v;
            x = x + dst1x * u;
            x = x * xsz;
            x = x + minx;

            float y = dst213y * u;
            y = y * v;
            y = y + dst3y * v;
            y = y + dst1y * u;
            y = y * ysz;
            y = y + miny;

            px = x;
            py = y;
        }

        if(jitter)
        {
            if(xrnd != 0) px = px + rx[lane] * 0.01f;
            if(yrnd != 0) py = py + ry[lane] * 0.01f;
            if(zrnd != 0) pz = pz + rz[lane] * 0.01f;
        }

        // shear (\fax, \fay) and scale
        float tx = m_style.fontShiftX != 0 ? xshift * py + px : px;
        tx = tx * xscale - xorg;
        float ty = m_style.fontShiftY != 0 ? yshift * px + py : py;
        ty = ty * yscale - yorg;

        // \frz
        const float x1 = tx * caz + ty * saz;
        const float y1 = ty * caz - tx * saz;

        // \frx
        const float y2 = y1 * cax + pz * sax;
        const float z2 = y1 * sax - pz * cax;

        // \fry
        const float x3 = x1 * cay + z2 * say;
        const float z3 = x1 * say - z2 * cay;

        // perspective
        float x = (x3 * xzoomf) / MaxSs(z3 + xzoomf, 1000.0f);
        float y = (y2 * yzoomf) / MaxSs(z3 + yzoomf, 1000.0f);

        x = x + xorg;
        y = y + yorg;
        x = x + 0.5f;
        y = y + 0.5f;

        mpPathPoints[i].x = vsfm::CvtTruncSs(x);
        mpPathPoints[i].y = vsfm::CvtTruncSs(y);
    }
}

bool CWord::CreateOpaqueBox()
{
    if(m_pOpaqueBox) return(true);

    STSStyle style = m_style;
    style.borderStyle = 0;
    style.outlineWidthX = style.outlineWidthY = 0;
    style.colors[0] = m_style.colors[2];
    style.alpha[0] = m_style.alpha[2];

    int w = (int)(m_style.outlineWidthX + 0.5);
    int h = (int)(m_style.outlineWidthY + 0.5);

    CStringW str;
    str.Format(L"m %d %d l %d %d %d %d %d %d",
               -w, -h,
               m_width + w, -h,
               m_width + w, m_ascent + m_descent + h,
               -w, m_ascent + m_descent + h);

    m_pOpaqueBox = DNew CPolygon(style, str, 0, 0, 0, 1.0 / 8, 1.0 / 8, 0);
    m_pOpaqueBox->isOpaqueBox = true;

    return(!!m_pOpaqueBox);
}

// CText

CText::CText(const STSStyle& style, CStringW str, int ktype, int kstart, int kend, double scalex, double scaley)
    : CWord(style, str, ktype, kstart, kend, scalex, scaley)
{
    if(m_str == L" ")
    {
        m_fWhiteSpaceChar = true;
    }

    CMyFont font(m_style);
    if(!font.IsValid()) return;

#ifdef _VSMOD // patch m007. symbol rotating
    double t = (double)m_style.mod_fontOrient * 3.1415926 / 1800;
#endif
    /* The original also took this branch when (long)GetVersion() < 0, i.e. on
     * Windows 9x, whose GDI mismeasured whole runs. That has not been a live
     * case for two decades and there is no portable equivalent. */
    if(m_style.fontSpacing)
    {
        for(LPCWSTR s = m_str; *s; s++)
        {
            CSize extent;
            if(!font.m_face->TextExtent(s, 1, &extent))
            {
                ASSERT(0);
                return;
            }
#ifdef _VSMOD // patch m007. symbol rotating
            m_width += (int)(extent.cx * fabs(vsfm::DetCos(t)) + extent.cy * fabs(vsfm::DetSin(t)) + m_style.fontSpacing);
#else
            m_width += extent.cx + (int)m_style.fontSpacing;
#endif
        }
//			m_width -= (int)m_style.fontSpacing; // TODO: subtract only at the end of the line
    }
    else
    {
        CSize extent;
        if(!font.m_face->TextExtent(m_str, m_str.GetLength(), &extent))
        {
            ASSERT(0);
            return;
        }
#ifdef _VSMOD // patch m007. symbol rotating
        m_width += (int)(extent.cx * fabs(vsfm::DetCos(t)) + extent.cy * fabs(vsfm::DetSin(t)));
#else
        m_width += extent.cx;
#endif
    }

    m_width = (int)(m_style.fontScaleX / 100 * m_width + 4) >> 3;
}

CWord* CText::Copy()
{
    return(DNew CText(*this));
}

bool CText::Append(CWord* w)
{
    return(dynamic_cast<CText*>(w) && CWord::Append(w));
}

bool CText::CreatePath()
{
    CMyFont font(m_style);
    if(!font.IsValid()) return(false);

    vsfm::GlyphPath path;
    int width = 0;

    if(m_style.fontSpacing)
    {
        bool bFirstPath = true;

        for(LPCWSTR s = m_str; *s;)
        {
            /* Advance whole code points: measuring or drawing a lone surrogate
             * half renders a broken glyph for non-BMP text. */
            int charLen = 1;
            if(s[1])
            {
                const unsigned wc = (unsigned)(unsigned short)s[0];
                const unsigned wc2 = (unsigned)(unsigned short)s[1];
                if(wc >= 0xD800 && wc <= 0xDBFF && wc2 >= 0xDC00 && wc2 <= 0xDFFF)
                    charLen = 2;
            }

            CSize extent;
            if(!font.m_face->TextExtent(s, charLen, &extent))
            {
                ASSERT(0);
                return(false);
            }

            /* One glyph at a time, each laid down at the running pen position
             * -- the shape of the old PartialBeginPath/TextOutW/PartialEndPath
             * loop, minus the HDC. */
            path.clear();
            font.m_face->AppendString(s, charLen, 0, 0, path);
            AppendPath(path, width, 0, bFirstPath);
            bFirstPath = false;

            width += extent.cx + (int)m_style.fontSpacing;
            s += charLen;
        }
    }
    else
    {
        font.m_face->AppendString(m_str, m_str.GetLength(), 0, 0, path);
        SetPath(path);
    }

    return(true);
}

// CPolygon

CPolygon::CPolygon(const STSStyle& style, CStringW str, int ktype, int kstart, int kend, double scalex, double scaley, int baseline)
    : CWord(style, str, ktype, kstart, kend, scalex, scaley)
    , m_scalex(scalex), m_scaley(scaley), m_baseline(baseline)
{
    ParseStr();
}

CPolygon::~CPolygon()
{
}

CWord* CPolygon::Copy()
{
    return(DNew CPolygon(m_style, m_str, m_ktype, m_kstart, m_kend, m_scalex, m_scaley, m_baseline));
}

bool CPolygon::Append(CWord* w)
{
    int width = m_width;

    CPolygon* p = dynamic_cast<CPolygon*>(w);
    if(!p) return(false);

    // TODO
    return(false);

    return(true);
}

bool CPolygon::GetLONG(CStringW& str, LONG& ret)
{
    double dblVal = 0;
    LPWSTR s = (LPWSTR)(LPCWSTR)str, e = s;
    dblVal = vsfm::WcsToD(str, &e);
    ret = std::round(dblVal);
    str = str.Mid(e - s);
    return(e > s);
}
bool CPolygon::Get6BitFixedPoint(CStringW& str, LONG& ret)
{
    LPWSTR s = (LPWSTR)(LPCWSTR)str, e = s;
    ret = vsfm::WcsToD(str, &e) * 64;
    str.Delete(0, e - s);
    return(e > s);
}
bool CPolygon::GetPOINT(CStringW& str, POINT& ret)
{
    return(Get6BitFixedPoint(str, ret.x) && Get6BitFixedPoint(str, ret.y));
}

bool CPolygon::ParseStr()
{
    if(m_pathTypesOrg.GetCount() > 0) return(true);

    CPoint p;
    int i, j, lastsplinestart = -1, firstmoveto = -1, lastmoveto = -1;

    CStringW str = m_str;
    str.SpanIncluding(L"mnlbspc 0123456789");
    str.Replace(L"m", L"*m");
    str.Replace(L"n", L"*n");
    str.Replace(L"l", L"*l");
    str.Replace(L"b", L"*b");
    str.Replace(L"s", L"*s");
    str.Replace(L"p", L"*p");
    str.Replace(L"c", L"*c");

    int k = 0;
    for(CStringW s = str.Tokenize(L"*", k); !s.IsEmpty(); s = str.Tokenize(L"*", k))
    {
        WCHAR c = s[0];
        s.TrimLeft(L"mnlbspc ");
        switch(c)
        {
        case 'm':
            lastmoveto = m_pathTypesOrg.GetCount();
            if(firstmoveto == -1) firstmoveto = lastmoveto;
            while(GetPOINT(s, p))
            {
                m_pathTypesOrg.Add(PT_MOVETO);
                m_pathPointsOrg.Add(p);
            }
            break;
        case 'n':
            while(GetPOINT(s, p))
            {
                m_pathTypesOrg.Add(PT_MOVETONC);
                m_pathPointsOrg.Add(p);
            }
            break;
        case 'l':
            if (m_pathPointsOrg.GetCount() < 1) break;
            while(GetPOINT(s, p))
            {
                m_pathTypesOrg.Add(PT_LINETO);
                m_pathPointsOrg.Add(p);
            }
            break;
        case 'b':
            j = m_pathTypesOrg.GetCount();
            if (j < 1) break;
            while(GetPOINT(s, p))
            {
                m_pathTypesOrg.Add(PT_BEZIERTO);
                m_pathPointsOrg.Add(p);
                j++;
            }
            j = m_pathTypesOrg.GetCount() - ((m_pathTypesOrg.GetCount() - j) % 3);
            m_pathTypesOrg.SetCount(j);
            m_pathPointsOrg.SetCount(j);
            break;
        case 's':
            if (m_pathPointsOrg.GetCount() < 1) break;
            j = lastsplinestart = m_pathTypesOrg.GetCount();
            i = 3;
            while(i-- && GetPOINT(s, p))
            {
                m_pathTypesOrg.Add(PT_BSPLINETO);
                m_pathPointsOrg.Add(p);
                j++;
            }
            if(m_pathTypesOrg.GetCount() - lastsplinestart < 3)
            {
                m_pathTypesOrg.SetCount(lastsplinestart);
                m_pathPointsOrg.SetCount(lastsplinestart);
                lastsplinestart = -1;
            }
            // no break here
        case 'p':
            if (m_pathPointsOrg.GetCount() < 3) break;
            while(GetPOINT(s, p))
            {
                m_pathTypesOrg.Add(PT_BSPLINEPATCHTO);
                m_pathPointsOrg.Add(p);
                j++;
            }
            break;
        case 'c':
            if(lastsplinestart > 0)
            {
                m_pathTypesOrg.Add(PT_BSPLINEPATCHTO);
                m_pathTypesOrg.Add(PT_BSPLINEPATCHTO);
                m_pathTypesOrg.Add(PT_BSPLINEPATCHTO);
                p = m_pathPointsOrg[lastsplinestart-1]; // we need p for temp storage, because operator [] will return a reference to CPoint and Add() may reallocate its internal buffer (this is true for MFC 7.0 but not for 6.0, hehe)
                m_pathPointsOrg.Add(p);
                p = m_pathPointsOrg[lastsplinestart];
                m_pathPointsOrg.Add(p);
                p = m_pathPointsOrg[lastsplinestart+1];
                m_pathPointsOrg.Add(p);
                lastsplinestart = -1;
            }
            break;
        default:
            break;
        }
    }

    if(lastmoveto == -1 || firstmoveto > 0)
    {
        m_pathTypesOrg.RemoveAll();
        m_pathPointsOrg.RemoveAll();
        return(false);
    }

    int minx = INT_MAX, miny = INT_MAX, maxx = -INT_MAX, maxy = -INT_MAX;

    for(i = 0; i < m_pathTypesOrg.GetCount(); i++)
    {
        m_pathPointsOrg[i].x = (int)(m_scalex * m_pathPointsOrg[i].x);
        m_pathPointsOrg[i].y = (int)(m_scaley * m_pathPointsOrg[i].y);
        if(minx > m_pathPointsOrg[i].x) minx = m_pathPointsOrg[i].x;
        if(miny > m_pathPointsOrg[i].y) miny = m_pathPointsOrg[i].y;
        if(maxx < m_pathPointsOrg[i].x) maxx = m_pathPointsOrg[i].x;
        if(maxy < m_pathPointsOrg[i].y) maxy = m_pathPointsOrg[i].y;
    }

    m_width = std::max(maxx - minx, 0);
    m_ascent = std::max(maxy - miny, 0);

    int baseline = (int)(64 * m_scaley * m_baseline);
    m_descent = baseline;
    m_ascent -= baseline;

    m_width = ((int)(m_style.fontScaleX / 100 * m_width) + 4) >> 3;
    m_ascent = ((int)(m_style.fontScaleY / 100 * m_ascent) + 4) >> 3;
    m_descent = ((int)(m_style.fontScaleY / 100 * m_descent) + 4) >> 3;

    return(true);
}

bool CPolygon::CreatePath()
{
    int len = m_pathTypesOrg.GetCount();
    if(len == 0) return(false);

    if(mPathPoints != len)
    {
        mpPathTypes = (BYTE*)realloc(mpPathTypes, len * sizeof(BYTE));
        mpPathPoints = (POINT*)realloc(mpPathPoints, len * sizeof(POINT));
        if(!mpPathTypes || !mpPathPoints) return(false);
        mPathPoints = len;
    }

    memcpy(mpPathTypes, m_pathTypesOrg.GetData(), len * sizeof(BYTE));
    memcpy(mpPathPoints, m_pathPointsOrg.GetData(), len * sizeof(POINT));

    return(true);
}

// CClipper

CClipper::CClipper(CStringW str, CSize size, double scalex, double scaley, bool inverse)
    : CPolygon(STSStyle(), str, 0, 0, 0, scalex, scaley, 0)
{
    m_size.cx = m_size.cy = 0;
    m_pAlphaMask = NULL;

    if(size.cx < 0 || size.cy < 0 || !(m_pAlphaMask = DNew BYTE[size.cx*size.cy])) return;

    m_size = size;
    m_inverse = inverse;

    memset(m_pAlphaMask, 0, size.cx * size.cy);

    Paint(CPoint(0, 0), CPoint(0, 0));

    int w = mOverlayWidth, h = mOverlayHeight;

    int x = (mOffsetX + 4) >> 3, y = (mOffsetY + 4) >> 3;
    int xo = 0, yo = 0;

    if(x < 0)
    {
        xo = -x;
        w -= -x;
        x = 0;
    }
    if(y < 0)
    {
        yo = -y;
        h -= -y;
        y = 0;
    }
    if(x + w > m_size.cx) w = m_size.cx - x;
    if(y + h > m_size.cy) h = m_size.cy - y;

    if(w <= 0 || h <= 0) return;

    const BYTE* src = mpOverlayBuffer + 2 * (mOverlayWidth * yo + xo);
    BYTE* dst = m_pAlphaMask + m_size.cx * y + x;

    while(h--)
    {
        for(ptrdiff_t wt = 0; wt < w; ++wt)
            dst[wt] = src[wt*2];

        src += 2 * mOverlayWidth;
        dst += m_size.cx;
    }

    if(inverse)
    {
        BYTE* dst = m_pAlphaMask;
        for(ptrdiff_t i = size.cx * size.cy; i > 0; --i, ++dst)
            *dst = 0x40 - *dst; // mask is 6 bit
    }
}

CClipper::~CClipper()
{
    if(m_pAlphaMask) delete [] m_pAlphaMask;
    m_pAlphaMask = NULL;
}

CWord* CClipper::Copy()
{
    return(DNew CClipper(m_str, m_size, m_scalex, m_scaley, m_inverse));
}

bool CClipper::Append(CWord* w)
{
    return(false);
}

// CLine

CLine::~CLine()
{
    POSITION pos = GetHeadPosition();
    while(pos) delete GetNext(pos);
}

void CLine::Compact()
{
    POSITION pos = GetHeadPosition();
    while(pos)
    {
        CWord* w = GetNext(pos);
        if(!w->m_fWhiteSpaceChar) break;

        m_width -= w->m_width;
        delete w;
        RemoveHead();
    }

    pos = GetTailPosition();
    while(pos)
    {
        CWord* w = GetPrev(pos);
        if(!w->m_fWhiteSpaceChar) break;

        m_width -= w->m_width;
        delete w;
        RemoveTail();
    }

    if(IsEmpty()) return;

    CLine l;
    l.AddTailList(this);
    RemoveAll();

    CWord* last = NULL;

    pos = l.GetHeadPosition();
    while(pos)
    {
        CWord* w = l.GetNext(pos);

        if(!last || !last->Append(w))
            AddTail(last = w->Copy());
    }

    m_ascent = m_descent = m_borderX = m_borderY = 0;

    pos = GetHeadPosition();
    while(pos)
    {
        CWord* w = GetNext(pos);

        if(m_ascent < w->m_ascent) m_ascent = w->m_ascent;
        if(m_descent < w->m_descent) m_descent = w->m_descent;
        if(m_borderX < w->m_style.outlineWidthX) m_borderX = (int)(w->m_style.outlineWidthX + 0.5);
        if(m_borderY < w->m_style.outlineWidthY) m_borderY = (int)(w->m_style.outlineWidthY + 0.5);
    }
}

#ifdef _VSMOD // patch m006. moveable vector clip
#ifdef _VSMOD // patch m036. cylinder text
/* \cyl(radius[,angle[,speed]]): wrap the line baseline onto a vertical-axis
 * cylinder. radius is output pixels; angle is the initial rotation in
 * degrees and speed the roll rate in degrees per second (0 = static).
 * Each glyph midpoint at advance u from the line center maps to cylinder
 * angle theta = u/R + rot(t): the glyph center is displaced horizontally
 * to R*sin(theta) and rotated about its own vertical axis by theta so the
 * orientation matches the tangent plane (the within-glyph foreshortening
 * emerges from the rotation itself). Combine with \persp for camera
 * depth. Pivot discipline identical to arc. */
static inline void ApplyCylToWord(CWord* w, int x0, int lineWidth, int penx,
                                  REFERENCE_TIME rt, int& x, int& y, CPoint& org)
{
    const double R = w->m_style.mod_cylRadius;
    if(R == 0) return;
    const double R8 = R * 8.0;
    const double centerX = x0 + lineWidth / 2.0;
    const double mx = penx + w->m_width / 2.0;
    const double u = mx - centerX;
    const double rot = w->m_style.mod_cylAngle
                     + w->m_style.mod_cylSpeed * ((double)rt / 10000000.0);

    const double theta = u / R8 + rot * (3.14159265358979323846 / 180.0);
    const double xc = centerX + R8 * vsfm::DetSin(theta);
    const double dx = xc - mx;
    x += (int)floor(dx + 0.5);
    if(!w->m_cylApplied)
    {
        w->m_style.fontAngleY += theta * (180.0 / 3.14159265358979323846);
        w->m_cylApplied = true;
    }
    org.x = (int)floor(mx + dx + 0.5);
}

#ifdef _VSMOD // patch m044. per-char flip/fade animation
/* \flip([dur[,stagger[,dir]]]): each character rotates in from edge-on to
 * flat, staggered in writing order. dur/stagger are centiseconds; dir picks
 * the edge the face initially points away to: 0 left, 1 right (vertical
 * axis), 2 up, 3 down (horizontal axis). Angle mutation follows the cyl
 * once-per-frame guard discipline; words rebuild every frame. */
static inline void ApplyFlipToWord(CWord* w, int timeMs)
{
    if(w->m_flipStart < 0 || w->m_flipDurCS <= 0) return;
    const double el = (double)timeMs - (double)w->m_flipStart;
    double prog = el / (w->m_flipDurCS * 10.0);
    if(prog < 0) prog = 0;
    if(prog > 1) prog = 1;
    const double angle = 89.9 * (1.0 - prog);
    if(angle < 0.01 || w->m_flipApplied) return;
    const double a = (w->m_flipDir == 1 || w->m_flipDir == 3) ? -angle : angle;
    if(w->m_flipDir <= 1) w->m_style.fontAngleY += a;
    else                  w->m_style.fontAngleX += a;
    w->m_flipApplied = true;
}

/* \cfade([dur[,stagger[,mode[,dir]]]]): per-character alpha ramp. mode 0
 * fades each character in, mode 1 fades out; dir 0 sweeps left-to-right,
 * 1 right-to-left (reversal applied at parse time). Alpha mutation scales
 * every layer once per frame. */
static inline void ApplyCfadeToWord(CWord* w, int timeMs)
{
    if(w->m_cfadeStart < 0 || w->m_cfadeDurCS <= 0) return;
    const double el = (double)timeMs - (double)w->m_cfadeStart;
    double prog = el / (w->m_cfadeDurCS * 10.0);
    if(prog < 0) prog = 0;
    if(prog > 1) prog = 1;
    if(w->m_cfadeMode == 1) prog = 1.0 - prog;
    if(w->m_cfadeApplied) return;
    w->m_cfadeApplied = true;
    for(int ai = 0; ai < 4; ai++)
    {
        const int op = 0xff - w->m_style.alpha[ai];
        w->m_style.alpha[ai] = (BYTE)(0xff - (int)(prog * op + 0.5));
    }
}
#endif

#endif
#ifdef _VSMOD // patch m035. path text
/* \path(drawing): lay the line baseline along an arbitrary ASS vector
 * drawing path. Coordinates are output pixels (same discipline as \pin
 * corners). Supported drawing commands: m (move), l (line), b (cubic
 * bezier, flattened with 16 subdivisions per segment). The polyline is
 * arc-length parameterised in eighth pixels; glyph midpoints ride the
 * path with tangent rotation, pivot discipline identical to arc. */
struct ModPathData
{
    std::vector<double> xs, ys, cum;
    double total;
    bool ok;
    CStringW spec;
    ModPathData() : total(0), ok(false) {}
};

static bool PathScanNumber(LPCWSTR& p, double& out)
{
    while(*p == L' ' || *p == L'\t') p++;
    LPWSTR end = NULL;
    out = vsfm::WcsToD(p, &end);
    if(end == p) return false;
    p = end;
    return true;
}

static void BuildPathData(const CStringW& spec, ModPathData& pd)
{
    pd.xs.clear(); pd.ys.clear(); pd.cum.clear();
    pd.total = 0; pd.ok = false;
    pd.spec = spec;
    /* tokenise: single-letter commands interleaved with coordinate pairs. */
    std::vector<double> px, py;
    LPCWSTR p = (LPCWSTR)spec;
    double cx = 0, cy = 0;
    bool haveStart = false;
    while(*p)
    {
        while(*p == L' ' || *p == L'\t') p++;
        if(!*p) break;
        const WCHAR cmd = *p;
        if(cmd != L'm' && cmd != L'l' && cmd != L'b') { p++; continue; }
        p++;
        if(cmd == L'm')
        {
            double x, y;
            if(!PathScanNumber(p, x) || !PathScanNumber(p, y)) break;
            cx = x; cy = y;
            px.push_back(cx); py.push_back(cy);
            haveStart = true;
        }
        else if(cmd == L'l')
        {
            double x, y;
            while(PathScanNumber(p, x))
            {
                if(!PathScanNumber(p, y)) break;
                if(!haveStart) { px.push_back(x); py.push_back(y); haveStart = true; }
                else { px.push_back(x); py.push_back(y); }
                cx = x; cy = y;
                /* peek: stop when the next token is a command letter */
                LPCWSTR q = p;
                while(*q == L' ' || *q == L'\t') q++;
                if((*q >= L'a' && *q <= L'z') || (*q >= L'A' && *q <= L'Z') || !*q) break;
            }
        }
        else /* 'b' cubic bezier: groups of three control points */
        {
            for(;;)
            {
                double x1, y1, x2, y2, x3, y3;
                LPCWSTR save = p;
                if(!PathScanNumber(p, x1) || !PathScanNumber(p, y1)
                   || !PathScanNumber(p, x2) || !PathScanNumber(p, y2)
                   || !PathScanNumber(p, x3) || !PathScanNumber(p, y3))
                { p = save; break; }
                if(!haveStart) { px.push_back(x1); py.push_back(y1); cx = x1; cy = y1; haveStart = true; }
                /* flatten: 16 subdivisions, Horner-evaluated cubic */
                for(int i = 1; i <= 16; i++)
                {
                    const double t = i / 16.0;
                    const double mt = 1.0 - t;
                    const double bx = mt * mt * mt * cx + 3.0 * mt * mt * t * x1
                                    + 3.0 * mt * t * t * x2 + t * t * t * x3;
                    const double by = mt * mt * mt * cy + 3.0 * mt * mt * t * y1
                                    + 3.0 * mt * t * t * y2 + t * t * t * y3;
                    px.push_back(bx); py.push_back(by);
                }
                cx = x3; cy = y3;
                LPCWSTR q = p;
                while(*q == L' ' || *q == L'\t') q++;
                if((*q >= L'a' && *q <= L'z') || (*q >= L'A' && *q <= L'Z') || !*q) break;
            }
        }
    }
    if(px.size() < 2) return;
    /* arc-length parameterisation in eighth pixels */
    pd.xs.reserve(px.size()); pd.ys.reserve(px.size()); pd.cum.reserve(px.size());
    double acc = 0;
    for(size_t i = 0; i < px.size(); i++)
    {
        const double ex = px[i] * 8.0, ey = py[i] * 8.0;
        if(i > 0)
        {
            const double dx = ex - pd.xs.back(), dy = ey - pd.ys.back();
            acc += sqrt(dx * dx + dy * dy);
        }
        pd.xs.push_back(ex); pd.ys.push_back(ey); pd.cum.push_back(acc);
    }
    pd.total = acc;
    pd.ok = pd.total > 0;
}

/* place one word on the path: u = advance of the glyph baseline midpoint
 * along the line, mapped onto the path by horizontal alignment; the
 * midpoint lands exactly on the path point with tangent rotation. */
static inline void ApplyPathToWord(CWord* w, const ModPathData& pd, int x0, int ybase,
                                   int lineWidth, int penx, int& x, int& y, CPoint& org)
{
    const double mx = penx + w->m_width / 2.0;
    const double u_text = mx - x0;
    double alignOff = 0;
    const int an = w->m_style.scrAlignment;
    const int halign = ((an - 1) % 3) + 1; /* 1 left, 2 center, 3 right */
    if(halign == 2) alignOff = (pd.total - lineWidth) / 2.0;
    else if(halign == 3) alignOff = pd.total - lineWidth;
    double u = alignOff + u_text;
    if(u < 0) u = 0;
    if(u > pd.total) u = pd.total;
    /* locate the segment (linear scan; polylines are short) */
    size_t i = 0;
    while(i + 1 < pd.cum.size() && pd.cum[i + 1] < u) i++;
    double px, py, ang;
    if(i + 1 >= pd.cum.size())
    {
        px = pd.xs.back(); py = pd.ys.back();
        const double dx = pd.xs.back() - pd.xs[pd.xs.size() - 2];
        const double dy = pd.ys.back() - pd.ys[pd.ys.size() - 2];
        ang = vsfm::DetAtan2(dy, dx);
    }
    else
    {
        const double c0 = pd.cum[i], c1 = pd.cum[i + 1];
        const double t = c1 > c0 ? (u - c0) / (c1 - c0) : 0.0;
        px = pd.xs[i] + (pd.xs[i + 1] - pd.xs[i]) * t;
        py = pd.ys[i] + (pd.ys[i + 1] - pd.ys[i]) * t;
        ang = vsfm::DetAtan2(pd.ys[i + 1] - pd.ys[i], pd.xs[i + 1] - pd.xs[i]);
    }
    if(!w->m_pathApplied)
    {
        w->m_style.fontAngleZ += ang * (180.0 / 3.14159265358979323846);
        w->m_pathApplied = true;
    }
    const double dx = px - mx;
    const double dy = py - ybase;
    x += (int)floor(dx + 0.5);
    y += (int)floor(dy + 0.5);
    org.x = (int)floor(mx + dx + 0.5);
    org.y = (int)floor(ybase + dy + 0.5);
}

#endif
#ifdef _VSMOD // patch m017. arc text
/* Arc text layout: the line baseline wraps onto a circle of radius
 * mod_arcRadius output pixels. The circle centre is the rotation origin
 * handed down from Render, which for \pos-positioned lines is exactly the
 * \pos point; the baseline rides radius above it, so the centre of the
 * line sits on top of the circle at angle zero (negative radius mirrors
 * the arrangement for inside-the-circle text). Each glyph
 * rotates about its own baseline midpoint by theta = angle0 + u/R (u = its
 * signed horizontal offset from the line centre): the shape rotation goes
 * through fontAngleZ with the pivot handed over as org, then the midpoint
 * is placed exactly on the circle by shifting the paint position. Rotation
 * about the midpoint followed by translation is the exact decomposition of
 * the rigid transform, and the glyph lands on radius R exactly (unlike a
 * rotation about the circle centre, which would leave it at sqrt(R^2+u^2)).
 * Everything is in eighth-pixels screen space. */
static inline void ApplyArcToWord(CWord* w, int x0, int ybase, int lineWidth,
                                  int penx, int& x, int& y, CPoint& org)
{
    const double R8 = w->m_style.mod_arcRadius * 8.0;
    if(R8 == 0) return;
    const double cx = x0 + lineWidth / 2.0;
    const double cy = ybase + R8;
    const double mx = penx + w->m_width / 2.0;
    const double theta = w->m_style.mod_arcAngle * (3.14159265358979323846 / 180.0)
                         + (mx - cx) / R8;
    if(!w->m_arcApplied)
    {
        w->m_style.fontAngleZ += theta * (180.0 / 3.14159265358979323846);
        w->m_arcApplied = true;
    }
    const double dx = cx + R8 * vsfm::DetSin(theta) - mx;
    const double dy = cy - R8 * vsfm::DetCos(theta) - ybase - R8;
    x += (int)floor(dx + 0.5);
    y += (int)floor(dy + 0.5);
    /* The rotation pivot is the glyph baseline midpoint after the shift: it
     * must move by the same displacement as the paint position, otherwise the
     * fontAngleZ rotation acts about a stale point and flings the glyph. */
    org.x = (int)floor(mx + dx + 0.5);
    org.y = (int)floor(ybase + dy + 0.5);
}

/* \wave(amp,freq[,phase]): displace each glyph vertically on a sine wave
 * running along the line advance direction. amp/freq are output pixels;
 * freq is the full wavelength. The glyph rotates to the wave tangent,
 * pivoting on its displaced baseline midpoint -- same discipline as arc.
 * Line-relative phase reference: the wave shape is intrinsic to the text
 * and does not depend on screen position. */
static inline void ApplyWaveToWord(CWord* w, int x0, int penx, int& x, int& y, CPoint& org)
{
    const double amp = w->m_style.mod_waveAmp;
    const double freq = w->m_style.mod_waveFreq;
    if(amp == 0 || freq == 0) return;
    const double amp8 = amp * 8.0;
    const double freq8 = freq * 8.0;
    const double mx = penx + w->m_width / 2.0;
    const double theta = (mx - x0) / freq8 * (2.0 * 3.14159265358979323846)
                         + w->m_style.mod_wavePhase * (3.14159265358979323846 / 180.0);
    const double dy = amp8 * vsfm::DetSin(theta);
    const double slope = amp * vsfm::DetCos(theta) * (2.0 * 3.14159265358979323846) / freq;
    if(!w->m_waveApplied)
    {
        w->m_style.fontAngleZ += atan(slope) * (180.0 / 3.14159265358979323846);
        w->m_waveApplied = true;
    }
    const int idy = (int)floor(dy + 0.5);
    y += idy;
    org.y += idy;
}
#endif

CRect CLine::PaintShadow(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha, MOD_MOVEVC& mod_vc, REFERENCE_TIME rt)
#else
CRect CLine::PaintShadow(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha)
#endif
{
    CRect bbox(0, 0, 0, 0);

#ifdef _VSMOD // patch m017. arc text
    const int arcX0 = p.x;
#ifdef _VSMOD // patch m035. path text
    ModPathData modPathData;
    bool modPathInit = false;
#endif
    const int arcYBase = p.y + m_ascent;
#endif
#ifdef _VSMOD // patch m025. line-level image textures
    const int imgLineLeft8 = p.x;
    const int imgLineBottom8 = p.y + m_ascent + m_descent;
#endif

    POSITION pos = GetHeadPosition();
    while(pos)
    {
        CWord* w = GetNext(pos);
        if(w->m_fLineBreak) return(bbox); // should not happen since this class is just a line of text without any breaks
#ifdef _VSMOD // patch m029. typewriter text
        if(time < w->m_kkReveal) continue; // m_kkReveal is -1 unless \kk controls this word
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
        /* alpha/angle mutations must precede the per-word colour computation
         * at the top of the loop: paint consumes sw[] colours baked before
         * the transform section, so applying later is a no-op. */
        ApplyFlipToWord(w, time);
        ApplyCfadeToWord(w, time);
#endif

        if(w->m_style.shadowDepthX != 0 || w->m_style.shadowDepthY != 0 || w->m_style.mod_extrudeDepth != 0)
        {
            int x = p.x + (int)(w->m_style.shadowDepthX + 0.5);
#ifdef _VSMOD // patch m001. Vertical fontspacing
            int y = p.y - w->m_style.mod_verticalSpace + m_ascent - w->m_ascent + (int)(w->m_style.shadowDepthY + 0.5);
#else
            int y = p.y + m_ascent - w->m_ascent + (int)(w->m_style.shadowDepthY + 0.5);
#endif
            DWORD a = 0xff - w->m_style.alpha[3];
            if(alpha > 0) a = MulDiv(a, 0xff - alpha, 0xff);
            COLORREF shadow = revcolor(w->m_style.colors[3]) | (a << 24);
            DWORD sw[6] = {shadow, 0xffffffff};

#ifdef _VSMOD // patch m011. jitter
            CPoint mod_jitter = w->m_style.mod_jitter.getOffset(rt);
            x += mod_jitter.x;
            y += mod_jitter.y;
            // patch m010. png background
            // subpixel positioning
            w->m_style.mod_grad.subpixx = x & 7;
            w->m_style.mod_grad.subpixy = y & 7;
            w->m_style.mod_grad.fadalpha = alpha;
            w->m_style.mod_grad.imgLineLeft8 = imgLineLeft8;
            w->m_style.mod_grad.imgLineBottom8 = imgLineBottom8;
#endif
#ifdef _VSMOD // patch m017. arc text
            CPoint worg = org;
#ifdef _VSMOD // patch m035. path text
            if(w->m_style.mod_pathEnabled && !w->m_style.mod_pathStr.IsEmpty())
            {
                if(!modPathInit || modPathData.spec != w->m_style.mod_pathStr)
                {
                    BuildPathData(w->m_style.mod_pathStr, modPathData);
                    modPathInit = true;
                }
                if(modPathData.ok)
                    ApplyPathToWord(w, modPathData, arcX0, arcYBase, m_width, p.x, x, y, worg);
                else
                {
                    ApplyArcToWord(w, arcX0, arcYBase, m_width, p.x, x, y, worg);
                    ApplyWaveToWord(w, arcX0, p.x, x, y, worg);
                }
            }
            else
#endif
            {
                ApplyArcToWord(w, arcX0, arcYBase, m_width, p.x, x, y, worg);
                ApplyWaveToWord(w, arcX0, p.x, x, y, worg);
            }
#ifdef _VSMOD // patch m036. cylinder text
            ApplyCylToWord(w, arcX0, m_width, p.x, rt, x, y, worg);
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
            ApplyFlipToWord(w, time);
            ApplyCfadeToWord(w, time);
#endif
            w->Paint(CPoint(x, y), worg);
#ifdef _VSMOD // patch m023. per-layer blur
            /* Each pass re-rasterizes the overlay at its own blur level
             * whenever a per-layer blur is active; the rasterized path
             * is shared, only the final blur compositing differs. */
            if(w->m_style.mod_shadBlur != 0 || w->m_style.mod_bordBlur != 0)
                w->Rasterize(x & 7, y & 7, w->m_style.fBlur, w->m_style.fGaussianBlur + w->m_style.mod_shadBlur);
#endif
#else
            w->Paint(CPoint(x, y), org);
#endif

#ifdef _VSMOD // patch m019. extrude
            /* \extrude(depth[,angle]): shadow-colour copies at 1px steps along
             * the extrusion direction, far-to-near, forming the solid side of
             * a 3D extrusion. Copies reuse the rasterized word -- pure Draw
             * re-entry, no re-transform. */
            if(w->m_style.mod_extrudeDepth != 0)
            {
                const double erad = w->m_style.mod_extrudeAngle * (3.14159265358979323846 / 180.0);
                const double ecx = vsfm::DetCos(erad) * 8.0, ecy = vsfm::DetSin(erad) * 8.0;
                const int depth = (int)(w->m_style.mod_extrudeDepth + 0.5);
                const int bx = x - (int)(w->m_style.shadowDepthX + 0.5);
                const int by = y - (int)(w->m_style.shadowDepthY + 0.5);
                /* patch m041. extrude colour/gradient: the base colour is the
                 * custom override when set (>= 0) else the shadow colour, in
                 * COLORREF space. The fade parameter scales brightness from
                 * 100% at the body end down to fade% at the far end — the
                 * classic shaded 3D side. */
                const bool customCol = w->m_style.mod_extrudeColor >= 0;
                const COLORREF baseCref = customCol ? (COLORREF)(DWORD)w->m_style.mod_extrudeColor
                                                    : w->m_style.colors[3];
                const int fadePct = (int)(w->m_style.mod_extrudeFade + 0.5);
                const int baseR = baseCref & 0xff;
                const int baseG = (baseCref >> 8) & 0xff;
                const int baseB = (baseCref >> 16) & 0xff;
                for(int ei = depth; ei >= 1; ei--)
                {
                    const int ex = bx + (int)floor(ecx * ei + 0.5);
                    const int ey = by + (int)floor(ecy * ei + 0.5);
                    DWORD swx[6] = {shadow, 0xffffffff};
                    if(customCol || fadePct < 100)
                    {
                        /* ei = 1 is nearest the body (100%), ei = depth the
                         * far end (fade%). */
                        const double nearFrac = depth > 1 ? (double)(ei - 1) / (double)(depth - 1) : 0.0;
                        const int bright = 100 - (int)((100 - fadePct) * nearFrac + 0.5);
                        COLORREF scaled = ((baseR * bright / 100))
                                        | ((baseG * bright / 100) << 8)
                                        | ((baseB * bright / 100) << 16);
                        swx[0] = revcolor(scaled) | (shadow & 0xff000000);
                    }
                    if(w->m_style.borderStyle == 0)
                    {
                        bbox |= w->Draw(spd, clipRect, pAlphaMask, ex, ey, swx,
                                        w->m_ktype > 0 || w->m_style.alpha[0] < 0xff,
                                        (w->m_style.outlineWidthX + w->m_style.outlineWidthY > 0) && !(w->m_ktype == 2 && time < w->m_kstart), 3, w->m_style.mod_grad, mod_vc);
                    }
                    else if(w->m_style.borderStyle == 1 && w->m_pOpaqueBox)
                    {
                        bbox |= w->m_pOpaqueBox->Draw(spd, clipRect, pAlphaMask, ex, ey, swx, true, false, 3, w->m_style.mod_grad, mod_vc);
                    }
                }
            }
#endif
            /* With zero shadow depth the pass only runs for the extrusion
             * copies: painting the shadow-colour copy at the exact body
             * position would spuriously tint antialiased edges all round. */
            const bool hasShadowOffset = (w->m_style.shadowDepthX != 0 || w->m_style.shadowDepthY != 0);
            if(hasShadowOffset && w->m_style.borderStyle == 0)
            {
#ifdef _VSMOD // patch m004. gradient colors
                bbox |= w->Draw(spd, clipRect, pAlphaMask, x, y, sw,
                                w->m_ktype > 0 || w->m_style.alpha[0] < 0xff,
                                (w->m_style.outlineWidthX + w->m_style.outlineWidthY > 0) && !(w->m_ktype == 2 && time < w->m_kstart), 3, w->m_style.mod_grad, mod_vc);
#else
                bbox |= w->Draw(spd, clipRect, pAlphaMask, x, y, sw,
                                w->m_ktype > 0 || w->m_style.alpha[0] < 0xff,
                                (w->m_style.outlineWidthX + w->m_style.outlineWidthY > 0) && !(w->m_ktype == 2 && time < w->m_kstart));
#endif
            }
            else if(hasShadowOffset && w->m_style.borderStyle == 1 && w->m_pOpaqueBox)
            {
#ifdef _VSMOD // patch m004. gradient colors
                bbox |= w->m_pOpaqueBox->Draw(spd, clipRect, pAlphaMask, x, y, sw, true, false, 3, w->m_style.mod_grad, mod_vc);
#else
                bbox |= w->m_pOpaqueBox->Draw(spd, clipRect, pAlphaMask, x, y, sw, true, false);
#endif
            }
        }

        p.x += w->m_width;
    }

    return(bbox);
}

#ifdef _VSMOD // patch m006. moveable vector clip
CRect CLine::PaintOutline(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha, MOD_MOVEVC& mod_vc, REFERENCE_TIME rt, const PaintPassFilter& filter)
#else
CRect CLine::PaintOutline(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha)
#endif
{
    CRect bbox(0, 0, 0, 0);

#ifdef _VSMOD // patch m017. arc text
    const int arcX0 = p.x;
#ifdef _VSMOD // patch m035. path text
    ModPathData modPathData;
    bool modPathInit = false;
#endif
    const int arcYBase = p.y + m_ascent;
#endif
#ifdef _VSMOD // patch m025. line-level image textures
    const int imgLineLeft8 = p.x;
    const int imgLineBottom8 = p.y + m_ascent + m_descent;
#endif

    POSITION pos = GetHeadPosition();
    while(pos)
    {
        CWord* w = GetNext(pos);

        if(w->m_fLineBreak) return(bbox); // should not happen since this class is just a line of text without any breaks
#ifdef _VSMOD // patch m029. typewriter text
        if(time < w->m_kkReveal) continue; // m_kkReveal is -1 unless \kk controls this word
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
        /* alpha/angle mutations must precede the per-word colour computation
         * at the top of the loop: paint consumes sw[] colours baked before
         * the transform section, so applying later is a no-op. */
        ApplyFlipToWord(w, time);
        ApplyCfadeToWord(w, time);
#endif

        const bool glowPass = filter.radius >= 0 && !filter.inner;
        if(filter.radius >= 0 && !WordMatchesFilter(w->m_style, filter))
        {
            p.x += w->m_width;
            continue;
        }

        if(w->m_style.outlineWidthX + w->m_style.outlineWidthY > 0 && !(w->m_ktype == 2 && time < w->m_kstart))
        {
            int x = p.x;
#ifdef _VSMOD // patch m001. Vertical fontspacing
            int y = p.y - w->m_style.mod_verticalSpace + m_ascent - w->m_ascent;
#else
            int y = p.y + m_ascent - w->m_ascent;
#endif
            DWORD aoutline = w->m_style.alpha[2];
            if(alpha > 0) aoutline += MulDiv(alpha, 0xff - w->m_style.alpha[2], 0xff);
            if(glowPass && w->m_style.mod_glowAlpha)
                aoutline += MulDiv(w->m_style.mod_glowAlpha, 0xff - aoutline, 0xff);
            if(aoutline > 0xff) aoutline = 0xff;
            /* In a glow pass the outline only supplies shape and emits in the
             * primary colour, unless \glowc overrides the emission. */
            const COLORREF emission = glowPass && w->m_style.mod_glowColorOverride
                                      ? w->m_style.mod_glowColor : w->m_style.colors[0];
            COLORREF outline = revcolor(glowPass ? emission : w->m_style.colors[2]) | ((0xff - aoutline) << 24);
            DWORD sw[6] = {outline, 0xffffffff};

#ifdef _VSMOD // patch m011. jitter
            CPoint mod_jitter = w->m_style.mod_jitter.getOffset(rt);
            x += mod_jitter.x;
            y += mod_jitter.y;
            // patch m010. png background
            // subpixel positioning
            w->m_style.mod_grad.subpixx = x & 7;
            w->m_style.mod_grad.subpixy = y & 7;
            w->m_style.mod_grad.fadalpha = alpha;
            w->m_style.mod_grad.imgLineLeft8 = imgLineLeft8;
            w->m_style.mod_grad.imgLineBottom8 = imgLineBottom8;
#endif

#ifdef _VSMOD // patch m017. arc text
            CPoint worg = org;
#ifdef _VSMOD // patch m035. path text
            if(w->m_style.mod_pathEnabled && !w->m_style.mod_pathStr.IsEmpty())
            {
                if(!modPathInit || modPathData.spec != w->m_style.mod_pathStr)
                {
                    BuildPathData(w->m_style.mod_pathStr, modPathData);
                    modPathInit = true;
                }
                if(modPathData.ok)
                    ApplyPathToWord(w, modPathData, arcX0, arcYBase, m_width, p.x, x, y, worg);
                else
                {
                    ApplyArcToWord(w, arcX0, arcYBase, m_width, p.x, x, y, worg);
                    ApplyWaveToWord(w, arcX0, p.x, x, y, worg);
                }
            }
            else
#endif
            {
                ApplyArcToWord(w, arcX0, arcYBase, m_width, p.x, x, y, worg);
                ApplyWaveToWord(w, arcX0, p.x, x, y, worg);
            }
#ifdef _VSMOD // patch m036. cylinder text
            ApplyCylToWord(w, arcX0, m_width, p.x, rt, x, y, worg);
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
            ApplyFlipToWord(w, time);
            ApplyCfadeToWord(w, time);
#endif
            w->Paint(CPoint(x, y), worg);
#ifdef _VSMOD // patch m023. per-layer blur
            /* Each pass re-rasterizes the overlay at its own blur level
             * whenever a per-layer blur is active; the rasterized path
             * is shared, only the final blur compositing differs. */
            if(w->m_style.mod_shadBlur != 0 || w->m_style.mod_bordBlur != 0)
                w->Rasterize(x & 7, y & 7, w->m_style.fBlur, w->m_style.fGaussianBlur + w->m_style.mod_bordBlur);
#endif
#else
            w->Paint(CPoint(x, y), org);
#endif

            if(w->m_style.borderStyle == 0)
            {
#ifdef _VSMOD // patch m004. gradient colors
                bbox |= w->Draw(spd, clipRect, pAlphaMask, x, y, sw, !w->m_style.alpha[0] && !w->m_style.alpha[1] && !alpha && !w->m_style.mod_grad.bodyIsGradAlpha, true, 2, w->m_style.mod_grad, mod_vc);
#else
                bbox |= w->Draw(spd, clipRect, pAlphaMask, x, y, sw, !w->m_style.alpha[0] && !w->m_style.alpha[1] && !alpha, true);
#endif
            }
            else if(w->m_style.borderStyle == 1 && w->m_pOpaqueBox)
            {
#ifdef _VSMOD // patch m004. gradient colors
                bbox |= w->m_pOpaqueBox->Draw(spd, clipRect, pAlphaMask, x, y, sw, true, false, 2, w->m_style.mod_grad, mod_vc);
#else
                bbox |= w->m_pOpaqueBox->Draw(spd, clipRect, pAlphaMask, x, y, sw, true, false);
#endif
            }
        }

        p.x += w->m_width;
    }

    return(bbox);
}

#ifdef _VSMOD // patch m006. moveable vector clip
CRect CLine::PaintBody(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha, MOD_MOVEVC& mod_vc, REFERENCE_TIME rt, const PaintPassFilter& filter)
#else
CRect CLine::PaintBody(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha)
#endif
{
    CRect bbox(0, 0, 0, 0);

#ifdef _VSMOD // patch m017. arc text
    const int arcX0 = p.x;
#ifdef _VSMOD // patch m035. path text
    ModPathData modPathData;
    bool modPathInit = false;
#endif
    const int arcYBase = p.y + m_ascent;
#endif
#ifdef _VSMOD // patch m025. line-level image textures
    const int imgLineLeft8 = p.x;
    const int imgLineBottom8 = p.y + m_ascent + m_descent;
#endif

    POSITION pos = GetHeadPosition();
    while(pos)
    {
        CWord* w = GetNext(pos);

        if(w->m_fLineBreak) return(bbox); // should not happen since this class is just a line of text without any breaks
#ifdef _VSMOD // patch m029. typewriter text
        if(time < w->m_kkReveal) continue; // m_kkReveal is -1 unless \kk controls this word
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
        /* alpha/angle mutations must precede the per-word colour computation
         * at the top of the loop: paint consumes sw[] colours baked before
         * the transform section, so applying later is a no-op. */
        ApplyFlipToWord(w, time);
        ApplyCfadeToWord(w, time);
#endif

        const bool glowPass = filter.radius >= 0 && !filter.inner;
        if(filter.radius >= 0 && !WordMatchesFilter(w->m_style, filter))
        {
            p.x += w->m_width;
            continue;
        }

        int x = p.x;
#ifdef _VSMOD // patch m001. Vertical fontspacing
        int y = p.y - w->m_style.mod_verticalSpace + m_ascent - w->m_ascent;
#else
        int y = p.y + m_ascent - w->m_ascent;
#endif
        // colors

        DWORD aprimary = w->m_style.alpha[0];
        if(alpha > 0) aprimary += MulDiv(alpha, 0xff - w->m_style.alpha[0], 0xff);
        DWORD asecondary = w->m_style.alpha[1];
        if(alpha > 0) asecondary += MulDiv(alpha, 0xff - w->m_style.alpha[1], 0xff);
        if(glowPass && w->m_style.mod_glowAlpha)
        {
            aprimary += MulDiv(w->m_style.mod_glowAlpha, 0xff - aprimary, 0xff);
            asecondary += MulDiv(w->m_style.mod_glowAlpha, 0xff - asecondary, 0xff);
        }
        if(aprimary > 0xff) aprimary = 0xff;
        if(asecondary > 0xff) asecondary = 0xff;
        /* In a glow pass \glowc replaces the emission colour. */
        const COLORREF emissionPrimary = glowPass && w->m_style.mod_glowColorOverride
                                         ? w->m_style.mod_glowColor : w->m_style.colors[0];
        const COLORREF emissionSecondary = glowPass && w->m_style.mod_glowColorOverride
                                           ? w->m_style.mod_glowColor : w->m_style.colors[1];
        COLORREF primary = revcolor(emissionPrimary) | ((0xff - aprimary) << 24);
        COLORREF secondary = revcolor(emissionSecondary) | ((0xff - asecondary) << 24);

        DWORD sw[6] = {primary, 0, secondary};

        // karaoke

        double t;

        if(w->m_ktype == 0 || w->m_ktype == 2)
        {
            t = time < w->m_kstart ? 0 : 1;
        }
        else if(w->m_ktype == 1)
        {
            if(time < w->m_kstart) t = 0;
            else if(time < w->m_kend)
            {
                t = 1.0 * (time - w->m_kstart) / (w->m_kend - w->m_kstart);

                double angle = fmod(w->m_style.fontAngleZ, 360.0);
                if(angle > 90 && angle < 270)
                {
                    t = 1 - t;
                    COLORREF tmp = sw[0];
                    sw[0] = sw[2];
                    sw[2] = tmp;
                }
            }
            else t = 1.0;
        }

        if(t >= 1)
        {
            sw[1] = 0xFFFFFFF;
        }

        // move dividerpoint
        int bluradjust = 0;
        if(w->m_style.fGaussianBlur > 0)
            bluradjust += (int)(w->m_style.fGaussianBlur * 3 * 8 + 0.5) | 1;
        if(w->m_style.fBlur)
            bluradjust += 8;
        double tx = w->m_style.fontAngleZ;
        sw[4] = sw[2];
        sw[5] = 0x00ffffff;

#ifdef _VSMOD // patch m011. jitter
        CPoint mod_jitter = w->m_style.mod_jitter.getOffset(rt);
        x += mod_jitter.x;
        y += mod_jitter.y;
        // patch m010. png background
        // subpixel positioning
        w->m_style.mod_grad.subpixx = x & 7;
        w->m_style.mod_grad.subpixy = y & 7;
        w->m_style.mod_grad.fadalpha = alpha;
        w->m_style.mod_grad.imgLineLeft8 = imgLineLeft8;
        w->m_style.mod_grad.imgLineBottom8 = imgLineBottom8;
#endif

        #ifdef _VSMOD // patch m017. arc text
        CPoint worg = org;
#ifdef _VSMOD // patch m035. path text
        if(w->m_style.mod_pathEnabled && !w->m_style.mod_pathStr.IsEmpty())
        {
            if(!modPathInit || modPathData.spec != w->m_style.mod_pathStr)
            {
                BuildPathData(w->m_style.mod_pathStr, modPathData);
                modPathInit = true;
            }
            if(modPathData.ok)
                ApplyPathToWord(w, modPathData, arcX0, arcYBase, m_width, p.x, x, y, worg);
            else
            {
                ApplyArcToWord(w, arcX0, arcYBase, m_width, p.x, x, y, worg);
                ApplyWaveToWord(w, arcX0, p.x, x, y, worg);
            }
        }
        else
#endif
        {
            ApplyArcToWord(w, arcX0, arcYBase, m_width, p.x, x, y, worg);
            ApplyWaveToWord(w, arcX0, p.x, x, y, worg);
        }
#ifdef _VSMOD // patch m036. cylinder text
            ApplyCylToWord(w, arcX0, m_width, p.x, rt, x, y, worg);
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
            ApplyFlipToWord(w, time);
            ApplyCfadeToWord(w, time);
#endif
        w->Paint(CPoint(x, y), worg);
#ifdef _VSMOD // patch m023. per-layer blur
        /* Each pass re-rasterizes the overlay at its own blur level
         * whenever a per-layer blur is active; the rasterized path
         * is shared, only the final blur compositing differs. */
        if(w->m_style.mod_shadBlur != 0 || w->m_style.mod_bordBlur != 0)
            w->Rasterize(x & 7, y & 7, w->m_style.fBlur, w->m_style.fGaussianBlur);
#endif
        #else
        w->Paint(CPoint(x, y), org);
        #endif

        sw[3] = vsfm::CvtTruncSd(w->m_style.outlineWidthX + t * w->getOverlayWidth() + t * bluradjust) >> 3;

#ifdef _VSMOD // patch m004. gradient colors
        bbox |= w->Draw(spd, clipRect, pAlphaMask, x, y, sw, true, false, 0, w->m_style.mod_grad, mod_vc);
#else
        bbox |= w->Draw(spd, clipRect, pAlphaMask, x, y, sw, true, false);
#endif
        p.x += w->m_width;
    }

    return(bbox);
}


// CSubtitle

CSubtitle::CSubtitle()
{
    memset(m_effects, 0, sizeof(Effect*)*EF_NUMBEROFEFFECTS);
    m_pClipper = NULL;
    m_clipInverse = false;
#ifdef _VSMOD // patch m014. feathered clip
    m_clipFeather = 0;
    m_clipExplicit = false;
#endif
#ifdef _VSMOD // patch m016. track matte
    m_echoCount = 0;
    m_echoDx = 2;
    m_echoDy = 0;
    m_echoFalloff = 0.5;
    m_reflectStrength = 0;
    m_reflectGap = 2;
    m_reflectFade = 0;
    m_glitchIntensity = 0;
    m_glitchSpeed = 12;
    m_rippleAmp = 0;
    m_rippleFreq = 32;
    m_rippleSpeed = 1;
    m_rippleCx = -1.0e300;
    m_rippleCy = -1.0e300;
    m_furAmount = 0;
    m_furSpeed = 8;
    m_tearAmount = 0;
    m_tearSeed = 0;
    m_tearCount = 1;
    m_particlesAmount = 0;
    m_particlesShape = 0;
    m_particlesSize = 4;
    m_particlesAngle = 90;
    m_particlesSpread = 60;
    m_particlesStagger = 50;
    m_particlesSizeend = 2;
    m_particlesFade = 30;
    m_particlesSeed = 0;
    m_dissolveAmount = 0;
    m_dissolveSeed = 0;
    m_dissolveSize = 4;
    m_fillProg = 0;
    m_fillDir = 0;
    m_fillMode = 0;
    m_fillSpeed = 0;
    m_fillFeather = 0;
    m_fillColor = 0;
    m_inkbleedAmount = 0;
    m_inkbleedDir = 0;
    m_inkbleedSize = 8;
    m_inkbleedSpeed = 0;
    m_inkbleedSeed = 0;
    m_smokeAmount = 0;
    m_smokeAngle = 0;
    m_smokeSpeed = 20;
    m_smokeTurb = 8;
    m_smokeSeed = 0;
    m_halftoneSize = 0;
    m_halftoneAngle = 45;
    m_halftoneShape = 0;
    m_halftoneDensity = 100;
    m_halftoneSeed = 0;
    m_ledCols = 0;
    m_ledRows = 0;
    m_ledSize = 0;
    m_ledShape = 0;
    m_ledGlow = -1;
    m_ledEdge = 0;
    m_pixelSize = 0;
    m_pixelShape = 1;
    m_pixelGap = 1;
    m_pixelCols = 0;
    m_pixelRows = 0;
    m_pixelThreshold = 20;
    m_contourWidth = 0;
    m_contourGap = 2;
    m_contourCount = 4;
    m_contourColor = 0;
    m_contourAlpha = 0;
    m_stripeWidth = 0;
    m_stripeGap = 4;
    m_stripeAngle = 45;
    m_stripeCount = 0;
    m_stripeMode = 1;
    m_stripeColor = 0;
    m_stripeAlpha = 0;
    m_assembleAmount = 0;
    m_assembleSeed = 0;
    m_assembleSize = 16;
    m_meshAmount = 0;
    m_meshCx = 0.5;
    m_meshCy = 0.5;
    m_meshRadius = 0;
    m_matteMode = 0;
    m_matteOffset = 1;
#endif
    m_scalex = m_scaley = 1;
}

CSubtitle::~CSubtitle()
{
    Empty();
}

void CSubtitle::Empty()
{
    POSITION pos = GetHeadPosition();
    while(pos) delete GetNext(pos);

    pos = m_words.GetHeadPosition();
    while(pos) delete m_words.GetNext(pos);

    for(ptrdiff_t i = 0; i < EF_NUMBEROFEFFECTS; i++)
    {
        if(m_effects[i]) delete m_effects[i];
    }
    memset(m_effects, 0, sizeof(Effect*)*EF_NUMBEROFEFFECTS);

    if(m_pClipper) delete m_pClipper;
    m_pClipper = NULL;
}

int CSubtitle::GetFullWidth()
{
    int width = 0;

    POSITION pos = m_words.GetHeadPosition();
    while(pos) width += m_words.GetNext(pos)->m_width;

    return(width);
}

int CSubtitle::GetFullLineWidth(POSITION pos)
{
    int width = 0;

    while(pos)
    {
        CWord* w = m_words.GetNext(pos);
        if(w->m_fLineBreak) break;
        width += w->m_width;
    }

    return(width);
}

int CSubtitle::GetWrapWidth(POSITION pos, int maxwidth)
{
    if(m_wrapStyle == 0 || m_wrapStyle == 3)
    {
        if(maxwidth > 0)
        {
//			int fullwidth = GetFullWidth();
            int fullwidth = GetFullLineWidth(pos);

            int minwidth = fullwidth / ((abs(fullwidth) / maxwidth) + 1);

            int width = 0, wordwidth = 0;

            while(pos && width < minwidth)
            {
                CWord* w = m_words.GetNext(pos);
                wordwidth = w->m_width;
                if(abs(width + wordwidth) < abs(maxwidth)) width += wordwidth;
            }

            if(m_wrapStyle == 3 && width < fullwidth && fullwidth - width + wordwidth < maxwidth) width -= wordwidth;
            maxwidth = width;
        }
    }
    else if(m_wrapStyle == 1)
    {
//		maxwidth = maxwidth;
    }
    else if(m_wrapStyle == 2)
    {
        maxwidth = INT_MAX;
    }

    return(maxwidth);
}

CLine* CSubtitle::GetNextLine(POSITION& pos, int maxwidth)
{
    if(pos == NULL) return(NULL);

    CLine* ret = DNew CLine();
    if(!ret) return(NULL);

    ret->m_width = ret->m_ascent = ret->m_descent = ret->m_borderX = ret->m_borderY = 0;

    maxwidth = GetWrapWidth(pos, maxwidth);

    bool fEmptyLine = true;

    while(pos)
    {
        CWord* w = m_words.GetNext(pos);

        if(ret->m_ascent < w->m_ascent) ret->m_ascent = w->m_ascent;
        if(ret->m_descent < w->m_descent) ret->m_descent = w->m_descent;
        if(ret->m_borderX < w->m_style.outlineWidthX) ret->m_borderX = (int)(w->m_style.outlineWidthX + 0.5);
        if(ret->m_borderY < w->m_style.outlineWidthY) ret->m_borderY = (int)(w->m_style.outlineWidthY + 0.5);

        if(w->m_fLineBreak)
        {
            if(fEmptyLine)
            {
                ret->m_ascent /= 2;
                ret->m_descent /= 2;
                ret->m_borderX = ret->m_borderY = 0;
            }

            ret->Compact();

            return(ret);
        }

        fEmptyLine = false;

        bool fWSC = w->m_fWhiteSpaceChar;

        int width = w->m_width;
        POSITION pos2 = pos;
        while(pos2)
        {
            if(m_words.GetAt(pos2)->m_fWhiteSpaceChar != fWSC
               || m_words.GetAt(pos2)->m_fLineBreak) break;

            CWord* w2 = m_words.GetNext(pos2);
            width += w2->m_width;
        }

        if((ret->m_width += width) <= maxwidth || ret->IsEmpty())
        {
            ret->AddTail(w->Copy());

            while(pos != pos2)
            {
                ret->AddTail(m_words.GetNext(pos)->Copy());
            }

            pos = pos2;
        }
        else
        {
            if(pos) m_words.GetPrev(pos);
            else pos = m_words.GetTailPosition();

            ret->m_width -= width;

            break;
        }
    }

    ret->Compact();

    return(ret);
}

void CSubtitle::CreateClippers(CSize size)
{
    size.cx >>= 3;
    size.cy >>= 3;

    if(m_effects[EF_BANNER] && m_effects[EF_BANNER]->param[2])
    {
        int width = m_effects[EF_BANNER]->param[2];

        int w = size.cx, h = size.cy;

        if(!m_pClipper)
        {
            CStringW str;
            str.Format(L"m %d %d l %d %d %d %d %d %d", 0, 0, w, 0, w, h, 0, h);
            m_pClipper = DNew CClipper(str, size, 1, 1, false);
            if(!m_pClipper) return;
        }

        int da = (64 << 8) / width;
        BYTE* am = m_pClipper->m_pAlphaMask;

        for(ptrdiff_t j = 0; j < h; j++, am += w)
        {
            int a = 0;
            int k = std::min(width, w);

            for(ptrdiff_t i = 0; i < k; i++, a += da)
                am[i] = (am[i] * a) >> 14;

            a = 0x40 << 8;
            k = w - width;

            if(k < 0)
            {
                a -= -k * da;
                k = 0;
            }

            for(ptrdiff_t i = k; i < w; i++, a -= da)
                am[i] = (am[i] * a) >> 14;
        }
    }
    else if(m_effects[EF_SCROLL] && m_effects[EF_SCROLL]->param[4])
    {
        int height = m_effects[EF_SCROLL]->param[4];

        int w = size.cx, h = size.cy;

        if(!m_pClipper)
        {
            CStringW str;
            str.Format(L"m %d %d l %d %d %d %d %d %d", 0, 0, w, 0, w, h, 0, h);
            m_pClipper = DNew CClipper(str, size, 1, 1, false);
            if(!m_pClipper) return;
        }

        int da = (64 << 8) / height;
        int a = 0;
        int k = m_effects[EF_SCROLL]->param[0] >> 3;
        int l = k + height;
        if(k < 0)
        {
            a += -k * da;
            k = 0;
        }
        if(l > h)
        {
            l = h;
        }

        if(k < h)
        {
            BYTE* am = &m_pClipper->m_pAlphaMask[k*w];

            memset(m_pClipper->m_pAlphaMask, 0, am - m_pClipper->m_pAlphaMask);

            for(ptrdiff_t j = k; j < l; j++, a += da)
            {
                for(ptrdiff_t i = 0; i < w; i++, am++)
                    *am = ((*am) * a) >> 14;
            }
        }

        da = -(64 << 8) / height;
        a = 0x40 << 8;
        l = m_effects[EF_SCROLL]->param[1] >> 3;
        k = l - height;
        if(k < 0)
        {
            a += -k * da;
            k = 0;
        }
        if(l > h)
        {
            l = h;
        }

        if(k < h)
        {
            BYTE* am = &m_pClipper->m_pAlphaMask[k*w];

            int j = k;
            for(; j < l; j++, a += da)
            {
                for(ptrdiff_t i = 0; i < w; i++, am++)
                    *am = ((*am) * a) >> 14;
            }

            memset(am, 0, (h - j)*w);
        }
    }
#ifdef _VSMOD // patch m014. feathered vector clip
    /* Feathering a vector clip blurs its coverage mask once, here where every
     * tag has been parsed regardless of their order in the line. Animated
     * subtitles are rebuilt every frame, so even an animated feather stays
     * correct. All mask consumers (text drawing, glow clipping) then see the
     * soft edge with no further changes. */
    if(m_clipFeather > 0 && m_pClipper && m_pClipper->m_pAlphaMask
       && m_pClipper->m_size.cx > 0 && m_pClipper->m_size.cy > 0)
    {
        FeatherVectorMaskBlur(m_pClipper->m_pAlphaMask, m_pClipper->m_size.cx, m_pClipper->m_size.cy,
                              (int)(m_clipFeather + 0.5));
    }
#endif

}

void CSubtitle::MakeLines(CSize size, CRect marginRect)
{
    CSize spaceNeeded(0, 0);

    bool fFirstLine = true;

    m_topborder = m_bottomborder = 0;

    CLine* l = NULL;

    POSITION pos = m_words.GetHeadPosition();
    while(pos)
    {
        l = GetNextLine(pos, size.cx - marginRect.left - marginRect.right);
        if(!l) break;

        if(fFirstLine)
        {
            m_topborder = l->m_borderY;
            fFirstLine = false;
        }

        spaceNeeded.cx = std::max<LONG>(l->m_width + l->m_borderX, spaceNeeded.cx);
        spaceNeeded.cy += l->m_ascent + l->m_descent;

        AddTail(l);
    }

    if(l) m_bottomborder = l->m_borderY;

    m_rect = CRect(
                 CPoint((m_scrAlignment % 3) == 1 ? marginRect.left
                        : (m_scrAlignment % 3) == 2 ? (marginRect.left + (size.cx - marginRect.right) - spaceNeeded.cx + 1) / 2
                        : (size.cx - marginRect.right - spaceNeeded.cx),
                        m_scrAlignment <= 3 ? (size.cy - marginRect.bottom - spaceNeeded.cy)
                        : m_scrAlignment <= 6 ? (marginRect.top + (size.cy - marginRect.bottom) - spaceNeeded.cy + 1) / 2
                        : marginRect.top),
                 spaceNeeded);
}

// CScreenLayoutAllocator

void CScreenLayoutAllocator::Empty()
{
    m_subrects.RemoveAll();
}

void CScreenLayoutAllocator::AdvanceToSegment(int segment, const CAtlArray<int>& sa)
{
    POSITION pos = m_subrects.GetHeadPosition();
    while(pos)
    {
        POSITION prev = pos;

        SubRect& sr = m_subrects.GetNext(pos);

        bool fFound = false;

        if(abs(sr.segment - segment) <= 1) // using abs() makes it possible to play the subs backwards, too :)
        {
            for(ptrdiff_t i = 0; i < sa.GetCount() && !fFound; i++)
            {
                if(sa[i] == sr.entry)
                {
                    sr.segment = segment;
                    fFound = true;
                }
            }
        }

        if(!fFound) m_subrects.RemoveAt(prev);
    }
}

CRect CScreenLayoutAllocator::AllocRect(CSubtitle* s, int segment, int entry, int layer, int collisions)
{
    // TODO: handle collisions == 1 (reversed collisions)

    POSITION pos = m_subrects.GetHeadPosition();
    while(pos)
    {
        SubRect& sr = m_subrects.GetNext(pos);
        if(sr.segment == segment && sr.entry == entry)
        {
            return(sr.r + CRect(0, -s->m_topborder, 0, -s->m_bottomborder));
        }
    }

    CRect r = s->m_rect + CRect(0, s->m_topborder, 0, s->m_bottomborder);

    bool fSearchDown = s->m_scrAlignment > 3;

    bool fOK;

    do
    {
        fOK = true;

        pos = m_subrects.GetHeadPosition();
        while(pos)
        {
            SubRect& sr = m_subrects.GetNext(pos);

            if(layer == sr.layer && !(r & sr.r).IsRectEmpty())
            {
                if(fSearchDown)
                {
                    r.bottom = sr.r.bottom + r.Height();
                    r.top = sr.r.bottom;
                }
                else
                {
                    r.top = sr.r.top - r.Height();
                    r.bottom = sr.r.top;
                }

                fOK = false;
            }
        }
    }
    while(!fOK);

    SubRect sr;
    sr.r = r;
    sr.segment = segment;
    sr.entry = entry;
    sr.layer = layer;
    m_subrects.AddTail(sr);

    return(sr.r + CRect(0, -s->m_topborder, 0, -s->m_bottomborder));
}

// CRenderedTextSubtitle

CRenderedTextSubtitle::CRenderedTextSubtitle(CCritSec* pLock, STSStyle *styleOverride, bool doOverride)
    : m_doOverrideStyle(doOverride), m_pStyleOverride(styleOverride)
{
    (void)pLock;   // was handed to ISubPicProviderImpl; callers still pass it
    m_size = CSize(0, 0);
}

CRenderedTextSubtitle::~CRenderedTextSubtitle()
{
    Deinit();
}

void CRenderedTextSubtitle::Copy(CSimpleTextSubtitle& sts)
{
    CSimpleTextSubtitle::Copy(sts);

    m_size = CSize(0, 0);

    if(CRenderedTextSubtitle* pRTS = dynamic_cast<CRenderedTextSubtitle*>(&sts))
    {
        m_size = pRTS->m_size;
    }
}

void CRenderedTextSubtitle::Empty()
{
    Deinit();

    CSimpleTextSubtitle::Empty();
}

void CRenderedTextSubtitle::OnChanged()
{
    CSimpleTextSubtitle::OnChanged();

    POSITION pos = m_subtitleCache.GetStartPosition();
    while(pos)
    {
        int i;
        CSubtitle* s;
        m_subtitleCache.GetNextAssoc(pos, i, s);
        delete s;
    }

    m_subtitleCache.RemoveAll();

    m_sla.Empty();
}

bool CRenderedTextSubtitle::Init(CSize size, CRect vidrect)
{
    Deinit();

    m_size = CSize(size.cx * 8, size.cy * 8);
    m_vidrect = CRect(vidrect.left * 8, vidrect.top * 8, vidrect.right * 8, vidrect.bottom * 8);

    m_sla.Empty();

    return(true);
}

void CRenderedTextSubtitle::ReleaseRenderingScratch()
{
    std::vector<unsigned int>().swap(m_scratchEventPixels);
    std::vector<unsigned int>().swap(m_scratchGlowCanvasPixels);
    std::vector<uint16_t>().swap(m_scratchGlowPixels);
    std::vector<uint16_t>().swap(m_scratchGlowWork);
    std::vector<uint32_t>().swap(m_scratchGlowAcc);
    m_matteScratchPool.clear();
    m_matteScratchUsed = 0;
}

void CRenderedTextSubtitle::Deinit()
{
    POSITION pos = m_subtitleCache.GetStartPosition();
    while(pos)
    {
        int i;
        CSubtitle* s;
        m_subtitleCache.GetNextAssoc(pos, i, s);
        delete s;
    }

    m_subtitleCache.RemoveAll();

    m_sla.Empty();

    ReleaseRenderingScratch();

    m_size = CSize(0, 0);
    m_vidrect.SetRectEmpty();
}

void CRenderedTextSubtitle::ParseEffect(CSubtitle* sub, CString str)
{
    str.Trim();
    if(!sub || str.IsEmpty()) return;

    const TCHAR* s = _tcschr(str, ';');
    if(!s)
    {
        s = (LPTSTR)(LPCTSTR)str;
        s += str.GetLength() - 1;
    }
    s++;
    CString effect = str.Left(s - str);

    if(!effect.CompareNoCase(_T("Banner;")))
    {
        int delay, lefttoright = 0, fadeawaywidth = 0;
        if(_stscanf(s, _T("%d;%d;%d"), &delay, &lefttoright, &fadeawaywidth) < 1) return;

        Effect* e = DNew Effect;
        if(!e) return;

        sub->m_effects[e->type = EF_BANNER] = e;
        e->param[0] = (int)(std::max(1.0 * delay / sub->m_scalex, 1.0));
        e->param[1] = lefttoright;
        e->param[2] = (int)(sub->m_scalex * fadeawaywidth);

        sub->m_wrapStyle = 2;
    }
    else if(!effect.CompareNoCase(_T("Scroll up;")) || !effect.CompareNoCase(_T("Scroll down;")))
    {
        int top, bottom, delay, fadeawayheight = 0;
        if(_stscanf(s, _T("%d;%d;%d;%d"), &top, &bottom, &delay, &fadeawayheight) < 3) return;

        if(top > bottom)
        {
            int tmp = top;
            top = bottom;
            bottom = tmp;
        }

        Effect* e = DNew Effect;
        if(!e) return;

        sub->m_effects[e->type = EF_SCROLL] = e;
        e->param[0] = (int)(sub->m_scaley * top * 8);
        e->param[1] = (int)(sub->m_scaley * bottom * 8);
        e->param[2] = (int)(std::max(1.0 * delay / sub->m_scaley, 1.0));
        e->param[3] = (effect.GetLength() == 12);
        e->param[4] = (int)(sub->m_scaley * fadeawayheight);
    }
}

void CRenderedTextSubtitle::ParseString(CSubtitle* sub, CStringW str, STSStyle& style)
{
    if(!sub) return;

    str.Replace(L"\\N", L"\n");
    str.Replace(L"\\n", (sub->m_wrapStyle < 2 || sub->m_wrapStyle == 3) ? L" " : L"\n");
    str.Replace(L"\\h", L"\x00A0");

#ifdef _VSMOD // patch m044. per-char flip/fade animation
    std::vector<CWord*> cfadeWords; /* in-order controlled words for RTL reversal */
#endif

    for(size_t i = 0, j = 0, len = str.GetLength(); j <= len; j++)
    {
        WCHAR c = str[j];

        if(c != '\n' && c != ' ' && c != '\x00A0' && c != 0)
            continue;

        if(i < j)
        {
#ifdef _VSMOD // patch m017. arc text
            /* Arc layout rotates each glyph independently, which only makes
             * sense for single-character words: split the run. Kerning and
             * ligatures are lost (documented); CJK text is unaffected. */
            if(style.mod_arcRadius != 0 || style.mod_waveAmp != 0 || m_kkCount > 0 || style.mod_pathEnabled || style.mod_cylRadius != 0 || m_flipOn || m_cfadeOn)
            {
                for(int k = i; k < j; k++)
                {
                    /* Keep UTF-16 surrogate pairs in one word: a non-BMP
                     * character split at the 16-bit boundary renders as two
                     * broken glyphs. */
                    int charLen = 1;
                    if(k + 1 < j)
                    {
                        const unsigned wc = (unsigned)(unsigned short)str[k];
                        const unsigned wc2 = (unsigned)(unsigned short)str[k + 1];
                        if(wc >= 0xD800 && wc <= 0xDBFF && wc2 >= 0xDC00 && wc2 <= 0xDFFF)
                            charLen = 2;
                    }
                    if(CWord* w = DNew CText(style, str.Mid(k, charLen), m_ktype, m_kstart, m_kend, sub->m_scalex, sub->m_scaley))
                    {
#ifdef _VSMOD // patch m029. typewriter text
                        if(m_kkCount > 0)
                        {
                            const int effPos = m_kkIndex + 1 < m_kkCount ? m_kkIndex + 1 : m_kkCount;
                            int reveal = 0;
                            for(int dj = 0; dj < effPos; dj++) reveal += m_kkDelays[dj] * 10;
                            w->m_kkReveal = reveal;
                            m_kkIndex++;
                        }
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
                        if(m_flipOn)
                        {
                            w->m_flipStart = m_flipIndex * m_flipStagger * 10;
                            w->m_flipDurCS = m_flipDur;
                            w->m_flipDir = m_flipDir;
                            m_flipIndex++;
                        }
                        if(m_cfadeOn)
                        {
                            w->m_cfadeStart = m_cfadeIndex * m_cfadeStagger * 10;
                            w->m_cfadeDurCS = m_cfadeDur;
                            w->m_cfadeMode = m_cfadeMode;
                            m_cfadeIndex++;
                            cfadeWords.push_back(w);
                        }
                        {
                        }
#endif
                        sub->m_words.AddTail(w);
                        m_kstart = m_kend;
                    }
                    k += charLen - 1;
                }
            }
            else
#endif
            if(CWord* w = DNew CText(style, str.Mid(i, j - i), m_ktype, m_kstart, m_kend, sub->m_scalex, sub->m_scaley))
            {
                sub->m_words.AddTail(w);
                m_kstart = m_kend;
            }
        }

        if(c == '\n')
        {
            if(CWord* w = DNew CText(style, CStringW(), m_ktype, m_kstart, m_kend, sub->m_scalex, sub->m_scaley))
            {
                sub->m_words.AddTail(w);
                m_kstart = m_kend;
            }
        }
        else if(c == ' ' || c == '\x00A0')
        {
            if(CWord* w = DNew CText(style, CStringW(c), m_ktype, m_kstart, m_kend, sub->m_scalex, sub->m_scaley))
            {
#ifdef _VSMOD // patch m029. typewriter text
                if(m_kkCount > 0)
                {
                    const int effPos = m_kkIndex + 1 < m_kkCount ? m_kkIndex + 1 : m_kkCount;
                    int reveal = 0;
                    for(int dj = 0; dj < effPos; dj++) reveal += m_kkDelays[dj] * 10;
                    w->m_kkReveal = reveal;
                    m_kkIndex++;
                }
#endif
#ifdef _VSMOD // patch m044. per-char flip/fade animation
                if(m_flipOn)
                {
                    w->m_flipStart = m_flipIndex * m_flipStagger * 10;
                    w->m_flipDurCS = m_flipDur;
                    w->m_flipDir = m_flipDir;
                    m_flipIndex++;
                }
                if(m_cfadeOn)
                {
                    w->m_cfadeStart = m_cfadeIndex * m_cfadeStagger * 10;
                    w->m_cfadeDurCS = m_cfadeDur;
                    w->m_cfadeMode = m_cfadeMode;
                    m_cfadeIndex++;
                    cfadeWords.push_back(w);
                }
                {
                }
#endif
                sub->m_words.AddTail(w);
                m_kstart = m_kend;
            }
        }

        i = j + 1;
    }

#ifdef _VSMOD // patch m044. per-char flip/fade animation
    if(m_cfadeDir == 1 && cfadeWords.size() > 1)
    {
        const int n = (int)cfadeWords.size();
        for(int wi = 0; wi < n; wi++)
            cfadeWords[wi]->m_cfadeStart = (n - 1 - wi) * m_cfadeStagger * 10;
    }
#endif

    return;
}

void CRenderedTextSubtitle::ParsePolygon(CSubtitle* sub, CStringW str, STSStyle& style)
{
    if(!sub || !str.GetLength() || !m_nPolygon) return;

    /* \pN draws at 1/2^(N-1) scale. Upstream's 1 << (N - 1) is undefined for
     * N > 32 or N < 1, and the CPUs disagree: x86 shifts by the count modulo
     * 32, ARM by the full count (giving 0). x86's result, which is upstream's,
     * on every platform. */
    const int div = (int)(1u << ((unsigned)(m_nPolygon - 1) & 31));
    if(CWord* w = DNew CPolygon(style, str, m_ktype, m_kstart, m_kend, sub->m_scalex / div, sub->m_scaley / div, m_polygonBaselineOffset))
    {
        sub->m_words.AddTail(w);
        m_kstart = m_kend;
    }
}

bool CRenderedTextSubtitle::ParseSSATag(CSubtitle* sub, CStringW str, STSStyle& style, STSStyle& org, bool fAnimate)
{
    if(!sub) return(false);

    int nTags = 0, nUnrecognizedTags = 0;

    for(int i = 0, j; (j = str.Find('\\', i)) >= 0; i = j)
    {
        CStringW cmd;
        for(WCHAR c = str[++j]; c && c != '(' && c != '\\'; cmd += c, c = str[++j]);
        cmd.Trim();
        if(cmd.IsEmpty()) continue;

        CAtlArray<CStringW> params;
        CStringW rawParams; // untokenised parenthesis body for tags whose empty slots carry meaning

        if(str[j] == '(')
        {
            CStringW param;
            // complex tags search
            int br = 1; // 1 bracket
            for(WCHAR c = str[++j]; c && br > 0; param += c, c = str[++j])
            {
                if(c == '(') br++;
                if(c == ')') br--;
                if(br == 0) break;
            }
            param.Trim();
            rawParams = param;

            while(!param.IsEmpty())
            {
                int i = param.Find(','), j = param.Find('\\');

                if(i >= 0 && (j < 0 || i < j))
                {
                    CStringW s = param.Left(i).Trim();
                    if(!s.IsEmpty()) params.Add(s);
                    param = i + 1 < param.GetLength() ? param.Mid(i + 1) : CStringW();
                }
                else
                {
                    param.Trim();
                    if(!param.IsEmpty()) params.Add(param);
                    param.Empty();
                }
            }
        }

        if(!cmd.Find(L"1c") || !cmd.Find(L"2c") || !cmd.Find(L"3c") || !cmd.Find(L"4c"))
            params.Add(cmd.Mid(2).Trim(L"&H")), cmd = cmd.Left(2);
        else if(!cmd.Find(L"1a") || !cmd.Find(L"2a") || !cmd.Find(L"3a") || !cmd.Find(L"4a"))
            params.Add(cmd.Mid(2).Trim(L"&H")), cmd = cmd.Left(2);
#ifdef _VSMOD // patch m010. png background
        else if(!cmd.Find(L"1img") || !cmd.Find(L"2img") || !cmd.Find(L"3img") || !cmd.Find(L"4img"))
            ;//params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
#endif
#ifdef _VSMOD // patch m015. arbitrary-angle gradient
        else if(!cmd.Find(L"vgrad"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m004. gradient colors
        else if(!cmd.Find(L"1vc") || !cmd.Find(L"2vc") || !cmd.Find(L"3vc") || !cmd.Find(L"4vc"))
            ;//params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
        else if(!cmd.Find(L"1va") || !cmd.Find(L"2va") || !cmd.Find(L"3va") || !cmd.Find(L"4va"))
            ;//params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
#endif
        else if(!cmd.Find(L"alpha"))
            params.Add(cmd.Mid(5).Trim(L"&H")), cmd = cmd.Left(5);
        else if(!cmd.Find(L"an"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
#ifdef _VSMOD // patch m020. echo
        else if(!cmd.Find(L"echo"))
        {
            if(cmd.GetLength() > 4)
            {
                const WCHAR suffixStart = cmd[4];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(4));
                    cmd = cmd.Left(4);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m019. extrude
        else if(!cmd.Find(L"extrude"))
        {
            if(cmd.GetLength() > 7)
            {
                const WCHAR suffixStart = cmd[7];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(7));
                    cmd = cmd.Left(7);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m018. wave text
        else if(!cmd.Find(L"wave"))
        {
            if(cmd.GetLength() > 4)
            {
                const WCHAR suffixStart = cmd[4];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(4));
                    cmd = cmd.Left(4);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m024. true perspective: must precede the p prefix branch
        else if(!cmd.Find(L"persp"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m021. corner pin: must precede the p prefix branch
        else if(!cmd.Find(L"pin"))
        {
            if(cmd.GetLength() > 3)
            {
                const WCHAR suffixStart = cmd[3];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(3));
                    cmd = cmd.Left(3);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m017. arc text: must precede the a prefix branch
        else if(!cmd.Find(L"assemble"))
        {
            if(cmd.GetLength() > 8)
            {
                const WCHAR suffixStart = cmd[8];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(8));
                    cmd = cmd.Left(8);
                }
            }
        }
        else if(!cmd.Find(L"arc"))
        {
            if(cmd.GetLength() > 3)
            {
                const WCHAR suffixStart = cmd[3];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(3));
                    cmd = cmd.Left(3);
                }
            }
        }
#endif
        else if(!cmd.Find(L"a"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
        else if(!cmd.Find(L"blur"))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
#ifdef _VSMOD // patch m023. per-layer blur: must precede the bord prefix branch
        else if(!cmd.Find(L"bordblur"))
        {
            if(cmd.GetLength() > 8)
            {
                const WCHAR suffixStart = cmd[8];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(8));
                    cmd = cmd.Left(8);
                }
            }
        }
#endif
        else if(!cmd.Find(L"bord"))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
#ifdef _VSMOD // patch m014. bevel: must precede the be/b prefix branches
        else if(!cmd.Find(L"bevel"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
        else if(!cmd.Find(L"be"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
        else if(!cmd.Find(L"b"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
#ifdef _VSMOD // patch m014. feathered clip: must precede the clip prefix branch
        else if(!cmd.Find(L"clipf"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
        else if(!cmd.Find(L"clip"))
            ;
        else if(!cmd.Find(L"crt"))
            ;
        else if(!cmd.Find(L"cyl"))
            ;
#ifdef _VSMOD // patch m056. contour: must precede the bare c colour prefix branch
        else if(!cmd.Find(L"contour"))
        {
            if(cmd.GetLength() > 7)
            {
                const WCHAR suffixStart = cmd[7];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(7));
                    cmd = cmd.Left(7);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m044. cfade: must precede the bare c colour prefix branch
        else if(!cmd.Find(L"cfade"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
        else if(!cmd.Find(L"c"))
            params.Add(cmd.Mid(1).Trim(L"&H")), cmd = cmd.Left(1);
#ifdef _VSMOD // patch m008. distort
        else if(!cmd.Find(L"distort"))
            ;
#endif
        else if(!cmd.Find(L"fade"))
            ;
        else if(!cmd.Find(L"fe"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
        else if(!cmd.Find(L"fn"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
        else if(!cmd.Find(L"frx") || !cmd.Find(L"fry") || !cmd.Find(L"frz"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
#ifdef _VSMOD // patch m007. symbol rotating
        else if(!cmd.Find(L"frs"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
#endif
        else if(!cmd.Find(L"fax") || !cmd.Find(L"fay"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
        else if(!cmd.Find(L"fur"))
        {
            if(cmd.GetLength() > 3)
            {
                const WCHAR suffixStart = cmd[3];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(3));
                    cmd = cmd.Left(3);
                }
            }
        }
        else if(!cmd.Find(L"fr"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
        else if(!cmd.Find(L"fscx") || !cmd.Find(L"fscy"))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
        else if(!cmd.Find(L"fsc"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
        else if(!cmd.Find(L"fsp"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
#ifdef _VSMOD// patch m001. Vertical fontspacing
        else if(!cmd.Find(L"fsvp"))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
#endif
        else if(!cmd.Find(L"fs"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
        else if(!cmd.Find(L"iclip"))
            ;
#ifdef _VSMOD // patch m025. line-level image textures: must precede the i prefix branch
        else if(!cmd.Find(L"imgscale"))
        {
            if(cmd.GetLength() > 8)
            {
                const WCHAR suffixStart = cmd[8];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(8));
                    cmd = cmd.Left(8);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m014. inner glow family: must precede the i prefix branch;
               // mblur has no conflicting prefix and lives here for tidiness
        else if(!cmd.Find(L"iglowc"))
            params.Add(cmd.Mid(6).Trim(L"&H")), cmd = cmd.Left(6);
        else if(!cmd.Find(L"iglowa"))
            params.Add(cmd.Mid(6).Trim(L"&H")), cmd = cmd.Left(6);
        else if(!cmd.Find(L"iglow"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
        else if(!cmd.Find(L"mgrad"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
        else if(!cmd.Find(L"mblur"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
        else if(!cmd.Find(L"imatte"))
        {
            /* integer layer-offset suffix, same convention as matte below */
            if(cmd.GetLength() > 6)
            {
                const WCHAR suffixStart = cmd[6];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '+' || suffixStart == '-')
                {
                    params.Add(cmd.Mid(6));
                    cmd = cmd.Left(6);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m016. track matte: no conflicting prefix among the
               // m-tags (move/mover/mblur), placed near them for tidiness
        else if(!cmd.Find(L"matte"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '+' || suffixStart == '-')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m049. inner shadow: must precede the \i italic prefix
        // swallow (same lesson as imatte/iglow)
        else if(!cmd.Find(L"ishad"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '+' || suffixStart == '-')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m051. inkbleed must precede the \i italic prefix
        else if(!cmd.Find(L"inkbleed"))
        {
            if(cmd.GetLength() > 8)
            {
                const WCHAR suffixStart = cmd[8];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '+' || suffixStart == '-')
                {
                    params.Add(cmd.Mid(8));
                    cmd = cmd.Left(8);
                }
            }
        }
#endif
        else if(!cmd.Find(L"i"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
#ifdef _VSMOD // patch m014. glow colour/alpha: must precede the glow prefix branch
        else if(!cmd.Find(L"glowc"))
            params.Add(cmd.Mid(5).Trim(L"&H")), cmd = cmd.Left(5);
        else if(!cmd.Find(L"glowa"))
            params.Add(cmd.Mid(5).Trim(L"&H")), cmd = cmd.Left(5);
#endif
#ifdef _VSMOD // patch m012. glow
        else if(!cmd.Find(L"glow"))
        {
            if(cmd.GetLength() > 4)
            {
                const WCHAR suffixStart = cmd[4];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(4));
                    cmd = cmd.Left(4);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m016. radial gradient
        /* Must precede the 
 prefix branch, which would otherwise eat the
         * tag as a style reset. */
        else if(!cmd.Find(L"rgrad"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m013. RGB split
        /* Must precede the 
 prefix branch, which would otherwise eat the
         * tag as a style reset. */
        else if(!cmd.Find(L"rgb"))
        {
            if(cmd.GetLength() > 3)
            {
                const WCHAR suffixStart = cmd[3];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(3));
                    cmd = cmd.Left(3);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m011. jitter
        else if(!cmd.Find(L"jitter"))
            ;
#endif
        else if(!cmd.Find(L"led"))
        {
            if(cmd.GetLength() > 3)
            {
                const WCHAR suffixStart = cmd[3];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(3));
                    cmd = cmd.Left(3);
                }
            }
        }
        else if(!cmd.Find(L"kk"))
            ;
        else if(!cmd.Find(L"kt") || !cmd.Find(L"kf") || !cmd.Find(L"ko"))
            params.Add(cmd.Mid(2)), cmd = cmd.Left(2);
        else if(!cmd.Find(L"k") || !cmd.Find(L"K"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
#ifdef _VSMOD // patch m005. add some move types
        else if(!cmd.Find(L"mover"))	// radial move
            ;
        else if(!cmd.Find(L"moves3"))	// square spline
            ;
        else if(!cmd.Find(L"moves4"))	// cubic spline
            ;
#endif
#ifdef _VSMOD // patch m006. moveable vector clip
        else if(!cmd.Find(L"movevc"))
            ;
#endif
        else if(!cmd.Find(L"move"))
            ;
        else if(!cmd.Find(L"org"))
            ;
        else if(!cmd.Find(L"pbo"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
        else if(!cmd.Find(L"hue") && cmd.GetLength() > 3
                && ((cmd[3] >= '0' && cmd[3] <= '9') || cmd[3] == '-' || cmd[3] == '+' || cmd[3] == '.'))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
        else if(!cmd.Find(L"hue"))
            ;
        else if(!cmd.Find(L"fill") && cmd.GetLength() > 4
                && ((cmd[4] >= '0' && cmd[4] <= '9') || cmd[4] == '-' || cmd[4] == '+' || cmd[4] == '.'))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
        else if(!cmd.Find(L"fill"))
            ;
        else if(!cmd.Find(L"posterize") && cmd.GetLength() > 9
                && ((cmd[9] >= '0' && cmd[9] <= '9') || cmd[9] == '-' || cmd[9] == '+' || cmd[9] == '.'))
            params.Add(cmd.Mid(9)), cmd = cmd.Left(9);
        else if(!cmd.Find(L"posterize"))
            ;
        else if(!cmd.Find(L"grain") && cmd.GetLength() > 5
                && ((cmd[5] >= '0' && cmd[5] <= '9') || cmd[5] == '-' || cmd[5] == '+' || cmd[5] == '.'))
            params.Add(cmd.Mid(5)), cmd = cmd.Left(5);
        else if(!cmd.Find(L"grain"))
            ;
        else if(!cmd.Find(L"erode") && cmd.GetLength() > 5
                && ((cmd[5] >= '0' && cmd[5] <= '9') || cmd[5] == '-' || cmd[5] == '+' || cmd[5] == '.'))
            params.Add(cmd.Mid(5)), cmd = cmd.Left(5);
        else if(!cmd.Find(L"erode"))
            ;
        else if(!cmd.Find(L"tear") && cmd.GetLength() > 4
                && ((cmd[4] >= '0' && cmd[4] <= '9') || cmd[4] == '-' || cmd[4] == '+' || cmd[4] == '.'))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
        else if(!cmd.Find(L"tear"))
            ;
        else if(!cmd.Find(L"dissolve") && cmd.GetLength() > 8
                && ((cmd[8] >= '0' && cmd[8] <= '9') || cmd[8] == '-' || cmd[8] == '+' || cmd[8] == '.'))
            params.Add(cmd.Mid(8)), cmd = cmd.Left(8);
        else if(!cmd.Find(L"dissolve"))
            ;
        else if(!cmd.Find(L"mesh") && cmd.GetLength() > 4
                && ((cmd[4] >= '0' && cmd[4] <= '9') || cmd[4] == '-' || cmd[4] == '+' || cmd[4] == '.'))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
        else if(!cmd.Find(L"mesh"))
            ;
        else if(!cmd.Find(L"glitch") && cmd.GetLength() > 6
                && ((cmd[6] >= '0' && cmd[6] <= '9') || cmd[6] == '-' || cmd[6] == '+' || cmd[6] == '.'))
            params.Add(cmd.Mid(6)), cmd = cmd.Left(6);
        else if(!cmd.Find(L"glitch"))
            ;
        else if(!cmd.Find(L"pos"))
            ;
        else if(!cmd.Find(L"path"))
            ;
        else if(!cmd.Find(L"particles") && cmd.GetLength() > 9
                && ((cmd[9] >= '0' && cmd[9] <= '9') || cmd[9] == '-' || cmd[9] == '+' || cmd[9] == '.'))
            params.Add(cmd.Mid(9)), cmd = cmd.Left(9);
        else if(!cmd.Find(L"particles"))
            ;
#ifdef _VSMOD // patch m058. pixel blocks: must precede the p prefix branch
        else if(!cmd.Find(L"pixel"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
        else if(!cmd.Find(L"p"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
        else if(!cmd.Find(L"q"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
#ifdef _VSMOD // patch m003. random text points
        else if(!cmd.Find(L"rndx") || !cmd.Find(L"rndy") || !cmd.Find(L"rndz") || !cmd.Find(L"rnds"))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
        else if(!cmd.Find(L"rnd"))
            params.Add(cmd.Mid(3)), cmd = cmd.Left(3);
#endif
        else if(!cmd.Find(L"ripple"))
        {
            if(cmd.GetLength() > 6)
            {
                const WCHAR suffixStart = cmd[6];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(6));
                    cmd = cmd.Left(6);
                }
            }
        }
        else if(!cmd.Find(L"reflect"))
            ;
        else if(!cmd.Find(L"r"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
#ifdef _VSMOD // patch m023. per-layer blur: must precede the shad prefix branch
        else if(!cmd.Find(L"shadblur"))
        {
            if(cmd.GetLength() > 8)
            {
                const WCHAR suffixStart = cmd[8];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(8));
                    cmd = cmd.Left(8);
                }
            }
        }
#endif
        else if(!cmd.Find(L"shad"))
            params.Add(cmd.Mid(4)), cmd = cmd.Left(4);
#ifdef _VSMOD // patch m056. stripe: must precede the bare s strikeout prefix
        else if(!cmd.Find(L"stripe"))
        {
            if(cmd.GetLength() > 6)
            {
                const WCHAR suffixStart = cmd[6];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '-' || suffixStart == '+' || suffixStart == '.')
                {
                    params.Add(cmd.Mid(6));
                    cmd = cmd.Left(6);
                }
            }
        }
#endif
#ifdef _VSMOD // patch m051. smoke must precede the \s strikeout prefix
        else if(!cmd.Find(L"smoke"))
        {
            if(cmd.GetLength() > 5)
            {
                const WCHAR suffixStart = cmd[5];
                if((suffixStart >= '0' && suffixStart <= '9') || suffixStart == '+' || suffixStart == '-')
                {
                    params.Add(cmd.Mid(5));
                    cmd = cmd.Left(5);
                }
            }
        }
#endif
                else if(!cmd.Find(L"s"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
        else if(!cmd.Find(L"t"))
            ;
        else if(!cmd.Find(L"u"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
        else if(!cmd.Find(L"xbord"))
            params.Add(cmd.Mid(5)), cmd = cmd.Left(5);
        else if(!cmd.Find(L"xshad"))
            params.Add(cmd.Mid(5)), cmd = cmd.Left(5);
        else if(!cmd.Find(L"ybord"))
            params.Add(cmd.Mid(5)), cmd = cmd.Left(5);
        else if(!cmd.Find(L"yshad"))
            params.Add(cmd.Mid(5)), cmd = cmd.Left(5);
#ifdef _VSMOD // patch m002. Z-coord
        else if(!cmd.Find(L"z"))
            params.Add(cmd.Mid(1)), cmd = cmd.Left(1);
#endif
        else
            nUnrecognizedTags++;

        nTags++;

        // TODO: call ParseStyleModifier(cmd, params, ..) and move the rest there

        CStringW p = params.GetCount() > 0 ? params[0] : CStringW();

        if(cmd == "1c" || cmd == L"2c" || cmd == L"3c" || cmd == L"4c")
        {
            int i = cmd[0] - '1';

            DWORD c = vsfm::WcsToL(p, NULL, 16);
            style.colors[i] = !p.IsEmpty()
                              ? (((int)CalcAnimation(c & 0xff, style.colors[i] & 0xff, fAnimate)) & 0xff
                                 | ((int)CalcAnimation(c & 0xff00, style.colors[i] & 0xff00, fAnimate)) & 0xff00
                                 | ((int)CalcAnimation(c & 0xff0000, style.colors[i] & 0xff0000, fAnimate)) & 0xff0000)
                              : org.colors[i];
#ifdef _VSMOD // patch m004. gradient colors
            style.mod_grad.colors[i] = style.colors[i];
            if(!fAnimate)
            {
                style.mod_grad.mode[i] = 0;
                for(int j = 0; j < 4; j++)
                {
                    style.mod_grad.color[i][j] = !p.IsEmpty()
                                                 ? revcolor(c & 0xffffff)
                                                 : org.mod_grad.color[i][j];
                }
            }
            else if(style.mod_grad.mode[i] != 0)
            {
                for(int j = 0; j < 4; j++)
                {
                    style.mod_grad.color[i][j] = !p.IsEmpty()
                                                 ? (((int)CalcAnimation(c & 0xff, style.mod_grad.color[i][j] & 0xff, fAnimate)) & 0xff
                                                    | ((int)CalcAnimation(c & 0xff00, style.mod_grad.color[i][j] & 0xff00, fAnimate)) & 0xff00
                                                    | ((int)CalcAnimation(c & 0xff0000, style.mod_grad.color[i][j] & 0xff0000, fAnimate)) & 0xff0000)
                                                 : org.colors[i];
                }
            }
#endif
        }
        else if(cmd == L"1a" || cmd == L"2a" || cmd == L"3a" || cmd == L"4a")
        {
            DWORD al = vsfm::WcsToL(p, NULL, 16) & 0xff;
            int i = cmd[0] - '1';

            style.alpha[i] = !p.IsEmpty()
                             ? (BYTE)CalcAnimation(al, style.alpha[i], fAnimate)
                             : org.alpha[i];
#ifdef _VSMOD // patch m004. gradient colors
            style.mod_grad.alphas[i] = style.alpha[i];
            style.mod_grad.b_images[i].alpha = 255 - style.alpha[i];
            if(!fAnimate)
            {
                //style.mod_grad.mode[i] = 0;
                for(int j = 0; j < 4; j++)
                {
                    style.mod_grad.alpha[i][j] = !p.IsEmpty()
                                                 ? al
                                                 : org.mod_grad.alpha[i][j];
                }
            }
            else if(style.mod_grad.mode[i] != 0)
            {
                for(int j = 0; j < 4; j++)
                {
                    style.mod_grad.alpha[i][j] = !p.IsEmpty()
                                                 ? (((int)CalcAnimation(al, style.mod_grad.alpha[i][j], fAnimate)))
                                                 : org.alpha[i];
                }
            }
#endif
        }
#ifdef _VSMOD // patch m010. png background
        else if(cmd == L"1img" || cmd == L"2img" || cmd == L"3img" || cmd == L"4img"
                || cmd == L"5img" || cmd == L"6img" || cmd == L"7img")
        {
            /* \1img-\4img texture the matching channel with the wrapped 1:1
             * sampler (mode 2). \5img-\7img are the fit modes: they always
             * apply to the primary channel and scale the image against the
             * line layout box instead (stretch / cover / contain). */
            const int digit = cmd[0] - '0';
            const int i = digit <= 4 ? digit - 1 : 0;
            const int newMode = digit <= 4 ? 2 : digit;

            if(params.GetCount() >= 1)// file[,xoffset,yoffset[,angle]]
            {
                if(!fAnimate)
                {
                    ptrdiff_t sepPos = m_path.ReverseFind('\\');
                    const ptrdiff_t sepPos2 = m_path.ReverseFind('/');
                    if(sepPos2 > sepPos) sepPos = sepPos2;
                    CString fpath = !m_resPath.IsEmpty() ? m_resPath : m_path.Left(sepPos + 1);

                    bool t_init = false;
                    // buffer
                    for(ptrdiff_t k = 0, j = (ptrdiff_t)mod_images.size(); k < j; k++)
                    {
                        MOD_PNGIMAGE t_temp = mod_images[k];
                        if(t_temp.filename == params[0]) // found buffered image
                        {
                            style.mod_grad.b_images[i] = t_temp;
                            t_init = true;
                            break;
                        }
                        if(t_temp.filename == fpath + params[0]) // found buffered image
                        {
                            style.mod_grad.b_images[i] = t_temp;
                            t_init = true;
                            break;
                        }
                    }
                    if(t_init)
                    {
                        style.mod_grad.mode[i] = newMode;
                    }
                    else
                    {
                        // not found
                        MOD_PNGIMAGE t_temp;
                        if(t_temp.initImage(params[0])) // absolute path or default directory
                        {
                            style.mod_grad.mode[i] = newMode;
                            style.mod_grad.b_images[i] = t_temp;
                            mod_images.push_back(t_temp);
                        }
                        else
                        if(t_temp.initImage(fpath + params[0])) // path + relative path
                        {
                            style.mod_grad.mode[i] = newMode;
                            style.mod_grad.b_images[i] = t_temp;
                            mod_images.push_back(t_temp);
                        }
                    }
                }
                if(params.GetCount() >= 3)
                {
                    style.mod_grad.b_images[i].xoffset = !p.IsEmpty()
                                                         ? CalcAnimation(vsfm::WcsToL(params[1], NULL, 10), style.mod_grad.b_images[i].xoffset, fAnimate)
                                                         : org.mod_grad.b_images[i].xoffset;
                    style.mod_grad.b_images[i].yoffset = !p.IsEmpty()
                                                         ? CalcAnimation(vsfm::WcsToL(params[2], NULL, 10), style.mod_grad.b_images[i].yoffset, fAnimate)
                                                         : org.mod_grad.b_images[i].yoffset;
                }
            }
        }
#endif
#ifdef _VSMOD // patch m025. line-level image textures
        else if(cmd == L"imgscale")
        {
            if(params.GetCount() > 0)
            {
                double sx = fabs(vsfm::WcsToD(params[0], NULL));
                double sy = params.GetCount() > 1 ? fabs(vsfm::WcsToD(params[1], NULL)) : sx;
                if(!(sx > 0)) sx = 1;
                if(!(sy > 0)) sy = 1;
                if(sx < 1.0 / 256.0) sx = 1.0 / 256.0;
                if(sy < 1.0 / 256.0) sy = 1.0 / 256.0;
                if(sx > 256.0) sx = 256.0;
                if(sy > 256.0) sy = 256.0;
                style.mod_grad.imgScaleX = CalcAnimation(sx, style.mod_grad.imgScaleX, fAnimate);
                style.mod_grad.imgScaleY = CalcAnimation(sy, style.mod_grad.imgScaleY, fAnimate);
            }
            else
            {
                style.mod_grad.imgScaleX = org.mod_grad.imgScaleX;
                style.mod_grad.imgScaleY = org.mod_grad.imgScaleY;
            }
        }
#endif
#ifdef _VSMOD // patch m022. multi-stop gradient
        /* \mgrad(c1,c2[,c3...]): multi-stop gradient colours, 2-8 stops in
         * ASS hex order (&HBBGGRR), evenly spaced along the active gradient
         * direction: the vgrad angle or the rgrad radius when one is set,
         * horizontal otherwise. Applies to the body channel; \mgrad0 or
         * fewer than two colours disables. Colours are stored in the
         * reverted RGB byte order of the vc corner colours. */
        else if(cmd == L"mgrad")
        {
            if(params.GetCount() >= 2)
            {
                int nstops = 0;
                COLORREF stops[8];
                for(int pi = 0; pi < params.GetCount() && nstops < 8; pi++)
                {
                    const DWORD c = vsfm::WcsToL(params[pi].Trim(L"&H"), NULL, 16);
                    stops[nstops++] = ((c & 0xff0000) >> 16) | (c & 0xff00) | ((c & 0xff) << 16);
                }
                style.mod_grad.multiCount = nstops;
                for(int pi = 0; pi < nstops; pi++)
                    style.mod_grad.multiColor[pi] = stops[pi];
                style.mod_grad.multiEnabled = nstops >= 2;
                if(style.mod_grad.multiEnabled)
                {
                    if(style.mod_grad.mode[0] == 0)
                    {
                        for(int j = 0; j < 4; j++)
                            style.mod_grad.alpha[0][j] = style.alpha[0];
                        style.mod_grad.mode[0] = 1;
                    }
                }
            }
            else
            {
                style.mod_grad.multiEnabled = false;
                style.mod_grad.multiCount = 0;
            }
        }
#endif
#ifdef _VSMOD // patch m004. gradient colors
        else if(cmd == L"hue")
        {
#ifdef _VSMOD // patch m030. hue rotation
            const double degT = !p.IsEmpty() ? vsfm::WcsToD(p, NULL) : 0;
            const double deg = CalcAnimation(degT, style.mod_grad.hueDeg, fAnimate);
            const double rad = deg * 3.14159265358979323846 / 180.0;
            const double a = vsfm::DetCos(rad), b = vsfm::DetSin(rad);
            const double m0 = 0.213 + a * 0.787 - b * 0.213;
            const double m1 = 0.715 - a * 0.715 - b * 0.715;
            const double m2 = 0.072 - a * 0.072 + b * 0.928;
            const double m3 = 0.213 - a * 0.213 + b * 0.143;
            const double m4 = 0.715 + a * 0.285 + b * 0.140;
            const double m5 = 0.072 - a * 0.072 - b * 0.283;
            const double m6 = 0.213 - a * 0.213 - b * 0.787;
            const double m7 = 0.715 - a * 0.715 + b * 0.715;
            const double m8 = 0.072 + a * 0.928 + b * 0.072;
            const double mm[9] = {m0, m1, m2, m3, m4, m5, m6, m7, m8};
            for(int mi = 0; mi < 9; mi++)
                style.mod_grad.hueM[mi] = (int)(mm[mi] * 4096.0 + (mm[mi] >= 0 ? 0.5 : -0.5));
            style.mod_grad.hueActive = deg != 0 ? 1 : 0;
            style.mod_grad.hueDeg = deg;
#endif
        }
        else if(cmd == L"posterize")
        {
#ifdef _VSMOD // patch m030. posterize
            int lv = !p.IsEmpty() ? vsfm::WcsToL(p, NULL, 10) : 0;
            lv = (int)(CalcAnimation((double)lv, (double)style.mod_grad.posterize, fAnimate) + 0.5);
            if(lv < 0) lv = 0;
            if(lv > 255) lv = 255;
            style.mod_grad.posterize = lv;
#endif
        }
        else if(cmd == L"crt")
        {
#ifdef _VSMOD // patch m031. CRT screen emulation
            /* \crt([mask[,scanline]]): strengths in percent. Bare \crt uses
             * the defaults 60/40; \crt(0) disables. */
            int mask = 60, scan = 40;
            if(!p.IsEmpty())
            {
                mask = vsfm::WcsToL(p, NULL, 10);
                if(params.GetCount() > 1 && CStringW(params[1]).Trim().GetLength() > 0)
                    scan = vsfm::WcsToL(params[1], NULL, 10);
                else
                    scan = 0;
            }
            mask = (int)(CalcAnimation((double)mask, (double)style.mod_grad.crtMask, fAnimate) + 0.5);
            scan = (int)(CalcAnimation((double)scan, (double)style.mod_grad.crtScan, fAnimate) + 0.5);
            if(mask < 0) mask = 0; if(mask > 100) mask = 100;
            if(scan < 0) scan = 0; if(scan > 100) scan = 100;
            style.mod_grad.crtMask = mask;
            style.mod_grad.crtScan = scan;
#endif
        }
        else if(cmd == L"grain")
        {
#ifdef _VSMOD // patch m033. film grain
            /* \grain([amount]): brightness modulation depth in percent.
             * Bare \grain uses 30; \grain(0) disables. */
            int amount = 30;
            if(!p.IsEmpty())
                amount = vsfm::WcsToL(p, NULL, 10);
            amount = (int)(CalcAnimation((double)amount, (double)style.mod_grad.grainAmount, fAnimate) + 0.5);
            if(amount < 0) amount = 0;
            if(amount > 100) amount = 100;
            style.mod_grad.grainAmount = amount;
#endif
        }
        else if(cmd == L"erode")
        {
#ifdef _VSMOD // patch m033. erosion
            /* \erode([amount[,seed]]): worm-eaten alpha erosion, amount the
             * noise threshold percent, seed the field variation. Bare \erode
             * uses 30/0; \erode(0) disables. */
            int amount = 30, seed = 0;
            if(!p.IsEmpty())
            {
                amount = vsfm::WcsToL(p, NULL, 10);
                if(params.GetCount() > 1 && CStringW(params[1]).Trim().GetLength() > 0)
                    seed = vsfm::WcsToL(params[1], NULL, 10);
            }
            amount = (int)(CalcAnimation((double)amount, (double)style.mod_grad.erodeAmount, fAnimate) + 0.5);
            if(amount < 0) amount = 0;
            if(amount > 100) amount = 100;
            style.mod_grad.erodeAmount = amount;
            style.mod_grad.erodeSeed = seed;
#endif
        }
        else if(cmd == L"vgrad")
        {
            if(params.GetCount() > 0)
            {
                const double ang = vsfm::WcsToD(params[0], NULL);
                const double na = CalcAnimation(ang, style.mod_grad.angle, fAnimate);
                style.mod_grad.angle = na;
                style.mod_grad.angleEnabled = true;
                // patch m016. radial gradient: the two gradient modes are
                // mutually exclusive, the later tag wins.
                style.mod_grad.radialEnabled = false;
                const double rad = na * 3.14159265358979323846 / 180.0;
                style.mod_grad.angleCos = vsfm::DetCos(rad);
                style.mod_grad.angleSin = vsfm::DetSin(rad);
            }
            else
            {
                style.mod_grad.angle = org.mod_grad.angle;
                style.mod_grad.angleEnabled = org.mod_grad.angleEnabled;
                style.mod_grad.angleCos = org.mod_grad.angleCos;
                style.mod_grad.angleSin = org.mod_grad.angleSin;
            }
        }
#endif
#ifdef _VSMOD // patch m016. radial gradient
        else if(cmd == L"rgrad")
        {
            if(params.GetCount() > 0)
            {
                const double scale = vsfm::WcsToD(params[0], NULL);
                const double cx = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.5;
                const double cy = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.5;
                const double ns = CalcAnimation(scale, style.mod_grad.radialScale, fAnimate);
                style.mod_grad.radialScale = !(ns > 0) ? 0 : ns > 64 ? 64 : ns;
                style.mod_grad.radialCx = CalcAnimation(cx, style.mod_grad.radialCx, fAnimate);
                style.mod_grad.radialCy = CalcAnimation(cy, style.mod_grad.radialCy, fAnimate);
                style.mod_grad.radialEnabled = style.mod_grad.radialScale > 0;
                // the two gradient modes are mutually exclusive, the later
                // tag wins.
                if(style.mod_grad.radialEnabled)
                    style.mod_grad.angleEnabled = false;
            }
            else
            {
                style.mod_grad.radialScale = org.mod_grad.radialScale;
                style.mod_grad.radialCx = org.mod_grad.radialCx;
                style.mod_grad.radialCy = org.mod_grad.radialCy;
                style.mod_grad.radialEnabled = org.mod_grad.radialEnabled;
            }
        }
#endif
#ifdef _VSMOD // patch m004. gradient colors
        else if(cmd == L"1vc" || cmd == L"2vc" || cmd == L"3vc" || cmd == L"4vc")
        {
            int i = cmd[0] - '1';

            if(params.GetCount() >= 4)
            {
                DWORD c;
                for(int j = 0; j < 4; j++)
                {
                    c = vsfm::WcsToL(params[j].Trim(L"&H"), NULL, 16);
                    style.mod_grad.color[i][j] = !p.IsEmpty()
                                                 ? (((int)CalcAnimation((c & 0xff0000) >> 16, style.mod_grad.color[i][j] & 0xff, fAnimate)) & 0xff
                                                    | ((int)CalcAnimation(c & 0xff00, style.mod_grad.color[i][j] & 0xff00, fAnimate)) & 0xff00
                                                    | ((int)CalcAnimation((c & 0xff) << 16, style.mod_grad.color[i][j] & 0xff0000, fAnimate)) & 0xff0000)
                                                 : org.mod_grad.color[i][j];
                }
                if (style.mod_grad.mode[i] == 0)
                {
                    for (int j = 0; j < 4; j++)
                    {
                        style.mod_grad.alpha[i][j] = style.alpha[i];
                    }
                }
                //if (!fAnimate)
                style.mod_grad.mode[i] = 1;

                if (i == 0 || i == 1)
                    style.mod_grad.mode[0] = style.mod_grad.mode[1] = 1;
            }
        }
        else if(cmd == L"1va" || cmd == L"2va" || cmd == L"3va" || cmd == L"4va")
        {
            int i = cmd[0] - '1';

            if(params.GetCount() >= 4)
            {
                int a;
                for(int j = 0; j < 4; j++)
                {
                    a = vsfm::WcsToL(params[j].Trim(L"&H"), NULL, 16);
                    style.mod_grad.alpha[i][j] = !p.IsEmpty()
                                                 ? (int)CalcAnimation(a, style.mod_grad.alpha[i][j], fAnimate) : org.mod_grad.alpha[i][j];
                }
                if(style.mod_grad.mode[i] == 0)
                {
                    for(int j = 0; j < 4; j++)
                    {
                        style.mod_grad.color[i][j] = revcolor(style.colors[i]);
                    }
                }
                //if (!fAnimate)
                style.mod_grad.mode[i] = 1;

                if (i == 0 || i == 1) {
                    style.mod_grad.mode[0] = style.mod_grad.mode[1] = 1;
                    style.mod_grad.bodyIsGradAlpha = true;
                }
            }
        }
#endif
        else if(cmd == L"alpha")
        {
            for(ptrdiff_t i = 0; i < 4; i++)
            {
                DWORD al = vsfm::WcsToL(p, NULL, 16) & 0xff;
                style.alpha[i] = !p.IsEmpty()
                                 ? (BYTE)CalcAnimation(al, style.alpha[i], fAnimate)
                                 : org.alpha[i];
#ifdef _VSMOD // patch m004. gradient colors
                style.mod_grad.alphas[i] = style.alpha[i];
                if(!fAnimate)
                {
                    //style.mod_grad.mode[i] = 0;
                    for(int j = 0; j < 4; j++)
                    {
                        style.mod_grad.alpha[i][j] = !p.IsEmpty()
                                                     ? al
                                                     : org.mod_grad.alpha[i][j];
                        style.mod_grad.b_images[i].alpha = 255 - al;
                    }
                }
                else if(style.mod_grad.mode[i] != 0)
                {
                    for(int j = 0; j < 4; j++)
                    {
                        style.mod_grad.alpha[i][j] = !p.IsEmpty()
                                                     ? (((int)CalcAnimation(al, style.mod_grad.alpha[i][j], fAnimate)))
                                                     : org.alpha[i];
                        style.mod_grad.b_images[i].alpha = 255 - style.alpha[i];
                    }
                }
#endif
            }
        }
        else if(cmd == L"an")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            if(sub->m_scrAlignment < 0)
                sub->m_scrAlignment = (n > 0 && n < 10) ? n : org.scrAlignment;
        }
        else if(cmd == L"a")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            if(sub->m_scrAlignment < 0)
                sub->m_scrAlignment = (n > 0 && n < 12) ? ((((n - 1) & 3) + 1) + ((n & 4) ? 6 : 0) + ((n & 8) ? 3 : 0)) : org.scrAlignment;
        }
        else if(cmd == L"blur")
        {
            double n = CalcAnimation(vsfm::WcsToD(p, NULL), style.fGaussianBlur, fAnimate);
            style.fGaussianBlur = !p.IsEmpty()
                                  ? (n < 0 ? 0 : n)
                                      : org.fGaussianBlur;
        }
#ifdef _VSMOD // patch m023. per-layer blur
        /* \shadblur(r) / \bordblur(r): additional gaussian blur radius for
         * the shadow / outline pass only, in the same units as \blur. The
         * effective pass blur is additive: \blur1 plus \shadblur2 renders
         * the shadow at radius 3 while the body stays at 1. Zero disables
         * the extra blur; both support \t animation. */
        else if(cmd == L"shadblur")
        {
            double n = CalcAnimation(vsfm::WcsToD(p, NULL), style.mod_shadBlur, fAnimate);
            style.mod_shadBlur = !p.IsEmpty()
                                 ? (n < 0 ? 0 : n > 64 ? 64 : n)
                                     : org.mod_shadBlur;
        }
        else if(cmd == L"bordblur")
        {
            double n = CalcAnimation(vsfm::WcsToD(p, NULL), style.mod_bordBlur, fAnimate);
            style.mod_bordBlur = !p.IsEmpty()
                                 ? (n < 0 ? 0 : n > 64 ? 64 : n)
                                     : org.mod_bordBlur;
        }
#endif
        else if(cmd == L"bord")
        {
            double dst = vsfm::WcsToD(p, NULL);
            double nx = CalcAnimation(dst, style.outlineWidthX, fAnimate);
            style.outlineWidthX = !p.IsEmpty()
                                  ? (nx < 0 ? 0 : nx)
                                      : org.outlineWidthX;
            double ny = CalcAnimation(dst, style.outlineWidthY, fAnimate);
            style.outlineWidthY = !p.IsEmpty()
                                  ? (ny < 0 ? 0 : ny)
                                      : org.outlineWidthY;
        }
        else if(cmd == L"be")
        {
            int n = (int)(CalcAnimation(vsfm::WcsToL(p, NULL, 10), style.fBlur, fAnimate) + 0.5);
            style.fBlur = !p.IsEmpty()
                          ? n
                          : org.fBlur;
        }
        else if(cmd == L"b")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            style.fontWeight = !p.IsEmpty()
                               ? (n == 0 ? FW_NORMAL : n == 1 ? FW_BOLD : n >= 100 ? n : org.fontWeight)
                                   : org.fontWeight;
        }
        else if(cmd == L"clip" || cmd == L"iclip")
        {
            bool invert = (cmd == L"iclip");

            if(params.GetCount() == 1 && !sub->m_pClipper)
            {
                sub->m_pClipper = DNew CClipper(params[0], CSize(m_size.cx >> 3, m_size.cy >> 3), sub->m_scalex, sub->m_scaley, invert);
            }
            else if(params.GetCount() == 2 && !sub->m_pClipper)
            {
                int scale = std::max<long>(vsfm::WcsToL(p, NULL, 10), 1);
                sub->m_pClipper = DNew CClipper(params[1], CSize(m_size.cx >> 3, m_size.cy >> 3), sub->m_scalex / (int)(1u << ((unsigned)(scale - 1) & 31)), sub->m_scaley / (int)(1u << ((unsigned)(scale - 1) & 31)), invert);  // see ParsePolygon
            }
            else if(params.GetCount() == 4)
            {
                CRect r;

                sub->m_clipInverse = invert;

                r.SetRect(
                    vsfm::WcsToL(params[0], NULL, 10),
                    vsfm::WcsToL(params[1], NULL, 10),
                    vsfm::WcsToL(params[2], NULL, 10),
                    vsfm::WcsToL(params[3], NULL, 10));

                CPoint o(0, 0);

                if(sub->m_relativeTo == 1) // TODO: this should also apply to the other two clippings above
                {
                    o.x = m_vidrect.left >> 3;
                    o.y = m_vidrect.top >> 3;
                }

                sub->m_clip.SetRect(
                    (int)CalcAnimation(sub->m_scalex * r.left + o.x, sub->m_clip.left, fAnimate),
                    (int)CalcAnimation(sub->m_scaley * r.top + o.y, sub->m_clip.top, fAnimate),
                    (int)CalcAnimation(sub->m_scalex * r.right + o.x, sub->m_clip.right, fAnimate),
                    (int)CalcAnimation(sub->m_scaley * r.bottom + o.y, sub->m_clip.bottom, fAnimate));
#ifdef _VSMOD // patch m014. feathered clip
                sub->m_clipExplicit = true;
#endif
            }
        }
#ifdef _VSMOD // patch m016. track matte
        /* Event-level visibility flag, not a style property: the tag marks the
         * whole event as a hidden alpha matte whose silhouette masks events on
         * layer (matte layer + offset). No animation support. */
        else if(cmd == L"matte" || cmd == L"imatte")
        {
            const int mode = (cmd == L"imatte") ? 2 : 1;
            if(params.GetCount() > 0)
            {
                int n = vsfm::WcsToL(params[0], NULL, 10);
                if(n > 64) n = 64;
                if(n <= 0)
                {
                    sub->m_matteMode = 0;
                    sub->m_matteOffset = 1;
                }
                else
                {
                    sub->m_matteMode = mode;
                    sub->m_matteOffset = n;
                }
            }
            else
            {
                sub->m_matteMode = mode;
                sub->m_matteOffset = 1;
            }
        }
#endif
        else if(cmd == L"c")
        {
            DWORD c = vsfm::WcsToL(p, NULL, 16);
            style.colors[0] = !p.IsEmpty()
                              ? (((int)CalcAnimation(c & 0xff, style.colors[0] & 0xff, fAnimate)) & 0xff
                                 | ((int)CalcAnimation(c & 0xff00, style.colors[0] & 0xff00, fAnimate)) & 0xff00
                                 | ((int)CalcAnimation(c & 0xff0000, style.colors[0] & 0xff0000, fAnimate)) & 0xff0000)
                              : org.colors[0];
#ifdef _VSMOD // patch m004. gradient colors
            style.mod_grad.colors[0] = style.colors[0];
            if(!fAnimate)
            {
                style.mod_grad.mode[0] = 0;
                for(int j = 0; j < 4; j++)
                {
                    style.mod_grad.color[0][j] = !p.IsEmpty()
                                                 ? ((int)c & 0xff
                                                    | (int)c & 0xff00
                                                    | (int)c & 0xff0000)
                                                 : org.mod_grad.color[0][j];
                }
            }
            else if(style.mod_grad.mode[0] != 0)
            {
                for(int j = 0; j < 4; j++)
                {
                    style.mod_grad.color[0][j] = !p.IsEmpty()
                                                 ? (((int)CalcAnimation(c & 0xff, style.mod_grad.color[0][j] & 0xff, fAnimate)) & 0xff
                                                    | ((int)CalcAnimation(c & 0xff00, style.mod_grad.color[0][j] & 0xff00, fAnimate)) & 0xff00
                                                    | ((int)CalcAnimation(c & 0xff0000, style.mod_grad.color[0][j] & 0xff0000, fAnimate)) & 0xff0000)
                                                 : org.colors[0];
                }
            }
#endif
        }
#ifdef _VSMOD // patch m008. distort
        else if(cmd == L"distort")
        {
            if(params.GetCount() >= 6)
            {
                DWORD c;
                for(int j = 0; j < 3; j++)
                {
                    style.mod_distort.pointsx[j] = !p.IsEmpty()
                                                   ? (CalcAnimation(vsfm::WcsToD(params[j*2], NULL), style.mod_distort.pointsx[j], fAnimate))
                                                   : org.mod_distort.pointsx[j];
                    style.mod_distort.pointsy[j] = !p.IsEmpty()
                                                   ? (CalcAnimation(vsfm::WcsToD(params[j*2+1], NULL), style.mod_distort.pointsy[j], fAnimate))
                                                   : org.mod_distort.pointsy[j];
                }
                style.mod_distort.enabled = true;
            }
        }
#endif
        else if(cmd == L"fade" || cmd == L"fad")
        {
            if(params.GetCount() == 7 && !sub->m_effects[EF_FADE])// {\fade(a1=param[0], a2=param[1], a3=param[2], t1=t[0], t2=t[1], t3=t[2], t4=t[3])
            {
                if(Effect* e = DNew Effect)
                {
                    for(ptrdiff_t i = 0; i < 3; i++)
                        e->param[i] = vsfm::WcsToL(params[i], NULL, 10);
                    for(ptrdiff_t i = 0; i < 4; i++)
                        e->t[i] = vsfm::WcsToL(params[3+i], NULL, 10);

                    sub->m_effects[EF_FADE] = e;
                }
            }
            else if(params.GetCount() == 2 && !sub->m_effects[EF_FADE]) // {\fad(t1=t[1], t2=t[2])
            {
                if(Effect* e = DNew Effect)
                {
                    e->param[0] = e->param[2] = 0xff;
                    e->param[1] = 0x00;
                    for(ptrdiff_t i = 1; i < 3; i++)
                        e->t[i] = vsfm::WcsToL(params[i-1], NULL, 10);
                    e->t[0] = e->t[3] = -1; // will be substituted with "start" and "end"

                    sub->m_effects[EF_FADE] = e;
                }
            }
        }
        else if(cmd == L"fax")
        {
            style.fontShiftX = !p.IsEmpty()
                               ? CalcAnimation(vsfm::WcsToD(p, NULL), style.fontShiftX, fAnimate)
                               : org.fontShiftX;
        }
        else if(cmd == L"fay")
        {
            style.fontShiftY = !p.IsEmpty()
                               ? CalcAnimation(vsfm::WcsToD(p, NULL), style.fontShiftY, fAnimate)
                               : org.fontShiftY;
        }
        else if(cmd == L"fe")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            style.charSet = !p.IsEmpty()
                            ? n
                            : org.charSet;
        }
        else if(cmd == L"fn")
        {
            style.fontName = (!p.IsEmpty() && p != '0')
                             ? CString(p).Trim()
                             : org.fontName;
        }
#ifdef _VSMOD // patch m007. symbol rotating
        else if(cmd == L"frs")
        {
            double dst = vsfm::WcsToD(p, NULL) * 10;

            style.mod_fontOrient = !p.IsEmpty()
                                   ? CalcAnimation(dst, style.mod_fontOrient, fAnimate)
                                   : org.mod_fontOrient;
        }
#endif
        else if(cmd == L"frx")
        {
            style.fontAngleX = !p.IsEmpty()
                               ? CalcAnimation(vsfm::WcsToD(p, NULL), style.fontAngleX, fAnimate)
                               : org.fontAngleX;
        }
        else if(cmd == L"fry")
        {
            style.fontAngleY = !p.IsEmpty()
                               ? CalcAnimation(vsfm::WcsToD(p, NULL), style.fontAngleY, fAnimate)
                               : org.fontAngleY;
        }
        else if(cmd == L"frz" || cmd == L"fr")
        {
            style.fontAngleZ = !p.IsEmpty()
                               ? CalcAnimation(vsfm::WcsToD(p, NULL), style.fontAngleZ, fAnimate)
                               : org.fontAngleZ;
        }
        else if(cmd == L"fscx")
        {
            double n = CalcAnimation(vsfm::WcsToL(p, NULL, 10), style.fontScaleX, fAnimate);
            style.fontScaleX = !p.IsEmpty()
                               ? ((n < 0) ? 0 : n)
                                   : org.fontScaleX;
        }
        else if(cmd == L"fscy")
        {
            double n = CalcAnimation(vsfm::WcsToL(p, NULL, 10), style.fontScaleY, fAnimate);
            style.fontScaleY = !p.IsEmpty()
                               ? ((n < 0) ? 0 : n)
                                   : org.fontScaleY;
        }
        else if(cmd == L"fsc")
        {
#ifdef _VSMOD // patch f004. \fsc(%f) is working
            double dst = vsfm::WcsToD(p, NULL);
            double nx = CalcAnimation(dst, style.fontScaleX, fAnimate);
            style.fontScaleX = !p.IsEmpty()
                               ? (nx < 0 ? 0 : nx)
                                   : org.fontScaleX;
            double ny = CalcAnimation(dst, style.fontScaleY, fAnimate);
            style.fontScaleY = !p.IsEmpty()
                               ? (ny < 0 ? 0 : ny)
                                   : org.fontScaleY;
#else
            style.fontScaleX = org.fontScaleX;
            style.fontScaleY = org.fontScaleY;
#endif
        }
        else if(cmd == L"fsp")
        {
            style.fontSpacing = !p.IsEmpty()
                                ? CalcAnimation(vsfm::WcsToD(p, NULL), style.fontSpacing, fAnimate)
                                : org.fontSpacing;
        }
#ifdef _VSMOD // patch m001. Vertical fontspacing
        else if(cmd == L"fsvp")
        {
            double dst = vsfm::WcsToD(p, NULL) * 8;
            double nx = CalcAnimation(dst, style.mod_verticalSpace, fAnimate);
            style.mod_verticalSpace = !p.IsEmpty() ? nx : org.mod_verticalSpace;
        }
#endif
        else if(cmd == L"fs")
        {
            if(!p.IsEmpty())
            {
                if(p[0] == '-' || p[0] == '+')
                {
                    double n = CalcAnimation(style.fontSize + style.fontSize * vsfm::WcsToL(p, NULL, 10) / 10, style.fontSize, fAnimate);
                    style.fontSize = (n > 0) ? n : org.fontSize;
                }
                else
                {
                    double n = CalcAnimation(vsfm::WcsToL(p, NULL, 10), style.fontSize, fAnimate);
                    style.fontSize = (n > 0) ? n : org.fontSize;
                }
            }
            else
            {
                style.fontSize = org.fontSize;
            }
        }
        else if(cmd == L"i")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            style.fItalic = !p.IsEmpty()
                            ? (n == 0 ? false : n == 1 ? true : org.fItalic)
                                : org.fItalic;
        }
#ifdef _VSMOD // patch m012. glow
        else if(cmd == L"glow")
        {
            if(params.GetCount() > 0)
            {
                const double radius = vsfm::WcsToD(params[0], NULL);
                const double strength = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 1.0;
                const double nr = CalcAnimation(radius, style.mod_glowRadius, fAnimate);
                const double ns = CalcAnimation(strength, style.mod_glowStrength, fAnimate);
                style.mod_glowRadius = !(nr > 0) ? 0 : nr > 4096 ? 4096 : nr;
                style.mod_glowStrength = !(ns > 0) ? 0 : ns > 64 ? 64 : ns;
            }
            else
            {
                style.mod_glowRadius = org.mod_glowRadius;
                style.mod_glowStrength = org.mod_glowStrength;
            }
        }
        else if(cmd == L"rgb")
        {
            if(params.GetCount() > 0)
            {
                const double dist = vsfm::WcsToD(params[0], NULL);
                const double nd = CalcAnimation(dist, style.mod_rgbSplit, fAnimate);
                style.mod_rgbSplit = nd > 4096 ? 4096 : nd < -4096 ? -4096 : nd;
            }
            else
            {
                style.mod_rgbSplit = org.mod_rgbSplit;
            }
        }
        else if(cmd == L"glowc" || cmd == L"iglowc")
        {
            COLORREF* target = cmd == L"glowc" ? &style.mod_glowColor : &style.mod_iglowColor;
            bool* overrideFlag = cmd == L"glowc" ? &style.mod_glowColorOverride : &style.mod_iglowColorOverride;
            const COLORREF orgColor = cmd == L"glowc" ? org.mod_glowColor : org.mod_iglowColor;
            const bool orgOverride = cmd == L"glowc" ? org.mod_glowColorOverride : org.mod_iglowColorOverride;

            CStringW hexp = p.Trim(L"&H");
            if(!hexp.IsEmpty())
            {
                DWORD c = vsfm::WcsToL(hexp, NULL, 16);
                *target = (((int)CalcAnimation(c & 0xff, *target & 0xff, fAnimate)) & 0xff)
                          | (((int)CalcAnimation(c & 0xff00, *target & 0xff00, fAnimate)) & 0xff00)
                          | (((int)CalcAnimation(c & 0xff0000, *target & 0xff0000, fAnimate)) & 0xff0000);
                *overrideFlag = true;
            }
            else
            {
                *target = orgColor;
                *overrideFlag = orgOverride;
            }
        }
        else if(cmd == L"glowa" || cmd == L"iglowa")
        {
            BYTE* target = cmd == L"glowa" ? &style.mod_glowAlpha : &style.mod_iglowAlpha;
            const BYTE orgAlpha = cmd == L"glowa" ? org.mod_glowAlpha : org.mod_iglowAlpha;

            CStringW hexp = p.Trim(L"&H");
            if(!hexp.IsEmpty())
            {
                DWORD al = vsfm::WcsToL(hexp, NULL, 16) & 0xff;
                *target = (BYTE)CalcAnimation(al, *target, fAnimate);
            }
            else
            {
                *target = orgAlpha;
            }
        }
        else if(cmd == L"iglow")
        {
            if(params.GetCount() > 0)
            {
                const double radius = vsfm::WcsToD(params[0], NULL);
                const double strength = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 1.0;
                const double nr = CalcAnimation(radius, style.mod_iglowRadius, fAnimate);
                const double ns = CalcAnimation(strength, style.mod_iglowStrength, fAnimate);
                style.mod_iglowRadius = !(nr > 0) ? 0 : nr > 4096 ? 4096 : nr;
                style.mod_iglowStrength = !(ns > 0) ? 0 : ns > 64 ? 64 : ns;
            }
            else
            {
                style.mod_iglowRadius = org.mod_iglowRadius;
                style.mod_iglowStrength = org.mod_iglowStrength;
            }
        }
        else if(cmd == L"mblur")
        {
            if(params.GetCount() > 0)
            {
                const double length = vsfm::WcsToD(params[0], NULL);
                const double angle = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double nl = CalcAnimation(length, style.mod_mblurLength, fAnimate);
                const double na = CalcAnimation(angle, style.mod_mblurAngle, fAnimate);
                style.mod_mblurLength = !(nl > 0) ? 0 : nl > 512 ? 512 : nl;
                style.mod_mblurAngle = na;
            }
            else
            {
                style.mod_mblurLength = org.mod_mblurLength;
                style.mod_mblurAngle = org.mod_mblurAngle;
            }
        }
#ifdef _VSMOD // patch m017. arc text
        /* \arc(radius[,angle]): wrap the line baseline onto a circle centred
         * on the line anchor (the \pos point for positioned lines); angle
         * rotates the arrangement around the centre in degrees. Radius sign is
         * meaningful, so the cap keeps it. */
        else if(cmd == L"path")
        {
#ifdef _VSMOD // patch m035. path text
            /* \path(drawing): the drawing text arrives as a single token
             * (spaces, no commas), same as \clip. Empty/invalid disables. */
            if(params.GetCount() > 0 && CStringW(params[0]).Trim().GetLength() > 2)
            {
                style.mod_pathEnabled = 1;
                style.mod_pathStr = params[0];
            }
            else
            {
                style.mod_pathEnabled = 0;
                style.mod_pathStr.Empty();
            }
#endif
        }
        else if(cmd == L"cyl")
        {
#ifdef _VSMOD // patch m036. cylinder text
            if(params.GetCount() > 0)
            {
                const double radius = vsfm::WcsToD(params[0], NULL);
                const double angle = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double speed = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.0;
                double nr = CalcAnimation(radius, style.mod_cylRadius, fAnimate);
                const double na = CalcAnimation(angle, style.mod_cylAngle, fAnimate);
                const double ns = CalcAnimation(speed, style.mod_cylSpeed, fAnimate);
                if(nr < 0) nr = 0;
                if(nr > 4096) nr = 4096;
                style.mod_cylRadius = nr;
                style.mod_cylAngle = na;
                style.mod_cylSpeed = ns;
            }
            else
            {
                style.mod_cylRadius = 0;
                style.mod_cylAngle = 0;
                style.mod_cylSpeed = 0;
            }
#endif
        }
        else if(cmd == L"arc")
        {
            if(params.GetCount() > 0)
            {
                const double radius = vsfm::WcsToD(params[0], NULL);
                const double angle = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                double nr = CalcAnimation(radius, style.mod_arcRadius, fAnimate);
                const double na = CalcAnimation(angle, style.mod_arcAngle, fAnimate);
                if(!(nr > 0) && !(nr < 0)) nr = 0;
                else if(nr > 4096) nr = 4096;
                else if(nr < -4096) nr = -4096;
                style.mod_arcRadius = nr;
                style.mod_arcAngle = na;
            }
            else
            {
                style.mod_arcRadius = org.mod_arcRadius;
                style.mod_arcAngle = org.mod_arcAngle;
            }
        }
#endif
#ifdef _VSMOD // patch m024. true perspective
        /* \persp(dist): camera distance in output pixels for the frx/fry
         * projection. The legacy projection uses a fixed weak distance
         * (about 312 output px at scale 1); smaller distances give strong
         * foreshortening for dramatic rotations. \persp0 restores the
         * legacy projection. */
        else if(cmd == L"persp")
        {
            double n = CalcAnimation(vsfm::WcsToD(p, NULL), style.mod_perspDist, fAnimate);
            style.mod_perspDist = !p.IsEmpty()
                                  ? (n < 0 ? 0 : n > 100000 ? 100000 : n)
                                      : org.mod_perspDist;
        }
#endif
#ifdef _VSMOD // patch m021. corner pin
        /* \pin(x1,y1,x2,y2,x3,y3,x4,y4): corner-pin perspective warp. The
         * corners of the line layout box (clockwise from top-left) are
         * mapped to the four given output-pixel points through a projective
         * transform. \pin0 or a single zero parameter disables. */
        else if(cmd == L"pin")
        {
            if(params.GetCount() >= 8)
            {
                double nx[4], ny[4];
                for(int pi = 0; pi < 4; pi++)
                {
                    nx[pi] = CalcAnimation(vsfm::WcsToD(params[pi * 2], NULL), style.mod_pinX[pi], fAnimate);
                    ny[pi] = CalcAnimation(vsfm::WcsToD(params[pi * 2 + 1], NULL), style.mod_pinY[pi], fAnimate);
                    nx[pi] = nx[pi] > 32767 ? 32767 : nx[pi] < -32767 ? -32767 : nx[pi];
                    ny[pi] = ny[pi] > 32767 ? 32767 : ny[pi] < -32767 ? -32767 : ny[pi];
                }
                for(int pi = 0; pi < 4; pi++) { style.mod_pinX[pi] = nx[pi]; style.mod_pinY[pi] = ny[pi]; }
                style.mod_pinEnabled = true;
            }
            else if(params.GetCount() == 1)
            {
                if(vsfm::WcsToD(params[0], NULL) == 0)
                    style.mod_pinEnabled = false;
            }
            else
            {
                style.mod_pinEnabled = org.mod_pinEnabled;
                for(int pi = 0; pi < 4; pi++) { style.mod_pinX[pi] = org.mod_pinX[pi]; style.mod_pinY[pi] = org.mod_pinY[pi]; }
            }
        }
#endif
#ifdef _VSMOD // patch m054. mesh warp
        /* \warp(x0,y0,x1,y1,cols,rows,nx1,ny1,...): piecewise-bilinear mesh warp for
         * non-rigid tracking (cloth / skin). The reference rect (output pixels) is
         * covered by a regular cols x rows grid; the nodes (row-major, output pixels)
         * say where each grid point sits in this frame. Text is laid out normally and
         * every outline point is carried by the cell it falls in. \warp0 disables. */
        else if(cmd == L"warp")
        {
            if(params.GetCount() >= 6)
            {
                const double wx0 = vsfm::WcsToD(params[0], NULL), wy0 = vsfm::WcsToD(params[1], NULL);
                const double wx1 = vsfm::WcsToD(params[2], NULL), wy1 = vsfm::WcsToD(params[3], NULL);
                const int wc = (int)vsfm::WcsToD(params[4], NULL), wr = (int)vsfm::WcsToD(params[5], NULL);
                if(wc >= 2 && wr >= 2 && wc <= 64 && wr <= 64 && wx1 > wx0 && wy1 > wy0
                   && (int)params.GetCount() >= 6 + 2 * wc * wr)
                {
                    style.mod_warpRect[0] = wx0; style.mod_warpRect[1] = wy0;
                    style.mod_warpRect[2] = wx1; style.mod_warpRect[3] = wy1;
                    style.mod_warpCols = wc;
                    style.mod_warpRows = wr;
                    style.mod_warpNodes.resize((size_t)(2 * wc * wr));
                    for(int wi = 0; wi < 2 * wc * wr; wi++)
                    {
                        double v = vsfm::WcsToD(params[6 + wi], NULL);
                        style.mod_warpNodes[wi] = v > 32767 ? 32767 : v < -32767 ? -32767 : v;
                    }
                    style.mod_warpEnabled = true;
                }
            }
            else if(params.GetCount() == 1)
            {
                if(vsfm::WcsToD(params[0], NULL) == 0)
                    style.mod_warpEnabled = false;
            }
            else
            {
                style.mod_warpEnabled = org.mod_warpEnabled;
                style.mod_warpCols = org.mod_warpCols;
                style.mod_warpRows = org.mod_warpRows;
                for(int wi = 0; wi < 4; wi++) style.mod_warpRect[wi] = org.mod_warpRect[wi];
                style.mod_warpNodes = org.mod_warpNodes;
            }
        }
#endif
#ifdef _VSMOD // patch m020. echo
        /* \echo(count,dx,dy[,falloff]): motion-trail copies of the whole event.
         * dx/dy are per-copy offsets in output pixels, falloff the per-step
         * alpha multiplier (default 0.5). \echo0 disables. Event-level: the
         * parameters of the last override block win for the whole line. */
        else if(cmd == L"ripple")
        {
#ifdef _VSMOD // patch m037. water ripple
            /* \ripple([amp[,freq[,speed]]]): horizontal shear water ripple.
             * amp output pixels (default 4), freq wavelength in output pixels
             * (default 32), speed waves per second (default 1, 0 = static).
             * \ripple(0) disables. Event-level: last block wins. */
            if(params.GetCount() == 0)
            {
                style.mod_rippleAmp = 4;
                style.mod_rippleFreq = 32;
                style.mod_rippleSpeed = 1;
                style.mod_rippleCx = -1.0e300;
                style.mod_rippleCy = -1.0e300;
            }
            else
            {
                const double amp = vsfm::WcsToD(params[0], NULL);
                const double freq = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 32.0;
                const double speed = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 1.0;
                double na = CalcAnimation(amp, style.mod_rippleAmp, fAnimate);
                const double nf = CalcAnimation(freq, style.mod_rippleFreq, fAnimate);
                const double ns = CalcAnimation(speed, style.mod_rippleSpeed, fAnimate);
                na = !(na > 0) ? 0 : na > 64 ? 64 : na;
                style.mod_rippleAmp = na;
                style.mod_rippleFreq = nf > 4 ? nf : 4;
                style.mod_rippleSpeed = ns;
                /* cx,cy (event-bbox UV) switch to radial mode: circular waves
                 * emanating from that center. both must be present. */
                if(params.GetCount() > 4)
                {
                    style.mod_rippleCx = vsfm::WcsToD(params[3], NULL);
                    style.mod_rippleCy = vsfm::WcsToD(params[4], NULL);
                }
            }
            if(sub)
            {
                sub->m_rippleAmp = style.mod_rippleAmp;
                sub->m_rippleFreq = style.mod_rippleFreq;
                sub->m_rippleSpeed = style.mod_rippleSpeed;
                sub->m_rippleCx = style.mod_rippleCx;
                sub->m_rippleCy = style.mod_rippleCy;
            }
#endif
        }
        else if(cmd == L"fur")
        {
#ifdef _VSMOD // patch m037. fur edges
            /* \fur([amount[,speed]]): noise-displaced fuzzy edges. amount is
             * the max displacement in output pixels (default 2, 0 disables),
             * speed the noise quantisation steps per second (default 8,
             * 0 = static). Event-level: last block wins. */
            if(params.GetCount() == 0)
            {
                style.mod_furAmount = 2;
                style.mod_furSpeed = 8;
            }
            else
            {
                const double amount = vsfm::WcsToD(params[0], NULL);
                const double speed = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 8.0;
                double na = CalcAnimation(amount, style.mod_furAmount, fAnimate);
                const double ns = CalcAnimation(speed, style.mod_furSpeed, fAnimate);
                na = !(na > 0) ? 0 : na > 16 ? 16 : na;
                style.mod_furAmount = na;
                style.mod_furSpeed = ns > 1000 ? 1000 : ns < 0 ? 0 : ns;
            }
            if(sub)
            {
                sub->m_furAmount = style.mod_furAmount;
                sub->m_furSpeed = style.mod_furSpeed;
            }
#endif
        }
        else if(cmd == L"mesh")
        {
#ifdef _VSMOD // patch m039. mesh
            /* \mesh(amount[,cx,cy[,radius]]): radial lens distortion —
             * positive amount magnifies (bulge), negative pinches, 0 off.
             * cx/cy bbox-relative UV centre (default 0.5/0.5), radius output
             * pixels (0 = half the smaller bbox dimension). \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_meshAmount = 50;
                style.mod_meshCx = 0.5;
                style.mod_meshCy = 0.5;
                style.mod_meshRadius = 0;
            }
            else
            {
                const double amount = vsfm::WcsToD(params[0], NULL);
                const double cx = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.5;
                const double cy = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.5;
                const double radius = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 0.0;
                double na = CalcAnimation(amount, style.mod_meshAmount, fAnimate);
                const double nx = CalcAnimation(cx, style.mod_meshCx, fAnimate);
                const double ny = CalcAnimation(cy, style.mod_meshCy, fAnimate);
                const double nr = CalcAnimation(radius, style.mod_meshRadius, fAnimate);
                style.mod_meshAmount = na;
                style.mod_meshCx = nx;
                style.mod_meshCy = ny;
                style.mod_meshRadius = nr < 0 ? 0 : nr;
            }
            if(sub)
            {
                sub->m_meshAmount = style.mod_meshAmount;
                sub->m_meshCx = style.mod_meshCx;
                sub->m_meshCy = style.mod_meshCy;
                sub->m_meshRadius = style.mod_meshRadius;
            }
#endif
        }
        else if(cmd == L"tear")
        {
#ifdef _VSMOD // patch m038. tear
            /* \tear(amount[,seed[,count]]): paper tear along jagged vertical
             * seams — count seams (default 1, clamp 1-8) at even positions cut
             * the event into count+1 pieces that fan apart, the outermost
             * separating by amount output pixels (bare = 20, 0 closes the
             * tear). \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_tearAmount = 20;
                style.mod_tearSeed = 0;
                style.mod_tearCount = 1;
            }
            else
            {
                const double amount = vsfm::WcsToD(params[0], NULL);
                const double seed = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double count = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 1.0;
                double na = CalcAnimation(amount, style.mod_tearAmount, fAnimate);
                const double ns = CalcAnimation(seed, style.mod_tearSeed, fAnimate);
                const double nc = CalcAnimation(count, style.mod_tearCount, fAnimate);
                style.mod_tearAmount = na > 128 ? 128 : na < -128 ? -128 : na;
                style.mod_tearSeed = ns;
                style.mod_tearCount = nc < 1 ? 1 : nc > 8 ? 8 : nc;
            }
            if(sub)
            {
                sub->m_tearAmount = style.mod_tearAmount;
                sub->m_tearSeed = style.mod_tearSeed;
                sub->m_tearCount = style.mod_tearCount;
            }
#endif
        }
        else if(cmd == L"particles")
        {
#ifdef _VSMOD // patch m043. particles
            /* \\particles(amount[,shape[,size[,angle[,spread[,stagger[,sizeend[,fade[,seed]]]]]]]]]):
             * forward-scatter particle system. amount = lead-particle travel
             * px (bare = 60, 0 = formed/off, \\t-animatable — animate down to
             * zero for gather-in, up for scatter-out). shape 0 square 1 circle
             * 2 star 3 triangle. size base particle px (grid spacing),
             * angle/spread the flight direction fan in degrees, stagger the
             * vanish-threshold spread 0-100, sizeend the far size px, fade the
             * vanish window in amount units (0 = never fade), seed the noise. */
            if(params.GetCount() == 0)
            {
                style.mod_particlesAmount = 60;
                style.mod_particlesShape = 0;
                style.mod_particlesSize = 4;
                style.mod_particlesAngle = 90;
                style.mod_particlesSpread = 60;
                style.mod_particlesStagger = 50;
                style.mod_particlesSizeend = 2;
                style.mod_particlesFade = 30;
                style.mod_particlesSeed = 0;
            }
            else
            {
                const double amount = vsfm::WcsToD(params[0], NULL);
                const double shape = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double size = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 4.0;
                const double angle = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 90.0;
                const double spread = params.GetCount() > 4 ? vsfm::WcsToD(params[4], NULL) : 60.0;
                const double stagger = params.GetCount() > 5 ? vsfm::WcsToD(params[5], NULL) : 50.0;
                const double sizeend = params.GetCount() > 6 ? vsfm::WcsToD(params[6], NULL) : 2.0;
                const double fade = params.GetCount() > 7 ? vsfm::WcsToD(params[7], NULL) : 30.0;
                const double seed = params.GetCount() > 8 ? vsfm::WcsToD(params[8], NULL) : 0.0;
                style.mod_particlesAmount = CalcAnimation(amount, style.mod_particlesAmount, fAnimate);
                style.mod_particlesShape = CalcAnimation(shape, style.mod_particlesShape, fAnimate);
                style.mod_particlesSize = CalcAnimation(size, style.mod_particlesSize, fAnimate);
                style.mod_particlesAngle = CalcAnimation(angle, style.mod_particlesAngle, fAnimate);
                style.mod_particlesSpread = CalcAnimation(spread, style.mod_particlesSpread, fAnimate);
                style.mod_particlesStagger = CalcAnimation(stagger, style.mod_particlesStagger, fAnimate);
                style.mod_particlesSizeend = CalcAnimation(sizeend, style.mod_particlesSizeend, fAnimate);
                style.mod_particlesFade = CalcAnimation(fade, style.mod_particlesFade, fAnimate);
                style.mod_particlesSeed = seed;
                /* clamps */
                if(style.mod_particlesAmount > 4096) style.mod_particlesAmount = 4096;
                if(style.mod_particlesAmount < -4096) style.mod_particlesAmount = -4096;
                if(style.mod_particlesShape < 0) style.mod_particlesShape = 0;
                if(style.mod_particlesShape > 3) style.mod_particlesShape = 3;
                if(style.mod_particlesSize < 1) style.mod_particlesSize = 1;
                if(style.mod_particlesSize > 64) style.mod_particlesSize = 64;
                if(style.mod_particlesSpread < 0) style.mod_particlesSpread = 0;
                if(style.mod_particlesSpread > 360) style.mod_particlesSpread = 360;
                if(style.mod_particlesStagger < 0) style.mod_particlesStagger = 0;
                if(style.mod_particlesStagger > 100) style.mod_particlesStagger = 100;
                if(style.mod_particlesSizeend < 0.5) style.mod_particlesSizeend = 0.5;
                if(style.mod_particlesFade < 0) style.mod_particlesFade = 0;
            }
            if(sub)
            {
                sub->m_particlesAmount = style.mod_particlesAmount;
                sub->m_particlesShape = style.mod_particlesShape;
                sub->m_particlesSize = style.mod_particlesSize;
                sub->m_particlesAngle = style.mod_particlesAngle;
                sub->m_particlesSpread = style.mod_particlesSpread;
                sub->m_particlesStagger = style.mod_particlesStagger;
                sub->m_particlesSizeend = style.mod_particlesSizeend;
                sub->m_particlesFade = style.mod_particlesFade;
                sub->m_particlesSeed = style.mod_particlesSeed;
            }
#endif
        }
        else if(cmd == L"inkbleed")
        {
#ifdef _VSMOD // patch m051. watercolor ink bleed
            /* \inkbleed(amount[,dir[,size[,speed[,seed]]]]): bleed radius px;
             * dir tendril direction degrees; size noise feature px; speed
             * auto-growth px/s (0 static); seed noise variation. \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_inkbleedAmount = 10;
                style.mod_inkbleedDir = 0;
                style.mod_inkbleedSize = 8;
                style.mod_inkbleedSpeed = 0;
                style.mod_inkbleedSeed = 0;
            }
            else
            {
                const double am = vsfm::WcsToD(params[0], NULL);
                style.mod_inkbleedAmount = CalcAnimation(am < 0 ? 0 : am, style.mod_inkbleedAmount, fAnimate);
                if(params.GetCount() > 1) style.mod_inkbleedDir = vsfm::WcsToD(params[1], NULL);
                if(params.GetCount() > 2) style.mod_inkbleedSize = vsfm::WcsToD(params[2], NULL);
                if(params.GetCount() > 3) style.mod_inkbleedSpeed = CalcAnimation(vsfm::WcsToD(params[3], NULL), style.mod_inkbleedSpeed, fAnimate);
                if(params.GetCount() > 4) style.mod_inkbleedSeed = vsfm::WcsToD(params[4], NULL);
            }
            if(sub)
            {
                sub->m_inkbleedAmount = style.mod_inkbleedAmount;
                sub->m_inkbleedDir = style.mod_inkbleedDir;
                sub->m_inkbleedSize = style.mod_inkbleedSize;
                sub->m_inkbleedSpeed = style.mod_inkbleedSpeed;
                sub->m_inkbleedSeed = style.mod_inkbleedSeed;
                if(style.mod_inkbleedSpeed != 0 || fAnimate)
                    sub->m_fAnimated = true;
            }
#endif
        }
        else if(cmd == L"smoke")
        {
#ifdef _VSMOD // patch m051. wind-driven smoke
            /* \smoke(amount[,angle[,speed[,turb[,seed]]]]): amount percent
             * dissolved (0 intact, 100 gone); angle wind direction degrees;
             * speed wind drift scale; turb turbulence amplitude px; seed noise.
             * \t animate amount rising = dissipate, falling = gather. */
            if(params.GetCount() == 0)
            {
                style.mod_smokeAmount = 50;
                style.mod_smokeAngle = 0;
                style.mod_smokeSpeed = 20;
                style.mod_smokeTurb = 8;
                style.mod_smokeSeed = 0;
            }
            else
            {
                const double am = vsfm::WcsToD(params[0], NULL);
                style.mod_smokeAmount = CalcAnimation(am < 0 ? 0 : am > 100 ? 100 : am, style.mod_smokeAmount, fAnimate);
                if(params.GetCount() > 1) style.mod_smokeAngle = vsfm::WcsToD(params[1], NULL);
                if(params.GetCount() > 2) style.mod_smokeSpeed = CalcAnimation(vsfm::WcsToD(params[2], NULL), style.mod_smokeSpeed, fAnimate);
                if(params.GetCount() > 3) style.mod_smokeTurb = vsfm::WcsToD(params[3], NULL);
                if(params.GetCount() > 4) style.mod_smokeSeed = vsfm::WcsToD(params[4], NULL);
            }
            if(sub)
            {
                sub->m_smokeAmount = style.mod_smokeAmount;
                sub->m_smokeAngle = style.mod_smokeAngle;
                sub->m_smokeSpeed = style.mod_smokeSpeed;
                sub->m_smokeTurb = style.mod_smokeTurb;
                sub->m_smokeSeed = style.mod_smokeSeed;
                if(fAnimate)
                    sub->m_fAnimated = true;
            }
#endif
        }
        else if(cmd == L"contour")
        {
#ifdef _VSMOD // patch m056. contour lines
            /* \contour(width[,gap[,count]]): repeated nested contour lines.
             * width line thickness px (0 disables), gap transparent spacing px,
             * count number of lines (0 = unlimited). Bare \contour is 2,2,4. */
            if(params.GetCount() == 0)
            {
                style.mod_contourWidth = 2;
                style.mod_contourGap = 2;
                style.mod_contourCount = 4;
            }
            else
            {
                double width = vsfm::WcsToD(params[0], NULL);
                double gap = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 2.0;
                double count = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 4.0;
                if(width < 0) width = 0;
                if(width > 64) width = 64;
                if(gap < 0) gap = 0;
                if(gap > 64) gap = 64;
                if(count < 0) count = 0;
                if(count > 256) count = 256;
                style.mod_contourWidth = CalcAnimation(width, style.mod_contourWidth, fAnimate);
                style.mod_contourGap = CalcAnimation(gap, style.mod_contourGap, fAnimate);
                style.mod_contourCount = CalcAnimation(count, style.mod_contourCount, fAnimate);
            }
            if(sub)
            {
                sub->m_contourWidth = style.mod_contourWidth;
                sub->m_contourGap = style.mod_contourGap;
                sub->m_contourCount = style.mod_contourCount;
                sub->m_contourColor = style.colors[0];
                sub->m_contourAlpha = style.alpha[0];
                if(fAnimate)
                    sub->m_fAnimated = true;
            }
#endif
        }
        else if(cmd == L"stripe")
        {
#ifdef _VSMOD // patch m056. parallel stripe fill
            /* \stripe(width[,gap[,angle[,count[,mode]]]]): parallel line fill.
             * width line thickness px (0 disables), gap spacing px, angle line
             * direction degrees (0 horizontal, 90 vertical), count centred
             * stripe count (0 = unlimited), mode 0 transparent gaps / 1
             * secondary-colour base. Bare \stripe is 4,4,45,0,1. */
            if(params.GetCount() == 0)
            {
                style.mod_stripeWidth = 4;
                style.mod_stripeGap = 4;
                style.mod_stripeAngle = 45;
                style.mod_stripeCount = 0;
                style.mod_stripeMode = 1;
            }
            else
            {
                double width = vsfm::WcsToD(params[0], NULL);
                double gap = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 4.0;
                double angle = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 45.0;
                double count = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 0.0;
                const double mode = params.GetCount() > 4 ? vsfm::WcsToD(params[4], NULL) : 1.0;
                if(width < 0) width = 0;
                if(width > 128) width = 128;
                if(gap < 0) gap = 0;
                if(gap > 128) gap = 128;
                if(count < 0) count = 0;
                if(count > 256) count = 256;
                style.mod_stripeWidth = CalcAnimation(width, style.mod_stripeWidth, fAnimate);
                style.mod_stripeGap = CalcAnimation(gap, style.mod_stripeGap, fAnimate);
                style.mod_stripeAngle = CalcAnimation(angle, style.mod_stripeAngle, fAnimate);
                style.mod_stripeCount = CalcAnimation(count, style.mod_stripeCount, fAnimate);
                style.mod_stripeMode = mode != 0 ? 1 : 0;
            }
            if(sub)
            {
                sub->m_stripeWidth = style.mod_stripeWidth;
                sub->m_stripeGap = style.mod_stripeGap;
                sub->m_stripeAngle = style.mod_stripeAngle;
                sub->m_stripeCount = style.mod_stripeCount;
                sub->m_stripeMode = style.mod_stripeMode;
                sub->m_stripeColor = style.colors[1];
                sub->m_stripeAlpha = style.alpha[1];
                if(fAnimate)
                    sub->m_fAnimated = true;
            }
#endif
        }
        else if(cmd == L"halftone")
        {
#ifdef _VSMOD // patch m050. print halftone
            /* \halftone(size[,angle[,shape[,density[,seed]]]]): rotated dot-grid
             * screening. size cell pitch px (0 disables); angle grid rotation;
             * shape 0 circle / 1 square / 2 diamond / 3 line; density area scale
             * percent; seed per-cell jitter noise. */
            if(params.GetCount() == 0)
            {
                style.mod_halftoneSize = 6;
                style.mod_halftoneAngle = 45;
                style.mod_halftoneShape = 0;
                style.mod_halftoneDensity = 100;
                style.mod_halftoneSeed = 0;
            }
            else
            {
                const double sz = vsfm::WcsToD(params[0], NULL);
                style.mod_halftoneSize = sz < 0 ? 0 : sz;
                if(params.GetCount() > 1) style.mod_halftoneAngle = vsfm::WcsToD(params[1], NULL);
                if(params.GetCount() > 2) style.mod_halftoneShape = vsfm::WcsToD(params[2], NULL);
                if(params.GetCount() > 3) style.mod_halftoneDensity = CalcAnimation(vsfm::WcsToD(params[3], NULL), style.mod_halftoneDensity, fAnimate);
                if(params.GetCount() > 4) style.mod_halftoneSeed = vsfm::WcsToD(params[4], NULL);
                if(style.mod_halftoneShape < 0) style.mod_halftoneShape = 0;
                if(style.mod_halftoneShape > 3) style.mod_halftoneShape = 3;
            }
            if(sub)
            {
                sub->m_halftoneSize = style.mod_halftoneSize;
                sub->m_halftoneAngle = style.mod_halftoneAngle;
                sub->m_halftoneShape = style.mod_halftoneShape;
                sub->m_halftoneDensity = style.mod_halftoneDensity;
                sub->m_halftoneSeed = style.mod_halftoneSeed;
            }
#endif
        }
        else if(cmd == L"led")
        {
#ifdef _VSMOD // patch m055. LED matrix
            /* \led(cols,rows[,size[,shape[,glow]]]): reconstruct the event as
             * a lamp-bead matrix. cols/rows are the horizontal/vertical bead
             * counts across the event ink box; size is bead diameter in output
             * pixels (0/omitted = auto from cell pitch); shape 0 round / 1
             * square; glow is halo radius px (-1/omitted = auto, 0 off).
             * \led0 disables. Numeric parameters are \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_ledCols = 32;
                style.mod_ledRows = 16;
                style.mod_ledSize = 0;
                style.mod_ledShape = 0;
                style.mod_ledGlow = -1;
                style.mod_ledEdge = 0;
            }
            else
            {
                const double nc = vsfm::WcsToD(params[0], NULL);
                const double nr = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 16.0;
                const double ns = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.0;
                const double nh = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 0.0;
                const double ng = params.GetCount() > 4 ? vsfm::WcsToD(params[4], NULL) : -1.0;
                const double ne = params.GetCount() > 5 ? vsfm::WcsToD(params[5], NULL) : 0.0;
                style.mod_ledCols = CalcAnimation(nc, style.mod_ledCols, fAnimate);
                style.mod_ledRows = CalcAnimation(nr, style.mod_ledRows, fAnimate);
                style.mod_ledSize = CalcAnimation(ns, style.mod_ledSize, fAnimate);
                style.mod_ledShape = nh;
                style.mod_ledGlow = CalcAnimation(ng, style.mod_ledGlow, fAnimate);
                style.mod_ledEdge = CalcAnimation(ne < 0 ? 0 : ne > 16 ? 16 : ne, style.mod_ledEdge, fAnimate);
                if(style.mod_ledCols <= 0 || style.mod_ledRows <= 0)
                {
                    style.mod_ledCols = 0;
                    style.mod_ledRows = 0;
                }
                if(style.mod_ledShape < 0) style.mod_ledShape = 0;
                if(style.mod_ledShape > 1) style.mod_ledShape = 1;
            }
            if(sub)
            {
                sub->m_ledCols = style.mod_ledCols;
                sub->m_ledRows = style.mod_ledRows;
                sub->m_ledSize = style.mod_ledSize;
                sub->m_ledShape = style.mod_ledShape;
                sub->m_ledGlow = style.mod_ledGlow;
                sub->m_ledEdge = style.mod_ledEdge;
                if(fAnimate)
                    sub->m_fAnimated = true;
            }
#endif
        }
        else if(cmd == L"pixel")
        {
#ifdef _VSMOD // patch m058. pixel-block reconstruction
            /* \pixel(size[,shape[,gap[,cols[,rows[,threshold]]]]]): replace the
             * event with flat mosaic blocks. size is block edge/diameter px
             * (0 disables); shape 0 round / 1 square (default square); gap is
             * minimum clear spacing px; cols/rows are lattice counts across the
             * event ink box (0 = automatic from size+gap); threshold is the
             * minimum cell ink coverage percent that lights a block. Bare
             * \pixel is 4,1,1,0,0,20. Numeric parameters are \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_pixelSize = 4;
                style.mod_pixelShape = 1;
                style.mod_pixelGap = 1;
                style.mod_pixelCols = 0;
                style.mod_pixelRows = 0;
                style.mod_pixelThreshold = 20;
            }
            else
            {
                double ns = vsfm::WcsToD(params[0], NULL);
                const double nh = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 1.0;
                double ng = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 1.0;
                double nc = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 0.0;
                double nr = params.GetCount() > 4 ? vsfm::WcsToD(params[4], NULL) : 0.0;
                double nt = params.GetCount() > 5 ? vsfm::WcsToD(params[5], NULL) : 20.0;
                if(ns < 0) ns = 0;
                if(ns > 128) ns = 128;
                if(ng < 0) ng = 0;
                if(ng > 128) ng = 128;
                if(nc < 0) nc = 0;
                if(nc > 256) nc = 256;
                if(nr < 0) nr = 0;
                if(nr > 256) nr = 256;
                if(nt < 0) nt = 0;
                if(nt > 100) nt = 100;
                style.mod_pixelSize = CalcAnimation(ns, style.mod_pixelSize, fAnimate);
                style.mod_pixelShape = nh;
                style.mod_pixelGap = CalcAnimation(ng, style.mod_pixelGap, fAnimate);
                style.mod_pixelCols = CalcAnimation(nc, style.mod_pixelCols, fAnimate);
                style.mod_pixelRows = CalcAnimation(nr, style.mod_pixelRows, fAnimate);
                style.mod_pixelThreshold = CalcAnimation(nt, style.mod_pixelThreshold, fAnimate);
                if(style.mod_pixelShape < 0) style.mod_pixelShape = 0;
                if(style.mod_pixelShape > 1) style.mod_pixelShape = 1;
            }
            if(sub)
            {
                sub->m_pixelSize = style.mod_pixelSize;
                sub->m_pixelShape = style.mod_pixelShape;
                sub->m_pixelGap = style.mod_pixelGap;
                sub->m_pixelCols = style.mod_pixelCols;
                sub->m_pixelRows = style.mod_pixelRows;
                sub->m_pixelThreshold = style.mod_pixelThreshold;
                if(fAnimate)
                    sub->m_fAnimated = true;
            }
#endif
        }
        else if(cmd == L"fill")
        {
#ifdef _VSMOD // patch m046. directional fill
            /* \fill([prog[,dir[,mode[,speed[,feather]]]]]): directional fill.
             * prog percent filled; dir 0 L->R / 1 R->L / 2 T->B / 3 B->T;
             * mode 0 colour sweep toward the secondary colour, mode 1 reveal;
             * speed percent per second auto-advance (0 = static, use \t on
             * prog instead); feather soft edge in output pixels. Bare \fill
             * is prog 0 + speed 25 sweep (auto karaoke-like fill). \fill(0)
             * disables (sweep mode, nothing filled). */
            if(params.GetCount() == 0)
            {
                style.mod_fillProg = 0;
                style.mod_fillDir = 0;
                style.mod_fillMode = 0;
                style.mod_fillSpeed = 25;
                style.mod_fillFeather = 0;
            }
            else
            {
                const double prog = vsfm::WcsToD(params[0], NULL);
                const double dir = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double mode = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.0;
                const double speed = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 0.0;
                const double feather = params.GetCount() > 4 ? vsfm::WcsToD(params[4], NULL) : 0.0;
                style.mod_fillProg = CalcAnimation(prog, style.mod_fillProg, fAnimate);
                style.mod_fillDir = dir < 0 ? 0 : dir > 3 ? 3 : dir;
                style.mod_fillMode = mode != 0 ? 1 : 0;
                style.mod_fillSpeed = CalcAnimation(speed, style.mod_fillSpeed, fAnimate);
                style.mod_fillFeather = CalcAnimation(feather, style.mod_fillFeather, fAnimate);
            }
            if(sub)
            {
                sub->m_fillProg = style.mod_fillProg;
                sub->m_fillDir = style.mod_fillDir;
                sub->m_fillMode = style.mod_fillMode;
                sub->m_fillSpeed = style.mod_fillSpeed;
                sub->m_fillFeather = style.mod_fillFeather;
                sub->m_fillColor = style.colors[1];
            }
#endif
        }
        else if(cmd == L"dissolve")
        {
#ifdef _VSMOD // patch m038. dissolve
            /* \dissolve(amount[,seed[,size]]): blocks vanish in noise order,
             * amount percent gone (bare = 50, 0 = intact), size block edge in
             * output pixels (default 4). \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_dissolveAmount = 50;
                style.mod_dissolveSeed = 0;
                style.mod_dissolveSize = 4;
            }
            else
            {
                const double amount = vsfm::WcsToD(params[0], NULL);
                const double seed = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double size = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 4.0;
                double na = CalcAnimation(amount, style.mod_dissolveAmount, fAnimate);
                const double ns = CalcAnimation(seed, style.mod_dissolveSeed, fAnimate);
                const double nz = CalcAnimation(size, style.mod_dissolveSize, fAnimate);
                style.mod_dissolveAmount = na;
                style.mod_dissolveSeed = ns;
                style.mod_dissolveSize = nz < 1 ? 1 : nz > 64 ? 64 : nz;
            }
            if(sub)
            {
                sub->m_dissolveAmount = style.mod_dissolveAmount;
                sub->m_dissolveSeed = style.mod_dissolveSeed;
                sub->m_dissolveSize = style.mod_dissolveSize;
            }
#endif
        }
        else if(cmd == L"assemble")
        {
#ifdef _VSMOD // patch m038. assemble
            /* \assemble(amount[,seed[,size]]): grid shards scattered outward
             * by noise, amount max displacement in output pixels (bare = 60,
             * 0 = assembled). Animate amount down to zero for the gather.
             * size shard edge in output pixels (default 16). \t-animatable. */
            if(params.GetCount() == 0)
            {
                style.mod_assembleAmount = 60;
                style.mod_assembleSeed = 0;
                style.mod_assembleSize = 16;
            }
            else
            {
                const double amount = vsfm::WcsToD(params[0], NULL);
                const double seed = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 0.0;
                const double size = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 16.0;
                double na = CalcAnimation(amount, style.mod_assembleAmount, fAnimate);
                const double ns = CalcAnimation(seed, style.mod_assembleSeed, fAnimate);
                const double nz = CalcAnimation(size, style.mod_assembleSize, fAnimate);
                style.mod_assembleAmount = na > 512 ? 512 : na;
                style.mod_assembleSeed = ns;
                style.mod_assembleSize = nz < 2 ? 2 : nz > 128 ? 128 : nz;
            }
            if(sub)
            {
                sub->m_assembleAmount = style.mod_assembleAmount;
                sub->m_assembleSeed = style.mod_assembleSeed;
                sub->m_assembleSize = style.mod_assembleSize;
            }
#endif
        }
        else if(cmd == L"glitch")
        {
#ifdef _VSMOD // patch m034. glitch interference
            /* \glitch([intensity[,speed]]): horizontal slice displacement and
             * line dropout driven by time-quantised noise. intensity percent
             * (default 30, 0 disables), speed noise steps per second
             * (default 12, 0 = static). Event-level: last block wins. */
            if(params.GetCount() == 0)
            {
                style.mod_glitchIntensity = 30;
                style.mod_glitchSpeed = 12;
                if(sub)
                {
                    sub->m_glitchIntensity = 30;
                    sub->m_glitchSpeed = 12;
                }
            }
            else if(params.GetCount() > 0)
            {
                const double intensity = vsfm::WcsToD(params[0], NULL);
                const double speed = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 12.0;
                double ni = CalcAnimation(intensity, style.mod_glitchIntensity, fAnimate);
                const double ns = CalcAnimation(speed, style.mod_glitchSpeed, fAnimate);
                ni = !(ni > 0) ? 0 : ni > 100 ? 100 : ni;
                style.mod_glitchIntensity = ni;
                style.mod_glitchSpeed = ns > 1000 ? 1000 : ns < 0 ? 0 : ns;
                if(sub)
                {
                    sub->m_glitchIntensity = style.mod_glitchIntensity;
                    sub->m_glitchSpeed = style.mod_glitchSpeed;
                }
            }
            else
            {
                style.mod_glitchIntensity = org.mod_glitchIntensity;
                style.mod_glitchSpeed = org.mod_glitchSpeed;
                if(sub)
                {
                    sub->m_glitchIntensity = org.mod_glitchIntensity;
                    sub->m_glitchSpeed = org.mod_glitchSpeed;
                }
            }
#endif
        }
        else if(cmd == L"reflect")
        {
#ifdef _VSMOD // patch m032. reflection
            /* \reflect([strength[,gap[,fade]]]): mirror copy of the event below
             * its bounding box. strength is the opacity percent at the mirror
             * line (default 40, 0 disables), gap the pixel distance between
             * the event bottom and the reflection start (default 2), fade the
             * length in pixels over which the reflection fades out
             * (default 0 = auto, the event height). Event-level. */
            if(params.GetCount() == 0)
            {
                /* bare tag: defaults, mirroring the \crt convention. */
                style.mod_reflectStrength = 40;
                style.mod_reflectGap = 2;
                style.mod_reflectFade = 0;
                if(sub)
                {
                    sub->m_reflectStrength = 40;
                    sub->m_reflectGap = 2;
                    sub->m_reflectFade = 0;
                }
            }
            else if(params.GetCount() > 0)
            {
                const double strength = vsfm::WcsToD(params[0], NULL);
                const double gap = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 2.0;
                const double fade = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.0;
                double ns = CalcAnimation(strength, style.mod_reflectStrength, fAnimate);
                const double ng = CalcAnimation(gap, style.mod_reflectGap, fAnimate);
                const double nf = CalcAnimation(fade, style.mod_reflectFade, fAnimate);
                ns = !(ns > 0) ? 0 : ns > 100 ? 100 : ns;
                style.mod_reflectStrength = ns;
                style.mod_reflectGap = ng > 4096 ? 4096 : ng < 0 ? 0 : ng;
                style.mod_reflectFade = nf > 16384 ? 16384 : nf < 0 ? 0 : nf;
                if(sub)
                {
                    sub->m_reflectStrength = style.mod_reflectStrength;
                    sub->m_reflectGap = style.mod_reflectGap;
                    sub->m_reflectFade = style.mod_reflectFade;
                }
            }
            else
            {
                style.mod_reflectStrength = org.mod_reflectStrength;
                style.mod_reflectGap = org.mod_reflectGap;
                style.mod_reflectFade = org.mod_reflectFade;
                if(sub)
                {
                    sub->m_reflectStrength = org.mod_reflectStrength;
                    sub->m_reflectGap = org.mod_reflectGap;
                    sub->m_reflectFade = org.mod_reflectFade;
                }
            }
#endif
        }
        else if(cmd == L"echo")
        {
            if(params.GetCount() > 0)
            {
                const double count = vsfm::WcsToD(params[0], NULL);
                const double dx = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 2.0;
                const double dy = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.0;
                const double falloff = params.GetCount() > 3 ? vsfm::WcsToD(params[3], NULL) : 0.5;
                double nc = CalcAnimation(count, style.mod_echoCount, fAnimate);
                const double ndx = CalcAnimation(dx, style.mod_echoDx, fAnimate);
                const double ndy = CalcAnimation(dy, style.mod_echoDy, fAnimate);
                const double nf = CalcAnimation(falloff, style.mod_echoFalloff, fAnimate);
                nc = !(nc > 0) ? 0 : nc > 32 ? 32 : nc;
                style.mod_echoCount = nc;
                style.mod_echoDx = ndx > 4096 ? 4096 : ndx < -4096 ? -4096 : ndx;
                style.mod_echoDy = ndy > 4096 ? 4096 : ndy < -4096 ? -4096 : ndy;
                style.mod_echoFalloff = !(nf > 0) ? 0.0 : nf > 1 ? 1 : nf;
                if(sub)
                {
                    sub->m_echoCount = (int)(nc + 0.5);
                    sub->m_echoDx = style.mod_echoDx;
                    sub->m_echoDy = style.mod_echoDy;
                    sub->m_echoFalloff = style.mod_echoFalloff;
                }
            }
            else
            {
                style.mod_echoCount = org.mod_echoCount;
                style.mod_echoDx = org.mod_echoDx;
                style.mod_echoDy = org.mod_echoDy;
                style.mod_echoFalloff = org.mod_echoFalloff;
                if(sub)
                {
                    sub->m_echoCount = (int)(org.mod_echoCount + 0.5);
                    sub->m_echoDx = org.mod_echoDx;
                    sub->m_echoDy = org.mod_echoDy;
                    sub->m_echoFalloff = org.mod_echoFalloff;
                }
            }
        }
#endif
#ifdef _VSMOD // patch m019. extrude
        /* \extrude(depth[,angle[,color[,fade]]]): 3D extrusion -- depth
         * output pixels of copies at 1px steps along angle (degrees, screen
         * coords: 0 = right, 90 = down). color overrides the extrusion
         * colour (&HBBGGRR ASS hex, default shadow colour); fade is the
         * brightness percent at the far end (default 100 = uniform) so the
         * extrusion shades darker with depth. \extrude0 disables. */
        else if(cmd == L"extrude")
        {
            if(params.GetCount() > 0)
            {
                const double depth = vsfm::WcsToD(params[0], NULL);
                const double angle = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 45.0;
                double nd = CalcAnimation(depth, style.mod_extrudeDepth, fAnimate);
                const double na = CalcAnimation(angle, style.mod_extrudeAngle, fAnimate);
                style.mod_extrudeDepth = !(nd > 0) ? 0 : nd > 256 ? 256 : nd;
                style.mod_extrudeAngle = na;
                /* omitted optional params revert to defaults (bevel/mblur
                 * convention): no colour override, uniform brightness. */
                if(params.GetCount() > 2)
                {
                    const DWORD xc = vsfm::WcsToL(params[2].Trim(L"&H"), NULL, 16);
                    style.mod_extrudeColor = (double)(xc & 0xffffff);
                }
                else
                    style.mod_extrudeColor = -1;
                if(params.GetCount() > 3)
                {
                    const double fade = vsfm::WcsToD(params[3], NULL);
                    style.mod_extrudeFade = fade < 0 ? 0 : fade > 100 ? 100 : fade;
                }
                else
                    style.mod_extrudeFade = 100;
            }
            else
            {
                style.mod_extrudeDepth = org.mod_extrudeDepth;
                style.mod_extrudeAngle = org.mod_extrudeAngle;
                style.mod_extrudeColor = org.mod_extrudeColor;
                style.mod_extrudeFade = org.mod_extrudeFade;
            }
        }
#endif
#ifdef _VSMOD // patch m018. wave text
        /* \wave(amp,freq[,phase]): sine-wave baseline. amp in output pixels
         * (sign picks the initial direction), freq the wavelength in output
         * pixels, phase in degrees. \wave0 disables. */
        else if(cmd == L"wave")
        {
            if(params.GetCount() > 0)
            {
                const double amp = vsfm::WcsToD(params[0], NULL);
                const double freq = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 200.0;
                const double phase = params.GetCount() > 2 ? vsfm::WcsToD(params[2], NULL) : 0.0;
                double na = CalcAnimation(amp, style.mod_waveAmp, fAnimate);
                const double nf = CalcAnimation(freq, style.mod_waveFreq, fAnimate);
                const double np = CalcAnimation(phase, style.mod_wavePhase, fAnimate);
                if(!(na > 0) && !(na < 0)) na = 0;
                else if(na > 1024) na = 1024;
                else if(na < -1024) na = -1024;
                style.mod_waveAmp = na;
                style.mod_waveFreq = !(nf > 1) ? 1 : nf > 65536 ? 65536 : nf;
                style.mod_wavePhase = np;
            }
            else
            {
                style.mod_waveAmp = org.mod_waveAmp;
                style.mod_waveFreq = org.mod_waveFreq;
                style.mod_wavePhase = org.mod_wavePhase;
            }
        }
#endif
        else if(cmd == L"ishad")
        {
#ifdef _VSMOD // patch m049. inner shadow
            /* \ishad(depth[,angle[,dist[,soft]]]): depth 0-100 darkness percent,
             * angle shadow direction degrees (default 135 = down-right),
             * dist probe distance px, soft edge blur px. \ishad(0) disables. */
            if(params.GetCount() > 0)
            {
                const double depth = vsfm::WcsToD(params[0], NULL);
                style.mod_ishadDepth = CalcAnimation(depth < 0 ? 0 : depth > 100 ? 100 : depth, style.mod_ishadDepth, fAnimate);
                if(params.GetCount() > 1) style.mod_ishadAngle = vsfm::WcsToD(params[1], NULL);
                if(params.GetCount() > 2) style.mod_ishadDist = vsfm::WcsToD(params[2], NULL);
                if(params.GetCount() > 3) style.mod_ishadSoft = vsfm::WcsToD(params[3], NULL);
            }
            else
            {
                style.mod_ishadDepth = org.mod_ishadDepth;
                style.mod_ishadAngle = org.mod_ishadAngle;
                style.mod_ishadDist = org.mod_ishadDist;
                style.mod_ishadSoft = org.mod_ishadSoft;
            }
#endif
        }
        else if(cmd == L"bevel")
        {
            if(params.GetCount() > 0)
            {
                const double size = vsfm::WcsToD(params[0], NULL);
                const double strength = params.GetCount() > 1 ? vsfm::WcsToD(params[1], NULL) : 1.0;
                const double nz = CalcAnimation(size, style.mod_bevelSize, fAnimate);
                const double ns = CalcAnimation(strength, style.mod_bevelStrength, fAnimate);
                style.mod_bevelSize = !(nz > 0) ? 0 : nz > 256 ? 256 : nz;
                style.mod_bevelStrength = !(ns > 0) ? 0 : ns > 64 ? 64 : ns;
                /* patch m049. optional lighting angle + highlight/shadow tints */
                if(params.GetCount() > 2)
                    style.mod_bevelAngle = vsfm::WcsToD(params[2], NULL);
                if(params.GetCount() > 3 && params[3].GetLength() > 0)
                    style.mod_bevelHiCol = (double)(long)vsfm::WcsToL(params[3], NULL, 16);
                if(params.GetCount() > 4 && params[4].GetLength() > 0)
                    style.mod_bevelShCol = (double)(long)vsfm::WcsToL(params[4], NULL, 16);
            }
            else
            {
                style.mod_bevelSize = org.mod_bevelSize;
                style.mod_bevelStrength = org.mod_bevelStrength;
                style.mod_bevelAngle = org.mod_bevelAngle;
                style.mod_bevelHiCol = org.mod_bevelHiCol;
                style.mod_bevelShCol = org.mod_bevelShCol;
            }
        }
        else if(cmd == L"clipf")
        {
            if(params.GetCount() > 0)
            {
                const double feather = vsfm::WcsToD(params[0], NULL);
                const double nf = CalcAnimation(feather, sub->m_clipFeather, fAnimate);
                sub->m_clipFeather = !(nf > 0) ? 0 : nf > 1024 ? 1024 : nf;
            }
        }
#endif
#ifdef _VSMOD // patch m011. jitter
        else if(cmd == L"jitter") // {\jitter(left,right,up,down,period,[seed])}
        {
            if((params.GetCount() >= 4))
            {
                int left = (int)abs(vsfm::WcsToL(params[0], NULL, 10)) * 8;
                int right = (int)abs(vsfm::WcsToL(params[1], NULL, 10)) * 8;
                int up = (int)abs(vsfm::WcsToL(params[2], NULL, 10)) * 8;
                int down = (int)abs(vsfm::WcsToL(params[3], NULL, 10)) * 8;
                style.mod_jitter.offset.top = CalcAnimation(up, style.mod_jitter.offset.top, fAnimate);
                style.mod_jitter.offset.bottom = CalcAnimation(down, style.mod_jitter.offset.bottom, fAnimate);
                style.mod_jitter.offset.left = CalcAnimation(left, style.mod_jitter.offset.left, fAnimate);
                style.mod_jitter.offset.right = CalcAnimation(right, style.mod_jitter.offset.right, fAnimate);
                style.mod_jitter.enabled = true;

                if(params.GetCount() >= 5)
                {
                    int period = vsfm::WcsToL(params[4], NULL, 10) * 10000;
                    style.mod_jitter.period = CalcAnimation(period, style.mod_jitter.period, fAnimate);
                    if(params.GetCount() >= 6)
                    {
                        style.mod_jitter.seed = vsfm::WcsToL(params[5], NULL, 10);
                    }
                }
            }
        }
#endif
        else if(cmd == L"flip")
        {
#ifdef _VSMOD // patch m044. per-char flip animation
            /* \flip([dur[,stagger[,dir]]]): characters rotate in one at a time.
             * dur/stagger centiseconds; dir 0 left, 1 right, 2 up, 3 down.
             * \flip(0) or a bare reset disables. */
            if(params.GetCount() == 0)
            {
                m_flipOn = 1;
                m_flipDur = 30; m_flipStagger = 15; m_flipDir = 0;
                sub->m_fAnimated = true;
            }
            else
            {
                const int dur = (int)vsfm::WcsToD(params[0], NULL);
                m_flipDur = dur;
                if(params.GetCount() > 1) m_flipStagger = (int)vsfm::WcsToD(params[1], NULL);
                if(params.GetCount() > 2) m_flipDir = (int)vsfm::WcsToD(params[2], NULL);
                if(m_flipStagger < 0) m_flipStagger = 0;
                if(m_flipDir < 0) m_flipDir = 0;
                if(m_flipDir > 3) m_flipDir = 3;
                m_flipOn = dur > 0 ? 1 : 0;
            }
            if(m_flipOn)
                sub->m_fAnimated = true; /* per-frame reparse: angle mutation guards require fresh words */
#endif
        }
        else if(cmd == L"cfade")
        {
#ifdef _VSMOD // patch m044. per-char fade animation
            /* \cfade([dur[,stagger[,mode[,dir]]]]): characters fade in (mode 0)
             * or out (mode 1) one at a time, sweeping left-to-right (dir 0)
             * or right-to-left (dir 1). dur/stagger centiseconds. */
            if(params.GetCount() == 0)
            {
                m_cfadeOn = 1;
                m_cfadeDur = 25; m_cfadeStagger = 12; m_cfadeMode = 0; m_cfadeDir = 0;
                sub->m_fAnimated = true;
            }
            else
            {
                const int dur = (int)vsfm::WcsToD(params[0], NULL);
                m_cfadeDur = dur;
                if(params.GetCount() > 1) m_cfadeStagger = (int)vsfm::WcsToD(params[1], NULL);
                if(params.GetCount() > 2) m_cfadeMode = (int)vsfm::WcsToD(params[2], NULL);
                if(params.GetCount() > 3) m_cfadeDir = (int)vsfm::WcsToD(params[3], NULL);
                if(m_cfadeStagger < 0) m_cfadeStagger = 0;
                m_cfadeMode = m_cfadeMode ? 1 : 0;
                m_cfadeDir = m_cfadeDir ? 1 : 0;
                m_cfadeOn = dur > 0 ? 1 : 0;
            }
            if(m_cfadeOn)
                sub->m_fAnimated = true;
#endif
        }
        else if(cmd == L"kk")
        {
#ifdef _VSMOD // patch m029. typewriter text
            /* \kk(charcount[,d1[,d2...]]): typewriter reveal. Character i
             * pops in once the cumulative centisecond delays up to position
             * i+1 have elapsed; empty or missing delays default to 100cs and
             * characters beyond charcount appear together with the last
             * controlled one. The raw parameter text is reparsed here because
             * the generic tokenizer drops empty slots, while an empty slot in
             * this tag means the default delay at that position. */
            int count = 0;
            for(int di = 0; di < 64; di++)
                m_kkDelays[di] = 100;
            if(!rawParams.IsEmpty())
            {
                CStringW rest = rawParams;
                for(int slot = 0; slot < 65; slot++)
                {
                    const int comma = rest.Find(',');
                    CStringW tok = comma >= 0 ? rest.Left(comma) : rest;
                    tok.Trim();
                    if(slot == 0)
                    {
                        if(!tok.IsEmpty()) count = vsfm::WcsToL(tok, NULL, 10);
                    }
                    else if(!tok.IsEmpty())
                    {
                        int dv = vsfm::WcsToL(tok, NULL, 10);
                        if(dv < 0) dv = 0;
                        m_kkDelays[slot - 1] = dv;
                    }
                    if(comma < 0) break;
                    rest = comma + 1 < rest.GetLength() ? rest.Mid(comma + 1) : CStringW();
                }
            }
            if(count < 0) count = 0;
            if(count > 64) count = 64;
            m_kkCount = count;
            if(count == 0)
                m_kkIndex = 0;
#endif
        }
        else if(cmd == L"kt")
        {
            m_kstart = !p.IsEmpty()
                       ? vsfm::WcsToL(p, NULL, 10) * 10
                       : 0;
            m_kend = m_kstart;
        }
        else if(cmd == L"kf" || cmd == L"K")
        {
            m_ktype = 1;
            m_kstart = m_kend;
            m_kend += !p.IsEmpty()
                      ? vsfm::WcsToL(p, NULL, 10) * 10
                      : 1000;
        }
        else if(cmd == L"ko")
        {
            m_ktype = 2;
            m_kstart = m_kend;
            m_kend += !p.IsEmpty()
                      ? vsfm::WcsToL(p, NULL, 10) * 10
                      : 1000;
        }
        else if(cmd == L"k")
        {
            m_ktype = 0;
            m_kstart = m_kend;
            m_kend += !p.IsEmpty()
                      ? vsfm::WcsToL(p, NULL, 10) * 10
                      : 1000;
        }
#ifdef _VSMOD // patch m005. add some move types
        else if(cmd == L"mover") // {\mover(x1,x2,x2,y2,alp1,alp2,r1,r2,t1,t2)}
        {
            if((params.GetCount() == 8 || params.GetCount() == 10) && !sub->m_effects[EF_MOVE])
            {
                if(Effect* e = new Effect)
                {
                    e->param[0] = 1; // Radial move
                    e->param[1] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8); // x1
                    e->param[2] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8); // y1
                    e->param[3] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL) * 8); // x2
                    e->param[4] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL) * 8); // y2
                    e->param[5] = (int)(vsfm::WcsToD(params[4], NULL) * 10000); // alp1
                    e->param[6] = (int)(vsfm::WcsToD(params[5], NULL) * 10000); // alp2
                    e->param[7] = (int)(sub->m_scalex * vsfm::WcsToD(params[6], NULL) * 8); // r1
                    e->param[8] = (int)(sub->m_scaley * vsfm::WcsToD(params[7], NULL) * 8); // r2

                    e->t[0] = e->t[1] = -1;

                    if(params.GetCount() == 10)
                    {
                        for(int i = 0; i < 2; i++)
                            e->t[i] = vsfm::WcsToL(params[8+i], NULL, 10);
                    }
                    sub->m_effects[EF_MOVE] = e;
                }
            }
        }
        else if(cmd == L"moves3") // {\moves3(x1,x2,x2,y2,x3,y3[,t1,t2])}
        {
            if((params.GetCount() == 6 || params.GetCount() == 8) && !sub->m_effects[EF_MOVE])
            {
                if(Effect* e = new Effect)
                {
                    e->param[0] = 2; // square spline
                    e->param[1] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8); // x1
                    e->param[2] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8); // y1
                    e->param[3] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL) * 8); // x2
                    e->param[4] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL) * 8); // y2
                    e->param[5] = (int)(sub->m_scalex * vsfm::WcsToD(params[4], NULL) * 8); // x3
                    e->param[6] = (int)(sub->m_scaley * vsfm::WcsToD(params[5], NULL) * 8); // y3
                    e->t[0] = e->t[1] = -1;

                    if(params.GetCount() == 8)
                    {
                        for(int i = 0; i < 2; i++)
                            e->t[i] = vsfm::WcsToL(params[6+i], NULL, 10);
                    }
                    sub->m_effects[EF_MOVE] = e;
                }
            }
        }
        else if(cmd == L"moves4") // {\moves4(x1,x2,x2,y2,x3,y3,x4,y4[,t1,t2])}
        {
            if((params.GetCount() == 8 || params.GetCount() == 10) && !sub->m_effects[EF_MOVE])
            {
                if(Effect* e = new Effect)
                {
                    e->param[0] = 3; // cubic spline
                    e->param[1] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8); // x1
                    e->param[2] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8); // y1
                    e->param[3] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL) * 8); // x2
                    e->param[4] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL) * 8); // y2
                    e->param[5] = (int)(sub->m_scalex * vsfm::WcsToD(params[4], NULL) * 8); // x3
                    e->param[6] = (int)(sub->m_scaley * vsfm::WcsToD(params[5], NULL) * 8); // y3
                    e->param[7] = (int)(sub->m_scalex * vsfm::WcsToD(params[6], NULL) * 8); // x4
                    e->param[8] = (int)(sub->m_scaley * vsfm::WcsToD(params[7], NULL) * 8); // y4
                    e->t[0] = e->t[1] = -1;

                    if(params.GetCount() == 10)
                    {
                        for(int i = 0; i < 2; i++)
                            e->t[i] = vsfm::WcsToL(params[8+i], NULL, 10);
                    }
                    sub->m_effects[EF_MOVE] = e;
                }
            }
        }
#endif
#ifdef _VSMOD // patch m006. moveable vector clip
        else if(cmd == L"movevc")
        {
            if((params.GetCount() == 2 || params.GetCount() == 4 || params.GetCount() == 6) && !sub->m_effects[EF_VECTCLP])
            {
                if(Effect* e = new Effect)
                {
                    e->param[0] = e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL));
                    e->param[1] = e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL));
                    e->t[0] = e->t[1] = -1;

                    if(params.GetCount() >= 4)
                    {
                        e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL));
                        e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL));
                    }
                    if(params.GetCount() == 6)
                    {
                        e->t[0] = (int)(sub->m_scalex * vsfm::WcsToD(params[4], NULL));
                        e->t[1] = (int)(sub->m_scaley * vsfm::WcsToD(params[5], NULL));
                    }
                    sub->m_effects[EF_VECTCLP] = e;
                }
            }
        }
#endif
        else if(cmd == L"move") // {\move(x1=param[0], y1=param[1], x2=param[2], y2=param[3][, t1=t[0], t2=t[1]])}
        {
            if((params.GetCount() == 4 || params.GetCount() == 6) && !sub->m_effects[EF_MOVE])
            {
                if(Effect* e = DNew Effect)
                {
#ifdef _VSMOD // patch m005. add some move types
                    e->param[0] = 0; // обычный мов
                    e->param[1] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[2] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);
                    e->param[3] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL) * 8);
                    e->param[4] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL) * 8);
#else
                    e->param[0] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[1] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);
                    e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL) * 8);
                    e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL) * 8);
#endif
                    e->t[0] = e->t[1] = -1;

                    if(params.GetCount() == 6)
                    {
                        for(ptrdiff_t i = 0; i < 2; i++)
                            e->t[i] = vsfm::WcsToL(params[4+i], NULL, 10);
                    }

                    sub->m_effects[EF_MOVE] = e;
                }
            }
        }
        else if(cmd == L"org") // {\org(x=param[0], y=param[1])}
        {
#ifdef _VSMOD // patch f003. moving \org for some karaoke effects. part 1
            if((params.GetCount() == 2 || params.GetCount() == 4 || params.GetCount() == 6) && !sub->m_effects[EF_ORG])
            {
                if(Effect* e = new Effect)
                {
                    e->param[0] = e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[1] = e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);
                    e->t[0] = e->t[1] = -1;

                    if(params.GetCount() >= 4)
                    {
                        e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[2], NULL) * 8);
                        e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[3], NULL) * 8);
                    }
                    if(params.GetCount() == 6)
                    {
                        e->t[0] = (int)(sub->m_scalex * vsfm::WcsToD(params[4], NULL) * 8);
                        e->t[1] = (int)(sub->m_scaley * vsfm::WcsToD(params[5], NULL) * 8);
                    }
                    sub->m_effects[EF_ORG] = e;
                }
            }
#else
            if(params.GetCount() == 2 && !sub->m_effects[EF_ORG])
            {
                if(Effect* e = DNew Effect)
                {
                    e->param[0] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[1] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);

                    sub->m_effects[EF_ORG] = e;
                }
            }
#endif
        }
        else if(cmd == L"pbo")
        {
            m_polygonBaselineOffset = vsfm::WcsToL(p, NULL, 10);
        }
        else if(cmd == L"pos")
        {
            if(params.GetCount() == 2 && !sub->m_effects[EF_MOVE])
            {
                if(Effect* e = DNew Effect)
                {
#ifdef _VSMOD // patch m005. add some move types
                    e->param[0] = 0; // usual move
                    e->param[1] = e->param[3] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[2] = e->param[4] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);
#else
                    e->param[0] = e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[1] = e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);
#endif
                    e->t[0] = e->t[1] = 0;

                    sub->m_effects[EF_MOVE] = e;
                }
            }
#ifdef _VSMOD // patch m002. Z-coord
            else if(params.GetCount() == 3 && !sub->m_effects[EF_MOVE])
            {
                if(Effect* e = DNew Effect)
                {
                    e->param[0] = e->param[2] = (int)(sub->m_scalex * vsfm::WcsToD(params[0], NULL) * 8);
                    e->param[1] = e->param[3] = (int)(sub->m_scaley * vsfm::WcsToD(params[1], NULL) * 8);
                    e->t[0] = e->t[1] = 0;

                    sub->m_effects[EF_MOVE] = e;
                    style.mod_z = vsfm::WcsToD(params[2], NULL) * 80;
                }
            }
#endif
        }
        else if(cmd == L"p")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            m_nPolygon = (n <= 0 ? 0 : n);
        }
        else if(cmd == L"q")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            sub->m_wrapStyle = !p.IsEmpty() && (0 <= n && n <= 3)
                               ? n
                               : m_defaultWrapStyle;
        }
#ifdef _VSMOD // patch m003. random text points
        else if(cmd == L"rnds")
        {
            double dst = vsfm::WcsToL(p, NULL, 16);
            double nx = CalcAnimation(dst, style.mod_rand.Seed, fAnimate);
            style.mod_rand.Seed = !p.IsEmpty() ? nx : org.mod_rand.Seed;
        }
        else if(cmd == L"rndx")
        {
            double dst = vsfm::WcsToD(p, NULL) * 8;
            double nx = CalcAnimation(dst, style.mod_rand.X, fAnimate);
            style.mod_rand.X = !p.IsEmpty() ? nx : org.mod_rand.X;
        }
        else if(cmd == L"rndy")
        {
            double dst = vsfm::WcsToD(p, NULL) * 8;
            double nx = CalcAnimation(dst, style.mod_rand.Y, fAnimate);
            style.mod_rand.Y = !p.IsEmpty() ? nx : org.mod_rand.Y;
        }
        else if(cmd == L"rndz")
        {
            double dst = vsfm::WcsToD(p, NULL) * 8;
            double nx = CalcAnimation(dst, style.mod_rand.Z, fAnimate);
            style.mod_rand.Z = !p.IsEmpty() ? nx : org.mod_rand.Z;
        }
        else if(cmd == L"rnd")
        {
            double dst = vsfm::WcsToD(p, NULL) * 8;
            style.mod_rand.X = !p.IsEmpty() ? CalcAnimation(dst, style.mod_rand.X, fAnimate) : org.mod_rand.X;
            style.mod_rand.Y = !p.IsEmpty() ? CalcAnimation(dst, style.mod_rand.Y, fAnimate) : org.mod_rand.Y;
            style.mod_rand.Z = !p.IsEmpty() ? CalcAnimation(dst, style.mod_rand.Z, fAnimate) : org.mod_rand.Z;
        }
#endif
        else if(cmd == L"r")
        {
            STSStyle* val;
#ifdef _VSMOD // patch m021. corner pin survives style reset
            /* \pin is a block-level geometric transform (like clip geometry),
             * not a glyph style -- resetting the text style mid-line must not
             * drop it, or mixed-style multi-line blocks (e.g. a CJK line plus
             * a differently styled translation line) cannot stay pinned. */
            const bool pinEn = style.mod_pinEnabled;
            double pinX[4], pinY[4];
            for(int pi = 0; pi < 4; pi++) { pinX[pi] = style.mod_pinX[pi]; pinY[pi] = style.mod_pinY[pi]; }
#endif
            style = (!p.IsEmpty() && m_styles.Lookup(CString(p), val) && val) ? *val : org;
#ifdef _VSMOD
            style.mod_pinEnabled = pinEn;
            for(int pi = 0; pi < 4; pi++) { style.mod_pinX[pi] = pinX[pi]; style.mod_pinY[pi] = pinY[pi]; }
#endif
        }
        else if(cmd == L"shad")
        {
            double dst = vsfm::WcsToD(p, NULL);
            double nx = CalcAnimation(dst, style.shadowDepthX, fAnimate);
            style.shadowDepthX = !p.IsEmpty()
                                 ? (nx < 0 ? 0 : nx)
                                     : org.shadowDepthX;
            double ny = CalcAnimation(dst, style.shadowDepthY, fAnimate);
            style.shadowDepthY = !p.IsEmpty()
                                 ? (ny < 0 ? 0 : ny)
                                     : org.shadowDepthY;
        }
        else if(cmd == L"s")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            style.fStrikeOut = !p.IsEmpty()
                               ? (n == 0 ? false : n == 1 ? true : org.fStrikeOut)
                                   : org.fStrikeOut;
        }
        else if(cmd == L"t") // \t([<t1>,<t2>,][<accel>,]<style modifiers>)
        {
            p.Empty();

            m_animStart = m_animEnd = 0;
            m_animAccel = 1;

            if(params.GetCount() == 1)
            {
                p = params[0];
            }
            else if(params.GetCount() == 2)
            {
                m_animAccel = vsfm::WcsToD(params[0], NULL);
                p = params[1];
            }
            else if(params.GetCount() == 3)
            {
                m_animStart = (int)vsfm::WcsToD(params[0], NULL);
                m_animEnd = (int)vsfm::WcsToD(params[1], NULL);
                p = params[2];
            }
            else if(params.GetCount() == 4)
            {
                m_animStart = vsfm::WcsToL(params[0], NULL, 10);
                m_animEnd = vsfm::WcsToL(params[1], NULL, 10);
                m_animAccel = vsfm::WcsToD(params[2], NULL);
                p = params[3];
            }

            ParseSSATag(sub, p, style, org, true);

            sub->m_fAnimated = true;
        }
        else if(cmd == L"u")
        {
            int n = vsfm::WcsToL(p, NULL, 10);
            style.fUnderline = !p.IsEmpty()
                               ? (n == 0 ? false : n == 1 ? true : org.fUnderline)
                                   : org.fUnderline;
        }
        else if(cmd == L"xbord")
        {
            double dst = vsfm::WcsToD(p, NULL);
            double nx = CalcAnimation(dst, style.outlineWidthX, fAnimate);
            style.outlineWidthX = !p.IsEmpty()
                                  ? (nx < 0 ? 0 : nx)
                                      : org.outlineWidthX;
        }
        else if(cmd == L"xshad")
        {
            double dst = vsfm::WcsToD(p, NULL);
            double nx = CalcAnimation(dst, style.shadowDepthX, fAnimate);
            style.shadowDepthX = !p.IsEmpty()
                                 ? nx
                                 : org.shadowDepthX;
        }
        else if(cmd == L"ybord")
        {
            double dst = vsfm::WcsToD(p, NULL);
            double ny = CalcAnimation(dst, style.outlineWidthY, fAnimate);
            style.outlineWidthY = !p.IsEmpty()
                                  ? (ny < 0 ? 0 : ny)
                                      : org.outlineWidthY;
        }
        else if(cmd == L"yshad")
        {
            double dst = vsfm::WcsToD(p, NULL);
            double ny = CalcAnimation(dst, style.shadowDepthY, fAnimate);
            style.shadowDepthY = !p.IsEmpty()
                                 ? ny
                                 : org.shadowDepthY;
        }
#ifdef _VSMOD // patch m002. Z-coord
        else if(cmd == L"z")
        {
            double dst = vsfm::WcsToD(p, NULL) * 80;
            double nx = CalcAnimation(dst, style.mod_z, fAnimate);
            style.mod_z = !p.IsEmpty() ? nx : org.mod_z;
        }
#endif
    }

//	return(nUnrecognizedTags < nTags);
    return(true); // there are ppl keeping coments inside {}, lets make them happy now
}

bool CRenderedTextSubtitle::ParseHtmlTag(CSubtitle* sub, CStringW str, STSStyle& style, STSStyle& org)
{
    if(str.Find(L"!--") == 0)
        return(true);

    bool fClosing = str[0] == '/';
    str.Trim(L" /");

    int i = str.Find(' ');
    if(i < 0) i = str.GetLength();

    CStringW tag = str.Left(i).MakeLower();
    str = str.Mid(i).Trim();

    CAtlArray<CStringW> attribs, params;
    while((i = str.Find('=')) > 0)
    {
        attribs.Add(str.Left(i).Trim().MakeLower());
        str = str.Mid(i + 1);
        for(i = 0; _istspace(str[i]); i++);
        str = str.Mid(i);
        if(str[0] == '\"')
        {
            str = str.Mid(1);
            i = str.Find('\"');
        }
        else i = str.Find(' ');
        if(i < 0) i = str.GetLength();
        params.Add(str.Left(i).Trim().MakeLower());
        str = str.Mid(i + 1);
    }

    if(tag == L"text")
        ;
    else if(tag == L"b" || tag == L"strong")
        style.fontWeight = !fClosing ? FW_BOLD : org.fontWeight;
    else if(tag == L"i" || tag == L"em")
        style.fItalic = !fClosing ? true : org.fItalic;
    else if(tag == L"u")
        style.fUnderline = !fClosing ? true : org.fUnderline;
    else if(tag == L"s" || tag == L"strike" || tag == L"del")
        style.fStrikeOut = !fClosing ? true : org.fStrikeOut;
    else if(tag == L"font")
    {
        if(!fClosing)
        {
            for(i = 0; i < attribs.GetCount(); i++)
            {
                if(params[i].IsEmpty()) continue;

                int nColor = -1;

                if(attribs[i] == L"face")
                {
                    style.fontName = params[i];
                }
                else if(attribs[i] == L"size")
                {
                    if(params[i][0] == '+')
                        style.fontSize += vsfm::WcsToL(params[i], NULL, 10);
                    else if(params[i][0] == '-')
                        style.fontSize -= vsfm::WcsToL(params[i], NULL, 10);
                    else
                        style.fontSize = vsfm::WcsToL(params[i], NULL, 10);
                }
                else if(attribs[i] == L"color")
                {
                    nColor = 0;
                }
                else if(attribs[i] == L"outline-color")
                {
                    nColor = 2;
                }
                else if(attribs[i] == L"outline-level")
                {
                    style.outlineWidthX = style.outlineWidthY = vsfm::WcsToL(params[i], NULL, 10);
                }
                else if(attribs[i] == L"shadow-color")
                {
                    nColor = 3;
                }
                else if(attribs[i] == L"shadow-level")
                {
                    style.shadowDepthX = style.shadowDepthY = vsfm::WcsToL(params[i], NULL, 10);
                }

                if(nColor >= 0 && nColor < 4)
                {
                    CString key = WToT(params[i]).TrimLeft('#');
                    DWORD val;
                    if(g_colors.Lookup(key, val))
                        style.colors[nColor] = val;
                    else if((style.colors[nColor] = _tcstol(key, NULL, 16)) == 0)
                        style.colors[nColor] = 0x00ffffff;  // default is white
                    style.colors[nColor] = ((style.colors[nColor] >> 16) & 0xff) | ((style.colors[nColor] & 0xff) << 16) | (style.colors[nColor] & 0x00ff00);
                }
            }
        }
        else
        {
            style.fontName = org.fontName;
            style.fontSize = org.fontSize;
            memcpy(style.colors, org.colors, sizeof(style.colors));
        }
    }
    else if(tag == L"k" && attribs.GetCount() == 1 && attribs[0] == L"t")
    {
        m_ktype = 1;
        m_kstart = m_kend;
        m_kend += vsfm::WcsToL(params[0], NULL, 10);
    }
    else
        return(false);

    return(true);
}

double CRenderedTextSubtitle::CalcAnimation(double dst, double src, bool fAnimate)
{
    int s = m_animStart ? m_animStart : 0;
    int e = m_animEnd ? m_animEnd : m_delay;

    if(fabs(dst - src) >= 0.0001 && fAnimate)
    {
        if(m_time < s) dst = src;
        else if(s <= m_time && m_time < e)
        {
            double t = vsfm::DetPow(1.0 * (m_time - s) / (e - s), m_animAccel);
            dst = (1 - t) * src + t * dst;
        }
//		else dst = dst;
    }

    return(dst);
}

CSubtitle* CRenderedTextSubtitle::GetSubtitle(int entry)
{
    CSubtitle* sub;
    if(m_subtitleCache.Lookup(entry, sub))
    {
        if(sub->m_fAnimated)
        {
            delete sub;
            sub = NULL;
        }
        else return(sub);
    }

    sub = DNew CSubtitle();
    if(!sub) return(NULL);

    CStringW str = GetStrW(entry, true);

    STSStyle stss, orgstss;
    if(m_doOverrideStyle && m_pStyleOverride != NULL)
    {
        // this RTS has been signaled to ignore embedded styles, use the built-in one
        stss = *m_pStyleOverride;
    }
    else
    {
        // find the appropriate embedded style
        GetStyle(entry, stss);
    }
    if(m_ePARCompensationType == EPCTUpscale)
    {
        if(stss.fontScaleX / stss.fontScaleY == 1.0 && m_dPARCompensation != 1.0)
        {
            if(m_dPARCompensation < 1.0)
                stss.fontScaleY /= m_dPARCompensation;
            else
                stss.fontScaleX *= m_dPARCompensation;
        }
    }
    else if(m_ePARCompensationType == EPCTDownscale)
    {
        if(stss.fontScaleX / stss.fontScaleY == 1.0 && m_dPARCompensation != 1.0)
        {
            if(m_dPARCompensation < 1.0)
                stss.fontScaleX *= m_dPARCompensation;
            else
                stss.fontScaleY /= m_dPARCompensation;
        }
    }
    else if(m_ePARCompensationType == EPCTAccurateSize)
    {
        if(stss.fontScaleX / stss.fontScaleY == 1.0 && m_dPARCompensation != 1.0)
        {
            stss.fontScaleX *= m_dPARCompensation;
        }
    }

    orgstss = stss;

    sub->m_clip.SetRect(0, 0, m_size.cx >> 3, m_size.cy >> 3);
    sub->m_scrAlignment = -stss.scrAlignment;
    sub->m_wrapStyle = m_defaultWrapStyle;
    sub->m_fAnimated = false;
    sub->m_relativeTo = stss.relativeTo;
    // this whole conditional is a work-around for what happens in STS.cpp:
    // in CSimpleTextSubtitle::Open, we have m_dstScreenSize = CSize(384, 288)
    // now, files containing embedded subtitles (and with styles) set m_dstScreenSize to a correct value
    // but where no style is given, those defaults are taken - 384, 288
    if(m_doOverrideStyle && m_pStyleOverride != NULL)
    {
        // so mind the default values, stated here to increase comprehension
        sub->m_scalex = (stss.relativeTo == 1 ? m_vidrect.Width() : m_size.cx) / (384 * 8);
        sub->m_scaley = (stss.relativeTo == 1 ? m_vidrect.Height() : m_size.cy) / (288 * 8);
    }
    else
    {
        sub->m_scalex = m_dstScreenSize.cx > 0 ? 1.0 * (stss.relativeTo == 1 ? m_vidrect.Width() : m_size.cx) / (m_dstScreenSize.cx * 8) : 1.0;
        sub->m_scaley = m_dstScreenSize.cy > 0 ? 1.0 * (stss.relativeTo == 1 ? m_vidrect.Height() : m_size.cy) / (m_dstScreenSize.cy * 8) : 1.0;
    }

    m_animStart = m_animEnd = 0;
    m_animAccel = 1;
    m_ktype = m_kstart = m_kend = 0;
    m_kkCount = m_kkIndex = 0;
    m_flipOn = m_flipIndex = 0;
    m_flipDur = 30; m_flipStagger = 15; m_flipDir = 0;
    m_cfadeOn = m_cfadeIndex = 0;
    m_cfadeDur = 25; m_cfadeStagger = 12; m_cfadeMode = 0; m_cfadeDir = 0;
    m_nPolygon = 0;
    m_polygonBaselineOffset = 0;
#ifdef _VSMOD // patch m004. gradient colors
    // allow init gradient without \$vc \$va
    for (int i = 0; i < 4; i++)
    {
        COLORREF revClr = revcolor(stss.colors[i]);

        for (int j = 0; j < 4; j++)
        {
            stss.mod_grad.alpha[i][j] = stss.alpha[i];
            stss.mod_grad.color[i][j] = revClr;
        }
    }
#endif
    ParseEffect(sub, GetAt(entry).effect);

    while(!str.IsEmpty())
    {
        bool fParsed = false;

        int i;

        if(str[0] == '{' && (i = str.Find(L'}')) > 0)
        {
            if(fParsed = ParseSSATag(sub, str.Mid(1, i - 1), stss, orgstss))
                str = str.Mid(i + 1);
        }
        else if(str[0] == '<' && (i = str.Find(L'>')) > 0)
        {
            if(fParsed = ParseHtmlTag(sub, str.Mid(1, i - 1), stss, orgstss))
                str = str.Mid(i + 1);
        }

        if(fParsed)
        {
            i = str.FindOneOf(L"{<");
            if(i < 0) i = str.GetLength();
            if(i == 0) continue;
        }
        else
        {
            i = str.Mid(1).FindOneOf(L"{<");
            if(i < 0) i = str.GetLength() - 1;
            i++;
        }

        STSStyle tmp;

        tmp = stss;

        tmp.fontSize = sub->m_scaley * tmp.fontSize * 64;
        tmp.fontSpacing = sub->m_scalex * tmp.fontSpacing * 64;
        tmp.outlineWidthX *= (m_fScaledBAS ? sub->m_scalex : 1) * 8;
        tmp.outlineWidthY *= (m_fScaledBAS ? sub->m_scaley : 1) * 8;
        tmp.shadowDepthX *= (m_fScaledBAS ? sub->m_scalex : 1) * 8;
        tmp.shadowDepthY *= (m_fScaledBAS ? sub->m_scaley : 1) * 8;
#ifdef _VSMOD // patch m012. glow
        tmp.mod_glowRadius *= 8;
        tmp.mod_iglowRadius *= 8;
#endif

        if(m_nPolygon)
        {
            ParsePolygon(sub, str.Left(i), tmp);
        }
        else
        {
            ParseString(sub, str.Left(i), tmp);
        }

        str = str.Mid(i);
    }

    // just a "work-around" solution... in most cases nobody will want to use \org together with moving but without rotating the subs
    if(sub->m_effects[EF_ORG] && (sub->m_effects[EF_MOVE] || sub->m_effects[EF_BANNER] || sub->m_effects[EF_SCROLL]))
        sub->m_fAnimated = true;

    sub->m_scrAlignment = abs(sub->m_scrAlignment);

    STSEntry stse = GetAt(entry);
    CRect marginRect = stse.marginRect;
    if(marginRect.left == 0) marginRect.left = orgstss.marginRect.left;
    if(marginRect.top == 0) marginRect.top = orgstss.marginRect.top;
    if(marginRect.right == 0) marginRect.right = orgstss.marginRect.right;
    if(marginRect.bottom == 0) marginRect.bottom = orgstss.marginRect.bottom;
    marginRect.left = (int)(sub->m_scalex * marginRect.left * 8);
    marginRect.top = (int)(sub->m_scaley * marginRect.top * 8);
    marginRect.right = (int)(sub->m_scalex * marginRect.right * 8);
    marginRect.bottom = (int)(sub->m_scaley * marginRect.bottom * 8);

    if(stss.relativeTo == 1)
    {
        marginRect.left += m_vidrect.left;
        marginRect.top += m_vidrect.top;
        marginRect.right += m_size.cx - m_vidrect.right;
        marginRect.bottom += m_size.cy - m_vidrect.bottom;
    }

    sub->CreateClippers(m_size);

    sub->MakeLines(m_size, marginRect);

    m_subtitleCache[entry] = sub;

    return(sub);
}

//

// Frame lookup and rendering (formerly ISubPicProvider)

POSITION CRenderedTextSubtitle::GetStartPosition(REFERENCE_TIME rt, double fps)
{
    int iSegment = -1;
    SearchSubs((int)(rt / 10000), fps, &iSegment, NULL);

    if(iSegment < 0) iSegment = 0;

    return(GetNext((POSITION)iSegment));
}

POSITION CRenderedTextSubtitle::GetNext(POSITION pos)
{
    int iSegment = (int)(intptr_t)pos;

    const STSSegment* stss;
    while((stss = GetSegment(iSegment)) && stss->subs.GetCount() == 0)
        iSegment++;

    return(stss ? (POSITION)(intptr_t)(iSegment + 1) : NULL);
}

REFERENCE_TIME CRenderedTextSubtitle::GetStart(POSITION pos, double fps)
{
    return(10000LL * TranslateSegmentStart((int)(intptr_t)pos - 1, fps));
}

REFERENCE_TIME CRenderedTextSubtitle::GetStop(POSITION pos, double fps)
{
    return(10000LL * TranslateSegmentEnd((int)(intptr_t)pos - 1, fps));
}

bool CRenderedTextSubtitle::IsAnimated(POSITION pos)
{
    return(true);
}

struct LSub
{
    int idx, layer, readorder;
};

/* Layer, then read order; stable, so equal keys keep the segment's order on
 * every platform (see CSimpleTextSubtitle::Sort). */
static bool LSubLess(const LSub& a, const LSub& b)
{
    if(a.layer != b.layer) return a.layer < b.layer;
    return a.readorder < b.readorder;
}

HRESULT CRenderedTextSubtitle::Render(SubPicDesc& spd, REFERENCE_TIME rt, double fps, RECT& bbox)
{
    CRect bbox2(0, 0, 0, 0);

#ifdef _VSMOD // patch m016. track matte
    /* Per-frame matte state, keyed by the matte events' layer. Matte events
     * render into a shared per-layer canvas; after each matte event the
     * coverage is re-extracted so events on the target layer (matte layer +
     * offset, always above, hence already processed in this bottom-to-top
     * pass) can consume it. */
    struct MatteLayerState
    {
        bool inverse = false;
        int targetOffset = 1;
        bool hasCoverage = false;
        std::vector<unsigned int>* pixels = NULL;
        std::vector<BYTE>* coverage = NULL;
    };
    std::map<int, MatteLayerState> matteLayers;
    /* Matte canvases are semantic per-frame state, but their backing storage
     * can be reused. Acquisition restarts from the first pool slot for every
     * Render() call; a slot is fully reset before a layer uses it. */
    m_matteScratchUsed = 0;
    bool usedEventScratch = false;
    bool usedGlowScratch = false;
#endif

    if(m_size != CSize(spd.w * 8, spd.h * 8) || m_vidrect != CRect(spd.vidrect.left * 8, spd.vidrect.top * 8, spd.vidrect.right * 8, spd.vidrect.bottom * 8))
        Init(CSize(spd.w, spd.h), spd.vidrect);

    int t = (int)(rt / 10000);

    int segment;
//    TRACE(_T("search started: %d"), t);
    const STSSegment* stss = SearchSubs(t, fps, &segment);
//    TRACE(_T("search complete: %d"), t);
    if(!stss)
    {
        ReleaseRenderingScratch();
        return S_FALSE;
    }

    // clear any cached subs that current position is not in its bounds
    {
        POSITION pos = m_subtitleCache.GetStartPosition();
        while(pos)
        {
            int key;
            CSubtitle* value;
            m_subtitleCache.GetNextAssoc(pos, key, value);

            STSEntry& stse = GetAt(key);
            if (stse.end <= (t) || stse.start > (t))
            {
                delete value;
                m_subtitleCache.RemoveKey(key);
                pos = m_subtitleCache.GetStartPosition();
            }
        }
    }

    m_sla.AdvanceToSegment(segment, stss->subs);

    CAtlArray<LSub> subs;

    for(ptrdiff_t i = 0, j = stss->subs.GetCount(); i < j; i++)
    {
        LSub ls;
        ls.idx = stss->subs[i];
        ls.layer = GetAt(stss->subs[i]).layer;
        ls.readorder = GetAt(stss->subs[i]).readorder;
        subs.Add(ls);
    }

    std::stable_sort(subs.GetData(), subs.GetData() + subs.GetCount(), LSubLess);

    for(ptrdiff_t i = 0, j = subs.GetCount(); i < j; i++)
    {
        int entry = subs[i].idx;

        STSEntry stse = GetAt(entry);

        {
            int start = TranslateStart(entry, fps);
            m_time = t - start;
            m_delay = TranslateEnd(entry, fps) - start;
        }

        CSubtitle* s = GetSubtitle(entry);
        if(!s) continue;

        /* patch m016. track matte: redirect all painting of matte/matted
         * events into offscreen canvases. tspd starts as a copy of the frame
         * descriptor (identical dimensions); for redirected events only the
         * pixel pointer and pitch change, so every dimension read below is
         * unaffected and the normal path is bit-identical. tbbox likewise
         * aliases the shared bbox2 unless redirected. */
        SubPicDesc tspd = spd;
        CRect localBBox(0, 0, 0, 0);
        CRect* ptbbox = &bbox2;
#ifdef _VSMOD
        const bool isMatteEvent = (s->m_matteMode != 0);
        const MatteLayerState* consumeMatte = NULL;
        MatteLayerState* myMatteState = NULL;
        std::vector<unsigned int>& evtPixels = m_scratchEventPixels;
        evtPixels.clear();
        if(isMatteEvent)
        {
            MatteLayerState& ms = matteLayers[subs[i].layer];
            if(!ms.pixels)
            {
                if(m_matteScratchUsed >= m_matteScratchPool.size())
                    m_matteScratchPool.push_back(std::unique_ptr<MatteScratchBuffers>(new MatteScratchBuffers));
                MatteScratchBuffers& buffers = *m_matteScratchPool[m_matteScratchUsed++];
                buffers.pixels.assign((size_t)spd.w * spd.h, 0xff000000);
                buffers.coverage.clear();
                ms.pixels = &buffers.pixels;
                ms.coverage = &buffers.coverage;
                ms.inverse = (s->m_matteMode == 2);
                ms.targetOffset = s->m_matteOffset;
            }
            myMatteState = &ms;
            tspd.bits = (BYTE*)ms.pixels->data();
            tspd.pitch = spd.w * 4;
            ptbbox = &localBBox;
        }
        else
        {
            for(std::map<int, MatteLayerState>::const_reverse_iterator it = matteLayers.rbegin(); it != matteLayers.rend(); ++it)
            {
                if(it->second.hasCoverage && it->first + it->second.targetOffset == subs[i].layer)
                {
                    consumeMatte = &it->second;
                    break; /* highest matte layer below wins */
                }
            }
            if(consumeMatte || s->m_echoCount > 0 || s->m_reflectStrength > 0 || s->m_glitchIntensity > 0 || s->m_rippleAmp > 0 || s->m_furAmount > 0 || s->m_tearAmount != 0 || s->m_dissolveAmount != 0 || s->m_assembleAmount != 0 || s->m_meshAmount != 0 || s->m_particlesAmount != 0 || (s->m_fillMode != 0 || s->m_fillProg > 0 || s->m_fillSpeed != 0) || (s->m_halftoneSize > 0) || (s->m_inkbleedAmount > 0 || s->m_inkbleedSpeed != 0 || s->m_smokeAmount > 0) || (s->m_ledCols > 0 && s->m_ledRows > 0) || (s->m_pixelSize > 0) || (s->m_contourWidth > 0) || (s->m_stripeWidth > 0))
            {
                evtPixels.assign((size_t)spd.w * spd.h, 0xff000000);
                usedEventScratch = true;
                tspd.bits = (BYTE*)evtPixels.data();
                tspd.pitch = spd.w * 4;
                ptbbox = &localBBox;
            }
        }
#endif
        CRect& tbbox = *ptbbox;

        CRect clipRect = s->m_clip;
        CRect r = s->m_rect;
        CSize spaceNeeded = r.Size();

        // apply the effects

        bool fPosOverride = false, fOrgOverride = false;

        int alpha = 0x00;

        CPoint org2;

        BYTE* pAlphaMask = s->m_pClipper ? s->m_pClipper->m_pAlphaMask : NULL;

#ifdef _VSMOD // patch m006. moveable vector clip
        MOD_MOVEVC mod_vc;
        mod_vc.spd = CSize(tspd.w, tspd.h);
        //mod_vc.alphamask = pAlphaMask;
        mod_vc.size = s->m_pClipper ? s->m_pClipper->m_size : CSize(0, 0);
#endif

        for(int k = 0; k < EF_NUMBEROFEFFECTS; k++)
        {
            if(!s->m_effects[k]) continue;

            switch(k)
            {
            case EF_MOVE: // {\move(x1=param[0], y1=param[1], x2=param[2], y2=param[3], t1=t[0], t2=t[1])}
            {
                CPoint p;
#ifdef _VSMOD // patch m005. add some move types
                if(s->m_effects[k]->param[0] == 0)
                {
                    CPoint p1(s->m_effects[k]->param[1], s->m_effects[k]->param[2]);
                    CPoint p2(s->m_effects[k]->param[3], s->m_effects[k]->param[4]);
#else
                CPoint p1(s->m_effects[k]->param[0], s->m_effects[k]->param[1]);
                CPoint p2(s->m_effects[k]->param[2], s->m_effects[k]->param[3]);
#endif
                    int t1 = s->m_effects[k]->t[0];
                    int t2 = s->m_effects[k]->t[1];

                    if(t2 < t1)
                    {
                        int t = t1;
                        t1 = t2;
                        t2 = t;
                    }

                    if(t1 <= 0 && t2 <= 0)
                    {
                        t1 = 0;
                        t2 = m_delay;
                    }

                    if(m_time <= t1) p = p1;
                    else if(p1 == p2) p = p1;
                    else if(t1 < m_time && m_time < t2)
                    {
                        double t = 1.0 * (m_time - t1) / (t2 - t1);
                        p.x = (int)((1 - t) * p1.x + t * p2.x);
                        p.y = (int)((1 - t) * p1.y + t * p2.y);
                    }
                    else p = p2;
#ifdef _VSMOD // patch m005. add some move types
                }
                else if(s->m_effects[k]->param[0] == 1) // radial move
                {
                    CPoint p1(s->m_effects[k]->param[1], s->m_effects[k]->param[2]); // p0
                    CPoint p2(s->m_effects[k]->param[3], s->m_effects[k]->param[4]); // p1
                    CPoint r0(s->m_effects[k]->param[7], s->m_effects[k]->param[8]);
                    double alp1 = s->m_effects[k]->param[5] * PI / 1800000; // alp1
                    double alp2 = s->m_effects[k]->param[6] * PI / 1800000; // alp2
                    int t1 = s->m_effects[k]->t[0];
                    int t2 = s->m_effects[k]->t[1];

                    CPoint pr1(p1.x + vsfm::DetCos(alp1) * r0.x, p1.y - vsfm::DetSin(alp1) * r0.x);
                    CPoint pr2(p2.x + vsfm::DetCos(alp2) * r0.y, p2.y - vsfm::DetSin(alp2) * r0.y);

                    if(t2 < t1)
                    {
                        int t = t1;
                        t1 = t2;
                        t2 = t;
                    }

                    if(t1 <= 0 && t2 <= 0)
                    {
                        t1 = 0;
                        t2 = m_delay;
                    }

                    if(m_time <= t1) p = pr1;
                    //else if (p1 == p2) p = pr1; // jfs: avoid rounding error problems sometimes causing subtitles with \pos to jump around a bit
                    else if((t1 < m_time) && (m_time < t2))
                    {
                        double t = (double)(m_time - t1) / (t2 - t1);
                        double alp = ((1 - t) * alp1 + t * alp2);
                        double rt = ((1 - t) * r0.x + t * r0.y);

                        p.x = (int)((1 - t) * p1.x + t * p2.x); // origin point
                        p.y = (int)((1 - t) * p1.y + t * p2.y);
                        p.x += (int)(vsfm::DetCos(alp) * rt);
                        p.y -= (int)(vsfm::DetSin(alp) * rt);
                    }
                    else p = pr2;
                }
                else if(s->m_effects[k]->param[0] == 2) // square spline
                {
                    CPoint p1(s->m_effects[k]->param[1], s->m_effects[k]->param[2]);
                    CPoint p2(s->m_effects[k]->param[3], s->m_effects[k]->param[4]);
                    CPoint p3(s->m_effects[k]->param[5], s->m_effects[k]->param[6]);

                    int t1 = s->m_effects[k]->t[0];
                    int t2 = s->m_effects[k]->t[1];

                    if(t2 < t1)
                    {
                        int t = t1;
                        t1 = t2;
                        t2 = t;
                    }

                    if(t1 <= 0 && t2 <= 0)
                    {
                        t1 = 0;
                        t2 = m_delay;
                    }

                    if(m_time <= t1) p = p1;
                    else if(p1 == p2) p = p1;  // jfs: avoid rounding error problems sometimes causing subtitles with \pos to jump around a bit
                    else if(t1 < m_time && m_time < t2)
                    {
                        double t = (double)(m_time - t1) / (t2 - t1);
                        p.x = (int)((1 - t) * (1 - t) * p1.x + 2 * t * (1 - t) * p2.x + t * t * p3.x);
                        p.y = (int)((1 - t) * (1 - t) * p1.y + 2 * t * (1 - t) * p2.y + t * t * p3.y);
                    }
                    else p = p3;
                }
                else if(s->m_effects[k]->param[0] == 3) // cubic spline
                {
                    CPoint p1(s->m_effects[k]->param[1], s->m_effects[k]->param[2]);
                    CPoint p2(s->m_effects[k]->param[3], s->m_effects[k]->param[4]);
                    CPoint p3(s->m_effects[k]->param[5], s->m_effects[k]->param[6]);
                    CPoint p4(s->m_effects[k]->param[7], s->m_effects[k]->param[8]);

                    int t1 = s->m_effects[k]->t[0];
                    int t2 = s->m_effects[k]->t[1];

                    if(t2 < t1)
                    {
                        int t = t1;
                        t1 = t2;
                        t2 = t;
                    }

                    if(t1 <= 0 && t2 <= 0)
                    {
                        t1 = 0;
                        t2 = m_delay;
                    }

                    if(m_time <= t1) p = p1;
                    else if(p1 == p2) p = p1;  // jfs: avoid rounding error problems sometimes causing subtitles with \pos to jump around a bit
                    else if(t1 < m_time && m_time < t2)
                    {
                        double t = (double)(m_time - t1) / (t2 - t1);
                        p.x = (int)((1 - t) * (1 - t) * (1 - t) * p1.x + 3 * t * (1 - t) * (1 - t) * p2.x + 3 * t * t * (1 - t) * p3.x + t * t * t * p4.x);
                        p.y = (int)((1 - t) * (1 - t) * (1 - t) * p1.y + 3 * t * (1 - t) * (1 - t) * p2.y + 3 * t * t * (1 - t) * p3.y + t * t * t * p4.y);
                    }
                    else p = p4;
                }
#endif
                r = CRect(
                        CPoint((s->m_scrAlignment % 3) == 1 ? p.x : (s->m_scrAlignment % 3) == 0 ? p.x - spaceNeeded.cx : p.x - (spaceNeeded.cx + 1) / 2,
                               s->m_scrAlignment <= 3 ? p.y - spaceNeeded.cy : s->m_scrAlignment <= 6 ? p.y - (spaceNeeded.cy + 1) / 2 : p.y),
                        spaceNeeded);

                if(s->m_relativeTo == 1)
                    r.OffsetRect(m_vidrect.TopLeft());
                fPosOverride = true;
            }
            break;
            case EF_ORG: // {\org(x=param[0], y=param[1])}
            {
#ifdef _VSMOD // patch f003. moving \org for some karaoke effects
                CPoint orgA(s->m_effects[k]->param[0], s->m_effects[k]->param[1]);
                CPoint orgB(s->m_effects[k]->param[2], s->m_effects[k]->param[3]);
                int to1 = s->m_effects[k]->t[0];
                int to2 = s->m_effects[k]->t[1];

                if(to2 < to1)
                {
                    int to = to1;
                    to1 = to2;
                    to2 = to;
                }

                if(to1 <= 0 && to2 <= 0)
                {
                    to1 = 0;
                    to2 = m_delay;
                }

                if(m_time <= to1) org2 = orgA;
                else if(to1 == to2) org2 = orgA;  // jfs: avoid rounding error problems sometimes causing subtitles with \pos to jump around a bit
                else if(to1 < m_time && m_time < to2)
                {
                    double t = 1.0 * (m_time - to1) / (to2 - to1);
                    org2.x = (int)((1 - t) * orgA.x + t * orgB.x);
                    org2.y = (int)((1 - t) * orgA.y + t * orgB.y);
                }
                else org2 = orgB;
#else
                org2 = CPoint(s->m_effects[k]->param[0], s->m_effects[k]->param[1]);
#endif
                fOrgOverride = true;
            }
            break;
            case EF_FADE: // {\fade(a1=param[0], a2=param[1], a3=param[2], t1=t[0], t2=t[1], t3=t[2], t4=t[3]) or {\fad(t1=t[1], t2=t[2])
            {
                int t1 = s->m_effects[k]->t[0];
                int t2 = s->m_effects[k]->t[1];
                int t3 = s->m_effects[k]->t[2];
                int t4 = s->m_effects[k]->t[3];

                if(t1 == -1 && t4 == -1)
                {
                    t1 = 0;
                    t3 = m_delay - t3;
                    t4 = m_delay;
                }

                if(m_time < t1) alpha = s->m_effects[k]->param[0];
                else if(m_time >= t1 && m_time < t2)
                {
                    double t = 1.0 * (m_time - t1) / (t2 - t1);
                    alpha = (int)(s->m_effects[k]->param[0] * (1 - t) + s->m_effects[k]->param[1] * t);
                }
                else if(m_time >= t2 && m_time < t3) alpha = s->m_effects[k]->param[1];
                else if(m_time >= t3 && m_time < t4)
                {
                    double t = 1.0 * (m_time - t3) / (t4 - t3);
                    alpha = (int)(s->m_effects[k]->param[1] * (1 - t) + s->m_effects[k]->param[2] * t);
                }
                else if(m_time >= t4) alpha = s->m_effects[k]->param[2];
            }
            break;
            case EF_BANNER: // Banner;delay=param[0][;leftoright=param[1];fadeawaywidth=param[2]]
            {
                int left = s->m_relativeTo == 1 ? m_vidrect.left : 0,
                    right = s->m_relativeTo == 1 ? m_vidrect.right : m_size.cx;

                r.left = !!s->m_effects[k]->param[1]
                         ? (left/*marginRect.left*/ - spaceNeeded.cx) + (int)(m_time * 8.0 / s->m_effects[k]->param[0])
                         : (right /*- marginRect.right*/) - (int)(m_time * 8.0 / s->m_effects[k]->param[0]);

                r.right = r.left + spaceNeeded.cx;

                clipRect &= CRect(left >> 3, clipRect.top, right >> 3, clipRect.bottom);

                fPosOverride = true;
            }
            break;
            case EF_SCROLL: // Scroll up/down(toptobottom=param[3]);top=param[0];bottom=param[1];delay=param[2][;fadeawayheight=param[4]]
            {
                r.top = !!s->m_effects[k]->param[3]
                        ? s->m_effects[k]->param[0] + (int)(m_time * 8.0 / s->m_effects[k]->param[2]) - spaceNeeded.cy
                        : s->m_effects[k]->param[1] - (int)(m_time * 8.0 / s->m_effects[k]->param[2]);

                r.bottom = r.top + spaceNeeded.cy;

                CRect cr(0, (s->m_effects[k]->param[0] + 4) >> 3, tspd.w, (s->m_effects[k]->param[1] + 4) >> 3);

                if(s->m_relativeTo == 1)
                    r.top += m_vidrect.top,
                             r.bottom += m_vidrect.top,
                                         cr.top += m_vidrect.top >> 3,
                                                   cr.bottom += m_vidrect.top >> 3;

                clipRect &= cr;

                fPosOverride = true;
            }
            /* Upstream VSFilterMod inserted the case below in front of the
             * break that ended this one, so a Scroll effect fell through
             * into it and turned the line's \clip into a "moving" vector
             * clip placed at the scroll parameters. */
            break;
#ifdef _VSMOD // patch m006. moveable vector clip
            case EF_VECTCLP:
            {
                CPoint vcpos1(s->m_effects[k]->param[0], s->m_effects[k]->param[1]);
                CPoint vcpos2(s->m_effects[k]->param[2], s->m_effects[k]->param[3]);
                int to1 = s->m_effects[k]->t[0];
                int to2 = s->m_effects[k]->t[1];

                if(to2 < to1)
                {
                    int to = to1;
                    to1 = to2;
                    to2 = to;
                }

                if(to1 <= 0 && to2 <= 0)
                {
                    to1 = 0;
                    to2 = m_delay;
                }

                if(m_time <= to1) mod_vc.pos = vcpos1;
                else if(to1 == to2) mod_vc.pos = vcpos1;  // jfs: avoid rounding error problems sometimes causing subtitles with \pos to jump around a bit
                else if(to1 < m_time && m_time < to2)
                {
                    double t = 1.0 * (m_time - to1) / (to2 - to1);
                    mod_vc.pos.x = (int)((1 - t) * vcpos1.x + t * vcpos2.x);
                    mod_vc.pos.y = (int)((1 - t) * vcpos1.y + t * vcpos2.y);
                }
                else mod_vc.pos = vcpos2;
                mod_vc.enable = true;
                mod_vc.isInverse = s->m_pClipper ? s->m_pClipper->m_inverse : false;
            }
#endif
            break;
            default:
                break;
            }
        }

        if(!fPosOverride && !fOrgOverride && !s->m_fAnimated)
            r = m_sla.AllocRect(s, segment, entry, stse.layer, m_collisions);

        CPoint org;
        org.x = (s->m_scrAlignment % 3) == 1 ? r.left : (s->m_scrAlignment % 3) == 2 ? r.CenterPoint().x : r.right;
        org.y = s->m_scrAlignment <= 3 ? r.bottom : s->m_scrAlignment <= 6 ? r.CenterPoint().y : r.top;

        if(!fOrgOverride) org2 = org;

        CPoint p, p2(0, r.top);

        POSITION pos;

        p = p2;

#ifdef _VSMOD // patch m014. feathered clip
        /* The nominal rectangle is what the user wrote in \clip; the painting
         * rectangle is inflated by the feather width so the ramp outside the
         * nominal edge has something to fade. Vector clips feather their mask
         * instead and never come through here. */
        CRect nominalClipRect = clipRect;
        const double clipFeather = s->m_clipFeather;
        const bool featherRectClip = clipFeather > 0 && s->m_clipExplicit && !s->m_pClipper;
        if(featherRectClip && !s->m_clipInverse)
        {
            const int finfl = (int)(clipFeather + 0.5) + 1;
            clipRect.left -= finfl;
            clipRect.top -= finfl;
            clipRect.right += finfl;
            clipRect.bottom += finfl;
        }
#endif

        // Rectangles for inverse clip
        CRect iclipRect[4];
        iclipRect[0] = CRect(0, 0, tspd.w, clipRect.top);
        iclipRect[1] = CRect(0, clipRect.top, clipRect.left, clipRect.bottom);
        iclipRect[2] = CRect(clipRect.right, clipRect.top, tspd.w, clipRect.bottom);
        iclipRect[3] = CRect(0, clipRect.bottom, tspd.w, tspd.h);

#ifdef _VSMOD // patch m021. corner pin: block-level layout box
        /* Multi-line entries (hard line breaks) pin as one unit: the reference
         * box spans every visual line of the block rather than each line
         * pinning its own box into the quad (which overlapped/stretched per
         * line). Positioning replicates the paint loops below exactly; units
         * stay in eighth-pixels like the original per-line injection. */
        {
            int pinX0 = 0x7fffffff, pinX1 = -0x7fffffff;
            int pinYb = r.top;
            POSITION aps = s->GetHeadPosition();
            while(aps)
            {
                CLine* al = s->GetNext(aps);
                const int lx = (s->m_scrAlignment % 3) == 1 ? org.x
                               : (s->m_scrAlignment % 3) == 0 ? org.x - al->m_width
                               :                                org.x - (al->m_width / 2);
                if(lx < pinX0) pinX0 = lx;
                if(lx + al->m_width > pinX1) pinX1 = lx + al->m_width;
                pinYb += al->m_ascent + al->m_descent;
            }
            aps = s->GetHeadPosition();
            while(aps)
            {
                CLine* al = s->GetNext(aps);
                POSITION wps = al->GetHeadPosition();
                while(wps)
                {
                    CWord* aw = al->GetNext(wps);
                    aw->m_style.mod_pinBbx = pinX0;
                    aw->m_style.mod_pinBby = r.top;
                    aw->m_style.mod_pinBbw = pinX1 - pinX0;
                    aw->m_style.mod_pinBbh = pinYb - r.top;
                }
            }
        }
#endif

#ifdef _VSMOD // patch m012. glow
        std::vector<GlowPass> glowPasses;
        CollectGlowPasses(s, glowPasses);
        for(auto glowIt = glowPasses.rbegin(); glowIt != glowPasses.rend(); ++glowIt)
        {
            const int glowRadius = glowIt->radius;
            const int glowStrengthQ8 = glowIt->strengthQ8;
            const int blurRadius = (std::min)(glowRadius, (std::max)(tspd.w, tspd.h));
            usedGlowScratch = true;
            GlowCanvas glowCanvas(tspd.w, tspd.h, m_scratchGlowCanvasPixels);
            CRect glowSourceBBox(0, 0, 0, 0);

            const auto paintGlowSource = [&](CRect& sourceClipRect)
            {
                p = p2;
                pos = s->GetHeadPosition();
                while(pos)
                {
                    CLine* l = s->GetNext(pos);

                    p.x = (s->m_scrAlignment % 3) == 1 ? org.x
                          : (s->m_scrAlignment % 3) == 0 ? org.x - l->m_width
                          :                                  org.x - (l->m_width / 2);

                    /* The glow source is clipped before blurring. Otherwise a
                     * word hidden by \clip could still cast light into the
                     * visible part of the frame. */
                    glowSourceBBox |= l->PaintOutline(glowCanvas.desc, sourceClipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt, PaintPassFilter(glowRadius, glowStrengthQ8));
                    glowSourceBBox |= l->PaintBody(glowCanvas.desc, sourceClipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt, PaintPassFilter(glowRadius, glowStrengthQ8));

                    p.y += l->m_ascent + l->m_descent;
                }
            };

            if(s->m_clipInverse)
            {
                for(int iclip = 0; iclip < 4; iclip++) paintGlowSource(iclipRect[iclip]);
            }
            else
            {
                paintGlowSource(clipRect);
            }

            if(glowSourceBBox.IsRectEmpty()) continue;

            glowCanvas.ConvertToPremultipliedAlpha();

            CRect glowRect(glowSourceBBox.left - blurRadius - 1, glowSourceBBox.top - blurRadius - 1,
                           glowSourceBBox.right + blurRadius + 1, glowSourceBBox.bottom + blurRadius + 1);
            if(glowRect.left < 0) glowRect.left = 0;
            if(glowRect.top < 0) glowRect.top = 0;
            if(glowRect.right > tspd.w) glowRect.right = tspd.w;
            if(glowRect.bottom > tspd.h) glowRect.bottom = tspd.h;
            if(glowRect.IsRectEmpty()) continue;

            GlowPlane16 plane(m_scratchGlowPixels, m_scratchGlowWork, m_scratchGlowAcc);
            plane.Setup(glowRect.left, glowRect.top,
                        glowRect.right - glowRect.left, glowRect.bottom - glowRect.top);

            /* Bloom-style mixture of three Gaussian scales: a hot tight core,
             * a mid component and a wide soft halo. Equal radii are merged so
             * small glows do not pay for redundant passes. */
            int scaleCount = 0;
            struct { int radius; int weight; } scales[3];
            const int scaleRadius[3] = {blurRadius / 6, blurRadius * 2 / 5, blurRadius};
            /* Exposure: strength scales the linear emission before tone
             * mapping, matching AE-style exposure behaviour. Base weights
             * 0.7/0.45/0.35 sum to 1.5, so the core can rise well above
             * intensity 1.0 and the tone mapper shapes it into a hot core
             * with a long soft falloff instead of a flat cloud. */
            const int scaleWeight[3] = {(179 * glowStrengthQ8 + 128) >> 8,
                                        (115 * glowStrengthQ8 + 128) >> 8,
                                        (90 * glowStrengthQ8 + 128) >> 8};
            for(int i = 0; i < 3; i++)
            {
                const int radius = (std::max)(1, scaleRadius[i]);
                int found = -1;
                for(int j = 0; j < scaleCount; j++)
                    if(scales[j].radius == radius) found = j;
                if(found >= 0) scales[found].weight += scaleWeight[i];
                else
                {
                    scales[scaleCount].radius = radius;
                    scales[scaleCount].weight = scaleWeight[i];
                    scaleCount++;
                }
            }

            for(int i = 0; i < scaleCount; i++)
            {
                plane.LoadSource(glowCanvas);
                BlurGlowPlane16(plane, scales[i].radius);
                plane.Accumulate(scales[i].weight);
            }

            if(s->m_clipInverse)
            {
                for(int iclip = 0; iclip < 4; iclip++)
                {
                    const CRect compositeRect = IntersectGlowRect(glowRect, iclipRect[iclip]);
                    if(!compositeRect.IsRectEmpty())
                    {
                        CompositeGlowPlane(plane, tspd, compositeRect, 256, pAlphaMask, mod_vc);
                        tbbox |= compositeRect;
                    }
                }
            }
            else
            {
                const CRect compositeRect = IntersectGlowRect(glowRect, clipRect);
                if(!compositeRect.IsRectEmpty())
                {
                    CompositeGlowPlane(plane, tspd, compositeRect, 256, pAlphaMask, mod_vc);
                    tbbox |= compositeRect;
                }
            }
        }

        p = p2;
#endif

        pos = s->GetHeadPosition();
        while(pos)
        {
            CLine* l = s->GetNext(pos);

            p.x = (s->m_scrAlignment % 3) == 1 ? org.x
                  : (s->m_scrAlignment % 3) == 0 ? org.x - l->m_width
                  :							   org.x - (l->m_width / 2);

#ifdef _VSMOD // patch m006. moveable vector clip
            if(s->m_clipInverse)
            {
                tbbox |= l->PaintShadow(tspd, iclipRect[0], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintShadow(tspd, iclipRect[1], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintShadow(tspd, iclipRect[2], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintShadow(tspd, iclipRect[3], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
            }
            else
            {
                tbbox |= l->PaintShadow(tspd, clipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
            }
#else
            if(s->m_clipInverse)
            {
                tbbox |= l->PaintShadow(tspd, iclipRect[0], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintShadow(tspd, iclipRect[1], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintShadow(tspd, iclipRect[2], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintShadow(tspd, iclipRect[3], pAlphaMask, p, org2, m_time, alpha);
            }
            else
            {
                tbbox |= l->PaintShadow(tspd, clipRect, pAlphaMask, p, org2, m_time, alpha);
            }
#endif
            p.y += l->m_ascent + l->m_descent;
        }

        p = p2;

        pos = s->GetHeadPosition();
        while(pos)
        {
            CLine* l = s->GetNext(pos);

            p.x = (s->m_scrAlignment % 3) == 1 ? org.x
                  : (s->m_scrAlignment % 3) == 0 ? org.x - l->m_width
                  :							   org.x - (l->m_width / 2);

#ifdef _VSMOD // patch m006. moveable vector clip
            if(s->m_clipInverse)
            {
                tbbox |= l->PaintOutline(tspd, iclipRect[0], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintOutline(tspd, iclipRect[1], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintOutline(tspd, iclipRect[2], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintOutline(tspd, iclipRect[3], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
            }
            else
            {
                tbbox |= l->PaintOutline(tspd, clipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
            }
#else
            if(s->m_clipInverse)
            {
                tbbox |= l->PaintOutline(tspd, iclipRect[0], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintOutline(tspd, iclipRect[1], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintOutline(tspd, iclipRect[2], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintOutline(tspd, iclipRect[3], pAlphaMask, p, org2, m_time, alpha);
            }
            else
            {
                tbbox |= l->PaintOutline(tspd, clipRect, pAlphaMask, p, org2, m_time, alpha);
            }
#endif
            p.y += l->m_ascent + l->m_descent;
        }

        p = p2;

        pos = s->GetHeadPosition();
        while(pos)
        {
            CLine* l = s->GetNext(pos);

            p.x = (s->m_scrAlignment % 3) == 1 ? org.x
                  : (s->m_scrAlignment % 3) == 0 ? org.x - l->m_width
                  :							   org.x - (l->m_width / 2);

#ifdef _VSMOD // patch m006. moveable vector clip
            if(s->m_clipInverse)
            {
                tbbox |= l->PaintBody(tspd, iclipRect[0], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintBody(tspd, iclipRect[1], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintBody(tspd, iclipRect[2], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
                tbbox |= l->PaintBody(tspd, iclipRect[3], pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
            }
            else
            {
                tbbox |= l->PaintBody(tspd, clipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt);
            }
#else
            if(s->m_clipInverse)
            {
                tbbox |= l->PaintBody(tspd, iclipRect[0], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintBody(tspd, iclipRect[1], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintBody(tspd, iclipRect[2], pAlphaMask, p, org2, m_time, alpha);
                tbbox |= l->PaintBody(tspd, iclipRect[3], pAlphaMask, p, org2, m_time, alpha);
            }
            else
            {
                tbbox |= l->PaintBody(tspd, clipRect, pAlphaMask, p, org2, m_time, alpha);
            }
#endif
            p.y += l->m_ascent + l->m_descent;
        }

#ifdef _VSMOD // patch m014. inner glow
        /* Inner glow is part of the glyph appearance, so it composites after
         * the body painting and before the bitmap post-effects. The emission
         * is coverage x blur(1 - coverage): light bleeding inward from the
         * glyph edges. */
        std::vector<IGlowPass> iglowPasses;
        CollectIGlowPasses(s, iglowPasses);
        for(size_t ip = 0; ip < iglowPasses.size(); ip++)
        {
            const IGlowPass& pass = iglowPasses[ip];
            usedGlowScratch = true;
            GlowCanvas iglowCanvas(tspd.w, tspd.h, m_scratchGlowCanvasPixels);
            CRect iglowCoverageBox(0, 0, 0, 0);

            const auto paintIGlowSource = [&](CRect& sourceClipRect)
            {
                p = p2;
                pos = s->GetHeadPosition();
                while(pos)
                {
                    CLine* l = s->GetNext(pos);

                    p.x = (s->m_scrAlignment % 3) == 1 ? org.x
                          : (s->m_scrAlignment % 3) == 0 ? org.x - l->m_width
                          :                                  org.x - (l->m_width / 2);

                    iglowCoverageBox |= l->PaintOutline(iglowCanvas.desc, sourceClipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt, PaintPassFilter(pass.radius, pass.strengthQ8, pass.color, pass.alphaKey));
                    iglowCoverageBox |= l->PaintBody(iglowCanvas.desc, sourceClipRect, pAlphaMask, p, org2, m_time, alpha, mod_vc, rt, PaintPassFilter(pass.radius, pass.strengthQ8, pass.color, pass.alphaKey));

                    p.y += l->m_ascent + l->m_descent;
                }
            };

            if(s->m_clipInverse)
            {
                for(int iclip = 0; iclip < 4; iclip++) paintIGlowSource(iclipRect[iclip]);
            }
            else
            {
                paintIGlowSource(clipRect);
            }

            if(iglowCoverageBox.IsRectEmpty()) continue;

            const int blurRadius = (std::min)(pass.radius, (std::max)(tspd.w, tspd.h));
            /* The blur support must stay inside the region of interest for
             * every covered pixel, otherwise the zero padding beyond it would
             * darken the edge light. */
            CRect iglowRect(iglowCoverageBox.left - blurRadius - 1, iglowCoverageBox.top - blurRadius - 1,
                            iglowCoverageBox.right + blurRadius + 1, iglowCoverageBox.bottom + blurRadius + 1);
            if(iglowRect.left < 0) iglowRect.left = 0;
            if(iglowRect.top < 0) iglowRect.top = 0;
            if(iglowRect.right > tspd.w) iglowRect.right = tspd.w;
            if(iglowRect.bottom > tspd.h) iglowRect.bottom = tspd.h;
            if(iglowRect.IsRectEmpty()) continue;

            GlowPlane16 plane(m_scratchGlowPixels, m_scratchGlowWork, m_scratchGlowAcc);
            plane.Setup(iglowRect.left, iglowRect.top,
                        iglowRect.right - iglowRect.left, iglowRect.bottom - iglowRect.top);
            LoadInvertedCoverage16(plane, iglowCanvas);
            BlurGlowPlane16(plane, (std::max)(1, blurRadius));

            if(s->m_clipInverse)
            {
                for(int iclip = 0; iclip < 4; iclip++)
                {
                    const CRect compositeRect = IntersectGlowRect(iglowCoverageBox, iclipRect[iclip]);
                    if(!compositeRect.IsRectEmpty())
                        CompositeInnerGlowPlane(plane, iglowCanvas, tspd, compositeRect, pass.strengthQ8, pass.color, pass.alphaKey, pAlphaMask, mod_vc);
                }
            }
            else
            {
                const CRect compositeRect = IntersectGlowRect(iglowCoverageBox, clipRect);
                if(!compositeRect.IsRectEmpty())
                    CompositeInnerGlowPlane(plane, iglowCanvas, tspd, compositeRect, pass.strengthQ8, pass.color, pass.alphaKey, pAlphaMask, mod_vc);
            }
        }

        p = p2;
#endif

#ifdef _VSMOD // patch m014. bevel and directional blur bitmap post-effects
        /* Like \rgb these apply to the whole painted sentence; the largest
         * magnitude wins when words disagree, and the winner's secondary
         * parameters (angle, strength) come along. */
        double bevelSize = 0, bevelStrength = 1;
        double ishadDepth = 0, ishadAngle = 135, ishadDist = 3, ishadSoft = 2;
        double bevelAngle = 45, bevelHiCol = -1, bevelShCol = -1;
        double mblurLength = 0, mblurAngle = 0;
        POSITION fxlinepos = s->GetHeadPosition();
        while(fxlinepos)
        {
            CLine* l = s->GetNext(fxlinepos);
            POSITION fxwordpos = l->GetHeadPosition();
            while(fxwordpos)
            {
                const CWord* w = l->GetNext(fxwordpos);
                if(fabs(w->m_style.mod_bevelSize) > fabs(bevelSize))
                {
                    bevelSize = w->m_style.mod_bevelSize;
                    bevelStrength = w->m_style.mod_bevelStrength;
                }
                if(fabs(w->m_style.mod_bevelSize) > 0)
                {
                    bevelAngle = w->m_style.mod_bevelAngle;
                    bevelHiCol = w->m_style.mod_bevelHiCol;
                    bevelShCol = w->m_style.mod_bevelShCol;
                }
                if(fabs(w->m_style.mod_ishadDepth) > fabs(ishadDepth))
                {
                    ishadDepth = w->m_style.mod_ishadDepth;
                    ishadAngle = w->m_style.mod_ishadAngle;
                    ishadDist = w->m_style.mod_ishadDist;
                    ishadSoft = w->m_style.mod_ishadSoft;
                }
                if(fabs(w->m_style.mod_mblurLength) > fabs(mblurLength))
                {
                    mblurLength = w->m_style.mod_mblurLength;
                    mblurAngle = w->m_style.mod_mblurAngle;
                }
            }
        }
        if(bevelSize > 0 && !tbbox.IsRectEmpty())
        {
            const double brad = bevelAngle * (3.14159265358979323846 / 180.0);
            const int bdx = (int)(vsfm::DetCos(brad) * (bevelSize > 0 ? bevelSize : 1) + (vsfm::DetCos(brad) >= 0 ? 0.5 : -0.5));
            const int bdy = (int)(vsfm::DetSin(brad) * (bevelSize > 0 ? bevelSize : 1) + (vsfm::DetSin(brad) >= 0 ? 0.5 : -0.5));
            ApplyBevel(tspd, tbbox, (int)(bevelSize + 0.5), (int)(bevelStrength * 256 + 0.5),
                       bdx > 0 ? bdx : 1, bdy > 0 ? bdy : 1, (int)bevelHiCol, (int)bevelShCol);
        }
        if(ishadDepth > 0 && !tbbox.IsRectEmpty())
        {
            /* patch m049. inner shadow */
            const double irad = ishadAngle * (3.14159265358979323846 / 180.0);
            const int idx2 = (int)(vsfm::DetCos(irad) * ishadDist + (vsfm::DetCos(irad) >= 0 ? 0.5 : -0.5));
            const int idy2 = (int)(vsfm::DetSin(irad) * ishadDist + (vsfm::DetSin(irad) >= 0 ? 0.5 : -0.5));
            ApplyInnerShadow(tspd, tbbox, (int)(ishadDepth * 256 / 100 + 0.5), idx2, idy2, (int)(ishadSoft + 0.5));
        }
        if(mblurLength > 0 && !tbbox.IsRectEmpty())
        {
            ApplyMotionBlur(tspd, tbbox, mblurLength, mblurAngle);
            /* the smear spreads the content box along the blur direction */
            const double mrad = mblurAngle * (3.14159265358979323846 / 180.0);
            const int mex = (int)(fabs(vsfm::DetCos(mrad)) * mblurLength / 2 + 1.5);
            const int mey = (int)(fabs(vsfm::DetSin(mrad)) * mblurLength / 2 + 1.5);
            tbbox.left -= mex;
            tbbox.right += mex;
            tbbox.top -= mey;
            tbbox.bottom += mey;
            if(tbbox.left < 0) tbbox.left = 0;
            if(tbbox.top < 0) tbbox.top = 0;
            if(tbbox.right > tspd.w) tbbox.right = tspd.w;
            if(tbbox.bottom > tspd.h) tbbox.bottom = tspd.h;
        }
#endif

#ifdef _VSMOD // patch m013. RGB split
        /* Chromatic aberration: shift the red and blue channels of the painted
         * sentence in opposite directions. This is mathematically identical to
         * drawing per-channel glyphs with offsets, but needs no changes to the
         * painting pipeline. Applies to the whole sentence; the largest
         * magnitude wins when words disagree. */
        double rgbSplit = 0;
        POSITION rgblinepos = s->GetHeadPosition();
        while(rgblinepos)
        {
            CLine* l = s->GetNext(rgblinepos);
            POSITION rgbwordpos = l->GetHeadPosition();
            while(rgbwordpos)
            {
                const double d = l->GetNext(rgbwordpos)->m_style.mod_rgbSplit;
                if(fabs(d) > fabs(rgbSplit)) rgbSplit = d;
            }
        }
        int rgbShift = (int)(rgbSplit >= 0 ? rgbSplit + 0.5 : rgbSplit - 0.5);
        if(rgbShift > 4096) rgbShift = 4096;
        else if(rgbShift < -4096) rgbShift = -4096;
        if(rgbShift && !tbbox.IsRectEmpty())
        {
            const int ad = rgbShift < 0 ? -rgbShift : rgbShift;
            CRect rr(tbbox.left - ad, tbbox.top, tbbox.right + ad, tbbox.bottom);
            if(rr.left < 0) rr.left = 0;
            if(rr.right > tspd.w) rr.right = tspd.w;
            if(rr.bottom > tspd.h) rr.bottom = tspd.h;
            if(rr.top < 0) rr.top = 0;
            const int rw = rr.right - rr.left;
            const int rh = rr.bottom - rr.top;
            if(rw > 0 && rh > 0)
            {
                std::vector<unsigned int> backup((size_t)rw * rh);
                for(int y = 0; y < rh; y++)
                {
                    const unsigned int* srow = (const unsigned int*)((const BYTE*)tspd.bits + (rr.top + y) * tspd.pitch) + rr.left;
                    memcpy(&backup[(size_t)y * rw], srow, rw * 4);
                }
                for(int y = 0; y < rh; y++)
                {
                    unsigned int* drow = (unsigned int*)((BYTE*)tspd.bits + (rr.top + y) * tspd.pitch) + rr.left;
                    for(int x = 0; x < rw; x++)
                    {
                        /* BGRA byte order: blue=0, green=1, red=2, alpha=3.
                         * Red moves by +shift, blue by -shift. */
                        int xr = x - rgbShift;
                        int xb = x + rgbShift;
                        if(xr < 0) xr = 0; else if(xr >= rw) xr = rw - 1;
                        if(xb < 0) xb = 0; else if(xb >= rw) xb = rw - 1;
                        const unsigned int pr = backup[(size_t)y * rw + xr];
                        const unsigned int pb = backup[(size_t)y * rw + xb];
                        unsigned int px = backup[(size_t)y * rw + x];
                        px = (px & 0xff00ff00u)
                             | (pb & 0x000000ffu)
                             | (pr & 0x00ff0000u);
                        drow[x] = px;
                    }
                }
                tbbox.left -= ad;
                tbbox.right += ad;
                if(tbbox.left < 0) tbbox.left = 0;
                if(tbbox.right > tspd.w) tbbox.right = tspd.w;
            }
        }
#endif

#ifdef _VSMOD // patch m014. feathered rectangular clip
        /* Last of the post-effects: the feather ramp must apply cleanly to the
         * final pixels, including the glow and any channel-shifted fringes. */
        if(featherRectClip)
            ApplyClipFeather(tspd, nominalClipRect, clipFeather, s->m_clipInverse);
#endif

#ifdef _VSMOD // patch m016. track matte
        if(myMatteState)
        {
            /* the canvas accumulates every matte event on this layer; the
             * extraction is a pure function of the canvas, so re-extracting
             * after each event keeps the union coverage current */
            ExtractMatteCoverage(*myMatteState->pixels, *myMatteState->coverage, myMatteState->inverse);
            myMatteState->hasCoverage = true;
        }
        else if(consumeMatte && !evtPixels.empty())
        {
            CompositeMattedCanvas(evtPixels, *consumeMatte->coverage, spd, localBBox);
            CRect clipped(localBBox);
            if(clipped.left < 0) clipped.left = 0;
            if(clipped.top < 0) clipped.top = 0;
            if(clipped.right > spd.w) clipped.right = spd.w;
            if(clipped.bottom > spd.h) clipped.bottom = spd.h;
            bbox2 |= clipped;
        }
        else if((s->m_echoCount > 0 || s->m_reflectStrength > 0 || s->m_glitchIntensity > 0 || s->m_rippleAmp > 0 || s->m_furAmount > 0 || s->m_tearAmount != 0 || s->m_dissolveAmount != 0 || s->m_assembleAmount != 0 || s->m_meshAmount != 0 || s->m_particlesAmount != 0 || (s->m_fillMode != 0 || s->m_fillProg > 0 || s->m_fillSpeed != 0) || (s->m_halftoneSize > 0) || (s->m_inkbleedAmount > 0 || s->m_inkbleedSpeed != 0 || s->m_smokeAmount > 0) || (s->m_ledCols > 0 && s->m_ledRows > 0) || (s->m_pixelSize > 0) || (s->m_contourWidth > 0) || (s->m_stripeWidth > 0)) && !evtPixels.empty())
        {
            /* far-to-near copies, then the main copy at full alpha. Powers by
             * repeated multiplication: exact and platform-independent. */
            if(s->m_fillMode != 0 || s->m_fillProg > 0 || s->m_fillSpeed != 0)
            {
                /* patch m046. fill modulates the captured event in place. */
                double eff = s->m_fillProg;
                if(s->m_fillSpeed != 0)
                    eff += s->m_fillSpeed * ((double)m_time / 1000.0);
                if(eff < 0) eff = 0;
                if(eff > 100) eff = 100;
                ModulateFillCanvas(evtPixels, spd.w, spd.h, localBBox, eff,
                                   (int)(s->m_fillDir + 0.5), (int)(s->m_fillMode + 0.5),
                                   s->m_fillFeather, s->m_fillColor);
            }
            if(s->m_contourWidth > 0)
            {
                /* patch m056. contour reconstructs the captured event as
                 * nested depth bands. */
                int count = (int)floor(s->m_contourCount + 0.5);
                if(count < 0) count = 0;
                if(count > 256) count = 256;
                ModulateContourCanvas(evtPixels, spd.w, spd.h, localBBox,
                                      s->m_contourWidth, s->m_contourGap, count,
                                      s->m_contourColor, s->m_contourAlpha);
            }
            if(s->m_stripeWidth > 0)
            {
                /* patch m056. stripe clips or two-colour fills the captured event. */
                int count = (int)floor(s->m_stripeCount + 0.5);
                if(count < 0) count = 0;
                if(count > 256) count = 256;
                ModulateStripeCanvas(evtPixels, spd.w, spd.h, localBBox,
                                     s->m_stripeWidth, s->m_stripeGap, s->m_stripeAngle,
                                     count, (int)(s->m_stripeMode + 0.5), s->m_stripeColor, s->m_stripeAlpha);
            }
            if(s->m_halftoneSize > 0)
            {
                /* patch m050. halftone modulates the captured event in place. */
                ModulateHalftoneCanvas(evtPixels, spd.w, spd.h, localBBox,
                                       s->m_halftoneSize, s->m_halftoneAngle,
                                       (int)(s->m_halftoneShape + 0.5), s->m_halftoneDensity,
                                       s->m_halftoneSeed);
            }
            if(s->m_ledCols > 0 && s->m_ledRows > 0)
            {
                /* patch m055. LED matrix reconstruction. The lattice spans the
                 * original captured box; only after the replacement has been
                 * written do we inflate the composite box for bead radius+halo. */
                const int ledCols = LedGridCount(s->m_ledCols);
                const int ledRows = LedGridCount(s->m_ledRows);
                if(ledCols > 0 && ledRows > 0)
                {
                    bool ledUseGlowColor = false;
                    COLORREF ledGlowColor = 0;
                    POSITION ledlinepos = s->GetHeadPosition();
                    while(ledlinepos && !ledUseGlowColor)
                    {
                        CLine* l = s->GetNext(ledlinepos);
                        POSITION ledwordpos = l->GetHeadPosition();
                        while(ledwordpos)
                        {
                            const CWord* w = l->GetNext(ledwordpos);
                            if(w->m_style.mod_glowColorOverride)
                            {
                                ledUseGlowColor = true;
                                ledGlowColor = w->m_style.mod_glowColor;
                                break;
                            }
                        }
                    }
                    const double ledSize = LedBeadSize(localBBox, ledCols, ledRows, s->m_ledSize);
                    const double ledGlow = LedGlowRadius(ledSize, s->m_ledGlow);
                    ModulateLedCanvas(evtPixels, spd.w, spd.h, localBBox,
                                      ledCols, ledRows, ledSize,
                                      (int)(s->m_ledShape + 0.5), ledGlow, s->m_ledEdge,
                                      ledUseGlowColor, ledGlowColor);
                    const int lpad = (int)ceil(ledSize * 0.5 + ledGlow + 2.0);
                    localBBox.left -= lpad;
                    localBBox.top -= lpad;
                    localBBox.right += lpad;
                    localBBox.bottom += lpad;
                    if(localBBox.left < 0) localBBox.left = 0;
                    if(localBBox.top < 0) localBBox.top = 0;
                    if(localBBox.right > spd.w) localBBox.right = spd.w;
                    if(localBBox.bottom > spd.h) localBBox.bottom = spd.h;
                }
            }
            if(s->m_pixelSize > 0)
            {
                /* patch m058. pixel blocks replace the captured event with a
                 * flat mosaic. The lattice is sampled against the original
                 * captured box; only then is the composite box inflated for
                 * blocks centered near its edge. */
                ModulatePixelCanvas(evtPixels, spd.w, spd.h, localBBox,
                                    s->m_pixelSize, (int)(s->m_pixelShape + 0.5),
                                    s->m_pixelGap, s->m_pixelCols, s->m_pixelRows,
                                    s->m_pixelThreshold);
                const int ppad = (int)ceil(s->m_pixelSize * 0.5 + 2.0);
                localBBox.left -= ppad;
                localBBox.top -= ppad;
                localBBox.right += ppad;
                localBBox.bottom += ppad;
                if(localBBox.left < 0) localBBox.left = 0;
                if(localBBox.top < 0) localBBox.top = 0;
                if(localBBox.right > spd.w) localBBox.right = spd.w;
                if(localBBox.bottom > spd.h) localBBox.bottom = spd.h;
            }
            /* patch m051 bbox inflation: bleed/smoke push ink beyond the
             * original ink box — the composite rect must cover the spread
             * or the effect is invisible outside it. */
            {
                double ibpad = 0, smpad = 0;
                if(s->m_inkbleedAmount > 0 || s->m_inkbleedSpeed != 0)
                {
                    double eff = s->m_inkbleedAmount;
                    if(s->m_inkbleedSpeed != 0)
                        eff += s->m_inkbleedSpeed * ((double)m_time / 1000.0);
                    if(eff > 0) ibpad = eff + 4;
                }
                if(s->m_smokeAmount > 0)
                    smpad = s->m_smokeSpeed * s->m_smokeAmount / 100.0 * 0.05 + s->m_smokeTurb + 5;
                const int pad = (int)((ibpad > smpad ? ibpad : smpad) + 0.5);
                if(pad > 0)
                {
                    localBBox.left -= pad;
                    localBBox.top -= pad;
                    localBBox.right += pad;
                    localBBox.bottom += pad;
                    if(localBBox.left < 0) localBBox.left = 0;
                    if(localBBox.top < 0) localBBox.top = 0;
                    if(localBBox.right > spd.w) localBBox.right = spd.w;
                    if(localBBox.bottom > spd.h) localBBox.bottom = spd.h;
                }
            }
            if(s->m_inkbleedAmount > 0 || s->m_inkbleedSpeed != 0)
            {
                /* patch m051. ink bleed spreads the captured event in place. */
                double eff = s->m_inkbleedAmount;
                if(s->m_inkbleedSpeed != 0)
                    eff += s->m_inkbleedSpeed * ((double)m_time / 1000.0);
                if(eff > 0)
                    ModulateInkbleedCanvas(evtPixels, spd.w, spd.h, localBBox, eff,
                                           s->m_inkbleedDir, s->m_inkbleedSize, s->m_inkbleedSeed);
            }
            if(s->m_smokeAmount > 0)
            {
                /* patch m051. smoke dissolves/drifts the captured event. */
                ModulateSmokeCanvas(evtPixels, spd.w, spd.h, localBBox,
                                    s->m_smokeAmount, s->m_smokeAngle, s->m_smokeSpeed,
                                    s->m_smokeTurb, s->m_smokeSeed);
            }
            double powers[33];
            powers[0] = 1.0;
            for(int k = 1; k <= s->m_echoCount && k <= 32; k++)
                powers[k] = powers[k - 1] * s->m_echoFalloff;
            CRect acc(0, 0, 0, 0);
            bool accset = false;
            if(s->m_reflectStrength > 0)
            {
                /* patch m032. reflection composites behind the main copy. */
                const int bh = (int)(localBBox.bottom - localBBox.top);
                int fadeLen = (int)(s->m_reflectFade + 0.5);
                if(fadeLen <= 0) fadeLen = bh > 0 ? bh : 1;
                const int strength256 = (int)(s->m_reflectStrength * 256.0 / 100.0 + 0.5);
                const int gap = (int)(s->m_reflectGap + 0.5);
                CompositeReflectCanvas(evtPixels, spd, localBBox, strength256, gap, fadeLen);
                CRect rrect(localBBox);
                const int M2 = (int)localBBox.bottom + gap;
                rrect.top = M2;
                rrect.bottom = M2 + fadeLen + 1;
                if(rrect.left < 0) rrect.left = 0;
                if(rrect.right > spd.w) rrect.right = spd.w;
                if(rrect.bottom > spd.h) rrect.bottom = spd.h;
                if(!rrect.IsRectEmpty())
                {
                    acc = rrect;
                    accset = true;
                }
            }
            for(int ei = s->m_echoCount; ei >= 1; ei--)
            {
                const int scale256 = ei == 0 ? 256 : (int)(powers[ei] * 256.0 + 0.5);
                const int cdx = (int)(s->m_echoDx * ei + (s->m_echoDx * ei >= 0 ? 0.5 : -0.5));
                const int cdy = (int)(s->m_echoDy * ei + (s->m_echoDy * ei >= 0 ? 0.5 : -0.5));
                if(scale256 > 0)
                {
                    CompositeEchoCanvas(evtPixels, spd, cdx, cdy, scale256, localBBox);
                    CRect clipped(localBBox);
                    clipped.left += cdx; clipped.right += cdx;
                    clipped.top += cdy; clipped.bottom += cdy;
                    if(clipped.left < 0) clipped.left = 0;
                    if(clipped.top < 0) clipped.top = 0;
                    if(clipped.right > spd.w) clipped.right = spd.w;
                    if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                    if(!clipped.IsRectEmpty())
                    {
                        acc = accset ? (acc | clipped) : clipped;
                        accset = true;
                    }
                }
            }
            if(s->m_glitchIntensity > 0)
            {
                /* patch m034. the glitched composite replaces the main copy.
                 * The noise seed is quantised by the speed parameter so the
                 * interference jumps in discrete steps. */
                const int speed = (int)(s->m_glitchSpeed + 0.5);
                unsigned int gseed = 0x71u;
                if(speed > 0)
                    gseed += (unsigned int)((long long)t * speed / 1000);
                CompositeGlitchCanvas(evtPixels, spd, localBBox, (int)(s->m_glitchIntensity + 0.5), gseed);
                const int gmaxdx = (int)(s->m_glitchIntensity + 0.5) * 40 / 100 + 1;
                CRect clipped(localBBox);
                clipped.left -= gmaxdx;
                clipped.right += gmaxdx;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_rippleAmp > 0)
            {
                /* patch m037. the rippled resample replaces the main copy.
                 * phase advances in waves per second. */
                const double phaseWaves = s->m_rippleSpeed * ((double)t / 1000.0);
                const bool radial = s->m_rippleCx > -1e300;
                const double cxpx = radial ? localBBox.left + s->m_rippleCx * localBBox.Width() : 0.0;
                const double cypx = radial ? localBBox.top + s->m_rippleCy * localBBox.Height() : 0.0;
                CompositeRippleCanvas(evtPixels, spd, localBBox, s->m_rippleAmp,
                                      s->m_rippleFreq > 0 ? s->m_rippleFreq : 32.0, phaseWaves,
                                      radial ? cxpx : -1.0e300, cypx);
                const int margin = (int)(s->m_rippleAmp + 0.5) + 2;
                CRect clipped(localBBox);
                clipped.left -= margin; clipped.right += margin;
                clipped.top -= 2; clipped.bottom += 2;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_furAmount > 0)
            {
                /* patch m037. fur resample; noise seed quantised by speed. */
                const int fspeed = (int)(s->m_furSpeed + 0.5);
                unsigned int fseed = 0x3501u;
                if(fspeed > 0)
                    fseed += (unsigned int)((long long)t * fspeed / 1000);
                const int amountQ8 = (int)(s->m_furAmount * 256.0 + 0.5);
                CompositeFurCanvas(evtPixels, spd, localBBox, amountQ8, fseed);
                const int margin = (int)(s->m_furAmount + 0.5) + 2;
                CRect clipped(localBBox);
                clipped.left -= margin; clipped.right += margin;
                clipped.top -= margin; clipped.bottom += margin;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_tearAmount != 0)
            {
                /* patch m038. tear replaces the main copy. */
                CompositeTearCanvas(evtPixels, spd, localBBox, s->m_tearAmount,
                                    0x5150u + (unsigned int)(s->m_tearSeed + 0.5),
                                    (int)(s->m_tearCount + 0.5));
                const int margin = (int)(s->m_tearAmount < 0 ? -s->m_tearAmount : s->m_tearAmount) / 2 + 2;
                CRect clipped(localBBox);
                clipped.left -= margin; clipped.right += margin;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_dissolveAmount != 0)
            {
                /* patch m038. dissolve: amount 0..100 percent gone. positive
                 * amounts dissolve out; negative values mean re-forming
                 * (100+amount visible threshold inverted). */
                /* negative amounts clamp to zero (intact) — mirroring them
                 * to positive would duplicate the positive range for no
                 * semantic gain. */
                double eff = s->m_dissolveAmount;
                if(eff < 0) eff = 0;
                if(eff > 100) eff = 100;
                CompositeDissolveCanvas(evtPixels, spd, localBBox, eff,
                                        0x2509u + (unsigned int)(s->m_dissolveSeed + 0.5),
                                        (int)(s->m_dissolveSize + 0.5));
                CRect clipped(localBBox);
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_assembleAmount != 0)
            {
                /* patch m038. assemble: shards scattered by amount px. */
                CompositeAssembleCanvas(evtPixels, spd, localBBox, s->m_assembleAmount,
                                        0x4f2du + (unsigned int)(s->m_assembleSeed + 0.5),
                                        (int)(s->m_assembleSize + 0.5));
                const int margin = (int)(s->m_assembleAmount + 0.5) + 2;
                CRect clipped(localBBox);
                clipped.left -= margin; clipped.right += margin;
                clipped.top -= margin; clipped.bottom += margin;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_meshAmount != 0)
            {
                /* patch m039. mesh radial lens replaces the main copy. */
                CompositeMeshCanvas(evtPixels, spd, localBBox, s->m_meshAmount,
                                    s->m_meshCx, s->m_meshCy, s->m_meshRadius);
                const double bw2 = (double)(localBBox.right - localBBox.left);
                const double bh2 = (double)(localBBox.bottom - localBBox.top);
                double rad = s->m_meshRadius > 0 ? s->m_meshRadius : (bw2 < bh2 ? bw2 : bh2) / 2.0;
                const int margin = (int)(rad + 4);
                CRect clipped(localBBox);
                clipped.left -= margin; clipped.right += margin;
                clipped.top -= margin; clipped.bottom += margin;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(s->m_particlesAmount != 0)
            {
                /* patch m043. particles replace the main copy. */
                CompositeParticlesCanvas(evtPixels, spd, localBBox, s->m_particlesAmount,
                                         (int)(s->m_particlesShape + 0.5), s->m_particlesSize,
                                         s->m_particlesAngle, s->m_particlesSpread,
                                         s->m_particlesStagger, s->m_particlesSizeend,
                                         s->m_particlesFade,
                                         0x6b1du + (unsigned int)(s->m_particlesSeed + 0.5));
                const int margin = (int)(s->m_particlesAmount < 0 ? -s->m_particlesAmount : s->m_particlesAmount)
                                 + (int)(s->m_particlesSize > s->m_particlesSizeend ? s->m_particlesSize : s->m_particlesSizeend) + 4;
                CRect clipped(localBBox);
                clipped.left -= margin; clipped.right += margin;
                clipped.top -= margin; clipped.bottom += margin;
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            /* the main copy is skipped when any canvas-replacing effect ran. */
            if(s->m_glitchIntensity <= 0 && s->m_rippleAmp <= 0 && s->m_furAmount <= 0
               && s->m_tearAmount == 0 && s->m_dissolveAmount == 0 && s->m_assembleAmount == 0
               && s->m_meshAmount == 0 && s->m_particlesAmount == 0)
            {
                CompositeEchoCanvas(evtPixels, spd, 0, 0, 256, localBBox);
                CRect clipped(localBBox);
                if(clipped.left < 0) clipped.left = 0;
                if(clipped.top < 0) clipped.top = 0;
                if(clipped.right > spd.w) clipped.right = spd.w;
                if(clipped.bottom > spd.h) clipped.bottom = spd.h;
                if(!clipped.IsRectEmpty())
                {
                    acc = accset ? (acc | clipped) : clipped;
                    accset = true;
                }
            }
            if(accset) bbox2 |= acc;
        }
#endif

        //delete s;
    }

#ifdef _VSMOD
    /* Keep scratch memory only while the feature that needs it is still being
     * rendered. This preserves allocation reuse for active effects without
     * pinning full-frame buffers after a matte/echo/glow section ends. */
    if(!usedEventScratch)
        std::vector<unsigned int>().swap(m_scratchEventPixels);
    if(!usedGlowScratch)
    {
        std::vector<unsigned int>().swap(m_scratchGlowCanvasPixels);
        std::vector<uint16_t>().swap(m_scratchGlowPixels);
        std::vector<uint16_t>().swap(m_scratchGlowWork);
        std::vector<uint32_t>().swap(m_scratchGlowAcc);
    }
    if(m_matteScratchUsed == 0)
        m_matteScratchPool.clear();
    else if(m_matteScratchPool.size() > m_matteScratchUsed)
        m_matteScratchPool.resize(m_matteScratchUsed);
#endif

    bbox = bbox2;

    return (subs.GetCount() && !bbox2.IsRectEmpty()) ? S_OK : S_FALSE;
}
