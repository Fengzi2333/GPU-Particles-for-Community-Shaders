# Anchor

- 更新于 2026-11-27 15:03（UTC+8）。仓库 `D:\Documents\SSEMod\NewMod\`，`master`，HEAD `1d0e34c070707886f8758b7ca2c10c3c3307903c`；Community Shaders fork 1.9.0，GPUParticles 配置实际为 `1-25-0`。版本源：`CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini:[Info] Version`。
- 写入前执行了 `git status -s`、`git diff --stat`，另查分支、HEAD 和暂存统计。无暂存差异；未暂存跟踪项共 141 文件，+6332/-1594，另有大量未跟踪源码、测试及 `CommunityShaders/dist.previous.*`。这些不是本轮交接改动；不重置、不清理、不提交。跟踪项中已有一张历史 Temp 截图被删除，不是当前问题。
- 待接手时先按 [AGENTS.md](AGENTS.md) 运行 `git status`、`git diff`；以磁盘为准。遵循 [fork 约定](CommunityShaders/.claude/CLAUDE.md)，保留原行尾。仅在此工作区工作，`extern` 只读；不动 MO2、mod 排序、游戏目录或部署，不启动游戏。只在用户要求查日志时，才读指定 `D:\Documents\My Games\Skyrim Special Edition\SKSE\CommunityShaders.log` 的相关内容；本次未读。
- 两个 ZIP 本次重新核对了 SHA-256。目录均为 `CommunityShaders/build/ALL/gpuparticles-addon/`，不是部署目录，不能据此断定用户安装逐字节相同。
  - 当前候选 `GPUParticles-1-25-0-Native-Sun-Shadow.zip`，5,921,610 字节，`88E027743F474C108E0CCBA17B5A4745D5B7EB4DF0CA7E225EEE5AC73BCEC5E1`。
  - 可恢复旧行为的 `GPUParticles-1-24-0-L4-Universal.zip`，5,992,346 字节，`7A9E2BECDCA7BCBDDDDDB703E00F81281B843787C7EC328BCB82C1DB0A7B1EF1`。需整套匹配 DLL/feature INI/shaders，不混用。仅告知恢复方案，未知用户是否回滚。

# Goal

- 原要求：开启 `[Shadow] CastShadows = On` 的 `BlendMode=Opaque` Mesh 以真实索引三角形进入原生太阳深度阴影，完全退出 L4；半透明 Mesh 与 Volume 保持原路径。旧 1.24.0 实机有低分辨率影，归因于 256×256 透射网格（雕像在近级联约 5 格），不是屏幕分辨率。
- 当前未闭合的回归：用户在 1.25.0 实机报告 L4 诊断画面不替换，原先低分辨率影消失，也未观察到预期的原生地面投影。要分开定位正常的 L4 分流／误导性空场提示，与原生写入究竟在 GPU 深度还是遮罩消费环节失效。**不能把 CPU 回执或上一轮离线通过当成实机生效。**
- 最新用户要求仅「写交接」，本轮只生成此文件；上一轮只核对截图和源码，未修复或变更安装。实现新修复须以明确的接手请求为准。

# Decisions & Dead Ends

- 1.25.0 移除了 1.24.0 的 Opaque 固定 `τ=80` 做法，CPU 构包和 L4 shader 均拒绝旧 opaque 位。原生由逐发射器 `CastShadows` 控制，与 L4 总开关独立；该开关不应改变显示、`Lit`、接收或 `DepthTest`。不能以修诊断为由偷偷恢复 Opaque L4、放大场、重复衰减，或用包围盒/球代替 Mesh。
- 半透明仍用 `[Material] OpticalDepthTexture` 的线性 R 或 `OpticalDepth` 常量乘生命周期 alpha；不套显示透明度、雾、近淡出。Volume 用真实三维密度；L4 scratch / prefix 各含两级联，每级联 256×256×32，R32_FLOAT 共 32 MiB，太阳项一次组合；局部灯和 F3 不在范围。
- 复用一次 Early 核心更新；仅有原生 caster 才提前，物理输入和 L4 仍在主阴影后发布。保留帧/世代拒收、不扩 `ParticleData` 64B / `EmitterData` 304B / `EmitterRenderData` 272B，正常路径不加同步读回。
- 原生选定同一主太阳、实时绑定的 DSV 与 renderer 表严格匹配、同一物理 mip/slice 的本轮清图及前向比较。原生拷贝前用完有界重试，禁止拷贝后给源补写；只从同目标真实 Utility draw 记录 near-clamp，否则沿用硬件裁剪。已删除 accumulator 推测式兜底，不用最后一个 DSV 猜切片。不强清引擎图，不写未刷新级联，不保证引擎将来复用时无残影。VR 的原生分支未启用且无 L4 兜底。
- C++ 首轮 `tools\cs-build-task.bat` 失败：`GPUParticlesSunShadowRuntime.h` 的 `C4389: '!=': 有符号/无符号不匹配`（`/WX` → `C2220`）；已显式统一目标类型。后续构建曾报 `C2446: '==': 无法将 'RE::BSGraphics::BSShaderAccumulator *' 转换为 'RE::BSShaderAccumulator *'`；最终删除整个 accumulator 兜底。最新 AIO 重编了最终源码并通过，不是失败包。
- 全矩阵 `& .\tools\cs-check-shaders.bat --jobs 8` 无输出、未见 FXC 子进程而取消，单阶段批处理 `& .\tools\cs-check-shaders.bat --filter MESH_SUN_SHADOW --jobs 2` 同样取消。**没有 2127 项全矩阵通过结论**；下面的直接 Python 门禁是另一轮成功的局部运行。
- 初次抽取旧帧宿主 `& .\tools\gpuparticles-regression\run_particle_frame_lifecycle_probe.ps1 -BuildDirectory .\CommunityShaders\build\ALL\mesh-sun-shadow\regression\lifecycle-v1` 报 `C2065: “quotaCapacity”: 未声明的标识符`，另缺原生输入/碰撞类型，属夹具落后，非核心数值失败。
- 初次旧 Volume 聚合 `& .\tools\gpuparticles-regression\run_all_regressions.ps1 -Isolated -OutputDirectory 'D:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\mesh-20261114\legacy-regression01\mesh-sun-shadow-volume01' -Probe @('transmittance-inputs','transmittance-production','transmittance-consumer')` 退出 3：`FAIL: post-shadow boundary publishes physical and L4 exactly once`（输入夹具误用空桩计数）；消费/生产报 `C2839` 及 `C2039: "receipt": 不是 "std::shared_ptr<void>" 的成员`。修复的是测试宿主，保留原断言；随后按下段复跑。Volume 负对照单次上限 540s 只完成 6/15，另外 9 个分片跑完，不称一次全绿。

# Verified State

**用户实机（2026-11-27，两张 14:40:58、14:42:04 截图）：**

- SE 1.5.97，AMD RX 6750 XT，D3D12 swap chain inactive；面板为 GPU Particles v1.25.0，画面是雕像 Mesh 测试。两个截图都勾选 L4；第一张诊断 `Off`，第二张 `Transmittance T`。
- CPU 帧 20903 / 23845：`cascade calls 2`、`matching/fresh/submitted 0x3/0x3/0x3`、`draws 2`、最后 `1024×1024, mip 0, slice 1`；`Native mask bindings: directly matched cascades 0x3`。证明入围、CPU DrawInstanced 和 t3/t4 对应切片绑定，**不证明实际有效像素写入、实际采样或遮罩变暗**；没有同帧深度差或 receiver 样本。
- L4 两图均为 `Current Early physical/light inputs unavailable`、`no submission recorded`、`Allocated field ... bytes=0`。只测该不透明 caster 时符合不分配 L4 场的路径，`DrawTransmittanceDiagnostic` 没有场就直接返回。提示把“无合格投射源”和“输入未就绪”混在一起；截图没有证明整个 L4、半透明或 Volume 都故障，也不能断定其他发射器配置。

**生产源码入口（`路径:符号`）：**

- `CommunityShaders/src/Deferred.cpp:Deferred::Hooks::Main_RenderShadowMaps::thunk`、`CommunityShaders/src/EngineFixes/ShadowmapCascadeRasterizerFix.cpp:BSShadowDirectionalLight_RenderShadowmaps_RenderCascade::thunk`；`CommunityShaders/src/Hooks.cpp:ParticleShadowClearDepthStencilView`、`ObserveSurfaceShadowReceiverDraw`、`ParticleShadowCopySubresourceRegion`。生产窗口内投射，不在全局返回后盲画。
- `CommunityShaders/src/Features/GPUParticlesSunShadowRuntime.h:TrySubmit`、`BeforeCopy`、`CascadeScope::Finish`、`GPUParticles::ObserveMeshSunShadowSource`；`CommunityShaders/src/Features/GPUParticlesSunShadowDraw.h:Clears`、`MakeProjection`、`DepthPipeline`、`Draw`，含比较、偏移、状态恢复与 CPU 提交计数。
- `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshSunShadowVS.hlsl:main`、`MeshShadowGeometry.hlsli:MeshShadowVertex`。用 descriptor 绝对世界→UV/depth，经实际 DSV mip / viewport 还原 clip；未经游戏 GPU 写入证据，勿重猜矩阵或相机 b12。历史同点消费者投影对照见 [相机空间实机记录](docs/issues/camera-space-saga.md) 与 [光照参数核查](docs/design/lighting-parameter-audit.md)。
- `CommunityShaders/src/State.cpp:State::Draw` 中 Utility `RenderShadowmask` 的实际 t3/t4 入口，同时通往 Volumetric Shadows、EHF、Skylighting；`CommunityShaders/package/Shaders/Utility.hlsl:main` 是原生比较、分级和偏移。现有 `CommunityShaders/src/Features/GPUParticlesUtilityProbe.cpp:BeforeDraw` 是实际 Utility b2/b12 与源 SRV 的采样先例，不是 native Mesh 深度写入探针；先查其合约与可达门限。
- `CommunityShaders/src/Features/GPUParticles.cpp:EarlyPrepass`、`EnsureUpdatedForFrame`、`PreparePhysicalInputs`、`BuildTransmittanceInput`、`BuildTransmittanceSurfaceDraws`、`ProduceTransmittance`、`DrawTransmittanceDiagnostic`；`CommunityShaders/src/Features/GPUParticlesShadowRoute.h:Classify`。设计边界：[帧生命周期](docs/design/particle-frame-lifecycle.md)、[L4 投射](docs/design/l4-translucent-shadowing.md)、[Mesh](docs/design/mesh-particles.md)。Mesh 1.21.1 的不透明表面显示实机验收和旧 Volume L4 验收，不是这次原生投影的验收。

**实际离线检查（此前交付时；本轮不重跑）：**

- `& .\tools\cs-build-task.bat`、`& .\tools\cs-prepare-shaders.bat`、`& .\tools\cs-build-aio.bat`、`& .\tools\cs-build-gpuparticles-addon.bat --stage-only` 的对应退出标志为 0，`AUTO_PLUGIN_DEPLOYMENT=OFF`；最终用 `CommunityShaders/build/ALL/gpuparticles-addon.staging.6/` 封包。99 个条目 CRC 和逐项 SHA、Release DLL 和新 shader 字节一致；无活动 emitter INI。`python -B -m zipfile --test .\CommunityShaders\build\ALL\gpuparticles-addon\GPUParticles-1-25-0-Native-Sun-Shadow.zip` 返回 `Done testing`。
- 实际成功命令形态 `python -B -u .\tools\shader-check\shader_check.py --filter <marker> --jobs 8`，逐一传 `MESH_SUN_SHADOW_VS_EXIT`、`TRANSMITTANCE_`、`RENDER_`、`SORT_`、`SIMULATE_CS_EXIT`、`EMIT_CS_EXIT`、`CULL_CS_EXIT`，44/44 次编译退出 0，仅局部门禁。记录在 `CommunityShaders/build/ALL/shader-check/runs/`；新增 stage 和版本已登记，翻译提取 `--write` / `--check` 已跑。
- `& .\tools\gpuparticles-regression\run_mesh_sun_shadow_probe.ps1 -Run warp-final-track01`：从解压测试包运行，`CommunityShaders/build/ALL/mesh-sun-shadow/regression/warp-final-track01/execution.log`。物理 slice 2 / mip 1 深度 A=0.40625、B=0.7081802，空隙 1、原更近 0.25、其他子资源不变，覆盖错误帧/世代、原生比较和状态恢复，D3D11 零调试消息。不是用户游戏引擎 hook 或物理显卡的结果。
- `tools/gpuparticles-regression/run_transmittance_universal_probe.ps1`：`CommunityShaders/build/ALL/l4-universal/regression/l4-sun-depth-20261127-125440-306/execution.log` 共 49 个数值用例及独立 Cross VS 失败对照。旧 opaque 位单独不发布、混入不影响透明 Mesh（τ=ln 2，T=0.5），Volume/其他表面仍走原生产器。
- 修正后的 `run_particle_frame_lifecycle_probe.ps1` 正向及 3 个负对照、`run_transmittance_inputs_probe.ps1` 正向及 6 个负对照、`run_transmittance_consumer_probe.ps1` 正向及 9 个负对照、`run_transmittance_production_probe.ps1` 正向及分片合计 15 个负对照成功。生命周期夹具实际走预太阳核心与后置 L4 一次，Volume-only 夹具不仿造游戏的原生 Mesh；不要用旧聚合失败覆盖后续实跑事实。
- 最后源码复审闭合了严格 DSV 匹配、拷贝前封存、近裁剪来源三项；仍未证实的是实际 GPU 写入/接收、游戏内绕过刷新或空级联解绑、缓存残影与 GPU 耗时。未部署、未代跑实机、未读取日志。

# Immediate Next Step

1. 接手先比对上述 Anchor，并读 [L4 问题记录](docs/issues/l4-transmittance-shadows.md) 与 [Mesh 问题记录](docs/issues/mesh-particles.md)。不要让用户重做已经拿到 `0x3` 的 CPU 检查，也不要再改分辨率、偏移或光照开关猜根因。
2. 如获准修复，下一条新增证据应该是**同一帧、实际 DSV 的同一资源/mip/slice**上，Mesh draw 前后是否有投影覆盖内的深度变化，再对照原生 Utility 在同一接收点的投影、比较值（含 bias）、实际绑定和遮罩值。复用现有 Utility 探针合约；新读回应是一次按需、非阻塞、离开可写绑定后采样，不能变成每帧同步或修改场景阴影。无写入则查 GPU 实例/投影/裁剪/比较；有写入但无地面影才查后续覆盖/拷贝、切片、接收偏移和遮罩消费。必须报告采样没执行和数值测到零的区别。
3. L4 的空场提示可以独立修：分别报“本帧无合格 L4 投射源”“有投射源但 Early/太阳输入未就绪”“已有场可画”；不要为画诊断恢复 Opaque 写 τ，也不要把没有场当作半透明回归。若交付诊断，说明是否改变玩法、同轮构建并封包、检查能到达真实测量。用户负责游戏内一次复测：室外 L4 关时 Opaque 的真实轮廓随网格运动；`CastShadows=Off` 重载且原生级联刷新后影消失但 Mesh 仍在；L4 开时透明 Mesh 与 Volume 保持旧效果。缓存/VR/GPU 耗时不可由 WARP 推断。
