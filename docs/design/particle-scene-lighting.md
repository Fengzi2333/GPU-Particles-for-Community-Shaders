# F3：粒子照亮环境（Particle Scene Lighting）设计与接入方案

> **状态**：**2026-11-27，Phase 1（`1-26-0`）与 Phase 2（`1-26-1`）注入在当前已测环境的实机视觉验收完成**；**2026-12-09，全 6 形态粒子光接收收编（`1-51-0`）与 F3 3D 光照代理 Phase 1（`1-52-0`，含 16B `OutLightOwners` 通道掩码、数据面冻结解耦与双桶视锥 3D 代理）在当前已测环境的实机验收完成并落档**（详见[实机验收记录](../issues/particle-scene-lighting.md#5-全-6-形态粒子光接收收编1-51-0与-f3-3d-光照代理-phase-11-52-02026-12-09-实机验收落档)）；Phase 2（`SceneProxy3D` 时域平滑与 `LocalLightAtlas3D`）规划见 [F3 扩展四层代理架构](./particle-light-proxy-architecture.md)。  
> **前置契约**：[公共粒子帧生命周期](./particle-frame-lifecycle.md)、[粒子光照设计（§4.3.11 / §4.4.2 / §11）](./particle-lighting.md)、[L3b 集群点光](./l3b-point-lighting.md)。

---

## 1. 目标与核心原则

F3 使 GPU 粒子能够作为真实点光源照亮周围场景（地形、建筑、角色、草地、水面、体积雾，并通过主渲染目标自动进入 `ScreenSpaceGI` 间接反弹）。

严格遵循 `AGENTS.md` §4.1「优先复用 Community Shaders」原则：
1. **复用 `LightLimitFix` 集群管线**：把 GPU 粒子产生的点光源直接注入 `LightLimitFix` 的 `t35`（`lights`）缓冲并参与 `ClusterCullingCS` 分簇，**零改动**下游 6 个场景消费着色器（`Lighting.hlsl`、`RunGrass.hlsl`、`Water.hlsl`、`Effect.hlsl`、`Particle.hlsl`、`VolumetricFogLightScatteringCS.hlsl`）及 `ScreenSpaceGI`。
2. **全程 GPU 零回读**：不把 GPU 粒子回读到 CPU；粒子选择、坐标变换、淡出与写入全部在 Compute Shader 内并行完成。
3. **不破坏既有 ABI 与行为**：
   - 不扩大 64B `ParticleData`；
   - 不改变 80B `LightLimitFix::LightData` 布局；
   - 发射器显式 opt-in（`[Lighting] EmitLight = true`，默认 `false`），已有发射器与原生 `LightLimitFix` 行为保持 100% 一致。

---

## 2. 帧生命周期与嵌入点

`Deferred::EarlyPrepasses()` 与 `Deferred::PrepassPasses()` 的执行顺序已经天然满足先模拟、后集群分簇的要求：

```mermaid
flowchart LR
    A["Deferred::EarlyPrepasses()"] --> B["GPUParticles::EarlyPrepass()\n发射+模拟, 发布当帧 FrameState"]
    B --> C["Deferred::StartDeferred() -> PrepassPasses()"]
    C --> D["LightLimitFix::Prepass()\n1. CPU 收集场景灯 + 原版 ParticleLights\n2. GPUParticles::InjectClusteredLights() [新增窄接入]\n3. ClusterBuildingCS + ClusterCullingCS\n4. 绑定 t35/t36/t37 到 PS"]
    D --> E["Lighting / RunGrass / Water /\nEffect / Particle / EHF / SSGI 自动消费"]
```

- `GPUParticles::EarlyPrepass()` 先于 `LightLimitFix::Prepass()` 执行，通过 `QueryFrameState(frame, /*requireEarly=*/true, state)` 提供当帧只读 `particles` SRV。
- `LightLimitFix::UpdateLights()` 在上传完 `[0..cpuLightCount)` 的 CPU 光源之后、调用 `UpdateStructure()`（`ClusterBuildingCS` + `ClusterCullingCS`）之前，调用窄接口 `GPUParticles::InjectClusteredLights(...)`。
- 若 `GPUParticles` 未加载、全局关闭、无开启 F3 的发射器或当帧 Early 状态不可用，`InjectClusteredLights` 为空操作，后续与原版完全一致。

---

## 3. 零回读 GPU 注入方案

### 3.1 `LightLimitFix` 侧窄适配
1. **`lights` 缓冲**：由 `D3D11_USAGE_DYNAMIC`（仅 SRV）升级为 `D3D11_USAGE_DEFAULT`（`D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS`），容量仍为 `MAX_LIGHTS = 1024`。CPU 端前 `cpuLightCount` 个光源通过 `UpdateSubresource`（按 `D3D11_BOX` 仅覆盖实际写入字节）上传。
2. **`lightTotalCount` 缓冲**：新增 1 个 `uint32_t` 的 `DEFAULT (SRV|UAV)` 结构化缓冲，每帧初始化为 `cpuLightCount`。
3. **`LightCullingCB` 与 `ClusterCullingCS.hlsl`**：
   - 将原 `uint3 pad0` 拆分出 `uint MaxLightCount; uint2 pad0;`（保持 16B 对齐与总大小不变）。
   - `ClusterCullingCS.hlsl` 通过 `StructuredBuffer<uint> totalLightCount : register(t2)` 读取 GPU 写入后的真实总数，并钳制为 `min(totalLightCount[0], min(MaxLightCount, 1024u))`。
   - **上界安全**：当无 F3 注入时 `MaxLightCount == cpuLightCount`；有 F3 注入时 `MaxLightCount == min(MAX_LIGHTS, cpuLightCount + gpuBudget)`，`InterlockedAdd` 仅在 `< maxTotalLights` 时写 `outLights`，因此即使原子计数超限也不会让 `ClusterCullingCS` 读到未写入的脏槽位。

### 3.2 `GPUParticles` 侧 `LightInjectCS.hlsl`
- **不扫全池**：每个开启 `EmitLight` 的发射器拥有 `workCount = min(LightMaxCount, ceil(quota / stride))`。`LightInjectCS` 仅派发 `totalWorkItems` 个线程（`[numthreads(64, 1, 1)]`）。
- **确定性步长选灯**：`slot = slotBase + localIndex * stride`，固定绑定同一批粒子槽位的整个生命周期，避免每帧随机抽样造成场景频闪。
- **剔除与原子追加**：
  - 跳过死亡粒子（`life <= 0 || maxLife <= 0`）、`size <= 0`、非有限值、超距（`distSq > maxDistSq`）以及亮度×淡出 ≤ `1e-4` 的粒子。
  - 通过 `InterlockedAdd(outTotalLightCount[0], 1u, dstIdx)` 原子分配槽位；仅当 `dstIdx < maxTotalLights` 时写入 80B `LightData`。

---

## 4. 坐标空间、材质语义与标志位

1. **坐标空间**：`ParticleData.position` 为绝对世界坐标，`LightLimitFix::LightData.positionWS` 为相机相对坐标（`worldPos - eyePositionCached`）。`LightInjectCS` 使用 `LightLimitFix::UpdateLights()` 当帧同一份 `eyePositionCached` 做减法。
2. **与 `Emissive` 统一**：
   - 颜色基线复用发射器现有 `material.emissionColor * material.emissionStrength`（若发射器未设 `emissionStrength > 0`，则回退使用颜色基准 `1.0`，乘以粒子自身随机色 `particle.color` 与可配置的 `LightColorTint * LightIntensity`）。
   - 颜色缩放对齐原版 `LightLimitFix::AddParticleLightsToBuffer`（乘以 `1 / π`），保留 `Color::PointLight` 消费契约。
3. **衰减与标志位**：
   - 始终设置 `LightFlags::Simple`（跳过昂贵视差软阴影 raymarch），**不设置** `LightFlags::Shadow`（不占阴影槽位）与 `LightFlags::PortalStrict`（与原版 `ParticleLights` 策略一致）。
   - 默认衰减模式为 `Regular`（平方平滑衰减 `1 - (d/r)^2`）；当 `InverseSquareLighting` 已加载且发射器配置 `LightAttenuation = InverseSquare` 时，置 `LightFlags::InverseSquare` 并写入 `sizeBias` / `fadeZone`。
   - 寿命两端淡入淡出（`LightFadeInOut = true`）叠加距离淡出，消除粒子出生/消亡时的硬切闪烁。

---

## 5. 与 L3b 的防自照与防退化交互

- `LightLimitFix::particleSnapshot`（供 L3b 粒子受光消费）仍仅收集 CPU 侧光源 `[0..cpuLightCount)` 与 `unshadowedExtras`。
- **Billboard / Ribbon L3b**（`PointLighting.hlsli`）已通过 `index < PointCluster.w` 自动跳过 GPU 追加的粒子灯，天然防止自照循环。
- **Mesh L3b**（`MeshNativeReceiver.hlsli`）原先在集群内发现 `tableIndex >= MeshNativePointCluster.w` 时会把整簇判坏并退化为 O(N) 全表遍历。Phase 1 将其修正为：**仅当 `tableIndex >= 1024` 才退化；遇到 `tableIndex >= MeshNativePointCluster.w` 的 GPU 粒子灯时在 `Load()` 中直接跳过**，保持集群加速且避免自照。

---

## 6. 内容接口与设置

### 6.1 发射器 INI（`[Lighting]` 节）
| 键名 | 默认值 | 说明 |
| --- | --- | --- |
| `EmitLight` | `false` | 显式 opt-in 开关 |
| `LightRadius` | `150.0` | 光源半径（世界单位；`<= 0` 时使用 `particle.size * LightRadiusScale`） |
| `LightRadiusScale` | `4.0` | 当 `LightRadius <= 0` 时的粒子尺寸倍率 |
| `LightIntensity` | `1.0` | 光源强度倍率 |
| `LightColorTint` | `1.0, 1.0, 1.0` | RGB 偏色乘子 |
| `LightMaxCount` | `16` | 单发射器最大注入灯数 |
| `LightStride` | `0` | 槽位采样步长（`0` = 按 `quota / LightMaxCount` 自动计算） |
| `LightAttenuation` | `Regular` | `Regular` 或 `InverseSquare` |
| `LightFadeInOut` | `true` | 是否随粒子寿命两端平滑淡入淡出 |
| `LightMaxDistance` | `4096.0` | 相对相机的最大注入距离 |
| `LightUseColorCurve` | `true` | 是否将 `[Appearance] Color0..3` 寿命曲线调制到光源颜色与淡出 |
| `LightSize` | `0.35` | ISL 物理发光源半径（米，`0.01..50.0`），用于计算 `sizeBias` |
| `LightFadeZone` | `0.0` | ISL `fadeZone` 覆写（`<= 0` 时按 `1 / (r * saturate(100 / r))` 自动计算） |
| `LightSizeBias` | `0.0` | ISL `sizeBias` 覆写（`<= 0` 时按 `0.8 * 70^2 * LightSize^2 * 0.5` 自动计算） |

> **多形态说明**：Billboard、CrossBillboard、Mesh 与粒子驱动的 Ribbon 共享主粒子池 `particles`，可直接使用本节配置注入场景光；仅保留历史链路的无主池 Ribbon（history-only）不在本阶段覆盖范围内。

### 6.2 全局 Settings（ImGui + JSON）
- `EnableParticleSceneLighting`（`bool`，默认 `true`）
- `MaxParticleSceneLights`（`uint32_t`，默认 `64`，范围 `0..256`）

---

## 7. 分阶段路线与验证

- **Phase 1（核心闭环）**：
  - `LightLimitFix` 窄适配 + `ClusterCullingCS.hlsl` 读取 GPU 总数；
  - `GPUParticles` INI 解析 + `LightInjectCS.hlsl` + `InjectClusteredLights()`；
  - `MeshNativeReceiver.hlsli` 防退化守卫；
  - 门禁：`cs-build-task.bat`、`cs-check-shaders.bat`（含 `LightInjectCS` 与 `ClusterCullingCS`）、WARP 离线回归 `run_scene_light_inject_probe.ps1`。
- **Phase 2（打磨与实机）**：
  - Ribbon / Mesh 形态发光采样细调、`Effects11` 色调联动、ISL 参数调优；
  - 用户实机验证：暗处测试发射器动态照亮地形/草地/水面、`LLFDEBUG` 簇计数热力图、关闭后零残留、Mesh L3b 并存无过曝/不退化。
