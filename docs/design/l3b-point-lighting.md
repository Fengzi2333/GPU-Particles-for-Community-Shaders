# L3b：粒子接收集群点光

> 2026-10-30：用户授权记录设计并开始实施。L3a 已实机验收；本文只定义 L3b，不把 L3a 或磁盘残余文件视为 L3b 实现证据。
> 当前阶段：**L3b 已于 2026-11-03 经用户实机确认并授权落档，当前已测环境验收完成。** 粒子正确接受光源投射阴影和环境阴影，无急需解决的性能问题；[整个粒子受光的五层重构](./particle-lighting-architecture.md)及运行时编译回归修复随本次交付闭合。该结论不扩大为 AE／VR、全部投影类型或特殊房间边界已逐项验证。证据与覆盖边界见[实机验收记录](../issues/l3b-point-shadows.md#12-实机验收2026-11-03)。

## 1. 目标与范围

在粒子自身世界位置接收 Light Limit Fix（LLF）管理的点光：颜色、距离衰减、房间限制及有效点光阴影均按粒子位置计算。现有 IBL／SH 环境光、方向光、方向阴影、Lit、Emissive、透明覆盖、雾和混合保持。

范围内：本帧点光数据发布、坐标一致性、房间／PortalStrict 过滤、原始局部阴影图采样、异常降级、资源管理与离线回归。

范围外：F3 粒子照亮环境、L4 粒子投射阴影、T2 运动矢量、T5 间接光、启用 CullCS、MO2／游戏部署与实机代跑。

既有工作边界保持为 `D:\Documents\SSEMod\NewMod\`；工作区 `extern/` 只读、不编译。保留全部 L3a 未提交改动及用户删除，不 reset、不清理残余。

## 2. 用户确认的实施策略（2026-10-30）

1. 阴影：用户确认“能从 CS 拿就拿，没有的先放着；Skyrim 不是所有光源都投射阴影，只要有阴影就能接收”。正常不投影光源仍贡献点光；有效 CS 阴影按粒子位置采样，缺失／无效数据不伪造遮挡、不新增阴影生成系统。对确实缺失的阴影先不应用阴影，不把光源本身静默删除。
2. 房间异常：用户暂不定最终策略，先看效果。已识别的空间按粒子位置做过滤；未知归属暂沿用 CS `RoomIndex<0` 不额外拒绝 PortalStrict 光的语义，仅作为可回报的试用行为，不宣称已解决全部隔墙受光。有效形状／位图越界仍做防护，不沿用上一轮尚未确认的“保守跳过”推荐项。
3. 缓冲：用户接受独立逐粒子 compute＋float4 结果缓冲，百万槽约 16MB。不扩大当前粒子结构。
4. 2026-11-02 局部阴影修复增量：用户确认“预算可接受，实现新方案给我测试”，允许额外最多 32 MiB 显存保存一份私有影图快照，以及需要局部阴影的帧中一次 GPU 内复制；这独立于粒子结果缓冲，不允许变成逐灯多份副本，不新增 CPU 回读。性能仍需实机复测。

不增加新的普通用户配置接口，优先沿用 Lit／Emissive；若核查发现必须改变配置默认行为或引入容量限制，先明确说明并确认，不静默截断。

## 3. 数据流与不变式

已确认的逐粒子路径：

```text
引擎生产局部光阴影，按实际 DSV 记录灯身份／slice／覆盖与生产 epoch
主 producer 返回并解绑 OM → 冻结本帧记录及私有 GPU 影图快照
LLF 本帧更新灯表、房间编号、集群，按最终条目身份关联冻结记录
粒子模拟
逐粒子求光：集群 → 位置房间 → 点光衰减 → 位置阴影
原有排序／绘制，消费点光 RGB
```

```text
lighting = chosenAmbient + directional * directionalShadow + pointLighting
material.rgb *= lerp(1, lighting, Lit) + Emissive
material.a 不变
```

- 粒子 position 始终是绝对世界坐标；消费 LLF 的位置前，显式转换到其建灯表相同的相机相对基准。
- LLF 的灯表、clusterSize、近远面、视图／投影及相机基准必须属于同一生产快照，不能拿当前 draw 遗留 b12 或常量替代。
- 用粒子中心求集群与光距，不能把片元屏幕 UV 与粒子中心距离混合。
- 独立辅助缓冲不扩大现有粒子结构；每帧无效输入必须写入／选择明确的零点光结果，不能显示上一帧或上一槽位的旧结果。
- `Color::PointLight`、Linear 标志、light.fade、普通／ISL 距离衰减及 `Color::VanillaNormalization()` 按现有颜色空间约定处理，不写死 π。
- 不重新引入相机相关的球形法线 N·L，不借背景 AO、ShadowMask 或深度重建位置。
- 仅绑定实际消费资源并成对还原，检查 SRV/UAV 冲突；不引入逐帧阻塞 GPU 回读、生产 PS UAV 诊断或逐帧日志。
- 局部阴影使用生产阶段的实际 DSV resource／mip／slice，不把第二描述符 index 当作写入归属；消费只读取冻结记录与私有图，不以 live descriptor 的 target 是否仍为 kSHADOWMAPS 判定有效。
- 私有图冻结点位于主阴影 producer 完成且 OM 解绑之后、其他 feature 可能改写原图之前。单次生产 epoch 必须独立于 frameCount，同帧重新生产也使旧映射失效；复制兼容条件、设备有效性与 32 MiB 总预算均须显式校验。
- 一份整数组快照不保留已在复制前被覆盖的历史内容：resource／mip／slice 冲突、未知写入／清除、半球覆盖不齐或身份不能证明时，拒绝受影响记录并保留光照贡献，不伪造阴影。资源失败或过期时不能复用前帧图冒充当前。

## 4. 集群输入的事实基线

当前 LLF 在 PS 暴露 t35 lights、t36 lightList、t37 lightGrid；compute 需要自己的低槽位绑定，不能照抄 PS 高槽位。

`GetClusterIndex()` 包含 `FrameBuffer::FrameParams.y` 的第一人称分支；粒子独立 pass 须基于明确的主视图快照验证，而非直接调用后假定正确。

集群每桶目前最多 `MAX_CLUSTER_LIGHTS=256`，光表目前 `MAX_LIGHTS=1024`。这是上游既有容量，不意味着可以为 L3b 任意新增更小的静默上限。所有 index、offset、count 都按实际缓冲尺寸验证，防止畸形数据越界。

粒子中心在屏幕外但精灵边缘可见时，需要有定义的集群外处理；不能直接把“中心不在视锥”当作“精灵无需点光”。近远面边界、零深度及第一／第三人称都进入回归。

## 5. 房间归属

现有 `IsLightIgnored()` 使用 b3 的 RoomIndex／ShadowBitMask，它们来自单次几何 draw，不能给跨房间粒子组共用。

候选方案：CPU 根据 LLF 的本帧 roomNodes 建立紧凑房间空间快照，GPU 在粒子中心判断房间，再和灯的 roomFlags 交集。数据按本帧编号绑定，不能缓存旧索引后直接复用。

已核实工作区 CommonLib 暴露：

- `BSMultiBoundNode::GetRuntimeData().multiBound`；
- `BSMultiBound::QWithinPoint` 与 shape 的 `GetWithinPoint`；
- AABB 的 world center／size，OBB 的 rotation；
- `BSMultiBoundRoom::joinedMultiBoundList` 与 portalList。

但上述 CPU 虚函数不能在 GPU 直接调用。AABB／OBB 的尺寸与旋转语义、组合边界、Portal 共享节点、重叠归属仍需与实际生产数据核对。不能只用父节点／发射器原点／玩家房间代替逐粒子归属。未知形状和超容量按用户确认的策略降级，必须可观察且告警限频。

## 6. 点光阴影生产接口

`LightData.shadowMaskIndex` 是屏幕 ShadowMask 通道，不能当稳定光源 ID 或原始阴影图切片。

每个可消费的阴影光至少需要建立以下映射：

```text
LLF 光源条目／身份
  → 实际 BSShadowLight
  → 原始阴影图资源及数组切片／viewport
  → Utility 投影类型、矩阵、比较深度、bias、fade、采样参数
  → 本帧／资源代次有效性
```

代码中已有 Utility 的 SPOT、PB、DPB 分支，可复用投影与采样算法；输入位置必须替换成粒子中心，而不是原路径由背景深度重建的位置。

`BSShadowLight::shadowmapDescriptors` 暴露 lightTransform、renderTarget、shadowmapIndex 和 port，可作为映射调查入口；这些字段尚不能单独证明与 Utility 的实际上传值一一对应。生产接口核实前不猜测切片、偏移、矩阵方向或 bias 单位。

现有 GPUParticlesUtilityProbe 是诊断且只捕获方向光；不能直接启用其 GPU 回读作为每帧生产实现。优先从 CPU 常量更新或阴影生产 hook 捕获镜像；若只能 GPU 侧取得参数，则评估 GPU 内拷贝／提取，不引入 CPU 同步读回。

同一灯在本帧重新分配阴影资源、光表重排或视图切换时，需要失效或重新映射。单看 shader／SRV 指针存在不算有效。

### 6.1 已核实的实际参数来源

- Utility PS b0：`ShadowSampleParam` 和 `EndSplitDistances`；PS b2：`AlphaTestRef`、`ShadowLightParam` 与点光 `float4x4 ShadowMapProj[3]`。原始图为 t3／t4，普通／比较 sampler 为 s3／s4。见 `CommunityShaders/package/Shaders/Utility.hlsl:278–304`。
- SPOT／PB／DPB 的实际数组 slice 来自 b0 的 `EndSplitDistances.x`，不是 maskIndex。slice 相对实际绑定 SRV，必须纳入 FirstArraySlice／ArraySize 元数据。
- DPB 不做投影 w 除法，两半球在同一 slice 上下半张打包；PB 做 w 除法，背侧不覆盖时返回可见。PCF 需要限制不能跨 DPB 半张。不能把 DPB 当作两个 slice 或常规 cubemap。
- depth 路径 fade 为 `1 - pow(saturate(dot(position,position) / ShadowLightParam.z),8)`，最终 `fade * visibility`；非 depth 路径的 fade 来自 VS，不能混用。
- bias 来自实际上传的 `AlphaTestRef.y`，没有证据表明可直接使用 descriptor.shadowBiasScale 代替。

### 6.2 历史分支已有实现：优先复用，不预设必须新增探针

2026-10-30 继续调查上游参考仓库的全部本地 refs 后，找到了当前工作树之外的实现。此前只搜索当前文件，结论“尚无可复用映射实现”过早；不再把新增 Utility 捕获系统列为必经前置。

只读来源：`extern/CommunityShaders`；参考仓库当前 HEAD 为 `b4e7b08ec`，以下代码属于其他分支，不等于本 fork 的现成功能：

- `origin/shadow-limit-fix` 包含提交 `378071798667032e0b6723a63f4a15494fe84c22`，其 `src/Features/LightLimitFix/ShadowRenderer.cpp` 已实现 `LightLimitFix::CopyShadowLightData()`。
- 同一提交的 `ShadowCasterManager::GetShadowSlot(light)` 明确区分调度器稳定 slot 与 vanilla descriptor.shadowmapIndex；前者防止 ReturnShadowmaps 引起切片漂移，不能用 maskIndex 替代。
- `ShadowRenderer.cpp` 从 descriptor.lightTransform 上传世界位置投影矩阵，读取 light radius，并以 `shadowBiasScale * 0.00025f` 填比较 bias；读取 `kSHADOWMAPS.depthSRV`，发布每 slot 的阴影数据与原始图。
- 同一提交的 LLF HLSL 已有 `GetShadowLightShadow(shadowIndex, worldPositionWS, rotationMatrix, out hasCoverage)`，区分 spot／hemisphere／dual paraboloid，并对双抛物面半张边界限制 PCF。代码注释包含历史 RenderDoc 观察，但这不是当前 fork 的实机验收证据。
- `origin/shadow-occlusion-clean` 包含 `dd506a4342ab1a0015a789eba77bb944d4bfa14d` 和 `5a4087d9269197b7eef56d71ef3578bdbcf8797e`：另有静态／动态 caster 缓存、`UtilityPassReplica`、逐图 RenderShadowmap detour。这是缓存优化实验，不是 L3b 必须移植的组成；提交说明仍标注待实机验证，部分 hook 仅 SE 1.5.97。

对 L3b 的适配方向：

1. 优先参考已有 ShadowRenderer 的 CPU→GPU 参数发布与世界位置采样，不先新建完整 Utility 常量捕获／回读系统。
2. 在本 fork LLF 接纳灯时建立本帧 identity→辅助 shadow record 映射，保持当前 `LightData` ABI。历史分支使用 `shadowMapIndex` 且存在双眼 positionWS，当前 fork 使用 shadowMaskIndex，不能直接覆盖头文件或整段 shader。
3. 当前 fork没有找到上述 SCM API；须按现有引擎生产时序核实 descriptor slot 的有效窗口，加入资源尺寸、光源身份、帧／代次和切片复用判据，不虚构可调用的 GetShadowSlot。
4. 不移植整套阴影调度器、扩容、静态／动态缓存或其用户 INI 修改功能；L3b 只消费引擎现有结果。
5. 不直接 range-for `shadowLightsAccum`：历史 SCM 专门说明该数组的逻辑 size 可能不更新，双抛物面占多个物理槽。优先以当前 LLF 已使用的 activeShadowLights 及其实际接纳列表建立身份映射；需要累积列表时另行验证边界。
6. 仅对适配后仍无法由代码／离线回归核实的差异，才复用既有方向光 Utility 诊断框架做最小实机对照，不把用户重新跑一套探针当默认方案。

历史源码仅导出至 `CommunityShaders/build/ALL/l3b-reference-20261030/` 供定向阅读，没有 checkout、编译或修改 extern，也没有把这些参考文件计为生产实现。

### 6.3 当前 fork 适配审查约束

- 已核实当前调用顺序为引擎 `Main_RenderShadowMaps` 返回后进入 EarlyPrepass，主场景 Prepass 再由 LLF 建表。可在 EarlyPrepass 记录灯身份／descriptor／源图快照，并在接纳灯时重新核对；这能拒绝可观察到的描述符变化，不等于已证明引擎内部图内容的身份和跨阶段生命周期。后者纳入实机验收，不假定必须先新增 hook。
- sidecar 和最终灯表同索引：过滤 hidden／无效灯之后实际 push 时同步发布；普通灯及追加粒子灯保留 neutral record，最终使用相同截断，不能按 activeShadowLights 原始遍历序号索引。
- 历史采样与当前 Utility 不逐值等价：历史 PB／DPB 以 z<0 分半球，当前 Utility 用 z*0.5+0.5<0；历史 DPB 做 w 除法，当前不做；历史 spot falloff 是固定二次形式，当前使用上传指数。descriptor 世界矩阵和 Utility 上传矩阵可能有不同预处理，不能仅替换一个阈值就宣称等价。回归须覆盖非单位 w、背面、接缝与 spot 边缘，并明确采用的参考模型。
- 阴影 range 使用原 NiLight 半径，不能使用 ISL 重算后的 LLF 衰减半径；历史 bias／PCF 参数是可用的实现参考，而不是当前 Utility 实测参数。
- SRV 的 slot 基准依 view 元数据验证，不能一概假设 FirstArraySlice=0，也不能未经判定就减 FirstArraySlice。双抛物面的半张过滤要考虑 Gather／线性采样 footprint；只把采样中心 clamp 到 0.5 仍可能跨缝。
- 房间未知暂不额外拒绝属于本轮试用策略。当前 IsLightIgnored 对 Shadow 光先按几何 ShadowBitMask 返回，不能称其所有光源原本都按 RoomIndex 过滤，更不能直接在粒子 pass 调用它读取背景几何的 b3。

## 7. 实施计划与门禁

### 7.1 本帧生产快照

负责文件：`CommunityShaders/src/Features/LightLimitFix.h/.cpp` 与必要的独立数据合同头文件，不修改原 `LightData` ABI，也不接入历史 SCM 调度器。

- [x] 先用生产合同回归覆盖灯表重排、无阴影图、descriptor 缺失、slot 越界／复用、资源重建和输入过期；编译成功后的预期行为失败才算红灯。
- [x] 在 LLF 接纳灯时按真实灯表索引发布并行 shadow record、房间数据和相机／cluster 快照；普通无阴影灯对应 neutral shadow，而不是从灯表删除。
- [ ] 实机确认 descriptor／slot 有效窗口及图像内容确属该灯。静态已核对收灯位于本帧引擎阴影生产之后，已加入身份／帧／资源／descriptor 重验；这些检查不证明内部图像内容身份，不以全跳过阴影光掩盖待验边界。
- [x] 按历史 ShadowRenderer 的世界位置接口适配 spot／hemi／omni，保留类型、有效性及真实 SRV 切片边界；ISL 用修正后 light radius 做照明衰减，原始阴影投影所用 radius 独立保留，不能混用。

### 7.2 逐粒子求光与消费

负责文件：`GPUParticles.h/.cpp`、新点光 compute／共用 helper、`RenderVS.hlsl`／`RenderPS.hlsl`，必要时更新镜像 GPU 常量。Per-Particle 64B 结构不变。

- [x] 新建针对生产求光 helper 的 WARP 数值回归，CPU oracle 独立计算；先证明当前不含点光输出的路径行为失败，再实现。
- [x] compute 在模拟后、排序／绘制前运行；分配 float4／pool slot 辅助缓冲，活粒子写 RGB，死槽清零。跳过／失败／关闭的帧消费 neutral 值，不复用旧结果。
- [x] 使用 LLF 生产坐标和 view／projection 求 cluster；处理零深度、近远面、屏外中心与可见边缘，逐层校验 lightGrid offset／count／lightIndex。
- [x] 处理 Disabled、fade、Linear、普通／ISL 衰减以及单次归一化；阴影按粒子位置计算，不采背景 ShadowMask，不重新加球形 N·L。
- [x] 在能识别的房间空间逐粒子过滤；未知情况暂按已声明的 CS 语义试用。保护未知类型／索引／布局，不因失败越界或崩溃。
- [x] VS／PS 按真实 global slot 消费计算值，sorted-list 路径不能把 instance 当 slot；Additive、Alpha、Premultiplied 均维持原 Lit／Emissive 与 alpha 公式。
- [x] 显式保存还原所有新增槽位，检查 UAV／SRV hazard；CPU 上传用可写 dynamic buffer 并捕获错误，生产无同步读回或 PS UAV 诊断。

### 7.3 校验、版本与交付

负责文件：`tools/cs-check-shaders.bat`、`tools/gpuparticles-regression/l3b_*`／runner 与 `run_all_regressions.ps1`、feature ini。

- [x] 新 compute stage 加入 FXC 校验并同步递增 GPUParticles feature ini；新 define 组合含 IBL、ISL、sorted、premultiplied、probe 互操作，不改上游 CMake VERSION。
- [x] 独立审查后运行主 C++ build（读取 TASK_BUILD_EXIT）、所有 shader EXIT 与整套回归；故障注入回归串行执行，避免在临时变异源码时编译／打包。
- [x] 运行 shader prepare，比较 workspace／aio 实际 shader 和 DLL 内容，不使用回退残余产物证明成功。
- [x] 文档记录真实完成范围、数值检查与实机步骤；未完成的投影类型或房间形状明确标记，不自动提交、部署或代跑游戏。

## 8. 验收标准草案

- **AC-1 点光数值：** 已知位置／颜色／radius／fade 的灯，普通与 ISL 两路径符合独立公式，包含灯中心和半径外、Linear 标志及线性照明开关。
- **AC-2 材质：** Lit=0、Emissive、alpha、软淡出、雾和三种混合模式保持约定；L3a IBL 既有回归不退化。
- **AC-3 房间：** 同一发射器粒子跨两房间，按各自中心而非 emitter 房间过滤；支持形状／Portal 边界与未知／超容量异常策略均可判定。
- **AC-4 阴影归属：** 背景表面被挡但粒子未挡，以及粒子被挡但背景未挡，两种场景分别得到粒子自身正确结果；有效原始点光阴影不能全部跳过。
- **AC-5 时序：** 同帧灯重排、阴影切片重用、源失效和场景切换不能接受旧资源／旧光源对应；缺依赖与不支持数据按确认策略降级。
- **AC-6 投影：** 第一／第三人称、相机移动、近远面和屏幕边缘，不因错误坐标或背景数据产生点光跳变。
- **AC-7 安全：** 缓冲尺寸／索引受检，资源创建失败不崩游戏，SRV/UAV 不冲突，无每帧阻塞读回；每粒子 VRAM 预算与用户确认方案一致。
- **AC-8 门禁：** 主构建无 C++ 诊断、shader EXIT 全零、独立回归通过、shader 已打包；实机由用户按具体步骤验证，不用离线成功替代实机验收。

## 9. 当前状态

已按第 2 节用户合同实现逐粒子集群点光、有效原始阴影采样与房间试用过滤，维持当前 LightData ABI 和 64B 粒子结构，不移植整套阴影缓存／调度器。逐粒子 float4 结果按 global slot 消费，百万槽额外约 16MB；无效输入选择零点光，缺阴影保留灯贡献。已完成独立复审与离线门禁，具体证据和覆盖限制见下文。L3a 已验收状态与既有未提交改动保持不变；2026-11-03 用户确认粒子正确接受光源投射阴影和环境阴影，无急需解决的性能问题，并授权落档，L3b 在当前已测环境验收完成。以[最终实机记录及覆盖边界](../issues/l3b-point-shadows.md#12-实机验收2026-11-03)为准；下文离线门禁与初版交付保留历史时点含义，不代表最新推荐包。

### 9.1 初版门禁与独立审查（2026-10-30）

父会话重新执行主构建，输出 `TASK_BUILD_EXIT=0`；重新执行 `run_l3b_probe.ps1`，普通／ISL 各 252 检查、生产状态 15、材质 8、实际排序 VS global-slot 8，共 535 项无失败。这些结果仅证明初版已覆盖的场景，不代表最终门禁或实机验收。

独立审查判定暂不通过，父会话已核对以下生产路径并交回同一实现 worker 修复：

- 合法最大池容量 4,194,304 槽，以 64 线程且仅 X 分派会达到 65,536 组，超过 D3D11 单维上限 65,535；需要保持既有容量并覆盖全部槽，不能静默缩池。
- DPB 半 texel clamp 的上界仍可能让 Gather 返回另一半张邻行，现有接缝案例没有让采样实际触及 clamp。补充两半深度独立变化、两侧边缘及不同尺寸的 GPU 回归，再判定过滤 footprint。
- 粒子辅助列表在原 LLF 更新前分配；新增的整体 catch 可能在辅助分配失败后继续绑定旧灯表，而房间编号已变化。需要将粒子专用失败隔离，保持原 LLF 更新／异常行为，不引入新的整场景降级系统。

三项修复均已完成并通过独立只读复审：最大池改为 1024×64 合法二维分派；DPB 每个整数 texel 独立限制所属半图；移除 Prepass 整体 catch，粒子专用分配／快照／相机复制在 `SidecarWork::Try` 内隔离，原 LLF 更新及异常传播保持。修复回归的红灯记录由实现 worker 报告：容量三处 API 尺寸边界失败、接缝 6/24 失败、异常隔离 17/19 失败；父会话重新执行了最终绿灯，未独立重演旧代码红灯。

最终绿灯记录：原 535 项、异常隔离 19 项、半图不变性 32 项及六个容量场景的 25,166,208 次槽／guard 检查均无失败；完整 12 组回归 `ALL_REGRESSIONS_FAILED=0`。主构建 `TASK_BUILD_EXIT=0`；26 项 shader `*_EXIT=0`；`PREPARE_SHADERS_EXIT=0`。FXC 仍报告既有 ExponentialHeightFog／EmitCS 的 X4000 告警，不能称 shader 零诊断。异常 probe 提取真实 Prepass 源体并调用生产隔离 helper，但不是完整游戏 UpdateLights 的端到端故障注入。

故障注入回归与 shader 编译／prepare 已串行执行。首轮一致性检查发现 aio 英文翻译未刷新，已补跑完整 AIO 构建，输出 `AIO_BUILD_EXIT=0`。最终确认 19 个粒子 shader、DLL、GPUParticles.ini 与英文翻译均和工作区源／Release 内容一致。

交付文件：`CommunityShaders/build/ALL/gpuparticles-l3b-1-14-0.zip`，以游戏 Data 相对目录为 ZIP 根，共 26 个文件，逐条解压流 SHA256 与 aio 对比一致。内容范围沿用增量 addon：DLL、GPUParticles shader／配置、feature ini、已有粒子阴影路径所需的两个 VolumetricShadows helper 及其 ini、英文翻译；不是独立完整 CS 安装，需要 CS 1.9.0 基础数据。未覆盖或清理已有 gpuparticles-addon 目录；本次测试请使用这个新 ZIP，不把旧 addon 当作本次产物。未部署、未启动游戏、未提交或推送。实机尚未执行。

### 9.2 用户实机验证步骤（最终离线门禁通过后执行）

本节由用户在自己的游戏环境执行；不要求 AI 操作 MO2、部署或读取范围外日志。离线 probe 的成功不能替代以下结果。

1. **基线与统计**：在已验证 L3a 的场景打开 GPUParticles 面板，记录 `Point lights`、`shadow records`、`room boxes`、`unsupported rooms`。有受管理点光时灯数应非零；有可接纳原始阴影时 shadow records 应非零。数量非零只是输入存在，不是阴影正确的证据。普通不投影灯允许 shadow records 为零，仍应照亮 Lit 粒子。
2. **点光与材质**：让同种粒子经过一个明显带色点光的近处／远处及半径外，检查近处受其颜色影响，远离后平滑减弱；Lit=0 不受点光影响，Emissive 既有自发光与 alpha 覆盖保持，Additive／Alpha／Premultiplied 不出现排序槽位错色或闪烁。保持 IBL 场景对照，不应破坏已验收 L3a。
3. **粒子自身阴影**：选择确实在背景物体上投影的局部光和遮挡物，分别观察“背景在阴影中但粒子在光中”及“粒子被挡但背景在光中”。粒子应以自身位置明暗变化，不能照搬屏幕背景 ShadowMask。检查 spot 边缘、全向光两半球与接缝；若某种光始终没有阴影，记录光类型和面板统计，不把无阴影降级当成验收通过。
4. **移动与切片复用**：第一／第三人称切换、绕光移动、观察屏幕边缘粒子，再进出有多个投影点光的区域及切换场景／读档。期望光照附着世界位置，不随相机漂移，不出现某盏灯的阴影跳到另一盏或残留上一场景结果。
5. **房间试用**：在已知相邻房间／门洞，让同一发射器的粒子跨边界，记录每侧亮暗、门洞过渡和 unsupported rooms。已识别房间应按粒子中心过滤；未知房间暂不额外拒绝可能漏光，这是待用户效果反馈决定的策略，不宣称全部隔墙问题已解决。VR、组合房间和 portal 行为需单独反馈。
6. **稳定性与开销**：在相同相机、粒子池容量、发射器和点光条件下记录开关／前后帧率或已有 profiler 计时，重点比较多灯与屏外 fallback 场景；不要求开启每帧诊断回读。期望无闪退、无明显周期性卡顿；目前不承诺尚未实测的性能阈值。

反馈至少包含游戏运行版本／是否 VR、场景和光类型、统计四项、异常出现的视角与粒子／遮挡物关系。任何现有日志中的 shader 编译失败或资源异常由用户提供相关行；当前不预设新的成功日志字符串。

相关：[L3 总体设计与 L3a](./l3-lighting.md)、[粒子光照](./particle-lighting.md)。
