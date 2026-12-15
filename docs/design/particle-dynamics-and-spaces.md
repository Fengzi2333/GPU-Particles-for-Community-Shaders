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
- **双后端契约防漂移（`1-58-1` 消除 `[Collision]` 与 `Turbulence` 互斥）**：
  - `SimulateBatchedCS.hlsl` 与 `GPUParticlesContactCore.h` 统一升级为**解析导数五次（$C^1$）3D Value Noise Curl Noise**，配合**整数晶格 PCG Hash**（`int3 cell = (int3)floor(p)`）：
    - 单粒子从 6 点有限差分 144 次浮点哈希降至 `3 × 8 = 24` 次整数哈希（-83% 计算量），消除大世界坐标浮点尾数条纹与负坐标 `frac` 差异，使 CPU / GPU 逐 bit 可比；
    - 采用五次平滑曲线 $u(f)=f^3(f(6f-15)+10)$、导数 $u'(f)=30f^2(f-1)^2$，梯度乘以值域缩放系数 `2.0`，且在噪波空间 $q = p \cdot \text{freq} + (0,0,0.5t)$ 直接求旋度，保证 `TurbulenceStrength` 与 `TurbulenceFreq` 正交。
  - **统一力场积分顺序**：GPU 与 CPU Contact 统一先汇总外力再施加阻尼：`gravity → axialAccel → turbulence → exp(-drag * dt) → pos += vel * dt`，避免高阻尼或累积 `dt` 下湍流单帧过冲。
  - **POD 打包与零跨线程读**：`GPUParticlesContactCore.h::Step()` 将力场参数收拢为 `struct Forces`，`Work::Begin(..., totalTime)` 在提交时快照 `simTimeSeconds`；同步删掉 `LoadEmitterIni` 中的 `TurbulenceStrength is GPU-simulation-only` 警告，并在 `tools/gpuparticles-regression/` 补 CPU vs GPU 解析 Curl Noise 对齐断言。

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

### 3.6 中期专题备忘：分层碰撞与显式 opt-in GPU `Depth` 碰撞

遵循 [`AGENTS.md §4.1`](../../AGENTS.md#L114)（不把屏幕深度反推当默认方案），`[Collision] Backend` 默认保持 `NativePick`（高精度 Havok 射线碰撞），并保留如下显式 opt-in GPU 海量碰撞专题约束（不与当前 P0 混做）：

- **显式分层入口**：`[Collision] Backend = NativePick | Depth`（默认 `NativePick`），并可将 `CollisionOverflowPolicy::DowngradeToGpu` 升级为在 Tier-1 1024 槽满载时无缝降级至 GPU `Depth` 碰撞，而非退回无碰撞粒子。
- **按需半分辨率预线性化 CS**：避免在 `SimulateBatchedCS` 内直接 `CopyResource`（Terrain Blending 开启时 `t17` 为 `R16_UNORM`，关闭时为 `R24G8_TYPELESS` 且与 `mainDSV` 绑定冲突）；改为在 `Draw()` 末尾已解绑 `mainDSV` 且**本帧存在至少 1 个 `Depth` 碰撞或溢出降级实例时**，按当前 DRS 视口派发半分辨率 CS 线性化写入私有 `R16_FLOAT` / `R32_FLOAT` `prevLinearDepth`（无需求时零开销）。
- **命中分支 5-tap 边保持法线重建**：仅在判定穿透命中的 `<1%` 粒子分支内，对左右、上下各采一点取最小深度差一侧重建世界法线，避免 3-tap 前向差分在前景柱子/角色剪影边缘朝玩家脸上乱弹。
- **配额隔离与历史失效闸门**：配置 `Backend = Depth` 的发射器在 `LoadEmitters()` 中绝不分配 `nativeContactSlots` 或标为 `CpuNativePick`；投影使用相机相对坐标 `(pos - prevCameraPosAdjust)` 乘 `prevViewProj`，并在切场景、1P/3P 切视角、暂停恢复、相机瞬移 Cut 与分辨率变化时置 `prevDepthValid = false`（首帧跳过深度碰撞）。

---

## 4. 阶段总览与状态

| 阶段 | 核心内容 | 改动范围 | 显存增量 | 当前状态 |
|---|---|---|---|---|
| **P0a** | 砍掉 `Gravity` 旋转耦合，对齐 Tooltip/注释 | 仅 CPU（`ControlPlane` / `GPUParticles.cpp/.h`） | 0 B | ✅ 已完成并于 2026-12-13 实机验收落档（`1-58-0`） |
| **P0b** | `simTimeSeconds` + `Drag` / `AxialAccel` / 解析五次 Curl Noise `Turbulence`（GPU & CPU Contact 100% 对等） | `InstanceSimData` + `SimulateBatched*CS` + `ContactCore/Pipeline/Runtime` + WARP 探针 | ~8 KB | ✅ 已完成并于 2026-12-13 实机验收落档（`1-58-0` ~ `1-58-1`） |
| **P1** | `NodeDelta` 运动学速度源（指针身份重置 + 暂停清零 + 双后端提交） | 仅 CPU（`ControlPlane` / `ContactRuntime` / `SynchronizePausedSources`） | 0 B | ✅ 已完成并于 2026-12-13 实机验收落档（`1-59-0`） |
| **P2** | `[Shape] Rotation` + `VelocityMode`（同步透传或 Fail-Loud） | `InstanceSimData` + `EmitCommon.hlsli` + `dispatchDedicatedEmit` / `BirthInput` | ~4 KB | ✅ 已完成并于 2026-12-13 实机验收落档（`1-60-0`） |
| **P3** | `SimulationSpace = World \| Local`（前置 `SlabMetaTable` 上传 + `InstancePoseBuffer` + 全消费者升维） | 帧更新前移 + `GPUParticlesStateBackup` + 模拟/排序/渲染/光照着色器 | ~16–32 KB | ✅ 已完成并于 2026-12-14 实机验收落档（`1-61-0`） |
| **分层碰撞** | 显式 opt-in GPU `Depth` 碰撞（半分辨率 `prevLinearDepth` + 5-tap 法线 + `DowngradeToGpu`） | `SimulateBatched*CS` + `Draw()` 末尾拷贝 + `LoadEmitters` 隔离 | ~1–2 MB（按需） | ✅ 已完成并于 2026-12-14 实机验收落档（`1-62-0`） |
| **P4a** | 统一 `poseDiscontinuous` 门控（`EvaluateHostMotion` + 加载屏/重置/人工切源 + 静态 Contact & `InstancePoseBuffer` 对齐） | 仅 CPU（`GPUParticles.h/.cpp` / `ControlPlane` / `ContactRuntime`） | 0 B | ✅ 已完成并于 2026-12-15 实机验收落档（`1-66-0`） |
| **P4b** | `t_j` 分层子帧抖动（独立派生种子，豁免 Ribbon）+ `Cylinder/Cone` `RadialCenter`（复用 2-bit 枚举值 `3`） | `EmitBatchedCS` / `EmitCS` / `EmitCommon.hlsli` / `ContactCore` / INI | 0 B | ✅ 已完成并于 2026-12-15 实机验收落档（`1-67-0`） |
| **P4c** | 爆发点扩散模式（爆发优先分段 `[0, burstSpawnCount)` + 无标志位零值安全编码 + `b6` 独立 CB / `UpdateBindings<8,6,5>` + 清理旧调度死代码） | `GPUParticlesBatching.h` / `ControlPlane` / `UpdateBindings` / `EmitBatchedCS` / `EmitCS` / `ContactCore` | ~2 KB | ✅ 已完成并于 2026-12-15 实机验收落档（`1-68-0`） |
| **P4d** | `[Forces] WindScale` + 帧级全局 `worldWind`（`Drag` 为唯一耦合率 + 目标风速指数阻尼 + `Local` 逆旋转 + 双后端对等 + 探针结构统一） | `GPUParticlesBatching.h` / `SimulateBatchedCS` / `ContactCore/Runtime` / 6 个 WARP 探针 | ~4 KB | ✅ 已完成并于 2026-12-15 实机验收落档（`1-69-0`） |

- **P0a + P0b 实机验收落档（2026-12-13）**：
  - `1-58-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-58-0-P0-Dynamics-Delta.zip`（`4` 文件，`5,985,992 B`，SHA-256 `A7F12AEBED2F7AAC88B63B78511B90C4F33390F5180C35FB4E4EF97C5A98740A`）；
  - `1-58-1` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-58-1-P0b-CurlParity-Fixes-Delta.zip`（`3` 文件，`6,010,045 B`，SHA-256 `B29397BCDF24518874706665FCBE6AA70C44BD733422CB1B8E9683ACE7A97DF`），合入整数晶格 PCG Hash 解析五次 Curl Noise（CPU/GPU 对等）、负 `AxialAccel` 钳零刹停、`[Forces]` `isfinite` 校验、`simDt` `0.1f` 尖峰上限、`ApplyShaderCacheClear` 6 个 Batched 着色器补清及动态 Contact `TriggerEvent` 飞行期暂存；四套 WARP 探针与用户实机验证均符合预期。
- **P1 实机验收落档（2026-12-13）**：
  - `1-59-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-59-0-P1-NodeDeltaVelocity-Delta.zip`（`2` 文件，`6,009,491 B`，SHA-256 `2C5A2DCBA11FE6DC58032AAB6FB1078FC869DCF88EA7907C50865734303AC5B7`）；三套 WARP 探针与用户实机验证均符合预期。
- **P2 实机验收落档（2026-12-13）**：
  - `1-60-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-60-0-P2-ShapeRotation-VelocityMode-Delta.zip`（`6` 文件，`6,026,096 B`，SHA-256 `B170A0E6484FB9CD9D494CFB7AEF5519E7F05802C6851527CC790A92C7DDCE6C`）；四套 WARP 探针通过，用户实机确认竖直圆柱 `VelocityMode = ShapeNormal` 与独立旋转长方体（`Rotation = 0, 45, 0` + `Direction = 0, 0, 1`）均符合预期（`Cylinder`/`Cone` 下 `VelocityMode = Radial` 沿发射器锚点 `(0,0,0)` 辐射，底面粒子水平外射，暂维持锚点语义，后续如有需要再单列几何中心选项）。
- **P3 实机验收落档（2026-12-14）**：
  - `1-61-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-61-0-P3-LocalSimulationSpace-Delta.zip`（`13` 文件，`6,050,749 B`，SHA-256 `E01D0635BA9354F8F0071BFF827737830528D8012D3476193D5D47CE345FF03F`）；四套 WARP 探针（含 `LocalSimulationSpace` 世界空间 AABB 归约与排序分桶断言）通过，用户实机确认 `SimulationSpace = Local` 下存活粒子刚体跟随右手平移旋转且世界重力保持竖直向下、`[Collision]`/`Ribbon`/`Volume` 显式告警回退 `World` 且不崩溃、以及 `EmitLight`/`LocalAtlas` 点光与代理区实时跟随均符合预期。
- **分层碰撞与显式 opt-in GPU `Depth` 碰撞实机验收落档（2026-12-14）**：
  - `1-62-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-62-0-TieredDepthCollision-Delta.zip`（`5` 文件，`6,003,800 B`，SHA-256 `5CEC07DDBD54E13255A5719AA12F1D0326309EC375E86C450251F1ECC72F0518`）；四套 WARP 探针（含 `DepthCollisionPrepareCS` 半分辨率线性化、`Bounce` 5-tap 法线、`Kill` 死亡回收与 `Thickness` 穿透防误弹断言）通过，用户实机验证符合预期。
- **P4a 实机验收落档（2026-12-15）**：
  - `1-66-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-66-0-P4a-PoseDiscontinuity-Delta.zip`（`3` 文件，`6,031,070 B`，SHA-256 `853757572880D66023F81C441A29EF55385958A216E56D99FF768C27EFF6F573`，随包测试预设 `p4a_discontinuity_test.ini`）；离线回归 `RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_DYNAMIC_CONTACT_WARP_PROBE=PASS`。用户实机验证用例 1–4（静止/跑动基准、`Follow Player` 切换、`Override Emission Source` 预设 `< 512` 热切、`coc`/读条切场景）均符合预期；用例 5（1P/3P 骨骼差异，`NPC R Hand [RHnd]` 仅存在于 3P 骨架）暂不处理。
- **P4b 实机验收落档（2026-12-15）**：
  - `1-67-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-67-0-P4b-SubFrameJitter-RadialCenter-Delta.zip`（`6` 文件，`6,050,872 B`，SHA-256 `E4423C3F2F2401EE4FC3E7C6BA31AAFBAEB8FF2EDF461C4194A349F60335D712`，随包测试预设 `p4b_radial_center_test.ini`）；离线回归 `RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_DYNAMIC_CONTACT_WARP_PROBE=PASS`、`BATCHED_FASTPATH_WARP_PROBE=PASS`，用户实机验收通过。
- **P4c 实机验收落档（2026-12-15）**：
  - `1-68-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-68-0-P4c-BurstPointSpread-Delta.zip`（`6` 文件，`6,040,012 B`，SHA-256 `0907634F62821D610FBB723DAFB3B733B162B72CC3D4B8C1067E25C3DC27C7CB`，随包测试预设 `p4c_burst_point_test.ini`）；离线回归 `RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_DYNAMIC_CONTACT_WARP_PROBE=PASS`、`BATCHED_FASTPATH_WARP_PROBE=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`，用户实机验收符合预期。
- **P4d 实机验收落档（2026-12-15）**：
  - `1-69-0` 增量包：`CommunityShaders\build\ALL\GPUParticles-1-69-0-P4d-WorldWind-Delta.zip`（`5` 文件，`6,044,632 B`，SHA-256 `EF407CB96FBF2F9B4D354AD4CE42FEA9C5C5DD9EE815B0A6AE82C15A04410924`，随包测试预设 `p4d_world_wind_test.ini`）；6 项离线回归（`RUNTIME_KERNEL_UNIT_TESTS=PASS`、`UNIFIED_DYNAMIC_CONTACT_WARP_PROBE=PASS`、`BATCHED_FASTPATH_WARP_PROBE=PASS`、`UNIFIED_INSTANCE_U3A_WARP_PROBE=PASS`、`UNIFIED_OPAQUE_MESH_MOTION_WARP_PROBE=PASS`、`PROXY_WARP_CHECKS=23 PROXY_WARP_FAILED=0 DEBUG_WARNINGS_ERRORS=0`）全部通过。用户实机验证室外天气风向/风速响应、室内归零、以及 `SimulationSpace = Local` 世界风向逆旋转（已存活局部粒子随宿主刚体转向后以 $e^{-k \Delta t}$ 收敛回真实世界风向；`Drag = 0` 且 `WindScale > 0` 时告警回退 $k = 1.0$）均符合预期。

---

## 5. 后续演进规格：控制面连续性、发射细节与全局风场（P4 规划，2026-12-15 审阅定稿）

针对剩余 5 项动力学与发射细节待办，经代码侧审阅拆分为 **1 项高危控制面裂缝 + 2 项纯补丁 + 2 项中度结构性改造**，按 **`P4a → P4b → P4c → P4d`** 顺序分步落地，既守住“唯一真值源”和“GPU/CPU 双后端对等”两条底线，又避免把局部小改拖成大重构。

### 5.1 P4a：统一 `poseDiscontinuous` 门控（纯 CPU）

- **问题根因**：当前空间不连续性判定（`a_nodeIdentity != a_prevNodeIdentity`、`dist > 512.0f`）被私有化在 `GPUParticles.h` 的 `ComputeFilteredNodeDeltaVelocity()` 内；`SpawnRateDistance` 的 `travelDistance`、`InstancePoseBuffer` 的 `prevPos / prevRot`、以及静态 CPU NativeContact 均未消费同一门控信号，导致瞬移/切骨架/近原点切 Cell 时出现距离爆量或运动矢量拖影。
- **共用纯函数**：在 `GPUParticles.h` 抽离并替换 `ComputeFilteredNodeDeltaVelocity()`：
  ```cpp
  struct HostMotionResult
  {
  	bool discontinuous = false;
  	float3 effectivePrevPos{};
  	float travelDistance = 0.0f;
  	float3 nextSmoothedNodeVelocity{};
  };

  static HostMotionResult EvaluateHostMotion(
  	const float3& a_worldPos,
  	const float3& a_prevPos,
  	bool a_hadPrevPos,
  	float a_dt,
  	const void* a_nodeIdentity,
  	const void* a_prevNodeIdentity,
  	const float3& a_prevSmoothed,
  	bool a_forceDiscontinuous = false) noexcept;
  ```
  - **触发条件**：`a_forceDiscontinuous || !a_hadPrevPos || a_nodeIdentity != a_prevNodeIdentity || !std::isfinite(dist) || dist > 512.0f`。
  - **统一产出**：触发后强置 `effectivePrevPos = a_worldPos`、`travelDistance = 0.0f`、`nextSmoothedNodeVelocity = float3(0, 0, 0)`；即便极小 `a_dt` 不触发 `discontinuous`，内部计算 `delta / a_dt` 时仍须保留 `a_dt <= 1e-4f` 返回零速度的除零保护。
- **必须同步补齐的 5 处接缝**：
  1. **加载屏与场景重置**：在 `GPUParticles.cpp` 的 `EnsureUpdatedForFrame()` 菜单/加载屏/无相机早退分支，以及 `OnSceneReset()` / `OnMainMenuOpened()` 中补 `sourcesWerePaused = true`（重置回调同时置所有静态发射器 `emitterInitialized = false`），封死近原点室内 Cell 互切漏洞且绝不缓存 `TESObjectCELL*` 裸指针。
  2. **人工源切换**：面板切换 `FollowPlayer`、`sourceOverride`（含 `= Camera` / `= Player` / `= Particle` 三个预设按钮在已开启状态下互相热切时也无条件重置，不能只靠 `hadSourceOverride != sourceOverride`）及 `ApplyAttachments()` 中置对应静态发射器 `emitterInitialized = false`；若命中的是静态 Contact 发射器，须同步调一次 `InvalidateNativeContact(false)`（只取消在途 `pending` 与旧 `ready/building`，不清空存活 `state.particles`），防止 `commitSchedule(readyEntry->schedule)` 把切换前旧坐标倒灌回 `previousWorldPosition`。
  3. **控制面前置收口（`GPUParticlesControlPlane.h`）**：将 `travelDistance` 计算从调用 `resolveInstanceFrame` 之前收进前置步骤并消费 `EvaluateHostMotion()`；静态 `ParticleChain` Ribbon 若 `def.ribbonSourceRebound` 为真则置 `a_forceDiscontinuous = true`，其余沿用 `ribbonData->previousSource` 语义。
  4. **运动矢量姿态表**：写入 `instancePoseScratch[id]` 时，`const bool prevValid = frame.hadPrevPos && !a_paused && !frame.poseDiscontinuous;`——同步将 `prevPos` 钳位为 `effectivePrevPos`、`prevPos[3]` 置 `prevValid ? 1.0f : 0.0f`、`prevRot` 在 `!prevValid` 时钳位为 `curHostRot`，防止 `InstancePose.hlsli` 产生整屏拖影。
  5. **静态 CPU Contact（`GPUParticlesContactRuntime.h`）**：`AdvanceNativeContactEmitter()` 共用 `EvaluateHostMotion()`，将产出的 `travelDistance` 喂给 `AdvanceEmissionSchedule()`，并显式将 `birth.previousOrigin` 覆写为 `ToContact(motion.effectivePrevPos)`（不直接沿用 `emitter.prevPosition`）。

### 5.2 P4b：`t_j` 分层子帧抖动 + `Cylinder / Cone` `RadialCenter`

- **`t_j` 分层子帧抖动**：
  - 使用独立派生种子 `uint jitterSeed = seed ^ 0xA511E9B3u;`（GPU `GPUParticles_Rand()` 与 CPU `GPUParticlesContactCore.h::detail::Rand()` 均为逐 bit 对等的 PCG RXS-M-XS，不消费主 `seed`，避免污染下游形状/速度/侧车随机流）：
    ```hlsl
    uint jitterSeed = seed ^ 0xA511E9B3u;
    float t = (float(spawnIndex) + GPUParticles_Rand(jitterSeed)) / max(float(spawnCount), 1.0f);
    ```
  - **三端同步**：`EmitBatchedCS.hlsl`、`EmitCS.hlsl`（将 `t` 计算移至 `seed` 生成之后，并用 `#ifdef GPUPARTICLES_RIBBON_CHAIN` 显式豁免 `ParticleChain` Ribbon，防止丝带相邻节点塌缩导致 UV 挤压与法线跳变）、`GPUParticlesContactCore.h::Birth()`。
- **`Cylinder / Cone` 几何中心径向（`RadialCenter`）**：
  - `GPUParticles.h`：`VelocityLaunchMode` 新增 `RadialCenter = 3`（刚好用满 `shapeParams.y` 高位 2-bit 掩码 `3u`，零布局变动）。
  - `GPUParticles.cpp`：`LoadEmitterIni()` 解析 `[Velocity] VelocityMode = RadialCenter`；`PointCloud` / `Ribbon` 沿用既有告警，并顺手将 `ShapeType::Mesh` 补入同一条 `VelocityMode` 不支持告警（`Mesh` 走 `EmitCS.hlsl` 且只认 `meshUseSurfaceNormal`）。
  - **统一中心定义**：核实 `EmitCommon.hlsli` 与 `GPUParticlesContactCore.h` 两端，`Cone` 顶点在局部 `z = 0`、底面在 `z = +height`，`Cylinder` 底面在 `z = 0`、顶面在 `z = +height`。统一取局部包围盒中点 `(0, 0, 0.5 * height)` 变换至世界中心 `worldCenter`；当 `velocityMode == 3u` 时取 `normalize(worldOffset - worldCenter)`（长度平方 `<= 1e-12` 时回退 `direction`），`Sphere` / `Box` 退化为 `Radial`。`EmitBatchedCS.hlsl`、`EmitCommon.hlsli`、`GPUParticlesContactCore.h::Birth()` 同步实现。

### 5.3 P4c：爆发点扩散模式（轻量双段方案）

- **调度统一与死代码清理**：删除 `GPUParticles.cpp` 中已零调用者的 `ComputeSpawnCount()` 与 `UpdateBurst()`，仅保留 `AdvanceEmissionSchedule()` 作为唯一调度真值。
- **截断优先级与爆发时刻**：
  - 锁定**爆发优先于连续速率**占满配额：
    ```cpp
    const uint32_t effectiveBurst = static_cast<uint32_t>(std::min<uint64_t>(
        static_cast<uint64_t>(result.autoBurst) + result.manualBurst, a_logicalQuota));
    const uint32_t effectiveRate = std::min(result.rateCount, a_logicalQuota - effectiveBurst);
    result.rateCount = effectiveRate;
    result.burstSpawnCount = effectiveBurst;
    result.totalSpawnCount = effectiveRate + effectiveBurst;
    ```
  - `tAuto` 在 `a_clock.burstTimer -= a_deltaTime` 变为 `<= 0.0f` **之后**、`a_clock.burstTimer += a_definition.burstInterval` **之前**计算 `std::clamp(1.0f + a_clock.burstTimer / a_deltaTime, 0.0f, 1.0f)`；同帧同时触发 `autoBurst` 与 `manualBurst` 时显式约定 `burstTime` 优先级（如存在 `manualBurst` 时取 `1.0f`，否则取 `tAuto`）。
  - `[Burst] SpreadMode = Path | Point`（默认 `Path` 保持老 `.ini` 零变化；`Ribbon` 配置 `Point` 时 `logger::warn` 回退 `Path`）。
- **零值安全编码与爆发优先分段（三端传输）**：
  - **分段顺序统一为“爆发在前、速率在后”**：点爆发占 `[0, burstSpawnCount)`，连续流占 `[burstSpawnCount, totalSpawnCount)`。这样无论 CPU Contact 顺序填槽还是 GPU 首波 warp 抢 freelist，在池近满时都能真正守住爆发优先语义；且可彻底砍掉 `usePointBurst` 标志位——`SpreadMode == Path` 时只需写 `burstSpawnCount = 0`，全零初始化天然安全退化为 `Path`，消除非法标志位组合。速率粒子（`spawnIndex >= burstSpawnCount`）计算局部索引 `spawnIndex - burstSpawnCount`，**分母必须用 `spawnCount - burstSpawnCount`**（不可用总 `spawnCount` 压缩拖尾）；爆发粒子（`spawnIndex < burstSpawnCount`）固定取 `t = burstTime` 且不做 `t` 抖动。
  - **`EmitBatchedCS`**：`EmitPrefixEntry` 从 16 B 扩至 32 B（`uint32_t burstSpawnCount; float burstTime; uint32_t pad[2];`）。由于 `BatchFrameBuilder::BuildEmitPrefixTable()` 目前只接收 `std::vector<InstanceSimData>`，须传入并行 `span` 或在构表后按 `globalIdToFrameIndex[entry.instanceSlot]` 回填 `burstSpawnCount / burstTime`。
  - **`EmitCS.hlsl`（`PointCloud` / `Mesh`）**：遵守底线 3，不扩 304 B `EmitterData`；利用空闲的 `b6` 槽位挂载 16 B `EmitSubFrameCB { uint burstSpawnCount; float burstTime; uint2 pad; }`（未绑定时读全零自动退化 `Path`，`dispatchDedicatedEmit` 收尾时须与 `b7` 一并解绑为 `nullptr`）。`GPUParticlesUpdateBindings.h` 当前仅用 `SavedComputeBindings<4, 6, 5>` 备份 `b0..b3`（`b7` 手动单存），启用 `b6` 时须扩为 `<8, 6, 5>`（顺手吸收 `b7` 手动备份），并确认 `Ribbon.hlsli` 只占 `b3` 未占 `b6`。
  - **`GPUParticlesContactCore.h::Birth()`**：同步传入 `burstSpawnCount` 与 `burstTime`，复用完全相同的分段公式。

### 5.4 P4d：`[Forces] WindScale` + 全局 `worldWind`

- **物理模型（目标风速指数阻尼）**：
  $$\mathbf{v}_{\text{target}} = \mathbf{v}_{\text{wind,local}} \cdot \text{windScale}, \qquad \mathbf{v}' = \mathbf{v}_{\text{target}} + (\mathbf{v} - \mathbf{v}_{\text{target}}) \cdot e^{-k \cdot \Delta t}$$
  - `[Forces]` 仅新增 `WindScale`（默认 `0.0`，finite `>= 0`），**保留 `Drag` 作为唯一空气耦合率 $k$**（不引入与 `Drag` 数学等价且易引发静默覆盖冲突的 `WindDrag`）。
  - **有效空气耦合率 $k$ 解析（`LoadEmitterIni` 一次定死）**：
    - `WindScale == 0`：`k = Drag`（老 `.ini` 逐 bit 不变）；
    - `WindScale > 0 && Drag > 0`：`k = Drag`；
    - `WindScale > 0 && Drag == 0`：**Fail-Loud `logger::warn` 提示缺少 `Drag` 空气耦合率并回退 `k = 1.0f`**（同时在日志与文档中明确：空气耦合阻尼在室内/无风时同样对粒子初速度生效）。
  - **积分顺序不变**：`gravity → axialAccel → turbulence → wind+drag → pos += vel * dt`。
- **帧级风场快照（`EnsureUpdatedForFrame()` 每帧采样一次）**：
  - `paused || Util::IsInterior() || !globals::game::sky || sky->mode.get() != RE::Sky::Mode::kFull` 时 `frameWorldWind = (0, 0, 0)`。
  - 优先直接读取引擎维护的实时插值风场 `RE::Sky::windSpeed` 与 `RE::Sky::windAngle`（含 `windDirectionRange` 阵风摆动与 `overrideWeather`，做好 `isfinite` 校验，必要时回退 `TESWeather` 2D 矢量线性插值）。动工前须对照 `CSEditor.cpp` 中 `WIND_DIRECTION_OFFSET` 与 `player->GetAngleZ()` 的顺风同向口径，将归一化区间、`sin/cos` 分量符号及固定天际风速基准常数一次写死，并暴露至调试面板。
- **缓冲扩容、双后端对齐与探针收敛**：
  - `SimulateBatchedCBData` 从 16 B 扩至 32 B（追加 `float4 worldWind`），迁入 `GPUParticlesBatching.h`，并将 `tools/gpuparticles-regression/` 中 6 个手抄 16 B 结构的 WARP 探针统一改为 `#include "GPUParticlesBatching.h"`。
  - `InstanceSimData` 从 208 B 扩至 224 B（追加 `float forceParams2[4]`：`x = windScale, y = effectiveAirDrag, z/w = reserved`），并将 `particle_light_proxy_warp_probe.cpp` 的手抄 `InstanceSimDataGpu` 改为复用 `GPUParticlesBatching.h`。
  - `SimulateBatchedCS.hlsl` 复用已绑定的 `GPUParticles_InstancePoses : register(t4)`：在风场分支中若当前实例为 `Local` 空间，加载一次 `pose`（与后方 `LocalAtlas` 归约复用同一局部变量），用 `curRot` 共轭 `float4(-pose.curRot.xyz, pose.curRot.w)` 逆旋转 `worldWind.xyz`。
  - `GPUParticlesContact::Forces` 与 `Step()` 同步接入 `worldWind`、`windScale` 与 `airDrag`，并在 `Step()` 入口的 `isfinite` 校验中纳入这三项新增字段（CPU Contact 已在加载期禁止 `Local` 空间，无需逆旋转），保持双后端 100% 对等。
