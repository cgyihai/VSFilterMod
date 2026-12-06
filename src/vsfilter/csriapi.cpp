/*
 *	Copyright (C) 2007 Niels Martin Hansen
 *	http://aegisub.net/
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
#include "vsfm_version.h"
#include "../subtitles/RTS.h"

#include <limits>

/* Visibility of the csri_* entry points. On ELF and Mach-O the build hides
 * everything else, so the CSRI loader's dlsym() finds exactly the ABI
 * and none of VSFilter's internals leak into the host's symbol namespace --
 * which matters when the host is Aegisub, itself linked against libass. */
#if defined(_WIN32)
#define CSRIAPI extern "C" __declspec(dllexport)
#else
#define CSRIAPI extern "C" __attribute__((visibility("default")))
#endif
#define CSRI_OWN_HANDLES
typedef const char *csri_rend;
extern "C" struct csri_vsfilter_inst
{
    CRenderedTextSubtitle *rts;
    CCritSec *cs;
    CSize script_res;
    CSize screen_res;
    CRect video_rect;
    /* Holds a csri_pixfmt. Stored as int because this struct has to be
     * complete before csri.h is included (CSRI_OWN_HANDLES), and an
     * elaborated `enum csri_pixfmt` forward reference is an MSVC extension
     * that ISO C++ rejects. */
    int pixfmt;
    size_t readorder;
};
typedef struct csri_vsfilter_inst csri_inst;
#include "csri.h"
#include "csri/stream.h"
#ifdef _VSMOD
static csri_rend csri_vsfilter = "vsfiltermod";
#else
static csri_rend csri_vsfilter = "vsfilter";
#endif

/* No C++ exception may cross into the host: Aegisub and the frame servers
 * call these through a C ABI, and an exception unwinding out of them ends
 * the process. The parsers report malformed fields by throwing, and an
 * allocation can fail; either way the call fails as a bad script does --
 * no instance, or no subtitle drawn. */
template <typename F>
static void NoThrow(F f)
{
    try { f(); } catch(...) {}
}

static void DeleteInst(csri_inst *inst)
{
    if(!inst) return;
    delete inst->rts;
    delete inst->cs;
    delete inst;
}

static csri_inst *OpenFile(csri_rend *renderer, const char *filename, struct csri_openflag *flags)
{
    (void)renderer; (void)flags;
    if(!filename) return 0;

    /* CSRI specifies UTF-8 paths. */
    const CStringW path = UTF8To16(filename);
    if(path.IsEmpty()) return 0;

    csri_inst *inst = new csri_inst();
    inst->rts = 0;
    inst->cs = 0;
    bool ok = false;
    NoThrow([&] {
        inst->cs = new CCritSec();
        inst->rts = new CRenderedTextSubtitle(inst->cs);
        ok = inst->rts->Open(CString(path), DEFAULT_CHARSET);
    });
    if(ok)
    {
        inst->readorder = 0;
        return inst;
    }

    DeleteInst(inst);
    return 0;
}

CSRIAPI csri_inst *csri_open_file(csri_rend *renderer, const char *filename, struct csri_openflag *flags)
{
    csri_inst *inst = 0;
    NoThrow([&] { inst = OpenFile(renderer, filename, flags); });
    return inst;
}


static csri_inst *OpenMem(csri_rend *renderer, const void *data, size_t length, struct csri_openflag *flags)
{
    (void)renderer; (void)flags;
    /* Parses straight out of `data`; CSimpleTextSubtitle::Open no longer
     * spools it to a temp file first. This is the path Aegisub drives on
     * every edit. */
    csri_inst *inst = new csri_inst();
    inst->rts = 0;
    inst->cs = 0;
    bool ok = false;
    NoThrow([&] {
        inst->cs = new CCritSec();
        inst->rts = new CRenderedTextSubtitle(inst->cs);
        ok = inst->rts->Open((BYTE*)data, (int)length, DEFAULT_CHARSET, _T("CSRI memory subtitles"));
    });
    if(ok)
    {
        inst->readorder = 0;
        return inst;
    }

    DeleteInst(inst);
    return 0;
}

CSRIAPI csri_inst *csri_open_mem(csri_rend *renderer, const void *data, size_t length, struct csri_openflag *flags)
{
    csri_inst *inst = 0;
    NoThrow([&] { inst = OpenMem(renderer, data, length, flags); });
    return inst;
}


CSRIAPI void csri_close(csri_inst *inst)
{
    NoThrow([&] { DeleteInst(inst); });
}


CSRIAPI int csri_request_fmt(csri_inst *inst, const struct csri_fmt *fmt)
{
    if(!inst || !fmt) return -1;

    if(fmt->width == 0 || fmt->height == 0
       || fmt->width > (unsigned)(std::numeric_limits<int>::max)() / 4
       || fmt->height > (unsigned)(std::numeric_limits<int>::max)())
        return -1;

    // Check if pixel format is supported
    switch(fmt->pixfmt)
    {
    case CSRI_F_BGRA:
    case CSRI_F_BGR_:
    case CSRI_F_BGR:
    case CSRI_F_YUY2:
    case CSRI_F_YV12:
        inst->pixfmt = fmt->pixfmt;
        break;

    default:
        return -1;
    }
    inst->screen_res = CSize(fmt->width, fmt->height);
    inst->video_rect = CRect(0, 0, fmt->width, fmt->height);
    return 0;
}


static void Render(csri_inst *inst, struct csri_frame *frame, double time)
{
    if(!inst || !frame)
        return;

    CAutoLock renderLock(inst->cs);

    const double arbitrary_framerate = 25.0;
    SubPicDesc spd;
    spd.w = inst->screen_res.cx;
    spd.h = inst->screen_res.cy;
    switch(inst->pixfmt)
    {
    case CSRI_F_BGRA:
        if(!frame->planes[0])
            return;

        /* VSFilter's native surface is premultiplied BGR with inverted alpha
         * (255 is transparent). Render directly so CSRI composes in place
         * without converting through straight alpha. */
        spd.type = MSP_RGBA;
        spd.bpp = 32;
        spd.bits = frame->planes[0];
        spd.pitch = frame->strides[0];
        break;

    case CSRI_F_BGR_:
        spd.type = MSP_RGB32;
        spd.bpp = 32;
        spd.bits = frame->planes[0];
        spd.pitch = frame->strides[0];
        break;

    case CSRI_F_BGR:
        spd.type = MSP_RGB24;
        spd.bpp = 24;
        spd.bits = frame->planes[0];
        spd.pitch = frame->strides[0];
        break;

    case CSRI_F_YUY2:
        spd.type = MSP_YUY2;
        spd.bpp = 16;
        spd.bits = frame->planes[0];
        spd.pitch = frame->strides[0];
        break;

    case CSRI_F_YV12:
        spd.type = MSP_YV12;
        spd.bpp = 12;
        spd.bits = frame->planes[0];
        spd.bitsU = frame->planes[1];
        spd.bitsV = frame->planes[2];
        spd.pitch = frame->strides[0];
        spd.pitchUV = frame->strides[1];
        break;

    default:
        // eh?
        return;
    }
    spd.vidrect = inst->video_rect;

    CRect rendered_bbox(0, 0, 0, 0);
    inst->rts->Render(spd, (REFERENCE_TIME)(time * 10000000), arbitrary_framerate, rendered_bbox);
}

CSRIAPI void csri_render(csri_inst *inst, struct csri_frame *frame, double time)
{
    NoThrow([&] { Render(inst, frame, time); });
}


// Stream extension implementation
static csri_inst *vsfilter_init_stream(csri_rend *renderer, const void *header, size_t headerlen, struct csri_openflag *flags)
{
    return csri_open_mem(renderer, header, headerlen, flags);
}

static void PushPacket(csri_inst *inst, const void *packet, size_t packetlen, double pts_start, double pts_end)
{
    if (!inst || !inst->rts || !packet || packetlen == 0) return;

    CStringA strA((LPCSTR)packet, packetlen);
    CStringW str = UTF8To16(strA).Trim();
    
    if (str.IsEmpty()) return;

    STSEntry stse;
    int fields = (inst->rts->m_sver >= 6) ? 10 : 9;

    CAtlList<CStringW> sl;
    Explode(str, sl, ',', fields);
    if(sl.GetCount() == fields)
    {
        stse.readorder = vsfm::WcsToL(sl.RemoveHead(), NULL, 10);
        stse.layer = vsfm::WcsToL(sl.RemoveHead(), NULL, 10);
        stse.style = sl.RemoveHead();
        stse.actor = sl.RemoveHead();
        stse.marginRect.left = vsfm::WcsToL(sl.RemoveHead(), NULL, 10);
        stse.marginRect.right = vsfm::WcsToL(sl.RemoveHead(), NULL, 10);
        stse.marginRect.top = stse.marginRect.bottom = vsfm::WcsToL(sl.RemoveHead(), NULL, 10);
        if(fields == 10) stse.marginRect.bottom = vsfm::WcsToL(sl.RemoveHead(), NULL, 10);
        stse.effect = sl.RemoveHead();
        stse.str = sl.RemoveHead();
    }

    if(!stse.str.IsEmpty())
    {
        inst->rts->Add(stse.str, true, (int)(pts_start * 1000), (int)(pts_end * 1000), 
            stse.style, stse.actor, stse.effect, stse.marginRect, stse.layer, stse.readorder);
    }
}

static void vsfilter_push_packet(csri_inst *inst, const void *packet, size_t packetlen, double pts_start, double pts_end)
{
    NoThrow([&] { PushPacket(inst, packet, packetlen, pts_start, pts_end); });
}

static void vsfilter_discard(csri_inst *inst, int all)
{
    NoThrow([&] { if (inst && inst->rts) {
        // VSFilter's RTS doesn't have an exact "discard" per-se for streaming,
        // but we can remove all entries if `all` is requested (similar to NewSegment).
        if (all) {
            inst->rts->RemoveAll();
            inst->rts->CreateSegments();
        }
    } });
}

static struct csri_stream_ext vsfilter_stream_ext = {
    vsfilter_init_stream,
    vsfilter_push_packet,
    vsfilter_discard
};

CSRIAPI void *csri_query_ext(csri_rend *rend, csri_ext_id extname)
{
    if (strcmp(extname, CSRI_EXT_STREAM_ASS) == 0) {
        return &vsfilter_stream_ext;
    }
    return 0;
}

// Get info for renderer
static struct csri_info csri_vsfilter_info =
{
#ifdef _DEBUG
#ifdef _VSMOD
    "vsfiltermod_textsub_debug", // name
#else
    "vsfilter_textsub_debug", // name
#endif
    "2.39", // version (assumed version number, svn revision, patchlevel)
#else
#ifdef _VSMOD
    "vsfiltermod_textsub", // name
#else
    "vsfilter_textsub", // name
#endif
    "2.39", // version (assumed version number, svn revision, patchlevel)
#endif
    // 2.38-0611 is base svn 611
    // 2.38-0611-1 is with clipfix and fax/fay patch
    // 2.38-0611-2 adds CSRI
    // 2.38-0611-3 fixes a bug in CSRI and adds fontcrash-fix and float-pos
    // 2.38-0611-4 fixes be1-dots and ugly-fade bugs and adds xbord/ybord/xshad/yshad/blur tags and extends be
    // 2.39 merges with guliverkli2 fork
#ifdef _VSMOD
    "VSFilterMod/TextSub " VSFM_VERSION " (cross-platform)", // longname
#else
    "VSFilter/TextSub (guliverkli2)", // longname
#endif
    "Gabest", // author
    "Copyright (c) 2003-2008 by Gabest and others" // copyright
};
CSRIAPI struct csri_info *csri_renderer_info(csri_rend *rend)
{
    return &csri_vsfilter_info;
}
// Only one supported, obviously
CSRIAPI csri_rend *csri_renderer_byname(const char *name, const char *specific)
{
    if(strcmp(name, csri_vsfilter_info.name))
        return 0;
    if(specific && strcmp(specific, csri_vsfilter_info.specific))
        return 0;
    return &csri_vsfilter;
}
// Still just one
CSRIAPI csri_rend *csri_renderer_default()
{
    return &csri_vsfilter;
}
// And no further
CSRIAPI csri_rend *csri_renderer_next(csri_rend *prev)
{
    return 0;
}

/* -----------------------------------------------------------------------
 * TypeSub editor integration (interface version 1).
 *
 * Self-description of the extension tags this renderer understands beyond
 * the core ASS override set. Editors (TypeSub) look this symbol up with
 * GetProcAddress/dlsym after loading the plugin and merge the table into
 * their autocompletion -- so adding a new tag here never requires an
 * editor release. The symbol is OPTIONAL: hosts must fall back to their
 * built-in table when it is absent, and renderers without extensions may
 * simply not export it.
 *
 * Returns a pointer to a static UTF-8 JSON document owned by the plugin,
 * valid for the plugin's lifetime:
 *   { "version": 1, "renderer": "<name>",
 *     "tags": [ { "name": "1img", "signature": "\1img(file[,x,y[,angle]])",
 *                 "help": "one-line description" }, ... ] }
 * --------------------------------------------------------------------- */
CSRIAPI const char *csri_typesub_tags_json(void)
{
    return R"json({
  "version": 2,
  "renderer": "vsfiltermod-cgyihai",
  "tags": [
    {
      "name": "1img",
      "signature": "\\1img(file[,x,y[,angle]])",
      "help": "主体填充位图（路径相对字幕文件）"
    },
    {
      "name": "2img",
      "signature": "\\2img(file[,x,y[,angle]])",
      "help": "边框填充位图"
    },
    {
      "name": "3img",
      "signature": "\\3img(file[,x,y[,angle]])",
      "help": "阴影填充位图"
    },
    {
      "name": "4img",
      "signature": "\\4img(file[,x,y[,angle]])",
      "help": "次要填充位图"
    },
    {
      "name": "imgscale",
      "signature": "\\imgscale(sx[,sy])",
      "help": "位图填充缩放；sy 省略时等于 sx，\\imgscale0 恢复 1:1"
    },
    {
      "name": "5img",
      "signature": "\\5img(file[,x,y])",
      "help": "主体填充位图拉伸铺满整行（长宽比变形）"
    },
    {
      "name": "6img",
      "signature": "\\6img(file[,x,y])",
      "help": "主体填充位图等比覆盖整行（居中裁剪溢出）"
    },
    {
      "name": "7img",
      "signature": "\\7img(file[,x,y])",
      "help": "主体填充位图等比适配整行（居中留白透明）"
    },
    {
      "name": "hue",
      "signature": "\\hue(deg)",
      "help": "色相旋转（度），0关闭"
    },
    {
      "name": "posterize",
      "signature": "\\posterize(levels)",
      "help": "色阶断裂量化级数，0/1关闭"
    },
    {
      "name": "crt",
      "signature": "\\crt([mask[,scanline]])",
      "help": "CRT荫罩条纹与扫描线，百分比强度，0关闭"
    },
    {
      "name": "reflect",
      "signature": "\\reflect([strength[,gap[,fade]]])",
      "help": "文字倒影，强度%/间隙像素/渐隐长度，0关闭"
    },
    {
      "name": "grain",
      "signature": "\\grain([amount])",
      "help": "胶片颗粒噪点，百分比强度，0关闭"
    },
    {
      "name": "erode",
      "signature": "\\erode([amount[,seed]])",
      "help": "虫咬侵蚀挖空，阈值百分比/种子，0关闭"
    },
    {
      "name": "glitch",
      "signature": "\\glitch([intensity[,speed]])",
      "help": "信号干扰切片错位与断行，强度%/跳变速度，0关闭"
    },
    {
      "name": "path",
      "signature": "\\path(drawing)",
      "help": "路径文字，沿 ASS 矢量绘图路径排布（m/l/b 命令，输出像素坐标），空参数关闭"
    },
    {
      "name": "cyl",
      "signature": "\\cyl(radius[,angle[,speed]])",
      "help": "圆柱曲面文字，半径输出像素/起始角度/转速度每秒，0关闭"
    },
    {
      "name": "particles",
      "signature": "\\particles([amount[,shape[,size[,angle[,spread[,stagger[,sizeend[,fade[,seed]]]]]]]]])",
      "help": "粒子系统：方块/圆形/星形/三角粒子汇聚消散，方向/大小/消失时间可调"
    },
    {
      "name": "mesh",
      "signature": "\\mesh([amount[,cx,cy[,radius]]])",
      "help": "径向透镜扭曲：正值凸镜放大负值捏缩，cx/cy 中心 UV，radius 半径像素"
    },
    {
      "name": "tear",
      "signature": "\\tear([amount[,seed[,count]]])",
      "help": "纸片撕裂：count 条锯齿噪缝切成 count+1 片扇形分离 amount 像素，0 闭合，t 可动画"
    },
    {
      "name": "dissolve",
      "signature": "\\dissolve([amount[,seed[,size]]])",
      "help": "块状消散：方块按噪声顺序消失 amount 百分比，size 块边长像素"
    },
    {
      "name": "assemble",
      "signature": "\\assemble([amount[,seed[,size]]])",
      "help": "碎片聚散：网格碎片噪声散射 amount 像素，动画到 0 即聚拢"
    },
    {
      "name": "ripple",
      "signature": "\\ripple([amp[,freq[,speed[,cx,cy]]]])",
      "help": "水波纹水平剪切，幅度/波长像素/波速每秒，0关闭"
    },
    {
      "name": "fur",
      "signature": "\\fur([amount[,speed]])",
      "help": "毛边噪声位移，幅度像素/噪声步进每秒，0关闭"
)json"
    R"json(    },
    {
      "name": "kk",
      "signature": "\\kk(charcount[,d1[,d2...]])",
      "help": "打字机逐字显现；延迟单位厘秒累积，空缺默认100"
    },
    {
      "name": "fill",
      "signature": "\\fill([prog[,dir[,mode[,speed[,feather]]]]])",
      "help": "方向填充：扫色/显现，dir上下左右，speed自动进度，feather柔边"
    },
    {
      "name": "flip",
      "signature": "\\flip([dur[,stagger[,dir]]])",
      "help": "逐字翻正入场；dur/stagger厘秒，dir 0左1右2上3下"
    },
    {
      "name": "cfade",
      "signature": "\\cfade([dur[,stagger[,mode[,dir]]]])",
      "help": "逐字淡入/淡出；mode 0入1出，dir 0左到右1右到左"
    },
    {
      "name": "halftone",
      "signature": "\\halftone(size[,angle[,shape[,density[,seed]]]])",
      "help": "打印半色调网点；size点距px，angle角度，shape 0圆1方2菱3线，density密度%"
    },
    {
      "name": "inkbleed",
      "signature": "\\inkbleed(amount[,dir[,size[,speed[,seed]]]])",
      "help": "水墨晕染；amount半径px，dir触须方向，size噪声尺度，speed自动扩散px/s"
    },
    {
      "name": "smoke",
      "signature": "\\smoke(amount[,angle[,speed[,turb[,seed]]]])",
      "help": "烟雾消散/汇聚；amount消散%，angle风向，speed风速，turb湍流px，\t动画amount"
    },
    {
      "name": "ishad",
      "signature": "\\ishad(depth[,angle[,dist[,soft]]])",
      "help": "内阴影；depth深度%，angle方向，dist距离px，soft柔和px"
    },
    {
      "name": "1vc",
      "signature": "\\1vc(&Hc1&,&Hc2&,&Hc3&,&Hc4&)",
      "help": "主体四角渐变色"
    },
    {
      "name": "2vc",
      "signature": "\\2vc(&Hc1&,&Hc2&,&Hc3&,&Hc4&)",
      "help": "边框四角渐变色"
    },
    {
      "name": "3vc",
      "signature": "\\3vc(&Hc1&,&Hc2&,&Hc3&,&Hc4&)",
      "help": "阴影四角渐变色"
    },
    {
      "name": "4vc",
      "signature": "\\4vc(&Hc1&,&Hc2&,&Hc3&,&Hc4&)",
      "help": "次要四角渐变色"
    },
    {
      "name": "1va",
      "signature": "\\1va(&Ha1&,&Ha2&,&Ha3&,&Ha4&)",
      "help": "主体四角渐变透明度"
    },
    {
      "name": "2va",
      "signature": "\\2va(&Ha1&,&Ha2&,&Ha3&,&Ha4&)",
      "help": "边框四角渐变透明度"
    },
    {
      "name": "3va",
      "signature": "\\3va(&Ha1&,&Ha2&,&Ha3&,&Ha4&)",
      "help": "阴影四角渐变透明度"
    },
    {
      "name": "4va",
      "signature": "\\4va(&Ha1&,&Ha2&,&Ha3&,&Ha4&)",
      "help": "次要四角渐变透明度"
    },
    {
      "name": "glow",
      "signature": "\\glow(radius[,strength])",
      "help": "文字发光；\\glow20 是半径 20 的简写"
    },
    {
      "name": "rgb",
      "signature": "\\rgb(distance)",
      "help": "RGB 色差分离；\\rgb4 是偏移 4 像素的简写"
    },
    {
      "name": "vgrad",
      "signature": "\\vgrad(angle)",
      "help": "任意角度渐变：配合 \\1vc 使用，前两个颜色为起止色"
    },
    {
      "name": "rgrad",
      "signature": "\\rgrad(scale[,cx,cy])",
      "help": "径向渐变：配合 \\1vc 使用，中心色向边缘色辐射；\\rgrad1 简写，\\rgrad0 关闭"
    },
    {
      "name": "glowc",
      "signature": "\\glowc&HBBGGRR&",
      "help": "发光颜色覆盖（默认跟随主要颜色）"
    },
    {
      "name": "glowa",
      "signature": "\\glowa&HAA&",
      "help": "发光透明度覆盖（00 不透明 FF 透明）"
    },
    {
      "name": "iglow",
      "signature": "\\iglow(radius[,strength])",
      "help": "内发光；\\iglow8 是半径 8 的简写；配套 \\iglowc/\\iglowa"
    },
    {
      "name": "mblur",
      "signature": "\\mblur(angle,length)",
      "help": "方向动态模糊；\\mblur45,10 沿 45 度拖尾 10 像素"
    },
    {
      "name": "bevel",
      "signature": "\\bevel(size[,strength])",
      "help": "斜面浮雕；\\bevel2 是尺寸 2 的简写"
    },
    {
      "name": "matte",
)json"
    R"json(      "signature": "\\matte[offset]",
      "help": "轨道遮罩；事件隐藏并作为 layer+offset 层的剪影遮罩，默认 +1"
    },
    {
      "name": "imatte",
      "signature": "\\imatte[offset]",
      "help": "反向轨道遮罩；遮罩外部可见"
    },
    {
      "name": "arc",
      "signature": "\\arc(radius[,angle])",
      "help": "弧形文字；文字沿以圆心为 \\pos 的圆周排列，\\arc0 关闭"
    },
    {
      "name": "mgrad",
      "signature": "\\mgrad(c1,c2[,c3,...])",
      "help": "多色渐变；2-8 个 ASS 十六进制色标沿 vgrad 角度或 rgrad 径向均布，未设置时水平，\\mgrad0 关闭"
    },
    {
      "name": "persp",
      "signature": "\\persp(dist)",
      "help": "真透视相机距离（输出像素）；frx/fry 旋转的投影距离，小距离强透视缩短，\\persp0 恢复默认"
    },
    {
      "name": "shadblur",
      "signature": "\\shadblur(radius)",
      "help": "阴影独立羽化；与 \\blur 加算，仅作用阴影层，\\shadblur0 关闭"
    },
    {
      "name": "bordblur",
      "signature": "\\bordblur(radius)",
      "help": "描边独立羽化；与 \\blur 加算，仅作用描边层，\\bordblur0 关闭"
    },
    {
      "name": "pin",
      "signature": "\\pin(x1,y1,x2,y2,x3,y3,x4,y4)",
      "help": "四角钉扎透视；行布局盒四角（自左上顺时针）映射到输出像素四角点，\\pin0 关闭"
    },
    {
      "name": "warp",
      "signature": "\\warp(x0,y0,x1,y1,cols,rows,nx1,ny1,...)",
      "help": "网格形变（布料/皮肤跟踪）；参考矩形 x0,y0,x1,y1 铺 cols×rows 网格，各节点（行优先，输出像素）给出本帧位置，字形按所在网格单元双线性搬运，\\warp0 关闭"
    },
    {
      "name": "led",
      "signature": "\\led(cols,rows[,size[,shape[,glow[,edge]]]])",
      "help": "LED 灯珠矩阵；cols/rows 为横向/竖向灯珠数量，size 灯珠直径 px（0/auto），shape 0 圆/1 方，glow 光晕半径（省略自动、0 关闭），edge 灯珠边缘柔化px（0硬边），\\led0 关闭"
    },
    {
      "name": "pixel",
      "signature": "\\pixel(size[,shape[,gap[,cols[,rows[,threshold]]]]])",
      "help": "像素化点阵；size 像素块边长/直径 px，shape 0 圆/1 方（默认方），gap 间距 px，cols/rows 横/竖数量（0 自动），threshold 点亮覆盖率%，\\pixel0 关闭"
    },
    {
      "name": "contour",
      "signature": "\\contour(width[,gap[,count]])",
      "help": "循环轮廓线条；width线宽px，gap间距px，count数量（0不限），\\contour0关闭"
    },
    {
      "name": "stripe",
      "signature": "\\stripe(width[,gap[,angle[,count[,mode]]]])",
      "help": "平行线填充；width线宽，gap间距，angle方向，count数量（0不限），mode 0透明间隙/1副色垫底（支持\\2a透明度）"
    },
    {
      "name": "wave",
      "signature": "\\wave(amp,freq[,phase])",
      "help": "波浪文字；字形沿正弦基线排布并随切线旋转，amp/freq 输出像素、phase 度数，\\wave0 关闭"
    },
    {
      "name": "extrude",
      "signature": "\\extrude(depth[,angle[,color[,fade]]])",
      "help": "立体挤出：angle 方向可调，color 独立挤出色（默认阴影色），fade 远端亮度百分比渐变"
    },
    {
      "name": "echo",
      "signature": "\\echo(count,dx,dy[,falloff])",
      "help": "残影拖尾；事件按步进偏移逐副本合成并逐层衰减，\\echo0 关闭"
    },
    {
      "name": "clipf",
      "signature": "\\clipf(radius)",
      "help": "羽化裁剪；\\clipf15 柔化矩形/矢量裁剪边缘"
    },
    {
      "name": "jitter",
      "signature": "\\jitter(left,right,up,down,period[,seed])",
      "help": "逐帧随机抖动"
    },
    {
      "name": "distort",
      "signature": "\\distort(x1,y1,x2,y2,x3,y3)",
      "help": "三点双线性扭曲变形"
    },
    {
      "name": "mover",
      "signature": "\\mover(x1,y1,x2,y2,alp1,alp2,r1,r2[,t1,t2])",
      "help": "径向位移（半径+透明度渐变）"
    },
    {
      "name": "moves3",
      "signature": "\\moves3(x1,y1,x2,y2,x3,y3[,t1,t2])",
      "help": "二次贝塞尔曲线移动"
    },
    {
      "name": "moves4",
)json"
    R"json(      "signature": "\\moves4(x1,y1,x2,y2,x3,y3,x4,y4[,t1,t2])",
      "help": "三次贝塞尔曲线移动"
    },
    {
      "name": "movevc",
      "signature": "\\movevc(x1,y1[,x2,y2[,t1,t2]])",
      "help": "移动矢量裁剪"
    },
    {
      "name": "rnd",
      "signature": "\\rnd(val)",
      "help": "逐字随机偏移（xyz 同时）"
    },
    {
      "name": "rndx",
      "signature": "\\rndx(val)",
      "help": "逐字随机 X 偏移"
    },
    {
      "name": "rndy",
      "signature": "\\rndy(val)",
      "help": "逐字随机 Y 偏移"
    },
    {
      "name": "rndz",
      "signature": "\\rndz(val)",
      "help": "逐字随机 Z 偏移"
    },
    {
      "name": "z",
      "signature": "\\z(val)",
      "help": "Z 轴深度"
    },
    {
      "name": "frs",
      "signature": "\\frs(deg)",
      "help": "字符自身朝向旋转"
    },
    {
      "name": "fsc",
      "signature": "\\fsc(pct)",
      "help": "等比缩放（x/y 同时）"
    }
  ],
  "effect_categories": [
    {
      "id": "color",
      "label": "颜色",
      "label_en": "Color"
    },
    {
      "id": "stylize",
      "label": "风格化",
      "label_en": "Stylize"
    },
    {
      "id": "fill",
      "label": "填充",
      "label_en": "Fill"
    },
    {
      "id": "distort",
      "label": "扭曲",
      "label_en": "Distort"
    },
    {
      "id": "particles",
      "label": "粒子与消散",
      "label_en": "Particles & Dissolve"
    },
    {
      "id": "motion",
      "label": "运动",
      "label_en": "Motion"
    },
    {
      "id": "transition",
      "label": "转场",
      "label_en": "Transition"
    },
    {
      "id": "utility",
      "label": "工具",
      "label_en": "Utility"
    }
  ],
  "effects": [
    {
      "id": "glow",
      "label": "辉光",
      "label_en": "Glow",
      "category": "stylize",
      "desc": "文字外发光",
      "desc_en": "Outer glow around text",
      "preset": [
        4,
        1
      ],
      "params": [
        {
          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "strength",
          "label": "强度",
          "label_en": "Strength",
          "type": "float",
          "optional": true,
          "default": 1.0,
          "min": 0,
          "max": 8,
          "step": 0.1,
          "decimals": 2,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "hue",
      "label": "色相旋转",
      "label_en": "Hue Rotate",
      "category": "color",
      "desc": "整体色相旋转，0 为关闭",
      "desc_en": "Rotate hue of all colors, 0 disables",
      "preset": [
        30
      ],
      "params": [
        {
          "id": "deg",
          "label": "角度",
          "label_en": "Degrees",
          "type": "angle",
          "required": true,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "crt",
      "label": "CRT 屏幕",
      "label_en": "CRT Screen",
      "category": "stylize",
      "desc": "CRT 荫罩条纹与扫描线",
      "desc_en": "CRT aperture grille stripes and scanlines",
      "preset": [
        60,
        40
      ],
      "params": [
        {
          "id": "mask",
          "label": "荫罩强度",
          "label_en": "Mask",
          "type": "percent",
          "required": true,
          "default": 60,
          "min": 0,
          "max": 100,
          "step": 1,
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "scanline",
          "label": "扫描线强度",
          "label_en": "Scanline",
          "type": "percent",
)json"
    R"json(          "optional": true,
          "default": 0,
          "min": 0,
          "max": 100,
          "step": 1,
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "1img",
      "label": "主体贴图",
      "label_en": "Body Bitmap Fill",
      "category": "fill",
      "desc": "用位图填充文字主体（路径相对字幕文件）",
      "desc_en": "Fill text body with a bitmap (path relative to subtitle file)",
      "params": [
        {
          "id": "file",
          "label": "位图文件",
          "label_en": "Bitmap",
          "type": "file",
          "required": true,
          "filters": [
            "png",
            "jpg",
            "jpeg",
            "bmp"
          ]
        },
        {
          "id": "x",
          "label": "X 偏移",
          "label_en": "X Offset",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -500,
          "max": 500,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "y",
          "label": "Y 偏移",
          "label_en": "Y Offset",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -500,
          "max": 500,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "flip",
      "label": "逐字翻转",
      "label_en": "Char Flip",
      "category": "motion",
      "desc": "字符逐个翻入",
      "desc_en": "Characters flip in one at a time",
      "preset": [
        30,
        15,
        0
      ],
      "params": [
        {
          "id": "dur",
          "label": "单字时长",
          "label_en": "Duration",
          "type": "int",
          "required": true,
          "default": 30,
          "min": 1,
          "max": 200,
          "step": 1,
          "unit": "cs",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "stagger",
          "label": "间隔",
          "label_en": "Stagger",
          "type": "int",
          "optional": true,
          "default": 15,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "cs",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "dir",
          "label": "方向",
          "label_en": "Direction",
          "type": "enum",
          "optional": true,
          "default": 0,
          "options": [
            {
              "value": 0,
              "label": "向左",
              "label_en": "Left"
            },
            {
              "value": 1,
              "label": "向右",
              "label_en": "Right"
            },
            {
              "value": 2,
              "label": "向上",
              "label_en": "Up"
            },
            {
              "value": 3,
              "label": "向下",
              "label_en": "Down"
            }
          ]
        }
      ]
    },
    {
      "id": "mgrad",
      "label": "多色渐变",
      "label_en": "Multi-stop Gradient",
      "category": "color",
      "desc": "2-8 个色标的渐变填充，沿渐变方向均布",
      "desc_en": "2-8 color stops evenly spaced along the gradient direction",
      "preset": [
        "&HFFFFFF",
        "&H000000"
      ],
      "params": [
        {
          "id": "stops",
          "label": "色标",
          "label_en": "Stops",
          "type": "variadic",
          "required": true,
          "item": {
            "type": "color"
          },
          "min_items": 2,
          "max_items": 8
        }
      ]
    },
    {
      "id": "particles",
      "label": "粒子飞散",
      "label_en": "Particles",
      "category": "particles",
      "desc": "文字散落为粒子，amount 为 0 时聚拢成形",
)json"
    R"json(      "desc_en": "Scatter text into particles; amount 0 means fully formed",
      "preset": [
        60,
        0,
        4,
        90,
        60,
        50,
        2,
        30,
        0
      ],
      "params": [
        {
          "id": "amount",
          "label": "飞散量",
          "label_en": "Amount",
          "type": "float",
          "required": true,
          "default": 60,
          "min": -200,
          "max": 200,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "shape",
          "label": "粒子形状",
          "label_en": "Shape",
          "type": "enum",
          "optional": true,
          "default": 0,
          "options": [
            {
              "value": 0,
              "label": "方形",
              "label_en": "Square"
            },
            {
              "value": 1,
              "label": "圆形",
              "label_en": "Circle"
            },
            {
              "value": 2,
              "label": "星形",
              "label_en": "Star"
            },
            {
              "value": 3,
              "label": "三角",
              "label_en": "Triangle"
            }
          ]
        },
        {
          "id": "size",
          "label": "粒子大小",
          "label_en": "Size",
          "type": "float",
          "optional": true,
          "default": 4.0,
          "min": 1,
          "max": 50,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "飞散方向",
          "label_en": "Angle",
          "type": "angle",
          "optional": true,
          "default": 90.0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "spread",
          "label": "扩散角",
          "label_en": "Spread",
          "type": "angle",
          "optional": true,
          "default": 60.0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "stagger",
          "label": "消散错开",
          "label_en": "Stagger",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "sizeend",
          "label": "末端大小",
          "label_en": "End Size",
          "type": "float",
          "optional": true,
          "default": 2.0,
          "min": 0,
          "max": 50,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "fade",
          "label": "渐隐窗口",
          "label_en": "Fade",
          "type": "float",
          "optional": true,
          "default": 30.0,
          "min": 0,
          "max": 100,
          "step": 1,
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 9999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "pin",
      "label": "四角钉扎",
      "label_en": "Corner Pin",
      "category": "distort",
      "desc": "四角定点透视变形（输出像素坐标）",
      "desc_en": "Pin the four corners to arbitrary positions (output pixels)",
      "params": [
        {
          "id": "p1",
          "label": "左上",
          "label_en": "Top Left",
          "type": "point",
          "required": true,
)json"
    R"json(          "default": 0,
          "decimals": 1
        },
        {
          "id": "p2",
          "label": "右上",
          "label_en": "Top Right",
          "type": "point",
          "required": true,
          "default": 0,
          "decimals": 1
        },
        {
          "id": "p3",
          "label": "右下",
          "label_en": "Bottom Right",
          "type": "point",
          "required": true,
          "default": 0,
          "decimals": 1
        },
        {
          "id": "p4",
          "label": "左下",
          "label_en": "Bottom Left",
          "type": "point",
          "required": true,
          "default": 0,
          "decimals": 1
        }
      ]
    },
    {
      "id": "2img",
      "label": "边框贴图",
      "label_en": "Border bitmap fill",
      "category": "fill",
      "desc": "边框贴图，路径相对字幕文件",
      "desc_en": "Border bitmap fill (path relative to subtitle)",
      "preset": [],
      "params": [
        {
          "id": "file",
          "label": "位图文件",
          "label_en": "Bitmap",
          "type": "file",
          "required": true
        },
        {
          "id": "x",
          "label": "偏移 X",
          "label_en": "Offset X",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "y",
          "label": "偏移 Y",
          "label_en": "Offset Y",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "旋转",
          "label_en": "Rotation",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "3img",
      "label": "阴影贴图",
      "label_en": "Shadow bitmap fill",
      "category": "fill",
      "desc": "阴影贴图，路径相对字幕文件",
      "desc_en": "Shadow bitmap fill (path relative to subtitle)",
      "preset": [],
      "params": [
        {
          "id": "file",
          "label": "位图文件",
          "label_en": "Bitmap",
          "type": "file",
          "required": true
        },
        {
          "id": "x",
          "label": "偏移 X",
          "label_en": "Offset X",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "y",
          "label": "偏移 Y",
          "label_en": "Offset Y",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "旋转",
          "label_en": "Rotation",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "4img",
      "label": "次要贴图",
      "label_en": "Secondary bitmap fill",
      "category": "fill",
      "desc": "次要贴图，路径相对字幕文件",
      "desc_en": "Secondary bitmap fill (path relative to subtitle)",
      "preset": [],
      "params": [
        {
          "id": "file",
          "label": "位图文件",
)json"
    R"json(          "label_en": "Bitmap",
          "type": "file",
          "required": true
        },
        {
          "id": "x",
          "label": "偏移 X",
          "label_en": "Offset X",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "y",
          "label": "偏移 Y",
          "label_en": "Offset Y",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "旋转",
          "label_en": "Rotation",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "5img",
      "label": "拉伸贴图",
      "label_en": "Stretch bitmap",
      "category": "fill",
      "desc": "拉伸贴图",
      "desc_en": "Stretch bitmap",
      "preset": [],
      "params": [
        {
          "id": "file",
          "label": "位图文件",
          "label_en": "Bitmap",
          "type": "file",
          "required": true
        },
        {
          "id": "x",
          "label": "偏移 X",
          "label_en": "Offset X",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "y",
          "label": "偏移 Y",
          "label_en": "Offset Y",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "6img",
      "label": "覆盖贴图",
      "label_en": "Cover bitmap",
      "category": "fill",
      "desc": "覆盖贴图",
      "desc_en": "Cover bitmap",
      "preset": [],
      "params": [
        {
          "id": "file",
          "label": "位图文件",
          "label_en": "Bitmap",
          "type": "file",
          "required": true
        },
        {
          "id": "x",
          "label": "偏移 X",
          "label_en": "Offset X",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "y",
          "label": "偏移 Y",
          "label_en": "Offset Y",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "7img",
      "label": "适配贴图",
      "label_en": "Contain bitmap",
      "category": "fill",
      "desc": "适配贴图",
      "desc_en": "Contain bitmap",
      "preset": [],
      "params": [
        {
          "id": "file",
          "label": "位图文件",
          "label_en": "Bitmap",
          "type": "file",
          "required": true
        },
        {
          "id": "x",
          "label": "偏移 X",
          "label_en": "Offset X",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "y",
)json"
    R"json(          "label": "偏移 Y",
          "label_en": "Offset Y",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -2000,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "imgscale",
      "label": "位图缩放",
      "label_en": "Bitmap Scale",
      "category": "fill",
      "desc": "位图填充缩放，0 关闭",
      "desc_en": "Bitmap fill scale, 0 disables",
      "preset": [
        100
      ],
      "params": [
        {
          "id": "sx",
          "label": "缩放 X",
          "label_en": "Scale X",
          "type": "percent",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "sy",
          "label": "缩放 Y",
          "label_en": "Scale Y",
          "type": "percent",
          "optional": true,
          "default": 100,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "1vc",
      "label": "主体四角渐变",
      "label_en": "Primary corner gradient",
      "category": "color",
      "desc": "四角渐变色",
      "desc_en": "Four-corner gradient colors",
      "preset": [
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF"
      ],
      "params": [
        {
          "id": "c1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "color",
          "required": true
        },
        {
          "id": "c3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "color",
          "required": true
        }
      ]
    },
    {
      "id": "1va",
      "label": "主体四角透明度",
      "label_en": "Primary corner alpha",
      "category": "color",
      "desc": "四角渐变透明度（&HAA& 十六进制）",
      "desc_en": "Four-corner alpha gradient (hex)",
      "preset": [
        "&H00",
        "&H00",
        "&H00",
        "&H00"
      ],
      "params": [
        {
          "id": "a1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "string",
          "required": true
        },
        {
          "id": "a3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "string",
          "required": true
        }
      ]
    },
    {
      "id": "2vc",
      "label": "边框四角渐变",
      "label_en": "Border corner gradient",
      "category": "color",
      "desc": "四角渐变色",
      "desc_en": "Four-corner gradient colors",
      "preset": [
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF"
      ],
      "params": [
        {
          "id": "c1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "color",
          "required": true
        },
        {
          "id": "c3",
          "label": "左下",
)json"
    R"json(          "label_en": "Bottom-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "color",
          "required": true
        }
      ]
    },
    {
      "id": "2va",
      "label": "边框四角透明度",
      "label_en": "Border corner alpha",
      "category": "color",
      "desc": "四角渐变透明度（&HAA& 十六进制）",
      "desc_en": "Four-corner alpha gradient (hex)",
      "preset": [
        "&H00",
        "&H00",
        "&H00",
        "&H00"
      ],
      "params": [
        {
          "id": "a1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "string",
          "required": true
        },
        {
          "id": "a3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "string",
          "required": true
        }
      ]
    },
    {
      "id": "3vc",
      "label": "阴影四角渐变",
      "label_en": "Shadow corner gradient",
      "category": "color",
      "desc": "四角渐变色",
      "desc_en": "Four-corner gradient colors",
      "preset": [
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF"
      ],
      "params": [
        {
          "id": "c1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "color",
          "required": true
        },
        {
          "id": "c3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "color",
          "required": true
        }
      ]
    },
    {
      "id": "3va",
      "label": "阴影四角透明度",
      "label_en": "Shadow corner alpha",
      "category": "color",
      "desc": "四角渐变透明度（&HAA& 十六进制）",
      "desc_en": "Four-corner alpha gradient (hex)",
      "preset": [
        "&H00",
        "&H00",
        "&H00",
        "&H00"
      ],
      "params": [
        {
          "id": "a1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "string",
          "required": true
        },
        {
          "id": "a3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "string",
          "required": true
        }
      ]
    },
    {
      "id": "4vc",
      "label": "次要四角渐变",
      "label_en": "Secondary corner gradient",
      "category": "color",
      "desc": "四角渐变色",
      "desc_en": "Four-corner gradient colors",
      "preset": [
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF",
        "&HFFFFFF"
      ],
      "params": [
        {
          "id": "c1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "color",
          "required": true
        },
        {
)json"
    R"json(          "id": "c3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "color",
          "required": true
        },
        {
          "id": "c4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "color",
          "required": true
        }
      ]
    },
    {
      "id": "4va",
      "label": "次要四角透明度",
      "label_en": "Secondary corner alpha",
      "category": "color",
      "desc": "四角渐变透明度（&HAA& 十六进制）",
      "desc_en": "Four-corner alpha gradient (hex)",
      "preset": [
        "&H00",
        "&H00",
        "&H00",
        "&H00"
      ],
      "params": [
        {
          "id": "a1",
          "label": "左上",
          "label_en": "Top-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a2",
          "label": "右上",
          "label_en": "Top-right",
          "type": "string",
          "required": true
        },
        {
          "id": "a3",
          "label": "左下",
          "label_en": "Bottom-left",
          "type": "string",
          "required": true
        },
        {
          "id": "a4",
          "label": "右下",
          "label_en": "Bottom-right",
          "type": "string",
          "required": true
        }
      ]
    },
    {
      "id": "posterize",
      "label": "色阶断裂",
      "label_en": "Posterize",
      "category": "color",
      "desc": "色阶量化级数，0/1 关闭",
      "desc_en": "Color banding levels, 0/1 off",
      "preset": [
        4
      ],
      "params": [
        {
          "id": "levels",
          "label": "级数",
          "label_en": "Levels",
          "type": "int",
          "required": true,
          "min": 0,
          "max": 64,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "vgrad",
      "label": "角度渐变",
      "label_en": "Angle Gradient",
      "category": "color",
      "desc": "任意角度渐变，配合四角渐变色",
      "desc_en": "Angled gradient with corner colors",
      "preset": [
        0
      ],
      "params": [
        {
          "id": "angle",
          "label": "角度",
          "label_en": "Angle",
          "type": "angle",
          "required": true,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "rgrad",
      "label": "径向渐变",
      "label_en": "Radial Gradient",
      "category": "color",
      "desc": "径向渐变，中心色向边缘辐射",
      "desc_en": "Radial gradient",
      "preset": [
        100
      ],
      "params": [
        {
          "id": "scale",
          "label": "缩放",
          "label_en": "Scale",
          "type": "percent",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "cx",
          "label": "中心 X",
          "label_en": "Center X",
          "type": "float",
          "optional": true,
          "default": 0.5,
          "min": 0,
          "max": 1,
          "step": 0.05,
          "decimals": 2,
          "widget": "slider"
        },
        {
          "id": "cy",
          "label": "中心 Y",
          "label_en": "Center Y",
          "type": "float",
          "optional": true,
          "default": 0.5,
          "min": 0,
          "max": 1,
          "step": 0.05,
          "decimals": 2,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "rgb",
      "label": "RGB 色差",
      "label_en": "RGB Split",
      "category": "stylize",
      "desc": "RGB 通道错位分离",
      "desc_en": "RGB channel separation",
      "preset": [
        4
      ],
      "params": [
        {
)json"
    R"json(          "id": "distance",
          "label": "偏移距离",
          "label_en": "Distance",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 50,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "reflect",
      "label": "倒影",
      "label_en": "Reflection",
      "category": "stylize",
      "desc": "文字倒影",
      "desc_en": "Text reflection",
      "preset": [
        60
      ],
      "params": [
        {
          "id": "strength",
          "label": "强度",
          "label_en": "Strength",
          "type": "percent",
          "optional": true,
          "default": 60,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "gap",
          "label": "间隙",
          "label_en": "Gap",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "fade",
          "label": "渐隐",
          "label_en": "Fade",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "grain",
      "label": "胶片颗粒",
      "label_en": "Film Grain",
      "category": "stylize",
      "desc": "噪点颗粒",
      "desc_en": "Film grain noise",
      "preset": [
        30
      ],
      "params": [
        {
          "id": "amount",
          "label": "强度",
          "label_en": "Amount",
          "type": "percent",
          "optional": true,
          "default": 30,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "erode",
      "label": "虫咬侵蚀",
      "label_en": "Erode",
      "category": "stylize",
      "desc": "侵蚀挖空",
      "desc_en": "Erosion bites",
      "preset": [
        30
      ],
      "params": [
        {
          "id": "amount",
          "label": "阈值",
          "label_en": "Amount",
          "type": "percent",
          "optional": true,
          "default": 30,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "glitch",
      "label": "信号干扰",
      "label_en": "Glitch",
      "category": "stylize",
      "desc": "切片错位与断行",
      "desc_en": "Signal glitch slices",
      "preset": [
        30
      ],
      "params": [
        {
          "id": "intensity",
          "label": "强度",
          "label_en": "Intensity",
          "type": "percent",
          "optional": true,
          "default": 30,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "speed",
          "label": "跳变速度",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 20,
          "step": 0.5,
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "halftone",
      "label": "半色调网点",
)json"
    R"json(      "label_en": "Halftone",
      "category": "stylize",
      "desc": "打印半色调网点",
      "desc_en": "Print halftone dots",
      "preset": [
        6
      ],
      "params": [
        {
          "id": "size",
          "label": "点距",
          "label_en": "Size",
          "type": "float",
          "required": true,
          "min": 2,
          "max": 60,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "角度",
          "label_en": "Angle",
          "type": "angle",
          "optional": true,
          "default": 45,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "shape",
          "label": "形状",
          "label_en": "Shape",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 3,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "density",
          "label": "密度",
          "label_en": "Density",
          "type": "percent",
          "optional": true,
          "default": 100,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "inkbleed",
      "label": "水墨晕染",
      "label_en": "Ink Bleed",
      "category": "stylize",
      "desc": "水墨晕染触须",
      "desc_en": "Ink bleed tendrils",
      "preset": [
        8
      ],
      "params": [
        {
          "id": "amount",
          "label": "半径",
          "label_en": "Amount",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "dir",
          "label": "方向",
          "label_en": "Direction",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 3,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "size",
          "label": "噪声尺寸",
          "label_en": "Noise Size",
          "type": "float",
          "optional": true,
          "default": 20,
          "min": 1,
          "max": 200,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "speed",
          "label": "速度",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 20,
          "step": 0.5,
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "ishad",
      "label": "内阴影",
      "label_en": "Inner Shadow",
      "category": "stylize",
      "desc": "内阴影",
      "desc_en": "Inner shadow",
      "preset": [
        50
      ],
      "params": [
        {
          "id": "depth",
          "label": "深度",
          "label_en": "Depth",
          "type": "percent",
          "required": true,
          "min": 0,
)json"
    R"json(          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "方向",
          "label_en": "Angle",
          "type": "angle",
          "optional": true,
          "default": 45,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "dist",
          "label": "距离",
          "label_en": "Distance",
          "type": "float",
          "optional": true,
          "default": 2,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "soft",
          "label": "柔化",
          "label_en": "Softness",
          "type": "float",
          "optional": true,
          "default": 2,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "iglow",
      "label": "内发光",
      "label_en": "Inner Glow",
      "category": "stylize",
      "desc": "内发光",
      "desc_en": "Inner glow",
      "preset": [
        8
      ],
      "params": [
        {
          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "strength",
          "label": "强度",
          "label_en": "Strength",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 8,
          "step": 0.1,
          "decimals": 2,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "mblur",
      "label": "动态模糊",
      "label_en": "Motion Blur",
      "category": "stylize",
      "desc": "方向动态模糊拖尾",
      "desc_en": "Directional motion blur",
      "preset": [
        45,
        10
      ],
      "params": [
        {
          "id": "angle",
          "label": "方向",
          "label_en": "Angle",
          "type": "angle",
          "required": true,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "length",
          "label": "长度",
          "label_en": "Length",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 200,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "bevel",
      "label": "斜面浮雕",
      "label_en": "Bevel",
      "category": "stylize",
      "desc": "斜面浮雕",
      "desc_en": "Bevel emboss",
      "preset": [
        2
      ],
      "params": [
        {
          "id": "size",
          "label": "尺寸",
          "label_en": "Size",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 20,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "strength",
          "label": "强度",
          "label_en": "Strength",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 8,
          "step": 0.1,
          "decimals": 2,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "shadblur",
      "label": "阴影羽化",
      "label_en": "Shadow Blur",
      "category": "stylize",
      "desc": "阴影独立羽化",
      "desc_en": "Shadow-only blur",
      "preset": [
        4
      ],
      "params": [
        {
)json"
    R"json(          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "bordblur",
      "label": "描边羽化",
      "label_en": "Border Blur",
      "category": "stylize",
      "desc": "描边独立羽化",
      "desc_en": "Border-only blur",
      "preset": [
        4
      ],
      "params": [
        {
          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "echo",
      "label": "残影拖尾",
      "label_en": "Echo",
      "category": "stylize",
      "desc": "偏移残影逐层衰减",
      "desc_en": "Echo trailing copies",
      "preset": [
        3,
        4,
        4
      ],
      "params": [
        {
          "id": "count",
          "label": "层数",
          "label_en": "Count",
          "type": "int",
          "required": true,
          "min": 1,
          "max": 30,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "dx",
          "label": "步进 X",
          "label_en": "Step X",
          "type": "float",
          "required": true,
          "min": -100,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "dy",
          "label": "步进 Y",
          "label_en": "Step Y",
          "type": "float",
          "required": true,
          "min": -100,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "falloff",
          "label": "衰减",
          "label_en": "Falloff",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "contour",
      "label": "循环轮廓",
      "label_en": "Contour",
      "category": "stylize",
      "desc": "循环轮廓线条",
      "desc_en": "Repeated contour lines",
      "preset": [
        1
      ],
      "params": [
        {
          "id": "width",
          "label": "线宽",
          "label_en": "Width",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 20,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "gap",
          "label": "间距",
          "label_en": "Gap",
          "type": "float",
          "optional": true,
          "default": 2,
          "min": 0,
          "max": 50,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "count",
          "label": "圈数",
          "label_en": "Count",
          "type": "int",
          "optional": true,
          "default": 3,
          "min": 1,
          "max": 20,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "stripe",
      "label": "平行线填充",
      "label_en": "Stripe",
      "category": "stylize",
      "desc": "平行线填充",
      "desc_en": "Parallel stripe fill",
      "preset": [
        2
      ],
      "params": [
        {
          "id": "width",
          "label": "线宽",
          "label_en": "Width",
          "type": "float",
          "required": true,
          "min": 0,
)json"
    R"json(          "max": 50,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "gap",
          "label": "间距",
          "label_en": "Gap",
          "type": "float",
          "optional": true,
          "default": 4,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "方向",
          "label_en": "Angle",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "count",
          "label": "线数",
          "label_en": "Count",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 100,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "mode",
          "label": "模式",
          "label_en": "Mode",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 2,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "led",
      "label": "LED 灯珠",
      "label_en": "LED Matrix",
      "category": "stylize",
      "desc": "LED 灯珠矩阵",
      "desc_en": "LED dot matrix",
      "preset": [
        20,
        12
      ],
      "params": [
        {
          "id": "cols",
          "label": "横向灯珠",
          "label_en": "Columns",
          "type": "int",
          "required": true,
          "min": 1,
          "max": 200,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "rows",
          "label": "竖向灯珠",
          "label_en": "Rows",
          "type": "int",
          "required": true,
          "min": 1,
          "max": 200,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "size",
          "label": "灯珠尺寸",
          "label_en": "Dot Size",
          "type": "float",
          "optional": true,
          "default": 0.8,
          "min": 0,
          "max": 1,
          "step": 0.05,
          "decimals": 2,
          "widget": "slider"
        },
        {
          "id": "shape",
          "label": "形状",
          "label_en": "Shape",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 2,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "glow",
          "label": "光晕",
          "label_en": "Glow",
          "type": "percent",
          "optional": true,
          "default": 30,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "edge",
          "label": "边缘",
          "label_en": "Edge",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "pixel",
      "label": "像素块",
      "label_en": "Pixel Blocks",
      "category": "stylize",
      "desc": "把文字重构为可调大小、形状、间距和数量的扁平像素块",
      "desc_en": "Rebuilds text as flat pixel blocks with adjustable size, shape, spacing and count",
      "preset": [
        4,
        1,
        1,
        0,
        0,
        20
      ],
      "params": [
        {
          "id": "size",
          "label": "像素大小",
          "label_en": "Pixel Size",
          "type": "float",
          "required": true,
          "min": 1,
          "max": 64,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "shape",
          "label": "形状",
          "label_en": "Shape",
          "type": "enum",
          "optional": true,
          "default": 1,
          "options": [
            {
              "value": 0,
              "label": "圆形",
              "label_en": "Round"
            },
            {
              "value": 1,
              "label": "方形",
              "label_en": "Square"
            }
          ]
        },
        {
          "id": "gap",
          "label": "间距",
          "label_en": "Gap",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 64,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "cols",
          "label": "横向数量",
          "label_en": "Columns",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 256,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "rows",
          "label": "竖向数量",
          "label_en": "Rows",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 256,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "threshold",
          "label": "点亮阈值",
          "label_en": "Threshold",
          "type": "percent",
          "optional": true,
          "default": 20,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "extrude",
      "label": "立体挤出",
      "label_en": "Extrude",
      "category": "stylize",
      "desc": "3D 立体挤出",
      "desc_en": "3D extrusion",
      "preset": [
        4
      ],
      "params": [
        {
          "id": "depth",
          "label": "深度",
          "label_en": "Depth",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
)json"
    R"json(          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "方向",
          "label_en": "Angle",
          "type": "angle",
          "optional": true,
          "default": 45,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "color",
          "label": "挤出色",
          "label_en": "Extrude Color",
          "type": "color",
          "optional": true,
          "default": "&H000000"
        },
        {
          "id": "fade",
          "label": "渐隐",
          "label_en": "Fade",
          "type": "percent",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "clipf",
      "label": "羽化裁剪",
      "label_en": "Feathered Clip",
      "category": "utility",
      "desc": "柔化裁剪边缘",
      "desc_en": "Feathered clip edges",
      "preset": [
        15
      ],
      "params": [
        {
          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 200,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "cyl",
      "label": "圆柱曲面",
      "label_en": "Cylinder",
      "category": "distort",
      "desc": "圆柱曲面文字",
      "desc_en": "Cylindrical text warp",
      "preset": [
        100
      ],
      "params": [
        {
          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": 1,
          "max": 2000,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "起始角度",
          "label_en": "Start Angle",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "speed",
          "label": "转速",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": -10,
          "max": 10,
          "step": 0.1,
          "unit": "°/s",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "mesh",
      "label": "径向透镜",
      "label_en": "Mesh Lens",
      "category": "distort",
      "desc": "凸镜放大/捏缩",
      "desc_en": "Radial lens distortion",
      "preset": [
        30
      ],
      "params": [
        {
          "id": "amount",
          "label": "强度",
          "label_en": "Amount",
          "type": "float",
          "optional": true,
          "default": 30,
          "min": -100,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "cx",
          "label": "中心 X",
          "label_en": "Center X",
          "type": "float",
          "optional": true,
          "default": 0.5,
          "min": 0,
          "max": 1,
          "step": 0.05,
          "decimals": 2,
          "widget": "slider"
        },
        {
          "id": "cy",
          "label": "中心 Y",
          "label_en": "Center Y",
          "type": "float",
          "optional": true,
          "default": 0.5,
          "min": 0,
          "max": 1,
          "step": 0.05,
          "decimals": 2,
          "widget": "slider"
        },
        {
          "id": "radius",
          "label": "半径",
)json"
    R"json(          "label_en": "Radius",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "tear",
      "label": "纸片撕裂",
      "label_en": "Tear",
      "category": "distort",
      "desc": "锯齿噪缝撕裂",
      "desc_en": "Paper tear slices",
      "preset": [
        50
      ],
      "params": [
        {
          "id": "amount",
          "label": "强度",
          "label_en": "Amount",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "count",
          "label": "裂口数",
          "label_en": "Count",
          "type": "int",
          "optional": true,
          "default": 3,
          "min": 1,
          "max": 20,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "ripple",
      "label": "水波纹",
      "label_en": "Ripple",
      "category": "distort",
      "desc": "水波纹水平剪切",
      "desc_en": "Water ripple shear",
      "preset": [
        5
      ],
      "params": [
        {
          "id": "amp",
          "label": "幅度",
          "label_en": "Amplitude",
          "type": "float",
          "optional": true,
          "default": 5,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "freq",
          "label": "波长",
          "label_en": "Wavelength",
          "type": "float",
          "optional": true,
          "default": 50,
          "min": 1,
          "max": 500,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "speed",
          "label": "波速",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": -10,
          "max": 10,
          "step": 0.1,
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "center",
          "label": "波心",
          "label_en": "Center",
          "type": "point",
          "optional": true,
          "default": [
            0.5,
            0.5
          ],
          "step": 1,
          "unit": "px",
          "decimals": 1
        }
      ]
    },
    {
      "id": "fur",
      "label": "毛边",
      "label_en": "Fur Edge",
      "category": "distort",
      "desc": "毛边噪声位移",
      "desc_en": "Furry noise displacement",
      "preset": [
        3
      ],
      "params": [
        {
          "id": "amount",
          "label": "幅度",
          "label_en": "Amount",
          "type": "float",
          "optional": true,
          "default": 3,
          "min": 0,
          "max": 50,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "speed",
          "label": "速度",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 20,
          "step": 0.1,
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "arc",
      "label": "弧形文字",
      "label_en": "Arc Text",
)json"
    R"json(      "category": "distort",
      "desc": "沿圆周排列，0 关闭",
      "desc_en": "Text on circular arc",
      "preset": [
        200
      ],
      "params": [
        {
          "id": "radius",
          "label": "半径",
          "label_en": "Radius",
          "type": "float",
          "required": true,
          "min": -5000,
          "max": 5000,
          "step": 5,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "起始角度",
          "label_en": "Start Angle",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "persp",
      "label": "真透视",
      "label_en": "Perspective",
      "category": "distort",
      "desc": "frx/fry 旋转的投影距离",
      "desc_en": "Perspective camera distance",
      "preset": [
        400
      ],
      "params": [
        {
          "id": "dist",
          "label": "相机距离",
          "label_en": "Distance",
          "type": "float",
          "required": true,
          "min": 1,
          "max": 5000,
          "step": 10,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "wave",
      "label": "波浪文字",
      "label_en": "Wave",
      "category": "distort",
      "desc": "正弦基线排布",
      "desc_en": "Sine-wave baseline",
      "preset": [
        5,
        50
      ],
      "params": [
        {
          "id": "amp",
          "label": "幅度",
          "label_en": "Amplitude",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "freq",
          "label": "波长",
          "label_en": "Wavelength",
          "type": "float",
          "required": true,
          "min": 1,
          "max": 500,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "phase",
          "label": "相位",
          "label_en": "Phase",
          "type": "angle",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "warp",
      "label": "网格形变",
      "label_en": "Mesh Warp",
      "category": "distort",
      "desc": "网格形变（布料/皮肤跟踪）——v1 原文编辑",
      "desc_en": "Grid mesh warp - raw edit in v1",
      "preset": [],
      "params": [
        {
          "id": "args",
          "label": "参数串",
          "label_en": "Arguments",
          "type": "string",
          "required": true
        }
      ]
    },
    {
      "id": "distort",
      "label": "三点扭曲",
      "label_en": "3-Point Distort",
      "category": "distort",
      "desc": "三点双线性扭曲",
      "desc_en": "Three-point bilinear distortion",
      "preset": [
        0,
        0,
        100,
        0,
        0,
        100
      ],
      "params": [
        {
          "id": "p1",
          "label": "点 1",
          "label_en": "Point 1",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p2",
          "label": "点 2",
          "label_en": "Point 2",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p3",
          "label": "点 3",
          "label_en": "Point 3",
          "type": "point",
)json"
    R"json(          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        }
      ]
    },
    {
      "id": "dissolve",
      "label": "块状消散",
      "label_en": "Dissolve",
      "category": "particles",
      "desc": "方块按噪声顺序消失",
      "desc_en": "Block dissolve by noise order",
      "preset": [
        50
      ],
      "params": [
        {
          "id": "amount",
          "label": "进度",
          "label_en": "Amount",
          "type": "percent",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "size",
          "label": "方块尺寸",
          "label_en": "Block Size",
          "type": "float",
          "optional": true,
          "default": 16,
          "min": 2,
          "max": 200,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "assemble",
      "label": "碎片聚散",
      "label_en": "Assemble",
      "category": "particles",
      "desc": "网格碎片散射聚合",
      "desc_en": "Fragment scatter/assemble",
      "preset": [
        100
      ],
      "params": [
        {
          "id": "amount",
          "label": "散射距离",
          "label_en": "Scatter",
          "type": "float",
          "optional": true,
          "default": 100,
          "min": 0,
          "max": 2000,
          "step": 5,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "size",
          "label": "碎片尺寸",
          "label_en": "Fragment Size",
          "type": "float",
          "optional": true,
          "default": 16,
          "min": 2,
          "max": 200,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "smoke",
      "label": "烟雾消散",
      "label_en": "Smoke",
      "category": "particles",
      "desc": "烟雾消散/汇聚",
      "desc_en": "Smoke dissolve/gather",
      "preset": [
        50
      ],
      "params": [
        {
          "id": "amount",
          "label": "消散",
          "label_en": "Amount",
          "type": "percent",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "angle",
          "label": "风向",
          "label_en": "Wind Angle",
          "type": "angle",
          "optional": true,
          "default": 90,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        },
        {
          "id": "speed",
          "label": "风速",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 20,
          "step": 0.1,
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "turb",
          "label": "湍流",
          "label_en": "Turbulence",
          "type": "percent",
          "optional": true,
)json"
    R"json(          "default": 30,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "jitter",
      "label": "随机抖动",
      "label_en": "Jitter",
      "category": "motion",
      "desc": "逐帧随机抖动",
      "desc_en": "Per-frame random jitter",
      "preset": [
        2,
        2,
        2,
        2,
        1000
      ],
      "params": [
        {
          "id": "left",
          "label": "左幅",
          "label_en": "Left",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "right",
          "label": "右幅",
          "label_en": "Right",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "up",
          "label": "上幅",
          "label_en": "Up",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "down",
          "label": "下幅",
          "label_en": "Down",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "period",
          "label": "周期",
          "label_en": "Period",
          "type": "int",
          "required": true,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "seed",
          "label": "随机种子",
          "label_en": "Seed",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 999999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "rnd",
      "label": "逐字随机",
      "label_en": "Random",
      "category": "motion",
      "desc": "逐字随机偏移",
      "desc_en": "Random per-char offset",
      "preset": [
        5
      ],
      "params": [
        {
          "id": "val",
          "label": "幅度",
          "label_en": "Amount",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "rndx",
      "label": "随机 X",
      "label_en": "Random X",
      "category": "motion",
      "desc": "随机 X偏移",
      "desc_en": "Random X per-char offset",
      "preset": [
        5
      ],
      "params": [
        {
          "id": "val",
          "label": "幅度",
          "label_en": "Amount",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "rndy",
      "label": "随机 Y",
      "label_en": "Random Y",
      "category": "motion",
      "desc": "随机 Y偏移",
      "desc_en": "Random Y per-char offset",
      "preset": [
        5
      ],
      "params": [
        {
)json"
    R"json(          "id": "val",
          "label": "幅度",
          "label_en": "Amount",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "rndz",
      "label": "随机 Z",
      "label_en": "Random Z",
      "category": "motion",
      "desc": "随机 Z偏移",
      "desc_en": "Random Z per-char offset",
      "preset": [
        5
      ],
      "params": [
        {
          "id": "val",
          "label": "幅度",
          "label_en": "Amount",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 0.5,
          "unit": "px",
          "decimals": 1,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "z",
      "label": "Z 轴深度",
      "label_en": "Z Depth",
      "category": "motion",
      "desc": "Z 轴深度",
      "desc_en": "Z-axis depth",
      "preset": [
        100
      ],
      "params": [
        {
          "id": "val",
          "label": "深度",
          "label_en": "Depth",
          "type": "float",
          "required": true,
          "min": -5000,
          "max": 5000,
          "step": 5,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "frs",
      "label": "字符朝向旋转",
      "label_en": "Char Facing",
      "category": "motion",
      "desc": "字符自身朝向旋转",
      "desc_en": "Per-character facing rotation",
      "preset": [
        45
      ],
      "params": [
        {
          "id": "deg",
          "label": "角度",
          "label_en": "Angle",
          "type": "angle",
          "required": true,
          "min": 0,
          "max": 360,
          "step": 1,
          "unit": "°",
          "decimals": 0,
          "widget": "dial"
        }
      ]
    },
    {
      "id": "fsc",
      "label": "等比缩放",
      "label_en": "Uniform Scale",
      "category": "motion",
      "desc": "x/y 同时缩放",
      "desc_en": "Uniform x/y scale",
      "preset": [
        100
      ],
      "params": [
        {
          "id": "pct",
          "label": "缩放",
          "label_en": "Scale",
          "type": "percent",
          "required": true,
          "min": 0,
          "max": 400,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "mover",
      "label": "径向位移",
      "label_en": "Radial Move",
      "category": "motion",
      "desc": "半径+透明度渐变位移",
      "desc_en": "Radial move with alpha gradient",
      "preset": [
        0,
        0,
        100,
        0,
        0,
        100,
        0,
        50
      ],
      "params": [
        {
          "id": "p1",
          "label": "起点",
          "label_en": "From",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p2",
          "label": "终点",
          "label_en": "To",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "alp1",
          "label": "起始透明度",
          "label_en": "Alpha From",
          "type": "percent",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "alp2",
          "label": "结束透明度",
          "label_en": "Alpha To",
          "type": "percent",
          "required": true,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
)json"
    R"json(        {
          "id": "r1",
          "label": "起始半径",
          "label_en": "Radius From",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 2000,
          "step": 5,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "r2",
          "label": "结束半径",
          "label_en": "Radius To",
          "type": "float",
          "required": true,
          "min": 0,
          "max": 2000,
          "step": 5,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "t1",
          "label": "开始时间",
          "label_en": "Start",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "t2",
          "label": "结束时间",
          "label_en": "End",
          "type": "int",
          "optional": true,
          "default": 1000,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "moves3",
      "label": "二次贝塞尔移动",
      "label_en": "Bezier Move 2",
      "category": "motion",
      "desc": "二次贝塞尔曲线移动",
      "desc_en": "Quadratic bezier move",
      "preset": [
        0,
        0,
        50,
        50,
        100,
        0
      ],
      "params": [
        {
          "id": "p1",
          "label": "起点",
          "label_en": "Start",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p2",
          "label": "控制点",
          "label_en": "Control",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p3",
          "label": "终点",
          "label_en": "End",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "t1",
          "label": "开始时间",
          "label_en": "Start Time",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "t2",
          "label": "结束时间",
          "label_en": "End Time",
          "type": "int",
          "optional": true,
          "default": 1000,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "moves4",
      "label": "三次贝塞尔移动",
      "label_en": "Bezier Move 3",
      "category": "motion",
      "desc": "三次贝塞尔曲线移动",
      "desc_en": "Cubic bezier move",
      "preset": [
        0,
        0,
        30,
        60,
        70,
        60,
        100,
        0
      ],
      "params": [
        {
          "id": "p1",
          "label": "起点",
          "label_en": "Start",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p2",
          "label": "控制点 1",
          "label_en": "Control 1",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p3",
          "label": "控制点 2",
          "label_en": "Control 2",
          "type": "point",
          "required": true,
          "step": 1,
)json"
    R"json(          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p4",
          "label": "终点",
          "label_en": "End",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "t1",
          "label": "开始时间",
          "label_en": "Start Time",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "t2",
          "label": "结束时间",
          "label_en": "End Time",
          "type": "int",
          "optional": true,
          "default": 1000,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "movevc",
      "label": "移动矢量裁剪",
      "label_en": "Moving Vector Clip",
      "category": "motion",
      "desc": "移动矢量裁剪",
      "desc_en": "Moving vector clip",
      "preset": [
        0,
        0
      ],
      "params": [
        {
          "id": "p1",
          "label": "起点",
          "label_en": "From",
          "type": "point",
          "required": true,
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "p2",
          "label": "终点",
          "label_en": "To",
          "type": "point",
          "optional": true,
          "default": [
            100,
            100
          ],
          "step": 1,
          "unit": "px",
          "decimals": 1
        },
        {
          "id": "t1",
          "label": "开始时间",
          "label_en": "Start Time",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "t2",
          "label": "结束时间",
          "label_en": "End Time",
          "type": "int",
          "optional": true,
          "default": 1000,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "kk",
      "label": "打字机",
      "label_en": "Typewriter",
      "category": "transition",
      "desc": "逐字显现（延迟表 v1 原文编辑）",
      "desc_en": "Typewriter per-char reveal",
      "preset": [],
      "params": [
        {
          "id": "charcount",
          "label": "字数",
          "label_en": "Characters",
          "type": "int",
          "required": true,
          "min": 1,
          "max": 999,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "delays",
          "label": "延迟表",
          "label_en": "Delays",
          "type": "string",
          "optional": true
        }
      ]
    },
    {
      "id": "fill",
      "label": "方向填充",
      "label_en": "Wipe Fill",
      "category": "transition",
      "desc": "扫色/显现填充",
      "desc_en": "Directional wipe fill",
      "preset": [
        0
      ],
      "params": [
        {
          "id": "prog",
          "label": "进度",
          "label_en": "Progress",
          "type": "percent",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "%",
          "decimals": 0,
          "widget": "slider"
        },
        {
          "id": "dir",
          "label": "方向",
          "label_en": "Direction",
          "type": "enum",
          "optional": true,
          "default": 0,
          "options": [
            {
              "value": 0,
)json"
    R"json(              "label": "从左到右",
              "label_en": "Left to right"
            },
            {
              "value": 1,
              "label": "从右到左",
              "label_en": "Right to left"
            },
            {
              "value": 2,
              "label": "从上到下",
              "label_en": "Top to bottom"
            },
            {
              "value": 3,
              "label": "从下到上",
              "label_en": "Bottom to top"
            }
          ]
        },
        {
          "id": "mode",
          "label": "模式",
          "label_en": "Mode",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 2,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "speed",
          "label": "速度",
          "label_en": "Speed",
          "type": "float",
          "optional": true,
          "default": 1,
          "min": 0,
          "max": 20,
          "step": 0.1,
          "decimals": 1,
          "widget": "slider"
        },
        {
          "id": "feather",
          "label": "羽化",
          "label_en": "Feather",
          "type": "float",
          "optional": true,
          "default": 0,
          "min": 0,
          "max": 100,
          "step": 1,
          "unit": "px",
          "decimals": 0,
          "widget": "slider"
        }
      ]
    },
    {
      "id": "cfade",
      "label": "逐字淡入淡出",
      "label_en": "Char Fade",
      "category": "transition",
      "desc": "逐字淡入/淡出",
      "desc_en": "Per-character fade in/out",
      "preset": [
        300
      ],
      "params": [
        {
          "id": "dur",
          "label": "时长",
          "label_en": "Duration",
          "type": "int",
          "optional": true,
          "default": 300,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "stagger",
          "label": "字间延迟",
          "label_en": "Stagger",
          "type": "int",
          "optional": true,
          "default": 50,
          "min": 0,
          "max": 10000,
          "step": 10,
          "unit": "ms",
          "decimals": 0,
          "widget": "spin"
        },
        {
          "id": "mode",
          "label": "模式",
          "label_en": "Mode",
          "type": "enum",
          "optional": true,
          "default": 0,
          "options": [
            {
              "value": 0,
              "label": "淡入",
              "label_en": "Fade in"
            },
            {
              "value": 1,
              "label": "淡出",
              "label_en": "Fade out"
            }
          ]
        },
        {
          "id": "dir",
          "label": "方向",
          "label_en": "Direction",
          "type": "enum",
          "optional": true,
          "default": 0,
          "options": [
            {
              "value": 0,
              "label": "从左到右",
              "label_en": "Left to right"
            },
            {
              "value": 1,
              "label": "从右到左",
              "label_en": "Right to left"
            }
          ]
        }
      ]
    },
    {
      "id": "path",
      "label": "路径文字",
      "label_en": "Text on Path",
      "category": "utility",
      "desc": "沿 ASS 矢量绘图路径排布",
      "desc_en": "Text along ASS drawing path",
      "preset": [],
      "params": [
        {
          "id": "drawing",
          "label": "绘图命令",
          "label_en": "Drawing commands",
          "type": "string",
          "required": true
        }
      ]
    },
    {
      "id": "matte",
      "label": "轨道遮罩",
      "label_en": "Track Matte",
      "category": "utility",
      "desc": "作为 layer+offset 层的剪影",
)json"
    R"json(      "desc_en": "Track matte for layer+offset",
      "preset": [
        0
      ],
      "params": [
        {
          "id": "offset",
          "label": "层偏移",
          "label_en": "Layer Offset",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": -99,
          "max": 99,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    },
    {
      "id": "imatte",
      "label": "反向遮罩",
      "label_en": "Inverse Matte",
      "category": "utility",
      "desc": "遮罩外部可见",
      "desc_en": "Inverse track matte",
      "preset": [
        0
      ],
      "params": [
        {
          "id": "offset",
          "label": "层偏移",
          "label_en": "Layer Offset",
          "type": "int",
          "optional": true,
          "default": 0,
          "min": -99,
          "max": 99,
          "step": 1,
          "decimals": 0,
          "widget": "spin"
        }
      ]
    }
  ]
})json";
}

