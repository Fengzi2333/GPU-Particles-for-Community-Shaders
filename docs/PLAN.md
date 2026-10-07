# 老滚5 GPU 粒子系统 —— 项目方案与调研纪要

> 本文档记录"给上古卷轴5写 mod，将 billboard 特效升级为粒子特效"方向上的
> 技术调研结论、方案设计与决策点。持续更新。

> ⚠️ **工作边界（先读这条）**：本项目**只负责 `D:\Documents\SSEMod\NewMod\` 内的
> 代码 / 构建 / 打包 / 文档**。**Mod Organizer 2 及其配置、启用了哪些 mod、
> 游戏启动与实机测试，一律由用户自己负责；本项目不介入、不代劳、不擅自改动。**
> 详见 [§15 工作边界与协作约定](#15-工作边界与协作约定用户划定2026-09-28)。

## 0. 项目目标

最初目标：把老滚5 中大量"面向摄像机贴图（billboard / EffectShader）"实现的特效
（如召唤仆从紫色光门、黎明守卫先祖林地巨大光柱）改成粒子特效。

**最终收敛方向**：不逐个替换特效，而是**做一个新的 GPU 粒子系统 + 数据驱动内容接口**，
升级天际原生粒子系统的能力上限，让其他 mod 作者来填充内容（基础设施 / 框架类 mod）。

## 1. 目录结构

```
D:\Documents\SSEMod\NewMod\
├── .vscode\                       → settings.json（cmake.sourceDirectory 指向 CommunityShaders）
├── docs\                          → 文档目录（PLAN.md / CS-feature-map.md）
├── extern\  ──Junction──▶  D:\Documents\SSEMod\extern\   （集中管理外部依赖）
└── skse-clibng-template\          → SKSE 插件脚手架（当前未用）
```

- `extern` 是 NTFS **Junction**（目录联接），不是 `.lnk` 快捷方式；文件系统 / CMake / VS Code 均可透明访问。
- 外部依赖统一放在 `D:\Documents\SSEMod\extern\`。

## 1.1 目录与 extern 只读约定（2026-09-28 调整）

- **`CommunityShaders\`（本目录下）** = CS 的 **工作副本 / fork**：GPUParticles feature 的
  代码、shader、emitter 内容都放这里，**编译也在这里**（产物 `CommunityShaders\build\<preset>\`）。
- **`extern\`**（NTFS Junction → `D:\Documents\SSEMod\extern\`）= **只读参考**：只用于查 API /
  对照上游，**不再修改、不再编译**。（原先误把 feature 代码与 `build/` 写进了 extern，已还原。）
- **构建脚本在 `tools\`**：`cs-configure-all.bat`（configure ALL，装 vcpkg 依赖）、
  `cs-build-aio.bat`（构建 `AIO` 目标 → `CommunityShaders\build\ALL\aio\` 可直接拷贝的部署树）、
  `cs-build-task.bat`（**推荐**的增量门禁：只编已配置好的 `build\ALL` 里的 `CommunityShaders` 目标，
  输出直接打到控制台（不再写 `_build-task.log`），几秒~几分钟出结果，专用于「改完能否编过」的快速往返）、
  `cs-build-devfast.bat`（Ninja 快速 DLL，仅用于「能否编过」）。
- ⚠️ `build\Dev-Fast`（Ninja）**尚未 configure**，直接跑 `cs-build-devfast.bat` 会报
  `not a CMake build directory (missing CMakeCache.txt)`；要用它须先手工执行一次
  `cmake -S . --preset=Dev-Fast`（需 vcpkg / 代理，耗时较长）。日常增量验证请优先用
  `cs-build-task.bat`（复用它已存在的 `build\ALL` 配置，**无需**重新 configure）。
- fork 不带 `.git`（纯拷贝），因此 `CMakeLists.txt` 的 `git describe` 会命中 **NewMod 仓库**，
  `Build version` 显示为 NewMod 的短 hash（如 `f41b00f-dirty`），属预期、仅影响版本字符串。

## 2. 核心结论速览

1. 老滚5 的 billboard 特效 = **EffectShader**（`TESEffectShader` / `BSEffectShaderProperty`），
   是 `.fx` 编译的、始终面向摄像机的四边形，**不含任何粒子运动学信息**。
2. "把 billboard 换成粒子"发生在**数据 / 逻辑层**，不是渲染层；CommunityShaders 是**渲染层**框架。
3. 因此本项目主体 = **新 GPU 粒子系统**，渲染平台依托 CommunityShaders。
4. 新粒子系统以 **CS 官方 Feature 模板**接入（feature 生命周期、Buffer / ConstantBuffer、compute shader 均已备好）。
5. 项目命门是**内容接口设计**；已定：**配置优先（面向所有人）+ Papyrus 仅开发者层**。
6. 单张 billboard 画不了"一团体积光"；体积光走"**体积发射器 + 软粒子堆叠**"（属粒子系统）或
   独立的**真体积渲染**模块，详见 §5.6。
7. 流水线为 **5 阶段**（发射 / 模拟+DeadList / 剔除 / 排序 / 渲染）；数据分**两级**
   （Per-Particle 状态 + Per-Emitter 参数）；**排序仅 alpha 需要，additive 跳过**（见 §5.1~§5.4、§5.8）。
8. 与 CS 的能力分工对照（哪些**直接复用 / 参考改写 / 自研**）见配套速查表
   [`CS-feature-map.md`](./CS-feature-map.md)——**避免重复造轮子**。
9. **当前状态（2026-09-30）**：MVP 闭环已在游戏内画出粒子（§14.9.1 的两个 bug 已修）；方向 A 三项功能完善已落地
   （贴图 / 软粒子 / 曲线，见 **§16**）；**性能问题已定位并修复** —— 根因是 `GPUParticles::Reset()` 被 CS
   每帧调用（`Present` hook）而每帧重建资源 + 重编译 3 个 shader（56-57 → 13-14 fps），详见 **§19**；
   修复代码**已增量编译通过、零诊断**（§19.9），并**已在实机闭环确认**：**55-56 fps**（基线 56-57，
   净损耗 ~1-2 fps 属渲染粒子的正常开销）、日志**零** `Failed to compile shader`（详见 **§19.11**）；
   §17 的归因清单已被 §19 更新；版本基线与「全黑」结论见 **§18**。
10. **发射子系统与全局粒子池的重构设计（D1 / D2 / D4 / D5 / D6 / D7）**已独立成册：
    [`particle-emission-pool.md`](./particle-emission-pool.md)——**现状盘点 / 数据模型 / 改动清单 / 3 步实施顺序**
    都在其中；本文不再展开该线细节，只保留交叉引用。


## 3. 背景：老滚5 的特效体系

- billboard 特效引用链：

  ```
  Spell → MagicEffect → castingArt / hitEffectArt
  天气 → BGSReferenceEffect ─┬─ BGSArtObject ─→ NIF 粒子系统 或 EffectShader
  场景静态放置 / Activator ──┴─ TESEffectShader ─→ .fx billboard
  ```

- EffectShader 数据仅有：贴图、填充 / 边缘色、混合模式、运行时少量参数（fill / emissive / alpha）。
  没有"粒子数量 / 发射源 / 速度 / 生命周期 / 轨迹"。

## 4. CommunityShaders 架构调研（渲染平台）

- CS 是 SKSE 插件，hook `BSShader::BeginTechnique`、`BSEffectShader_SetupGeometry`、
  `RenderPassImmediately` 等，替换 / 增强 shader（光照、阴影、PBR、体积光、SSGI…）。
- 现有粒子相关能力：
  - `package/Shaders/Particle.hlsl` 已做：方向光 + 阴影、环境光 + IBL、LightLimitFix 集群光、降水 / 雨滴。
  - **缺失**：软粒子（soft particles）、粒子投射阴影、强模拟能力（原生 NiParticleSystem 上限低）。
- Feature 生命周期（`src/Feature.h`）：
  `Load → PostPostLoad（装 hook）→ DataLoaded → SetupResources（建 GPU 资源）→
  EarlyPrepass / Prepass / ReflectionsPrepass（每帧）→ Reset`，另含 `DrawSettings`（ImGui）、
  `LoadSettings / SaveSettings / RestoreDefaultSettings`（JSON 序列化）。
- 资源封装（`src/Buffer.h`）：`StructuredBuffer`（SRV / UAV）、`Buffer`、`ConstantBuffer`、`Texture1D / 2D / 3D`（SRV / UAV / RTV / DSV）。
- 注册新 feature 的 5 步（见 `docs/new-feature-template/NewFeatureReadme.md`）：
  1. `src/Globals.h` 前向声明 + `globals::features` extern；
  2. `src/Globals.cpp` 实例定义；
  3. `src/Feature.cpp` 的 `GetFeatureList()` 加指针；
  4. `features/<FeatureName>/` 目录（shader + ini + 可选 CORE 标记）；
  5. 自定义渲染 pass 参考 `Effects11::DrawVolumetricRays`。

> 📎 **CS 能力对照表**：CS 现有能力 vs 本项目「复用 / 参考 / 自研」的完整清单与速查，
> 见 [`CS-feature-map.md`](./CS-feature-map.md)（GPU 资源封装、深度接口、粒子光照集成点、
> 雾 / 体积光、pass 注入 Hooks、HiZ 遮挡、需自研清单、源码索引等）。

## 5. 技术方案：新 GPU 粒子系统（已拆出为独立文档）

本节已拆出到 tech-design.md（同目录），以下为简表；完整方案（5.1~5.8）见该文档。

- **5.1 总体流水线**：发射 / 模拟+DeadList / 剔除 / 排序 / 渲染 五阶段（①~③ compute，④ 可选，⑤ draw）。
- **5.2 粒子状态缓冲**：Per-Particle（约 64B）与 Per-Emitter 两级分离，粒子只存 `emitterIndex`。**实现现状与方向 A 扩展见 §5.2.1**。
- **5.3 模拟 Compute**：死列表回收（死亡 Append / 发射 Consume）+ 一帧延迟避开同帧 append/consume 竞争。
- **5.4 粒子渲染**：形态（billboard 等）× 混合（Additive/Alpha/Premultiplied）双维度可插拔；MVP 仅 `Additive`。**软粒子实现见 §5.4.1**。
- **5.5 内容接口**：INI 数据驱动（emitter schema），配置优先 + Papyrus 屏蔽到开发者层。
- **5.6 体积光 / 光柱**：体积发射器 + 软粒子 + additive（粒子内）；真体积 raymarch 为独立模块。
- **5.7 Creation Engine 接驳**：深度 `Util::GetCurrentSceneDepthSRV()` / pass hook / 雾·Bloom·SSAO 预期。
- **5.8 视锥剔除**：Gribb-Hartmann 六平面 Culling CS → `DrawInstancedIndirect`。

## 6. 关键技术决策点

| 决策 | 结论 / 倾向 |
|---|---|
| 模拟位置 | **GPU**（compute shader），几十万粒子 + DrawIndirect |
| 渲染形态 | 第一版只实现 **billboard**；做成**可插拔 render mode**（billboard / cross-billboard / ribbon / mesh） |
| 体积光 / 光柱 | 拆两条路：① 粒子体积（体积发射器 + 软粒子，属模块 1/2/4）；② 真体积渲染（raymarch，独立模块，参考 CS `DrawVolumetricRays`） |
| 发射源 | 第一版"配置世界坐标 + 触发源传位置"；动态绑定（魔法 / 骨骼）留迭代二 |
| 碰撞 | 第一版可省略或仅深度缓冲地面碰撞 |
| **数据分层** | **Per-Particle 状态**（~64 B）+ **Per-Emitter 参数表**（blendMode / 贴图 / 曲线），粒子只存 `emitterIndex` |
| **死亡回收** | **Dead List**（`AppendStructuredBuffer`）：死亡 Append、发射 Consume，一帧延迟回收 |
| **半透明排序** | 按混合分流：additive **不排序**（第一版）；alpha / premultiplied 走 **GPU Radix Sort**（后续）或 Weighted Blended OIT |
| **深度 / pass 接驳** | 深度用 CS 现成 `Util::GetCurrentSceneDepthSRV()`；pass 仿 `DrawVolumetricRays` 主动绘制（透明 / 混合阶段） |
| **视锥剔除** | Culling CS 提取 6 平面点积 → `visibleList` + indirect count |
| **内容接口** | **配置优先 + Papyrus 仅开发者层**（已定，见 §9） |

## 7. 分阶段实施计划

1. **MVP（范围：additive + 软粒子 + 视锥剔除）**：新 Feature `GPUParticles`，跑通
   "配置声明 emitter → 发射 / 模拟（含 Dead List）→ 视锥剔除 → instanced billboard 渲染"最短闭环
   （先做固定世界坐标粒子柱 / 光团）。**只做 additive**，不碰半透明排序。
2. **接口完善（配置优先）**：配置文件 emitter 参数完整化（生命周期 / 重力 / 颜色曲线 / 大小曲线 / 贴图 / 混合）+ **体积发射器**；底层 Papyrus API（仅开发者层）随后接入，支持动态触发 / 传位置。
3. **能力扩展**：半透明排序（GPU Radix Sort / OIT）、碰撞、render mode（cross-billboard / ribbon / mesh）、接收 CS 光照 / 阴影、绑定游戏对象、真体积渲染模块。
4. **生态**：文档 + 2~3 示例 + 配合内容 mod 推广。

## 8. extern 依赖清单与定性

| 目录 | 定性 | 说明 |
|---|---|---|
| `CommonLibSSE-NG` | ✅ **必用**（基础依赖） | C++23 SKSE 插件库；`RE::` 类型、hook 工具、`SKSE::GetPapyrusInterface()` |
| `CommunityShaders` | ✅ **渲染平台** | 粒子系统作为其 Feature 接入 |
| `SSEEngineFixs` | ⚠️ **参考**（非依赖） | hook / 内存补丁写法范本；注意它用老 CommonLibSSE，API 与 NG 有差异 |
| `Papyrus Compiler` | ✅ **工具链（用）** | `PapyrusCompiler.exe` / `PapyrusAssembler.exe` / `PCompiler.dll` / `ScriptCompile.bat` |
| `CreationKit_Scripts` | ✅ **工具链（用）** | CK 附带的**原版脚本源**（海量 `.psc`），编译 Papyrus 时的继承 / 引用依赖 |
| `skse64_Scripts` | ✅ **工具链（用）** | SKSE 脚本（`Source/` 源码 + 编译好的 `.pex`） |
| `skse64_src` | ✅ **参考（用）** | SKSE 完整源码（skse64 / loader 等），查 Papyrus 原生函数注册机制 |
| `SkyUICommunity_v6.11_权威源` | ❌ **本项目不用** | 另一项目涉及 |
| `SkyUISrc_github旧版` | ❌ **本项目不用** | 另一项目涉及 |
| `SkyUIUnofficialSDK_github旧版` | ❌ **本项目不用** | 另一项目涉及 |
| `SkyUI_最新版bsa解包` | ❌ **本项目不用** | 另一项目涉及 |
| `InventoryRefreshFix` | ❌ **本项目不用** | 另一项目涉及 |
| `TracyProfiler` | ❌ **本项目不用** | 另一项目涉及 |

> ⚠️ 注意：SkyUI 相关目录、`InventoryRefreshFix`、`TracyProfiler` 是**另一个项目**涉及的，
> 本项目基本不可能用到，**不要在这几个目录上浪费时间**。

### Papyrus 工具链的归属

- 工具链（编译依赖）→ **放 extern**，**现已齐备**：
  - `Papyrus Compiler`：编译器（`PapyrusCompiler.exe` + 依赖 dll + `ScriptCompile.bat`）；
  - `CreationKit_Scripts`：CK 附带的**原版脚本源**（`.psc`），编译时的继承 / 引用依赖；
  - `skse64_Scripts`：SKSE 脚本（`Source/` 源码 + 编译好的 `.pex`）；
  - `skse64_src`：SKSE 完整源码，供查 Papyrus 原生函数注册机制。
- **本项目自己的 `.psc` 脚本** → 属项目内容，**放 mod 项目目录**，不放 extern。

## 9. 已定决策 / 待办

### 已定

- [x] **内容接口形态**：**配置优先 + Papyrus 屏蔽到开发者层**。
  - 面向内容作者 / 普通用户：**纯配置**（JSON / INI），零代码声明 emitter，公开文档**不提 Papyrus**。
  - 面向开发者 / 高级作者：底层 Papyrus API（或直接 C++），用于动态触发、运行时控制、绑定游戏对象。
  - 设计意图：**Papyrus 对所有层级用户屏蔽，只有开发者才接触**。
- [x] Papyrus 工具链已放入 extern（见 §8）。
- [x] 体积光不走单张 billboard，按 §5.6 的两条路径设计。
- [x] **系统架构**（见 §5）：5 阶段流水线；数据**两级分离**（Per-Particle + Per-Emitter）；
  **Dead List** 回收；**additive 优先**（半透明排序延后）；深度 / pass 接驳用 CS 现成能力；视锥剔除。
- [x] **配置文件格式 = INI**，emitter 内容路径 = `Data\SKSE\Plugins\GPUParticles\Emitters\*.ini`（详见 §5.5.1）。
- [x] **MVP 混合模式 = `Additive`**（顺序无关，免排序）；`Alpha` / `Premultiplied` 延后到排序做完（详见 §5.4）。

### 待办

- [ ] 扩展 `Buffer.h`（或改用原生 D3D11）支持 append / consume UAV flag —— Dead List 前置条件
  （见 [`CS-feature-map.md`](./CS-feature-map.md) §4）。**MVP 已用"死亡即重发"绕过**。
- [x] 确定配置文件格式与 schema → **已定 INI + §5.5.2 schema**（原 JSON/INI 议题关闭）。
- [x] 写文档：MVP 骨架蓝图（见 §10）。
- [x] **落地 MVP 代码**：`GPUParticles` Feature 骨架 + "配置 → 模拟 → billboard" 最短闭环
  （实现状态见 §10.8，实现细节与偏离见 §10.10）。
- [x] **编译验证** MVP 闭环 —— `CONFIGURE_EXIT=0` + `DEVFAST2_BUILD_EXIT=0`，
  `[1379/1479] Building ... GPUParticles.cpp.obj` 零诊断（见 §10.8 / §10.9）。
- [x] **游戏内验证** MVP 闭环：粒子已能在场景中正常绘制（§14.9 / §14.9.1 的两个 bug 已修；清单见 §10.8）。
- [ ] **方向 A · 任务 1：贴图采样**（ini 的 `Texture` 字段落地，替代程序化圆形衰减）—— 见 §16.2。
- [ ] **方向 A · 任务 2：软粒子**（采样场景深度做边缘淡出）—— 见 §16.3。
- [ ] **方向 A · 任务 3：颜色 / 尺寸 4 点曲线**（`ColorStart/End` 升级为 `Color0..3`）—— 见 §16.4。
- [ ] **性能归因与优化**：主菜单基线 58 → 17 fps（加 addon 后），先归因后优化 —— 见 §17。
- [ ] 多 emitter 同屏 + 每 emitter 独立 slot 区间（`ParticleData.emitterIndex` 与 `EmitterData` 已预留）。
- [ ] `Alpha` / `Premultiplied` 混合模式（需 GPU Radix Sort 前置，见 §5.4）。
- [x] 视锥剔除 + `DrawInstancedIndirect`（见 §5.7 / §5.8）—— **已实现**（死槽 + 视锥剔除 + GPU 侧计数），
  实现与验证记录见 **§20**；实机 fps 对照待跑。

## 10. MVP 骨架蓝图（`GPUParticles` Feature）

> 本节是**写代码的蓝图**，所有 API 均已对 CS 源码逐一核实（见 10.3）。
> 代码落地在 **CS 源码树内**（`NewMod/extern/CommunityShaders/`，junction 指向 `D:\Documents\SSEMod\extern\CommunityShaders`），
> 理由：① `NewMod/.vscode/settings.json` 的 `cmake.sourceDirectory` 指向 `CommunityShaders`，这是当前唯一可构建的目标；
> ② CS 的 `features/` 机制本就支持**独立 feature 开发 + 独立打包**（`CMakeLists.txt` 有 `${FEATURE}-${UTC_NOW}.zip` 单 feature 打包目标）。

### 10.1 MVP 范围

**最短闭环**：`ini 配置 → 读入 → GPU 模拟 CS → billboard 渲染`

**明确砍掉**（结构预留、逻辑不做）：

| 砍掉项 | MVP 替代 |
|---|---|
| Dead List 回收（需扩展 `Buffer.h`） | **死亡即重新发射**（`life >= maxLife` 时按 emitter 参数重置该槽位） |
| 视锥剔除 + `DrawInstancedIndirect` | 固定 `MaxParticles` 的 `DrawInstanced`（先全量画）—— **已由 §20 补齐**（现为 `CullCS.hlsl` + `DrawInstancedIndirect`，且把死槽也一并剔除） |
| 半透明排序 | 仅 `Additive`（顺序无关，天然正确） |
| 软粒子 / CS 光照接入 / 雾 | 不做，优先验证几何与闭环正确性 |
| 多 emitter 同屏 | **单 emitter**，但 `ParticleData` 保留 `EmitterIndex`（多 emitter 时不返工） |

### 10.2 文件清单

**新增**

| 文件 | 作用 |
|---|---|
| `src/Features/GPUParticles.h` | Feature 声明（元数据 / Settings / CB 结构 / 资源成员） |
| `src/Features/GPUParticles.cpp` | Feature 实现（ini 解析 / 资源创建 / 每帧模拟 + 绘制） |
| `features/GPUParticles/Shaders/Features/GPUParticles.ini` | feature 行为 ini（`[Info] Version`），CMake 自动收集进版本表 |
| `features/GPUParticles/Shaders/GPUParticles/GPUParticles.hlsli` | 共享结构 + hash/工具函数 |
| `features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl` | 粒子模拟（compute） |
| `features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl` | billboard 展开（vertex） |
| `features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl` | 采样贴图 + 生命期颜色（pixel） |
| `package/SKSE/Plugins/GPUParticles/Emitters/default.ini` | 示例 emitter（内容作者入口） |

**修改（注册 3 处）**

1. `src/Globals.h`：前向声明 `struct GPUParticles;` + `namespace features { extern GPUParticles gpuParticles; }`
2. `src/Globals.cpp`：`#include "Features/GPUParticles.h"` + `GPUParticles gpuParticles{};`
3. `src/Feature.cpp`：`#include "Features/GPUParticles.h"` + `&globals::features::gpuParticles,`（加进 `GetFeatureList()`）

> ✅ **无需改 `CMakeLists.txt`**（已核实 `cmake/AddCXXFiles.cmake`）：
> `GLOB_RECURSE src/*.cpp` 自动纳入新源文件；`features/*/Shaders/Features/*.ini` 自动 glob 进 `FEATURE_MINIMAL_VERSIONS`；
> `features/*/Shaders` 自动加入 shader include 路径。**新增 feature 零 CMake 改动。**

### 10.3 已核实的 CS API（写代码依据）

| 用途 | API | 出处 |
|---|---|---|
| 设备 / 上下文 | `globals::d3d::device` / `globals::d3d::context` | `Globals.h:88-89` |
| 渲染器 | `globals::game::renderer`（`RE::BSGraphics::Renderer*`） | `Globals.h:199` |
| 相机数据 | `globals::game::frameBufferCached` | `Globals.h:229` |
| 主 RT | `renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].RTV` | `Effects11.cpp:695,862` |
| 帧时间 | `globals::game::deltaTime`（`float*`） | `Globals.h:208` |
| 编译 shader | `Util::CompileShader(L"Data\\Shaders\\X\\Y.hlsl", defines, "cs_5_0")` | `DynamicCubemaps.cpp:217` |
| 常量缓冲 | `eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<T>(), name)` → `.Update(T)` | `Buffer.h:57-119` |
| 结构化缓冲 | `eastl::make_unique<Buffer>(desc, nullptr, name)` → `CreateSRV(desc)` / `CreateUAV(desc)` | `Buffer.h:221-258`、`LightLimitFix.cpp:128-170` |
| 16 B 对齐断言 | `STATIC_ASSERT_ALIGNAS_16(StructName)` | `Buffer.h:31` |
| 状态保存恢复 | `Effects11Util::D3D11ScopedPostFxBackup`（`Save` / `Restore` / `Release`；同 `DrawVolumetricRays`） | `Features/Effects11/D3D11StateBackup.h:179` |
| 性能标记 | `globals::profiler->BeginPass("...")` / `EndPass()` | `Profiler.h`、`Effects11.cpp:772` |
| **shader 侧相机矩阵** | `FrameBuffer::CameraView` / `CameraProj` / `CameraViewProj`（`register(b12)`，CS 常驻绑定） | `package/Shaders/Common/FrameBuffer.hlsli:7-18` |
| shader 侧世界→视图 | `FrameBuffer::WorldToView(float3, bool)` | `FrameBuffer.hlsli:118-122` |
| feature ini 载入 | `Feature::Load()` 自动读 `Data\Shaders\Features\<ShortName>.ini` 并校验 `[Info] Version` | `Feature.cpp:54-71` |
| ini 解析库 | `CSimpleIniA`（`SetUnicode()` / `LoadFile()` / `GetValue()`） | `Feature.cpp:62-64` |
| Feature 虚函数 | `SetupResources` / `Reset` / `Prepass` / `DataLoaded` / `ClearShaderCache` / `DrawSettings` / `LoadSettings` / `SaveSettings` / `RestoreDefaultSettings` | `Feature.h:168-294` |

> ⚠️ **不要用 `Buffer.h` 的 `StructuredBuffer<T>` / `StructuredBufferDesc<T>`**：
> 全树检索显示 CS 自身**零处使用**，且 `Buffer.h` 存在**两个同名模板重载**
> （`StructuredBufferDesc(uint64_t count, bool uav, bool dynamic)` @ 行 36，与
> `StructuredBufferDesc(UINT a_count, bool cpu_access)` @ 行 123），单/双参数调用会**重载歧义**编译失败。
> → MVP 改用**被广泛使用的 `Buffer` 类 + 手填 `D3D11_BUFFER_DESC`**（`LightLimitFix.cpp` 同款模式）。

> 💡 **相机矩阵不必自己塞 CB**：shader 里 `register(b12)` 的 `FrameBuffer` 由 CS 每帧上传，
> 直接用 `FrameBuffer::CameraViewProj` 即可（`GrassCullingCS.hlsl:187`、`RaymarchVolumetricRaysPS.hlsl:29` 均如此证明 b12 在 CS/PS 阶段常驻）。

### 10.4 数据布局（两级分离）

```hlsl
// GPUParticles.hlsli
struct ParticleData             // Per-Particle → 结构化缓冲（UAV 可写）
{
    float3 position;   float life;          // 0..15
    float3 velocity;   float maxLife;       // 16..31
    float  size;       float3 color;        // 32..47
    uint   emitterIndex; float3 _pad;       // 48..63
};                                          // = 64 B

struct EmitterData              // Per-Emitter → 常量缓冲
{
    float3 position;   float radius;                     // 0..15
    float3 direction;  float spread;                     // 16..31
    float3 gravity;    float spawnRate;                  // 32..47
    float  lifeMin;    float lifeMax;                    // 48..55
    float  sizeStart;  float sizeEnd;                    // 56..63
    float4 colorStart;                                   // 64..79
    float4 colorEnd;                                     // 80..95
    float2 speedMinMax; uint maxParticles; uint _pad0;   // 96..111
};                                                       // = 112 B
```

C++ 侧一一对应结构体，逐个加 `STATIC_ASSERT_ALIGNAS_16(...)`（宏由 `Buffer.h` 提供）。
`float3` 在 C++（`DirectX::SimpleMath::Vector3`）与 HLSL 均为 12 B，后接 `float` 时可打包进同一 16 B 行，
两侧布局一致（与 `NewFeature.h` 的 `CbData` 同款写法）。

### 10.5 每帧数据流（`Prepass()`）

```
if (!loaded || !settings.Enabled || emitters.empty()) return;

1. 更新 CB：emitterCb.Update(...)、frameCb.Update(...)
2. D3D11ScopedPostFxBackup stateBackup; stateBackup.Save(context);

3. ---- 模拟 pass（compute）----
   profiler->BeginPass("GPUParticles::Simulate");
   context->CSSetShader(simulateCs, nullptr, 0);
   ID3D11UnorderedAccessView* uavs[] = { particlesUav };
   context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
   ID3D11Buffer* csCbs[] = { emitterCb.Buffer(), frameCb.Buffer() };
   context->CSSetConstantBuffers(0, 2, csCbs);
   context->Dispatch((MaxParticles + 63) / 64, 1, 1);
   // 解绑（置 null），避免 D3D11 hazard
   ID3D11UnorderedAccessView* nullUavs[] = { nullptr };
   context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
   ID3D11Buffer* nullCbs[] = { nullptr, nullptr };
   context->CSSetConstantBuffers(0, 2, nullCbs);
   profiler->EndPass();

4. ---- 渲染 pass（instanced billboard）----
   profiler->BeginPass("GPUParticles::Render");
   auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
   ID3D11RenderTargetView* rtv = main.RTV;
   context->OMSetRenderTargets(1, &rtv, nullptr);
   D3D11_VIEWPORT vp{ 0, 0, (float)width, (float)height, 0, 1 };
   context->RSSetViewports(1, &vp);
   context->OMSetBlendState(additiveBlendState, nullptr, 0xFFFFFFFF);  // MVP: Additive
   context->OMSetDepthStencilState(nullptr, 0);                        // MVP: 无深度
   context->IASetInputLayout(nullptr);          // 输入全靠 SV_VertexID / SV_InstanceID
   context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   context->VSSetShader(renderVs, nullptr, 0);
   context->PSSetShader(renderPs, nullptr, 0);
   ID3D11ShaderResourceView* vsSrvs[] = { particlesSrv };
   context->VSSetShaderResources(0, 1, vsSrvs);
   ID3D11ShaderResourceView* psSrvs[] = { particleTextureSrv };   // 无贴图时跳过
   context->PSSetShaderResources(0, 1, psSrvs);
   context->PSSetSamplers(0, 1, &sampler);
   context->VSSetConstantBuffers(0, 1, &vsCb);
   context->PSSetConstantBuffers(0, 1, &psCb);
   context->DrawInstanced(4, MaxParticles, 0, 0);  // 4 顶点 = 三角形带 1 quad，每实例一粒子
   // 解绑 SRV / RTV
   profiler->EndPass();

5. stateBackup.Restore(context); stateBackup.Release();
```

### 10.6 shader 结构

**`SimulateCS.hlsl`**（`[numthreads(64,1,1)]`）

```hlsl
RWStructuredBuffer<ParticleData> particles : register(u0);
cbuffer EmitterCB  : register(b0) { EmitterData emitter; };
cbuffer PerFrameCB : register(b1) { PerFrameCBData perFrame; };

[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= emitter.maxParticles) return;
    uint seed = i * 747796405u + perFrame.frameIndex * 2891336453u;

    ParticleData p = particles[i];
    if (p.maxLife <= 0.0f || p.life >= p.maxLife)   // MVP：死亡即重发（替代 Dead List）
        p = SpawnParticle(i, seed, emitter);
    else {
        p.velocity += emitter.gravity * perFrame.deltaTime;
        p.position += p.velocity * perFrame.deltaTime;
        p.life     += perFrame.deltaTime;
    }
    particles[i] = p;
}
```

`SpawnParticle`：按 `emitter.radius` 在球内随机取起始位置、`direction` + `spread` 做锥形随机取方向、
`speedMinMax` 取速率、`[lifeMin, lifeMax]` 取寿命，写入 `size` / `color` / `emitterIndex`。
**`life` 初值给一个随机小偏移**（`hash(seed) * maxLife * 0.02f`）打散首帧同步爆发。
随机用整数 hash（如 `seed = seed * 747796405u + 2891336453u; return (seed >> 16) / 65535.0f;`），避免 `rand` 依赖。

**`RenderVS.hlsl`**（无 GS、无顶点缓冲）

```hlsl
StructuredBuffer<ParticleData> particles : register(t0);
cbuffer EmitterCB : register(b0) { EmitterData emitter; };

struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float4 color : COLOR0; };

VSOut main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ParticleData p = particles[instanceId];
    float  t    = saturate(p.life / max(p.maxLife, 1e-5));
    float  size = lerp(emitter.sizeStart, emitter.sizeEnd, t);
    float4 col  = lerp(emitter.colorStart, emitter.colorEnd, t);

    float2 corner  = float2((vertexId & 1) ? 1.0 : -1.0, (vertexId & 2) ? 1.0 : -1.0);
    float3 viewPos = FrameBuffer::WorldToView(p.position);   // 世界 → 视图（b12 常驻）
    viewPos.xy += corner * size * 0.5;                       // 视图空间展开 → 恒面向相机

    VSOut o;
    o.pos   = mul(FrameBuffer::CameraProj, float4(viewPos, 1.0));
    o.uv    = corner * 0.5 + 0.5;
    o.color = col;
    return o;
}
```

**`RenderPS.hlsl`**：`tex.Sample(samp, uv) * color` 直接输出（MVP 不接光照 / 雾 / 软粒子）。

> ⚠️ **`mul` 顺序**：CS 的 `FrameBuffer` 矩阵声明为 `row_major`，全 CS 统一写成
> `mul(Matrix, float4(...))`（**矩阵在左**）。照抄此顺序，不要写 `mul(vector, matrix)` —— 否则坐标全错。

### 10.7 注册与生命周期映射

| Feature 基类虚函数 | `GPUParticles` 实现 |
|---|---|
| `GetName` / `GetShortName` / `GetCategory` / `GetFeatureSummary` | `"GPU Particles"` / `"GPUParticles"` / `"Effects"` / 简介 |
| `SetupResources()` | 建 `ParticleData` 缓冲（SRV+UAV）、两个 CB、采样器、**Additive** 混合状态；调用 `CompileShaders()` |
| `ClearShaderCache()` | 释放 3 个 shader → `CompileShaders()` |
| `DataLoaded()` | 遍历 `Data\SKSE\Plugins\GPUParticles\Emitters\*.ini`，用 `CSimpleIniA` 解析 → 填充 emitter 列表 |
| `Prepass()` | 见 §10.5 |
| `Reset()` | 释放并重建全部 GPU 资源 |
| `LoadSettings` / `SaveSettings` / `RestoreDefaultSettings` | 全局 `Enabled` / `Scale`（走 CS 的 JSON，与 emitter ini 无关） |
| `DrawSettings()` | ImGui 开关 + 已加载 emitter 只读列表 + "Reload Emitters" 按钮 |

### 10.8 实现状态与验证清单

**代码已落地**（写入 `NewMod` ↔ `D:\Documents\SSEMod\extern\CommunityShaders` junction 指向的 CS 源码树）：

- [x] `src/Features/GPUParticles.h` / `GPUParticles.cpp`（172 / 457 行）
- [x] `features/GPUParticles/Shaders/Features/GPUParticles.ini`（`Version = 1-0-0`）
- [x] `features/GPUParticles/Shaders/GPUParticles/{GPUParticles.hlsli, SimulateCS.hlsl, RenderVS.hlsl, RenderPS.hlsl}`
- [x] `package/SKSE/Plugins/GPUParticles/Emitters/default.ini`（示例 emitter）
- [x] **注册 6 处**：`Globals.h`（前向声明 + `extern`）、`Globals.cpp`（include + 定义）、`Feature.cpp`（include + `GetFeatureList()`）
- [x] 静态自检：6 个新文件花括号 / 圆括号配平

**编译验证：已通过（2026-09-28）**

- [x] `cmake -S . --preset=ALL` → `CONFIGURE_EXIT=0`（VS 18 2026 生成器，244.7 s；产出 `build/ALL/CommunityShaders.slnx`）
- [x] `cmake --preset=Dev-Fast` → `DEVFAST_CONFIGURE_EXIT=0`（Ninja，54.7 s）
- [x] `cmake --build --preset=Dev-Fast` → `DEVFAST2_BUILD_EXIT=0`，`[1479/1479] Linking CXX shared library CommunityShaders.dll`
- [x] **`GPUParticles.cpp` 实际参与编译且零诊断**：
  `[1379/1479] Building CXX object CMakeFiles\CommunityShaders.dir\src\Features\GPUParticles.cpp.obj`
- [x] 注册链路编译期生效：`src/Features/GPUParticles.h` 被 `Globals.cpp`、`Feature.cpp`、`GPUParticles.cpp` 三处 include 均通过
- [x] CS 构建系统自动收集本 feature（**无需改 `CMakeLists.txt`**，已核实 `cmake/AddCXXFiles.cmake`）：
  - `build/ALL/Package-GPUParticles.vcxproj` 已生成
  - `build/ALL/feature_shader_paths.txt` 含 `features/GPUParticles/Shaders`
  - configure `ALL` 时（`ZIP_TO_DIST=ON`）会打出 `dist/GPUParticles-<UTC>.zip`；
    注意随后跑 `Dev-Fast`（其 `ZIP_TO_DIST=OFF`）会清空 `dist/`，
    需要时用 `cmake --build --preset=Package` 或 `--target Package-GPUParticles` 重新产生
- [x] Shader 部署路径与运行时代码一致（见 `CMakeLists.txt` 的 `_shader_copy_cmds`）：
  `features/GPUParticles/Shaders/GPUParticles/*.hlsl` → `Data/Shaders/GPUParticles/*.hlsl`，
  正是 `Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", ...)` 读取的位置
- [x] 编译期 API 逐一核对通过：`Util::CompileShader` 4 参签名、`Effects11Util::D3D11ScopedPostFxBackup`、
  `Profiler::BeginPass/EndPass`、`globals::game::deltaTime`（`float*`）、`Buffer(desc, init, name)` +
  public `srv`/`uav` + `CreateSRV/CreateUAV`、`ConstantBufferDesc<T>` / `ConstantBuffer::CB()` / `Update<T>`、
  `FeatureCategories::kOther`、`Feature::loaded`

**待游戏内验证**（需真实 Skyrim SE/AE 运行环境）：

- [x] CS 日志出现 `GPUParticles.ini 1-0-0 successfully loaded`（2026-09-28 用户确认，feature 加载路径 ✓）
- [ ] CS 日志出现 `[GPU Particles] Loaded N emitter(s)`（emitter ini 解析与计数）—— 若恒为 0，见 **§14.8** 的 USVFS 枚举问题（**已修**）
- [ ] 设置菜单出现 "GPU Particles"，开关 / 缩放 / 偏移可存读
- [x] 游戏内跟随玩家的 emitter 喷出 additive 粒子柱，随生命缩小淡出（2026-09-29 用户确认粒子已可见）
- [ ] 改 ini 的 `Gravity` / `Spread` / 颜色 → 重进游戏行为变化（验证数据驱动）
- [ ] 退出无崩溃、无 D3D11 资源泄漏（`Reset()` 干净）
- [ ] **（方向 A · 贴图）** ini 写 `Texture = ...` 后粒子呈贴图外观；路径无效时回退程序化圆形衰减且日志有 warn
- [ ] **（方向 A · 软粒子）** 粒子与墙壁 / 人物 / 地面交界处呈**柔和淡出**，而不是被硬边缘切断
- [ ] **（方向 A · 曲线）** `Color0..3` / `Size0..3` 四点生效，颜色与尺寸沿生命周期分段线性变化

### 10.9 构建环境与依赖准备（已全部解决）

**工具链**：`cmake 4.2.3-msvc3`（≥ 4.2.0，满足 `cmake_minimum_required`）、
Visual Studio 18 2026（generator `Visual Studio 18 2026`）、`cl.exe 14.50.35717`、
`VCPKG_ROOT = <VS18>\VC\vcpkg`（VS 自带 vcpkg，已 bootstrap 出 `vcpkg.exe`）。

**3 个 submodule 已按 CS 期望的 commit 就位**（对照 `.gitmodules`）：

| submodule | 期望 commit | 实际 | 备注 |
|---|---|---|---|
| `extern/CommonLibSSE-NG` | `70c1acd5261210982bd52f6d4468a082fe04d798` | 一致 | v6.7.1，2789 个文件 |
| `extern/FidelityFX-SDK` | `d3fc8bcd27050a4a77a664b6e40d4ac3538b032f` | 一致 | 分支 `optiscaler-build` |
| `extern/Streamline-DX12` | `a9ed1f58436864891f68b0458300464dc53d9a69` | 一致 | Streamline SDK 2.10.3 |

**嵌套 submodule**：`CommonLibSSE-NG` 自身还有 `extern/openvr`
（`https://github.com/ValveSoftware/openvr.git`，期望 `60eb187801956ad277f1cae6680e3a410ee0873b`）。
缺它会直接卡住链接阶段：`ninja: error: '.../extern/openvr/lib/win64/openvr_api.lib', needed by
'CommunityShaders.dll', missing and no known rule to make it`。
**单层 `git submodule update --init` 不会拉它，必须 `--recursive`。**

**实际采用的填充方式（绕开本机 git 2.34.1 的 submodule 故障）**：

`git submodule update --init` 在本机稳定失败于
`fatal: could not get a repository handle for submodule 'extern/CommonLibSSE-NG'`。
根因是首轮中断在 `.git/modules/<name>` 里留下半成品仓库（只有 `objects`/`refs`，缺 `HEAD`/`config`/`index`），
而 `.git/config` 已写入注册；清掉 `.git` 残留 + `submodule.*` 段后仍复现。
故改用**等价但可用**的方式，保持标准 submodule 布局：

```bat
rem 本机已有同 commit 的本地副本（d:\Documents\SSEMod\extern\CommonLibSSE-NG）
git clone --separate-git-dir="<CS>/.git/modules/extern/CommonLibSSE-NG" ^
          "d:/Documents/SSEMod/extern/CommonLibSSE-NG" "extern/CommonLibSSE-NG"

rem 另两个需联网：init + 按 SHA 浅抓单 commit（GitHub 支持按 SHA fetch）
git init --separate-git-dir="<CS>/.git/modules/extern/Streamline-DX12" "extern/Streamline-DX12"
git -C "extern/Streamline-DX12" remote add origin https://github.com/NVIDIAGameWorks/Streamline.git
git -C "extern/Streamline-DX12" fetch --depth 1 origin a9ed1f58...
git -C "extern/Streamline-DX12" checkout -f FETCH_HEAD
```

`openvr` 直接用本地同 commit 副本填充（`robocopy /E /XD .git`），无需联网。

**网络**：本机直连 GitHub 不通。git 已配 `http.proxy = http://127.0.0.1:7890`；
vcpkg 走 libcurl，**必须额外设 `HTTP_PROXY` / `HTTPS_PROXY`**（libcurl 优先读小写变体），
否则 configure 会停在 `Fetching registry information from https://github.com/microsoft/vcpkg`。

**vcpkg 依赖**：`cmake -S . --preset=ALL` 自动安装 manifest 的全部 28 个包
（含 overlay ports `clib-util` / `devbench-api` / `renderdoc` / `tracy`），
`builtin-baseline = dddca6fa87f177e0678e2545c4b4636a44aa05bd`，
triplet `x64-windows-static-md-release`（静态库 + 动态 CRT + 仅 Release），首次约 15 min。

> ⚠️ 本机 git 是 `2.34.1.windows.1`，`git submodule update` 行为异常（见上）。
> 升级 git 后应可回退到标准 `git submodule update --init --recursive` 流程。

**构建命令（已验证可用）**：

```bat
rem 完整配置 + 生成 VS 方案（首次会装 vcpkg 依赖）
cmake -S . --preset=ALL            rem → build/ALL/CommunityShaders.slnx

rem 最快的「能否编译」反馈：Ninja + /Od + 无 LTO，只编 DLL
cmake --preset=Dev-Fast
cmake --build --preset=Dev-Fast   rem → build/Dev-Fast/CommunityShaders.dll
```

### 10.10 实现记录（相对蓝图的偏离）

编码过程中因应真实 API 约束做了 6 处调整，均已逐一核实：

| 蓝图 | 实际实现 | 原因 |
|---|---|---|
| 分类 `"Effects"` | `FeatureCategories::kOther` | `FeatureCategories.h` **没有** Effects 分类（只有 Characters / Display / Grass / Landscape & Textures / Lighting / Materials / Other / Sky / Utility / Water）；新增分类要改 CS 核心文件并影响 UI 分组，故不侵入 |
| emitter 的 `MaxParticles` 决定缓冲容量 | ~~编译期常量 `kMaxParticles = 16384`（1 MiB）~~，2026-10-01 起改为可配置的 `Settings::ParticleCapacity`（见 **§21**） | `SetupResources()` 早于 `DataLoaded()` 运行，此时 emitter 尚未加载，缓冲大小无法依据内容决定。emitter 的 `MaxParticles` 改为只作为 dispatch 上的活跃上限 |
| 自写整数 hash | 复用 `Common/Random.hlsli` 的 `Random::pcg` | CS 已有 17 处使用，`pcg` 恰好是所需形态（`inout uint` 状态）；只在其上加一层 `[0, 1)` 浮点封装 |
| 无「跟随玩家」 | 新增 `settings.FollowPlayer` + `FollowOffsetX/Y/Z` | 纯世界坐标 emitter 默认落在 `(0,0,0)` 地图原点，玩家几乎看不到，**无法验证闭环**。跟随玩家后新装即见（默认开） |
| PS 采样贴图 | 程序化圆形软衰减 | 避免引入 DDS 加载路径（`Texture` 字段保留在 ini 但 MVP 未实现），先把「配置 → 模拟 → billboard」闭环跑通 |
| Settings 用 `float3` | 拆成 3 个 `float` | `NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT` 需要 `to_json` / `from_json`，而 `DirectX::SimpleMath::Vector3` 没有；用标量零成本规避 |

**其他实现细节**：

- `ParticleData` / `EmitterData` 的 HLSL ↔ C++ 逐字段布局已手动核对，并对齐 CS 既有约定
  （`float3` = 12 B，参见 `LightLimitFix.h` 的 `PositionOpt { float3 data; uint pad0; }`）：
  `ParticleData` = 64 B（structured buffer 紧凑布局），`EmitterData` = 112 B（cbuffer 每行 16 B），
  两者均过 `STATIC_ASSERT_ALIGNAS_16`。
- 粒子缓冲创建时**显式填零**（`memset` + `D3D11_SUBRESOURCE_DATA`）：D3D11 新建缓冲内容未定义，
  而模拟把 `maxLife == 0` 当作「该槽位从未模拟过」，不填零会在首帧积分垃圾数据。
- 模拟 pass 结束**显式解绑 UAV 与 CB**，避免同一资源同时作为输出与输入绑定。
- `FrameBuffer::WorldToView` 用默认 `is_position = true`（世界位置需要 `w = 1` 才能正确应用平移）；
  `mul(Matrix, vector)` 顺序与全 CS 一致（矩阵在左）。
- `ClearShaderCache()` 释放后**立即重建**，避免某帧在渲染线程上编译 shader。
- 状态恢复用 `D3D11ScopedPostFxBackup`（与 `Effects11::DrawVolumetricRays` 同一份），**而不是**
  `D3D11FullStateBackup`：后者在 `DeferredPasses()` 末尾存/恢复 OM 的 8 个 RTV 与全部 UAV，
  相当于在 deferred 循环里把渲染目标状态机整个推回去一次，正是「场景全黑」的触发点（见 **§14.9**）。
  代价：`ScopedPostFxBackup` **不保存 VS 的 CB / SRV**（只存 VS 的 shader），所以 Pass2 绑的
  VS `t0`（粒子 SRV）与 `b0`（emitter CB）必须**手动解绑**，且绘制前要**显式绑定 VS `b12`**。
- 设置菜单的 "Reload Emitters" 直接重跑 `LoadEmitters()`，改 ini 无需重启游戏即可再验证。

## 11. 环境备注

> 📌 **2026-09-28 起构建位置变更**：所有构建都在 `CommunityShaders\`（fork）内进行，产物在
> `CommunityShaders\build\<preset>\`；`extern\` **不再编译**。等价命令：
> `cmake -S CommunityShaders --preset=ALL` + `cmake --build CommunityShaders\build\ALL --config Release --target AIO`
> （或直接用 `tools\cs-configure-all.bat` + `tools\cs-build-aio.bat`）。

### 11.1 工具链与构建入口

- **本机实测工具链**：cmake `4.2.3-msvc3`、Visual Studio **18 2026**（`CMakePresets.json` 的
  generator 正是 `Visual Studio 18 2026`，与 README 提到的 VS 2026 一致）、`cl.exe 14.50.35717`、
  Windows SDK `10.0.26100.0`、vcpkg（VS 自带，`VCPKG_ROOT=<VS18>\VC\vcpkg`）、git `2.34.1.windows.1`。
- **构建入口**（等价，二选一）：
  - `BuildRelease.bat [PRESET]`（预设 ALL / SE / AE / FLATRIM / ALL-TRACY）；
  - 直接 `cmake -S . --preset=ALL` + `cmake --build --preset=ALL`（CI 也走这条）。
  - 只要「能不能编过」的快速反馈：`cmake --build --preset=Dev-Fast`（Ninja + `/Od`，无 LTO，只编 DLL）。
- **代理**：本机需经 `127.0.0.1:7890` 访问 GitHub。git 侧靠 `http.proxy` 配置项；
  vcpkg 侧靠 `HTTP_PROXY` / `HTTPS_PROXY` 环境变量，两者缺一不可（详见 §10.9）。
- CommonLibSSE-NG 支持 SE / AE / VR 多运行时（`ENABLE_SKYRIM_SE/AE/VR`、`SKYRIM_CROSS_VR`）；
  `ALL` 预设三者全开，故同一份产物可同时覆盖 SE + AE + VR。
- **构建产物位置**：`build/ALL/`（VS 方案 `CommunityShaders.slnx` + `aio/` 预部署树）、
  `build/Dev-Fast/CommunityShaders.dll`、`dist/`（feature 与 AIO 压缩包）。
- **本项目实际使用的封装脚本**：
  - `tools\cs-build-devfast.bat` —— 快速验证「能不能编过」（Ninja + `/Od`，产出 `build\Dev-Fast\CommunityShaders.dll`）；
  - `tools\cs-build-aio.bat` —— 产出可直接部署的 `build\ALL\aio\` 完整树；
  - `tools\cs-build-gpuparticles-addon.bat` —— 从 `aio\` 抽出增量包 `build\ALL\gpuparticles-addon\`。

### 11.2 版本基线（2026-09-29 复核）

- fork（`NewMod\CommunityShaders`）与 `extern\CommunityShaders` 的 `VERSION` **均为 `1.9.0`**，无漂移。
- 游戏内日志 `CS v1-9-0-0` 与本基线一致（见 §12）。
- 含义：本项目 = 「上游 1.9.0 + GPUParticles feature」，任何行为差异都能直接与上游对照排查。
- 详见 §18。

---

## 12. 游戏内验证：shader 编译失败的根因与修复（2026-09-28）

**现象**（`CommunityShaders.log`）：CS `v1-9-0-0` 正常加载、hook 全部装上，但
**所有 feature 都 `failed to load, feature disabled`**（含 `GPUParticles.ini`），
并报 `Data\Shaders\RunGrass.hlsl` / `Utility.hlsl` / `DeferredCompositeCS.hlsl` /
`Menu\BackgroundBlurHorizontal.hlsl` **does not exist**。

**根因**：不是 GPUParticles 的 shader 写错，而是**游戏里只挂了 DLL、没挂 CS 数据包**。
`Feature::Load()`（`src/Feature.cpp:61`）读的是 `Data\Shaders\Features\<ShortName>.ini`，
找不到即禁用；而 `RunGrass.hlsl` 等全是 CS `package/Shaders/` 提供的核心 shader。
MO2 活动 profile **`mod test`** 的 `modlist.txt`：
```
318:+CommunityShaderTest                          ← 唯一启用：只含 SKSE\Plugins\CommunityShaders.dll
1029:-CommunityShaders_AIO                        ← 禁用：本应提供全套 Shaders\
1030:-community shader aio jiaye                  ← 禁用
331:-社区着色器嘉嘉分支-CommunityShaders_AIO 11.17  ← 禁用
```
→ `Data\Shaders\` 实际为空，于是所有 feature 被禁用 + 核心 shader 缺失。

**修复**：用 fork 构建出的 AIO 树（`CommunityShaders\build\ALL\aio\`，`AIO_BUILD_EXIT=0`）
覆盖**已启用**的 `CommunityShaderTest`（356 文件 / 272.9 MB），补齐
`Shaders\Features\GPUParticles.ini`、`Shaders\GPUParticles\*.hlsl`、
`Shaders\RunGrass.hlsl` 等核心 shader、`SKSE\Plugins\GPUParticles\Emitters\default.ini`、
新 `CommunityShaders.dll`（21.3 MB）。

**验证进展**（重启游戏，MO2 profile `mod test`）：

- [x] 日志出现 `GPUParticles.ini 1-0-0 successfully loaded`（2026-09-28 用户确认）—— 说明 shader / ini 编译与 feature 加载路径已通，§14.1 的「核心 shader does not exist」已修复。
- [ ] 日志出现 `[GPU Particles] Loaded 1 emitter(s)`（emitter 解析 / `DataLoaded()` 计数）—— **曾经恒为 0**：USVFS（MO2）下用了非抛出枚举，已修（**§14.8**）；需用**重打后的 addon 包**复验
- [ ] 菜单出现「GPU Particles」
- [ ] 粒子可见、改 ini 生效

---

## 13. 打包形态改为「CS 增量 addon」（方向 A，2026-09-28）

**背景**：§12 的修复是用**完整 CS AIO** 覆盖了 MO2 mod `CommunityShaderTest`，
这不是期望的分发形态。目标改为：GPUParticles 做成 **CS 的增量 addon**，
不携带 CS 其余内容。

**代码事实（决定 addon 边界）**：
- GPUParticles 是**编译进 `CommunityShaders.dll` 的 feature**（`Feature.cpp:268`
  硬编码注册、`Globals.h:43` 前向声明），CS **没有**外部 feature 加载器
  （`RegisterAllFeatures` / `ADD_FEATURE` 均不存在）。
- 因此 addon 的本质 = **换一个含 GPUParticles 的 DLL** + 追加 GPUParticles 数据。
- `GPUParticles.hlsli` → `#include "Common/Random.hlsli"`、
  `RenderVS.hlsl` → `#include "Common/FrameBuffer.hlsli"`，这两个是 **CS 核心 include**，
  由基础 CS 提供，addon **不含**。

**Addon 内容（仅 7 个文件）**：
```
SKSE\Plugins\CommunityShaders.dll                                  ← 覆盖基础 CS 的 DLL
SKSE\Plugins\GPUParticles\Emitters\default.ini
Shaders\Features\GPUParticles.ini
Shaders\GPUParticles\{GPUParticles.hlsli, RenderVS.hlsl, RenderPS.hlsl, SimulateCS.hlsl}
```

**构建脚本**：`tools\cs-build-gpuparticles-addon.bat`
（从 `build\ALL\aio\` 挑出上述文件 → `build\ALL\gpuparticles-addon\`）。

**MO2 部署（profile `mod test`，基础用官方版）**：
- `+CommunityShaders_AIO`（官方，提供核心 shader / 39 个 feature ini / settings / themes）
- `+GPUParticles-Addon`（新 mod，`C:\Mod Organizer 2\mods\GPUParticles-Addon`）
- `-CommunityShaderTest`（已无必要）
- `-community shader aio jiaye`（暂不兼容 jiaye，用户指示）

> 该组合下全局只有一个 DLL 提供者、一份 GPUParticles 文件，无优先级冲突。

---

## 14. 问题总账（踩坑记录，2026-09-28 汇总）

把散落在各节的坑汇总成「现象 → 根因 → 处置」，避免重复踩。
（细节见括号内交叉引用的章节，此处不重复展开。）

### 14.1 游戏内：所有 feature 被禁用 + 核心 shader 报 `does not exist`

- **现象**：`CommunityShaders.log` 里 CS `v1-9-0-0` 正常加载、hook 全部装上，
  但**所有 feature 都 `failed to load, feature disabled`**（含 `GPUParticles.ini`），
  并报 `Data\Shaders\RunGrass.hlsl`、`Utility.hlsl`、`DeferredCompositeCS.hlsl`、
  `Menu\BackgroundBlurHorizontal.hlsl` **does not exist**。
- **根因**：**只挂了 DLL、没挂 CS 数据包**。
  `Feature::Load()`（`src/Feature.cpp`）读的是 `Data\Shaders\Features\<ShortName>.ini`，
  找不到即禁用；而 `RunGrass.hlsl` 等是 CS `package/Shaders/` 提供的**核心 shader**，
  不在本 feature 的 `features/` 目录里，自然也不会随 DLL 一起出现。
- **处置**：见 §12（当时用完整 AIO 补齐）；形态问题见 §13。
- **教训**：**CS feature 不能「只发 DLL」**。运行期需要的三样东西缺一不可 ——
  ① 含该 feature 的 `CommunityShaders.dll`；② 该 feature 自己的数据
  （`Shaders\Features\<ShortName>.ini` + 该 feature 的 shader + 内容 ini）；
  ③ **基础 CS** 提供的核心 shader 与公共 include（`Common\*.hlsli` 等）。

### 14.2 「能不能像 SKSE 插件那样做成独立 feature DLL？」

- **结论：不能。** GPUParticles 是**编译进 `CommunityShaders.dll` 的 feature**：
  - `src/Feature.cpp` 的 `GetFeatureList()` 里**硬编码**注册（`globals::features::gpuParticles`，`Feature.cpp:268`）；
  - `src/Globals.h` 前向声明（`Globals.h:43`）+ `Globals.cpp` 实例定义；
  - CS **不存在**外部 feature 加载器（没有 `RegisterAllFeatures` / `ADD_FEATURE` 之类的导出接口）。
- **推论（本项目的固有约束）**：任何新 feature 的「插件化」只能是
  **换掉 `CommunityShaders.dll`**，即「上游 CS 源码 + 本 feature」的重编译产物。
  因此 §13 的方向 A 定义为「换 DLL + 追加该 feature 的数据」，而非「独立 DLL」。

### 14.3 用「完整 CS AIO」覆盖是错的形态，应为「增量 addon」

- **问题**：§12 的修复把 fork 打出的 **356 文件 / 272.9 MB 完整 AIO 树**整个覆盖进了一个
  MO2 mod，等于**把整个 CS 又发行了一遍**，不是期望的分发形态。
- **处置**：确立 **方向 A —— 增量 addon**：只发 `CommunityShaders.dll`（含 GPUParticles）
  + GPUParticles 自己的 ini / shader / emitter；其它 feature 与核心 shader 由**基础 CS** 提供。
  打包脚本 `tools\cs-build-gpuparticles-addon.bat`。详见 §13。

### 14.4 `extern\` 一度被写入 feature 代码与 `build/`（已还原）

- **问题**：把 GPUParticles 代码和 `build/` 写进了 `extern\CommunityShaders`，
  而它本应是**只读参考**（对照上游 API）。
- **处置**：已还原 `extern`。约定：`CommunityShaders\`（NewMod 下）= **fork / 唯一构建地**，
  `extern\` = **只读**（不写、不编译）。见 §1.1。

### 14.5 构建环境：submodule / 嵌套 submodule / vcpkg / CMake 版本

- **submodule 拉取失败**：`git submodule update --init` 在本机（git 2.34.1）稳定失败于
  `could not get a repository handle for submodule 'extern/CommonLibSSE-NG'`。
  根因：首轮中断在 `.git/modules/<name>` 留下半成品仓库（只有 `objects`/`refs`，
  缺 `HEAD`/`config`/`index`），而 `.git/config` 已写入注册；清掉残留 + `submodule.*` 段后仍复现。
  **处置**：改用等价但可用的方式，保持标准 submodule 布局 ——
  `git clone --separate-git-dir=... ` / `git init --separate-git-dir=...` + 按 SHA fetch。
- **嵌套 submodule 漏拉**：`extern/CommonLibSSE-NG` 自身还含 `extern/openvr`；
  单层 `--init` 不会拉它，**链接阶段直接失败**
  （`openvr_api.lib ... missing and no known rule to make it`）。**处置**：必须 `--recursive`（或手工补齐）。
- **工具链版本**：CMake 需 ≥ 4.2.0（`cmake_minimum_required`），本机用 `cmake 4.2.3-msvc3`；
  vcpkg 用 VS 自带的 `VC\vcpkg` 并先 bootstrap 出 `vcpkg.exe`。详见 §10.9。

### 14.6 构建产物的位置反复

- `Dev-Fast` 预设（`ZIP_TO_DIST=OFF`）会**清空 `dist/`**，把 `ALL` 打出的
  `dist/GPUParticles-<UTC>.zip` 冲掉；需要时用 `cmake --build --preset=Package`
  或 `--target Package-GPUParticles` 重新产生。
- 现在统一规则：**构建只在 `CommunityShaders\` 内进行，产物在 `CommunityShaders\build\<preset>\`**，`extern\` 不编译。见 §11。

### 14.7 MO2 侧「谁覆盖谁」的认知（**仅供理解，不属于本项目工作范围**）

- 排查 §14.1 时，曾花时间判断 `modlist.txt` 的优先级方向，以及
  `CommunityShaderTest` / `CommunityShaders_AIO` / `community shader aio jiaye`
  三者谁覆盖谁 —— 这类问题**一律归用户**（见 §15），本项目不参与判断与调整。
- 本项目只保证**产物本身**正确、可独立部署、不与他人冲突：
  - 增量包只含**本 feature 独有**的文件 + 一个 DLL；
  - **不提供**任何核心 shader / 公共 include（`Common\*.hlsli`），因此不会与基础 CS 打架。

### 14.8 USVFS（MO2）下 emitter 目录扫不到文件 —— 恒报 `Loaded 0 emitter(s)`（已修复，2026-09-28）

- **现象**：MO2（USVFS）下 `Emitters\default.ini` 明明存在，`DataLoaded()` 仍只报
  `[GPU Particles] Loaded 0 emitter(s)`（即 §10.8 / §12 那两条待验证项的失败形态）。
- **根因**：`LoadEmitters()` 用的是**非抛出**重载 `std::filesystem::directory_iterator(dir, ec)`。
  该重载走的是**绕过 USVFS 虚拟化层**的底层枚举 API，MO2 挂载进来的虚拟文件因此**看不见**。
  CS 自己早就记录过这条约束（`src/CSEditor/LightEditor.cpp:1001-1002`）：

  > *Mirrors LightPlacer's USVFS-safe scanning: relative path (not GetDataPath),
  > throwing iterator (no error_code), is_directory()/extension() only
  > (is_regular_file(ec) hits an unhookable API, hiding virtual files).*

  注：`exists(dir, ec)` **不受影响**（`LightEditor` 也用 `ec` 版）；`is_regular_file()`（**不带** `ec`）同样安全
  —— 只有「枚举」这一步必须用抛出版本。
- **处置**：改为 `directory_iterator(emitterDirectory)`（抛出重载）+ `try { … } catch (const std::filesystem::filesystem_error& e) { logger::warn("[GPU Particles] Emitter scan error: {}", e.what()); }`，
  与 CS 内部主流写法一致（`LightEditor` / `FeatureIssues` / `ThemeManager` / `I18n` / `WeatherManager` /
  `FileSystem.h` 等 **12 处**均为该形态；只有缓存 / RenderDoc / 场景配置等**非虚拟目录**才用 `ec` 版）。
- **影响面审计**：全库 `directory_iterator` 共 **26 处**，`GPUParticles` 是**唯一**一处
  「扫游戏 `Data\` 下虚拟目录却用 `ec`」的写法；其余 `ec` 用法都在非虚拟目录，无需改动。
- **验证**：`tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`（DLL `2026-09-28 23:52:27`，21,311,488 B）；
  `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`，`build\ALL\gpuparticles-addon\` **7 文件**。
  实机复验（日志出现 `Loaded 1 emitter(s)`）**已通过**：用户实机日志确认
  `[GPU Particles] Emitter 'fire_pillar' (4096 particles) loaded` +
  `Loaded 1 emitter(s) from 'Data\SKSE\Plugins\GPUParticles\Emitters'`，粒子已可见。
- **教训**：**枚举游戏 `Data\` 下的目录一律用抛出版本 + `try/catch`**；带 `error_code` 的重载在 USVFS 下会
  **静默漏文件**（不报错、不抛异常，最难排查）。

### 14.9 粒子能画出来了，但整个场景变全黑（已修复，2026-09-29）

- **现象**（§14.8 修复后的**下一个**回归）：`Loaded 1 emitter(s)` 正常、粒子可见，
  但画面里**除了粒子之外的一切都是黑的**。
- **根因**：**渲染时机错了一整个 pass。** `GPUParticles` 把 additive 粒子画在
  `virtual void Prepass() override` 里，而 CS 的 `Prepass` 由
  `Deferred::StartDeferred()` → `PrepassPasses()`（`Deferred.cpp`）在**第一个不透明物体开始渲染、
  G-buffer 之前**调用。此时主渲染目标 `kMAIN` **还没被 deferred composite 合成**，
  粒子就抢先以 **RTV** 方式写了 `kMAIN`，打乱了 CS deferred 的渲染目标状态机，
  导致紧随其后的 composite 输出异常 → **场景全黑，只剩 Prepass 阶段画的粒子残留**。
- **判据（为什么不是状态泄漏）**：逐行核对过 `Effects11Util::D3D11FullStateBackup::Save/Restore`
  （`src/Features/Effects11/D3D11StateBackup.h`），IA/VS/RS/PS/OM/CS 六段状态全部完整恢复
  ——所以**不是**备份丢项。且 CS 里**所有**挂在 `Prepass` / `EarlyPrepass` / `ReflectionsPrepass` 的
  feature（`Skylighting` / `LightLimitFix` / `ScreenSpaceShadows` / `HairSpecular` / `Skin` /
  `WetnessEffects` / `WaterEffects` / `IBL` / `TruePBR` / `CSEditor` / `Effects11` …）**只做 compute
  或 SRV/CB 绑定，没有任何一个在该阶段绑 RTV 画东西**。真正「画到 `kMAIN`」的**唯一**先例是
  `Effects11::DrawVolumetricRays()`，它被显式调用于 `Deferred::DeferredPasses()`
  **末尾**（composite 之后、`Deferred.cpp` 里 `dynamicCubemaps.PostDeferred()` 之后）。
- **处置（仿 `DrawVolumetricRays`，把绘制整体搬到 composite 之后）**：

  | # | 文件 | 改动 |
  |---|---|---|
  | 1 | `src/Features/GPUParticles.h` | `virtual void Prepass() override;` → `void Draw();`（主动调用，不走虚表；补注释说明时机） |
  | 2 | `src/Features/GPUParticles.cpp` | `GPUParticles::Prepass()` → `GPUParticles::Draw()`（模拟 Pass1 + 绘制 Pass2） |
  | 3 | `src/Deferred.cpp` | 加 `#include "Features/GPUParticles.h"`；在 `DeferredPasses()` 末尾与 `effects11.DrawVolumetricRays()` 并列处加 `if (globals::features::gpuParticles.loaded) globals::features::gpuParticles.Draw();` |

  说明：本次只改「何时调用」；内部状态备份随后在第二次修复里换成 `D3D11ScopedPostFxBackup`（见 §14.9.1）。
- **验证**：`tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`（`Globals.cpp` / `Feature.cpp` /
  `GPUParticles.cpp` / `Deferred.cpp` 四个文件重编，零诊断），DLL `2026-09-29 12:49:41`，**21,314,560 B**；
  `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`，`build\ALL\gpuparticles-addon\` **7 文件**。
  实机复验：**仍然全黑**（绘制时机改对了，但状态备份没换）→ 见 §14.9.1。
- **教训**：**后处理 / 透明叠加类 feature 的「绘制点」只有一个正确位置 = `Deferred::DeferredPasses()`
  末尾（composite 之后）**。`Prepass` / `EarlyPrepass` / `ReflectionsPrepass` 三个阶段的契约是
  **「只做 compute / 只绑 SRV·CB，不碰 RTV·DSV」**；一旦在这里 `OMSetRenderTargets(kMAIN)` 并 draw，
  就会在 composite 之前污染主渲染目标。判断某 feature 该挂哪个阶段时，
  **先看它要不要 `Draw*`**，而不是看它「逻辑上算不算前置准备」。

### 14.9.1 绘制时机改对后**仍然全黑** —— 真凶是备份类与 VS `b12`（已修复，2026-09-29）

- **现象**：按 §14.9 把绘制搬进 `Deferred::DeferredPasses()` 末尾后，用户实机复验**依旧全黑**
  （原版前向粒子如炼金台烟雾、烛光正常，只有 deferred 场景黑）。说明「绘制时机」是**必要条件**，
  不是**充分条件**。
- **排查（三条线交叉锁定）**：
  1. **材质线**：`default.ini` 是橙火（`ColorStart=255,160,60`），`RenderPS` 不采样贴图、
     不做光照、混合固定 `(ONE, ONE)` 加色 → 用户假设 1/2/3（lit/unlit 材质、预乘 alpha、贴图 SRV）
     **都不适用**；坏的是 deferred **合成输出**，不是粒子外观。
  2. **时机/残留线**：`Deferred::EndDeferred()` 在 `DeferredPasses()` **之后**才
     `stateUpdateFlags.set(DIRTY_RENDERTARGET)` + `ResetBlendStates()` → 单纯的「绑了没解」
     会被引擎自己纠正，黑屏不是残留造成的（也解释不了为何前向特效正常）。
  3. **差异对比线**：同一位置、同样绑 `kMAIN` RTV 的 `Effects11::DrawVolumetricRays()` **工作正常**，
     唯一差别是它用 `D3D11ScopedPostFxBackup`，而 GPUParticles 用 `D3D11FullStateBackup`
     → 嫌疑人锁定为**备份类**。全树审计：`FullStateBackup` 只剩两个使用者，其中
     `EffectManager.cpp:355` **永不执行**（其上方 `enbeffect.fx not found` 早退），
     所以 GPUParticles 是 deferred 热路径里**唯一**活着的使用者。
- **根因（两处，互相独立，缺一不可）**：
  1. **`D3D11FullStateBackup` 过重**：`Save` 里 `OMGetRenderTargets(8, …)` +
     `CSGetUnorderedAccessViews(64, …)`，`Restore` 时原样推回 → 在 `DeferredPasses()` 末尾等于
     **把 deferred 之后的渲染目标状态机整个回滚**一次，合成输出因此异常。
     `ScopedPostFxBackup` 只按需覆盖（OM 的 RTV/DSV/blend/depth + PS·CS 的少量槽位），
     这正是 `DrawVolumetricRays` 能正常工作的原因。
  2. **VS `b12` 从未绑定**：`RenderVS.hlsl` 靠 `FrameBuffer::WorldToView` / `CameraProj`
     （`register(b12)`）把粒子送入裁剪空间；但全树 **6 处 `*SetConstantBuffers(12, …)` 全是
     `CSSetConstantBuffers`**（deferred 只为 compute 阶段绑），**没有任何 `VSSetConstantBuffers(12, …)`**
     → VS 阶段读到的是引擎上一次留在槽 12 的、结构不匹配的内容，粒子变换不可靠。
- **处置**：

  | # | 文件 | 改动 |
  |---|---|---|
  | 1 | `src/Features/GPUParticles.cpp` | 状态备份 `D3D11FullStateBackup` → `Effects11Util::D3D11ScopedPostFxBackup`（对齐 `DrawVolumetricRays`） |
  | 2 | `src/Features/GPUParticles.cpp` | Pass1 末尾补 `CSSetShader(nullptr, nullptr, 0)`；Pass2 绘制前显式 `VSSetConstantBuffers(12, 1, { *globals::game::perFrame })`；Pass2 后**手动解绑** VS `t0` / `b0`（补偿 `ScopedPostFxBackup` 只保存 VS 的 *shader*，不保存其 CB/SRV） |

  注：`*globals::game::perFrame`（`Globals.cpp:211` = `REL::RelocationID(524768, 411384)`）就是引擎的
  per-frame 常量缓冲，CS 的 `CacheFramebuffer` 已把 `FrameBuffer` 布局写进去，与
  `Deferred.cpp:308` / `GrassCollision.cpp:373` 的用法一致。
- **验证**：`tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`（`GPUParticles.cpp` 重编，零诊断），
  DLL `2026-09-29 13:42:23` / **21,317,632 B**；`tools\cs-build-gpuparticles-addon.bat` →
  `GPUPARTICLES_ADDON_DONE`，7 文件。实机复验（场景正常 + 粒子）**待用户回报**。
- **教训**：
  - **deferred 循环内的状态备份只用 `D3D11ScopedPostFxBackup`**；`D3D11FullStateBackup` 只在
    「整条后处理链的外层」（如 `EffectManager` 应用 effect）才安全 —— 它会把 8 个 RTV 与 64 个 UAV
    整体推回，在 deferred 中途执行必然打乱状态机。
  - **跨 stage 的 `b12` 必须分 stage 绑**：CS 绑了 `b12` ≠ VS 能读到；feature 用哪个 stage 的
    `FrameBuffer`，就在那个 stage 自己 `*SetConstantBuffers(12, …)`。
  - **「同位置 + 同目标」的功能对照排查**：`DrawVolumetricRays` 是唯一同类先例，与它逐项 diff
    （这里就是备份类）比凭空猜测快得多。


---

## 15. 工作边界与协作约定（用户划定，2026-09-28）

> **唯一工作范围 = `D:\Documents\SSEMod\NewMod\`（本项目空间）。**
> 用户原话：「你不要管我 MO2 的事，也不要管我启动了什么 mod，这和你没关系，
> 你只需要管这个项目空间内的东西。」

### 15.1 范围内（本项目负责）

- **代码**：`CommunityShaders\`（fork）内的 `src\`、`src\Features\GPUParticles\`
  （C++ / HLSL / ini）及为它服务的构建配置。
- **构建**：configure / build / 产物生成（`CommunityShaders\build\<preset>\`）。
- **打包**：把产物整理成**可部署的形态**（如 `CommunityShaders\build\ALL\gpuparticles-addon\`）
  + 打包脚本（`tools\*.bat`）。
- **文档**：`docs\PLAN.md`、`docs\CS-feature-map.md`。
- **只读对照**：`extern\`（查 API / 对照上游，不改、不编译）。

### 15.2 范围外（用户自己负责，本项目不介入）

- **Mod Organizer 2 的一切**：`mods\`、`profiles\<profile>\modlist.txt`、
  `ModOrganizer.ini`；mod 的创建 / 启用 / 禁用 / 排序 / 优先级。
- **把产物装进 MO2 或游戏目录**（部署动作本身）。
- **游戏启动与实机测试**：启动 SKSE、看菜单、看画面、取运行期日志
  （`CommunityShaders.log` 等）。
- **实机环境判断**：当前启用了哪些 mod、基础 CS 用哪个版本、是否装了 jiaye 分支等。

### 15.3 交互方式

- **项目内的事**：本项目直接做（读写代码 / 构建 / 打包 / 文档），做完给结论与产物路径。
- **需要实机验证的**：本项目**只输出「怎么验证」+「期望看到什么」**
  （如日志应出现哪一行、菜单应出现哪个开关），由**用户执行后回报结果**；
  本项目据回报改项目内的代码 / 文档。
- **疑似 MO2 侧问题**：**只在文档里说明**（现象 + 建议），**不动手改**。

### 15.4 已发生的越界（记录在案，不再复现）

在识别出「只发 DLL」根因（§14.1）后，本项目曾做过**直接作用于用户 MO2 环境**的操作：

- 用 fork 的**完整 AIO 树**覆盖 MO2 mod `CommunityShaderTest`（§12）；
- 在 `C:\Mod Organizer 2\mods\` 下新建 `GPUParticles-Addon` 并拷入增量包；
- 备份 `profiles\mod test\modlist.txt` 并计划直接编辑它（增删 mod、改启用状态）。

**这些 MO2 侧改动一律留给用户自行处置，本项目不再触碰。**
本项目对「方向 A」的交付物**只到 `build\ALL\gpuparticles-addon\` + 打包脚本为止**。

---

## 16. 方向 A：功能完善实施计划（贴图 / 软粒子 / 曲线，2026-09-29）

> 用户选定：**先把功能做完整**（贴图采样、软粒子、颜色/尺寸曲线），MVP 验收、性能、文档随后统一处理。
> 本章是**写代码的依据**；文中所有 CS API 均于 2026-09-29 逐条核实（行号对 `CommunityShaders\` 与 `extern\CommunityShaders`，两者同版本，见 §18）。

### 16.1 目标与范围

| 项 | 内容 |
|---|---|
| 目标 | 把 MVP 的「纯色片」升级为「有贴图、边缘融入场景、颜色/尺寸沿生命曲线变化」的粒子，向「**体积光 = 体积发射器 + 软粒子堆叠**」（§5.6 路径①）推进 |
| 现状 | `RenderPS.hlsl` 只有程序化圆形软衰减；`RenderVS.hlsl` 只用 `sizeStart/sizeEnd`、`colorStart/colorEnd` 两点线性；PS 完全不采样深度 |
| **做** | ① 贴图采样 ② 软粒子（深度淡出） ③ 颜色/尺寸 4 点曲线 |
| **不做**（明确边界） | 多 emitter、`SpawnRate` 落地、Alpha/Premultiplied + GPU 排序、视锥剔除（§5.8）、Papyrus 接口、性能优化（另见 §17） |

### 16.2 任务 1：贴图采样

**改动文件**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterData` 增 `uint textureIndex`；`EmitterDefinition` 增 `std::string texturePath`（CPU 侧）；新增 `winrt::com_ptr<ID3D11ShaderResourceView> particleTexture` 成员 |
| `src/Features/GPUParticles.cpp` | `LoadEmitterIni` 解析 `[Emitter] Texture`；`SetupResources` / `LoadEmitters` 后用 `Util::LoadTextureFromFile`（`Utils/D3D.h:90`）加载 `.dds` → SRV；失败则 `logger::warn` + 回退「无贴图」 |
| `features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl` | 有贴图时 `Texture2D<float4> particleTexture : register(t0);` + `SamplerState particleSampler : register(s0);` → `color *= particleTexture.Sample(particleSampler, input.uv);`；无贴图走原 `falloff` |
| `package/SKSE/Plugins/GPUParticles/Emitters/default.ini` | 增加 `Texture` 行（**先留空**）并注释说明相对 `Data\` 的 DDS 路径 |

**关键点**

1. **路径基准**：`Texture` 写**相对游戏 `Data\` 的路径**（例：`textures\effects\fire.dds`）。加载时需拼上 `Data\` 前缀
   （实现前先看 CS 内 `Util::LoadTextureFromFile` 的既有调用点，照抄其取 Data 路径的方式，不要自创）。
2. **无贴图必须照常工作**：用哨兵值 `0xFFFFFFFF` 表示「无贴图」，PS 用 `[branch] if (emitter.textureIndex != 0xFFFFFFFFu)` 分支。
   这样 `default.ini` 不改也能跑通，且给用户「渐进启用」的余地。
3. **PS 侧无需手动解绑**：`D3D11ScopedPostFxBackup` 保存 PS `t0..t15` 与 `b0..b1`，绑过的贴图 SRV / CB 会被
   `Restore()` 自动恢复（见 CS-feature-map.md §3.4）。
4. **只吃 DDS**：`LoadTextureFromFile` 是 CS 既有的 DDS 加载路径；ini 里写 `.png` 会加载失败 → 走 fallback。
   这一条必须写进 `default.ini` 注释，否则内容作者会踩。

**验收**：ini 填 `Texture` 后粒子呈贴图外观；路径写错 → 日志有 warn、回退程序化衰减、不崩、不黑屏。

### 16.3 任务 2：软粒子（深度淡出）

**改动文件**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterData` 增 `float softness`（淡出距离，世界单位）+ `float softenNearFade`（近处整体淡出距离）；`EmitterDefinition` 同步两个 ini 字段 |
| `src/Features/GPUParticles.cpp` | 解析 `[Appearance] Softness` / `SoftenNearFade`。**不需要任何深度绑定代码**（见下） |
| `features/.../RenderVS.hlsl` | 把视空间正深度 `-viewPosition.z` 与屏幕 UV 经 `TEXCOORD1` / `TEXCOORD2` 传给 PS |
| `features/.../RenderPS.hlsl` | `#include "Common/SharedData.hlsli"` → `SharedData::GetScreenDepth(screenUV)` → 算 `fade` |

**关键点（这是整章最重要的技术结论）**

1. **零绑定白拿**：CS 每帧已在 `State::UpdateSharedData()` 末尾把深度绑到 **PS `t17`**
   （`State.cpp:1140-1141`），并提供了自带线性化的 `SharedData::GetScreenDepth(uv)`
   （`Common/SharedData.hlsli:387-406`）。**所以 `GPUParticles.cpp` 里一行深度绑定代码都不用加**。
   这条推翻了本文档早先「自己 `GetCurrentSceneDepthSRV(false)` + 自己绑 + 自己处理 R32/R16 分支」的方案。
2. **`screenUV` 从哪里来**：VS 里用 `FrameBuffer::ViewToUV(...)` 算好（或 PS 里用 `input.positionCS.xy / BufferDim.xy`）。
   **推荐在 VS 算**，避免 PS 里每像素做除法。
3. **动态分辨率自动处理**：`SharedData::ConvertUVToSampleCoord` 内部已调
   `FrameBuffer::GetDynamicResolutionAdjustedScreenPosition`，直接用 `GetScreenDepth(uv)` 即可。
4. **公式与量纲**：`fade = saturate((sceneDepth - particleDepth) / softness)`，两者都是**视空间线性深度**，
   **同一空间直接相减**。`softness` 典型 `8~32`（老滚单位）；越小边缘越硬。
5. **`softenNearFade`**：`particleDepth < softenNearFade` 时整体淡出，避免粒子贴到相机糊满屏幕。
   `0` = 关闭。它顺带缓解 overdraw（§17.5）。
6. **不需要特判深度缺失**：深度读到 `0` 时 `GetScreenDepth` 返回极大值（远平面），`fade` 自然为 1。
7. **`t17` 是「谁绑的、活到什么时候」**（2026-09-29 落码时的静态复核，结论：**在本项目的绘制点上仍然有效**）：
   - CS 侧：`State::UpdateSharedData()` 末尾 `PSSetShaderResources(17, 1, &Util::GetCurrentSceneDepthSRV(true))`
     （`State.cpp:1140-1141`），而 `Deferred::StartDeferred()`（`Deferred.cpp:255`）在**本帧 deferred 之前**就调用过它；
   - **消费侧证据**：CS 自带着色器里确实有**PS 阶段**在读这个槽位 ——
     `package/Shaders/Effect.hlsl:580`（`max(0, SharedData::GetScreenDepth(depth))`）与
     `package/Shaders/Lighting.hlsl:955-958`（地形混合），两者都是**引擎自己的 PS pass**，时点晚于 deferred 合成；
   - **边界（反例）**：`Features/CloudShadows.cpp:183` 会把 **cubemap 深度**临时顶到 `t17` 再画云层
     ⇒ 该槽位由 CS 显式管理，但**存在被临时改写的可能**。若实机出现「软粒子完全不生效（`fade` 恒 1）」或
     「粒子整片消失（`fade` 恒 0）」，**先按 `t17` 读到脏数据排查**；
   - **回退方案（只补绑定，不改公式）**：在 `GPUParticles::Draw()` 的第一条 `profiler->BeginPass` 之前加
     `auto* srv = Util::GetCurrentSceneDepthSRV(true); context->PSSetShaderResources(17, 1, &srv);`。
     仍然是 `SharedData::GetScreenDepth`，不做手动线性化、不做 R32/R16 分支；
     `ScopedPostFxBackup` 只备份 PS `t0..t15`，`t17` 不在其中 ⇒ 这一行**无需手工还原**。

**验收**：粒子与墙壁 / 人物 / 地面交界处呈**柔和淡出**而非硬边；走进粒子团不会整屏发白。

### 16.4 任务 3：颜色 / 尺寸 4 点曲线

**改动文件**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterData`：`colorStart/colorEnd` → `float4 colorKeys[4]`；`sizeStart/sizeEnd` → `float4 sizeKeys[4]`（**只读 `.x`**：float4 让每个键独占一条 16 B 常量缓冲行，shader 才能直接数组下标）；`EmitterDefinition` 同步 |
| `src/Features/GPUParticles.cpp` | ini 解析优先读 `Color0..3` / `Size0..3`；**不存在则回退** `ColorStart/ColorEnd` / `SizeStart/SizeEnd` |
| `features/.../GPUParticles.hlsli` | 新增共享曲线函数 `GPUParticles_SampleCurve4(float4 keys[4], float t)` |
| `features/.../RenderVS.hlsl` | 用曲线函数替换 `lerp(sizeStart, sizeEnd, t)` 与 `lerp(colorStart, colorEnd, t)` |

**4 点曲线的插值约定（C++ 与 HLSL 只在 hlsli 一处实现，C++ 侧只做解析）**

```
t ∈ [0,1] 均分 3 段，段宽各 1/3：
段 0：t ∈ [0,   1/3) → lerp(keys[0], keys[1], t * 3)
段 1：t ∈ [1/3, 2/3) → lerp(keys[1], keys[2], (t - 1/3) * 3)
段 2：t ∈ [2/3, 1  ] → lerp(keys[2], keys[3], (t - 2/3) * 3)
```

HLSL 实现（无分支）：

```hlsl
// 四点等距分段线性曲线；keys[i] 对应 t = i/3
float4 GPUParticles_SampleCurve4(float4 keys[4], float t)
{
    t = saturate(t) * 3.0;
    float seg = min(floor(t), 2.0);   // 0 / 1 / 2
    int   i   = (int)seg;
    return lerp(keys[i], keys[i + 1], t - seg);
}
```

**关键点**

1. **向后兼容必须保留**：老 ini 的 `ColorStart/ColorEnd`（本项目自己的 `default.ini` 就在用）必须继续工作。
   解析顺序：`Color0..3` 齐全 → 用它；否则由 `ColorStart/ColorEnd` 映射为
   `keys[0] = keys[1] = Start`、`keys[2] = keys[3] = End` —— 与原来的两点线性**完全等价**，不会改变现有观感。
2. **`Size0..3` 语义** = **世界单位尺寸**（不是倍率），与现有 `SizeStart/SizeEnd` 一致（仍乘 `settings.Scale`）。
3. **`Color0..3` 写法** = ini 的 `r, g, b, a`（0~255），解析为 `float4` 0~1，复用现有 `ParseColor`。
4. **`EmitterData` 从 112 B 增至 256 B**，仍远低于 D3D11 constant buffer 上限（64 KB）。

### 16.5 数据布局变化（C++ ↔ HLSL 必须同步）

`EmitterData` 在 HLSL 里是 constant buffer 成员（走 16 B 行打包）。任务 1+2+3 完成后的**目标布局**：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0 | `float3` + `float` | `position`, `radius` |
| 16 | `float3` + `float` | `direction`, `spread` |
| 32 | `float3` + `float` | `gravity`, `spawnRate` |
| 48 | `float` × 4 | `lifeMin`, `lifeMax`, `softness`, `softenNearFade` |
| 64 | `float4[4]` | `sizeKeys[4]` |
| 128 | `float4[4]` | `colorKeys[4]` |
| 192 | `float2` + `uint` + `uint` | `speedMinMax`, `maxParticles`, `textureIndex` |
| 208 | — | `sizeof(EmitterData)` = **208**（208 已是 16 的倍数 ⇒ **不需要**再补 48 B 填充；以 §16.5.1 的说明为准） |

> ⚠️ `STATIC_ASSERT_ALIGNAS_16` **只校验总大小**，字段顺序写错它不会报错。
> **2026-09-29 起已把关键偏移钉死**（`src/Features/GPUParticles.h` 里的
> `static_assert(offsetof(EmitterData, …) == …)`：`sizeKeys` 64 / `colorKeys` 128 /
> `speedMinMax` 192 / `textureIndex` 204 / `sizeof == 208`，并补了 `#include <cstddef>`）
> ⇒ 之后若插入 / 删除 / 重排字段却忘了同步 `GPUParticles.hlsli`，**会直接编译失败**，
> 不再依赖「人工逐字段比对」这条纪律。
> 改完仍建议把两侧结构体并排放进同一屏（或 diff 工具）对一遍，并回来更新本表。

### 16.5.1 任务 1 + 2 完成后的**中间**布局（128 B；任务 3 会再改成 §16.5 的目标布局）

| 偏移 | 类型 | 字段 | 备注 |
|---|---|---|---|
| 0 | `float3` + `float` | `position`, `radius` | |
| 16 | `float3` + `float` | `direction`, `spread` | |
| 32 | `float3` + `float` | `gravity`, `spawnRate` | |
| 48 | `float` × 4 | `lifeMin`, `lifeMax`, `softness`, `softenNearFade` | 与 §16.5 目标布局**一致，任务 3 不再动** |
| 64 | `float` × 2 | `sizeStart`, `sizeEnd` | 任务 3 → `float4 sizeKeys[4]` |
| 72 | `float2` | `padding` | **必须显式写**，见下方警告 |
| 80 | `float4` | `colorStart` | 任务 3 → `colorKeys[0]` / `colorKeys[1]` |
| 96 | `float4` | `colorEnd` | 任务 3 → `colorKeys[2]` / `colorKeys[3]` |
| 112 | `float2` + `uint` + `uint` | `speedMinMax`, `maxParticles`, `textureIndex` | 与目标布局一致（且目标布局里 208 后面那 48 B 填充**并不需要**，见下） |
| 128 | — | `sizeof(EmitterData)`，`% 16 == 0` ⇒ `STATIC_ASSERT_ALIGNAS_16` 通过 | |

> ⚠️ **offset 72 的 `padding` 是本版最容易写错的一处**：constant buffer 里 `float4` 只能从 16 B 行首开始，
> 而 HLSL 会把 `sizeEnd` 之后的 72..79 空掉。**C++ 侧不显式写 `padding` 的话 `colorStart` 会落在 72**，
> 之后每个字段**整整齐齐错 8 字节**，而编译器与 `STATIC_ASSERT_ALIGNAS_16`（只校验总大小，见 §16.5）
> **都不会报错**。改这两个结构体时务必并排逐字段核对。

> 📌 修正 §16.5 目标布局的两处小账：`sizeKeys`/`colorKeys` 到位后 `speedMinMax` 落在 **192**、
> `textureIndex` 结束于 **207** ⇒ `sizeof` 天然是 **208**（已是 16 的倍数）。
> 因此「208..255 填充、总 256 B」并非必需；**以「C++ 与 HLSL 两边一致」为准**，任务 3 落地时二选一并回写本表。

### 16.6 实施顺序与验证

1. **每个任务做完跑两条命令**（脚本与理由见 **§16.8**）：
   - `tools\cs-check-shaders.bat` → 看 `_shader-check.log` 末尾的 `RENDER_VS_EXIT` / `RENDER_PS_EXIT` / `SIMULATE_CS_EXIT` 是否全为 `0`；
   - `tools\cs-build-task.bat` → 看控制台末尾 `TASK_BUILD_EXIT=0`，且输出里**无 `error` / `warning`**。

   （原写的 `tools\cs-build-devfast.bat` 在本项目环境**不可用**：preset 目录 `build\Dev-Fast` 未配置，会直接失败。）
2. 三个任务都绿后：`tools\cs-build-aio.bat` + `tools\cs-build-gpuparticles-addon.bat` 出完整 AIO + 增量包。
3. 实机验收清单见 **§10.8**（已含方向 A 的三条新验收项）。

> **每个任务单独编过再进下一个**：三者都动 `EmitterData`，一次性写完出问题极难定位。

### 16.7 决策点（已定）

| # | 决策 | 结论 | 理由 |
|---|---|---|---|
| ① | 软粒子深度来源 | **`SharedData::GetScreenDepth(uv)`（PS `t17`，零绑定）** | 2026-09-29 复核发现 CS 已每帧绑好并自带线性化；比原设想「自己 `GetCurrentSceneDepthSRV(false)` + 自己绑 + 自己处理 R32/R16 分支」**更短、更不易错** |
| ② | 曲线 ini 兼容 | **保留 `ColorStart/ColorEnd` 作回退，新增 `Color0..3`** | 已有 `default.ini` 与文档都用旧字段，破坏它没有收益 |
| ③ | `default.ini` 的 `Texture` | **先留空 + 注释说明相对 `Data\` 的 DDS 路径** | 仓库里没有贴图资产；留空走 fallback，装了贴图的用户可直接填 |

### 16.8 实施进度（滚动更新，2026-09-29）

| 任务 | 状态 | 验证方式 / 结果 |
|---|---|---|
| 1 贴图采样 | ✅ 完成 | `tools\cs-check-shaders.bat` VS/PS/CS 全过；`tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`，零诊断 |
| 2 软粒子 | ✅ 完成 | 同上（构建 22:16 / 着色器校验 22:28）；**实机验收待做**，清单见 §10.8 |
| 3 颜色 / 尺寸 4 点曲线 | ✅ 完成 | 同上（着色器校验 22:30 / 构建通过）；**实机验收待做** |

**任务 3 的解析顺序（向后兼容到底落在哪一步）**

1. 先读老键：`SizeStart` / `SizeEnd`（缺省取 `keys[0]` / `keys[3]` 的默认值）；
2. 展开成四点：`keys[0] = keys[1] = Start`、`keys[2] = keys[3] = End`
   ⇒ 这四点落在一条直线上，**与原来的两点 `lerp` 逐像素等价**；
3. 再读 `Size0..3` / `Color0..3`，**只覆盖它出现过的槽位**
   ⇒ 允许「保留 `SizeStart/SizeEnd` 写整体走势，只用 `Size1`/`Size2` 微调中段」。

颜色键一律是 `r, g, b, a`（0~255），复用现有的 `ParseColor`；`Settings.Scale` 仍然只乘尺寸、不乘颜色。
曲线插值**只在 `GPUParticles.hlsli::GPUParticles_SampleCurve4` 一处实现**，C++ 侧只解析键值（§16.4）。

**本项目实际可用的两条命令（替代 §16.6 里写的 `cs-build-devfast.bat`）**

| 脚本 | 作用 | 为什么必需 |
|---|---|---|
| `tools\cs-check-shaders.bat` | 用 `fxc` 把 `RenderVS` / `RenderPS` / `SimulateCS` 分别按 `vs_5_0` / `ps_5_0` / `cs_5_0` 编一遍，日志 `_shader-check.log`（读末尾三个 `*_EXIT=`） | CS 的着色器走**运行时编译**（`Util::CompileShader` + `ShaderCache`），HLSL 语法错误**不会**让 C++ 构建失败，只会在游戏里报错 ⇒ 必须单独校验 |
| `tools\cs-build-task.bat` | 只增量编 `CommunityShaders` 目标、复用已配置的 `build\ALL`；输出直接打到控制台（读末尾 `TASK_BUILD_EXIT=`） | `tools\cs-build-devfast.bat` 依赖 preset `build\Dev-Fast`，本项目**未配置**该目录，直接用会失败 |

> ⚠️ **着色器不在 DLL 里**：`CommunityShaders` 目标的 POST_BUILD 只把 **DLL / PDB** 拷进 AIO 树；
> `build\ALL\aio\Shaders\GPUParticles\*.hlsl|*.hlsli` 要等 **`tools\cs-build-aio.bat`** 的打包步骤才刷新。
> **2026-09-29 实测**：三个任务都跑完 `cs-build-task.bat` 之后，AIO 树里的 `RenderPS.hlsl` **仍是 MVP 版原文**
> ⇒ **实机测试前必须先跑一次 `tools\cs-build-aio.bat`**（+ 增量包脚本），否则游戏里加载的是旧着色器，
> 现象会非常有误导性（例如「贴图/软粒子/曲线全都不生效」）。

> 判「真的重编了」的方法：比对 `build\ALL\CommunityShaders.dir\Release\GPUParticles.obj` 与
> `src\Features\GPUParticles.cpp`、`build\ALL\Release\CommunityShaders.dll` 的**时间戳递增**。

**任务 2 的三处几何 / 量纲约定（实机若不生效，先查这三条）**

1. **向后兼容**：INI 未写 `Softness` ⇒ `softness = 0` ⇒ `[branch]` 分支不进 ⇒ 与任务 2 之前**逐像素一致**。
2. **量纲必须同空间**：`fade = saturate((sceneDepth - viewDepth) / softness)`，两者都是**视空间世界单位**。
   VS 传 `-viewPosition.z`；PS 的 `SharedData::GetScreenDepth(uv)` 内部是
   `CameraData.w / (-depth * CameraData.z + CameraData.x)`（`CameraData = { far, near, far-near, far*near }`，见 `Utils/Game.cpp:147`）。
   同一套「采样深度线性化 − 像素自身线性深度，再除以世界单位常量」的写法就在 CS 自己的
   `package/Shaders/Lighting.hlsl:955-958`（`saturate((depthSampledLinear - depthPixelLinear) / 10.0)`）里。
3. **屏幕 UV**：VS 里 `FrameBuffer::ViewToUV(viewPosition)`（内部带 `float2(0.5,-0.5)` 的 Y 翻转，与深度纹理的 UV 方向一致）；
   `SharedData::ConvertUVToSampleCoord` 会自己处理动态分辨率，**不要再手动乘 `BufferDim`**。

### 16.9 验证记录（2026-09-29，命令 + 产物）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 着色器校验（**最终一次**，已含任务 1/2/3 的全部 HLSL） | `tools\cs-check-shaders.bat` | `_shader-check.log`：`RUN=2026/09/29 22:30:05`，`RENDER_VS_EXIT=0` / `RENDER_PS_EXIT=0` / `SIMULATE_CS_EXIT=0` |
| C++ 增量构建（任务 3 + `offsetof` 静态断言） | `tools\cs-build-task.bat` | 控制台输出：`TASK_BUILD_EXIT=0`，**零诊断**；`build\ALL\Release\CommunityShaders.dll` 刷新为 22:33 |
| 完整 AIO + 打包 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`，日志含 `Generating prepare_aio.stamp` + `Copying changed shaders into AIO/Shaders` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`，7 文件 |

**产物核对（`dir /T:W` 实测）**

| 产物 | 大小 / 时间 | 说明 |
|---|---|---|
| `build\ALL\aio\SKSE\Plugins\CommunityShaders.dll` | 21,324,288 / 22:33 | 含三个任务的新代码（任务 1 时为 21,320,704 / 22:18） |
| `build\ALL\aio\Shaders\GPUParticles\RenderPS.hlsl` | 2,172 / 22:33 | **已含** `particleTexture` 采样 + `SharedData::GetScreenDepth` 软粒子 |
| `build\ALL\aio\SKSE\Plugins\GPUParticles\Emitters\default.ini` | 含 `Size0..3` / `Color0..3` / `Softness` / `SoftenNearFade` | 证明 `prepare_aio.stamp` 也刷新了 INI |
| `build\ALL\gpuparticles-addon\Shaders\GPUParticles\{GPUParticles.hlsli, RenderPS.hlsl, RenderVS.hlsl}` | 4,791 / 2,172 / 2,470，22:33 | 增量包已同步 |
| 同上 `SimulateCS.hlsl` | 2,640 / **09-28 20:52** | **正常**：本轮未改该文件，robocopy 保留源时间戳 |

> ⚠️ **实测坑（务必按此操作）**：把两个脚本写成一条 `tools\cs-build-aio.bat && tools\cs-build-gpuparticles-addon.bat`
> 时，**第二条没有真的执行**（实测增量包里的 `RenderPS.hlsl` 仍是 09-28 的 **560 B** 旧文件）。
> 单独重跑增量包脚本后刷新为 **2,172 B / 22:33**。
> ⇒ **两个脚本分开跑**，并用 `dir /T:W` 核对时间戳；**不要只看脚本打印的 `DONE` 字样**
> （增量包脚本的日志是覆盖写的，但内容与上一次完全相同，看不出是否真的跑过）。

**实机验证步骤（交给用户执行，逐条回报即可；对应 §10.8 的三条方向 A 条目）**

| # | 步骤 | 期望结果 |
|---|---|---|
| 0 | 部署：把 `build\ALL\gpuparticles-addon\`（7 文件）覆盖进基础 CS 所在的 MO2 mod；或整树用 `build\ALL\aio\` | CS 日志出现 `GPUParticles.ini 1-0-0 successfully loaded` |
| 1 | 进游戏（跟玩家的 emitter） | 日志 `[GPU Particles] Loaded 1 emitter(s)`；粒子柱可见 |
| 2 | **曲线**：看尺寸 / 颜色是否**分段**变化（现 `default.ini`：`Size0..3 = 24/22/12/2`、`Color0..3 = 亮黄 → 暗红 + alpha 0`） | 前 1/3 几乎不缩、后 1/3 快速缩小；颜色由亮黄转暗红并溶解 |
| 3 | **曲线向后兼容**：注释掉 `Size0..3` / `Color0..3`，改回 `SizeStart = 24.0` / `SizeEnd = 2.0` / `ColorStart` / `ColorEnd`，点菜单 **Reload Emitters** | 观感回到「两点直线」＝任务 3 之前的样子 ⇒ 老 ini 未被破坏 |
| 4 | **软粒子**：贴着墙 / 柱子 / 地面看粒子柱与之相交处 | 交界处**柔和淡出**，不再被硬边缘切断；远离遮挡物时外观不变 |
| 5 | **近处淡出**：`SoftenNearFade` 改 `64`，**走进**粒子团 | 贴近相机的粒子整体淡出，画面不再糊成一片白（顺带缓解 overdraw） |
| 6 | **贴图**：放一个 `.dds` 到 `Data\textures\effects\...`，ini 写 `Texture = textures\effects\....dds`，**Reload Emitters** | 粒子呈贴图外观（**只吃 DDS**）；路径写错 → 日志 warn + 回退程序化圆形，不崩、不黑屏 |
| 7 | **回归**：`Softness` 改 `0` + `Texture` 留空 | 与「方向 A 之前」的 MVP 完全一致（纯程序化圆形 + 两点曲线） |
| 8 | fps 归因实验 **A / B / C** | 见 **§17.4**；回报后按 §17.5 决定优化顺序 |

> 若第 4 条**完全不生效**（边界照旧是硬的）或**粒子整片消失**：按 **§16.3 第 7 条**排查 PS `t17`
> 是否被别的 pass 改写 —— 回退方案（在 `GPUParticles::Draw()` 里补一行 `PSSetShaderResources(17, ...)`）
> 已经写在那里，**不需要改 PS 公式**。

---

## 17. 性能问题记录与优化路线（待优化，2026-09-29）

> 用户要求：**先把问题记下来，最后统一优化**。本章只做**归因与验证设计**，暂不做优化实现。
>
> ⚠️ **本章已被 §19 更新（2026-09-30）**：根因已定位为「每帧 `Reset()` 重建 + 重编译 shader」，
> §17.2 / §17.3 / §17.5 的部分判断已更正或重新定级，见 **§19.5**。阅读本章请与 §19 合看。

### 17.1 现象与基线

| 场景 | 配置 | 帧率 |
|---|---|---|
| 主菜单（开始界面） | 仅基础 CS | **58 fps** |
| 主菜单（开始界面） | 基础 CS + `GPUParticles-Addon` | **17 fps** |

- 跌幅约 **−70%**（每帧 17.2 ms → 58.8 ms，**净增约 41 ms**）。
- 主菜单场景本身很轻，**净增 41 ms 与场景复杂度无关** ⇒ 指向「固定开销」或「与场景无关的填充量」。

### 17.2 已核实的事实（先纠正两个误判）

| 疑点 | 核实结果 | 依据 |
|---|---|---|
| 「每帧重建 buffer」 | ✅ **成立（§19 更正）** | ❌ 原判断有误：前提「`SetupResources()` 只在设备初始化调用一次」不成立 —— CS 每帧经 `Present` hook 调 `State::Reset()` → `GPUParticles::Reset()` → `SetupResources()`，**每帧重建** buffer 并**重编译 3 个 shader**（见 §19）。每帧只 `emitterCB->Update()` / `perFrameCB->Update()` 的部分仍成立 |
| 「每帧全量发射」 | ✅ **成立** | `SpawnRate` 已解析但**未参与模拟**；`SimulateCS` 的规则是「`life >= maxLife` 就地重生」⇒ **恒有 `maxParticles`（默认 4096）个活粒子**，`SpawnRate = 256/s` 完全没生效 |
| 每帧 compute | 是，但很小 | `Dispatch((4096+63)/64, 1, 1)` = **64 组** × 64 线程，读写 1 MiB buffer |
| 每帧 draw | 是，且含死槽 | `DrawInstanced(4, 4096)` = **16384 顶点**；`maxLife == 0` 的死槽虽被压成退化 quad，**仍进 VS** |
| 视锥剔除 | ❌ 未做 | §5.8 的 Culling CS 尚未实现 ⇒ 视锥外的粒子照样全量进 VS |

### 17.3 归因假设（按可能性排序）

| # | 假设 | 为什么怀疑 | 快速验证 |
|---|---|---|---|
| 1 | **像素填充率（overdraw）** | `MaxParticles = 4096` + `SizeStart = 24`（世界单位）+ `FollowOffsetZ = 64`（粒子贴在玩家身前 64 单位，屏幕占比极大）；additive 混合是 read-modify-write，**同一像素被重复着色数百次** | 把 `MaxParticles` 4096 → 64，或 `SizeStart` 24 → 2 |
| 2 | **恒定满额粒子数（`SpawnRate` 未生效）** | 见 §17.2：粒子数被打满到 4096，而非按 `SpawnRate` 收敛的稳态 ⇒ 把假设 1 的后果**放大 16 倍** | 与假设 1 同一实验（降 `MaxParticles`） |
| 3 | **无剔除 + 死槽仍进 VS** | 视锥外与退化 quad 也走 VS；相对填充率通常次要，但补起来是 0 成本 | Tracy / 对比 draw 前后耗时 |
| 4 | **每帧状态备份与 RTV 切换** | `D3D11ScopedPostFxBackup` 每帧 Save/Restore + `OMSetRenderTargets` 切到 `kMAIN` 再切回；Skyrim 的 deferred 状态机可能因此触发昂贵重建 | 菜单里 `Enabled = false` ⇒ 若**回不到 58 fps**，说明有常驻开销 |
| 5 | 每帧两次 `profiler->BeginPass/EndPass` | Tracy 关闭时开销很小 | 同假设 4（`Enabled = false` 实验可一并排除） |

### 17.4 归因实验（实机执行，回报结果）

> 三个实验互相独立，**一次只改一件事**，每步记录帧率。
> 实验 B / C 改的是 ini，可用菜单里的 **"Reload Emitters"** 热重载，**不必重启游戏**。

| 实验 | 改什么 | 判定 |
|---|---|---|
| **A** | 设置菜单里把 `GPU Particles` 关掉（`Enabled = false`） | 回到 **58 fps** ⇒ 开销全在粒子本身；**回不去** ⇒ 存在常驻开销（假设 4 / 5） |
| **B** | `Emitters\default.ini` 的 `MaxParticles`: `4096` → `64` | 接近 58 fps ⇒ **主因是粒子数量 / 填充率**（假设 1+2 成立） |
| **C** | `[Appearance] SizeStart`: `24.0` → `2.0`（`MaxParticles` 改回 4096） | 接近 58 fps ⇒ **主因是 overdraw**（假设 1 成立） |

B / C 组合判定：

| B | C | 结论 | 优先修什么 |
|---|---|---|---|
| 恢复 | 恢复 | 填充率主导 | 降尺寸上限 + 落地 `SpawnRate` + 剔除 |
| 恢复 | 未恢复 | 粒子**数量**（VS / 模拟侧）主导 | `SpawnRate` + 剔除 + 死槽不 draw |
| 未恢复 | 恢复 | 尺寸（overdraw）主导 | 尺寸上限 + 近处淡出 |
| 未恢复 | 未恢复 | 回到实验 A 的结论 | 查常驻开销（状态备份 / RTV 切换 / shader 残留） |

### 17.5 优化路线（归因之后，按预计收益排序）

> ⚠️ **本清单已被 §19 修正**：第 6 项（状态备份瘦身）**不需要做**；本列表**未**包含真正的根因
> —— 帧率暴跌（56-57 → 13-14）来自 `GPUParticles::Reset()` 每帧重建资源 + 重编译 shader，
> 修复见 **§19.6**，编译通过见 **§19.9**，实机实测数据见 **§19.11**。
> 下面 1-5、7 项仍是**修复根因之后**的「继续提性能」路线，不是本次掉帧的原因。

**实测记录（2026-09-30，按 §17.6 记录纪律）**

| 场景 | fps | 说明 |
|---|---|---|
| 基线（未挂本 feature 时的参考值） | 56-57 | —— |
| 修复前（`Enabled = true`） | 13-14 | 每帧 `Reset()` 重建资源 + 重编译 3 个 shader（§19.4 实验 C） |
| 修复后（`Enabled = true`） | **55-56** | §19.6 三处改动；日志零 `Failed to compile shader` |

> 净损耗 ~1-2 fps 属「渲染 4096 粒子 + 逐帧模拟」的正常开销；完整证据见 **§19.11**。

1. **`SpawnRate` 落地** —— 让粒子数按「每秒 256 个」稳态运行，而不是恒定 4096。
   要点：按 `SpawnRate * deltaTime` 决定本帧发射数，与「死亡即重发」解耦（需 dead list 或独立计数）。
2. **`MaxParticles` 默认值下调** —— `default.ini` 从 4096 降到 512~1024；上限交给内容作者按需调。
3. **死槽不进 VS** —— 死槽 `size = 0` 仍占一个 instance。改为紧凑 `visibleList`（与 §5.8 合并做）。
4. **视锥剔除（§5.8）** —— Culling CS + `DrawInstancedIndirect`，顺带解决第 3 条。
5. **近处淡出**（§16.3 的 `softenNearFade`）—— 顺带缓解「粒子贴脸」造成的极端 overdraw。
6. **状态备份瘦身** —— 若实验 A 证明有常驻开销，缩小备份范围（只存 OM + 我们要碰的槽位）。
7. **度量基建** —— 用 Tracy（`profiler->BeginPass/EndPass` 已在用）标记 `GPUParticles::Simulate` /
   `GPUParticles::Render`，把两段耗时与总帧时间对上。

### 17.6 记录纪律

- 每次优化前后都记 **fps + 改动项**，补进 §17.5；
- **不要**在缺少归因数据时先动手优化 —— 三个假设的修法完全不同，猜错等于白做。

---

## 18. 版本基线与「全黑」结论（2026-09-29）

### 18.1 版本基线对齐

- fork（`NewMod\CommunityShaders`）与 `extern\CommunityShaders` 的 `VERSION` **均为 `1.9.0`**，无漂移。
- 因此本项目 = 「上游 1.9.0 + GPUParticles feature」，与上游的任何行为差异都能直接对照排查。
- 游戏日志 `CS v1-9-0-0` 与之一致（见 §12）；环境细节见 §11.2。

### 18.2 「全黑」的最终结论

排查过程中出现过**两类**「全黑」，必须分开看：

| # | 现象 | 根因 | 状态 |
|---|---|---|---|
| 1 | 粒子能画出来，但**整个 deferred 场景全黑** | **本项目代码问题**：`D3D11FullStateBackup` 在 `DeferredPasses()` 里整体回滚渲染目标状态机；且 VS `b12`（`FrameBuffer`）从未绑定 | ✅ **已修**（见 §14.9.1） |
| 2 | 换用 MO2 里现成的基础 CS 版本后，**仍然全黑** | **MO2 侧基础 CS 版本问题**，与本项目代码无关（用户实测确认） | ⛔ 项目外（§15.2），本项目不介入 |

**教训**：同一现象要按「本项目代码 / 运行环境」两条线分别验证 ——

- 第 1 类：靠「同位置 + 同目标」的 `DrawVolumetricRays` 逐项 diff 锁定（§14.9.1 的排查法）；
- 第 2 类：靠「换回基础 CS 是否复现」区分；
- 判定为环境侧问题后，**只记录现象与建议，不动手改**（§15.3）。

---

## 19. 性能根因定位与修复：每帧 `Reset()` 重建资源 + 重编译 shader（2026-09-30）

> 本章是 §17「性能问题记录与优化路线」的**归因终点**。结论：**§17.3 假设 4（常驻开销）方向命中，
> 但具体归因需改写** —— 根因不是绘制状态备份 / RTV 切换，而是 **CS 每帧调用 `Reset()`**；
> §17.2 的「每帧重建 buffer ❌ 不成立」**判断有误，已更正**（见 §19.5）。

### 19.1 结论

`GPUParticles::Reset()` 被 **CS 每帧**调用（`IDXGISwapChain::Present` hook → `State::Reset()`），
而它被实现成「销毁全部 GPU 资源 → `SetupResources()`」⇒ **每帧**重建 1 MiB 粒子 buffer，
并**重新编译 3 个 HLSL shader**。`Util::CompileShader` **无任何内存缓存**，每次都是完整的
`D3DCompileFromFile`（CPU 重活，几十 ms 级）⇒ 帧率 56-57 → 13-14。

### 19.2 调用链（逐环已核对源码）

| 层 | 位置 | 行为 |
|---|---|---|
| 每帧入口 | `Hooks.cpp:385`（`IDXGISwapChain::Present` thunk） | `globals::state->Reset();` ⇒ **每个 Present 一次** |
| 派发 | `State.cpp:237`（`State::Reset()`） | `Feature::ForEachLoadedFeature("Reset", [](Feature* f) { f->Reset(); })` |
| 本 feature | `GPUParticles.cpp:367`（`Reset()`） | `particleBuffer` / `emitterCB` / `perFrameCB` `.reset()`；`additiveBlendState` / `particleTexture` 置空；再 `SetupResources()` |
| 重建 | `GPUParticles.cpp:339`（`SetupResources()`） | `CreateParticleBuffer()` + `CreateShaders()` + 2× `ConstantBuffer` + `CreateBlendState` + `LoadEmitterTexture()` |
| 重建细节 | `GPUParticles.cpp:392`（`CreateParticleBuffer()`） | 每帧新建 1 MiB structured buffer + `memset` 初始化 + `CreateSRV` + `CreateUAV` |
| 编译 | `GPUParticles.cpp:430`（`CreateShaders()`） | `Util::CompileShader(...)` ×3（VS / PS / CS） |
| 编译实现 | `Utils/D3D.cpp:144`（函数体 213 行） | `D3DCompileFromFile(...)` —— **无缓存，每次完整编译** |

**正确时机对照**：`SetupResources()` 只应在**设备初始化**时调用一次 ——
即 `State::Setup()`（`State.cpp:280`）里的 `ForEachLoadedFeature("SetupResources", ...)`（`State.cpp:294`）。

**CS 对 `Reset()` 的语义**：`State::Reset()` 的文档写明是 **per-frame state**（`State.cpp:225-232`）；
`Feature.h:170` 的 `Reset()` 注释是 "Releases and recreates **transient** state"。CS 上游各 feature 的
`Reset()` 实现都是**轻量**的（重置计数 / 清队列），**没有任何一个**在 `Reset()` 里重建 buffer 或编译 shader。

### 19.3 日志铁证（用户实机，2026-09-30）

撤掉 GPUParticles 的 shader 源码后，`CommunityShaders.log` 出现**每 ~18 ms 重复一遍**的 4 条错误：

```
[12:58:23.806] [E] Failed to compile shader; Data\Shaders\GPUParticles\RenderVS.hlsl does not exist
[12:58:23.806] [E] Failed to compile shader; Data\Shaders\GPUParticles\RenderPS.hlsl does not exist
[12:58:23.806] [E] Failed to compile shader; Data\Shaders\GPUParticles\SimulateCS.hlsl does not exist
[12:58:23.806] [E] [GPU Particles] One or more shaders failed to compile, the feature will not draw
[12:58:23.824] （同样 4 条，18 ms 后又是一遍，持续刷屏……）
```

- 18 ms ≈ 57 fps 的帧间隔 ⇒ **每帧一次**；
- 前 3 条来自 `Utils/D3D.cpp:208-211` 的 `exists()` 前置检查；
- 第 4 条来自 `GPUParticles.cpp:436-437`（`CreateShaders()` 末尾的失败日志）；
- ⇒ **`CreateShaders()` 正在每帧被调用**，`Reset()` 每帧重建 = 铁证。

> 同段日志仍有 `GPUParticles.ini 1-0-0 successfully loaded`（feature 设置 ini 仍在，
> 路径 `Data\Shaders\Features\GPUParticles.ini`，见 `Feature.cpp:61`）。
> 关键证据是上面 4 条**每帧**重复的错误，与 ini 加载与否无关。

### 19.4 三个实验的复核

| 实验 | 操作 | 结果 | 与根因的吻合 |
|---|---|---|---|
| 1 | 撤掉 GPUParticles 的 shader 资源（`Shaders\GPUParticles`） | **57-58 fps** | `Reset()` 仍每帧跑，但 `CompileShader` 在 `exists()` 处**立刻失败返回** ⇒ 只剩 1 MiB buffer 重建（开销小到测不出） |
| 2 | GUI 取消勾选 `Enabled` | overlay 里 `Simulate` / `Render` 消失、**`Other` 不变**、帧率仍低 | `Draw()` 的 `if (!loaded \|\| !settings.Enabled \|\| emitters.empty()) return`（`GPUParticles.cpp:445`）只跳过**绘制**；`State::Reset()` 不检查 `Enabled`，**每帧照样重建 + 编译** |
| 3 | 用**不含** GPUParticles 代码的同版 DLL | 56-57 fps | 无该 feature ⇒ `Reset()` 派发为空，无此开销 |

实验 2 是**闭合式**实验：它一次性关掉了几乎全部绘制路径（模拟 CS、渲染 VS/PS、RTV 切换、状态备份、overdraw），
结果仍回不到基线 ⇒ 开销必然落在**与绘制无关的每帧路径**上，即 `Reset()`。

### 19.5 §17 的更正

| §17 处 | 原文 | 更正 |
|---|---|---|
| §17.2 表 | 「每帧重建 buffer」❌ **不成立** | ✅ **成立**：原判断基于「`particleBuffer` 只在 `SetupResources()` 创建一次」这一**错误前提** —— `Reset()` 每帧调 `SetupResources()`，故**每帧重建**（见 §19.2） |
| §17.3 假设 1 | 像素填充率（overdraw） | ⏸ **未证实、也未被否定**：属**绘制侧**开销，被本次编译开销**掩盖**；修完 `Reset()` 后若仍低于基线，再按 §17.5 验证 |
| §17.3 假设 2 | 恒定满额粒子数（`SpawnRate` 未生效） | ⏸ 同上（模拟 / 绘制侧，非本次根因） |
| §17.3 假设 3 | 无剔除 + 死槽仍进 VS | ⏸ 同上（绘制侧） |
| §17.3 假设 4 | 每帧状态备份与 RTV 切换 | ❌ **排除**：实验 2 关绘制后 `Other` 不变、帧率不恢复；`D3D11ScopedPostFxBackup` 已正确保存 / 恢复 depth-stencil 与 blend |
| §17.3 假设 5 | 每帧两次 `BeginPass` / `EndPass` | ❌ **排除**：Tracy 关闭时开销可忽略，且与 ≥40 ms 量级不符 |
| §17.4 实验 A | 「`Enabled = false` 回不到 58 ⇒ 常驻开销」 | ✅ 判定命中（属「回不去」分支）；当时归因到「状态备份 / shader 残留」，实为 **`Reset()` 每帧重编译** |
| §17.5 优化 6 | 「状态备份瘦身」 | ❌ 不需要（假设 4 已排除）；优先做 §19.6 的修复 |
| §17.5 优化 7 | 「Tracy 标记 `Simulate` / `Render`」 | ✅ 仍值得做，但**不足以**定位本 bug —— 开销在 `Reset()`（`Present` hook）里，不在 `Simulate` / `Render` 内 |

> 注：`GPUParticles::Draw()` 内确有 `profiler->BeginPass/EndPass("GPUParticles::Simulate"/"::Render")` 标记，
> 所以 overlay 里这两项消失 = `Draw()` 提前返回；但它们**从来不是**掉帧主因。

### 19.6 修复（最小改动）

**核心：`GPUParticles::Reset()` 改为空实现。**

理由：本 feature 的资源（粒子 buffer / 常量缓冲 / 混合状态 / 贴图 / shader）**全部固定大小、
与分辨率无关**，只需在设备初始化时由 `SetupResources()` 建一次；唯一的每帧状态是 `frameIndex`
（单调递增，用于给 CS 的 RNG 提供帧种子，**不需要重置**）。

```cpp
// src/Features/GPUParticles.cpp —— Reset()
void GPUParticles::Reset()
{
	// State::Reset() 每帧经 Present hook 调用所有 loaded feature 的 Reset()。
	// 本 feature 没有「与分辨率相关」或需要每帧重建的临时资源：粒子 buffer、
	// 常量缓冲、混合状态、贴图与 shader 都是固定大小，已在 SetupResources()
	// （设备初始化，State::Setup() → ForEachLoadedFeature("SetupResources")）建好。
	// 原先在此重建它们、并每次重编译 3 个 HLSL shader，正是掉帧的根因。
}
```

**次要（推荐）：`ClearShaderCache()` 改惰性。** `GPUParticles.cpp:377` 的 `ClearShaderCache()`
也直接 `CreateShaders()`（立即编译），与 CS 其余 feature「置空指针、下次用到时惰性编译」的约定不一致。
改为只置空，并在 `Draw()` 资源检查前惰性补编译：

```cpp
void GPUParticles::ClearShaderCache()
{
	renderVS = nullptr;
	renderPS = nullptr;
	simulateCS = nullptr;
}
```

```cpp
// Draw() 里，在既有资源检查之前惰性补编译
if (!renderVS || !renderPS || !simulateCS)
	CreateShaders();
```

> 注意：`ClearShaderCache()` **不是**本次掉帧的原因（它只在用户点「清缓存」或文件监视器命中时触发，
> 非每帧）；此条属顺手对齐约定。

### 19.7 验证计划

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 重新编译 `CommunityShaders.dll`（`tools\cs-build-aio.bat`），恢复 `Shaders\Features\GPUParticles.ini` 与 `Shaders\GPUParticles\` | ✅ **通过**（增量编译零诊断，见 §19.9）；打包请走 `tools\cs-build-aio.bat` |
| 2 | 进游戏（`Enabled = true`），与基线对比帧率 | ✅ **55-56 fps**（基线 56-57，净损耗 ~1-2 fps 属正常），粒子正常显示 —— 见 §19.11 |
| 3 | 查 `CommunityShaders.log` | ✅ **零** `Failed to compile shader`（`findstr` 计数 = 0；GPUParticles 仅 4 条良性日志）—— 见 §19.11 |
| 4 | GUI 开 / 关 `Enabled` | ✅ 用户已实测开/关对照，均正常（`Reset()` 不再做重活） |
| 5 | 记录实测 fps + 改动项 | ✅ 已补进 §17.5 与 §19.11 |

### 19.8 教训

- **「每帧回调」必须逐帧审计**：CS 的生命周期里，`Reset()` 挂在 `Present`（每帧），`SetupResources()`
  挂在设备初始化（一次）。把一次性工作写进每帧钩子 = 灾难。
- **代码里写了「只在 X 时调用一次」的注释，不等于调用方真的只调一次** —— 必须**追到调用点**
  （本次追到 `Hooks.cpp:385` 的 `Present` thunk）。
- **验证设计要能区分「绘制侧」与「非绘制侧」开销**：`Enabled = false` 这种**闭合式**实验
  （关掉全部绘制路径）一旦「回不去」，就把嫌疑直接指向非绘制路径 —— 这是本次定位的关键一步。
- **昂贵 CPU 操作（HLSL 编译）绝不能出现在每帧路径**：`Util::CompileShader` 无缓存，
  调用点必须自己保证「只编译一次」。
- **命名与语义要一致**：CS 里 `Reset()` = 「每帧 / 临时状态」，`SetupResources()` = 「设备资源（一次）」。
  把资源重建放进前者，是语义错配。

### 19.9 编译验证结果（2026-09-30）

| 项 | 值 |
|---|---|
| 命令 | `tools\cs-build-task.bat`（= `cmake --build build\ALL --config Release --target CommunityShaders`） |
| 输出 | 控制台（脚本不再写日志文件） |
| 结果 | `TASK_BUILD_EXIT=0` |
| 诊断 | `GPUParticles.cpp` 编译**零 warning / 零 error** |
| 产物 | `build\ALL\Release\CommunityShaders.dll`（21,324,288 B，已由构建后步骤复制到 `build\ALL\aio\SKSE\Plugins\`，两者大小一致） |

改动文件（本任务唯一改动的源码文件）：`src/Features/GPUParticles.cpp`

- `Reset()`：原本 `particleBuffer.reset(); SetupResources();` ⇒ 现在**空实现**（保留解释性注释）；
- `ClearShaderCache()`：原本置空后立刻 `CreateShaders()` ⇒ 现在**只置空**三个指针；
- `Draw()`：新增惰性补编译 `if (!renderVS || !renderPS || !simulateCS) CreateShaders();`，
  并把既有的「shader 为空则 return」检查移到补编译之后（否则刚重建的 shader 会被自己的检查挡掉）。

> `GPUParticles.h` 未改动：`virtual void Reset() override;` 声明保留（空实现仍是合法 override），
> 满足 `Feature` 基类契约，且让「本 feature 的 Reset 故意不做任何事」在头文件处仍然可见。

### 19.10 剩余待办（需在游戏内确认）—— ✅ 已实机确认（2026-09-30）

> ✅ 已确认 `build\ALL\aio\` **已自带**本次改动所需的全部内容：
> `SKSE\Plugins\CommunityShaders.dll`（新，13:22）、`Shaders\GPUParticles\{GPUParticles.hlsli,
> RenderPS.hlsl, RenderVS.hlsl, SimulateCS.hlsl}`、`Shaders\Features\GPUParticles.ini`。
> 所以**不需要**再从源码树手工恢复 shader —— 只需把 `build\ALL\aio\` 的内容整体拷进游戏 Data。

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 把 `build\ALL\aio\` 内容整体拷进游戏 `Data`（或按 MO2 的方式挂载该目录） | ✅ 就位（新 DLL + shader + INI 一起） |
| 2 | 进游戏（`Enabled = true`） | ✅ **55-56 fps**，且粒子仍正常显示 |
| 3 | 查 `SKSE\CommunityShaders.log` | ✅ 零 `Failed to compile shader` |
| 4 | GUI 开 / 关 `Enabled` | ✅ 用户已实测开/关对照，均正常 |
| 5 | 记录实测 fps | ✅ 补进 §17.5 与 **§19.11** |

> 若需要重新出包（含 shader 打包与 zip），走 `tools\cs-build-aio.bat`。

### 19.11 实机验证结果（2026-09-30）

**结论：根因修复已在实机闭环 —— 掉落的帧率完全恢复，且不再有每帧 shader 编译刷屏。**

**（1）帧率**

| 场景 | fps | 相对基线 |
|---|---|---|
| 基线（未挂本 feature 的参考值） | 56-57 | —— |
| 修复前（`Enabled = true`） | 13-14 | **-43 fps（约 -75%）** |
| 修复后（`Enabled = true`） | **55-56** | **-1~2 fps（正常损耗）** |

> 剩余 ~1-2 fps 来自「4096 粒子逐帧模拟 + 绘制」本身，属正常渲染开销，不是 bug。

**（2）日志证据**（`SKSE\CommunityShaders.log`，全 592 行）

| 检查项 | 命令 | 结果 |
|---|---|---|
| `Failed to compile shader` 计数 | `findstr /c:"Failed to compile shader" <log> \| find /c /v ""` | **`0`** |
| 任意 `Failed to compile*` | `findstr /i /c:"Failed to compile" <log>` | **0 条** |
| GPUParticles 相关日志 | `findstr /i /c:"GPU Particles" <log>` | **仅 4 条，全部良性** |

GPUParticles 的全部日志（无一条错误）：

```
153: Loading GPU Particles settings
357: Validating GPU Particles
590: [GPU Particles] Emitter 'fire_pillar' (4096 particles) loaded from 'default.ini'
591: [GPU Particles] Loaded 1 emitter(s) from 'Data\SKSE\Plugins\GPUParticles\Emitters'
```

对照 **§19.3**：修复前是**每帧 × 多条**的 `Failed to compile shader` 刷屏；现在整局日志为 **0**。
这是「`Reset()` 空实现 + `Draw()` 惰性补编译」在**真实运行时**（而非仅靠代码审查）生效的直接证据。

**（3）附带观测：`FollowPlayer` 关闭后的观感变化（用户同步，判定为「非 bug」）**

用户在本次测试中同步了三点视觉差异（关闭「跟随玩家」后）：

| # | 变化 | 维度 |
|---|---|---|
| 1 | 粒子由「光球」变为「火花」 | 外观 |
| 2 | 分布由「右下角」变为「铺满全屏」 | 位置 / 覆盖范围 |
| 3 | 单个粒子尺度明显变大 | 尺寸 |

**判定：与本次修复无关，暂不处理。** 理由：

- 本次仅改动 `GPUParticles.cpp` 的三处（`Reset()` / `ClearShaderCache()` / `Draw()` 惰性补编译），
  **未触碰** emitter 参数、发射逻辑、粒子尺寸计算或 `FollowPlayer` 分支（对照 §19.9 的改动清单）；
- 「跟随玩家」关闭后，发射源回到 `default.ini` 的**固定世界坐标**，相机与粒子团的相对距离 / 角度改变，
  在透视投影下自然表现为「更大、更分散、更易布满屏幕」—— 属正常几何 / 投影结果；
- 用户明确定性：**不是问题，至少目前不算**。

> 若之后要主动调整观感，建议从**内容侧**入手（`Data\SKSE\Plugins\GPUParticles\Emitters\default.ini`
> 的 emitter 坐标 / `FollowPlayer` / 尺寸曲线 / 贴图），而不是改绘制代码；届时按 §17.6 记录纪律补记录。

## 20. 任务：视锥剔除（§5.8）+ `DrawInstancedIndirect` —— 已实现（2026-09-30）

> 本条落地的是 **§5.8** 的 Culling CS，并顺带解掉 **§17.5 的第 3、4 条**（死槽不进 VS / 视锥剔除）。
> 设计方案不变，**实现细节以本节为准**；§17.5 那张优化清单在本节之后按 **§20.7** 生效。
> 与 §16 的关系：§16 只做「贴图 / 软粒子 / 四点曲线」，当时**明确不做**剔除（§16.1 的边界）；本节是那一块的第一刀。

### 20.1 目标与边界

| 项 | 内容 |
|---|---|
| **做** | ① 死槽（未模拟 / 已过期）不进 VS；② 视锥外粒子不进 VS；③ instance count **由 GPU 自己发布**（`DrawInstancedIndirect`），CPU 全程不读回、不知道有多少粒子存活 |
| **不做**（明确边界） | 多 emitter 的 per-emitter slot 区间；排序；Hi-Z / occlusion culling；把可见数量 readback 给 CPU（本设计刻意不需要） |
| **开关** | `Settings::FrustumCulling`（默认 `true`），GUI 首页可关 ⇒ 关掉即回到 §16 的「全量 `DrawInstanced`」，这就是实机 A/B 的对照手段 |

### 20.2 改动清单

| 文件 | 改动 |
|---|---|
| `features/GPUParticles/Shaders/GPUParticles/CullCS.hlsl` | **新增**（4,042 B）。`[numthreads(64,1,1)]`、一线程一槽位；先丢死槽，再做 Gribb-Hartmann 六平面点积（含 billboard 半径），存活者 `InterlockedAdd` 原子追加进可见列表，同一步发布 instance count |
| 同上 `RenderVS.hlsl` | 新增 `GPUPARTICLES_VISIBLE_LIST` 条件分支：`slotIndex = GPUParticles_VisibleList[instanceID]`（替代直接索引粒子缓冲）；并加 `t1` SRV（3,282 B） |
| `src/Features/GPUParticles.h` | `kDrawArgsCount = 4` / `kInstanceCountIndex = 1`；`Settings::FrustumCulling = true`；`CreateCullingResources()`；新成员 `visibleListBuffer` / `indirectArgsBuffer` / `renderVSCulled` / `cullCS` |
| `src/Features/GPUParticles.cpp` | JSON 键 `FrustumCulling`；`CreateCullingResources()`；`CreateShaders()` 多编一份 VS 变体 + 编译 `CullCS.hlsl`（失败降级）；`DrawSettings()` 开关 + tooltip；`Draw()` 新增 **Pass 1.5**；绘制侧二选一（间接 / 全量） |
| `features/GPUParticles/Shaders/Features/GPUParticles.ini` | 版本 `1-0-0` → **`1-1-0`**（shader 集合变了，用户与打包都能一眼看出内容不同） |
| `tools/cs-check-shaders.bat` | 编译门禁从 3 项加到 **5 项**：新增 culled VS 变体 + `CullCS.hlsl` |

> 打包脚本**无需改动**：`cs-build-gpuparticles-addon.bat` 是 `robocopy /E` 整目录、
> CMake 侧是 `*.hlsl` 通配，新增文件自动进包（本轮已实测，见 §20.6）。

### 20.3 四个关键实现细节（每一条都是踩点，不是随手写的）

**① 「窗口化 UAV」—— 只让 instance count 落在 UAV 里**

`DrawInstancedIndirect` 的参数块是 4 个 uint，顺序固定为
`VertexCountPerInstance / InstanceCount / StartVertexLocation / StartInstanceLocation`（对应头文件里的 `kDrawArgsCount` / `kInstanceCountIndex`）：

- 缓冲：`ByteWidth = 16`、`Usage = DEFAULT`、`BindFlags = UNORDERED_ACCESS`、
  `MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS`；
  **两个 flag 缺一不可**：前者让 `DrawInstancedIndirect` 能读该缓冲，后者让 shader 能用
  `RWByteAddressBuffer` 写它（`ALLOW_RAW_VIEWS` 不隐含 `DRAWINDIRECT_ARGS`，反之亦然）；
- 初始数据 `{ 4, 0, 0, 0 }`：顶点数恒为 4（三角形带 quad），**只有**第 2 个 uint 每帧变；
- UAV 描述**只覆盖第 2 个 uint**：`D3D11_UAV_DIMENSION_BUFFER` +
  `Buffer.FirstElement = kInstanceCountIndex(1)` + `Buffer.NumElements = 1` + `Flags = D3D11_BUFFER_UAV_FLAG_RAW`；
  ⇒ 于是 `CullCS.hlsl` 里**地址 0 = instance count**；
  ⇒ `ClearUnorderedAccessViewUint(uav, {0,0,0,0})` 只把计数清 0，**不会碰顶点数**
  （若 UAV 覆盖整块、清整块，顶点数会被清成 0 ⇒ 画面直接全黑）。

> 这个写法抄的是 CS 自己的 `GrassBucketStore.cpp`（间接参数 + raw UAV + 清计数 + `DrawInstancedIndirect`）。

**② `RenderVS.hlsl` 编两遍，而不是写两份文件**

`CreateShaders()` 用同一份源码编译两次：`{}`（全量路径）与 `{ {"GPUPARTICLES_VISIBLE_LIST","1"} }`（紧凑列表路径）。
唯一差别是 `SV_InstanceID` 的去向：全量路径直接索引粒子缓冲，剔除路径先查可见列表再索引。
**这么做的理由**：billboard 的数学（`GPUParticles_SampleCurve4` 取尺寸、`FrameBuffer::CameraViewProj` 投影、UV 翻转）
只存在一份，两条路径不可能算出不同观感 —— 这正是下面「开/关观感应一致」这条验收标准的实现保障。

**③ `b12` 必须在 CS 里显式绑定**

`CullCS.hlsl` 用 `FrameBuffer::CameraViewProj` 提平面，而该常量块位于 **`register(b12)`**。
`Deferred::DeferredPasses()` 只为它自己的 compute 阶段绑过 b12，**不保证**我们这会儿还能拿到，
所以 Pass 1.5 里显式 `CSSetConstantBuffers(12, 1, { *globals::game::perFrame })`；
同一个指针在 VS 侧也是这么绑的（§15 的老写法），与 `Deferred.cpp:308` / `GrassCollision.cpp:373` 的既有用法一致。

**④ 平面必须归一化 + 半径必须与 VS 同源（否则会「剔除掉本该看到的粒子」）**

- 共享矩阵是**行主序**、shader 里**左乘**（`FrameBuffer::GetShadowDepth` 同样处理），所以六个裁剪面是**行的和差**：
  `left = row3 + row0`、`right = row3 - row0`、`bottom = row3 + row1`、`top = row3 - row1`、`near = row2`、`far = row3 - row2`；
- 这些行组合**不是单位长**，必须 `planes[p] /= length(planes[p].xyz)` 之后再比较 ——
  否则拿「未归一化的平面值」去比「世界单位半径」会**误剔**；
- 半径与 `RenderVS.hlsl` 完全同源：
  `t = saturate(life / max(maxLife, 1e-5))`、`radius = GPUParticles_SampleCurve4(emitter.sizeKeys, t).x * particle.size * 0.5`；
- 判定是**保守版**「billboard 与视锥相交」：`for(p in 6) if (dot(planes[p], position) < -radius) return;`
  ⇒ 只要粒子中心离任一平面不超过一个半径就保留 ⇒ 不会出现「粒子刚进屏幕边缘就被切掉」的硬边。

### 20.4 四级降级（任一环缺失都不致命）

| 情况 | 行为 |
|---|---|
| 用户关掉 `FrustumCulling` | `Draw()` 走全量路径：`VSSetShader(renderVS)` + `DrawInstanced(4, activeParticles, 0, 0)` —— **A/B 对照开关** |
| `cullCS` 或 `renderVSCulled` 编译失败 | `Draw()` 走全量路径 + `logger::warn("[GPU Particles] Culling shaders failed to compile, drawing every slot instead")` ⇒ **只损失剔除，不损失画面** |
| 可见列表 / 间接参数缓冲未建（设备初始化未跑完／重建中） | 同上（`cullParticles` 为 false） |
| `renderVS` / `renderPS` / `simulateCS` 任一失败 | 维持原行为：`logger::error(...)` + 整个 feature 不画（与 §19 一致，不动） |

> 也就是说：**剔除是「锦上添花」路径**，任何一环出问题都只是退回到 §16 的画法，不会黑屏、不会崩。

### 20.5 验证记录（2026-09-30，命令 + 结果）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 着色器编译门禁（**5 项**） | `tools\cs-check-shaders.bat` | `_shader-check.log`：`RUN=2026/09/30 20:51:01`，`RENDER_VS_EXIT=0` / **`RENDER_VS_CULLED_EXIT=0`** / `RENDER_PS_EXIT=0` / `SIMULATE_CS_EXIT=0` / **`CULL_CS_EXIT=0`** ⇒ **5/5 通过**。旁证：日志里 5 条 `compilation object save succeeded`，且 `%TEMP%\gp_check_{vs,vs_culled,ps,cs,cull_cs}.bin` **5 个文件时间戳全部 20:51**（fxc 只在编译成功时才写出 .bin） |
| C++ 增量构建 | `tools\cs-build-task.bat` | 控制台输出：`TASK_BUILD_EXIT=0`，**零诊断**（零 warning / 零 error）；`build\ALL\Release\CommunityShaders.dll` = 21,329,408 B @ 20:36 |
| 完整 AIO（含 shader 拷贝） | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；日志含 `Generating prepare_aio.stamp` + `Copying changed shaders into AIO/Shaders` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `%TEMP%\cs-build-gpuparticles-addon.log` 的 `===TREE===` 列出 **8 个路径**，含 `Shaders\GPUParticles\CullCS.hlsl`；旁证见 §20.6 的 `dir` |

> ⚠️ **不要相信脚本的返回值**：`cs-check-shaders.bat`、`cs-build-gpuparticles-addon.bat` 都以 `exit /b 0` 结尾
> （恒为 0），`cs-build-aio.bat` 的 `AIO_BUILD_EXIT` 则是**单独一行**取 `%ERRORLEVEL%`（这一处可信）。
> ⇒ 判定标准永远是**日志内容 + 产物时间戳 / 大小**（同 §16.9 的纪律），不是「返回值 0」也不是「打印了 DONE」。

> ⚠️ 仍按 §16.9 的坑操作：**两个脚本分开跑**（不要把 `cs-build-aio.bat` 与
> `cs-build-gpuparticles-addon.bat` 串成一条 `&&`，第二条会「假装跑过」）。
> 本轮还多确认了一条：**`cs-build-task.bat` 只编 DLL，不会把新 shader 拷进 AIO 树** ——
> 第一次 `dir` 时 `build\ALL\aio\Shaders\GPUParticles\` 里**没有** `CullCS.hlsl`，
> 跑完 `cs-build-aio.bat`（生成 `copy_shaders.stamp` 那一侧的拷贝动作）之后才出现。
> ⇒ **新增 shader 文件后，AIO/增量包必须重跑一次 AIO 脚本。**

### 20.6 产物核对（`dir` 实测，2026-09-30）

| 产物 | 大小 / 时间 | 说明 |
|---|---|---|
| `build\ALL\Release\CommunityShaders.dll` | 21,329,408 / 20:36 | `build\ALL\aio\SKSE\Plugins\` 那份**同大小、同时间** ⇒ 构建后拷贝到位 |
| `build\ALL\aio\Shaders\GPUParticles\CullCS.hlsl` | 4,042 / 20:44 | **新增文件已进 AIO 树**（跑 AIO 前该文件不存在） |
| `build\ALL\aio\Shaders\GPUParticles\RenderVS.hlsl` | 3,282 / 20:44 | 已含 `GPUPARTICLES_VISIBLE_LIST` 分支（旧版 2,470 B） |
| `build\ALL\aio\Shaders\GPUParticles\{GPUParticles.hlsli, RenderPS.hlsl, SimulateCS.hlsl}` | 4,791 / 2,172 / 2,640 | 本轮未改这三个文件，时间戳保持旧值属**正常**（`copy_if_different` 保留源时间戳） |
| `build\ALL\gpuparticles-addon\`（整树） | **8 文件**，合计 21,349,124 B | 5 × shader + `Shaders\Features\GPUParticles.ini` + `SKSE\Plugins\CommunityShaders.dll` + `Emitters\default.ini` |

源码侧时间戳对照（用于判断「DLL 是否已含本轮改动」）：
`CullCS.hlsl` 4,042 / 20:29、`RenderVS.hlsl` 3,282 / 20:30、`GPUParticles.h` 11,849 / 20:30、`GPUParticles.cpp` 31,535 / 20:32
⇒ 全部**早于** DLL 的 20:36 ⇒ 打出来的 DLL 已包含本轮全部改动。

### 20.7 与 §17 / §17.5 的关系（本节生效后的状态）

| §17 处 | 原条目 | 现在的状态 |
|---|---|---|
| §17.5 优化 3 | 死槽不进 VS | ✅ **本轮落地**：`CullCS.hlsl` 的 `maxLife <= 0 \|\| life >= maxLife` 判定（不再依赖「退化成零尺寸 quad」） |
| §17.5 优化 4 | 视锥剔除 + `DrawInstancedIndirect` | ✅ **本轮落地**（实现层面）；**实机收益仍待测** |
| §17.3 假设 3 | 「无剔除 + 死槽仍进 VS」 | ⏸ 仍标待证：**归因**要等实机「开 / 关 `Frustum Culling`」的 A/B 数据（实现了 ≠ 已证明它是掉帧主因） |
| §17.3 假设 1 / 2 | overdraw / 恒定满额粒子数 | ⏸ 不变（剔除**顺带**缓解第 1 条，但未验证） |
| §17.5 优化 2 | `default.ini` 的 `MaxParticles` 从 4096 下调 | 🟡 仍未做；有了剔除之后优先级降低，但仍是**零风险**的内容侧一行改动 |
| §17.5 优化 5 | 近处淡出 | ✅ 已由 §16.3 的 `SoftenNearFade` 落地（与本轮无关） |
| §17.5 优化 6 | 状态备份瘦身 | ❌ 已由 §19.5 判定不需要 |
| §17.5 优化 7 | Tracy 标记 | ✅ 且本轮**新增** `GPUParticles::Cull` pass 标记 ⇒ overlay 里能直接看到剔除这一段的耗时 |

### 20.8 实机验证步骤（交给用户执行，逐条回报即可）

| # | 步骤 | 期望结果 |
|---|---|---|
| 0 | 部署：把 `build\ALL\gpuparticles-addon\`（**8 文件**）覆盖进装有基础 CS 的 MO2 mod；或整树用 `build\ALL\aio\` | 日志出现 `GPUParticles.ini 1-1-0 successfully loaded`（**版本号已从 1-0-0 变化**） |
| 1 | 进游戏（跟玩家的 emitter 开着） | 粒子照旧可见；日志**零** `Failed to compile shader`，且**零** `Culling shaders failed to compile` |
| 2 | GUI：`Frustum Culling` **开 → 关** 来回切 | 开 / 关两态画面**应当一致**（剔除只减少「不可见 / 死槽」的 VS 调用，不该改变可见粒子的外观） |
| 3 | 观感硬标准 | 开态**不得**出现「粒子在屏幕边缘被切掉 / 突然少一半」—— 若出现 ⇒ 回 §20.3 ④（平面归一化 / 半径同源）排查 |
| 4 | 把相机**背对**粒子柱（粒子在身后） | 屏幕上没有粒子；fps 与「正面看」相比更好或持平（被剔掉的实例不进 VS） |
| 5 | fps 对照（沿用 §17.4 的同一场景 / 同一观察方式） | 记录 **开 / 关** 两个数值，回填 **§20.10**，并同步进 §17.5 |
| 6 | 回归：`Enabled` 关掉 | 与加剔除之前一致（不画、无报错） |

### 20.9 风险与注意点（下次改这段代码先看这里）

1. **顶点数不能被清**：间接参数块的 UAV 必须保持「**只窗口到 `InstanceCount`**」。
   若有人图省事把 UAV 改成覆盖整块、再 `ClearUnorderedAccessViewUint`，顶点数会被清成 0 ⇒ **整屏无粒子且不报错**（最难查的一类）。
2. **可见列表刻意不清零**：`CullCS` 每帧只覆盖自己写过的前 `count` 项，绘制也**只读** `instance count` 那么多项 ⇒ 无需清缓冲。
   若将来引入「按 emitter 分段」或「把列表读回 CPU」，这条前提就变了，必须重新评估。
3. **b12 只管绑、不解绑**：Pass 1.5 结束后显式解绑了 CS 的 `u0/u1`、`t0`、`b0`
   （`D3D11ScopedPostFxBackup` **不覆盖 compute 阶段**的绑定），但 `b12` 是引擎自己的 per-frame CB，
   与 `Deferred.cpp:308` 一样留在原位；若日后出现别的 compute feature 异常，先查这里。
4. **`FrustumCulling` 存在 feature 设置 JSON 里**（`NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT` 字段列表的第 2 项），
   与 emitter 的 INI **无关** —— 不要在 `default.ini` 里找它。
5. **`activeParticles` 仍是「第一个 emitter」的槽位数**（多 emitter 未做，见 §20.1）：
   本轮的剔除只作用于这一段连续槽位；将来做 per-emitter 区间时，CullCS 里的 `emitter.maxParticles`
   与可见列表的原子追加都要跟着改成「按 emitter 分组」。
6. **可见列表缓冲必须手填 descriptor，不能用 `StructuredBufferDesc<T>`**：
   `Buffer.h:123` 的 `cpu_access` 重载会产出「有 SRV、无 `D3D11_BIND_UNORDERED_ACCESS`」的 buffer，
   随后的 `CreateUAV()` 必然 `E_INVALIDARG` 并被 `DX::ThrowIfFailed` 抛成 C++ 异常 ⇒ **启动即 CTD**。
   完整复盘见 §20.11 —— 这一条已经真实发生过一次。

### 20.10 实机结果（待填）

| 场景 | `Frustum Culling` 关 | 开 | 结论 |
|---|---|---|---|
| 正面看粒子柱（同 §17.4 的场景） | —— | —— | 待测 |
| 背对粒子柱 | —— | —— | 待测 |

### 20.11 启动崩溃复盘（2026-09-30，本节第一版打进游戏后 CTD）

**现象**：`GPUParticles-AIO` 与 `GPUParticles-Addon+cs` 两个包**都进不了游戏**。
`CommunityShaders.log` 停在 HDR 渲染目标重建那一段，**没有** `Validating GPU Particles`、
更没有 `[GPU Particles] Loaded 1 emitter(s)` ⇒ 崩在 `SetupResources()` 阶段，
既不是 emitter 加载、也不是绘制阶段的问题。

**根因**：`visibleListBuffer` 的 descriptor 当时写成了

```cpp
D3D11_BUFFER_DESC visibleDesc = StructuredBufferDesc<uint32_t>(kMaxParticles, true);
```

`kMaxParticles` 是 `uint32_t`，两个同名重载里**精确匹配**的是 `Buffer.h:123` 那个
（`StructuredBufferDesc(UINT a_count, bool cpu_access)`）。而它：

- `cpu_access = true` ⇒ `Usage = D3D11_USAGE_DYNAMIC`、`BindFlags = D3D11_BIND_SHADER_RESOURCE`；
  只有 `if (!cpu_access)` 成立时才补 `D3D11_BIND_UNORDERED_ACCESS`；
- ⇒ 这个 buffer **没有 UAV bind flag**，随后 `CreateUAV()` 必然返回 `E_INVALIDARG`；
- `Buffer.h` 的 `CreateUAV()` 用 `DX::ThrowIfFailed` ⇒ **抛 C++ 异常**；
- 异常从 `GPUParticles::SetupResources()` 一路冒到 `State::Setup()`，无人 catch ⇒ **启动即 CTD**。

两个包内是同一份 DLL，所以症状完全一致。

> 这个重载的**两条路都是坏的**：`cpu_access = true` 丢 UAV flag；
> 传 `cpu_access = false` 虽然加上了 UAV，却把 `CPUAccessFlags = D3D11_CPU_ACCESS_WRITE`
> 无条件写在 `Usage = D3D11_USAGE_DEFAULT` 上（**非法组合**）⇒ 连 buffer 都创建不出来。
> 这正是 §10.2 那条「不要用 `Buffer.h` 的 `StructuredBufferDesc`」警告的实例化。

**修复**：手填 descriptor，与同文件 `CreateParticleBuffer()` 同形（`GPUParticles.cpp` 的
`CreateCullingResources()` 内）：

```cpp
D3D11_BUFFER_DESC visibleDesc{};
visibleDesc.Usage = D3D11_USAGE_DEFAULT;
visibleDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
visibleDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
visibleDesc.StructureByteStride = sizeof(uint32_t);
visibleDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kMaxParticles);
```

间接参数 buffer（`argsDesc`）本来就是**手填**的、与
`GrassOptimizations/GrassBucketStore.cpp:779-796` 同款（`DEFAULT` + `UNORDERED_ACCESS` +
`DRAWINDIRECT_ARGS | BUFFER_ALLOW_RAW_VIEWS`，UAV 用 `R32_TYPELESS` + `FLAG_RAW` 窗口到
`kInstanceCountIndex`），无需改动；`CreateSRV` / `CreateUAV` 的两段 view desc 也保持不变。

**重跑验证（2026-09-30 21:36 ~ 22:00，全部通过）**：

| 步骤 | 命令 | 结果 |
|---|---|---|
| shader 语法 | `tools\cs-check-shaders.bat` | 5/5 `EXIT=0`（含新增的 culled VS 变体与 `CullCS`） |
| 任务增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，`GPUParticles.cpp` 已重编、DLL 已拷回 AIO 树 |
| AIO 树刷新 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`，`prepare_aio.stamp` 已生成 |
| 增量包重出 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`，8 文件（含 `CullCS.hlsl`） |

产物一致性：`build\ALL\Release` / `build\ALL\aio` / `build\ALL\gpuparticles-addon` 三处的
`CommunityShaders.dll` **同为 21:37:24 / 21,329,408 B**；两个 `GPUParticles.ini` 均为 `1-1-0`。

**脚本踩坑（补 §20.5，这次新增两条）**：

1. `tools\cs-build-aio.bat` 与 `cs-build-task.bat` 内部会 `cd /d` 到 `CommunityShaders`，
   串联下一个脚本时**必须给绝对路径**，否则相对路径在切目录后失效（这次就踩到：
   `cs-build-gpuparticles-addon.bat` 报了「不是内部或外部命令」，增量包仍是上一轮的旧产物）。
2. **不要用外层 `> 日志 2>&1` 重定向这两个脚本**：脚本自己会写同名日志文件，
   外层占用会让脚本内部的 `echo ... > "%LOG%"` 报「另一个程序正在使用此文件」，
   看起来像构建失败，实际只是重定向冲突。（2026-10-02 更新：`cs-build-task.bat` 已改成只打控制台、不再写日志文件，此条现在只对仍写日志的 `cs-build-aio.bat` / `cs-build-gpuparticles-addon.bat` 成立。）

### 20.12 第二次崩溃复盘（args 缓冲 E_INVALIDARG，2026-09-30）

**现象**：修掉 §20.11 后仍崩；加 try/catch 后日志打出 `Culling resources failed (Failure with HRESULT of 80070057)`，且在 `visible list ready` 之后、`args ready` 之前失败。

**根因**：`indirectArgsBuffer` 用了 `DRAWINDIRECT_ARGS | BUFFER_ALLOW_RAW_VIEWS` 并建了 `FLAG_RAW` 裸 UAV。`DRAWINDIRECT_ARGS` 不能与裸/结构化视图标志混用，该组合在驱动上返回 `E_INVALIDARG`。CS 自家 `GrassBucketStore.cpp:781` 用同一组合，但它用 `if (FAILED(...))` 静默降级，从没暴露。

> `DrawInstancedIndirect` 的参数缓冲 `MiscFlags` 只能写 `DRAWINDIRECT_ARGS`，不能在上面建 raw/structured UAV。

**修复（标准套路）**：GPU 写计数改走可见列表的 hidden counter —— `visibleListBuffer` UAV 加 `D3D11_BUFFER_UAV_FLAG_COUNTER`；`CullCS.hlsl` 删 `RWByteAddressBuffer GPUParticles_DrawArgs`，改用 `uint idx = GPUParticles_VisibleList.IncrementCounter()`；`Draw()` 每帧 `ClearUnorderedAccessViewUint(visibleListUAV, 0)` 归零 counter，`Dispatch` 后 `CopyStructureCount(argsBuffer, 4, visibleListUAV)` 把计数拷进 instance count 槽；`indirectArgsBuffer` 只留 `DRAWINDIRECT_ARGS`、不再建 UAV。

> 途中验证：`RWBuffer<uint>`（类型化 UAV）没有 `InterlockedAdd`（fxc X3088），原子自增只在 `RWByteAddressBuffer`/`RWStructuredBuffer` 上 —— 所以必须用 `IncrementCounter`（结构化）。

**验证（22:55）**：task/aio/增量包全绿；`CullCS.hlsl` fxc `EXIT=0`；DLL `22:55:00 / 21,331,456 B`。实机待回报。

**遗留**：诊断用四条 `logger::info` 与 `CreateCullingResources` 外层 try/catch 还在；try/catch 保留（剔除失败应降级不崩），四条 info 待实机确认后删。

### 20.13 第三次修正：真正的根因与最终修复（2026-09-30 深夜）

**纠正 §20.12**：§20.12 的「CopyStructureCount + IncrementCounter」方案**被推翻**——实机跑出「全屏粒子不可见 + 偶尔一个占满屏幕的巨大粒子」，那套 hidden counter 方案在本机不可靠（`ClearUnorderedAccessViewUint` 对 counter 的复位行为 MSDN 无记载）。

**真正根因**：`DRAWINDIRECT_ARGS` 不能与 `BUFFER_ALLOW_RAW_VIEWS` 组合，但**可以和 `BUFFER_STRUCTURED` 组合**。最初崩溃就是因为 args 缓冲用了 `DRAWINDIRECT_ARGS | ALLOW_RAW_VIEWS` + 裸 UAV → `E_INVALIDARG`。

**最终修复（最小改动：裸 → 结构化）**：
- `argsDesc.MiscFlags = DRAWINDIRECT_ARGS | BUFFER_STRUCTURED`，`StructureByteStride = 4`；
- args UAV 用结构化视图（`UNKNOWN`），窗口到 `FirstElement = kInstanceCountIndex`；
- `CullCS.hlsl`：`RWStructuredBuffer<uint> GPUParticles_DrawArgs : register(u0)`，原子自增用内建函数形式 `InterlockedAdd(GPUParticles_DrawArgs[0], 1u, visibleIndex)`；
- 每帧 `ClearUnorderedAccessViewUint(argsUAV, 0)` 只清窗口内的 instance count（顶点数不动）。

**踩坑补充**：`RWBuffer<uint>` 无 `InterlockedAdd`；`RWStructuredBuffer` 无 `.InterlockedAdd()` **方法**（fxc X3088），要用 `InterlockedAdd(buf[i], …)` 内建函数；原子自增只在 `RWByteAddressBuffer`/`RWStructuredBuffer` 上。

**验证（23:35）**：fxc `EXIT=0`；task/aio/增量包全绿；DLL `23:35:35 / 21,331,968 B`。实机待回报。

### 20.14 第四次修正：DRAWINDIRECT_ARGS 不能配任何视图标志（2026-10-01 00:05）

**纠正 §20.13**：`BUFFER_STRUCTURED` 组合也报 `E_INVALIDARG`。结论：`DRAWINDIRECT_ARGS` **既不能配 `ALLOW_RAW_VIEWS` 也不能配 `BUFFER_STRUCTURED`**，args 缓冲只能写 `DRAWINDIRECT_ARGS` 一个标志、不能带任何 UAV。

**最终修复**：计数放到**独立的普通结构化缓冲**（1 个 uint），再 `CopySubresourceRegion` 拷进 args 缓冲的 instance count 槽：
- 新增 `countBuffer`：`STRUCTURED`、`StructureByteStride=4`、`ByteWidth=4`、`BIND_UNORDERED_ACCESS`，建 1 元素结构化 UAV；
- `CullCS.hlsl`：`RWStructuredBuffer<uint> GPUParticles_Counter : register(u0)`，`InterlockedAdd(GPUParticles_Counter[0], 1u, visibleIndex)`；可见列表回到 `u1`；
- `Draw()`：`ClearUnorderedAccessViewUint(countBuffer->uav, 0)` 每帧归零 → bind `{count, visibleList}` → dispatch → `CopySubresourceRegion(argsBuffer, 0, 4, 0,0, countBuffer, 0, &box)`（`box.right=4`）把计数拷进 instance count 槽（顶点数 4 不动）。

**彻底避开**：hidden counter（`ClearUnorderedAccessViewUint` 复位行为文档无记载）和 `DRAWINDIRECT_ARGS` 的组合坑。

**验证（00:05）**：fxc `EXIT=0`；task/aio/增量包全绿；DLL `00:05:13 / 21,332,480 B`。实机待回报。

---

## 21. 任务：把粒子硬上限做成可配置（`ParticleCapacity`，2026-10-01）

> 背景：§5 决策表把「缓冲容量」定成**编译期常量** `kMaxParticles = 16384`（1 MiB），理由是
> `SetupResources()` 早于 `DataLoaded()` 运行，那时 emitter 还没载入，缓冲大小无法依据内容决定。
> 本节把该常量换成**用户可编辑、运行时可生效**的 `Settings::ParticleCapacity`，目的是给 §20 的
> 剔除路径留出足够的压力测试空间 —— 16384 槽位太小，开不开剔除都看不出差别，这也是 §20.10 一直
> 没能给出定论的原因之一。

### 21.1 目标与边界

| 项 | 内容 |
|---|---|
| **做** | 硬上限从常量改为设置项（GUI 滑块 + 设置文件 `ParticleCapacity`）；值域钳制；运行时「Apply Capacity」重建缓冲并重载 emitter |
| **不做** | 按 emitter 分别分配（仍是所有 emitter 共用一个槽位池）；不重建的原地 resize；把容量写进 HLSL —— 着色器只认 CB 里的 `emitter.maxParticles`，**无需重编**（已核对 `CullCS.hlsl` 第 38 行） |

### 21.2 改动清单

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `#include <algorithm>`；`kMaxParticles = 16384` → `kDefaultParticleCapacity = 1048576` / `kMinParticleCapacity = 1024` / `kMaxParticleCapacity = 4194304`；`Settings` 增 `uint32_t ParticleCapacity`；增 `GetParticleCapacity()`（`std::clamp`） |
| `src/Features/GPUParticles.cpp` | NLOHMANN 宏加 `ParticleCapacity`（持久化）；`kMaxParticles` 的 4 处使用改为 `GetParticleCapacity()`（INI 钳制 / 粒子缓冲 / 可见列表 / dispatch 活跃上限）；`DrawSettings()` 增 `SliderInt` + 「Apply Capacity」按钮 |

默认值 1048576 槽位 × 64 B = **64 MiB**；上限 4194304 × 64 B = **256 MiB**。

### 21.3 三个关键点

1. **所有消费者都走 `GetParticleCapacity()`**：设置文件人工可编辑、能写任意整数，所以在唯一入口做
   `std::clamp`，避免越界尺寸进 D3D。
2. **容量只在「创建缓冲」时读取**：`CreateParticleBuffer()` / `CreateCullingResources()` 各读一次并
   缓存进局部变量，保证缓冲与其 SRV/UAV 尺寸一致，不会中途变化。
3. **「Apply Capacity」= 重建 + 重载**：按钮里 `CreateParticleBuffer()` → `CreateCullingResources()`
   （try/catch 降级）→ `LoadEmitters()`；后者让 `LoadEmitterIni()` 用新容量重新钳制每个 INI 的
   `MaxParticles`，所以改完滑块不必重启。

### 21.4 验证记录（2026-10-01，命令 + 产物）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量门禁 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`；`Deferred.cpp` / `GPUParticles.cpp` / `Globals.cpp` / `Feature.cpp` 四个 TU 重编，**零错误零警告** |
| AIO 打包 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`Generating prepare_aio.stamp` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` **7 文件** |
| 产物 | `dir` 三处 DLL | `21,330,944 B / 2026-10-01 01:07`，三处**完全一致**（`build\ALL\Release`、`aio\SKSE\Plugins`、`gpuparticles-addon\SKSE\Plugins`） |

### 21.5 实机验证步骤（交给用户执行）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 打开 GPU Particles 设置，把 `Particle Capacity` 拉大到 ~1000000，点「Apply Capacity」 | 不崩；日志出现 emitter 重载；INI 的 `MaxParticles` 按新容量重新钳制 |
| 2 | 在提高后的容量下对比 `Frustum Culling` 开 / 关 | 此时应有**可见的**帧率差异（16384 槽位时差异过小） |
| 3 | 退出游戏后检查设置文件 | `ParticleCapacity` 被正确持久化 |

### 21.6 遗留

- 诊断用的 4 条 `logger::info`（含 `Culling: visible list ready`）仍在，**待实机确认后再删**（与 §20.12 的遗留同批处理）；`CreateCullingResources` 外层 try/catch **保留**（剔除失败应降级不崩）。
- §5 决策表中「编译期常量 `kMaxParticles = 16384`」已加删除线并前向引用到本节。
- ⚠️ 本节的「Apply Capacity」按钮**已被 §22 删除**：容量改为「编辑落定后由 `Draw()` 自动重建」，
  所以 §21.3 ③ 与 §21.5 步骤 1 的「点按钮」描述作废（现在只需松开滑块）。

---

## 22. 任务：修复 `FollowPlayer` 不可见 + 让 `ParticleCapacity` 真正运行时生效（2026-10-01）

### 22.1 Bug A：`FollowPlayer` 的发射源用错了坐标空间

| 项 | 内容 |
|---|---|
| 现象 | 开「Follow Player」粒子**完全不可见**；关掉后（`Position = 0,0,0`）反而可见；`Offset X/Y/Z` 拖动无任何变化 |
| 根因 | `BuildEmitterData()` 用 `player->GetPosition()`（= `TESObjectREFR::data.location`，**引用自身坐标**）当发射源；而 `RenderVS.hlsl` 用 `FrameBuffer::CameraView` 把 `particle.position` 提到裁剪空间 —— 该矩阵消费的是**渲染空间**，CS 其它 feature 一律传 `NiAVObject::world.translate`（`GrassBucketStore.cpp:399` 的 `shape->world.translate`、`LightLimitFix.cpp:849` 的 `geometry->world.translate`、`LightLimitFix.cpp:275/481` 的 `niLight->world.translate`）。两个空间相差数千单位，发射源落到视野外 ⇒ 一个粒子都进不了屏幕；`(0,0,0)` 恰好贴着相机原点，才显得「正常」 |
| 旁证 | `State.h:357` 注释明确写 `TES::GetWaterHeight in camera-relative Z`，确认 shader 侧世界空间是相机相对；`OFF` 用 `(0,0,0)` 可见而 `ON` 用「数千」不可见，正好是该空间的两种表现 |
| 修复 | `GPUParticles.cpp` 的 `BuildEmitterData()` 改用 `player->Get3D()->world.translate`（+ `FollowOffsetX/Y/Z`），补 `Get3D()` 空判断；另加一条**一次性** `logger::info`，把 `world.translate` 与 `data.location` 同时打印，实机一眼就能核对两个空间 |
| 未动 | Ini 的 `Position` 语义（`OFF` 分支）未改：它当前也按渲染空间解释，`(0,0,0)` 即相机处。若日后要「按绝对世界坐标摆 emitter」，需要额外减一次相机偏移，属独立改动 |

### 22.2 Bug B：`ParticleCapacity` 只有重启才生效（而且会越界）

| 项 | 内容 |
|---|---|
| 现象 | 改容量后「Apply Capacity」/「Reload Emitters」/设置面板 Apply 都不生效，只能重启；GUI 曾显示 `MaxParticles = 4194304` 却画面全无 |
| 根因 | ① 容量只在 `CreateParticleBuffer()` 里被消费，而它**只**由「Apply Capacity」按钮调用 —— 通用 Apply / Reload 都不重建缓冲；② `Draw()` 的活跃上限直接取 `GetParticleCapacity()`，与缓冲**真实**槽位数可以不一致（先 `Reload Emitters` 把 `MaxParticles` 钳到 4194304、缓冲却还是 1048576）⇒ dispatch 越界写 UAV，画面直接废掉 |
| 修复 1 | 新增 `bufferCapacity` 成员，`CreateParticleBuffer()` **成功后**记录真实槽位数 |
| 修复 2 | `Draw()` 每帧比对 `bufferCapacity != GetParticleCapacity()`，不一致就 `CreateParticleBuffer()`（try/catch）→ `CreateCullingResources()`（try/catch 降级）→ `LoadEmitters()`（按新容量重新钳制每个 INI 的 `MaxParticles`）。⇒ 改完**下一帧**生效，滑块 / 手改设置文件 / 重载设置三种来源全覆盖，无需重启 |
| 修复 3 | `activeParticles = min(emitter.maxParticles, bufferCapacity)`：按**缓冲真实尺寸**钳制，彻底杜绝越界 |
| 修复 4 | 滑块改为「编辑落定才提交」（`capacityEditValue` 暂存 + `IsItemDeactivatedAfterEdit` 提交）：拖动时不提交，避免每帧重建最多 256 MiB 缓冲把游戏卡死；`Draw()` 的重建条件也就只在落定时命中一次 |
| 修复 5 | 删除已冗余的「Apply Capacity」按钮（自动重建取代），tooltip 改为说明「编辑落定即重建」 |

### 22.3 验证记录（构建，2026-10-01 19:23）

| 步骤 | 命令 | 结果 |
|---|---|---|
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`GPUParticles.cpp` 重编；日志中 `: warning` / `: error` **零命中**；`Generating prepare_aio.stamp` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` **9 文件** |
| 产物 | `dir` 两处 DLL | `21,329,920 B / 2026-10-01 19:23`，`build\ALL\aio` 与增量包**完全一致** |

> ⚠️ 坑（本次踩到）：把两条 bat 用 `&` 串成一条命令时必须用**绝对路径**。`cs-build-aio.bat` 内部会
> `cd /d` 到 `CommunityShaders\`，此后相对路径 `tools\cs-build-*.bat` 找不到，脚本被静默跳过，
> 而 `&` 仍会继续执行后面的命令 —— 表现为「AIO 是新的、增量包还是旧的」。

### 22.4 实机验证步骤（交给用户执行）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 把 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖进 MO2 里的 mod | **shader 本次未改动**，只需覆盖 `SKSE\Plugins\CommunityShaders.dll` |
| 2 | 进游戏，保持「Follow Player」开启 | 粒子柱出现在**玩家身上**（此前完全不可见）；日志出现**一次** `FollowPlayer origin: world.translate=(...) data.location=(...)` |
| 3 | 拖动 `Offset X / Y / Z` | 粒子柱随偏移实时移动（此前毫无反应，因为粒子压根没画出来） |
| 4 | 把 `Particle Capacity` 拉大后**松开鼠标** | 无需重启；次日志出现 `Loaded N emitter(s)`（按新容量重钳每个 INI 的 `MaxParticles`） |
| 5 | 不做任何操作，直接改设置文件里的 `ParticleCapacity`，再触发一次设置重载 | 容量同样生效（`Draw()` 每帧比对 `bufferCapacity`） |
| 6 | 反证：关掉「Follow Player」，把 `Position` 改成一个明显偏移 | 粒子团按该偏移移动（`OFF` 分支语义未改，见 §22.1 的「未动」一行） |


---

## 23. 任务：`FollowPlayer` 的真正相机相对修复 + 粒子计数读数（2026-10-01 续）

### 23.1 Bug A 的真正根因：shader 世界空间是**相机相对**的（§22.1 的换算是空操作）

§22.1 把 `data.location` 换成 `world.translate` 后被实机日志证伪：两者**完全相同**
（`world.translate == data.location == (2020.98, 1993.17, 6976.34)`），所以那一步没有产生任何位移。
真正的变换在 `LightLimitFix.cpp:340`：

```cpp
auto worldPos = a_initialPosition - eyePosition;   // eyePosition = frameBufferCached.GetCameraPosAdjust()
```

即：`NiAVObject::world.translate` 是**绝对世界坐标**，而 shader 侧（`FrameBuffer::CameraView`，
`register(b12)`，见 `package/Shaders/Common/FrameBuffer.hlsli:9`）消费的是**相机相对世界坐标**。
CS 的每个 feature 都显式减掉眼睛位置（`LightLimitFix::SetLightPosition`、`GrassCollision.cpp:43`），
`RenderVS.hlsl:66`（`FrameBuffer::WorldToView(particle.position)`）也不例外。此前 `(0,0,0)`
之所以"看起来正常"，只是因为绝对原点恰好贴着相机——在相机相对空间里 `(0,0,0)` 就是相机位置。

| 项 | 落地 |
|---|---|
| 相机访问器 | `globals::game::frameBufferCached.GetCameraPosAdjust()`（`Globals.h:186`，`const float4&`）。与 `LightLimitFix.cpp:414` 同源；**不用** `shadowState::posAdjust`，因为第一人称下可能过期 |
| 换算 | `render = world − camera`，**统一**施加（`ON` / `OFF` 两条分支都减） |
| `ON` 分支 | `worldOrigin = player->Get3D()->world.translate + (FollowOffsetX/Y/Z)`，再减相机 |
| `OFF` 分支 | `worldOrigin = Ini[Shape]Position`（**绝对世界坐标**），再减相机 |
| 一次性日志 | 改为 `Origin: world=(...) camera=(...) render=(...) followPlayer=...`；§22.1 那条 `world.translate / data.location` 日志已删除 |

> ⚠️ **2026-10-02 更新（见 §25）**：`ON` 分支的**取点**已从 `player->Get3D()->world.translate`
> 改为 `player->GetPosition()`（`TESObjectREFR::data.location`）。换算方式（`render = world − camera`）
> 不变；只是 `Get3D()` 在第一人称返回的是第一人称机位节点，用它会让发射源贴到眼睛上（不可见）。
> §22.1 / §23 里所有 `world.translate` 的说法都以此条为准。

### 23.2 语义决定：INI `Position` 视为**绝对世界坐标**（收尾 §22.1「未动」行）

对 §22.1 遗留的「`OFF` 分支语义」按**方案 A** 落地（用户确认）：`Ini[Shape]Position` 与
`world.translate` 同为绝对世界坐标，`− camera` 只做一次、两条分支共用。

- 代价：`default.ini` 的 `Position = 0,0,0` 在 `OFF` 时落到**地图原点**（远离相机）⇒ 看不到。
  这是**预期语义**（作者写的就是世界原点）；要看粒子请保持 `Follow Player`（默认开）。
- 好处：只有一套心智模型，且与 `LightLimitFix` / `GrassCollision` 的写法完全一致。
- 若日后想回到旧观感（`OFF` 也按相机相对解释），只需在 `OFF` 分支跳过减相机这一步。

### 23.3 粒子计数读数（GUI，两个都加）

| 读数 | 来源 | 说明 |
|---|---|---|
| `Simulated slots` | `activeParticles`（CPU 已知） | 本帧仿真的槽位数，零成本、无需回读 |
| `Visible after cull` | `countBuffer` 回读 | 剔除后存活数，**精确**；`CopyResource` → `Map(D3D11_MAP_READ)` → `memcpy`，1 帧延迟 |

- 新增 `countStagingBuffer`（`D3D11_USAGE_STAGING` + `CPU_ACCESS_READ`，descriptor 镜像 `countBuffer`），
  在 `CreateCullingResources()` 里创建，并随剔除资源在两处降级 catch 中一并置 `nullptr`。
- 回读**只在设置面板打开时**执行：`DrawSettings()` 置 `countReadbackRequested = true`，`Draw()` 消费并清零。
  `DrawSettings` 在菜单渲染阶段执行（同帧 `Draw` 之后），所以是"上一帧置位、本帧消费"，对读数无影响。
- `CopyResource` 放在剔除 UAV 解绑之后（资源仍绑着 UAV 时不能复制）；该数字**不在绘制路径上**
  （instance count 早由 `CopySubresourceRegion` 发布）。
- 剔除关闭时没有存活列表，显示 `Visible after cull: <activeParticles> (culling off, every slot is drawn)`。

### 23.4 改动文件

- `src/Features/GPUParticles.cpp`
  - `BuildEmitterData()`：`worldOrigin`（绝对）→ 减 `GetCameraPosAdjust()` → `origin`（渲染空间）；一次性日志改写。
  - `CreateCullingResources()`：新增 `countStagingBuffer`。
  - `Draw()`：写 `lastActiveParticles`、消费 `countReadbackRequested`、剔除后精确回读；两处降级 catch 追加 `countStagingBuffer = nullptr`。
  - `DrawSettings()`：置回读请求；新增 `SeparatorText("Particle Counts")` 小节。
- `src/Features/GPUParticles.h`：新增 `countStagingBuffer` / `lastActiveParticles` / `visibleParticleCount` / `countReadbackRequested`。

### 23.5 验证记录（构建，2026-10-01）

| 步骤 | 命令 | 结果 |
|---|---|---|
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`GPUParticles.cpp` 重编；无 `: error` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` 共 8 文件 |
| 产物 | 两处 `CommunityShaders.dll` | `21,331,456 B / 2026-10-01 20:28`，AIO 与增量包**完全一致** |

> ⚠️ 本轮构建再次踩到同一条坑（§22.3 已记）：这套 shell 的终端无法稳定等待长命令，
> `cmake --build` 必须用 `start /min` 脱离前台，再轮询 `%TEMP%\cs-build-aio.log` 的 `AIO_BUILD_EXIT=`
> 与 `=== DONE ===`；否则下一条前台命令会把构建进程一起杀掉（日志出现 `User interrupt`）。

### 23.6 实机验证步骤（交给用户）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod | 本轮**未改 shader**，只需覆盖 `SKSE\Plugins\CommunityShaders.dll` |
| 2 | 保持「Follow Player」开启进游戏 | 粒子柱出现在**玩家身上**；日志一次性出现 `Origin: world=(...) camera=(...) render=(...)`，其中 `render` 应是**小的玩家局部量**（相机就在附近） |
| 3 | 拖动 `Offset X / Y / Z` | 粒子柱随偏移实时移动（±512 足够，因为已是玩家局部尺度，不需要 ±4096） |
| 4 | 打开 GPU Particles 设置面板 | 「Particle Counts」同时显示 `Simulated slots` 与 `Visible after cull`；关掉「Frustum Culling」时后者等于前者 |
| 5 | 反证：关掉「Follow Player」且 `Position` 留 `0,0,0` | 粒子落到地图原点 ⇒ **看不到**（§23.2 的预期语义）；把 `Position` 改成玩家附近的世界坐标才可见 |


---

## 24. 任务：暂时停用自定义视锥剔除（CullCS，2026-10-01 续）

> 背景：引擎自身的视锥剔除已经能把屏幕外粒子挡在绘制之前，§20 引入的自定义 CullCS
> 剔除因此成了重复劳动，还额外带来两份运行时着色器编译（CullCS.hlsl 与 RenderVS.hlsl
> 的 GPUPARTICLES_VISIBLE_LIST 变体）以及一份剔除缓冲。按用户要求：先注释掉而不是删除，
> 方便随时恢复；本轮不构建。

### 24.1 决定与做法

- 整块注释：把与剔除有关的实现与引用全部用 // 注释，并在关键位置留说明注释，恢复时
  逐块取消注释即可。
- 修改前已把原文件备份为 CommunityShaders\src\Features\GPUParticles.cpp.bak（验证通过后可删）。
- 不改头文件：GPUParticles.h 的成员（renderVSCulled / cullCS / visibleListBuffer /
  indirectArgsBuffer / countBuffer / countStagingBuffer / visibleParticleCount）与
  Settings::FrustumCulling 都保留声明。因为 CreateShaders() 的 catch 分支仍会写
  renderVSCulled = nullptr; 与 cullCS = nullptr;，成员一旦删除就编译不过；保留声明既
  不影响编译，也让恢复更省事。

### 24.2 改动清单（GPUParticles.cpp）

| 位置 | 处理 |
|---|---|
| DrawSettings() 的 Frustum Culling 复选框与 tooltip | 注释，并加说明 |
| DrawSettings() 的 Visible after cull 两行（含 if (settings.FrustumCulling)） | 注释；只保留 Simulated slots |
| SetupResources() 里的 try { CreateCullingResources(); } 降级块 | 注释 |
| CreateShaders()：culledDefines、renderVSCulled.attach、cullCS.attach、剔除失败 warn | 注释（不再编译两份着色器） |
| Draw() 重建缓冲处的 try { CreateCullingResources(); } 降级块 | 注释 |
| Draw() 的 const bool cullParticles = ... 门控 | 注释，并加说明 |
| Draw() 的 readbackCounts | 注释（剔除停用后已无人使用） |
| Pass 1.5（if (cullParticles) {...}：逐槽位压缩 + 写间接参数 + 计数回读） | 整块注释 |
| Draw() 渲染段的 VS 选择（if (cullParticles) 压缩列表变体 / else 全量变体） | 注释整块，改为无条件绑定全量变体 |
| Draw() 的绘制调用（DrawInstancedIndirect / DrawInstanced 二选一） | 注释整块，改为无条件 DrawInstanced(4, activeParticles, 0, 0) |

> 关键：最后两项不能只注释，必须补回无条件的全量路径，否则 VS 未绑定 / 不发起 DrawCall，
> 会直接看不到粒子。脚本已在注释块之后插入等价回退代码。

### 24.3 恢复方法

1. 取消 CreateShaders() 中被注释的 culledDefines / renderVSCulled.attach / cullCS.attach / 剔除 warn；
2. 取消 SetupResources() 与 Draw() 里的 CreateCullingResources() 降级块；
3. 取消 Draw() 的 cullParticles 门控与 Pass 1.5 整块；
4. 把渲染段无条件全量 VS 绑定的两行换回 if (cullParticles) {...} else {...}；
5. 取消 DrawSettings() 的复选框与 Visible after cull；
6. 确认 Data\Shaders\GPUParticles\CullCS.hlsl 与 RenderVS.hlsl 的可见列表变体仍在。

### 24.4 构建状态

- 本轮未构建（按用户要求先不急着编译）。
- 预期效果：不再在运行时编译 CullCS.hlsl 与 RenderVS.hlsl 的第二份变体，启动略快，少一份 compute shader 与剔除缓冲。
- Settings::FrustumCulling 仍照常序列化到设置文件，只是当前没有 GUI 入口。

### 24.5 实机验证（构建后）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 按 §23.5 的方式构建并覆盖 dll | 编译通过，无 : error |
| 2 | 进游戏，打开 GPU Particles 面板 | 无 Frustum Culling 与 Visible after cull，其余项不变 |
| 3 | 观察粒子 | 外观与停用前完全一致（全量路径），帧率不低于之前 |
| 4 | 查看日志 | 不再出现 CullCS / culling 字样 |


---

## 25. 修复：FollowPlayer 发射源改用玩家引用坐标（2026-10-02）

> 背景：§23 把发射源从「引用坐标」改成 `player->Get3D()->world.translate` 后，实机表现为
> **第一人称看不到粒子、第三人称才可见**，且源看起来像「贴住第三人称相机」。复查结论：
> 空间换算**没有**错（§23.1 的 `render = world − camera` 与 Step 1 挪进 shader 的
> `− FrameBuffer::CameraPosAdjust` 数学等价），错的是**取的是哪一份世界坐标**。

### 25.1 根因

| 项 | 事实 |
|---|---|
| 两个 3D 节点 | `RE::DrawWorld` 中 `pcFirstPerson3D`（`+0x18`）与 `pcThirdPerson3D`（`+0x20`）是**两个独立节点**（`DrawWorld.h:21-22`） |
| 重载语义 | `TESObjectREFR::Get3D()`（无参）默认取含第一人称的那一份；`Get3D(false)` 才是身体根节点（`TESObjectREFR.h:376-377`） |
| 既有先例 | 要「角色身体」的地方一律显式 `Get3D(false)`：`GrassCollision.cpp:81`、`Utils/ActorUtils.h:58` |
| 第一人称 | `Get3D()` 返回第一人称机位节点，其 `world.translate ≈ 相机位置` ⇒ 减 `CameraPosAdjust` 后 ≈ 0，粒子落在眼睛处 / 近裁剪面之后 ⇒ **不可见** |
| 第三人称 | `world.translate` 是身体根节点（落脚点），离第三人称相机仅 1–2 单位 ⇒ 转视角时读起来像「源被相机牵着」 |
| 正确取值 | `TESObjectREFR::data.location`（`player->GetPosition()`，`TESObjectREFR.h:420`）＝玩家自己的**绝对世界坐标**，与 INI `Position` 同空间（§23.2），且**不随人称模式变化**；`GrassCollision.cpp:48` 以它作世界距离比较即先例 |
| 与 §23.1 日志的关系 | §23.1 实测的 `world.translate == data.location == (2020.98, 1993.17, 6976.34)` 是**第三人称**下的结果；两种取点只在人称切换时才分叉，故「换算对、取点错」正好解释两种人称的不同表现 |

### 25.2 改动清单

| 文件 | 位置 | 处理 |
|---|---|---|
| `src/Features/GPUParticles.cpp` | `ResolveWorldOrigin()` | `FollowPlayer` 分支由 `player->Get3D()->world.translate` 改为 `player->GetPosition()`；去掉 `Get3D()` 空判断；doc 注释改写为「为何弃用 `world.translate`」 |
| `src/Features/GPUParticles.cpp` | `BuildEmitterData()` 顶部注释 | 「player's NiAVObject::world.translate」→「player's reference position」 |
| `src/Features/GPUParticles.cpp` | 一次性日志 | 按 §23.1 的设计表补回 `camera=` 与 `render=`，并加 `followPlayer=`（Step 1 实现时漏掉了这三项） |
| `src/Features/GPUParticles.h` | `ResolveWorldOrigin()` 声明注释 | 同步为 `GetPosition()`（`data.location`） |
| 未动 | `prevPosition` / 世界空间子帧插值 / `EmitCS.hlsl` 的 `- FrameBuffer::CameraPosAdjust` | 三者已正确：b12 与 `frameBufferCached` **同源**（`Globals.cpp:266` 从被映射的 `perFrame` 拷贝，`:284` 用同一指针判定），故 shader 侧减相机 ≡ 原 CPU 侧减相机 |

> 备注：`FrustumCulling`（§24 已停用）与本 bug 无关，无需改动。

### 25.3 构建与门禁记录（2026-10-02）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量编译 #1（当时还是日志版脚本） | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`；`GPUParticles.cpp` 重编；无 `: error`；`build\ALL\Release\CommunityShaders.dll` = **21,330,432 B @ 19:47**，`build\ALL\aio\` 内同尺寸同时刻（POST_BUILD 拷贝已执行 ⇒ 链接成功） |
| 头文件注释同步后复编 | `tools\cs-build-task.bat`（已改为控制台输出） | ✅ 完成（`build\ALL\Release\CommunityShaders.dll` 与 `build\ALL\aio\SKSE\Plugins\` 那份同尺寸同时刻前移，原为 19:47）；**§26/§27 二轮又复编一次**：21,330,432 B @ **22:03**，见 §27.3 |
| AIO 构建 | `tools\cs-build-aio.bat` | ✅ 完成（§27 二轮实测；本项目 **`COPY_SHADERS` 目标未定义**，shader 侧改跑 `cmake --build build\ALL --target prepare_shaders`，`build\ALL\aio\Shaders\GPUParticles\` @ 22:05），见 §27.3 |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | ✅ 完成：`GPUPARTICLES_ADDON_DONE`（§27 二轮：6 个 shader + `CommunityShaders.dll` + `default.ini`） |
| Shader 门禁 | `tools\cs-check-shaders.bat` | ✅ **6/6 `EXIT=0`**（§27 二轮改过 HLSL，实测记录见 §27.3；EmitCS 那条既有 `X4000` 无关） |

> **脚本变更（2026-10-02，用户要求）**：`tools\cs-build-task.bat` 不再把构建输出写进
> `_build-task.log`（该文件已从项目删除）。脚本里 `set "LOG=..."`、`> "%LOG%" 2>&1`、
> `>> "%LOG%" echo ...`、`type "%LOG%"` 全部移除，`cmake --build` 的输出与结尾的
> `TASK_BUILD_EXIT=` 直接打到控制台；新脚本会额外打一行 `=== TASK BUILD DONE ===` 便于识别结尾。
> `docs/PLAN.md`（6 处）与 `docs/particle-emission-pool.md`（1 处）里「读 `_build-task.log`」的说明
> 已同步改为「输出直接打到控制台」。
>
> ⚠️ 副作用：本项目这个终端环境**无法观测长命令是否结束**（命令会提前返回，新开命令又会关掉上一个
> 终端），所以改用控制台后，构建结果只能从**终端里最后一行 `TASK_BUILD_EXIT=`** 读取，
> 不能再由日志文件旁证。

### 25.5 顺带清理：构建脚本不再往项目里写日志（用户要求）

| 项 | 处理 |
|---|---|
| `_build-task.log` | **删除**（项目根目录；删后核对输出 `BUILD_TASK_LOG=REMOVED`，复查 `NO_GONE`） |
| `tools\cs-build-task.bat` | 移除 `set "LOG=..."` 与所有 `> "%LOG%" 2>&1` / `>> "%LOG%" echo ...` / `type "%LOG%"`；`cmake --build` 的输出与结尾 `TASK_BUILD_EXIT=<RC>` 直接打到控制台，并新增 `=== TASK BUILD DONE ===` 作为结尾标记 |
| 文档同步 | `docs/PLAN.md` 6 处 + `docs/particle-emission-pool.md` 1 处：把「读 `_build-task.log`」改为「输出直接打到控制台」；§23.1 的旧设计表加了指向 §25 的取点更正注 |
| **仍写项目内日志的脚本** | `tools\cs-check-shaders.bat` → `_shader-check.log`（本轮**未改**：用户只点名 `_build-task.log`，如需一并改成控制台，见下） |
| 仍写日志但在项目外 | `tools\cs-build-aio.bat` / `cs-build-gpuparticles-addon.bat` → `%TEMP%\*.log`（不在项目里，未动） |

> ⚠️ 代价（已知并接受）：这个终端环境本就**看不到长命令何时结束**，日志文件是当时唯一的旁证手段；
> 改成控制台后，`cs-build-task.bat` 的结论只能从终端最后一行读取。作为替代旁证，本轮改用
> **产物时间戳**：`build\ALL\Release\CommunityShaders.dll` 与 `build\ALL\aio\SKSE\Plugins\` 里那份
> 同尺寸同时刻即表示 POST_BUILD 拷贝已执行（= 链接成功）。

### 25.5 实机验证步骤（交给用户）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod | 本轮**未改 shader**，只需覆盖 `SKSE\Plugins\CommunityShaders.dll` |
| 2 | 第一人称、开「Follow Player」进游戏 | 粒子出现在**玩家脚下**（约在相机下方 1.6 世界单位）；低头即可看到粒子柱 |
| 3 | 切第三人称 | 源仍是**同一个世界点**（角色脚下），不再随人称切换而跳到相机上 |
| 4 | 查看日志 `[GPU Particles] Origin:` | `world=` 是玩家**绝对世界坐标**（数千量级，与 §23.1 的 2020.98 / 1993.17 / 6976.34 同量级）；`render = world − camera` 应为**约 1–2 单位**的玩家局部量，**不再**是几厘米（几厘米即代表仍贴在眼睛上） |
| 5 | 调 `Offset Z`（±128） | 粒子柱整体升降；第一人称下把它抬到视线高度即可正视看到 |

> 若第 2 步在第一人称**仍**看不到，且日志的 `render` 仍是「几厘米」，说明该场景下 `data.location`
> 也贴住了眼睛；届时改用 `Get3D(false)`（强制身体根节点，`GrassCollision.cpp:81` 同款写法）作锚点。

---

## 26. 修复：粒子 `position` 全程改用绝对世界坐标（相机相对空间跨帧漂移）（2026-10-02）

> 背景：§25 修好**取点**后，实机表现为 **第一人称正常、第三人称异常** —— 粒子源像**贴住相机**，
> 转动视角时留下可见**拖尾**。§25 的结论「换算没错、只是取点错」不足以解释第三人称的失败，
> 遂把整条 `EmitCS → SimulateCS → RenderVS` 链路重新过一遍（同时把**空间**与**取点**一起复查）。

### 26.1 根因：相机相对空间被跨帧累积

| 阶段 | 原先实现 | 问题 |
|---|---|---|
| `EmitCS.hlsl` 出生 | `particle.position -= FrameBuffer::CameraPosAdjust.xyz` | 把粒子降到**相机相对空间** |
| `SimulateCS.hlsl` 积分 | 每帧 `particle.position += particle.velocity * deltaTime` | 在**相机相对坐标**上**跨帧**累加 |
| `RenderVS.hlsl` 投影 | `WorldToView(particle.position)`（`CameraView` 消费相机相对） | 用**本帧**相机投影**上一帧参考系**的坐标 |

`CameraPosAdjust` 是**每帧眼睛位置**，第三人称下相机绕角色大幅移动 ⇒ 相机相对空间的参考点每帧都在漂移。
粒子的相对坐标只在出生时算过一次，之后 `SimulateCS` 只做 `+= velocity * dt`，**从不补偿这个漂移**。
结果：粒子像被镜头拖拽（**贴相机 + 拖尾**）。

- **第一人称**：相机 ≈ 角色，`CameraPosAdjust` 几乎不动 ⇒ 看不出；
- **第三人称**：相机绕角色转，`CameraPosAdjust` 帧间大幅变化 ⇒ 明显。

> 这正是 `docs/particle-emission-pool.md` §4.2 那句「在相机相对空间对 `position` 运算 = 把相机位移误算成
> 发射器位移，粒子随镜头被拖拽」的**完整版**：早先只把它套用到了 spawn 的**插值**上，漏了 `SimulateCS` 的**积分**
> 同样（且更严重地）踩了这个坑。§4.1 的「只需改发射这一步，`SimulateCS` 一律不动」是错误结论。

### 26.2 取点复查（一并过一遍）

| 项 | 结论 |
|---|---|
| 取点实现 | `ResolveWorldOrigin()` 用 `player->GetPosition()`（= `TESObjectREFR::data.location`，**绝对世界坐标**、人称无关） |
| 是否要改成 `Get3D(false)`（身体根节点）？ | **不需要**。`data.location` 与 `Get3D(false)->world.translate` 同为绝对世界坐标、同空间，二者第三人称下数值相等（§23.1 实测）。`data.location` 更稳（不依赖 3D 加载），且与 INI `Position` 同空间 |
| 为何不用 `Get3D()`（无参）？ | 无参在第一人称返回**第一人称机位节点**（≈眼睛），减相机后 ≈ 0 ⇒ 源贴眼睛、不可见（§25） |
| 取点是否是本次第三人称故障的原因？ | **不是**。第三人称贴相机完全由「相机相对空间跨帧漂移」解释；取点已正确，**不改** |
| `prevPosition` 更新顺序 | 复核 `Draw()`：`BuildEmitterData()`（读**上一帧**的 `previousWorldPosition`）先于 `previousWorldPosition = worldOrigin` ⇒ 顺序正确，无额外一帧拖尾 |

### 26.3 改动清单

| 文件 | 位置 | 处理 |
|---|---|---|
| `features/.../EmitCS.hlsl` | `main()` 写入前 | **删除** `particle.position -= FrameBuffer::CameraPosAdjust.xyz;`，`position` 保持世界坐标；改注释 |
| `features/.../EmitCS.hlsl` | 文件头 | **删除** `#include "Common/FrameBuffer.hlsli"`（不再需要） |
| `features/.../EmitCS.hlsl` | `GPUParticles_Spawn()` 注释 | 「before the space conversion in main()」→「matches the world space origin」 |
| `features/.../RenderVS.hlsl` | `viewPosition` 计算 | `WorldToView(particle.position)` → `WorldToView(particle.position - FrameBuffer::CameraPosAdjust.xyz)` |
| `features/.../CullCS.hlsl` | 视锥测试 | `float4(particle.position, 1.0)` → `float4(particle.position - FrameBuffer::CameraPosAdjust.xyz, 1.0)` |
| `features/.../GPUParticles.hlsli` | `ParticleData.position` / `EmitterData.position` 注释 | 明确「**absolute** world space；consumers subtract CameraPosAdjust」 |
| `src/Features/GPUParticles.cpp` | `BuildEmitterData()` 顶部注释 | 「EmitCS performs the conversion」→「consumers subtract CameraPosAdjust」 |
| `src/Features/GPUParticles.cpp` | 一次性日志注释 | 「EmitCS.hlsl reads back out of register(b12)」→「RenderVS.hlsl (and CullCS.hlsl) subtract」 |
| `src/Features/GPUParticles.cpp` | `Draw()` EmitCS pass | **删除**给 EmitCS 绑 `register(b12)` 的两行 + 对应 unbind（EmitCS 不再读 FrameBuffer） |
| `src/Features/GPUParticles.h` | `BuildEmitterData()` 声明注释 | 同步为「consumers subtract CameraPosAdjust」 |
| `docs/particle-emission-pool.md` | §0 D4 表 / §4.1 / §4.2 / §8.3 | 同步「粒子全程世界坐标、消费端减相机」；§4.1 纠错；新增 §4.4 / §4.5 |
| **未动** | `SimulateCS.hlsl` | 其世界空间积分现在**正确**（`position` 已是世界坐标），无需改动 |
| **未动** | 取点 `ResolveWorldOrigin()` | 已正确（§26.2） |

### 26.4 影响面与兼容性

- **相机位置的来源（§26.7 二次修订）**：`RenderVS` / `CullCS` 减的相机位置**不再**取自 `register(b12)` 的
  `FrameBuffer::CameraPosAdjust`。CPU 每帧把 `frameBufferCached.GetCameraPosAdjust()` 写进
  `PerFrameData::cameraPosAdjust`（`register(b1)`），两个消费端改读它。原因见 §26.7；
- `register(b12)` 仍绑定（`VSSetConstantBuffers(12, 1, { *globals::game::perFrame })`，§19 起就在），
  但现在**只**供 `FrameBuffer::CameraView` / `CameraProj` / `CameraViewProj` 等矩阵使用；
- GPU 侧 `ParticleData` **结构体布局未变**（只改语义），CPU 镜像与 `STATIC_ASSERT_ALIGNAS_16` 不受影响；
  `PerFrameData` 追加一个 `float4`（16 B → 32 B），`PerFrameCB` 块的 4 份副本同步
  （`SimulateCS` / `EmitCS` / `RenderVS` / `CullCS`）；
- `SimulateCS` / `RenderPS` 绑定模式未改（`SimulateCS` / `EmitCS` 早已是 `CSSetConstantBuffers(0, 2, …)`，
  只是块里多了一个字段）；
- 需**重新编译 shader**（HLSL 走运行时编译，不随 DLL）：`tools\cs-check-shaders.bat` 必须全通过，
  再把新 shader 拷进 AIO 树；
- **无需**改 emitter INI：`FollowPlayer` / `Offset` / 各空间语义对外不变（只是内部换了一次换算位置）。

### 26.5 验证步骤

| 步骤 | 动作 | 预期 |
|---|---|---|
| 1 | `tools\cs-check-shaders.bat` | VS / PS / CS 全部编译通过（**本轮实测 6/6 通过**，见 §26.6） |
| 2 | `tools\cs-build-task.bat` | 控制台末尾出现 `=== TASK BUILD DONE ===`；`Release\CommunityShaders.dll` 时间戳更新（**本轮实测通过**，见 §26.6） |
| 3 | `tools\cs-build-aio.bat` | 新 shader 进入 `build\ALL\aio\Shaders\...` |
| 4 | 进游戏，**第一人称** | 粒子源在角色身上、运动独立（不回归） |
| 5 | 进游戏，**第三人称**，左右转视角 | 粒子源**稳定贴在角色身上**，**不再贴相机、不再有拖尾** |
| 6 | 一次性日志 `[GPU Particles] Origin:` | `world=` 为数千尺度（绝对世界坐标）；`render = world − camera` 的量级等于**相机到取点的距离** —— 第一人称约 1–2 单位，**第三人称 / TFC 约 100–200 单位**（机位距离），**不是**几厘米 |

### 26.6 门禁实测记录（2026-10-02）

| 步骤 | 命令 | 结果 |
|---|---|---|
| Shader 门禁 | `tools\cs-check-shaders.bat` | **6/6 通过**：`RENDER_VS_EXIT=0` / `RENDER_VS_CULLED_EXIT=0` / `RENDER_PS_EXIT=0` / `SIMULATE_CS_EXIT=0` / `EMIT_CS_EXIT=0` / `CULL_CS_EXIT=0`。EmitCS 仍有一条 `X4000: use of potentially uninitialized variable (GPUParticles_AcquireSlot)`，属既有告警（`previous = 0u` 的 out 参数写法，与本轮改动无关） |
| 增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，`=== TASK BUILD DONE ===` 出现；重编 `GPUParticles.cpp` / `Globals.cpp` / `Feature.cpp` / `Deferred.cpp`；链接产出 `build\ALL\Release\CommunityShaders.dll`，并执行 `Copying built DLL and PDB to AIO package`；无 `: error` |
| AIO 打包 | `tools\cs-build-aio.bat` + `cmake --build build\ALL --target prepare_shaders` | `build\ALL\Release\CommunityShaders.dll` = 21,330,432 B @ **22:03**（链接成功，POST_BUILD 已拷进 `build\ALL\aio\SKSE\Plugins\` 同尺寸同时刻）；本项目 **`COPY_SHADERS` 目标未定义**（`MSB1009: 项目文件不存在`），改跑 `prepare_shaders`，`build\ALL\aio\Shaders\GPUParticles\` 的 `CullCS` / `EmitCS` / `GPUParticles.hlsli` / `RenderVS` / `SimulateCS` 5 个文件 @ **22:05** 全部刷新（`RenderPS` 本轮未改，保持 09-29） |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` 含 6 个 shader + `CommunityShaders.dll` + `Emitters\default.ini` |
| 实机 | MO2 起游戏，第一 / 第三人称 + `TFC` | 待用户验收 |

---

## 27. 二次修复：VS 阶段的 `register(b12)` 相机位置不可靠（2026-10-02）

> ⚠️ **本节结论已被 §28 修订**：把相机位置改由 CPU 提供（`register(b1)`）的**方向**成立，但
> 选用的数据源 `globals::game::frameBufferCached.GetCameraPosAdjust()` **被实机否决**
> （第三人称 / `TFC` 仍跟相机、`TFC 1` 仍缩放）。§28 改用 `Util::GetEyePosition()`
> （= `shadowState->posAdjust.getEye()`）。下方 §27.2 的「数据源」一行只作历史记录保留。

§26 把粒子改成「全程世界坐标 + 消费端减相机」后，**第一人称恢复正常**，但
**第三人称 / `TFC` 仍复现**：源停在玩家与相机之间的一个**固定比例位置**（`TFC 1` 把相机飞离时，
源被拉成一条从角色延伸到相机的轨迹）。第一人称相机 ≈ 角色不动 ⇒ 误差 ≈ 0，所以第一轮看不出。

### 27.1 根因

| 项 | 内容 |
|---|---|
| 根因 | 消费端减的 `FrameBuffer::CameraPosAdjust` 来自 **`register(b12)`**，即引擎的 `perFrame` buffer。GPUParticles 是**全 CS 唯一在 VS 阶段读 `b12`** 的 feature（§19：其余 6 处 `SetConstantBuffers(12)` 全是 `CSSetConstantBuffers`）⇒ VS 阶段 `b12` 里那份 `CameraPosAdjust` 与同块里的 `CameraView` 可能不同帧 / 非主相机，**减相机减错了值**；差值随 `TFC` 相机飞离距离线性增长 |
| 为何第一人称不显 | 第一人称相机与角色几乎重合，`CameraPosAdjust` 基本不动 ⇒ 误差 ≈ 0 |
| 为何只错位置不错方向 | `CameraView`（`b12`）是**纯旋转 + 透视**，不含相机世界位置，错帧影响远小于 `CameraPosAdjust`；`KCD` 式的「减相机」才是决定源落在哪里的那一项 |
| 反证（空间语义） | `RaymarchVolumetricRaysPS.hlsl:60` 的 `samplePos + cameraOffset`（`cameraOffset = CameraPosAdjust.xyz`）证明 `CameraView` / `CameraViewProj` 消费**相机相对**坐标 ⇒ `WorldToView(position − camera)` 的**数学**本来就对，错的只是 `camera` 的**取值来源** |

### 27.2 修复：相机位置改由 CPU 提供（`register(b1)`）

| 项 | 内容 |
|---|---|
| 数据源 | `Draw()` 每帧 `perFrame.cameraPosAdjust = globals::game::frameBufferCached.GetCameraPosAdjust()`（与一次性日志、`LightLimitFix.cpp:414` **同源**），经 `PerFrameCB`（`register(b1)`）传给 shader |
| 消费端 | `RenderVS.hlsl` / `CullCS.hlsl` 改读 `GPUParticles_CameraPosAdjust.xyz`，**不再**碰 `b12` 的 `CameraPosAdjust` |
| 矩阵仍走 `b12` | `FrameBuffer::CameraView` / `CameraProj` 保持原样（见 §27.1「为何只错位置」） |
| 为何不照搬「CPU 端预减后存 buffer」 | 那会把相机相对坐标重新引入**跨帧持久化**，直接回到 §26.1 的拖尾问题。本方案只换**相机值的来源**，`particle.position` 仍是绝对世界坐标，§4.4 的架构不动 |

改动文件：

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `PerFrameData` 追加 `float4 cameraPosAdjust`（16 B → 32 B；`STATIC_ASSERT_ALIGNAS_16` 仍成立） |
| `src/Features/GPUParticles.cpp` | `Draw()` 填 `perFrame.cameraPosAdjust`；Render pass 的 `VSSetConstantBuffers(0, 1, …)` → `(0, 2, …)`（b0 emitter + b1 per frame），解绑同步为 2 个；`b12` 仍绑（矩阵）；`BuildEmitterData()` 与 CullCS 注释块同步 |
| `features/.../RenderVS.hlsl` | 新增 `cbuffer PerFrameCB : register(b1)`；`WorldToView(particle.position - GPUParticles_CameraPosAdjust.xyz)` |
| `features/.../CullCS.hlsl` | 新增同一 `PerFrameCB`；视锥测试改减 `GPUParticles_CameraPosAdjust.xyz` |
| `features/.../SimulateCS.hlsl` / `EmitCS.hlsl` | `PerFrameCB` 追加同一 `float4`（这两个 pass 不读它，但块必须**逐字节一致**） |
| `features/.../GPUParticles.hlsli` | `ParticleData.position` / `EmitterData.position` 注释 → 「absolute world space; consumers subtract `PerFrameData::cameraPosAdjust`」 |

### 27.3 门禁实测（2026-10-02 22:0x）

| 步骤 | 命令 | 结果 |
|---|---|---|
| Shader 门禁 | `tools\cs-check-shaders.bat` | **6/6 `EXIT=0`**（EmitCS 那条既有 `X4000` 无关） |
| C++ 编译 | `tools\cs-build-task.bat` / `cs-build-aio.bat` | `build\ALL\Release\CommunityShaders.dll` = 21,330,432 B @ **22:03** |
| AIO shader 同步 | `cmake --build build\ALL --target prepare_shaders` | `build\ALL\aio\Shaders\GPUParticles\` 5 文件 @ **22:05** |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE` |

### 27.4 待实机验收

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod（本轮**改了 shader**，DLL + `Shaders\GPUParticles\` 都要覆盖） | — |
| 2 | 第一人称、开「Follow Player」 | 粒子源在角色身上（不回归） |
| 3 | **第三人称**左右转视角 | 源**稳定贴在角色身上**，**不再贴相机、不再有拖尾** |
| 4 | `TFC 1` 把自由相机**飞离**角色 | 源**留在角色身上**，**不跟随相机**（这是本轮的判定性用例） |

---

## 28. 三次修复：相机位置改取渲染器 shadow state 的眼睛位置（2026-10-02）

> ⚠️ **本节结论已被 §29 修订**：§27 的 `register(b12)`、§28 的 `Util::GetEyePosition()` 与 §27 首版的
> `frameBufferCached`，**三者在第三人称 / `TFC` 下表现完全一致**（源都跟相机、`TFC 1` 都缩放）⇒
> 指向「相机取值来源」的根因判断**不成立**，故障不在「减哪个相机」。§28.1「正确来源」一行只作历史记录保留。

§27 把相机位置从 `register(b12)` 挪到 CPU 侧的 `register(b1)` 后，**第一人称正常，但第三人称 /
`TFC` 仍复现**：源依旧跟着相机走，`TFC 1` 把相机飞离时源被拉成从角色延伸到相机的轨迹。
这直接否定了 §27 选用的数据源 `globals::game::frameBufferCached.GetCameraPosAdjust()`。

### 28.1 根因（修订 §27）

| 项 | 内容 |
|---|---|
| §27 的隐含假设 | `frameBufferCached`（`Map` / `Unmap` hook 抓的 per frame 快照）就是「当前正在渲染的相机」 |
| 实机结论 | **假设不成立**。第三人称 / `TFC` 下源仍跟相机、`TFC 1` 仍缩放 ⇒ 该快照在 `GPUParticles::Draw()` 执行的那一刻**不是本帧主相机** |
| 为什么 | `GPUParticles::Draw()` 跑在 deferred 末尾，此前 shadow / water / cubemap 等 pass 同样会 `Map` / `Unmap` 引擎的 per frame buffer，缓存因此可能停在**别的相机**上。这与 `LightLimitFix.cpp:411` 的注释互为对偶：那里写明 `shadowState::posAdjust` 在**第一人称**可能 stale（偏差约 1.6 单位，肉眼看不出），而第三人称 / `TFC` 恰恰是 `posAdjust` **可靠**、per frame 快照**会错帧**的场景 |
| 正确来源 | `Util::GetEyePosition()` == `shadowState->GetRuntimeData().posAdjust.getEye()`：渲染器 shadow state 里引擎**实时维护的当前渲染相机**眼睛位置，不随 `Map` / `Unmap` 时序漂 |
| 同类范例 | `GrassCollision.cpp:43`（**VS 阶段**、同类型操作）、`TerrainBlending.cpp:268`、`Skylighting.cpp:196`、`DynamicCubemaps.cpp:324` 都用它做相机相对换算 |
| 数据侧已排除 | `ResolveWorldOrigin()` / `BuildEmitterData()` / `EmitCS` / `SimulateCS` 全程无相机量，`particle.position` 是绝对世界坐标 ⇒ 故障只在**渲染侧**（VS 投影时减错了相机位置） |

### 28.2 修复（最小改动）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.cpp` | 新增 `#include "Utils/Game.h"`；`Draw()` 内 `perFrame.cameraPosAdjust` 来源由 `globals::game::frameBufferCached.GetCameraPosAdjust()` 改为 `Util::GetEyePosition()`，写成 `float4(eye.x, eye.y, eye.z, 0.0f)`；一次性日志同时打印 `eye=` 与 `cachedCamera=`，便于对照两者在第三人称 / `TFC` 下是否分歧 |
| `src/Features/GPUParticles.h` | `PerFrameData::cameraPosAdjust` 的文档注释更新（来源改为 shadow state 眼睛位置） |
| `features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl` | **仅注释**更新（`PerFrameCB` 块头与 `main()` 内说明），**逻辑不变** —— 仍读 `register(b1)` 的 `GPUParticles_CameraPosAdjust` |

**未动**：`PerFrameData` 布局（仍 32 B）、`PerFrameCB` 绑定与解绑、`b12` 的 `CameraView` / `CameraProj`
绑定、`EmitCS` / `SimulateCS` / `CullCS` / `RenderPS` 逻辑、emitter INI、`ResolveWorldOrigin()`。

### 28.3 门禁实测（2026-10-02 23:0x）

| 步骤 | 命令 | 结果 |
|---|---|---|
| Shader 门禁 | `tools\cs-check-shaders.bat` | **6/6 `EXIT=0`**（VS / VS-culled / PS / SimulateCS / EmitCS / CullCS；EmitCS 那条既有 `X4000` 与本轮无关） |
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`，无 `: error`；`build\ALL\Release\CommunityShaders.dll` → `build\ALL\aio\SKSE\Plugins\CommunityShaders.dll` = **21,331,456 B @ 23:07**（较 §27 的 21,330,432 B 增长 1,024 B，符合新增调用与日志）；`prepare_aio` 同时把改动后的 `RenderVS.hlsl` 拷进 `build\ALL\aio\Shaders\GPUParticles\`（@ 23:07） |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `ADDON_EXIT=0`，`GPUPARTICLES_ADDON_DONE`（6 个 shader + `CommunityShaders.dll` + `Emitters\default.ini`） |

> **构建脚本踩坑（本轮）**：`tools\cs-*.bat` 必须用**独立进程**启动（PowerShell
> `Start-Process -FilePath cmd.exe -ArgumentList '/c','<bat>' -WindowStyle Hidden`）。
> 用 `start /B` 会共享同一控制台，之后任何新命令关闭该终端时**会把编译一起杀掉** —— 本轮因此
> 出现一次 `User interrupt`（日志停在 23:04 且无 `AIO_BUILD_EXIT`），改用独立进程后一次通过。

### 28.4 待实机验收

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod（本轮 DLL 与 `Shaders\GPUParticles\` 都改了，两处都要覆盖） | — |
| 2 | 第一人称、开「Follow Player」 | 粒子源在角色身上（不回归） |
| 3 | **第三人称**左右转视角 | 源**稳定贴在角色身上**，不再贴相机、无拖尾 |
| 4 | `TFC 1` 把自由相机**飞离**角色 | 源**留在角色身上**、**不跟随相机**（本轮判定性用例） |
| 5 | 一次性日志 `[GPU Particles] Origin:` | `eye=` 与 `cachedCamera=` 在第三人称 / `TFC` 下**应不同**（这就是 §27 失败的直接证据）；`render = world − eye` 的模长 ≈ **相机到取点的距离** ⇒ 第一人称约 1–2 单位，**第三人称 / `TFC` 为几十~几百单位**，绝不是几厘米 |

### 28.5 若本轮仍无效（次候选）

放弃对 `b12` 的依赖：给 `PerFrameData` 追加 `CameraView` / `CameraProj`（CPU 侧取，保证与相机位置
**同帧同源**），`RenderVS.hlsl` / `CullCS.hlsl` 完全不读 `b12`，对齐 `GrassCollision.cpp` 的
自包含 per frame 范式。届时 `b12` 绑定可一并去掉。

---

## 29. 语义修正：FollowPlayer 关闭时 offset 不再折叠，范围扩到 ±4096（2026-10-02）

§27 / §28 换相机来源（`register(b12)` → `frameBufferCached` → `Util::GetEyePosition()`）后，
**三者在第三人称 / `TFC` 下表现完全一致**（源都跟相机、`TFC 1` 都缩放）⇒ 故障**不在**「减哪个相机」，
而在**取点（emission origin）的施加 / 合并逻辑**。结合用户指令，本轮先修正 offset 语义。

### 29.1 问题

| 项 | 内容 |
|---|---|
| 取点 | `ResolveWorldOrigin()` 只在 `settings.FollowPlayer == true` 的分支内应用 `FollowOffsetX/Y/Z` ⇒ **关闭 FollowPlayer 时 offset 被整段丢弃**（折叠回裸 INI `Shape/Position`） |
| UI | 三个 offset 滑块被 `ImGui::Indent()` 缩进且裹在 `if (settings.FollowPlayer)` 内：关闭后看不到、改不了，范围还只有 ±512 |
| 用户指令 | FollowPlayer 关闭时 offset **不要折叠**；范围扩到 **−4096 ~ 4096** |

### 29.2 修复（本轮）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.cpp` | `ResolveWorldOrigin()`：`const float3 offset(...)` 提到 `if (settings.FollowPlayer)` **之外**；关闭时 `worldOrigin = a_definition.position + offset`，开启时 `worldOrigin = playerPos + offset` ⇒ **两种分支都叠加 offset** |
| `src/Features/GPUParticles.cpp` | `DrawSettings()`：三个 `SliderFloat` 去掉 `if (settings.FollowPlayer) { ImGui::Indent(); … ImGui::Unindent(); }` 包裹，**始终可见、不缩进**；范围 `-512.0f, 512.0f` → **`-4096.0f, 4096.0f`**；补 hover tooltip |
| `src/Features/GPUParticles.h` | `FollowOffsetX/Y/Z` 文档注释改为「**两种 FollowPlayer 分支都生效**」（Z 默认值仍 64） |

**未动**：相机来源（仍 §28 的 `Util::GetEyePosition()`）、`PerFrameData` / `PerFrameCB`、`b12` 绑定、
`EmitCS` / `SimulateCS` / `CullCS` / `RenderPS`、emitter INI、**全部 shader**（本改动纯 CPU 侧）。

### 29.3 门禁实测（2026-10-02 23:4x）

| 步骤 | 命令 | 结果 |
|---|---|---|
| C++ 编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，**零诊断**（`GPUParticles.cpp` / `GPUParticles.h` 参与编译） |
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`build\ALL\Release\CommunityShaders.dll` → `build\ALL\aio\SKSE\Plugins\CommunityShaders.dll` = **21,332,480 B @ 23:49** |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`（新 DLL + INI + 6 shader + `Emitters\default.ini`） |

> 本轮**未改 shader**，故未跑 `tools\cs-check-shaders.bat`。

### 29.4 待实机验收

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 覆盖 MO2 里的 mod（本轮**只改了 DLL**：覆盖 `SKSE\Plugins\CommunityShaders.dll` 即可，用整树 `build\ALL\aio\` 或增量包 `build\ALL\gpuparticles-addon\`） | — |
| 2 | 第一人称、开「Follow Player」 | 源在角色身上 + offset（不回归） |
| 3 | **关闭** Follow Player，把 offset X/Y/Z 拖到 ±4096 | offset **立即生效**（不再折叠回裸 INI 位置），滑块**始终可见** |
| 4 | 第三人称 / `TFC 1` | 观察 offset 是否改变源相对相机的表现；若源仍跟相机 ⇒ §28.5（CPU 侧提供同帧同源 `CameraView` / `CameraProj`、完全不读 `b12`）为下一候选 |

> ⚠️ **§27 / §28 的根因结论撤回**：三次相机来源在第三人称 / `TFC` 下表现完全一致，
> 「相机取值来源错」不成立。§28.5 的「自包含 per frame」仍是**未验证**的下一候选；
> 本轮先落地用户要求的 offset 语义修正。

---

## 30. 定位中：CPU 侧全部排除，根因锁定 `register(b12)` 的 `CameraView` 矩阵（2026-10-05）

> ⚠️ **本轮不改任何修复逻辑**，只加**定位探针**。§28.5 的「自包含 per frame」与 `SetCameraData`
> 两条修复路径都**暂不实施**，先把「到底是哪一份数据错」钉死。

§27 / §28 / §29 反复更换相机来源都无效后，本轮改用**逐段排除**：把渲染链每一段的实际数值
打出来，确认到 CPU 侧全对为止，把故障收敛到剩下那一个变量上。

### 30.1 已排除项（诊断日志 `[GPU Particles] DIAG[...]`）

| 变量 | 来源 | 日志实测（第三人称 / `TFC`） | 结论 |
|---|---|---|---|
| `world` | `ResolveWorldOrigin()` | 恒定 = 玩家位置 `(2020.98, 1993.18, 7040.34)` | ✅ 正确（绝对世界坐标，不随相机动） |
| `eye` | `Util::GetEyePosition()` | 与 `cam` 逐值相等 ⇒ `dEyeCam=0` | ✅ 减的相机 = 主相机 |
| `cached` | `frameBufferCached.GetCameraPosAdjust()` | 与 `eye` / `cam` 相等 | ✅ `b12` 的**位置**分量是主相机 |
| `cam` | `WorldRootCamera()->world.translate` | — | ✅ 引擎当前渲染相机 |
| `player` | `player->GetPosition()` | — | ✅ FollowPlayer 参考点正确 |
| `before` / `after` | `SetCameraData(WorldRootCamera(), 1)` 两侧 | **逐字段相同** | ⚠️ 该调用对**位置**无影响（inert） |

CPU 侧（`ResolveWorldOrigin()` / `BuildEmitterData()` / 减相机 `eye`）全部正确，`render = world − eye`
的数学也正确 ⇒ **故障不在「减哪个相机」**（§29 已确认三次来源表现完全一致）。

### 30.2 剩余唯一嫌疑：`register(b12)` 的 `CameraView` 矩阵

- `RenderVS.hlsl`：`viewPos = WorldToView(particle.position − GPUParticles_CameraPosAdjust)`，
  其中 `WorldToView(x) = mul(CameraView, float4(x,1))`（`FrameBuffer.hlsli`），`CameraView` **走 `b12`**。
- 同一条算式里：**减的相机位置**来自 `shadowState`（已证正确），**旋转矩阵**来自 `b12`。
- 日志的 `cached` 只证明了 `b12` 的 `CameraPosAdjust`（位置）正确，**证明不了 `CameraView` 矩阵**：
  `Draw()` 跑在 deferred 末尾，此前 shadow / water / cubemap 等 pass 同样会 `Map` / `Unmap` 引擎
  per frame buffer；引擎可能**分开更新位置与矩阵** ⇒ 位置已是主相机，矩阵仍是上一个 pass 的相机。
- 位置对 + 矩阵错 ⇒ `R·(world−eye)` 用了不匹配的 `R` 与 `eye` ⇒ 粒子投影随相机漂移（λ 定比分点）。

### 30.3 探针 v1（`DIAGM`）与它的判据错误

第一版在 `GPUParticles::Draw()` 的 `diagLog` 内、`SetCameraData` 前后各加一条矩阵对比：

| 打印项 | 取值 |
|---|---|
| `camW2C` | `WorldRootCamera()->GetRuntimeData().worldToCam` 左上 **3×3**（主相机 `worldToCam`） |
| `b12View` | `frameBufferCached.GetCameraView()` 左上 **3×3**（`register(b12)` 快照） |
| `b12ProjDiag` | `frameBufferCached.GetCameraProj()` 对角 4 值 |

**实测（第三人称）**：`camW2C` 3×3 **≠** `b12View` 3×3，且 `before == after`。

**但这组「≠」是判据设计错误，不是故障**（复盘更正）：

- `NiCamera::worldToCam` **不是纯旋转**——它**含投影缩放**：3 行长度 = `{1.1918, 2.1187, 1.0}`，
  恰好是投影对角。
- `FrameBuffer::CameraView`（`b12`）是**纯旋转**，3 行长度恒 = `1.0`。
- 逐行相除：`camW2C行i ÷ b12View行i = projDiag[i]`；**归一化后两块逐元素相等（误差 < 1e-4）**。
- ⇒ 日志里的「≠」只是量纲差异：`cached` 的 `CameraView` 旋转 **== 主相机旋转**，矩阵**没有 stale**。
- `before == after` 只说明 **`frameBufferCached`（CPU 侧快照）** 没变，而它只在 Map/Unmap hook 里刷新
  （`Globals.cpp: CacheFramebuffer`）；`SetCameraData` 若不经过 Map/Unmap，快照当然不变
  ⇒ **不能据此判定「`SetCameraData` 对 GPU 侧 `b12` inert」**。

### 30.4 探针 v2（本轮改造，`GPUParticles.cpp`）

针对 v1 的两个缺陷（量纲错配 + 读的是 CPU 快照），探针改造为：

1. **`DIAGM` 归一化**：`camW2Crot` / `cacheB12rot` 两块的每行**先除以自身行长度**再打印，二者
   **同量纲**、可直接逐元素比对。
2. **新增 `DIAGB`：直接观测 shader 实际消费的 GPU 侧 `b12`**（不再读 CPU 快照）：
   - `VSGetConstantBuffers(12,1,&p)` / `CSGetConstantBuffers(12,1,&p)`：打印槽 12 当前绑定，并标注它
     是否 `== *globals::game::perFrame`（`vsIsEngine` / `csIsEngine`）。
   - 把 `*globals::game::perFrame` `CopyResource` 进一个 `STAGING` 镜像再 `Map(D3D11_MAP_READ)` 回读
     （引擎 per-frame buffer 是 dynamic，直接 `MAP_READ` 会被拒），打印 `gpuB12rot`（归一化）与 `gpuPosAdjust`。

> 关键认识：`frameBufferCached` 只是 **Map/Unmap hook 捕获的 CPU 侧副本**，**不能代表 VS 在那个时刻
> 真正读到的 GPU 侧 buffer**；`DIAGB` 才是对 GPU 侧的**直接观测**。

判读（**同量纲、同对象**）：

| 观测 | 含义 | 下一步 |
|---|---|---|
| `gpuB12rot` == `camW2Crot`，且 `before == after` | GPU 侧 `b12` 就是主相机 ⇒ **矩阵无故障** | 嫌疑转回 `RenderVS` 顶点数据 / 粒子生命周期 / b1(`eye`) 与 b12 混用 |
| `gpuB12rot` ≠ `camW2Crot`，且 `after` 变对 | `SetCameraData` 能修但没生效 / 被覆盖 | Fix A |
| `gpuB12rot` ≠ `camW2Crot`，且 `before == after` | GPU 侧 `b12` **确为 stale** | Fix B（§30.5，自包含 per frame） |
| `vsIsEngine == 0` | VS 阶段槽 12 根本不是 `perFrame` | 先修**绑定**，再谈矩阵 |

### 30.5 修复（**不在本轮实施**，预留）

- **Fix A**：确认 `SetCameraData` 的 flag 语义（能否刷新 `CameraView` 矩阵）。已读到的线索：
  CommunityShaders 的 `State_SetCameraData` hook（`LegacyGraphicsCompatibility.cpp:120-145`）**仅在**
  `a_flags & usePreservedCameraProjectionScale`（bit 9）时替换 `projectionPosScale`，否则**直接透传**
  ⇒ `SetCameraData(WorldRootCamera(), 1)`（flag=1）走的**就是原始引擎函数**，插件**未干预**；flag=1 的
  确切语义仍需逆向（CommonLibSSE 无注释）。
- **Fix B（§28.5）**：`PerFrameData` 追加 `CameraView` / `CameraProj`，CPU 侧取（保证与相机位置
  **同帧同源**），`RenderVS.hlsl` / `CullCS.hlsl` 完全不读 `b12`，对齐 `GrassCollision.cpp` 自包含范式。


### 30.6 实测结论与下一嫌疑（`CameraView` 平移分量，2026-10-05）

DIAGB 实测（第三人称）：

| 项 | 值 | 含义 |
|---|---|---|
| `vsIsEngine` | `true` | VS 槽 12 绑定 == `*globals::game::perFrame` |
| `gpuB12rot` | `== camW2Crot` | GPU 侧 `b12` 旋转 == 主相机 |
| `csIsEngine` | `false` | CS 槽 12 ≠ perFrame（EmitCS/SimulateCS 不读 b12，CullCS 已注释，无影响） |
| `gpuRead` | `true` | staging 回读成功 |
| `before` / `after` | `gpuB12rot` 相同 | `SetCameraData` 对 b12 无影响（b12 本来就对） |

**结论**：GPU 侧 `b12` 就是主相机，旋转正确、无 stale ⇒ **§30.2「b12 矩阵 stale」整条假设排除**。

**下一嫌疑：`CameraView` 的第 4 行（平移分量）从未验证**。

`RenderVS.hlsl:91`：

```hlsl
float3 viewPosition = FrameBuffer::WorldToView(particle.position - GPUParticles_CameraPosAdjust.xyz);
// WorldToView(x) = mul(CameraView, float4(x, 1))   即 CameraView · x
```

若 `CameraView` 是**完整 world→view 矩阵**（第 4 行含平移 `-R·eye`），则 `mul(CameraView, x)` 已经完成
「减相机」，外面再手动减 `GPUParticles_CameraPosAdjust` 就是**双重减相机**：

```
CameraView · (P − eye) = R·P − 2·R·eye = R·(P − 2·eye)
```

投影后粒子朝屏幕中心收缩 λ 倍（`w` 翻倍、`NDC.xy = xy/w` 减半）——**正是 λ 定比分点症状**。
§30.3 里「CameraView 是纯旋转」只凭「3 行长度=1.0」，**从未验证第 4 行**。

本轮给 DIAGB 补打 `viewT=({:.4f},{:.4f},{:.4f},{:.4f})`（`CameraView` 第 4 行 x,y,z,w）。判读：

| `viewT` | 含义 | 下一步 |
|---|---|---|
| `≈ (0,0,0,1)` | `CameraView` 纯旋转、平移为 0 | 平移不是问题，另查粒子生命周期 / b1-b12 帧错位 |
| `≈ (−R·eye)` 非零 | `CameraView` 含平移 ⇒ RenderVS **双重减相机** | 修 `WorldToView`：直接传绝对世界坐标（去掉手动减 `GPUParticles_CameraPosAdjust`） |

### 30.7 实测收口：`viewT=(0,0,0,1)` ⇒ 相机输入全部验证正确，λ 根因不在相机数据（2026-10-05）

DIAGB 本轮补打的 `viewT`（`CameraView` 第 4 行 x,y,z,w，`gpuViewFlat[12..15]`）实机返回（第三人称 / `TFC`，
`before` / `after` 与多帧一致）：

| 项 | 值 | 含义 |
|---|---|---|
| `viewT` | `(0.0000, 0.0000, 0.0000, 1.0000)` | `CameraView` **平移分量 = 0，纯旋转** |

⇒ §30.6 提出的「`WorldToView(P − eye)` 双重减相机」（`CameraView · (P − eye) = R·(P − 2·eye)`）**排除**。

**至此渲染链里所有相机相关输入全部验证正确：**

| 输入 | 来源 | 实测 | 结论 |
|---|---|---|---|
| b12 `CameraView` 旋转 | GPU `perFrame` staging 回读 | `gpuB12rot == camW2Crot` | ✅ 主相机 |
| b12 `CameraView` 平移 | 同上（`viewT`） | `(0,0,0,1)` | ✅ 纯旋转 |
| b12 `CameraPosAdjust` | 同上 | `gpuPosAdjust == eye == cam` | ✅ |
| b1 `GPUParticles_CameraPosAdjust` | `Util::GetEyePosition()` | `eye == cam`（差 0） | ✅ 同源 |
| VS 槽 12 绑定 | `VSGetConstantBuffers(12)` | `vsIsEngine=true`，指针 == `*globals::game::perFrame` | ✅ |
| `SetCameraData` 影响 | `before` / `after` | 无变化 | ✅（b12 本就对） |

⇒ **λ 现象不可能来自「相机数据错」**：位置 / 旋转 / 平移 / 绑定 / 帧时序全部逐值验证正确。
§27/§28/§29 反复更换相机来源「三者表现完全一致」的现象由此得到解释——**相机这条链本来就没有故障**。

**日志里一直被忽略的一条线索：**

```
world =(2020.9844, 1993.1763, 7040.3433)
player=(2020.9844, 1993.1763, 6976.3433)   ← world − player = (0, 0, 64)
```

`world`（emitter 世界位置）= `player` + `(0,0,64)`，正是 `FollowOffsetZ` 默认值 **64**；相机在玩家上方后方约
240–630（`dCamPlayer`）⇒ emitter 天然落在「玩家 → 相机」连线上距玩家 64 处（λ≈0.27）。
**先确认「λ 悬停」是就这个 offset 造成的静态效果，还是仍随相机动态移动**，再决定下一步方向。

**剩余唯一未验证的渲染输入：GPU 侧粒子 buffer 的 `particle.position`。**
DIAG 打印的 `world` 只是 `ResolveWorldOrigin()` 的 **CPU 侧**返回值；从未回读 GPU 侧 buffer 里粒子实际
写入 / 读出的 `position`。若现象确为动态，下一探针应 `CopyResource` particle buffer 到 staging、`Map(READ)`
回读前 N 个 slot 的 `position`，与 CPU 侧 `world` 比对。

判读分支（待实机确认现象后再选）：

| 现象 | 含义 | 下一步 |
|---|---|---|
| emitter 固定悬停玩家上方 ~64、不随相机动 | 即 `FollowOffsetZ=64` 的静态效果 | 调默认 offset / UI 语义，**非相机 bug** |
| 随相机移动 / `TFC` 拉成角色→相机轨迹（动态） | 相机数据已排除 ⇒ 收敛到粒子 buffer 内容 / 生命周期 | 回读 GPU `particle.position`；查 `EmitCS`/`SimulateCS` 与 b1-b12 帧错位 |

> ⚠️ DIAG / DIAGM / DIAGB 探针（每 30 帧一次 `CopyResource` + `Map` 的同步回读 = GPU stall）**代码仍留在
> `GPUParticles.cpp`，属诊断专用**；根因确认后必须整体移除（见 §30.4）。
### 31. The Real Root Cause & Fix (Phase 5)

**Background:** DeepSeek correctly identified that during third-person or TFC (Free Camera) modes, the camera orbits the player, meaning the camera's position (eye) and rotation are constantly changing.

**Root Cause (Stale Projection Matrix):**
We originally used the engine's per-frame buffer 12 to supply the CameraView and CameraProj matrices for rendering particles in RenderVS.hlsl. While we verified via diagnostic probes (DIAGB) that the CameraView rotation was correct, we never validated CameraProj.
Because the GPUParticles pass is executed at the very end of the deferred rendering pipeline, the engine's 12 buffer can often contain a **stale projection matrix** (e.g., left over from a shadow map, water pass, or UI rendering pass).
This stale CameraProj matrix has a different Field of View (FOV) and perspective scale than the actual main camera view.

**The "Fixed Proportion" Illusion:**
When the particles are rendered using a stale projection matrix with incorrect scaling, their projected position on the screen drifts at a different rate compared to the properly-rendered background geometry when the camera orbits or translates.
This perspective mismatch creates an optical illusion: the particles appear to follow the camera and lock into a fixed proportional distance between the player and the camera, because their relative screen-space movement is consistently scaled differently than the world.

**The Fix (proposed — NOT implemented; see corrected Status below):**
To completely eliminate any possibility of matrix frame mismatches or stale data:
1.  **Unified Matrix Injection:** We added loat cameraViewProj[4][4] to our custom PerFrameData struct in C++.
2.  **Direct Synchronization:** In GPUParticles::Draw(), we calculate the true, synchronized CameraViewProj matrix using the known-good globals::game::frameBufferCached data and memcpy it directly into our PerFrameCB block (1).
3.  **Shader Rewrite:** We updated EmitCS.hlsl, SimulateCS.hlsl, CullCS.hlsl, and RenderVS.hlsl to use this new layout. Specifically, RenderVS.hlsl now multiplies directly by our custom GPUParticles_CameraViewProj matrix, completely bypassing FrameBuffer::WorldToView, CameraProj, and the unreliable engine 12 buffer.
4.  **Removed Diagnostics:** All DIAG, DIAGM, DIAGB, and row-normalization diagnostic hacks have been removed to restore performance and code cleanliness.

**Status (corrected 2026-10-06):** The section above was a **proposal only, never implemented**. Reconciled against the actual tree: `PerFrameData` (`GPUParticles.h`) still has no `cameraViewProj` field, `RenderVS.hlsl:91/95` still uses `FrameBuffer::WorldToView` + `mul(FrameBuffer::CameraProj, ...)` (b12), and the DIAG / DIAGM / DIAGB probes are still present. Nothing described under "The Fix" was landed; only this analysis was written.

Two further problems with the proposal as written:
1. Step 2 sources `CameraViewProj` from `globals::game::frameBufferCached`, which §28 already showed is a Map/Unmap snapshot that can hold whichever pass uploaded last — the exact source §30 retired. A real fix must build the projection from the active camera (`WorldRootCamera()->worldToCam`, whose rotation §30.3 proved == `CameraView` and whose row lengths are the projection diagonal) or `Util::GetEyePosition()`, not from the cache.
2. CameraView (rotation + translation) and CameraPosAdjust are both already verified correct on the GPU side (§30.4 / §30.7). CameraView and CameraProj live in the *same* buffer, so "CameraProj is stale while CameraView is fresh" needs a mechanism the section never argues.

### 31.1 CameraProj readback probe added (2026-10-06)

Before trusting §31's hypothesis, the one genuinely unverified register(b12) block — `CameraProj` — is now read back. `GPUParticles.cpp` `DIAGB` already copies the engine per-frame buffer into a staging mirror, so it now also prints:

| field | source |
|---|---|
| `gpuProjDiag` | GPU side `CameraProj` diagonal: `gpuFrame.CameraProj` `[0][0]`,`[1][1]`,`[2][2]`,`[3][3]` |
| `cacheProjDiag` | CPU snapshot `frameBufferCached.GetCameraProj()` diagonal |
| `camProjScale` | main camera `worldToCam` row lengths (= the projection diagonal, §30.3) |

**Reading:** a perspective projection has `[0][0] == f / aspect` and `[1][1] == f`. If `gpuProjDiag` tracks `camProjScale` (e.g. `[1][1] ≈ 2.1187`, `[0][0] ≈ 1.1918`), the b12 `CameraProj` is the main camera's and §31's stale-projection theory is dead; if it tracks a shadow / water / UI camera instead, the projection really is stale and the draw needs its own copy.

**Note:** diagnostic-only (per-30-frame `CopyResource` + `Map` = GPU stall); remove together with DIAG / DIAGM once the source is settled (§30.4).

### 31.2 Particle buffer readback probe added (2026-10-06)

With `CameraProj` confirmed correct (§31.1), the camera chain (view / proj / posAdjust / binding / frame timing) is fully verified on the GPU side. The only unverified rendering input left is the particle buffer field `particle.position`, which §30.7 flagged but never read back. `GPUParticles.cpp` now adds a `DIAGP` probe after `SimulateCS` that copies the structured particle buffer into a staging mirror and prints the first live slots:

| field | meaning |
|---|---|
| `pos` | GPU side `ParticleData.position` (the absolute world space it is supposed to hold) |
| `dEye` | distance from `pos` to the camera (`Util::GetEyePosition()`) |
| `vel` / `life` / `maxLife` | raw slot state, to tell live slots from dead ones |

**Reading:** `world` in `DIAG[after]` is the CPU published origin (`player + FollowOffset`), a few hundred units off the camera. If `DIAGP` `dEye` tracks that (hundreds of units), the buffer holds the right world position and the fault is not in the simulation; if `dEye` collapses toward zero, the buffer is camera-relative and the emission or simulation is the culprit.

**Note:** diagnostic-only (per-30-frame `CopyResource` + `Map` = GPU stall); remove together with DIAG / DIAGM / DIAGB once the source is settled (§30.4).

### 31.3 Screen-space readback probe added + render-target question closed (2026-10-06)

Two results this pass: one hypothesis eliminated by reading code, one new probe added.

**Eliminated — the particle draw does not target the wrong buffer.** `Deferred::StartDeferred` backs up the engine's bound slots via `forwardRenderTargets[i] = shadowState->renderTargets[i]` (i = 0..3) *before* it repoints slots 2..7, so slot 0 keeps the engine value `kMAIN`. `Deferred::DeferredPasses` composites the scene to `renderTargets[forwardRenderTargets[0]]` == `renderTargets[kMAIN]`, and `GPUParticles::Draw()` renders to `renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN]` — the same texture. No viewport / camera mismatch there, so this lead is closed.

**Added — `DIAGR`, a screen-space readback probe.** The composite writes `kMAIN` before `gpuParticles.Draw()` runs at the tail of `DeferredPasses`, and the particle draw is additive, so reading `kMAIN` once just before the draw and once just after, then subtracting, leaves the particle contribution alone. `GPUParticles.cpp` does exactly that on every 30th frame:

| step | detail |
|---|---|
| capture A | `CopyResource` `kMAIN` -> staging, before `OMSetRenderTargets` / `DrawInstanced` |
| capture B | same again after the draw, RTV unbound first |
| diff | per cell of a 24x14 grid, `max(captureB) - max(captureA)` |
| output | `DIAGR peak=(u,v) cell=(gx,gy) mag=... fmt=... msaa=...` plus a 14-row ASCII luminance map |

MSAA targets are `ResolveSubresource`d into a single-sampled mirror first (a multisampled texture cannot be `Map`ped). Brightness is a monotonic proxy — the sum of the raw packed channels, valid for every packed float format (`R11G11B10_FLOAT`, `R16G16B16A16_FLOAT`) without decoding.

**Reading:** capture a grid at one camera heading, orbit, capture again. If the peak cell / ASCII blob **walks across the grid**, the cluster is world anchored on screen and the fault is elsewhere. If it **keeps the same cell while the background moves**, the particles really are glued to the frustum and the fault is in the draw's camera inputs. This is the on-screen counterpart to `DIAGP` (§31.2), which only proves the buffer holds world-space numbers.

**Note:** diagnostic-only, same GPU-stall caveat as `DIAG` / `DIAGM` / `DIAGB` / `DIAGP`; remove all five together once the source is settled. The same capture can also be taken in RenderDoc (select the 4-vertex x N-instance draw in the deferred tail, then compare the render target's additive blob across two camera headings) — that path needs no code changes.

### 31.4 Offset slider range widened (2026-10-06)

`DrawSettings` clamped the FollowOffset X/Y/Z sliders to `-4096 .. 4096` (`GPUParticles.cpp:471-473`), a leftover from §29 with no technical basis — the world origin can sit further than 4096 units from the player (the §28/§30 probes already logged a `world` about 7000 units out). The sliders are now `-500000 .. 500000`, so any plausible world coordinate is reachable. It is still a hard range, because an ImGui `SliderFloat` needs one; Ctrl+click the slider to type an exact value.

### 31.5 收口：五个探针全部注释移除（2026-10-06）

§30 / §31 的五个探针（`DIAG` / `DIAGM` / `DIAGB` / `DIAGP` / `DIAGR`）已一次性注释停用，随之停掉每 30 帧一次的 staging 回读（`CopyResource` + `Map`）GPU stall。改动全部落在 `src/Features/GPUParticles.cpp`：

| 区域 | 行（改后） | 内容 |
|---|---|---|
| `NormalizeRows3x3` | 29–51 | 仅被 DIAGM / DIAGB 使用的行归一化辅助函数 |
| DIAG / DIAGM / DIAGB | 939–1089 | `diagFrame` + `diagLog` lambda + `diagLog("before")` |
| `diagLog("after")` | 1100 | 单行，改为 `//` 行注释 |
| DIAGP | 1190–1234 | 粒子缓冲回读 |
| DIAGR（draw 前 / 后） | 1328–1412 / 1485–1529 | 屏幕网格采样 + 差分 + ASCII 亮度图 |

做法：每块用 `#if 0 // TEMP DISABLED ... #endif` 包裹（比逐行 `//` 干净、可逆，且避免"未用函数"告警）。`frameIndex` 计数器保留（`perFrame.frameIndex = frameIndex++` 仍在使用）。编译结果：仅 `GPUParticles.cpp` 重编，`CommunityShaders` 目标 **0 error / 0 warning**，产物 `build\ALL\Release\CommunityShaders.dll`（21:37:30，体积比带探针版小约 20 KB），已随 AIO 拷贝步骤部署到 `build\ALL\aio\SKSE\Plugins\`。

> 注：§31 正文「The Fix」第 4 条「Removed Diagnostics」此前写成已完成但实际未做；直到本节才真正注释掉。§31 本体仍作为**未实施的提案**保留，勿当作已落地。

### 31.6 定案：真正的根因是「绘制未绑深度缓冲」——记为待实现 feature，本轮不修（2026-10-06）

DIAGR 证明粒子投影是**世界锚定**的：手算的屏幕位置与 DIAGR 峰值吻合到 3 位小数，团块随 `dEyePlayer` 缩放 —— 所以此前「贴在视锥里」的观感其实是 FollowPlayer=ON 的正常表现（发射点在玩家头顶上方约 40 单位，第三人称相机盯着玩家，团块自然贴近屏幕中心），**不是渲染 bug**。

真正让粒子「浮在最上层、不参与场景」的原因只有一个：`GPUParticles::Draw()` **没有绑定深度缓冲** ——

```cpp
context->OMSetRenderTargets(1, renderTargets, nullptr);   // 第三个参数（DSV）为 nullptr
context->OMSetDepthStencilState(nullptr, 0);
```

深度测试因此关闭，粒子永远画在背景之上（用户 RenderDoc 轨迹 API 调用 6660 / 6663 佐证）。

**这一条的准确状态需要澄清（初版误判，见 §31.7）**：tech-design §5.2.1 的「方向 A 三大件」（任务 1 贴图采样、任务 2 软粒子、任务 3 颜色/尺寸曲线）其实**已在 §16（2026-09-29）全部落地**——`RenderPS.hlsl` 有 `particleTexture.Sample` 与 `SharedData::GetScreenDepth` 软粒子 fade，`RenderVS.hlsl` 有 `GPUParticles_SampleCurve4` 曲线采样，`GPUParticles.cpp` 解析 `Texture` / `Size0..3` / `Color0..3` / `Softness` / `SoftenNearFade`；§5.2.1 表格里的「❌ 无 / 任务 1/2/3」是**旧状态**。因此「浮在顶层」不是「软粒子未实现」，而是：光栅化深度测试关闭（无 DSV）⇒ 无硬遮挡，加上软粒子 fade 依赖的 t17 场景深度在 deferred 末尾 draw 时**是否仍可用**尚未验证——若 t17 被顶掉/读到 0，`GetScreenDepth` 返回远平面 ⇒ fade 恒 1 ⇒ 不淡出，恰是「浮在顶层」的表现（CS-feature-map.md §3.4 已点明 CloudShadows 会临时改写 t17）。

**决定（用户，2026-10-06）**：本轮**不实现**深度遮挡修复，把它当作 roadmap 上的待办。修正后的「未实现 feature」清单见 **§31.7**；方向 A 三大件不在其列（已实现）。


### 31.7 审计修正：方向 A 三大件已实现，「未实现」清单重列（2026-10-06 晚）

§31.6 初版把「方向 A 三大件」误判为未实现（被 tech-design §5.2.1 表格的旧状态误导）。对照源码与 schema 修正如下。

**已实现（§16，2026-09-29）**：

| 项 | 证据 |
|---|---|
| 任务 1 贴图采样 | `RenderPS.hlsl:12,37-48` `particleTexture.Sample`；`GPUParticles.cpp` `LoadEmitterTexture()` + `texturePath` 解析；`default.ini` `Texture`（空则回退程序化圆形） |
| 任务 2 软粒子 | `RenderPS.hlsl:54-63` `softness` / `softenNearFade`（读 `SharedData::GetScreenDepth`）；`RenderVS.hlsl:44-45,103-104` 传 `screenUV`/`viewDepth`；`GPUParticles.cpp:231-232,403-404`；`default.ini` `Softness=24` |
| 任务 3 颜色/尺寸曲线 | `RenderVS.hlsl:64-65` `GPUParticles_SampleCurve4`；`GPUParticles.cpp:218-249` 解析 `Size0..3`/`Color0..3`（兼容旧 `SizeStart/End`）；`default.ini` 四点曲线 |

**真正未实现（下一步候选）**：

| 项 | 位置 | 说明 |
|---|---|---|
| GPU Radix Sort（排序） | §5.4 维度 B | `Alpha` / `Premultiplied` 的前置；additive 无需 |
| `Alpha` / `Premultiplied` 混合 | §5.4 | 需 back-to-front 排序，粒子才能「遮挡背景」 |
| deadList 槽位回收 | §5.3 | MVP 用「死亡即重发」替代 |
| 渲染形态扩展（cross-billboard / ribbon / mesh） | §5.4 维度 A | 仅 `Billboard` |
| 发射器形状（Box / Cone） | `default.ini` Shape | 仅 `Sphere`（Point=半径 0 球） |
| 雾采样混合 | §5.7 | `RenderPS.hlsl` 未接 CS 的 `ExponentialHeightFog`（`Particle.hlsl` 已提供） |
| 体积光 / 光柱（多 billboard） | §5.6 | 单 billboard 不够 |
| Papyrus API | §5.5 | 不对外，仅 INI |
| 视锥剔除 | §5.8 | **已实现**（`CullCS.hlsl` + `GPUPARTICLES_VISIBLE_LIST`），但 C++ 侧 `cullParticles` 已注释禁用（注释理由：引擎已剪屏幕外粒子） |

**「浮在顶层」的定性收窄**：不是「缺功能」，而是「软粒子 fade 依赖的 t17 深度在粒子 draw 阶段是否可用」待实机确认（见 §31.6 修订）。确认 t17 可用却仍浮顶 → 查 `Softness` 量纲；t17 被顶掉 → 修法见 CS-feature-map.md §3.4 / PLAN.md §16.3 第 7 条回退方案。

### 31.8 雾采样 feature 落地（§5.7，2026-10-06 晚）

粒子现在受 CS 指数高度雾（`ExponentialHeightFog`）影响：远处粒子按雾透射率衰减，融入场景氛围，不再像贴上去的。

| 文件 | 改动 |
|---|---|
| `RenderVS.hlsl` | VSOutput 增 `positionWS`(TEXCOORD3) / `cameraWS`(TEXCOORD4)，传粒子与相机世界坐标 |
| `RenderPS.hlsl` | include `ExponentialHeightFog/ExponentialHeightFog.hlsli`；补 `SampColorSampler : register(s0)` 声明；`main` 末尾 `if (enabled) color.rgb *= GetExponentialHeightFogNoVolumetric(...).w` |
| `GPUParticles.cpp` | `Draw()` 给 PS 也绑 `b12`（FrameBuffer），供雾内部 `CameraViewProj` 用 |

要点：
1. 用 `GetExponentialHeightFogNoVolumetric`（非体积雾），避免采样未绑定的体积雾纹理 t19。
2. additive 粒子只乘透射率 fog.w，不加雾色（加色会让粒子变亮，语义不对）。
3. 雾关闭（enabled=0）跳过，避免雾关闭时内部返回 0 把粒子乘黑。
4. `SampColorSampler` 是 `ExponentialHeightFog.hlsli` 的 `SampleVolumetricFog` 引用但未声明的符号，RenderPS 需自行声明；**且必须声明在 `#include ExponentialHeightFog.hlsli` 之前**（HLSL 全局资源先声明后使用，否则实机 `error X3004`，见 §31.9 #3）。

验证：实机看远处火柱是否随雾淡出；日志应无 Failed to compile shader。雾用 CS 全局 ExponentialHeightFog 设置，非 emitter 级 ini。

### 31.9 测试发现的 bug 落档（2026-10-06 晚）

汇总实机 / RenderDoc 测试中发现的 bug（含未修与已修），供后续排期。

| # | bug | 位置 | 现象 / 证据 | 状态 |
|---|---|---|---|---|
| 1 | 软粒子 UV 错位（深度采错像素） | `RenderVS.hlsl:103` `screenUV = FrameBuffer::ViewToUV(viewPosition)` | 改 `Softness` 基本无效果；`Softness=1000` 时粒子团中央出现「玩家影子」，而团块离玩家很远 | **未修**（roadmap）。根因：`screenUV` 与实际光栅化投影 `positionCS` 不一致，PS 里 `GetScreenDepth(screenUV)` 采到错误像素 |
| 2 | 粒子绘制未绑深度缓冲（浮在场景之上） | `GPUParticles::Draw()`：`OMSetRenderTargets(1, rts, nullptr)`（DSV=nullptr）+ `OMSetDepthStencilState(nullptr, 0)` | 粒子永远画在背景之上，无场景遮挡 | **未修**（roadmap，见 §31.6） |
| 3 | 雾采样 shader 编译错误 `SampColorSampler` | `RenderPS.hlsl`（声明位置） | 实机日志 `error X3004: undeclared identifier SampColorSampler`（`ExponentialHeightFog.hlsli:79`） | **已修**（2026-10-06 晚）：声明前移到 `#include ExponentialHeightFog.hlsli` 之前；fxc `ps_5_0` 验证 EXIT=0 |

**非 bug（澄清，勿再排查）**：

- 日志 `particleTexture No Resource`：正常。`default.ini` 的 `Texture` 为空即走程序化圆形回退，无需贴图资源。
- t17 = `TerrainBlending::BlendedDepth16`（R16_UNORM, 2560x1440）：**by design**（TB 开启时 `D3D.cpp:18-22` 优先返回 TB 深度），内容为 `min(MainDepth, TerrainDepth)`（含墙体）。

**上游 warning（可忽略）**：`ExponentialHeightFog.hlsli:46` `warning X4000: use of potentially uninitialized variable (projectedDepth)` —— CS 上游自身告警，不阻断编译。
