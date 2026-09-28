# 老滚5 GPU 粒子系统 —— 项目方案与调研纪要

> 本文档记录"给上古卷轴5写 mod，将 billboard 特效升级为粒子特效"方向上的
> 技术调研结论、方案设计与决策点。持续更新。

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

## 5. 技术方案：新 GPU 粒子系统

### 5.1 总体流水线（5 个阶段）

```
① 发射   Consume deadList + 分配新粒子（atomic）
② 模拟   积分运动 + 生命周期 + 死亡 Append 到 deadList
③ 剔除   视锥 cull → visibleList + indirect count（省 VS 开销）
④ 排序   （仅 alpha 粒子；additive 顺序无关，可跳过）
⑤ 渲染   DrawInstancedIndirect（软粒子采样 CS 场景深度）
```

> ①~③ 是 compute，④ 可选，⑤ 是 draw。

### 5.2 模块 1：粒子状态缓冲（两级数据架构）

**关键设计：Per-Particle 与 Per-Emitter 分离**，绝不把发射器常量塞进每粒子结构
（否则既浪费 VRAM，又无谓消耗显存带宽）。

```hlsl
// Per-Particle（StructuredBuffer，高频读写，越小越好）—— 约 64 字节
struct Particle {
    float3 position;
    float3 velocity;
    float  age;
    float  lifetime;
    float  size;          // 当前尺寸
    float4 color;         // 当前颜色
    float  rotation;
    uint   emitterIndex;  // ← 只存索引，不冗余存 emitter 参数
};

// Per-Emitter（独立 StructuredBuffer / ConstantBuffer，只读）
struct EmitterData {
    uint   blendMode;     // additive / alpha / premultiplied
    uint   textureIndex;
    uint   shape;         // point / box / sphere / cone / cylinder
    float  emissionRate;
    float3 gravity;
    float4 colorOverLifetime[4];   // 颜色曲线（ramp）
    float4 sizeOverLifetime[4];    // 大小曲线
    float4x4 worldTransform;
    float  softParticleDepthScale;
    // ... 按需扩展
};
```

渲染时按 `emitterIndex` 索引 emitter 表拿 blendMode / 贴图 / 曲线。

### 5.3 模块 2：模拟 Compute Shader（含 Dead List 回收）

- **生（分配槽位）**：优先 `deadList.Consume()` 复用空闲槽位；取不到才
  `InterlockedAdd(particleCount, 1)` 尾部新增。
- **死（回收槽位）**：`age > lifetime` 时把 index **Append 到 deadList**，并置 `size = 0`（本帧不渲染）。
  ⚠️ **只把 size 设 0 而不回收槽位，buffer 必被逐步打满** —— 这是必须避免的经典陷阱。
- **时序（一帧延迟回收，天然避开同帧 append / consume 竞争）**：
  `帧 N：Consume(上一帧 deadList) → 发射 → 模拟(死亡 Append) → 剔除 → 渲染`
- 内容：积分运动 + 生命周期 + 发射 + 可选碰撞 + **DrawIndirect 避免 CPU 读回**。

### 5.4 模块 3：粒子渲染（形态与混合双维度可插拔）

**维度 A：渲染形态（render mode）** —— 可扩展枚举：
`billboard（第一版） / cross-billboard / ribbon / mesh`

**维度 B：混合模式（blend mode）—— 决定是否需要排序**：

| 混合 | 是否排序 | 处理 |
|---|---|---|
| **Additive**（光柱 / 光团 / 魔法） | ❌ 不需要 | 直接 `DrawIndirect`，fast path |
| **Alpha / Premultiplied**（烟雾 / 灰尘） | ✅ 必须 back-to-front | 每帧 **GPU Radix Sort**（如 AMD FidelityFX Parallel Sort）按 view-space 深度排序；或 Weighted Blended OIT 近似 |

> - **MVP 决定（已定，见 §9）**：第一版**只实现 `Additive`**，天然规避排序难题；`Alpha` / `Premultiplied` 留到"能力扩展"阶段。
> - **软粒子（soft particle）**：像素着色器采样 CS 场景深度，与粒子片元深度做差做边缘淡出 —— 体积光的必要前提（MVP 之后）。

**三种混合的具体含义与取舍**（= 配置文件 `BlendMode` 字段的可选值，**写进公开文档**）：

| `BlendMode` | D3D11 混合设置 | 语义 | 是否需要排序 | MVP |
|---|---|---|---|---|
| `Additive` | `SrcBlend = ONE`，`DestBlend = ONE`，`BlendOp = ADD` | 颜色能量**叠加**（`src + dst`），只增亮不遮挡。适合火焰 / 光柱 / 魔法 / 发光烟 | ❌ **不需要**（顺序无关，天然正确） | ✅ **默认，MVP 唯一实现** |
| `Alpha` | `SrcBlend = SRC_ALPHA`，`DestBlend = INV_SRC_ALPHA` | 标准半透明混合，粒子可遮挡背景。适合普通烟雾 / 灰尘 / 落叶 | ✅ **必须** back-to-front | ⏳ 后续（依赖 GPU Radix Sort） |
| `Premultiplied` | `SrcBlend = ONE`，`DestBlend = INV_SRC_ALPHA` | 预乘 alpha（贴图 RGB 已乘 A）。边界**无 halo**、叠加结果比 `Alpha` 更正确，是"有遮挡需求"时的首选 | ✅ **必须**排序 | ⏳ 后续（依赖 GPU Radix Sort） |

> ⚠️ **未排序就直接用 `Alpha` / `Premultiplied` 会穿帮**：远处粒子的片元可能后绘制而覆盖近处粒子，出现"前后错乱"。
> 因此二者的实现前置条件是**先完成 GPU Radix Sort**（§5.4 维度 B），不可与 MVP 一起上线。
> MVP 选 `Additive` 的理由：**顺序无关** → 免排序 → 方案最短，先把"配置 → 模拟 → billboard"闭环跑通。

### 5.5 模块 4：内容接口（数据驱动，mod 作者入口）

**配置优先 + Papyrus 屏蔽到开发者层**（详见 §9）：

- 面向内容作者 / 普通用户：**纯 INI 配置**声明 emitter（位置 / 参数 / 外观 / 触发条件），零代码；
- 面向开发者 / 高级作者：底层 Papyrus API 或直接 C++，不对外宣传。

#### 5.5.1 文件格式与路径（已定）

| 项 | 决定 | 理由 |
|---|---|---|
| **格式** | **INI**（`CSimpleIniA` 解析，CS 已内置该库） | 与 CS 自身 `ini` + JSON 的**双轨制**一致：feature 行为配置（`[Info] Version`）用 ini、用户设置用 JSON；emitter **内容**属"内容作者资产"，ini 更贴近 mod 作者习惯（无引号 / 无括号 / 可写注释） |
| **路径** | `Data\SKSE\Plugins\GPUParticles\Emitters\*.ini` | SKSE 插件标准数据路径，与 game Data 根目录的 Shaders 分离，不污染 `Data\Shaders` |
| **发现方式** | 启动时（`DataLoaded`）遍历该目录下所有 `*.ini`，每个文件 = 一个 emitter | 丢文件即生效，无需注册表 |
| **工程内落盘** | `package\SKSE\Plugins\GPUParticles\Emitters\`（构建时随 `package/` 拷入 dist） | 与 CS 打包机制对齐 |

> 注：feature 自身的**开关 / 全局缩放**等运行期设置仍走 CS 框架强制的 JSON（`LoadSettings`/`SaveSettings`），
> 与 emitter 内容 ini **互不干扰**：JSON 管"用不用、整体多大"，ini 管"长什么样、怎么动"。

#### 5.5.2 emitter INI schema（MVP 字段集）

```ini
[Emitter]
Name         = fire_pillar          ; 显示名（唯一标识，重名则后者覆盖）
Texture      = textures\effects\gpuparticles\fire.dds   ; 粒子贴图（空则不采样，纯色片）
MaxParticles = 4096                 ; 该 emitter 的粒子槽位上限
BlendMode    = Additive             ; Additive | Alpha | Premultiplied（MVP 仅 Additive 生效）
RenderMode   = Billboard            ; Billboard | CrossBillboard | Ribbon | Mesh（MVP 仅 Billboard）

[Emission]
SpawnRate    = 256                  ; 每秒发射数

[Life]
LifeMin      = 0.5                  ; 最短寿命（秒）
LifeMax      = 2.0                  ; 最长寿命（秒）

[Shape]
Type         = Sphere               ; Point | Sphere | Box | Cone
Position     = 0,0,0                ; 发射原点（世界坐标；后续支持绑定游戏对象）
Radius       = 16                   ; Sphere 半径
; Box  时用 HalfExtents = x,y,z
; Cone 时用 Angle = 度 与 Direction

[Velocity]
SpeedMin     = 40                   ; 初速度下限
SpeedMax     = 80                   ; 初速度上限
Direction    = 0,0,1                ; 主方向
Spread       = 0.5                  ; 0..1 锥形扩散（0 = 完全同向，1 = 半球随机）

[Forces]
Gravity      = 0,0,-98              ; 恒定加速度（世界坐标）

[Appearance]
SizeStart    = 8                    ; 出生尺寸
SizeEnd      = 2                    ; 死亡尺寸
ColorStart   = 255,160,60,255       ; 出生 RGBA
ColorEnd     = 255,40,10,0          ; 死亡 RGBA
```

**字段 → 两级数据落点**（对应 §6 数据分层）：

| 数据 | 归属 | 存法 |
|---|---|---|
| `Name` / `Texture` / `BlendMode` / `RenderMode` / `MaxParticles` | **Per-Emitter**（CPU 侧资源 + 渲染状态） | C++ 成员，不进 GPU buffer |
| `Shape.*` / `Velocity.*` / `Forces.*` / `Emission.*` / `Life.*` / `Appearance.*` | **Per-Emitter**（GPU 参数） | `EmitterData` 常量/结构化缓冲，**不进** `ParticleData` |
| 每颗粒子的 `position` / `velocity` / `life` / `maxLife` / `size` / `color` / `emitterIndex` | **Per-Particle** | `ParticleData` 结构化缓冲（UAV） |

> 设计意图：粒子只存 `emitterIndex`，改 ini 参数**不必重建粒子缓冲**；多 emitter 时同一份 shader 复用。

### 5.6 关于"体积光 / 光柱"——单张 billboard 不够用

**问题**：若目标是"一团体积光"（光柱、光团、体积雾），单张面向摄像机的 billboard 不合适：

- 零厚度平面，**侧视 / 贴近会穿帮**（能看出是一张片）；
- 无法表现光团内部的密度衰减与结构；
- 一"团"体积光要求**任意视角都成立**，单平面做不到。

**三条实现路径**：

| 路径 | 做法 | 归属 | 评价 |
|---|---|---|---|
| **① 粒子体积**（推荐） | 柱 / 球 / 锥**体积发射器**采样 + 数千~数万**软粒子** + additive 堆叠 | 粒子系统内（扩展模块 1 / 2 / 4） | 工业标准做法（烟雾 / 光柱 / 魔法漩涡）；**模块 3 不用改**，粒子本就分布在 3D 体积中，叠加自然有体积感 |
| **② 真体积渲染** | 柱 / 球网格 + 像素着色器 **raymarch** 3D 密度场 | **独立模块**（非粒子系统） | 连续介质、无颗粒感；可参考 CS `Effects11::DrawVolumetricRays` 的 pass 写法 |
| ③ Cross-billboard | 2~3 张平面交叉（X 形） | 粒子系统（render mode 之一） | 成本极低，远景可用，近看穿帮；适合 LOD |

**结论与架构决定**：

1. 模块 3 的 billboard **不需要推翻**——画体积光的正解是"**体积发射器 + 软粒子 + additive**"，
   改的是模块 1（粒子加软粒子深度淡出参数）、模块 2（体积发射器采样）、模块 4（发射器形状配置）。
2. 为"③ Cross-billboard"预留 render mode；把"② 真体积渲染"作为**独立模块**单独规划，不硬塞进 billboard 渲染器。
3. **软粒子（soft particle，基于深度缓冲淡出）是体积光的必要前提**，应尽早纳入模块 3。

### 5.7 与 Creation Engine 管线接驳（深度 / pass / 雾）

**① 深度缓冲 —— CS 已提供现成接口，无需自己 hook 引擎底层**（已核实 CS 源码）：

```cpp
// HiZPyramid.cpp / D3D.cpp / Deferred.cpp 均如此取深度：
renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV;
// 或：
Util::GetCurrentSceneDepthSRV(false);
```

软粒子在像素着色器采样该深度，与粒子片元深度做差 → 边缘柔化 + 被墙壁 / 人物正确遮挡。

**② 渲染时机 —— CS 已提供 pass hook**：

- CS 为 **deferred 渲染**，`Deferred.h` 的 `Hooks` 里已挂：
  `Main_RenderWorld`、`Main_RenderWorld_BlendedDecals`（透明 / 混合物体）、`Main_RenderFirstPersonView` 等；
- 自定义 pass 先例：`DrawVolumetricRays()` 在 deferred composite 之后被主动调用（`Deferred.cpp:406`）；
- 粒子系统两条接入路：
  1. **作为 feature 主动绘制**（推荐，仿 `DrawVolumetricRays` 模式，在透明 / 混合物体阶段调 `DrawParticles()`）；
  2. hook `Main_RenderWorld_BlendedDecals`。

**③ 雾 / Bloom / SSAO 的正确预期**：

| 项 | 结论 |
|---|---|
| **雾** | 老滚5 为 per-object 距离雾；粒子 shader 需**自己采样 fog 参数混合**（CS `ExponentialHeightFog` 已在 `Prepass()` 上传）。`Particle.hlsl` 已有光照 / IBL / 集群光基础，可续接 |
| **Bloom** | CS 为 HDR 管线，粒子画到 scene HDR target，Bloom 后处理在其后自然覆盖。前提：画在 Bloom **之前**（scene 阶段，而非 UI 阶段） |
| **SSAO** | SSAO 基于 GBuffer depth / normal，只作用于**不透明物体**；**透明粒子本就不该受 SSAO**，并非缺陷。ENB 的 SSAO 属 ENB 自有管线，CS 粒子不追求；CS 相关的是自有 SSGI / ScreenSpaceShadows |

> 结论：这道"隐形高墙"正是选 CommunityShaders 的核心价值 —— 深度访问、pass hook、HDR / 雾 / 后处理管线 CS 都已搭好，粒子作为 feature 接入即可白拿。

### 5.8 视锥剔除（Frustum Culling）

- 在模拟之后、渲染之前加一个 **Culling CS**（Gribb-Hartmann 法从 view-projection 提取 6 个平面，放 ConstantBuffer）；
- 对每个存活粒子做 6 次点积（粒子中心 + 半径），全通过才 `visibleList.Append(particleIndex)`；
- 渲染用 `DrawInstancedIndirect`，instance count 取自 visibleList 计数；
- 收益：背后 / 视锥外的粒子不进 VS，几十万粒子常能剔掉一半以上。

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
- [ ] **编译 + 游戏内验证** MVP 闭环（需先备好 vcpkg / submodule，见 §10.9）。
- [ ] 多 emitter 同屏 + 每 emitter 独立 slot 区间（`ParticleData.emitterIndex` 与 `EmitterData` 已预留）。
- [ ] 贴图采样（ini 的 `Texture` 字段已预留，当前 PS 为程序化圆形软衰减）。
- [ ] `Alpha` / `Premultiplied` 混合模式（需 GPU Radix Sort 前置，见 §5.4）。
- [ ] 深度 / 软粒子接入 + 视锥剔除 + `DrawInstancedIndirect`（见 §5.7 / §5.8）。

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
| 视锥剔除 + `DrawInstancedIndirect` | 固定 `MaxParticles` 的 `DrawInstanced`（先全量画） |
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
| 状态保存恢复 | `Effects11Util::D3D11FullStateBackup`（`Save` / `Restore` / `Release`） | `Features/Effects11/D3D11StateBackup.h:33` |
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
2. D3D11FullStateBackup stateBackup; stateBackup.Save(context);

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

**待编译 + 游戏内验证**（本机无可构建环境，见 §10.9）：

- [ ] 编译通过（`BuildRelease.bat ALL`）
- [ ] CS 日志出现 `GPUParticles.ini 1-0-0 successfully loaded` 与 `[GPU Particles] Loaded N emitter(s)`
- [ ] 设置菜单出现 "GPU Particles"，开关 / 缩放 / 偏移可存读
- [ ] 游戏内跟随玩家的 emitter 喷出 additive 粒子柱，随生命缩小淡出
- [ ] 改 ini 的 `Gravity` / `Spread` / 颜色 → 重进游戏行为变化（验证数据驱动）
- [ ] 退出无崩溃、无 D3D11 资源泄漏（`Reset()` 干净）

### 10.9 已知前置（本机尚不具备 → 当前无法编译验证）

- `extern/CommunityShaders/extern/CommonLibSSE-NG` 是**空目录**（submodule 未拉取）；
- CS 无 `build/` / `dist/` 产物目录；
- `cmake` 不在 `PATH`。

→ 代码按 CS 现有模式编写，但**本机无法编译 / 游戏内验证**；
需先按 CS 的 `README` + `BuildRelease.bat` 完成 vcpkg 与 submodule 初始化（需网络），方能构建与测试。

### 10.10 实现记录（相对蓝图的偏离）

编码过程中因应真实 API 约束做了 6 处调整，均已逐一核实：

| 蓝图 | 实际实现 | 原因 |
|---|---|---|
| 分类 `"Effects"` | `FeatureCategories::kOther` | `FeatureCategories.h` **没有** Effects 分类（只有 Characters / Display / Grass / Landscape & Textures / Lighting / Materials / Other / Sky / Utility / Water）；新增分类要改 CS 核心文件并影响 UI 分组，故不侵入 |
| emitter 的 `MaxParticles` 决定缓冲容量 | 编译期常量 `kMaxParticles = 16384`（1 MiB） | `SetupResources()` 早于 `DataLoaded()` 运行，此时 emitter 尚未加载，缓冲大小无法依据内容决定。emitter 的 `MaxParticles` 改为只作为 dispatch 上的活跃上限 |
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
- 状态恢复用 `D3D11FullStateBackup` 而非 `D3D11ScopedPostFxBackup`：后者**只保存 VS 的 shader**，
  不保存 VS 的 CB / SRV，而本 feature 在 VS 绑了 `t0`（粒子 SRV）与 `b0`（emitter CB），会状态泄漏。
  `FullStateBackup` 覆盖 VS SRV / CB / Sampler，零泄漏（CS 的 `EffectManager.cpp:355` 在热路径同样用它）。
- 设置菜单的 "Reload Emitters" 直接重跑 `LoadEmitters()`，改 ini 无需重启游戏即可再验证。

## 11. 环境备注

- 构建：CS 用 `BuildRelease.bat [PRESET]`（预设 ALL / SE / AE / FLATRIM / ALL-TRACY）。
- 依赖 vcpkg + Visual Studio 2022（CS README 提到 VS 2026，需确认本机版本）。
- CommonLibSSE-NG 支持 SE / AE / VR 多运行时（`ENABLE_SKYRIM_SE/AE/VR`、`SKYRIM_CROSS_VR`）。
