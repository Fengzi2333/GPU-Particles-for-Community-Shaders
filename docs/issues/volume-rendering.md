# Volume 真体积渲染实机验收与问题总账（`1-27-0` → `1-29-3`）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文件  
> **设计依据**：[Volume 真体积渲染架构与升级设计](../design/volume-rendering.md)

---

## 1. 实机验收结论（2026-11-28）

- **验收基线**：`1-28-3`（增量交付包 `GPUParticles-1-28-3-Volume-V2-Real3DPointShadow-Delta.zip`，SHA-256 `CC798D5DDAE3734E07BC464C4CE1404957DD5FA4BCACE8859D38A047BDBC3AE8`）。
- **用户实机结论**：「可以了，通过，落档」。
- **已覆盖的实机场景**：
  1. 均匀光照室内地牢（无第三人称突兀人形黑影、动态噪点闪烁消除、烟雾浓核压暗与背景透射自然）。
  2. 晴朗室外阳光直射（无 4 倍过曝泛白，与周围场景亮度匹配）。
  3. 不均匀室内火堆/柱子光照（复用真 3D `PointShadowMap` 与 `PointRooms`，柱体与墙体背光侧呈现真实阴影遮挡；多团雾重叠平滑融合）。
- **保留边界（不扩验）**：
  - 本次验收结论仅覆盖当前已测环境与 `volume_cloud08_realtime_test.ini` 等效配置；不自动扩认为 VR、全分辨率/全画质性能压测矩阵或未实机核查的特殊天气/光照组合均已通过。

---

## 2. 迭代排查与已闭合问题清单

| 版本 | 现象 / 缺陷 | 根因 | 修复方案 |
|---|---|---|---|
| `1-27-0` | 旧全屏三层 `while(true)` Event-Sweep 循环导致 FXC 编译阻塞主渲染线程超过 50 秒（开关 T2 时直接卡死），且实时渲染开销极高 | 全屏三层嵌套动态循环 + 逐像素重复求交/材质采样 | **路线 2 实时重构**：改为实例化 36 顶点 OBB 包围盒光栅化（`VolumeBoxVS.hlsl`）+ 单层有上限抖动步进（`VolumePS.hlsl`），常量外提、空体素跳过、透射率 `< 0.005` 早退；FXC 编译降至 ~1.4s/变体，帧率恢复流畅 |
| `1-27-1` | 开启 `Lit = 1` 后整朵烟雾变成均匀发亮的“光雾”，无内部暗核 | 全云共用中心单点光照且缺少自阴影、散射相位与体积 AO | **阶段 V1**：新增主光 3 步指数自阴影、HG 双瓣相位、2 步上方 Volume AO、`LightLimitFix` 空间点光，以及 `[Volume]` INI 参数接口（`ShadowStrength` / `ScatteringG` / `AmbientOcclusion` / `MaxSteps`） |
| `1-27-2` | 地牢内烟雾最浓的核心依然看起来最亮 | ① `VolumePS.hlsl` 中 `lightUvwDir`/`upUvwDir` 误除以 `L`（360 倍缩放错误），导致自阴影与 AO 采样点几乎重合原点；② 室内无太阳光时点光源未做自阴影 | 移除 `/ L` 缩放，并在 `VolumeGatherSpatialPointLighting` 累计主点光源方向用于 3 步点光自阴影 |
| `1-28-0` | 多团雾气重叠处出现水平硬切边、前后遮挡关系错乱，且互不投射自阴影 | 逐实例 OBB 各自独立步进与混合，无跨云共享密度场 | **阶段 V2 Froxel 管线**：`160×90×64` 4-Pass 视锥体素管线（`InjectCS` → `LightCS` → `IntegrateCS` → `ApplyPS`），合并密度场并做盒边界 `smoothstep(0, 0.06, minEdgeDist)` 柔化，共享 Froxel 内完成跨云自阴影与统一前向积分 |
| `1-28-1` | 动态观察时烟雾内出现块状噪点乱跳；近距离火把下烟雾过曝泛白 | ① Froxel 格子在 1080p 下约 12×12 像素，无历史重投影时帧时间抖动（IGN）直接表现为块状闪烁；② 烟雾反照率未经过 `Color::Diffuse` 线性转换；点光未做 $4\pi$ 散射归一化与近距软化；多散射保底按白云写死 | 取消时间抖动改为片内固定 `0.25 / 0.75` **2 点确定性超采样**；新增 `[Volume] Type`（`Smoke`/`Dust`/`Mist`/`Cloud`）与 `MultiScatter`；接入 `Color::Diffuse`、点光 `0.25x` 归一化与 `sqrt(dist^2 + 48^2)` 软化 |
| `1-28-2` | 晴朗室外太阳直射下烟雾疑似 4 倍过曝；室内不均匀光照缺少柱子阴影 | ① `terms.directional` 已含 $1/\pi$，乘 `4π * HG` 多出 4 倍；② `FroxelCSBindings` 仅镜像 `t10..t79`，漏掉 `t98`（`DirectionalShadowLights`）；③ 后期 pass 读取残留 `ShadowBitMask` 误杀阴影主灯 | 太阳相位修正为 `π * HG`；`FroxelCSBindings` 扩展至 `t10..t127` 与 `s0..s15`；移除 `IsLightIgnored` 并临时尝试 6 步屏幕空间点光深度遮挡 |
| `1-28-3` | 均匀室内第三人称特定视角出现突兀人形黑影，不均匀室内柱子阴影不明显 | 屏幕空间深度图只有最前表面无厚度，将第三人称玩家模型当成实心墙投射剪影，且 6 步步距易跨过木柱 | **删除屏幕空间深度步进**，直接复用 `UpdatePointLighting` 每帧已捕获的真 3D `PointShadowMap` + `PointRooms`（`b7` + `t60..t65`），调用 `LocalLightReceiver::Rooms` 与 `LocalLightReceiver::Shadow` |

---

## 3. 离线验证门禁（`1-28-3` 终态）

- `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`
- `tools\cs-check-shaders.bat --filter VOLUME --full`：`TOTAL=30 COMPILED=30 CACHE_HIT=0 FAILED=0`（含 16 个 `VolumePS` 组合、`VolumePS_V1_FULL`、`VolumeVS`、`VolumeBoxVS`、4 个 `PARTICLE_SCENE_PS_VOLUME_*` 及 6 个 `VOLUME_FROXEL_*` 变体）
- `tools\cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`
- `tools\gpuparticles-regression\run_volume_realtime_probe.ps1`：`PASS: volume_realtime_probe`
- `tools\gpuparticles-regression\run_volume_froxel_probe.ps1`：`PASS: volume_froxel_probe (single, overlap, inside, depth-occluded)`

---

## 4. 事后代码审阅发现的硬编码与边界清理（`1-29-3`，2026-11-28）

- **验收基线**：`1-29-3`（增量交付包 `GPUParticles-1-29-3-Volume-CleanupHardcodedParams-Delta.zip`，SHA-256 `B8A13D93407BB543DED8C0137959783AB1175C183D88B296901B613CEB88B480`）。
- **用户实机结论**：「可以，至少看着没有错误，落档」（**当前已测环境实机视觉验收完成**；VR、全分辨率/全场景性能压测矩阵及下文第 3 项视锥边界不扩验）。
- **离线验证门禁（`1-29-3` 终态）**：`TASK_BUILD_EXIT=0`、`PREPARE_SHADERS_EXIT=0`、`VOLUME` `34/34 COMPILED, FAILED=0`、`run_volume_froxel_probe.ps1`（含 `ScaleAdaptive`）`PASS`、`run_volume_realtime_probe.ps1` `PASS`。

1. **【已修复并验收 `1-29-3`】点光源近距硬编码经验软化 `48.0f`**：
   - 删去 `VolumeFroxelLightCS.hlsl` 与 `VolumePS.hlsl` 中的 `sqrt(dist^2 + 48^2)` 经验常数，直接对齐 `PointLighting.hlsli` 使用光源原生 `InverseSquareLighting::GetAttenuation`（内置 `light.sizeBias` 与合法性守卫）。
2. **【已修复并验收 `1-29-3`】自阴影与 Volume AO 步长及经验系数写死世界单位**：
   - 新增 `GPUParticles::FroxelScale`（`R16_FLOAT` 3D 纹理）由 `VolumeFroxelInjectCS.hlsl` 写入加权物理尺度 `L`；`VolumeFroxelLightCS.hlsl` 改用受 `sliceDt` 下限保护的无量纲云尺度比例 `{0.06, 0.16, 0.34}` / `{0.08, 0.24}` 并按精确区间差积分；同时删去 `0.55f` 系数与 `ambientFloor` 魔法阈值，Froxel 与 `VolumePS.hlsl` 均统一采用 `multiScatter * exp(-0.25 * ambTau)` 双八度多散射。
3. **【保留架构边界】Froxel 视锥边界自阴影截断**：
   - `SampleFroxelSigmaWS`（`VolumeFroxelLightCS.hlsl:33-39`）采样视锥 Froxel 密度场；离开视锥的云团无法向视锥内投射自阴影，属于当前 Froxel 视锥空间的已知架构边界。
4. **【已修复并验收 `1-29-3`】高度雾透射率按粒子中心而非逐 Froxel / 射线中点评估**：
   - `VolumeFroxelInjectCS.hlsl` 改用体素真实世界坐标 `posWS`，`VolumePS.hlsl` 改用射线区间中点 `rayMidWS` 评估 `GPUParticles_SceneFogTransmittance`。
