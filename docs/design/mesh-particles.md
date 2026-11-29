# Mesh 粒子：双资产入口、表面材质与统一几何消费合同

> **当前边界（2026-11-18）**：GPU 粒子、实例与几何适配由本 feature 负责；不透明表面优先嵌入 CS 既有渲染链路，而不是持续扩建独立前向管线，见[Mesh 与 CS 的职责边界](#11-mesh-与-cs-的职责边界)。旧透明行为必须保留。
> **当前验收基线 `1-21-1`（2026-11-22）**：用户确认“看起来没什么问题了，把mesh粒子落档吧”，当前已测环境的 Mesh 实机视觉验收完成，见[实机验收记录](../issues/mesh-particles.md#1-实机验收记录2026-11-22)。Opaque 使用 `Lighting.hlsl` 原生表面主体、八 MRT／主深度及 CS 后续消费者，旧透明路径保留；合同见[原生表面通道](#65-显式-opaque-原生表面通道)。`1-21-0` 的2377项Shader／完整37项＋8专项与 `1-21-1` 数组修复的编译／定向回归／归档分别记录在[交付索引](#12-当前交付与关联)，不冒称本次落档重跑门禁。当前画面问题按用户回报闭合，不扩为旧透明PBR逐项复测、完整G0／G6矩阵、性能或VR均已通过。
> **历史基线**：2026-11-14 的 `1-20-0` 代码与离线候选已完成，含完整 Release、661 项 Shader、冻结 37 项旧回归及八专项，见[交付与证据索引](#12-当前交付与关联)。这些记录不证明当前 CS 链路接入已完成，也不替代真实引擎 NIF Demand／线程与对象／VB／IB 寿命、性能或 VR 的对应证据；本轮没有部署、启动游戏或操作 Git 索引。
> 用户已确认：**静态 NIF 与 OBJ 同时支持、归一化后共用渲染；金属度／粗糙度 PBR 子集与无光照模式；可配置预算，默认新增名义 GPU 资源峰值 256 MiB、每组提交三角形上限 1,048,576**。超限只停用涉事 Mesh 内容并告警，不静默减面、不改画 Billboard。
> 本文区分规范要求、已有代码事实、建议实现路径与待证技术条件。设计通过不等于资产归一化、着色器、游戏效果或性能已经通过；实现授权来自后续明确目标，不倒推设计问卷已授权代码操作。

## 1. 定位、范围与兼容边界

Mesh 是粒子自身的静态三角网格渲染形态，不是发射位置形状。既有 [Mesh 发射形状的暂缓决定](./emitter-shapes.md#241-点云-vs-网格模型差在哪要不要做-mesh)保持不变；不得借本项启用模型表面采样或蒙皮发射。

范围内：

- NIF、OBJ 两入口产生同一份自有、校验后的网格／子网格／材质槽数据；资产共享，不为每粒子复制网格。
- 静态节点局部变换、完整三维姿态、逐轴尺寸、出生随机旋转及三维角速度；保留现有绝对世界位置、发射／模拟与生命周期。
- 显式 PBR 金属度／粗糙度子集、法线贴图、独立发光、无光照模式；接收现有太阳、环境、点光与阴影。Mesh-only `BlendMode=Opaque` 表达不透明语义，不预先绑定为独立私有前向架构；其表面处理按[CS 职责边界](#11-mesh-与-cs-的职责边界)接入。
- 旧透明模式与 Billboard / Cross / Ribbon 在相同 blend × depth 组内共享排序；处理不同网格三角形数量，不退回按发射器整块绘制。Opaque 不混入该透明列表，使用独立的[原生表面提交](#65-显式-opaque-原生表面通道)；旧私有前向只保留历史证据。
- 路径与数据校验、资源缓存／世代、预算、异常隔离及可复现验收。

范围外：骨骼蒙皮、Morph、动画控制器、碰撞／刚体／自动碎裂、几何 LOD 自动生成、独立通用运动矢量系统、OIT、逐面精确透明排序、跨混合模式排序、与 Volume 联合透明积分、完整 NIF / MTL / TruePBR 特性兼容、另建 deferred／GBuffer 管线、已合成水面或游戏透明层重排、网格向场景投影、L4 密度生产、F3 环境光注入。

不再把“所有 deferred／GBuffer 写入、主深度及运动信息适配”一概列为范围外：若选中的既有 CS 表面链路需要这些输入／输出，必须将最小适配纳入接入合同审查，明确生产时机、资源身份、格式和后续消费；不因此自动扩展为所有粒子的 T2 运动矢量功能，也不授权另建一套渲染系统。此前“不改原游戏深度”只描述历史私有前向实现，不是原生接入的架构前提；任何主链资源写入仍须按真实 CS 合同实现并验证，不得擅自覆盖。

不扩容或挪用 ParticleData **64B**、EmitterData **304B**、EmitterRenderData **272B**。保留 [Cross](./cross-billboard.md)、[Ribbon](./ribbon.md)、[帧生命周期](./particle-frame-lifecycle.md)、[L4 消费](./l4-transmittance-consumption-plan.md)合同；不把形态改造当作修改其质量、预算或已验收语义的机会。关闭 Mesh 或无 Mesh 定义时不创建 Mesh 专属资产／侧车／桥接资源，旧配置行为不变。

### 1.1 Mesh 与 CS 的职责边界

**目标是流程层嵌入，而不只是把代码放进 CS DLL 或调用几个公共函数。** 优先核对 CS 既有不透明表面／deferred 的材质和光照链路；GPU 几何需要自定义 draw，并不意味着 Opaque 必须沿用 Billboard 的后处理入口。具体接入点以当前 fork 的真实合同和数据流为依据，不在文档中假造“传入 NIF 即自动渲染”的 API，也不未经适配直接套用整个 `Lighting.hlsl`。

| 层 | 责任与边界 |
|---|---|
| 粒子与资产 | GPUParticles 负责发射／模拟、实例身份与姿态、生命周期、NIF／OBJ 校验与归一化、缓存和预算；不把这些特有算法无差别上提为 CS 公共服务 |
| GPU 几何与提交 | GPUParticles 负责必要的实例／几何生成、引用或间接参数，以及匹配 CS 输入的窄提交适配；复用既有相机、坐标、viewport 和帧生命周期合同，不复制投影系统 |
| 不透明表面 | 优先由既有 CS 材质、BRDF、受光、阴影消费、雾与合成链路处理；缺少共享入口时先作语义明确的公共窄扩展，不在 Mesh 内另拼长期独立的太阳／环境／局部光渲染体系 |
| 深度与后续处理 | 按所选 CS 链路提供其实际需要的深度／stencil、法线／材质以及运动信息和有效性；不能只晚期覆盖颜色、维护一张私有深度，就宣称主深度、时序或其他消费者已正确识别 Mesh |
| 旧透明兼容 | Additive／Alpha／Premultiplied 的混合、组内排序、淡出、深度 On／Off 和缺省行为不变；不强迫其进入不兼容的不透明路径，不将透明重构偷偷并入本项 |

接入前必须明确：实际回调／绘制时机、输入顶点与实例语义、材质／define／资源身份、坐标和色空间、CS 渲染帧与模拟帧域、需要的输出及各后续消费者、状态恢复和资源失败路径。适配所需新增数据和资源仍须遵守现有布局约束与总峰值预算。未能满足某项合同时，应记录具体缺口和限制；不能用关闭 TAA、切到 Unlit、修改双面或其他全局设置作为接入完成的默认条件。

**当前候选的代码分工**：[原生表面适配](../../CommunityShaders/src/Features/GPUParticlesMeshSurfaceRuntime.h)在 z-prepass 末提供主深度、在原生 Decal 前提交 Opaque；[像素入口](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshDeferredPS.hlsl)进入既有 `Lighting.hlsl` 主体，输出既有八 MRT。旧 Additive／Alpha／Premultiplied 仍由[透明几何桥](../../CommunityShaders/src/Features/GPUParticlesMeshIntegration.h)在原时机绘制。旧 `MeshOpaquePS`／私有深度文件留作历史，不再是 Opaque 生产依赖；保留文件不代表仍运行两套 Opaque 渲染。

迁移必须证明既有 CS 链路确实消费了正确的 Mesh 表面及所需输出，保留旧透明、几何／帧域有效性、预算与故障保护；不能先拆掉能工作的路径再以空接线宣称完成，也不能把当前私有前向永久保留为不必接主链的理由。历史离线 PASS 仅作为其原范围的回归基线，不是架构接入或残留画面问题已经修复的证明。

## 2. 复用事实与不可替代的缺口

以下是对当前 fork 指定入口的只读核对，不是全仓服务穷举，也不是运行证明。

| 当前基础 | 可复用内容 | 不能直接替代的部分 |
|---|---|---|
| [GrassMeshLibrary.cpp](../../CommunityShaders/src/Features/GrassOptimizations/GrassMeshLibrary.cpp)、[资源句柄](../../CommunityShaders/src/Features/GrassOptimizations/GrassMeshLibrary.h) | BSModelDB::Demand、错误码检查、模型树保活、VB/IB 和 descriptor 获取模式 | 路径固定草 LOD，只找首个 TriShape，修改草实例 descriptor；不是公共 Mesh 资产服务 |
| [GrassOptimizations.cpp](../../CommunityShaders/src/Features/GrassOptimizations.cpp) | 实际 VB/IB、实例流、DrawIndexedInstancedIndirect 及参数生产模式 | 依赖草实例记录、引擎 shadowState / dirty-state，R16 用例不构成本项通用索引上限 |
| [EffectManager.cpp](../../CommunityShaders/src/Features/Effects11/EffectManager.cpp) | 自有 VB 与由 VS 字节码创建 InputLayout 的模式 | 全屏 POSITION + UV，不是 Mesh 格式解码或材质系统 |
| [CommonLib 的 TriShape 数据](../../CommunityShaders/extern/CommonLibSSE-NG/include/RE/N/NiSkinPartition.h)、[VertexDesc](../../CommunityShaders/extern/CommonLibSSE-NG/include/RE/V/VertexDesc.h) | rawVertexData / rawIndexData 字段，属性标志与偏移查询 | 字段存在不保证加载后非空、有效或可长期持有；descriptor 查询不是所有打包格式的解码器 |
| [Buffer.h](../../CommunityShaders/src/Buffer.h) | 自有资源、SRV/UAV、RAII 与统一命名 | 不会自动把引擎 VB/IB 转成 SRV 或解码统一网格 |
| [CS 表面与帧链路](../../CommunityShaders/src/Deferred.cpp)、[Lighting.hlsl](../../CommunityShaders/package/Shaders/Lighting.hlsl) | 既有不透明材质、受光及相关输出／消费合同，是流程层接入优先核对的对象 | GPU 实例输入不能未经映射直接替代游戏几何；具体插入点、资源与后续输出仍须冻结，不假设存在现成 NIF 提交 API |
| [LightingCommon](../../CommunityShaders/package/Shaders/Common/LightingCommon.hlsli)、[LightingEval](../../CommunityShaders/package/Shaders/Common/LightingEval.hlsli)、[BRDF](../../CommunityShaders/package/Shaders/Common/BRDF.hlsli)、[PBR](../../CommunityShaders/package/Shaders/Common/PBR.hlsli) | 表面上下文、BRDF 与 lobe 组合基础 | PBRFlags、材质和资源绑定需显式适配；不能无适配整体套用 Lighting.hlsl，也不能将这一限制当作另建渲染管线的理由 |
| [SurfaceMetallicRoughness](../../CommunityShaders/package/Shaders/Common/SurfaceMetallicRoughness.hlsli)、[MeshSurfaceLighting](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshSurfaceLighting.hlsli) | 当前本 fork 的公共 PBR 子集与 Mesh 函数组合，已有数值／回归基线 | 属于现有实现及函数层复用；不是上游通用 Mesh 提交接口，也不是流程层接入完成的证据 |
| [粒子材质输入](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MaterialInputs.hlsli)、[点光](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/PointLighting.hlsli) | 颜色／覆盖／发光来源语义、光源身份、衰减、房间及阴影规则 | 现有中心 RGB 受光不是表面 BRDF，不能恢复逐灯方向或镜面响应 |
| [光照资源窗口](../../CommunityShaders/src/Features/ParticleLightingSources.h)、[IBL](../../CommunityShaders/features/IBL/Shaders/IBL/IBL.hlsli)、[DynamicCubemaps](../../CommunityShaders/features/Dynamic%20Cubemaps/Shaders/DynamicCubemaps/DynamicCubemaps.hlsli) | 生产者授权、显式绑定／恢复、漫反射与镜面环境入口 | 现有粒子窗口不包含全部 Mesh 镜面／逐灯输入；背景 GBuffer / shadowColor 不是粒子表面结果 |
| [排序与绘制](../../CommunityShaders/src/Features/GPUParticles.cpp)、[SortCommon](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortCommon.hlsli) | 旧透明 blend × depth 组、径向分桶、Histogram / Scan / Scatter | 四顶点 strip 不能原样消费可变长度 Mesh；旧透明可后接窄几何桥，不重写排序；Opaque 的几何适配不固定其提交时机或表面链路 |

遵循 [优先复用 CS 原则](../../AGENTS.md#41-优先复用-community-shaders项目长期原则)：共同计算在既有合适层集中，形态只拥有自身资产、几何与必要状态。不为本项引入另一套投影、光源捕获、阴影生产或模拟池。

## 3. 内容接口及尚未冻结的工程项

当前入口为 `[Emitter] RenderMode = Mesh`，配合 `[Mesh] Asset = meshes/...obj` 或 `meshes/...nif`。候选已包含该接口；不新增默认启用的 Mesh 发射器，不随包附带内容作者的 NIF／OBJ 资产。

确定的接口责任：

- Mesh 资产引用区分 NIF / OBJ 或由显式扩展名确定；同一内容可有多个子网格，不以“首个 shape”作为默认完整结果。
- 每发射器指定资产，子网格通过稳定材质槽映射表配置 PBR / Unlit；实例不在每帧随机改用另一资产。
- 几何、姿态、尺寸、旋转、材质与预算分别配置；不把材质开关藏在形态编号或复用 padding 中。
- World / Emitter / Velocity 与 Live / AtSpawn 沿用既有姿态语义；三维初相／角速度补足 Mesh 需求，不伪装成 Cross 单轴自旋。
- 全局 Mesh 资源峰值预算与每组提交三角形预算均可配置，默认值已确认；独立硬件／整数表示检查永远有效。
- PBR 与 Unlit 是显式模式；资源不可用不意味着自动从 PBR 切换到 Unlit。

**工程细节已获用户授权自行收敛，当前接口见[实施参数表](#13-实施参数与证据边界g1-候选)与[材质和设置接口](#14-材质映射与设置接口候选)。**配置键、布局、导入白名单及安全限额已有实现和模块测试；主链预算、故障回滚、真实绘制窗口及冻结回归各有对应版本的离线证据，见[交付索引](#12-当前交付与关联)。这些结果不证明 CS 流程接入、真实引擎 NIF Demand／安全数据读取、游戏整体验收、性能或 VR 已通过。不得借工程收敛改变已确认使用范围或质量目标，也不以此授权另建独立渲染体系；新的产品范围选择仍需用户确认。旧形态字段的缺省与校验语义不变。

没有资产、空资产、未知类型、无法满足属性合同或超限的内容必须被拒绝并明确诊断，不回退到球形发射、程序精灵、首个子网格或错误材质。禁止把尚未冻结的接口示例当作可直接安装配置。

## 4. NIF / OBJ 归一化合同

### 4.1 共同输出及所有权

两入口的目标是相同的不可变资产描述：

- 顶点：局部位置、几何／着色法线、UV、切线与 handedness，以及明确声明的可选顶点颜色。
- 三角索引、子网格范围、稳定材质槽、资产局部包围体、源身份与格式版本。
- 子节点变换烘焙或显式记录，但只应用一次；保留作者坐标、单位和枢轴，不自动居中、不自动压成单位立方体。
- 每个三角形可确定材质槽；索引和子网格范围均相对自有资产定义，不能依赖当前引擎绘制的 BaseVertex / IB offset 残留。

统一索引至少能表达有效的 32 位索引；不能因草示例绑定 R16 就拒绝可合法归一化的大 OBJ。实际支持规模受资源预算、CPU 解析保护和 D3D11 表示边界共同约束，不承诺所有 uint32 数量均可分配。

模型树引用负责读取阶段保活，自有归一化资源负责消费阶段所有权。缓存键包含 Data 相对资源名身份、导入选项／格式与内容世代，不把资源名身份当作物理来源证明；配置重载和资源重建必须撤销旧引用发布。禁止只保留 raw 指针，或把 COM 引用仍存活误当作逻辑世代仍有效。

### 4.2 NIF 路径及首个技术门禁

NIF 按校验后的 Data 相对资源名调用 `BSModelDB::Demand`，复用引擎资源加载入口；不自写另一套 NIF 文件解析器，也不修改共享缓存中的模型、vertexDesc 或材质。

- 按支持矩阵遍历静态三角几何；保留子节点层级变换与材质槽。骨骼／动态控制器等越界能力应明确拒绝，不静默烘焙为错误静态外观。
- 根据实际 descriptor 核对 stride、属性偏移、位置精度、UV／法线／切线打包编码、顶点数与索引范围；不能仅调用 GetSize() 就声明支持。
- 优先验证受支持数据的安全读取；rawVertexData / rawIndexData 非空检查仍不足以替代长度、格式与读取时机证明。
- **不得假设引擎 VB/IB 带 SRV 绑定标志。**若需复制到自有缓冲或 staging，应读取实际 D3D 描述，证明复制兼容性，再执行显式格式转换。CopyResource 不会做顶点解码。
- 资源初始化／资产变更时的一次性转换可以作为候选路径；不得演变成逐帧 CopyResource + 阻塞 Map。资产准备必须有明确线程和引擎 API 合法时点，不在每粒子／每次 Draw 内 Demand 模型。

**G0 未通过前不得宣称 NIF Mesh 已接入。**若目标布局不能安全归一化，记录具体缺口和失败样本，不以 OBJ 已成功代替 NIF 验收，不悄悄删掉已确认的 NIF 入口。

### 4.3 OBJ 路径

OBJ、MTL 及 DDS 纹理按校验后的 Data 相对资源名经 `BSResourceNiBinaryStream` 读取，不以 loose 文件存在为前提；资源不可用、超限或读取不完整须明确拒绝，不发布部分资产。

OBJ 导入必须覆盖独立位置／UV／法线索引、合法负索引、重复顶点展开、组和材质槽。多边形须做可验证三角化；凹多边形不能无条件扇形展开。退化、自交或无法可靠三角化的输入明确拒绝，不输出越界面。

缺少法线／切线时，可在资产阶段按明确规则生成；平滑组、硬边、镜像 UV 和退化 UV 的处理需冻结并有对照测试。不能用一个世界向上法线冒充所有表面，也不能为使用法线贴图偷偷丢弃镜像手性。

MTL 不是完整材质兼容承诺：只提取已声明白名单的静态纹理与常量，PBR 参数由明确材质映射提供；不把 Ns、传统 Ks 或自定义扩展无条件当作粗糙度／金属度。NIF 和 OBJ 的显式配置覆盖优先级一致，不产生两套最终着色模型。

### 4.4 路径、数据及材质校验

资产、MTL、DDS 纹理引用统一解析为 Skyrim Data 资源命名空间中的安全相对资源名；拒绝绝对路径、`..`、UNC／驱动器／设备名、无效 UTF-8 等非法输入。所有派生引用均校验，不只检查入口资产；资源名校验不因后端来源而放宽。

运行时资源来源信任 Skyrim Data 资源命名空间及用户已配置的 mod 环境，遵循引擎资源优先级。这不是物理同根沙箱：游戏主链不再以 Win32 `CreateFile`／`GetFinalPathNameByHandle` 证明物理同根作为前置，也不声称凭资源流句柄证明 `BSModelDB` 缓存对象的物理来源。

运行期通过引擎读取资源不授权实现者访问、改动 MO2 或游戏安装树；引擎后端兼容性与来源覆盖须由对应现场验证，不由离线夹具追认。

计数和乘加先用宽整数检查；解析前后都验证大小与有限性。异常索引、截断数据、过长记录、递归过深、材质／子网格数量失控及空容器应有确定拒绝路径。资源预算不是 CPU 解析保护的替代品；CPU 上限表是 G0 必需产物。

资源长度校验只缓存名称／长度，打开的流立即释放；OBJ／MTL 读取完成后也立即关闭，NIF 跨线程只保留必要的 root／VB／IB，不累计长度校验流。Atlas 每个唯一 DDS 读取前将当前剩余 CPU 额度扣除路径、读入临时对象与分配余量，连同单文件上限一起下传 `OpenResource`／`ReadAll`；不能先分配完整 DDS 后再以最终拒绝冒充峰值受控。

CPU 预算覆盖本 feature 显式拥有的解析、返回字节、不可变 DDS 快照、mip／容器及工作区，不是整个进程内存承诺。Skyrim 流在打开／解压时的内部容量与全局缓存没有完整可测契约；`Size()` 不证明其分配上界，不能用固定每流元数据费用或离线替代流追认真实后端内存受控。缩短流寿命避免由本 feature 累积这些未知缓冲，实际引擎开销仍需单独测量。

材质差异不能拆散透明顺序：纹理采用可按槽索引的自有资源集合／兼容数组；多数组尺寸归一化、sRGB 与线性数据分离、mip 成本计入预算。复用 [既有贴图归一化经验](../issues/texture-array.md)，不假定本机 DirectXTex Resize / GenerateMipMaps 可用；法线、标量数据不能沿用 sRGB 颜色过滤而不适配。

## 5. 姿态、尺寸、模拟与紧凑状态

- 主粒子持续保存绝对世界位置；资产局部顶点先应用资产节点变换，再应用显式尺寸／逐轴比例和实例旋转，最后加粒子位置，按现有相机契约投影。不得重复减相机或更换引擎当前 viewport。
- 完整旋转含节点 roll、配置偏转、出生随机三维旋转及模拟秒角速度；明确局部／世界轴与乘法顺序，并用基向量数值测试钉死。复用 Cross 数学和姿态来源规则，但不重新解释其 32B 私有状态。
- 非均匀缩放的法线用逆转置；切线变换后对法线正交化，镜像变换配合绕序、切线 handedness 和背面规则处理。零尺度不求逆；退化几何不输出 NaN / Inf。支持范围及非法负尺度策略在配置表冻结，不用隐藏 abs() 改写作者意图。
- 尺寸／颜色生命周期曲线、逐粒子 size / RGB 乘数只应用一次。新增随机流不推进旧发射随机流，不改变旧形态的随机位置、寿命或颜色。
- 可持久推导的数据不重复存储；逐粒子必须跨帧保存的姿态／角速度等才进入按 Mesh 配额分配的侧车。布局在 G1 前逐字段冻结，并同时核对 CPU / HLSL 偏移、世代、槽复用及字节成本。
- 复用 Early 唯一更新、同帧失败不重试、暂停冻结和资源世代发布；Draw／多视图回调不推进旋转或模拟。死亡／新生覆盖旧侧车；资源恢复不能用新空侧车解释旧存活实例。

## 6. PBR 子集及无光照模式

本节规定需要保持的材质表达与数值语义，不授权在 Mesh 内维护独立表面渲染管线。不透明材质的执行位置和输入／输出必须服从[CS 职责边界](#11-mesh-与-cs-的职责边界)；当前公共 helper、槽位和私有前向细节仅作现状与回归依据。

### 6.1 材质输入与明确不支持的内容

表面输入包括 BaseColor、Opacity、法线／切线空间法线贴图、Metallic、感知 Roughness、材质 AO、独立 Emission；保留既有粒子颜色／尺寸／生命周期来源语义。Metallic / Roughness / AO / Normal 为线性数据，BaseColor / Emission 的纹理颜色空间须显式标识并正确转换。

采用金属度工作流：从介质 F0 与 BaseColor / Metallic 建立镜面 F0，金属端不残留非物理的完整漫反射；从感知 Roughness 到 BRDF 参数的映射、最小粗糙度和参数区间必须沿用或窄适配 CS 公共约定，不能在各灯重复写不同公式。介质 F0、贴图通道、常量／贴图优先级、缺省和非法值策略在 G1 前冻结；本文件不将未确认数值伪装为既有接口。

不支持头发、皮肤／次表面、布料、clearcoat、各向异性、parallax／视差遮蔽等全部 TruePBR 特殊模型。读取 NIF 不意味着继承其全部 PBRFlags，读取 OBJ / MTL 也不自动变成 PBR 材质。

### 6.2 直接光与阴影

将片元绝对位置、相机相对位置、N / 几何法线、TBN、V、UV 及导数映射到所接入 CS 表面链路的实际合同，由既有材质／受光流程负责相应评价与组合。公共 BRDF / context / lobe helper 的复用是必要基础，但不能代替正确的执行时机和完整数据流；缺口优先在合适的既有公共入口作窄扩展，不在 Mesh 内并行维护 GGX、Fresnel、光照归一化或长期独立的光照组合管线。

太阳与点光分别评价 diffuse / specular，镜面不能经当前粒子 ComposeMaterialInputs 再整体乘 BaseColor。输入光色必须处于评价器期望的颜色与归一化空间；ENABLE_LL 是运行期开关，不能写死 1/π，也不能把现有已归一化粒子 RGB 再送入会归一化的表面评价器。

点光优先复用既有 CS 点光／阴影消费链路的光源身份、房间／cluster、衰减、阴影与有效性规则，按实际表面保留逐灯 L 和片元位置；若使用冻结快照适配，须证明其与生产者同帧／同源，不能把当前 Mesh 私有快照结构当作长期独立光照管线的前提。不能从中心累加 RGB 逆推 L，不能借背景像素的 shadowColor，也不能未证明覆盖就用中心灯列表漏掉照到网格边缘的灯。

使用显式 opt-in 的 [公共太阳与 L4 组合合同](./l4-transmittance-consumption-plan.md)：native 阴影保留，T 只乘太阳一次，对太阳 diffuse / specular 一致生效；环境／IBL／局部光／Emission 不乘。不得把 T 塞入深度矩、不改 native-only 入口、不把 Mesh 的 opticalDepth 注册成介质生产源。

### 6.3 环境与资源窗口

漫反射环境使用真实表面 N，复用 CS 的 SH / Skylighting / IBL 及遮挡组合，不能固定世界 Up，也不能重复叠加已被 IBL 替代的 DALC。

镜面环境反射优先复用 CS 既有环境组合及 DynamicCubemaps / IBL 生产授权、N / V / Roughness 与 lobe 权重；现有粒子 diffuse IBL 不等于镜面 IBL。若接入适配需要新增槽位或资源窗口，producer 状态、世代和失败中性值须显式捕获／绑定／恢复，不能只 include 后读取其他 pass 残留的 t30 / t31 等资源。

缺失某项光照资源仅使对应项按已冻结合同中性退出，并提供可区分诊断，不把整个 PBR 改成 Unlit、不采样背景反射冒充网格结果；该路径是降级行为，不是缺失项目已经通过验收。

光照与几何帧域分离；后续接入应复用所选 CS 生产者的帧／世代合同，不另发明 Mesh 光照时钟。旧透明适配合同如下：b8 `MeshLightingPublication.y`、CPU `ParticleLighting::Frame`、冻结点光及 LLF `Ready` 均使用 CS 的 `State::frameCount`；原生 Opaque 使用[表面 source publication](#65-显式-opaque-原生表面通道)的 b9，保留同一 CS 帧域，不强行沿用透明 b8 容器。PS 通过既有 b5 `SharedData::FrameCountAlwaysActive` 检查同一渲染帧；不得使用独立递增的 b1 `GPUParticles_FrameIndex`，也不得使用会被时域开关置零的 `SharedData::FrameCount`。b1 / b4 继续保护粒子模拟与几何发布，不改生产者编号、缓冲布局或过期保护。错帧／缺失 core 仅使受光项中性退出，独立 Emission、Opacity 与 Unlit 契约不变；帧号以 uint 相等比较，0 是有效回绕值。对应门禁见[跨帧域 GPU 回归](../../tools/gpuparticles-regression/run_mesh_lighting_frame_probe.ps1)，必须覆盖 CS／模拟计数不等、Temporal Off、过期／超前发布与 uint 边界。

### 6.4 Unlit、覆盖与透明合成

Unlit 不依赖太阳、环境、点光、BRDF 或 L4 输入；输出采用 BaseColor 与独立 Emission 的无光照组合。旧透明模式的 Opacity、生命周期覆盖、贴图 UV、深度测试、近距离淡出、软交界及雾继续生效；“无光照”不等于“无雾／永远可见”。

PBR 与 Unlit 均保留现有 Additive / Alpha / Premultiplied 语义。coverage 对最终可见表面结果只应用一次，避免把高光重复染色或把 Emission 当灯照。旧模式即使 Opacity=1 仍是透明前向，不自动升级为不透明；旧雾继续使用 `float4(color*opacity,opacity)*fade`，其中 EHF 覆盖因子为 `1-fog.w`。透明闭壳内部／实例相交仍受[实例级排序近似](#71-必须保持的不变量)约束。

<a id="65-显式-opaque-私有前向通道"></a>

### 6.5 显式 Opaque 原生表面通道

`1-21-0` 候选将 Opaque 从晚期私有前向移入 CS 表面链路；旧 `1-20-1` 的颜色／私有深度与雾探针只作为[历史证据](#12-当前交付与关联)，不追认为新路径通过。以下描述生产合同；当前离线证据及未验边界见[交付与证据索引](#12-当前交付与关联)，不把候选离线通过扩为真实引擎与实机验收。

`[Emitter] BlendMode=Opaque` 仍仅允许 `RenderMode=Mesh`，显式 opt-in；不迁移旧配置，不从 Opacity=1 或 NIF diffuse alpha 推断该模式。保留 PBR／Unlit、RGB tint、独立 Emission；Opacity／顶点 alpha／生命周期 alpha／软交界不作为连续 coverage，表面 alpha 恒为 1。连续透明仍选择旧 Alpha／Premultiplied／Additive，不引入 cutout。

**提交与深度**：

- [原生适配](../../CommunityShaders/src/Features/GPUParticlesMeshSurfaceRuntime.h)在 z-prepass 末确认七类实际 Draw 钩子完整覆盖，并一次准备全部 packet、材质／几何、Shader、CPU 上传与必要共享消费者；全部成功后才写主深度。钩子缺一类时在首个深度写入前拒绝本次 Opaque，不能让漏观测的 Decal 更新 F 而 N 仍被授权。DIRECT draw 以实际 `quota×faces` 的宽整数、配置预算和表示界检查，不将默认 1M 当硬限；死亡槽由 GPU 有效性裁掉。
- Depth On 写真实 main。Depth Off 在独立深度／R8 coverage 中保留该域最近表面，按显式 coverage 早归并 main，供原生阴影重建；Terrain Blending 仅在 `coverage==1` 处覆盖 native min，不能把 Off 吞回背景。原生几何后对同一冻结 Off 数据再归并，颜色匹配该 Off 深度，不再生成一套不同的 coverage。
- 早期成功深度的颜色提交不因可选受光／晚期消费者刷新失败被撤回。若晚 Merge 失败且原生几何已覆盖早 Off，保留冻结 Off 色不等于能回滚 main 到早期值；该故障帧不具有完整深度一致性保证，必须显式告警。D24S8 的成功 Mesh 深度清普通表面 stencil 身份为0，不能继承背后物体的 focus index；discard／孔洞／深度失败不清。资源身份改变不得向旧主链表写回。
- Opaque-only 历史侧车记录先前实例变换及有效性，接入既有 motion 输出；出生／槽复用／重载／无历史按合同中性。只为 Opaque 配额分配，不扩为全粒子 T2，不扩大 64／304／272B 主布局。

**材质、受光与共享消费**：

- [MeshDeferredVS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshDeferredVS.hlsl)只适配 GPU 几何与原生顶点接口；[MeshDeferredPS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshDeferredPS.hlsl)进入同一个 [Lighting 主体](../../CommunityShaders/package/Shaders/Lighting.hlsl)，复用材质／逐灯循环与既有八 MRT，不新增 Mesh BRDF 或独立不透明灯循环。
- 原生材质按GPU材质表的实际slice selector检查贴图数组，不要求七类数组全部存在。`UINT32_MAX`沿用共享shader的常量／中性路径，不为未使用语义创建假贴图；实际引用的数组缺失或slice越界仍在首个主深度写入前拒绝。Opaque不采样连续Opacity语义，不因Opacity数组为空而拒绘；该规则不改变旧透明覆盖。
- b12 相机与几何冻结于深度生产，b5／b6 在 `StartDeferred` 实际发布世界域后拷入已有快照；不重复调用有状态的 `UpdateSharedData`。所有自定义提交显式绑定、解绑别名并恢复真实 D3D 状态／动态 class instances，不读前一 pass 残留。
- 普通太阳 mask 只接受[实际原生生产凭据](../../CommunityShaders/src/DeferredSurfaceShadowReceiver.h)：已发布且包含 Mesh 的 receiver depth、同帧相机／VPOS、真实 Shader／资源和白清／受认证写入。配套 t14、s14 与48B technique snapshot 必须整体绑定；未知写入撤销，不能拿背景 mask 或依赖开启 VSM 充当资格。半／四分辨率 mask 与 DR viewport 按捕获的原生 VPOS 支持；当前拒绝非零 scene viewport 原点、MSAA／stereo、非零 CB range 及间接 shadow 正授权，不能把这些中性降级说成对应场景已通过。
- 太阳透射保持 `N + T×(F−N)` 的实际色域语义；环境、局部光与 Emission 不被重复缩放。RT6=`(marker=2,T,ambientY)`，RT7=`(N.rgb,1)`；非 source 和默认 native 变体保持原合同。共同组合在 [SurfaceComposition](../../CommunityShaders/package/Shaders/Common/SurfaceComposition.hlsli)、既有 Composite／SSS 完成，不将 T 偷塞 `GetWorldShadow()`。
- main 深度发布仍走 CS 实际消费者。Off 最终归并后刷新既有 ScreenSpaceShadows／EHF；EHF preview 保留 N−1 历史，最终深度使用同一计算主体并仅提交一次 N。失败时保留已有 preview／表面，不复制另一套雾积分或牺牲已接受时间降噪。

**原生 Decal 与 AO**：

- Mesh 颜色在原生 blended decal 之前。公共[双端点桥](../../CommunityShaders/src/DeferredSurfaceDecalBridge.h)对同一个实际 native decal 结果 D 应用 `F'=B(D,F)`、`N'=B(D,N)`；N 表示移除底层 Mesh 太阳项的反事实端点，不是重新计算无太阳 decal，因此不对 D 再乘 Mesh T。
- GP 颜色前将普通表面的 inverse vertex AO 转存匹配的原 R16_UNORM，source 使用 vertexAO=1。Decal 窗口临时恢复这个 R16 为原生 MRT7，原生 draw 正常更新颜色、其他 MRT 与 AO；桥只广播 RT0 结果到 N，窗口末恢复 source marker／T，保留 native 混合后的 ambientY。Composite 的 opt-in t16 仅接受本帧成功初始化的原 R16；null／错尺寸时 source AO=1，非 source 保留原量化回退，不能从 N.r 冒充 AO。
- 每个合格 Decal **增加一次实际原生 draw／PS 执行**，不是零额外受光成本；GPU 性能未测。不合格 Shader／非 PS 副作用／blend 不取消原 draw，只将本帧 source diffuse 的 T 中性化并告警；不关闭 Decal，不以重算私有材质修补。公共 Shader metadata 在实际 Create 时保留一份 DXBC／reflection，用同一 Shader 的私有 COM 数据维持身份，随 Shader 生命周期释放、不全局保活旧 Shader；CPU 存储／创建成本及逐 draw 资格检查成本也未实测。
- extended target、原 R16 借用、固定五阶段 Shader、冻结 R11 snapshot、候选／退休重叠全部计费；退休立即释放不再需要的引擎目标引用，自有 GPU 资源保留到 EVENT。无可提交 Opaque 计划时按 active／retired 所有权清理，不以 exact Ready 判断是否还拥有旧 lease；foreign 表不被覆盖，EVENT 后停止重复清理，闲置 consumer Shader cache 不触发每帧全状态备份。cache invalidation 不拆毁已提交帧，下一次 pre-geometry 事务再重建。无 Mesh 时保留原16槽 Composite 协议，不使用新 t16。

这些行为需以[完整门禁](#9-实施顺序与验收门禁)及其当前源码 SHA 对应证明；WARP 不能替代真实 NIF Demand、引擎对象寿命、实际钩子时序、独显性能或 VR。

## 7. 统一排序与可变三角形消费桥

### 7.1 必须保持的不变量

旧透明模式中，同 blend × depth 的 Billboard / Cross / Ribbon / Mesh 条目在同一排序列表交错；材质、资产类型、子网格或面数不同不能作为恢复整块绘制的理由。沿用当前径向分桶和桶内非稳定次序，不宣称精确 view-Z 排序。显式 Opaque 不加入透明列表，按[CS 职责边界](#11-mesh-与-cs-的职责边界)走[原生表面通道](#65-显式-opaque-原生表面通道)；不得把旧透明的晚期入口重新当作 Opaque 主链。

透明 Mesh 排序单位是完整粒子网格实例，键取主粒子中心；Ribbon 仍是现有子段。Mesh 的所有子网格／三角形在该条目的位置连续消费；这是实例级近似，不保证大网格相交、闭壳透明自交或同一网格内部面的正确前后关系。

没有 Mesh 的组保持旧 shader／draw 路径。Mesh 透明排序关闭或不可用时不进入 Additive 兜底；旧形态的既有兜底合同不变。Additive 可复用高效 indexed instancing 或同一消费桥，但不因此拆散透明组。

### 7.2 建议路径及验证条件

以下排序后桥接约束针对旧透明混组，不改写 Histogram / Scan / Scatter。Opaque 可复用其中必要的 GPU 几何生成能力，但不能因此被固定到透明排序之后的晚期表面绘制；其 CS 接入点另按[职责边界](#11-mesh-与-cs-的职责边界)核对。旧透明桥接路径如下：

1. 从排序引用解析有效条目、形态与实际三角形数。Billboard 为 2，Cross 为 2 × 实际片数，Ribbon 子段为 2，Mesh 为该资产本实例的全部受支持三角形。
2. 宽整数预检之后计算前缀范围，展开三角形引用，保留排序条目先后和同条目内连续次序。不得按网格重新合并、按材质二次排序，或用最大面数对全组补空。
3. 统一 triangle-list 消费，以自有 SRV 顶点／索引拉取生成几何；程序平面映射为原 strip 的两个等价三角形。生成间接参数，不把数量回读 CPU。
4. 每三角形引用可采用“排序条目编号＋条目内三角形编号”的 8B 候选表示；它不是最终布局承诺。最终布局与其工作缓冲须计入预算并数值证明引用、世代、材质和形态解码无别名。

该桥接、GPU 前缀／展开、统一 VS 及主 Feature 模拟／排序／绘制接线已落盘，并有真实混组 sort → bridge → VS/SO → indirect PS 的离线证据；**2026-11-14 基线的完整 Release 主构建已通过，整体验收尚未完成**。现有混组通过范围为 Unlit／Premultiplied／关闭深度，不代表全部受光、深度和混合组合已通过。NIF 的真实 Demand、线程与对象／VB／IB 寿命证明仍是前置门禁。可改用经证明等价且更省成本的实现，但不能牺牲排序语义、偷增 CPU 同步或把大网格成本隐藏成空顶点。

混组的 rasterizer / cull / 正反面策略也必须一致可表达：不能按材质切 cull state 打乱顺序。若采用共同 no-cull 加着色器面向判定，必须证明旧形态覆盖、背面法线与镜像实例结果等价，并测量额外片元成本；这不是已经免费具备的能力。

当前正面契约：保留与资产外法线一致的原始三角绕序；引擎当前相机的视图手性与 D3D viewport 转换后，Mesh 专用 `CullNone` 光栅状态显式设置 `FrontCounterClockwise=TRUE`。PS 以此产生的 `SV_IsFrontFace` 为基础，仅用实例缩放的行列式符号纠正镜像，再执行材质单面剔除／双面背法线翻转；旧形态分支不消费该面向值。检验必须包含同引擎手性的非单位 view、透视投影、相反观察方向及奇／偶镜像，不能以单位矩阵或开启 `DoubleSided` 的覆盖测试代替；不翻转模型、源索引或几何法线来补偿光栅约定。实现见[Mesh 绘制接线](../../CommunityShaders/src/Features/GPUParticlesMeshIntegration.h)与[表面 PS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshRenderPS.hlsl)。对应门禁为[真实 VS/PS 面向回归](../../tools/gpuparticles-regression/run_mesh_facing_probe.ps1)：直接提取生产光栅描述符，以 Unlit 覆盖隔离受光帧域，并要求旧顺时针状态被同一覆盖断言拒绝。上述具体光栅位描述当前自绘入口，不要求机械复制到后续 CS 表面路径；迁移时须按实际顶点／投影／光栅合同重新证明正面、镜像与双面语义，不能把该隔离夹具的 Unlit 条件当作用户的材质修复要求。

## 8. 资源预算、超限与故障隔离

### 8.1 已确认的默认值与口径

- **Mesh 新增名义 GPU 资源峰值：256 MiB = 268,435,456 bytes**。可以配置调整，始终受设备与整数硬检查约束。
- **每组提交三角形上限：1,048,576**。透明混组统计整个组桥接实际提交的所有形态；Additive 对单次发射器提交同样检查。它不是“每个网格可以有这么多面”，也不是所有组一帧总数上限。
- 不能只统计存活 Mesh 的理论面数后仍按 quota / 最大面数提交更多几何。若实际实现不压缩死槽，预算按真实提交上界统计；若压缩，实际计数和间接参数必须受容量保护，不能假设 CPU 已知 GPU 存活数。
- 资源峰值覆盖所有同时驻留的 Mesh 引入资源；串行组可复用桥接缓冲，但持有引用尚未释放或 GPU 命令尚在使用的资源不能提前当作已释放。

### 8.2 必须列入的资源

| 类别 | 核算要求 |
|---|---|
| 自有资产 | 唯一资产顶点／索引／子网格／材质表、专用纹理数组及全部 mip；共享资产只按实际驻留份数记一次 |
| Mesh 状态 | 逐 Mesh 配额的紧凑侧车、配置缓冲、世代／就绪元数据；不以整个主池大小无条件分配 |
| 桥接 | 三角形引用、计数、前缀／扫描工作区、间接参数、引用／材质辅助表及所有对齐 |
| 共享系统扩张 | 因 Mesh 增加的排序容量、新资源窗口或其它新增缓冲；既有存量不重复计费，替换／增长峰值不可漏算 |
| CS 接入适配 | 按选中链路核算新增的材质／深度／法线／运动信息及临时资源，仅计实际增量；迁移并存的旧私有资源也计峰值，不以“复用 CS”漏账，也不为长期旁路复制整套主链资源 |
| 事务与保活 | 新旧资产／侧车／桥接同时驻留、候选创建失败前已分配项、为了归一化而新增保活的引擎网格 GPU 缓冲；共享资产按保守规则去重 |

统一公式为 `MeshPeak = 自有资产与贴图 + 侧车与配置 + 桥接及工作区 + 共享系统增量 + CS 接入增量 + 事务／保活重叠`；各项按实际归属去重，不能重复计费或漏算。候选 8B 三角形引用在 1,048,576 项时仅该表就占 **8 MiB**，不能把它冒充完整开销；帧工作量还包括 3 × 提交三角形的顶点请求、逐片元点光和覆盖率。

以下点光 snapshot 细节描述当前前向实现的增量账本，不要求迁移后继续保留 Mesh 私有快照：纯 Mesh PBR 的生产需求依据已准入资产和完整主池世代，不依赖当帧 Early Ready；legacy 独立需求不重复计入 Mesh。snapshot 在候选纹理创建前授权，同键 legacy → Mesh 接管也检查完整尺寸；当前及退休分配保留各自归属，旧分配直到真实 EVENT 完成或设备移除才退出账本。`Reset()` 撤销发布并发起退休，不代表总驻留立即归零；预算或生产失败撤销并锁住当帧 Mesh 点光发布，后帧可重试。该全局账在各主准入入口只加一次，不隐入主 runtime 后再次累加。后续改用 CS 既有生产／消费链路时，仍须证明实际增量、退休寿命和失败保护，不以删除私有容器为由省略这些约束。

名义预算不等于进程 VRAM 总量，不含驱动隐藏分配，不能据此保证物理显存足够；实际资源创建失败仍需安全处理。CPU 资产副本和解析临时内存另立限额，不混作 GPU 峰值。NIF 引擎资源若无法可靠取得保守占用估算，应拒绝发布或补足测量，不默认计零。

### 8.3 超限、提交和恢复

所有尺寸／前缀／乘加用足够宽整数预检，再检查 uint32、ByteWidth、资源维度、Dispatch 各维和间接参数字段；可配置预算不能关闭这些检查。必要分块必须保持顺序和有界引用，不能依赖溢出后的 shader bounds check。

- 超资产或状态预算：停用涉事 Mesh 发射器并告警，其他资产与旧形态保留。
- Mesh 加入后使混组超三角形／桥接预算：在提交前确定性拒绝涉事 Mesh 内容并重建组计划；不删除旧形态、不减旧 Cross 片数、不截断 Mesh 面数。多个 Mesh 竞争的归因／准入次序在实现表中明确并测试，不能由 unordered 容器遍历或 GPU 到达次序决定。
- 所有可能失败的 CPU／GPU 资源准备尽量先完成，再提交可消费计划。候选部分创建失败释放候选，旧非 Mesh 计划用无分配回滚保留，不能让异常逃逸游戏。
- 已提交命令不可回滚；设备丢失等提交后失败不得重试模拟／重复混合或复用旧 indirect count。撤销当帧 Mesh 发布，按设备生命周期恢复；不能声称此类失败一定仍能画出旧形态。
- 每帧／世代清理和发布计数，零有效三角形写零绘制参数；失败路径不消费上一帧表。重载、shader／设备重建使资产、侧车、材质与桥接世代一并失效；正常逐帧 Reset 不重建或重编译。
- 告警按配置世代／资产或发射器／原因去重，运行错误限频；提供预算分项、被拒内容和有效配置。禁止逐粒子日志、正式 PS UAV 探针及逐帧阻塞读回。

所有 D3D 资源统一命名，复用 RAII。状态守卫按实际触碰范围保存／解绑／恢复，含 IA topology、layout、VB / IB（若绑定）、VS / PS / CS、可选 GS / HS / DS 与真实动态 class instances、CB / SRV / UAV、sampler、rasterizer、OM / viewport 及资源别名；不能假设现有轻量守卫已经全覆盖。

## 9. 实施顺序与验收门禁

**CS 流程接入候选已实施，以下门禁不是无条件完成表。** 当前合同见[原生表面通道](#65-显式-opaque-原生表面通道)；必须证明几何、表面与后续消费者贯通，不能把“使用公共 helper”作为接入验收。`1-20-0` 基线、引擎资源读取改造及 `1-20-1` Opaque 的离线检查只证明各自冻结实现和夹具覆盖的范围；原始证据与包身份见[交付与证据索引](#12-当前交付与关联)。**G6 已补充2026-11-22当前已测环境的用户实机视觉验收**，见[实机记录](../issues/mesh-particles.md#1-实机验收记录2026-11-22)；G0 的真实引擎 NIF Demand／线程与对象／VB／IB 寿命完整证据及G6全部组合仍未逐项签收，不能以叶模块、WARP结果或总体视觉回报补齐。

| 门禁 | 必需证据与停止条件 |
|---|---|
| G0 双入口可行性 | 静态 NIF 真正 Demand 及受支持 descriptor 解码／数据长度与读取时点安全、OBJ 真实解析，均产出统一资产；OBJ／MTL／DDS 通过引擎资源流读取；两个子网格、局部变换、枢轴、硬边／镜像 UV、错误资产对照；CPU 上限和相对资源名保护表齐全。NIF 不能归一化则停止宣称双入口成立 |
| G1 接口／接入合同冻结 | 参数、缺省／非法值、纹理通道／颜色空间、PBR 子集、CPU / HLSL 逐字段偏移、侧车身份与完整资源峰值公式；另明确实际 CS 回调／绘制时机、材质／define／绑定、坐标／色空间／帧域、深度／法线及所需运动信息和后续消费者。未知硬约束先闭合，新增产品选择由用户确认，不预设已有通用 NIF 提交 API |
| G2 数值与生命周期 | 真实生产变换／更新入口测试、资产等价对照、完整旋转与法线／切线、暂停／重载／槽复用，及所选 CS 链路同帧／同源／多视图有效性；基于任务开始时实际工作树冻结基线，不拿 HEAD 覆盖已有修改 |
| G3 几何提交与 CS 消费 | 分别证明 Opaque 经所选 CS 表面链路实际消费正确输入／输出，以及旧透明真实排序和几何桥、间接参数、VS／PS 合成；覆盖全 Mesh、全透明、混组及失败负对照。只查源码字符串、include helper、mock draw 或复用旧晚期窗口通过记录均不算流程接入 |
| G4 受光、后续处理与故障隔离 | PBR／Unlit、逐灯／环境／L4／LL 数值测试，深度／法线／所需运动信息与雾、时序等实际消费者的行为检查，资源失效与峰值边界、真实 D3D 状态／alias／class instances 恢复；负对照必须成功编译后被行为断言拒绝，不能以关闭正常功能规避失败 |
| G5 完整离线与打包 | C++ 主门禁、所有新增 stage / define 的 HLSL 检查、旧路径与保护文件／字节码回归、独立合同与质量审查；报告区分真实生产入口、夹具替代和仍需实机的边界。之后 prepare 并逐项核对 DLL / shader / ini 字节及匹配版本的包清单，不提前打包 |
| G6 用户实机 | 后续提供完整、匹配版本的验收矩阵，由用户安装／运行并回报双入口、姿态、表面受光、CS 后续处理、透明交错、重载和 GPU 耗时；VR 单独验收，不以 WARP 或数值通过代替。本轮不代跑实机或修改游戏／MO2 环境 |

后续 G5 使用项目入口：`tools\cs-build-task.bat` 看 `TASK_BUILD_EXIT=`；`tools\cs-check-shaders.bat` 看真实日志中全部 stage / define 的 `*_EXIT=`，不能依据 wrapper exit 0；`tools\cs-prepare-shaders.bat` 后核对 AIO 内容。新增／删除 stage 同步校验脚本及 feature ini 版本，新增 define 同步变体检查。`1-20-0`／`1-20-1` 是历史基线，当前源码 feature 版本为 `1-21-1`，不修改 CS 项目 `VERSION=1.9.0`。本轮实施需重跑当前输入的 C++／Shader／整合门禁后再生成匹配包；首轮构建或准备后继续改源，不得沿用旧产物作为最终交付。既有参考规则见[项目门禁](../../AGENTS.md#3-构建与校验本项目的实际门禁链)。

## 10. 可判定验收清单

| 编号 | 前置与动作 | 期望结果／证据 |
|---|---|---|
| AC-1 双入口与层级 | 制作等价 NIF / OBJ，含两子网格、非零枢轴及非单位局部变换，使用同材质映射 | 归一化拓扑与位置／UV／法线按冻结容差一致；两部分均显示、材质槽正确，不自动居中／缩放，不仅取首个 shape |
| AC-2 解析负例 | 输入合法负索引／凹面以及越界索引、截断资源、空资产、自交面、资产／MTL／纹理中的非法相对资源名、不可用／超限／短读资源 | 合法输入按合同解析；非法输入或读取失败在发布前拒绝并有明确原因，不出现空容器首元素访问、越界或部分成功冒充完整资产 |
| AC-3 变换 | 同一非对称网格施加三轴姿态、三维角速度、非均匀尺度、镜像与零尺度 | 与独立参考一致；N 与变换后切向量点积在容差内，切线手性／绕序正确，退化无 NaN；数值容差在 fixture 执行前固定 |
| AC-4 生命周期 | 同帧 Early / Late / 多视图重复、暂停恢复、死亡槽复用及同容量重载 | 更新至多一次，暂停不推进、不补债；新生不继承旧姿态，旧世代不可消费，正常 Reset 不创建资源／编译 shader |
| AC-5 混组与顺序 | 不同面数／不同材质 Mesh 与 Billboard / Cross / Ribbon 在已知不同桶中交错，执行真实排序／桥接／绘制 | 引用顺序符合原分桶、条目内部连续，旧 strip 两三角形等价；无遗漏／重复／越界／形态分块，零条目 indirect count 为零 |
| AC-6 PBR | 固定灯位分别改变 Metallic、Roughness、法线贴图，再仅移动相机；用独立参考／共享评价器约定对照 | 金属端漫反射与 F0 组合正确，粗糙度改变 lobe；保留 CS 的能量守恒与视角相关 Fresnel；在 Fresnel 相同的受控视线对照中漫反射不变而镜面随 V 改变，一般视角下两 lobe 与参考公式一致；Normal 镜像与数据色空间正确，无重复 BaseColor 着色 |
| AC-7 点光／环境 | 两盏不同方向点光单独开关，测试只照网格边缘的灯；切换 diffuse IBL / 镜面环境 producer | 各灯有独立 N·L／高光／阴影，不漏边缘灯；环境用表面 N，镜面随 N / V / Roughness；缺失项按合同中性，不读背景或残留资源 |
| AC-8 L4 / LL | 注入 T=0.5，对照 native-only，分别在 LL 两态及无有效 L4 场执行 | 太阳 diffuse / specular 均为 native-only 一半，不是四分之一；环境／局部光／发光不变，无额外 π 倍误差，失效 T=1 |
| AC-9 Unlit 与覆盖 | 光源全开／全关／资源缺失下绘制相同 Unlit，切换混合、Opacity、生命周期、雾与深度 | 无光照颜色一致，Emission 独立；覆盖／雾／软交界与各混合公式正确且只应用一次；PBR 不因缺资源自动切 Unlit |
| AC-10 预算临界 | 峰值和三角形数分别取上限−1、上限、上限＋1；新旧资源重叠，多个 Mesh 竞争及分配失败 | 边界按已冻结口径接受／拒绝，计入混组旧形态、纹理 mip 和事务；不静默减面，拒绝归因稳定，准备失败保留旧非 Mesh 计划，提交后失效不复用旧计数 |
| AC-11 状态恢复 | 预设真实非空 IA / shader / class instances / CB / SRV / UAV / sampler / OM / viewport，覆盖正常、异常及 alias 路径 | 对实际改动状态逐项恢复，正常路径无 D3D debug error / warning；负对照由行为检查发现，不用“调用了 guard”代替结果 |
| AC-12 旧路径与打包 | 禁用 Mesh 及开启混组分别运行旧回归、stage / define 门禁及 AIO 字节检查 | 三主布局不变，无 Mesh 旧 shader 变体 DXBC 一致或逐项解释批准的差异；Cross / Ribbon / Volume / L4 不扩验，所有所需新文件确实入包 |
| AC-13 CS 流程接入 | 以冻结的接入合同追踪实际几何提交、材质评价、光照／阴影消费和输出资源；注入错材质、错帧及缺失输入负例 | 真实 CS 链路消费的是当前 Mesh 表面，而非背景、旧世代或私有晚期颜色替代物；太阳／环境／局部光／雾按实际合同组合且不重复应用。独立 oracle 拒绝负例；调用公共函数或保留私有 DSV 不单独构成通过 |
| AC-14 深度与后续消费者 | 在选定 CS 链路下检查场景及 Mesh 自遮挡、旧透明交错、法线／材质输出、所需运动信息及雾／时序等消费者；覆盖相机／实例运动、暂停／重载和失效 | 各消费者读到同一帧、正确坐标与有效性的 Mesh 数据，不因晚期仅写颜色而漏识别表面；保留旧透明行为。正常 CS 设置为验收基线，不能靠关闭 TAA、切 Unlit、改双面或旋转模型代替接入修复；未覆盖的消费者明确列为未验 |

PBR 的每个公开参数、两种导入器的支持矩阵和所有拒绝／恢复行为，必须映射至上述断言或补充专属断言。AC-13／AC-14 还须逐项对应真实入口、生产者与消费者、资源身份和捕获帧；夹具替代必须标注边界，不能以旧 helper 数值、晚期窗口或 DXBC 回归替代新接入证据。不能用单个演示资产、截图或“无崩溃”代替整个合同验收。独立审查分别判断 spec 与 quality，不能仅根据 worker 自报通过。

## 11. 用户实机步骤与证据边界

**当前已测环境已于2026-11-22根据用户回报完成实机视觉验收，见[实机记录与保留边界](../issues/mesh-particles.md)。以下是保留的通用验收矩阵，不是本次新增排查请求，也不表示所有条目都已逐项实测。** `1-21-0`基线已完成Release、2377项Shader及完整37项＋8专项离线门禁；`1-21-1`可选贴图数组修正的编译／定向回归及归档另按[交付索引](#12-当前交付与关联)记录，不冒称本次文档落档重跑这些门禁。不要求用户继续逐项关闭功能测试；不能混用旧DLL、不同版本Shader或同版本不同补丁的身份结论。历史 `1-20-0`、资源读取补丁及 `1-20-1` 的安装顺序不是当前默认步骤。本轮不自动安装、修改MO2或启动游戏。

1. 同时放置等价 NIF / OBJ 测试发射器，围绕观察并移动相机：预期两资产轮廓、枢轴、子网格与材质一致，出生后世界位置不跟相机漂移。
2. 使用世界／完整节点／速度姿态、Live / AtSpawn、非均匀尺度与三维自旋：预期节点 roll 有效，锁定语义正确，法线不随拉伸错误翻转；真实暂停后不转，恢复不补跳。
3. 对非金属／金属和不同粗糙度样本切换太阳、两方向点光及环境；再对照 Unlit：预期表面方向／镜面变化正确，Unlit 不受灯光影响但保留雾与遮挡。
4. 与旧透明形态交错观察，再关闭排序或主动制造资产／预算失败：预期不按资产整块覆盖，不偷换 Additive，诊断指出拒绝的 Mesh，旧形态准备路径保留。透明闭壳内部／大网格相交仍按公开近似边界判断，不能冒称 OIT。
5. 同容量 Reload、资源恢复及退出／加载场景后观察：预期无旧世代闪现、上一帧 indirect count 复用、错误侧车继承或长期丢失恢复。
6. 在明确网格面数、实际提交三角形、粒子数量、光源与覆盖率下记录更新／桥接／绘制 GPU 耗时及资源峰值；不能只用 FPS 比较。VR／多视图画面与性能另行回报，不由非 VR 测试追认。

7. 在用户自行配置、引擎可解析的 loose／BSA／MO2 虚拟资源环境中验证同名覆盖与双入口：预期遵循引擎资源优先级，OBJ／MTL／DDS 由资源流读取，NIF Demand 不因缺少物理同根 loose 文件被拒绝。资源流成功不证明 BSModelDB 缓存的物理来源；未覆盖的后端与组合仍标未验。
8. 后续 CS 接入候选按[接入与消费者验收](#10-可判定验收清单)提供正常设置下的场景／自遮挡、相机与实例运动、雾／时序及旧透明交错场景：预期 CS 实际消费者正确识别 Mesh，不只是在最终颜色上盖出模型；不可用输入有明确失效行为，不以关闭 TAA、换 Unlit、双面或旋转模型作为默认修复或验收条件。

以下资产／配置日志模板保留自 `1-20-1`（尖括号代表运行值，并非本轮已观察结果）；它们不能单独证明 CS 流程接入已完成。`1-21-0` 的 native shadow receipt、AO／Decal 与深度发布失败另有明确告警，不能把中性降级当作全部消费者通过：

- 新资源入口：`[GPU Particles] Mesh asset source: Skyrim resource system (NIF=BSModelDB, OBJ/MTL/DDS=BSResource streams)`。仅证明选择了新入口，不能单独证明 Demand、画面或 GPU 完成。
- 配置已拥有请求：`[GPU Particles] Mesh configuration <generation>: <count> owned requests; GPU peak=<bytes> tri/group=<count>`。
- 资源事务提交：`[GPU Particles] Mesh resource <generation> matched main <generation>: emitters=<count> vertices=<count> triangles=<count> resident=<bytes> peak=<bytes>`。这只证明资源准备提交，不证明可见画面、GPU 完成或真实 NIF Demand。
- 输入拒绝：`[GPU Particles] Mesh '<file>': asset rejected: <reason>`；超预算可出现 `aggregate peak admission rejected`、`Mesh shadow snapshot rejected`。
- 绘制失败：`[GPU Particles] Mesh draw unavailable: <reason>; no Mesh fallback`，不得把它解释为自动改画 Billboard 或 Additive。

候选不预置启用 Mesh 的演示配置；内容作者需提供符合白名单的静态 NIF／OBJ，并按[参数表](#13-实施参数与证据边界g1-候选)和[材质接口](#14-材质映射与设置接口候选)配置。离线数字探针只证明其覆盖的数值与控制流，NIF 引擎对象寿命、实际资产布局和独显／VR 性能仍需对应现场证据，不虚构已通过的实机结果。

## 12. 当前交付与关联

本节按版本／任务保留证据与包身份，不是默认安装步骤。`1-20-0`、资源读取改造、`1-20-1`、`1-21-0`原生接入与`1-21-1`可选贴图修正分别判断；同版本的后续缓存补丁也不等于同一DLL。**2026-11-22用户已确认当前已测环境Mesh实机视觉验收并授权落档**，见[验收与交付身份记录](../issues/mesh-particles.md)。这一新增回报不追认历史门禁重跑，不补齐完整G0／G6矩阵、性能或VR；保留[实机边界](#11-用户实机步骤与证据边界)。

**`1-21-1` 可选贴图数组修正（2026-11-20）**：只改原生预检与版本元数据，HLSL、64／304／272B布局、发射排程及旧透明语义不变。常量材质不需要凭空分配七种贴图数组；被实际引用的SRV和slice仍须有效，Opacity不参与Opaque连续覆盖。

- [现场观察摘录](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/site-observation.json)记录用户回报`alive=1`、`spawned=0`及不可见；授权只读日志已明确模型资源提交成功、原生Shader编译成功，随后被`Native surface material array unavailable`拒绝。`spawned`只表示上一模拟帧新增数，单次Burst后为0不等于未生成。该证据不追认全部NIF引擎寿命或原PBR斑驳已通过。
- [Release构建](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/project-compile/run07-optional-material-arrays/result.json)实际退出0，398项C++／构建输入稳定；生成的feature版本为1-21-1。[AIO／INI准备／addon](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/stage01/result.json)三阶段实际退出0，399项输入稳定，自动部署OFF，旧输出保留。
- [独立定向回归](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/regression01/verification-result.json)通过：扩展生产版129770断言／0失败，其中保留原11场景30586断言；新增25材质场景与208项真实像素检查。实际`Atlas::Build`另有11场景／382断言，常量PBR／Unlit生成0数组、仅Base生成1数组；缺view／slice越界／空表均在首深度前零提交。冻结修前完整回调、移除守卫、放宽slice上界三个负例均成功编译后被原断言拒绝。229个Shader文件／246条include边一致，复用原SDK字节码；不拿`1-21-0`的2377项Shader或完整37＋8历史PASS冒充本补丁全量重跑。引擎资源／帧准入仍有受控夹具边界，真实Atlas矩阵不冒称游戏资产到完整回调的端到端实机测试。
- [最终归档清单](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/archive01/package-result.json)记录87文件匹配addon与本轮六文件源码修复快照的逐项字节／SHA、ZIP身份及读回检查；候选前置是本fork的CS 1.9.0基础数据，源码修复快照需已有`1-21-0`源码树，不是独立工程。使用`GPUParticles-Mesh-1-21-1-optional-materials-fix.zip`整包匹配替换，不混用旧DLL、不同版本Shader或仅改版本INI；不包含用户发射器／雕像资产，也不改用户现有配置。
- [独立ZIP复审](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/archive-review01/audit-result.json)1650项检查／0失败，87个运行文件与6个源码快照的路径／CRC／字节／SHA、DLL构建身份和feature版本均匹配。这是2026-11-20交付时的冻结审计，不将2026-11-22落档文档倒写进原源码ZIP。
- 本补丁含DLL，仅点INI Reload不会替换已加载DLL；实际引用缺失／越界的保护保留。交付时agent未安装或运行游戏；2026-11-22已据[用户反馈](../issues/mesh-particles.md#1-实机验收记录2026-11-22)闭合当前已测环境画面问题，不再沿用旧截图标成当前未验收，也不扩为旧透明PBR逐项复测、GPU性能或VR通过。后续同版本缓存补丁的身份单列于[交付记录](../issues/mesh-particles.md#4-交付身份与本次落档核对)，不要求回退旧DLL。

**`1-21-0` 原生接入（2026-11-19 离线实现候选）**：代码合同见[原生表面通道](#65-显式-opaque-原生表面通道)。证据根为 `CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/`；任务开始时冻结实际脏工作树，不以 HEAD 覆盖用户修改。

- [最新 Release 主构建](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/project-compile/run06-final-ownership/result.json)为真实 `TASK_BUILD_EXIT=0`，398项C++／构建输入前后稳定，无 C++ warning／error，自动部署OFF。首轮run03／run05保留为历史，不能代替当前所有权／Draw覆盖门控修复后的 DLL。
- [原生材质与布局矩阵](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/native-surface01/decal-layout01/source-run01/suite.json)保留 native／透明／depth／receiver／IBL 条件，并有120组实际旧／新 PS 的八 MRT 布局映射逐位对照；[Composite 独立 AO](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/native-surface01/decal-layout01/composite-run02/suite.json)7060条件／307023断言、5个成功编译故障负例被拒，WARP诊断0。默认 source31项／Composite12项 DXBC 相同；仅保留冻结基线警告，不称全 Shader 零诊断。
- [Terrain Off 深度与真实调度](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/terrain-off-depth01/run-20261118-200952-669/results.json)8179断言、29次有效Dispatch，含四种输出视图缺失时的零提交／不增长代数、默认 warm-cache 序列及3个编译成功负例；WARP诊断0。引擎资源边界受控，不冒称真实 hook 已运行。
- [当前普通太阳资格／元数据 SDK](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/surface-shadow-receiver01/run-pointwise-getter-20261118-2326/results.json)637检查／53中性场景，加23项真实安装证据getter检查通过；半／四分辨率和DR、实际CS Shader映射、VPOS Unmap及7类Decal Draw接线、逐路缺hook／恢复和失效帧不得重新开放均已覆盖，3个编译成功负例被拒，WARP诊断0。已冻结父补的完整类型include及getter。其Decal owner为元数据夹具，不冒充真实桥接GPU或实机。
- [完整 Shader 门禁](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/final-gate01/worker-native-gate01/bridge-final01/full-20261118T132454-a2ca3523/final-summary.json)2377项全实编、全部EXIT=0、缓存0，209输入前后稳定，实际依赖113文件。2726条告警中2720为已知签名，另6条LegacyVertexMain/X4000为首次覆盖，不冒称新增回归或全零诊断；5个Bridge固定入口为0告警。原3600秒超时run不计通过；完整重跑5332秒，后台总时限14400秒。
- [当前完整回调整合](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/native-window01/run08/suite.json)11场景／30586断言，另2场景／26断言验证实际bridge-only inactive／construction-failed清理；实际60draw／28dispatch，6个成功编译故障负例被拒，D3D debug告警／错误0。native t14生产者在本夹具中仍为受控拒绝授权；真正Shadow资格由独立SDK检查，完整target owner由下一项证明，不把边界代替成同一整机运行。
- [父接线与真实Draw独立复审](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/decal-parent01/final-20261118-2330/results.json)28正向场景／360断言、4个编译成功负例被拒；foreign inactive、EVENT回收后ownership归零、闲置Shader cache不重复全状态备份、逐路缺hook时首个深度前零提交、7类MAIN／mirror恰好一次均通过，当前可行动发现已闭合。原独立Decal服务的222条未绑定MRT输出丢弃提示属于明示广播边界，不称所有探针零诊断；真正Detours安装、游戏及额外draw性能未验。
- [Shader准备日志](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/prepare-final01/stdout.log)记录 `PREPARE_SHADERS_EXIT=0`；[增量资产预审](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/package-native01/asset-audit-after-prepare02.json)确认23个改动／新增Shader及INI全部有复制覆盖、AIO字节匹配。未收录初始清单的原有DDS／许可证不冒称本次新增；预审不代替最终addon／ZIP检查。
- [匹配AIO／addon构建](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/package-native01/build-final02/result.json)实际两阶段均退出0，398项构建输入及209项Shader输入仍匹配通过门禁的源码；自动部署OFF，旧输出保留。首轮证据包装器因BAT成功标记末尾空格而误拒，修正后以新目录重跑；原失败记录保留，不计产品或行为RED。[独立目录字节审计](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/package-review01/built-final01/review.json)确认87文件／23,710,687字节、完整复制合同及23项改动资产齐全，全部与AIO相等，链接器／AIO／addon三份DLL相等；这不包含final05终态或最终ZIP读回验收。
- [完整旧回归final03](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-native01/final03/result.json)九阶段已结束，但**未通过**；[独立原始证据审计](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-review01/final03/review.json)确认37项中28通过／9夹具编译失败，8专项中3通过／5夹具编译失败，154份日志及20份快照一致（12540文件、1479694016字节，无源漂移）。旧host缺新增Mesh／motion／surface及receiver／Decal声明，不把编译中止当行为RED或数值回归。九个旧夹具文件已完成兼容适配，原oracle／产品源码未改；[生产指纹复核](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/package-native01/production-pin-after-adapters01.json)确认398构建输入与209门禁输入全匹配。[生命周期／L4提取审计](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-adapter01/lifecycle/extraction-integrity.json)、[Cross／Ribbon定向结果](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-adapter01/cross-ribbon/result.json)及完整L3b链均已定向通过，未将仅编译的L4主机当作完整行为验收。[final04独立审计](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-review01/final04/review.json)确认新批已完整结束：36/37及8/8通过，剩余scattering fix子套件因旧提交锚点在编译前退出，整批仍未通过；该提取边界现已修复；[完整fix子套件](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-adapter01/scattering-fix/full-20261119-073243-523/verification.json)确认11项预编译、12阶段顺序及原正负例／dispatch／末尾canonical GREEN通过，原断言保留，新增pending-ready失效检查；旧fixture为temporal=false、depth absent，不覆盖Mesh或EHF GPU history-copy／late refresh。这些定向记录不替代新完整批。final03／final04仍按原FAIL保留；final04的229份日志／stderr及20份快照无源漂移，不把提取／编译失败当作预期行为RED。当前完成结论只依据下列final05及独立审计，不拼接旧PASS。
- [当前完整旧回归final05](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-native01/final05/result.json)九阶段均实际退出0，37项＋8专项全部通过；[独立终态审计](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/legacy-review01/final05/review.json)核对247份日志／stderr、1563产物，54项声明mutation与3项历史RED均先编译成功再命中原oracle，scattering全部子例／真实dispatch／末尾canonical GREEN完整到达。20份快照及独立当前枚举的12540文件／1,479,710,869字节全部一致。127条候选诊断已逐条裁定，无未解释项；8类警告及乱码保留，不宣称零诊断。仅审计等待因连接中断重新挂接，原测试未重启／中断／超时；整批实耗16496.55秒，外层时限21600秒。旧scattering夹具不覆盖Mesh或EHF GPU history-copy／late refresh，相关新链证据仍分别见上文。
- [翻译只读检查](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/package-native01/text-check02/result.json)确认extract `--check`、`--orphans`与sort `--check`全部退出0，无孤立键，翻译及脚本哈希不变。归档中的增量候选必须将DLL／Shader／INI整包匹配使用，前置为本fork的CS 1.9.0基础数据；源码快照仅收录相对任务实际脏基线的完整改动文件与新增编译／门禁输入，不是HEAD补丁或独立可构建工程。最终`package-result.json`提供逐文件字节／SHA、候选ZIP与源码ZIP身份；最终交付消息给出对应文件位置，不用旧DLL或不同Shader混装追认结果。没有新增实机、NIF Demand／线程与对象／VB／IB寿命、GPU耗时或VR结果；每个合格Decal增加一次原生draw的成本也未实测。

**`1-20-0` 基线（2026-11-14）**：以下构建、回归与打包结果只属于该基线，不替代后续资源读取、Opaque 或 CS 流程接入的检查。

- [最终 Release 构建](../../CommunityShaders/build/ALL/mesh-20261114/project-build01/final03-neutral/result.json)：实际退出0，源码不变，编译日志无 warning／error；无自动部署。
- [修正后完整 Shader 门禁](../../CommunityShaders/build/ALL/mesh-20261114/shader-gate01/full02-ac8-fixed/result.json)：661个标记（Mesh 527），全部0、无重复、输入不变；保留2500条既有 FXC warning，不称 Shader 零诊断。
- [冻结旧回归](../../CommunityShaders/build/ALL/mesh-20261114/legacy-regression01/freeze-final-control02/final-summary.json)：37项及八专项全部0；12,453文件、1,478,481,437字节的前后路径集合／SHA一致。isolated 只跳 lighting／L3a 的原位生产变异，其他矩阵与复制式负对照保留。
- 主预算／事务、AC-8 线性透射、完整 Capture→间接 draw→状态恢复已有独立有界复核；最后窗口复核的额外进程运行被权限策略拦截，未绕过，该结论基于源码、稳定SHA、原始状态／像素与负对照核验，不称独立复跑成功。
- prepare／AIO／addon 实际退出均0；[65文件字节检查](../../CommunityShaders/build/ALL/mesh-20261114/candidate-validation01/final02-source-path/result.json)及[ZIP逐项读回](../../CommunityShaders/build/ALL/mesh-20261114/packaging-final01/archive01/archive-manifest.json)通过。工作区增量树位于 `CommunityShaders/build/ALL/gpuparticles-addon/`；旧输出保留 `.previous.N`。

该基线候选 ZIP 为 `GPUParticles-Mesh-1-20-0-candidate-20261114.zip`，5,729,771 bytes，SHA256 `dd37a6620caeb125516f3d0994fa8f186ed3e1054fae7f282449ca551f7e4d04`。任务基于实际未提交工作树冻结基线，不以 HEAD 覆盖原改动；不修改参考事实基线、不部署、不操作 Git 索引。接口见[实施参数表](#13-实施参数与证据边界g1-候选)。

**引擎资源读取改造（2026-11-16）**：NIF 继续由 `BSModelDB::Demand` 加载，OBJ／MTL／DDS 改为引擎流；游戏主链已移除物理同根前置。离线物理文件夹具不参与游戏读取。

- [Release 构建与 AIO DLL 字节](../../CommunityShaders/build/ALL/mesh-engine-resources/build02/result.json)：`TASK_BUILD_EXIT=0`，九个受改生产文件构建前后 SHA 不变，无自动部署。
- [Loader 行为回归](../../CommunityShaders/build/ALL/mesh-20261114/loader01/engine-resources02/probe.stdout.log)：252 项；配套资产解析111项与配置100项通过，生产 CommonLib 语法编译通过。离线 provider 不证明真实引擎运行。
- [完整主事务](../../CommunityShaders/build/ALL/mesh-20261114/transaction-contract01/engine-resources04/behavior.stdout.log)：46 项；新旧资源重叠、CPU／GPU 临界与故障隔离通过，账本错误负对照退出1且命中指定断言。只把资源工厂绑定到夹具 BinaryStream，仍执行生产 `EngineProvider`、Queue、Loader、Atlas 与预算控制。
- [NIF 解码与语法范围](../../CommunityShaders/build/ALL/mesh-20261114/engine-resources-nif02/scope.txt)：34 项离线解码／WARP 检查及真实头文件语法编译通过；真实 Demand 仍未执行。
- 已执行 `cs-prepare-shaders.bat`，`PREPARE_SHADERS_EXIT=0`。本次不改 HLSL／stage／define，不将历史661项 Shader 和37项冻结旧回归记作本轮重跑。

- [资源流专项](../../CommunityShaders/build/ALL/mesh-engine-resources/streams-budget01/probe.stdout.log)：11组／517项，含21个依赖的流寿命检查；活跃流峰值1，合成私有缓冲仅同时持有一份600KiB，不将该数值当作真实引擎缓冲容量。
- [实际 C++ 分配峰值](../../CommunityShaders/build/ALL/mesh-engine-resources/cpp-budget01/positive-whole.stdout.log)：21×600KiB DDS、8MiB额度下，普通／对齐 `new/new[]` 请求字节高水位为8,006,807B，大块 payload 为7,987,915B，超预算 Mesh 拒绝且原非 Mesh 计划不变。[64KiB额度／2MiB源](../../CommunityShaders/build/ALL/mesh-engine-resources/cpp-budget01/positive-atlas.stdout.log)在大块分配／实际读取前拒绝，峰值324B；[两组忽略额度的故障负对照](../../CommunityShaders/build/ALL/mesh-engine-resources/cpp-budget01/scope.txt)均成功编译并以峰值断言退出2。
- [DDS 图集回归](../../CommunityShaders/build/ALL/mesh-20261114/atlas01/engine-resources02/run-exit.txt)：155项、实际 WARP 像素、读入与上传事务正例通过，切片故障负例退出1且命中目标，源码前后不变。
- 独立复审重跑原超限复现与负对照、资源流专项和完整事务，确认分配前额度下传与流寿命两项修复通过。原失败证据保留于[原复现](../../CommunityShaders/build/ALL/mesh-engine-resources/review01/whole-transaction.log)，修复后及独立负对照见[复审正例](../../CommunityShaders/build/ALL/mesh-engine-resources/review01/fix01/whole-positive.stdout.log)与[复审故障例](../../CommunityShaders/build/ALL/mesh-engine-resources/review01/fix01/whole-negative.stderr.log)。结论不涵盖真实引擎后端或游戏。

该次资源读取交付为仅含 DLL 与说明的同版本修复补丁，前置是匹配的 Mesh `1-20-0` 候选及 CS 1.9.0 数据；另附18个改动源码／回归／设计文件的快照，不是独立构建工程。最终 ZIP 及逐项 SHA 清单见[补丁清单](../../CommunityShaders/build/ALL/mesh-engine-resources/package01/package-result.json)。未部署、不运行游戏，不追认 MO2／BSA、真实 Demand、SKSE 调度、引擎对象／VB／IB 寿命或性能；也不能将这个旧 DLL 补丁当作 `1-20-1` 或后续迁移版的替换件。

**`1-20-1` Opaque 修复（历史代码，迁移前架构）**：仍是晚期自绘、私有深度和手工受光，不因以下检查通过就成为目标架构。

- [Release 构建日志](../../CommunityShaders/build/ALL/mesh-opaque-fix/gate05/build.stdout.log)记录 `TASK_BUILD_EXIT=0`；[完整 Shader 门禁](../../CommunityShaders/build/ALL/mesh-opaque-fix/gate-parallel02/summary.json)记录725次真实 FXC 全部退出0、旧661项 DXBC 不变，并保留2628条 X4000，不称 Shader 零诊断。它们不是本轮文档修改重跑的结果。
- [单次 color／depth 像素回归](../../CommunityShaders/build/ALL/mesh-opaque-fix/pixel-singlepass01/suite.json)与[冻结绘制窗口](../../CommunityShaders/build/ALL/mesh-opaque-fix/window-single-frozen01/suite.json)各有生产代码与夹具边界；后者的命名绘制夹具不冒充完整引擎或 CS 主表面链路。旧二阶段方案记录仍保留，不用于证明当前单次绘制。
- 冻结修复包及逐项检查见[打包检查](../../CommunityShaders/build/ALL/mesh-opaque-fix/package01/checks.json)。该包不是 CS 流程迁移包；离线通过也不覆盖用户仍见斑驳的实测反馈，不能宣称整体验收闭合。

**2026-11-18 文档边界修正**：本次只更新职责、目标与现状、接入验收及证据表述；没有修改 C++／HLSL／INI、生成新候选、部署或安排新实机测试。后续实现按[职责边界](#11-mesh-与-cs-的职责边界)和[门禁](#9-实施顺序与验收门禁)另行证明，不能把本次文档状态当作迁移已完成。

- [总纲](../PLAN.md) / [文档入口](../README.md)
- [发射形状与 Mesh 发射暂缓边界](./emitter-shapes.md) / [现有深度排序](./depth-sorting.md)
- [Cross](./cross-billboard.md) / [Ribbon](./ribbon.md) / [帧生命周期](./particle-frame-lifecycle.md)
- [统一材质](./particle-material-inputs.md) / [统一受光架构](./particle-lighting-architecture.md)
- [L4 生产](./l4-transmittance-production-plan.md) / [L4 消费](./l4-transmittance-consumption-plan.md)

## 13. 实施参数与证据边界（G1 候选）

已有工程细节收敛授权不等于授权另建独立渲染体系。本节保留 `1-20-0` 基线接口及现行 `1-20-1` 的显式 Opaque 行为；已实现配置不固定后续 CS 接入时机、槽位或私有资源结构，目标以[职责边界](#11-mesh-与-cs-的职责边界)为准。资源读取以[路径与来源合同](#44-路径数据及材质校验)和[当前来源边界](#143-当前来源与交付边界)为准，各版本离线证据见[交付索引](#12-当前交付与关联)。候选不附带作者内容，也不代表真实引擎资产、实机、性能或 CS 流程接入验收通过。

| 接口 | 当前已实现默认及行为（非 CS 接入完成声明） |
|---|---|
| Emitter.BlendMode | 原 Additive / Alpha / Premultiplied 保持原缺省与透明覆盖；显式 Mesh-only `Opaque` 不自动迁移旧配置，不透明覆盖与最近表面语义保留。原生表面／alpha=1 见[当前合同](#65-显式-opaque-原生表面通道)，职责见[CS 边界](#11-mesh-与-cs-的职责边界)；代码实施与实机验收分别判断 |
| Mesh.Asset | 无默认资产；只接受安全相对 `.nif` / `.obj`，缺失／非法拒绝 Mesh 发射器，不替换形态 |
| Mesh.AxisScale / FlipV | `1,1,1` / false；AxisScale 允许零和镜像，逐分量范围 ±1,000,000，畸形向量整字段回退，不部分写入；FlipV 由资产加载器烘焙并重建切线一次，生产 EmitterGpu.axisScale.w=0，绘制不得再次翻转 |
| Orientation | Source=World，UpdateMode=Live，EulerDegrees=0,0,0，VelocityThreshold=0.0001；阈值 [0.000001,1,000,000]，Euler 每轴 ±360,000 度 |
| MeshRotation | EulerDegrees、RandomMin/Max、AngularVelocityMin/Max 都为三分量零；Space=Local，可选 World；每轴输入范围 ±360,000（度或度/秒），反向区间逐分量交换并告警；随机区间保留跨度，不把两个端点分别取模 |
| MeshMaterial.Shading | PBR，可显式 Unlit；资源失效不自动切换材质模型 |
| PBR 常量 | Metallic=0、Roughness=0.5、Occlusion=1、DielectricF0=0.04；除 Roughness 外均 [0,1]，Roughness [0.04,1] 沿用 CS MinRoughness；非法字段告警保留有效默认 |
| 法线／面向 | NormalStrength=1，范围 [0,16]；NormalEncoding=XYZ，可选 BC5；DoubleSided=false，VertexColor=true；镜像与双面规则须由真实 VS/PS 验证 |
| 额外表面纹理 | NormalTexture、MetallicTexture、RoughnessTexture、OcclusionTexture；标量 Channel 缺省 R，可选 R/G/B/A；空引用明确解绑，危险路径保留拒绝状态，不悄悄换成默认材质；显式材质槽映射优先级见[材质接口](#14-材质映射与设置接口候选) |
| CPU 防护默认 | 单资源128MiB、累计分配峰值512MiB；顶点／三角形各1,048,576；材质／子网格各1,024；层级深度64；单行1MiB。工程限额须可配置且不关闭整数／资源硬检查 |
| OBJ 工作保护 | 多边形工作量默认64,000,000次，可配置；平面容差为尺度×1e-5；保留隐式白材质槽0且计入材质限额，MTL `norm` 为法线贴图，`bump` 高度图不冒充法线 |
| Opacity 通道 | 显式独立纹理默认 R；NIF 原生 diffuse 覆盖取 A。导入源通道经 SurfaceGpu.channelsAndFlags.w 的 bits3..4 传入，PS 对应分量只应用一次；不挪主布局 padding |
| 自有 GPU 叶布局 | State=48B（base quaternion、rotation quaternion、angularVelocity float3、valid uint）；EmitterGpu=192B；SurfaceGpu=112B；各字段偏移静态断言。CPU编译布局检查不替代实际shader反射／GPU消费证明 |

上表不扩大 64/304/272B 主布局。CPU 限额、NIF 暂存、PMR 计费与 GPU 峰值需在统一 host 中闭合，不能因为各叶模块分别不超限就宣称合计峰值安全。NIF 首版白名单和 dedicated R16 缓冲范围证明只是已实现适配路径，实际引擎缓冲布局、材质识别及热重载线程仍需对应验证，不将合成输入／WARP VB/IB 当作真实 BSModelDB::Demand 成功。

以下是当前公共 PBR 窄接口的数值／回归合同，不是独立表面管线的目标授权：它复用 CS `SpecularMicrofacet`、Lambert、EnvBRDF、MultiBounceAO、SpecularOcclusion。使用 CS PBR 工作色：LL 开时材质用解码线性色，LL 关时按 native PBR 约定准备工作色；传统光色在生产者边界只做一次 PBRLightingCompensation，禁止将已有粒子累加 RGB 直接送入。最终 diffuse 与 specular 按 native PBR 分开转换／组合，不对两者总和重复做 IrradianceToLinear。LL 关闭时 diffuse 转换非线性，因此太阳 L4 T 不进入 BRDF 的工作空间 visibility：先计算 `F(nativeSun + nonSolar)` 与 `F(nonSolar)`，再以 T 对二者插值，保留无介质的 native 累加结果和无太阳的非太阳基线；太阳 specular 独立乘 T。最终像素必须满足 `T=.5 → nonSolar + .5×(nativeTotal−nonSolar)`，不能用同样错误顺序的 oracle 追认通过。镜面环境生产者绑定仍不由 helper 包办。迁移时须在真实 CS 工作空间和太阳／非太阳边界保持这些数值语义，不要求永久保留同名 helper、Mesh 私有累加器或手工组合顺序；若需适配，应收敛到合适的既有公共入口并用实际消费回归证明。

已独立运行的配置／路径／预算叶探针及 PBR compute 探针保存在工作区构建证据目录；最终 gate 报告必须绑定当时源 SHA，不用本段文字替代原始输出或作为 G0–G6 的完成证明。早期 PBR worker 的证据曾写入工作区根 `build/`，原始记录保留，后续父复跑使用规定的 `CommunityShaders/build/ALL/mesh-20261114/`；不冒称原记录原本就在规定位置。

## 14. 材质映射与设置接口（候选）

本节记录已实现的材质映射、安全设置与来源接口；历史候选／补丁身份见[交付索引](#12-当前交付与关联)。这些接口在 `1-21-0` 原生接入中保留；接入及后续消费仍按[职责边界](#11-mesh-与-cs-的职责边界)和[实施门禁](#9-实施顺序与验收门禁)证明，不以参数表落盘代替主链消费验收。

### 14.1 材质槽与来源优先级

- `[Emitter] RenderMode=Mesh` 使用 `[Mesh] Asset`；资产采用 Data 相对资源名，不以 INI 所在目录为基准。OBJ 的 MTL／贴图派生引用按相应源资源目录解析并进行相对资源名安全校验，不另加物理同根约束。
- `[MeshMaterial]` 为全局默认／显式覆盖；`[MeshMaterial:<slot>]` 为稳定槽覆盖。OBJ 的 `<slot>` 是区分大小写的材质名；NIF 为遍历后的零基 `shape/N`，不是不稳定的显示节点名。
- 写出 `BaseColor` 或 `BaseColorTexture` 表示完整显式材质替换，可替代不受支持的原生材质语义；只写 Metallic／Roughness 等参数不代表授权忽略未知原生材质。完整替换仍不授权骨骼、动画、危险几何或非法路径。
- 非完整替换按“已导入的有效值 → 全局实际写出的字段 → 槽实际写出的字段”解析；未写字段不以缺省值抹掉导入结果。显式 `Pm`／`Pr` 保留，`Pr=0` 在表面参数包边界收敛至 CS 的 `0.04`，不作为坏 OBJ 拒绝。
- 当前材质采用既有来源选择语义：选中 BaseColor／Opacity／Metallic／Roughness／AO 纹理时，纹理替代对应常量来源，不额外乘一次已被替代的常量；粒子 RGB／生命周期颜色和覆盖乘数仍只应用一次。BaseColor 纹理的 alpha 不自动成为覆盖。
- NIF 原生 diffuse alpha 作为独立 Opacity 的 A 来源；显式独立 OpacityTexture 默认 R。显式空字符串表示解绑，再使用有效常量；危险路径不能被改成空纹理后继续发布。
- Emission 与 BaseColor／受光独立。选中 EmissionTexture 时使用其颜色来源，EmissionStrength 在 CPU 端折入一次；槽显式强度覆盖全局强度，不将两者再相乘。没有显式强度的独立发光纹理采用 1，未配置发光的材质不会因此凭空发光。

### 14.2 全局安全设置

以下字段位于 Community Shaders 的 GPUParticles JSON 设置对象，不是发射器 INI；缺失时使用表内默认。读取要求正整数，畸形／超读取边界值告警并恢复默认；之后仍须通过导入器、内存、设备及整数表示检查。可读 JSON 不等于可以分配相应规模，主设置与导入硬限的一致性须在 G1 最终门禁中核对。

| 字段 | 默认值 | 约束对象 |
|---|---:|---|
| MeshGpuPeakBytes | 268,435,456 | 新增名义 GPU 总峰值，含共享系统增量、失败候选及退休重叠 |
| MeshTrianglesPerGroup | 1,048,576 | 混组／单次 Additive 提交的完整三角形数，不是面片裁剪开关 |
| MeshCpuPeakBytes | 536,870,912 | 导入常驻、临时解析、host 容器与整批 mip 准备峰值 |
| MeshFileBytes | 134,217,728 | 每个实际消费的资产／MTL／DDS 资源，不因流后端不同而放宽 |
| MeshVertices / MeshTriangles | 各 1,048,576 | 单个归一化资产的顶点／三角形数量 |
| MeshMaterials / MeshSubmeshes | 各 1,024 | 材质／子网格数量；仍受导入支持矩阵和纹理数组维度限制 |
| MeshHierarchyDepth | 64 | NIF 树深度及循环访问保护，不关闭类型白名单 |
| MeshLineBytes | 1,048,576 | 文本单行字节上限 |
| MeshPolygonWork | 64,000,000 | OBJ 多边形算法累计操作数，范围 1–1,000,000,000,000，低阈值拒绝而不改用错误扇形三角化 |

### 14.3 当前来源与交付边界

游戏资源读取按[路径与来源合同](#44-路径数据及材质校验)：NIF 使用 `BSModelDB::Demand`，OBJ／MTL／DDS 使用 `BSResourceNiBinaryStream`；不再以 `CreateFile`／`GetFinalPathNameByHandle` 的物理同根校验作为前置。安全相对资源名、资源大小、CPU／GPU／几何／解析预算及错误隔离仍须保留。

`Files::ContentRoot` 如保留，仅作为离线测试夹具，不能据此声称游戏主链仍只读取 loose 文件。运行时信任引擎资源命名空间及用户配置的 mod 环境，不提供物理同根沙箱，也不通过资源流句柄证明 BSModelDB 缓存对象的物理来源。

2026-11-16 读取改造的实现、构建与离线回归已记录于[交付索引](#12-当前交付与关联)。读取契约覆盖引擎流可提供的后端来源，不据离线检查宣称 MO2／BSA 兼容、实机、真实 NIF Demand、SKSE 调度或对象／VB／IB 寿命已经通过；需分别记录对应现场证据。

`1-20-0`／`1-20-1` 为历史 feature 版本；当前原生接入候选为 `1-21-0`，必须携带匹配 DLL／ini、全部新增 Mesh stage／include、公共 `Lighting`／`VertexInterface`／`SurfaceComposition`／`SurfaceCompositionBridge` 与相应 Composite／SSS／深度消费者数据，具体以打包脚本和逐字节清单为准。不能用旧 DLL 补丁混配新 Shader；先构建与校验，再 prepare 并核对字节。完整增量树采用 staging 发布，失败不把半包放入正式目录，旧输出保留为 `.previous.N`。不改变布局／Shader 的同版本 C++ 修复可单独提供 DLL 补丁，但须明确前置为已安装匹配候选数据，并对 DLL 和 ZIP 逐字节核对；2026-11-16 资源读取补丁按此方式交付，不将它当作完整 CS 安装包，也不将其规则套用于新增 Shader 的 `1-20-1` Opaque 修复。
