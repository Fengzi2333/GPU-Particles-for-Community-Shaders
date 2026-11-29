# Mesh 发射形状实机验收与问题总账（`1-30-0` → `1-34-0`）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文件  
> **状态**：✅ **当前已测环境实机视觉验收完成（`1-34-0`，2026-11-29）**  
> **测试环境**：Skyrim SE `1.5.97` · D3D12 Swap Chain Active · AMD Radeon RX 6750 XT  
> **配套设计**：[Mesh 发射形状设计（`ShapeType::Mesh`）](../design/mesh-emission.md)

---

## 1. 实机验收记录（2026-11-28 ~ 2026-11-29）

| 阶段 / 版本 | 验证场景与现象 | 结论 |
|---|---|---|
| **M1（`1-30-0`）** | 离线静态 `48×48×48` 测试立方体（`mesh_emission_m1_test.ini`）：6 个面按面积加权均匀采样，开启 `UseSurfaceNormal` 后粒子沿各面外法线正交喷射 | ✅ 通过 |
| **M2（`1-31-0` / `1-31-1`）** | 场景推模式 `VS Stream-Out`：静态道具（`WoodenLadle01`、`DweDresser01`）与玩家第三人称骨骼蒙皮（`skeleton.nif` / `NPC Head` / `NPC Pelvis` / 衣物）均正确按实时几何表面发射，跟随动作与离屏刚体跟随 | ✅ 通过 |
| **空间半径平滑法线场（`1-32-0` → `1-33-0` → `1-33-1`）** | 从 `1-32-0` 的 1-ring 折角平滑升级为 `1-33-0` 单 pass 空间半径平滑法线场（`MeshEmissionSmoothCS` + `EmitCS` `t3`/`t4` C1 径向核），折角周围过渡区扇形平滑且大平面保持正交；`1-33-1` 移除 ImGui 滑条保持纯发射器级 INI 参数，并补充静态网格缓存与快路径 | ✅ 通过 |
| **离屏与部分视锥重入（`1-33-2`）** | 多子网格静态 `BSFadeNode`（`DweDresser01`）离开视野再切回时不再出现部分面板缺失或分布异常；部分视锥帧保留历史缓存并在显式字节偏移 `cachedTris * 36u` 追加新入镜静态子网格 | ✅ 通过 |
| **第一人称对齐与对称附着（`1-33-3` / `1-33-4`）** | 修复第一人称模式下粒子落到世界原点附近不可见问题（`MeshEmissionCaptureVS` 新增 `b5` `CaptureOriginCB`，主渲染第一人称窗口改读 `RE::Main::WorldRootCamera()->world.translate`），并对称绑定 1P/3P 玩家根节点；1P 与 3P 之间切换粒子覆盖完整且平滑衔接 | ✅ 通过 |
| **表面积等比发射（`1-34-0`）** | 新增 `[Emission] SpawnRateArea`（复用 `cdfBuf[triCount - 1]` 4 字节非阻塞异步回读），解决第三人称全身与第一人称双臂切换时的粒子密度暴涨问题；用户确认效果符合预期并授权落档（"好了，先把mesh emission落档吧，前面说的那几个拓展项也先记下来"） | ✅ 通过 |

---

## 2. 关键排查与修复摘要

| 版本 | 实机现象 | 根因 | 处置 |
|---|---|---|---|
| `1-32-0` → `1-33-0` | 仅折角窄边有插值（图一风格），低面数折角周围大区域无法形成图二扇形过渡 | 1-ring 拓扑邻接只覆盖共享顶点的折角三角形，受限于模型细分拓扑 | 改用物理半径主导的单 pass **空间半径平滑法线场**（`MeshEmissionSmoothCS` + 32768 桶空间哈希表 + `EmitCS` 27 格 C1 径向核插值） |
| `1-33-0` → `1-33-1` | 载入测试存档后显卡风扇狂转；GUI 与 INI 各有一个 `NormalSmoothRadius` 且语义叠加混淆 | ① 静态场景道具每帧重跑 `VS+SO` + `SmoothCS` + `AreaCS/ScanCS`；② `EmitCS` 冷编译 3.6s 与 204800 测试配额叠加；③ GUI 暴露全局调节项与每发射器 INI 参数并存 | 新增静态场景网格缓存（`cachedStatic`）、`SmoothCS` read-before-CAS 与质心快路径；移除 GUI 平滑滑条，只留只读 INI 摘要 |
| `1-33-1` → `1-33-2` | 多子网格静态 `BSFadeNode`（`DweDresser01`）离屏后再回视野，概率出现部分子网格无粒子或分布异常 | Skyrim 对单个子 `BSTriShape` 分别做视锥剔除；边缘帧只画了部分子网格时，旧逻辑按子网格数不匹配清除了整份 `cachedStatic` 并从 `offset 0` 覆盖 | 部分视锥不再失效 `cachedStatic`；仅当 `MatricesNearlyEqual` 且出现未缓存静态子网格时，按显式字节偏移 `cachedTris * 36u` 追加并重算 CDF |
| `1-33-2` → `1-33-3` | 第一人称下绑定或切第一人称后完全看不到粒子，切回第三人称才恢复 | ① 1P 模式下 `player->Get3D(true)` 被引擎移至原点且 `b12:c40` 被覆盖为相对 1P 相机偏移；② 1P/3P 附着节点只按单树绑定；③ 1P 误触发静态缓存 | `MeshEmissionCaptureVS` 新增 `b5` (`CaptureOriginCB`)；对称归一化 1P/3P 玩家绑定（`matchRoot` / `fpMatchRoot`）；`!frameInFirstPerson` 禁止把 1P 误缓存为静态 |
| `1-33-3` → `1-33-4` | 1P 下仍看不见粒子（日志显示 `Z = -22.50` 落在世界原点附近而非 `+89.88`） | `Main_RenderWorld` `EndWindow()` 阶段调用 `Util::GetEyePosition()` 时已被重置为 `(0, 0, 0)` | 第一人称世界眼位改直接读取 `RE::Main::WorldRootCamera()->world.translate`（实机日志 `dEyeCam = 0.00`） |
| `1-33-4` → `1-34-0` | 第三人称全身粒子数合理，切第一人称后只剩双臂却仍用相同 `SpawnRate`，视觉密度暴涨 | 固定 `SpawnRate` 不随实时捕获表面积缩放 | 新增 `[Emission] SpawnRateArea`（复用现有 `cdfBuf[triCount - 1]` 2 槽 16B `STAGING` 环形 + 4B `CopySubresourceRegion` + `DO_NOT_WAIT`，零额外面积积分 pass） |

---

## 3. 交付身份与离线门禁基线（`1-34-0`）

- **最终增量交付包**：`CommunityShaders\build\ALL\GPUParticles-1-34-0-MeshEmission-AreaSpawnRate-Delta.zip`
  - 大小：`5,802,088 bytes`
  - `SHA256`：`1501B4DFA7D46D860E079EE610F605090B45ED2896A4D33774D3773EB0FBDCF0`
- **已验证离线门禁**：
  - `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`
  - `tools\cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`
  - `tools\gpuparticles-regression\run_mesh_emission_probe.ps1`：`GPUPARTICLES_MESH_EMISSION_EXIT=0`（覆盖 `CrossBlock600` + 4 字节 `CopySubresourceRegion` 回读、`AreaRatio1to9`、`M2 StaticSO` + 显式偏移追加 + `OffscreenCached deltaTransform`、`M2 SkinnedSO` Lighting + MSN+VC + 1P `CaptureWorldEye` + 溢流截断、`SmoothTestA` 低面数立方体图二扇形过渡与内部平直、`SmoothTestB` 双面反面法线隔离）
  - HLSL `fxc` 校验：`1-33-3` `MESH_EMISSION` 9/9 通过、`1-33-1` `EMIT` 5/5 通过，`FAILED=0`（`1-33-4` 与 `1-34-0` 未修改任何 `.hlsl`）

---

## 4. 保留边界（不扩验）

本次实机验收严格限于上述已测单人场景与测试模型，**不扩验**以下范围：
1. **VR 模式**：第一阶段保持 `!REL::Module::IsVR()` 门控跳过。
2. **`BSEffectShader` 网格**：幽灵、能量护盾、法术特效等走 `BSEffectShader` 的半透明几何当前不触发 SO（列为 Phase 2 拓展项）。
3. **封闭体内部 `Volume` 采样**：当前仅支持 `Mode = Surface`（及 `Jitter` 沿法线偏移），内部体积采样列为 Phase 2 拓展项。
4. **未全量覆盖的复杂场景与性能矩阵**：HDT-SMP 物理布料长时间并发、跨 Cell 高频传送、快速连续换装/切武器压力测试，以及完整 GPU 性能压测矩阵未作为本次必过项全量实机展开。
