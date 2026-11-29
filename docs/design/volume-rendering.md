# Volume 真体积渲染架构与升级设计

> **状态**：✅ **已完成并于 2026-11-28 完成当前已测环境实机视觉验收（`1-28-3`）**，见[实机验收与问题总账](../issues/volume-rendering.md)。  
> **前置契约**：[公共粒子帧生命周期](./particle-frame-lifecycle.md)、[粒子光照设计](./particle-lighting.md)。

---

## 1. 路线 2 实时几何与步进架构（`1-27-0`）

为消除全屏三层 Event-Sweep 循环带来的 FXC 编译超时与 GPU 过载，采用 **实例化包围盒光栅化 + 单层有上限抖动 Raymarch**：

1. **实例化包围盒光栅化（[VolumeBoxVS.hlsl](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/VolumeBoxVS.hlsl)）**：
   - 每朵体积云实例化绘制 36 顶点单位立方体（`[0,1]^3` UVW 空间经 `uvwToNormalizedWorld` 逆变换到世界空间）。
   - 使用 `D3D11_CULL_FRONT` + `DepthClipEnable = FALSE` 绘制背面（按 `det(uvwToNormalizedWorld) < 0` 自动翻转绕序），保证相机在云外与云内部均不穿帮，且只着色云投影覆盖的像素。
2. **单层有上限抖动步进（[VolumePS.hlsl](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/VolumePS.hlsl)）**：
   - 射线求交、`Color0..3` 曲线、雾透射率、无贴图材质常量及 `uvwStep` 全部外提到循环外每像素只算 1 次。
   - 步数上限默认 `48` 步（可在 `[Volume] MaxSteps` 调整，`8..96`），配合时间抖动 IGN（`volumeControl.w` 传入帧号相位）消除分层条纹。
   - 空体素（`density <= 1e-4`）直接跳过；累计透射率 `< 0.005` 提前 `break` 早退。
   - 深度截断采用末段剩余步长比例软过渡，消除穿墙硬切线。

---

## 2. 阶段 V1：体积自阴影、光吸收、相位散射与空间点光（`1-27-1`）

### 2.1 解决的核心问题
此前全云共用粒子中心单点光照且无内部光吸收，导致室内/暗处开启 `Lit = 1` 时整朵云均匀发亮变成“光雾”。V1 从四个维度补齐体积光学响应：

1. **主光 3 步指数自阴影 + 双瓣多散射**：
   - 拆分 `terms.directional` 与 `terms.ambient`；对非空体素沿主光方向 `SharedData::DirLightDirection` 采样 3 次 3D 密度，计算 `lightTau`，采用 `max(exp(-lightTau), 0.22 * exp(-0.25 * lightTau))` 近似多散射穿透，保留迎光亮边与背光暗核。
2. **Henyey-Greenstein 双瓣相位函数**：
   - 结合 `cosTheta = dot(ray, lightDirWS)` 与 `[Volume] ScatteringG`，表现前向散射银边与均匀散射基底。
3. **室内/环境光体积自遮蔽（Volume AO）**：
   - 沿世界 `+Z` 上方采样 2 次 3D 密度并叠加当前体素厚度，计算 `ambTrans = max(exp(-ambTau), 0.08)`，使室内地牢/阴暗处的浓烟核心真正压暗背景而非泛白发亮。
4. **逐射线空间局部点光**：
   - 启用 `LIGHT_LIMIT_FIX`（及可选 `ISL`）时，在循环外以当前像素射线穿过云的有效中点 `midWS = eye + ray * 0.5 * (entry + exit)` 查询 `LightLimitFix::lightGrid` 计算局部点光照度，消除“500 单位大云全云共用中心一个火把亮度”的问题。

### 2.2 `[Volume]` INI 参数接口（零破坏旧配置）
| 键名 | 默认值 | 范围 | 说明 |
|---|---|---|---|
| `ShadowStrength` | `1.0` | `0.0..4.0` | 主光体积自阴影吸收强度 |
| `ScatteringG` | `0.45` | `-0.85..0.85` | HG 相位函数各向异性因子（正值前向散射） |
| `AmbientOcclusion` | `1.0` | `0.0..4.0` | 环境光/点光在体积内部的自遮蔽吸收强度 |
| `MaxSteps` | `48` | `8..96` | 单条射线最大步进次数（OBB 回退路径） |
| `Type` | `Cloud` | `Smoke\|Dust\|Mist\|Cloud` | 介质类型预设，映射多散射下限 `0.04 / 0.08 / 0.15 / 0.25` |
| `MultiScatter` | 按 `Type` | `0.0..1.0` | 显式覆盖多散射下限并同步推导 Volume AO 下限 |

---

## 3. 阶段 V2：视锥 Froxel 统一体素管线（`1-28-0`）

为彻底解决多团体积云重叠时的相互遮挡、跨云自阴影与边界硬切问题，并将体素光线步进开销与屏幕分辨率及重叠层数解耦，V2 引入 4-Pass `160 × 90 × 64` 视锥 Froxel 管线（若 Froxel 资源/着色器不可用则自动无缝回退到 V1 实例化 OBB 光栅化路径）：

1. **Pass 1 密度与材质注入（`VolumeFroxelInjectCS.hlsl`）**：
   - 沿指数分布深度切片（`t ∈ [16, 8192]`）做时间抖动 IGN 采样，遍历当前帧体积粒子列表，经球面保守剔除与 `uvw ∈ [0,1]^3` 边界柔化（`smoothstep(0, 0.06, minEdgeDist)`）后，将 `albedo * sigma`、`sigma`、`emission` 及密度加权 `[Volume]` 光照参数写入共享 3D Froxel 网格（`RGBA16F` + `RGBA8_UNORM`）。
   - 多团雾重叠处在同一体素内直接累加消光系数 $\sigma$ 与辐射权重，消除 OBB 硬切边与绘制顺序错乱。
2. **Pass 2 统一光照与跨云自阴影（`VolumeFroxelLightCS.hlsl`）**：
   - 对非空 Froxel 体素（`sigma > 1e-5`）计算场景环境光、定向主光、HG 相位散射及 `LightLimitFix` 空间点光，并**直接在共享 Froxel 3D 网格上**沿主光方向、主点光源方向（3 步）与世界 `+Z` 方向（2 步 Volume AO）采样，使前层雾团能够真实遮挡后层雾团。
3. **Pass 3 前向 Beer-Lambert 积分（`VolumeFroxelIntegrateCS.hlsl`）**：
   - 每条 Froxel 射线沿 `z = 0..63` 做解析段积分，输出累计辐射度与透射率至复用的 `froxelEmission` 3D 纹理，无论重叠多少团雾只积分一次。
4. **Pass 4 全屏深度感知合成（`VolumeVS.hlsl` + `VolumeFroxelApplyPS.hlsl`）**：
   - 将主场景深度还原为射线距离 `depthT`，通过硬件三线性过滤与近平面平滑过渡（`nearRamp`）将积分结果按 `ONE / INV_SRC_ALPHA` 合成到主渲染目标。

### 3.1 介质类型预设、去噪与线性光照对齐（`1-28-1`）
- **去帧抖动 + 片内固定 2 点超采样**：在 `VolumeFroxelInjectCS.hlsl` 中取消随 `frameCount` 变化的 Z 轴时间抖动，改为每个 Froxel 切片内固定 `0.25` / `0.75` 两点平均采样，彻底消除动态噪点闪烁且零拖影。
- **`[Volume] Type` 与 `MultiScatter` 接口**：
  - `Type = Smoke | Dust | Mist | Cloud`（默认 `Cloud`），分别映射多散射下限 `0.04` / `0.08` / `0.15` / `0.25`，并自动推导 Volume AO 下限 `lerp(0.03, 0.16, saturate(multiScatter * 4.0))`。可通过 `[Volume] MultiScatter = 0.0..1.0` 显式覆盖。
- **线性空间与体积散射亮度对齐**：
  - 体积反照率经 `Color::Diffuse(...)` 转换到线性空间，与场景墙体/地面一致；
  - 局部点光源采用 `0.25x`（$4\pi$ 体积散射相对 $1/\pi$ 表面 BRDF）归一化并引入 `sqrt(dist^2 + 48^2)` 近距峰值软化，防止靠近火把/灯源时过曝泛白。

### 3.2 室外太阳光归一化与真 3D 点光阴影复用（`1-28-2` / `1-28-3`）
- **太阳光 $4\times$ 过曝修正**：`terms.directional` 已含表面 $1/\pi$ 归一化，Froxel/OBB 体积相位改为 `pi * HG`（`1/(4*pi)` 球面散射），消除晴朗室外 4 倍过曝。
- **全槽位阴影资源镜像**：`FroxelCSBindings` 将 PS 全局 SRV（`t10..t127`）与采样器（`s0..s15`）完整镜像到 CS，补齐 `t98`（`DirectionalShadowLights`）等高槽位阴影资源。
- **复用真 3D 点光阴影图集与房间剔除**：直接将 `UpdatePointLighting` 已每帧捕获并上传的 `PointLightingCB`（`b7`）与 `PointLights` / `PointList` / `PointGrid` / `PointShadows` / `PointRooms` / `PointShadowMap`（`t60..t65`）绑定到 `VolumeFroxelLightCS`，调用公共 `LocalLightReceiver::Rooms` 与 `LocalLightReceiver::Shadow` 采样真实 3D 世界空间点光阴影，避免屏幕空间深度步进带来的第三人称人形黑影与漏检。
