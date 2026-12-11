# 跨混合模式统一深度排序设计（Unified PMA + 计数排序）

> 📚 [文档中心](../README.md) > design/ > 本文
>
> **状态**：**阶段 1（`1-37-0`）与阶段 2（`1-38-0`）均已实现并完成当前已测环境实机视觉验收（2026-12-03）**。
> 本文定义如何在不推倒现有 **1 趟 32768 桶计数排序**、**四通道 `Texture2DArray`** 与 **L4/运动矢量契约**的前提下，将 `Additive`、`Alpha`、`Premultiplied` 以及连续混合态（`additivity ∈ [0, 1]`）纳入同一排序渲染组，解决火焰/火花与烟雾互相穿插时的绘制顺序错乱。
>
> 相关前置设计：
> - [深度排序与渲染组](./depth-sorting.md)
> - [Cross-billboard](./cross-billboard.md) / [Ribbon](./ribbon.md)
> - [统一材质输入](./particle-material-inputs.md)
> - [L4 透射率生产设计](./l4-transmittance-production-plan.md)
> - [运行期实例化内核与控制面](./runtime-control-plane.md)

---

## 1. 目标与非目标（复用既有架构约束）

### 1.1 目标

1. **单 BlendState 统一混合**：整个主透明粒子 Pass 仅绑定 1 套 `ONE / INV_SRC_ALPHA` 硬件混合态，把 `Additive` / `Alpha` / `Premultiplied` 差异下沉到 Pixel Shader 输出契约。
2. **跨混合模式精确穿插**：`Additive`（火焰、火星、法术辉光）不再独立提前绘制，而是按深度状态（`occlude`）并入现有排序渲染组，与 `Alpha` / `Premultiplied`（浓烟、尘雾）按相机距离从远到近交错绘制。
3. **连续混合态支持**：引入标量 `additivity ∈ [0, 1]`（`0` = 标准透明/预乘透射，`1` = 纯加法，中间值 = 火焰转浓烟等连续过渡）。

### 1.2 非目标与明确拒绝的重构

对照仓库既有实机约束，以下通用方案**明确不采用**：

1. **不重启 `CullCS`，也不把 L4 阴影生产耦合到主相机视锥**：`CullCS` 已实机验证无收益且导致 `Upscaling::EncodeTexture` 计时累积（保持停用）；L4 透射率生产是光源视角，绝不能按主相机视锥剔除（否则视野外向视野内投射阴影的烟雾会突然断影）。
2. **不重写 3 趟 DeviceRadixSort 与 View-Space Z**：直接复用现有 [`SortCommon.hlsli`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortCommon.hlsli) 的 **1 趟 32768 桶（15-bit IEEE-754 浮点位分布）计数排序**与径向距离 `length(pos - cameraWS)`，避开 View 矩阵手性与平移行历史坑。
3. **不重造 BC7 分辨率分桶纹理池**：继续复用现有按通道拆分的定长 `Texture2DArray`（`RGBA8_SRGB` + `R8_UNORM`）与 `s1`（Clamp）/ `s2`（Ribbon Wrap）双采样器。
4. **不新增 `#ifdef DIAG_*` 编译变体宏**：诊断视图继续复用 [`RenderPS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl) 现有的位掩码 `MaterialDiagnostics` / `StageDiagnostics`。
5. **不扩大 64B `ParticleData` 与 `EmitterRenderData`**：`additivity` 直接复用 `EmitterRenderData::materialParams.z` 预留位（offset 240+8），总大小与对齐保持不变。

---

## 2. 统一混合态与 PMA 像素契约

### 2.1 硬件 BlendState

主渲染 Pass 使用 `IndependentBlendEnable = TRUE`：

- **`RenderTarget[0]`（HDR 场景色）**：
  - `BlendEnable = TRUE`
  - `SrcBlend = D3D11_BLEND_ONE`、`DestBlend = D3D11_BLEND_INV_SRC_ALPHA`、`BlendOp = ADD`
  - `SrcBlendAlpha = D3D11_BLEND_ZERO`、`DestBlendAlpha = D3D11_BLEND_ONE`、`BlendOpAlpha = ADD`（锁死目标 RT Alpha，不污染下游后处理/TAA/ENB）。
  - 硬件方程：$\mathbf{C}_{\text{out}} = \mathbf{C}_{\text{src}} + \mathbf{C}_{\text{dst}} \cdot (1 - \alpha_{\text{src}})$。
- **`RenderTarget[1]`（`TransparentMotionVectors` 开启时）**：沿用现有 `sceneMotionBlends` 独立混合契约。

### 2.2 `additivity` 配置与向后兼容

- INI `[Appearance]` 新增可选浮点项 `Additivity`（钳位到 `[0, 1]`）。
- 未显式配置 `Additivity` 时，按旧 `BlendMode` 自动映射：`Additive → 1.0`、`Alpha / Premultiplied → 0.0`，旧配置文件行为 100% 兼容。
- 写入 `EmitterRenderData::materialParams.z`（同时在 `GPUParticlesControlPlane.h` 的 `dynamicRenderDataScratch` 路径同步写入）。

### 2.3 Pixel Shader 收敛顺序（`RenderPS.hlsl`）

保留现有光照、软粒子与雾效契约，关键顺序如下：

1. **光照与预乘组装**：完成 L3/L4 散射光与自发光组装得到 `material`（L4 透射只衰减漫反射散射，不衰减自发光）。
2. **统一覆盖率衰减（软粒子 + 近距淡出 + 雾）**：
   - `softFactor`、`nearFactor` 与 `fogFactor = GPUParticles_SceneFogTransmittance(...)` 合入 `fade`；
   - 由 `GPUParticles_ApplyCoverage(material, fade)` **同时缩放 `material.rgb` 与 `material.a`**。
   - 依据：当前 [`RenderPS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl#L550-L562) 已对 `RGB` 与 `A` 同步乘以雾透射率 `1 - fog.w`（在 CS 体积雾环境下粒子于浓雾中平滑淡出、不会和大雾色打架，也不会出现只乘 RGB 不乘 A 导致的“白雾抠黑洞”）；同时确保 `Additive` 粒子贴墙时保留完整软边。
3. **混合模式收敛（必须在 `ApplyCoverage` 之后）**：
   - `outputColor.a *= saturate(1.0 - additivity);`
   - 当 `additivity == 1.0` 时 `outputColor.a == 0`，硬件 `ONE / INV_SRC_ALPHA` 退化为纯加法 $\mathbf{C}_{\text{src}} + \mathbf{C}_{\text{dst}}$；当 `0 < additivity < 1` 时同时呈现发光与部分遮光。
4. **NaN/Inf 熔断与极小贡献裁切**：
   - 必须同时检查 `RGB` 与 `A`：`max(max(outputColor.r, max(outputColor.g, outputColor.b)), outputColor.a) < 1e-4` 才 `discard`，**严禁只判 `outputColor.a`**（否则会裁掉所有纯加法粒子）。

### 2.4 `TransparentMotionVectors`（`SV_Target1`）零污染联动

[`ParticleMotion.hlsli`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleMotion.hlsli#L33-L52) 已以 `color.a` 作为门控与混合权重（`if (color.a <= 0) return 0;`）。只要 `outputColor.a` 在进入 `GPUParticles_ApplyMotion` 前已乘过 `(1.0 - additivity)`，纯加法粒子（`additivity == 1.0`）就会直接跳过运动矢量计算并输出 `0` 权重，彻底避免纯加法火焰/光晕污染背景固体运动矢量导致 TAA/DLSS 拖影。

### 2.5 L4 透射率生产侧契约

L4 透射率生产保持光源视角独立提交，不依赖主相机视锥；仅在生产侧按 `additivity < 0.999` 跳过纯加法发射器（纯加法光学消光为 `0`，对透射率无贡献），节省透射率渲染带宽。

---

## 3. 两阶段渐进落地路线

### 阶段 1：最小闭环（统一 PMA + 合并 Additive 进现有 1 趟计数排序）

- **`GPUParticles.cpp`**：`BuildRenderGroups` 不再将 `Additive` 拆出独立未排序 pass，而是按深度状态（`occlude`）并入统一排序渲染组（当 `settings.DepthSort == false` 或排序资源不可用时仍保留现有 fallback）。
- **数据与着色器**：`GPUParticles.h` / `GPUParticles.hlsli` / `RenderPS.hlsl` / `GPUParticlesControlPlane.h` 接线 `additivity`（`materialParams.z`），补齐 L4 跳过纯加法判定。
- **性能防线（热桶原子竞争）**：以前 `Additive` 不进排序，合并后爆炸/篝火核心可能在相近径向距离集中大量火花。阶段 1 实机须用密集爆炸场景实测 1 趟计数排序耗时；若出现热点桶 L2 原子锁竞争退化，仅在 `SortHistogramCS` 补充 groupshared 局部直方图聚合即可，无需推倒换 Radix Sort。

### 阶段 2：按需拓展（多形态细分图元统一入池）

当前 CrossBillboard、Ribbon 已按 1 粒子 1 条目进入 `renderGroups`；若未来需进一步解决单条长 Ribbon 跨深度穿插或 CrossBillboard 交叉面自穿帮：

1. **统一负载与缓冲上限**：将排序负载从 `particleSlot` 扩展为 32-bit `VisiblePrimitive` payload（`primType(2b) | subIdx(2b) | dataId(28b)`），并单独定义硬上限 `MaxSortPrimitives` 做写入钳制，防止 `1 → N` 图元膨胀写穿排序缓冲。
2. **CrossBillboard 防同桶互闪**：1 趟计数排序 Scatter 阶段使用 `InterlockedAdd`，同一深度桶内顺序跨帧不确定。拆分 CrossBillboard 为 2~3 个面图元时，**必须按每个拆分面独立偏移后的中心坐标计算径向距离**，严禁共用粒子中心坐标导致同桶随机互闪。
3. **Ribbon 分段与双采样器**：Ribbon 按有效控制点段中点计算径向距离并跳过 `TELEPORTED` 断点；保留 `s1`（Clamp）/ `s2`（Wrap）双采样器按 `primType` 分发。
4. **Mesh 双轨边界不变**：Opaque Mesh 继续先于半透明排序 pass 走原生 Deferred 8-MRT + 主深度写入（天然遮挡后方统一半透明粒子）；半透明 Mesh 维持独立按实例排序 pass。

---

## 4. 验收清单与已知物理边界

- **离线门禁**：`tools\cs-build-task.bat`、`tools\cs-check-shaders.bat` 全矩阵 `FAILED=0`；WARP 回归验证 `additivity = 0 / 0.5 / 1.0` 混合结果、软粒子淡出、`SV_Target1` 运动矢量零污染及 L4 跳过纯加法。
- **实机验收**：火焰/火花（`Additive`）与浓烟（`Alpha`/`Premultiplied`）近中远距离互相穿插遮挡正确；贴墙软边与大雾淡出正常；开启 `TransparentMotionVectors` 无火焰背景重影；密集爆炸场景排序耗时无明显退化。
- **已知物理边界**：单个超大半透明 Billboard 包裹内部多颗小火花时，因整个大 Billboard 只有 1 个中心深度，火花穿过中心平面时仍会整体跳变（中心排序物理上限）。通过资产侧用多颗中等粒子替代单个超大 Billboard + 可选发射器级 `depthBias` 规避。

---

## 5. 阶段 1 实现与实机验收落档（2026-12-03，1-37-0）

### 5.1 实现清单

- **CPU 数据与发射器配置**：
  - [`GPUParticles.h`](../../CommunityShaders/src/Features/GPUParticles.h)：`EmitterDefinition::additivity`（默认 `1.0f`），`EmitterRenderData::materialParams.z` 复用为 `additivity [0..1]`（不扩大 64B 粒子结构与 `EmitterRenderData`）。
  - [`GPUParticles.cpp`](../../CommunityShaders/src/Features/GPUParticles.cpp)：
    - 解析 INI `[Appearance] Additivity`（钳位至 `[0, 1]`；未配置时自动映射：`Additive → 1.0`、`Alpha / Premultiplied → 0.0`）。
    - `BuildRenderGroups()` 将 `Additive` 与 `Alpha` / `Premultiplied` 按深度状态并入统一排序渲染组；`emitterRenderData` 上传写入 `materialParams.z`。
    - L4 透射率生产 3 处准入跳过纯加法发射器（`additivity >= 0.999f`）。
    - `Draw()` fallback 循环顶部先判断 `sortedEmitters[emitterIndex]`，避免已排序的 Additive Mesh / Ribbon 重复绘制。
    - `DrawDynamicBatchedAdditive()` 切至 `transparentDrawBlend`（`ONE / INV_SRC_ALPHA`，锁死 `RT0.a`）。
    - `sortReady` 降级告警细化为分项字段输出（`depthSort` / `vsSorted` / `ps` / `pmaBlend` / `cs[...]` / `rdBuf` / `texArr` / `usable`）。
  - [`GPUParticlesControlPlane.h`](../../CommunityShaders/src/Features/GPUParticlesControlPlane.h)：动态控制面路径同步写入 `rd.materialParams.z = def->additivity`。
- **着色器与版本声明**：
  - [`GPUParticles.hlsli`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/GPUParticles.hlsli) 与 [`RenderPS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl)：在 `GPUParticles_ApplyCoverage(material, fade)` 后执行 `outputColor.a *= (1.0f - saturate(renderData.materialParams.z))`，并将 NaN/Inf 熔断与极小贡献 `discard` 改为同时检查 `max(max(outputColor.rgb), outputColor.a) < 1e-4f`。
  - [`GPUParticles.ini`](../../CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini)：Feature 版本升至 `1-37-0`。

### 5.2 同步修复的既有缺陷（`OnSceneMeshDrawIndexed` 误清排序着色器）

- 此前 `SyncSceneMeshEmissionTargets()` 至 `OnSceneMeshDrawIndexed()` 被插入在 `ApplyShaderCacheClear()` 中段，导致 `cullCS / sortBuildCS / sortHistogramCS / sortScanCS / sortScatterCS / anchorProbeVS / anchorProbePS = nullptr;` 留在 `OnSceneMeshDrawIndexed()` 内。
- 每次场景网格绘制都会清空 4 个排序 CS，触发 `sortReady == false` 并静默退化为未排序加法混合。已将这 7 条置空语句移回 `ApplyShaderCacheClear()`。

### 5.3 离线门禁证据

- `tools\gpuparticles-regression\run_unified_blend_sorting_warp_probe.ps1`：`UNIFIED_BLEND_SORTING_WARP_PROBE=PASS`（5 项 WARP 断言：`additivity = 0 / 0.5 / 1.0`、远烟→中火→近烟交错混合、加法 `softFade = 0.5`、`RT0.a` 锁死、`RT1` 运动矢量零污染）。
- `tools\cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`。
- `tools\cs-check-shaders.bat`：`SHADER_CHECK_MATRIX=2157 SELECTED=2157 PARTIAL=0 COMPILED=472 CACHE_HIT=1685 FAILED=0`（日志目录：`CommunityShaders/build/ALL/shader-check/runs/20261203T030740-eae3af90`）。
- `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`。

### 5.4 实机视觉验收与验证包身份

- **交付验证包**：`CommunityShaders\build\ALL\GPUParticles-1-37-0-UnifiedBlendPhase1-Delta.zip`（`6` 文件，`5,944,607 B`，SHA-256 `72196EDBBC54FE29CAA01C16EF1B5FB9461C89CF83E79B524DD0F07F278EF9BE`，含 `unified_blend_fire_test.ini` 与 `unified_blend_smoke_test.ini`）。
- **实机视觉验收（2026-12-03）**：用户提供 3 视角实机截图验证通过——火焰在前、火烟并排、浓烟在前压暗火焰均符合预期，并确认阶段 1 落档。

### 5.5 保留的未验证边界（不扩验）

- `TransparentMotionVectors` 开启下火焰背景 TAA / DLSS 重影实机矩阵；
- 密集爆炸热桶排序耗时压测；
- L4 跳过纯加法发射器的实机对照；
- `0 < additivity < 1` 连续混合态实机测试；
- VR 环境；
- 阶段 2（`VisiblePrimitive` 拆分 CrossBillboard / Ribbon）。

---

## 6. 阶段 2 实现与实机验收落档（2026-12-03，1-38-0）

### 6.1 实现清单

- **排序阶段 HLSL 编码与越界保护**：
  - [`SortCommon.hlsli`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortCommon.hlsli)：保持 Ribbon（`bit31 = 1`）与 Billboard / Mesh（`bit31:30 = 00`）向后兼容，新增 CrossBillboard 逐平面编码（`0x40000000u | ((plane & 0x1Fu) << 25u) | (slotIndex & 0x1FFFFFFu)`，完整覆盖 `maxPlaneCount = 32`）及 `GPUPARTICLES_MAX_SORT_PRIMITIVES = 16777216u`、`GPUPARTICLES_SORT_INVALID = 0xFFFFFFFFu`。
  - [`SortBuildCS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortBuildCS.hlsl)：支持 2D 线性线程索引、按 `crossPlanes` 拆分为逐平面条目，并采用确定性邻桶偏移 `min(baseBin, 32767u - (crossPlanes - 1u)) + plane` 消除同粒子多平面同桶 `InterlockedAdd` 跨帧互闪；同步完成 `GPUPARTICLES_MAX_SORT_PRIMITIVES` 与 `GetDimensions` 越界钳制。
  - [`RibbonSortBuildCS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonSortBuildCS.hlsl)、[`SortHistogramCS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortHistogramCS.hlsl)、[`SortScatterCS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortScatterCS.hlsl)：统一升级 2D 线程索引与 `entryCount` / `MaxSortPrimitives` / `GetDimensions` 越界钳制。
- **顶点着色器与 Mesh 桥接解码**：
  - [`RenderVS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl)：在 `GPUPARTICLES_SORTED_LIST` 且 `GPUParticles_DrawGeometry.x == 1` 时直接从 sorted reference 解出 `plane` 与 `slotIndex`，兼容 `GPUPARTICLES_RIBBON_RENDER` 混组解码及 `GPUPARTICLES_SORT_INVALID` 哨兵（未排序 fallback `> 1` 路径保持不变）。
  - [`MeshTriangleCountCS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshTriangleCountCS.hlsl) 与 [`MeshRenderVS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshRenderVS.hlsl)：识别 `CrossPrimitive` 并按单面 `2` 三角形计数与回传 `LegacyVertexMain`。
- **C++ 排序组与版本声明**：
  - [`GPUParticles.h`](../../CommunityShaders/src/Features/GPUParticles.h) 与 [`GPUParticles.cpp`](../../CommunityShaders/src/Features/GPUParticles.cpp)：新增 `kMaxSortPrimitives` 与 `EmitterSortEntryCount()`；`BuildRenderGroups()` 按扩展后条目数入组并固定 `planeBudget = 1u`，彻底消除非 Mesh 组 `planeBudget` 空 quad 膨胀；`SortRenderGroup()` 切至 2D `Dispatch`。
  - 同步更新 [`GPUParticlesRibbonRender.h`](../../CommunityShaders/src/Features/GPUParticlesRibbonRender.h)、[`GPUParticlesMeshIntegration.h`](../../CommunityShaders/src/Features/GPUParticlesMeshIntegration.h) 与 [`GPUParticles.ini`](../../CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini)（版本升至 `1-38-0`）。

### 6.2 离线门禁证据

- `tools\gpuparticles-regression\run_unified_blend_phase2_warp_probe.ps1`：`UNIFIED_BLEND_PHASE2_WARP_PROBE=PASS`（验证 Cross 逐平面打包、连续 3 次排序确定性无互闪、Billboard 远→近交错、`MeshTriangleCountCS` 混合计数、`MaxSortPrimitives` 越界钳制、`RenderVS` 全宏组合编译）。
- `tools\cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`。
- `tools\cs-check-shaders.bat`：`SHADER_CHECK_MATRIX=2157 SELECTED=2157 PARTIAL=0 COMPILED=27 CACHE_HIT=2130 FAILED=0`（证据：`CommunityShaders/build/ALL/shader-check/runs/20261203T092210-ed455d55`）。
- `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`。

### 6.3 实机视觉验收与验证包身份（2026-12-03）

- **交付验证包**：`CommunityShaders\build\ALL\GPUParticles-1-38-0-UnifiedBlendPhase2-Delta.zip`（`12` 文件，`5,921,909 B`，SHA-256 `1170E3C0EAFFDF471E2CBC6608A8E300DA6ADF19902BC9420D379A0F178B13E1`，含 `unified_blend_cross_test.ini` 与 `unified_blend_smoke_test.ini`）。
- **实机视觉验收（静态发射器路径，2026-12-03）**：用户实机确认三项均符合预期——**遮挡穿插、无闪烁、零 `planeBudget` 膨胀**。运行期日志实证：
  `Cross group 0: entries=1792 actualPlaneBudget=1 submittedPlanes=1792 effectivePlanes=1792 emptyPlanes=0 vertexRequests=7168`（`256×3 + 512 + 512`）。

### 6.4 保留的未验证边界（不扩验）

- 动态控制面实例（`Bindings/*.json` → `DrawDynamicBatchedAdditive`）尚未汇入统一排序与 `CrossBillboard` 辅助池；
- `CrossBillboard + Ribbon + Mesh` 同组混排实机画面；
- `TransparentMotionVectors` TAA 矩阵、密集爆炸热桶性能、L4 实机对照、`0 < additivity < 1` 与 VR 环境。
