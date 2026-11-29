# T2（透明粒子运动矢量）实机验收与问题总账（`1-28-4`）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文件

---

## 1. 实机验收结论（2026-11-28）

- **验收基线**：`1-28-4`（增量交付包 `GPUParticles-1-28-4-T2-FroxelMotionAndDebugView-Delta.zip`，SHA-256 `1FE2E28E68C71300C36B6D89E6E0D1ED6DB2DAD215D18C0F5C7564B7FAE8D007`）。
- **用户实机结论**：「目前来看T2正常，落档吧」。
- **已验证能力**：
  - 非 VR 环境下启用 `Transparent Motion Vectors (T2)` 后，Billboard / Ribbon / Mesh / Froxel Volume 均按各自几何覆盖率（`SRC_ALPHA / INV_SRC_ALPHA` 独立混合）将屏幕空间运动矢量写入原生 `kMOTION_VECTOR`。
  - 通过 ImGui `Debug: Visualize Motion Vectors`（`MotionVectorDebugPS.hlsl`）实机观察：近距离移动烟雾与相机视角旋转时均正确输出方向编码屏幕位移矢量，符合透视投影近大远小规律。
- **保留边界（不扩验）**：
  - VR 路径按设计跳过（`!REL::Module::IsVR()`），诊断探针激活帧跳过写入。
  - 本次验收仅覆盖当前已测环境；不扩认为全分辨率/TAA/DLSS/FSR3 鬼影对比矩阵与 GPU 性能压测均已完成。

---

## 2. 已闭合问题与关键改造

| 问题 / 阶段 | 根因 | 修复方案 |
|---|---|---|
| 切换 T2 复选框触发长达 50 秒以上的卡死 | 原复选框回调调用 `ClearShaderCache()`，清空全部 shader 并触发旧版三层循环 `VolumePS.hlsl` 同步 FXC `/O3` 重编译 | 复选框回调收窄为仅重建透明 PS 与 `volumeRenderer` 着色器；且 Volume 重构为路线 2 / Froxel 后单变体编译降至 ~1.4s |
| Froxel V2 切换后烟雾上看不到 T2 运动矢量变化 | `1-28-0` 迁移 Froxel 时，`VolumeFroxelApplyPS.hlsl` 传入 `valid = false` 占位 | `1-28-4` 补齐 `froxelVelocity`（`InjectCS u3`）→ `froxelMotion`（`IntegrateCS u1` 透明度加权速度与深度）→ `ApplyPS t1`（`GPUParticles_ApplyMotion`）完整链路；仅在开启 T2 时延迟分配这 2 张 3D 纹理 |
| 实机肉眼难以直接分辨透明粒子的运动矢量输出 | 原生 `kMOTION_VECTOR` 无内置可视化叠加 | 新增 `Debug: Visualize Motion Vectors` 会话开关与 `MotionVectorDebugPS.hlsl`，在 `GPUParticles::Draw()` 末尾解绑 `motionTarget` 后直接叠加全屏位移矢量热力图 |

---

## 3. 离线验证门禁（`1-28-4` 终态）

- `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`
- `tools\cs-check-shaders.bat --filter VOLUME --full`：`TOTAL=33 COMPILED=33 CACHE_HIT=0 FAILED=0`（含 `VOLUME_FROXEL_INJECT_MOTION_CS`、`VOLUME_FROXEL_INTEGRATE_MOTION_CS`、`VOLUME_FROXEL_APPLY_MOTION_PS` 与 `VOLUME_MOTION_DEBUG_PS`）
- `tools\cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`
- `tools\gpuparticles-regression\run_volume_realtime_probe.ps1`：`PASS: volume_realtime_probe`
- `tools\gpuparticles-regression\run_volume_froxel_probe.ps1`：`PASS: volume_froxel_probe`
