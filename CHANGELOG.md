# Changelog

All notable changes to **GPUParticles** (built on Community Shaders **1.9.0**) are documented in this file.

---

## [1-42-4] - 2026-12-04

### Added
- **一等公民清退事件（`EvictInstance`）**：在 `GPUParticlesRuntimeKernel.h` 新增 `CommandKind::EvictInstance` / `EnqueueEvict()`，当帧即执行 `ReapRecord` + `PendingSlabClear` 释放主/侧车 Slab 与粒子池，不再因长寿命 `LifeMax` 卡在 `Draining`。
- **Binder 清退接入与可选平滑退场**：`GPUParticlesBinderCore.h` / `GPUParticlesBinderRuntime.h` 将远离 `deactivateDistance`、`Reload Bindings`、宿主卸载及优先级抢占默认改为发出 `EvictInstance` 清退事件，并新增 JSON 可选字段 `"drainOnDeactivate": true` 供短寿命特效按需保留自然飘散。
- **回归测试与实机验收**：`phase_c_binder_test.cpp` 新增 `TestEvictOnDeactivateAndReloadForLongLifePreset`；2026-12-04 实机验证 `ModelForm` 动态透明 `Mesh_NIF_Statue_Test` 靠近激活、出圈立即清退与 `Reload Bindings` 清退全部通过。

## [1-42-3] - 2026-12-04

### Changed
- **统一静/动态发射调度**：抽取 `EmissionClockState` 与 `AdvanceEmissionSchedule()`，使静态 `Draw()` 与动态 `PrepareAndRunDynamicBatchedUpdate()` 共享同一套 `SpawnRate`、`SpawnRateDistance`、`SpawnRateArea` 及 `BurstCount`/`BurstInterval`/`BurstCycles` 调度。
- **物理 Slab 与逻辑配额分离（`logicalQuota`）**：在 `InstanceRecord`、`PendingSlabClear`、`ClearSlabCS.hlsl`（`0x80000000u` 高位编码）、`BuildRenderGroups`（补充限频告警）及 `PrepareMeshFrame` 中按 `min(requestedQuota, slab.quota)` 计费，消除低配额高模 Mesh 被 64 倍放大丢弃的问题。
- **Mesh Bridge 动态三角余量扩展**：当 `dynMeshSuperblocks > 0` 且存在透明 Mesh 时，将 `maximumTriangles` 扩展至 `runtime.limits.trianglesPerGroup`（`1,048,576`）。

### Added
- **发射器大小随机抖动幅度 `[Appearance] SizeJitterRange`**：默认 `0.25`（限幅 `[0.0, 0.99]`，对应 `1.0 ± range`），统一覆盖静态 GPU、动态合批 GPU 与 CPU Native Contact 三条发射路径。

## [1-42-2] - 2026-12-04

### Added
- **发射器大小随机抖动开关 `[Appearance] SizeJitter`**：默认 `true`（保持 `0.75× ~ 1.25×`），通过零扩容方式复用 `EmitterData::sizeKeys[0].y`、`InstanceSimData::overrides[3]` 与 `BirthInput`；离线全量着⾊器矩阵 `2162/2162` 与 `U3A` WARP 探针全通过。

## [1-42-1] - 2026-12-04

### Changed
- **可配置 Mesh 显存预算**：将 `MeshGpuPeakBytes` 默认预算由 `256 MiB` 提升至 `512 MiB`，并在 ImGui 设置面板暴露 `Mesh GPU Peak Budget`（`512–4096 MiB`）滑块；补充 Bridge 显存超限细节告警日志。
- **实机验收**：2026-12-04 实机验证 `magestatue_static.nif`（`BlendMode = Alpha, Opacity = 0.5`）与 `Additive` 火焰 / `Alpha` 烟雾 / `CrossBillboard` 混排及反复 `Reload Emitters` 复用冷贴图完全正常（注：单粒子雕像每次 Reload 在 `0.75× ~ 1.25×` 间随机缩放属于 `EmitCS.hlsl` / `EmitBatchedCS.hlsl` 既有 `lerp(0.75, 1.25, GPUParticles_Rand(seed))` 发射缩放行为）。

## [1-42-0] - 2026-12-04

### Added
- **Mesh 冷热资产分离（`ColdCache`）**：在 `GPUParticlesMeshAtlas.h` / `GPUParticlesMeshMainRuntime.h` / `GPUParticlesMeshIntegration.h` 新增 `ColdCache`、`ValidSurfaceConstants`、`TryReuseColdCache` 与去重 `RetainedBytes`，支持跨 `Reload Emitters` 复用未变更的贴图组图集与表面常量并输出拒绝原因统计（离线 `run_mesh_atlas_probe.ps1 -Label atlas-cold-hot` 阳性/阴性探针全通过）。

## [1-41-3] - 2026-12-04

### Fixed
- **启动 CTD 修复**：修复 `GPUParticles.cpp` 中 `CreateParticleBuffer()` 为 `deadCountBuffer` 分配零字节导致的启动即崩溃问题。

## [1-41-2] - 2026-12-04

### Changed
- **架构裂隙弥合**：在 `GPUParticles.h` / `GPUParticlesMeshIntegration.h` 新增 `DynamicInstanceBase()`、`DynamicInstanceCapacity()`、`TotalInstanceTableRows()`，修正 `CreatePlanResources` 的 `descriptorCount` 统计偏差，消除同容量 `Reload` 时的冗余 `LoadEmitters(false)` / `QueueMeshAssets()` 并补齐 `DrainingRetired` 显式门控。

## [1-41-1] - 2026-12-04

### Changed
- **透明 Mesh 统一排序并轨**：新增 `IsUnifiedSortedEmitter` 判定，移除 `SortRenderGroup` 对 `!a_group.hasMesh` 的屏蔽并补充限频回退日志；将 `PrepareMeshResources`、`PrepareMeshSortPackets` 与 `DrawMeshGroup` 迁移至 `IsUnifiedSortedEmitter` + `SortWorkSpan`，并以 `dynamicEntryHeadroom >= 16384` 替代固定 `4096` 动态条数上限。

## [1-41-0] - 2026-12-03

### Added
- **阶段 U3-A（控制面泛型化与动态透明 Mesh）**：在 `GPUParticlesRuntimeKernel.h` 实现通用 `SidecarSlabArena`（`SidecarKind`）、`ArchetypeDesc`（`usesMainPool`、`parallelSoAMotion`）与 `PromotePendingAsset`；在 `GPUParticlesBatching.h` 引入 mode-agnostic `DynamicRenderParticipant`；在 `EmitBatchedCS.hlsl` / `SimulateBatchedCS.hlsl` 接通 `GPUPARTICLES_MESH` 并接入 `StateRuntime` 动态池与 `DynamicInput`（`kDefaultDynamicMeshSuperblocks = 4`）。离线 `RUNTIME_KERNEL_UNIT_TESTS`、`U1/U2/U3A` WARP 探针、`PHASE_C_BINDER_TESTS` 与 `2162/2162` 着色器编译矩阵全通过。

## [1-40-0] - 2026-12-03

### Added
- **Unified Instance Pipeline Phase U2 (Dynamic CrossBillboard Convergence)**:
  - Added 32B dynamic Cross sidecar slab allocation (`crossSlabAllocator_`, `ConfigureCrossSidecarPool`) in `GPUParticlesRuntimeKernel.h` and `crossAuxBase` in `GPUParticlesBatching.h`.
  - Added `GPUPARTICLES_CROSS_BILLBOARD` variant to `EmitBatchedCS.hlsl` / `SimulateBatchedCS.hlsl`, bucketed Billboard vs Cross dispatch in `GPUParticlesControlPlane.h`, unified `crossEmitterBuffer` (`kDefaultDynamicCrossSuperblocks = 16` / `65,536` slots) in `GPUParticlesCrossRuntime.h`, real `sidecarSlabBase` population in `UpdateSlabMetaTable`, and dynamic Cross per-plane `SortWorkSpan` submission into the unified batched sort group.
  - Verified offline via `UNIFIED_INSTANCE_U2_WARP_PROBE=PASS`, `RUNTIME_KERNEL_UNIT_TESTS=PASS`, `PHASE_C_BINDER_TESTS=PASS`, `PREPARE_SHADERS_EXIT=0`, `SHADER_CHECK_MATRIX=2160 SELECTED=2160 PARTIAL=0 COMPILED=2160 CACHE_HIT=0 FAILED=0`, and `TASK_BUILD_EXIT=0`; verified in-game via `GPUParticles-1-40-0-UnifiedInstanceU2-Delta.zip` (`8` files, `5,953,820 B`, SHA-256 `C6E28E0BC5965741E06272A057018E95AE6960F462F5DAFA1B39C8CCCEF9698A`).

## [1-39-0] - 2026-12-03

### Added
- **Unified Instance Pipeline Phase U1 (Unified `instanceId`, `SlabMetaTable`, & Batched Sort Trunk)**:
  - Unified `emitterRenderDataBuffer`, added `SlabMetaEntry` / `SortWorkSpan` / `DynamicRenderParticipant` (`GPUParticlesBatching.h`), `GPUParticles_SlabMeta` (`BatchCommon.hlsli`), `shapeParams.w` global `instanceId` (`EmitBatchedCS.hlsl`), and `GPUPARTICLES_BATCHED_SORT` (`SortCommon.hlsli` / `SortBuildCS.hlsl`), removing the always-on `DrawDynamicBatchedAdditive` bypass.
  - Enabled JSON comment parsing (`ignore_comments = true`) in `GPUParticlesBinderCore.h` and fixed `GPUParticles_CrossEmitters` bounds check in `RenderVS.hlsl` that dropped dynamic billboards.
  - Verified offline via `UNIFIED_INSTANCE_U1_WARP_PROBE=PASS`, `PHASE_C_BINDER_TESTS=PASS`, `PREPARE_SHADERS_EXIT=0`, `SHADER_CHECK_MATRIX=2158 SELECTED=2158 PARTIAL=0 COMPILED=21 CACHE_HIT=2137 FAILED=0`, and `TASK_BUILD_EXIT=0`; verified in-game via `GPUParticles-1-39-0-UnifiedInstanceU1-Delta.zip` (`10` files, `5,945,839 B`, SHA-256 `F0BE23C940C577766A6BB5CDC8054A75BCF94A1FD581D0C46FD456E386D09EB9`).

## [1-38-0] - 2026-12-03

### 新增功能：跨混合模式统一深度排序（阶段 2）

详见 [跨混合模式统一深度排序设计](docs/design/unified-blend-sorting.md#6-阶段-2-实现与实机验收落档2026-12-031-38-0)。

- **32-bit `VisiblePrimitive` 逐平面入池与 `MaxSortPrimitives` 硬上限**：在保持 Ribbon（`bit31 = 1`）与 Billboard / Mesh（`bit31:30 = 00`）向后兼容的前提下，将 `CrossBillboard` 拆分为逐平面排序条目（`0x40000000u | ((plane & 0x1Fu) << 25u) | (slotIndex & 0x1FFFFFFu)`，覆盖 `maxPlaneCount = 32`），并设置 `kMaxSortPrimitives = 16777216u` 与 `GetDimensions` 越界钳制。
- **消除 `planeBudget` 空 quad 膨胀**：`BuildRenderGroups()` 固定 `planeBudget = 1u`，彻底消除 `CrossBillboard` 与其他形态混组时的空几何提交。
- **同粒子多平面零同桶互闪**：`SortBuildCS.hlsl` 对同粒子的各交叉面按确定性邻桶偏移 `min(baseBin, 32767u - (crossPlanes - 1u)) + plane` 分配深度键，消除 `SortScatterCS` `InterlockedAdd` 造成的跨帧互闪。
- **VS / Mesh 桥接与 2D Dispatch**：`RenderVS.hlsl`、`MeshTriangleCountCS.hlsl`、`MeshRenderVS.hlsl` 支持 `CrossPrimitive` 解码与混组兼容；`SortRenderGroup()` 统一使用 2D `Dispatch`。

### 已知保留边界

- **本次实机已验证（静态发射器路径）**：3 平面 `CrossBillboard` 与火/烟混排的遮挡穿插、无同桶互闪、零 `planeBudget` 膨胀（日志实证：`actualPlaneBudget=1 submittedPlanes=1792 effectivePlanes=1792 emptyPlanes=0`）。
- **尚未全量扩验**：动态控制面实例（`Bindings/*.json` → `DrawDynamicBatchedAdditive`）尚未汇入统一排序与 `CrossBillboard` 辅助池；`CrossBillboard + Ribbon + Mesh` 同组实机画面、`TransparentMotionVectors` TAA 矩阵、密集爆炸热桶性能、L4 实机对照、`0 < additivity < 1` 与 VR 环境均未扩验。

### 验证增量包校验信息

- **文件**：`CommunityShaders\build\ALL\GPUParticles-1-38-0-UnifiedBlendPhase2-Delta.zip`（阶段 2 验证增量包；`1-38-0` 完整 Release 包尚未打包）
- **内容**：`12` 个运行期文件（`CommunityShaders.dll`、`GPUParticles.ini`、`SortCommon.hlsli`、`SortBuildCS.hlsl`、`RibbonSortBuildCS.hlsl`、`SortHistogramCS.hlsl`、`SortScatterCS.hlsl`、`RenderVS.hlsl`、`MeshTriangleCountCS.hlsl`、`MeshRenderVS.hlsl`、`unified_blend_cross_test.ini`、`unified_blend_smoke_test.ini`）
- **字节数**：`5,921,909 B`
- **SHA-256**：`1170E3C0EAFFDF471E2CBC6608A8E300DA6ADF19902BC9420D379A0F178B13E1`

---

## [1-37-0] - 2026-12-03

### 新增功能：跨混合模式统一深度排序（阶段 1）

详见 [跨混合模式统一深度排序设计](docs/design/unified-blend-sorting.md)。

- **统一 PMA 排序渲染组**：主渲染 Pass 统一走单 `ONE / INV_SRC_ALPHA` 硬件混合态（`SrcBlendAlpha = ZERO`、`DestBlendAlpha = ONE` 锁死目标 RT Alpha），`BuildRenderGroups()` 将 `Additive` 按深度状态并入现有 1 趟 32768 桶计数排序组，实现火焰/火花与浓烟按相机径向距离跨混合模式精确交错。
- **`[Appearance] Additivity ∈ [0, 1]`**：复用 `EmitterRenderData::materialParams.z`（不扩大 64B 粒子结构与 `EmitterRenderData`），未显式配置时自动按 `BlendMode` 映射（`Additive → 1.0`、`Alpha / Premultiplied → 0.0`），并在 `GPUParticlesControlPlane.h` 动态路径同步写入。
- **`RenderPS.hlsl` 终态收敛与裁切**：在 `GPUParticles_ApplyCoverage(material, fade)`（含软粒子与雾衰减）之后执行 `outputColor.a *= (1.0f - saturate(renderData.materialParams.z))`，同步保留纯加法粒子贴墙软边与运动矢量零污染；极小贡献 `discard` 改为同时检查 `max(max(outputColor.rgb), outputColor.a) < 1e-4f`，防止误裁纯加法粒子。
- **动态合批与 L4 联动**：`DrawDynamicBatchedAdditive()` 切换为 `transparentDrawBlend`；L4 透射率生产 3 处准入跳过纯加法发射器（`additivity >= 0.999f`）。

### 重要修复

- **修复 `OnSceneMeshDrawIndexed` 误清排序着色器导致全局排序静默失效**：此前 `SyncSceneMeshEmissionTargets()` 至 `OnSceneMeshDrawIndexed()` 被插入在 `ApplyShaderCacheClear()` 中段，导致 `cullCS / sortBuildCS / sortHistogramCS / sortScanCS / sortScatterCS / anchorProbeVS / anchorProbePS = nullptr;` 留在 `OnSceneMeshDrawIndexed()` 内，每次场景网格绘制都会清空 4 个排序 CS 并静默退化为未排序加法混合。已移回 `ApplyShaderCacheClear()`。
- **细化 `sortReady` 降级诊断日志**：排序回退日志补充 `depthSort / vsSorted / ps / pmaBlend / cs[...] / rdBuf / texArr / usable` 分项状态，便于快速定位。

### 已知保留边界

- **本次实机已验证**：3 视角火/烟混合与遮挡视觉测试（火焰在前、火烟并排、浓烟在前压暗火焰均符合预期）。
- **尚未全量扩验**：`TransparentMotionVectors` 开启下火焰背景 TAA/DLSS 重影实机矩阵、密集爆炸热桶排序耗时压测、L4 跳过纯加法实机对照、`0 < additivity < 1` 连续混合态实机测试、VR 环境，以及阶段 2（`VisiblePrimitive` 拆分 CrossBillboard / Ribbon）。

### 验证增量包校验信息

- **文件**：`CommunityShaders\build\ALL\GPUParticles-1-37-0-UnifiedBlendPhase1-Delta.zip`（阶段 1 验证增量包；`1-37-0` 完整 Release 包尚未打包）
- **内容**：`6` 个运行期文件（`CommunityShaders.dll`、`GPUParticles.ini`、`GPUParticles.hlsli`、`RenderPS.hlsl`、`unified_blend_fire_test.ini`、`unified_blend_smoke_test.ini`）
- **字节数**：`5,944,607 B`
- **SHA-256**：`72196EDBBC54FE29CAA01C16EF1B5FB9461C89CF83E79B524DD0F07F278EF9BE`

---

## [1-36-0] - 2026-12-03

### 安装要求与兼容性

- **强绑定基础 Community Shaders 1.9.0**：本增量包会替换 `CommunityShaders.dll` 及部分核心着色器，请在 MO2 中覆盖安装于 **Community Shaders 1.9.0** 基础包之上，切勿与 1.9.1 或其他版本混装。
- **可选 Feature 零硬依赖**：未安装 `ExponentialHeightFog`、`IBL`、`Skylighting`、`VolumetricShadows` 等可选 feature 时，相关着色器自动走中性/原版分支，不会阻断编译。

### 新增功能：运行期实例化内核与三层控制面

详见 [运行期实例化内核与三层控制面设计](docs/design/runtime-control-plane.md)。

- **Phase A — 运行期实例化内核**
  - 原型（`Emitters/*.ini`）与运行期实例分离：启动期不绑定场景的原型不占用动态显存，现有静态 INI 行为保持兼容。
  - **两级 Slab 动态主池**：默认 `256` 个 Superblock × `4096` 槽（`1,048,576` 槽），单块档位 `64 / 256 / 1024 / 4096`，$O(1)$ 分配与回收，零外部碎片；同步提供形态子池原子事务预检。
  - **纯模拟时间生命周期与清场**：`Active → Draining → Reaped` 状态机（暂停时冻结），停止/淘汰通过 `ClearSlabCS.hlsl` 强杀清零槽位；支持退回主菜单（`TESMainMenu`）两步清场与读档（`OnSceneReset`）清场。
- **Phase A+ — 动态图集与解析快路径合批**
  - 四通道分格式定长精灵图集（`BaseColor` / `Emission` 锁 `R8G8B8A8_UNORM_SRGB`，`Opacity` / `OpticalDepth` 锁 `R8_UNORM`），支持后台转码与切片引用计数延迟退役，避免运行期整表重建卡顿。
  - 解析形状（Sphere / Box / Cone / Cylinder）走 `EmitBatchedCS.hlsl`（`EmitPrefixTable`）、`SimulateBatchedCS.hlsl`（`ActiveSlabTable` 64 槽分块）与 `RenderVS.hlsl`（`GPUPARTICLES_BATCHED_SLABS`）合批路径。
- **Phase B — 开发者 C++ SKSE API 与 Papyrus 薄触发器**
  - 版本化纯 C POD SKSE Messaging API（`GPUParticlesAPI.h`，`GPUPARTICLES_MSG_QUERY_INTERFACE`）。
  - 托管式 Papyrus `native global` 接口（`Scripts\Source\GPUParticles.psc`）：`PlayOneShot`、`Attach`、`Detach`、`TriggerBurst`、`SetOverrides`，支持玩家 1P/3P 对称路由。
- **Phase C — 零脚本声明式 JSON 规则引擎**
  - 扫描 `SKSE\Plugins\GPUParticles\Bindings\*.json`（附 `examples.json.example`），支持 **5 类触发规则**：`ModelForm`、`MagicEffect`、`AnimEvent`、`Environment`、`QuestState`。
  - **空间迟滞与优先级抢占**：支持按距离自动激活/休眠（如 `400 / 800`）及同优先级距离抢占，防止远处特效饿死近处/高优先级特效。
  - **读档再水合与热重载**：读档后自动重新扫描并恢复持续绑定；CS 菜单点击 `Reload Bindings` 即可热重载规则。
  - **按单条规则配置超 4096 配额（`"allowLargeQuota"`）**：`MaxParticles > 4096` 的预设在动态绑定中默认自动钳位至 `4096`（1 个 Superblock）并输出日志提示；单条 JSON 规则显式设置 `"allowLargeQuota": true` 时，按 `ceil(MaxParticles / 4096)` 连续分配多个相邻 Superblock。

### 重要修复

- **修复 MO2 USVFS 下着色器字节码缓存失效**（[deployment-packaging.md §16](docs/issues/deployment-packaging.md#16-mo2-usvfs-下着色器字节码缓存失效weakly_canonical-穿透虚拟目录)）：`ShaderBytecodeCache.h` 的 `Detail::Canonical()` 从 `std::filesystem::weakly_canonical` 改为 `std::filesystem::absolute(path).lexically_normal()`，避免穿透 MO2 虚拟目录将独立 mod 文件夹中的 `.hlsl` / `.hlsli` 误判为越界（`unavailable` / `compiled-without-persistence`），消除每次重启游戏重复编译着色器的问题。
- **修复运行期 `Reload Bindings` 残留孤儿实例**：`BindingScheduler::StopAllAndClear()` 在清空规则表前主动对所有已激活实例入队停止并 drain，`LoadBindings()` 同步停用旧的 `MagicEffect` / `Environment` / `QuestState` 实例。
- **合并 `1-34-0` 热修**：`ParticleSceneFog.hlsli` 与 `MeshOpaqueFog.hlsli` 补齐 `#if defined(EXP_HEIGHT_FOG)` 门控，打包脚本补齐 `Shaders\Common\ShadowSampling.hlsli`、`GPUParticlesTransmittance.hlsli`、`GPUParticlesTransmittanceQuery.hlsli`。

### 已知保留边界

- 本次实机已验证玩家移动跟随、蜡烛/火盆 `ModelForm` 绑定、空间迟滞与抢占、退回主菜单与读档清场/恢复、热重载无孤儿残留、MO2 USVFS 着色器缓存二次命中，以及 `MaxParticles = 409600` 下 `"allowLargeQuota"` 对比效果。
- **尚未全量扩验**：VR、第三方 C++ SKSE 插件跨 DLL 实机消费、完整 `AnimEvent` / `MagicEffect` / `QuestState` / `SubmeshFilter` 实机矩阵、多 Cell 大规模压测与 GPU 性能矩阵。

### 发布包校验信息

- **文件**：`CommunityShaders\build\ALL\GPUParticles-1-36-0-Release.zip`
- **内容**：`122` 个运行期文件（含 `CommunityShaders.dll`、`GPUParticles.ini`、`Shaders/`、`GPUParticles.psc`、`Bindings\examples.json.example`、`en.json` 等）
- **字节数**：`6,179,651 B`
- **SHA-256**：`B0050A0A67D04701E62181C4A54C5FCA928CE93AD4A10E08690B49B95B4C36E0`

---

## [1-34-0-Hotfix] - 2026-12-01

- 修复 `1-34-0-Release.zip` 漏打 `ShadowSampling.hlsli` / `GPUParticlesTransmittance*.hlsli` 及无 `ExponentialHeightFog` 环境下 `ParticleSceneFog.hlsli` / `MeshOpaqueFog.hlsli` 缺宏门控导致的编译失败。
- 建立 Release Addon 打包 4 条硬规则（见 [deployment-packaging.md §15.2](docs/issues/deployment-packaging.md#152-后续-release-打包-4-条硬规则)）。
