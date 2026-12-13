# L4：粒子参与场景的半透明遮光

> 状态：2026-11-11，**L4 真实体积透射场生产、场景／粒子消费及 CS 公共入口已实现；当前用户已测环境阴影视觉验收完成**，回报与证据见[实机记录](../issues/l4-transmittance-shadows.md)。GPU性能、VR及未逐项回报的恢复路径不扩验。独立的[粒子帧生命周期基础设施](./particle-frame-lifecycle.md)继续服务 L4、F3 和显示等消费者，不以球体／椭球代理或不透明裁剪投影替代体积。下文保留静态体积接入阶段的历史设计背景；当前生产与消费契约分别以[生产设计](./l4-transmittance-production-plan.md)和[消费设计](./l4-transmittance-consumption-plan.md)为准。
> 本文替代[早期 L4 草案](./particle-lighting.md#5-投射阴影l4未实现)的实现假设。旧稿保留为历史，不再据其“画入阴影 RTV”直接实施。

## 通用投影与发射器开关（1-25-2）

- `Directional transmittance shadows (L4)` 控制透射场，默认关。逐发射器 INI 的 `[Shadow] CastShadows = On|Off` 只管投射，不改 `Lit`、接收阴影或 `DepthTest`。省略时 `Volume` 保持原投射资格，其余形态不投射；非法值告警并关闭该发射器投射。改 INI 后重载发射器。
- `Volume` 沿用真实密度积分；`Billboard`、`CrossBillboard`、`Ribbon`、**半透明** `Mesh` 各用现有几何数据和变换，进入同一光空间三角面投射阶段。相机朝向的片/带用太阳方向替代观察方向，其余姿态不改。投射不使用主相机可见列表或排序结果。
- 半透明面沿用 `[Material] OpticalDepthTexture` 的线性 R 或 `OpticalDepth` 常量保底，乘生命周期 alpha，不从显示贴图的 alpha 反推；常量缺省 0。透明 Mesh 使用发射器的 `[Material]` 遮光输入，不误用 Mesh 显示子材质；其光学贴图单独准入，不改变 Volume 和精灵的旧贴图数组。
- `Mesh + BlendMode=Opaque + CastShadows=On` 只走原生太阳深度，与 L4 开关独立。真实索引三角形直接写入当前太阳级联已绑定的深度目标，复用当前级联已绑定的 `VS b12`（`FrameBuffer::PerFrame`：`CameraViewProj` + `CameraPosAdjust`，与原生 `Utility.hlsl` `RENDER_SHADOWMAP` 一致，不依赖 `RenderCascade` 期间尚未终态化的 `descriptors[cascade].lightTransform`）以及原生比较和偏移；不需要光学贴图，不写 τ、不新增阴影纹理、不代替或改写接收端。仅在室外主太阳的原生绘制窗口允许写入；目标必须有该次生产的深度清除证据，不能延迟补写缓存级联。VR 的原生投射暂不启用，且不会回退写 L4。当前已测环境 `1-25-2` 实机视觉验收已完成，且 L4 面板已区分「无合格 L4 投射源」与「输入未就绪」，见[实机诊断与验收记录](../issues/mesh-native-sun-shadow.md)。
- 共享既有两级联和 32 MiB 透射纹理。薄表面贡献从交点的下一个深度层边界开始（交点恰在边界时从该边界开始），避免沿同一光线在交点之前压暗。完整消光还需当前层内重建；极贴近的接收点或末端无下游层时可能没有可见阴影。这是现有分层场的保守近似，不是精确的硬深度测试。Volume 的已验收积分和接收链不改。
- 室外先关 L4，检查不透明 Mesh 的硬阴影轮廓、移动和熄灭；把 `CastShadows` 改为 `Off` 后重载，预期不再投影。面板的 `Mesh sun depth` 记录实际提交的级联与目标规格；`Native mask bindings` 只记录同资源同切片的直接绑定，不计经原生拷贝的读取。引擎若跳过刷新并复用以前被写过的深度，粒子不能自行擦除原生深度；缓存行为与清理需实机确认。
- 打开 L4 后，核对半透明 Mesh、仅 SourceHistory 的 Ribbon 与 Volume/表面同帧：光线前方不变、后方直射变暗、侧移视角后遮光不跟镜头旋转，同处的两个半透明 caster 透射相乘。逐发射器关不应影响其他发射器或关闭其自身受光。场景性能与 VR 不由离线结果推定。

## 1. 目标与非目标

目标不是在地面画一个暗圆，而是让粒子成为场景中的遮光介质：同一光线上的粒子前方接收点不受其影响、后方接收点按介质透射率衰减；多个粒子叠加；粒子受光与场景受光遵循同一遮光数据。

首阶段研究太阳方向直射光。环境光/IBL、自发光、局部灯光投影、F3 粒子向环境注入光、完整多次散射、VDB 导入不混入本阶段。当前粒子中心受光不能冒充大粒子内部精细自阴影。

## 2. 已由当前代码确定的事实

| 事实 | 源码位置（CommunityShaders 下） | 对设计的约束 |
|---|---|---|
| 主阴影函数返回后执行 EarlyPrepasses | `src/Deferred.cpp` 的 `Hooks::Main_RenderShadowMaps::thunk` | 存在不透明场景绘制前的候选生产点 |
| EarlyPrepasses 更新 SharedData、冻结局部阴影资源、上传方向矩阵，再调用 feature EarlyPrepass | `src/Deferred.cpp` 的 `EarlyPrepasses` | 不应破坏 L3b 的冻结顺序 |
| GPUParticles 发射/模拟优先在 EarlyPrepass 完成，晚期可缺省补跑且明确来源 | `src/Features/GPUParticles.cpp` 的 `EnsureUpdatedForFrame` / `QueryFrameState` | L4 必须查询当前 frame/generation 的 Early 状态；相机、排序、绘制和消费者自身资源仍需独立准备 |
| 公共 DirectionalShadowLightData 提供两级联矩阵及逆矩阵 | `package/Shaders/Common/ShadowSampling.hlsli`、`src/Deferred.cpp` 的 `SetShadowCascadeParameters` | 不宣称支持全部引擎级联；Utility 还有第三层路径 |
| VSM 来源于 Utility 阶段 t4 原始深度，转换到 z/z² | `src/State.cpp`、`src/Features/VolumetricShadows.cpp`、`features/Volumetric Shadows/Shaders/VolumetricShadows/DownsampleShadowCS.hlsl` | 它存的是不透明深度统计，不是粒子透射 |
| VSM 两个 mip 对应两级联；发布为 R16G16_UNORM | `src/Features/VolumetricShadows.cpp` 的 `CopyShadowLightData` / 降采样与模糊路径 | mip 不能作为沿光向的两个体积层 |
| Lighting 通过显式 World×T 公共入口乘方向光，旧 GetWorldShadow 保持 native-only | `package/Shaders/Lighting.hlsl`、`package/Shaders/Common/ShadowSampling.hlsli` 的 `GetWorldShadowWithVolume` | 各材质按原门控 opt-in，不把 T 隐式加入所有旧调用 |
| 粒子中心通过 Lighting×T 公共入口消费，详细阴影输出保持 native-only | `features/GPUParticles/Shaders/GPUParticles/ParticleDirectionalLighting.hlsli` 的 `GetLightingShadowWithVolume` | 原始绝对位置用于 T，CS 相对位置用于 native；ShadowStrength0 保持不采样 |

不修改引擎原深度图或把 alpha 塞进 VSM 矩。现有原生阴影、PCF/VSM、L3a/L3b 均保留。

## 3. 光学数据合同

材质提供参考光学厚度 `τ_ref >= 0`，其贴图是线性标量输入，不是精灵颜色 alpha。`T_ref = exp(-τ_ref)`。光线实际路径对应的厚度由形态提供：未来 Volume 积分密度，Mesh 可定义薄表面，而当前 Billboard 必须明确采用何种光源稳定的近似；这些不是同一种真实几何。

- 重叠介质累加 τ，透射率相乘。不可直接加 opacity 并饱和成黑块。
- 统一材质的生命周期消散必须乘到τ：`τ_live = τ_ref × a_life`，a_life是现有Color0..3四点alpha曲线（精确定义见[统一显示模型](./particle-material-inputs.md#33-单一合成模型)）。τ_ref按“有效贴图，否则emitter常量保底”选择，不将保底常量乘到有效图上。死亡槽位无贡献；Opacity输入只作显示艺术透明度，不自动成为消光系数。
- 相机近处淡出、屏幕 soft particle fade 和观察路径 fog 不参与 τ。
- BaseColor 不直接当吸收颜色。首期为标量透射，不声称支持彩色吸收。
- Emissive 不自动关闭遮光，也不自动产生照亮场景的光源。
- **解析后的τ_ref=0**才对应T=1；仅把保底OpticalDepth设0不能关闭有效贴图的非零遮光输入。未支持的形态不进入遮光生产，不能静默按球体画影。

当前 Billboard 只有面向相机的二维采样，缺乏跨方向一致的三维密度，不能由二维 Opacity/OpticalDepth 唯一恢复体积。用户已明确拒绝球体/椭球遮光代理，选择先扩展真正的三维粒子形态。近期只接入离线烘焙的静态 VDB 密度资产，不做实时流体求解；外观与后续 L4 必须共享同一密度和实例变换。体积绘制的包围盒只界定积分范围，不代替盒内密度。

源资产部署目录约定为 `Data/Volumes/`（与 `Textures/` 同级）；游戏不承担通用 VDB 转换，读取离线生成的旁置缓存。用户已批准体积资产 GPU 缓存上限 **128 MiB**：共享资源只计一次，实际纹理分配（含打包空隙/边界）计入预算；超限告警并停用受影响的体积发射器，不静默降分辨率、不回退成 billboard。该预算与 L4 遮光预算相互独立。

L4 新增 GPU 纹理总预算另为 **32 MiB**，含积累、积分、临时资源，不含已有粒子池和上述体积资产。L4 总开关缺省关闭，`OpticalDepth` 缺省仍为 0。静态体积显示接入与 L4 遮光属于不同阶段；当前[遮光生产](./l4-transmittance-production-plan.md)与[场景消费](./l4-transmittance-consumption-plan.md)已接入同一真实密度资产，历史接入阶段的离线检查不替代后续实机验收。

### 静态体积接入的实现约束

本次实现先以 JangaFX CloudPack 的 `cloud_08_variant_0000.vdb` 为样本：离线读取唯一 `density` 网格，保留非零索引起点与完整 index-to-world 仿射变换，生成旁置 `.vdb.gpvol` 缓存。运行时不链接 OpenVDB，不要求安装源 VDB；缓存丢失、损坏或超限时明确报告，体积发射器不转为精灵。源文件只读，不把 Downloads 当产物目录。

缓存 v1 使用 128 字节小端固定头：magic=`GPVOL\0\0\0`，版本/头长/格式/flags 分别在偏移 8/12/16/20，三维尺寸在 24，原索引起点在 36，payload 字节数在 48，完整 row-vector/row-major `indexToWorld[16]` 在 56，末尾 8 字节保留为零。payload 从 128 开始，为 x 最快的原始 R16F，索引 `(z × height + y) × width + x`，不压缩、不生成 mip、不自动归一化。v1 无校验和，不提供防篡改保证；解析器检查版本、格式、长度、有限非负密度和仿射变换。转换工具见 [convert_vdb.py](../../tools/gpuparticles-volume/convert_vdb.py)，生产解析器见 [GPUParticlesVolumeAsset.h](../../CommunityShaders/src/Features/GPUParticlesVolumeAsset.h)。

导出体素中心范围为 `[indexMinimum, indexMinimum + dimensions - 1]`，同时包含 active bbox 和所有正值 inactive tile/voxel，不能静默丢掉 bbox 外的密度；零背景不扩边，任何负值/NaN/Inf 均拒绝。积分包围边界为每轴两端再扩半体素。显示采样不能把裁切后的 `(0,0,0)` 当成源索引原点。cloud08 缓存尺寸为 `238×435×160`，原起点 `(98,126,11)`，payload 为 33,129,600 字节；这不是包含 atlas padding 的最终 GPU 分配量。

若源仿射的大平移/小体素组合无法保留到 float32，转换器明确拒绝，不悄悄 rebasing 或改变尺度。v1 资产路径校验目前限 ASCII 相对路径，拒绝绝对路径、目录穿越、ADS 与设备名；`Volumes` 根及子目录须可信且不含逃逸的 junction/symlink。词法校验不等于文件系统级 containment。

- 不扩大 64B `ParticleData` 或现有 272B `EmitterRenderData`。体积资源与变换使用独立的 per-emitter 元数据；相同资产由多个实例共享。
- 实例位置始终是绝对世界坐标。源体积世界包围盒中心放在粒子位置，最长边映射到现有尺寸曲线给出的世界尺寸；完整源仿射的逆变换必须真正参与三维采样，不能只保存不使用。`τ_ref` 定义为单位密度沿当前实例最长边穿行的参考光学厚度，沿途积分密度及生命周期权重，不把源单位直接认作游戏单位。
- 体积自身在公共视线参数下联合积分：每段先累加重叠介质的消光与源项，再累计辐亮度和透射率。体积进入/离开边界切段，避免薄体积落在两个全局步点之间完全消失。均匀介质应符合 Beer–Lambert 解析解。
- 材质来源沿用统一解析合同，不建立第二套 Legacy/Independent 模式。二维材质贴图若用于体积，必须给出固定的资产空间映射，而非随相机转动的 billboard UV。显示 Opacity 与观察雾不进入后续 L4 的物理消光数据。
- 反投影使用本帧实际相机矩阵与 viewport 快照。RenderVS 的行主序矩阵按列向量求 `P×V` 或选中的 `VP`，VolumePS 的行向量反投影须上传 `transpose(inverse(F))`；行主序存储不代表隐式转置。场景深度转换为同一世界射线距离后截断积分。解除 DSV 冲突后显式绑定深度 SRV，禁止依赖上一 pass 的 t17 残留。镜头在体积内、近平面截体积及偏移 viewport 均需数值回归。相关故障见 [1-16-1 相机桥接修复](../issues/camera-space-saga.md#42-volume-相机桥接错误)。
- Volume 显式排除于精灵分组和 additive fallback。体积 shader/资源失败只停用体积；不因独立后端失败停用仍可用的 Sprite。旧剔除路径保持停用，不引入逐帧 GPU 粒子回读。
- 首版独立体积 pass 的体积内联合积分，不代表已经解决 Sprite 与 Volume 的跨类型透明互排。具体绘制顺序须在交付中明确；离线数值通过不代替用户实机检查或 GPU 耗时测量。

静态体积运行时使用 `[Emitter] RenderMode=Volume` 与 `[Volume] Asset=Volumes/...vdb`；未指定 RenderMode 的旧配置仍为 Billboard，Volume 未指定 MaxParticles 时缺省为 1。显式数量不隐式截断。Volume 使用积分后的预乘合成，不把 Sprite 的 BlendMode 当作介质积分模式。首版在所有 Sprite 后绘制，不能保证 Sprite 位于体积前方/内部时的跨类型透明合成正确。

显示与物理数据明确分开：`σphysical = ρ × τ_ref × a_life / L`，`w = Opacity × 观察雾透射率`，`σdisplay = σphysical × w`，显示源项为 `σdisplay × litBase + (ρ/L) × a_life × w × emission`。沿同一视线逐段合并全部介质的显示系数和源项，再积分。Opacity 为零完全中性；τ_ref 为零仍可在发光非零时显示密度加权发光。`w` 不进入未来 L4 物理遮光。二维属性贴图使用固定源 index UV 的 XY 平面，旧 Texture 仅在既有适配合同允许的来源上参与，不随相机转动。

可选样例见 [cloud08.ini.example](../../CommunityShaders/package/SKSE/Plugins/GPUParticles/Emitters/cloud08.ini.example)，默认 `.example` 后缀不会被发射器扫描加载。样例只发射一个长寿命、静止体积，Size=500、OpticalDepth=4、Lit=0，便于先检查几何与积分，再单独切 Lit=1 检查受光。`Color0..3` 沿用 0..255 RGBA 单位，白色和 a_life=1 必须写 `255,255,255,255`，不能写归一化的 `1,1,1,1`。本次不更改默认火焰发射器的启用方式。

### 静态形态的离线覆盖与实机检查

当前 1-16-1 的独立审查已通过；主构建 `TASK_BUILD_EXIT=0`，43 个 shader 检查项退出码均为 0，26 组全量回归 `ALL_REGRESSIONS_FAILED=0`。新增实际 C++ 构造块 → 生产 RenderVS → 生产反投影的桥接检查 777 项、108 次 GPU dispatch，不能用人工注入逆矩阵代替这条链。其余专项包含转换器 21 项 Python 测试、真实 cloud08 生产解析 65 项检查、积分 helper WARP 444 项、真实 VolumePS 离屏 173 项、样例生产颜色解析 40 项，以及 shader 重试/失败隔离 23 项。常量介质、体积重叠交换次序、深度截断、相机在体积内、偏移 viewport、反向深度、非对称资产与强非均匀仿射内部薄层均有对应回归；这些不等于游戏内验收。既有 Fog/Emit 的 X4000 警告仍存在，不宣称 shader 零警告。

用户实机按以下顺序检查，agent 不部署或代跑：

1. 安装增量包及其 `Volumes/JangaFX/CloudPack/` 缓存，先保留样例 `.example` 后缀：旧火焰应保持原状，不应自动出现云。
2. 手动将 `cloud08.ini.example` 改为 `cloud08.ini`，重新加载发射器。仅该样例时，日志应包含 `Volume density atlas 240x437x162, 33981120 bytes including padding/holes, 1 shared assets`。日志由用户查看并回报，agent 不读取游戏运行日志。
3. 保持样例 Lit=0，围绕云移动/旋转相机，靠近并进入云体：形态应留在世界位置，具有连续内部密度，不露出转向相机的平面；近平面切入时不能整团消失。
4. 在云前方放置场景墙体/地形，DepthTest=On 时只显示未被场景截断的积分路径；不能靠包围盒表面深度把整团错误遮掉。改为 Off 后穿透场景是明确选项行为，不是默认。
5. 分别设 Opacity=0、OpticalDepth=0 且 EmissionStrength=0：显示应中性透明；恢复后云应重新出现。再单独测试 Lit=1，比较太阳/环境受光；L3b 点光仍为现有逐粒子中心近似，不宣称精细体积内部点光变化或自阴影。
6. 记录 `GPUParticles::Volume` GPU pass 耗时及异常画面，先用一个粒子。此实现为参考质量联合 raymarch，不承诺大量实例性能。跨 Sprite/Volume 透明互排及 L4 投射阴影仍不属于此次通过项。

## 4. 候选资源：深度相关的透射场

建议评估每方向级联的光空间分层光学厚度资源 `Δτ(u,v,k)`：

1. 粒子形态向其光空间覆盖区域和深度区间贡献 Δτ。
2. 同一层的多粒子贡献累加。D3D11 无通用浮点 UAV atomic add 保证，可评估分层 RTV 加法混合，再 compute 积分；不假设某厂商扩展。
3. 沿太阳光传播方向做前缀和，得到接收深度之前的 `τ_before(u,v,z)`。
4. 查询 `T(u,v,z) = exp(-τ_before)`；透明介质前方必须得到 T=1。
5. 与现有不透明几何阴影组合时，只影响方向直射光：`direct = direct_existing × T`。

上述前方 T=1 是物理目标。阶段 B 的有限分层原型采用层内均匀消光重建；若薄介质只占同一层的后半部，层内前方也可能产生数值深度扩散，不能宣称任意接收点逐点精确。需单独报告该误差并据此确定后续质量方案，见[原型分层与查询约定](./l4-transmittance-production-plan.md#22-分层与查询)。

**不能使用一张每光线总透射率图**：那会把介质前方、内部与后方的接收点同等遮暗。**也不能把整个深度 bin 的 τ 都算进前半段接收点**：分层需要明确层端点、区间厚度分配与局部插值近似。

XY 分辨率、深度层数、存储格式、级联数、显存预算和超额策略不在此文任意定死。16/32 层只能是原型实验变量；需要离线数值误差检查与用户实机成本回报，再确认产品档位。不分配未经预算的“每颗粒子一份体积纹理”。

## 5. 帧序与资源世代

唯一更新入口、帧号、资源世代及早期/晚期来源属于[粒子核心生命周期合同](./particle-frame-lifecycle.md)，不是 L4 内部服务。L4 只消费本帧当前世代的早期发布；F3 等未来消费者也依各自时点使用该公共状态，不由 L4 驱动模拟。晚期补跑可维持显示，但不能冒充 L4 所需的场景受光前数据。

L4 消费者的目标顺序：

`引擎阴影完成 → SharedData/方向矩阵有效 → 一次粒子更新 → L4透射生产/发布 → 场景不透明受光 → 粒子受光/排序/绘制`。

- 从 Draw 拆出唯一的帧级更新入口；发射余数、Burst、freelist、生命周期每帧只推进一次。
- 早期更新所需 deltaTime、附着点和世界原点不能依赖晚期相机投影；相机矩阵准备与绘制仍留晚期。
- 若主阴影入口一帧多次调用，帧标识防重复；如果早期阶段未运行，晚期可以继续显示但必须明确该帧 L4 无可用发布，不能消费上帧旧场。
- 生产时记录 frame/generation、矩阵快照、资源世代，消费要求三者一致。提交记录不是 GPU 完成证明，不使用阻塞 Map 证明每帧完成。
- 清空、重新加载 emitter、粒子池重建、设备重建、室内/无太阳/菜单路径必须失效资源并返回 T=1。
- 不接受未经标记的一帧滞后。若后续用户选择一帧历史近似，必须单独说明其速度误差和矩阵配对。

## 6. 坐标、覆盖与消费者

- 粒子状态一直是绝对世界坐标。光空间生产与查询使用同一快照矩阵，不重复减相机。
- 目前公共矩阵按绝对世界位置投到归一化光空间；`z` 的光传播方向、边界和深度约定需目标环境确认。
- 阴影 caster 不能用主相机可见性过滤，屏幕外粒子仍可能遮挡屏幕内地面。
- 越界坐标、无有效级联或无资源返回 T=1；不能 clamp 到边缘形成拖尾。
- 级联重叠区混合透射结果；过滤的是透射还是光学厚度必须明确，因为 `exp(-average(τ))` 与 `average(exp(-τ))` 不等价。
- 场景路径在方向光项乘一次，不乘最终 framebuffer，不对环境光/IBL/发光重复变暗。
- 粒子方向项也乘一次。当前中心采样的能力边界保留，不宣称精细自阴影。
- Terrain、树、草、皮肤、Effect、水面等消费者逐项覆盖；未接入的材质必须列入覆盖边界，不能泛称“整个场景”。

## 7. 分阶段门禁

### 阶段 A：统一材质输入（`1-15-1`，已完成）

采用单一材质结构与求值流程，输入为“有效贴图，否则常量保底”；保留 BaseColor 来源显式切换与独立 EmissionColorSource，发光色缺省回到受光前 BaseColor。共享贴图的不同 emitter 仍能使用各自颜色/曲线。旧配置在加载/资产边界适配，不保留 Legacy/Independent 两套材质分支；颜色空间、显示覆盖与 τ_ref 仍分离。见[迁移结果](./particle-material-inputs-plan.md#8-本次迁移结果与检查边界)。

### 阶段 B：形态与生产原型（`1-17-0`，已完成；Volume 独立渲染于 `1-28-3` / `1-29-3` 实机验收）

静态三维密度资产显示（后续于 `1-28-3` / `1-29-3` 扩展为 Froxel/OBB 管线，见[Volume 真体积渲染设计](./volume-rendering.md)）和[公共帧生命周期 1-16-4](./particle-frame-lifecycle.md)已由用户确认。阶段 B 真实生产/诊断在 32 MiB 逻辑纹理预算内实现，详细证据和 32 层重建误差见[生产计划与验收记录](./l4-transmittance-production-plan.md)。

### 阶段 C：场景/粒子双端消费（已完成并于 2026-11-11 实机验收；`1-25-2` 补齐通用多形态与不透明 Mesh 原生太阳深度投射）

一次覆盖全部适用场景材质与粒子方向光，按[消费实施计划](./l4-transmittance-consumption-plan.md)执行：默认关闭、严格同帧、无效场中性，仅改变太阳方向直射；逐项覆盖表面和空间散射旁路，环境/IBL/局部光/发光不受影响。双端消费与通用投射已于当前用户已测环境完成实机视觉验收，详见[实机记录](../issues/l4-transmittance-shadows.md)与[原生太阳阴影验收](../issues/mesh-native-sun-shadow.md)。

## 8. 用户实机验收合同

由用户执行，不由 agent 启动游戏或抓取运行日志。

1. 沿太阳光排列“前方表面—粒子—后方表面”：前方不变，后方减光；不能全部同暗。
2. 使用受控的参考路径样例：实际光线路径等于形态规定的参考路径、a_life=1、无额外遮挡，在同一接收点分别使用 τ_ref=0、ln(2)、ln(4) 的常量材质，方向光贡献依次约为1、1/2、1/4。检查的是直射光分量，不是最终含环境光的屏幕像素比例；非参考路径按其积分权重另算预期。
3. 两个相同遮光团重叠时，直射透射应接近单团透射的乘积，而不是忽然变成实心黑。
4. 旋转/平移相机与靠近触发近处淡出：粒子观察外观可变化，场景投影不能随相机旋转、消失或滑动。
5. 粒子出生、消散、瞬移、重载时，显示与投影对应，无上一世代残影。
6. 级联边界、低太阳角度、室内/室外切换、视野外 caster、墙体前后关系均检查。
7. 保留 L3a/L3b 受光基线；L4 只改变方向直射光，无不可解释的环境光下降或自发光变暗。
8. 由用户回报 GPU pass 耗时/画面误差后确定质量档；不承诺尚无测量依据的帧率。

## 9. 当前保留边界与已知限制

- 静态/动态三维密度资产通过 `[Volume] Asset = *.vdb` 加载离线预处理 `.vdb.gpvol` 缓存并参与 Froxel/OBB 显示（`1-28-3` / `1-29-3` / `1-43-0`）与 L4 投影（`BuildTransmittanceInput`）；游戏 DLL 内不直接内嵌 OpenVDB C++ 运行时解析原始 `.vdb`，仍不从二维 `Opacity` / `OpticalDepth` 反推三维体积。
- L4 维持 32 MiB 阴影纹理预算与公共两级联覆盖边界；超出两级联范围的远景不宣称完整 L4 覆盖。
- 具体 GPU 性能压测矩阵、VR 立体视口及未逐项回报的恢复链不扩验。
