# F3 扩展架构：多形态统一局部光契约、数据面解耦与双桶 3D 光照代理

> **状态**：**Phase 1（`1-52-0`）与 Step C / Phase 2（`1-53-0` ~ `1-53-2`：`SceneProxy3D` 时域重投影平滑、`LocalLightAtlas3D`、可读通道掩码语法与严格单通道隔离 `Light Proxy Debug View`）均已实现，并于 2026-12-10 完成当前已测环境实机验收并落档**（详见[实机验收记录](../issues/particle-scene-lighting.md#6-step-c--phase-21-53-0--1-53-22026-12-10-实机验收落档)）。  
> **当前代码基线**：[`1-53-2`](../../CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini) 已实现全部 6 类形态对 F3 粒子光与场景点光的统一契约接收（`Opaque Mesh` 走 `MeshNativeReceiver`、`Transparent Mesh` 走 `MeshSurfaceLighting`、`Volume` 走 `VolumeFroxelLightCS` / `VolumePS`、`Billboard` / `CrossBillboard` / `Ribbon` 默认走 `GPUParticlesLightProxy` 双桶 3D 代理 + 例外走 `VS Seg C` 直算或 `LocalLightAtlas3D`；已下线 `PointLightingCS` / `RibbonPointLightingCS` 运行时派发）。  
> **前置契约**：[F3 粒子照亮环境](./particle-scene-lighting.md)、[L3b 集群点光](./l3b-point-lighting.md)、[T5 屏幕空间反弹](./surface-bounce.md)、[统一实例数据接口](./unified-instance-pipeline.md)。

---

## 1. 演进动因与三大架构不变量

`1-51-0` 打通了 6 种形态与 `OtherEmitters | All | Off` 隔离语义，但非 Mesh 透明粒子仍以 `PointLightingCS` / `RibbonPointLightingCS` 按全局粒子槽位循环计算局部点光，存在三项结构性限制：
1. **过绘成本不可控**：屏幕覆盖大量半透明烟雾/火星时，每粒子仍完整遍历局部光源与点光阴影；且高密度粒子光下 `LightLimitFix` 集群或额外光源循环仍在线性扩展。
2. **Deferred 与 PostProcess 耦合未彻底解开**：`DrawDeferredMeshSurfaces()` 阶段调用 `UpdatePointLighting()` 冻结共享点光表时，同时触发或缓存了透明粒子的中心点光派发 (`PointResults`)，耦合了跨阶段生命周期。
3. **缺少可配置的光源语义通道与平滑滤波载体**：目前仅有 `OtherEmitters | All | Off` 三态，无法按“火焰/冰霜/魔法通道”独立订阅光源，也缺乏对高速小半径火星灯的奈奎斯特空间滤波载体。

本方案将局部点光体系拆分为**四层解耦架构**，锁定以下**三条核心不变量**：
1. **冻结共享数据源与计算粒子光照彻底分离**：Deferred 阶段准备共享点光表 (`PrepareFrozenPointInputs`) 时，绝不触发任何透明粒子的光照计算与 `PointResults` 缓存复用。
2. **只把昂贵的 $O(K)$ 局部点光循环压进 3D 代理**：太阳方向光、VSM 阴影、L4 透射以及环境光/IBL/Skylighting 本身是 $O(1)$ 查表且需锐利阴影边界，继续留在像素/体素着色器逐像素计算（不破坏现有 `ShadowDiagnostics`、`ClipProbe` 与 `ShadowAnchorProbe`）。
3. **双桶物理隔离 + 例外精准路由，不拆统一深度排序合批**：常规纯受光粒子通过硬件三线性采样共享双桶 `Texture3D`；少数“自发光 + 受光 + `OtherEmitters`”或携带自定义通道白名单的发射器走轻量级例外路由（VS 直算 Seg C 或 Phase 2 `LocalLightAtlas3D`），全程保留 `SortRenderGroup` 跨形态排序合批。

---

## 2. 全局架构图

```text
[Stage 1: Early / LLF Prepass]
  LightInjectCS.hlsl ──▶ LightLimitFix::lights (Seg A + Seg C)
                     ──▶ LightLimitFix::lightTotalCount
                     ──▶ sceneLightInject.owners (16B: emitterIndex, slot, channelMask, flags)

[Stage 2: Data Plane — 唯一冻结入口，每帧只冻结一次]
  PrepareFrozenPointInputs(frame)
    └─ 验证快照 → 走 PointLedger 记账按需更新 extraLights / shadows / rooms + 208B CB
       缓存 9 个共享 SRV（零透明 CS 派发）
         ├──▶ [Deferred]    Opaque Mesh       ──▶ MeshNativeReceiver (逐像素 TruePBR)
         └──▶ [PostProcess]
                ├──▶ Transparent Mesh         ──▶ MeshSurfaceLighting (逐像素 PBR 双瓣)
                ├──▶ Froxel / OBB Volume      ──▶ VolumeFroxelLightCS / VolumePS (保留 3-tap 自阴影)
                └──▶ [Layer 3: Lighting Proxy — 替代 PointLightingCS / RibbonPointLightingCS / PointResults]
                       ├─ Bucket 0: SceneProxy3D    (引擎点光 Seg A+B + 局部阴影 + 房间盒)
                       ├─ Bucket 1: ParticleProxy3D (F3 粒子灯 Seg C + 奈奎斯特最小半径钳制)
                       └─ [Phase 2 可选] LocalLightAtlas3D (Emitter-Specific 16³ 局部包围盒图集)
                              │
                              ▼
                     Billboard / CrossBillboard / Ribbon（含混合排序组 MeshRenderPS/VS）
                       ├─ 常规发射器：PS 1~2 次硬件三线性采样（O(1) 常量、完全免疫过绘）
                       └─ 自发光防自照 / 自定义掩码：PS 采 SceneProxy3D + VS 直算 Seg C（或采 LocalAtlas3D）
```

---

## 3. 四层详细设计（对齐代码与 ABI 约束）

### 3.1 Layer 1：光源通道契约与无 NaN 编码

#### 8-bit 语义通道掩码（`LightChannelMask`）
- `bit 0`（`0x01`）：引擎场景点光（Seg A + Seg B，默认开启）；
- `bit 1`（`0x02`）：默认 F3 粒子灯（Seg C，默认开启）；
- `bits 2..7`（`0x04..0x80`）：内容作者自定义语义通道（如火焰、冰霜、幽灵、法术专属光）。

#### INI `[Lighting]` 扩展（完全向后兼容既有配置）
- `EmitLightChannel = 0x02`（默认 `bit 1`，支持 `|` / `,` / `+` 分隔语义名 `point`/`engine`/`scene`、`particle`/`default`、`fire`/`frost`/`magic`/`custom4..6`、`all`/`none` 或十六进制/十进制掩码，并剥离 `;`/`#` 行内注释）；
- `ReceiveLightMask = 0xFF`（默认全收，同上支持可读语义名组合；现有 `ReceiveParticleLights = OtherEmitters | All | Off` 继续保留并协同过滤）；
- `LightCacheMode = Auto | FrustumProxy | VertexDirect | LocalAtlas`（默认 `Auto`）。

#### 侧车 `GPUParticles_SceneLightOwner`（8 B → 16 B）
在 `LightInjectCS.hlsl` 与 `ParticleSceneLightContract.hlsli` 中扩为 `16 B`（1024 项总计仅 16 KB，上游 `LightLimitFix::LightData` 80 B 布局零改动）：
```hlsl
struct GPUParticles_SceneLightOwner
{
    uint emitterIndex;
    uint particleSlot;
    uint channelMask; // 发射光源携带的 8-bit 通道掩码
    uint flags;       // 预留（如 bit 0：高速粒子灯标记，供时域滤波识别）
};
```

#### `EmitterRenderData` 272 B 零膨胀安全编码
保持 `sizeof(EmitterRenderData) == 272` 与所有现有字段前部偏移 `static_assert` 不变：
- **`lightParams.x`**：`effectiveLit`（受 `frame.EffectiveLit()` 门控，仅供 PS 混合）。
- **`lightParams.y`**：`shadowStrength`。
- **`lightParams.z`**：采用**安全指数编码 `0x3F800000u | (payload & 0x007FFFFFu)`**（值域恒为 `[1.0, 2.0)` 的标准规范化 `float`，彻底规避 `0x0000xxxx` Denormal 被 FTZ 清零以及 `bits 23..30 == 0xFF` 产生 Quiet/Signaling NaN 破坏 `all(isfinite(...))` 的问题）。23 bit 刚好容纳全部控制载荷：
  - `bits 0..1`：`receivePolicy`（`0 = OtherEmitters, 1 = All, 2 = Off`）
  - `bits 2..3`：`lightCacheMode`（`0 = Auto, 1 = FrustumProxy, 2 = VertexDirect, 3 = LocalAtlas`）
  - `bit 4`：`emitsLight`
  - `bit 5`：`isMesh`
  - `bit 6`：`authoredLit`
  - `bit 7`：保留
  - `bits 8..15`：`receiveChannelMask`（8-bit 光源通道掩码）
  - `bits 16..22`：`localAtlasSlot + 1`（7-bit，支持 `1..127` 个独立局部块槽位，`0` 表示无）
- **`lightParams.w`**：彻底解放，维持普通合法浮点（不放 `0xFFFFFFFFu`）。
- **`materialParams.w`**：目前全仓仅写 `0.0f` 未被消费（`GPUParticles.cpp:3125`、`GPUParticlesControlPlane.h:637`），回收用作 `dirWrap`（方向性点光包裹系数，默认 `0.0f` 严格退化为各向同性）。

---

### 3.2 Layer 2：唯一数据面冻结器与 T5 边界清理

1. **拆出 `PrepareFrozenPointInputs(ParticleLighting::Frame& frame)`**（[GPUParticlesPointLighting.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesPointLighting.h)）：
   - 职责严格限定为：**验证 LLF 快照 → 通过保留在冻结器内的 `PointLedger` / `PointAllocationPlan` / `AdmitMeshPointAllocation` 记账与分配 `constants / extraLights / shadows / rooms` → 抓取局部阴影 → 上传 208 B `PointLightingCB` → 缓存 9 个共享 SRV 到 `pointLighting.frozen`**。
   - **幂等无副作用**：`DrawDeferredMeshSurfaces()` 与后处理 `Draw()` 若同帧 `(frame, snapshot.generation, shadowEpoch)` 一致，直接复用缓存 SRV，不再触发透明粒子的点光调度或跨阶段污染。
   - **`lightParams.x > 0` 门控必须保留**：解耦冻结与派发后，`DispatchCenterPointLighting`（及后续代理的 `Lit` 需求汇总）只读取最新上传的 `EmitterRenderData`，保留门控可避免 `Lit = 0` 自发光粒子做无用功。
2. **清理 `PointCenterPlan` 的 `firstMesh < legacyEnd` 冲突并保留 T5 槽位上界**：
   - 下线 `PointLightingCS.hlsl`、`RibbonPointLightingCS.hlsl`、`pointLighting.results` 与 `ribbonConsumer.points` 后，[GPUParticlesScreenSpaceBounce.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesScreenSpaceBounce.h#L101) 的 `EvaluateScreenSpaceBounce` 仍需要扫描非 Mesh（及 Mesh）粒子池上界写入 `screenSpaceBounce.centers` / `endpoints`。
   - 将 [GPUParticlesMeshIntegration.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesMeshIntegration.h#L750-L762) 中的 `LegacyPointSlotCount()` 改为直接求所有 `Lit > 0 && !isMesh`（静态 + 动态统一遍历）的最大 `slotBase + quota`，**删除 `firstMesh < legacyEnd` 前缀顺序硬限制**（防止静态 Mesh 后接动态非 Mesh 实例时返回 `UINT32_MAX` 导致 T5 静默失效），并**同步更新 [mesh_integration_probe.cpp](file:///d:/Documents/SSEMod/NewMod/tools/gpuparticles-regression/mesh_integration_probe.cpp#L65) 中针对该旧假设的否定断言**。
   - 保持 `DebugVisualizeBounce`（`GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE`）纯净：VS 的 Seg C 直算入口必须受 `(GPUParticles_Flags & GPUPARTICLES_FLAG_DEBUG_ISOLATE_BOUNCE) == 0u` 门控，防止 Seg C 光照混入反弹调试视图。

---

### 3.3 Layer 3：可插拔 3D 光照代理层 (`GPUParticlesLightProxy.h` + `LightProxyBakeCS.hlsl`)

#### 3.3.1 主力路径：与 LLF 对数集群整数对齐的双桶视锥代理 (`FrustumLightProxy`)
- **网格分辨率与 DRS 安全预分配**：
  - 依据 [LightLimitFix.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/LightLimitFix.cpp#L628-L631)，`clusterSize = { (renderW+63)/64, (renderH+63)/64, 32 }`（1440p 为 `40×23×32`）。代理活动网格 `activeDims = 2 × clusterSize`（1440p 为 **`80×46×64` = 235,520 体素**）。
  - 因开启 FSR/DRS 时每帧 `renderSize` 会波动，`Texture3D` 必须按**最大目标尺寸 `allocDims` 预分配**，切勿因 `clusterSize` 波动 1 格每帧销毁重建 3D 纹理；CS 仅派发覆盖 `activeDims` 的线程组，PS 采样乘 `activeDims / allocDims` 并执行**半体素边缘钳制**：
    $$\text{uvw}_{\text{clamped}} = \operatorname{clamp}\!\left(\text{uvw} \cdot \frac{\text{activeDims}}{\text{allocDims}},\; \frac{0.5}{\text{allocDims}},\; \frac{\text{activeDims} - 0.5}{\text{allocDims}}\right)$$
    防止硬件三线性采样渗入未写入的黑色边界 padding。
- **紧凑方向性存储（8 B / 体素，~1.88 MB / 桶）**：
  - `IrradianceTex3D`（`DXGI_FORMAT_R11G11B10_FLOAT`）：HDR 点光总辐照度；
  - `DirectionTex3D`（`DXGI_FORMAT_R8G8B8A8_SNORM`）：`xyz` 存亮度加权净方向 $\mathbf{d} = \frac{\sum Y_i \mathbf{L}_i}{\max(\sum Y_i, \epsilon)}$（长度 $|\mathbf{d}| \in [0,1]$ 自然编码方向集中度）。
- **相机空间逆推与 1P 集群规则**：
  - `id >> 1` 只省掉了 `GPUParticles_PointCluster` 正向集群查表；计算光源距离、房间 OBB 与局部阴影仍需体素世界中心 `posWS`。
  - **必须使用 LLF 快照冻结相机**（传入 `invPointViewProj` 或由 `PointProjection` 完整矩阵系数 + `transpose(PointView3x3)` + `PointCamera.xyz` 重建，不可假设无 `_31/_32` 偏移的纯对角线投影，以兼容 VR/斜裁剪），**严禁使用晚期的 `PerFrameCB` 相机**。
  - **1P 坍缩处理**：当 `PointDepth.z == 0`（第一人称规则）时，集群格坐标为 `(PointCluster.x >> 1, PointCluster.y >> 1, id.z >> 1)`，不可沿用 `id.xy >> 1`。
  - **集群截断与 Seg B 覆盖**：保留与 [PointLighting.hlsli](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/PointLighting.hlsli#L207) 一致的截断判断（`grid.lightCount < MAX_CLUSTER_LIGHTS` (`256`) 且 `grid.offset + grid.lightCount <= listCount`（总表按 `128 * clusterCount` 分配）），退化时回落全表扫描；`SceneProxy3D` 末尾继续遍历 `extraLights`（Seg B）。
- **双桶物理隔离与滤波器差异化**：
  - **Bucket 0 — `SceneProxy3D`**：仅烘焙引擎灯 Seg A + Seg B（含局部阴影与房间盒）。支持较高权重的时域重投影平滑（如 `0.75~0.85`），消除视角旋转体素切面抖动。
  - **Bucket 1 — `ParticleProxy3D`**：仅烘焙 F3 粒子灯 Seg C。按当前体素对角线 $h_{\text{voxel}}$ 对小半径光源做奈奎斯特有效半径钳制 $r_{\text{eff}} = \max(r, 1.25\,h_{\text{voxel}})$ 与能量近似守恒缩放以抑制空间闪烁；时域权重压低（`0.0~0.35`）防高速火球拖残影。
- **四档消费端路由（包含诚实开销边界）**：

| 发射器配置 | 引擎点光来源 | F3 粒子灯来源 | 开销与适用说明 |
| --- | --- | --- | --- |
| `ReceiveParticleLights = Off`（或 `mask` 不含粒子位） | PS 采 `SceneProxy3D` | 无 | 1 次 3D 采样，$O(1)$ |
| 默认 `OtherEmitters` 且 `EmitLight = false`（或 `policy = All`）且默认通道 `0x03` | PS 采 `SceneProxy3D` | PS 采 `ParticleProxy3D` | 2 次 3D 采样，完全免疫过绘（覆盖约 95% 烟雾/火星/灰尘） |
| `EmitLight = true` + `Lit > 0` + `OtherEmitters`，或带自定义 `ReceiveLightMask` | PS 采 `SceneProxy3D` | VS 逐顶点直算 Seg C（走 `GPUParticles_AcceptSceneLight` + `channelMask`） | **开销提示**：D3D11 无按图元着色器，Billboard/Cross 每个面片 4 顶点会各算 1 遍（vs 旧 CS 1 线程/粒子）；适用 Ribbon 或中小规模粒子，大数量自定义掩码需 Phase 2 `LocalAtlas` 收口 |
| Phase 2 `LightCacheMode = LocalAtlas` | PS 采 `LocalLightAtlas3D` | 同左（已按专属 `emitterIndex` 与 `channelMask` 烘焙） | $O(1)$ 免疫过绘 + 独立通道白名单 |

#### 3.3.2 方向性包裹光照：相机法线 vs 世界固定面片边界
- 现有 `PSInput`（[RenderPS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl#L216-L241)）不含 `normalWS`。
- 仅对**面向相机的几何**（`Billboard` 及 `Camera` 朝向 `Ribbon`），可通过归一面片坐标 $r \in [0, 1]$ 重建伪球面法线：
  $$\mathbf{N} = \operatorname{normalize}\!\left(\mathbf{offset}_{\text{plane}} + \mathbf{V}\sqrt{\max(1 - r^2, 0)}\right)$$
  再与 `DirectionTex3D` 的 $\mathbf{d}$ 做基于 `dirWrap` 的包裹混合；`dirWrap = 0.0`（默认）严格退化为 `1.0` 各向同性，零亮度回归。
- 对**世界固定面片**（`CrossBillboard` 及 `World`/`Emitter` 朝向 `Ribbon`）不套用该视向半球公式，默认维持各向同性或单独提供双面世界法线路径。

#### 3.3.3 寄存器规划与全阶段 StateBackup（核对 `MainDrawBindings` & `MeshRenderPS/VS`）
为避免与 `RenderVS`（`b0..b3`, `t0..t9`）、`MeshRenderVS`（占满 `t0..t15`, `b0..b4`）、`RenderPS` / `MaterialInputs`（`t0..t1`, `t17..t23`, `s0..s2`）、`MeshSurfaceInputs`（`t39..t46`, `b4`, `s4`）以及 `Mesh` / `Volume` 点光（`PS b7`, `PS t60..t68`, `PS s3`, `PS b8`）冲突：
- **PS 新增绑定**：`PS t24..t27`（4 张 `Texture3D` 代理：Scene Irrad/Dir + Particle Irrad/Dir 或 Atlas）、**`PS b9`**（代理采样常量），采样器直接复用 `PS s1` (`GPUParticles_LinearClamp`)。
- **VS 新增绑定（例外直算 Seg C）**：**`VS t16..t18`**（`lights`, `owners`, `totalCount`）、**`VS b9`**（`PointLightingCB` + 相机/总控参数）；避开已被 `MeshRenderVS` 占满的 `t10..t15` 与 `b0..b4`。
- **混合排序组 (`DrawMeshGroup`) 联动**：因 [MeshRenderPS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshRenderPS.hlsl#L30) 在 `meshFlags.x == 0` 时调用 `GPUParticles_ShadeSprite`，且 [MeshRenderVS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshRenderVS.hlsl#L2-L30) 直接 `#include` `RenderVS.hlsl`：
  - `MainDrawBindings`（[GPUParticlesMeshDrawBindings.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesMeshDrawBindings.h#L24-L39)）不触碰 `PS t24..t27`、`VS t16..t18` 与 `VS/PS b9`，故只需在 `GPUParticles::Draw()` 进入各绘制循环前统一绑定一次；
  - 扩展 `ScopedParticleStateBackup`（[GPUParticlesStateBackup.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesStateBackup.h)）或新增代理守卫 RAII，确保 pass 退出时完整保存并恢复 `PS t24..t27`、`VS t16..t18` 及 `VS/PS b9`（`D3D11ScopedPostFxBackup` 不涵盖 `t16+` 与 `b2+`）。
- 同步修复 [RenderVS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl#L181-L210) 在 `GPUPARTICLES_RIBBON_RENDER + GPUPARTICLES_CROSS_BILLBOARD + GPUPARTICLES_SORTED_LIST` 混排下的双重整除 `instanceID` 遗留问题。

#### 3.3.4 Phase 2：`LocalLightAtlas3D` 与单通道隔离调试视图
- **共享块图集**：单张 `Texture3D`（`64×64×64`，划分 `4×4×4` 共 64 个带 1 体素 padding 的 `16³` 槽位）通过 `PS t47..t49`（`LocalAtlasIrradiance` / `LocalAtlasDirection` / `LocalAtlasBounds`，避开 `DynamicCubemaps.hlsli` 的 `t30` 冲突）挂载到现有资源框架，不破坏排序合批。
- **低争用 AABB 归约**：利用 [SimulateBatchedCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SimulateBatchedCS.hlsl#L41-L48) 每个 64 线程组同属同一个 `chunk.instanceSlot` 的特性，在组内先做 `groupshared` 64→1 局部包围盒归约，再通过 `u4` / `t3` 向全局缓冲提交每组仅 1 次有序 `uint` `InterlockedMin/Max`，彻底消除全局原子争用；不回填已停用路线的逐发射器 `SimulateCS.hlsl`。
- **单通道隔离 `Light Proxy Debug View`**：遵循 [`AGENTS.md`](../../AGENTS.md#L127) Debug View 单通道隔离原则，开启 `Proxy Irradiance Only` / `Routing Path Colors` / `Temporal Reprojection` 时清黑 `main.RTV`、跳过 Volume pass、丢弃非目标透明 Mesh，并在 `RenderPS.hlsl` 绕过贴图色/tint/自发光/常规光照/雾衰减直接输出纯单通道值。

---

## 4. 六种形态最终收敛对照

| 形态 | 局部点光评估 | 防自照与通道掩码 | 过绘复杂度 |
| --- | --- | --- | --- |
| **Opaque Mesh** | 保持 `MeshNativeReceiver`（逐像素 TruePBR） | 完整（逐像素查 `owners` + `channelMask`） | $O(1)$（Z-Prepass） |
| **Transparent Mesh** | 保持 `MeshSurfaceLighting`（逐像素 PBR 双瓣） | 完整（逐像素查 `owners` + `channelMask`） | 低（硬表面几何） |
| **Billboard / CrossBillboard** | 默认 PS 采 `FrustumLightProxy`；例外走 VS Seg C 或 `LocalAtlas3D` | 完整（常规分桶，例外直算/专属块） | **$O(1)$ 常量**（常规免疫过绘） |
| **Ribbon** | 同上（PS 采 `FrustumLightProxy`；例外按端点算 Seg C） | 完整（保留 `ParticleChain` / `SourceHistory` 语义） | **$O(1)$ 常量** |
| **Froxel Volume** | 保持 `VolumeFroxelLightCS` 走 `PointLighting.hlsli`（保留 3-tap 自阴影）+ `channelMask` | 网格级策略 + 通道掩码 | 固定 `160×90×64` |
| **OBB Volume 回退** | 保持 `VolumePS` 走 `PointLighting.hlsli` + `channelMask` | 完整（`slot + emitterIndex + channelMask`） | 仅 Froxel 不可用时回退 |

---

## 5. 分阶段实施路线与门禁要求

1. **Step A（前置解耦）** —— ✅ **已完成（纳入 `1-52-0` 并实机验收）**：
   - 将 `GPUParticlesPointLighting.h` 拆出幂等无副作用的 `PrepareFrozenPointInputs()`（保留 `PointLedger` 与预算控制、保留 `lightParams.x > 0` 门控）与独立冻结入口；
   - 保证 `cs-build-task.bat`、`cs-check-shaders.bat`、`cs-prepare-shaders.bat` 与 `particle_lighting_point_execution_probe` 全绿。
2. **Step B（Layer 1 + Layer 3 主干上线）** —— ✅ **已完成（`1-52-0` 于 2026-12-09 当前已测环境实机验收通过）**：
   - 扩 `GPUParticles_SceneLightOwner`（16 B）与 `[Lighting]` 通道掩码（`EmitLightChannel` / `ReceiveLightMask` / `LightCacheMode` / `DirWrap`）、`EmitterRenderData` 23-bit 安全指数编码；
   - 实现 `GPUParticlesLightProxy.h` + `LightProxyBakeCS.hlsl`（`SceneProxy3D` + `ParticleProxy3D`、冻结相机 `InvPointViewProj`、1P 坍缩、DRS 容积+半体素钳制、小半径 `1.25f * voxelSize` 奈奎斯特防闪烁、Seg B `PointCluster.w + extraIdx` 阴影索引）；
   - 将 `RenderPS` / `RenderVS` / `MeshRenderPS` / `MeshRenderVS` 切到双桶 3D 采样 + 例外 `VS t16..t18` Seg C 直算（修复 `LinearLighting` `1/π` 归一化、`SourceHistory` Ribbon demand 统计、无 Opaque 场景下 Transparent Mesh 点光发布及 `PublishMeshPointInputs` 9 槽 `span` 防越界、`ParticleChain` 端点选择、`CrossBillboard`/平铺 `Ribbon` `dirWrap` 门控），清理 `PointCenterPlan` 的 `firstMesh < legacyEnd` 并修正 `mesh_integration_probe`、隔离 `DebugVisualizeBounce`、完善 `ScopedParticleStateBackup`、从运行时摘除 `PointLightingCS` / `RibbonPointLightingCS` / `PointResults`；
   - 通过 WARP 探针（`particle_light_proxy_warp_probe` 19 checks、`particle_scene_light_reception_warp_probe`、`particle_lighting_point_execution_probe` 13 checks）、FXC 校验与用户实机验收，详见[实机验收记录](../issues/particle-scene-lighting.md#5-全-6-形态粒子光接收收编1-51-0与-f3-3d-光照代理-phase-11-52-02026-12-09-实机验收落档)。
3. **Step C（稳定化与 `LocalLightAtlas3D` / 调试隔离）** —— ✅ **已完成（`1-53-0` ~ `1-53-2` 于 2026-12-10 当前已测环境实机验收通过）**：
   - 为 `SceneProxy3D` 补全双缓冲乒乓历史帧重投影平滑（`SceneProxyTemporalWeight`）；
   - 落地 `LocalLightAtlas3D`（`SimulateBatchedCS` `groupshared` + `u4`/`t3` 归约 + `16³` 块烘焙 + `PS t47..t49` 零渗漏采样）；
   - 新增可读 `|` 分隔通道掩码解析与严格单通道隔离 `Light Proxy Debug View`（`1-53-2`），通过 2,162 项 FXC、3 套 WARP 探针与用户实机验收，详见[实机验收记录](../issues/particle-scene-lighting.md#6-step-c--phase-21-53-0--1-53-22026-12-10-实机验收落档)。

---

## 6. 后续代码审阅结论与收尾规格（2026-12-17）

### 6.1 四项审阅清单定性总表

| 清单项 | 真实定性 | 核实结论与处理决策 |
| --- | --- | --- |
| **`Effects11` 色调联动** | **误报（已实现）** | `GPUParticles.cpp::InjectClusteredLights()` 已调用 `globals::features::effects11.OverridePointLightColor(lightRgb)`。仅存在 `PointLightingCurve` 提前作用在 `ColorCurve`/`intensity` 之前的轻微非线性差异，低耦合前提下可接受、无需返工，**直接勾掉**。 |
| **`CrossBillboard` / `Ribbon` 双面世界法线 `DirWrap`** | **局部着色器补丁 + 现网死代码 Bug** | `RenderPS.hlsl` 两处 `#ifdef GPUPARTICLES_CROSS_BILLBOARD` 从未在任何 PS 编译入口定义，导致 `CrossBillboard` 与 `Stretch` 模式世界/发射器朝向 `Ribbon` 在 `DirWrap > 0` 时误用相机伪球面法线；且 `Camera` 朝向 `Ribbon` 若回退 `particleUV` 伪球面会把整条丝带当圆球。**列为待实施补丁 A**。 |
| **`ParticleProxy3D` 时域滤波 + `OutLightOwners.flags`** | **合二为一的局部补丁（暂缓）** | `LightInjectCS.hlsl` 已有 `p.velocity` 而 `owner.flags` 当前写 `0u`；`ParticleProxy3D` 已通过 `1.25f * voxelSize` 奈奎斯特半径钳制抑制空间闪烁，硬加双缓冲会多占 1.2–3.8 MB 显存并易拖高速粒子残影。**决策暂缓（保留按需启用）**。 |
| **`SourceHistory` Ribbon F3 发光** | **受限生产者拓展（按需排期）** | `EarlyPrepass`（`AdvanceRibbonSources` / `PublishRibbonFrame`）帧时序已早于 `LightLimitFix::Prepass()`，但 `SourceHistory` 主池 `quota == 0` 导致 `LightInjectCS` 读不到端点。当前阶段**先在 `LoadEmitterIni` 补 Fail-Loud 告警并置回 `emitLight = false`**（**待实施补丁 B**），完整注入分支按内容需求排期。 |

### 6.2 补丁 A：`CrossBillboard` / `Ribbon` 世界法线 `DirWrap` 规格（状态：✅ 已实现并完成当前已测环境实机验收落档，2026-12-17，`1-71-0`）

- **改动范围**：
  - 6 个生产 HLSL 文件：`RenderVS.hlsl`、`RenderPS.hlsl`、`RibbonRender.hlsli`、`MeshRender.hlsli`、`MeshRenderVS.hlsl`（`MeshCopyLegacy` 转发）、`MeshRenderPS.hlsl`（`MeshLegacyPixelInput` 转发）。
  - 2 个离线回归自写极简 VS 探针同步补 `TEXCOORD15` 输出：`tools/gpuparticles-regression/material_inputs_draw_probe.hlsl`、`tools/gpuparticles-regression/ribbon_consumer_ps.cpp`（`particle_light_proxy_warp_probe.cpp` 与 `particle_scene_fog_fixture.hlsl` 自动兼容）。
- **插值器契约**：在 `VSOutput` / `PSInput` / `MeshRenderOutput` 统一新增普通插值（**不加 `nointerpolation`**，保证弯曲或带 `Twist` 的 `Ribbon` 端点间法线平滑过渡）的 `float4 surfaceNormalWS : TEXCOORD15;`。
- **`.w` 三态语义**：
  - `.w > 0.5f`：使用显式世界法线；PS 侧检查 `dot(n, n) > 1e-8f` 后 `rsqrt` 归一化，并用视线点积 `dot(n, cameraWS - positionWS) < 0` 翻向相机一侧（免改 `main` / `GPUParticles_ShadeSprite` 签名且免疫 Triangle Strip / Triangle List / 负缩放绕序差异）；若插值退化则回退各向同性。
  - `.w < -0.5f`：强制各向同性（`dirWrap = 0`），用于 `CrossBillboard` 极端 `scale.x == 0 && scale.y == 0` 退化保护。
  - 其余（含默认零初始化 `0.0f`）：沿用 `Billboard` 伪球面法线。
- **`CrossBillboard` 法线计算**：按非均匀 `axisScale` 由平面切向量叉乘取 `nPre = float3(scale.y * sin(theta), -scale.x * cos(theta), 0.0f)`，检查 `dot(nPre, nPre) > 1e-12f` 后归一化并依次施加 `phase`、`state.baseOrientation` 与 `LocalSpace` 旋转，写入 `(normalWS, 1.0f)`；退化写 `(0, 0, 0, -1.0f)`。
- **`Ribbon` 全 `Facing` 法线计算**：
  - 在 `RibbonRender.hlsli` 扩展 `RibbonEdge`（非 `GPUPARTICLES_TRANSMITTANCE_SURFACE_VS` 分支）输出端点 `tangent` 与 `side` 并在子段按 `t` 插值。
  - `World` / `Emitter` 朝向：取 `normalize(cross(tangent, side))`（平面几何法线，PS 侧按视线自动翻面）。
  - `Camera` 朝向：取正交平面法线 `front = RibbonUnit(cross(tangent, side), ...)` 按视线翻向相机后，与跨宽度左右符号 `s ∈ {-1, +1}` 合成柱面法线 `normalize(front + side * (s * 0.7f))`。
  - 三种 `Facing` 均写 `.w = 1.0f`，彻底删除 `RenderPS.hlsl` 两处 `#ifdef GPUPARTICLES_CROSS_BILLBOARD` 与 `ribbonTile` 的 `DirWrap` 特判。

### 6.3 补丁 B：`SourceHistory` Ribbon `EmitLight` 加载期 Fail-Loud 校验（状态：✅ 已实现并完成当前已测环境实机验收落档，2026-12-17，`1-71-0`）

- **加载期校验**：在 `GPUParticles.cpp::LoadEmitterIni` 中检测 `parsed.renderMode == RenderMode::Ribbon && parsed.ribbon.source == GPUParticlesRibbon::SourceKind::SourceHistory && parsed.sceneLight.emitLight`，记录 `logger::warn` 并将 `parsed.sceneLight.emitLight = false;`。
- **附带收益**：同步避免 UI 误计数，并避免 `EmitterDefinition::PackLightControlPayload` 与 `accumulateProxyDemand()` 因默认 `policy == 0`（`OtherEmitters`）且 `emitsLight == true` 将其误踢出 `ParticleProxy3D` 去走 `VS Seg C` 慢路径。
- **未来拓展已知门禁点**：后续若排期实现 `SourceHistory` F3 发光，需注意 `GPUParticles.cpp::InjectClusteredLights()` 顶部的 `frameState.slotCount == 0` 早退条件必须下沉到主粒子池循环内，否则场景仅存在 `SourceHistory` 发光丝带时会被提前拦掉。
- **`1-71-0` 增量包与实机验收落档（2026-12-17）**：
  - `1-71-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-71-0-LightProxyWorldNormalDirWrap-Delta.zip`（`9` 文件，`6,069,916 B`，SHA-256 `E10EB458F01F5CC5368E8FB86A435DD4FD2D23697889CA0C02E892A6D109027A`，覆盖于 `1-70-0` 之上，含 `CommunityShaders.dll`、`GPUParticles.ini`、6 个变更着色器及随包测试预设 `light_proxy_dirwrap_cross_test.ini`）；
  - 离线门禁：`PROXY_WARP_CHECKS=23 PROXY_WARP_FAILED=0 DEBUG_WARNINGS_ERRORS=0`、`TASK_BUILD_EXIT=0`、`PREPARE_SHADERS_EXIT=0`、`SHADER_CHECK_MATRIX=2162` `FAILED=0`（注：`material_inputs_draw_probe` 中 2 项极微弱透明发射用例受既有 `RenderPS.hlsl:814` `< 1e-4` 早期丢弃阈值影响未写入 RT，与 `TEXCOORD15` 签名无关，`225/233` 通过）。
  - **实机验收与保留边界**：用户当前已测环境实机验证（`light_proxy_dirwrap_cross_test.ini` `CrossBillboard` 交叉面片方向性点光明暗对比与 `SourceHistory` Ribbon `EmitLight` 校验）符合预期；保留未扩验边界：VR、完整 GPU 性能矩阵、完整 `Ribbon` 全 `Facing` 实机矩阵。
