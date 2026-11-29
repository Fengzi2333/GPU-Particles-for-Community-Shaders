# Ribbon：点来源、连接身份与统一段渲染合同

> 状态：**候选实现与离线门禁完成，实机待用户验收**（2026-11-12，GPUParticles feature 1-19-0）。用户指令：“按这份合同落设计文档，然后对照文档实现代码”。当前候选 DLL/shader 已支持本文两种点来源与段渲染；未部署，不声明游戏、独显性能或 VR 通过。
> 工程默认值与窄接口由实现者收敛；不扩大 64B 主粒子结构，不改变旧配置与已验收 L4，不代部署、不代跑游戏、不操作 Git 索引。

## 1. 目标与边界

Ribbon 是连续点列展开的双面带状几何，不是发射位置形状、交叉片或真实三维密度。

范围内有两种明确的点来源，使用同一套连接、几何、UV、材质与透明排序消费层：

- **SourceHistory**：记录既有世界源／节点运动轨迹；历史点保留绝对世界位置，不追随节点或相机，不额外施加粒子物理。
- **ParticleChain**：按同一逻辑流的出生顺序连接现有模拟粒子；点继续接受原有速度、重力、阻力、寿命等模拟。

二者按发射器配置并存，不强行共用存储。每个发射器实例为独立流；不同实例不连接。发射器复制／节点换绑／资源重建必须产生新身份。

范围外：每粒子再拥有独立历史拖尾、Tube/Mesh、分叉、碰撞、样条拟合、物理绳索、透明 OIT、运动矢量、替换引擎条带、Ribbon 参与 L4 密度生产。保留 [Cross 合同](./cross-billboard.md)、[帧生命周期](./particle-frame-lifecycle.md)与 [L4 消费合同](./l4-transmittance-consumption-plan.md)。

## 2. CS 复用事实与最小扩展

| 已核对基础 | 事实 | 本项处理 |
|---|---|---|
| [ShaderCache](../../CommunityShaders/src/ShaderCache.cpp)、[Effect](../../CommunityShaders/package/Shaders/Effect.hlsl) | StripParticles 映射 STRIP_PARTICLES；Effect VS 变换已有输入顶点，没有在此生成点历史与连接 | 参考输入／UV语义，不伪称现成 GPU Ribbon producer |
| [BSStripPSysData](../../CommunityShaders/extern/CommonLibSSE-NG/include/RE/B/BSStripPSysData.h) | 类型定义含环形点缓冲、头尾、容量、寿命及未知字段 | 只读参考，不借用引擎存储、ABI 或未知算法 |
| [核心生命周期](./particle-frame-lifecycle.md) | Early 统一更新、每帧一次、frame/generation 发布、暂停冻结 | 直接复用；历史不能在 Draw／每视图回调推进 |
| [发射](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl)与[模拟](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl) | 自由槽不具备出生顺序，已有 spawnIndex 与源前后位置 | ParticleChain 复用主池和模拟，只补独立连接身份；不拿 slot/seed 当序号 |
| [排序](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortCommon.hlsli) | 32768 桶、中心至相机径向距离，非 view-Z、桶内不稳定 | 复用分桶、扫描与散射骨架；条目需能表示完整段 |
| [材质](./particle-material-inputs.md)、[受光](./particle-lighting.md) | 材质合成／贴图数组／软交界／雾已存在；当前主要以粒子中心采样，点光输出按主槽索引 | 复用公共计算，Ribbon 显式提供沿带位置／端点结果，不复制受光系统 |
| [Cross 资源事务](../../CommunityShaders/src/Features/GPUParticlesCrossRuntime.h) | Draw 前准备资源，失败局部隔离，资源世代配对 | 复用模式，不挪用 Cross 私有缓冲或状态字段 |

真正缺口是点来源、出生身份、断带、邻接、累计弧长、共享端点展开和段引用。遵循 [CS 优先复用原则](../../AGENTS.md#41-优先复用-community-shaders项目长期原则)。

## 3. 配置语义与兼容

`[Emitter] RenderMode = Ribbon` 显式启用；旧 Billboard/CrossBillboard/Volume 及缺省行为不变。Ribbon 专有配置集中在 `[Ribbon]`，不借用 Cross 的私有字段。

以下键名、默认值与范围于 2026-11-11 冻结；全部在 `[Ribbon]`，不新增全局 Settings 字段。单位为游戏世界单位、模拟秒、度。枚举大小写不敏感，数值必须完整解析；越界不是 clamp，按下文规则回退并告警。

| 键 | 默认 | 有效范围／消费语义 |
|---|---|---|
| PointSource | SourceHistory | SourceHistory / ParticleChain；每发射器实例独立流 |
| HistoryCapacity | 128 | 整数 [2,65536]；仅 SourceHistory；满时淘汰旧尾；临时头不占该容量 |
| SampleTime | 0.016666667 | 0 或 [0.0001,3600] 秒；0 关闭该阈值 |
| SampleDistance | 8 | 0 或 [0.001,1000000]；两阈值任一触发；不得同时为0，同时为0时二者一起回退默认 |
| MaxSamplesPerFrame | 16 | 整数 [1,256]；仅 SourceHistory；耗尽后跳过余路并断带，不积累债务 |
| Lifetime | 1 | [0.001,3600] 秒；仅 SourceHistory；ParticleChain 沿用主粒子 life/maxLife |
| BreakDistance | 512 | [0.001,1000000]；源单帧位移及候选连接端点距离超过此值断带 |
| Facing | Camera | Camera / World / Emitter；后两者将参考方向投影到端点切线法平面 |
| ReferenceDirection | 0,0,1 | 完整三个有限分量，各绝对值≤1000000、模长≥0.000001；归一化；Emitter 先乘完整节点旋转 |
| TwistAngle | 0 | [-360000,360000] 度；初相位，转换弧度后归约 |
| TwistSpeed | 0 | [-360000,360000] 度/秒；按模拟 dt 推进；暂停冻结 |
| WidthDriver | Age | Age / Length；复用既有 Size 四关键点，表示全宽，不新增宽度曲线 |
| ColorDriver | Age | Age / Length；复用既有 Color 四关键点 |
| UVMode | Stretch | Stretch / Tile；U 沿长度，V 沿带宽 |
| RepeatLength | 64 | [0.001,1000000]；Tile 的世界重复长度 |
| MaxSegmentLength | 64 | [0.001,1000000]；每段 n=ceil(长度/此值)，独立排序 n 个线性子段 |
| MaxSubdivisions | 16 | 整数 [1,64]；每原始边的固定表示预算；超过时断开该边并计数，不静默画长段 |
| JoinLimit | 2 | [1,8]；共享端点 miter 的最大半宽倍率 |

SourceHistory 不消费 `[Emission]` 速率/Burst、Shape 体积采样、粒子物理或主池 quota；其起点仍来自既有 Position/Follow/节点解析。ParticleChain 不消费 HistoryCapacity、SampleTime、SampleDistance、MaxSamplesPerFrame、Ribbon Lifetime；仍消费既有发射与模拟字段。显式提供不适用键时按配置世代警告一次，不改变另一来源的规则。Size/Color、Scale、材质、贴图、混合及深度设置仍使用原接口；SourceHistory 无主粒子随机 size/color 乘数，取1，不消耗旧 PRNG。Facing=Emitter 没有附着节点但使用静态世界源时采用单位姿态；声明依赖节点而节点不可用时停止采样，不回退原点或静态源。

缺字段使用文档缺省；非法标量／枚举／向量有限性、完整解析、上下限逐字段校验，告警后回退有效默认。不改变旧字段的校验合同。资源尺寸或总预算超硬边界时明确拒绝该 Ribbon 配置，不静默截短、改形态、改混合模式或误报为成功。日志按配置世代／发射器／字段／原因去重，资源失败限频；用户可见菜单字符串走 i18n。

## 4. 身份、点序与数据所有权

### 4.1 不可混淆的身份

至少区分发射器配置／资源世代、逻辑流、出生序号、槽位及槽位复用身份。可以使用已证明等价的紧凑编码，但必须证明回绕、重载和同帧 Burst 不会产生身份别名。

出生顺序在提交发射前按逻辑 spawnIndex 保留；失败出生留下不可连接缺口。GPU 原子到达次序、freelist 槽号和 PRNG seed 都不是出生序号。

只连接同世代同流、逻辑相邻、两端存活且身份完全匹配的点。点死亡不自动桥接前后点；旧槽复用不继承旧连接。点的拓扑序与绘制排序是两张不同的表，排序只能移动完整段。

### 4.2 两种来源

SourceHistory 的 CPU 只解析既有源／节点并提交采样输入；持久状态可在 CPU 或 GPU，但禁止主粒子回读和逐点引擎对象。已采样点固定世界坐标。未达阈值时可形成临时头段，静止不堆积重合点。每帧只能沿已知前后位置线性插值，不声称恢复帧间真实路径。

ParticleChain 使用主粒子池，增加紧凑的独立身份／连接状态；主粒子的 64B、EmitterData 的 304B、EmitterRenderData 的 272B 均保持。连续请求中出生失败、死亡或资源失步导致断带，不沿用旧侧车解释新主池。

### 4.3 容量与预算

SourceHistory 按配置容量分区；ParticleChain 侧车按实际 Ribbon quota 分区，不按全部主池放大。段数包括细分上限，按可证明容量生成；无计数 CPU 读回。允许密集保留无效段条目，在 VS 退化，但必须披露最坏实例数与空实例成本。

首次实现前记录每项布局、offset、stride、所有权、寿命和公式：历史点、流头尾、槽位身份、邻接、段引用、细分、排序 scratch、点光结果、每发射器配置／每帧常量。CPU/HLSL 字段与偏移逐项断言，不仅检查总大小。不得挪 padding。

所有 count×stride、组条目、细分、Pbudget×entries 等用宽整数预检，覆盖 UINT32／D3D11 ByteWidth／Dispatch／索引表示范围及设备创建失败。无 Ribbon 时不分配这些私有资源，不改变旧随机流。

## 5. 采样、断带、暂停与恢复

- 使用统一模拟 dt，不用墙钟补发；同帧多个更新／视图最多推进一次。
- 时间／距离阈值余数具有明确生命周期；初次可用源从当前位置开始，不能从世界原点拉线。
- 瞬移、源丢失后恢复、节点换绑、配置重载与资源世代重建断带。节点身份变化即使世界坐标接近也不能延续旧流。
- 源不可用时不在回退原点采样；已有历史继续按正常模拟时间消散。恢复从当前源开始。
- 暂停冻结点、寿命、采样余数、累计弧长和扭转；恢复不积累暂停期间路径或时间债务。
- Burst 按逻辑出生顺序处理；同位置重复点不生成零长度三角形，也不打乱后续身份。
- 容量回绕只淘汰旧尾，不把 ring 物理相邻当逻辑邻接。
- 早期更新失败本帧不晚期重试；部分已提交 GPU 命令不可伪装回滚。Ribbon 失步立即撤销其发布；恢复必须重建匹配资源／身份。

## 6. 几何、曲线与 UV

世界状态用绝对坐标；沿用现有相机原点、引擎 viewport 与矩阵合同。相机朝向只影响消费阶段展开，不能写回历史，不能依相机移动补点。

每段两端左右边缘形成四顶点 strip，段可独立排序。邻段在共同端点使用同一切线／宽度／朝向计算，保证普通转角共享端点。接合扩展有界；重合点跳过，近反向折返断开或确定性退化。视线／参考方向与切线平行时选确定性备用正交方向，所有输出有限。双面显示，不启用已停用 CullCS。

WidthDriver/ColorDriver 各自选择采样年龄或当前连续带归一化长度；同一端点结果对两侧及相邻段一致。历史寿命与主粒子寿命分别归一化。宽度为全宽，左右各半宽；全局 Scale 只应用一次。

Stretch 映射当前连续带为 0..1；Tile 用累计世界弧长／RepeatLength。旧尾淘汰不能让 Tile 相位归零。动态 ParticleChain 必须明确并测试变形后的弧长坐标计算；不把出生序号／时间冒称世界长度。重复采样有显式 wrap 和导数处理，不能仅在 clamp 路径加 frac 造成接缝 mip 错误。

MaxSegmentLength 细分线性段，子段插值端点数据并独立排序，不改变源点身份和断带。达到细分表示上限时明确拒绝预算不成立的配置或断开不可表示段并限频报错，不画超长静默替代。

## 7. 材质、受光与透明组

复用现有 MaterialInputs／材质合成、颜色与发光来源、软交界、近距淡出和雾；仅补 UV、局部采样位置、点光插值的窄接口。旧 PS 变体语义不变。

Ribbon 环境／太阳阴影使用沿带局部世界位置；点光按端点求值并沿段插值。历史点不能借一个现存主槽的结果，不能整条复用发射器中心。复用 PointLighting.hlsli 的实际光照计算及冻结快照／门控／失效中性值。

L4 仍通过已验收的显式公共入口接收，只乘太阳直射一次。环境、IBL、发光、局部光不受影响；Ribbon 不是 L4 producer。

Additive 保留原有独立提交顺序。Alpha/Premultiplied 按 blend×depth 合组，Billboard/Cross/Ribbon 必须在同一列表交错，不按形态分别画整块。条目能引用主粒子或完整 Ribbon 子段；桶键沿用中心径向距离，不改变旧粒子键。Cross 的同粒子多平面语义不变。

段中点排序和细分只能降低误差，不保证透明自交、跨混合模式或桶内精确排序。不可宣称实现 OIT。

## 8. 资源事务、发布与失败隔离

Draw 前准备全部本帧常量、私有 SRV/UAV 和混组计划；全部成功才发布可消费状态。Draw 不 Map、不分配、不推进历史。新增槽位逐项审计，包含 VS/PS/CS、GS/HS/DS、CB、SRV/UAV alias、拓扑与实际改动的 sampler；窄 RAII 保存恢复。

私有 CPU 分配、Map、shader 编译／重建失败必须局部禁用 Ribbon；健康 Billboard/Cross 继续。混合组不会因 Ribbon 故障退成 Additive 或拆形态组。新旧布局、世代及 frame 必须匹配；持有 COM 指针不代表快照有效。

正常路径无 GPU 阻塞读回、PS UAV、逐帧 shader 编译、每帧资源重建和逐点日志。若仅 shader 失效导致无法同步状态，恢复必须明确重建而非消费滞后侧车。

## 9. 可判定验收标准

| 编号 | 前置与动作 | 期望 |
|---|---|---|
| AC-1 | 打乱 freelist／线程到达顺序后出生 | 同流按逻辑出生顺序连接，不同流不串线；失败出生形成缺口 |
| AC-2 | 杀死中间点并立即复用槽 | 不桥接死亡缺口，不连到新身份 |
| AC-3 | 直线匀速源使用不同 dt | 时间／距离阈值与插值符合数值基准；静止无重合点堆积；临时头段跟随源 |
| AC-4 | 瞬移、节点丢失恢复、换绑、同容量重载 | 无跨空间长线，旧世代拒绝消费，恢复从当前源开始 |
| AC-5 | 同帧多回调、暂停恢复、更新失败 | 最多推进一次；冻结不推进、不补债；Early 失败不 Late 重试 |
| AC-6 | 写入超过容量并多次回绕 | 淘汰旧尾，不闭环；资源和实例有界，满池策略可观察 |
| AC-7 | 重合、急转、180°折返、视线／参考方向平行 | 顶点有限，无无限尖刺；正常接合共享边缘无裂缝；细分端点连续 |
| AC-8 | 尾点淘汰、动态变形、两种UV及驱动曲线 | Tile 相位不归零；长度／年龄曲线与 UV 符合基准，重复采样接缝导数正确 |
| AC-9 | 三种形态在同 blend×depth 组交错 | 一张段／粒子列表统一排序，连接不变；不按形态块状覆盖 |
| AC-10 | 长带跨局部光与太阳阴影边界 | 沿带受光变化；L4只影响太阳一次；环境／发光／局部光负对照不变 |
| AC-11 | 注入分配、Map、shader和世代失效 | 仅 Ribbon 缺席；旧形态继续；实际 D3D 状态恢复，无 stale alias |
| AC-12 | 无Ribbon／混合场景运行既有回归 | 主粒子64B、两主常量304B/272B不变；旧形态 GPU 数值不回归，L4生产不变 |

离线必须执行真实 shader 数值测试，不以源码字符串证明算法；至少有能成功编译但连接／世代／UV错误的 mutant 被数值断言拒绝。CPU 测试覆盖完整解析、非有限值、边界预算、溢出和世代；D3D debug 检查与真实绑定守卫覆盖故障退出。

门禁：C++ `TASK_BUILD_EXIT=0`；HLSL 检查所有新增 stage／define 的真实 EXIT 标记；新增 stage 同步 feature ini Version，普通 define 不单独 bump；prepare 后精确核对 AIO shader 与源，DLL核对实际构建产物。保留所有失败记录，不把历史 X4000 说成零诊断。

实机由用户执行：两个点源、静止／匀速／急转／瞬移／节点丢失恢复、真实暂停、重载、TFC／相机切换、混合遮挡、贴图重复、长带受光与原场景回归。性能记录固定点数／子段数／覆盖率／组实例预算的 CPU/GPU 耗时；不预先承诺帧率，不扩大为 VR 已验收。

## 10. 实施与证据入口

[实施计划](./ribbon-plan.md)规定任务顺序和检查；完整基线位于工作区 `CommunityShaders/build/ALL/ribbon-20261111/baseline/`，SHA 清单位于同级 `baseline-sha256.json`。基线冻结的是 2026-11-11 当前工作树，不是 Git HEAD；包含用户已有发射／回收修订，实施不能覆盖。

本设计获确认不等于功能验收。实施进度、布局冻结和测试报告放在该证据目录，最终只依据实际结果更新状态，不虚构通过。

## 11. 首版布局与算法冻结

精确生产接线、文件责任和离线验证方法见[架构报告](../../CommunityShaders/build/ALL/ribbon-20261111/architecture-report.md)。以下是新增侧车的规范，不代表已有生产实现。ParticleData=64B、EmitterData=304B、EmitterRenderData=272B 及其全部字段/padding 保持不变。

### 11.1 身份、并发与两种生产者

- CPU 为每次创建/复制/换绑/重载的流分配单调非零 uint64 generation；每次逻辑请求预留 uint64 sequence。HLSL 用 uint2 显式进位和全量比较。资源另有 uint64 resourceGeneration，与主池发布 generation 和 frame 配对；generation/sequence 即将回绕时停止该流、排空并换新资源身份，不允许模回绕别名。
- ParticleChain 在提交 Emit 前预留完整逻辑请求区间，包括 quota/预算裁掉的后缀（后缀产生序号缺口）；GPU 每个 spawnIndex 固定写回执位置，不依据 Acquire 返回顺序。失败回执必须写 invalid。Emit 只写主粒子和回执，不并发修改链。Simulate 后的 Chain pass 先移除上一帧链上已死点，再按 spawnIndex 递增消费回执，将存活出生加入按出生顺序的遍历链；仅前一逻辑 sequence 成功且同 generation 才设置可绘连接。遍历链与可绘连接不是同一语义：移除中点可修遍历 prev/next，但必须清除后继 connected 标志，绝不桥接。
- 死亡判断为 maxLife≤0、life≥maxLife 或非有限数据。上一帧刚跨寿命的点已从侧车移除，即便主池下帧才入 freelist；不更改现有回收时序。每个有效侧车的主槽由 quota 分区映射；身份=(generation,sequence,主槽)，新回执替换槽前检查旧拓扑已移除。环/邻接遍历最多 quota 步，越界、循环、身份不匹配立即 quarantine Ribbon。
- SourceHistory 采用 CPU 预分配环；每发射器一个独立环，采样/老化只在 Early 成功更新事务中推进。CPU 上传全环与一个临时头，不回读主池。GPU 只统一准备端点、段和点光。源解析返回 valid、位置、完整姿态、绑定身份，不能把现有 ResolveWorldOrigin 的静态回退当“源仍有效”。丢失期间已有历史继续老化；恢复/换绑开启新 generation，旧历史可继续消散但不连接新流。
- 时间/距离余数均从最后一次提交样本重置。在已知帧间直线内求两个阈值最早交点，提交后重算剩余路径；静止时不写重合点，时间阈值可到期但不积累重复点。临时头年龄0、坐标为当前源、sequence 不作为持久出生，连接最后样本，仅在同 generation 且不为零长时有效；下一帧替换，不推进 ring。预算耗尽：保留本帧已采样前缀，撤销跨跳过区间的临时头，下一帧从当前有效源新 generation 起步并清余数。瞬移同样不插值长线。暂停/恢复同步源基准，但冻结点龄、相位与余数，不补暂停路径。

### 11.2 布局（所有 offset 为字节）

所有结构使用显式32位标量；向量列明确列内部标量 offset，CPU 按字段 offsetof 和 sizeof 断言；HLSL 用离线 layout 数值探针回写字段证实，不能仅检查 stride。N 为统一端点数，R 为实际 Ribbon 发射器数。

| 结构 / stride | 字段与 offset | 所有者／寿命 |
|---|---|---|
| HistoryPoint / 64 | position.xyz=0/4/8, ageSeconds=12; generation.lo/hi=16/20, sequence.lo/hi=24/28; arc.hi/lo=32/36, normalizedLength=40, twist=44; previous/next/flags/emitterDense=48/52/56/60 | CPU；flags bit0=valid、bit1=connected；CPU推进年龄并计算分量长度/相位；SourceHistory 环 H 个，加每流1个临时头；上传为 DYNAMIC SRV |
| ChainSlot / 48 | generation.lo/hi=0/4, sequence.lo/hi=8/12; previous/next/connected/valid=16/20/24/28; arc.hi/lo=32/36, componentStart=40, componentEnd=44 | GPU DEFAULT SRV/UAV；仅 Q 个实际 ParticleChain quota；previous/next 是遍历链索引；邻接的身份还须校验 sequence±1 与 generation |
| BirthReceipt / 16 | slot=0, valid=4, sequence.lo/hi=8/12 | GPU Emit UAV，Chain SRV；scratch 按最大 chain quota 一份逐发射器复用，主槽为全局编号 |
| ChainStream / 32 | head/tail/count/valid=0/4/8/12; generation.lo/hi=16/20, lastSequence.lo/hi=24/28 | GPU；每 chain 流1份；不将尾槽身份仅存成槽号，使用 lastSequence 比较 |
| PreparedEndpoint / 64 | position.xyz=0/4/8, normalizedAge=12; tangent.xyz=16/20/24, normalizedLength=28; arc.hi/lo=32/36, twist=40, valid=44; emitterDense/previous/next/connected=48/52/56/60 | GPU 每帧写；统一 N 个端点，主粒子位置只读；previous/next 为当前连续可绘分量的邻接，不跨断口 |
| SegmentReference / 16 | endpointA=0, endpointB=4, subdivisionIndex=8, subdivisionCount=12 | GPU 每帧；固定每候选原始边 S 条，未用条目 subdivisionCount=0；由端点找到配置 |
| EndpointPointResult / 16 | irradiance.rgb=0/4/8, validEpoch=12(uint) | GPU；N 个端点；失效时RGB=0且本帧不读旧epoch |
| RibbonEmitter / 192 | mode(source,facing,widthDriver,colorDriver)=0; ranges(pointBase,capacity,mainSlotBase,quota)=16; render(endpointBase,segmentBase,S,originalEmitterIndex)=32; generation(lo,hi,resourceLo,resourceHi)=48; sampling(time,distance,lifetime,breakDistance)=64; geometry(maxSegmentLength,joinLimit,repeatLength,twistRadians)=80; referenceDirection.xyz/UVMode(uint)=96/100/104/108; fullNodeQuaternion.xyzw=112; sourcePrevious.xyz/valid(uint)=128/132/136/140; sourceCurrent.xyz/dt=144/148/152/156; birth(sequenceBase.lo,hi,spawnCount,maxSamples)=160; publication(frame,mainGeneration.lo,hi,flags)=176 | CPU DYNAMIC SRV，每 Ribbon 一项；同型 b3 CB 每次 update/sort 引用，渲染读 SRV；不扩大旧常量 |
| RibbonDraw / 32 | entries/planeBudget/resource.lo/resource.hi=0/4/8/12; frame/mainGeneration.lo/mainGeneration.hi/flags=16/20/24/28 | CPU预上传的 immutable-per-draw CB；VS b3；flags bit0=已准备、bit1=本帧端点点光 epoch 可读，bits2..19=additive 的紧凑 emitterDense（sorted 不消费该字段），其余为0；Draw 不 Map |
| RibbonSortOutput / 16 | sortOutputBase/segmentBase/entryCount/emitterDense=0/4/8/12 | CPU提交前预上传CB；CS b4；每实际Ribbon至多一份；不挪用RibbonEmitter字段做语义别名 |
| RibbonCounters / 32 | birthFailure,deadBreak,sampleBudgetBreak,teleportBreak,subdivisionBreak,identityFailure,sourceMissing,arithmeticFailure=0/4/8/12/16/20/24/28 | GPU uint 原子计数；CPU自己的采样计数可直接展示；GPU计数只显式诊断异步读取，不作生产分支依据 |

RibbonEmitter 的 mode/ranges/render/generation/birth/publication 各行是 uint4，其余混合行按表逐标量声明，不用强转浮点存身份。Task2冻结：Source枚举0=SourceHistory、1=ParticleChain；Facing 0=Camera/1=World/2=Emitter，Driver 0=Age/1=Length，UV 0=Stretch/1=Tile。publication.flags bit0=配置有效，bit1保留0，bits2..19为18位emitterDense（[0,262143]），bits20..31必须0；render.w始终是originalEmitterIndex，不分配稀疏配置表。ChainStream每流使用一元素UAV子视图（FirstElement=chain流紧凑索引），shader固定访问[0]，不占配置字段；ChainSlot仍以ranges.pointBase定位Q侧车分区。History flags bit0=valid、bit1=connected；其它位0。PreparedEndpoint.valid和ChainSlot.valid只有0/1；connected只有0/1。缺邻居索引统一0xFFFFFFFF。publication.frame使用引擎frameCount，不是模拟frameIndex；mainGeneration为完整生命周期generation。Task2门控补充：RibbonPrepareCS 的 CS t3 绑定本流单元素ChainStream SRV子视图，访问[0]；valid!=1或流generation不匹配时，将该流所有PreparedEndpoint写invalid。Chain设备端quarantine锁存valid=0，普通更新不会恢复；Segments只消费valid端点。CPU publication.flags不得替代设备端stream.valid。SourceHistory CPU 模拟时钟/弧长用 double；GPU弧长用补偿 float hi+lo，Tile 先分别模 RepeatLength 再相加归约，避免长时间轨迹丢相位。Task3 精确实现用 float 有效位/指数和 uint 有界模余（2次幂周期走位掩码快路径，其余最多137步），不用会在大商时丢余数的 GPU `fmod(high, period)`；保留有符号低位，归约仅作用于原始段起点，段差分保持未 wrap。CPU 环索引与有效计数、时间/距离余数、模拟时钟、扭转和源绑定身份存普通 CPU 对象，不上传指针；每流预留256B状态预算。Task2精度补充：CPU使用double模拟时钟及每点double出生时刻（包括临时头的固定容量位置），上传镜像仍64B/点；CPU历史持有成本为72(H+Rh)字节，新增8B/点不进入GPU布局，避免仅对float年龄反复加小dt造成寿命停止推进。

### 11.3 弧长、共享接合和细分

SourceHistory arc 是实际已知插值路径的累计世界长度；尾淘汰不重置。ParticleChain 每帧在模拟后按出生遍历链依次计算当前相邻世界距离，每个连续分量最老幸存点锚定该点上一帧 arc，其后补偿累加；尾死/淘汰后新尾保留自己的旧 arc，不能归零。死亡缺口的两侧各自保留相位；新的不相连出生分量可从0开始。需要两次有界遍历：第一次累计并记分量首尾索引，第二次以 `(arc_i-arc_start)/(arc_end-arc_start)` 计算 Length 与 Stretch；新出生连接旧尾时继承尾 arc。分量端点不能靠物理槽顺序推导。

PreparedEndpoint 的 tangent 由有效相邻边的归一化方向和形成；dot≤-0.999 时把后边断开，以一侧切线终止；零长边跳过几何但序号不桥接。VS 两段独立查询同一个端点和邻接，计算同一左右边缘。Camera 用端点→眼睛向量；World/Emitter 用参考方向（完整旋转后）投影到切线法平面。退化时选与切线最不平行轴作确定性正交回退；它是数值回退而非写死世界朝向。miter 半宽倍率=min(1/max(abs(dot(miter,side)),epsilon),JoinLimit)，两邻段使用同一结果；近反向已断开，不声称无自交。全宽曲线、Scale各乘一次。

先用原始端点计算共享边缘，再对子段边缘、年龄/颜色/长度/UV/点光线性插值；细分不是重新求临时接合，因此子段边界一致。n>S 或长度非有限则整条候选边无效并计数；不改连通身份，恢复到可表示长度后可再画。BreakDistance 触发的是持久断带，不能长度恢复就重连。

### 11.4 容量、引用和明确成本

令 H=所有 HistoryCapacity 之和，Rh=SourceHistory 流数，Q=实际 ParticleChain quota 之和，Rc=ParticleChain流数；N=H+Rh+Q；候选原始边数为每历史流 H_i（含临时头边）或每链流 Q_i；D=Σ(H_i*S_i)+Σ(Q_i*S_i)。出生回执scratch B=max(Q_i)，无 chain 时0。SegmentReference 全量 D 条不压缩，无 CPU 计数回读。

硬边界：每链流 quota≤65536（超过明确拒绝该 Ribbon，不裁 quota）；N≤262144，D≤1048576；Ribbon 新增资源与排序增量合计≤256MiB。不是预分配上限，只按实际配置分配。混组 G=旧非Ribbon quota之和+本组D，M=最大G；新增排序存储=12*(M-M_old)（负数取0），既有32768桶的 bins/rank 两表262144B不复制（Scan 就地改写 bins）。总新增GPU字节精确为 `64*(H+Rh)+48*Q+16*B+32*Rc+64*N+16*D+16*N+192*R+192*R+16*R+32*K+16*Kc+304*J+32+12*max(0,M-M_old)+192`，K是本帧最大预备draw数，J是Ribbon启用时为提交阶段预上传的旧304B每发射器常量份数（每实际参与draw/sort的发射器至多1份，复用而不改布局），最后192为update CB；Task3 工程补充：第二项 `192*R` 是每流预上传且提交阶段只绑定的 CS b3 配置 CB。仅保留一个 192B update CB 无法同时满足完整 b3 配置与提交循环零 Map；这项不挪用独立 16R 的 b4，不改变任何 stride 或主布局。`Kc≤K` 是同时含 Ribbon/Cross 的混组数，额外 `16*Kc` 保存匹配混组 entries/P 的既有 Cross b2 常量：旧 Cross 事务仍保留原非 Ribbon 计划，Ribbon 事务失败不撤销它；成功时只窄绑定已有 t4/t5 与 b2，不复制 Cross 几何算法。sort 扩容沿用原 histogram/rank，仅三张列表事务替换；新旧列表同时存在的实际峰值另外检查，并计入共享 bins/rank 实际存在或首次需要创建的固定262144B（只计一份）。sampler/rasterizer/COM及驱动对齐另计，CPU为 `72*(H+Rh)+256*R+192*R+16*R+32*K+304*J` 加明确预备vector容量；Task3 准备事务临时同时持有 native 与 mixed 两份组索引，成本为 `4*(nativeEntries+mixedEntries)+sizeof(RenderGroup)*(两份group vector容量)`，成功后释放旧计划，失败直接 move 还原且不再分配兜底计划。资源池重建用事务暂存，新旧并存峰值另按旧已分配+新预算预检，失败保留旧非Ribbon资源。

uint引用：bit31=0 为主槽（当前硬上限4194304，即槽≤0x003FFFFF）；bit31=1 为 D 表索引（≤0x000FFFFF）；0xFFFFFFFF 独立 invalid，绝不进入真实段。Histogram/Scan/Scatter只复制32位引用，旧主槽值与旧distance key不变。段键用子段两端中点径向距离。排序列表大小仍每条4B，不把64B主粒子变宽。

混组用同一列表一次draw，P=max(1,本组Cross planeCount)；SV_InstanceID→(entry=floor(id/P),plane=id%P)，Ribbon/Billboard只在plane0出图，Cross按原平面语义。提交实例=G*P，顶点请求=4*G*P，有效Ribbon子段≤D；因此Ribbon固定空段与P-1空平面也有VS成本。Ribbon加入后若 G*P>16777216 或4*G*P不满足索引/算术预检，拒绝本组Ribbon，重建原非Ribbon组，不限制原旧组。例默认单历史流：129端点、2048候选子段，最多8192顶点；若同组P=32，Ribbon部分65536实例/262144顶点，即使真实只有127条短边仍有这个空成本。不能声称已压紧或预算只等于存活段。

所有乘加用uint64逐项检查 UINT32 ByteWidth、StructuredBuffer元素上限、设备支持及上述预算；256线程计算采用x≤1024组的二维dispatch并显式扁平化，单流顺序pass用1组1线程，循环≤65536+spawnCount且不跨组假设屏障。无Ribbon时 R=0，整个新路径不分配/不dispatch/不改旧随机流。

## 12. 使用与用户实机验收

### 12.1 内容配置

不修改默认发射器、不自动安装或启用演示内容。作者可在自己已有、材质和源位置已确认可用的测试定义中显式选择：

```ini
[Emitter]
RenderMode = Ribbon

[Ribbon]
PointSource = SourceHistory
Lifetime = 1
SampleTime = 0.016666667
SampleDistance = 8
UVMode = Tile
RepeatLength = 64
```

SourceHistory 的源必须运动才会留下历史带；静态位置只有一个点时没有带状面积，这是预期，不是发射失败。源仍来自原有世界位置／节点入口，或既有菜单的 `Follow Player` 全局开关；它不是一个新增的 INI 字段。使用已有偏移／节点让源处于可观察位置，不能把相机移动当成源移动。

模拟粒子连带只需把 `PointSource` 改为 `ParticleChain`，继续使用原有 `[Emission]` 和模拟配置，至少有两个不同位置的有效粒子才有可绘段。Ribbon 不替作者猜发射方向或速度。两种来源都沿用已有 Size/Color 曲线、材质、混合和深度设置；全部精确字段见[配置合同](#3-配置语义与兼容)。仅在测试副本调整，保留原配置便于回退。

### 12.2 实机动作与期望

安装、游戏操作、运行期日志与 GPU 性能测量全部由用户执行；离线 WARP/数值与 synthetic PS 不替代这些步骤。

1. **历史拖尾**：用已确认可见的移动源，选择 SourceHistory，匀速移动、停下、急转，再移动。预期留在世界中的历史不随相机漂移；临时头跟随当前源，停留不堆重合点，尾部按 Lifetime 消散，普通转角没有接缝或无限尖刺。
2. **模拟连带**：选择 ParticleChain，使用已有非零速度和连续出生配置，观察不同年龄的粒子被依次连接。预期尺寸／颜色保留原粒子乘数；死亡产生断口，槽复用不把新点接回旧缺口；不能靠改成 Additive 掩盖透明排序问题。
3. **身份与暂停**：真正暂停游戏、恢复，测试源瞬移／节点丢失恢复／换绑，以及保持容量不变的 Reload。预期暂停冻结且恢复不补发，跨失效源不拉长线，重载不消费旧世代；丢失源时已有历史继续自然消散。仅打开 CS 面板不一定暂停游戏。
4. **相机与混合遮挡**：移动相机或使用已有 TFC 操作，从不同方向观察，并让同 blend×depth 的 Billboard、Cross、Ribbon 交错。预期历史中心不随相机移动，几何朝向按 Facing 改变；透明列表按段与粒子交错，不恢复整种形态的块状覆盖。桶内、自交和不同混合模式之间仍不保证精确排序。
5. **贴图与受光**：Tile 长带持续运行并淘汰旧尾，横跨局部光、太阳阴影和已有 L4 遮光区域。预期重复相位不因淘汰归零，整数接缝无错误 mip；受光沿带变化，L4 只压太阳直射，发光／环境／局部光不被一起压暗。先关闭旧诊断绕过开关，避免诊断结果代替正常材质。
6. **回归与性能**：比较原有 Billboard/Cross/Volume 场景，检查持续运行、反复 Reload 和缓存重建。报告固定点数、段预算、Cross 最大实际片数、屏幕覆盖及 CPU/GPU 耗时；不得只以“流畅”判定预算。单流串行链、非幂2周期模余、密集空实例及点光都可能有成本，离线通过不代表独显性能或 VR 通过。

出现问题时回报使用的两种来源之一、相关配置、操作顺序、画面与用户自行获取的日志片段。正常路径不应反复出现已定义的 `[GPU Particles] Ribbon draw preparation failed` 或 shader 编译失败；这里不编造尚未实现的“验收成功”日志行。回滚运行包时也需用户自行停用／还原新增 Ribbon 定义，旧 DLL 不认识新模式；本项目不更改 MO2 配置。

## 13. 当前候选与离线验收边界

2026-11-12 的 1-19-0 候选已实现本合同范围；无默认演示定义、无部署动作。旧 ParticleData/EmitterData/EmitterRenderData 保持64B/304B/272B，未挪padding，已验收L4生产与公共组合接口保持。

已实际执行的离线检查：

- 父独立 WARP：点源643次断言、实际段VS227项、实际新旧Build与共享排序10项；新节点世代失配与直接Prepare拒绝用例通过。
- 实际additive生产循环／binder／Prepare／RenderVS联测12场景60项，包含首个Chain、null／错误残留t0、旧形态前后顺序及既有真实guard还原；父另行重编并执行同样通过。
- 旧路径5组GPU数值一致、Cross499次断言和两个可编译mutant拒绝；25个旧runtime shader变体逐字节一致。239份受保护基线不变，原始行尾保持。
- 完整C++增量门禁 `TASK_BUILD_EXIT=0`，最终实际重编GPUParticles.cpp并链接；134个FXC退出标记均0，保留188条警告，不宣称零shader诊断；prepare为0。
- 生产者／消费者定向CPU、WARP、真实PS、资源故障和动态shader实例状态还原的覆盖与engine-stub边界，见[生产者报告](../../CommunityShaders/build/ALL/ribbon-20261111/worker/producer-report.md)、[消费者报告](../../CommunityShaders/build/ALL/ribbon-20261111/consumer/implementation-report.md)及[additive联测](../../CommunityShaders/build/ALL/ribbon-20261111/consumer/fix1/implementation-report.md)。旧生命周期／重载最终212/38次断言、四个编译后行为负对照和22项路径检查通过。
- [整体独立审查](../../CommunityShaders/build/ALL/ribbon-20261111/final-review01/review.md)以及各任务修复复审完成，无未解决阻断发现。源码／打包最终字节身份由交付目录中的final-validation与release-metadata记录，不把检查任务状态当成文件存在证据。

保留两项历史证据限制：首次非法RepeatLength的原始raw被覆盖，保留旧DXBC/source重放的RED不冒充原raw；消费者最初自报清单漏列MaterialInputs，父完整快照一直包含真实文件，后续补记而不回填伪造旧清单。详见[补记](../../CommunityShaders/build/ALL/ribbon-20261111/consumer/fix1/implementation-report.md#3-materialinputs-原清单遗漏补记)。

未覆盖／不提前声明：完整游戏入口与引擎对象寿命、实际native阴影/Skylighting/IBL生产链、实机视觉、VR、独显性能。WARP和synthetic像素结果不替代[用户实机步骤](#122-实机动作与期望)。



