# AGENTS.md

上古卷轴5 GPU 粒子系统 —— 在 Community Shaders 1.9.0 fork 上实现的 `GPUParticles` 图形 feature（基础设施/框架类 mod，供其他 mod 作者填充内容）。

本文件是给 AI agent 看的项目定义。**上游 CS 的通用开发约定见 [`CommunityShaders/.claude/CLAUDE.md`](./CommunityShaders/.claude/CLAUDE.md)**（38KB，含 feature 生命周期、注册 5 步、资源命名、i18n、提交规范、发布分支模型）——本文件只做**提纯 + 本项目增量**，不重复搬运。

---

## 1. 工作边界（用户划定的硬约束，先读这条）

> 除下述单文件只读例外，唯一工作范围 = `D:\Documents\SSEMod\NewMod\`。

| 范围内                                                                                  | 范围外（不介入、不代劳、不擅自改动）                                                                        |
| --------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------- |
| `CommunityShaders\` 内的 `src\`、`features\GPUParticles\`（C++/HLSL/ini）及配套构建配置 | Mod Organizer 2 的一切：`mods\`、`profiles\<profile>\modlist.txt`、`ModOrganizer.ini`；mod 的增删/启用/排序 |
| configure / build / 产物生成（`CommunityShaders\build\<preset>\`）                      | 把产物装进 MO2 或游戏目录（部署动作本身）                                                                   |
| 打包成可部署形态（`build\ALL\gpuparticles-addon\`）+ `tools\*.bat`                      | 游戏启动与实机测试；除下述例外以外的运行期日志                                                              |
| `docs\` 全目录                                                                          | 实机环境判断：当前启用了哪些 mod、基础 CS 用哪个版本                                                        |
| `extern\`（**只读**：查 API / 对照上游，**不改、不编译**）                              |                                                                                                             |

- **运行期日志只读例外**：用户要求查本项目的实机日志时，直接只读 `D:\Documents\My Games\Skyrim Special Edition\SKSE\CommunityShaders.log` 中与当前排查相关的内容，无需用户先复制到工作区。不扫描该目录、不读取其他文件、不修改日志；此例外不授权启动游戏、代跑实机测试、部署或操作 MO2。
- **需要实机验证的**：说明「怎么验证」和「期望看到什么」，由用户执行；依据用户回报或上述只读日志分析，不代跑。
- **先说功能实际状态**：用户问功能为什么没效果时，第一句区分「还没实现／只有原型、未接入该版本」「已实现但被哪个配置关闭」「已接入但故障／尚未实测」。不存在可用开关就直说；不要把未接入写成「没启用」，也不要只报诊断代号或测试数量。交付诊断包时先说明它是否改变实际游戏行为、用户该不该看到效果；离线通过不是实机生效。
- **疑似 MO2 侧问题**：只在文档里说明（现象 + 建议），**不动手改**。
- 历史上曾直接改 MO2 环境（覆盖 mod 目录、新建 `GPUParticles-Addon`、备份 `modlist.txt`），这是越界，已记录在 `docs/PLAN.md` §15.4，**不再复现**。

## 2. 目录结构

```
D:\Documents\SSEMod\NewMod\
├── CommunityShaders\      CS 1.9.0 fork（工作副本）——代码、shader、编译都在这里
├── extern\                NTFS Junction → D:\Documents\SSEMod\extern\ ——只读参考
├── tools\                 本项目的构建/校验包装脚本（8 个 .bat）
├── docs\                  文档中心（总纲 / design / reference / issues 四层）
└── skse-clibng-template\  脚手架，当前未用
```

> ⚠️ **两个 `tools\` 目录，别搞混**：
> - `tools\`（仓库根）= **本项目**的 8 个 `.bat` 包装脚本，构建与校验都从这里进。
> - `CommunityShaders\tools\` = **上游 CS** 的 Python/PowerShell 工具（`extract-i18n.py`、`sort-i18n.py`、`feature_version_audit.py`、`verify-shader-refactor.ps1` 等）。调用时写全路径 `CommunityShaders\tools\...`，否则在根目录会找不到。

- `CommunityShaders\` **不带 `.git`**（纯拷贝），因此 `CMakeLists.txt` 的 `git describe` 会命中本仓库，`Build version` 显示 NewMod 的短 hash（如 `f41b00f-dirty`）——**属预期**，仅影响版本字符串。
- fork 与 `extern\CommunityShaders` 的 `VERSION` 均为 **1.9.0**，无漂移；本项目 = 「上游 1.9.0 + GPUParticles feature」，任何行为差异都能直接与上游对照排查。

## 3. 构建与校验（本项目的实际门禁链）

从 `D:\Documents\SSEMod\NewMod\` 执行：

```bat
tools\cs-build-task.bat        rem 【主门禁】增量编译 CommunityShaders 目标，输出到控制台，看 TASK_BUILD_EXIT=
tools\cs-check-shaders.bat    rem 【HLSL 校验】fxc 逐 stage 检查 → 读 _shader-check.log 的 *_EXIT= 行
tools\cs-prepare-shaders.bat  rem 把工作区 .hlsl 打包进 build\ALL\aio（改了 shader 必须跑）
tools\cs-build-aio.bat        rem 产出完整部署树 build\ALL\aio\（前置：已跑过 cs-configure-all.bat）
tools\cs-build-gpuparticles-addon.bat   rem 从 aio\ 抽增量包 → build\ALL\gpuparticles-addon\（前置：已跑过 cs-build-aio.bat）
tools\cs-configure-all.bat    rem cmake -S . --preset=ALL（首次或预设变更时）
tools\cs-fetch-submodules.bat rem 按固定 commit 钉住拉取 extern/Streamline-DX12 与 FidelityFX-SDK
```

**依赖顺序**：`cs-configure-all.bat` → `cs-build-aio.bat` → `cs-build-gpuparticles-addon.bat`。
增量迭代只需 `cs-build-task.bat`（+ 改了 shader 就加 `cs-check-shaders.bat` / `cs-prepare-shaders.bat`）。

`cs-fetch-submodules.bat` 不是普通 `git submodule update`：它按**固定 SHA** 钉住 Streamline-DX12（`a9ed1f58…`）与 FidelityFX-SDK（`d3fc8bcd…`）并带重试，目的是拿到与本项目兼容的确定版本。**不要改成"拉最新分支"**，也不要在无必要时重跑它（会覆盖 extern 内的本地状态）。

**三条必须记住的门禁性质**：

1. **HLSL 错误不会让 C++ 构建失败**。CS 在运行时才编译 shader（`Util::CompileShader` / `ShaderCache`），一个 HLSL 笔误只会在进游戏后才炸 → 所以 `cs-check-shaders.bat` 是独立且不可省的一步。
2. **`cs-check-shaders.bat` 恒定 `exit /b 0`**。成败只看 `_shader-check.log` 里的 `RENDER_VS_EXIT=` / `RENDER_VS_CULLED_EXIT=` / `RENDER_VS_SORTED_EXIT=` / `RENDER_PS_EXIT=` / `RENDER_PS_PREMULTIPLIED_EXIT=` / `RENDER_PS_PROBE_EXIT=` / `RENDER_PS_SKYLIGHTING_EXIT=` / `RENDER_PS_PREMULTIPLIED_PROBE_EXIT=` / `SIMULATE_CS_EXIT=` / `EMIT_CS_EXIT=` / `CULL_CS_EXIT=` / `SORT_BUILD_CS_EXIT=` / `SORT_HISTOGRAM_CS_EXIT=` / `SORT_SCAN_CS_EXIT=` / `SORT_SCATTER_CS_EXIT=` 是否为 0（共 **15** 项）。脚本不覆盖 shader 打包。
3. **改了 `.hlsl` 不 `cs-prepare-shaders.bat` 就等于没改**。CS 目标的 POST_BUILD 只拷 DLL+PDB 进 `build\ALL\aio`，shader 不在 DLL 里。

`cs-build-task.bat` **不覆盖 shader 打包**；`cs-build-devfast.bat`（Ninja，`build\Dev-Fast`）**尚未 configure**，要用须先 `cmake -S . --preset=Dev-Fast`（需 vcpkg/代理，耗时长）。

**新增/删除一个 shader stage 时**：`cs-check-shaders.bat` 的 stage 列表要同步增删 fxc 调用，**并**同步 bump `features/GPUParticles/Shaders/Features/GPUParticles.ini` 的 `[Info] Version`（当前 `1-9-0`）——否则只升 DLL 的升级会「安静地少一个 shader」。

**新增一个 define 变体时**（例如为 Skylighting 多编一个 PS 变体）：打包出来的 shader 集合不变，**不需要** bump 版本，但**要**在 `cs-check-shaders.bat` 里加一条 fxc 调用 —— 否则那段 `#ifdef` 里的笔误只会在进游戏后才炸。

### 工具链

- VS **18 2026** Community；`cl.exe 14.50.35717`；Windows SDK `10.0.26100.0`；cmake `4.2.3-msvc3`；vcpkg = `C:\Program Files\Microsoft Visual Studio\18\Community\VC\vcpkg`
- 裸 `cl.exe` 调用前先初始化环境：
  `call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" && <命令>`
- **代理 `127.0.0.1:7890` 必需**：git 侧靠 `http.proxy` 配置项，vcpkg 侧靠 `HTTP_PROXY` / `HTTPS_PROXY` 环境变量，**两者缺一不可**。

### 预设（本 fork 的 `CommunityShaders\CMakePresets.json` 实况）

**configure presets**：`ALL`（继承 `skyrim`，SE+AE+VR 全开，**本项目默认**，产物 `build\ALL\`）/ `Dev-Fast`（继承 `skyrim-ninja`，Ninja + `/Od`）/ `ALL-DEBUG` / `PR` / `ALL-VS2022`。
基础预设：`common` / `vcpkg` / `win64` / `msvc` / `ninja` / `skyrim` / `skyrim-ninja`。

**build presets**：`Dev`（configure=ALL, target=**AIO**）/ `ALL`（target=Package-AIO-Manual）/ `Package` / `Shaders`（target=prepare_shaders）/ `Debug`（target=AIO）/ `Dev-Fast`（target=CommunityShaders）/ `PR` / `ALL-VS2022`。

> ⚠️ **上游 CLAUDE.md 里列的 `SE` / `AE` / `FLATRIM` / `ALL-TRACY` 预设，在本 fork 的 CMakePresets.json 中并不存在**——那是上游文档的描述，照着敲会直接报 preset not found。以本 fork 的实际文件为准。Tracy 走 `TRACY_SUPPORT` 这个 CMake cache 变量，不是独立预设。

## 4. 架构：CS feature 契约

`Feature` 生命周期（`src/Feature.h`）：
`Load → PostPostLoad（装 hook）→ DataLoaded → SetupResources（建 GPU 资源）→ EarlyPrepass / Prepass / ReflectionsPrepass（每帧）→ Reset`
另含 `DrawSettings`（ImGui）、`LoadSettings` / `SaveSettings` / `RestoreDefaultSettings`（JSON）。

**注册一个新 feature 的 5 步**（缺一不可）：
1. `src/Globals.h`：前向声明 + `extern` 到 `globals::features`
2. `src/Globals.cpp`：实例定义
3. `src/Feature.cpp` 的 `GetFeatureList()`：加指针
4. `features/<FeatureName>/`：shader 目录 + `Shaders/Features/<FeatureName>.ini`（+ 可选 `CORE` 标记文件）
5. 自定义渲染 pass：参考 `Effects11::DrawVolumetricRays`

**资源命名**：每个 D3D 资源必须 `Util::SetResourceName(ptr, "Feature::Name")`（规范实现在 `Utils/D3D.cpp`）。用 `Buffer.h` 的封装类型则把名字传给构造器，view 自动命名。**不要重复实现 GUID 或内联复制调用**——这是本仓库明确点名的 DRY 违规。

**i18n**：所有用户可见字符串走 `T("key", "English default")`；feature 内用 `TKEY(...)` + `I18N_KEY_PREFIX`。英文源在 `CommunityShaders\package\SKSE\Plugins\CommunityShaders\Translations\en.json`。新增后 `python CommunityShaders\tools\extract-i18n.py --write`；提 PR 前跑 `--check` / `--orphans` / `CommunityShaders\tools\sort-i18n.py --check`。

**feature 版本**：`[Info]` 里 `Version` 走语义化版本；`Alpha=True` / `Beta=True` / `Unreleased=True` 三旗标。`CommunityShaders\CMakeLists.txt` 与 `CommunityShaders\tools\feature_version_audit.py` 的旗标正则**必须保持同步**（两边都是行锚定）。

### 4.1 优先复用 Community Shaders（项目长期原则）

- **粒子要融入场景，不是屏幕叠加**：按粒子自身的世界位置接入引擎／CS 的渲染和交互。深度测试、软粒子是可见性；反弹要改变世界空间运动，先核查可复用的真实场景／碰撞数据，不把屏幕深度反推当默认方案，不把这条原型的门槛当整个功能的门槛。测试应验收实际接触行为，不能用深度捕获、配对或离线反投影通过代替。详见[技术设计](docs/design/tech-design.md#50-粒子是场景的一部分)。
- **先查 CS，后写自研实现**：新增或修改图形能力前，核对当前 fork 的 feature、公共 shader/include、资源绑定、帧生命周期和 `Utils`；已满足需求的能力直接复用，需要扩展时优先在现有公共入口增加窄适配，不并行复制一套投影、光照、过滤或状态管理系统。
- **复用以语义和契约兼容为前提**：明确区分“上游已有”“本 fork 扩展”“需要适配”“不能替代”，不能因名称相近就直接套用。必须保留坐标空间、开关门控、资源身份、失效中性值及各 pass 的采样/积分语义。
- **自研仅补缺口**：无法复用时写明缺失能力及最小扩展边界；跨消费者的共同逻辑集中在 CS 公共接口，feature 只拥有自身特有数据和生产算法，不在每个材质重复实现。
- **最小实现不等于最简功能**：最小化的是重复系统、独立维护面和不必要的新增机制，不是面向内容作者的通用表达能力。目标是嵌合到 CS 现有契约中，不能为了少改几行而把世界轴、朝向、尺寸或某个演示场景写死。
- **Mesh 的职责边界**：本 feature 负责粒子发射／模拟、实例状态、资产归一化和 GPU 几何生成／必要提交适配；不透明表面应优先接入 CS 既有材质、受光、阴影消费、深度与后续处理链路，只补实际输入合同的缺口。自定义 GPU draw 不等于获准另建一套不透明渲染管线；不能因复用了若干 BRDF／IBL／阴影函数，就宣称已经完成流程层嵌入。具体以 [Mesh 与 CS 的职责边界](docs/design/mesh-particles.md#11-mesh-与-cs-的职责边界)为准。
- **Mesh 现状不倒推为目标**：`1-20-1` 的晚期自绘、私有 Opaque 深度和手工受光是迁移前历史，不是长期约束；`1-21-0` 已改接原生 Lighting／八 MRT／主深度及后续消费者，`1-21-1` 修正未使用贴图数组被误拒。2026-11-22 用户确认“看起来没什么问题了，把mesh粒子落档吧”，**当前已测环境实机视觉验收完成**，见[实机记录与保留边界](docs/issues/mesh-particles.md)；各版本整合门禁与交付身份见[Mesh 交付索引](docs/design/mesh-particles.md#12-当前交付与关联)。保留真实插入时机、材质／资源／坐标与帧域、深度／法线及运动信息、生产消费和失败恢复的证明要求；不假造“传入 NIF 即由 CS 自动渲染”的接口，不将必要适配扩大为独立渲染体系。旧 Additive／Alpha／Premultiplied 的混合、排序和淡出必须保留；用户当前画面验收不扩为完整G0／G6矩阵、真实引擎寿命、性能或VR均已通过，也不将历史离线PASS冒充本次重跑。
- **按通用语义拆分，按实际需求落地**：区分几何形态、姿态来源、尺寸与材质/受光；共同能力集中在合适的既有层，形态只补自身几何差异。面向当前可证明的跨形态需求设计，不为未来 Ribbon/Mesh 提前造万能框架，也不把粒子私有行为无差别提升为 CS 公共服务。
- **紧凑数据是优化约束，不是功能裁剪理由**：优先复用发射器常量、已有粒子状态和稳定可推导数据；仅确需逐粒子持久化的状态才进入粒子结构。改变布局前须论证表达需求、生命周期、CPU/HLSL 字段一致性和带宽/显存成本；未经明确同意不扩大当前 64B 粒子结构，不擅自挪用 padding。
- **沙漏型表驱动架构（禁止双轨旁路）**：遵循 [`.agents/skills/hourglass-table-driven-architecture/SKILL.md`](./.agents/skills/hourglass-table-driven-architecture/SKILL.md)——窄核定长（不扩 64B 主粒子）、侧车靠页表 O(1) 寻址、静态与动态统一逻辑 ID（冷热分离 + 纯时钟 `Draining` 无回读）、模拟按形态分桶合批、排序与绘制强制归一为唯一主干，并对所有 `1→N` 扇出实施双重硬上限。严禁为新需求另建阉割版平行渲染旁路；详见 [统一实例数据接口设计](docs/design/unified-instance-pipeline.md)。
- **L4 的不可替代部分**：保留真实密度的体积消光、按接收深度重建的 τ 前缀和 `T = exp(-τ)`。CS 的不透明深度/VSM moments、天气云 cubemap 不等价于局部三维介质，禁止为了接入方便降级成不透明代理或把 τ/T 塞进深度矩。
- **L4 的消费接入原则**：复用现有太阳矩阵来源与 CS 阴影/受光链路；新增显式 opt-in 的公共组合入口，旧入口默认 native-only。太阳直射只乘一次 T，环境/IBL/发光/局部光不受影响；保留水面与体积路径分离、散射专用权重及 EHF 已接受的时间降噪，不把 T 隐式加入 `GetWorldShadow()`。
- **重构不偷换质量目标**：接口收敛不等于硬边修复或真实软阴影，不借重构擅自改投影覆盖、分辨率、质量参数或预算。新增过滤须独立验证介质语义、边界和成本；移植 CS 的过滤骨架不等于其深度算法可直接复用。
- **验收依据**：以实际 shader 数值、生产/消费回归、故障负对照和资源/字节码保护检查证明兼容；不以源码字符串或“调用了 CS 函数”代替行为验证。必要的实机与 GPU 性能由用户执行，不提前声称通过。
- **Debug View 必须严格单通道隔离**：任何 Debug View 只能保留被调试的那一个通道，画面其余一切一律清黑/屏蔽——进入 Debug View 时须将主颜色缓冲清为纯黑 `(0, 0, 0, 1)`，跳过非目标渲染 pass（如 Volume / 非目标 Mesh），且目标 shader 必须绕过所有无关项（基础贴图 RGB、颜色曲线/tint RGB、太阳光、环境光/IBL、自发光、雾、T5 Bounce 等），仅输出被调试的纯通道值（仅保留精灵轮廓覆盖与深度遮挡）。例如 `Proxy Irradiance Only` 画面中只应有纯 `Proxy Irradiance`，其余地方全部为黑。

具体 L4 契约见[透射场生产设计](docs/design/l4-transmittance-production-plan.md)与[消费接入设计](docs/design/l4-transmittance-consumption-plan.md)；CS 能力事实见[能力对照](docs/reference/CS-feature-map.md)。

## 5. 架构：GPUParticles 本体

代码：`src/Features/GPUParticles.{h,cpp}`（C++ 侧约 90KB + 240KB）
Shader：`features/GPUParticles/Shaders/GPUParticles/` —— `EmitCS.hlsl` / `SimulateCS.hlsl` / `CullCS.hlsl` / `RenderVS.hlsl` / `RenderPS.hlsl` / `GPUParticles.hlsli` / `Sort{Build,Histogram,Scan,Scatter}CS.hlsl` + `SortCommon.hlsli`
配置：`package/SKSE/Plugins/GPUParticles/Emitters/*.ini`（内容接口，**配置优先**；Papyrus 仅开发者层，对普通用户屏蔽）。注意：INI 中 `[Appearance]` 的 `Color0..3` / `ColorStart` / `ColorEnd` 使用 **0–255 RGBA**（如 `255, 200, 120, 255`），**不是 0–1**；只有 `[Material]` 的 `BaseColor` / `EmissionColor` 才是 0–1 线性 RGB。

**5 阶段流水线**：① 发射 → ② 模拟(+死亡回收) → ③ 剔除（已停用）→ ④ 排序（**alpha / premultiplied 需要**，additive 跳过）→ ⑤ 渲染。
①~③ 是 compute，④ 可选，⑤ 是 draw。

**两级数据分离**（铁律）：
- Per-Particle（`StructuredBuffer`，高频读写，**越紧越好**）：裸 `float3` 占 12B，结构约 64B。
- Per-Emitter（`ConstantBuffer`，只读）：**constant buffer 打包规则**——成员不跨 16B 行，`float3`+`float` 恰好填满一行。
- **`src/Features/GPUParticles.h`（C++）与 `GPUParticles.hlsli`（HLSL）必须逐字段一致。** `STATIC_ASSERT_ALIGNAS_16` **只校验总大小**，字段顺序写错它不报错——症状是「参数看起来乱掉」的诡异现象。
- 粒子只存 `emitterIndex`，**绝不把发射器常量塞进每粒子结构**（既浪费 VRAM 又浪费带宽）。

**渲染组（2026-10-23 方案 B）**：alpha 跨发射器全局排序已落地。
- **组 = （混合模式 × 深度状态）**。一次 draw 只能绑一套状态，所以只有同意组的发射器才能合批。`Additive` 顺序无关，**不成组**，保持逐发射器 draw。
- 组内**共享一份直方图与一份每桶计数器** ⇒ 粒子在**同一张列表**里按深度交错（不再是「一个发射器整块盖住另一个」）。发射器在组内的起点是 `EmitterData::groupParams.x`（= `EmitterDefinition::groupEntryBase`）。
- 排序缓冲按**最大组**分配（不是最大发射器）：1M 池单组时三张列表约 12 MB VRAM。
- 组级 draw 没有「当前发射器」⇒ 每发射器参数放**第三个容器** `EmitterRenderData`（`StructuredBuffer`，192B，按 `emitterIndex` 索引，**成员全是 float4/uint4**，所以 cbuffer 与 structured buffer 布局一致、可被 `static_assert` 钉死）。精灵贴图放**一张 `Texture2DArray`**（每个 DDS 一个切片）。
- 绘制顺序：**additive 先，alpha 组后**（两种混合模式无法互排，这是决策不是计算结果）。
- 详见 `docs/design/depth-sorting.md`。

**死亡回收**：一帧延迟 freelist，天然避开同帧 append/consume 竞争。
`帧 N：Consume(上一帧 deadList) → 发射 → 模拟(死亡 Append) → 剔除 → 渲染`
只把 `size` 设 0 而不回收槽位 → **buffer 必被逐步打满**，这是必须避免的经典陷阱。

**混合模式**：Additive / Premultiplied / **Alpha 均可用**（2026-10-22 落地）。后两者需要**按相机距离分桶的 D3D11 计数排序**（自研，非 FFX Parallel Sort —— 它没有 DX11 后端），排序粒度 = **每渲染组**（2026-10-23 从「每发射器」升级为跨发射器全局排序）。见 `docs/design/depth-sorting.md`。

**视锥剔除（`CullCS.hlsl`）已实现但整块停用**（2026-10-18 实机结论）：引擎/CS 自身剔除 + 硬件深度测试已覆盖可见性，自建剔除无收益，且开启时 `Upscaling::EncodeTexture` 计时出现未解释的累积。代码保留但注释掉——**不要"顺手启用"**。

## 6. 已闭合的坑（勿复现）

1. **每帧 `Reset()` 重建资源 + 重编译 3 个 shader** → 56-57 fps 掉到 13-14 fps。根因：CS 在 `Present` hook 里每帧调 `GPUParticles::Reset()`。修复后实机 55-56 fps、日志零 `Failed to compile shader`。见 `docs/issues/performance.md`。
2. **粒子相对地形漂移** → 根因：粒子 pass 自设视口（NDC→像素）。改用引擎当前视口后位置正确。见 `docs/issues/camera-space-saga.md` §40。
3. **粒子 position 必须全程绝对世界坐标** —— 相机相对空间会跨帧漂移。
4. **VS 阶段 `register(b12)` 的相机位置不可靠** → 改取 renderer shadow state 的眼睛位置。
5. **只发 DLL 不发 CS 数据包** → 游戏内 shader 编译失败。打包形态是「CS 增量 addon」，交付物只到 `build\ALL\gpuparticles-addon\` + 打包脚本。
6. **`ExponentialHeightFog` 的 `.w` 是「雾浓度」不是「透射率」** —— 引擎自己的 shader 用它当 lerp 因子往雾色混（`lerp(color, fogColor, fog.w)`），透射率是 `1 - fog.w`。写成 `color.rgb *= fog.w` 会把雾**做反**：晴天（浓度≈0）把粒子乘黑，而 alpha 不变 ⇒ alpha 模式在场景里挖黑洞。正确写法 `color *= 1.0f - fog.w`（整个精灵一起缩放）。见 `docs/issues/blending-modes.md` §3.4。
7. **alpha 混合只能把场景压向贴图，不能提亮** —— 合成结果永远落在 `dst` 与 `src` 之间。贴图颜色比背景暗时，粒子区域必然更暗，半透明边缘读作「发黑」。这不是缺陷，换 blend mode 不解决；要么给 alpha 粒子用亮度不低于背景的颜色，要么改 `Additive`。见 `docs/issues/blending-modes.md` §3.1。
8. **`Premultiplied` 与 `Alpha` 对直 alpha 贴图逐像素等价** —— premultiplied 变体的 PS 输出 `src·src.a` 配 `ONE/INV_SRC_ALPHA`，代回公式与 `SRC_ALPHA/INV_SRC_ALPHA` 是同一个表达式。别再宣传「premultiplied 无 halo」。
9. **`CopySubresourceRegion` 不能把 `Texture2D` 写进 `Texture2DArray` 的指定切片** —— 实测它只写 slice 0，其余切片留空。往数组切片里写数据只能用 `UpdateSubresource` + `D3D11CalcSubresource(mip, slice, mipLevels)`（本机 SDK 是 **3 参数**）。另：压缩 2DArray 的 staging 读回，切片步长是 `DepthPitch` 而不是 `rowPitch × blocksY`——用后者会读错并误判「写入错位」。探针：`%TEMP%\gpuparticles_array_probe\`。
10. **`Buffer.h` 的 `StructuredBuffer::Update` 无条件 `Map(D3D11_MAP_WRITE_DISCARD)`** —— D3D11 只允许这样打开**为 CPU 写入而建**的缓冲（`D3D11_USAGE_DYNAMIC` + `D3D11_CPU_ACCESS_WRITE`）。对 `D3D11_USAGE_DEFAULT` 缓冲 Map 返回 `E_INVALIDARG`，`DX::ThrowIfFailed` 抛 `com_exception`，而 `Draw()` 里没有 catch ⇒ 异常逃逸 ⇒ `std::terminate` ⇒ **进存档即闪退**（2026-10-23 实机踩中）。**凡是每帧由 CPU 写的结构化缓冲，一律建成 `DYNAMIC + CPU_ACCESS_WRITE`**，并且上传语句自己包 try/catch，失败降级成「不画」而不是崩游戏。见 `docs/issues/texture-array.md` §2。
11. **本项目 vcpkg 的 DirectXTex `Resize` 与 `GenerateMipMaps` 都返回 `E_NOTIMPL`** —— 实测（`directxtex` 是静态链接，探针与游戏跑同一份代码）。用它做贴图归一化的结果是**整条 mip 链生成失败 ⇒ 所有精灵贴图全丢**。贴图的重采样与 mip 链因此**自写**（`GPUParticles.cpp` 匿名命名空间的 `ResampleImage` / `BuildMipChain`：缩小用面积平均、放大用双线性、sRGB 图在线性光里滤波）。别再假设 DirectXTex 的卷积入口可用。见 `docs/issues/texture-array.md` §3。
12. **对可能为空的容器取首元素** —— `raw.front()` 在空 `std::vector` 上是未定义行为 → 访问违例 → 闪退。凡是要读「第一张贴图 / 第一个发射器」的地方，先判空并走明确的兜底分支。见 `docs/issues/texture-array.md` §4。
13. **像素着色器写 UAV ⇒ 整个 pass 失去 early-Z** —— D3D11 规定「PS 写 UAV 就必须先做深度测试」，所以**每个片元**往 UAV 写一行诊断数据，会让粒子 pass 的 early-Z 拒绝失效，且重叠片元在同一地址上串行。诊断探针**不能放在出货路径上**：拆成独立 shader 变体，按需绑定。见 `docs/issues/performance.md` §20.2。
14. **每帧 `CopyResource + Map(READ)` = 每帧一次 CPU–GPU 同步** —— 紧跟拷贝的阻塞式 `Map` 要等 GPU 走到队列那一点，CPU/GPU 并行被彻底打掉。引擎 per-frame 缓冲的矩阵改用 CS 已有的 CPU 侧镜像 `globals::game::frameBufferCached`（引擎每次 unmap 时 hook 拷一份，字节相同、代价为零）；镜像为空（全零）时才回退到 staging 回读。见 `docs/issues/performance.md` §20.1。
15. **「吞输入」的条件必须与「画窗口」的条件一一对应** —— CS 的 `Menu::ShouldSwallowInput()` 认了首次设置，而 `OverlayRenderer::ShouldSkipRendering()` 不认 ⇒ 游戏收不到鼠标键盘、那个对话框却没被画 ⇒ 玩家只看到「鼠标没了」。凡是 `ShouldSwallowInput()` 认了的东西，`ShouldSkipRendering()` 也必须认。见 `docs/issues/menu-input.md`。
16. **归一化因子不能写死：`ENABLE_LL` 是运行期开关** —— `Common/Color.hlsli:7` 是 `#define ENABLE_LL SharedData::linearLightingSettings.enableLinearLighting`（**运行期 bool，不是编译期 define**）。表面漫反射 = `saturate(NdotL) * lightColor * Color::VanillaNormalization()`（`Common/LightingEval.hlsli:136`），而 `VanillaNormalization() = ENABLE_LL ? 1/π : 1`（`Common/Color.hlsli:341-344`）。粒子没有 BRDF 可抵消那个 π ⇒ **必须乘同一个 `Color::VanillaNormalization()`，不能写死 `1/π`**：线性照明关时辐照度本来就不含 π，再除一次会让粒子比背后表面**暗 π 倍**（把过曝换成发黑）。见 `docs/design/particle-lighting.md` §4.9.2。
17. **自定义 pass 不绑 CS 的槽位 ⇒ 读到的全是上一个 pass 的残留** —— 粒子 pass 此前只绑 b0/b1/b12，而它读的全部光照输入都在 **b5（SharedData：SH 环境光、太阳色、雾设置）** 与 **b6（FeatureData：`linearLightingSettings`、Skylighting 设置）** 里 ⇒ 1-10-0 的方向光归一化因子取到的是**垃圾值**（不只是"少乘一个 π"，是"乘了一个随机数"）。修法：显式绑 + RAII 守卫还原（`ScopedPixelConstantBufferSlot`，照 `Deferred.cpp:736-737` 的写法）。**凡是自定义 pass 要读 CS 的公共数据块，先确认槽位绑了。**
18. **CS 着色器里的 `input.WorldPosition` 是相机相对的** —— 本项目的粒子坐标是**绝对**世界坐标（§5 铁律），CS 自己的不是。两边混用必须显式转换（雾：传 `positionWS - cameraWS`；探针：减相机位置）。见 `docs/design/lighting-parameter-audit.md` §6.1。
19. **着色器缓存路径校验不能用 `std::filesystem::weakly_canonical`** —— Windows 上它会调用 `GetFinalPathNameByHandleW` 穿透 MO2 USVFS 虚拟目录，把独立 mod 文件夹下的 `.hlsl` / `.hlsli` 解析成 `mods\<ModName>\Shaders\...` 物理路径，导致 `Detail::Within(..., includeRoot)` 误判越界：`unavailable`（整文件跳过缓存）或 `compiled-without-persistence`（`#include` 触发禁存），每次启动都重编。[`ShaderBytecodeCache.h`](CommunityShaders/src/Utils/ShaderBytecodeCache.h) 的 `Detail::Canonical` 必须使用 `std::filesystem::absolute(path).lexically_normal()`（并去掉末尾分隔符），只在虚拟逻辑路径层防 `..` 穿越；仅 `Detail::CompilerIdentity()` 对系统 DLL 保留 `weakly_canonical`。见 `docs/issues/deployment-packaging.md` §16。
20. **`OnSceneMeshDrawIndexed` 误留排序着色器置空语句导致全局排序静默失效** —— 此前 `SyncSceneMeshEmissionTargets()` 至 `OnSceneMeshDrawIndexed()` 被插入在 `ApplyShaderCacheClear()` 中段，使 `cullCS / sortBuildCS / sortHistogramCS / sortScanCS / sortScatterCS / anchorProbeVS / anchorProbePS = nullptr;` 留在 `OnSceneMeshDrawIndexed()` 内，每次场景网格绘制都会清空 4 个排序 CS，导致 `sortReady == false` 且所有 `Alpha` / `Premultiplied`（及合并后的 `Additive`）静默退化为未排序加法混合。已将这 7 条置空语句移回 `ApplyShaderCacheClear()`，并在 `sortReady` 降级日志保留分项状态（`cs=[...]` 等）以便一眼定位。见 [`docs/design/unified-blend-sorting.md`](docs/design/unified-blend-sorting.md)。
21. **发射器 INI `[Appearance]` 颜色用 `0–255` RGBA，不是 `0–1`** —— `Color0..Color3` 与 `ColorStart` / `ColorEnd` 的语法是 `0–255`（如 `255, 200, 120, 255`），写 `0.2, 0.9, 1.0, 1.0` 会被按 `0/255 ~ 1/255` 解析导致粒子几乎不可见；只有 `[Material]` 的 `BaseColor` / `EmissionColor` 才是 `0–1` 线性 RGB。写测试预设时务必核对 [`default.ini`](CommunityShaders/package/SKSE/Plugins/GPUParticles/Emitters/default.ini#L151-L154)。

排查前先读 `docs/issues/` 对应文档（现象 / 根因 / 处置 / 证据齐全），不要重新踩。

## 7. 代码风格

- C++23，RAII，智能指针；头文件用前向声明，`.cpp` 用完整 include。
- **不给 TODO/FIXME/占位实现**；要完整可跑的代码，含错误处理与资源管理。
- 领域全名，不用缩写：`screenSpaceAmbientOcclusion` 而非 `ssao`；`UpdateShadowCascades()` 而非 `UpdateSC()`。
- 一个 feature 类只负责一种图形技术；渲染函数保持聚焦，复杂 GPU 操作拆成独立方法。
- ImGui：`BeginTable()` / `EndTable()` 必须配对（孤立的 `TableNextColumn()` 会出事）；style 改动用 RAII，别 save/restore 没实际改动的东西。
- 公开方法加 Doxygen 注释，图形相关函数尤其要。
- 提交走 conventional commits：`type(scope): description`，标题 ≤50 字符，正文 72 字符换行。类型：`feat` / `fix` / `refactor` / `docs` / `style` / `test` / `chore`。语义化发布靠 type 决定版本位——`refactor` 误标成 `feat` 会平白触发一次 minor bump。

## 8. 文档纪律

`docs/` 四层，各管一件事（见 [`docs/README.md`](./docs/README.md)）：

| 层                | 写作纪律                                                       |
| ----------------- | -------------------------------------------------------------- |
| `docs/PLAN.md`    | **总纲**，只放稳定结论；细化内容一律链接子文档                 |
| `docs/design/`    | 系统**应该**怎么工作；**不写**排错日记（相关故障只留一行链接） |
| `docs/reference/` | 事实基线（环境 / CS 能力对照 / 部署路径）；**只查不改**        |
| `docs/issues/`    | 发生过什么：现象 / 根因 / 处置 / 证据；末尾回链设计文档        |

- 跨文档引用一律用**相对 Markdown 链接**，不写「见 §N」纯文本（旧引用靠 `docs/SECTION_INDEX.md` 兜底）。
- 新增细化内容进对应子文档，不在 `PLAN.md` 展开。
- 文档默认中文。

## 9. 测试与验收

无自动化测试框架。验证链 = **编译零诊断 + shader 校验通过 + 人工实机（用户执行）**。

- 改 C++ → `tools\cs-build-task.bat`（看 `TASK_BUILD_EXIT=`）
- 改 HLSL → 再跑 `tools\cs-check-shaders.bat`（看 `_shader-check.log` 的 `*_EXIT=`）
- 交付前 → `tools\cs-prepare-shaders.bat`，确认 shader 真的进了 `build\ALL\aio\Shaders\GPUParticles\`
- 实机部分交给用户：给出验证步骤与**期望看到的具体现象/日志行**，不代跑
- **测试与可运行包同轮交付**：用户要求编写测试或诊断供验证时，若本轮具备构建条件，就在同轮编译、打包、校验并直接给出可用产物；不要只发源码、日志和 JSON 后等用户再要包。离线测试包提供已编译程序、运行所需数据和明确的启动方式，从解压后的成品实际跑一次；实机诊断 ZIP 核对成品身份与包内容，不代跑游戏。交付时标明测试类型、预期结果和未验证边界，不能把离线测试包当作游戏安装包。
- **阶段性成果增量打包**：完成阶段性成果需打包交付时，遵循 [`.agents/skills/milestone-delta-packaging/SKILL.md`](./.agents/skills/milestone-delta-packaging/SKILL.md)——**只打包本阶段实际变更/新增的运行期文件**（按 `Data/` 目录布局）；若写了新的 feature，包内必须配上针对该新 feature 的测试用例，输出至 `CommunityShaders\build\ALL\GPUParticles-<version>-<tag>-Delta.zip` 并附带文件清单、字节数与 SHA-256。
- **反拍脑袋乱改工程规范**：所有代码设计、功能扩展、重构与修 bug 必须遵守 [`.agents/skills/anti-adhoc-engineering/SKILL.md`](./.agents/skills/anti-adhoc-engineering/SKILL.md)——改前核对 `docs/design/` 契约与本仓库/CS 已有能力，严禁擅自更改法线/坐标/归一化假设、严禁塞入无依据魔法常数或屏幕空间 hack、严禁交付半成品调试视图。

安全相关：`.ini` 配置与用户输入必须校验（畸形配置会崩游戏）；shader 参数与 buffer 尺寸要校验（防 GPU 驱动崩溃）；文件路径要防目录穿越；`resourceType` 数值要设合理上限。

## 10. 上游协作

- 本仓库 branch：`master`。
- **上游 CS 的 PR 默认进 `dev`**，`main` 只由发布流程更新，**永不把 feature 分支直接 PR 进 `main`**。
- 不 force-push / rebase `main` 或 `dev`；不手工打 `v*` tag（语义化发布拥有它们）；不在发布流程外改 `CMakeLists.txt` 的 `VERSION`。
- 完整发布流程见上游 wiki 与 `CommunityShaders/.claude/CLAUDE.md` 的 Release Branch Model 一节。


## Handoff Protocol
- **生成交接（当我说“写交接”或“handoff”时）**：
  1. 先执行 `git status -s` 和 `git diff --stat` 获取真实工作区状态。
  2. **全量覆写**（禁止追加历史）根目录的 `HANDOFF.md`，严格遵循 Anchor / Goal / Decisions & Dead Ends / Verified State / Immediate Next Step 五段结构，总长度不超过 150 行。
  3. 严禁贴大段代码，只写 `文件路径:符号名`；必须如实记录已失败的尝试和精确的报错/测试命令。
- **恢复接管（当我说“接手”或“resume”时）**：
  1. 读取 `HANDOFF.md`，随后立刻运行 `git status` 和 `git diff`，将文档里的 Anchor 与磁盘真实代码做比对。
  2. 若文档描述与代码冲突，一律以磁盘代码和 Git 状态为准，并先向我指出偏差，再执行第 5 步的 Next Step。