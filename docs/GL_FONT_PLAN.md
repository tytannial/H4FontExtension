# GL 直出字体绘制方案（FreeType + H4CN + H4GL）

> 目标一句话：**让 H4GL 在 OpenGL 层、按窗口输出分辨率，用 FreeType 直接光栅化并绘制
> HoMM4 的文字**，绕开"游戏内部低分辨率 → 被 H4GL 放大"的糊化链路，使中英文在任意窗口
> 尺寸下都清晰。
>
> 本文是设计与实施计划，不是代码。状态与待办落地后回填 `docs/TODO.md`。

---

## 0. 结论摘要（先读这段）

- **技术上可行**：三块拼图各自都已被验证——H4CN 已能拦截游戏文字（本项目 7 个 hook）；
  H4GL 已拥有 GL 上下文；FreeType 是成熟的 CPU 光栅器（1 字节/像素灰度、按需、任意字体）。
- **"清晰"来自"在输出分辨率绘制"，与光栅器无关**。MSDF（D2GL 的做法）/ FreeType / 甚至 GDI
  都是可替换的光栅器；选 FreeType 是因为：体积小（1B/px、紧包围盒、按需缓存）、不依赖离线烘焙
  管线、能处理 H4CN.toml 里的任意字体、对小字号有 hinting/亚像素控制。
- **真正的难点不在光栅器，而在 H4GL 侧的两个架构问题**：
  1. **绘制顺序/遮挡**：H4GL 的 `IDrawSurface7::Blt/BltFast/Flip/Lock` 是空实现
     （`HeroesGL/src/Heroes4GL/IDrawSurface7.cpp:54-81`），它只把**整帧纹理**上传再缩放，
     **没有逐绘制信息**。文字若作顶层 overlay，世界/地图文字会盖在前景物体上。
  2. **覆盖一致性**：只 hook 了 7 个路径；"系统2"富文本引擎（`docs/TODO.md` P3）未 hook，
     那部分文字仍留在帧缓冲里被放大 → 同屏清晰字/模糊字混排。
- **推荐路线**：先做 **路线 A（UI overlay）** 打通"拦截→交接→FreeType→GL 绘制→坐标/裁剪"
  全链路；确认观感后再评估 **路线 B（H4GL 逐绘制化）** 以解决世界文字保序。

---

## 1. 目标与非目标

### 目标
- H4GL 在 GL 管线内、按**最终窗口分辨率**光栅化并绘制文字（中英混排）。
- 复用 H4CN 对游戏文字函数的拦截与字体/字号映射（H4CN.toml）。
- 保持与现有测量/换行/行高完全一致（不能引入滚动条除零，见 AGENTS 硬约束）。
- 可开关、可逐字号覆盖、失败可回落现有 GDI 路径。

### 非目标（本期不做，另立方案）
- 运动预测 / 补帧（见与 D2GL 的对比讨论）。
- 3D/任意缩放的尺度无关文字（我们按最终尺寸 1:1 绘制，不需要 MSDF 的尺度无关性）。
- 替换游戏 UI 布局系统；只替换"像素绘制"这一层。

---

## 2. 现状与关键约束

| 组件 | 现状 | 对方案的约束 |
|---|---|---|
| **H4CN** | 7 个 hook（`0x71BD50/0x71BDE0/0x71BE40/0x71C100/0x71C5E0/0x71C7F0/0x71C900`）全量替换，掌握 `(文本, x, y, t_font, 颜色, 阴影, 裁剪)`；`GlyphRouter` 统一"原版位图 vs GDI"；写进游戏 RGB565 表面 | 是"知道画什么"的唯一来源；HD 文字的 advance 必须与它的 `get_width/wrap` 一致 |
| **H4GL** | DDraw→GL 呈现层；`modesList` 支持到 2560×1600；默认 Hermite 插值；`Blt/Flip/Lock` 空实现，整帧纹理上传缩放 | 拥有 GL 上下文；但**无逐绘制信息**，需新增文字绘制通道 |
| **同进程** | H4CN 以 `mods\H4CN.mod` 被 H4GL 的 `Mods::Load` 加载 | 通信可**直接导出 API / 共享内存**，不必 IPC |
| **字体** | H4CN.toml 允许任意已装字体名 | FreeType 需从 HFONT `GetFontData` 取字节或解析字体路径 |

---

## 3. 总体架构

```
            ┌─────────────────────── H4CN (mod, 同进程) ───────────────────────┐
游戏文字调用 │ 7 个 hook ──► 解析 (文本/几何/字体/颜色/阴影/裁剪/顺序)          │
            │        └──► 生成 "文字显示列表" (GlTextItem[])                     │
            │        └──► 回落开关: gl_text=false / 未覆盖路径 → 现有 GDI 路径    │
            └───────────────────────────────┬──────────────────────────────────┘
                                             │  H4GL_Text_Submit()  (导出 API 或共享内存)
                                             ▼
            ┌─────────────────────────── H4GL (ddraw.dll, 拥有 GL) ─────────────┐
            │ FreeType 子系统: (face, px) FT_Face → 灰度位图 → 动态图集纹理      │
            │ 坐标映射: 内部(x,y) × viewport/scale → 窗口坐标 (+ letterbox/aspect)│
            │ 绘制: 取图集 UV，画四边形，按 fg/shadow 混合                        │
            │ 顺序: 路线A=present 后叠加(UI)；路线B=插入命令缓冲(按 order tag)     │
            └──────────────────────────────────────────────────────────────────┘
```

**三个必须同时成立的不变量**
1. **度量一致**：H4CN 的 `get_width/wrap/get_wrapped_height` 与 H4GL 实际绘制的 advance
   必须逐字一致（否则 #5/#6/#7 行数不一致 → 滚动条除零）。→ 见 §6。
2. **坐标一致**：H4GL 的"内部→窗口"映射必须与它放大帧缓冲用的 viewport 变换完全一致，
   否则文字与背景错位。→ 见 §7。
3. **可回落**：任一环节失败/未覆盖 → 走现有 GDI 路径，绝不出现"字消失"。→ 见 §6。

---

## 4. 路线选择

### 路线 A：UI overlay（先做）
H4GL 在把放大后的帧缓冲画到窗口后，再把 HD 文字画在其上。
- **优点**：不动 H4GL 的"整帧纹理"绘制模型，工程量小；能立刻拿到"输出分辨率绘制"的清晰度。
- **缺点**：文字永远在最上层 → **世界/地图/战斗里的文字遮挡顺序错误**。
- **适用**：UI 层文字（菜单、对话框、按钮、tooltip、文本窗）——这些本来就在最上层。

### 路线 B：H4GL 逐绘制化（后续，质变）
把 H4GL 从"整帧纹理"升级为 D2GL 式的**逐绘制命令缓冲**：游戏的绘制与 HD 文字按**请求顺序**
提交，文字插到正确位置。
- **优点**：世界文字保序；同时为将来的运动预测/特效打好基础。
- **缺点**：大工程，需理解并接管 H4GL 的绘制/合成；风险高。

> 本方案按 **A → B** 递进；Phase 0–2 只做 A。

---

## 5. FreeType 子系统设计（H4GL 侧）

### 5.1 字体来源（不依赖注册表路径）
- H4CN 已经用 `CreateFontW` 选中字体；H4GL 可用 **`GetFontData(hdc, 0, 0, 0, 0)` 取整份
  TrueType 字节**，再 `FT_New_Memory_Face`。避免解析字体文件名/注册表，且与 GDI 选中的**同一
  字体**一致。
- 例外：TTC/OTF 集合字体 `GetFontData` 行为受限 → 备选按 `%WINDIR%\Fonts` / 注册表解析路径。
- 缓存：`(face_name, px_size)` → `FT_Face`（或一个 Face + 多次 `FT_Set_Pixel_Sizes`）。

### 5.2 光栅化参数（针对 CJK 小字）
- 装载：`FT_LOAD_TARGET_LIGHT`（只竖向 hint，CJK 小字最稳）或 `FT_LOAD_NO_HINTING` +
  **亚像素定位**（分数原点，改善字距/位置）；按 size 可调。
- 渲染：`FT_RENDER_MODE_NORMAL`（8-bit 灰度）。
- 修正：可调 gamma / stem darkening（对应现在 H4CN 的 `coverage_gamma`）。
- **在窗口分辨率对应的像素尺寸**光栅化（内部 size × H4GL 缩放），实现 1:1 清晰。

### 5.3 图集与缓存
- 动态打包（shelf / skyline）进一张或多张 1024²/2048² 的 `GL_R8`（灰度）纹理；描边/阴影若需
  额外通道再用 `GL_RG8`。
- 键：`(face, px, load_flags)`；命中复用；LRU 淘汰。
- 体积估算（对比 MSDF）：

  | 方案 | 每字形 | CJK(≈5000 字) |
  |---|---|---|
  | MSDF 32px、padding 6、RGB8 | ~5.8 KB | ~29 MB（多张页） |
  | FreeType 灰度、紧包围盒、1B/px | ~0.3 KB/字号 | ~1.6 MB/字号，按需/可淘汰 |

- 结论：FreeType **显著省体积**，且**无离线烘焙管线**、**支持任意字体**。

### 5.4 描边 / 阴影 / 混色
- 阴影：复用游戏语义（偏移 1px 右下 + 阴影色）。可在 CPU 侧生成一张阴影位图，或在 GL 里
  画两遍（偏移 + 颜色）。
- 混色：把 H4CN 传来的 `fg_color` / `shadow_color`（RGB565 或展开 RGB888）作为 uniform/顶点色，
  在片元里 `mix(bg, fg, coverage)`；注意与 H4GL 现有色彩空间/后处理一致。

---

## 6. H4CN 侧改造

### 6.1 新增"文字显示列表"导出
- 每条 `GlTextItem`（草案）：
  ```cpp
  struct GlTextItem {
    uint32_t code;        // 已解码的单字（GBK→Unicode 或原码）
    int32_t  x, y;        // 内部坐标（该字 pen）
    int32_t  face_id;     // 映射到 H4CN 的 face（字符串/索引）
    int32_t  px_size;     // 该字号（t_font::size 解析后的目标像素）
    uint32_t fg_rgb, shadow_rgb;
    uint8_t  flags;       // shadow on/off、是否保留原版 ASCII、order/layer tag
    int32_t  clip[4];     // 裁剪矩形（-1 = 无）
  };
  ```
- 更优：**按 run/行**提交（同 face/size/color/clip 的连续字符合并），减少条目数。

### 6.2 双模式与回落
- 新配置 `[render].gl_text`（全局 + 逐字号覆盖，沿用 H4CN.toml 范式）。
- `gl_text=true`：该路径**不再写 565 表面**（或写"占位"），把显示列表交给 H4GL。
- `gl_text=false` 或 H4GL 未响应/未覆盖的路径：走现有 GDI 绘制。
- 必须保证**任意组合下都不缺字**：未覆盖路径仍由 GDI 画。

### 6.3 度量一致性（关键，防除零）
- H4CN 的 `get_width/wrap/get_wrapped_height` 仍用现有 advance 模型。
- HD 字形的 advance 必须**与之一致**。两种做法：
  1. H4GL 用 FreeType 的 advance，**但由 H4CN 校验/对齐**（取整策略统一）；或
  2. **由 H4CN 决定 advance 并随显示列表下发**（H4GL 只用它排版，不用 FreeType advance）。
- 推荐 **做法 2**：advance 的"唯一真相"留在 H4CN，杜绝两套度量漂移。
- 首末 bearing 的 trim 策略与现在保持一致（AGENTS：目前不 trim）。

### 6.4 原版 ASCII 的兼容
- 现有 `[render].ascii_original`（原版 .fon 位图）可继续生效：ASCII 可仍走原版位图（在
  565 表面），只有 CJK/其他走 GL 文字。避免"清晰 CJK + 模糊 ASCII"混排；也可全走 GL。

---

## 7. H4GL 侧改造

### 7.1 通信
- **首选**：H4GL 导出 `H4GL_Text_BeginFrame / Submit / EndFrame`（`__stdcall`），H4CN 用
  `GetProcAddress` 调用（同进程、H4CN 由 H4GL 加载）。
- 备选：命名共享内存 + 事件做帧同步（若不想改 H4GL 的导出表）。
- 版本握手：导出里带一个 ABI 版本号，H4CN 校验失败即回落 GDI。

### 7.2 帧同步
- 每帧：`BeginFrame`（清空列表）→ H4CN 在游戏渲染期 `Submit` → H4GL 在 present 时
  `EndFrame` 消费并绘制。
- 双缓冲/序号防止撕裂；resize 时重建图集/变换。

### 7.3 坐标映射
- H4GL 已知 `mode`（游戏内部分辨率）与 `viewport`（窗口矩形）及 aspect 选项。
- 映射：`window = viewport.origin + (internal - 0) * (viewport.size / mode.size)`，
  并处理 letterbox/keep-aspect。**必须复用 H4GL 放大帧缓冲用的同一套变换**。

### 7.4 绘制与顺序
- **路线 A**：在 present 之后，于窗口坐标系画四边形（scissor/着色器裁剪到 clip rect）。
- **路线 B**：把文字条目按 `order/layer tag` 插入 H4GL 的命令缓冲（需 H4GL 逐绘制化）。

### 7.5 与 H4GL 现有 GL 状态共存
- 绑定自己的 VAO/VBO/着色器/纹理单元；绘制后恢复 H4GL 的状态（混合、视口、纹理）。
- 不要破坏 H4GL 的 upscaler/postfx 管线。

---

## 8. 分阶段实施（每阶段都可验证，先小后大）

| 阶段 | 内容 | 产出 | 验证 |
|---|---|---|---|
| **Phase 0** | H4GL 内加 FreeType，渲染一条**固定测试串**到窗口（不接 H4CN） | FreeType→图集→GL 绘制管线 | 与 GDI 同串并排截图对比；确认 hinting/gamma |
| **Phase 1** | H4CN 导出显示列表；H4GL 加**调试 overlay** 画出来 | 端到端"拦截→交接→绘制" | 位置/缩放/颜色/裁剪与游戏内文字对齐 |
| **Phase 2** | 集成 UI 层（路线 A）；`[render].gl_text`；回落 GDI；度量对齐 | 可开关的可用版本 | 多界面实测；`H4CN.log`；性能 |
| **Phase 3** | 覆盖系统2 / 世界文字；评估路线 B（逐绘制化） | 一致性/保序 | 混排不再清晰/模糊混杂 |
| **Phase 4** | 图集/缓存/性能优化；描边/阴影打磨 | 打磨 | perf 对比、体积对比 |

---

## 9. 风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| 绘制顺序/遮挡 | 世界文字盖在前景上 | 路线 A 限 UI 层；路线 B 逐绘制化 |
| 覆盖不全（系统2 未 hook） | 清晰/模糊混排 | Phase 3 补 hook；或先只对已覆盖路径启用 |
| 度量漂移 | 行数不一致 → 滚动条除零崩溃 | advance 唯一真相在 H4CN（§6.3） |
| 字体来源失败（GetFontData/TTC） | 部分字体画不出 | 回落 GDI；备选解析字体路径 |
| FreeType 许可 | 合规 | FTL（BSD 类，需署名）；不要抄 GPLv3 的 D2GL 代码 |
| GL 状态冲突 | H4GL 渲染异常 | 保存/恢复状态；独立 VAO/着色器 |
| 性能 | 帧率下降 | 字形缓存；按 run 合并提交；perf_log 实测 |

---

## 10. 配置草案

`H4CN.toml`（沿用现有"全局 + 逐字号"范式）：
```toml
[render]
gl_text = false          # 总开关；true 时文字交给 H4GL 在窗口分辨率绘制
# [fonts.<size>] gl_text = true/false   # 逐字号覆盖
```
`H4GL`（ini）：FreeType 相关（hinting 模式、gamma、图集上限、是否接管文字）。

---

## 11. 开放问题

1. H4GL 的"逐绘制化"（路线 B）工程量与风险需先评估——是否值得，取决于世界文字遮挡在实测中
   有多碍眼。
2. FreeType 的 advance 与 GDI advance 的**取整/亚像素**差异对现有断行的影响需实测。
3. 描边/阴影是 CPU 预生成还是 GL 双遍，取决于观感与性能。
4. 系统2 富文本引擎的 hook（`docs/TODO.md` P3）是 Phase 3 的前置。
5. 与 H4GL 的色彩空间/后处理（gamma、FXAA、LUT）叠加后文字是否需反向补偿。
