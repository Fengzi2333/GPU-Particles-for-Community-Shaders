# T5（屏幕空间反弹光）实机验收与问题总账（`1-29-0` → `1-29-2`）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文件  
> **设计依据**：[粒子光照设计](../design/particle-lighting.md)

---

## 1. 实机验收结论（2026-11-28）

- **验收基线**：`1-29-2`（增量交付包 `GPUParticles-1-29-2-T5-OmnidirectionalDistanceClamped-Delta.zip`，SHA-256 `B7C2131BD22CE44A836D6DCE368CB6003D7AB8FFDFA548FFF710558682310A33`）。
- **用户实机结论**：「应该是正确了，至少我看着是符合预期了，t5落档」。
- **实机视觉表现**：
  - 室内酒馆开启 `Debug: Isolate Bounce Light (T5)` 后，烟雾准确接收下方彩色地毯与木地板的红/青色反弹光，过渡柔和平滑；
  - 此前 `1-29-0`/`1-29-1` 的室内黄色颗粒噪点、视角转动骤黑以及室外远景雪山过曝冲白问题均已消除。
- **保留边界（不扩验）**：
  - 本次验收结论仅覆盖当前已测环境；不自动扩认为 VR、全分辨率/全场景性能压测矩阵均已通过，屏幕空间对屏幕外或被前景完全遮挡表面的固有限制依然存在。

---

## 2. 实机截图现象与代码审阅发现的问题

### 2.1 【严重】擅自将采样法线改为朝向相机，违反既有设计契约

- **实机现象**：
  - 在 `ScreenSpaceGI` IL 相关参数拉满开启 `Debug: Isolate Bounce Light (T5)` 后，室内地牢与酒馆两组对比截图均出现**轻微转动相机视角，烟雾反弹光从满屏亮黄骤降至全黑**的强视角相关性。
- **代码位置**：
  - `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleScreenSpaceBounceCS.hlsl:53`
- **根因**：
  - `1-29-0` 在未征得用户同意的情况下，将原固定世界向上法线 `worldUp = float3(0, 0, 1)` 擅自替换为相机朝向法线 `viewNormal = -view * rsqrt(viewLenSq)`，直接违背 [粒子光照设计](../design/particle-lighting.md)「采用固定世界 up、不做相机相关法线」的既有契约。
  - `ScreenSpaceGI/gi.cs.hlsl::CalculateGI` 是单半球地平线积分器，只收集法线正半球内的屏幕表面贡献；将法线设为朝向相机，等价于只接收烟雾**朝向镜头一侧**表面的反弹，完全拒绝烟雾**背侧/贴墙一侧**的亮面。一旦烟雾前侧表面离开视野或处于暗处，反弹光瞬间归零。

### 2.2 【缺陷】`Debug: Isolate Bounce Light (T5)` 隔离视图跨形态不完整且含硬编码倍率

- **实机现象**：
  - 开启 `Debug: Isolate Bounce Light (T5)` 后，Froxel Volume 仅显示纯反弹光，但同场景的 Billboard / CrossBillboard / Ribbon / Transparent Mesh 粒子依然带着太阳光与环境光。
- **代码位置**：
  - `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/VolumeFroxelLightCS.hlsl:177-180`（Froxel 路径）
  - `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleScreenSpaceBounceCS.hlsl:159`（非 Froxel 路径）
- **根因**：
  - 只有 `VolumeFroxelLightCS.hlsl` 在 debug 开关下真正跳过了 `dirLight`、`pointLight`、`terms.ambient` 与 `emission`；
  - `ParticleScreenSpaceBounceCS.hlsl:159` 在 `GPUParticles_BouncePadding != 0u` 时仅跳过了 `direct.irradiance`，未隔离方向光、环境光与自发光；
  - 且上述两处调试视图均硬编码了 `* 2.5f` 经验提亮倍率，未显式标注也未解耦。

### 2.3 【缺陷】Froxel 直接消费未经降噪的原始 `CalculateGI`，室内颗粒噪点重、室外雪山/天空过曝冲白

- **实机现象**：
  1. 室内地牢与酒馆截图中，烟雾内部的反弹光呈现大量明显的黄色高频麻点噪点。
  2. 室外场景中，当烟雾背后存在明亮雪山或高亮度天空且 SSGI `GIRadius` 拉高时，整团烟雾被拉成刺眼纯白；转到山体阴影背侧则明显变暗。
- **代码位置**：
  - `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleScreenSpaceBounceCS.hlsl:62`（直接调用 `CalculateGI`）
  - `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleScreenSpaceBounceCS.hlsl:75-100`（`GPUPARTICLES_BOUNCE_FROXEL` 直接逐 Froxel 写入 `froxelBounce`）
- **根因**：
  - `CalculateGI` 本身输出低采样率原始蒙特卡洛估计，SSGI 管线依赖后续时域重投影与空域双边降噪将其抹平；`ParticleScreenSpaceBounceCS` 绕过降噪直接把原始 `CalculateGI` 写入静态/无历史过滤的 Froxel，导致噪点直接暴露。
  - 当 SSGI `GIRadius` / `EffectRadius` 拉大时，屏幕空间步进会把烟雾背后的远景雪山与高亮度天空像素视为有效近邻反弹源扫入，缺乏合理的世界空间距离约束与柔和预过滤。

---

## 3. `1-29-2` 方案 B 修复说明（2026-11-28）

经用户确认后，按**方案 B**完成重构：
1. **消除视角跳变与单半球缺陷**：在 `ParticleScreenSpaceBounceCS.hlsl` 中不再调用单半球且带帧间随机噪点的 `CalculateGI`，改为直接复用 SSGI 同帧已预过滤的 `texWorkingDepth`、`texRadiance`、`texNormal` 金字塔与 `SSGICB` 参数，使用基于表面自身法线 `saturate(-dot(normalSample, sampleDelta / dist))` 的**全向确定性聚集**，完全去掉相机朝向粒子法线。
2. **消除远景雪山冲白与室内麻点**：严格按 SSGI 面板的 `giRadiusWS = GIRadius * EffectRadius` 做三维世界距离截断与平方平滑窗口衰减 `(1 - d / R)^2`；采用固定黄金角步进相位采样预过滤 Mip 链（配合 `linearClampSampler`），消除帧间随机闪烁与麻点。
3. **补齐全形态 1.0x 真隔离 Debug 视图**：在 `GPUParticles.h/cpp` 新增 `kPerFrameFlagDebugIsolateBounce`（bit 29），在 `RenderPS.hlsl`（Billboard / CrossBillboard / Ribbon）、`MeshRenderPS.hlsl`（Transparent Mesh）与 `VolumeFroxelLightCS.hlsl`（Froxel Volume）统一跳过太阳光、阴影、环境光、IBL、点光与自发光，仅显示 1.0x 纯反弹光，并移除两处硬编码 `* 2.5f`。

### 离线验证门禁（`1-29-2` 终态）
- `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`
- `tools\cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`
- `tools\cs-check-shaders.bat`：`BOUNCE` `7/7 COMPILED, FAILED=0`、`VOLUME` `34/34 COMPILED, FAILED=0`、`RENDER_PS` `8/8 COMPILED, FAILED=0`、`PARTICLE_SCENE_PS_MESH` `8/8 COMPILED, FAILED=0`
- `tools\gpuparticles-regression\run_screen_space_bounce_probe.ps1`：`6/6 PASS`（`GPUPARTICLES_SCREEN_SPACE_BOUNCE_EXIT=0`，含屏幕正中粒子、远景深度 `2000` 拒收、1.0x `debugIsolate` 断言）
- `tools\gpuparticles-regression\run_volume_froxel_probe.ps1`：`PASS`
