# 统一实例数据接口与表驱动合批主干设计

> 📚 [文档中心](../README.md) > design/ > 本文
>
> **状态**：**U1（`1-39-0`）、U2（`1-40-0`）、U3（`1-41-0` ~ `1-45-2`）与 U4-A/B（`1-46-0` ~ `1-47-2`）已实现并完成当前已测环境实机验收（2026-12-03 ~ 2026-12-06）；后续 `1-47-3`（发射公共逻辑收口）、`1-48-0`（动态 `Opaque Mesh` SoA 运动矢量捕获）及 U4-C（`1-49-0` ~ `1-50-0` 动态 `SurfaceContact` 与稀缺 Tier-1 控制面重构）已实现、完成 `1-50-0` 离线门禁并交付增量包（待实机验证）**。
> 本文定义如何消除 `1-36-0` 引入的双轨制（静态 `emitters[]` 主管线 vs 动态 `DrawDynamicBatchedAdditive` 旁路），在不扩大 64B `ParticleData`、不推倒已验收特化路径的前提下，收敛为**对外一套统一实例数据接口、对内一套表驱动合批排序与渲染主干**，让动态实例天然获得跨混合模式深度排序与多形态（`CrossBillboard` / `Mesh` / `Ribbon`）支持。
>
> 相关前置设计：
> - [运行期实例化内核与控制面](./runtime-control-plane.md)
> - [跨混合模式统一深度排序](./unified-blend-sorting.md)
> - [发射子系统与全局粒子池](./emission-pool.md)
> - [Cross-billboard](./cross-billboard.md) / [Ribbon](./ribbon.md) / [Mesh 粒子](./mesh-particles.md)

---

## 1. 问题背景与设计目标

### 1.1 双轨现状与三处断裂点

`1-36-0` 的运行期控制面实现了两级 Slab 池与 JSON/C++/Papyrus 三层控制面，但为了避开静态主干的“装载期前缀和硬分区”与“逐发射器 CPU Dispatch 循环”，另建了一条独立的 `EmitBatchedCS → SimulateBatchedCS → DrawDynamicBatchedAdditive` 旁路，导致三个结构性断裂：

1. **`particle.emitterIndex` 命名空间分裂**：主管线（`SortBuildCS`、`RenderVS`、`RenderPS`、`Cross`、`Ribbon`、`Mesh`、`PointLighting`、`L4`）以 `particle.emitterIndex` 索引静态表；动态旁路则将 `slot`（同样从 `0` 起始）写入 `emitterIndex` 并读独立的 `dynamicRenderDataBuffer`。
2. **绘制入口分叉**：`DrawDynamicBatchedAdditive()` 绕开 `renderGroups`，无法参与跨混合模式深度排序，也无法复用多形态渲染。
3. **形态侧车池静态定死**：`crossStateBuffer`（32B/粒）、`MeshStates`（48B/粒）、`Ribbon` 端点/段池仅在加载期按静态配额总和分配，运行期动态实例无法租借侧车槽位。

### 1.2 设计目标与明确拒绝的重构

- **核心原则**：**对外一套统一实例数据接口，对内一套表驱动排序与渲染主干**——不再为每种形态复制动态渲染器。
- **保留复用与拒绝推倒的边界**：
  1. **保留既有 `TwoLevelSlabAllocator` 与 `Active → Draining → Reaped` 状态机**：继续复用 [运行期实例化内核](./runtime-control-plane.md) 的 `64 / 256 / 1024 / 4096` 档位、`"allowLargeQuota"` 连续多 Superblock 分配、`ClearSlabCS.hlsl` 与单 freelist，**不改回非连续 256 槽分页**（避免小特效 75% 槽位浪费与多页 freelist 负载均衡复杂度）。
  2. **保留 `1-38-0` 已实机验收的 32-bit `VisiblePrimitive` 协议**：继续使用 `planeBudget = 1`、Cross 5-bit 平面索引 + 确定性邻桶防互闪、Ribbon `bit31 = 1` 与 Mesh 桥接（见 [跨混合模式统一深度排序](./unified-blend-sorting.md)）。
  3. **不强行掀翻已验收的静态特化路径**：`MeshEmission`（场景 `VS Stream-Out` + 4B 异步面积回读）、`PointCloud` CSV、`SurfaceBounce`、`Opaque Mesh` Deferred 8-MRT、`Volume Froxel` 继续保留既有契约，采用渐进并轨。

---

## 2. 统一数据契约（不动 64B `ParticleData`）

### 2.1 统一 `instanceId` 命名空间

将所有参与排序与渲染的发射实例编入同一连续索引空间，共用同一张 `emitterRenderDataBuffer` 与形态配置表：

```text
[ 0 .. staticCount - 1 ]                        ← 静态常驻实例（INI 装载）
[ staticCount .. staticCount + dynCap - 1 ]     ← 动态运行期实例（JSON / C++ / Papyrus）
```

- `particle.emitterIndex` 始终存放全局 `instanceId`。
- 所有下游消费者（`SortBuild*CS`、`RenderVS`、`RenderPS`、`PointLighting`、`L4`、`ParticleMotion`）无需区分粒子来源是静态还是动态。

### 2.2 64 槽页粒度 `SlabMetaTable`（O(1) 侧车寻址）

为在不扩大 64B `ParticleData` 的前提下支持运行期动态租借形态侧车（`CrossState` / `MeshState` 等），按 `TwoLevelSlabAllocator` 最小块粒度建立固定页大小的 GPU 页表：

- **页大小**：`kSlabMetaPageSlots = 64`（与最小 Slab 档位一致）。1M 主池共 `16,384` 页 × `16 B` = **256 KB**，常驻 GPU L2 缓存。
- **页表项结构（16 B）**：
  ```hlsl
  struct GPUParticles_SlabMeta
  {
      uint instanceId;       // 全局 instanceId（写进 particle.emitterIndex）
      uint sidecarSlabBase;  // 本页在对应侧车池的起始槽位（无侧车为 0xFFFFFFFFu）
      uint renderMode;       // Billboard / CrossBillboard / Mesh / Ribbon
      uint flags;            // ACTIVE / DRAINING / DEPTH_TEST_ON 等
  };
  ```
- **O(1) 侧车寻址公式**（`ParticleData` 零扩容）：
  ```hlsl
  uint page        = globalSlot >> 6u;
  uint localInPage = globalSlot & 63u;
  GPUParticles_SlabMeta meta = SlabMetaTable[page];
  uint sidecarIdx  = meta.sidecarSlabBase + localInPage;
  ```
  大配额实例连续占用多页时，CPU 按页顺序写入递增的 `sidecarSlabBase`（`base + pageOffset * 64`）。
- **并行 SoA 索引不变式与 `SourceHistory` 边界**：
  - 同一 Archetype 下的多张逐粒子侧车数组（如 Opaque Mesh 的 `MeshState` + `OpaqueMotionHistory`，或 `ParticleChain` 的 `ChainSlot` + `PreparedEndpoint` + `EndpointPointResult`）按相同槽号并行索引（SoA），全部复用同一个 `sidecarIdx = meta.sidecarSlabBase + localInPage`，无需为多侧车膨胀 16B `SlabMetaTable`。
  - **`SourceHistory` Ribbon 不走 `SlabMetaTable`**：`SourceHistory` 不分配 64B 主粒子槽，没有 `globalSlot`；它直接消费统一 `InstanceTable` 的热数据，轨迹点位由独立的固定页环池管理，并输出 `bit31 = 1` 的段引用接入同一套排序组。

### 2.3 冷热数据分离（`Blueprint` vs `Instance`）

- **冷数据（`Blueprint`）**：颜色/尺寸曲线、材质贴图切片、软粒子参数、`additivity`、`CrossBillboard` 片数/排列角/轴缩放、`Mesh` 资产引用、`maxLife` 等只读资产定义，在重载时建立，按资产去重。
- **热数据（`Instance`）**：当前/上帧世界坐标、附着节点四元数、动态倍率（`rateScale` / `emissiveScale` / `colorTint`）、`spawnCount` 与生命周期状态。
- **安全回收**：实例进入 `Draining` 后立即停止发射（`spawnCount = 0`），**绝不做 GPU 存活数回读**；CPU 仅依据 `drainElapsed > blueprint.maxLife + 安全余量` 确认所有粒子过期后，才释放 `InstanceSlot`、主池 Slab 与侧车 Slab 并递增 `generation`，杜绝“粒子未死先换主”。

---

## 3. 统一 GPU 执行与渲染主干

### 3.1 模拟侧：按 `RenderMode` 分桶合批（不塞进单一巨型 CS）

为避免把 `Billboard` / `CrossBillboard` / `Mesh` / `Ribbon` 全部塞进同一个 Compute Shader 导致 D3D11 SM5.0 寄存器压力上升及无谓的 UAV 绑定，模拟阶段**按活跃 `RenderMode` 分桶合批**：

- 每种当前存在活跃实例的形态每帧固定 **1 次 Emit + 1 次 Simulate Dispatch**：
  - **Billboard**：继续走轻量的 `EmitBatchedCS` / `SimulateBatchedCS`（写入全局 `instanceId`，零侧车开销）。
  - **CrossBillboard**：`EmitBatchedCrossCS` / `SimulateBatchedCrossCS` 复用 [`CrossBillboard.hlsli`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/CrossBillboard.hlsli) 现成数学，经 `SlabMetaTable` 读写 32B `crossStateSlabPool`。
  - **Mesh / Ribbon**：后续按同一模式分别走各自的合批更新入口。

### 3.2 排序侧：表驱动合批排序（消灭 $O(N)$ Dispatch 墙）

彻底取代现有 `SortRenderGroup()` 中“每发射器循环 Dispatch 一次”的模式（100 个动态实例会炸出 300 次 Dispatch）：

- 按有效深度状态（`DepthTest = On / Off`）组织排序组。
- 每组上传紧凑的 `SortWorkSpan[]` 描述该组内所有静态与动态参与者的 `(slotBase, entryCount, groupEntryBase, crossPlanes, instanceId)`。
- `SortBuildBatchedCS` / `SortHistogramBatchedCS` / `SortScatterBatchedCS` 每深度组各固定 **1 次 Dispatch**（配合 `SortScanCS` 共 **4 次固定 Dispatch / 组**），直接输出 `1-38-0` 的 32-bit `VisiblePrimitive` 并严格遵守 `kMaxSortPrimitives = 16777216u` 硬上限。

### 3.3 绘制侧：彻底删除 `DrawDynamicBatchedAdditive` 旁路

- 所有活跃动态实例与静态实例合并进入同一 `renderGroups` 列表，**删除 `DrawDynamicBatchedAdditive()`**。
- 统一走 `RenderVS(GPUPARTICLES_SORTED_LIST)` + `RenderPS`（单 `ONE / INV_SRC_ALPHA` PMA 硬件混合态），所有动态实例天然获得跨混合模式深度排序、软粒子、距离雾、运动矢量零污染与 `CrossBillboard` 逐平面渲染。

### 3.4 各形态与子系统接入边界

| 形态 / 子系统 | 接入方式 | 关键约束与预算 |
|---|---|---|
| **Billboard** | 主池 Slab + `InstanceTable` + 合批排序 | 最先并轨，直接替代 `1-36-0` 旁路 |
| **CrossBillboard** | 32B `crossStateSlabPool`（由 `SubpoolArena::crossSlots` 管配额）+ `SlabMetaTable` | 复用 `CrossBillboard.hlsli` 与 `1-38-0` 逐平面 `VisiblePrimitive`（`planeBudget = 1`） |
| **Volume** | 复用共享 `DensityAtlas` 与活跃体积列表 | 动态增删天然适配 `VolumeFroxelInjectCS` |
| **Mesh（透明 / Opaque）** | 48B `meshStateSlabPool` + 共享 Mesh 资产 Blueprint | 动态准入须通过组总三角形 `1,048,576` 上限门禁（超限拒新实例，不踢旧实例） |
| **Ribbon** | `SourceHistory` 分页环形池 + `ParticleChain` 活跃链批处理 | 保留 `bit31 = 1` 逐段排序与 `s1/s2` 双采样器 |
| **Surface Bounce** | 复用既有游戏线程 `TES::Pick` 有限配额槽位 | 超出全局碰撞槽预算时明确拒收或退化，不拖垮主线程 |
| **L3b / L4 / F3** | 通过 `QueryFrameState()` 读取统一 `particles` 与 `emitterRenderDataBuffer` | 下游无需区分静态或动态实例 |

---

## 4. 分期落地计划（U1 / U2 / U3）与验收门禁

### 4.1 阶段 U1：并轨排序主干 + 统一接口底座

- 建立统一 `instanceId` 命名空间与 64 槽页粒度 `SlabMetaTable`；
- 落地表驱动合批排序（每深度组固定 4 次 Dispatch），将动态实例并入 `renderGroups`，**删除 `DrawDynamicBatchedAdditive()`**；
- `GPUParticlesBinderCore.h` 的 `nlohmann::json::parse` 开启 `ignore_comments = true`（支持 `//` / `/* */` 注释）。
- **实机验收目标**：通过 `Bindings/*.json` 生成的动态火/烟实例之间、以及动态实例与静态发射器之间，跨混合模式深度排序遮挡完全正确。

### 4.2 阶段 U2：动态侧车池落地（首站 `CrossBillboard`）

- 将 `RuntimeKernel::SubpoolArena::crossSlots` 接通 GPU 32B `crossStateSlabPool`（懒分配）；
- 落地 `EmitBatchedCrossCS` / `SimulateBatchedCrossCS`，`RenderVS` 通过 `SlabMetaTable` 读取 `crossIdx`；
- 动态 `CrossBillboard` 实例自动进入 U1 合批排序与 `1-38-0` 逐平面 `VisiblePrimitive` 渲染。
- **实机验收目标**：`Bindings/*.json` 绑定的 `unified_blend_cross_test` 在游戏内渲染为真正的 3 平面立体 `CrossBillboard`，与烟雾正确穿插、零闪烁、`emptyPlanes=0`。

### 4.3 阶段 U3：控制面泛型化与后续按需扩展

- **阶段 U3-A（`1-41-0` ~ `1-42-1` 已完成）**：
  - **控制面侧车池泛型化**：将 U2 的 `crossSlabAllocator_` 抽象为类型无关的通用 `SidecarSlabArena`（`SidecarKind` / `stride` / `budget`）与纯数据声明的 `ArchetypeDesc`（声明 `usesMainPool`、`parallelSoAMotion`、`sidecarStride`、排序展开倍率与预算门控），使 `InstanceManager` 对各形态保持类型无关（Mode-Agnostic）。
  - **动态透明 `Mesh` 统一管线与全局深度排序并轨**：接通 `GPUPARTICLES_MESH` 合批发射/模拟、静态/动态统一逻辑 ID 与 `DrainingRetired` 门控；移除 `SortRenderGroup` 对 `!hasMesh` 的屏蔽，将 `Alpha` / `Premultiplied` Mesh 接入 4-dispatch 统一排序主干。
  - **冷热分离与可配置显存预算**：引入 `ColdCache` 复用 Reload 期间不变的贴图组图集与表面常量，将默认 `MeshGpuPeakBytes` 提升至 512 MiB 并暴露 ImGui `Mesh GPU Peak Budget`（512–4096 MiB）滑块。
- **阶段 U3-B（`1-43-0` ~ `1-45-0` 已完成，架构加固于 `1-45-1` 落地）**：
  - 接通动态 `Volume`（`PendingAsset` 就绪晋升 + Froxel 注入）与动态 `F3 / L3b`（`1-43-0`）、修复 `RenderGroup` 跨形态规划顺序（`1-43-1`）、接通动态 `Opaque Mesh`（`1-44-0`）与动态 `Ribbon` / 动态 `L3b Mesh` / 动态 `L4`（`1-45-0`）；
  - 在 `1-45-1` 收口**帧内四相位契约**与**冻结单次渲染组规划**，彻底消除动态 `ParticleChain` `Sim -> Emit` 倒挂、`0-spawn` 跳过拓扑维护、暂停丢清池以及多消费者重调 `BuildRenderGroups` 的结构性裂缝。
- **阶段 U4（`1-46-0` ~ `1-47-2` 已完成实机验收；`1-47-3` ~ `1-50-0` 已实现并交付增量包）**：
  - 将 `ribbonRuntime.receipts` 按流分片并并入全局四相位合批（`1-46-0`）、将常规解析静态发射器收口为 `Pinned Instance` 统一合批主干（`1-47-0`），并在 `1-47-1` / `1-47-2` 完成结构稳定性修复与第一人称 Opaque Mesh 世界相机锁存及视口归一化闭环；
  - 抽取 [EmitCommon.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCommon.hlsli) 收口静态 `EmitCS` 与合批 `EmitBatchedCS` 发射采样与出生逻辑（`1-47-3`），接入动态 `Opaque Mesh` SoA `MeshMotionHistory` 与单次 `MeshMotionCaptureCS` 合批捕获（`1-48-0`），并完成 U4-C 动态 `SurfaceContact` 合批发布与 `1-50-0` 稀缺 Tier-1 控制面/自愈重构（详见 [§5.5](#55-阶段-u4-实施记录1-46-0--1-50-0) 与 [runtime-control-plane.md §10](./runtime-control-plane.md#10-稀缺子池统一准入自愈与正交溢出控制1-50-0)）。

### 4.5 帧内四相位契约与冻结单次渲染组规划（`1-45-1` 架构加固）

为确保所有形态（Billboard / CrossBillboard / Mesh / Ribbon / Volume）在统一控制面下遵循同一套物理与资源契约，不再依赖“手写调用顺序不出岔子”，新增两条架构硬约束：

1. **帧内四相位更新契约（Phase-Locked Frame Update）**：
   - **Phase 0（控制与清池，无条件执行）**：`runtimeKernel.ConsumeAndAdvance()` 产生的 `pendingKernelClears` 与 `needKernelFullWipe` 必须在 `if (paused)` 提前返回之前落地 GPU `ExecuteClearSlab()`，避免暂停状态下执行 `Reload Bindings` / `Evict` 丢失清池指令。
   - **Phase 1（Emit — 仅消费上一帧 `deadList`）**：发射 pass 仅消费上一帧归还的空闲槽位并写入新生粒子及出生回执（如 `RibbonBirthReceipts`），严禁在 Phase 2 之后同帧再次调用 `Emit`。
   - **Phase 2（Simulate — 仅归还本帧死亡槽位）**：模拟 pass 推进存活粒子并将到期槽位压回 `deadList`，遵守一帧延迟 freelist 物理不变量。
   - **Phase 3（Post-Simulate / 拓扑维护，与 `spawnCount == 0` 解耦）**：链式或拓扑维护 pass（如 `RibbonChainCS` 摘除死亡节点并链接新生回执）按活跃实例每帧无条件执行；`spawnCount == 0` 仅允许跳过 Phase 1 的 `Emit` dispatch，绝不允许跳过 `resetNeeded` 或 Phase 3 拓扑收敛。
   - *U4 演进说明*：当前 `1-45-1` 为零额外显存复用单份 `ribbonRuntime.receipts`，动态 `ParticleChain` 在 `PrepareAndRunDynamicBatchedUpdate` 内按流顺序闭环执行 `BeginDynamicRibbonBirths -> (EmitCS if >0) -> SimulateCS -> FinishDynamicRibbonChain`；待 U4 将 `receipts` 按流分片后，可直接并入全局 `All Emits -> All Simulates -> All PostSim` 合批。

2. **单次规划 + 冻结只读渲染组契约（Single-Pass Frozen RenderGroups）**：
   - **Stage A（收集准入 + 单次规划）**：统一判定 `ribbonEligible` 与 `meshRuntime->groupAdmission` 后，**每帧仅调用一次 `BuildRenderGroups()`**，冻结静态与动态（Billboard / Cross / Mesh / Ribbon）的 `groupEntryBase` 与 `totalEntries`。
   - **Stage B（冻结只读消费）**：`PrepareMeshGroups()`、`PrepareRibbonDraws()`、`PrepareCrossDraws()` 均以只读方式消费已冻结的 `renderGroups`，禁止在成功路径上各自偷偷重调 `BuildRenderGroups()`；仅当某个可选消费者发生异常回滚时，才撤销其准入标记并触发一次干净重规划（含依赖方包同步）。

### 4.4 离线与实机门禁

- **离线门禁**：每阶段均须提供覆盖核心断言的 D3D11 WARP 回归探针，并通过 `tools\cs-prepare-shaders.bat`、`tools\cs-check-shaders.bat`（全矩阵 `FAILED=0`）与 `tools\cs-build-task.bat`。
- **实机门禁**：按阶段交付仅含变更运行期文件的增量 Delta ZIP（`CommunityShaders\build\ALL\GPUParticles-<ver>-<tag>-Delta.zip`），附文件清单、字节数、SHA-256、实机验证步骤及明确保留边界。

---

## 5. 阶段 U1 与 U2 实现与实机验收落档（2026-12-03，1-39-0 / 1-40-0）

### 5.1 阶段 U1（`1-39-0`）：统一 `instanceId`、页表与表驱动合批主干

- **代码变更**：
  - `GPUParticlesBinderCore.h`：JSON 解析开启 `ignore_comments = true`。
  - `GPUParticlesBatching.h`：定义 `SlabMetaEntry`、`SortWorkSpan`、`DynamicRenderParticipant`。
  - `BatchCommon.hlsli` / `EmitBatchedCS.hlsl`：引入 `GPUParticles_SlabMeta`，统一 `shapeParams.w` 写入全局 `instanceId`。
  - `SortCommon.hlsli` / `SortBuildCS.hlsl`：新增 `GPUPARTICLES_BATCHED_SORT` 合批排序路径。
  - `RenderVS.hlsl`：修复 `GPUParticles_CrossEmitters` 越界检查误丢弃动态 Billboard 的缺陷。
  - `GPUParticles.h` / `GPUParticlesControlPlane.h` / `GPUParticles.cpp`：统一 `emitterRenderDataBuffer`、建立 `SlabMetaTable` 与固定 4-dispatch 合批排序主干，移除常驻 `DrawDynamicBatchedAdditive` 旁路。
  - `GPUParticles.ini`：版本号升至 `1-39-0`。
- **离线门禁**：
  - `UNIFIED_INSTANCE_U1_WARP_PROBE=PASS`、`PHASE_C_BINDER_TESTS=PASS`
  - `PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`
  - `SHADER_CHECK_MATRIX=2158 SELECTED=2158 PARTIAL=0 COMPILED=21 CACHE_HIT=2137 FAILED=0`（证据：`CommunityShaders\build\ALL\shader-check\runs\20261203T121623-a0969e09`）
- **交付与实机验收**：
  - Delta ZIP：`CommunityShaders\build\ALL\GPUParticles-1-39-0-UnifiedInstanceU1-Delta.zip`（`10` 文件，`5,945,839 B`，SHA-256 `F0BE23C940C577766A6BB5CDC8054A75BCF94A1FD581D0C46FD456E386D09EB9`）。
  - 2026-12-03 用户实机验证通过（"U1通过"）。

### 5.2 阶段 U2（`1-40-0`）：动态 `CrossBillboard` 并轨与 32B 侧车池

- **代码变更**：
  - `GPUParticlesRuntimeKernel.h`：新增 `crossSlabAllocator_` 与 `ConfigureCrossSidecarPool`。
  - `GPUParticlesBatching.h`：增加 `crossAuxBase`。
  - `EmitBatchedCS.hlsl` / `SimulateBatchedCS.hlsl`：新增 `GPUPARTICLES_CROSS_BILLBOARD` 变体。
  - `GPUParticlesCrossRuntime.h`：动态 Cross 池默认 `kDefaultDynamicCrossSuperblocks = 16`（`65,536` 槽），统一 `crossEmitterBuffer`。
  - `GPUParticlesControlPlane.h`：Billboard 与 Cross 按形态分桶 Dispatch。
  - `GPUParticles.cpp`：`UpdateSlabMetaTable` 写入真实 `sidecarSlabBase`，动态 Cross 按平面写入 `SortWorkSpan` 接入同一合批排序组。
  - `GPUParticles.ini`：版本号升至 `1-40-0`。
- **离线门禁**：
  - `UNIFIED_INSTANCE_U2_WARP_PROBE=PASS`、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`
  - `PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`
  - `SHADER_CHECK_MATRIX=2160 SELECTED=2160 PARTIAL=0 COMPILED=2160 CACHE_HIT=0 FAILED=0`（证据：`CommunityShaders\build\ALL\shader-check\runs\20261203T123521-51f812f8`）
- **交付与实机验收**：
  - Delta ZIP：`CommunityShaders\build\ALL\GPUParticles-1-40-0-UnifiedInstanceU2-Delta.zip`（`8` 文件，`5,953,820 B`，SHA-256 `C6E28E0BC5965741E06272A057018E95AE6960F462F5DAFA1B39C8CCCEF9698A`）。
  - 2026-12-03 用户实机验证通过（"U2通过"）。

### 5.3 阶段 U3-A 实施与实机验收（`1-41-0` ~ `1-42-1`）

- **`1-41-0`（控制面泛型化与动态透明 Mesh U3-A）**：
  - 实现 `SidecarKind`、`SidecarSlabArena`、`ArchetypeDesc`（`usesMainPool` / `parallelSoAMotion`）、`PromotePendingAsset`（`GPUParticlesRuntimeKernel.h`）；mode-agnostic `DynamicRenderParticipant`（`GPUParticlesBatching.h`）；`EmitBatchedCS.hlsl` / `SimulateBatchedCS.hlsl` 支持 `GPUPARTICLES_MESH`；`StateRuntime` 动态池与 `DynamicInput`；`kDefaultDynamicMeshSuperblocks = 4`；统一 `BuildRenderGroups` / `PrepareAndRunDynamicBatchedUpdate`。
  - 离线门禁：`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_INSTANCE_U1_WARP_PROBE=PASS`、`UNIFIED_INSTANCE_U2_WARP_PROBE=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`PHASE_C_BINDER_TESTS=PASS`、`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、`SHADER_CHECK_MATRIX=2162/2162 PASS`（`runs\20261203T142400-16aeb4c5`）。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-41-0-UnifiedInstanceU3A-Delta.zip`（`37,475,323 B`，SHA-256 `0540D8F90B89AE604C979B06B2271B1C5ABA840DE3D45517AD170A2762164C66`）。
- **`1-41-1`（透明 Mesh 统一排序并轨）**：
  - 新增 `IsUnifiedSortedEmitter`、移除 `SortRenderGroup` 中 `!a_group.hasMesh` 屏蔽、将 `PrepareMeshResources`/`PrepareMeshSortPackets`/`DrawMeshGroup` 迁移至 `IsUnifiedSortedEmitter` + `SortWorkSpan`，并以 `dynamicEntryHeadroom >= 16384` 替代固定 `4096` 上限；`GPUParticles.ini = 1-41-1`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-41-1-MeshUnifiedSortMigration-Delta.zip`（`37,433,442 B`，SHA-256 `500786335CB74A67DFEC53A30C80635811C7B95F7D7B01FE27303AC691AC3946`）。
- **`1-41-2` / `1-41-3`（架构裂隙弥合与启动 CTD 修复）**：
  - 新增 `DynamicInstanceBase()` / `DynamicInstanceCapacity()` / `TotalInstanceTableRows()`，修正 `CreatePlanResources` `descriptorCount` 不匹配、消除同容量 Reload 冗余 `LoadEmitters(false)` / `QueueMeshAssets()` 并补齐 `DrainingRetired` 门控；`1-41-3` 修复 `CreateParticleBuffer()` 零字节 `deadCountBuffer` 启动 CTD。
  - 增量包（`1-41-3`）：`CommunityShaders\build\ALL\GPUParticles-1-41-3-StartupCtdFix-Delta.zip`（`37,428,980 B`，SHA-256 `1217A149EE48A38D3B3B3A1FA734BE6F2D68F1F66444D3C7B5E632D031614BD4`）。
- **`1-42-0` / `1-42-1`（Mesh 冷热分离与 512 MiB 可配显存预算）**：
  - 实现 `ColdCache` + `ValidSurfaceConstants` + `TryReuseColdCache`（`GPUParticlesMeshAtlas.h`）、`coldAtlasCache` 与去重 `RetainedBytes`（`GPUParticlesMeshMainRuntime.h`），`QueueMeshAssets` / `PrepareMeshResources` 支持冷贴图与表面常量跨 Reload 复用并输出拒绝原因统计；`1-42-1` 将默认 `MeshGpuPeakBytes` 升至 `512 MiB`、暴露 ImGui `Mesh GPU Peak Budget`（`512–4096 MiB`）滑块并细化 Bridge 预算告警。
  - 离线门禁：`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`run_mesh_atlas_probe.ps1 -Label atlas-cold-hot`（`RUN_EXIT=0`, `COMPILE_EXIT=0`, `POSITIVE_EXIT=0`, `NEGATIVE_DETECTED=True`）、`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`。
  - 增量包（`1-42-0`）：`CommunityShaders\build\ALL\GPUParticles-1-42-0-MeshColdHotSeparation-Delta.zip`（`37,540,336 B`，SHA-256 `AE443257C10689F275BC3A747E5FDFD2F9DFE3D833C4970D9066E0671B1D1729`）；增量包（`1-42-1`）：`CommunityShaders\build\ALL\GPUParticles-1-42-1-MeshBudgetConfig-Delta.zip`（`37,504,346 B`，SHA-256 `92C4CF5489F78189D773B198DDC5E51992C960542C1E3D19118E87CE4A1BA000`）。
- **实机视觉验收（2026-12-04）**：用户实机测试 `magestatue_static.nif`（`BlendMode = Alpha, Opacity = 0.5`）与 `Additive` 火焰 / `Alpha` 烟雾 / `CrossBillboard` 混排并反复执行 `Reload Emitters`，确认透明 Mesh 渲染与 Reload 复用冷贴图完全正常。同时记录：单粒子雕像每次 Reload 后在 `0.75× ~ 1.25×` 间随机缩放属于 `EmitCS.hlsl` / `EmitBatchedCS.hlsl` 既有 `lerp(0.75, 1.25, GPUParticles_Rand(seed))` 发射缩放行为，非状态丢失或贴图异常。
- **`1-42-2`（发射器大小随机抖动开关 `[Appearance] SizeJitter`）**：
  - 在 `EmitterDefinition` / `GPUParticles.cpp` 新增 `[Appearance] SizeJitter`（默认 `true`），通过零扩容方式复用到 `EmitterData::sizeKeys[0].y`、`InstanceSimData::overrides[3]` 与 `GPUParticlesContact::BirthInput`，覆盖 `EmitCS.hlsl`、`EmitBatchedCS.hlsl` 与 `GPUParticlesContactCore.h` 三条发射路径。
  - 离线门禁：`SHADER_CHECK_MATRIX=2162/2162 FAILED=0`（`runs\20261204T093219-44e79ed9`）、`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-42-2-EmitterSizeJitter-Delta.zip`（`37,543,370 B`，SHA-256 `10A0FC32508ACE848A7E6DD34CBD34B6606919E4BB429B021251E749BE14F8E0`）。
- **`1-42-3`（统一发射调度 `EmissionClockState` + 物理/逻辑配额分离 + Bridge 动态三角余量 + `SizeJitterRange`）**：
  - 抽取 `EmissionClockState` 与 `AdvanceEmissionSchedule()`，使静态 `Draw()` 与动态 `PrepareAndRunDynamicBatchedUpdate()` 共享同一发射调度逻辑，补齐动态实例的 `BurstCount`/`BurstInterval`/`BurstCycles`、`SpawnRateDistance` 与 `SpawnRateArea`。
  - 分离 64 槽物理 Slab 与 `logicalQuota = min(requestedQuota, slab.quota)`（`InstanceRecord`、`PendingSlabClear`、`ClearSlabCS.hlsl` 高位编码、`BuildRenderGroups` 限频告警、`PrepareMeshFrame`），消除低配额高模 Mesh 被 64 倍放大丢弃的问题。
  - 当 `dynMeshSuperblocks > 0` 且存在透明 Mesh 时，将 Mesh Bridge `maximumTriangles` 扩展至 `runtime.limits.trianglesPerGroup`（`1,048,576`）。
  - 新增 `[Appearance] SizeJitterRange`（默认 `0.25`，限幅 `[0.0, 0.99]`）。
  - 离线门禁：`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、定向 FXC（`CLEAR_SLAB` `1/1`、`EMIT` `8/8`、`FAILED=0`）、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`PHASE_C_BINDER_TESTS=PASS`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-42-3-DynamicMeshBurstAndJitterRange-Delta.zip`（`37,590,701 B`，SHA-256 `2692A61F1228BF141C571AB76133C30E5EF655BF660CB240E63CBA8FC2DE33FF`）。
- **`1-42-4`（一等公民清退事件 `EvictInstance` + `drainOnDeactivate`）**：
  - 在 `RuntimeKernel` 新增 `CommandKind::EvictInstance` / `EnqueueEvict`；将远离超过 `deactivateDistance`、`Reload Bindings`（`LoadBindings` / `StopAllAndClear`）、宿主卸载（`RemoveByTargetHandle` / `RemoveByBindingKey`）及优先级抢占默认改为触发清退事件（1 帧内立即 `ReapRecord` + `PendingSlabClear`），并新增 JSON 可选字段 `"drainOnDeactivate": true` 供短寿命特效按需保留自然飘散。
  - 回归测试：`phase_c_binder_test.cpp` 新增 `TestEvictOnDeactivateAndReloadForLongLifePreset`；`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-42-4-EvictEvent-Delta.zip`（`37,512,379 B`，SHA-256 `B94ED1067E46C417B6832AE470E8984878579F2DC46914484423E3DE2D696AF1`）。
- **动态透明 Mesh 实机验收（2026-12-04）**：用户实机验证 `[Appearance] SizeJitter` / `SizeJitterRange` 与 `ModelForm` JSON 规则动态透明 `Mesh_NIF_Statue_Test`（400 单位内自动激活、远离超过 800 单位立即清退、再次靠近重新激活、`Reload Bindings` 立即清退）全部通过。

### 5.4 阶段 U3-B 与 `1-45-1` 架构加固实施记录（`1-43-0` ~ `1-45-1`）

- **`1-43-0`（U3-B1：动态 `Volume` 与跨形态消费端 `F3` / `L3b`）**：
  - 接通动态 `Volume`（`PendingAsset` 晋升 + Froxel `volumeRequests` + L4 透射）、动态 `F3`（`InjectClusteredLights`）与动态 `L3b`（`LegacyWantsPointLighting` / `LegacyPointSlotCount`）。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-43-0-UnifiedU3B1-VolumeAndConsumers-Delta.zip`（`37,474,564 B`，SHA-256 `BEFC60BF3EFFC87D70086CA98036FAFDAA6105647BC0B56DCA309780C24C9477`）。用户实机验收 `Volume` 与 `Billboard` 通过。
- **`1-43-1`（`RenderGroup` 跨形态规划顺序修复）**：
  - 移除 `PrepareCrossDraws()` 内部隐藏 `BuildRenderGroups()`，将 `PrepareCrossDraws()` 移至 `PrepareMeshGroups()` 之后，移除 `BuildRenderGroups` 中 `!candidate.hasMesh || isMesh` 隔离屏障。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-43-1-UnifiedRenderGroupOrder-Delta.zip`（`37,487,495 B`，SHA-256 `1A2D8DE02EEF16F782AFFC3149655E1D9735339A96B242A03A0A35304BCF7D90`）。用户实机验收 `CrossBillboard` 通过。
- **`1-44-0`（U3-B2：动态 `Opaque Mesh`）**：
  - 接通动态 `Opaque Mesh` 模拟与元数据，并在 `NativeSurface::State` 中加入 `dynamicPackets` / `dynamicEntryBuffers`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-44-0-UnifiedU3B2-DynamicOpaqueMesh-Delta.zip`（`37,519,127 B`，SHA-256 `15C73DE1207154017A6BA2910428B49B87827EAF85B688118A7D1940021FD1F0`）。用户实机验收通过。
- **`1-45-0`（U3-B3：动态 `Ribbon` + 动态 `L3b` Mesh + 动态 `L4` 表面透射）**：
  - 在 `RibbonRuntime` 预分配 `kMaxDynamicRibbonFlows = 16` 动态流，接通 `AdvanceRibbonSources`、`BeginDynamicRibbonBirths`、`FinishDynamicRibbonChain`、`PublishRibbonFrame`、`PrepareRibbonDraws`、`dynamicRibbonSpans` 与动态 L3b/L4。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-45-0-UnifiedU3B3-DynamicRibbonAndL3bL4-Delta.zip`（`37,587,527 B`，SHA-256 `40B0254566FDA6A92A8CBBFCE5ABDDCF509379E042414D6BBC66CA9D11F55E10`）。
- **`1-45-1`（帧内四相位契约 + 冻结单次渲染组 + 动态 `ParticleChain` Ribbon 稳定性修复）**：
  - 定位并修复 `1-45-0` 实机 `Reload Bindings` 后动态 `Ribbon` 时有时无的根因：动态 `ParticleChain` 先 `SimulateBatchedCS` 后 `EmitCS` 破坏一帧延迟 freelist 契约，且 `ribbonSpawns == 0u` 时跳过 `FinishDynamicRibbonChain`，导致 LIFO 复用同槽位触发 `RibbonChainCS::RibbonFail(stream)` 永久置死。
  - 落地 4 相位契约（Phase 0 清池无条件执行；动态 `ParticleChain` 按流严格执行 `BeginDynamicRibbonBirths -> (EmitCS if >0) -> SimulateCS -> FinishDynamicRibbonChain`；夹紧 `ranges.w` 至 `count`）与单次冻结 `BuildRenderGroups()`（`PrepareMeshGroups` / `PrepareRibbonDraws` / `PrepareCrossDraws` 只读消费）。
  - 离线门禁：`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`ribbon_state_probe`（`135` 项断言、`DEBUG_LAYER=ON errors=0`）、`DYNAMIC_RIBBON_CHAIN_LIFECYCLE_PROBE=PASS`（`flows=2 posValidEndpoints=2,2 posFail=0 negFail=2 DEBUG_LAYER=ON errors=0`）。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-45-1-UnifiedPhaseContractAndRibbonFix-Delta.zip`（`2` 文件：`SKSE\Plugins\CommunityShaders.dll`、`Shaders\Features\GPUParticles.ini`；`5,933,293 B`；SHA-256 `0F38A6159F88094A2AE4D78540F768FC8E8166173F00C97A0C688F8252FDA263`）。
- **`1-45-2`（动态 Ribbon 端点切片步长与 L3b 点光缓冲容量修复）**：
  - 修复 [GPUParticlesRibbonRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesRibbonRuntime.h) 中动态流 `addEndpoints` 仅按 `maxHist + 1`（`17`）步进、漏算 `ParticleChain` `maxChain`（`128`）导致相邻动态流互相覆写 `RibbonEndpoints`、触发 `emitterDense` 校验丢弃的故障；同步将 `RibbonPointResults` 容量对齐到 `ribbonRuntime.endpointCount`，避免 `SourceHistory` 与 `ParticleChain` 动态流 L3b 点光越界。
  - 离线门禁：`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`ribbon_state_probe`（`135` 项断言、`DEBUG_LAYER=ON errors=0`）、`DYNAMIC_RIBBON_CHAIN_LIFECYCLE_PROBE=PASS`（含双流 `128` 槽端点不重叠校验、`DEBUG_LAYER=ON errors=0`）。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-45-2-DynamicRibbonEndpointStrideFix-Delta.zip`（`2` 文件：`SKSE\Plugins\CommunityShaders.dll`、`Shaders\Features\GPUParticles.ini`；`5,937,058 B`；SHA-256 `4773D6F6EF2E4818F5002922EDE765EFEF3AB5DAF9F6846C2C400C4A305474DD`）。**实机验收通过**（2026-12-05 用户确认“符合预期”，U3 阶段正式收口）。

### 5.5 阶段 U4 实施记录（`1-46-0` ~ `1-50-0`）

- **`1-46-0`（U4-A：`Ribbon` 出生回执按流分片 + 全局四相位合批收口）**：
  - [EmitCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl) 与 [RibbonChainCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonChainCS.hlsl) 按既有不重叠 `RibbonEmitter.ranges.x`（`chainBase`）对 `RibbonBirthReceipts` / `RibbonReceipts` 分片读写（零结构扩容、零 ABI 变更）。
  - [GPUParticlesRibbonRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesRibbonRuntime.h) 将 `candidate.receipts` 容量由 `max(quota)` 改为 `chainCount`，并在 `FinishDynamicRibbonChain` 中独立重绑 `b3`（`RibbonEmitterCB`）。
  - [GPUParticlesControlPlane.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesControlPlane.h) 将动态 `ParticleChain` Ribbon 正式并入全局四相位合批更新：`Phase 1` 统一执行 Billboard `EmitBatchedCS` 与全部动态 `ParticleChain` `EmitCS`；`Phase 2` 单次 `SimulateBatchedCS` 联合模拟全部动态 Billboard 与 `ParticleChain`；`Phase 3` 统一执行全部 `FinishDynamicRibbonChain` 拓扑提交。
  - 离线门禁：`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、`SHADER_CHECK_MATRIX=2162 SELECTED=2162 PARTIAL=0 COMPILED=473 CACHE_HIT=1689 FAILED=0`（`runs\20261205T070043-16e68ed5`）、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`ribbon_state_probe`（`135` 项断言、`DEBUG_LAYER=ON errors=0`）、`DYNAMIC_RIBBON_CHAIN_LIFECYCLE_PROBE=PASS`（全局 4 相位交错 + 分片回执 + `128` 槽不重叠、`DEBUG_LAYER=ON errors=0`）。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-46-0-UnifiedU4A-RibbonShardedBatch-Delta.zip`（`4` 文件：`SKSE\Plugins\CommunityShaders.dll`、`Shaders\Features\GPUParticles.ini`、`Shaders\GPUParticles\EmitCS.hlsl`、`Shaders\GPUParticles\RibbonChainCS.hlsl`；`5,958,611 B`；SHA-256 `799788221075921D71169893D3469EAE167BB6FCD08E560ED9A410D878BBBBE1`）。**实机验收通过**（2026-12-05 用户确认“符合预期”）。
- **`1-47-0`（U4-B：常规解析静态发射器作为 `Pinned Instance` 收口至统一合批主干）**：
  - [GPUParticles.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.h)、[GPUParticlesControlPlane.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesControlPlane.h) 与 [GPUParticles.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.cpp)：
    - 新增 `IsUnifiedBatchedStaticEmitter` 与 `staticUpdatedByUnifiedBatch`，将不依赖 `PointCloud` / `MeshEmission` / `SurfaceContact` / `Opaque Mesh Motion` / 静态 `Ribbon` / `NativeBirthVelocity` / `attachRotateDirection` / `triggerEvent` 的常规解析静态发射器（`Billboard` / `Volume` / `CrossBillboard` / 透明 `Mesh`）写入统一 `InstanceSimData` 表前部 `[0 .. staticCount - 1]`（与动态实例 `[staticCount .. ]` 同表同合批），`AdvanceParticles()` 对已合批项直接跳过。
  - 离线门禁：`PREPARE_SHADERS_EXIT=0`、`TASK_BUILD_EXIT=0`、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`ribbon_state_probe`（`135` 项断言、`DEBUG_LAYER=ON errors=0`）、`DYNAMIC_RIBBON_CHAIN_LIFECYCLE_PROBE=PASS`（`DEBUG_LAYER=ON errors=0`）。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-47-0-UnifiedU4B-PinnedStaticBatch-Delta.zip`（`2` 文件：`SKSE\Plugins\CommunityShaders.dll`、`Shaders\Features\GPUParticles.ini`；`5,978,204 B`；SHA-256 `3EE9BC6CCFF2D0D8547C9113A99F786AC0C00815B62D4E4EC043507DBD0C9F4C`）。实机初步表现符合预期，随后经由 `1-47-1` 与 `1-47-2` 修复闪退与第一人称 Opaque Mesh 消失问题后完成最终验收。
- **`1-47-1`（结构稳定性修复与 1P 诊断：消除 `StructuredBuffer` 越界读、移除 `MeshEntries`、事件入队与上限对齐）**：
  - [MeshDeferredVS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshDeferredVS.hlsl)、[GPUParticlesMeshSurface.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesMeshSurface.h) 与 [GPUParticlesMeshSurfaceRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesMeshSurfaceRuntime.h)：移除未实际使用的 `MeshEntries`（`t1`）与 `dynamicEntryBuffers` / `dynamicEntryCapacities` 及对应峰值预算计数。
  - [GPUParticlesBufferHelpers.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesBufferHelpers.h) 及全特征合批/模拟/运动/Cross/Ribbon/ScreenSpaceBounce 模块：将 `GPUParticles` 内所有旧 `StructuredBuffer` 统一迁至 `Buffer` + `UploadDynamicStructuredBuffer<T>`，消除以容量作 `memcpy` 长度引发的堆越界读崩溃。
  - [GPUParticlesBinderCore.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesBinderCore.h)、[GPUParticlesBinderRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesBinderRuntime.h)、[GPUParticlesRuntimeKernel.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesRuntimeKernel.h) 与 [GPUParticles.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.cpp)：`TESObjectLoadedEvent` 改为只入队 `FormID + loaded` 由主线程消费；统一并对齐运行期内核槽位上限到 `256`；放行 `quota == 0` 的动态 `SourceHistory` Ribbon 进入 `BuildRenderGroups` 与 `appendSurfaceDraw`。
  - 离线门禁：`TASK_BUILD_EXIT=0`、`SHADER_CHECK planned=2162 COMPILED=2 CACHE_HIT=2160 FAILED=0`、`PREPARE_SHADERS_EXIT=0`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-47-1-Hotfix-Delta.zip`（`5,971,593 B`；SHA-256 `7DF581E2FEA918804C86900F903F950A56E04DA8A1449ADE9ADB0F9E012D10FD`）。实机闪退已消除，并由 `[Opaque1PDiag]` / `[Opaque1PDrawDiag]` 日志定位第一人称 Opaque Mesh 消失的双重并发根因：`Main_RenderDepth` 末段在 `fp=1` 时将全局 `b12` 覆写为 1P 相机原点 `endCam=(0.00,0.00,120.50)`，且将 D3D 视口压缩至 `endVp=(0,0,1706,960, 0.000..0.100)`（`MaxDepth = 0.100`）。
- **`1-47-2`（第一人称 Opaque Mesh 世界相机锁存、视口深度归一化与预通道清理）**：
  - [GPUParticles.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.h)、[GPUParticlesMeshMainRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesMeshMainRuntime.h)、[GPUParticlesMeshSurfaceRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesMeshSurfaceRuntime.h)、[GPUParticles.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.cpp) 与 [Hooks.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Hooks.cpp)：在 `SurfaceReceiverUnmap::thunk` 的 `if (camera)` 分支接入 `OnPerFrameUnmapped(...)`，配合 `OnSceneDepthPrepassBegin()` 入口预锁存 + 预通道窗口内世界相机 `Unmap` 覆盖更新（要求透视 `_44` 近似 0、有限非零逆矩阵、视口非 `0..0.1`、且 `CameraPosAdjust` 匹配 `RE::Main::WorldRootCamera()`），屏蔽末段 1P 手臂 `b12` 覆写，同时零改动全局 `SetCameraData`（保留原生 TAA/FSR3 jitter 与下游状态）；`WorldDepthCameraLatch::buffer` 命名为 `GPUParticles::MeshWorldDepthCamera` 并计入 `ActualGpuBytes()`，`Reset()` 与 `OnSceneDepthPrepassEnded()` 均显式收口窗口；清理 `1-47-1` 临时诊断日志。
  - [Deferred.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Deferred.h) 与 [Deferred.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Deferred.cpp)：在 `OnSceneDepthPrepassEnded()` 取得主分辨率 `surface.viewport` 后先归一化 `MinDepth = 0.0f`、`MaxDepth = 1.0f`，再显式传入 `Deferred::PrepareSurfaceComposition()`，同步避免 1P/3P 切换时 `surfaceDecalBridge` 反复重建及 `DeferredSurfaceShadowReceiver` 因 `MaxDepth != 1` 拒收太阳阴影。
  - [TerrainBlending.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/TerrainBlending.cpp)：移除 `Main_RenderDepth` 的 `else` 分支内孤儿/重复 `OnSceneDepthPrepassBegin()` 调用，由 `Deferred::Hooks::Main_RenderDepth` 成对托管。
  - 离线门禁（最终修改后全数执行）：`TASK_BUILD_EXIT=0`、`PREPARE_SHADERS_EXIT=0`、`SHADER_CHECK planned=2162 COMPILED=0 CACHE_HIT=2162 FAILED=0`。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-47-2-Hotfix-Delta.zip`（覆盖 `1-47-1` 安装，`2` 文件：`SKSE/Plugins/CommunityShaders.dll` `23,483,392 B`、`Shaders/Features/GPUParticles.ini` `1-47-2` `24 B`；总长 `5,939,810 B`；SHA-256 `1DC5C283FCC3139B48B9F0A765788A5153B428A4A1EAB08BE930161BB2E3D89D`）。**实机验收通过**（2026-12-06 用户确认“通过，落档”，U4 阶段及当前第一人称 Opaque Mesh / 闪退问题正式闭合）。
- **`1-47-3`（`EmitCommon.hlsli` 发射公共数学与出生状态收口）**：
  - [EmitCommon.hlsli](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCommon.hlsli)、[CrossBillboard.hlsli](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/CrossBillboard.hlsli)、[EmitCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl)、[EmitBatchedCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitBatchedCS.hlsl)、[SimulateCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl) 与 [SimulateBatchedCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SimulateBatchedCS.hlsl)：抽取统一槽位获取、解析形状采样、圆锥方向、粒子出生与 `CrossBillboard` 出生/模拟公共函数，消除 `EmitCS` 与 `EmitBatchedCS` 间在默认 `+Z` `Box` 基向量、`Cone` 体积/侧面分布、`Box`/`Cylinder` 表面采样与子帧寿命补偿上的双轨漂移。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-47-3-UnifiedEmitCommon-Delta.zip`（`8` 文件：`SKSE/Plugins/CommunityShaders.dll`、`Shaders/Features/GPUParticles.ini`、`EmitCommon.hlsli`、`CrossBillboard.hlsli`、`EmitCS.hlsl`、`EmitBatchedCS.hlsl`、`SimulateCS.hlsl`、`SimulateBatchedCS.hlsl`；`5,978,824 B`；SHA-256 `9A4C395DD90D54CB32C9D7F89C18DF791CF44BF8909CBAD9B30BEC7BCDE1A9EA`）。
- **`1-48-0`（动态 `Opaque Mesh` SoA 运动矢量历史与单次合批捕获）**：
  - [MeshMotion.hlsli](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshMotion.hlsli)、[MeshMotionCaptureCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshMotionCaptureCS.hlsl)、[MeshDeferredVS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshDeferredVS.hlsl)、[MeshRenderVS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshRenderVS.hlsl)、[MeshState.hlsli](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshState.hlsli) 等：按 `stateIndex` 1:1 并行 SoA 索引 `MeshMotionHistory`（`identity` 携带 `renderFrame / simFrame / emitterIndex / birthToken`，通过 `MeshMotionPreviousValid` 校帧与出生令牌防 ABA 错帧），并由 `MeshMotionCaptureCS` 每帧在 Opaque 绘制后通过 `ActiveSlabChunk` 统一捕获静态与动态实例。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-48-0-U4-OpaqueMotion-Delta.zip`（`15` 文件；`5,955,346 B`；SHA-256 `1D86955CEA1EFCF373BA08D8FA9BC83DCBCCDE458856CC989BA0EAAB323EDCA2`）。
- **`1-49-0`（U4-C：动态 `SurfaceContact` 接通与合批发布）**：
  - [NativeContactPublishCS.hlsl](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/features/GPUParticles/Shaders/GPUParticles/NativeContactPublishCS.hlsl) 等：引入 `ContactPublishSpan`（`contactBase` / `slotBase` / `quota` / `emitterIndex`）与 `ActiveSlabChunk`，支持通过统一粒子池区间合批发布原生表面接触行，使 `Bindings/*.json` 与 API/Papyrus 动态实例也能走 `CpuNativePick` 表面反弹/消亡。
  - 增量包：`CommunityShaders\build\ALL\GPUParticles-1-49-0-U4-DynamicContact-Delta.zip`（`3` 文件：`SKSE/Plugins/CommunityShaders.dll`、`Shaders/Features/GPUParticles.ini`、`Shaders/GPUParticles/NativeContactPublishCS.hlsl`；`5,957,895 B`；SHA-256 `015A3D9405ED79D9EE8AA570BAF5771432F5C8C0BC4A63D37DDA53C14724565C`）。实机初步测试中暴露出无 `"maxQuota"` 解耦时动态绑定整块索要 `4096` 槽挤爆 `256` 槽 Tier-1 池导致静默降级、旧枚举将 `"preempt"` 混同降级与关闭 `DepthSort` 时 `DrawDynamicUnsortedFallback` 漏画 `CpuNativePick` Billboard 的控制面问题，遂在 `1-50-0` 集中重构收口。
- **`1-50-0`（U4-C 收口：Tier-1 稀缺槽位统一控制面、自愈重建与无排序兜底绘制修复）**：
  - 完整架构改动见 [runtime-control-plane.md §10](./runtime-control-plane.md#10-稀缺子池统一准入自愈与正交溢出控制1-50-0)：实现统一空间效用抢占（`PreemptionUtility`）、规则 `"maxQuota"` 解耦与可行性校验（`ValidateContactBindingFeasibility`）、四态正交 `CollisionOverflowPolicy`（`0..3`）及 `desiredSimBackend`、`ContactStateEpoch` 门控防每帧重入空转、`NativeContactRuntime` 按容量与变体自愈重建、`DrawDynamicUnsortedFallback()` 补齐动态 `CpuNativePick` Billboard 绘制、`DrawSettings` `Runtime Control Plane` UI（含 `Tier-1 Bounce Slots`、`Collision Overflow Policy` 与实时 `Tier1Contact` 遥测），并隔离 `SetCollisionOverflowPolicy()` 与 `CreateParticleBuffer()` 的池配置权。
  - 离线门禁（全部于最终修改后实测通过）：`TASK_BUILD_EXIT=0`、`PREPARE_SHADERS_EXIT=0`、`SHADER_CHECK_MATRIX=2160 SELECTED=2160 PARTIAL=0 planned=2160 CACHE_HIT=2160 FAILED=0`、`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`PHASE_B_API_TESTS=PASS`、`PHASE_C_BINDER_TESTS=PASS`，以及 7 项 Unified WARP 探针（`UNIFIED_DYNAMIC_CONTACT_WARP_PROBE`、`UNIFIED_INSTANCE_U1_WARP_PROBE`、`UNIFIED_INSTANCE_U2_WARP_PROBE`、`UNIFIED_INSTANCE_U3A_WARP_PROBE`、`UNIFIED_OPAQUE_MESH_MOTION_WARP_PROBE`、`UNIFIED_BLEND_PHASE2_WARP_PROBE`、`UNIFIED_BLEND_SORTING_WARP_PROBE`）全部 `PASS`；AIO `DLL_PARITY=True`（`23,514,112 B`）与 `INI_PARITY=True`（`Version = 1-50-0`）。
  - 增量包（基于 `1-49-0` 覆盖安装）：`CommunityShaders\build\ALL\GPUParticles-1-50-0-U4-DynamicContact-ControlPlane-Delta.zip`（`2` 文件：`SKSE\Plugins\CommunityShaders.dll` `23,514,112 B`、`Shaders\Features\GPUParticles.ini` `24 B`；总长 `5,964,434 B`；SHA-256 `C4AA2D44F69D9C321D022961624CF00930A4FC6FB16233845FB38CB9413DB3CF`），**待进游戏实机验证**。

### 5.6 保留边界（尚未验证/未并轨项）

- ~~特殊静态能力（`PointCloud` / `MeshEmission` / 静态 `SurfaceContact` / 静态 `Ribbon` / `Volume` / 原生输入项）仍保留在 `AdvanceParticles()` 窄兼容路径~~：**已于 [§6 U5](#6-u5-规划单控制面--统一帧输入-ir--双模拟后端与-advanceparticles-退役设计2026-12-11-修订)（`1-55-0` ~ `1-57-0`）全面收口并退役 `AdvanceParticles()`**（仅静态 `SourceHistory` `Ribbon` 按设计保持独立流式更新，`Volume` / `ParticleChain` `Ribbon` / `SurfaceContact` / `PointCloud` / `MeshEmission` 均已并入统一控制面与双模拟后端）。
- `1-47-3`（发射公共数学收口）、`1-48-0`（动态 `Opaque Mesh` 运动矢量）与 `1-49-0` / `1-50-0`（动态 `SurfaceContact` 与 Tier-1 稀缺槽位控制面）**尚未完成游戏内最终实机验收**（含实机帧耗时/FSR3 帧生成对照、`DepthSort` 开关与 `"maxQuota"`/`preempt` 实机对照）。
- 极端边界（关闭 `TerrainBlending`、玩家恰好站在世界 `(0, 0, 120.5)` 误差 `0.1` 内且先 `Unmap` 后改视口）、大规模动态混排压测、VR 环境及完整 Release 全量包尚未单独实机验收/打包。

---

## 6. U5 规划：单控制面 + 统一帧输入 IR + 双模拟后端与 `AdvanceParticles()` 退役设计（2026-12-11 修订）

### 6.1 核心拓扑定位（Resolved Input IR + BackendPlan + Dual Simulation Backends）

沙漏架构的真正“腰部（Waist）”是**统一的控制面状态机 + 唯一帧输入中间层（`ResolvedInstanceFrame`）+ 同构的粒子与侧车数据契约**，而非把所有重资产逻辑硬塞进单一 `EmitBatchedCS`（否则会引发 VGPR 静态水位污染、D3D11 资源 Hazard 与 FXC 编译膨胀）。退役 `AdvanceParticles()` 后，系统收敛为**三段式事务流（`BuildResolvedInputs → ExecutePlans → CommitExecutedPlans`）+ 双模拟后端 + 统一消费契约**：

1. **统一控制面与唯一帧输入 IR（`ResolvedInstanceFrame`）**：
   - 静态 `EmitterDefinition` 与动态 `InstanceRecord` 在帧初经由唯一函数 `ResolveInstanceFrame()` 冻结出标准化的 `ResolvedInstanceFrame`（含 `worldOrigin` / `prevWorldOrigin`、`resolvedDirection` / `resolvedGravity`、`inheritedVelocity`、统一粒子数单位的 `scheduledSpawns` / `uncappedRequests` / `nextClock`）。
   - `LocalLightAtlas3D`、GPU 批处理 `InstanceSimData`、Ribbon `EmitterData + b7`、`dedicatedSlots` 与 CPU Contact 全部只从 `ResolvedInstanceFrame` 投影字段，彻底消除“加一个发射器字段要改 5 个循环”的漏接线漂移。
2. **显式 `BackendPlan` 三段式事务与双模拟后端（Dual Simulation Backends）**：
   - 每个桶（`Billboard` / `Cross` / `Mesh` / `Ribbon` / `Dedicated` / `Contact`）封装为独立 `BackendPlan { bool ready; bool executed; ... }`：
     - **Prepare**：建表、上传 Buffer、校验 Shader/UAV/SRV，仅填 `plan.ready`，绝不修改任何运行态时钟或坐标；
     - **Execute**：严格 `if (!plan.ready) return;`，杜绝半边执行半边回退的裂脑双步进；
     - **Commit**：仅对 `plan.executed == true` 的实例统一回写 `nextClock`、`previousWorldPosition` 与清空 `pendingBursts`。
   - **GPU 4-Phase 后端**：异构 Phase 1（`EmitBatched*CS` 负责解析形状；`dedicatedSlots` 挂载独立特化发射 CS 负责 `PointCloud` / `MeshEmission`；`ribbonRuntime.emit` 负责 `ParticleChain` Ribbon，互不污染 VGPR 水位）→ 统一 Phase 2（`SimulateBatched*CS` + `LocalLightAtlas3D` GPU AABB 归约）→ Phase 3（`FinishRibbonChain`）。
   - **Tier-1 CPU Native Contact 后端**：动/静态统一走 `CpuNativePick`（共用 `ResolvedInstanceFrame`）→ `NativeContactPublishCS`（`ContactPublishSpan`）。在 `FinishNativeContactFrame` 顺手于 CPU 统计 `state.particles` 紧致包围球写入 `LocalAtlasSlotInput::fallbackCenterRadius`（零着色器改动与零 UAV 争用；若贴地扁平粒子群后续需要更紧的长方体盒，再升级为显式 `min/max` AABB）。
3. **统一消费契约与外部引擎契约 Fail-Loud**：
   - 两条后端产出的粒子池与侧车由同一套排序、光照代理、L4/L3b/T5 与渲染管线消费；模拟切片表（`ActiveSlabChunk`）与渲染回退切片表（`DrawDynamicUnsortedFallback`）严格分家。
   - **外部 ABI Fail-Loud**：`GPUParticlesNativeInputs::Inputs::Install()` 直接在 `DataLoaded` 主线程用 `REX::W32::GetCurrentThreadId()` 锚定主线程（不依赖易错位的 `RE::Main::threadID` 偏移），且当 `BeginUpdate()` 检测到 `OnGameThread() == false` 时必须输出 `logger::error` 告警而非静默吞掉事件与速度。

### 6.2 源码审计发现的 5 项前置实况与隐性缺陷

1. **`PrepareAndRunDynamicBatchedUpdate` 半事务缺陷**（[GPUParticlesControlPlane.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesControlPlane.h#L451-L510)）：前半段先推进 `emissionAccumulator` / `burstTimer`、清零 `pendingManualBursts` 并置位 `staticUpdatedByUnifiedBatch[ei] = 1u`，但 `IsUnifiedBatchedStaticEmitter` 未预检 batched CS 非空，且后续缓冲分配/上传失败时未回滚标志，导致同时吞账与跳过 `AdvanceParticles()`。
2. **`DrawDynamicUnsortedFallback` 渲染串台 Bug**（[GPUParticles.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.cpp#L10334-L10339)）：在 `!sortReady` 时，静态循环刚画完静态 Billboard，紧接着 `DrawDynamicUnsortedFallback` 又把混装了**静态 Billboard + 动态 Billboard + 动态 `Volume` + 动态 `ParticleChain` Ribbon** 的 `dynamicActiveSlabsBuffer` 整张喂给 `renderVSBatchedSlabs` 当 Billboard Quad 重画。
3. **未消费的 `dedicatedSlots` 钩子**（[GPUParticlesControlPlane.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesControlPlane.h#L789-L801)）：`BuildEmitPrefixTable` 已按桶将非解析形状（`PointCloud` / `MeshEmission`）分离进 `dedicatedSlots`，但调用方连续三次传入同一容器覆写后从未消费，导致当前动态 `PointCloud` / `MeshEmission` 不会发射粒子。
4. **`SurfaceContact` 契约漂移与重复 `BuildCrossSnapshot()`**（[GPUParticlesContactRuntime.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesContactRuntime.h#L413)、[L653](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesContactRuntime.h#L653)；[GPUParticlesControlPlane.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesControlPlane.h#L955) vs [GPUParticles.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.cpp#L8546)）：静态 Contact 仍用旧 `ComputeSpawnCount`（漏 `spawnRateArea`），动态 Contact 硬编码 `.inheritedVelocity = {}`，`NativeContactPublishCS` 未接入 `LocalLightAtlas3D` 紧致包围盒，且 `BuildCrossSnapshot()` 每帧重复执行。
5. **三项原生输入改造成本拆分**：`attachRotateDirection`（`dynamicSimDataScratch` 旋转 `direction` / `gravity`）与 `triggerEvent`（前置 `nativeInputs.BeginUpdate` 并并入 `manualBurst`）为纯 CPU 改动；`sourceVelocityScale` 直接复用 `InstanceSimData` 既有的 160 B `float4 nativeBirthVelocity` 槽位（`EmitCommon.hlsli` 已消费），零 HLSL/ABI 变更，同时惠及动态实例。

### 6.3 两拍收口路线

#### 第一拍：止血与 `1-54-0` ~ `1-54-2` 实机修复（✅ **已完成并于 2026-12-12 实机验收落档**）
1. **单点与 Fail-Loud 修复**（`1-54-2`）：`GPUParticlesNativeInputs::Inputs::Install()` 注册监听后通过 `SKSE::GetTaskInterface()->AddTask(...)` 锚定到 Skyrim `Main::Update` 主循环线程（并在 `PostPostLoad()` 预锚定），彻底解决 `kDataLoaded` 跑在 `InitTESThread` 后台线程与 `RE::Main::threadID` 偏移错位导致的 `actor_read_allowed=false`；拆出独立 `installed` 守卫；移除 `Capture()` 中 `OnGameThread()` 拦截以兼容工作线程派发事件，仅在 `LoadedSource()` / `InheritedVelocity()` 保留以保护 Havok 读取；`BeginUpdate()` 检测到线程不匹配时显式 `logger::error`。
2. **补齐动态原生输入**（`1-54-1`）：`EnsureUpdatedForFrame` 扫描动态实例补全 `nativeEvents`；动态分支接通 `TriggerEvent`；`Bindings/*.json` 与 `RuntimeKernel` 新增 `"rotateDirection"`，在 `ResolveDynamicHostPosition` 同步输出节点世界旋转矩阵并旋转 `direction` / `gravity`。
3. **修补 `1-54-0` 遗留漏洞**（`1-54-0` / `1-54-1`）：修复 `PrepareAndRunDynamicBatchedUpdate` 半事务提交与 `DrawDynamicUnsortedFallback` 串台；`assignLocalAtlasSlot` 改用当帧 `worldPos`；Billboard / Mesh Dispatch 严格受 `billboardBucketReady` / `meshBucketReady` 门控；动态 `ParticleChain` Ribbon Phase 1 同步传入旋转后的 `direction` / `gravity` 与 `b7` 继承速度。
   - **实机验收增量包**：`CommunityShaders\build\ALL\GPUParticles-1-54-2-NativeInputs-ThreadAnchor-Delta.zip`（`2` 文件，`5,979,162 B`，SHA-256 `8419EE15F10E6F6BB52110DA6A6595105459ED854ED12388FB3A73519A5B4B75`），用户实机验证 `SourceVelocityScale`、`TriggerEvent` 与 `"rotateDirection"` 均符合预期。

#### 第二拍：U5 Phase B–D（抽取 `ResolvedInstanceFrame` + `BackendPlan` 并退役 `AdvanceParticles()`）
1. **重构控制面骨架（`ResolvedInstanceFrame` + `BackendPlan`）** —— ✅ **已完成并于 2026-12-13 实机验收落档（`1-55-0`）**：
   - 抽取唯一 `ResolveInstanceFrame()`，将宿主位置/旋转、原生速度、事件/手动爆发粒子数与 `EmissionClockState` 全部冻结进 `ResolvedInstanceFrame`；
   - 将各桶的 `Prepare / Execute / Commit` 收敛为显式 `BackendPlan` 事务对象。
2. **Phase B（`Volume` 与静态 `ParticleChain` Ribbon 收口）** —— ✅ **已完成并于 2026-12-13 实机验收落档（`1-55-0`）**：
   - 在 `DrawDynamicUnsortedFallback` 已隔离的前提下放行静态 `RenderMode::Volume`；
   - 将静态 `ParticleChain` Ribbon 接入 `ribbonRuntime.emit` → `SimulateBatchedCS` → `FinishDynamicRibbonChain`，保留 `currentSource` / `previousSource`、`ribbonSourceRebound` 屏蔽与 `EmissionScheduleResult::uncappedRateCount` 对齐动静溢出口径。
   - **实机验收增量包**：`CommunityShaders\build\ALL\GPUParticles-1-55-0-U5-Beat2-ResolvedIR-PhaseB-Delta.zip`（`2` 文件，`5,988,109 B`，SHA-256 `25A3532E2F72F389F93779B35129A5FFD3BF6FF7143316E9562B51493ADAA376`），用户实机验证符合预期。
3. **Phase C（抽离 Tier-1 CPU Contact 独立同级后端）** —— ✅ **已完成并于 2026-12-13 实机验收落档（`1-56-0`）**：
   - 在 `EnsureUpdatedForFrame` 独立 `StepNativeContactBackend`（`PrepareNativeContactFrame` → 动/静态统一 `AdvanceEmissionSchedule` 与 `ResolvedInstanceFrame` / `TriggerEvent` / `SourceVelocityScale` → `FinishNativeContactFrame` → CPU 统计 `state.particles` 紧致包围球写入 `LocalAtlasSlotInput::fallbackCenterRadius`）。
   - **实机验收增量包**：`CommunityShaders\build\ALL\GPUParticles-1-56-0-U5-PhaseC-ContactBackend-Delta.zip`（`2` 文件，`5,990,152 B`，SHA-256 `C56EA8E807ADE9A38DCD275BE81A76C77936CD68DDA3A4193491A4367B9E9A61`），用户实机验证动/静态 `SurfaceContact` 碰撞反弹、动态 Contact 的 `SourceVelocityScale` / `rotateDirection` / `TriggerEvent` 一致性，以及 `LightCacheMode = LocalAtlas` 在 `Light Proxy Debug View` 下包围范围紧贴粒子群均通过。
4. **Phase D（激活 `dedicatedSlots` 并退役 `AdvanceParticles()`）** —— ✅ **已完成并于 2026-12-13 实机验收落档（`1-57-0`，U5 全面收口）**：
   - 将 `meshSceneCapture.FinalizeForEmit(...)` 挂为 Phase 1 前的按需 Compute 步骤（仅存在 `Scene` `MeshEmission` 时触发）；
   - 按桶收集并消费 `billboardDedicatedSlots` / `crossDedicatedSlots` / `meshDedicatedSlots`（复用现有 `emitCS` / `crossEmitCS` / `meshStates->EmitShader()` / `ribbonRuntime.emit` 并新增 `GPUParticlesMesh::States::BindDynamicEmitter`，保留 `EmitCS.hlsl` 作为特化发射内核；移除任何旧 `SimulateCS.hlsl` 前仍先核对 `tools\cs-check-shaders.bat` 与离线探针引用）；
   - 保留 `DIAGE` / `DIAGA` 诊断日志并彻底删除 `AdvanceParticles()`、`staticUpdatedByUnifiedBatch` 与 `IsUnifiedBatchedStaticEmitter`。
   - **实机验收增量包**：`CommunityShaders\build\ALL\GPUParticles-1-57-0-U5-PhaseD-RetireAdvanceParticles-Delta.zip`（`2` 文件，`5,996,411 B`，SHA-256 `08367FF0B7C2005D28CF03EA13047FCF8FA1CFCEF61632219C0038AB9DDD42AC`），用户实机验证符合预期，至此 **U5 两拍收口路线全部完成**。

### 6.4 后续拓展：通用第三方 Mod 事件监听（✅ 已完成并于 2026-12-14 实机验收落档 `1-63-0 ~ 1-63-2`）

- **背景与实现**：早期 `TriggerEvent` 仅支持编译期枚举（`None | SpellCast | HitDealt | HitReceived`），依赖 Skyrim 原生 `TESSpellCastEvent` / `TESHitEvent`。为响应其他 Mod 添加的自定义事件（例如 TK Dodge RE / DMCO / TUDM / MCO 等闪避与战斗动作 Mod 触发的 `dodge`），无需针对具体 Mod 写专属补丁，已于 `1-63-0` 接入引擎通用广播通道：
  1. **动画图事件通道（`RE::BSTEventSink<RE::BSAnimationGraphEvent>`）**：按 `event->tag` 字符串大小写无关 FNV-1a 哈希匹配（`TriggerEvent = Anim:<Tag>`，如 `Anim:TKDodgeStart`、`Anim:MCO_DodgeOpen`），支持玩家及动态/静态附着 NPC（`EnsureActorAnimEventSink` 按需挂载）；
  2. **SKSE 自定义事件通道（`SKSE::ModCallbackEvent`）**：按 `SendModEvent` 事件名匹配（`TriggerEvent = Mod:<EventName>`），同时支持全局广播（`sender == nullptr`）与针对特定发送方宿主过滤。
- **实机验收增量包**：`CommunityShaders\build\ALL\GPUParticles-1-63-0-GenericModEvents-Delta.zip`（`2` 文件，`5,997,000 B`，SHA-256 `043450335A04B6DC9E4580519AB65DF796C6E79019290D484410B56772852AE1`），用户实机确认 `Anim:WeaponSwing` 与 `SpellCast` 均符合预期。
- **实机事件调试面板与启动崩溃修复（`1-63-1 ~ 1-63-2`）**：
  - `1-63-1`：在 `Debug & Diagnostics` 折叠栏新增 `Event Monitor (Anim / Mod)` 实时事件捕获面板（`Capture Anim / Mod Events`、`Log to file`、`Clear`、`Filter`、`Copy`），方便作者直接查看第三方 Mod 实际派发的 `Anim:` / `Mod:` 事件名（增量包 `CommunityShaders\build\ALL\GPUParticles-1-63-1-EventMonitor-Delta.zip`，`2` 文件，`6,027,194 B`，SHA-256 `B927E6E8CC57D0FFA006388FD0253A593BA35840019E66B61FF06BD0FE6B576F`）。
  - `1-63-2`：修复主菜单加载前启动 CTD（`dmenu.dll` 派发 `"dmenu_updateSettings"` `SKSE::ModCallbackEvent` 时传入无效 `event->sender = 0x8` 导致解引用崩溃）：`ProcessEvent(const SKSE::ModCallbackEvent*, ...)` 移除对 `event->sender` 的解引用（统一传入 `fromPlayer = false`、`senderKey = 0u`）。增量包 `CommunityShaders\build\ALL\GPUParticles-1-63-2-ModEventCrashFix-Delta.zip`（`2` 文件，`6,027,155 B`，SHA-256 `9CCA452862B20ADB32B3EF8F029195A2E4A742D708D9DABF1894539091E069A1`），用户实机确认第三方 Mod 事件亦可正常触发。
