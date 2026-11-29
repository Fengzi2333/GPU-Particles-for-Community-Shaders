# 不透明 Mesh 原生太阳深度阴影：实机诊断与验收

> 状态：**2026-11-27，不透明 Mesh 原生太阳深度阴影（`1-25-2`）在当前用户已测环境的实机视觉验收完成。**
> 结论来自用户实机回报与 `1-25-1` 实机 GPU 探针数据，不是 agent 运行游戏所得；不扩大为 VR、全场景/全天气、空级联 `b12`、引擎缓存残影或 GPU 性能已通过。

## 1. 实机验收记录（2026-11-27）

用户原话：

> bravo，mesh的阴影正常了，再检查一下有没有面向结果编程，没有就落档

据此将 `1-25-0` 起“不透明 Mesh 退出 L4 后原生太阳投影不可见”的问题在当前已测室外环境中闭合。`1-25-2` 改由引擎级联绘制期已绑定的 `VS b12`（`FrameBuffer::PerFrame`）执行原生深度投影，不回退使用 Opaque L4 固定 `τ=80` 近似。

## 2. 现象、根因、GPU 证据与处置

| 阶段 | 现象与实机 GPU 证据 | 处置与结论边界 |
|---|---|---|
| `1-25-0` 实机无影与误导提示 | 室外 Opaque Mesh 雕像无原生太阳投影，先前 L4 `1-24-0` 的低分辨率块状影消失；`Mesh sun depth` 报 `0x3/0x3/0x3`、`Native mask bindings: 0x3`，L4 面板却误报 `Current Early physical/light inputs unavailable`；关闭 Screen-Space Shadows 后双接触影消失、无雕像投影 | `1-25-0` 刻意移除了 Opaque 固定 `τ=80`（正常退出 L4），但面板未区分“无合格 L4 投射源”与“输入未就绪”；CPU 提交成功不证明 GPU 三角形未被裁剪 |
| `1-25-1` 一次性 GPU 探针实测 | 用户在室外测试场景执行 `Sample Mesh sun shadow once`（`captureFrame=15062`, RX 6750 XT）：`postShadowChecked=1 postShadowMatched=0 postShadowMaxDiff=382.030823`；`MeshSunShadowVS` 将雕像投到 `clipAABB=(5.778042,2.722325,0.222516)..(6.208152,3.244188,0.286664)`，导致 `rejXY=4096`、`CPrimitives=0`、`occlusionPixels=0`、`aabbCloser=0`；同帧引擎级联 `VS b12` 把同一中心点投至 `b12RelClip=(-0.126663,-0.499194,0.282474,1.0)` | 实证确认：在 `BSShadowDirectionalLight_RenderShadowmaps_RenderCascade` 窗口内，`descriptors[cascade].lightTransform` 尚未终态化到最终 `[0,1]` 纹理空间；引擎自身 `Utility.hlsl` `RENDER_SHADOWMAP` 使用的是当前级联绑在 `VS b12` 的 `FrameBuffer::PerFrame` |
| `1-25-2` 投影修复与 L4 提示分流 | `MeshSunShadowVS.hlsl` 引入 `Common/FrameBuffer.hlsli`，使用 `FrameBuffer::CameraViewProj` 与 `center - FrameBuffer::CameraPosAdjust.xyz`（保持局部 `extent` 分离），保留 `shadowDepthToClip.z` 近平面 clamp；`TrySubmit` 校验 `VS b12` 已绑定且 `ByteWidth >= 656`；L4 新增 `SubmissionStatus::NoEligibleCasters` | 彻底消除与未终态 `lightTransform` 的相位差，无需任何场景坐标或矩阵缩放硬编码；半透明 Mesh 与 Volume 保持原 L4 路径不变 |

## 3. 离线验证与交付身份

- **FXC 编译**：`tools\shader-check\shader_check.py --filter MESH_SUN_SHADOW --jobs 8`（含 `MeshSunShadowVS.hlsl` 与 `MeshSunShadowProbeCS.hlsl` Mode 0/1/2）4/4 通过，`FAILED=0`；此前同轮已验证 `UTILITY_SHADOW_PROBE`、`TRANSMITTANCE_`、`RENDER_`、`SORT_`、`SIMULATE_CS_EXIT`、`EMIT_CS_EXIT`、`CULL_CS_EXIT` 合计 48/48 `FAILED=0`。
- **D3D11 WARP 回归**（`D3D11_CREATE_DEVICE_DEBUG`，零调试层警告/错误）：
  - [run_mesh_sun_shadow_probe.ps1](../../tools/gpuparticles-regression/run_mesh_sun_shadow_probe.ps1)：`MESH_SUN_SHADOW_WARP=PASS`，验证 `VS b12` 投影、`center - CameraPosAdjust` 大世界分离、近平面 clamp、绘制前后 `VS b12` 保持不变及 `Utility` 比较采样。
  - [run_mesh_sun_shadow_diagnostic_probe.ps1](../../tools/gpuparticles-regression/run_mesh_sun_shadow_diagnostic_probe.ps1)：`MESH_SUN_SHADOW_DIAGNOSTIC_WARP=PASS`，覆盖健康写入（`aabbCloser=128`）、裁剪零写入（`rejXY=1`）、Utility 前覆写检测（`overwritten=128`）及 `NoEligibleCasters` 分类。
- **C++ 构建与打包**：`cs-build-task.bat`（`TASK_BUILD_EXIT=0`）→ `cs-prepare-shaders.bat`（`PREPARE_SHADERS_EXIT=0`）→ `cs-build-aio.bat`（`AIO_BUILD_EXIT=0`，`Auto plugin deployment: OFF`）→ `cs-build-gpuparticles-addon.bat --stage-only`（`ADDON_STAGE_EXIT=0`）。

| 交付文件 | 字节数 | SHA-256 |
|---|---|---|
| `GPUParticles-1-25-1-Native-Sun-Shadow-Diag.zip` | 6,051,070 | `122D654DC1CD0FFAD5F290C2B1DE2E1DB34795A4F774AE27ED49DFEF178510C2` |
| `GPUParticles-1-25-2-Native-Sun-Shadow-Fix.zip` | 6,036,417 | `24886DAD599B82F6C9949698F938BC0F7C32741138F07700403A52B8C7A6249C` |

## 4. 代码审计与保留边界

- **无面向结果编程**：未硬编码 `1/8` 缩放、偏移常数或测试雕像坐标，未恢复 Opaque L4 `τ=80`，未在 `Present` `Reset()` 中误清异步诊断；`GPUParticlesUtilityProbe` 复用既有 `contractGuid`，诊断探针默认 `Idle` 零开销、按需异步回读。
- **保留事实与边界**：
  - `MeshSunProjectionCB (b1)` 保留 96B 布局（`MeshSunShadowVS.hlsl` 仅消费 `shadowDepthToClip.z`，`shadowFromWorld` 留作诊断对照）。
  - 在完全空级联（零原生场景投射物、`utilityDepth == false`）边界下，`TrySubmit` 仅校验 `VS b12` 已绑定且 `ByteWidth >= 656`；空级联下 `b12` 矩阵新鲜度未在实机单独验证。
  - 本次验收仅覆盖当前已测室外 Opaque Mesh 太阳阴影，不扩为 VR（原生分支未启用）、全天气/全视角、引擎级联缓存复用残影、GPU Pass 耗时或半透明/Volume L4 的重验。

设计与合同回链：[L4 通用投影设计](../design/l4-translucent-shadowing.md#通用投影与发射器开关1-25-2) ／ [Mesh 粒子设计](../design/mesh-particles.md) ／ [问题总账](./README.md)。
