# 技术方案：新 GPU 粒子系统（PLAN §5 独立版）

本文是 PLAN.md 的 §5「技术方案」独立版。文中出现的 §6 / §9 等交叉引用仍指 PLAN.md 的对应章节；PLAN.md 的 §5 位置保留一份简表与回链。

> 「方向 A」（贴图采样 / 软粒子 / 颜色·尺寸曲线）的**实施计划**（改动文件、实施顺序、验收、决策点）见 PLAN.md **§16**；
> 性能问题与优化路线见 PLAN.md **§17**；版本基线与「全黑」结论见 PLAN.md **§18**；
> 掉帧根因（`Reset()` 每帧重编译）与修复见 PLAN.md **§19**；
> **§5.8 视锥剔除的落地**（改动清单 / 实现细节 / 验证记录 / 实机步骤）见 PLAN.md **§20**。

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

**流水线落地情况（2026-09-30）**

| 阶段 | 状态 | 落地物 |
|---|---|---|
| ① 发射 | ✅ | `SimulateCS.hlsl`（**无** deadList：死亡即按 emitter 参数重发射） |
| ② 模拟 | ✅ | 同上 |
| ③ 剔除 | ✅ **本轮新落地** | `CullCS.hlsl` + `GPUParticles::VisibleList` + 间接参数（详见 **§5.8**） |
| ④ 排序 | ⬜ 未做 | additive 顺序无关，**刻意跳过**；alpha / premultiplied 才需要（§5.4） |
| ⑤ 渲染 | ✅ | `RenderVS.hlsl` / `RenderPS.hlsl` + **`DrawInstancedIndirect`**（本轮由全量 `DrawInstanced` 升级而来） |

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

#### 5.2.1 实现现状与「方向 A」扩展（2026-09-29）

上面是**目标形态**。已落地的 MVP 版本（`src/Features/GPUParticles.h` 的 `EmitterData`，112 B，过 `STATIC_ASSERT_ALIGNAS_16`）只覆盖了其中一部分：

| 目标字段 | MVP 实现 | 方向 A 扩展 |
|---|---|---|
| `blendMode` | C++ 侧固定 Additive（不进 GPU 缓冲） | 不变 |
| `textureIndex` | ❌ 无（PS 为程序化圆形软衰减） | **任务 1**：CPU 侧贴图池索引 |
| `shape` | 只用 `position` / `radius`（球体发射） | 不变 |
| `emissionRate` | `spawnRate` 已解析但**未生效**（"死亡即重发"，见 §5.3） | 留待性能阶段（PLAN §17） |
| `colorOverLifetime[4]` | `colorStart` / `colorEnd` 两段线性 | **任务 3**：升级为 `colorKeys[4]` |
| `sizeOverLifetime[4]` | `sizeStart` / `sizeEnd` 两段线性 | **任务 3**：升级为 `sizeKeys[4]` |
| `worldTransform` | `position` + `FrameBuffer::CameraView`（读 `b12`） | 不变 |
| `softParticleDepthScale` | ❌ 无 | **任务 2**：`softness` + `softenNearFade` |

**布局铁律**（违反了就会出现"参数看起来乱掉"的诡异现象）：

- `EmitterData` 走 **constant buffer 打包规则**（成员不跨 16 B 行，`float3`+`float` 恰好填满一行）；
- `ParticleData` 走 **structured buffer 紧凑规则**（裸 `float3` 占 12 B）；
- 两个结构在 `src/Features/GPUParticles.h` 与 `GPUParticles.hlsli` 之间**必须逐字段一致**；
  C++ 侧的 `STATIC_ASSERT_ALIGNAS_16` **只校验总大小**，字段顺序写错它不会报错。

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

#### 5.4.1 软粒子实现（2026-09-29 复核：CS 已把深度绑到 PS `t17`）

> **状态：已落地**（2026-09-29）。落点：`src/Features/GPUParticles.cpp`（解析 `[Appearance] Softness` /
> `SoftenNearFade`）、`features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl`（`TEXCOORD1` 屏幕 UV +
> `TEXCOORD2` 视空间深度）、`RenderPS.hlsl`（`SharedData::GetScreenDepth`）。
> 实施细节、布局与验证记录见 `PLAN.md` **§16.3** / **§16.8**。

曾经设想的写法是「feature 自己调 `Util::GetCurrentSceneDepthSRV(false)` 拿 R32_FLOAT → 自己绑到 PS → 自己线性化」。
**复核后不采用**，因为 CS 已经把这件事做完了：

| 事实 | 位置 |
|---|---|
| 每帧 `PSSetShaderResources(17, 1, &Util::GetCurrentSceneDepthSRV(true))` | `State.cpp:1140-1141`（`State::UpdateSharedData()` 末尾） |
| 调用点：世界渲染 / prepass / 反射 | `Deferred.cpp:255` / `:222` / `:202` |
| `Texture2D<float4> DepthTexture : register(t17);` | `Common/SharedData.hlsli:377` |
| 读取 + 线性化 helper | `Common/SharedData.hlsli:387-406` |

实现方式（`RenderPS.hlsl`）：

```hlsl
#include "Common/SharedData.hlsli"

// particleDepth：VS 传入的视空间正深度（-viewPosition.z）
// screenUV     ：VS 传入的屏幕 UV（FrameBuffer::ViewToUV）
float sceneDepth = SharedData::GetScreenDepth(screenUV);
float fade = saturate((sceneDepth - particleDepth) / emitter.softness);
color *= fade;
```

要点：

1. **同一空间直接相减**：`GetScreenDepth` 内部是 `CameraData.w / (-depth * CameraData.z + CameraData.x)`，
   得到的是**视空间线性深度**，与 `-viewPosition.z` 同量纲，无需额外变换。
2. **不必处理 `TERRAIN_BLENDING` 分支**：`UpdateSharedData` 传入 `prefer16bit = true`，拿到的永远是
   `R16_UNORM` 视图；`SharedData::DepthTexture` 声明为 `Texture2D<float4>` 并用 `.Load()`，
   unorm 会自动归一化 —— 这正是 `D3D.h` 中 `prefer16bit` 注释所称的「pixel shaders via slot 17」用法。
3. **`softness` 以世界单位计**，典型 `8~32`；越小边缘越硬。
4. **`softenNearFade`**：粒子视深度小于该值时整体淡出，避免粒子贴到相机时糊满屏幕
   （顺带缓解 overdraw，见 PLAN §17.5）。
5. **与状态备份不打架**：`D3D11ScopedPostFxBackup` 只保存 PS `t0..t15` 与 `b0..b1`；
   `t17`（深度）与 `b5`（SharedData 所在 CB 槽）不在保存范围，因此读深度不会与备份 / 恢复冲突。
6. **深度不可用时的兜底**：原始深度读到 `0` 时 `GetScreenDepth` 返回极大值（远平面），
   `fade` 自然为 1（不淡出）—— 可接受，无需特判。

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
; —— 尺寸：优先四点曲线 Size0..3（t = 0 / 1/3 / 2/3 / 1），否则回退两点 SizeStart/SizeEnd ——
Size0        = 8                    ; t = 0
Size1        = 6                    ; t = 1/3
Size2        = 3                    ; t = 2/3
Size3        = 2                    ; t = 1
SizeStart    = 8                    ; 【回退】旧字段，仍受支持
SizeEnd      = 2                    ; 【回退】旧字段，仍受支持
; —— 颜色：优先四点曲线 Color0..3，否则回退两点 ColorStart/ColorEnd ——
Color0       = 255,200,120,255      ; t = 0
Color1       = 255,160,60,255       ; t = 1/3
Color2       = 255,80,20,128        ; t = 2/3
Color3       = 255,40,10,0          ; t = 1
ColorStart   = 255,160,60,255       ; 【回退】旧字段，仍受支持
ColorEnd     = 255,40,10,0          ; 【回退】旧字段，仍受支持
; —— 软粒子（§5.4.1）：与场景深度做差做边缘淡出 ——
Softness     = 16                   ; 淡出距离（世界单位），0 = 关闭，典型 8~32
SoftenNearFade = 0                  ; 粒子视深度小于该值时整体淡出（0 = 关闭）；顺带缓解 overdraw
```

**字段 → 两级数据落点**（对应 §6 数据分层）：

| 数据 | 归属 | 存法 |
|---|---|---|
| `Name` / `Texture` / `BlendMode` / `RenderMode` / `MaxParticles` | **Per-Emitter**（CPU 侧资源 + 渲染状态） | C++ 成员，不进 GPU buffer |
| `Shape.*` / `Velocity.*` / `Forces.*` / `Emission.*` / `Life.*` / `Appearance.*` | **Per-Emitter**（GPU 参数） | `EmitterData` 常量/结构化缓冲，**不进** `ParticleData` |
| 每颗粒子的 `position` / `velocity` / `life` / `maxLife` / `size` / `color` / `emitterIndex` | **Per-Particle** | `ParticleData` 结构化缓冲（UAV） |

> 设计意图：粒子只存 `emitterIndex`，改 ini 参数**不必重建粒子缓冲**；多 emitter 时同一份 shader 复用。
>
> **注 1**：`Texture` 的**路径**留在 CPU 侧（加载用），解析出的**索引**（`textureIndex`）进 `EmitterData`，
> PS 据此判断是否采样贴图（`0xFFFFFFFF` = 无贴图 → 程序化 fallback）。
> **注 2**：`Size0..3` / `Color0..3`（首选）与 `SizeStart/SizeEnd` / `ColorStart/ColorEnd`（回退）都归入
> `Appearance.*` → `EmitterData`；解析优先级见上面 `[Appearance]` 段的注释。

#### 5.5.3 USVFS（MO2）扫描约束 —— 枚举 emitter 目录必须用「抛出」重载

emitter 目录 `Data\SKSE\Plugins\GPUParticles\Emitters` 在 MO2 下是 **USVFS 虚拟目录**
（文件实际来自被挂载的 mod）。枚举它时：

- ✅ **必须**用抛出的 `std::filesystem::directory_iterator(path)`，外面套
  `try { } catch (const std::filesystem::filesystem_error& e)`；
- ❌ **不能**用带 `error_code` 的重载 `directory_iterator(path, ec)` —— 该重载走的是
  **绕过 USVFS hook** 的底层枚举，会**静默漏掉虚拟文件**（游戏里表现为恒报 `Loaded 0 emitter(s)`，
  即使 `Emitters\default.ini` 明明存在）；
- ✅ `std::filesystem::exists(path, ec)` 与**不带** `ec` 的 `is_regular_file()` 是安全的
  （`LightEditor` 也正是这么用的）。

依据：CS 既有注释 `src/CSEditor/LightEditor.cpp:1001-1002`
（*"Mirrors LightPlacer's USVFS-safe scanning: relative path (not GetDataPath),
throwing iterator (no error_code) …"*）。踩坑 / 修复 / 影响面审计见 PLAN.md **§14.8**。

#### 5.5.4 绘制时机约束 —— 粒子必须画在 deferred composite **之后**

模块 3 的绘制**不能**挂在 `Feature::Prepass()` 上。CS 各阶段契约：

| 阶段 | 调用点 | 契约 |
|---|---|---|
| `EarlyPrepass` | 帧最早期 | 只做状态更新 / compute |
| `Prepass` | `Deferred::StartDeferred()` → `PrepassPasses()`，**G-buffer 之前** | **只做 compute / 只绑 SRV·CB，禁止绑 RTV·DSV** |
| `ReflectionsPrepass` | 反射渲染之前 | 同上（且**不保证每帧都调**） |
| `DeferredPasses()` 末尾 | `Deferred::EndDeferred()` 内，**composite 之后** | **唯一**允许把透明 / 后处理内容叠加到 `kMAIN` 的位置 |

- `kMAIN` 在 `Prepass` 阶段**还是空的**（deferred composite 尚未运行）。此时以 RTV 方式写它会
  打乱 deferred 的渲染目标状态机，表现为**场景全黑、只剩粒子**（PLAN.md **§14.9**）。
- 正确写法：仿 `Effects11::DrawVolumetricRays()` —— 暴露一个**非虚**的 `Draw()`，
  在 `Deferred::DeferredPasses()` 末尾由 `Deferred` 主动调用
  （`if (globals::features::gpuParticles.loaded) globals::features::gpuParticles.Draw();`），
  内部用 `D3D11ScopedPostFxBackup` 存/恢复状态（**不要**用 `D3D11FullStateBackup`：它在 deferred
  循环里保存/恢复全量 RTV·UAV，会破坏渲染目标状态机 → 场景全黑，见 PLAN.md **§14.9**）。
- 选阶段的**判据**：看该 feature **要不要 `Draw*`**。要画东西 → `DeferredPasses()` 末尾；
  只算数据 → `Prepass`。

#### 5.5.5 资源生命周期约束 —— `Reset()` 是**每帧**钩子，不得在其中重建资源（2026-09-30）

CS 的 Feature 有两个易混淆的钩子，**调用频率完全不同**：

| 钩子 | 调用点 | 频率 | 职责 |
|---|---|---|---|
| `SetupResources()` | `State::Setup()` → `ForEachLoadedFeature("SetupResources")`（`State.cpp:294`） | **设备初始化一次**（设备重置时再来一次） | 建 buffer / CB / 贴图 / blend state / **编译 shader** |
| `Reset()` | `IDXGISwapChain::Present` thunk（`Hooks.cpp:385`）→ `State::Reset()` → `ForEachLoadedFeature("Reset")`（`State.cpp:237`） | **每帧一次** | 只重置**每帧 / 临时**状态（清队列、归零计数） |

**铁律**：`Reset()` 里**只能**做 O(1) 的轻量状态重置。**禁止**在其中：

- 创建 / 销毁 GPU 资源（buffer、CB、贴图、blend state）；
- 调用 `SetupResources()`；
- **编译 shader**（`Util::CompileShader` 无缓存，每次都是完整 `D3DCompileFromFile`，CPU 重活）。

违反后果：每帧重建 1 MiB buffer + 重编译 3 个 HLSL shader ⇒ 帧率 56-57 → **13-14**（实测）。
根因定位与修复全过程见 PLAN.md **§19**。

- 反例（已修）：`GPUParticles::Reset()` 曾为 `particleBuffer.reset() + SetupResources()` ⇒ 每帧重建 + 重编译；
- 正例：`GPUParticles::Reset()` 现为空实现（本 feature 无分辨率相关资源，所有资源固定大小）；
- 另一个易错点：`ClearShaderCache()` 也**不应**立即编译，应只置空指针，在 `Draw()` 里惰性补编译
  （对齐 CS 其余 feature 的约定）。
- **状态（2026-09-30）**：上述三处改动已落地，`CommunityShaders` 目标增量编译**零诊断**通过，
  产物 `build\ALL\Release\CommunityShaders.dll`；**实机已于 2026-09-30 确认**：帧率 55-56 fps
  （基线 56-57，正常损耗）、日志零 `Failed to compile shader`（PLAN.md §19.9 / §19.11）。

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
3. **软粒子（soft particle，基于深度缓冲淡出）是体积光的必要前提**，应尽早纳入模块 3
   （实现细节与「零绑定」写法见 **§5.4.1**；落地排期见 PLAN.md **§16.3**）。

### 5.7 与 Creation Engine 管线接驳（深度 / pass / 雾）

**① 深度缓冲 —— CS 已提供现成接口，无需自己 hook 引擎底层**（已核实 CS 源码）：

```cpp
// HiZPyramid.cpp / D3D.cpp / Deferred.cpp 均如此取深度：
renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV;
// 或：
Util::GetCurrentSceneDepthSRV(false);
```

软粒子在像素着色器采样该深度，与粒子片元深度做差 → 边缘柔化 + 被墙壁 / 人物正确遮挡。

> **更省事的路子（2026-09-29 核实，详见 §5.4.1）**：CS 每帧在 `State::UpdateSharedData()` 末尾
> 已把场景深度绑到 **PS `t17`**，`SharedData.hlsli` 的 `GetScreenDepth(uv)` 自带线性化（自动判 R32/R16）。
> 因此**首选零绑定路径**：PS 里直接 `SharedData::GetScreenDepth(screenUV)`，
> 无需自己 `GetCurrentSceneDepthSRV()` / 绑 SRV / 写双分支。上面两条接口留作回退方案。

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

**实现状态（2026-09-30）：✅ 已落地**（编译 / 打包 / 静态验证全通过，实机 fps 对照待跑；全过程见 PLAN.md **§20**）。

落地时对上面两处设计做了修正，以实现为准：

| 设计原文 | 落地做法 | 理由 |
|---|---|---|
| 平面「放 ConstantBuffer」 | **不自建 CB**：CS 里直接读共享的 `FrameBuffer::CameraViewProj`（**`register(b12)`**）现算六平面 | 与 VS 用**同一个矩阵**⇒ 不可能出现「VS 认为在视锥内、CS 认为在外」；也省掉一次每帧 CB 上传。代价：CS 侧必须显式 `CSSetConstantBuffers(12, 1, { *globals::game::perFrame })`（`Deferred.cpp:308` / `GrassCollision.cpp:373` 同款写法） |
| 「全通过才 append」（严格版） | **保守版**：粒子中心离任一平面不超过一个半径即保留（`dot(plane, pos) < -radius` 才丢），半径取与 VS 同源的尺寸曲线值 | 严格版会因 billboard 半径把「半只脚还在屏幕里」的粒子**误剔**，表现为屏幕边缘硬切。另：行主序矩阵的「行和差」**必须归一化**后再与半径比较，否则量纲不一致同样误剔 |

落地映射（设计点 → 代码）：

| 设计点 | 落地位置 / 形式 |
|---|---|
| Culling CS | `features/GPUParticles/Shaders/GPUParticles/CullCS.hlsl`（`[numthreads(64,1,1)]`，**一线程一槽位**） |
| 死槽剔除 | `maxLife <= 0 \|\| life >= maxLife` ⇒ 直接 return（顺带解掉 PLAN.md §17.5 优化 3：不再靠「退化成零尺寸 quad」蒙过去） |
| visibleList | `GPUParticles_VisibleList`（`RWStructuredBuffer<uint>`，`u1`）—— `InterlockedAdd` 原子追加，additive 无序需求 ⇒ 顺序无所谓 |
| instance count | `GPUParticles_DrawArgs`（`RWByteAddressBuffer`，`u0`）；**UAV 只窗口到参数块的第 2 个 uint**，`ClearUnorderedAccessViewUint` 清的是「只含 instance count 的视图」（细节与坑见 PLAN.md §20.3 ①） |
| 渲染 | `RenderVS.hlsl` 用宏 `GPUPARTICLES_VISIBLE_LIST` **编出第二份变体**（`slotIndex = GPUParticles_VisibleList[instanceID]`）；`DrawInstancedIndirect` 取代 `DrawInstanced` |
| 开关 / 降级 | `Settings::FrustumCulling`（默认 `true`）；`cullCS` / `renderVSCulled` 编译失败或缓冲缺失 ⇒ **自动回退**全量 `DrawInstanced`，只损失剔除、不损失画面（A/B 对照即用此开关） |
| 计时 | 新增 Tracy pass 标记 `GPUParticles::Cull`（overlay 可直接看到剔除段耗时） |

> ⚠️ **资源创建注意**：`GPUParticles_VisibleList` 的 `D3D11_BUFFER_DESC` **必须手填**
> （`D3D11_USAGE_DEFAULT` + `D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS` +
> `D3D11_RESOURCE_MISC_BUFFER_STRUCTURED`），**不能**图省事用 `Buffer.h` 的
> `StructuredBufferDesc<T>(count, true)`：那个 `cpu_access` 重载不会补
> `D3D11_BIND_UNORDERED_ACCESS`，随后的 `CreateUAV()` 必然失败，并被 `DX::ThrowIfFailed`
> 抛成 C++ 异常 ⇒ 表现为**启动即 CTD**（2026-09-30 已实际发生一次，完整复盘见 PLAN.md **§20.11**）。