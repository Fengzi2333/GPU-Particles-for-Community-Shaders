# F3（粒子照亮环境）：实机验收与测试修正记录

> 状态：**2026-11-27，F3 Phase 1（`1-26-0`）与 Phase 2（`1-26-1`）在当前用户已测环境的实机视觉验收完成。**
> 结论来自用户实机回报，不是 agent 运行游戏所得；不扩大为 VR、GPU 性能基准、history-only Ribbon 或室内 `PortalStrict` 房间遮断已通过。

## 1. 实机验收记录（2026-11-27）

用户原话：

- Phase 1（`1-26-0`）：`phase1验收通过，进入phase2`
- Phase 2（`1-26-1`，修正测试用例后）：`phase2通过，落档吧`

据此确认：
1. GPU 粒子通过零 CPU 回读路径（`LightInjectCS.hlsl` → `LightLimitFix::lights` + `totalLightCount` → `ClusterCullingCS.hlsl`）成功作为集群点光源照亮周围环境，且与既有 `LightLimitFix` / `InverseSquareLighting` / `MeshNativeReceiver` 兼容。
2. Phase 2 的相机相对 6 平面球体视锥剔除、`Color0..3` 寿命颜色曲线、`Size0..3` 动态半径、ISL 物理参数及 `Effects11` 色调联动在当前已测环境中表现正常。

## 2. 实机测试发现与修正

| 阶段 | 现象与根因 | 处置 |
|---|---|---|
| `1-26-1` 测试用例视觉反差 | 用户回报「粒子发出的光是受曲线控制的，但是粒子本身的颜色还是白色」：测试 INI 显式配置了 `[Material] EmissionColor = 1.0, 1.0, 1.0` 与 `EmissionStrength = 2.5`，`MaterialInputs.hlsli` 在粒子本体上叠加固定纯白 HDR 自发光 `(2.5, 2.5, 2.5)`，在 Tonemapper 下漂白了 `[Appearance] Color0..3` | 仅修改测试用例 `f3_phase2_isl_colorcurve_test.ini`：移除显式 `EmissionColor`（使本体自发光继承 `Color0..3`）、`EmissionStrength` 调至 `0.6`、`LightIntensity` 提至 `5.5`；C++ 与着色器代码无需修改 |

## 3. 离线验证与交付身份

- **C++ 编译**：`tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`
- **FXC 着色器校验**：`tools\cs-check-shaders.bat`（含 `LIGHT_INJECT_CS_EXIT=0` 与 `LLF_CLUSTER_CULLING_CS_EXIT=0`），`FAILED=0`
- **Shader 打包**：`tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`
- **D3D11 WARP 离线回归**：[run_scene_light_inject_probe.ps1](../../tools/gpuparticles-regression/run_scene_light_inject_probe.ps1) → `PASS`（验证 CPU 原生灯保留、球体视锥剔除与边缘保留、`Color0..3` 与 `Size0..3` 曲线、ISL `fadeZone`/`sizeBias`、`MaxLightCount` 硬上限及 `ClusterCullingCS` 分簇）
- **i18n 校验**：`extract-i18n.py --check` 与 `sort-i18n.py --check` 通过（2,616 键）

| 交付增量包 | 字节数 | SHA-256 |
|---|---|---|
| `GPUParticles-1-26-0-F3-Phase1-Delta.zip`（含 `f3_scene_lighting_test.ini`） | 5,840,560 | `4B2719AFEB8E74D64DECCD738A8FB9957C846139C405BC3A6E874949B09D8570` |
| `GPUParticles-1-26-1-F3-Phase2-Delta.zip`（含修正后 `f3_phase2_isl_colorcurve_test.ini`） | 5,790,452 | `70D7B00FD6F5FF6D281CF47F94B031D1848CDDD332A99D8E64A1F4CB90803BF5` |

## 4. 保留边界

- 不投射局部阴影（`LightFlags::Shadow` 关闭）、不设 `LightFlags::PortalStrict`（同原版 `ParticleLights` 策略，室内墙体穿墙边界维持现状）。
- 仅覆盖主粒子池形态（Billboard / CrossBillboard / Mesh / 粒子驱动 Ribbon）；history-only Ribbon 不在本阶段范围。
- VR、多发射器极限压力下的 GPU 耗时基准仍未单独实测。

设计文档回链：[F3 粒子照亮环境设计](../design/particle-scene-lighting.md) ／ [粒子光照设计](../design/particle-lighting.md) ／ [问题总账](./README.md)。
