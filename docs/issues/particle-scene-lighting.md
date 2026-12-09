# F3（粒子照亮环境）：实机验收与测试修正记录

> 状态：**2026-11-27，F3 注入 Phase 1（`1-26-0`）与 Phase 2（`1-26-1`）实机验收完成；2026-12-09，全 6 形态粒子光接收收编（`1-51-0`）与 F3 3D 光照代理 Phase 1（`1-52-0`）在当前用户已测环境的实机验收完成并落档。**
> 结论来自用户实机回报，不是 agent 运行游戏所得；不扩大为 VR、全分辨率 GPU 性能压测基准、Phase 2（`LocalLightAtlas3D` / 时域重投影平滑）或室内 `PortalStrict` 房间遮断已通过。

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

## 4. 保留边界（`1-26-0` / `1-26-1` 注入基线）

- 不投射局部阴影（`LightFlags::Shadow` 关闭）、不设 `LightFlags::PortalStrict`（同原版 `ParticleLights` 策略，室内墙体穿墙边界维持现状）。
- 注：`1-26-1` 仅覆盖主粒子池形态；无主池的 `SourceHistory` Ribbon 受光需求已在后续 `1-51-0` / `1-52-0` 接收链路与双桶 3D 代理中补齐。
- VR、多发射器极限压力下的 GPU 耗时基准仍未单独实测。

---

## 5. 全 6 形态粒子光接收收编（`1-51-0`）与 F3 3D 光照代理 Phase 1（`1-52-0`，2026-12-09 实机验收落档）

### 5.1 实机验收与崩溃排查闭合

- **首版试跑崩溃与核查（`crash-2026-12-08-23-48-46.log`）**：用户在首次实机验证读档时触发 `d3d11.dll+010442E` 空/非法指针 CTD（`EXCEPTION_ACCESS_VIOLATION`，`RAX = 0x0`，`RBP = 0x7B = 123`，`GPUParticlesMesh::NativeSurface::BindGeometry` 绑定 `t123`）。
- **重打包修复后实机结果**：部署 `GPUParticles-1-52-0-F3-LightProxy-Phase1-Delta.zip` 后，用户于 **2026-12-09** 回报 **`通过,落档`**。

### 5.2 修复项汇总（`1-52-0` 修正版）

| 问题 / 隐患 | 根因定位 | 处置（已编译并合入交付包） |
|---|---|---|
| **读档 / Mesh 绑定 `t123` CTD** | [`GPUParticlesMeshIntegration.h`](../../CommunityShaders/src/Features/GPUParticlesMeshIntegration.h#L811-L818) `PublishMeshPointInputs` 写 `point.resources[index] = views[index + 1]`，相对 `PrepareFrozenPointInputs` 传入的 9 槽 `frozen.srvs` 偏移 `+1`，将随后的 `frozen.sampler` 指针塞入 `point.resources[8]`（`t123`/`t68`） | 改为 `std::span<ID3D11ShaderResourceView* const, 9> views` 与 `views[index]`，编译期钉死 9 槽上界 |
| **无 Opaque Mesh 场景 Transparent Mesh 点光全灭** | [`GPUParticles.cpp`](../../CommunityShaders/src/Features/GPUParticles.cpp#L9770) `Draw()` 传 `publishMesh = false`，且 [`GPUParticlesPointLighting.h`](../../CommunityShaders/src/Features/GPUParticlesPointLighting.h#L103-L125) `canReuseFrozen` 未在 `ownersChanged` / 未发布时补发布 | `Draw()` 改传 `publishMesh = true`；`canReuseFrozen` 分支在 `ownersChanged || !TryReuseMeshPointInputs(...)` 时补调用 `PublishMeshPointInputs` |
| **`SourceHistory` Ribbon（`quota == 0`）不触发代理烘焙与点光输入** | `Draw()` 的 `accumulateProxyDemand` 与 `LegacyWantsPointLighting()` 动态分支均以 `quota > 0` 门控 | 改为按 `EmitterSortEntryCount(e)` / `(renderMode == Ribbon ? ribbonEntries : quota)` 判断活跃条目 |
| **`LinearLighting` 下 VS Seg C 亮 $\pi$ 倍过曝** | [`RenderVS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl#L259-L263) `enableLL && !isLinear` 分支漏乘 `0.318309886f`（$1/\pi$） | 统一 `enableLL` 下 `isLinear` 与 `!isLinear` 两支均乘 `0.318309886f` |
| **3 处局部光照细节漏网** | ① [`LightProxyBakeCS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/LightProxyBakeCS.hlsl#L169) Seg B `shadowIndex` 写死 `0xFFFFFFFFu`；② [`RibbonRender.hlsli`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonRender.hlsli#L192-L193) `ParticleChain` 仅读 `endpointA`；③ [`RenderPS.hlsl`](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl#L568-L576) 未对 `CrossBillboard`/平铺 `Ribbon` 关闭伪球面 `dirWrap` | ① Seg B 改为 `PointCluster.w + extraIdx`；② 按 `(vertexID & 2u) != 0u` 选择 `endpointB / endpointA`；③ 对 `GPUPARTICLES_CROSS_BILLBOARD` 与 `input.ribbonTile != 0u` 禁用伪球面 `dirWrap` |
| **WARP 探针与新 ABI 对齐** | `SceneLightOwner` 已扩为 16 B、`PublishMeshPointInputs` 改 9 槽 `span` | 更新 `particle_scene_light_reception_warp_probe.cpp`（16 B）、`particle_lighting_point_execution_probe.cpp` 与 `particle_light_proxy_warp_probe.cpp`（新增 Case 8 验证 Linear Seg C $1/\pi$） |

### 5.3 离线验证与最终交付身份（最后一次修改后实测）

- **C++ / 部署树 / 增量包**：
  - `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`
  - `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`
  - `tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`
  - `tools\cs-build-gpuparticles-addon.bat` → `ADDON_BUILD_EXIT=0`（`GPUPARTICLES_ADDON_DONE`）
- **FXC 着色器校验**（按阶段过滤验证）：
  - `PROXY_BAKE_`（4/4）、`RENDER_VS`（7/7）、`RENDER_PS`（8/8）、`CROSS_RENDER_VS`（3/3）、`RIBBON_`（52/52）均 `FAILED=0`
  - `tools\cs-check-shaders.bat --filter MESH_ --jobs 8`：`SHADER_CHECK_MATRIX=2160 SELECTED=1904 PARTIAL=1`，`planned=1904 COMPILED=1904 CACHE_HIT=0 FAILED=0`（其余 256 项非 `MESH_` 过滤变体未在该次过滤命令中重跑）
- **WARP / CPU 回归探针**：
  - `particle_lighting_point_execution_probe`：`POINT_EXECUTION_CHECKS=13 POINT_EXECUTION_FAILED=0 DEBUG_WARNINGS_ERRORS=0`
  - `particle_light_proxy_warp_probe`：`PROXY_WARP_CHECKS=19 PROXY_WARP_FAILED=0 DEBUG_WARNINGS_ERRORS=0`
  - `particle_scene_light_reception_warp_probe`：`PARTICLE_SCENE_LIGHT_RECEPTION_WARP_PROBE=PASS`（`RECEPTION_EXIT=0`）
  - 注：`run_mesh_shadow_budget_probe.ps1` 同步更新了 mock 签名与 `inputViews[9]{}`，但因该 `1-20-x` 独立 mock 夹具缺少基线字段 `dynamicRenderParticipants` 与 `MeshSharedSurfaceBytes` 编译失败（既有基线缺口，非本次引入）。

| 交付增量包 | 字节数 | SHA-256 | 包含内容 |
|---|---|---|---|
| `GPUParticles-1-52-0-F3-LightProxy-Phase1-Delta.zip` | 6,026,439 | `F5E2F5976BE2130B1C75867A64EFC26F108383569B128980B441CDA03767D734` | 17 个运行期变更文件（`CommunityShaders.dll`、`GPUParticles.ini`、`default.ini` 及 14 个 `.hlsl`/`.hlsli`，源码 ↔ `aio` ↔ `gpuparticles-addon` 三端 SHA-256 一致） |

### 5.4 保留边界（`1-52-0` Phase 1）

- **Phase 2 延后项**：`SceneProxy3D` 历史帧时域重投影平滑、以及面向超大过绘局部自定义通道的 `LocalLightAtlas3D` 仍属后续规划，尚未实施。
- **性能与兼容性边界**：本次验收确认当前用户已测环境下的功能、崩溃修复与视觉行为正常；VR 立体视口、极限分辨率 GPU 耗时矩阵、多通道压测与 `PortalStrict` 室内墙体遮断均不扩验。

设计文档回链：[F3 扩展四层代理架构](../design/particle-light-proxy-architecture.md) ／ [F3 粒子照亮环境设计](../design/particle-scene-lighting.md) ／ [粒子光照设计](../design/particle-lighting.md) ／ [问题总账](./README.md)。
