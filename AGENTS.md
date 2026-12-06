# VSFilterMod cross-platform — 开发备忘

## 构建与测试（Windows + MSVC）

- 不要复用旧的 `build/`（指向迁移前的旧源路径）。用 `build-glow/` 或新建目录配置。
- `set PYTHONUTF8=0` 必须：Python 3.15 默认 UTF-8 模式，而 MSVC lib.exe 输出 GBK 中文，
  meson 重配置按 UTF-8 解码失败（detect_static_linker AttributeError: NoneType）。
- 构建：
  ```bat
  call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
  set "PATH=%APPDATA%\Python\Python315\Scripts;%PATH%"
  set PYTHONUTF8=0
  meson compile -C build-glow
  meson test -C build-glow --print-errorlogs
  ```
- 手工运行 `vsfmrender.exe` 需要 PATH 包含：`build-glow`、`build-glow/subprojects/freetype2`、`build-glow/subprojects/libpng-1.6.55`（DLL 依赖）。
- BDN+XML 输出的 PNG 是 **straight alpha（非预乘）**：合成公式是 `src*a + dst*(1-a)`。
- Windows-only 版构建：必须用解决方案 `VSFilterMod.sln`（不能单独构建 VSFilter.vcxproj），配置 `Release (MOD)|x64`，MSBuild 在 `C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe`。

## 仓库约定

- 本目录对应 GitHub `cgyihai/VSFilterMod`；`../VSFilterMod_Only-Windows` 是独立嵌套 git 仓库（Windows 专属），两边特效/修复需同步移植，跨平台版解析用 `vsfm::WcsToD`，Windows 版用 `wcstod`。
- cross-platform 目录目前没有自己的 `.git`，git 命令会落到外层仓库（外层看到"删除+未跟踪"状态，提交前需先整理）。
- 特效标签移植锚点一致：`mod_glowRadius/mod_glowStrength` 在 STS.h/STS.cpp（默认值、相等比较、拷贝三处）、RTS.cpp（解析+渲染）、csriapi.cpp（TypeSub 元数据）。

## glow 实现要点（改特效前必读）

- 16-bit 线性光平面 + 32-bit 累积；三种半径高斯近似（r/6 权重0.7、2r/5 权重0.45、r 权重0.35，Q8）加性叠加；Reinhard 色调映射肩部 0.15×满量程；strength 是曝光（色调映射前缩放）。
- 调参锚点：RTS.cpp 中 `scaleRadius`/`scaleWeight`/`shoulder`。
- 渲染器像素内部是反转 alpha（pixmix 语义），vector clip 蒙版是 6-bit 覆盖率（0..64），`GlowClipAlpha` 保留了历史 y+1 行采样，不能"修正"。

## 弧形文字（patch m017，v1.10.0 / Windows v2.11.0）实现要点

- ParseString 在 arc 激活时逐字符拆分词；CWord::Append 必须拒绝合并 arc 词
  （否则 CLine::Compact 把单字符词重新并回整词——弧形完全失效的隐性 bug）。
- 旋转经 fontAngleZ 变异实现，m_arcApplied 防止三次绘制 pass 重复累加。
- **旋转枢轴 org 必须跟随 dx/dy 位移**，否则旋转绕陈旧点甩飞字形（位移小时
  碰巧正确，位移大才暴露）。
- 绘制位置空间是 eighth-pixels；org 即 \pos（eighth 单位）；圆心=行锚点。
- 缩进替换陷阱再验证：对 indent-8 子串替换会误伤 indent-12 行（子串包含），
  必须带上下文锚定。

## 特效包路线图（2025 更新）

已完成并发布：
- v1.6.0 / Windows v2.7.0：\glow bloom 发光、\rgb 色差、\glowc/\glowa 发光颜色
  与透明度覆盖、\iglow(/\iglowc/\iglowa) 内发光、\mblur(angle,length) 方向
  动态模糊、\bevel(size[,strength]) 平滑浮雕、\clipf(radius) 羽化裁剪（矩形/矢量/反向）
- v1.7.0 / Windows v2.8.0：\vgrad(angle) 任意角度线性渐变
- v1.8.0 / Windows v2.9.0：\rgrad(scale[,cx,cy]) 径向渐变
- v1.9.0 / Windows v2.10.0：\matte/\imatte 轨道遮罩
- v1.10.0 / Windows v2.11.0：\arc(radius[,angle]) 弧形文字
- v1.11.0 / Windows v2.12.0：\wave(amp,freq[,phase]) 正弦波浪文字
- v1.12.0 / Windows v2.13.0：\extrude(depth[,angle]) 立体挤出、\echo(count,dx,dy[,falloff]) 残影拖尾

测试：tests/fxpackage.py + vgrad.py + rgrad.py + matte.py + arc.py + wave.py +
extrude.py + echo.py；meson test 20 通过 1 跳过。

剩余候选（未做，按优先级）：
1. [DONE] \pin 四角钉扎真透视——见下方 m021 章节（v1.13.0/v2.14.0）。
2. [DONE] 多色渐变——见下方 m022 章节（v1.14.0/v2.15.0）。
3. [DONE] 分层羽化——见下方 m023 章节（v1.15.0/v2.16.0）。
4. 混合模式（加算/屏幕）——CSRI/子图合成 ABI 限制，工程量最大。
5. [DONE] 真透视——见下方 m024 章节（v1.16.0/v2.17.0，`\persp` 相机距离）。

特效实现要点（arc/wave/extrude/echo 共性）：
- arc/wave 逐字符拆分：ParseString 按码点切分（代理对保持完整），
  CWord::Append 在 arc/wave 激活时拒绝合并（Compact 会重并同样式词）。
- 旋转 Pivot 必须跟随位移，否则字形绕陈旧枢轴甩飞。
- extrude 是 shadow pass 纯 Draw 重入（光栅化缓存复用，无重复变换）；
  阴影深度为零时须跳过零偏移阴影绘制，否则抗锯齿边缘被阴影色污染。
- echo 走事件级离屏捕获（matte 的 tspd 重定向基建），CompositeEchoCanvas
  预乘 alpha 均匀缩放+整数偏移合成；matte 消费优先于 echo。
- CWord::Paint 非重入（m_fDrawn 缓存变换）；整数偏移副本只能 Draw 重入，
  亚像素偏移副本会有相位误差（extrude/echo 均整数化）。

剩余候选（未做）：混合模式（加算）、真透视 3D。

移植注意：Windows 树用 wcstod/wcstol/cos/sin/pow 替代 vsfm::WcsTo*/Det*；
提取跨平台补丁块时注意注释标记歧义（"patch m014. inner glow" 在解析器
前缀链与渲染循环各出现一次，提取必须带第二行上下文）。

**文档编辑教训**：用 python heredoc 写含反斜杠的文档时，\1 \r \v \t \b \f 会被
Python 转义成控制字符（本文件和 README/CHANGELOG 都被污染过）。安全做法：
edit/write 工具直写，或 python 里用 chr(92) 拼接。写完用控制字符扫描验证。

## 渐变实现要点（vgrad/rgrad，改渐变前必读）

架构（patch m004 + m015 + m016）：
- `MOD_GRADIENT`（STS.h）：`color[4][4]`/`alpha[4][4]` 四角颜色（顺序 [TL,TR,BL,BR]），
  `mode[i]` 1=双线性四角插值、2=PNG 背景；渲染用的 `width/height/xoffset/yoffset`
  是逐词 overlay 位图尺寸与裁剪偏移，在 Rasterizer.cpp ~L1430 设置（不是 RTS.cpp）。
- `getmixcolor(tx, ty, i)`（STS.cpp）逐像素算混合色，在 Rasterizer.cpp 的 6+ 个
  pixmix 调用点被调用；rgrad 分支在 vgrad 分支之前，两者都在 mode[i]==1 内。
- 坐标系：`tx += xoffset` 后是 overlay 空间；**ty 轴原点在屏幕底部**（向上递增），
  所以 radialCy（屏幕 UV，0=顶）必须翻转为 `(1-cy)*height`；水平方向不翻转。
  该结论由 tests/rgrad.py 中心偏移测试实证钉死，不要"修正"。
- `sqrt()` 是 IEEE-754 正确舍入运算，跨平台位一致，无需 det_math 包装；
  sin/cos/pow 才需要 DetCos/DetSin/DetPow（Windows 树用 libm 对应物）。
- \vgrad 与 \rgrad 互斥（后写赢）：解析时启用一个清除另一个；裸标签各自从 org
  重置自己的字段，不触碰对方。radialScale 钳制 [0,64]，cx/cy 不钳制（允许盒外中心）。
- \r 前缀吞噬教训同样适用于 rgrad：前缀链必须置于 `\r` 分支之前（rgb 旁）。
- 省略的可选参数回默认值而非当前值（bevel/mblur 惯例）：\rgrad(2) 会把 cx/cy 重置为 0.5。

其他候选史诗（均未做，各需完整会话）：
- 混合模式（加算/屏幕）——需改 CSRI/子图合成架构，工程量最大
- 真透视 3D（\frx\fry 目前是正交近似）——研究级

## 轨道遮罩实现要点（matte/imatte，patch m016，改遮罩前必读）

语义：`\matte[N]`/`\imatte[N]` 把事件标记为隐藏遮罩源，遮罩 layer+N（默认+1）
层上的事件；0 关闭。事件级标志存在 `CSubtitle::m_matteMode/m_matteOffset`
（不是样式属性，不支持 \t 动画；事件内容本身照常动画）。

架构核心——**tspd/tbbox 重定向**（RTS.cpp Render 循环）：
- 事件绘制全部参数化经过 spd（PaintShadow/Outline/Body、辉光/内辉光合成、
  bevel/mblur/rgb 后处理都读写 spd）。循环开头 `SubPicDesc tspd = spd` 是
  结构体拷贝，matte/被遮罩事件只改 `tspd.bits/tspd.pitch` 指向离屏画布；
  尺寸完全相同所以一切维度读取不受影响，正常路径位完全一致（render-consistency 证实）。
- `CRect& tbbox` 三元引用：重定向事件用局部 localBBox，正常事件别名共享 bbox2
  （保留跨事件累积的历史语义，后处理区域依赖它，不能"修正"）。
- **循环体内 spd/bbox2 已全部机械替换为 tspd/tbbox**；新增使用帧缓冲的代码
  必须用 tspd/tbbox。警告：`\bspd\b` 正则替换会误伤 `mod_vc.spd` 成员访问，
  移植时手工恢复过一处。
- matte 事件：绘制进按层共享的持久画布（matteLayers map），每次事件后重新
  提取覆盖率（提取是画布状态的纯函数，同层多事件自然并集）。自身不可见。
- 被遮罩事件：绘制进 per-event 临时画布，结束后 `CompositeMattedCanvas`
  按 6-bit 覆盖率逐像素调制合成进真帧。合成是预乘 alpha 的 over：
  蒙版同时缩放 rgb 贡献与不透明度（预乘下保色）；反转 alpha 通道乘法累积。
- 层序：LSub 升序自底向上单遍迭代，matte 在低位层先绘制，target=layer+N
  （N>=1）保证先产后用——**负/零 offset 会破坏时序所以解析时钳掉**；
  无需预扫描（AllocRect 有副作用不能重复调用）。
- 覆盖率提取：反转 alpha 画布 opacity=(0xff-alphaByte)，cov=(opacity+2)>>2
   cap 64；inverse 存 64-cov。格式与矢量 clip 蒙版一致。
- 为何不复用 pAlphaMask 蒙版通道：glow 等后处理绕过蒙版合成，只有离屏
  画布+调制合成能正确捕获事件全部输出。
- `\imatte` 前缀链必须置于 `\i`（斜体）分支之前；`\matte` 与 move/mover/mblur
  无前缀冲突。测试陷阱：文本默认带黑色描边，效果事件的描边会出现在遮罩内
  （正确行为）；反向遮罩的洞里会透出下层基底——写断言前先想几何。

## 旧版路线图存档
（用户已批准，按序逐个实现）

语法原则：一个数字搞定默认效果，括号形式加进阶参数，0 关闭（与 `\glow` 一致）。

1. `\iglow<radius>` / `\iglow(radius[,strength])` — 内发光。注意：默认主体色在实体填充上几乎不可见，需要设计颜色语义（候选：默认用白色/描边色/反色，或 `\iglow(radius,strength,color)`；合成必须在 body 之后且限制在字形覆盖率内部；强度=曝光）。
2. `\clipf<radius>` — 羽化裁剪。架构侵入最深：矩形 clip 目前是硬边裁剪不经蒙版，需要把 clip 形状光栅化成蒙版+扩大光栅化 clipRect+模糊蒙版；矢量 clip 已有 6-bit 覆盖率蒙版可复用。
3. [DONE] `\rgb<distance>` — RGB 分离/色差。已完成：整句通道偏移、句内取最大绝对值、tests/rgb.py 回归测试通过（质心法验证通道分离方向和距离）。教训：ASS `\r` 样式重置标签的前缀匹配会吞噬 r 开头的新标签，新标签解析必须置于 `\r` 分支之前（见 RTS.cpp 中 glow/rgb 前缀块位置）。
4. `\mblur(angle,length)` — 方向模糊。
5. `\bevel<size>` — 斜面浮雕。
6. 径向/角度渐变、混合模式（additive）、真透视 3D、轨道遮罩（第三档，各需独立评估）。

## patch m021: 四角钉扎透视（v1.13.0 / Windows v2.14.0，已完成）

- `\pin(x1,y1,x2,y2,x3,y3,x4,y4)`：行布局盒四角（自左上顺时针）经单应矩阵
  映射到四个输出像素角点。跨平台 `fd01b9e` / Windows `bf07d13`。
- **关键单位发现**：路径点是 1/64 像素单位，绘制位置与行布局盒是 1/8 像素——
  Transform 调用里 `(org-p)*8` 的枢轴换算就是同一关系。扭曲内全部提升到 64ths。
- pin 角点用输出像素语义（同 glow 半径），排版师在视频帧上量角点。
- 扭曲在每词 m_fDrawn 缓存块内 Transform 后执行一次，无需防累积标志；
  行布局盒（p.x, p.y, m_width, m_ascent+m_descent，八分之一像素）在三个
  pass 注入点写入词样式。
- 解析器 `\pin` 必须位于 p 前缀分支之前。
- tests/pin.py 利用单应等变性（角点平移→墨水精确平移、矩形目标完全决定几何），
  无需预知布局盒。全套件 21/21 通过 1 跳过。
- **meson 测试批处理必须 `set PYTHONUTF8=0`**——中文 Windows 子进程输出是 GBK，
  UTF-8 模式下 meson 重配置因解码崩溃。

剩余候选：多色渐变、`\shadblur`/`\bordblur` 分层羽化、混合模式、真透视 3D。

## patch m022: 多色渐变（v1.14.0 / Windows v2.15.0，已完成）

- `\mgrad(c1,c2[,c3,...])`：2-8 个 ASS 十六进制色标沿当前渐变方向均布
  （vgrad 角度/rgrad 径向，未设置时水平）。跨平台/Windows 均已提交。
- **架构要点**：多色求值器只替换角度/径向分支的最终插值步骤，色标自动跟随
  当前激活的 t 参数化；两者都未设置时角度分支默认水平（cos1 sin0）。
- 色标存储用 vc 角色同款 RGB 反转字节序：((c&0xff0000)>>16)|(c&0xff00)|((c&0xff)<<16)。
- mgrad 会把 mode[0] 提升为渐变模式并播种样式 alpha（仿 vc 转换）。
- tests/mgrad.py：分带色相方向性、中间色标隆起、vgrad(90) 轴翻转、位精确禁用。
- Windows 移植零锚点失配——vgrad/rgrad 时代两树 getmixcolor 结构已完全同构。

剩余候选：`\shadblur`/`\bordblur` 分层羽化、混合模式、真透视 3D。

## patch m023: 分层羽化（v1.15.0 / Windows v2.16.0，已完成）

- `\shadblur(radius)`/`\bordblur(radius)`：阴影/描边层独立高斯羽化，
  与基础 `\blur` 加算。跨平台/Windows 均已提交。
- **架构**：Rasterize 公开可重入——各 pass 在 Paint 后以本层模糊级重光栅化
  覆盖层；扫描转换路径共享，仅最终模糊合成不同。层模糊任意激活时
  三个 pass 都重光栅化（body 用基础级），顺序无关正确。
- 解析器条目必须位于 shad/bord 前缀分支之前（arc/a、pin/p 同类冲突）。
- **转义陷阱重大教训**：文档生成脚本里 b 开头的标签（bordblur/blur）经
  python 字符串写入时 \b 变成退格符——且 bash 双引号层会再剥一层
  （退格替换退格=无操作）。**唯一免疫法：bytes([92, 98]) 字节数组构造**。
- 厚描边中心羽化后仍饱和——峰值软化断言只对薄特征有效（测试用 bord2）。

剩余候选：混合模式（ABI 限制）、真透视 3D（pin 单应基建已备）。

## patch m024: 真透视相机距离（v1.16.0 / Windows v2.17.0，已完成）

- `\persp(dist)`：frx/fry 旋转投影的用户相机距离（输出像素）。
  跨平台/Windows 均已提交。
- **关键发现**：遗留 Transform 本就有 3D 旋转+投影除法，只是相机距离写死
  （m_scale*·20000）。实证 fry60 宽度比 0.744 反推几何距离 ≈312px，
  与 2500/8=312 精确吻合——**投影数学在 1/8 像素单位域**，换算
  zoomf = dist·64·m_scale*。使距离可控即真透视。
- 宽度定律（回归测试解析验证）：width/W = cos(t)·d^2/(d^2-(W/2·sin(t))^2)。
  小距离时近端扩张主导→宽度反而增大；d→∞ 逼近正交极限 cos(t)。
- MaxSs(z3+zoomf, 1000) 钳制防止穿相机平面翻转——距离小于行宽一半时
  产生压缩伪影而非翻转，文档已注明。
- **Windows 特有陷阱**：Transform 有 SSE2 向量化路径，zoomf 存在标量与
  __m128 两份初始化——必须改为读取同一可变标量，否则 SSE 路径透视失效。
- 解析器 persp 条目与 pin 一样必须位于 p 前缀分支之前。

剩余候选：~~混合模式~~（已否决，用户决议）：libass#347 证实渲染器看不到视频像素则
  渲染期混合结构上不可能；CSRI ABI 只输出 RGBA，预览必然错误（违反 WYSIWYG），
  Windows DirectShow 单树可做但破坏两树对等——投入产出比不成立。

## patch m025: 行级图像纹理与 \imgscale（v1.17.0 / Windows v2.18.0，已完成）

- `\1img`-`\4img` PNG 填充改为行级屏幕坐标采样，纹理跨词连续；新增
  `\imgscale(sx[,sy])`，在环绕平铺前除算采样坐标。两树均已移植。
- **坐标陷阱**：Rasterizer::Draw 的 `xsub/ysub` 形参实际是词绘制的
  绝对屏幕位置（1/8 像素），不是单纯亚像素相位；`mOffsetX/Y` 在
  Rasterize 时扣除了低 3 位相位。连续 overlay 原点必须写成
  `xsub + mOffsetX + (xsub & 7)`（y 同理），才能恢复 `CWord::Paint`
  传入的完整 1/8 像素屏幕偏移；已取整的 `x/y` 只能用于裁剪，不能作为
  纹理坐标原点。不要按 legacy `subpixx/subpixy` 的采样方向“修正”符号。
- 裁剪补偿：`getmixcolor` 函数体开头已有 `tx += xoffset`，mode==2 内不得
  重复加；垂直方向因 `ty` 是自底向上的行索引，顶部裁剪不需要加 `yoffset`，
  底部裁剪仍由既有 `clipDiff` 补偿。重复加会导致矩形裁剪恰好平移纹理。
- 采样器现在用 double 连续坐标统一环绕+双线性插值；纵向仍按 PNG 倒置行
  读取。`imgScaleX/Y` 是持久样式状态，`imgLine*`/`imgBase*` 是逐 pass
  渲染状态，必须参与 clear/相等比较但不要让渲染状态回流到样式重置。
- `\imgscale`：sy 省略等于 sx；0/非法输入恢复 1:1；负值取绝对值；
  钳制 [1/256,256]；支持 `\t`。legacy `\1img(file,xoffset,yoffset[,angle])`
  参数顺序不变。
- tests/img.py 验证跨词连续性、行锚定移动、等比/各向异性缩放、0/负/非法
  值、legacy xoffset、矩形裁剪稳定性与确定性。跨平台全套件 25 通过 1 跳过；
  Windows `Release (MOD)|x64` 解决方案构建通过。

## patch m026: 输出不变的图像/特效性能与内存优化（v1.18.0 / Windows v2.19.0，已完成）

- PNG 所有权：`MOD_PNGPIXELS` 由行指针表 `rows` 加单块连续像素 `data`
  组成，`MOD_PNGIMAGE::pixels` 以 `shared_ptr` 共享所有权；`pointer` 只是
  指向行表的非 owning alias。样式、词副本与 `mod_images` 缓存可以安全共享
  同一解码图像，最后一个引用销毁时才释放。`freeImage()` 只放弃当前引用，
  绝不能恢复逐行 `free()`。
- `mod_images` 两树均为 `std::vector<MOD_PNGIMAGE>`。不要改回 Windows 原生
  `CAtlArray<MOD_PNGIMAGE>`：ATL `GrowBuffer` 用 memmove 搬移元素并明确不调用
  旧元素析构，形式上不适合含 `shared_ptr` 的非平凡对象。两树
  `CSimpleTextSubtitle::Empty()` 都必须 `mod_images.clear()`。
- 内嵌 PNG 解码入口是带长度的 `initImage(BYTE*, size_t, CString)`；
  `MOD_PNGMEMSRC` 保存当前指针与 end 指针，libpng 回调越界即报错。不要恢复
  旧的无长度游标，否则截断 PNG 会越界读宿主字幕内存。libpng 错误经 longjmp
  跳过局部 C++ 析构，所以 `png_read_image` 前所有权必须已经转移到成员
  `pixels`，setjmp 错误路径再 `freeImage()`。
- 图像采样缓存只在 `Rasterizer::Draw` 确定当前 clipped overlay 后准备。
  横向缓存必须使用已加过一次 `xoffset` 的列坐标，纵向缓存必须使用已加
  `clipDiff` 的行坐标；每个缓存元素都必须保留与原逐像素路径完全相同的
  double 表达式。`prepareImageTextureCache` 先清空四通道缓存，不要把缓存
  跨 overlay、跨图像实例或跨帧复用。
- 快速路径只允许在 `fx == 0` 或 `fy == 0` 的精确零权重时删除对应项；
  这些项是精确 +0，删除不改变 IEEE 结果。通用双线性分支的表达式顺序
  `c00*w00 + c10*w10 + c01*w01 + c11*w11` 不得重排，不得改 float、FMA、
  fast-math、固定点或近似插值。
- 跨平台 8 个、Windows 16 个 `Draw_Grad_*` helper 使用 `MOD_GRADIENT&`，
  不能恢复按值拷贝：拷贝会连同四个通道的坐标缓存一起复制，抵消优化。
  helper 本身不修改该对象。
- matte/echo/glow scratch 复用只复用容量，不携带语义状态：每个事件/平面
  使用前都会 `assign/clear` 重置。matte pool 必须是
  `std::vector<std::unique_ptr<MatteScratchBuffers>>`，因为 `MatteLayerState`
  持有 pool 内部 vector 的指针；若改成直接存放对象的 vector，扩容搬移会使
  指针失效。事件合成必须在下一次复用同一 event scratch 前完成。
- scratch 释放策略：`ReleaseRenderingScratch()` 在 Deinit 与无字幕段时释放；
  Render 末尾若本帧未使用 event/glow scratch 则释放对应容量，matte pool 收缩到
  本帧实际使用数。这是内存驻留与分配复用的折中，不影响像素语义。
- Windows 移植补齐了 `\imgscale2` 紧凑后缀归一化；该块必须位于 `\i` 前缀
  分支之前。跨树 CSRI 对比曾发现 Windows 忽略紧凑形式而括号形式正常，
  这类解析差异不能仅靠跨平台测试发现。
- 验证：7 个图像/特效场景与优化前 manifest 位级一致；跨平台 Meson 25 通过、
  0 失败、1 个 VapourSynth 环境测试跳过；img-base/img-scale2/img-clip/
  img-glow/img-iglow/img-echo/img-fx 七个跨树 CSRI 帧逐字节一致；Windows
  `Release (MOD)|x64` 解决方案构建通过。
- 开发压力探针（640x360、20 个重叠全帧矢量事件、3 次取中位数，含进程启动
  与 PNG 输出开销）约：`\1img` 2.68 s → 0.61 s，`\imgscale2` 2.73 s →
  0.91 s；组合特效约 2.91 s → 2.72 s。数值随机器/构建波动，只能说明图像
  采样路径大致数倍提速，不能当作用户可见渲染管线的严格 benchmark。
- 内存探针（1024x1024 RGBA 内嵌 PNG，125 次 open/close）：最终跨平台 post-warm
  增长约 16 KiB 且平台期稳定，Windows 约 40 KiB 平台期；持有 10 个实例约增加
  42 MB（预期约 40 MiB 解码图像加实例开销），关闭后回到距基线几十 KiB。
  结论是图像所有权已释放；单次 RSS 残余属于分配器/运行时驻留，不能脱离
  重复 open 平台期直接解释为泄漏。截断 PNG 错误路径另行跑过 505 次 open/close，
  Windows RSS 在首批后停于约 1.8 MiB 平台期而不是随次数增长（跨平台 105 次
  约 16 KiB），说明 longjmp 错误清理没有持续泄漏像素块。

## patch m027: 编辑器标签元数据文件（v1.19.0 / Windows v2.20.0，已完成）

- 构建产物新增 `vsfiltermod-tags.json`：内容与 `csri_typesub_tags_json()`
  导出的 UTF-8 JSON 逐字节一致，但以纯文件形式落在输出目录（cross 在
  build 根目录，Windows 在 DLL 旁）。编辑器两个通道任选其一实现一次即可，
  以后加标签编辑器零改动。
- **架构**：csriapi.cpp 内嵌的 raw string JSON 仍是唯一权威来源；
  `tools/extract_typesub_tags.py`（两树同步同一文件）构建时提取 payload、
  json.loads 校验、结构校验（version=1/renderer/tags、name/signature/help
  非空、无重名），**失败即构建失败**——损坏的清单绝不能静默发布。
- **字节一致契约**：文件按 raw string payload 原样二进制写出，但先做
  CRLF→LF 规范化——C++ translation phase 1 会把 raw string 内的行尾序列
  统一映射为 `\n`，编译器嵌入的永远是 LF 形式，与 cpp 文件本身行尾无关。
- **重大编码教训**：Windows 树 csriapi.cpp 无 BOM，MSVC 默认按系统代码页
  （GBK）解读源文件，JSON 中文大多数字节对碰巧往返还原，但"于""）"等字
  在 DLL 导出中损坏为 `?`——v1.4.0 引入该导出时就存在的预存 bug。
  cross 树不受影响是因为 meson 编译带 `/utf-8`。修复：vcxproj 给
  csriapi.cpp **单文件**加 `/utf-8`（不要全局加，避免改变其他文件既有
  字面量的 execution charset 语义）。是 typesub-tags 端到端测试抓到这个
  bug 的——文件与 DLL 导出字节比对值得永远保留。
- **测试** tests/typesub_tags.py：文件==cpp payload 字节、结构校验、
  ctypes 加载插件比对导出==文件（Windows 需 os.add_dll_directory 加
  build root + subprojects 各一级子目录解析 freetype/libpng 依赖；
  目录必须是绝对路径；加载失败返回 77=skip）。meson 全量 26 通过 1 跳过。
- **构建集成**：meson 用 custom_target（input=csriapi.cpp，build_by_default，
  无 python 时 warning 跳过）；MSBuild 在 4 个 ItemDefinitionGroup 加
  PostBuildEvent 调 `tools\gen_typesub_tags.cmd`（python→py 探测链，
  找不到 python 警告退出 0 不阻塞构建，提取失败 exit 1 失败构建）。
  OutDir 带空格括号（`Release (MOD)`），传参必须加引号，`%~2` 去引号。
- **转义陷阱再次命中**：用 python heredoc 给 vcxproj 写 `..\..\tools` 时
  `\t` 变成 tab 字符写入 XML——chr(92) 字节拼接是唯一免疫法，写完必须
  扫描控制字符验证。/tmp 在本机 bash 是 MSYS 路径而 Windows python 的
  os.environ TEMP 是 Windows 路径，写构建 bat 要显式用 C:\Users\...\Temp。


## v1.19.1 / Windows v2.20.1.0：POSIX 路径分隔符修复（已完成）

- **CI 全红根因**：RTS.cpp 对 `\1img`–`\4img` 的 fpath 计算只用
  `m_path.ReverseFind('\\')`——POSIX 下返回 -1、fpath 为空、相对文件名
  退化为进程工作目录→PNG 加载失败→mode[i] 不为 2→纯色填充→img 测试
  全部断言失败。修复：取 `\\` 和 `/` 两者的较大索引。测试把 tex.png 写在
  workdir、但 vsfmrender 的 CWD 是 meson build 目录，不同目录才暴露此 bug。
  教训：跨平台树的所有路径拆分不能只找 `\\`。
- 类似隐患位置已查：cross 树仅剩 param.Find('\\') 一处（标签参数解析非路径）。
- **MinGW 警告无害**："rsrc merge failure: duplicate leaf: type: 10
  (VERSION) name: 1 lang: 409" 是 binutils ld 合并 .rsrc 节时的警告，
  链接仍成功且测试正常跑——不用追。
- **ASan 下 ctypes 不可达**：带插桩的 .so 被 dlopen 进未插桩的 python 时
  ASan runtime 直接 abort，进程级退出、ctypes 无法捕获。typesub_tags.py
  现在检测到 ASAN_OPTIONS/MSAN_OPTIONS/LSAN_OPTIONS 时跳过端到端检查
  （文件==cpp 字节与结构校验仍跑，返回 0 非 77）。
- **同一陷阱第三次命中**：python heredoc 里 `\1`/`\4`/`\`` 都被吃掉成
  控制字符。本节的教训：写含 `\tag` 字面量的中文段落必须用 edit/write 工具。

## patch m029: 打字机逐字显现（v1.21.0 / Windows v2.22.0.0，已完成）

- `\kk(charcount[,d1[,d2...]])`：AssRocket 兼容打字机。字符 i 在事件经过
  d1+...+d(i+1) 厘秒后显现；空缺/省略延迟默认 100cs；超出 charcount 的字符
  与最后一个受控字符一起出现。空格计字符数，\N/\n 不计。
- 与参考 DLL 双侧对照探针逐帧一致（宽度序列 34/65/102/275 完全吻合）。
- **架构**：逐字拆分复用 arc/wave 基建（ParseString 拆分条件扩展
  m_kkCount>0、Append 拒绝合并 m_kkReveal>=0）；显现时间存 CWord::m_kkReveal
  （事件相对毫秒，-1=不受控），三个 paint pass 以 `time < w->m_kkReveal` 跳过
  未显现词——布局宽度保留，只隐字形。无需稳定性注入：跳过在光栅化前。
- **空参数陷阱**：通用括号分词器丢弃空槽位（(4,50,,200)→[4,50,200]），
  \kk 语义里空槽=该位置默认延迟。必须在 kk 分支用 rawParams（tokenizer
  前捕获的原始参数文本）重新按逗号切分。
- \kk 前缀保护必须在 \k 通用卡拉OK前缀逻辑之前，否则被吞成 karaoke。
- charcount/延迟槽位上限 64（超出截断）；未与参考核对 64+ 行为——若用户
  需要可探针扩展。延迟负值钳 0。
- 测试 tests/typewriter.py：BDN 折叠帧验证 0.5/1.5/3.5/4.5s 累积时序、
  默认延迟、尾部一次性显现； meson 全套件通过。
- **tags.json 转义陷阱**：kk 条目的 signature 在 JSON 里需要双反斜杠，
  python heredoc 写入时 \\ 被剥成单个——提取验证直接失败
  （构建即失败，保护机制如设计工作）。教训钉死：写 JSON/C++ 字符串字面量
  里的反斜杠一律 chr(92) 构造。

剩余候选：AssRocket 加固清单核查（极端值 fuzz 描边/卡拉OK/排序路径）。


## patch m035: 路径文字（v1.27.0 / Windows v2.28.0.0）

- `\path(drawing)`：整行基线沿 ASS 矢量绘图路径排布（m/l/b 命令，
  输出像素语义同 pin）。glyph 中点按弧长骑乘路径+切线旋转，水平对齐决定行分布。
- **基建**：det_math 新增 DetAtan2/DetAtan01——**追加实现必须放在 vsfm 命名空间
  闭合括号之前**，追加到文件尾会落在命名空间外导致 LNK2019（本次实测踩坑）。
- 逐字拆分纪律同 arc/wave：ParseString 切分条件 + CWord::Append 拒合并 +
  m_pathApplied 防三次 pass 累加旋转。
- 三个 paint pass 结构事实：每 pass 方法各自声明 `const int arcX0 = p.x;`（3 处）
  且各有一处 ApplyArcToWord 调用点——**其中两处是 indent-12、一处是混合 indent
  （8空格 arc + 12空格 wave）**，批量替换必须覆盖两种形态（type1×2+type2×1）。
- 路径数据缓存：ModPathData 按 pass 方法局部缓存，spec 字符串比较失效重建。
- `\p` 前缀冲突：`\path` 必须空前缀保护（同 pin/persp 先例）。
- Windows 树差异：CWord 布尔成员用类内初始化器（无 ctor 初始化列表锚点），
  atan2/wcstod 替代 Det*/vsfm::WcsTo*。
- MSBuild 引号陷阱：`/p:Configuration="Release (MOD)"` 括号配置名必须带引号，
  裸写会被拆成两个参数（MSB1008）。
- 验证方法学：对角路径墨迹升高差与几何预期解析比对（24.5px 实测 vs 25px 预期），
  对照组字母形噪声 ~6px——量级差异即判定依据。


## patch m036: 圆柱曲面文字（v1.28.0 / Windows v2.29.0.0）

- `\cyl(radius[,angle[,speed]])`：整行基线包裹竖直轴圆柱。位移+逐字
  fry 旋转方案（arc 同构）：x_c=centerX+R8·sinθ 位移，fontAngleY+=θ 切线朝向，
  字形内部透视收缩由旋转自身产生（边缘宽度比实测 0.62 vs 理论 cos 0.67）。
- **单位**：rt 是 REFERENCE_TIME（100ns），秒=rt/10000000；advance/半径第八像素域。
- **重建架构事实**：`	` 动画依赖每帧重解析+重排版（CalcAnimation 在解析期求值），
  CWord 实例每帧重建——m_cylApplied 只防单帧内三次 pass 重复变异，跨帧自然刷新，
  所以速度动画直接可行，无需额外时间管线。
- **测试基建重大教训**：BDN 会合并连续相同帧——静态渲染只输出 1 帧，
  这本身就是静止性的证明（动画断言：spin≥5帧 且 static≤2帧）。
- **override 块陷阱**：未闭合 `{` 的块整体不解析，标签变字面文本渲染——
  症状是"墨水存在但效果零作用+解析探针零命中"。测试 ASS 必须闭合块。
- 压缩几何验证法：宽度比实测 0.89 vs sin(k)/k 理论 0.896，解析比对即判定。
- Windows 树 pin 锚点三处 indent-12 统一（与 arc/wave 调用点的混合缩进不同）。


## patch m037: 位移引擎 + 水波纹/毛边（v1.29.0 / Windows v2.30.0.0）

- `\ripple([amp[,freq[,speed]]])` 水平水波剪切、`\fur([amount[,speed]])` 毛边。
- **UV 位移引擎**（mesh 地基）：反向采集双线性重采样，Q8 定点整数位精确；
  GatherBilinear 四邻采样+OverPixel echo 合成数学复用；越界采样读透明。
- **毛边边缘锚定关键设计**：位移按目标像素非实心度缩放（内部 solidity=255→scale 0
  保持不动），否则内部腐蚀出空洞（初版实测字形崩坏）。均匀颜色区域位移是视觉
  无操作——绒毛自然只在边缘显现，无需显式边缘检测。
- **合成语义**：ripple/fur 替换主副本（同 glitch）——`else` 链陷阱：注入多个 if 块后
  尾部 else 会错误绑定最后一个 if，主副本跳过条件必须显式写全三者非激活。
- 迭代区域按 margin=幅度+2 外扩，钳制帧内。
- 测试断言模式：ripple 行质心振荡（ reversal 计数）+均匀字形对照（字形噪声主导
  时对照无意义——必须用 IIIIIIII 均匀字形）；fur 内部实心度保持>55%+微弱 alpha
  population 增长。
- 前缀冲突双案例：ripple 需防 `
`（reflect/rgb 先例）、fur 需防 `\fr`（frx/fry/frz
  紧凑后缀链）——f 开头标签必须检查 fr 链。

## 候选史诗 2/3 备注
- 打字机/逐字显现：\k 家族已覆盖逐字填充；真打字机（逐字出现+光标）
  语义上是新功能，需求证据不足，优先级降档。
- 收尾项（随时可做）：更广泛的性能 profile、更多标签的两树渲染输出位级
  交叉验证、csriapi 元数据完整性审计、README 示例图补全。

## patch m028: 图像适配模式 \5img/\6img/\7img（v1.20.0 / Windows v2.21.0.0，已完成）

- 逆向自 AssRocket VSFilterMod（闭源，UPX 加壳）：5=stretch 拉伸、6=cover 覆盖裁剪、
  7=contain 适配留白，参照系为**逐 overlay（逐词）包围盒**（非 m025 行级），
  每个词/绘图段各自重新适配——CSRI 双侧对照探针实证（rect pair 第二段 tex 归零重启）。
- mode[i] 新值 5/6/7（仅 primary 通道，与 vanilla 1img-4img 通道语义不同）；
  解析器统一进 1img-4img 分支按 digit 分派。覆盖/渐变标签对 mode 的处理与 mode 2 一致。
- 实现：STS.cpp ComputeImageFitTransform + FitImageTextureCoord（clamp-to-edge：
  边界恰好等于 texSize 时采边缘texel，cover/stretch 不留 1px 透明条）；
  prepareImageTextureCache 与 getmixcolor 回退路径双实现；缓存 ImgTexX/Y 加 valid 标志，
  越界返回 colorb=0（pixmix 下精确透明）。垂直方向：fit 坐标向下为正但行索引仍翻转
  （内存 pointer[0] 是 PNG 底行）——探针证实否则纹理上下颠倒。
- 已知语义偏差（记录为特性）：参照盒含光栅化填充（overlay 位图约 +1px/边，bor宽也会
  撑大），故缩放比他版宽 ~10%；垂直居中我们的更干净（他的有字体度量偏移 quirk）。
  cover 水平方向已与他逐值一致（probe maxdiff 1）。
- \imgscale 不适用于 fit 模式；xoffset/yoffset 仍有效且会导致部分区域出界透明。
- 测试 tests/img567.py：逐词重启镜像性、单调性、透明边距裁剪、通道隔离（border 蓝通道
  判别）、xoffset。对照探针 %TEMP%\vsfm_probe567_compare.py 双侧跑。
- Windows 移植方法：函数级预改文本两树完全一致处整体替换（git HEAD 快照校验锚定），
  wcstol 适配 vsfm::WcsToL。

## patch m034: 信号干扰 glitch（v1.26.0 / Windows v2.27.0.0，已完成）

- `\glitch([intensity[,speed]])`：2px 行带切片错位+断行，时间量化噪声种子
  （speed 步/秒，0=静态）。
- **架构认知**：glitch 是画布级效果（行切片位移无法逐像素实现），合成在
  Render 循环层——该层 `t=(int)(rt/10000)` 毫秒时间现成可用，无需打通
  getmixcolor 时间管线。getmixcolor 内效果（crt flicker/grain 动态化）才需要。
- 合成结构：glitched composite 替代主副本（echo 远副本不受影响）；断裂率
  othresh=intensity*30/100 经测试驱动重新校准（初版 15/100 在 10 行带样本下
  统计不可靠）。
- 测试设计：BDN 逐帧裁剪使跨帧像素 diff 不可比——用行签名（per-row 墨迹计数
  元组）比较；静态稳定性（speed 0 两帧签名相同）+时间演化（speed 12 签名分歧）
  构成强断言对。


## patch m033: 噪声库 + grain/erode（v1.25.0 / Windows v2.26.0.0，已完成）

- `\grain([amount])` 胶片颗粒 + `\erode([amount[,seed]])` 虫咬侵蚀。
- **vnoise.h 是两树逐字节相同的纯整数噪声库**（murmur3 终结级联哈希 +
  smoothstep 格点值噪声，64 位中间值）——后续 glitch/dissolve/tear 的公共地基，
  修改它会影响全部下游效果的位精确性。
- grain 用逐像素哈希（无需插值），三通道共享同一噪声值乘性缩放保持色相；
  erode 用 8px 格点值噪声，阈值±16 软过渡带，侵蚀经 byte3 不透明度缩放实现
  （pixmix 的 coverage×byte3 乘法自然产出孔洞）。
- 测试断言教训：侵蚀孔洞完全透明化，`0<a<100` 的"微弱 population"度量失真——
  正确信号是总墨迹量缩减+存活混合。
- 时间演化缺失：getmixcolor(tx,ty,typ) 无时间参数，crt flicker 同理——动态
  噪声需要时间管线贯穿基建，是独立补丁候选。


## patch m032: 倒影（v1.24.0 / Windows v2.25.0.0，已完成）

- `\reflect([strength[,gap[,fade]]])`：事件垂直镜像合成于包围盒下方，
  镜面在 bbox.bottom+gap，源行 sy→镜像行 2M-1-sy，逐行强度衰减+线性渐隐。
- echo 基建直接复用：tspd 重定向捕获 + 预乘 over 整数合成数学不变。
  echo 合成循环重构为 ei=count..1 + 统一主副本收尾——echo 单独使用位精确不变。
- **裸标签语义教训**：echo 的"无参=重置 org"模式不适合 reflect——裸 reflect
  落入重置分支导致完全失效。事件级效果标签必须显式设计裸标签语义
  （reflect/crt 裸标签=默认值；echo 裸标签无意义因为 count 必填）。
- `\r` 前缀冲突再实例：reflect 以 r 开头需前缀保护（继 rgb/rgrad 之后）。
- tests/reflect.py 断言镜像带宽/强度缩放/单调渐隐/关闭穿透，相位无关。


## patch m031: CRT 电子屏（v1.23.0 / Windows v2.24.0.0，已完成）

- `\crt([mask[,scanline]])`：垂直荫罩三元组（x%%3 轮换保持蓝/绿/红）
  + 每三行扫描线暗化，百分比强度，getmixcolor 包装器内逐像素整数调制。
- **前缀吞噬新案例**：`\c` 是 `\1c` 的紧凑别名且用前缀匹配——"crt" 被吃掉。
  修复按 kk 先例在 `\c` 分支前加空前缀保护。教训升级：新标签命名以 c 开头
  必须检查 `\c` 前缀链。
- tx/ty 是绘制坐标（xoffset 在 getmixcolorRaw 内已应用），荫罩/扫描线相位
  跨同行各覆盖层连续——不要用 overlay 局部坐标。
- 快路径条件必须扩展（同 hue/posterize）：crtMask/crtScan 激活时强制走
  getmixcolor 路径，否则纯色文本完全绕过。
- tests/crt.py 相位无关断言（BDN 输出按事件裁剪，PNG 空间坐标相位偏移未知，
  验证旋转结构而非绝对通道映射）。


## patch m030: 色相旋转与色阶断裂（v1.22.0 / Windows v2.23.0.0，已完成）

- `\hue(deg)` 绕亮度轴色相旋转、`\posterize(levels)` 色阶量化。
  单点挂钩：所有像素统一经过 getmixcolor（无快速路径例外——见下），
  包装器 getmixcolor/getmixcolorRaw 结构上无侵入。
- **帧格式整数序是 0xAARRGGBB**：bits16-23=R、bits0-7=B。矩阵行必须按
  真通道提取（cr=(c>>16)&0xff），不能按字节位置序。纹理分支
  channels[0]<<16 是对的；colors[] 存储是 COLORREF 反转序。
- **纯色快速路径陷阱**：Rasterizer L1457 区域 mode==0 走 Draw_noAlpha 系
  完全绕过 getmixcolor——hue/posterize 激活时必须在条件里强制走慢速路径。
- **mode==0 回退是双重潜伏 bug**（从未被执行）：(1) `alphas[i]<<24` 直接
  放原始 ASS alpha（0=不透明）→ pixmix 读成全透明；(2) `colors[i]` 是
  反转字节序未翻转回来 → R/B 颠倒。修复：仿渐变路径 alpha 编码
  `((0xff-al)*(0xff-fadalpha)&0xff00)<<16` + 字节交换。
- pixmix alpha 语义：`a = coverage(6bit) * byte3 >> 6`，byte3 越大越不透明；
  渐变路径 opaque 编码为 0xFE。
- 矩阵解析期用 DetCos/DetSin 预计算为 Q12 定点（跨平台位精确），
  存 mod_grad.hueM[9]；亮度保持矩阵 hue120 红→绿是近似暗绿 (0,112,0)
  属正确行为（亮度守恒不可能纯绿）。
- 测试 tests/hueposterize.py：旋转方向/恒等性 + 灰阶量化确定性断言。
  教训：python % 格式化 tuple 需加尾逗号；BDN 输出按事件裁剪不能跨事件扫像素。
- 调试方法论：stderr fprintf 在解析/渲染两侧同插是分流关键；
  注意调试条件本身别被反转 alpha 语义过滤（byte3=0 是不透明！）。

## 特效开发总路线图（用户确认的优先级，从易到难）

按批次实施，每批独立发版（跨树+Windows 同步、对照验证、四语文档、回归测试）：

1. 批次一·低成本色彩快赢：`\hue(deg)` 色相旋转、`\posterize(levels)` 色阶断裂（纯整数逐像素数学）
2. 批次二·CRT 与倒影：`\crt(mask[,scanline[,flicker]])` 荫罩扫描线、`\reflect` 倒影（画布行翻转+alpha 渐隐，echo 近亲）
3. 批次三·噪声基建：整数哈希确定性噪声库 + `\grain` 表面颗粒 + `\erode` 虫咬挖空（噪声阈值侵蚀 alpha；噪声必须整数哈希保跨平台位精确）
4. 批次四·故障干扰：`\glitch(intensity[,speed])` 切片错位+通道分离+时间量化噪声跳变（画布基建+噪声库消费者）
5. 批次五·路径文字：`\path(drawing)` 文字沿矢量绘图路径排版（复用 clip 绘图解析+贝塞尔展平，弧长参数化逐字切线旋转；arc/wave 的广义化）
6. 批次六·参数化曲面：`\cyl(radius[,angle[,speed[,backfade]]])` 圆柱包裹——逐字 theta=u/R 深度弯曲+逐字 fry+已有 m024 透视管线；匀速转动靠事件内时间免逐帧拆分；后续可扩 `\sph`。用户布料/圆柱跟踪场景的正解是参数化曲面而非网格
7. 批次七·位移引擎：UV 位移双线性重采样引擎 + `\ripple` 水波纹（时间相位自演化）+ `\fur` 毛边（法线噪声位移）
8. 批次八·撕裂与聚散：`\tear` 纸张撕裂（噪声锯齿缝切片独立位移旋转）+ `\assemble`/`\dissolve` 时间轴汇聚/消散（噪声顺序逐块显隐）
9. 批次九·网格扭曲：`\mesh` NxM 控制点双线性变形——任意曲面兜底基建，布料跟踪数据由外部工具导出逐帧关键帧驱动

关键架构共识：动态效果用事件内时间演化（kk 已验证链路）；噪声必须整数哈希；画布后处理走 matte/echo tspd 重定向基建；凡涉及位图重采样的效果都在批次七之后。

## patch m038: 撕裂/消散/聚散（v1.30.0 / Windows v2.31.0.0，已完成）

- `\tear(amount[,seed])` 纸片撕裂：锯齿噪声竖缝（值噪声绕 bbox 中心 ±宽/8 抖动），
  两片平移分离；`\dissolve(amount[,seed[,size]])` 块状消散（噪声顺序消失百分比）；
  `\assemble(amount[,seed[,size]])` 网格碎片噪声散射。三者均画布级，
  复用 m037 位移引擎/OverPixel，amount 全部 `\t` 可动画（用户掌控时序）。
- **撕裂的反向采集分段规则**：缝隙在源空间固定，dst x < seam-amount/2 采 x+amount/2
  （左片左移）、x >= seam+amount/2 采 x-amount/2、中间为张开的空洞——无重叠无错位。
- **碎片方向免三角**：dx/dy 直接取两路噪声字节 [-1,1]，幅度第三路噪声——网格碎片的
  随机方向无需角度归一化。
- assemble 前缀冲突：以 a 开头，保护必须置于 arc 保护块同区（`\a` 分支之前）。
- 测试教训：tear 不毁墨（总量保持断言）+中央空洞带断言；dissolve 单调性用 25%/75%
  双点；assemble 散射用 x/y 总跨度超过对照。

## patch m039: 径向透镜扭曲（v1.31.0 / Windows v2.32.0.0，已完成）

- `\mesh(amount[,cx,cy[,radius]])` 径向透镜：正值凸镜放大负值捏缩，smoothstep
  衰减剖面 `(1-t)^2`，采样半径 `r*(1-k*fall)`。画布级，复用 m037 位移引擎
  GatherBilinear/OverPixel。amount `\t` 可动画。
- **透镜局部性陷阱**：初版循环只覆盖透镜圆区导致半径外文字整体丢失——透镜是
  局部效果，循环必须覆盖整个事件 bbox，半径外像素恒等透传（scratch 直采）。
- **测试教训**：水平透镜扭曲保持每行油墨质量（水平方向重分布），行签名断言
  必然假阴性——用列签名（水平重排必然改变列分布），裁剪宽度不同需补齐到
  统一宽度再比。
- 九批路线图全部完成：m030-m039，跨树 v1.22-v1.31，Windows v2.23-v2.32。

## patch m043: particles 粒子系统（v1.34.0 / Windows v2.35.0）

- `\ particles(amount[,shape[,size[,angle[,spread[,stagger[,sizeend[,fade[,seed]]]]]]]]])`
  前向散射粒子引擎——与位移引擎的反向采集相反，粒子是**逐粒子正向绘制**：
  网格采样含墨格子→粒子携带平均色→噪声方向扇形飞行→形状光栅化。
- 汇聚/消散同一引擎：amount 动画方向决定聚散，无需 mode 参数。
- **合成器架构教训**：粒子引擎是首个前向散射效果——逐粒子遍历其形状 bbox
  逐像素覆盖合成（OverPixel 复用），与反向采集的逐帧扫描行结构完全不同。
- 逐像素数学用 double 基本运算+sqrt（IEEE 正确舍入跨平台位精确），
  cos/sin 每粒子每帧一次（DetCos/DetSin vs libm 惯例）；三角形用绕序无关
  的同号判定边函数；星形用 |cos2θ|=(dx²-dy²)/(dx²+dy²) 免三角。
- **预乘 alpha 缩放陷阱**：颜色通道缩放因子=cov×travelAlpha（不含源不透明度——
  预乘色已含），不透明度才乘 cell 均值——混用会双重计数致边缘变暗。
- 脚本幂等教训：实现脚本中途 assert 失败会留下部分写入，重跑导致重复定义——
  STS 三处（默认/相等/拷贝）需去重检查。
- 粒子数上限 8192 网格自动粗化；amount 0 恒等透传位精确（汇聚终点连续性）。

## patch m041: extrude 颜色/渐变 + tear 多缝（v1.33.0 / Windows v2.34.0）

- `\extrude(depth[,angle[,color[,fade]]])`：color 独立挤出色（默认 -1=阴影色），
  fade 远端亮度百分比渐变；` \tear([amount[,seed[,count]]])`：count 条噪缝
  切 count+1 片。
- **BDN PNG 输出字节序是 R,G,B,A**（byte0=红）——与内部帧格式
  （byte0=蓝）不同！渲染探针/测试断言取像素通道时必须用 byte0 当红。
  本次 extrude 红色测试假失败根因就是断言查了 byte2；目视验证才是真值。
- **内部颜色管线实证结论**：ASS 十六进制整数即 COLORREF（byte0=红），
  revcolor 转成帧序供 sw 使用——extrude 自定义色与阴影色同路径即一致，
  不需要 mgrad/vc 的 RGB 反转（那是 vc 角色存储的独立惯例，勿混淆）。
- 多缝撕裂几何：缝在源空间等距+噪声抖动，piece i 显示区间
  [seam[i-1]+shift[i], seam[i]+shift[i])，shift 随 i 单调递增自然张开缝隙。

## patch m040: 特效质量与性能审计（v1.32.0 / Windows v2.33.0.0，已完成）

- **glitch 反向采集重写**：前向散射留空洞（墨移走后原位置露底），反向采集
  无此问题且色散自然——三样本分离通道（R 超前/B 滞后/G 居中），alpha 取三者
  最小反转字节（=最大不透明度）保轮廓。位移引擎复用。
- **块常数噪声缓存模式**：assemble/dissolve 的噪声只依赖块坐标，逐像素重哈希
  是 256 倍冗余——扫描行游程缓存（bx/by 变化才重算）是通用优化模式。
- **反向采集恒等捷径**：位移为 0 时 GatherBilinear 精确返回原像素——可直读
  scratch 跳过双线性（fur 内部实心像素 scale=0 全命中）。
- 修复：ripple 负值 floor(v-0.5) 系统性偏差 1Q8（floor(v+0.5) 才是全符号最近）；
  mesh 中心 r<0.5 防护无必要（数学无除 r）反致针孔；dissolve 负值镜像语义改钳制。
- mesh 半径外用 r² 比较免 sqrt；透传像素 alpha=ff 时跳过 OverPixel。

### 解析器双链架构（m040b 教训，改解析前必读）

- **预处理链**（`!cmd.Find` 前缀匹配）：把紧凑形式归一化为 cmd+params——
  `params.Add(cmd.Mid(n)), cmd = cmd.Left(n)` 提取后缀；空语句 `;` 是守卫，
  防止短前缀分支（\c/\p/\r/\f 系）吞噬长标签。**该链一旦匹配即终止**，
  所以条件提取必须写在守卫内或自带数值后缀判断，否则裸标签/括号形式被吞。
- **解析链**（`cmd == L"..."` 精确匹配）：消费归一化后的 cmd+params。
  **绝不能在解析链里插前缀提取块**——else-if 会吞掉精确匹配分支
  （m040b 初版错误，5 个测试全灭）。
- 验证紧凑形式的正确方法：紧凑==括号 **且** 两者≠无效果对照——
  仅对比紧凑vs括号会被"两者都失效"欺骗。
- p 开头标签必须置于 pos 守卫与 \p 分支之前；t 开头在 \t 守卫之前。

## patch m044: 逐字动画 flip/cfade（v1.35.0 / Windows v2.36.0.0，已完成）

- `\flip([dur[,stagger[,dir]]])` 逐字侧缘翻正入场；`\cfade([dur[,stagger[,mode[,dir]]]])` 逐字淡入/淡出。
  dur/stagger 厘秒，dir 扫描/入场方向。RTL 方向在解析后反转时序向量实现。
- **alpha 变异必须在 per-word 循环顶部的颜色预计算之前应用**——sw[] 颜色在循环顶部固化，
  在 Paint 前变异 alpha 是无操作（CFPAINT 探针 aprimary=0 实证）；角度变异能幸存只是因为
  旋转在栅格化时才消费。flip/cfade 的不对称由此而来。
- **事件相对时间是 time 参数而非 rt**（rt 是绝对流时间，REFERENCE_TIME）。
- 变异守卫（m_flipApplied 等）依赖 m_fAnimated=true 的逐帧重建词对象——
  解析时必须标记，否则动画冻结在第 0 帧。kk 不需要是因为它跳过绘制时序。
- 逐字拆分复用 arc/wave/kk 的码点切分基建（代理对完整），CWord::Append 拒绝合并。
- tests/flipcfade.py：淡入 alpha 12750→256042 近单调、淡出→1124、flip 46 帧运行。
- **版本提升是发版前置条件**：tag 管线的版本校验读 meson.build version 字段——
  先提升版本再打 tag；Windows 树对应 VSFilterMod.rc 的 FILEVERSION/ProductVersion 四处。

## patch m046: 方向填充 fill + 动画正确性批次（v1.36.0 / Windows v2.37.0.0，已完成）

- `\fill([prog[,dir[,mode[,speed[,feather]]]]])` 方向填充：mode 0 扫色（副色卡拉OK式）
  /1 显现，dir 四方向，speed 自动推进 %/秒，feather 柔边。覆盖实心+描边+投影整体。
- **架构关键**：fill 不是画布替换效果而是调制效果——在捕获后就地调制 evtPixels，
  所有下游合成器（echo/reflect/几何替换/主拷贝）自动携带填充，与一切画布效果正确组合。
- **reveal 的 cov==0 陷阱**：未覆盖像素必须主动隐藏（keep=0 缩放），提前 skip 会把
  未填充侧留在画面上——扫色模式的 cov<=0 skip 逻辑不能直接复用到 reveal。
- **BDN 输出裁剪陷阱**：PNG 按事件墨迹 bbox 裁剪且 XML Graphic 带 X/Y/Width/Height——
  方向性断言必须用 XML 偏移重建帧坐标，用帧中点切割裁剪图测量必然垃圾数据。
- 动画正确性：`\hue/`\posterize/`\grain/`\erode/`\crt 补上 CalcAnimation——
  `\t` 下逐帧插值而非跳变。hue 矩阵是解析时预计算的，需新增 hueDeg 字段做插值源。
- 审计方法学：IsAnimated() 恒真（本 fork 玩家端逐帧渲染无像素缓存问题）；
  `\t` 分支自动 m_fAnimated=true 逐帧重解析；内在动画（ripple/fur/glitch/kk）
  在合成器/绘制层消费时间，本就逐帧正确——真正缺口只有缺 CalcAnimation 的标签。


## patch m054/m055: mesh warp + LED 灯珠矩阵（v1.44.0 / Windows v2.45.0.0）

- `\warp(x0,y0,x1,y1,cols,rows,nodes...)`：用户工作区补丁两树对齐验证；参考矩形输出像素、
  行优先节点网格、网格内双线性搬运、网格外刚性跟随最近边界。tests/warp.py 覆盖恒等/平移/缩放/界外。
- `\led(cols,rows[,size[,shape[,glow]]])`：事件捕获画布重构为离散灯珠，和 CRT 扫描线完全不同。
  cols/rows 是跨事件 bbox 的横竖灯珠数；size 直径 px（0 自动）；shape 0圆/1方；glow 半径
  （-1 自动/0 关闭），`\glowc` 染光晕。`\led0` 位精确关闭。
- LED 采样数学：内部像素低字节是蓝、bit16 是红且 RGB 已预乘；单元格平均色必须
  `sum(channel)*255/sum(opacity)`，覆盖率是 `sum(opacity)/(cellW*cellH*255)`。漏乘 255 会把灯珠压黑。
- LED 是替换重构：先积分采样并缓存每格颜色/亮度，再清空原连续墨迹区，先画光晕再画热核。
  bbox 必须在调制后按 beadRadius+glowRadius+2 膨胀，否则光晕被合成裁剪（m051 同类教训）。
- BDN PNG 是 RGBA 字节序；内部帧是 BGRA。LED 测试断言 low-alpha 外环颜色可验证 `\glowc` 染色。

## patch m056: contour/stripe 线条特效（v1.45.0 / Windows v2.46.0.0）

- `\contour(width[,gap[,count]])`：事件画布外轮廓距离场重构。关键点是先用区域边缘洪泛填充
  区分外部透明区与字洞，字洞当作外轮廓内部；否则 O/0 只会贴内外边缘描边，无法形成嵌套圆环。
  字洞内无源墨色，线条用主色+主 alpha 重建。EDT 用 Felzenszwalb 两次 1D 分解，sqrt 可跨平台。
- `\stripe(width[,gap[,angle[,count[,mode]]]])`：平行线填充；angle 是线方向（0水平/90竖直），
  count 0 不限、正数居中限制；mode 0 透明间隙，mode 1 保持轮廓 alpha 并用副色填间隙（截图式双色条纹）。
- 解析前缀：`contour` 必须置于裸 `c` 颜色分支前，`stripe` 必须置于裸 `s` 删除线分支前；两者都支持数字简写。
- tests/linefx.py 用矢量矩形精确验证方向/数量/粗细/间距，用 O 中心区域验证字洞嵌套；特效标签必须放在 `\p1` 之前才对绘图生效。


## v1.50.0 / Windows v2.51.0.0: 缩放/字号小数解析（已完成）

- \fscx/\fscy/\fs 原先用 wcstol/WcsToL 整数解析（RTS.cpp ParseSSATag），\fscx103.47 被截成 103；追踪序列帧缩放一卡一卡的根因，用户靠 \fscx1000 + 小 fs 绕过。已改 wcstod/WcsToD，\t 动画照常插值。
- 一致性基线 tests/consistency/expected.txt 的 'Fractional values' 行（\fs40.5\fscx99.5）原按截断值录制，已按小数重录；改动解析精度时必须同步。
- 回归测试 tests/fscfrac.py。
- 未做（设计已评估）：\fs 动画仍受 GDI lfHeight 整数量化(1/8px)+hinting 影响；方案=动画事件用固定高参考字号取轮廓，比例折进 fontScale（含 fontSpacing 反比补偿），仅对带 \t 字号动画的事件启用以保持静态字幕位精确。

## patch m058: 扁平像素块 pixel（v1.49.0 / Windows v2.50.0.0，已完成）

- `\pixel(size[,shape[,gap[,cols[,rows[,threshold]]]]])`：事件捕获画布积分到点阵，
  覆盖率达标格子重建为扁平方块/圆块；shape 沿用 LED 数值（0圆/1方）但默认 1 方形，
  无光晕/热核/亮度塑形，和 LED 是不同视觉。`\pixel0` 位精确关闭。
- 自动数量时节距=size+gap 且点阵居中于事件墨迹盒；固定 cols/rows 时节距由墨迹盒均布，
  绘制尺寸被 `pitch-gap` 钳制以保住净间距——文档必须说明这个交互，避免用户以为 gap 被忽略。
- 采样数学沿用 LED 的预乘色均值（sum(channel)*255/sum opacity）；覆盖率阈值默认20%。
  输出 alpha 用格内最大源不透明度而非覆盖率——这是有意的二值化像素风，不要“修正”为
  连续抗锯齿亮度，否则截图式均匀方块会退化。
- 方形用解析矩形面积覆盖、圆形用 4x4 超采样椭圆；只吃 double 乘除/比较，无三角函数，
  跨平台位稳定。清除区域必须包含原连续墨迹盒，否则阈值不达标格子会残留原字形。
- 解析器 p 前缀冲突：紧凑 `\pixel4` 提取块必须置于裸 `\p` 分支前；Windows 树用 wcstod，
  cross 树用 vsfm::WcsToD。TypeSub schema enum 值 0圆/1方，preset 方形默认。

## patch m057: LED/contour/stripe refinement（v1.46.0 / Windows v2.47.0.0）

- `\led` 第六参数 edge：0 硬边（核心覆盖二值），正值为边缘过渡宽度px；硬边是用户明确要求，柔化由 edge 或外层 `\blur` 负责。
- `\contour` 改为 2x 覆盖率超采样+细网格 EDT+4 子样本平均，修复输出分辨率二值 EDT 的锯齿；不要再退回输出分辨率二值掩膜。
- `\stripe` mode1 同时插值 rgb 与 opacity，副色 alpha 来自 `\2a`；`\2a&HFF&` 时间隙必须透明。

