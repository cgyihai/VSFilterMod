/* patch m033. deterministic integer noise for texture effects.
 *
 * Bit-exact across platforms by construction: pure integer arithmetic, no
 * rand(), no floating point. The hash is a murmur3-style finalizer cascade
 * over prime-mixed coordinates; the value noise is smoothstep-interpolated
 * lattice noise evaluated in integers with 64-bit intermediates.
 *
 * Consumers: \grain (per-pixel hash brightness modulation), \erode
 * (low-frequency value-noise alpha erosion), and later glitch/dissolve/tear.
 */
#pragma once

static inline unsigned int vn_hash(int x, int y, unsigned int seed)
{
    unsigned int h = (unsigned int)x * 0x8da6b343u
                   ^ (unsigned int)y * 0xd8163841u
                   ^ seed * 0xcb1ab31fu;
    h ^= h >> 15;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}

/* per-pixel noise byte 0..255 at integer coordinates. */
static inline int vn_pixel(int x, int y, unsigned int seed)
{
    return (int)(vn_hash(x, y, seed) & 0xff);
}

/* smooth value noise 0..255 at pixel coordinates, lattice spacing 2^scaleShift
 * pixels. Arithmetic shifts give floor semantics for negative coordinates,
 * so the field is continuous across the origin. */
static inline int vn_value(int x, int y, int scaleShift, unsigned int seed)
{
    const int scale = 1 << scaleShift;
    const int gx = x >> scaleShift;
    const int gy = y >> scaleShift;
    const int fx = x - (gx << scaleShift);
    const int fy = y - (gy << scaleShift);
    /* smoothstep weights in [0, scale]: t*t*(3*scale - 2*t) / scale^2 */
    const long long wx = (long long)fx * fx * (3 * scale - 2 * fx) / ((long long)scale * scale);
    const long long wy = (long long)fy * fy * (3 * scale - 2 * fy) / ((long long)scale * scale);
    const int v00 = vn_pixel(gx, gy, seed);
    const int v10 = vn_pixel(gx + 1, gy, seed);
    const int v01 = vn_pixel(gx, gy + 1, seed);
    const int v11 = vn_pixel(gx + 1, gy + 1, seed);
    const long long swx = scale - wx;
    const long long swy = scale - wy;
    const long long num = (long long)v00 * swx * swy + (long long)v10 * wx * swy
                        + (long long)v01 * swx * wy + (long long)v11 * wx * wy;
    return (int)(num / ((long long)scale * scale));
}
