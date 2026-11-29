# Mesh 发射形状设计（方案一：推模式 `VS Stream-Out` + GPU 离屏刚体缓存）

> 📚 [文档中心](../README.md) > [design/](./) > 本文件  
> **状态**：✅ **已完成并于 2026-11-29 在当前已测环境完成实机视觉验收落档（版本 `1-34-0`）；排查与验收证据见 [实机验收记录](../issues/mesh-emission.md)。**  
> **前置约定**：[发射器形状设计](./emitter-shapes.md) · [Mesh 渲染形态设计（勿混淆）](./mesh-particles.md) · [反拍脑袋乱改规范](../../.agents/skills/anti-adhoc-engineering/SKILL.md)

---

## 1. 定位、目标与非目标

### 1.1 定位区分
- **`ShapeType::Mesh`（本设计）** 定义粒子**从哪里出生**（出生位置与可选表面法线初速度）；
- **[`RenderMode::Mesh`](./mesh-particles.md)** 定义粒子**长什么样**（自身渲染成三角网格）。两者完全正交，可任意组合（例如从角色盔甲表面发射 Billboard 火焰，或从武器表面发射小碎片 Mesh）。

### 1.2 核心目标
打通两类实用且统一的 Mesh 发射数据源，**共用同一套 `EmitCS.hlsl` GPU 面积加权采样后端**：
1. **场景运行时目标（推模式 `VS Stream-Out` + GPU 离屏刚体缓存）**：
   - 绑定到现有 `GPUParticles` 节点附着体系（`NodeAttachmentSpec` / 玩家 / NPC / 武器 / 场景物件 `NiAVObject` 子树）；
   - **0 帧动画延迟、0 CPU 顶点回读、0 换装卡顿**；
   - 自动兼容静态 `BSTriShape`、骨骼蒙皮 `NiSkinInstance`、HDT-SMP 物理布料、`BSDynamicTriShape` 面部形变与实时换装。
2. **离线静态文件（`.nif` / `.obj`）**：
   - 强制复用现有 [GPUParticlesMeshLoader.h](../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h) 与只读 [`Asset::Data`](../../CommunityShaders/src/Features/GPUParticlesMeshAsset.h)，**严禁另写模型导入器、路径校验器或独立缓存**。

### 1.3 明确非目标（Phase 1 不做）
- **不做封闭网格内部 `Volume` 射线奇偶采样**：`Mode = Volume` 明确告警并说明当前仅支持 `Surface`（或配合 `Jitter` 的表面偏移），不拿表面采样假装内部体积采样；
- **Phase 1 不捕获 `BSEffectShader` 半透明特效材质**：因 `BSEffectShader` 的 `b2` 布局与 `BSLightingShader` 不同；第一阶段只捕获主流 `BSLightingShader` 几何（武器、盔甲、人物、生物、建筑道具）；
- **不扩大主粒子与发射器常量布局**：`ParticleData` 维持 64 B，`EmitterData` 维持 288 B；
- **VR 首版跳过**：第一阶段保留主屏单视图门控（`!REL::Module::IsVR()`）。

---

## 2. 架构总览（方案一）

### 2.1 为什么选 `VS Stream-Out` 推模式而非“拉模式”或“PS 写 UAV”
| 方案 | D3D11 硬件/管线事实 | 结论 |
|---|---|---|
| **CPU 拉模式 + 手写蒙皮** | 引擎 VB/IB 仅带 `VERTEX_BUFFER`/`INDEX_BUFFER` 标志（不能直接作 SRV），无 `rawVertexData` 时需 `Map(READ)` 同步卡顿；拿不到 HDT-SMP 物理与 `BSDynamicTriShape` 形变 | ❌ 维护重、易卡顿、功能残缺 |
| **原渲染 pass 的 VS/GS/PS 写 UAV** | SM 5.0 **禁止 VS/GS 绑定 UAV**；PS 写 UAV 会**废掉 Early-Z**，且只能从朝向镜头且未被遮挡的屏幕像素发粒子（背面停发、密度受距离扭曲） | ❌ 硬件不支持 / 语义错误 |
| **推模式 `VS Stream-Out` + GPU 离屏刚体缓存** | 在引擎绘制命中目标时利用其已绑定的 VB / IB / InputLayout / `b2` / `b10`，关闭光栅化、无 PS 跑一次 `VS + SO`；捕获缓冲带 `STREAM_OUTPUT \| SHADER_RESOURCE` 直接喂给 `EmitCS`，离屏时乘刚体增量变换 | ✅ **0 回读、0 延迟、全兼容变形** |

### 2.2 帧内数据流

```mermaid
flowchart LR
    A["引擎绘制 BSLightingShader::SetupGeometry"] -->|命中附着子树 & 本帧未重复| B["UtilityProbeDrawIndexed (原 Draw 后无光栅化 VS+SO)"]
    B -->|写入 12B 世界坐标顶点| C["soVertexBuffer (STREAM_OUTPUT | SRV)"]
    C -->|本帧有新捕获时| D["MeshEmissionAreaCS + MeshEmissionScanCS"]
    D -->|生成面积前缀和| E["triAreaCdf (SRV t2)"]
    F["离屏帧: 未触发 SO"] -->|直接复用上一帧| C
    F -->|计算 currentRoot * inv(capturedRoot)| G["MeshEmissionCB (b5) deltaTransform"]
    C -->|SRV t1| H["EmitCS.hlsl 统一采样器"]
    E -->|SRV t2| H
    G -->|CB b5| H
    I["静态文件: GPUParticlesMeshLoader"] -->|加载期一次性展开 & 建 CDF| H
```

---

## 3. 坐标空间与骨骼蒙皮数学契约（已核实源码）

> 以下寄存器与语义均已逐行核实 [Lighting.hlsl](../../CommunityShaders/package/Shaders/Lighting.hlsl)、[Skinned.hlsli](../../CommunityShaders/package/Shaders/Common/Skinned.hlsli) 与 [FrameBuffer.hlsli](../../CommunityShaders/package/Shaders/Common/FrameBuffer.hlsli)。

### 3.1 `b2`、`b10` 与 `b12` 的真实对齐关系
1. **`b12`（`FrameBuffer::PerFrame`）**：
   - `CameraPosAdjust` 位于 `b12:c40`（`FrameBuffer.hlsli:19`）；
   - `Lighting.hlsl:112` 的 `BonesPivot` 同样位于 `b12:c40`，两者在 `BSLightingShader` 主渲染阶段是同一偏移量。
2. **非蒙皮几何（`!SKINNED`）**：
   - 读取 `PerGeometry` (`b2:c0..c2`) 的 `row_major float3x4 World`；
   - `worldPosRel = mul(World, float4(input.Position.xyz, 1.0f));`
   - 绝对世界坐标 = `worldPosRel + CameraPosAdjust.xyz`。
3. **蒙皮几何（`SKINNED`）**：
   - `Lighting.hlsl:149` 将 `R8G8B8A8_UNORM` 的 `BLENDINDICES0` 解码为矩阵基址：`precise int4 actualIndices = 765.01.xxxx * input.BoneIndices.xyzw;`（每根骨骼占 `BonesBuffer` (`b10`) 中 3 个 `float4`）；
   - 调用 `Skinned::GetBoneTransformMatrix(Bones, actualIndices, BonesPivot, input.BoneWeights)` 得到相机相对世界矩阵 `worldMatrix`，变换后 `worldPosRel = mul(float4(input.Position.xyz, 1.0f), transpose(worldMatrix))`；
   - 绝对世界坐标 = `worldPosRel + CameraPosAdjust.xyz`。
4. **绝对世界坐标与第一人称世界眼位补偿（`CaptureOriginCB` / `b5`）**：
   - Skyrim 世界坐标可达 $\pm 10^5$ 量级；`GPUParticles` 全链路（`ParticleData::position`）采用绝对世界坐标。捕获 VS 先在相机相对空间计算 `worldPosRel`，再加上世界眼位偏移后写入 SO `float3`；`capturedRootTransform` 同步记录绝对世界矩阵。
   - **第一人称坐标系处理（`1-33-3` / `1-33-4`）**：在 `Main_RenderFirstPersonView` 阶段，引擎会把 `player->Get3D(true)`（第一人称 `skeleton.nif`）临时移到 `(0, 0, 0)`，并把 `b12:c40`（`CameraPosAdjust` / `BonesPivot`）临时覆盖为相对 1P 相机的偏移（例如 `(0, 0, 120.50)`）。因此捕获 VS 新增 `cbuffer CaptureOriginCB : register(b5)`（`float4 CaptureWorldEye`）：第三人称传入 `CameraPosAdjust`（`w = 0`，等价于直接用 `b12:c40`），第一人称则由 `GPUParticlesMeshSceneCapture` 读取 `RE::Main::WorldRootCamera()->world.translate`（回退 `worldEyeSnapshot` / `frameBufferCached`）传入 `CaptureWorldEye`（`w = 1`），使 `worldPosAbs = worldPosRel + CaptureWorldEye.xyz` 精确落在真实世界坐标（同时玩家 1P/3P 附着按对称键 `matchRoot = playerRoot3P`、`fpMatchRoot = playerRoot1P`、`transformNode = playerRoot3P` 归一化）。

### 3.2 极简输入签名与 5 种捕获 VS 变体
- **捕获 VS 只读取 `POSITION0`**（`SKINNED` 变体额外读取 `BLENDWEIGHT0`、`BLENDINDICES0`），**绝不读取 `NORMAL0` / `TEXCOORD0` / `COLOR0`**；
- **5 种变体（覆盖引擎输入布局与 `MODELSPACENORMALS` / `VC` 组合）**：`Static` × `{default, VC}`（仅 `POSITION0`）与 `Skinned` × `{default, VC, MSN, MSN+VC}`（对应 `MeshEmissionCaptureVS.hlsl`）；
- **收益**：
  1. 天然兼容开启 `MODELSPACENORMALS`（顶点流无 `NORMAL0`）的 NPC 身体、地形道具与建筑模型；
  2. 只要引擎原始 `InputLayout` 包含 `POSITION0`（及 `SKINNED` 时的 `BLENDWEIGHT0`/`BLENDINDICES0`），D3D11 输入装配校验恒定通过；
  3. 每个 SO 顶点仅 **12 B（`float3 positionWS`）**，每个三角形仅 **36 B**，面法线在 `EmitCS` 由 `normalize(cross(v1 - v0, v2 - v0))` 解析求得（比读取顶点法线更反映物理变形后的真实几何面朝向）。

---

## 4. D3D11 Stream-Out 捕获机制与安全门控

### 4.1 挂钩位置与主视图窗口门控
复用仓库已有钩子，不额外篡改游戏渲染循环：
1. **目标匹配记录**：`Hooks.cpp:250` `BSLightingShader_SetupGeometry::thunk`（每画一个 `BSRenderPass` 前调用，持有 `a_pass->geometry`）；
2. **Draw 拦截执行**：`Hooks.cpp:632` `UtilityProbeDrawIndexed::thunk`（与现有 `MirrorSurfaceDecalNativeDraw` 同层）。
3. **严格的渲染阶段窗口门控**（仅在主场景与第一人称主视图开放，复用 [Deferred.h](../../CommunityShaders/src/Deferred.h#L200-L228)）：
   - 允许：`Main_RenderWorld`、`Main_RenderFirstPersonView` 作用域内；
   - **明确排除**：`Main_RenderShadowMaps`、`Main_RenderShadowmasks`、`BSCubeMapCamera_RenderCubemap` 以及 `State::ExtraShaderDescriptors::IsReflections`（防止阴影图和反射 cubemap 阶段重复捕获或错坐标）。

### 4.2 零递归重放与 RAII 状态保护
在 `UtilityProbeDrawIndexed::thunk` 内：
1. 先正常执行 `func(context, count, start, base)` 完成引擎原生绘制；
2. 若当前帧处于捕获窗口且 `SetupGeometry` 标记了命中目标：
   - **拓扑检查**：`context->IAGetPrimitiveTopology(&topo)` 必须为 `D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST`；
   - **签名验证**：`geometry` 为 `BSTriShape`，若判为 `SKINNED` 需同时满足 `geometry->skinInstance != nullptr`、`vertexDesc.HasFlag(VF_SKINNED)` 且 VS `b10` 已绑定非空缓冲；
   - **RAII 状态备份**（`ScopedStreamOutCapture`）：保存并还原 `VS`、`GS`、`HS`、`DS`、`PS`、`DepthStencilState`（设 `DepthEnable = FALSE` 仅作防御，核心靠关闭光栅化：`RSSetState` 或 `PSSetShader(nullptr)` + `OMSetRenderTargets(0, nullptr, nullptr)` + `SOSetTargets`；D3D11 规范允许仅设 `VS + GS(with SO) + PS(nullptr)` 且不绑 RTV/DSV 关闭光栅化流输出）；
   - **直接调用原始 `func(context, count, start, base)`**（不经过 vtable thunk），**彻底杜绝递归**；
   - `SOSetTargets(0, nullptr, nullptr)` 解绑并由 RAII 恢复全部引擎管线状态。

### 4.3 多子网格拼接与去重
- 同一附着角色/武器往往包含多个 `BSTriShape`（例如剑身+剑柄、身体+头+护甲）；
- 按目标维护 per-frame 已捕获 `std::unordered_set<const RE::BSGeometry*>` 去重，避免双面材质、透明多 pass 或重绘导致同一子网格被写两次；
- 首个子网格 `SOSetTargets(1, &soBuf, &zeroOffset)`（`zeroOffset = 0`），同帧后续子网格传 `appendOffset = 0xFFFFFFFFu`（D3D11 硬件自动追加）；
- **零 GPU Query 回读（禁止 `D3D11_QUERY_SO_STATISTICS` 阻塞）**：
  - 单目标预算硬上限 `kMaxCaptureTriangles = 65536`（即 `196,608` 顶点）；
  - 每个子网格提交 `subTris = count / 3u`，CPU 累加 `capturedTris = std::min(capturedTris + subTris, kMaxCaptureTriangles)`。若已达上限则本帧该目标不再追加后续 Draw（SO 硬件本身也会安全丢弃超出缓冲末尾的顶点）。

---

## 5. 离屏缓存、冷启动兜底与多发射器共享

### 5.1 按捕获目标共享
多个发射器附着到同一节点（或同一根实体下的子树）时，按规范化目标键（`attachRootIdentity` + 节点路径哈希）共享一份 `SceneMeshCaptureTarget`，同帧只做一次 SO 与一次面积前缀和扫描。

### 5.2 生命周期与静态场景网格缓存（`1-33-1` / `1-33-2`）

| 状态 | 触发条件 | `EmitCS` 采样行为 | 延迟与成本 |
|---|---|---|---|
| **1. `Live`（在屏实时，含骨骼/1P）** | 本帧至少捕获到 1 个三角形（含蒙皮、第一人称 `!frameInFirstPerson` 约束外） | 跑 `AreaCS + ScanCS`（及按需 `SmoothCS`）更新 `triAreaCdf`；`deltaTransform = Identity` | 0 帧延迟，100% 含蒙皮/物理变形 |
| **2. `StaticCached`（静态场景在屏缓存）** | 非蒙皮、非第一人称静态道具已完整捕获且 `MatricesNearlyEqual(currentRoot, capturedRoot)` | **跳过 `VS+SO`、`SmoothCS` 与 `AreaCS/ScanCS`**；直接复用已有 `soVertexBuffer` / `triAreaCdf` / 平滑场 | 0 GPU 重建开销；多子网格离开部分视锥再入镜时，不破坏已有缓存，仅对新可见静态子网格在显式字节偏移 `cachedTris * 36u` 追加后重算 CDF；若发生位姿变化或出现蒙皮 draw，标记 `pendingStaticRecapture` 下一帧干净重捕 |
| **3. `OffscreenCached`（离屏刚体跟随）** | 本帧未触发 SO，但历史已有有效 `soVertexBuffer` 与 `capturedRootTransform` | **跳过 SO 与前缀和扫描**；上传 `deltaTransform = currentRoot * inv(capturedRoot)` 到 `b5`，`EmitCS` 对采出的世界位置与法线做刚体变换 | 0 回读、0 额外扫描；保完整几何轮廓与全局运动 |
| **4. `ColdFallback`（冷启动兜底）** | 读档/生成后目标从未进过视野，尚无 SO 数据 | 退回发射器当前 `worldBound` 球体表面/原点采样；一旦入镜任意 1 帧永久切入 `Live`/`StaticCached`/`OffscreenCached` | 无卡顿、不出错 |

### 5.3 换装 / 卸载 / Cell 切换安全
- 每帧模拟/绘制前校验目标的 `attachOwner`（`RE::ObjectRefHandle`）与 `attachNode`（`NiPointer`）有效性及世界矩阵有限性；
- 若对象卸载、跨 Cell 失效或节点树被替换，立即清零 `hasCachedCapture = false` 并重置 `capturedTris = 0`，不保留悬空指针。

---

## 6. GPU 面积加权 CDF 与 `EmitCS.hlsl` 统一采样契约

### 6.1 2-Pass GPU 面积前缀和（复用 `SortScanCS` 块扫描模式）
仅当目标本帧处于 `Live` 状态（`capturedTris > 0` 且本帧发生新 SO）时执行：
1. **`MeshEmissionAreaCS.hlsl`**（`[numthreads(256, 1, 1)]`）：
   - 读取 `soVertexBuffer` 每三角形 3 个顶点 `v0, v1, v2`；
   - 计算 `area = 0.5f * length(cross(v1 - v0, v2 - v0))`，非有限值或退化面（`< 1e-8f`）记为 `0.0f`；
   - 在组内做 Blelloch / Kogge-Stone inclusive scan 写入 `triAreaCdf[triIdx]`，组末线程将本组总面积写入 `blockSums[groupIdx]`（最大 `65536 / 256 = 256` 个块，单组即可扫描完）。
2. **`MeshEmissionScanCS.hlsl`**（`[numthreads(256, 1, 1)]`）：
   - 先对 `blockSums[0..numBlocks-1]` 做组内 exclusive prefix sum（单 Dispatch 1 组），再按组偏移加回 `triAreaCdf`（或拆为两小 pass 保证无跨组栅栏问题）。
   - 最终 `triAreaCdf[N - 1]` 即总表面积 `totalArea`（供 CPU/GPU 判断有效性）。

### 6.1.1 空间半径平滑法线场（`MeshEmissionSmoothCS.hlsl`，`1-33-0` / `1-33-1`）
为解决低面数网格仅在折角顶点邻接上平滑（过渡区过窄）的问题，在 `NormalSmooth > 0` 时启用单 pass **空间半径平滑法线场**：
- **懒分配空间哈希表**：每目标 `32768` 桶（`512 KB`，`t3` 30-bit 无冲突格点键 + `t4` 定点累加向量），`NormalSmooth == 0` 时完全不分配且不调度；
- **光栅化累加（`AccumulateNormals`）**：步长 `h = NormalSmoothRadius * (2/3)`，最近格点 `floor(p / h + 0.5)`，采用 read-before-CAS 降低原子争用（`kSmoothMaxProbes = 12`）；小三角（`maxEdge <= h`）走单次质心快路径，大三角自适应细分 `N = 2..6`；
- **`EmitCS` 采样插值**：在 `t3`/`t4` 上展开 27 邻域查询，使用 C1 径向核 `(1 - d²/R²)²`，并带背面格点门控（`dot(cellDir, faceN) > -0.25`）与双面法线隔离（`dot(candidate, faceN) > 0.05`），既让折角周围呈平滑扇形过渡，又保持大平面与双面薄片法线不互相污染。

### 6.1.2 零额外积分的表面积回读（`SpawnRateArea`，`1-34-0`）
当发射器配置 `[Emission] SpawnRateArea > 0` 时，按实时表面积等比缩放发射速率：
- **场景 SO 目标**：直接复用 `triAreaCdf[triCount - 1]`，通过 **2 槽 16B `STAGING` 环形缓冲 + 4 字节 `CopySubresourceRegion` + `D3D11_MAP_FLAG_DO_NOT_WAIT`** 非阻塞异步回读总面积（零额外面积积分 pass，且同一捕获目标下的多发射器共享该结果）；
- **离线 `File` 网格与解析形状**：CPU 加载期一次性累加精确面积（含 `File` 缩放面积因子，以及 `Sphere` / `Box` / `Cylinder` / `Cone` 解析表面积）。

### 6.2 `EmitCS.hlsl` 寄存器分配（已全量核对无冲突）
> 已核查 [EmitCS.hlsl](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl)、[MeshUpdate.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshUpdate.hlsli)、[MeshMotion.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshMotion.hlsli)、[CrossBillboard.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/CrossBillboard.hlsli) 与 [Ribbon.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/Ribbon.hlsli)：
> 已有占用为 `b0..b4`, `b7`、`t0`、`u0..u4`。因此新增槽位精确落于空闲区：

| 槽位 | 名称 | 用途 |
|---|---|---|
| `register(b5)` | `cbuffer MeshEmissionCB` | `uint triangleCount`, `uint flags`（bit0 有效 / bit1 `UseSurfaceNormal` / bit2 `applyTransform`）, `float normalSmooth`, `float normalSmoothRadius`, `row_major float4x4 deltaTransform`（`Live` 为单位阵，`OffscreenCached` 为增量矩阵，离线文件为发射器世界矩阵） |
| `register(t1)` | `ByteAddressBuffer GPUParticles_MeshEmitVertices` | 展开后的三角形顶点列表（`triangleCount * 3` 个 `float3`） |
| `register(t2)` | `StructuredBuffer<float> GPUParticles_MeshEmitAreaCdf` | 单调非降面积前缀和（`triangleCount` 个 `float`） |
| `register(t3)` | `StructuredBuffer<uint> GPUParticles_MeshEmitSmoothKeys` | `MeshEmissionSmoothCS` 产出的空间网格哈希键（`32768` 桶，`NormalSmooth == 0` 时不分配） |
| `register(t4)` | `StructuredBuffer<int> GPUParticles_MeshEmitSmoothAccum` | `MeshEmissionSmoothCS` 产出的空间网格定点累加向量（`32768 * 3` 个 `int`） |

### 6.3 统一采样逻辑（场景 SO 与离线 `.nif`/`.obj` 共用）
- **离线静态文件路径**：在加载/换代时由 [GPUParticlesMeshLoader.h](../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h) 产出只读 `Asset::Data` 后，在 CPU 按索引一次性展开为连续 `float3` 三角形顶点并计算面积前缀和上传到 `t1`/`t2`；`b5` 的 `deltaTransform` 传入发射器当前世界变换矩阵。
- **`EmitCS` 采样步骤**：
  1. `totalArea = GPUParticles_MeshEmitAreaCdf[triangleCount - 1]`；若 `totalArea <= 1e-6f` 回退球体/节点原点；
  2. `target = GPUParticles_Rand(seed) * totalArea`；在 `[0, triangleCount - 1]` 上二分查找首个 `triAreaCdf[mid] >= target`；
  3. 读取 `v0, v1, v2`，用 `r1 = sqrt(GPUParticles_Rand(seed))`, `r2 = GPUParticles_Rand(seed)` 做 Osada 均匀重心采样：`bary = (1 - r1, r1 * (1 - r2), r1 * r2)`；
  4. 计算局部采样点 `pos` 与解析法线 `normal = normalize(cross(v1 - v0, v2 - v0))`，应用 `b5.deltaTransform`（以及可选的 `Jitter` 沿法线偏移）；
  5. 若开启 `UseSurfaceNormal`，`GPUParticles_Spawn` 的 `GPUParticles_RandomConeDirection` 轴向改用该三角形世界法线。

---

## 7. 配置接口（INI）与 UI 交互

- **`[Emission]` 面积比例发射（`1-34-0`）**：
  - `SpawnRateArea = 0.0`（可选，单位：每秒每平方世界单位 `particles / (s · u²)`；与 `SpawnRate` / `SpawnRateDistance` 叠加，`SpawnRate = 0` 时完全按实时捕获表面积等比发射，自动适配 3P 全身与 1P 手臂面积差异）。
- **`[Shape]` 配置扩展**（全向后兼容，未配置的老 INI 行为 100% 不变）：
  - `Type = Mesh`
  - `Source = Scene | File`（当配置了 `File` 时默认为 `File`；附着到场景节点且 `Source = Scene` 时启用推模式 SO）
  - `File = <Data-relative .nif/.obj>`（`Source = File` 时必填）
  - `Mode = Surface`（若写 `Volume` 告警并说明暂仅支持表面；`Jitter > 0` 可做沿表面法线厚度抖动）
  - `UseSurfaceNormal = 0 | 1`（是否用采样三角面法线作为喷射锥轴向）
  - `NormalSmooth = 0.0..1.0`（可选，默认 `1.0`；`0.0` 为纯面法线且完全跳过平滑计算与显存分配，`1.0` 为空间半径平滑法线场）
  - `NormalSmoothRadius = 0.5..128.0`（可选，默认 `8.0`；折角/边缘法线平滑过渡带半径，单位同顶点空间）
  - `MaxTriangles = 65536`（可选上限，硬钳位至 `[1, 65536]`）
- **纯发射器级 INI 与 ImGui 只读状态面板**：`NormalSmooth`、`NormalSmoothRadius`、`SpawnRateArea` 均为纯发射器级 INI 参数（不在 ImGui 暴露全局或覆盖滑条）；附着行实时显示当前状态标签（`SO Live (N tris, M submeshes)` / `Static Cached` / `Offscreen Cached` / `Cold Fallback`）、实时表面积 `area=...` 及当前 INI 平滑参数摘要。

---

## 8. 资源预算与性能约束

- **零未使用开销**：无启用 `Shape = Mesh` 的发射器时，**分配 0 字节 VRAM、不挂载或 O(1) 跳过 `SetupGeometry`/`DrawIndexed` 检查**。
- **单捕获目标预算**（上限 `65,536` 三角形）：
  - `soVertexBuffer`：`65,536 × 3 × 12 B` = **2.25 MB**（`STREAM_OUTPUT | SHADER_RESOURCE`）
  - `triAreaCdf`：`65,536 × 4 B` = **256 KB**（`SHADER_RESOURCE | UNORDERED_ACCESS`）
  - `smoothHashKeys + smoothHashAccum`（仅 `NormalSmooth > 0` 时按需懒分配）：`32,768 × (4 B + 12 B)` = **512 KB**（`SHADER_RESOURCE | UNORDERED_ACCESS`）
  - `blockSums`：`256 × 4 B` = **1 KB**
  - 单目标总计 **≈ 3.00 MB VRAM**（关闭平滑时 **≈ 2.51 MB**）；全局活跃场景捕获目标池上限默认为 **8 个**，超出时按 LRU 或告警回退。

---

## 9. 分阶段实施计划与验收矩阵

### Milestone 1：GPU 面积前缀和 + `EmitCS` 统一采样 + 离线静态 `.nif`/`.obj` 复用（✅ 已验收，`1-30-0`，2026-11-28）
- 实现 `MeshEmissionAreaCS` / `MeshEmissionScanCS` 与 `EmitCS` `GPUPARTICLES_SHAPE_MESH`；
- 接入 `GPUParticlesMeshLoader` 窄入口读取 `Asset::Data` 展开顶点与建 CDF（严禁另写解析器）；
- **WARP 离线探针 & 实机验收**：已验证 600 三角形跨块 CDF、1:9 面积比例、`UseSurfaceNormal` 变换及实机 6 面立方体正交外法线喷射。

### Milestone 2：场景运行时推模式 `VS Stream-Out`（Static + Skinned）+ 离屏刚体缓存 + 空间半径平滑法线场（✅ 已验收，`1-31-0` → `1-33-1`，2026-11-28）
- 在 `BSLightingShader_SetupGeometry` / `UtilityProbeDrawIndexed` 接入主视图窗口门控与零递归 `VS + SO` 捕获（5 种捕获 VS 变体覆盖 Static/Skinned × `VC`/`MSN`）；
- 实现多子网格 `append` 拼接 + 去重、静态场景网格缓存（`cachedStatic`）、`OffscreenCached` `deltaTransform` 刚体跟随与 `ColdFallback` 兜底；
- 实现单 pass 空间半径平滑法线场（`MeshEmissionSmoothCS` + `EmitCS` 27 邻域 C1 径向核）；
- **WARP 离线探针 & 实机验收**：已验证静态道具（`WoodenLadle01`、`DweDresser01`）与玩家骨骼（`skeleton.nif`）实时捕获、平滑法线过渡与离屏刚体跟随。

### Milestone 3：实机专项闭环与面积比例发射（✅ 已在当前已测环境验收，`1-33-2` → `1-34-0`，2026-11-29）
- **离屏与部分视锥重入修复（`1-33-2`）**：多子网格静态 `BSFadeNode` 边缘视锥不破坏缓存，按显式字节偏移 `cachedTris * 36u` 追加新入镜子网格；
- **第一人称坐标系对齐与对称附着（`1-33-3` / `1-33-4`）**：`MeshEmissionCaptureVS` 新增 `b5` `CaptureOriginCB` 读取 `RE::Main::WorldRootCamera()->world.translate`，1P/3P 玩家对称绑定且禁止 1P 误缓存为静态；
- **表面积等比发射（`1-34-0`）**：新增 `[Emission] SpawnRateArea` 与 4 字节非阻塞异步面积回读，解决 3P 全身与 1P 双臂密度暴涨问题；
- **验收证据与保留边界**：完整记录、WARP/构建/shader 门禁及未扩验边界见 [实机验收记录](../issues/mesh-emission.md)。

---

## 10. 已知边界与风险清单

1. **`BSEffectShader` 几何暂不捕获**：幽灵/能量盾等走 `BSEffectShader` 的特效网格在 Phase 1 不会触发 SO（因 `b2` 常量布局不同，列为 §12 拓展项）。
2. **冷启动首帧前**：新生成的目标在从未入镜前退回 `worldBound` 球体发射，入镜任意 1 帧后永久解锁完整网格。
3. **离屏期间的动画近似**：离开视锥期间保持完整网格轮廓与整体刚体位移旋转，不更新四肢/物理布料的相对摆动，重新入镜第 1 帧即时恢复。
4. **第一人称坐标系与静态缓存边界**：已通过 `b5` `CaptureOriginCB`（`WorldRootCamera()->world.translate`）、1P/3P 对称附着与 `!frameInFirstPerson` 门控在已测环境验证通过；当前仍跳过 VR（`!REL::Module::IsVR()`），且 HDT-SMP 长时间并发、跨 Cell 压力与完整 GPU 性能矩阵未作全量展开。

---

## 11. 版本与交付索引（`1-30-0` → `1-34-0`）

| 版本 | 日期 | 核心交付内容 |
|---|---|---|
| `1-30-0` | 2026-11-28 | M1：GPU 2-pass 面积前缀和 + `EmitCS` 统一采样 + 离线 `.nif`/`.obj` 复用 |
| `1-31-0` / `1-31-1` | 2026-11-28 | M2：场景推模式 `VS + SO`（Static + Skinned 5 变体）、离屏刚体跟随、`ColdFallback` |
| `1-32-0` | 2026-11-28 | 1-ring 顶点法线平滑原型（实机确认过渡带过窄，随后升级） |
| `1-33-0` | 2026-11-28 | 单 pass 空间半径平滑法线场（`MeshEmissionSmoothCS` 32768 桶哈希 + `EmitCS` 27 邻域 C1 径向核） |
| `1-33-1` | 2026-11-28 | 静态场景网格缓存（`cachedStatic`）、`SmoothCS` read-before-CAS 与质心快路径、移除 GUI 平滑滑条 |
| `1-33-2` | 2026-11-28 | 多子网格静态 `BSFadeNode` 部分视锥保留与显式偏移 `cachedTris * 36u` 增量追加 |
| `1-33-3` / `1-33-4` | 2026-11-28 | `CaptureOriginCB (b5)` + `RE::Main::WorldRootCamera()->world.translate` 第一人称世界眼位对齐、1P/3P 对称绑定 |
| `1-34-0` | 2026-11-29 | `[Emission] SpawnRateArea` 表面积等比发射 + 4B 异步回读；最终增量包 `GPUParticles-1-34-0-MeshEmission-AreaSpawnRate-Delta.zip`（`5,802,088 bytes`，`SHA256=1501B4DFA7D46D860E079EE610F605090B45ED2896A4D33774D3773EB0FBDCF0`） |

---

## 12. 后续可选拓展项（Phase 2 延后清单）

以下 4 项为经确认的后续可选扩展方向，当前不阻塞 Phase 1 落档，按后续实际需求排期：
1. **`BSEffectShader` 网格捕获**：补齐 `BSEffectShader` 对应 `b2` 常量布局的捕获 VS 变体与 `BSEffectShader_SetupGeometry` 挂钩，使幽灵、能量护盾、法术特效等半透明特效网格也能触发实时表面发射。
2. **顶点色 / 贴图遮罩权重发射**：在 `MeshEmissionAreaCS` 中将三角形面积乘以顶点色通道或遮罩贴图采样权重后写入面积 CDF，实现同一模型按区域控制发射密度（例如仅武器刃部/符文发光发射、剑柄不发射）。
3. **子网格名过滤（`SubmeshFilter`）**：在 `[Shape]` 增加按 `BSTriShape` 或节点名称的白名单/黑名单过滤，绑定到角色根节点时可仅捕获指定武器、披风或护甲部件，避免全身统一捕获。
4. **封闭体内部 `Volume` 采样**：为离线静态网格或预处理体素/四面体数据补充严格在封闭体内部的体积采样算法，替代当前仅靠 `Mode = Surface` 配合 `Jitter` 沿法线偏移模拟厚壳的方案。
