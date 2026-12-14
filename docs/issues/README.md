# 问题总账（Issues）

> 📚 [文档中心](../README.md) > issues/ > 本文件
>
> 本目录是「**发生了什么 / 怎么修的**」记录层。设计文档只讲「应该怎么工作」，两者不混。
> 索引自原 `PLAN.md §14 问题总账` 汇总，并补上后续的排查记录。
> 相关设计见 [`design/`](../design/)（原 `PLAN §5` / `particle-emission-pool`）。

## 按主题分册

| 分册 | 主题 | 原出处 |
|---|---|---|
| [deployment-packaging.md](./deployment-packaging.md) | 部署 / 打包 / 「只挂 DLL」类 | `PLAN §12`、`§13`、`§14.1–14.6` |
| [deferred-state-backup.md](./deferred-state-backup.md) | 渲染状态备份 / 场景全黑 / **draw 路径没绑自己要的常量缓冲** | `PLAN §14.9`、`§18.2` |
| [performance.md](./performance.md) | 性能归因与修复 | `PLAN §17`、`§19` |
| [camera-space-saga.md](./camera-space-saga.md) | 相机 / 坐标空间 / FollowPlayer 长链 | `PLAN §22–§31` + **§39**（粒子 pass 视图变换定位，进行中） |
| [emission-pool.md](./emission-pool.md) | 发射 / 粒子池 / 多发射器 / 容量 | `PLAN §21`、`§32–§34`、`§37` + `EMIT §12–§15` |
| [soft-particles-depth.md](./soft-particles-depth.md) | 软粒子 / 深度遮挡 | `PLAN §35`、`§36` + `EMIT §16` |
| [debug-probes.md](./debug-probes.md) | 探针 / 面板读数 / 干预式投影 | `PLAN §38` + `EMIT §17`、`§17.9`、`§17.11` |
| [node-attachment-test.md](./node-attachment-test.md) | 节点附着测试：把「相机空间 vs 投影」变成目视判定 | 新增（2026-10-18） |
| [blending-modes.md](./blending-modes.md) | 混合模式实机问题：alpha 暗边 / 亮度差异 / 跨发射器遮挡 + 雾项方向反了 | 新增（2026-10-22） |
| [texture-array.md](./texture-array.md) | 贴图数组与渲染数据缓冲：存档加载完**直接闪退**（Map 不可 Map 的缓冲）+ mip 链生成全丢 | 新增（2026-10-23） |
| [menu-input.md](./menu-input.md) | 进游戏后**鼠标消失**：首次设置吞掉了输入，而那个对话框没有被画出来（上游 CS 的条件不一致） | 新增（2026-10-23） |
| [l3a-ibl.md](./l3a-ibl.md) | L3a IBL 接入：独立数值回归、CPU 快照对齐与源重置代次；用户确认受光正确、无异常 | 已实机闭合（2026-10-30） |
| [l3b-point-shadows.md](./l3b-point-shadows.md) | L3b 局部阴影接通、R16 快照与运行时编译回归修复；用户确认正确受阴影、无急需解决的性能问题 | 当前已测环境实机验收完成（2026-11-03） |
| [l4-transmittance-shadows.md](./l4-transmittance-shadows.md) | L4 无影、透射场连续性与 CS 公共消费入口；用户确认本次阴影效果完全正确，Git 索引恢复可读 | 当前已测环境阴影视觉验收完成（2026-11-11）；性能/VR不扩验 |
| [mesh-particles.md](./mesh-particles.md) | Mesh原生接入、Opaque可选贴图数组误拒与spawned读数；用户确认目前无明显问题并授权落档 | `1-21-1`当前已测环境实机视觉验收完成（2026-11-22）；完整矩阵／引擎寿命／性能／VR不扩验 |
| [mesh-native-sun-shadow.md](./mesh-native-sun-shadow.md) | 不透明 Mesh 原生太阳深度阴影：GPU 探针定位 `lightTransform` 未终态、`VS b12` 投影修复与 L4 空场提示分流 | `1-25-2` 当前已测环境实机视觉验收完成（2026-11-27）；空级联 `b12`/缓存残影/性能/VR不扩验 |
| [particle-scene-lighting.md](./particle-scene-lighting.md) | F3（粒子照亮环境）：零回读 GPU 集群点光注入、视锥/曲线/ISL 联动、全 6 形态粒子光接收收编、双桶 3D 光照代理 Phase 1 与 Step C（时域重投影平滑、`LocalLightAtlas3D`、可读通道掩码与单通道 Debug View） | `1-26-0` / `1-26-1`、`1-51-0` / `1-52-0` 与 Step C `1-53-0` ~ `1-53-2` 当前已测环境实机验收完成（2026-12-10）；VR/全性能压测/`PortalStrict` 不扩验 |
| [mesh-emission.md](./mesh-emission.md) | Mesh 发射形状（`ShapeType::Mesh`）：M1 离线立方体、M2 静态/骨骼 SO 捕获、空间半径平滑法线场、部分视锥静态缓存、1P 世界眼位对齐与 `SpawnRateArea` | `1-34-0` 当前已测环境实机视觉验收完成（2026-11-29）；VR/`BSEffectShader`/内部体积/全压测矩阵不扩验 |
| [volume-rendering.md](./volume-rendering.md) | 真体积渲染：路线 2 OBB 实时重构、V1 体积光照、V2 Froxel 管线、真 3D 点光阴影复用与 `1-29-3` 硬编码清理 | `1-28-3` 主体验收 + `1-29-3` §4 硬编码清理实机验收完成（2026-11-28）；VR 与全性能矩阵不扩验 |
| [transparent-motion-vectors.md](./transparent-motion-vectors.md) | T2（透明粒子运动矢量）：Froxel T2 链路补全、开关卡死修复与位移矢量调试叠加 | `1-28-4` 当前已测环境实机视觉验收完成（2026-11-28）；VR 与全压测矩阵不扩验 |
| [t5-screen-space-bounce.md](./t5-screen-space-bounce.md) | T5（屏幕空间反弹光）：`1-29-0`/`1-29-1` 事故审阅记录与 `1-29-2` 方案 B 全向距离约束重构 | `1-29-2` 当前已测环境实机视觉验收完成（2026-11-28）；保留历史事故记录；VR 与全压测矩阵不扩验 |
| [surface-bounce.md](./surface-bounce.md) | 原生表面碰撞：静态基线结案、`1-49-0` 动态并轨、`1-50-0` 控制面自愈与 `1-56-0` Phase C 独立同级后端 | 静态基线 `1-22-0` / `1-22-3` 与 `1-56-0` Phase C 独立后端已实机验收（2026-12-13）；动态 `1-49-0`~`1-50-0` 全量策略矩阵待持续核验 |
| [global-alpha-sorting.md](./global-alpha-sorting.md) | 跨发射器全局 alpha 排序：停用、审计、恢复；1-7-3 后用户确认相关问题全部解决 | 已实机闭合（2026-10-24） |

## 原 `PLAN §14` 六条坑（一句话索引）

| # | 现象 | 分册 |
|---|---|---|
| 14.1 | 游戏内所有 feature 被禁用 + 核心 shader 报 `does not exist`（**只挂了 DLL，没挂 CS 数据包**） | [deployment-packaging.md](./deployment-packaging.md#141-游戏内所有-feature-被禁用--核心-shader-报-does-not-exist) |
| 14.2 | 「能否像 SKSE 插件那样做成独立 feature DLL？」→ **不能**（feature 硬编码进 `CommunityShaders.dll`） | [deployment-packaging.md](./deployment-packaging.md#142-能不能像-skse-插件那样做成独立-feature-dll) |
| 14.3 | 用「完整 CS AIO」覆盖是错的形态，应为「增量 addon」 | [deployment-packaging.md](./deployment-packaging.md#143-用完整-cs-aio-覆盖是错的形态应为增量-addon) |
| 14.4 | `extern\` 一度被写入 feature 代码与 `build/`（已还原） | [deployment-packaging.md](./deployment-packaging.md#144-extern-一度被写入-feature-代码与-build已还原) |
| 14.5 | 构建环境：submodule / 嵌套 submodule / vcpkg / CMake 版本 | [deployment-packaging.md](./deployment-packaging.md#145-构建环境submodule--嵌套-submodule--vcpkg--cmake-版本) |
| 14.6 | 构建产物的位置反复（`Dev-Fast` 清空 `dist/`） | [deployment-packaging.md](./deployment-packaging.md#146-构建产物的位置反复) |

> 其余分册的完整现象 / 根因 / 处置见各自文件。

## 时间线

| 日期 | 事件 | 分册 |
|---|---|---|
| 2026-12-14 | **通用第三方 Mod 事件监听、调试面板与启动崩溃修复（`1-63-0 ~ 1-63-2`）实机验收完成**：扩展 `TriggerSpec`（大小写无关 FNV-1a 哈希 + 无堆分配 POD `Notice`）支持 `TriggerEvent = Anim:<Tag> \| Mod:<EventName>`，接入 `SKSE::ModCallbackEvent` 与 `BSAnimationGraphEvent`；`1-63-1` 在 `Debug & Diagnostics` 新增 `Event Monitor (Anim / Mod)` 实时捕获面板；`1-63-2` 修复 `dmenu.dll` 派发 `ModCallbackEvent` 时传入无效 `event->sender`（`0x8`）导致的启动 CTD，移除 `event->sender` 解引用；四套 WARP 探针与 `BATCHED_FASTPATH_WARP_PROBE` 通过，用户实机确认第三方 Mod 事件正常触发并落档 | [U5 §6.4](../design/unified-instance-pipeline.md#64-后续拓展通用第三方-mod-事件监听-已完成并于-2026-12-14-实机验收落档-1-63-0--1-63-2) |
| 2026-12-14 | **分层碰撞与显式 opt-in GPU `Depth` 碰撞（`1-62-0`）实机验收完成**：新增 `[Collision] Backend = NativePick \| Depth`（默认保持 `NativePick`）与 `Thickness`，`Backend = Depth` 完全不占用 Tier-1 `nativeContactSlots` 且动态 `DowngradeToGpu` 自动无缝降级走 GPU `Depth`；按需在 `Draw()` 末尾以 `DepthCollisionPrepareCS` 线性化半分辨率 `prevLinearDepth`（含切场景/1P3P/暂停/瞬移失效闸门），并在 `SimulateBatchedCS` 内支持 5-tap 边保持法线 `Bounce`、`Kill` 回收与 `Turbulence` 兼容；四套 WARP 探针通过，用户实机验证符合预期并落档 | [粒子动力学与空间设计](../design/particle-dynamics-and-spaces.md) |
| 2026-12-14 | **粒子动力学 P3（`1-61-0`）实机验收完成**：正交引入 `[Emitter] SimulationSpace = World \| Local`（前置 `UpdateSlabMetaTable()` 与 64 B `InstancePoseBuffer` 至 `EnsureUpdatedForFrame()`、新建 `InstancePose.hlsli` 为 `SimulateBatchedCS` `LocalAtlas` 归约 / `SortBuildCS` / `RenderVS` / `MeshRenderVS` / `MeshDeferredVS` / `MeshMotionCaptureCS` / `MeshShadowGeometry` / `TransmittanceSurfaceVS` / `LightInjectCS` / `ParticleScreenSpaceBounceCS` 统一升维，并保留 `Collision`/`Ribbon`/`Volume`/`Scene MeshEmission` Fail-Loud 回退 `World`）；四套 WARP 探针通过，用户实机确认刚体随动+世界重力、`World` 回退告警及 `EmitLight`/`LocalAtlas` 实时跟随均符合预期并落档 | [粒子动力学与空间设计](../design/particle-dynamics-and-spaces.md) |
| 2026-12-13 | **粒子动力学 P2（`1-60-0`）实机验收完成**：新增 `[Shape] Rotation` / `InheritHostRotation` 与 `[Velocity] VelocityMode = Direction \| Radial \| ShapeNormal`（解耦形状姿态与发射方向，含 `EmitCommon.hlsli` / `EmitBatchedCS` / `dispatchDedicatedEmit` 与 CPU Contact `BirthInput` 对齐，并对 `PointCloud`/`Ribbon` 显式 Fail-Loud 告警）；四套 WARP 探针通过，用户实机确认 `Cylinder` + `ShapeNormal` 与独立旋转 `Box` 均符合预期并落档（`Cylinder`/`Cone` 的 `Radial` 锚点暂维持 `(0,0,0)`） | [粒子动力学与空间设计](../design/particle-dynamics-and-spaces.md) |
| 2026-12-13 | **粒子动力学 P1（`1-59-0`）实机验收完成**：新增 `[Velocity] VelocitySource = Auto \| Actor \| NodeDelta` 与 `ComputeFilteredNodeDeltaVelocity(...)`（一阶低通滤波、速度上限钳位、传送门限与不解引用 `lastNodeIdentity` 指针身份重置），扩展 `SynchronizePausedSources()` 暂停/恢复清零动静滤波状态，并在 `commitExecutedPlan` 与动/静 CPU Contact 同步提交；三套 WARP 探针与用户实机验证均符合预期并落档 | [粒子动力学与空间设计](../design/particle-dynamics-and-spaces.md) |
| 2026-12-13 | **粒子动力学 P0a + P0b（`1-58-0` ~ `1-58-1`）实机验收完成**：解除 `[Forces] Gravity` 随宿主节点旋转耦合；新增 `Drag`、`AxialAccel`（钳零刹停不倒飞）与 2048 周期整数晶格 PCG Hash 解析导数五次（$C^1$）Curl Noise `TurbulenceStrength`/`TurbulenceFreq`，实现 GPU `SimulateBatchedCS` 与 Tier-1 CPU Contact 100% 对等；同步修复 `[Forces]` 非有限数校验、GPU `simDt` `0.1f` 尖峰上限、`ApplyShaderCacheClear()` 漏清 6 个 Batched 着色器及动态 Contact 异步飞行期丢 `TriggerEvent`；四套 WARP 探针（含 CPU vs GPU Curl 数值一致与负 `AxialAccel` 刹停断言）与用户实机验证均符合预期并落档 | [粒子动力学与空间设计](../design/particle-dynamics-and-spaces.md) |
| 2026-12-13 | **U5 Phase D（`1-57-0`）实机验收完成（U5 全面收口）**：按桶激活 `billboardDedicatedSlots` / `crossDedicatedSlots` / `meshDedicatedSlots` 消费 `PointCloud` 与 `MeshEmission`（新增 `BindDynamicEmitter` 并前置按需 `meshSceneCapture.FinalizeForEmit`），保留 `DIAGE` / `DIAGA` 诊断日志后彻底退役 `AdvanceParticles()`、`staticUpdatedByUnifiedBatch` 与 `IsUnifiedBatchedStaticEmitter`；四套 WARP 探针通过，用户实机验证符合预期并落档 | [U5 规划 §6.3](../design/unified-instance-pipeline.md#63-两拍收口路线) |
| 2026-12-13 | **U5 Phase C（`1-56-0`）实机验收完成**：将 Tier-1 CPU Native Contact 从 `AdvanceParticles()` 抽离为 `EnsureUpdatedForFrame` 独立同级后端 `StepNativeContactBackend`，统一动/静态 `AdvanceEmissionSchedule`（含 `spawnRateArea`）、`SourceVelocityScale` / `rotateDirection` / `TriggerEvent`，并在 CPU 计算 `LocalLightAtlas3D` 紧致包围球写入 `fallbackCenterRadius`；三套 WARP 探针通过，用户实机确认碰撞反弹、动态原生输入一致性与 `LocalAtlas` 紧贴包围均通过 | [U5 规划 §6.3](../design/unified-instance-pipeline.md#63-两拍收口路线) |
| 2026-12-13 | **U5 第二拍 Step 1 + Phase B（`1-55-0`）实机验收完成**：将 `PrepareAndRunDynamicBatchedUpdate` 重构为 `ResolvedInstanceFrame` + `BackendPlan` 三段式事务（`Prepare → Execute → Commit`），并把静态 `RenderMode::Volume` 与静态 `ParticleChain` Ribbon 接入统一四相位合批主干；离线全门禁与三套 WARP 探针通过，用户实机验证符合预期并落档 | [U5 规划 §6.3](../design/unified-instance-pipeline.md#63-两拍收口路线) |
| 2026-12-12 | **U5 第一拍：原生输入与统一控制面止血修复（`1-54-0` ~ `1-54-2`）实机验收完成**：修复 `PrepareAndRunDynamicBatchedUpdate` 半事务提交、`DrawDynamicUnsortedFallback` 串台、`assignLocalAtlasSlot` 脏坐标与 `*BucketReady` 门控；补齐动态实例 `TriggerEvent` 与 `Bindings/*.json` `"rotateDirection"`；通过 `PostPostLoad()` 预锚定 + `SKSE::GetTaskInterface()->AddTask(...)` 终态锚定 `Main::Update` 主线程并移除 `Capture()` 的 `OnGameThread()` 拦截，彻底解决 `kDataLoaded` 后台线程与 `RE::Main::threadID` 偏移错位导致的 `actor_read_allowed=false` 静默锁死；用户确认 `TriggerEvent`、`SourceVelocityScale` 与 `"rotateDirection"` 均符合预期 | [U5 规划 §6.3](../design/unified-instance-pipeline.md#63-两拍收口路线) |
| 2026-12-10 | **F3 3D 光照代理 Step C / Phase 2（`1-53-0` ~ `1-53-2`）当前已测环境实机验收完成**：完成 `SceneProxy3D` 乒乓历史帧时域重投影平滑、`LocalLightAtlas3D`（`64×64×64` / 64 槽 `16³` 块、`SimulateBatchedCS` `groupshared` + `u4`/`t3` AABB 归约与 `PS t47..t49` 采样）、`|` 分隔可读通道掩码语法（`point`/`particle`/`fire`/`frost`/`magic` + 行内注释剥离），以及遵循 [`AGENTS.md`](../../AGENTS.md#L127) 严格单通道隔离规范的 `Light Proxy Debug View`（清黑 `main.RTV`、跳过 Volume 与非目标 Mesh、绕过贴图/自发光/雾/常规光照）。全量 `2162/2162` FXC 与 3 套 WARP 探针通过，用户核对 `Temporal Reprojection`、`Routing Path Colors` 及移除重复 emitter 后的 `Proxy Irradiance Only` 孤立/相邻表现后确认 `符合预期，可以落档` | [F3 Step C 验收记录](./particle-scene-lighting.md#6-step-c--phase-21-53-0--1-53-22026-12-10-实机验收落档) / [F3 扩展代理架构](../design/particle-light-proxy-architecture.md) |
| 2026-12-09 | **F3 全 6 形态粒子光接收收编（`1-51-0`）与双桶 3D 光照代理 Phase 1（`1-52-0`）当前已测环境实机验收完成**：完成四层局部光解耦落地——16B `GPUParticles_SceneLightOwner` 通道掩码契约、`PrepareFrozenPointInputs` 数据面唯一冻结器、`GPUParticlesLightProxy` 双桶视锥 3D 代理（`SceneProxy3D` + `ParticleProxy3D`，含 DRS 预分配/半体素钳制、1P 坍缩、小半径奈奎斯特防闪烁）与例外 `VS Seg C` 直算，下线 `PointLightingCS` / `RibbonPointLightingCS`；并排查修复 `PublishMeshPointInputs` `+1` 越界读走 `frozen.sampler` 导致的 `t123` CTD（`crash-2026-12-08-23-48-46.log`）、无 Opaque 场景下 Transparent Mesh 点光全灭、`SourceHistory` Ribbon 漏烘焙、`LinearLighting` VS Seg C 漏乘 $1/\pi$ 等问题后重打增量包。用户部署验证后确认 `通过,落档`（Phase 2 时域平滑与 `LocalLightAtlas3D` 保留为规划；VR/极限压测/`PortalStrict` 不扩验） | [F3 实机验收与排查记录](./particle-scene-lighting.md#5-全-6-形态粒子光接收收编1-51-0与-f3-3d-光照代理-phase-11-52-02026-12-09-实机验收落档) / [F3 扩展代理架构](../design/particle-light-proxy-architecture.md) |
| 2026-12-07 | **U4-C 动态 `SurfaceContact` 并轨与 `1-50-0` 控制面自愈（含 `1-47-3` / `1-48-0` 落档）**：收口 `EmitCommon.hlsli`（`1-47-3`）、动态 `Opaque Mesh` SoA 运动矢量捕获（`1-48-0`）、动态 `SurfaceContact` 合批发布（`1-49-0`），并在 `1-50-0` 完成 `RuntimeKernel` 空间效用抢占（`PreemptionUtility`）、`"maxQuota"` 解耦与 `ValidateContactBindingFeasibility`、四态正交 `CollisionOverflowPolicy`、`ContactStateEpoch` 代次门控、`NativeContactRuntime` 容量/变体自愈重建、`DrawDynamicUnsortedFallback()` 补漏与 `Runtime Control Plane` 遥测 UI。全部离线构建/FXC/单元/WARP 门禁通过并交付增量包，待实机验证 | [碰撞动态控制面记录](./surface-bounce.md#8-动态控制面并轨与-1-50-0-控制面自愈2026-12-07) / [控制面设计 §10](../design/runtime-control-plane.md#10-稀缺子池统一准入自愈与正交溢出控制1-50-0) / [U4 实施记录](../design/unified-instance-pipeline.md#55-阶段-u4-实施记录1-46-0--1-50-0) |
| 2026-11-29 | **Mesh 发射形状（`ShapeType::Mesh`，`1-30-0` → `1-34-0`）当前已测环境实机视觉验收完成**：完成 M1 离线 `.nif`/`.obj` 面积 CDF、M2 场景推模式 `VS Stream-Out`（Static + Skinned 5 变体）、空间半径平滑法线场（`MeshEmissionSmoothCS` + `EmitCS` 27 邻域 C1 径向核）、部分视锥静态缓存与显式偏移追加（`1-33-2`）、`CaptureOriginCB (b5)` 第一人称世界眼位对齐与 1P/3P 对称附着（`1-33-3`/`1-33-4`），以及 `[Emission] SpawnRateArea` 表面积等比发射与 4B 非阻塞异步回读（`1-34-0`）。用户实机确认符合预期并授权落档，4 项 Phase 2 可选拓展项已登记（VR/`BSEffectShader`/内部体积/全压测矩阵不扩验） | [Mesh 发射实机验收与问题总账](./mesh-emission.md) / [设计文档](../design/mesh-emission.md) |
| 2026-11-28 | **Volume 硬编码与近似清理（`1-29-3`）当前已测环境实机视觉验收完成**：移除点光 `48.0f` 经验软化并复用原生 `ISL` `sizeBias`、新增 `FroxelScale` 将自阴影/AO 改为受 `sliceDt` 保护的无量纲尺度自适应并统一双八度多散射、高度雾改为逐 Froxel / 射线中点评估；用户实机确认无误并授权落档（Froxel 视锥边界截断保留为架构边界；VR 与全性能矩阵不扩验） | [Volume §4](./volume-rendering.md#4-事后代码审阅发现的硬编码与边界清理1-29-32026-11-28) |
| 2026-11-28 | **Volume 硬编码与近似清理（`1-29-3`）当前已测环境实机视觉验收完成**：移除点光 `48.0f` 经验软化并复用原生 `ISL` `sizeBias`、新增 `FroxelScale` 将自阴影/AO 改为受 `sliceDt` 保护的无量纲尺度自适应并统一双八度多散射、高度雾改为逐 Froxel / 射线中点评估；用户实机确认无误并授权落档（Froxel 视锥边界截断保留为架构边界；VR 与全性能矩阵不扩验） | [Volume §4](./volume-rendering.md#4-事后代码审阅发现的硬编码与边界清理1-29-32026-11-28) |
| 2026-11-28 | **T5（屏幕空间反弹光，`1-29-2` 方案 B）当前已测环境实机视觉验收完成**：先审阅暴露 `1-29-0`/`1-29-1` 擅改相机法线 `-normalize(view)`、原始 `CalculateGI` 麻点噪点/远景雪山冲白及非 Froxel 调试隔离不完整问题；随后按方案 B 重构为复用 SSGI 预过滤金字塔的三维 `IL Radius` 约束全向确定性聚集，并补齐 5 形态 1.0x 真隔离 Debug。用户实机确认符合预期并授权落档（VR 与全压测矩阵不扩验） | [T5 实机验收与问题总账](./t5-screen-space-bounce.md) |
| 2026-11-28 | **T2（透明粒子运动矢量，`1-28-4`）当前已测环境实机视觉验收完成**：补齐 Froxel 管线 `froxelVelocity` → `froxelMotion` → `ApplyPS` 运动矢量写入，新增 `Debug: Visualize Motion Vectors`（`MotionVectorDebugPS.hlsl`）位移矢量调试视图；用户实机确认正常并授权落档；VR 与全性能压测不扩验 | [T2 实机验收与问题总账](./transparent-motion-vectors.md) |
| 2026-11-28 | **Volume 真体积渲染（`1-27-0` → `1-28-3`）当前已测环境实机视觉验收完成**：完成路线 2 实例化 OBB 实时重构、V1 自阴影/散射、V2 `160×90×64` Froxel 管线、去抖动 2 点超采样、`[Volume] Type` 介质预设、`Color::Diffuse` 与太阳光归一化，以及复用真 3D `PointShadowMap` + `PointRooms`；用户实机确认均匀室内、晴朗室外与不均匀室内柱体阴影均通过并授权落档；VR 与全性能矩阵不扩验 | [Volume 实机验收与问题总账](./volume-rendering.md) |
| 2026-11-27 | **不透明 Mesh 原生太阳阴影（`1-25-2`）当前已测环境实机验收完成**：`1-25-1` GPU 探针证实 `RenderCascade` 期 `descriptors[cascade].lightTransform` 尚未终态（`rejXY=4096`），`1-25-2` 改用当前级联 `VS b12`（`FrameBuffer::PerFrame`）投影并分流 L4 空场提示，用户确认阴影恢复正常且无面向结果编程 | [原生太阳阴影验收](./mesh-native-sun-shadow.md) |
| 2026-11-25 | **原生表面碰撞阶段结案**：`1-22-0` 用户实机功能通过；`1-22-3` 收尾版修空发射器，离线验证。记录放开槽限后室内外负载差异；性能优化暂缓至引入距离场，不扩为性能或 VR 验收 | [碰撞验收与结案](./surface-bounce.md#7-阶段结案与实机负载观察2026-11-25) |
| 2026-11-22 | **Mesh `1-21-1` 当前已测环境实机视觉验收完成**：用户确认“看起来没什么问题了，把mesh粒子落档吧”；本轮画面问题闭合，保留各版本门禁、同版本缓存补丁身份及独立故障待办；完整矩阵／引擎寿命／性能／VR不扩验 | [Mesh实机验收记录](./mesh-particles.md#1-实机验收记录2026-11-22) |
| 2026-11-11 | **L4 当前已测环境阴影视觉验收完成**：用户确认“这次的阴影效果完全正确，可以落档了”；Git 索引恢复可读，历史受阻门禁不追认为通过；性能/VR及未逐项回报路径不扩验 | [L4 实机验收记录](./l4-transmittance-shadows.md#1-实机验收记录2026-11-11) |
| 2026-10-29 | **1-13-4 用户实机验收通过**：粒子正确接收光照和阴影，自发光正确；当前光照 / 阴影 / 自发光能力完成，本轮异常闭合，未扩展为粒子投射阴影或照亮环境已完成 | [实机验收记录](./camera-space-saga.md#实机验收2026-10-29) / [光照设计](../design/particle-lighting.md) |
| 2026-10-28 | **阴影采样三处缺陷 + 两个探针的输入/归属**：① 采样器漏设 `MaxLOD`（默认 0 ⇒ cascade 0 读到 cascade 1 的 moments，cascade 0 错读 mip0，而非两个级联互换）；② 2D 点采样路径无覆盖判据（越界点读**图边缘**）；②′ 级联选择被当成「只准读这一级」（非混合时首选不覆盖就答 1.0，不看另一级）；③ ESRAM 阴影图无条件参与 `min()` 合并（缺失时零深度＝最近，整图说「全被遮挡」）；④ 锚点探针提交前不查输入可用性（空 t18 被读成「完全被遮挡」并发布为 valid）—— 收口时判定抽到共享头文件 `GPUParticlesShadowAnchorDecision.h`，提交与回读两处共用；⑤ Utility 探针样本不记世界坐标/revision（换点后旧样本冒充当前锚点），且**已完成**的样本也只在回读那一刻问过一次归属。**当日离线红/绿已通过，实机验收于次日闭合，见上一行** | [camera-space-saga.md §41](./camera-space-saga.md) / [debug-probes.md](./debug-probes.md) |
| 2026-09-28 | shader 编译失败（只挂 DLL）；打包改为 addon；问题总账建档 | [deployment-packaging.md](./deployment-packaging.md) |
| 2026-09-29 | 方向 A 功能完善；性能问题记录；版本基线与「全黑」结论 | [performance.md](./performance.md) / [deferred-state-backup.md](./deferred-state-backup.md) |
| 2026-09-30 | 性能根因（每帧 `Reset()` 重建 + 重编译）；视锥剔除 + 间接绘制落地 | [performance.md](./performance.md) |
| 2026-10-01 | `ParticleCapacity` 可配置；`FollowPlayer` 系列；停用 CullCS | [emission-pool.md](./emission-pool.md) / [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-02 | 相机 / 坐标空间连锁修复（§25–§29） | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-05 | 根因锁定 `register(b12)` 的 `CameraView` 矩阵 | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-06 | Phase 5 定案：绘制未绑深度缓冲 | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-07 | 多发射器同点渲染 A+B+C 探针 + 修法 D | [emission-pool.md](./emission-pool.md) |
| 2026-10-08 | Step 2 完整发射；爆发触发模型；深度遮挡 + 软粒子修正 | [emission-pool.md](./emission-pool.md) / [soft-particles-depth.md](./soft-particles-depth.md) |
| 2026-10-09 | 软粒子深度来源修正；发射源改写；部署路径单独成册 | [soft-particles-depth.md](./soft-particles-depth.md) / [debug-probes.md](./debug-probes.md) |
| 2026-10-10 | 干预式投影探针 | [debug-probes.md](./debug-probes.md) |
| 2026-10-11 | 「相对地形漂移」收敛到**粒子 draw 的视图变换**（§39）；自包含矩阵 + GUI 矩阵源切换落地（§39.10） | [camera-space-saga.md](./camera-space-saga.md#39-定位粒子云相对地形漂移收敛到粒子那次-draw-的视图变换2026-10-11) |
| 2026-10-18 | 节点附着（NPC/对象/相机 NiAVObject）+ GUI 选择器落地；把投影差异变成目视判定 | [node-attachment-test.md](./node-attachment-test.md) |
| 2026-10-18 | **破案**：矩阵/相机/投影链全部正确，错在粒子 pass 自设的**视口**（NDC→像素）；改用引擎当前视口后位置修正 | [camera-space-saga.md §40](./camera-space-saga.md#40-破案视口变换ndc像素2026-10-18) |
| 2026-10-18 | 自建视锥剔除恢复后又停用：引擎 / CS 剔除 + 深度测试已覆盖，开启时 `Upscaling::EncodeTexture` 计时累积（未解释）；结论**不需要额外剔除** | [culling-indirect.md §20.16](../design/culling-indirect.md) / [performance.md §19.12](./performance.md) |
| 2026-10-18 | 每发射器贴图（D3）+ 数据驱动发射形状（Box / Cone / Cylinder / PointCloud CSV；Volume·Surface 可组合）落地 | [emitter-shapes.md](../design/emitter-shapes.md) |
| 2026-10-20 | **贴图 / 点云读不到**：路径改为相对游戏 `Data` 根目录（`GetDataPath()`，非 CWD），兼容 `Data\` 前缀与绝对路径，逐候选尝试并打印实际路径 | [emitter-shapes.md §1.3](../design/emitter-shapes.md) |
| 2026-10-20 | 路径解析自身翻车：`relative_path()` 不剥首个组件 ⇒ 候选成了 `Data\Data\...`，**emitter ini 全读不到**；改为按迭代器重建 + 选目录判据改成「真能列出 .ini」（VFS 下物理目录可能是空的）+ `is_regular_file` 改 `is_directory` | [emitter-shapes.md §1.4](../design/emitter-shapes.md) |
| 2026-10-20 | **「另一个 emitter 也跟着节点走」**：附着链本身逐 emitter 正确；成因是全局 `FollowPlayer` / 设置文件残留 spec。已加固（清空→逐条匹配、重名唯一化、附着表日志、Clear all attachments、读数不再只反映 emitter 0） | [node-attachment-test.md §5.1](./node-attachment-test.md) |
| 2026-10-20 | 修 `deadCountBuffer` 越界：freelist 头按 **emitter 数**重建（新增 emitter 而总槽位不变时不再与末元素共用） | [node-attachment-test.md §5.2](./node-attachment-test.md) |
| 2026-10-22 | **`SurfaceBias` 「没效果」**：实测表面比例严格等于 bias（0→0%、0.5→50.4%、1→100%），参数没坏；两个真缺陷已修——点云 CSV 读失败时**形状整体退回 Sphere**（原先表面分支也被球体体积顶替，emitter 无视自己的 Mode）、`Jitter = 0` 时**加载 warn**（体积样本与表面样本是同一个点） | [emitter-shapes.md §2.3.1](../design/emitter-shapes.md) |
| 2026-10-22 | **点云 vs 网格模型**的取舍落档：三个实质差别（边界外溢 / 密度≠体积密度 / 点云不跟随骨骼）与 Mesh 的实现成本；**决定暂不做 Mesh**，枚举值保留 | [emitter-shapes.md §2.4.1](../design/emitter-shapes.md) |
| 2026-10-22 | **深度排序 + `Alpha` 混合落地**：自研 D3D11 计数排序（按相机距离分桶，4 个 compute pass，逐发射器）；`Alpha` 从「告警回退 Additive」变成真正可用，`Premultiplied` 一并纳入排序。**FFX Parallel Sort 不可用** —— SDK 的 DX11 后端不覆盖 parallelsort | [depth-sorting.md](../design/depth-sorting.md) |
| 2026-10-22 | **实机三条混合问题**：① 暗边 = alpha 合成只能压暗不能提亮（数学性质）；② 亮度差异 = 两个模型各自正常；③ Cone 遮挡 Box = 每发射器排序的已知限制。**附带修掉一个潜伏缺陷**：`RenderPS.hlsl` 把雾当成了透射率（`fog.w` 实为雾浓度），晴天会把粒子乘黑 | [blending-modes.md](./blending-modes.md) |
| 2026-10-23 | **方案 B：跨发射器全局 alpha 排序落地**（#3 根治）。排序粒度从「每发射器」升级为「每渲染组」＝（混合模式 × 深度状态），组内共享直方图，粒子在**同一张列表**里按深度交错；alpha 组合并成一次 draw。为此新增第三个数据容器 `EmitterRenderData`（192 B 结构化缓冲，按 `emitterIndex` 索引）与 `Texture2DArray` 精灵贴图（每个 DDS 一个切片）。**实测**：`CopySubresourceRegion` 不能往数组指定切片写（只写 slice 0），只能用 `UpdateSubresource` + `D3D11CalcSubresource` | [depth-sorting.md](../design/depth-sorting.md) |
| 2026-10-23 | **存档加载完直接闪退**：根因是 `Buffer.h` 的 `StructuredBuffer::Update` 无条件 `Map(WRITE_DISCARD)`，而新加的渲染数据缓冲建成了 `D3D11_USAGE_DEFAULT` ⇒ `E_INVALIDARG` ⇒ 抛异常 ⇒ `Draw()` 没有 catch ⇒ `std::terminate`。**同时暴露**：`DirectX::Resize` / `GenerateMipMaps` 在本项目 vcpkg 构建里都返回 `E_NOTIMPL`（贴图全丢）、`raw.front()` 空 vector 解引用。处置：缓冲改 `DYNAMIC + CPU_ACCESS_WRITE`、上传包 try/catch 降级不自崩、mip 链与重采样自写、贴图为空时走占位数组 | [texture-array.md](./texture-array.md) |
| 2026-10-23 | **持续掉帧 + 鼠标消失**（外部代码审查四条，逐条核实后全部属实）。① 每帧阻塞式回读引擎 per-frame 缓冲（CPU-GPU 每帧同步）⇒ 改用 CS 已有的 CPU 侧镜像 `frameBufferCached`，镜像为空才回退回读；② clip probe 让**每个片元**写 UAV ⇒ 出货路径失去 early-Z ⇒ 拆成独立 PS 变体（`GPUPARTICLES_CLIP_PROBE`），版本抬 `1-6-0`、shader 校验 12→14 项；③ 每 30 帧无条件阻塞读回 ⇒ 改为「面板打开且落在 1/30 帧」；④ **鼠标消失** = 上游 CS 的 `ShouldSwallowInput()` 认首次设置、`ShouldSkipRendering()` 不认 ⇒ 输入被吞而窗口没画 ⇒ 补齐渲染条件 | [performance.md §20](./performance.md) / [menu-input.md](./menu-input.md) |
| 2026-10-23 | **alpha / premultiplied 粒子不可见**：`VSSetConstantBuffers` / `PSSetConstantBuffers` 只写在 **additive 循环体内**，而组级 draw 之前每个 alpha 发射器都被 `continue` 跳过 ⇒ 全 alpha 配置下那两条绑定**一次都没发生**，组级 draw 拿的是引擎遗留的 `b1`（相机矩阵 + flags）⇒ 外来矩阵投影 ⇒ 粒子不知落向何处。处置：绑定上提到两条绘制循环之前，**一次绑定、两条路径共用**（每发射器内容仍由 `emitterCB->Update()` 重发，Map 的是同一个 buffer）。**掉帧是否同根未证实** | [deferred-state-backup.md 附加](./deferred-state-backup.md) |
| 2026-10-24 | **跨发射器全局 alpha 排序停用**（用户要求）：`BuildRenderGroups()` 不再把同（混合模式 × 深度状态）的发射器并进一个组，**每个 alpha / premultiplied 发射器自成一个组**，`groupEntryBase` 恒为 0 ⇒ 两个发射器的精灵不再按深度交错（回到「一个源整块盖住另一个源」）。排序算法、直方图、每桶计数器、组结构、混合模式、贴图数组**全部未动**，共享列表的代码以 `#if 0 // TEMP DISABLED` 原样保留可一键恢复。**每发射器自己的 back-to-front 与 alpha / premultiplied 合成保持正确**；未改任何 `.hlsl`，feature 版本仍 `1-6-0` | [global-alpha-sorting.md](./global-alpha-sorting.md) |
