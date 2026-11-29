# L4 场景与粒子双端消费 Implementation Plan

> 状态更新（2026-11-11）：当前用户已测环境阴影视觉验收完成，回报与证据见[实机记录](../issues/l4-transmittance-shadows.md)；不扩为 GPU性能、VR 或全部恢复路径已通过。后文保留实施合同及历史离线记录。

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans task-by-task. Steps use checkbox syntax. 用户于2026-11-06明确选择“一次覆盖场景各类材质＋粒子方向光”，随后要求“执行”；不再询问是否只接地面或执行方式。

**Goal:** 将阶段B的真实同帧透射场接入所有适用的太阳方向光路径，保持环境光、自发光、局部光及原生不透明阴影基线。

**Architecture:** GPUParticles继续唯一持有Producer与共享atlas。新增独立默认关闭的持久化L4设置，不再由诊断模式决定生产资格。每个实际消费pass重新严格查询本帧物理/光矩阵身份，将320B只读消费常量与原prefix借用到保留槽；无发布绑定空资源。公共HLSL只返回深度相关T，材质各自将其乘到方向直射项一次。自定义pass恢复所有新增槽位，不能依赖上一个pass残留。

**Tech Stack:** 现有C++23/D3D11/SM5、fxc、cl/WARP、PowerShell回归包装器；不增加依赖。

## Global Constraints

- 工作仅在 `D:\Documents\SSEMod\NewMod\`；根extern只读，不修改、不单独编译。不部署、不动MO2、不启动游戏、不读取范围外日志。
- 使用已有授权工作副本，不另建外部worktree；保留全部既有未提交修改和用户截图删除，不commit/push/reset/clean。精确ZIP基线不是git HEAD。
- 阶段B纹理仍两张R32_FLOAT、共32MiB逻辑API存活大小；共享唯一128MiB密度atlas。不增加历史/预览/场景复制纹理。
- ParticleData64B、EmitterRenderData272B、阶段B Constants304B保持不变。独立消费CB为Constants304B加uint4控制16B，共320B。
- 不增加粒子/像素GPU读回、PS UAV、Flush/fence、逐帧日志/编译/分配/资产重读。按身份缓存CPU常量上传，不逐draw Map。
- 新L4总开关默认false，沿既有Settings JSON保存/加载；诊断保持session-only默认Off。生产条件=有效Early且(L4总开关或诊断非Off)；诊断Off不能关掉已启用的实际场景遮光。
- 关闭、无有效发布、错误/缺失资源、室内、无太阳、旧帧/旧矩阵/旧世代、光空间越界均T=1。不得消费上帧旧场，不得重复模拟或撤销核心发布。
- C++场景绑定与HLSL保留槽固定t126/b13，现有源码未发现占用；实施前再扫描所有适用stage及动态绑定。消费覆盖VS/PS/CS实际需要的stage；自定义pass必须RAII恢复。
- 绝对世界坐标进入生产矩阵。CS材质相机相对坐标必须加该pass实际CameraPosAdjust一次；不能用主相机覆盖反射/其他视图偏移。
- 只乘方向直射分量一次，包含该材质实际太阳漫反射、镜面/透射；不乘最终framebuffer，不乘环境/IBL/发光/局部光。不改原生阴影/VSM深度。
- 单级联采用 texel-center 对齐的四邻点光学厚度双线性重建，再一次 exp；详见[生产重建约定](l4-transmittance-production-plan.md#22-分层与查询)。跨级联仍混合 T，不混 tau。近、远级联各自用固定 4 XY texel／1 depth bin 的 smoothstep 边带：`farFade = lerp(1, farT, farWeight)`，near 有效时输出 `lerp(farFade, nearT, nearWeight)`，否则输出 farFade；无效场按中性处理。因此非嵌套的 near-only、far-only 及最外覆盖退出也连续退场；满权重端点直接返回原 T，避免 `lerp(1, tinyT, 1)` 的浮点抵消，内部值不变。实际覆盖外返回中性，禁止把越界 receiver clamp 到边缘形成拖尾；域内邻点索引的 clamp 不等于扩域。边带会减弱阴影，不补回域外投影，不提高 32 层的物理精度；层内近似误差仍单列，不宣称任意接收点精确前方 T=1 或完整体积自阴影。
- 范围含Lighting各适用分支、草/树/LOD、Effect、水和引擎Particle等实际太阳路径；天空/纯自发光/环境复合等没有独立太阳直射分量的路径应有证据列为不适用，不能静默漏掉适用路径。GPUParticles Sprite/Volume保持既有粒子中心受光粒度。
- 不做F3、局部灯光投影、流体/碰撞、跨Sprite/Volume互排或精细体积自阴影；不改默认emitter/资源预算/OpticalDepth默认值。
- 用户字符串T/TKEY；资源Util::SetResourceName；目标feature版本1-18-0，CMake VERSION不改；CRLF/LF保持。

---

## 现状与精确基线

阶段B离线31组/48shader、主构建和AIO通过；用户已确认Off、室外模式/级联/层及receiver0/1有反应。恢复链、GPU性能及VR仍无完整实机验收，不能因本轮接入自动升级为已测。

本计划构建记录目录为 `CommunityShaders/build/ALL/l4-consumption/`。`baseline-1-17-0-before-stage-c.zip`与`baseline-manifest.json`已在写代码前保存691个源码/shader/脚本/配置及相关文档，CRC和当前输入字节一致。保持阶段B报告与发布包不动。本次源码delta按此基线生成。

## Task 1：同帧消费发布、控制与公共查询

**Files:** 新建 `src/Features/GPUParticlesTransmittanceConsumer.h`、`package/Shaders/Common/GPUParticlesTransmittance.hlsli`；修改 `src/Features/GPUParticles.{h,cpp}`、`src/State.cpp`、必要的 `src/Hooks.cpp`（仅实际compute绑定）、专项 `tools/gpuparticles-regression/transmittance_consumer_probe.cpp`、`run_transmittance_consumer_probe.ps1`。若旧提取夹具因真实入口新增API而需要更新，仅做最小适配并保留旧断言。

**Interfaces（冻结合同）:** C++公开 `void GPUParticles::BindTransmittanceForScene()` 对当前context实际消费stage绑定t126/b13；`Settings::DirectionalTransmittance`为bool默认false。只读HLSL函数 `float GPUParticlesTransmittanceAtWorldPosition(float3 positionAbsoluteWS)` 与 `bool GPUParticlesTransmittanceIsEnabled()`，入口永远存在，不依赖feature宏；常量布局与320B C++匹配。GPU全局名使用 `GPUParticlesTransmittance`前缀避免与b3生产块冲突。该header不依赖feature目录；缺少GPUParticles安装时核心shader仍能编译并返回中性。阶段B Query本身继续严格，修改的只是“是否有消费者请求”的判定。不要将历史GUI事实当GPU授权。

- [x] 精确阶段B行为RED已可编译复现；新实际Early在总On/诊断Off仍生产，根Query严格，实际Settings默认false与JSON往返通过，关闭/旧帧/失败中性；不是字符串断言。
- [x] 独立320B按所有offset static_assert，DYNAMIC+CPU_ACCESS_WRITE；真实CreateBuffer/Map错误锁存、本消费者关闭及显式恢复通过，异常不逃主路径。
- [x] 每次Bind重新核对真实frame/identity/light；同publication重复及valid→neutral→valid均不重复Map，新publication一次。解绑资格与纯CPU上传缓存分离。
- [x] State dirty-state与真实引擎compute dispatch已接，shaderCache开关、未loaded、Map/Stats/HideSky等中性；失效/重建前解除consumer与所有活动守卫旧own引用。Effects11/EHF独立custompass调用仍留Task2B，不由此宣称已接。
- [x] 粒子Draw/诊断及compute守卫均owner-aware并在退出真实重验；撤销后不恢复旧own授权，foreign槽保持原状。每帧Reset只轻量失效，不释放/编译/分配；显式资源/缓存链才解失败锁存。
- [x] B/C查询复用无资源声明的Common/GPUParticlesTransmittanceQuery.hlsli；保持scale/fraction/cap80，绝对位置与两级联覆盖、4XY texel/1层过渡T混合、有限/越界中性。
- [x] 实际公共VS/PS/CS编译创建及WARP数值覆盖T1/.5/.25、坐标/方向/正反深度/级联连续/无效配置、slot恢复；实际消费GREEN与9个可编译行为负对照通过。旧生产GREEN与15负对照保留通过；未冒称材质BRDF已执行。
- [x] 12文件最终SHA/rawZIP/CRC由父核对。首次审查的编译命名冲突、旧guard恢复、重复Map三finding在fix1闭合，独立scoped Spec/Quality PASS；父实际DLL日志task-1-parent-build-round1.log:42 TASK_BUILD_EXIT=0。冻结698项精确基线后进入Task2A。

## Task 2：全材质与粒子方向项接入

**Files / serial ownership:** Task2A独占 `package/Shaders/{Lighting,RunGrass,DistantTree,Effect,Water,Particle}.hlsl`、`package/Shaders/Common/ShadowSampling.hlsli`、`features/GPUParticles/Shaders/GPUParticles/ParticleDirectionalLighting.hlsli`及新增surface probe/runner；Task2B独占 `package/Shaders/ISVolumetricLightingGenerateCS.hlsl`、Effects11的Raymarch/ApplyVolumetricRaysPS、EHF的VolumetricFogLightScatteringCS/ExponentialHeightFog.hlsli及相应Effects11.cpp/ExponentialHeightFog.cpp自定义绑定点和独立scattering probe/runner。两组串行，均不可修改Task1的公共接口文件；若需改API由父协调，不能各自补一份query。必要的VolumePS中心helper调用调整归Task2A，原光学积分不改。

**Consumes:** `Common/GPUParticlesTransmittance.hlsli` 和 `GPUParticlesTransmittanceAtWorldPosition(float3 absoluteWS)`；t126/b13由Task1每pass绑定。无效场中性，不假设旧slot内容。

**Task2A分项结果：** 8个产品shader已接入，17个源码/fixture/runner候选文件冻结，父SHA/CRC与Task1十二文件保护检查通过；独立Spec/Quality审查通过。39个消费fixture由完整生产PS函数wrapper/真实采样函数/粒子共享受光函数构成，不冒称39个未经wrapper的root draw；131项真实生产根编译和8个行为负对照通过。正式L3A GPU/nosky各84、availability16416、transition15零失败；未注册legacy IBL脚本既存缺host，已恢复本轮改动并保留失败事实，不补造oracle、不称通过。父35组全回归含旧注入已逐项通过，ALL_REGRESSIONS_FAILED=0；Task1/表面产品SHA及698项完整恢复核对通过（仅父en/plan/run_all合法整合差异），空间散射前精确快照703项CRC/currentbytes已保存。Task2B后续fix1已完成并获双路复审通过，实施项见下列勾选与当前执行状态；用户选择的原体积雾时间降噪已保留，动态阴影可能拖尾的边界不变。最终36组门禁和交付不由本节代替。

- [x] 已审计真实太阳分量、世界坐标来源与PS/VS/CS stage；精确旧shader可编译执行RED与真实消费测试验证T=.5只衰减太阳项。完整生产函数wrapper、真实入口dispatch与仅编译根的证据层级在各任务报告中区分，不冒称全部未经wrapper的root draw。
- [x] 每条适用太阳路径接一次T；Lighting共享太阳漫反射/镜面/透射在分叉前接，避免GBuffer/Deferred重复消费。
- [x] 独立水面太阳反射、草/远树、Effect可分离方向光和引擎Particle适用路径已接；无有限接收点的艺术天空与已有受光颜色复合明确排除，不整体乘VertexColor或猜主视图位置。
- [x] GPUParticles使用绝对粒子中心，保留L3a/L3b光源及原ShadowStrength语义；Volume密度、自发光和环境公式不变，仍非精细体积自阴影。
- [x] 实际shader根相关宏矩阵及消费数值测试通过，覆盖Off、单次太阳衰减、原生阴影和非零cameraAdjust。Task2B fix1补齐非恒定场与正负falloff参考、真实失败输出及奇数深度全体素调度等价证据。
- [x] Task2A与Task2B fix1正向/负对照、源字节/换行、diff/report已冻结并独立Spec/Quality通过；父再次核对三个任务48项源码SHA及Task2B 79项ZIP。最终跨任务集成只读审查亦通过，无确认缺陷；不代表后续最终门禁或实机完成。

## Task 3：整合门禁、文档和交付

**Files:** 父拥有 `tools/cs-check-shaders.bat`、`run_all_regressions.ps1`、feature ini/en.json、docs目录、版本与最终构建/包脚本。Task2审计表/测试清单回填本计划，不与写者冲突。

- [x] 新回归及真实材质编译矩阵已注册：最终36组含旧31组；Task2A真实根131组合、Task2B真实根49组合在专项中检查，不将GPUParticles全局48项冒称全部消费者覆盖。
- [x] 最终批次主构建TASK_BUILD_EXIT=0、36组唯一PASS/ALL_REGRESSIONS_FAILED=0、48项真实shader名称EXIT全0。旧X4000保留披露，不称shader零警告。
- [x] i18n提取与check/orphans/sort、diff检查完成；完整回归注入后源码恢复、冻结SHA和prepare/AIO字节核对通过。本批次七项固定命令的源码/日志/DLL/AIO摘要已seal；首次封印因注册表对齐空格解析失败的证据保留，修复后完整重跑通过，未补写旧receipt。
- [x] 最终跨任务只读审查Spec/Quality通过，无确认缺陷。候选运行增量52项、源码delta137项已生成并独立验收CRC、内部SHA、当前字节及路径安全；运行包不含emitter/缓存/test二进制。正式命名输出由同一sealed批次再次逐项核对，不代表部署或实机通过。
- [x] 下节列出开关名称、默认Off及人工实机操作和预期，交付时由用户执行，不代跑。游戏、GPU性能及VR均未据离线门禁填写通过。

## 材质覆盖审计基线

| 路径 | 接入的太阳分量／不重复处理规则 |
|---|---|
| Lighting普通/地形/皮肤/毛发/近树/LOD/PBR | dirLightColor进入漫反射、镜面、coat、透射context之前乘一次；不只改detailedShadow |
| RunGrass三路 | TRUE_PBR、增强非PBR、原始非GRASS_LIGHTING各自dirLightColor，forward/deferred均验证 |
| DistantTree | forward/deferred的方向diffuse在ambient相加前；RENDER_DEPTH不接 |
| Effect | LIGHTING分离dirColor；非LIGHTING特例8tap按真实样本乘T。原HasDirectionalShadows关闭不能阻止L4 |
| Water | 路径过滤的方向diffuse与水面实际位置太阳镜面分开；已受光refraction framebuffer、IBL及点光specular不二次乘 |
| 引擎Particle | 独立dirLightColor，逆VP重建的相对坐标加本pass偏移；cubemap未受光特例不压暗 |
| GPUParticles Sprite/Volume | 共享绝对粒子中心方向项；Lit=0、环境、点光、自发光不变，不声称逐积分点自阴影 |
| 引擎体积光CS | 每个散射样本的shadowContribution独立乘T，不依赖Terrain/Cloud define，不sqrt(T) |
| Effects11光柱 | 沿视线太阳散射与IBL分离，不能乘同一个旧scalar；保留原terrain/cloud shadow平方但T本身不平方 |
| EHF体积雾／解析雾 | froxel只改directionalScattering；解析太阳散射需有效路径积分近似，不能用终点T冒充整条视线，opacity/sky/local/emissive不变 |
| Sky | 背景太阳盘和无有限接收点的云边缘艺术sunPhase明确排除，不代表实现天空体积遮光 |
| DeferredComposite/SSS | 已受光颜色的环境复合／扩散，无独立新太阳项，不再乘T |

## 空间散射实施约定

只读数学预审确认以下方案可在零新增纹理约束下实现，但不是精确复现旧空间滤波：

- Effects11保留旧模糊散射系数B给IBL。Apply端按原16段、t²分布、消光和nativeTerrain/Cloud平方重积分当前射线S及太阳损失D=Σw·nativeShadow²·(1−T)，太阳系数改为B·(1−saturate(D/S))，S=0时不扣。T=1时D=0，恒定T=.5时太阳减半；不能直接B−D截零，也不能把T平方。此为“旧模糊基线×当前射线遮挡率”有界近似，不声称与旧双向blur后的真实太阳积分一致；额外16组全分辨率路径查询成本需要实测。
- EHF解析雾只对原排除距离之后的有效解析段计算16段太阳损失率。段权重使用原高度指数积分对应的Q(u_j)−Q(u_{j+1})，查询段中点T，仅缩放directionalInscattering，不改opacity、环境/动态cubemap、局部光或emissive。F接近0走Taylor/稳定极限；零长度/零权重/新计算非有限回退原太阳项。原volumetricEndDistance排除不变，避免和froxel段重复。
- EHF froxel源项乘T，不给已积分最终颜色再乘T。用户于2026-11-06明确选择**保留原时间降噪，接受动态阴影可能拖尾**：正常连续有效帧沿用原historyWeight/采样设置；开启/关闭L4、重载/重建、场失效及不连续帧时撤销相关雾历史，恢复后第一帧重新建立。只保存纯CPU历史资格键，不缓存旧Field/COM，不新建历史纹理。不可把每帧变化的frame/material/light提交计数当重置键，否则等于暗中持续关闭降噪；使用稳定资源/核心/资产身份与实际授权状态。此前持续停历史草案已被此用户决定取代。当前透射查询仍严格同帧；颜色历史响应滞后是明确接受的时间滤波边界，不能宣称性能不变。
- Sky背景太阳盘与云边缘艺术项明确不作为有限场景接收点；DeferredComposite/SSS不重复衰减。

## CS 公共阴影入口收敛（行为不变重构）

用户已确认优先复用 CS 的方向。本轮只收敛消费接口，不改变体积场生产、投影覆盖、重建或视觉质量契约；不将 API 迁移作为截图硬边修复。

**公共接口：**现有 `Common/ShadowSampling.hlsli` 提供 `ShadowSampling::GetVolumeTransmittance(float3 positionAbsoluteWS)`、`GetWorldShadowWithVolume(float3 positionWS, float3 offset)` 和 `GetLightingShadowWithVolume(float3 positionWS, float3 positionAbsoluteWS, out float detailedShadow)`；两个 `positionWS` 参数沿用 CS 相机相对坐标，`positionAbsoluteWS` 为原始绝对位置。

**接口边界：**上述 T-only 查询及 World/Lighting 组合均为显式 opt-in；已有 `GetWorldShadow`、`GetLightingShadow` 继续 native-only。T-only 适配必须使用绝对世界位置，底层仍复用现有 `GPUParticlesTransmittanceAtWorldPosition`，不复制任何 τ 查询数学。World 组合保留相对位置与本 pass 的 offset；Lighting 组合须同时保留 native 的相对位置和原始绝对位置，不能为粒子中心先减后加相机偏移后再作为 T 的输入。`detailedShadow` 与 3D 路径 `surfaceShadow` 保持 native-only。

**最小实施步骤：**

1. 冻结八个待迁移 shader/include，以及 L4 两公共查询、生产/发布/绑定、producer shader 和散射路径的 SHA。先用真实 WARP 表面夹具记录当前行为，并以可编译负对照验证测试能拒绝错误偏移、漏 T、双乘 T、环境污染、错误原生门控和水面采样点。
2. 新增公共薄适配，先写针对真实资源和字面期望的接口测试（T=1/.5/.25、无效场、native On/Off、相机大偏移、极小 T）；确认旧版缺失接口或故障行为的 RED，再实现。禁止仅用函数名/源码字符串断言通过。
3. 迁移 Lighting、三路 Grass、两路 DistantTree、Effect、Water、引擎 Particle 和 GPU 粒子共享方向受光。相邻的 native×T 才使用组合函数；存在条件或运算隔离的分支使用公共 T-only 适配，避免移动原乘法位置、激活原先关闭的 native 路径。`Get3DFilteredShadow` 保留两个 bool、逐采样点位置和 native-only 输出。
4. Effects11、EHF、引擎体积光继续使用当前轻量 T-only 查询、专用积分及 native 的平方/开平方处理，不为了统一命名修改其权重、IBL或时间降噪。C++、t126/b13、32 MiB 场/128 MiB atlas、GS→PS float4、版本和 stage 集合均不变。
5. 在新私有证据目录执行 baseline/candidate 数值对照、接口字面期望、实际编译 mutation 拒绝和全部根 shader 编译。producer/完整场及受保护源码保持；消费数值沿用现有容差，不声称消费 DXBC 必须逐位相同。不得新增 Query/X4714 等诊断；既有诊断单独披露。独立复审后精确复制八个改动 shader 并核对 AIO 与 ZIP；标准门禁受阻时明确报告，不能把替代流程写成标准 build/prepare 成功。

**验收：**L4 Off 保留 native 行为；L4 On 仅在太阳项乘一次 T，T=.5 不变成 .25 或 sqrt(.5)；VSM feature Off 不得禁用 L4；环境/IBL/局部光不变；Water/Effect native 门控、输出与原样本位置不变；失效场中性且不恢复旧发布；旧 τ 数学、预算与粒子中心受光不变。实机/性能仍交用户执行，纯接口重构不要求用户单独进行一轮长重编。

## 用户实机验收草案（正式包交付后执行）

1. 在已有完整安装上应用最终运行增量，保留emitter/纹理/gpvol；本轮改动包括核心与其他feature shader，不能只换DLL。目标GPUParticles1-18-0。现有Feature::ValidateCache会比较已加载feature版本；升级可触发整套旧缓存失效并重编译，首次加载耗时不当成稳定GPU成本。
2. 新开关 `Directional transmittance shadows (L4)` 默认关闭；诊断模式保持Off，应保持原画面。开启总开关后无需开启诊断也应生产并消费场；只开诊断、总开关关闭时仍不应改变正常场景受光。
3. 室外用已有静态Volume和沿光向充分分离的前/后接收面，观察后方方向光衰减、前方保持；32层内近似边界保留，不能把任意同层薄前沿误差宣称已消除。切回总Off应撤销新遮光，室内/无有效场不额外变暗。
4. 分别观察地形/普通物体、皮肤/植被/草/远树、受光Effect、水体方向色/水面太阳镜面及原生/GPUParticles。实际太阳分量受影响，环境/IBL、点光镜面/发光不应整体被乘暗；GPU粒子ShadowStrength0或Lit0保持作者既有含义。无太阳项的天空背景/纯发光特例、DeferredComposite/SSS后处理不二次衰减。反射等视图若无严格当前发布则中性，不能拿旧场强行补。
5. 确认暂停静态显示、移动相机/节点、出生消散、Reload/清cache、室内外与级联边界、屏外caster等路径，无上一资源世代残影；报告具体操作和GUI身份/状态，不用诊断预览移动单独判断世界漂移。
6. 启用现有体积雾/光柱的用户再检查各自太阳散射（agent不代改实机设置）。用户选择保留原时间降噪：运动时雾颜色的遮光允许拖尾；总开关切换、重载或场失效后应撤销相关雾历史，恢复第一帧重建，再按原权重继续降噪。此历史颜色滞后不等于消费旧透射Field。
7. 记录暖机后生产及各受影响材质/散射pass GPU耗时和异常截图；消费者采样成本在原pass内，不只看GPUParticles生产zone。未测性能/VR不填写通过；全屏帧率不能替代分项成本记录。

以上保留为完整人工验证清单，不代表全部项目均已逐项执行。用户于 2026-11-11 确认本次阴影视觉正确，具体范围见[实机记录](../issues/l4-transmittance-shadows.md)；GPU性能、VR及未逐项回报的路径仍不扩验。agent 不代跑游戏或部署。

## 阶段 C 初次交付的历史离线记录

Task1/fix1及Task2A表面/粒子实现均已独立Spec/Quality审查通过；父真实DLL、当时48项全局shader、完整35组回归含旧注入及源码恢复核对通过，空间散射前703项精确基线已冻结。用户已选择保留原雾时间降噪并接受动态遮光拖尾。Task2B初版审查未通过，fix1已修复失败输出撤销、编译失败锁存，并补非零falloff空间参考及LightScattering线程/实际dispatch等价证据；19个源码文件与79项审查ZIP已冻结，父CRC/SHA/currentbytes和Task1/2A保护核对通过，双路独立复审与最终跨任务集成只读审查均Spec/Quality通过，无确认缺陷；父fix1 DLL日志task-2b-parent-build-fix1.log:52确认TASK_BUILD_EXIT=0，未检出error/warning行。最终门禁批次七项均完成并seal：36组回归、主DLL、prepare/AIO、i18n、diff与48项shader全部通过，源码注入完整恢复。打包脚本经真实输入缺陷修复，父28项普通/优化测试与7项负对照通过，定点独立复审通过；旧失败封印批次原样保留，修复后从36组完整重跑，不复用旧记录。候选运行包52项/源码delta137项已独立验收，931项源码输入、390项产物及7receipt与seal一致。正式文件名为GPUParticles-Update-1-18-0-L4-consumption.zip与GPUParticles-source-delta-1-18-0.zip，由同一sealed批次生成并复核后提供；源码包是相对精确pre-C基线的delta，不是独立完整fork。不代表已部署/实机/VR/性能通过。按已确认范围连续执行；阶段B质量边界继续保留。
