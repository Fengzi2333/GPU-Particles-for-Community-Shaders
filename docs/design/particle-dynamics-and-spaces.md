# 粒子动力学、运动学与坐标空间设计

> 📚 [文档中心](../README.md) > design/ > 本文件
>
> 建立在 [U5 统一控制面与双模拟后端](./unified-instance-pipeline.md#6-u5-规划单控制面--统一帧输入-ir--双模拟后端与-advanceparticles-退役设计2026-12-11-修订)（`1-57-0`）底座之上，解决早期扁平 `EmitterData` 将“世界环境场 / 发射器局部姿态 / 粒子个体动力学”揉在一起导致的语义耦合，并规划 `P0a → P0b → P1 → P2 → P3` 五阶段正交演进路线。

---

## 1. 问题背景与三层物理归属模型

早期 `GPUParticles` 无节点附着与旋转概念，所有参数直接平铺在 `EmitterData` 中。后续引入 `attachNode` 与 `rotateDirection` 时，将 `Direction` 与 `Gravity` 一并乘上了节点旋转矩阵，忽略了一个根本前提：**当前粒子池在世界空间（World Space）模拟**——`Direction` 只在出生瞬间消费，而 `Gravity` 每一帧都在 `SimulateBatched*CS` 中作用于该发射器的**所有存活粒子**，导致角色挥手/挥剑时半空中的旧粒子集体拐弯。

同时，明确**拒绝**在世界空间模拟中引入 `GravitySpace = Local`：
1. 在世界空间粒子池中，`ParticleData` 不存每粒子独立推力方向；旋转 `sim.gravity` 仍会让已发射粒子随手腕集体拐弯，无法表达“沿各自射出方向持续加速的魔法能量流”。
2. `GravitySpace` 写在发射器 `.ini`，而 `rotateDirection` 写在 `Bindings/*.json` 或面板附着配置，两者存在隐性耦合风险。

因此，后续所有物理、运动学与空间参数必须严格归入以下**三层归属模型**：

| 归属层 | 管什么 | 坐标系与变换规则 | 典型参数 |
|---|---|---|---|
| **1. 外界环境层（World / Field）** | 粒子所处的宏观物理环境 | **永远在世界空间**，绝不随发射器骨骼旋转 | `Gravity`、全局风场、场景碰撞、光照 |
| **2. 发射器层（Emitter / Nozzle）** | 造粒子的“喷嘴” | **随宿主节点刚体变换**（位置 + 旋转 + 运动学速度） | `[Shape]` 形状与姿态、`Direction`、发射速率与爆发 |
| **3. 粒子个体层（Particle State）** | 已发射的独立物理实体 | 出生后按 `SimulationSpace` 独立演化 | 位置、速度、寿命、`Drag`、沿自身速度轴推力 `AxialAccel` |

### 新增参数的两道安检尺子

每向 `.ini`、`Bindings/*.json` 或 `InstanceSimData` 新增能力前，必须先确认：
1. **属于哪一层坐标系？**（世界场 / 发射器局部 / 粒子个体）——世界场永远不吃节点旋转；沿粒子自身飞行轨迹加减速走 `particle.velocity` 标量动力学（`Drag` / `AxialAccel`）。
2. **在哪个生命周期阶段被消费？**（`Emit` 出生烘焙 / `Simulate` 逐帧积分 / `Render` 渲染查表）——绝不让发射器瞬时姿态污染逐帧积分的全局场。

---

## 2. 三条不动底线

1. **`ParticleData` 死守 64 B 不扩容**：维持单缓存行带宽，不为了新动力学特性撑大主粒子结构。
2. **`ResolvedInstanceFrame` 作为唯一真值源**：所有宿主位置、旋转、运动学速度与生命周期解算都在 `GPUParticlesControlPlane.h` 这一处完成（CPU Contact 同级后端同步对齐），下游只做投影。
3. **新增逐实例数据按更新频率分层挂接**：不再往旧 304 B `EmitterData` 壳子硬塞字段，改用 `InstanceSimData`（`StructuredBuffer`）与 `SlabMetaEntry::flags` 空闲位做扩展。

---

## 3. 五阶段正交演进路线（`P0a → P0b → P1 → P2 → P3`）

### P0a：解除 `Gravity` 旋转耦合（纯 CPU，零 HLSL 改动）

- **改动点**：
  1. [GPUParticlesControlPlane.h](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticlesControlPlane.h)（`resolveInstanceFrame`）：删除 `frame.resolvedGravity = rotate(def.gravity);`，`frame.resolvedGravity` 直接取 `def.gravity`（同步消除 `world.rotate` 全零退化矩阵把 `gravity` 乘成 `0` 的隐患）。
  2. [GPUParticles.cpp](file:///d:/Documents/SSEMod/NewMod/CommunityShaders/src/Features/GPUParticles.cpp)（`BuildEmitterData`）：删除 `data.gravity = rotate(a_definition.gravity);`。
  3. 同步修正 `GPUParticles.h` 中 `NodeAttachmentSpec::rotateDirection` / `EmitterDefinition::attachRotateDirection` 注释与 `GPUParticles.cpp` ImGui Tooltip 中的 `and Gravity` 描述。
- **双后端一致性**：静态 `AdvanceNativeContactEmitter` 读 `BuildEmitterData`、动态 `AdvanceDynamicContactInstances` 读 `dynamicSimDataScratch`（即 `resolveInstanceFrame`），动/静 CPU Contact 自动同步修正。

### P0b：粒子个体动力学与世界风场（`Drag` / `AxialAccel` / `Turbulence` + 可选 `WorldWind`）

- **`totalTime` 累积器与 `SimulateBatchedCBData`**：
  - 当前 `EnsureUpdatedForFrame()` 中 `updateTiming.deltaTimeAndTime = float2(simDt, 0.0f)` 硬编码 `0.0f`。需在 `GPUParticles` 上新增受 `!paused && simDt > 0.0f` 门控的 `double simTimeSeconds`（按噪波周期取模后再转 `float`，避免长时运行后尾数精度劣化）。
  - 将私有 16 B `SimulateBatchedCBData` 的 `uint32_t padding[2]` 直接改为 `uint32_t localAtlasActiveSlots; float totalTime;`（零扩容、类型安全），并在 **Billboard / Cross / Mesh 三处** `SimulateBatchedCBData` 构造点同步传入。
- **`InstanceSimData` 扩展与着色器实现**：
  - `[Forces]` 新增 `Drag`（指数阻尼 `vel *= exp(-drag * dt)`）、`AxialAccel`（`length(vel) > 1e-4` 时 `vel += normalize(vel) * axialAccel * dt`）、`TurbulenceStrength` / `TurbulenceFreq`（3D 解析梯度 Curl Noise，仅 `TurbulenceStrength > 0` 时进入，零采样/零显存），以及可选 `WindScale`（配合全局 `worldWind`）。
  - 扩展 `InstanceSimData` 尾部 `float4 forceParams`（并同步更新 `tools/gpuparticles-regression/` 中镜像该结构的 WARP 探针）。
- **双后端契约防漂移**：
  - `GPUParticlesContactRuntime.h` 的 CPU 步进同步支持 `Drag` 与 `AxialAccel`（各 3 行，保证碰撞粒子行为一致）；`Turbulence` 若首期仅在 GPU 侧实现，必须在配置加载期/文档中明确标出对 `SurfaceContact` 的边界。

### P1：`NodeDelta` 运动学速度源（纯 CPU，零 HLSL 改动）

- **配置契约**：`[Velocity] VelocitySource = Auto | Actor | NodeDelta`（默认 `Auto`：挂在具名骨骼节点 `ObjectRefNode` / `attachNode` 时优先走 `NodeDelta`，纯 `ObjectRefHandle` / `FollowPlayer` 走平滑 Havok `Actor` 速度）。
- **滤波与跳变保护**：
  - 每发射器/动态实例维护 `smoothedNodeVelocity`（一阶低通滤波 `1 - exp(-dt * 20)` + 速度上限钳位）。
  - **节点指针身份防跳变**：记录不解引用的 `const void* lastNodeIdentity`（解析到的 `NiAVObject*`）；只要指针变化（涵盖 1P/3P 切骨架、武器拔出/收鞘、NPC 3D 重建、切 Cell 等全部瞬移场景）或 `travelDistance > 512.0f` / `dt <= 1e-4f`，当帧差分速度直接清零。
  - **暂停恢复清零（不冻结）**：扩展 `SynchronizePausedSources()` 同时覆盖静态 `emitters` 与动态 `mutableInstances`，暂停期间/恢复瞬间重置 `smoothedNodeVelocity = 0` 并同步 `lastWorldPos`，避免暂停前挥砍残余速度在恢复首帧注入粒子。
- **双后端提交对齐**：
  - CPU Contact 发射器不经过 `commitExecutedPlan()`，必须在 `commitExecutedPlan()` 与 `AdvanceNativeContactEmitter::commitSchedule` / `AdvanceDynamicContactInstances` 两处同步提交 `smoothedNodeVelocity` 与 `lastNodeIdentity`。
  - 最终输出直接写入现有 `frame.inheritedVelocity` → `sim.nativeBirthVelocity`，零 HLSL 改动。

### P2：解耦 `[Shape]` 姿态与 `[Velocity] Direction`

- **向后兼容**：
  - `[Shape]` 新增可选 `Rotation = pitch, yaw, roll`（度）与 `InheritHostRotation = Auto | On | Off`；省略时沿用从 `Direction` 派生正交基的旧规则，老 `.ini` 一像素不变。
  - `[Velocity]` 新增可选 `VelocityMode = Direction | Radial | ShapeNormal`（打包进 `shapeParams` 高位，零带宽开销）。
- **避免半套管线语义分裂**：
  - 本阶段不顺带强拆 304 B `EmitterData`（留作后续独立清理）。
  - 由于 `PointCloud` / `MeshEmission`（File 模式）/ `ParticleChain` Ribbon 走 `dispatchDedicatedEmit`（消费 `EmitterData` 与 `meshTransform`），而 `SurfaceContact` 走 `GPUParticlesContact::BirthInput`，P2 落地时必须**同步透传到 `dispatchDedicatedEmit` 与 `BirthInput`**（或对不支持的形状在 `LoadEmitterIni` 显式 Fail-Loud 告警），绝不留静默失效。

### P3：正交引入 `SimulationSpace = World | Local`

- **首要前置改造（帧阶段时序对齐）**：
  - 当前 `UpdateSlabMetaTable()` 仅在 Late `Draw()` 的 `UploadEmitterRenderData()` 末尾调用，导致 Early 阶段（`SimulateBatchedCS` `LocalAtlas` 归约、`InjectClusteredLights`、`L4`、`Opaque Mesh`、`MeshSunShadow`）看不到当帧页表。
  - 必须将 `UpdateSlabMetaTable()` 与新增的 `InstancePoseBuffer`（64 B/实例：含 `curPos/curRot` 与供 T2 运动矢量使用的 `prevPos/prevRot`）的构建与上传整体前移至 `EnsureUpdatedForFrame()`（Phase 1/2 之前）。
- **核心设计**：
  - 复用 `GPUParticlesBatch::SlabMetaEntry::flags` 空闲 `bit 3`（`kSlabMetaFlagLocalSpace = 1u << 3`）。
  - `Local` 实例在局部空间 `(0,0,0)` 发射并积分（若需世界重力，CPU 侧将 `def.gravity` 乘 `inverse(hostRotate)` 传给 `sim.gravity`）。
  - **`LocalLightAtlas3D` 归约防塌缩**：`SimulateBatchedCS` 已有 `chunk.instanceSlot`，直接读取 `InstancePoses[chunk.instanceSlot]` 将局部粒子位置升维至世界空间再做 AABB 归约，无需绕道 `SlabMetaTable`。
  - **消费端统一升维**：为 `SortBuildCS`、`RenderVS`、`CrossRenderVS`、`MeshRenderVS`、`LightInjectCS`、`L4` 等消费者统一规划 2 个新 SRV 槽（同步补齐 `GPUParticlesStateBackup.h`）与 `GPUParticles_ToWorldPos` helper，并同步变换 `CrossBillboard` / `Mesh` / `VelocityAligned` 的速度与姿态四元数。
  - **Fail-Loud 边界**：`CpuNativePick`（世界碰撞）、`ParticleChain` Ribbon（世界轨迹）与初期 `Volume` 在加载期检测到 `SimulationSpace = Local` 时显式告警并回退 `World`。

---

## 4. 阶段总览与状态

| 阶段 | 核心内容 | 改动范围 | 显存增量 | 当前状态 |
|---|---|---|---|---|
| **P0a** | 砍掉 `Gravity` 旋转耦合，对齐 Tooltip/注释 | 仅 CPU（`ControlPlane` / `GPUParticles.cpp/.h`） | 0 B | 📋 待实施 |
| **P0b** | `simTimeSeconds` + `Drag` / `AxialAccel` / `Turbulence`（+ Contact 同步 `Drag`/`AxialAccel`） | `InstanceSimData` + `SimulateBatched*CS` + `ContactRuntime` + WARP 探针 | ~8 KB | 📋 待实施 |
| **P1** | `NodeDelta` 运动学速度源（指针身份重置 + 暂停清零 + 双后端提交） | 仅 CPU（`ControlPlane` / `ContactRuntime` / `SynchronizePausedSources`） | 0 B | 📋 待实施 |
| **P2** | `[Shape] Rotation` + `VelocityMode`（同步透传或 Fail-Loud） | `InstanceSimData` + `EmitCommon.hlsli` + `dispatchDedicatedEmit` / `BirthInput` | ~4 KB | 📋 待实施 |
| **P3** | `SimulationSpace = World \| Local`（前置 `SlabMetaTable` 上传 + `InstancePoseBuffer` + 全消费者升维） | 帧更新前移 + `GPUParticlesStateBackup` + 模拟/排序/渲染/光照着色器 | ~16–32 KB | 📋 待实施 |
