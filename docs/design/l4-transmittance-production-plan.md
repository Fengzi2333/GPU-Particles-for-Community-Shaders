# L4 透射场生产原型 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking. 用户于 2026-11-05 选择“那就分步做”：本计划仅覆盖阶段 B，不把阶段 C 场景接入混进来。不再重复询问已经确认的阶段边界。

**Goal:** 从真实静态三维密度与当前 Early 粒子状态生产深度相关的太阳光透射数据，并通过真实 GPU 数值检查和诊断视图观察；不修改场景受光。

**Architecture:** 先将密度资产与物理材质准备从晚期显示中解耦，让早晚期共享同一份资源。更新后，L4 使用当前粒子 frame/generation 与同帧方向光矩阵快照，在两级联光空间逐层累计 Δτ，再做前缀积分。发布仅在全部生产成功且状态仍新鲜时生效；诊断是本阶段唯一消费者，阶段 C 才接场景与粒子的方向直射项。

**Tech Stack:** C++23、D3D11、Shader Model 5、现有 WARP 回归与 fxc 门禁；无新增外部依赖。

## Global Constraints

- 唯一工作范围 `D:\Documents\SSEMod\NewMod\`；根 `extern\` 只读。保留已有未提交工作与原换行，不提交、不部署、不启动游戏、不读取范围外运行日志。
- [生命周期合同](./particle-frame-lifecycle.md)是公共基础设施；L4 不拥有、不重复推进模拟。`LateFallback` 不能生产 Early 遮光发布。
- 静态密度资产预算保持 128 MiB，L4 遮光纹理预算保持 32 MiB；共享原 atlas，不另建每消费者密度缓存。
- 不增加球体/椭球遮光代理；保守几何框只能限制计算范围，不能代替框内真实密度。
- 不实现阶段 C、F3、局部光投影、动态流体、碰撞、跨 Sprite/Volume 透明互排或精细自阴影；不改默认 emitter，不增加空壳 CastShadows 开关。
- 不改 64B 粒子及 272B EmitterRenderData 字段布局；可增加独立只读准备/发布结构。CPU 每帧写的 buffer 使用 DYNAMIC + CPU_ACCESS_WRITE，上传失败关闭本消费者，不抛出游戏主路径。
- 正常游玩不新增 GPU 读回、PS UAV 或逐帧日志。生产 Δτ 使用 RTV 加法混合，不依赖浮点 UAV atomic add。离线夹具可读回；诊断视图在 GPU 内显示。
- 发布表示命令已提交、有序可读，不是 GPU fence。查询限定渲染线程，持有 COM 引用不替代 frame/generation 校验。
- GPU 对象用 Util::SetResourceName；新增用户可见字符串用 T/TKEY；新增 shader stage 同步 shader 校验脚本和 feature ini 版本，不改 CMake VERSION。
- 不提前承诺目标帧率、最终质量档或 VR 验收；本阶段以可测正确性、明确近似和成本记录为交付边界。

---

## 1. 已核对的现状与文件职责

- `GPUParticles.cpp::EarlyPrepass/EnsureUpdatedForFrame/QueryFrameState`：1-16-4 已实现并获用户通过，提供本帧 Early 粒子只读发布。
- `GPUParticles.cpp::UploadEmitterRenderData`：当前在晚期上传；size/color/material 字段来自定义，lightParams 依赖晚期 lighting frame，不能把整个函数连同点光/相机搬到早期。
- `GPUParticlesVolumeRenderer.h::LoadAssets`：atlas、asset entries 当前由 renderer 私有持有，首次准备仍在晚期 Volume draw 路径。
- `GPUParticlesVolumeData.h::MakeMetadata`：保留源 index-to-world 的旋转、剪切、非等比缩放、负索引起点；L4 复用同一变换。
- `VolumePS.hlsl`：已有世界距离参数化的射线/仿射盒相交、半源体素步长和真实密度采样。`VolumeIntegration.hlsli` 提供有限值与光学厚度积分辅助。
- `MaterialInputs.hlsli`：OpticalDepth、生命周期 alpha 与显示 Opacity 独立。L4 物理消光不乘雾、近处淡出、场景深度或最终显示覆盖。
- `Deferred::CopyShadowLightData`：早于 feature EarlyPrepass 上传两级联矩阵并记录 frame。矩阵必须来自该生产点，不能用晚期相机推测，也不能每帧 staging Map 回读。

拟新增文件按职责分离：

| 文件 | 职责 |
|---|---|
| `src/Features/GPUParticlesVolumeAssets.h` | 从 renderer 提取共享资产所有权、加载与只读视图；不承担绘制 |
| `src/Features/GPUParticlesTransmittanceData.h` | 预算计算、配置校验、CPU/GPU 帧结构、发布身份与查询 |
| `src/Features/GPUParticlesTransmittance.h` | 两个分层纹理、RTV/SRV/UAV、生产编排、失败锁存与失效 |
| `src/Features/GPUParticlesTransmittanceBindings.h` | L4 实际触碰图形/compute 状态和资源别名的独立 RAII |
| `Shaders/GPUParticles/VolumeDensity.hlsli` | 显示/L4 共用的仿射相交、源 UVW/atlas 映射与物理消光求值 |
| `Shaders/GPUParticles/TransmittanceCommon.hlsli` | 分层、矩阵与只读 T 查询数学 |
| `Shaders/GPUParticles/TransmittanceDelta{VS,GS,PS}.hlsl` | 光空间保守覆盖、数组层选择、真实密度 Δτ 加法 |
| `Shaders/GPUParticles/TransmittancePrefixCS.hlsl` | 每条光线沿传播方向前缀积分 |
| `Shaders/GPUParticles/TransmittanceDiagnosticPS.hlsl` | 仅在诊断显示指定级联/层/查询深度的 τ 或 T |
| `tools/gpuparticles-regression/transmittance_inputs_probe.cpp` / `run_transmittance_inputs_probe.ps1` | Task 1 的真实 Early 输入/资产共享/材质上传/矩阵快照与失败隔离专项 |
| `tools/gpuparticles-regression/transmittance_production_probe.cpp` | 独立解析 oracle、真实 WARP 生产/查询/状态恢复与异常测试 |
| `tools/gpuparticles-regression/run_transmittance_production_probe.ps1` | 生产源码提取、fxc/cl、正向与故障注入负对照 |

已有文件只做必要集成：`GPUParticles.{h,cpp}`、`GPUParticlesVolumeRenderer.h`、`VolumePS.hlsl`、`Deferred.{h,cpp}`、`src/Utils/D3D.cpp`（仅补公共编译入口缺失的 GS 准入/创建分支）、`tools/cs-check-shaders.bat`、`run_all_regressions.ps1`、feature ini、翻译和设计文档。若最终职责可复用现有守卫，优先复用，不机械新建重复封装。

## 2. 原型资源与数值约定

### 2.1 实验配置，不是产品默认档

首个数值基准使用 256×256、每级联 32 个深度区间、两级联、两个 R32_FLOAT Texture2DArray：

```cpp
constexpr uint64_t bytes = uint64_t(256) * 256 * 32 * 2 * 4 * 2;
static_assert(bytes == 32ull * 1024 * 1024);
```

纹理分别保存本批次 Δτ scratch 和跨批次完整累计 τ，合计恰为 32 MiB（无 mip、无历史双缓冲）。视图不重复分配纹理存储；CB/只读元数据等非纹理资源单独计账。预算统计应用逻辑存活的 API 纹理大小，不冒称驱动队列/分配器的实际 resident 峰值保证，不增加 Flush/fence 伪造立即物理退役。离线使用小尺寸同一生产 shader，不能以小夹具绕过生产预算逻辑。其他实验尺寸必须经过同一 64 位 checked-multiply 校验，不超过上限，也不同时持有两套实验纹理。重建先撤销发布、结束局部借用、解除 context/守卫对旧视图的引用并释放旧纹理，才创建新纹理；失败保持无发布，同规格复用，不做新旧两套并存的事务替换。最终档位继续由误差与用户 GPU 耗时决定；本阶段不新增持久化质量档设置。

格式检查须覆盖 R32_FLOAT 的 Texture2D/SRV/RTV、加法混合与所需 UAV typed load/store。硬件不支持或创建失败则不发布，诊断显示原因，T 查询返回中性值；不静默换低精度、不保留上帧场、不进入逐帧编译/分配重试风暴。清 shader cache 和资源重建沿用现有显式恢复路径。

### 2.2 分层与查询

两级联各有 K 个区间，切片 `cascade*K + k`。引擎公开 ShadowProj 的原始 xyz 已是 0..1 光空间纹理坐标（见 ShadowDiagnostics/VolumetricShadows 的覆盖判断），不是 XY NDC[-1,1]；逆投影输入直接用 uv/z，只有产生光空间矩形时才转为栅格 clip x=2u-1、y=1-2v。统一把深度参数定义为沿太阳光传播的 s∈[0,1]；不能未经验证假定引擎 z=0 一定在光源侧。权威 CPU 方向来源为 State::UpdateSharedData 已使用的 NiDirectionalLight::GetWorldDirection（光传播方向；表面 DirLightDirection 取其负向），需与实际矩阵快照身份配对。通过同帧方向和矩阵端点一致性判定，退化/非有限/不支持的矩阵不得发布。

所有有效 Volume quota 范围扁平化为虚拟槽列表（不包含无关的空池或 Sprite 槽），每批最多 1024 槽；不因 emitter 边界把一批缩成一个槽。VS 通过排序的 quota 前缀范围定位真实槽/metadata，可作二分查找；不另外分配密度纹理。此为调度批量，不是用户粒子上限，也不截断超额粒子。

每帧只在开始清一次 globalPrefix；每批清 Δτ scratch、RTV 累加该批真实密度积分，再以 CS 把该批前缀加到 globalPrefix。单线程持有同一 XY/级联的全部层，不能把上一批全局值参与本批沿层扫描：

```hlsl
// All textures store scaled tau; no saturation in either stored field.
float batchPrefix = 0;
for (uint k = 0; k < layerCount; ++k) {
    uint3 coord = uint3(pixel, cascade * layerCount + k);
    batchPrefix += batchDelta.Load(int4(coord, 0));
    globalPrefix[coord] = globalPrefix[coord] + batchPrefix;
}
```

采用非负 float32 加法保持沿层单调，不要求 bitwise 顺序/分拆不变。实际池已有上限 `kMaxParticleCapacity=4194304`，故最多 4096 批；不是新设 L4 产品上限。批内最多 1024 项、跨批最多 4096 项，32 层局部扫描也计入舍入预算。固定有限非负单体积分的聚合路径，float32 分析相对误差预算 4e-4、T 绝对误差测试目标≤1e-3；此界不涵盖密度采样/几何与层内重建误差。必须测试 1023/1024/1025 批边界、最大实际槽数、大小贡献混排，不宣传任意数量无限精度累加。

为避免极端合法 OpticalDepth 的物理乘积溢出，纹理统一保存 `scaledTau = physicalTau * 2^-48`。先将有限 OpticalDepth 乘 scale，再乘 lifeAlpha、有限 R16F 密度与 `worldDistance/L`；几何比值先形成并校验，不先形成可能溢出的物理 sigma。密度≤65504、每个交集总长度/L≤sqrt(3)、实际总槽数≤2^22 时，全光线 scaledTau 上界约 5.8e35，低于 FLT_MAX；首步 FTZ 的最坏聚合影响约 1.6e-12 物理 τ。其余浮点下溢和极端深度精度仍须另测。

**禁止先把单体或层的 Δτ 截到 80**，否则真实 Δτ=160、层内 fraction=.01 会从 τ=1.6 错成 .8，且同一介质拆分实例后结果改变。完整前缀也不提前饱和，最后查询才处理显示数值下限：

```hlsl
const float tauUnit = 281474976710656.0f; // exact 2^48
const float limitScaled = 80.0f / tauUnit;
float previous = layer == 0 ? 0 : globalPrefixSRV.Load(int4(pixel, cascade * layerCount + layer - 1, 0));
float current = globalPrefixSRV.Load(int4(pixel, cascade * layerCount + layer, 0));
float tau = min(limitScaled, previous + fraction * max(0, current - previous)) * tauUnit;
float transmittance = exp(-tau);
```

上述代码说明单个 XY texel 的层内重建；公共查询实际使用 `uv * dimensions - 0.5` 对齐 texel center，对四邻点重建的未截断光学厚度做双线性加权，最后只取一次 exp，不平均 T。仅合法 receiver 域内的邻点索引可 clamp；先校验所有正权重 tap 的有限非负前缀，零权重 tap 不参与。累加时先乘 XY 权重和层内 fraction，正贡献达到最终 limitScaled 即返回 exp(-80)，不得先截断各 tap（极大 τ × 微小权重也必须保留正确贡献）。

数值下限约 1.8e-35；不是配置 OpticalDepth 上限或质量档。正常输入出现沿层下降须判回归失败，不能依靠 max 防御掩盖。Δτ 诊断从相邻完整前缀之差重建，不能把只剩最后一批的 scratch 当作总 Δτ；已不透明区域的微小 Δτ 低位可能丢失，须如实标记。

查询约定：T=exp(-τ_before)。区间起点之前的累计值来自前一层，当前层只按接收深度的局部比例计入，不把整层 Δτ 一次性加到层前半段。s=0 为 1，s=1 为全部积分。XY/Z 越界、无有效级联/新鲜发布返回 1，不 clamp 到边缘。过滤方式在本原型固定为先获得明确的光学厚度值再取 exp；不混称“平均透射率”。

**近似边界**：有限深度分层的层内线性重建假设该层平均消光均匀；薄云边界落在层内部时会有深度扩散，不能宣传逐点精确。离线必须单列薄体积、层内前方与多个分离体积的误差，诊断可与直接积分参考比较；若达不到后续接收质量，不通过增加“全光线总 T”或整层 τ 偷换语义。本阶段不以这些实验结果擅自确定最终层数。

### 2.3 真实体积贡献

每个活粒子/层/级联产生保守光空间矩形，VS 求覆盖、GS 写 `SV_RenderTargetArrayIndex`，PS 在当前深度区间与仿射体积交集内积分；输出非负有限 Δτ，RTV 使用 ONE/ONE/ADD。每次 draw 只绑定本任务状态，禁止使用 PS UAV。

```hlsl
// Same physical interpretation, but scale before potentially overflowing products.
const float tauScale = 1.0f / 281474976710656.0f;
float normalizedDistance = worldDistance / lengthReference;
float deltaScaled = (material.opticalDepth * tauScale) * saturate(tintAlpha) *
    max(0, density) * normalizedDistance;
```

沿区间交集按源体素速度限制步长，并在进入/离开边界截段，保留世界距离 t；仿射后方向不归一化。死亡粒子、无效尺寸/密度/变换不贡献。Opacity、雾、Softness、主相机 depth test 与相机近处 fade 不进入该物理公式。视野外 caster 仍参与。draw 实例数/乘积溢出时分批处理，不静默截断活粒子。

## Task 1：早晚期共用物理输入与同帧光矩阵

**Deliverable:** 不依赖晚期 Draw，即可得到与显示同源的只读密度/材质输入和配对的光矩阵；显示结果不变。

**Interfaces（实际已实现）:** `GPUParticlesVolume::Assets::Prepare(ID3D11Device*, ID3D11DeviceContext*, const std::vector<Request>&)` 返回持有 density/metadata SRV、generation/count 的 `Snapshot`；`Invalidate()`、`IsCurrent(const Snapshot&) const` 管理资产身份。`GPUParticles::QueryPhysicalInputs(uint32_t frame, PhysicalInputs& result) const`、`IsPhysicalInputsCurrent(const PhysicalInputs&) const` 配对 particle/material/assets generation 及 SRV 身份，要求当前 Early。`PhysicalInputs` 提供 272B materials、preparedTextures、4 个 materialTextures、emitterCount/useTextureColor。晚期只补 lightParams。`Deferred::QueryShadowMatrices(uint32_t frame, ShadowMatrixSnapshot& result) const` 返回 actual upload data/frame/cascadeCount/generation/sun，仅在实际上传成功后有效、每次生产开始先失效。矩阵数学验证留 Task 2。

- [x] 可编译精确旧生产行为 RED：Early 核心成功后无 atlas，随后同一旧 LoadAssets 能加载有效 GPVOL，排除无效资产假 RED。
- [x] 提取同一个 Assets owner；保留路径/缓存/128 MiB admission；两消费者共用 atlas，Reload/设备重建撤销输入并拒绝 owner ABA。
- [x] 提取无相机/点光的材质构造，保持 272B；晚期复用 Early CPU 材质，只补 lightParams；上传失败走原晚期降级。
- [x] 共用 VolumeDensity helper，显示公式留原处；精确基线/当前 WARP 各 173 条断言，140 个实际标量最大绝对差 0。
- [x] 实际 Map/Unmap 的 272B 矩阵字节与快照一致；两个/一个级联、失败、无 sun、室内、旧帧、重建与世代均验证，无生产读回。
- [x] 消费者准备失败不撤销核心、不双推进；新增六个负对照保留并击中实际行为断言，面板不参与准备正确性。
- [x] 共 13 项独立专项最终通过；Task 1 独立 Spec/Quality PASS，父主构建 TASK_BUILD_EXIT=0。上述为离线证据，不宣称新增实机/VR 验收。

## Task 2：分层 Δτ、前缀积分与发布

**Deliverable:** 本帧 Early 两级联真实 GPU 透射场，无场景消费者。

**Interfaces（实际已实现）:** `GPUParticlesTransmittance::Producer` 提供 `template<class Current> bool Produce(ID3D11Device*, ID3D11DeviceContext*, const Input&, const Configuration&, Current&&)`、`Field Query(const Identity&, const Light&) const`、`Invalidate()`、`Reset(ID3D11DeviceContext*)`、`ClearShaders()`、`AllocatedBytes()`。根入口为 `GPUParticles::RequestTransmittance(Mode)`、`QueryTransmittance(uint32_t frame) const`、`ProduceTransmittance()`，根查询重新读取真实全局 frame/核心/物理/矩阵/方向身份，不信调用者旧 key。`Field` 为同线程 pass 局部借用 prefix SRV、304B Constants、配置/身份/资源世代，不提供可写 UAV 或跨帧资源所有权。

- [x] 精确 Task1 行为 RED 已复现；公共编译器缺 GS 的真实入口 RED 也已复现并修复。当前 runner 提取实际 admission/factory，/O3 真实 VS/PS/CS/GS 类型与 GEOMETRYSHADER 宏检查通过；GS 准入/工厂删除负对照均编译成功后击中类型失败。旧手写 GS 适配器 GREEN 不作为完成证据。
- [x] 两纹理实际分配 33,554,432 B、同规格复用、先释放后重建、超预算撤销/锁存已验证；每帧/每批清零遵循上述约定，不保留旧场。
- [x] 真实 VS/GS/PS 逐虚拟 Volume 槽、层、级联积分；1024 槽分批不按 emitter 截断；真实密度/仿射 helper 与物理材质同源，无相机深度/Opacity/fog/nearFade。
- [x] 真实 PrefixCS 独立扫描每批并累计完整前缀，最终局部查询才饱和；O3 precise 保留 scale-first，统一饱和常量消除极微小 T 回升。
- [x] 独立状态守卫实现完整实际触碰状态与 aliases/counter恢复。执行证据当前包含非空 VS/PS、PS class instance、六阶段 SRV aliases、OM/CS counters；不把这些冒称六阶段全部非空 shader/class 均已执行覆盖，Task 3 定向补强。
- [x] 均匀参考 T=1/.5/.25、重叠平方、τ160 层内查询、普通/反向深度、剪切/非轴向/非均匀密度和1023/24/25真实几何批边界通过。独立 double oracle；最大2^22仅隔离真实R32混合+生产PrefixCS聚合，不冒称完整最大池几何/性能。
- [x] 聚合最大相对误差约2.23718e-5、T误差约7.75352e-6；薄层前方误差约.19893、同层分离介质间隙误差约.0872309单列，不归入聚合预算，不宣传任意层内前方精确T=1。
- [x] 第二批身份失败及真实 Map 失败均关闭场而不撤销核心/双推进，下一帧恢复；真实 ClearShaderCache 锁存/恢复、失效/旧代/越界等路径与共10负对照通过。根 Reset/SetupResources 的执行证据继续定向补强，不宣称已模拟完整引擎重建。
- [x] 两组限定独立 Spec/Quality PASS，无重要产品缺陷；父真实 DLL 主构建 TASK_BUILD_EXIT=0、47项全局 shader EXIT=0（旧43+新4）。异资产/XY非对称采样、更多非空stage与根Reset链为Task3明确补测项，不能从最终审查中静默丢弃。

## Task 3：可观察诊断、全门禁与交付

**Deliverable:** 用户可检查真实生产场和成本，场景显示仍不受 L4 影响。

- [x] 先闭合父补查的重要仿射浮点边界：真实 XMMatrixInverse 对合法尺度 41 / 1/41 的逆矩阵 `_44=.99999994`，不能因严格 `==1` 误拒；初版2ε在65536组合法旋转/缩放矩阵中仍误拒3组，实测最大偏差2.5ε。回归须同时覆盖轴对齐和确定性旋转样例，用实际生产 Affine/ValidateLight、真实 MakeMetadata 与 WARP 发布取样验证足够但有界的 near-one 容错，同时保持真正透视、非有限、奇异拒绝；不规范化/改写源 GPU 矩阵来掩盖。
- [x] 面板添加 session-only 诊断选择：关闭、Δτ、累计 τ、T；可选级联/层/接收深度。开启才执行实际生产与诊断；没有有效发布显示明确原因，不能把空白画面冒称 T=1 的有效场。这个开关控制实际生产，不是假场景 CastShadows。
- [x] 诊断 late pass 只消费配对的场，不做 LateFallback 生产；直接在当前已有颜色目标画诊断，不额外分配使 32 MiB 超标的预览纹理。它是诊断图替换/覆盖，不是场景受光接入；关闭后原显示恢复。Present 后 UI 的最近提交展示与严格当前帧 GPU 查询分离，沿用 1-16-4 的 age 语义。
- [x] 增加独立 GPU profiling zone，显示纹理实际字节/实际缓存尺寸/发布身份；尺寸使用只读 AllocatedConfiguration 与 AllocatedBytes 同一分配事实，无分配明确None/0。请求新尺寸后若先编译失败、旧纹理仍缓存，不能把请求值冒称实际值。Off缓存仍计真实占用；不加每帧读回或逐帧日志，不把 CPU 提交当 GPU 完成。
- [x] 新阶段加入 `tools/cs-check-shaders.bat`；原43项加 Delta VS/GS/PS、Prefix CS、Diagnostic PS，最终48个唯一EXIT全为0。feature版本1-17-0，CMake VERSION未改。fxc仍报告ExponentialHeightFog/Emit等X4000警告，完整保留日志，不声称零警告。
- [x] 注册输入与生产两个新回归 runner；原29组增至31组。父完整运行逐项31个PASS(exit0)，ALL_REGRESSIONS_FAILED=0，日志为 `all-regressions-1-17-0.log`。已先结束会故障注入的全回归，再启动最终shader/prepare/AIO，避免把临时 shader 装进包。
- [x] 执行主构建 TASK_BUILD_EXIT=0、shader48项全0、i18n2583键write/check/orphans/sort通过、PREPARE_SHADERS_EXIT=0、AIO_BUILD_EXIT=0、git diff --check退出0。既有fxc X4000和Git换行属性/Empty last update token警告保留，不泛称零警告。
- [x] 最终Task3及整体跨任务独立Spec/Quality审查通过；候选运行包39项、源码包85项（含SHA清单）CRC与逐条当前输入字节核对通过。AIO DLL/ini/en与全部34个GPUParticles shader均与当前源载荷相同，回归后冻结源码SHA一致；正式包由同一脚本独占创建并重复核对。运行包不包含emitter配置、缓存、测试二进制，不部署。源码包是本阶段增量及相关文档快照/检查记录，不是独立完整fork。
- [ ] 用户实机：在已有云体积上观察两级联 Δτ/τ/T，切层/接收深度、移动相机/节点、暂停恢复、Reload、室内/室外、屏外 caster；报告生产 pass GPU 耗时和纹理用量。明确本阶段地面不会出现 L4 云影，Sprite/Volume 显示与受光不得回退。

## 阶段 B 交付与用户验收

本节为最终增量包的实机清单；当前离线门禁与打包状态以计划复选框/交付记录为准，不表示用户已经执行。安装与游戏操作全部由用户完成，不由 agent 部署或启动。

1. 在本项目已有完整安装上应用最终增量包；保留原 emitter 配置、贴图与 `.gpvol` 缓存。先使用已有可见的单个静态 Volume，小场景验证；三个旧 Volume 绕过开关关闭。本阶段没有新增场景阴影开关。
2. 打开 GPUParticles 设置，展开 `Experimental L4 production diagnostics (no scene shadows)`。`Session diagnostic mode` 默认 `Off`：应保持原 Sprite/Volume 画面，不出现新地面阴影。模式不写入 JSON/INI，进程重启默认关闭。
3. 切到 `Transmittance T`，等待首次编译/下一次 Early；检查 `Last successful CPU submission` 和 `Last CPU attempt`。正常 GUI 在 Present 后显示 age=1；这是 CPU 提交事实，不是 GPU 完成。若提示 `Current Early physical/light inputs unavailable` 或诊断失败，应按状态回报，不能把未切换的原场景当成有效 T=1 图。
4. T 模式显示选定 `Light cascade` 的光空间替换图，白接近1、黑接近0。固定同一像素光线，`Receiver light travel depth` 从0走到1，T不应回升；光源侧0应为白，无介质的光线可始终为白。实际云的数值由真实密度/材质/寿命决定；离线1/.5/.25仅是均匀受控参考，不是任意云的屏幕亮度比例承诺。
5. 切 `Delta tau` / `Cumulative tau`，调整 `Tau layer endpoint` 和级联；灰度为 `min(tau,80)/(1+min(tau,80))`，不是原始tau。Delta来自完整前缀的邻层差。检查纹理占用：首个实验为256×256×32×2级联、两张R32_FLOAT，逻辑纹理字节33,554,432；Off可保留缓存占用，不能据此判定仍在生产。GUI应显示实际缓存尺寸，不是失败的新请求尺寸。
6. 比较切回Off后的原显示；检查移动相机/节点、实际暂停/恢复、长寿命Reload和清shader缓存后恢复。光空间预览随引擎跟随相机的级联坐标变化可能移动，不可仅凭预览移动判世界空间漂移；场景接收点的最终阴影稳定性属于阶段C。本轮仍不应让地面/物体因L4变暗。
7. 回报操作顺序、模式/级联/层/receiver值、CPU状态/age/generation、纹理字节和异常截图。若已有profiling build，可记录 `GPUParticles::Transmittance` 与 `GPUParticles::TransmittanceDiagnostic` 的暖机后GPU耗时；无读数就注明未测，不要求擅改实机或使用不存在的Tracy preset。正常游玩不增加粒子/像素阻塞读回。

**质量边界必须保留**：32层平均重建对薄前沿和同层分离介质存在已测误差（约.19893/.0872309），诊断并未解决该误差。聚合控制案例通过不代表任意密度/任意接收深度误差≤1e-3，也不代表实际游戏、VR或性能已验收。阶段C接入前还需按结果评估重建质量与成本。

## 用户实机回报（2026-11-06，部分验收）

- 用户确认默认Off保持原画面无误；室外诊断切换级联/层可见黑白斑变化。
- 用户补做室外固定视角、T模式receiver=0/1对照，确认有反应；此前“似乎无反应”源于测试未覆盖，不作为已确认产品缺陷，无需据此修改代码。对照截图位于[receiver compare](../../Temp/debug%20capture/receiver%20compare/)，本项结论依据用户明确回报，未冒称截图逐像素数值验证。
- 室内切换无诊断反应符合当前太阳级联输入拒绝室内的边界；不据此扩展室内点光源能力。
- 本轮只确认上述观察项。移动相机/节点、暂停恢复、Reload/清缓存恢复、屏外caster、连续接收深度单调性、实际GPU耗时及VR未获完整实机回报，整体验收复选框保持未完成。阶段C未启动，32层重建近似误差未改变。
- 此记录晚于已交付1-17-0压缩包，未重打包或更改代码/运行载荷。

## 验收映射与下一阶段

- 共享真实密度、当前 Early 状态：Task 1 + Task 2。
- 光线前后、局部层内积分、多介质叠加：Task 2 的解析/WARP/近似误差报告。
- 世代/失败/室内中性行为与不污染引擎状态：Task 1 的生产快照 + Task 2 的异常与负对照。
- 可观察、可测成本而不改场景：Task 3。
- 阶段 C 只有本阶段真实生产数据通过后才接方向光；其材质覆盖与成本/质量档另列，不据本计划声称已实现。

**计划状态：阶段B的Task1/2/3离线实现、分项与整体审查、完整31组回归、48项shader、主构建、i18n、prepare/AIO及候选包CRC/当前字节检查通过。正式1-17-0运行与源码增量包按同一脚本重复检查后交付；下一步为用户按上节实机验收。** 仿射误拒由有界4ε修复、父独立65536例复跑及Task3审查闭合。以上不是实机、VR、GPU性能或完整引擎重建验收；本阶段没有场景受光消费。具体检查记录在源码包 `checks/` 中；复选框不代替证据。
