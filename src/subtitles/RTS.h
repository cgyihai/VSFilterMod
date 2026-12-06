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

#include "STS.h"
#include "Rasterizer.h"
#include "../compat/vsfm_compat.h"
#include "../font/font_engine.h"

/* Was a CFont selected into a global screen HDC. It is now a handle on a
 * FreeType face at the requested size; m_ascent/m_descent keep the ">> 3"
 * scaling the layout code expects, since RTS builds fonts at 64x. */
class CMyFont
{
public:
    int m_ascent, m_descent;

    std::shared_ptr<vsfm::FontFace> m_face;

    CMyFont(const STSStyle& style);

    bool IsValid() const { return m_face && m_face->IsValid(); }
};

class CPolygon;

class CWord : public Rasterizer
{
    bool m_fDrawn;
    CPoint m_p;

    void Transform(CPoint org);

    bool CreateOpaqueBox();

protected:
    double m_scalex, m_scaley;
    CStringW m_str;

    virtual bool CreatePath() = 0;

public:
    bool m_fWhiteSpaceChar, m_fLineBreak;

    STSStyle m_style;

    CPolygon* m_pOpaqueBox;

    bool isOpaqueBox;

#ifdef _VSMOD // patch m017. arc text
    /* Set once the arc rotation has been folded into m_style.fontAngleZ;
     * the rasterized path is cached, so the mutation must happen exactly
     * once per word object. */
    bool m_arcApplied;
    bool m_waveApplied;
    bool m_pathApplied;
    bool m_cylApplied;
#endif

    int m_ktype, m_kstart, m_kend;
    /* Event-relative time in milliseconds at which this word pops in under
     * \kk typewriter control; -1 keeps the word always visible. */
    int m_kkReveal;
    /* \flip/\cfade per-character animation: start time in event-relative ms
     * (-1 = inactive), duration in centiseconds and per-effect mode bits.
     * flipDir: 0/1 rotate about the vertical axis (face initially left/right),
     * 2/3 about the horizontal axis (face initially up/down).
     * cfadeMode: 0 fade in, 1 fade out. */
    int m_flipStart, m_flipDurCS, m_flipDir;
    int m_cfadeStart, m_cfadeDurCS, m_cfadeMode;
    bool m_flipApplied, m_cfadeApplied;

    int m_width, m_ascent, m_descent;

    CWord(const STSStyle& style, CStringW str, int ktype, int kstart, int kend, double scalex, double scaley); // str[0] = 0 -> m_fLineBreak = true (in this case we only need and use the height of m_font from the whole class)
    virtual ~CWord();

    virtual CWord* Copy() = 0;
    virtual bool Append(CWord* w);

    void Paint(CPoint p, CPoint org);
};

class CText : public CWord
{
protected:
    virtual bool CreatePath();

public:
    CText(const STSStyle& style, CStringW str, int ktype, int kstart, int kend, double scalex, double scaley);

    virtual CWord* Copy();
    virtual bool Append(CWord* w);
};

class CPolygon : public CWord
{
    bool Get6BitFixedPoint(CStringW& str, LONG& ret);
    bool GetLONG(CStringW& str, LONG& ret);
    bool GetPOINT(CStringW& str, POINT& ret);
    bool ParseStr();

protected:
    double m_scalex, m_scaley;
    int m_baseline;

    CAtlArray<BYTE> m_pathTypesOrg;
    CAtlArray<CPoint> m_pathPointsOrg;

    virtual bool CreatePath();

public:
    CPolygon(const STSStyle& style, CStringW str, int ktype, int kstart, int kend, double scalex, double scaley, int baseline);
    virtual ~CPolygon();

    virtual CWord* Copy();
    virtual bool Append(CWord* w);
};

class CClipper : public CPolygon
{
private:
    CWord* Copy();
    virtual bool Append(CWord* w);

public:
    CClipper(CStringW str, CSize size, double scalex, double scaley, bool inverse);
    virtual ~CClipper();

    CSize m_size;
    bool m_inverse;
    BYTE* m_pAlphaMask;
};

#ifdef _VSMOD // patch m014. effect package
/* Selects which words an effect-coverage paint pass draws. radius < 0 means
 * an ordinary paint with no filtering. inner selects the \iglow parameters
 * instead of the \glow ones; colour and alpha are part of the inner key
 * because they are applied at composite time, unlike the outer glow whose
 * colour is painted per word. */
struct PaintPassFilter
{
    int radius;
    int strengthQ8;
    bool inner;
    unsigned int colorKey;
    int alphaKey;

    PaintPassFilter() : radius(-1), strengthQ8(256), inner(false), colorKey(0), alphaKey(0) {}
    PaintPassFilter(int r, int s) : radius(r), strengthQ8(s), inner(false), colorKey(0), alphaKey(0) {}
    PaintPassFilter(int r, int s, unsigned int c, int a) : radius(r), strengthQ8(s), inner(true), colorKey(c), alphaKey(a) {}
};
#endif

class CLine : public CAtlList<CWord*>
{
public:
    int m_width, m_ascent, m_descent, m_borderX, m_borderY;

    virtual ~CLine();

    void Compact();

#ifdef _VSMOD // patch m006. moveable vector clip
    CRect PaintShadow(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha, MOD_MOVEVC& mod_vc, REFERENCE_TIME rt);
    CRect PaintOutline(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha, MOD_MOVEVC& mod_vc, REFERENCE_TIME rt, const PaintPassFilter& filter = PaintPassFilter());
    CRect PaintBody(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha, MOD_MOVEVC& mod_vc, REFERENCE_TIME rt, const PaintPassFilter& filter = PaintPassFilter());
#else
    CRect PaintShadow(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha);
    CRect PaintOutline(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha);
    CRect PaintBody(SubPicDesc& spd, CRect& clipRect, BYTE* pAlphaMask, CPoint p, CPoint org, int time, int alpha);
#endif
};

enum eftype
{
    EF_MOVE = 0,	// {\move(x1=param[0], y1=param[1], x2=param[2], y2=param[3], t1=t[0], t2=t[1])} or {\pos(x=param[0], y=param[1])}
    EF_ORG,			// {\org(x=param[0], y=param[1])}
    EF_FADE,		// {\fade(a1=param[0], a2=param[1], a3=param[2], t1=t[0], t2=t[1], t3=t[2], t4=t[3])} or {\fad(t1=t[1], t2=t[2])
    EF_BANNER,		// Banner;delay=param[0][;lefttoright=param[1];fadeawaywidth=param[2]]
    EF_SCROLL,		// Scroll up/down=param[3];top=param[0];bottom=param[1];delay=param[2][;fadeawayheight=param[4]]
#ifdef _VSMOD // patch m006. moveable vector clip
    EF_VECTCLP
#endif
};

#ifdef _VSMOD // patch m006. moveable vector clip
#define EF_NUMBEROFEFFECTS 6
#else
#define EF_NUMBEROFEFFECTS 5
#endif

class Effect
{
public:
    enum eftype type;
    int param[9];
    int t[4];
};

class CSubtitle : public CAtlList<CLine*>
{
    int GetFullWidth();
    int GetFullLineWidth(POSITION pos);
    int GetWrapWidth(POSITION pos, int maxwidth);
    CLine* GetNextLine(POSITION& pos, int maxwidth);

public:
    int m_scrAlignment;
    int m_wrapStyle;
    bool m_fAnimated;
    int m_relativeTo;

    Effect* m_effects[EF_NUMBEROFEFFECTS];

    CAtlList<CWord*> m_words;

    CClipper* m_pClipper;

    CRect m_rect, m_clip;
    int m_topborder, m_bottomborder;
    bool m_clipInverse;
#ifdef _VSMOD // patch m014. feathered clip
    double m_clipFeather;
    bool m_clipExplicit;
#endif
#ifdef _VSMOD // patch m016. track matte
    /* 0 = normal event, 1 = hidden alpha matte, 2 = hidden inverse alpha matte.
     * A matte event renders into a per-layer offscreen canvas instead of the
     * frame; its opacity silhouette is captured as the matte coverage for
     * events on layer (matte layer + m_matteOffset). */
    int m_echoCount;
    double m_echoDx, m_echoDy, m_echoFalloff;
    double m_reflectStrength, m_reflectGap, m_reflectFade;
    double m_glitchIntensity, m_glitchSpeed;
    double m_rippleAmp, m_rippleFreq, m_rippleSpeed, m_rippleCx, m_rippleCy;
    double m_furAmount, m_furSpeed;
    double m_tearAmount, m_tearSeed, m_tearCount;
    double m_dissolveAmount, m_dissolveSeed, m_dissolveSize;
    double m_fillProg, m_fillDir, m_fillMode, m_fillSpeed, m_fillFeather;
    COLORREF m_fillColor;
    double m_halftoneSize, m_halftoneAngle, m_halftoneShape, m_halftoneDensity, m_halftoneSeed;
    double m_ledCols, m_ledRows, m_ledSize, m_ledShape, m_ledGlow, m_ledEdge;
    double m_pixelSize, m_pixelShape, m_pixelGap, m_pixelCols, m_pixelRows, m_pixelThreshold;
    double m_contourWidth, m_contourGap, m_contourCount;
    COLORREF m_contourColor;
    BYTE m_contourAlpha;
    double m_stripeWidth, m_stripeGap, m_stripeAngle, m_stripeCount, m_stripeMode;
    COLORREF m_stripeColor;
    BYTE m_stripeAlpha;
    double m_inkbleedAmount, m_inkbleedDir, m_inkbleedSize, m_inkbleedSpeed, m_inkbleedSeed;
    double m_smokeAmount, m_smokeAngle, m_smokeSpeed, m_smokeTurb, m_smokeSeed;
    double m_assembleAmount, m_assembleSeed, m_assembleSize;
    double m_meshAmount, m_meshCx, m_meshCy, m_meshRadius;
    double m_particlesAmount, m_particlesShape, m_particlesSize, m_particlesAngle, m_particlesSpread, m_particlesStagger, m_particlesSizeend, m_particlesFade, m_particlesSeed;
    int m_matteMode;
    int m_matteOffset;
#endif

    double m_scalex, m_scaley;

public:
    CSubtitle();
    virtual ~CSubtitle();
    virtual void Empty();

    void CreateClippers(CSize size);

    void MakeLines(CSize size, CRect marginRect);
};

class CScreenLayoutAllocator
{
    typedef struct
    {
        CRect r;
        int segment, entry, layer;
    } SubRect;

    CAtlList<SubRect> m_subrects;

public:
    virtual void Empty();

    void AdvanceToSegment(int segment, const CAtlArray<int>& sa);
    CRect AllocRect(CSubtitle* s, int segment, int entry, int layer, int collisions);
};

class CRenderedTextSubtitle : public CSimpleTextSubtitle
{
    CAtlMap<int, CSubtitle*> m_subtitleCache;

    CScreenLayoutAllocator m_sla;

    /* Rendering scratch retained for the lifetime of one subtitle instance.
     * These buffers contain no semantic state between frames; reusing their
     * capacity avoids allocating several full-frame or large ROI buffers for
     * every event/frame. Deinit releases them again. */
    struct MatteScratchBuffers
    {
        std::vector<unsigned int> pixels;
        std::vector<BYTE> coverage;
    };
    std::vector<unsigned int> m_scratchEventPixels;
    std::vector<unsigned int> m_scratchGlowCanvasPixels;
    std::vector<uint16_t> m_scratchGlowPixels;
    std::vector<uint16_t> m_scratchGlowWork;
    std::vector<uint32_t> m_scratchGlowAcc;
    std::vector<std::unique_ptr<MatteScratchBuffers> > m_matteScratchPool;
    size_t m_matteScratchUsed = 0;

    void ReleaseRenderingScratch();

    CSize m_size;
    CRect m_vidrect;

    // temp variables, used when parsing the script
    int m_time, m_delay;
    int m_animStart, m_animEnd;
    double m_animAccel;
    int m_ktype, m_kstart, m_kend;
    /* \kk typewriter parse state: character count under control, the running
     * character index across the event and the per-position centisecond
     * delays. \kk0 or no tag means inactive. */
    int m_kkCount, m_kkIndex;
    int m_flipOn, m_flipDur, m_flipStagger, m_flipDir, m_flipIndex;
    int m_cfadeOn, m_cfadeDur, m_cfadeStagger, m_cfadeMode, m_cfadeDir, m_cfadeIndex;
    int m_kkDelays[64];
    int m_nPolygon;
    int m_polygonBaselineOffset;
    STSStyle *m_pStyleOverride; // the app can decide to use this style instead of a built-in one
    bool m_doOverrideStyle;

    void ParseEffect(CSubtitle* sub, CString str);
    void ParseString(CSubtitle* sub, CStringW str, STSStyle& style);
    void ParsePolygon(CSubtitle* sub, CStringW str, STSStyle& style);
    bool ParseSSATag(CSubtitle* sub, CStringW str, STSStyle& style, STSStyle& org, bool fAnimate = false);
    bool ParseHtmlTag(CSubtitle* sub, CStringW str, STSStyle& style, STSStyle& org);

    double CalcAnimation(double dst, double src, bool fAnimate);

    CSubtitle* GetSubtitle(int entry);

protected:
    virtual void OnChanged();

public:
    CRenderedTextSubtitle(CCritSec* pLock, STSStyle *styleOverride = NULL, bool doOverride = false);
    virtual ~CRenderedTextSubtitle();

    virtual void Copy(CSimpleTextSubtitle& sts);
    virtual void Empty();

    // call to signal this RTS to ignore any of the styles and apply the given override style
    void SetOverride(bool doOverride = true, STSStyle *styleOverride = NULL)
    {
        m_doOverrideStyle = doOverride;
        if(styleOverride != NULL) m_pStyleOverride = styleOverride;
    }

public:
    bool Init(CSize size, CRect vidrect); // will call Deinit()
    void Deinit();

    /* These were the ISubPicProvider interface; they are ordinary methods
     * now. The signatures are unchanged so the render loop below and the CSRI
     * entry point did not have to move. */
    POSITION GetStartPosition(REFERENCE_TIME rt, double fps);
    POSITION GetNext(POSITION pos);
    REFERENCE_TIME GetStart(POSITION pos, double fps);
    REFERENCE_TIME GetStop(POSITION pos, double fps);
    bool IsAnimated(POSITION pos);
    HRESULT Render(SubPicDesc& spd, REFERENCE_TIME rt, double fps, RECT& bbox);
};
