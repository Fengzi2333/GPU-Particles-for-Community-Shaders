# Cross-billboard：CS 嵌合与通用渲染形态设计

> 状态：**候选实现与离线门禁已完成，实机待用户验收**（2026-11-11）。本轮 DLL/shader 已支持下述接口；未部署到游戏环境，不追认实机、GPU 性能或 VR 通过。
> 用户已确认：实时/出生锁定姿态、世界/完整节点/速度来源、可配置片数与片间角、独立三轴尺寸、固定角/随机初相/角速度、非法参数告警回退。片数上限同样可配置。
> 用户授权工程细节由实现者按通用性与易用性确定，不再逐项询问；不得据此扩大 64B 主粒子结构、改变旧配置或改动已验收 L4。本文落实设计，不授权部署或宣称功能验收。

## 1. 目标、原则与边界

Cross-billboard 为每粒子生成共中心、共轴的多个双面精灵平面。它是渲染形态，不是 Sphere/Box/Cone 发射位置形状，也不是真实密度 Volume。

遵循 [AGENTS 的 CS 优先复用原则](../../AGENTS.md#41-优先复用-community-shaders项目长期原则)：最小化重复系统、独立维护面和额外机制，不裁剪通用表达，不把世界 Z、方形尺寸或演示场景写死。

按实际语义分层：几何只产生局部平面/UV；姿态提供世界正交基；尺寸提供统一尺寸与逐轴比例；材质/受光沿用既有链路；调度保留粒子槽、排序条目、发射器及平面编号各自身份。公共粒子逻辑集中在 GPUParticles 的既有层，只有确有跨 CS 消费者需求才提升到 CS 公共服务。不为未来 Ribbon/Mesh 提前造万能框架。

本项不包含 Ribbon/Mesh 几何、碰撞、OIT、逐面精确排序、法线贴图/PBR 扩展、新体积阴影投射算法或运动矢量。Cross 不新增为 L4 密度生产者。旧 Billboard/Volume 的尺寸、模拟、材质与 L4 语义保持。

## 2. 复用依据与业界参考

### 2.1 当前 fork 代码事实

本表记录接入前的 fork 基础与本项复用边界，不是当前能力的完整清单，也不是对全部 CS/引擎资产的穷举证明；本轮接入状态见本文末尾的离线检查记录。

| 基础 | 已核对行为 | 本项处理 |
|---|---|---|
| [原生粒子](../../CommunityShaders/package/Shaders/Particle.hlsl) | 引擎顶点/PerGeometry 与二维旋转、降水展开 | 参考表达，不直接搬成 StructuredBuffer 的 Cross 生成器 |
| [草](../../CommunityShaders/package/Shaders/RunGrass.hlsl)、[远景树](../../CommunityShaders/package/Shaders/DistantTree.hlsl) | 消费已有网格并应用实例变换，草另有风/碰撞位移 | 不能把交叉片资产等同于 shader 已生成 Cross，不移植独立草树受光系统 |
| [RenderVS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl) | 四顶点 strip；instanceID 定位粒子或排序表；独立绝对中心与片元世界位置 | 扩展现有程序化几何/投影，保留基线分支 |
| [RenderPS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl) | 统一材质合成；自身片元深度软交界、近距离淡出及世界位置雾 | 继续使用，不在每张片复制一套消费者 |
| [GPUParticles.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/GPUParticles.hlsli)、[CPU 镜像](../../CommunityShaders/src/Features/GPUParticles.h) | ParticleData 64B 无旋转；EmitterRenderData 272B，字段偏移有断言 | 两者布局保持；新增渲染形态数据单独成窄接口，不挪 padding |
| [绘制与分组](../../CommunityShaders/src/Features/GPUParticles.cpp) | Additive 逐发射器，透明按 blend × depth 合组；组级 draw 读取共享排序表 | 不按几何形态拆透明组，不恢复整发射器块状覆盖 |
| [SortCommon](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortCommon.hlsli)、[Scatter](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SortScatterCS.hlsl) | 中心到相机的径向距离分桶，桶内原子分配次序 | 保留原键与桶内非稳定性质，不误称视空间 Z 或精确深度排序 |
| [EmitCS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/EmitCS.hlsl)、[SimulateCS](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl) | 同一槽出生写入、模拟积分、死亡后次帧回收；已有出生随机种子及模拟 dt | 在已有发射/模拟 dispatch 加可选辅助状态读写，不新增一套池或 CPU 回读 |
| [粒子受光](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleLighting.hlsli)、[方向阴影](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleDirectionalLighting.hlsli) | 中心采样主要受光，方向阴影含显式 L4；接口另保留屏幕间接项 | 保留所有输入语义，不概括成所有光照都只有中心输入，不新增平面 N·L |
| [节点解析及发射器上传](../../CommunityShaders/src/Features/GPUParticles.cpp) | 现有附着可旋转 direction/gravity，但渲染数据未发布完整节点姿态；发射 ShapeFrame 只有方向构基 | 复用节点身份/生命周期，新增完整姿态快照；不能用一根方向代替节点 roll |
| [轻量状态备份](../../CommunityShaders/src/Features/Effects11/D3D11StateBackup.h)、[粒子补充守卫](../../CommunityShaders/src/Features/GPUParticlesStateBackup.h) | 覆盖 RS/viewport/拓扑及既有槽位；实际组合不覆盖 IA index buffer、GS/HS/DS | 复用后窄补新增绑定，不能假设现成守卫覆盖一切 |

真正缺口是交叉片几何、完整姿态和持久旋转状态，而不是相机、池、材质或独立受光系统缺失。

### 2.2 主流工具的参数惯例

已读取 Unity VFX Graph 官方 [Standard Attribute Reference](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.4/manual/Reference-Attributes.html)：统一 size 与逐轴 scale 分离，angle 用度、angularVelocity 用度/秒，角度按模拟 dt 积分。其 [Orient](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@13.1//manual/Block-Orient.html) 将朝向作为独立操作，Advanced 用两轴建立正交空间。

本项采用上述清晰的表达分离，但不照搬整套 API、坐标轴或存储：Unity Along Velocity 含面向相机的附加行为，**本项 Velocity 不隐式面向相机**。可配置片数、无向平面 180° 排列、下述退化规则及辅助布局是本项目工程决策，不冒称统一行业标准。

## 3. 配置合同

### 3.1 启用、缺省和兼容

`[Emitter] RenderMode = CrossBillboard` 显式启用。保留现有 `Billboard`、`Volume` 与缺省 Billboard；CPU 使用明确的模式枚举分发，不继续用单个 volume bool 兼任三态。现有未知 RenderMode 的告警/回退约定保留。

新增三个语义节：`[CrossBillboard]` 描述几何，`[Orientation]` 描述姿态，`[Rotation]` 描述绕局部 Z 的旋转。首版由 Cross 消费新增参数；它们不是 Cross 几何内部的魔法值，将来其他形态可在相同语义下接入，但本项不顺带改变 Billboard/Volume。旧模式中的新节不生效，出现时给一次“本模式未消费”的提示，不误报为已支持。

| 节/键 | 类型及缺省 | 合同 |
|---|---|---|
| CrossBillboard.PlaneCount | uint，2 | 实际平面数，至少 1；1 允许作为固定空间精灵使用 |
| CrossBillboard.MaxPlaneCount | uint，32 | 每发射器可配置的实际片数上限；不是编译期固定 32，允许调高/调低；仍受硬检查 |
| CrossBillboard.Arrangement | enum，Uniform | Uniform 共轴等角；Step 使用显式片间角 |
| CrossBillboard.StartAngle | float，0 | 度，排列起始角，两种排列均可用 |
| CrossBillboard.AngleStep | float，90 | 度，仅 Step 消费；正/负/零均合法，零表示有意重叠 |
| CrossBillboard.AxisScale | float3，1,1,1 | 局部 X/Y/Z 非负比例；0 合法，允许退化隐藏；不继承节点缩放 |
| Orientation.Source | enum，World | World / Emitter / Velocity；Emitter 指绑定节点的完整世界旋转，不等于发射方向 |
| Orientation.UpdateMode | enum，Live | Live / AtSpawn；锁定姿态，不锁定粒子绝对世界位置 |
| Orientation.EulerDegrees | float3，0,0,0 | 绕局部 X、Y、Z 的配置角度，依次 X→Y→Z；仅作为作者输入，内部转正交基/四元数 |
| Orientation.VelocityThreshold | float，0.0001 | 世界单位/秒，严格正数；低于阈值视为无方向，不影响真实模拟速度 |
| Rotation.Angle | float，0 | 度，固定轴向初角 |
| Rotation.RandomAngleMin/Max | float，0/0 | 度，每次出生独立均匀采样，Min=Max 表示常数 |
| Rotation.AngularVelocityMin/Max | float，0/0 | 度/秒，每次出生采样并保持，可为负数 |

面内固定姿态由 Euler 表达，绕共轴的自旋由 Rotation 表达，两者不反向修改发射 direction/gravity。StartAngle 是平面排列的几何偏移，不是绕任意世界轴旋转。

### 3.2 校验与回退

- 整数必须完整解析，拒绝负数、分数及溢出；float/向量必须完整且有限。标量绝对值大于 `FLT_MAX/8` 时按非法值回退，为后续 float 运算保留余量；向量必须恰好三分量，拒绝第四项及尾逗号。所有检查在传 GPU 前完成。
- 缺字段静默使用表中缺省；非法字段告警并只回退该字段。未知枚举回退该枚举，不重置整个发射器。
- PlaneCount 超过有效 MaxPlaneCount 时告警并回退 `min(2, MaxPlaneCount)`，不是静默截断成一个意外大效果。MaxPlaneCount 为 0/不可表示时回退 32；PlaneCount=0 回退有效缺省。
- 范围对 Min>Max 时告警并交换端点；单端非法只回退该端，再检查顺序。角度在 CPU 用双精度归约；随机范围跨度超过 360° 时保留采样范围的统计含义，不先分别取模两个端点。
- AxisScale 负分量/非有限分量逐分量回退 1；零保留。VelocityThreshold 非正/非有限回退 0.0001。
- MaxPlaneCount 不是关闭整数/资源保护的开关。实际 P、组条目数 N 的乘法用 uint64，提交前检查 UINT32 的 InstanceCount、条目索引及所有资源 ByteWidth。角度索引转 float 所需精度须检查：本方案实际 P 不超过 2^24，保证平面编号可精确转 float；该值是算法表示边界，不是推荐绘制预算。超硬边界的实际 PlaneCount 按非法字段回退，不按某个隐藏质量档裁剪。
- 若有效配置通过但设备无法创建资源，属于资源失败：不凭空画 Billboard、不静默改片数；禁用 Cross 发射/绘制并限频告警，其它形态继续。恢复必须按资源世代重建，不能用新空辅助状态解释旧存活 Cross。
- 告警按“配置世代/发射器/字段/原因”去重，包含原值、有效值；运行期资源失败限频，不逐粒子刷日志。

### 3.3 最小配置和进阶示例

```ini
[Emitter]
RenderMode = CrossBillboard

; 其余发射/材质配置沿用现有接口。
; 不写新增节时：两片正交、单位轴比例、世界姿态、无自旋。
```

```ini
[Emitter]
RenderMode = CrossBillboard

[CrossBillboard]
PlaneCount = 5
MaxPlaneCount = 16
Arrangement = Step
StartAngle = 10
AngleStep = 28
AxisScale = 1, 0.6, 3

[Orientation]
Source = Emitter
UpdateMode = AtSpawn
EulerDegrees = 0, 15, 0

[Rotation]
Angle = 0
RandomAngleMin = 0
RandomAngleMax = 360
AngularVelocityMin = -45
AngularVelocityMax = 45
```

Emitter 示例需使用既有节点绑定入口；不新增一套节点查找。未绑定/失效节点用配置世界姿态回退并去重告警，节点重新有效后 Live 可恢复，AtSpawn 已出生姿态不追改。本轮候选已实现这些字段；此前的已验收 L4 运行包不因文档更新而自动获得 Cross 支持。

## 4. 几何、尺寸与变换顺序

局部 Z 是所有平面的共同长轴；世界 Z 只是默认姿态。第 p 张片，`0 <= p < P`：

- Uniform：`theta = StartAngle + p * 180° / P`。双面平面以 180° 为几何周期，因此默认两片为 0°/90°，不是重叠的 0°/180°。
- Step：`theta = StartAngle + p * AngleStep`。不自动去重；Step=0 或周期重合时，覆盖/亮度叠加是作者明确配置结果。几何周期不授权翻转 UV：实际角度保留 360° 纹理方向。
- 沿用既有完整边长标量 `S = SizeCurve(life/maxLife) * settings.Scale * particle.size`。新增 AxisScale 是比例，不再乘一次世界单位。
- 对角点 `u,v in {-1,+1}`，局部点 `L = (u*S*AxisScale.x*cos(theta)/2, u*S*AxisScale.y*sin(theta)/2, v*S*AxisScale.z/2)`。
- 先非均匀缩放上述几何，再绕局部 Z 施加粒子自旋 phi，最后用基础姿态 Q 转世界：`Pabsolute = C + Rotate(Q, RotateZ(phi, L))`。

因此 AxisScale 描述未自旋局部形体的完整轴向尺寸比例，phi 旋转整个已缩放形体，不会在旋转过程中再被固定世界轴拉伸。每张片有完整 UV；背面不另绘一次，不自动翻 UV；相反方向的平面可表现为 UV 镜像，不做隐藏归并。

先求实际绝对顶点，再按当前相机契约转相机相对、view、clip。雾使用实际顶点插值位置，软交界使用实际片元自身深度；受光中心保持主粒子绝对位置。不把诊断用 WORLD_BILLBOARD/TERRAIN_VIEWPROJ 当正式 Cross 实现。新形态诊断需要明确绕过/支持哪些旧 probe，不让诊断影响正常投影。

## 5. 姿态、退化与时间

### 5.1 世界与节点

四元数采用 xyzw，单位值 (0,0,0,1)，仅在内部使用，不要求作者填写。定义配置旋转 Qoffset 按 X→Y→Z 主动旋转构造，矩阵/四元数乘法在 CPU/HLSL 用数值基向量测试钉死，不能只靠函数名判断约定。

- World：Qbase = Qoffset。
- Emitter：Qbase = QnodeWorld × Qoffset，保留完整节点 roll。使用现有附着解析，不受 `attachRotateDirection` 控制；后者仍只决定既有发射方向/重力。
- 不将节点平移/缩放混入姿态或尺寸。输入矩阵近正交时重建右手正交基；有限但带反射的基，保留 Z，投影 X 到垂直平面、由叉积重建 Y，舍弃镜像尺寸符号。输入退化/非有限回退配置世界姿态，不传播 NaN。
- Live 使用该模拟帧已解析的节点快照；AtSpawn 在发射时保存该帧 Qbase。首版不做帧内节点旋转插值：一个 dispatch 的新粒子共享当前节点快照，但位置仍沿用既有子帧插值，不宣称连续时间姿态采样。

### 5.2 速度对齐与连续性

Velocity 将局部 Z 对齐模拟速度，不隐式跟随相机。出生时以配置 Qoffset 的 X 为参考，投影到速度的法平面并构成正交基；参考近平行时选与速度最不平行的规范轴，固定 X/Y/Z 次序破同值。

Live 在每次真实模拟更新后，以前一帧基础姿态的 Z 到新速度方向构造最短弧旋转，传输完整基并归一化。近 180° 反向时用上一基础 X 作为确定旋转轴；不每帧重新选择世界参考轴，从而避免跨 ShapeFrame 参考轴分支时突然翻 roll。出生/无历史时走初始化规则。

速度低于阈值时回退 Qoffset；恢复运动时从该基继续传输，不保存“最后速度方向”作另一种隐式模式。AtSpawn 只使用出生初速度，之后重力变化不改锁定基。辅助姿态始终不含自旋，防止下一帧把 phi 再带入一次。

### 5.3 初相、角速度与暂停

出生时从已有出生 seed 的独立派生流采样初相和角速度，不额外推进原粒子采样流，不改变已有位置/寿命/颜色随机结果。随机值每次出生写入，不每帧重算；不把有限 PRNG 种子说成全局无碰撞粒子 ID。

`phi0 = Angle + sampledRandomAngle`，`omega = sampledAngularVelocity`。保存当前 phi 与 omega，后续 `phi += omega * simulationDeltaTime` 并归约到有界角度。出生的子帧时间偏置沿用 EmitCS 已有约定：在 Emit 阶段给 phi 应用与 life 相同的 `-(1-t)*dt` 校正，然后 Simulate 加 dt。既有随机 life stagger 不作为额外旋转年龄，不改变旧 life 语义。

暂停不旋转、不更新 Live 基；当前模拟帧的姿态/配置快照保持，与核心生命周期的唯一更新门控一致。菜单 draw 或同帧重复调用不能推进两次。角速度以模拟秒计，不读墙钟；恢复暂停后不补跳过的墙钟时间。CPU 转换/乘法使用 double 检查，GPU 更新前验证有限性；运行期算术溢出令该粒子姿态状态无效、跳过绘制并提供聚合诊断，不向 clip 输出 NaN。

## 6. 数据布局与资源方案

### 6.1 选择：64B 主结构不变，Cross 专用紧凑辅助状态

当前主粒子结构和 padding 不动；EmitterData 与 EmitterRenderData 也不扩展，避免让 Volume/L4 的共享材质 stride 被本项改变。新增窄数据容器服务姿态/几何，不把所有新字段塞给所有形态。

CrossState 按已分配的 Cross 发射器 quota 总和 C 分配，不按全池容量 M 分配。每 Cross 发射器有连续辅助区间：`stateIndex = auxiliaryBase + (globalSlot - emitterSlotBase)`。排序表仍保存 globalSlot；VS 先取主粒子的 emitterIndex，再取该发射器的映射。CPU 固定分区与现有粒子分区一起建立，不需要 GPU 动态分配、查找表或额外排序。

| CrossState 字段 | 字节偏移 | 大小 | 含义 |
|---|---:|---:|---|
| float4 baseOrientation | 0 | 16 | AtSpawn 的出生基，或 Live 的当前/速度传输历史基，不含自旋 |
| float angleRadians | 16 | 4 | 当前轴向相位，包含固定初角与出生随机初相 |
| float angularVelocityRadians | 20 | 4 | 本次出生采样的角速度 |
| uint valid | 24 | 4 | 0 不可绘制，1 已完整初始化；不是粒子世代 ID |
| uint reserved | 28 | 4 | 显式保留且写 0，不默作额外字段 |
| 合计 | — | 32 | CPU/HLSL 分字段偏移和总 stride 均须断言 |

资源为 DEFAULT + UAV/SRV，由 GPU 写，不使用每帧 CPU Map。仅有 Cross 需求时创建；旧配置没有辅助 VRAM。粒子获槽后 Emit 覆盖整个 32B 再发布 valid；死亡清 valid 后回收到原 freelist；VS 同时检查主粒子存活、映射范围和 valid。不存在同帧多线程向一个槽写“半条记录”的消费，Emit/Simulate/UAV→SRV 绑定顺序仍由既有 pass 保证。

主池、辅助映射、辅助资源与配置快照必须拥有匹配的资源世代。更换模式/quota/映射及重新分配时走既有安全池重建/失效路径，主池与辅助状态原子地对外发布；不对旧存活粒子就地套新映射。失败时保持其它可用形态，Cross 停止发射/显示并继续安全回收；恢复辅助资源若无法恢复旧出生信息，必须走有日志的匹配池重建，不能凭空补默认姿态冒充恢复。该恢复可重置整池时应沿用既有重建提示，不宣称旧粒子连续保留。

### 6.2 成本比较

| 方案 | 显存 | 其它代价 | 选择 |
|---|---|---|---|
| 主结构 64→96B | 增量 32M 字节 | 所有形态及主池消费者 stride 改变，未获扩容同意 | 不采用 |
| 全池 32B 辅助数组 | 32M 字节 | 对无 Cross 槽浪费容量 | 不采用 |
| 按 Cross quota 分区的 32B 辅助数组 | 32C 字节 | Cross 多一份读写和窄映射；非 Cross 不读写 | 采用 |
| 减少功能以完全无辅助状态 | 0 | 无法表达出生锁定/可靠随机初相/实时速度连续基 | 不符合已确认范围 |

C=2^20 时辅助为 32 MiB；C=100000 时约 3.05 MiB；C=0 为 0。全 Cross 时总主状态由 64 MiB 加到 96 MiB，与主结构扩容的显存增量相同，**独立缓冲并非免费优化**。优势是旧 64B 布局/非 Cross 带宽与消费者不变；必须报告 Cross 的额外读取和 GPU 实测成本，不承诺一定更快。

### 6.3 发射器数据与同帧快照

新增每发射器 CrossEmitterData（只供 Cross 入口），计划 stride 128B，所有成员用 float4/uint4，明确定义偏移：

| 偏移 | 向量 | 内容 |
|---:|---|---|
| 0 | uint4 modeParams | source、updateMode、planeCount、arrangement |
| 16 | uint4 stateParams | auxiliaryBase、quota、globalSlotBase、resourceGeneration |
| 32 | float4 axisScale | xyz 比例，w=0 |
| 48 | float4 layoutAngles | startRadians、stepRadians、fixedInitialRadians、0 |
| 64 | float4 baseOrientation | 本帧已解析的世界/节点配置基；Velocity 为 Qoffset |
| 80 | float4 rotationRanges | 随机初相 min/max、角速度 min/max，内部弧度单位 |
| 96 | float4 velocityParams | threshold、0、0、0 |
| 112 | uint4 identityParams | emitterIndex、最近真实更新的 updateSerial、与资源重建同步的配置世代、0 |

该表按 emitterIndex 可直接寻址，因此有 Cross 时包含所有发射器条目，非 Cross 条目显式为禁用哨兵；CPU 上传 DYNAMIC + CPU_ACCESS_WRITE，范围和失败路径受检。CS 每发射器更新 b2 同一数据，VS t4 读取该数组；两者由同一个帧快照生成，不能各自重新查节点。

对有 Cross 的混合透明组，VS 仍从旧 emitterRenderData 读取旧材质，再从新容器取几何/姿态信息。已有 272B 材质快照/physicalMaterialScratch 原样保留；新的 Cross 快照以 frame、configGeneration、particleGeneration 对齐早期更新与晚期消费，不能因早期有 Volume 而晚期重建另一份姿态。LateFallback 沿用核心生命周期，只更新一次并发布同源快照。

## 7. 绘制方案与成本决策

### 7.1 选择：保持四顶点 strip，按平面展开实例

沿用原排序表，N 为本 draw 覆盖的粒子条目（含原有未压缩死槽），Pbudget 是该 draw 的平面实例预算：

- Additive：仍逐发射器，Pbudget = 该发射器 PlaneCount；旧 Billboard 为 1。
- Alpha/Premultiplied：保留原 blend × depth 组；Pbudget = 组内实际片数最大值，Billboard 贡献 1。不用配置上限 MaxPlaneCount 当绘制预算。
- InstanceCount = N × Pbudget；VertexCountPerInstance = 4；StartInstanceLocation 保持 0。
- `entry = instanceID / Pbudget`，`plane = instanceID % Pbudget`，**先解码，再读排序表或加 slotBase**。排序索引不能用未经解码的 instanceID。
- 同一 entry 的所有平面相邻，再进入下一个 entry；禁止“先画所有粒子的第 0 片，再画第 1 片”。

混合组中 Billboard 或低片数 Cross 的多余 plane 返回完全相同的有限 clip 位置、零覆盖且初始化全部 VS 输出，不读取无效辅助状态，不形成可见三角形。Billboard 的有效 plane=0 保留原几何/材质语义。纯 Billboard 组保持基线 VS/4N 顶点，不为不在组内的 Cross 承担开销。

VS b2 使用独立 16B DrawGeometryData：uint4(Pbudget、entryCount、resourceGeneration、0)。实际实现按唯一 `(entries, planes)` 缓存常量缓冲，内容在同一资源世代内固定；计划改变时局部创建/上传全部所需对象，全部成功后才发布，不是每帧创建对象。额外成本为每个唯一键 16B 加驱动对象开销，键数不超过 Cross 发射器数加 Cross 组数。

`PrepareCrossDraws` 必须在任何组消费标记及 Additive/group draw 前完成 metadata 和常量事务；失败锁存 Cross 并重建不含 Cross 的原 blend×depth 组，不能吞掉健康 Billboard。`BindCrossDraw` 只绑定已准备对象，不再 Map/分配。CPU 快照分配同样局部捕获失败，不撤销其它形态的帧发布。

单 draw 计数必须通过 uint64 硬检查；不在失败后偷偷拆成形态 draw 或改变顺序。若超 InstanceCount 界限，该组不提交并报明确错误；后续可在保持全序条件下引入分段，但不以越界为由读取截断列表。

### 7.2 与其它候选的量化比较

统一预算 P、N 条目，P>=1；下表为理论提交量，不是 GPU 性能结论。

| 方案 | 实例数 | 每实例顶点/索引 | 总顶点请求量 | 额外资源 |
|---|---:|---:|---:|---|
| 四顶点 strip × 平面实例 | NP | 4 顶点 | 4NP | 无索引/展开列表 |
| 单实例退化 strip | N | 6P-2 顶点 | N(6P-2) | 无；每两片间两顶点连接，含退化三角形 |
| 程序化 triangle list | N | 6P 顶点 | 6NP | 无 |
| 索引 triangle list | N | 4P 局部顶点、6P 索引 | 实际 VS 调用依缓存，不能直接保证 4NP | 索引缓冲与其恢复契约 |

P=2 时分别为 8N、10N、12N 顶点请求；索引方案每实例 8 个局部顶点/12 个索引。平面实例方案沿用现有拓扑、角点和无 VB/IB/GS 路径，在可变 P 下不增加索引资源或第二套前缀扫描，因此作为首个实施方案。此选择是工程决定，不再要求用户挑拓扑；若真实测量否定，按相同功能/排序合同替换。

混合组浪费不可隐藏：总有效平面数 `K = sum(PlaneCount_i * quota_i)`（Billboard 取 1），提交预算 `N*Pbudget`，空平面数是二者之差；例如 999 条 Billboard + 1 条 32 片 Cross，提交 32000 个平面实例，其中 30969 个为空。仍可能代价显著，提供每组预算/有效/空平面统计，不用跨状态拆组换回不正确的覆盖。

不额外新增 GPU 展开/扫描缓冲作为首版默认机制；若用户实测混合组空顶点主导耗时，再独立论证按已排序粒子进行加权展开的方案。不得把上述固定预算宣传为对任意片数分布都最优。排序缓冲保持原最大组容量、每粒子一条；平面数不增加粒子 quota、发射数量、点光结果或排序存储。

### 7.3 状态与绑定

- VS t0/t1/t2 继续主粒子/排序表/旧材质，t3 继续现有点光结果；新 t4=CrossEmitterData、t5=CrossState，不能覆盖 t3。
- Emit/Simulate Cross 变体在原 u0/u1/u2 之外用 u3 写辅助状态，CS b2=CrossEmitterData；绘制前解绑 UAV、再绑定 VS SRV，恢复前先解除自身冲突绑定。
- 新的 VS b2、t4/t5 及可选阶段由 Cross 窄 RAII 守卫保存/恢复；early update 的现有守卫已扩至 CS b0..2/u0..3，并捕获四个输出在所有阶段的 SRV 别名。late draw 仍复用原守卫组合，不扩大为全管线高成本快照。
- 明确绑定 CULL_NONE 的粒子 rasterizer；保留正确 depthClip、scissor 等描述，不直接继承引擎残留；现有轻量备份覆盖 RS，可继续恢复。
- 明确进入 sprite pass 时 HS/DS/GS 为 null；若需主动清空，保存/恢复对象及实际 class instances。参考已有 [Volume 阶段守卫](../../CommunityShaders/src/Features/GPUParticlesVolumeBindings.h)，复用窄模式而不是依赖 Volume 之后才执行的局部守卫。
- 当前选择不触碰 index buffer。若未来改索引方案，当前轻量备份不保存 IB，必须另补 buffer/format/offset，不能声称拓扑已保存就足够。

## 8. 材质、排序与 L4 保护

保持中心径向距离分桶、桶内非稳定顺序，非 view-Z 或逐面精确排序；不顺带重构 Sort。Additive 仍先画，不跨混合/深度状态统一互排。关闭排序或原有排序资源不可用时仍沿用旧功能的逐发射器 Additive 降级；这与 Cross 专用资源失败不同，后者跳过 Cross，不借故障改健康旧形态的混合方式。

全部平面沿用同一材质、覆盖/发光、软交界和雾。主要受光与 native/L4 阴影仍取绝对粒子中心，保留屏幕间接项原接口；不新增平面法线 N·L，不让几何旋转凭空变暗，不重复乘 T。

空间重叠会产生真实的多片覆盖：Alpha/Premultiplied 有自叠加及面间排序误差，Additive 可能更亮，顶视可能暴露薄片。这不通过“除以片数”自动补偿，不改变材质 opacity，更不宣称真体积或 OIT。Step 模式有意重合的片同理。

Cross 不进入仅 Volume 构成的密度请求；τ 前缀、T、太阳矩阵、有限域/边缘过渡、散射权重、覆盖/分辨率/预算均不动。增加 Cross 的 shader 分支不得改变旧生产字节码或实际生产数值。若公共 include 内容变化，即使运行分支未变也需核对实际输出，不能只检查源码字符串。

相关合同：[材质输入](./particle-material-inputs.md)、[受光架构](./particle-lighting-architecture.md)、[帧生命周期](./particle-frame-lifecycle.md)、[深度排序](./depth-sorting.md)、[L4 消费](./l4-transmittance-consumption-plan.md)。现存文档中的历史状态不替代当前源码。

## 9. 实施边界与验证合同

### 9.1 分步落地

1. 配置解析及纯数学/映射用例：将本文表格固化为 CPU 输入检查、向量/四元数约定与 GPU 镜像偏移断言，不添加演示专用轴。
2. 在现有 pool generation 和帧生命周期内建立 Cross 映射/快照/辅助资源；没有 Cross 时不分配、不更新。
3. Emit/Simulate 增加可选 Cross 变体，出生与死亡完整覆盖状态；旧形态仍选旧变体，不能为加旋转改动旧随机流。
4. 同一 RenderVS stage 增加形态分支与实例解码、窄绑定守卫；完整保留未扩展的基线 Billboard 组路径，旧 PS 合成不分叉。
5. 同步示例、i18n 和 shader define 校验列表，运行数值/布局/状态/基线保护检查，再准备 shader 与部署形态。仅工作区打包，不安装或代跑游戏。

本项可以增加 define 变体而不增加 stage；具体 compile 分支须覆盖未排序/排序以及当前保留的剔除编译变体，但不启用已停用 Cull。新增/删除 stage 才按项目规则同步 bump feature 版本；发布版本由实际实施另行决定，不在设计中擅改 VERSION。

### 9.2 可判定验收

| 编号 | 前置条件与动作 | 期望结果 |
|---|---|---|
| AC-1 几何/排列 | P=1/2/5、Uniform/Step、非零起始角及负/零片间角，固定单粒子核对角点和UV | Uniform 两片为0/90°；所有片共轴共中心；Step不去重；无跨实例桥接；背面可见 |
| AC-2 尺寸/顺序 | AxisScale=1,2,3，分别给theta/phi/三轴Euler转角，用数值基向量对照 | 尺寸按完整边长公式、先缩放后自旋再基础姿态；CPU/HLSL结果一致；0轴退化无可见碎片 |
| AC-3 姿态 | World/Emitter/Velocity各测Live/AtSpawn；节点只做roll、重力改变速度、相机环绕 | 节点roll保留；AtSpawn只锁基不锁位置；Velocity不跟相机，重力只影响Live方向 |
| AC-4 退化连续性 | 速度过参考轴极点、近反向、到零并恢复；节点丢失/镜像/非有限输入 | 基有限归一；跨极点无任意参考切换翻roll；反向轴确定；零速及节点失效按合同回退 |
| AC-5 旋转时间 | 固定种子、子帧出生、暂停/恢复及同帧重复draw | 初相/omega只出生采样；子帧校正与本文公式一致；不受随机life stagger影响；暂停不转、同帧只积分一次 |
| AC-6 回收/身份 | 空池、零quota、死亡、反复同槽出生、配置/资源世代切换 | valid在出生全覆盖、死亡清除；无原点残影/旧出生基泄漏；映射/世代错配拒绝消费；不修改主池配额 |
| AC-7 配置异常 | 缺字段、未知枚举、单轴坏值、P>Max、范围反向、NaN/Inf与整数溢出 | 字段级回退/端点交换与日志值准确；硬检查无越界；日志按世代去重，不静默改模式 |
| AC-8 排序/映射 | 同blend/depth混合Billboard与不同P的Cross，包含桶同值、径向距离与view-Z次序不同的用例 | 完整保留原径向桶语义；instance先解码再寻址；同粒子平面相邻；无按形态整块覆盖回归 |
| AC-9 材质/空间 | 三混合、贴图/保底、受光/自发光、墙面遮挡、Softness、近距离及雾 | PS原合成保留；实际片元位置/深度正确；未额外除片数/重复衰减T |
| AC-10 资源/状态 | 注入辅助创建失败/失效、以非null HS/DS/GS及非默认RS进入，覆盖early/late/fallback | Cross按资源失败合同降级；其它形态可用；所有触碰槽及阶段按RAII恢复，无UAV/SRV冲突 |
| AC-11 旧路径/L4 | 无新字段旧Billboard/Volume及相同种子基线，对照实际shader输出与生产资源 | 64B/272B及旧随机/尺寸/受光不变；Cross不加入密度生产；L4生产结果与预算保持 |
| AC-12 成本 | 纯Billboard、纯Cross及999:1高片数混合组，统计提交数/内存/draw | 与4NP/32C公式一致；报告空平面成本；原排序容量不变，无新增常驻CPU回读；GPU耗时另行实测 |

离线检查应运行真实 shader 的几何/索引/姿态数值，用独立 oracle 与故障负对照证明可拒绝错误。不能只用字符串或CPU同算法自证。检查脚本与证据产物留在工作区；本轮已执行的数值用例、两种编译成功的错误 shader 负对照及故障 fixture 的范围见下述交付记录，不把未执行的其它 mutant 宣称为通过。

### 9.3 实机与门禁

实现后改 C++ 跑主门禁看 TASK_BUILD_EXIT；改 HLSL 逐变体检查日志全部退出码，交付前 prepare 并核对 AIO 内容。shader 校验列表与当前实际脚本同步，不照抄历史固定项数。新增界面文案走既有 i18n。

由用户执行固定粒子数/相同屏幕覆盖的纯旧形态、纯Cross及混合组对照，查看绕行/节点roll/速度弯曲/暂停/墙面软交界与L4基线；报告GPU各pass耗时。离线正确不冒充游戏、性能、VR或所有恢复链通过。

首次实机检查建议从一个已经确认可见的非 Volume 发射器复制配置，保留位置/发射/材质，只改 RenderMode 并使用默认两片；再测试 PlaneCount=5、Step、不同姿态/自旋。候选不新增默认启用发射器，部署和内容启用均由用户执行。预期日志含 `[GPU Particles] Cross pool generation`；不应出现 `Cross shaders unavailable` / `Cross CPU snapshot failed` / `Cross snapshot upload failed` / `Cross draw preparation failed`。透明组每300更新帧的 `Cross group` 统计用于核对实际片数预算，不代表GPU计时。

本项不要求用户先主动清除全局 CS shader cache：当前 `Util::CompileShader` 直接从源文件编译这些自定义变体，Cross 按需创建；CS 自身的全局缓存策略仍以其运行提示为准。若专门测试清缓存恢复：健康的纯 shader 失效只重发布冻结快照身份，不推进暂停姿态；编译/辅助状态失步后再清缓存，则走匹配主/辅助池重建并明确记录粒子重置，不能声称连续保留旧粒子。回退运行包时也需还原用户自行修改的发射器配置，避免旧 DLL 把 CrossBillboard 当未知模式回退。

## 10. 已定决策与后续边界

已实现：功能集合、上述作者接口/默认/回退、径向排序兼容、按Cross quota分配32B辅助状态、128B独立发射器数据及平面实例方案。主粒子64B、原EmitterData304B及材质EmitterRenderData272B保持；布局/绑定已完成离线检查，但不等同于完整游戏链已验收。

不再将普通参数或拓扑细节逐个交给用户选择。仅在确需扩大64B主结构、改变旧配置/已验收L4、超出工作范围或其它真正产品边界时请求决定。若实施遇到代码事实冲突，先查证并修订工程方案，不以“为了最小实现”为由删除已确认能力。

## 11. 本轮实现、离线证据与交付

本轮完成候选代码与离线门禁，不部署、不提交 Git。证据目录为 [cross-billboard-20261111](../../CommunityShaders/build/ALL/cross-billboard-20261111/)，属于本地 build 工件，不保证 Git 跟踪；源码证据包另存必要记录。最终汇总入口为 [final-validation.json](../../CommunityShaders/build/ALL/cross-billboard-20261111/final-validation.json)。

- 最终完整 C++ 构建 `TASK_BUILD_EXIT=0`，无 C++ 编译/链接诊断；初轮 Quaternion 类型歧义的失败记录保留，不抹成一次通过。
- 项目全量 FXC 59 项退出码均0；冻结后 Cross 五变体另行重编，Emit 保留与基线同函数的三条 X4000。全量日志共有60条历史/重复 X4000，不宣称零shader诊断。
- 独立 WARP 执行真实 RenderVS（SO捕获）与 Emit/Simulate：499项数值断言；错误实例解码、自旋符号两种实际编译 mutant 均由数值断言拒绝。另以运行期 O3/严格模式及平台/stage宏独立重跑相同用例，不把默认FXC优化设置冒充运行期配置。
- CPU 配置/映射/姿态合同18项；真实窄RAII与early别名恢复9项，D3D debug error=0；旧路径5组GPU结果与冻结基线一致。
- 61份受保护源码保持，四个旧粒子stage及四个L4生产stage的DXBC在各自对照编译配置下逐字节一致；不是整个DLL逐字节一致。
- 独立审查发现的四项失败隔离/暂停/恢复缺陷均已修复；冻结旧源码的七项故障用例RED、修复源码GREEN，并经 [scoped复审](../../CommunityShaders/build/ALL/cross-billboard-20261111/review03/review.md)确认spec/quality通过。隔离fixture执行真实生产控制流，但平台/驱动异常以替身注入，不冒称真实游戏设备故障复现。
- prepare完成，AIO中全部GPUParticles shader与工作源码精确一致；运行包仅为当前已验收L4/CS复用安装上的增量，不是独立CS全量安装。运行/回退/源码证据三包及SHA在 [release01](../../CommunityShaders/build/ALL/cross-billboard-20261111/release01/) 留存。

仍未验证：真实GPU性能、VR、实际节点/暂停/early-late-fallback完整游戏链、非零dynamic class instances及全部设备恢复场景。固定Pbudget混合组的空平面开销已明示，需实机量测。早期六个源目录测试产物因可信回收不可用保留，名单见实施报告；后续产物已转入build，未绕过成永久删除，亦未纳入交付源码。

**当前状态是候选实现与离线检查完成，实机验收待用户回报；不将L4既有实机通过扩为Cross已通过。**
