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

#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "../compat/vsfm_compat.h"
#include "TextFile.h"

/* Used to be in GFN.h, together with the external-subtitle finder that went
 * with the DirectShow filter. Only the format tags are still needed, to label
 * a parsed script and to pick a file extension when saving. */
enum exttype { EXTSRT = 0, EXTSUB, EXTSMI, EXTPSB, EXTSSA, EXTASS, EXTIDX, EXTUSF, EXTXSS, EXTRT };
extern const TCHAR* exttypestr[];

typedef enum {TIME, FRAME} tmode; // the meaning of STSEntry::start/end

#ifdef _VSMOD // patch m003. random text points
class MOD_RANDOM
{
public:
    int X;
    int Y;
    int Z;
    int Seed; // random seed

    bool operator == (MOD_RANDOM& mr);

    void clear();
};
#endif

#ifdef _VSMOD // patch m010. png background
#include <png.h>
/* Decoded PNG storage is shared by the subtitle image cache, styles and word
 * copies. Rows index one contiguous pixel allocation; the row table remains
 * because libpng needs it while decoding and the sampler already uses it. */
struct MOD_PNGPIXELS
{
    std::vector<png_bytep> rows;
    std::vector<BYTE> data;
};

class MOD_PNGIMAGE
{
public:
    CString	filename;
    int		width;
    int		height;

    int		xoffset;
    int		yoffset;

    int		bpp;

    BYTE	alpha;
    png_byte color_type;
    png_byte bit_depth;

    /* `pointer` is a non-owning alias into pixels->rows. Copies of
     * MOD_PNGIMAGE share ownership through `pixels`, so the alias remains
     * valid until the last copy is destroyed or explicitly reloaded. */
    std::shared_ptr<MOD_PNGPIXELS> pixels;
    png_bytep*	pointer;

    MOD_PNGIMAGE();

    bool operator == (MOD_PNGIMAGE& png);
    /**/
    bool processData(png_structp png_ptr, png_infop info_ptr);
    bool initImage(CString m_fn);
    /* `len` is the size of the in-memory PNG. The old two-argument form read
     * the stream with no bounds at all and walked off the end of a truncated
     * attachment. */
    bool initImage(BYTE* data, size_t len, CString m_fn);
    void freeImage();
};
#endif

#ifdef _VSMOD // patch m004. gradient colors
class MOD_GRADIENT
{
public:
    COLORREF	colors[4]; // c
    COLORREF	alphas[4]; // a
    COLORREF	color[4][4]; // vc (rgb is reverted to style.colors)
    BYTE		alpha[4][4]; // va
    bool        bodyIsGradAlpha;
    int		mode[4];

    // patch m030. hue rotation + posterize: hueM is a Q12 fixed-point 3x3
    // matrix computed at parse time; posterize 0/1 = off, N>=2 quantises
    // each channel to N levels.
    int         hueActive;
    double      hueDeg;
    int         hueM[9];
    int         posterize;

    // patch m031. CRT screen emulation: aperture grille channel attenuation
    // and scanline darkening in percent (0 = off). Evaluated per pixel in
    // screen draw coordinates inside getmixcolor.
    int         crtMask;
    int         crtScan;

    // patch m033. noise texture effects: grain brightness modulation depth
    // and erosion threshold in percent (0 = off), erosion seed offsets the
    // value-noise field. Evaluated per pixel in draw coordinates inside
    // getmixcolor; see vnoise.h.
    int         grainAmount;
    int         erodeAmount;
    int         erodeSeed;

    // patch m015. arbitrary-angle gradient: when enabled, mode-1 gradients
    // interpolate linearly between colors [0] (start) and [1] (end) along
    // the given direction instead of the bilinear four-corner mix.
    bool        angleEnabled;
    double      angle;
    double      angleCos;
    double      angleSin;

    // patch m016. radial gradient: when enabled, mode-1 gradients interpolate
    // linearly between colors [0] (centre) and [1] (edge) along the distance
    // from a centre point. radialCx/radialCy are the centre as a UV fraction
    // of the glyph box in screen orientation (0.5/0.5 = centre); radialScale
    // multiplies the radius cap, which is the distance from the centre to
    // the farthest box corner (CSS farthest-corner semantics). Mutually
    // exclusive with the angle gradient; the later tag wins.
    bool        radialEnabled;
    double      radialScale;
    double      radialCx;
    double      radialCy;

    // patch m022. multi-stop gradient: when enabled, the t-parameterised
    // gradients (angle or radial; horizontal angle-0 when neither is set)
    // interpolate piecewise-linearly through multiCount evenly spaced
    // colour stops instead of the two endpoint colours. Body channel only.
    bool        multiEnabled;
    int         multiCount;
    COLORREF    multiColor[8];

// for renderer
    int		height;
    int		width;
    int		xoffset;
    int		yoffset;

    BYTE		subpixx;
    BYTE		subpixy;
    BYTE		fadalpha;

    BYTE		img_alpha;

    // patch m025. line-level image textures: imgScale* are persistent style
    // parameters. The other four values are per-line/per-draw renderer state:
    // the line layout anchor is in eighth pixels, while the base values are
    // computed against the unclipped overlay's integer screen position.
    double      imgScaleX;
    double      imgScaleY;
    long long   imgLineLeft8;
    long long   imgLineBottom8;
    long long   imgBaseX8;
    long long   imgBaseY8;
    // patch m028. image fit modes: the line layout box dimensions in eighth
    // pixels, injected beside imgLineLeft8/imgLineBottom8. \5img-\7img scale
    // the texture against this box instead of sampling it 1:1.

    /* Per-overlay image texture sampling state. The horizontal texel indices
     * and fraction depend only on the output column; the vertical rows and
     * fraction depend only on the output row. Computing them once per axis
     * instead of once per pixel is bit-identical because each element uses
     * exactly the same double expression as before. These are renderer scratch
     * data, not persistent style state. */
    struct ImgTexX
    {
        int x0bytes;
        int x1bytes;
        double fx;
        /* false when the texture coordinate falls outside the image. Only
         * the fit modes (\5img-\7img) produce those: unlike \1img-\4img they
         * do not wrap, so out-of-range samples render transparent. */
        bool valid;
    };
    struct ImgTexY
    {
        const BYTE* row0;
        const BYTE* row1;
        double fy;
        bool valid;
    };
    std::vector<ImgTexX> imgTexX[4];
    std::vector<ImgTexY> imgTexY[4];

// for background image
    MOD_PNGIMAGE	b_images[4];

    int clipDiff;

    MOD_GRADIENT();
    bool operator == (MOD_GRADIENT& mg);

    void clear();
    void prepareImageTextureCache(int drawWidth, int drawHeight);
    DWORD getmixcolor(int tx, int ty, int i);
    DWORD getmixcolorRaw(int tx, int ty, int i);
};
#endif

#ifdef _VSMOD // patch m008. distort
class MOD_DISTORT
{
public:
    double  pointsx[3]; //P1-P3
    double  pointsy[3]; //P1-P3
    bool enabled;

    MOD_DISTORT();

    bool operator == (MOD_DISTORT& md);
};
#endif

#ifdef _VSMOD // patch m011. jitter
class MOD_JITTER
{
public:
    CRect offset; // left,top,right,left
    int seed;
    int period; // ms
    bool enabled;

    MOD_JITTER();

    bool operator == (MOD_JITTER& mj);

    CPoint getOffset(REFERENCE_TIME rt);
};
#endif

class STSStyle
{
public:
    CRect	marginRect; // measured from the sides
    int		scrAlignment; // 1 - 9: as on the numpad, 0: default
    int		borderStyle; // 0: outline, 1: opaque box
    double	outlineWidthX, outlineWidthY;
    double	shadowDepthX, shadowDepthY;
    COLORREF colors[4]; // usually: {primary, secondary, outline/background, shadow}
    BYTE	alpha[4];
    int		charSet;
    CString fontName;
    double	fontSize; // height
    double	fontScaleX, fontScaleY; // percent
    double	fontSpacing; // +/- pixels
    int		fontWeight;
    bool	fItalic;
    bool	fUnderline;
    bool	fStrikeOut;
    int		fBlur;
    double	fGaussianBlur;
    double	fontAngleZ, fontAngleX, fontAngleY;
    double	fontShiftX, fontShiftY;
    int		relativeTo; // 0: window, 1: video, 2: undefined (~window)
#ifdef _VSMOD
    // patch m001. Vertical fontspacing
    double  mod_verticalSpace;
    // patch m002. Z-coord
    double mod_z;
    // patch m003. random text points
    MOD_RANDOM mod_rand;
    // patch m004. gradient colors
    MOD_GRADIENT mod_grad;
    // patch m007. symbol rotating
    int mod_fontOrient;
    // patch m008. distort
    MOD_DISTORT mod_distort;
    // patch m011. jitter
    MOD_JITTER mod_jitter;
    // patch m012. glow: radius in pixels and a linear strength multiplier
    double mod_glowRadius;
    double mod_glowStrength;
    double mod_rgbSplit;
    // patch m014. effect package: glow colour/alpha overrides, inner glow,
    // directional blur and bevel. Distances are in output pixels; alphas use
    // the ASS convention (0 = opaque, 255 = transparent).
    COLORREF mod_glowColor;
    bool mod_glowColorOverride;
    BYTE mod_glowAlpha;
    double mod_iglowRadius;
    double mod_iglowStrength;
    COLORREF mod_iglowColor;
    bool mod_iglowColorOverride;
    BYTE mod_iglowAlpha;
    double mod_mblurLength;
    double mod_mblurAngle;
    double mod_bevelSize;
    double mod_bevelStrength;
    double      mod_bevelAngle;
    double      mod_bevelHiCol;
    double      mod_bevelShCol;
    double      mod_ishadDepth;
    double      mod_ishadAngle;
    double      mod_ishadDist;
    double      mod_ishadSoft;
    int         mod_pathEnabled;
    CStringW    mod_pathStr;
    double      mod_cylRadius;
    double      mod_cylAngle;
    double      mod_cylSpeed;
    double      mod_rippleAmp;
    double      mod_rippleFreq;
    double      mod_rippleSpeed;
    double      mod_rippleCx;
    double      mod_rippleCy;
    double      mod_furAmount;
    double      mod_furSpeed;
    double      mod_tearAmount;
    double      mod_tearSeed;
    double      mod_tearCount;
    double      mod_dissolveAmount;
    double      mod_dissolveSeed;
    double      mod_dissolveSize;
    double      mod_fillProg;
    double      mod_fillDir;
    double      mod_fillMode;
    double      mod_fillSpeed;
    double      mod_fillFeather;
    double      mod_inkbleedAmount;
    double      mod_inkbleedDir;
    double      mod_inkbleedSize;
    double      mod_inkbleedSpeed;
    double      mod_inkbleedSeed;
    double      mod_smokeAmount;
    double      mod_smokeAngle;
    double      mod_smokeSpeed;
    double      mod_smokeTurb;
    double      mod_smokeSeed;
    double      mod_halftoneSize;
    double      mod_halftoneAngle;
    double      mod_halftoneShape;
    double      mod_halftoneDensity;
    double      mod_halftoneSeed;
    double      mod_ledCols;
    double      mod_ledRows;
    double      mod_ledSize;
    double      mod_ledShape;
    double      mod_ledGlow;
    double      mod_ledEdge;
    // patch m058. pixel-block reconstruction: size is the block edge/diameter
    // in output pixels (0 disables); shape follows led (0 round / 1 square);
    // gap is the minimum clear spacing; cols/rows 0 mean an automatic lattice;
    // threshold is the minimum cell coverage percent that lights a block.
    double      mod_pixelSize;
    double      mod_pixelShape;
    double      mod_pixelGap;
    double      mod_pixelCols;
    double      mod_pixelRows;
    double      mod_pixelThreshold;
    double      mod_contourWidth;
    double      mod_contourGap;
    double      mod_contourCount;
    double      mod_stripeWidth;
    double      mod_stripeGap;
    double      mod_stripeAngle;
    double      mod_stripeCount;
    double      mod_stripeMode;
    double      mod_assembleAmount;
    double      mod_assembleSeed;
    double      mod_assembleSize;
    double      mod_meshAmount;
    double      mod_meshCx;
    double      mod_meshCy;
    double      mod_meshRadius;
    double      mod_particlesAmount;
    double      mod_particlesShape;
    double      mod_particlesSize;
    double      mod_particlesAngle;
    double      mod_particlesSpread;
    double      mod_particlesStagger;
    double      mod_particlesSizeend;
    double      mod_particlesFade;
    double      mod_particlesSeed;
    double mod_arcRadius;
    double mod_arcAngle;
    double mod_waveAmp;
    double mod_waveFreq;
    double mod_wavePhase;
    double mod_extrudeDepth;
    double mod_extrudeAngle;
    double mod_extrudeColor;
    double mod_extrudeFade;
    double mod_echoCount;
    double mod_echoDx;
    double mod_echoDy;
    double mod_echoFalloff;
    // patch m032. reflection below the event: strength percent at the mirror
    // line, gap in pixels below the event bbox, fade length in pixels
    // (0 = auto, the bbox height).
    double mod_reflectStrength;
    double mod_reflectGap;
    double mod_reflectFade;
    // patch m034. glitch interference: intensity percent and noise steps per
    // second (0 = static). Event-level canvas effect.
    double mod_glitchIntensity;
    double mod_glitchSpeed;
    // patch m024. true perspective: camera distance in output pixels
    // for the frx/fry projection; 0 keeps the legacy weak projection.
    double mod_perspDist;
    // patch m023. per-layer blur: additional gaussian radius for the
    // shadow / outline passes, same units as \blur. The word overlay is
    // re-rasterized per pass with the pass-specific total blur.
    double mod_shadBlur;
    double mod_bordBlur;
    // patch m021. corner pin
    bool mod_pinEnabled;
    double mod_pinX[4], mod_pinY[4];
    // layout box of the owning line in screen eighths, written at paint time
    double mod_pinBbx, mod_pinBby, mod_pinBbw, mod_pinBbh;
    // patch m054. mesh warp (tracking): reference rect + cols x rows grid, node
    // positions in output pixels (row-major, 2 doubles per node)
    bool mod_warpEnabled;
    int mod_warpCols, mod_warpRows;
    double mod_warpRect[4];
    std::vector<double> mod_warpNodes;
#endif

    STSStyle();
#ifdef _VSMOD
    STSStyle(const STSStyle& s);
#endif

    void SetDefault();

    bool operator == (STSStyle& s);
    bool IsFontStyleEqual(STSStyle& s);
#ifdef _VSMOD
    void mod_CopyStyleFrom(const STSStyle& s);

    STSStyle& operator = (const STSStyle& s);
#endif
    void operator = (LOGFONT& lf);

    friend LOGFONTA& operator <<= (LOGFONTA& lfa, STSStyle& s);
    friend LOGFONTW& operator <<= (LOGFONTW& lfw, STSStyle& s);

    friend CString& operator <<= (CString& style, STSStyle& s);
    friend STSStyle& operator <<= (STSStyle& s, CString& style);
};

class CSTSStyleMap : public CAtlMap<CString, STSStyle*, CStringElementTraits<CString> >
{
public:
    CSTSStyleMap() {}
    virtual ~CSTSStyleMap()
    {
        Free();
    }
    void Free();
};

typedef struct
{
    CStringW str;
    bool fUnicode;
    CString style, actor, effect;
    CRect marginRect;
    int layer;
    int start, end;
    int readorder;
} STSEntry;

class STSSegment
{
public:
    int start, end;
    CAtlArray<int> subs;

    STSSegment() {};
    STSSegment(int s, int e)
    {
        start = s;
        end = e;
    }
    STSSegment(const STSSegment& stss)
    {
        *this = stss;
    }
    void operator = (const STSSegment& stss)
    {
        start = stss.start;
        end = stss.end;
        subs.Copy(stss.subs);
    }
};

class CSimpleTextSubtitle : public CAtlArray<STSEntry>
{
    friend class CSubtitleEditorDlg;

protected:
    CAtlArray<STSSegment> m_segments;
    virtual void OnChanged() {}

public:
    CString m_name;
    LCID m_lcid;
    exttype m_exttype;
    tmode m_mode;
    int m_sver; // script version: 3=unknown, 4=SSAv4, 5=ASS(v4.00+), 6=ASS2(v4.00++)
    CTextFile::enc m_encoding;
    CString m_path;

    CSize m_dstScreenSize;
    int m_defaultWrapStyle;
    int m_collisions;
    bool m_fScaledBAS;

    bool m_fUsingAutoGeneratedDefaultStyle;

    CSTSStyleMap m_styles;

#ifdef _VSMOD
    CString m_resPath;
    std::vector<MOD_PNGIMAGE> mod_images;

    // index array, for fast speed
    DWORD   ind_size; // size of array
    DWORD*  ind_time; // time array
    DWORD*  ind_pos;  // segment indexes array (start)
#endif

    enum EPARCompensationType
    {
        EPCTDisabled = 0,
        EPCTDownscale = 1,
        EPCTUpscale = 2,
        EPCTAccurateSize = 3
    };

    EPARCompensationType m_ePARCompensationType;
    double m_dPARCompensation;
    enum YCbCrMatrix
    {
        YCbCrMatrix_BT601,
        YCbCrMatrix_BT709,
        YCbCrMatrix_BT2020,
        YCbCrMatrix_AUTO
    };
    enum YCbCrRange
    {
        YCbCrRange_PC,
        YCbCrRange_TV,
        YCbCrRange_AUTO
    };
    YCbCrMatrix    m_eYCbCrMatrix;
    YCbCrRange     m_eYCbCrRange;

public:
    std::function<void(const CString&)> m_warning_callback;

    CSimpleTextSubtitle();
    virtual ~CSimpleTextSubtitle();

    virtual void Copy(CSimpleTextSubtitle& sts);
    virtual void Empty();

    void Sort(bool fRestoreReadorder = false);
    void CreateSegments();

    void Append(CSimpleTextSubtitle& sts, int timeoff = -1);

    bool Open(CString fn, int CharSet, CString name = _T(""));
    bool Open(CTextFile* f, int CharSet, CString name);
    bool Open(BYTE* data, int len, int CharSet, CString name);
    bool SaveAs(CString fn, exttype et, double fps = -1, CTextFile::enc = CTextFile::ASCII);

#ifdef _VSMOD // load embedded images
    bool LoadUUEFile(CTextFile* file, CString m_fn);
    bool LoadEfile(CString& img, CString m_fn);

    void MakeIndex(int SizeOfSegment);
#endif
    void Add(CStringW str, bool fUnicode, int start, int end, CString style = _T("Default"), CString actor = _T(""), CString effect = _T(""), CRect marginRect = CRect(0, 0, 0, 0), int layer = 0, int readorder = -1);
    STSStyle* CreateDefaultStyle(int CharSet);
    void ChangeUnknownStylesToDefault();
    void AddStyle(CString name, STSStyle* style); // style will be stored and freed in Empty() later
    bool CopyStyles(const CSTSStyleMap& styles, bool fAppend = false);

    bool SetDefaultStyle(STSStyle& s);
    bool GetDefaultStyle(STSStyle& s);

    void ConvertToTimeBased(double fps);
    void ConvertToFrameBased(double fps);

    int TranslateStart(int i, double fps);
    int TranslateEnd(int i, double fps);
    int SearchSub(int t, double fps);

    int TranslateSegmentStart(int i, double fps);
    int TranslateSegmentEnd(int i, double fps);
    const STSSegment* SearchSubs(int t, double fps, /*[out]*/ int* iSegment = NULL, int* nSegments = NULL);
    const STSSegment* GetSegment(int iSegment)
    {
        return iSegment >= 0 && iSegment < (int)m_segments.GetCount() ? &m_segments[iSegment] : NULL;
    }

    STSStyle* GetStyle(int i);
    bool GetStyle(int i, STSStyle& stss);
    int GetCharSet(int i);
    bool IsEntryUnicode(int i);
    void ConvertUnicode(int i, bool fUnicode);

    CStringA GetStrA(int i, bool fSSA = false);
    CStringW GetStrW(int i, bool fSSA = false);
    CStringW GetStrWA(int i, bool fSSA = false);

#ifdef UNICODE
#define GetStr GetStrW
#else
#define GetStr GetStrA
#endif

    void SetStr(int i, CStringA str, bool fUnicode /* ignored */);
    void SetStr(int i, CStringW str, bool fUnicode);
};

extern BYTE CharSetList[];
extern const TCHAR* CharSetNames[];
extern int CharSetLen;

class CHtmlColorMap : public CAtlMap<CString, DWORD, CStringElementTraits<CString> >
{
public:
    CHtmlColorMap();
};
extern CHtmlColorMap g_colors;



