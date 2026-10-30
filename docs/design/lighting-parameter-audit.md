# 粒子光照 / 阴影 / 相机参数审计（工作稿）

## 1-13-3 实际 Utility draw 输入探针

本版为诊断维护，不修改受光模型。此前固定锚点 `(11894.6,-71871.7,6064.3)` 在旋转相机时 LS0 变化、raw 从约 0 到 1，而 fade/covered 均为 1；这些现象尚不能单独证明矩阵或空间错误。

捕获放在 D3D11 实际 Draw/DrawIndexed、两种 Instanced、DrawAuto、两种 Indirect 调用原函数之前。关闭既有固定锚点诊断仅检查 CPU gate；开启时最多每秒一次。CreatePixelShader 反射核验实际 shader 的 PerGeometry b2、ShadowMapProj c16（列主序 4x3×3）、AlphaTestRef c2，以及 PerFrame b12/CameraPosAdjust c40、源深度数组槽位（普通 t3 / 比较 t4）。契约随 shader private data 销毁，不以 State 的 currentShader 标志代替实际绑定识别。

独立 compute pass 绑定该 draw 的实际 b2/b12，读取官方 `mul(transpose(ShadowMapProj[0]), float4(anchor-camera,1))`。descriptor lightTransform 在同一 CPU 捕获点读取，以生产 ShadowSampling 的 column-major 约定计算另一条 LS。这里的 descriptor 是 draw 时快照，不声称等于早先 t98 上传内容。VSM generation/frame 与 draw capture generation/frame 分开，不能解释为同次生产。源 SRV metadata 显示维度、FirstArraySlice、ArraySize、MostDetailedMip 与底层尺寸；slice0/mip0 均相对于 SRV。空 ESRAM 的 valid=0 表示不可用，两个零占位不代表深度零。

采样约定为独立 linear-clamp、显式 LOD：源 mip0/slice0、最终 VSM mip1；越界 UV clamp，不复制官方 comparison/PCF 过滤。因此深度读数用于定位输入，不是官方最终 shadow visibility。moments 输出 mean、second、未截断 variance。GPU 读回使用 DO_NOT_WAIT，未就绪保留待回读，禁止每帧阻塞。仅触碰 CS shader/class instances、b0/b2/b12、t0-t2、s0/u0 并恢复；不新增 shipping PS UAV。

最短实机操作：沿用现有 Box 与固定锚点，开启既有诊断并关闭菜单观察浮层；保持位置不动，每次转动后等待至少一秒。应看到递增 capture generation、独立 VSM generation、official LS/VSM LS/delta/bias 和 source main/ESRAM/moments。优先回报三个角度的这组数值与 valid、metadata；无 completed sample 时不要把等待解释为零。此探针不证明游戏问题已修复。

实际回归：新增生产 UtilityShadowProbeCS 在 WARP 上使用非对称矩阵、非零相机、两层不同源深度、不同 mip moments、空 ESRAM，验证变换方向、源 slice0 与 moments mip1；这是实际 shader 执行，不是重复公式的测试。可靠性仍需用户实机确认实际 shader 通过反射契约、采样有效且 generation 更新。

> **状态：临时工作稿，2026-10-27。**
> 起因是 1-10-0 实机仍然出现过曝与发黑（`docs/issues/camera-space-saga.md` 记的是投影链，
> 这次是光度链）。本文档**只列参数、来源、依赖关系与待决策项，不定实现**。
> 结论拍板后并入 [`particle-lighting.md`](./particle-lighting.md) 的 §4.10，本文件随后删除。
>
> 读者：做粒子光照的人。目的是在改任何一行着色器之前，先知道**还有哪些参数没被考虑过**。
>
> ### 三句话摘要
>
> 1. **"背景借用"这件事已经没有了。** 上一轮定的原则是"要么自己算，要么把粒子的位置放进 CS 的
>    计算过程再拿结果"，系统已经照做：屏幕空间 AO 在 1-8-0 移除，SSGI 在 1-10-0 归零并被编译器移除，
>    环境光 / 方向光 / 阴影 / 天空可见度**全部是"把粒子的位置交给 CS，取回 CS 在那个位置算出的值"**。
>    **§11 里剩下的每一条都是尺度、状态归属或语义问题。**
> 2. **1-10-0 实机过曝的直接原因是尺度**：方向光项带着一个本该被朗伯 BRDF 抵消的 **π**（R1），
>    粒子因此比它背后那块石头强 π 倍 ⇒ 光照因子 ~2.8 ⇒ 密集叠加的精灵场必然爆掉。
> 3. **1-10-0 的光照模型里，没有任何一项随相机**姿态**变**（§9）。
>    随相机位置/距离变的那几项（阴影级联覆盖、探针刷新范围、软粒子淡出、雾）**场景自己也在变**，
>    只要尺度对，粒子的变化就会与背后表面同步——那叫融入场景，不叫 bug。

---

## 1-13-2 固定锚点读数与截图操作

固定锚点测量独立于 `Shadow diagnostic` 的整团显示模式；保持 `Off` 也应提交独立的一像素探针。`Place at cloud centre`、`Bind anchor` 与眼前捕获成功后自动开启测量。菜单关闭后，左上角深色只读浮层持续显示 world point、raw light space 0/1、Raw VSM / Fade factor / Final shadow、sample frame / age 和 producer frames；没有完成样本时保留标签并显示 N/A 与等待或不可用原因。producer frames 与样本一起保存，表示提交该样本时生产者记录的最近写入帧，0 表示未记录；Sample world point 显示该样本实际测量的位置，避免节点移动后与当前 world point 混淆。

本次代码核查发现：旧 `Draw(3, 1)` 不符合探针按顶点 0/1/2 构造 fullscreen 三角形的约定；原三角形绕序还会被默认背面剔除，实际 WARP 执行时 UAV 哨兵完整保留。修正为 `Draw(3, 0)`、明确 triangle list 与探针光栅状态、修正三角形绕序。异步 Map 的未完成返回值是 `DXGI_ERROR_WAS_STILL_DRAWING`，旧代码检查 `S_FALSE` 会将正常等待误判为永久失败。pending 拷贝现在不被新提交覆盖，并在后续帧尝试非阻塞回读。发布前清 NaN 哨兵并检查所有输出有限且 anchor valid，避免未执行被误当成有效零值。独立 GPU 回归执行真实 `ShadowAnchorProbe.hlsl` 的 VS/PS 与 u1 写入：修复前 8 项失败，修复后 `valid=1` 且 7 行全部有限。这里没有修改受光或阴影算法，尚未进行游戏验证。

用户最短验证：保持 Shadow diagnostic=Off，点击 Place at cloud centre（或绑定节点），关菜单，只转镜头后截图。期望浮层出现上述全部标签，sample frame 递增、age 周期刷新；世界点固定（节点跟随模式除外），light space 与 shadow 数值可直接对比。若显示 N/A，连同完整状态行截图，不需打开 Raw VSM 模式。

## §1 判据：粒子的光照因子允许包含哪几类量

总原则（用户 2026-10-26 定）：

> 在粒子自己的位置正确发光，或被正确照亮。

把它翻译成可执行的分类。**任何进入粒子光照因子的量，必须落在下面三类之一**：

| 类 | 定义 | 例子 | 是否允许随相机变 |
|---|---|---|---|
| **A. 自身位置** | 只由粒子的世界坐标决定 | 阴影贴图读数、天空可见度、自发光 | 否 |
| **B. 相机—粒子几何** | 由两者的相对关系决定 | 距离、视线方向、雾的积分长度 | **是**，但必须能说清为什么 |
| **C. 场景光照** | 由时间/天气决定 | 太阳辐照度、环境光 SH | 否 |

**不属于 A/B/C 的，就是"背景借用"**——量只来自"粒子背后那一像素"。

> ### 这条原则上一轮已经定死了，本文档**不重开这个议题**
>
> 凡是只能从"背景那一像素"拿到的量，**要么自己算，要么把粒子的位置放进 CS 的计算过程、
> 再把结果拿回来**。
>
> **1-10-0 已经照这个做完了**，逐项对账：
>
> | 量 | 做法 | 是不是背景借用 |
> |---|---|---|
> | 环境光 | `SharedData::GetAmbient(up)` —— 把位置/法线交给 CS 的环境光 SH | ❌ 不是 |
> | 方向光 | `SharedData::DirLightColor` + 粒子位置的阴影读数 | ❌ 不是 |
> | 阴影 | `GetLightingShadow(particleCenterWS)` —— 把粒子的位置交给 CS 的阴影贴图 | ❌ 不是 |
> | 天空可见度 | `Skylighting::Sample(particleCenterWS − camera, up)` —— **与延迟合成对表面逐字同款** | ❌ 不是 |
> | 屏幕空间 AO | 1-8-0 已移除（它描述的是精灵**背后**那个不透明表面的自遮挡） | ❌ 已消除 |
> | 屏幕空间间接光（SSGI） | 1-10-0 权重归 0，整段被编译器移除 | ❌ 已消除 |
>
> **⇒ 因此 §11 的缺陷登记里不再有"背景借用"这一类。**
> **⇒ 剩下的全是三件事：尺度不对（R1）、状态归属不清（R3/R4/R7）、语义不对（R5/R6）。**
>
> **⇒ 探针尤其要标清楚**：它是**世界空间查询**，不是借背景那一像素的颜色。
> 延迟合成对表面做 `Skylighting::Sample(positionWS.xyz, normalWS)`，
> 我们对粒子做 `Skylighting::Sample(particleCenterWS − camera, up)`——同一套 API、同一种语义。
> **这正是"把粒子的位置放进 CS 的计算过程再拿结果"的标准做法。**

> **审计时对每一个参数仍然要问三句话：**
> 1. 它属于 A/B/C 哪一类？
> 2. 它随什么变？（相机位置 / 相机姿态 / 相机距离 / 逐帧 / 静态）
> 3. 如果它变了，粒子的亮度会变吗？如果会——**这是场景在变，还是我们读错了**？

---

## §2 相机状态

| # | 参数 | 来源 | 槽位 | 谁拥有 | 现状 |
|---|---|---|---|---|---|
| C1 | 相机位置（shipping） | `Util::GetEyePosition()` = 渲染器 shadow state 的眼睛位置 | b1 `GPUParticles_CameraPosAdjust` | 本 pass | ✅ 自持 |
| C2 | 相机位置（备选） | `frameBufferCached.GetCameraPosAdjust()` = 引擎 b12 镜像 | — | 引擎 | 仅作诊断打印 |
| C3 | 相机位置（备选） | `RE::Main::WorldRootCamera()->world.translate` | — | 引擎 | 仅作诊断打印 |
| C4 | `CameraView` | 引擎 per-frame 缓冲逐字节拷贝 | b1 | 本 pass | ✅ |
| C5 | `CameraProj` | 同上 | b1 | 本 pass | ✅ |
| C6 | `CameraViewProj` | 同上 | b1 | 本 pass | ✅ |
| C7 | `CameraViewInverse` | 同上 | b1 | 本 pass | ✅ |
| C8 | **b12 的 `CameraViewProj`** | 引擎实时 per-frame 缓冲 | b12 | 引擎（**会被别的 pass 覆写**） | ⚠️ 被雾与阴影深度读取 |
| C9 | b12 的 `CameraPosAdjust` | 同上 | b12 | 引擎 | ⚠️ 被阴影读取 |
| C10 | **深度线性化系数** `SharedData::CameraData` | 引擎 | **b5** | 引擎 | ❌ **本 pass 不绑 b5** |
| C11 | `CameraData.y`（near） | 同上 | b5 | 引擎 | ❌ 同上 |
| C12 | **深度纹理** `SharedData::DepthTexture` | 引擎 | **t17** | 引擎 | ❌ **本 pass 不绑 t17** |
| C13 | 动态分辨率 `DynamicResolutionParams1/2` | 引擎 | b12 | 引擎 | 仅经 b12 间接用到 |
| C14 | `SharedData::BufferDim` / `.zw` | 引擎 | b5 | 引擎 | ❌ 不绑 b5 |
| C15 | 视口 | `RSGetViewports` 继承引擎 | — | 本 pass | ✅（§40 已修） |
| C16 | 近/远裁剪面 | 投影矩阵内含 | — | — | ✅ |

**关键结论**：
C8/C9 与 C4–C7 **不同源**。投影用 b1 的矩阵，深度用 b12 的矩阵。§39.4 记录过引擎在不同 pass
里给同号槽位换过布局，§28 也明确写着 b12 的 `CameraPosAdjust` "可能是最后一个上传它的 pass
留下的"。**一个 pass 不该同时用两个来源的相机状态**——这是本轮 review 的 R1/R3。

---

## §3 光照状态

| # | 参数 | 来源 | 槽位 | 类别 | 现状 |
|---|---|---|---|---|---|
| L1 | `SharedData::DirLightColor` | 引擎 | b5 | C | ❌ 不绑 b5 |
| L2 | `SharedData::DirLightDirection`（指向光源） | 引擎 | b5 | C | 未用（无 N·L） |
| L3 | 环境光 SH：`AmbientSHR/SHG/SHB` | 引擎 | b5 | C | ❌ 不绑 b5 |
| L4 | `SharedData::GetAmbient(normal)` | L3 求值 | b5 | C（但依赖 normal） | 用固定 up 求值 |
| L5 | `SharedData::InInterior` | 引擎 | b5 | C/A | ❌ 不绑 b5；我们**没有用它门控**任何项 |
| L6 | `SharedData::HasDirectionalShadows` | 引擎 | b5 | C | ❌ 不绑 b5；`ShadowSampling::HasDirectionalShadows()` 直接读它 |
| L7 | `SharedData::HideSky` | 引擎 | b5 | C | 未用 |
| L8 | `linearLightingSettings.enableLinearLighting` | 用户设置 | b5 | C | ❌ 不绑 b5 |
| L9 | `linearLightingSettings.isDirLightLinear` | 用户设置 | b5 | C | ❌ 不绑 b5 |
| L10 | `linearLightingSettings.dirLightMult` | 用户设置 | b5 | C | ❌ 不绑 b5 |
| L11 | `linearLightingSettings.directionalLightMult` | 用户设置 | b5 | C | ❌ 不绑 b5 |
| L12 | `linearLightingSettings.lightGamma` | 用户设置 | b5 | C | ❌ 不绑 b5 |
| L13 | `linearLightingSettings.ambientGamma` / `ambientMult` | 用户设置 | b5 | C | ❌ 不绑 b5 |
| L14 | `linearLightingSettings.colorGamma` / `vanillaDiffuseColorMult` | 用户设置 | b5 | C | 未用 |
| L15 | `iblSettings.EnableIBL` + `GetDiffuseIBL` | 引擎特性 | b6 | A | ❌ 未实现（§4.5 第三阶段） |
| L16 | 集群光（`LightLimitFix`） | 引擎特性 | b6 + 缓冲 | A | ❌ 未实现（F3） |
| L17 | `enbSettings.ParticleLightingInfluence` / `ParticleAmbientInfluence` / `ParticlePointLightingInfluence` | ENB 兼容层 | b6 | C | ❌ 未读（引擎自己的粒子受它影响） |
| L18 | `Color::VanillaNormalization()` / `PBRLightingScale` | 编译期常量 | — | C | 未用（树/草着色器用了） |
| L19 | `RE::Sky::Mode`（室内判定） | 引擎 | CPU | C | Skylighting 用了，我们没用 |
| L20 | 云影 `cloudShadowsSettings` | 引擎 | b6 | A | ❌ 未读 |

### §3.1 尺度问题（本轮核心）

| | 方向光项 | 之后 | 净直接光因子 |
|---|---|---|---|
| 不透明表面 `Lighting.hlsl:2169-2170` + `:2305` | `dirLightColor = Color::DirectionalLight(...) × llMult`（**含 π**） | `dirLightColor / **Math::PI** × NdotL × shadow` | `irradiance × NdotL × shadow` |
| 引擎自己的粒子 `Particle.hlsl:341` | `SharedData::DirLightColor.xyz × shadow`（**裸值**） | `propertyColor × baseColor` | `irradiance × shadow` |
| 远树 `DistantTree.hlsl:212` | `Color::DirectionalLight(...)`（含 π） | `× shadow × **0.5** × llMult × VanillaNormalization()` | 另一套约定 |
| **我们的粒子** `ParticleLighting.hlsli:192` | `ShadowSampling::GetDirectionalLighting()`（含 π，**没人再除**） | `material.rgb *= factor` | **`irradiance × π × shadow`** |

**⇒ 同一个"把方向光变成乘数"的问题，仓库里至少有四套约定。** 任何新增项都必须先回答：
**它属于哪一套？**

---

## §4 阴影状态

| # | 参数 | 来源 | 类别 | 现状 |
|---|---|---|---|---|
| S1 | `DirectionalShadowLights[0].ShadowProj[2]` / `InvShadowProj[2]` | 引擎 | A/C | ✅ 绑 t98 |
| S2 | `StartSplitDistances` / `EndSplitDistances` | 引擎 | A/B | ✅ 绑 t98 |
| S3 | `SharedShadowMap`（体积阴影贴图） | 引擎 | A/C | ✅ 绑 t18 |
| S4 | 阴影采样点 | **粒子中心**（我们）vs **片元世界坐标**（引擎粒子） | A | 取样点不同 ⇒ 体积粒子的阴影是"中心的阴影" |
| S5 | `GetShadowDepth(position)` → b12 的 `CameraViewProj` | 引擎 | B | ⚠️ **与投影不同源** |
| S6 | "超出 `EndSplitDistances.y` ⇒ 返回 1（完全受光）" | 引擎 | **假信息** | ⚠️ 见下 |
| S7 | 距离淡出 `fadeFactor = 1 - pow(fade², 8)` ⇒ 趋向 1 | 引擎 | **假信息** | ⚠️ 同上 |
| S8 | `saturate(positionLS.xy)` 把越界 UV **夹到边界**再采样 | 引擎 | **假信息** | ⚠️ 应判越界而非夹取 |
| S9 | `ShadowSampling::GetWorldShadow`（3D 世界阴影，含云影） | 引擎 | A | ❌ 未用 |
| S10 | `ScreenSpaceShadows::GetScreenSpaceShadow` | 引擎特性 | **背景借用** | ❌ 未用（用户猜的"屏幕空间阴影"） |
| S11 | `SharedData::InInterior` 门控（`Lighting.hlsl:499-500` 对 `GetWorldShadow` 做了门控） | 引擎 | C | 我们没有这层门控 |

### §4.1 "没有阴影信息"被当成了"完全受光"

S6/S7/S8 是三个**信息缺失**的出口，三者都回答"完全受光"（1.0）。
对不透明表面这没问题（单层，最后落到场景亮度）；对**几百颗重叠的精灵**，
这个"1.0"意味着 `因子 = 环境光 + 太阳 ≈ 1.1~2.8`，而阴影区 `因子 ≈ 环境光 ≈ 0.3`。
**⇒ 亮暗落差 4~9 倍 ⇒ 阴影边界在精灵场上是刺眼的硬边。**

**⇒ 架构上的问题不是"阴影错了"，而是"我们没有把'没有阴影信息'和'没有被遮挡'当成两件事"。**

### §4.2 级联锚在相机上

级联 0 是**以相机为中心的盒子** ⇒ 阴影的有效范围随相机移动。
⇒ 这是**场景本身也有的**相机依赖（地形在同一个边界上也会变亮）。
**⇒ 只要尺度对，粒子的变化就会和背后表面同步——那不是 bug，是"融入场景"。**

---

## §5 天空 / 环境（探针）

| # | 参数 | 来源 | 类别 | 现状 |
|---|---|---|---|---|
| K1 | 探针网格 `SkylightingProbeArray` (t50) | 引擎特性 | **A（世界空间查询）** | ✅ 绑 t50 |
| K2 | `ARRAY_DIM = (256,256,128)` / `ARRAY_SIZE = (10000,10000,5000)` / `CELL_SIZE` | 常量 | — | 与 `occlusionDistance = 10000` 一致 ✔ |
| K3 | `skylightingSettings.PosOffset` = `cellOrigin − eyePos` | CPU | B | ✅ |
| K4 | `skylightingSettings.ArrayOrigin`（环形回绕） | CPU | B | ✅ |
| K5 | `skylightingSettings.ValidMargin`（单元是否已回收） | CPU | B | ✅ |
| K6 | `MinDiffuseVisibility` / `MinSpecularVisibility` | 用户设置 | C | ✅ |
| K7 | `Skylighting::OcclusionViewProj` / `OcclusionDir` | 引擎降水遮挡图 | A | ✅ **与表面同款** |
| K8 | `texOcclusion` = 引擎 `kPRECIPITATION_OCCLUSION_MAP` | 引擎 | A | ✅ |
| K9 | `UpdateProbesCS.hlsl:75`：**只有投影落在遮挡图内的格子才刷新**，其余保留旧值 | — | A | ⚠️ 刷新范围随相机 |
| K10 | `Skylighting::Sample` 的 receiver normal bias `+ normalWS × CELL_SIZE × 0.5` | — | A | 用固定 up ⇒ 恒定 +19.5 Z |
| K11 | `Sample` 越界出口 ⇒ 返回 `UNIT_SH/1e-10` ⇒ 可见度饱和为 1 | — | **硬跳变** | ⚠️ 距相机 ±2500 Z 之外 |
| K12 | `GetFadeOutFactor`（网格边缘淡出） | — | A | 我们传 `fadeOutFactor = 1` ⇒ 跳过 |
| K13 | `SharedData::InInterior` ⇒ `Sample` 直接返回 unitSH | 引擎 | C | 室内/室外是**跳变** |

**⇒ 探针是"世界空间查询"，不是背景借用。** 延迟合成对表面做的是
`Skylighting::Sample(positionWS.xyz, normalWS)`（`DeferredCompositeCS.hlsl:138-140`），
我们对粒子做的是 `Skylighting::Sample(particleCenterWS − camera, up)`
（`ParticleLighting.hlsli:227-228`）——**同一套 API、同一种语义**，
这就是"把粒子的位置放进 CS 的计算过程再拿结果"。

**⇒ 唯一的限制是 K9：网格单元的刷新范围随相机**（落在遮挡图外的单元保留旧值）。
**而这正是延迟合成对表面同样有的限制**——远处的表面也读到陈旧的探针值。
**⇒ 不是我们独有的问题，不需要单独处理。**

**⇒ 探针只能压暗（≤1），所以它解释得了"暗的那半"，解释不了"过曝的那半"。**

---

## §6 雾

| # | 参数 | 来源 | 类别 | 现状 |
|---|---|---|---|---|
| F1 | `exponentialHeightFogSettings.enabled` | 用户设置 | C | ✅ |
| F2 | `fogDensity` / `fogHeightFalloff` / `fogHeight` | 用户设置 | C | ✅ |
| F3 | `startDistance` | 用户设置 | C | ✅ |
| F4 | `directionalInscatteringMultiplier` / `Anisotropy` / `inscatteringTint` | 用户设置 | C | ❌ 未用（我们不加雾色） |
| F5 | `originalFogColorAmount` / `fogInscatteringColor` | 用户设置 | C | ❌ 未用 |
| F6 | `sunlightAttenuationAmount` | 用户设置 | C | ❌ **未用**——见下 |
| F7 | `volumetricFog*` | 用户设置 | C | ❌ 未用（刻意：`NoVolumetric`） |
| F8 | `respectVanillaFogFade` / `disableVanillaFog` | 用户设置 | C | ❌ 未用 |
| F9 | `GetSunlightFogAttenuation(positionWS, cameraWS)` | 引擎 | B | ❌ **表面用它衰减方向光，我们没有** |

### §6.1 坐标空间错了（确定缺陷）—— 已核实并已修（1-11-0）

雾 API 的 `positionWS` 是**相机相对**的。**证据来自函数内部的量纲，不是"引擎怎么调"的印象**：

| 内部量 | 代码 | 要求 |
|---|---|---|
| `viewToPosLength = length(viewToPos)` | `ExponentialHeightFog.hlsli:158` | 当**相机到点的距离**用 ⇒ 传绝对坐标会得到 ≈73,000 |
| `rayDirectionZ = viewToPos.z` | `:163` | 当**沿光线的高度变化**（Δ）用 ⇒ 传绝对坐标会得到绝对海拔 |
| `exclusionIntersectionZ = cameraWS.z + cameraToExclusionIntersectionZ` | `:176` | `cameraWS.z` 是绝对相机高度，Δ 要**相对** |
| `rayOriginTerms` 用 `cameraWS.z` | `:161` | 相机高度是绝对的，起点高度 = 相机高度 |

⇒ 第一参数必须是**相机相对**，第二参数 `cameraWS` 是**绝对**相机位置。

**引擎的调用点传的都是相机相对**——CS 的约定里 `input.WorldPosition` / `input.WPosition`
本来就是相机相对的（`Lighting.hlsl:2174` 的 `GetSunlightFogAttenuation` 里
`worldHeight = positionWS.z + cameraWS.z` 正是"Δ + 绝对相机高度"），
`ISSAOComposite.hlsl:191-193` 用 `CameraViewProjInverse` 反算出来的也是同一空间。

我们 `RenderPS.hlsl` 传的是粒子的**绝对**世界坐标 ⇒ 雾的浓淡由相机海拔决定而不是由距离决定。
**修法**：传 `input.positionWS - input.cameraWS`（粒子位置绝对、相机位置绝对 ⇒ 差值即相对向量）。

### §6.2 少了太阳的雾衰减

`Lighting.hlsl:2174`：表面的方向光要乘 `GetSunlightFogAttenuation(...)`（雾里的阳光衰减）。
粒子没有这一项 ⇒ 远处/雾中的粒子比表面更亮。

---

## §7 粒子自身

| # | 参数 | 来源 | 类别 | 现状 |
|---|---|---|---|---|
| P1 | 粒子中心世界坐标 | 粒子缓冲 | A | ✅ 阴影/探针取样点 |
| P2 | 逐像素世界坐标 | VS | A | ✅ 雾用 |
| P3 | `Lit`（0..1，接受多少场景光） | INI | — | ✅ |
| P4 | `Emissive`（0..4，自己发多少） | INI | — | ✅ |
| P5 | `ShadowStrength` | INI | — | ✅ |
| P6 | sprite 颜色 / alpha（预乘） | DDS + 颜色键 | A | ✅ |
| P7 | 混合模式（Additive / Alpha / Premultiplied） | INI | — | ✅ |
| P8 | 软粒子淡出（读深度纹理） | 深度纹理 | **coverage 语义，不是光照项** | ✅ 不算背景借用 |
| P9 | 近距淡出 | 距离 | B | ✅ |
| P10 | 排序（alpha 组） | — | — | ✅ |

> **P8 要说清楚：软粒子淡出读的是背景深度，但它决定的是"这个 sprite 有多少覆盖"，
> 不是"这个 sprite 被多少光照到"。** 它乘的是覆盖度（premultiplied 的 rgb 与 alpha 一起缩放，
> 直色不变），所以它属于**几何/覆盖**范畴，与"接受多少光"无关。
> 引擎自己的粒子、Grass、Water 都有同类淡出。
> **⇒ 它随背景变是设计使然，不是"背景借用"，不在本次整改范围内。**

---

## §8 后处理 / 合成

| # | 参数 | 现状 |
|---|---|---|
| X1 | 粒子绘制发生在延迟合成**之后**（画进已经照好的主 RT） | ✅ 颜色空间与表面一致 |
| X2 | bloom / 辉光 | 后果，不是参数：因子 >1 时会被 bloom 放大成"大面积过曝" |
| X3 | `Color::IrradianceToLinear/ToGamma` 往返 | 粒子路径没走这条链，颜色直接来自 sprite |

---

## §9 依赖矩阵：每个量随什么变

| 量 | 相机位置 | 相机姿态 | 相机距离 | 逐帧 | 静态 |
|---|---|---|---|---|---|
| 投影矩阵（C4–C7） | ✔ | ✔ | ✔ | ✔ | |
| 阴影级联覆盖（S1/S2） | ✔ | — | ✔ | | |
| 阴影"无信息=全亮"（S6–S8） | ✔ | — | ✔ | | |
| 探针网格内容（K1/K7/K9） | ✔ | **✔** | ✔ | ✔ | |
| 探针越界跳变（K11） | ✔ | — | ✔ | | |
| 雾（绝对坐标，F1–F3） | ✔ | — | — | ✔ | |
| 太阳辐照度（L1） | — | — | — | ✔（时间） | |
| 环境光 SH（L3/L4） | — | — | — | ✔（时间） | |
| 软粒子淡出（P8） | — | — | ✔ | ✔ | |
| 自发光（P4） | — | — | — | — | ✔ |

**⇒ 1-10-0 的光照模型里，没有任何一项随相机**姿态**变。**
（投影矩阵随姿态变，但那是几何不是光度；软粒子淡出随姿态变，是因为**背景换了**，
属 coverage 语义，见 §7 P8。）
**⇒ 随相机位置/距离变的有：阴影级联覆盖、阴影"无信息=全亮"、探针刷新范围、软粒子淡出、雾（海拔）。**
**⇒ 这些全都是"场景在变"——地形在同一处也会跟着变亮/变暗。**
**⇒ 只要尺度对（R1），粒子的变化就会与背后表面同步。那叫"融入场景"，不叫 bug。**

---

## §10 状态所有权表（本 pass 实际绑定 vs 实际读取）

| 槽位 | 内容 | 本 pass 绑了？ | 谁读的 |
|---|---|---|---|
| b0 | emitterCB | ✅ | VS/PS |
| b1 | 自己的 perFrame（4 矩阵 + 相机位置） | ✅ | VS/PS |
| b2–b4 | — | ❌ | — |
| **b5** | **SharedData**（L1/L3/L5/L6/L8–L14/C10/C11/C14） | ✅ **（1-11-0 显式绑，带 RAII 还原）** | **PS（全部光照项）** |
| **b6** | **FeatureData**（K3–K6/L15/L16/L20） | ✅ **（1-11-0 显式绑，带 RAII 还原）** | **PS（探针项 / 线性照明开关）** |
| b12 | 引擎 per-frame（C8/C9/C13） | ✅ | PS（雾 + 阴影深度） |
| t0 | sprite 数组 | ✅ | PS |
| t1 | `EmitterRenderData` | ✅ | PS |
| t11/t12 | SSGI Y / CoCg | ✅ | PS（权重 0，整段被编译掉） |
| **t17** | **深度纹理** | ❌ | **PS（软粒子淡出）** |
| t18 | 共享阴影贴图 | ✅ | PS |
| t50 | 天空探针网格 | ✅ | PS |
| t98 | 方向光阴影数据 | ✅ | PS |
| s1 | sprite 采样器 | ✅ | PS |

**⇒ 阴影、探针、雾这三项，全部跨在"本 pass 绑的槽位"和"别的 pass 的槽位"的缝里。**

> **1-11-0 之后**：b5 / b6 已由本 pass **自己拥有**（`ScopedPixelConstantBufferSlot` 守卫负责还原），
> 这道缝合上了。**t17 仍在**——D3D11 不允许同一张纹理同时作 DSV 与 SRV，
> 而粒子 pass 此刻正把主深度缓冲绑在 DSV 上。

---

## §11 已知缺陷登记

| # | 缺陷 | 位置 | 影响 | 严重度 | 状态 |
|---|---|---|---|---|---|
| R1 | 方向光项**少了一个归一化**，粒子比背后表面强 π 倍 | `ParticleLighting.hlsli` | **过曝 / 发黑两极** | **P0** | ✅ **已修（1-11-0）** |
| R2 | 环境光项的 `Color::Ambient` 修正与引擎粒子不一致 | `ParticleLighting.hlsli` | 尺度偏 | P2 | ❌ 未修（目标是对齐表面，不是对齐引擎粒子） |
| R3 | 雾传绝对世界坐标 | `RenderPS.hlsl` | 雾的量纲错、随相机海拔变 | P1 | ✅ **已修（1-11-0）** |
| R4 | 阴影视深用 b12 矩阵，投影用 b1 | `VolumetricShadows.hlsli:138` | 级联选择可能错 | P1 | ❌ 未修 |
| R5 | "无阴影信息"= 完全受光 | `VolumetricShadows.hlsli:141/161/179` | 硬边 + 9 倍落差 | P1 | ❌ 未修（待拍板，§12-3） |
| R6 | 越界 UV 被夹取而非判越界 | `:161` | 假阴影值 | P2 | ❌ 未修 |
| R7 | b5 / b6 / t17 未绑定，靠别的 pass 残留 | `GPUParticles.cpp` | 状态不可控 | P1 | 🟡 **b5/b6 已修（1-11-0）；t17 仍未**（DSV/SRV 互斥） |
| R8 | 探针网格越界有硬跳变（距相机 ±2500 Z 之外 ⇒ 可见度突然变 1） | `Skylighting::Sample` | 极端距离下的突变 | P3 | ❌ 未修 |
| R9 | 缺少 `GetSunlightFogAttenuation` | `ParticleLighting.hlsli` | 雾中粒子比表面亮 | P2 | ❌ 未修 |
| R10 | 没有 `InInterior` 门控 | 同上 | 室内/室外跳变 | P2 | ❌ 未修 |
| R11 | 缺 `ENB` 的粒子光照影响系数 | 同上 | 与 ENB 设定不一致 | P3 | ❌ 未修 |
| R12 | 缺集群光 / IBL | 同上 | 功能缺失（§4.5 三阶段） | P3 | ❌ 未修 |

**R1 与 R7 是同一个病灶的两个面。** 尺度对不对，取决于从一个**没绑过的槽位**里读到什么：
`Color::VanillaNormalization()` 要读 b6 的 `enableLinearLighting`，b6 是脏的 ⇒
归一化因子取到的是垃圾值，**不只是少乘一个 π，是乘了一个随机数**。
⇒ 两项必须一起修，只修一项不会得到可解释的结果。详见
[`particle-lighting.md` §4.9](./particle-lighting.md)。

**关于"背景借用"这一类：已经没有了。** 对账见 §1 的表格——
屏幕空间 AO 在 1-8-0 移除，SSGI 在 1-10-0 归零并从着色器里编译掉，
剩下的环境光 / 方向光 / 阴影 / 天空可见度全是"把粒子的位置交给 CS，再取回 CS 在那个位置算出的值"。
**⇒ 本表里的每一项都是尺度、状态归属或语义问题，不再是"从背景借了个数"的问题。**

**R4 / R5 / R6 仍未修。** [§14](#14-游戏内阴影诊断112-0-新增) 的游戏内诊断只是把这三条**变成可见的**：
它显示生产读到了什么、级联怎么选的、贴图覆不覆盖该点。**它不改生产模型。**

---

## §12 待决策项（需要拍板，不是我能定的）

> 上一稿里列过"探针要不要降权/去掉""软粒子淡出要不要降权"两条，
> **现予撤销**：探针是"把粒子的位置放进 CS 的计算过程再拿结果"的标准做法（§1），
> 软粒子淡出是 coverage 语义（§7 P8）。两条都不再是议题。
> **⇒ 剩下的全是"该怎么做"的模型/语义决策，没有"要不要做"的决策。**

1. **方向光的尺度**：`GetDirectionalLighting() / Math::PI`（与表面 BRDF 对齐）
   vs 改用引擎粒子的裸 `SharedData::DirLightColor.xyz`（与引擎粒子对齐）。
   两者在 LL 开/关时不等价；选哪个决定"跟表面像"还是"跟引擎粒子像"。
   **（这是 R1 的修法，必须先定。）**
   → **已定（2026-10-27）：跟表面**，但**不是**无条件的 `1/π`，而是
   **`Color::VanillaNormalization()`**（`Common/Color.hlsli:341-344`）。

   依据链（全部逐行核实）：

   | 环节 | 事实 | 出处 |
   |---|---|---|
   | 开关 | `ENABLE_LL` 是**运行期** bool，不是编译期 define | `Common/Color.hlsli:7` |
   | 粒子读到的量 | `GetDirectionalLighting()` 只在 `ENABLE_LL && !isLinear` 时含 π | `Common/ShadowSampling.hlsli:157-158` |
   | 表面读到的量 | `dirLightColor` 用**同一个公式**、同一个 `SharedData::DirLightColor` | `Lighting.hlsl:2169-2170`；`State.cpp:1026` |
   | 表面的漫反射 | `saturate(NdotL) * lightColor * Color::VanillaNormalization()` | `Common/LightingEval.hlsli:136` |
   | 归一化因子 | `ENABLE_LL ? 1/π : 1` | `Common/Color.hlsli:341-344` |

   ⇒ 粒子缺的正是那一个 `VanillaNormalization()`。**无条件 `1/π` 是错的**：
   线性照明关闭时 `GetDirectionalLighting()` 本来就不含 π，再除一次会让粒子
   比背后表面**暗 π 倍**——把"过曝"换成"发黑"，正是用户报告的另一极症状。
   用 `VanillaNormalization()` 则在四种开关组合下都与表面一致（只剩已知的 N·L 差异）。
2. **N·L 怎么办**：billboard 没有法线 ⇒ 直接光没有 NdotL ⇒ 比同位置的表面亮 1/NdotL。
   保持现状（引擎粒子也这样）/ 加一个"名义法线"（会引入视角依赖）/ 降权？
   > 现状 = 保持。1-9-0 起已接受，引擎自己的粒子同样如此。**不拍板也不阻塞后续**。
3. **"无阴影信息"的语义**：完全受光（现状）/ 按距离渐变 / 不用阴影（`ShadowStrength=0` 由作者决定）。
   （R5 的修法。）
4. **要不要上集群光（F3）/ IBL**：工作量与收益的取舍。
5. **雾**：改成相机相对 + 补 `GetSunlightFogAttenuation`？还是干脆粒子不参与雾？
   > **部分已定（2026-10-27）**：**改成相机相对**已做（1-11-0，R3）——这是量纲正确的前提，
   > 不存在"要不要"的问题。**剩下待拍板的是后两个**：
   > 要不要补 `GetSunlightFogAttenuation`（雾里的阳光衰减，`Lighting.hlsl:2174`）？
   > 雾中的粒子目前比表面亮一截。以及：粒子要不要干脆不参与雾。

---

## §13 验收清单（改完之后逐条核对）

**离线可判定的（1-11-0 已过）**：

- [x] 光照因子在"完全受光"时的量级 ≤ 背后表面同位置的量级 ⇒ 探针断言 `upperBoundOk` / `factorOk`，
      期望值 = `环境光×天空可见度 + 辐照度×VanillaNormalization()`
- [x] 同一粒子在**相机位置不动、只旋转**时亮度不变 ⇒ 断言 `the camera does not change the terms`
- [x] 同一粒子在**相机远近变化**时，只有场景本身变了的地方才变 ⇒ 断言 `the screen pixel does not change the terms`
- [x] 粒子 pass 绑定的槽位表与 §10 一致，且每一项都有明确的 owner ⇒ b5 / b6 显式绑定 + RAII 还原；t17 仍缺（已登记）
- [x] 探针 / 阴影 / 雾三项各自归入 A/B/C 三类之一，且**没有一项是"借背景那一像素"**
      ⇒ 探针断言 `the background does not reach the particle` + SSGI/non-SSGI 变体 digest 逐字节相同
- [x] `Emissive` 与 `Lit` 仍正交 ⇒ 故障注入第 1 条
- [x] alpha 不变式（`material.rgb == 直色 × alpha`）在所有新项下保持 ⇒ 故障注入第 5 条
- [x] **归一化因子的两个分支都测到**（1-11-0 新增）⇒ 探针跑线性照明开 / 关两轮；
      关的那一轮是唯一能抓住"无条件 ÷π"的断言
- [x] 故障注入 7 条全部被捕获（含"方向光不做归一化"），生产文件按字节还原

**只能实机判定的**：

- [ ] 阴影区内外的亮度落差 ≤ 场景同位置的落差（等 R5 的语义拍板后才有意义）
- [ ] `Lit=0` 时粒子与 1-9-0 之前逐像素一致
- [ ] 同一距离的粒子与它背后的表面，雾的浓淡一致（R3 的实机确认）
- [ ] 线性照明开 / 关时，粒子与背后表面的**相对**亮度不变

---

## §14 游戏内阴影诊断（1-12-0 新增）

一个**只读**的诊断：它把生产路径读到的阴影原样画出来。

> **它没有修任何东西。** §11 里的 R4 / R5 / R6 **一条都没修**，
> 生产模型与 1-11-0 完全一样。诊断只是让这三件事**可见**。

**入口**：CS 菜单 → GPU Particles → Debug → **Shadow diagnostics** → **Shadow diagnostic**。
四个选项互斥：**Off** / **Shadow visibility** / **Cascade selection and range** / **Shadow coverage**。
与 **Material diagnostics**（材质阶段诊断）互斥——同一时刻只有一个诊断在改画面。

**读什么**：粒子**中心**的真实世界坐标，加上当帧的 b5（SharedData）、b12（引擎 per-frame）、
t18（共享阴影贴图）、t98（方向光数据）。阴影值取自**生产的光照 gather**
（`ShadowSampling::GetLightingShadow`），诊断**不另算一遍阴影**。
覆盖判定用的是**夹取之前**的光空间坐标：生产的 `saturate()` 会把越界的 UV 夹到边缘，
夹边读数不是这个点的读数（对应 R6）。

**颜色图例**（面板里逐行写着）：

| 视图 | 颜色 | 含义 |
|---|---|---|
| Shadow visibility | 灰 | 生产返回的阴影：黑 = 全遮挡，白 = 全受光 |
| Cascade selection | 绿 / 青 | 级联 0（近）/ 级联 1（远） |
| Cascade selection | 黄 | 两个级联正在混合 |
| Cascade selection | 红 | 超出 `EndSplitDistances.y`：阴影贴图**根本没读**（R5 的出口） |
| Shadow coverage | 绿 / 青 / 黄 | 同时在两级联的光空间内 / 只在级联 0 / 只在级联 1 |
| Shadow coverage | 红 | 两级都不在 ⇒ 贴图不覆盖该点，生产的 `saturate()` 只是把采样夹到边缘（R6） |
| 全部 | 品红 | **阴影不可读**：体积阴影特性未加载 / 本帧没有阴影贴图 / 缺方向光数据 / 本帧场景没有方向光 |

诊断画的是**精灵自己的 coverage**（颜色键、Lit、Emissive、雾、软淡出全部绕过），
深度测试与混合状态仍是发射器自己的。

**怎么测（固定世界点，只转相机）**：

1. 放一个**固定世界点**的 Box 云团（发射器位置写死，不跟随玩家）。
2. 选 **Shadow visibility**，截图；**只转相机**（不移动），再截图。
   两张不同 ⇒ 生产阴影随相机姿态变（§4.1 / R5）。
3. 切 **Cascade selection and range**：颜色在绿 / 黄 / 青 / 红之间变化 ⇒ 级联选择随相机变。
4. 切 **Shadow coverage**：红 ⇒ 贴图不覆盖该点。
5. 全是品红 ⇒ 阴影不可读，面板那一行写了缺哪一样。

**离线佐证**：`tools/gpuparticles-regression/shadow_camera_probe.*` 已经证明
**即使两级联的遮挡一致**，view-depth fade 也会让固定世界点的阴影随相机旋转改变；
`shadow_diagnostic_probe.*`（1-12-0 新增）用独立的 C++ oracle 验证了上面这个诊断的算术。

> **1-13-0 扩展**：新增 **Raw VSM** 与 **Distance fade contribution** 两个视图，
> 以及**固定世界锚点**数值面板——见本文档 §15。

---

## §15 阴影诊断 1-13-0：Raw VSM / Distance fade 两视图 + 固定世界锚点

1-12-0 的诊断只给出生产的**一个数**（`lerp(1, raw, fadeFactor)`），
以及这个数背后的**选择**（级联、覆盖）。这一版把它拆成**两个因子**，
并加一个**固定世界点**的数值面板。

> **同样没有修任何东西。** §11 里的 R4 / R5 / R6 **一条都没修**，
> 生产模型与 1-11-0 完全一样。1-13-0 只让生产读的**中间量**变得可见。

### §15.1 新增两个视图

入口不变：CS 菜单 → GPU Particles → Debug → **Shadow diagnostics** → **Shadow diagnostic**。
选项从四个变成六个（互斥，Off 保持）：

| 视图 | 画什么 |
|---|---|
| **Shadow visibility** | 生产的最终阴影（灰），与 1-12-0 相同 |
| **Cascade selection and range** | 级联选择 / 混合 / 越界，与 1-12-0 相同 |
| **Shadow coverage** | 贴图覆盖，与 1-12-0 相同 |
| **Raw VSM**（新） | **阴影贴图自己的读数**：生产的级联选择、mip、级联混合都照用，**但没有距离淡出** |
| **Distance fade contribution**（新） | **距离淡出的贡献权重** |

**Distance fade 的 0/1 含义**（面板图例里逐字写着）：

- **白（1）**：贴图的读数**原样**被采用。
- **黑（0）**：距离淡出把贴图的读数**整个丢掉**，结果恒为 1（全受光）。
- **红**：超出 `EndSplitDistances.y`——生产**根本没读贴图**，两个因子都没有值
  （生产的提前返回就是 1）。

生产的阴影就是这两者的组合：`final = lerp(1, raw VSM, fadeFactor)`。
分开看才说得出**是哪一半动了**。

### §15.2 唯一实现：生产 helper 的分解

生产路径是 `VolumetricShadows::GetVSMShadow2D`（上游 `features/Volumetric Shadows`）。
1-13-0 把它拆成：

- `VolumetricShadows::GetVSMShadow2DResult(position)` —— **同一套算术**，
  但把中间量（view depth、级联选择、越界、贴图读数、淡出权重）保留下来；
- `VolumetricShadows::GetVSMShadow2D(position, out detailedShadow)` —— 变成前者的薄封装，
  **算术与顺序完全不变**，返回值与 1-12-0 逐位相同。

诊断读的是 `GetVSMShadow2DResult`，所以诊断与生产**共用同一份级联选择 / mip /
级联混合 / 淡出曲线**，树里没有第二份公式。

> **fork 差异（须知）**：`features/Volumetric Shadows/Shaders/VolumetricShadows/VolumetricShadows.hlsli`
> 与上游 1.9.0 **不再逐字相同**（只多了 `GetVSMShadow2DResult` 与封装改动）。
> 该文件在文件头写明了这一点。要回到上游状态，删掉 `GetVSMShadow2DResult`、
> 把 `GetVSMShadow2D` 的函数体换回即可——诊断会随之失去那两个视图，但生产不受影响。

### §15.3 固定世界锚点（数值面板）

**为什么需要**：诊断是**逐粒子**的，而粒子会动（被模拟、被生成、会死）。
"转相机时阴影变了"因此是有歧义的——**点本身可能也变了**。
锚点把这个歧义去掉：它是**一次捕获的世界坐标**，面板量的是生产在**那个点**上的项。

**协议（捕获，然后只转相机）**：

1. 面板里勾 **Measure a fixed world point**。
2. **Distance in front of the eye** 决定锚点落在眼前多远（默认 2000）。
3. 按 **Capture anchor**。锚点 = 本帧**绘制实际用的**眼睛位置 + 该帧
   `cameraView` 的**第三行**方向 × 距离（渲染空间，与粒子同一空间）。
   方向不是假设的：面板用引擎自己的 `cameraViewProj` 检查锚点落在相机**前面**
   （clip W > 0），落在后面就把方向翻过来；两边都不成立则拒绝捕获并写日志。
4. **只转相机，不移动**。面板每 10 帧刷新一次数值。

> **移动相机会让锚点失效**：渲染空间是绕玩家重基化的，相机一动，锚点跟着走。
> 所以协议是"捕获，然后只转"。

**面板读什么**（每一行都是一个 GPU 侧的数字，全部来自生产分解）：

| 行 | 含义 |
|---|---|
| anchor world position | 捕获的绝对世界坐标（渲染空间） |
| view depth / fade ratio / fade factor / cascade select | 相机自己量出来的线性视深、原始淡出比例、淡出权重、级联混合系数 |
| raw VSM / final shadow / detailed shadow / beyond range | 贴图读数 / 生产返回值 / 生产的 detailed shadow / 是否越界 |
| raw light space 0、1 (x, y, z) / covered | 两级联的**夹取之前**的光空间坐标，以及该点是否在贴图体积内 |
| splits: start (x, y) / end (x, y) | t98 里的级联切分距离 |
| b12 camera / primary cascade | 探针那一帧 **b12 的相机位置** / 生产选中的主级联 |
| cascades blended / anchor valid / directional shadows this frame | 是否混合级联 / 锚点有效 / 该帧场景有没有方向光 |
| final = lerp(1, raw VSM, fade factor) | 面板**当场重算**的组合值，与生产返回值并排显示 |
| measured on frame | 这些数是在哪一帧读到的（**消费帧**） |
| producer frames | 生产者自己记的帧号（见 §15.4） |

**不可用的情形，面板直说**：

- **没有方向光的那一帧**：生产会**不读贴图**直接返回 1，面板用橙色提示
  "raw VSM 是贴图的残留、不是生产的数"。
- **越界**：面板用橙色提示"超出最后一级联"。
- **阴影读不出来**（体积阴影特性没加载 / 本帧没有贴图 / 缺方向光数据）：
  1-12-0 的那一行"缺哪一样"照旧。

### §15.4 帧号：生产者记的 vs 消费帧

诊断面板里的帧号分两类，**不混**：

- **消费帧**（`measured on frame`）：探针**读到**这些数的那一帧。
  它只说明"什么时候读的"，**不能**说明背后的贴图是什么时候产的。
- **生产者帧**（`producer frames`）：只有**确实由生产者记录**的才显示：
  - **阴影贴图**：由 `VolumetricShadows::CopyShadowLightData()`（真正降采样 + 模糊
    贴图的那一遍）记下写入帧。
  - **方向光数据（t98）**：由 `Deferred::CopyShadowLightData()`（真正上传 t98 的那一遍）
    记下上传帧。

> **拿不到的 metadata（不猜）**：
> - **b12（引擎 per-frame 块）没有生产者帧记录**。引擎自己上传它，本项目不拥有它，
>   所以面板**不**声称它的生产帧；面板只说"探针在这一帧读到的 b12 相机"。
> - 贴图**内容**的生成时刻（GPU 真正跑完模糊的那一帧）与"写入命令被提交的那一帧"
>   不同；本项目记录的是**提交帧**，面板的措辞是"written on frame"，
>   不是"rendered on frame"。

### §15.5 离线佐证（1-13-0）

- `tools/gpuparticles-regression/shadow_camera_probe.*`（已扩展）：
  现在**同时调用生产 wrapper 与生产分解**，并断言
  **分解的最终阴影 == wrapper 的返回值**（即这次重构没有改动生产），
  逐字段对比 `rawShadow` / `fadeFactor` / `fadeRatio` / `cascadeSelect` /
  `primaryCascade` / `blends` / `beyondRange`，
  并用**独立的 C++ oracle** 断言
  **`lerp(1, oracle.rawShadow, oracle.fadeFactor) == 生产的阴影`**。
  该探针本来就是"固定世界点 + 只转相机"的装置：
  **光空间坐标在所有角度不动**（对照）、**视深随角度变**。
- `tools/gpuparticles-regression/shadow_diagnostic_probe.*`（已扩展）：
  颜色函数是**纯函数**，所以用**合成 terms** 驱动，新增 8 个颜色用例：
  Raw VSM 的数值 / 越界红 / 无阴影品红，Distance fade 的数值 / 越界红 / 无阴影品红，
  外加两个既有视图的不可用品红。**Distance fade 视图**另外进入主循环，
  因为它的权重不需要贴图，oracle 自己就能算。

### §15.6 尚未在游戏内验证

1-13-0 的全部结论来自**离线探针**与**代码审读**：
**没有进过游戏**。实机需要核对的是：

1. 面板的六个选项与图例都出现，Off 仍然回到出图路径。
2. 锚点捕获后只转相机，数值随相机变（view depth 变、raw light space **不变**）。
3. 固定世界点云团在 Raw VSM / Distance fade 两个视图下的颜色，
   与锚点面板的数字**互相对得上**。

---

## §16 锚点的放置与跟随（1-13-1）

1-13-0 的锚点只有一种放法：**眼睛前方固定距离**（§15.3）。
那要求使用者心里先有一个"云团大概在哪"的估计。1-13-1 给出另外两种放法，
并且把**一次性固定**与**持续跟随**分成两件明确的事。

### §16.1 三种来源

| 来源 | 怎么来 | 会不会自己动 |
|---|---|---|
| **eye forward** | 眼睛 + 相机前向 × 距离（§15.3 的老路径，保留） | 不会 |
| **cloud centre** | 按 **Place at cloud centre** | 不会（一次性固定） |
| **node** | 按 **Bind anchor to this node** | **会**（跟随 node） |

**cloud centre 复用的是 `ResolveWorldOrigin()`**——就是绘制那一帧真正用来决定
发射原点的那次调用，**不是另写一套坐标算法**。因此 node 附着 > 面板 source override
> INI `position` > FollowPlayer 这层优先级，锚点与云团是**同一套**。

**一次性固定 vs 跟随**：

- **定位云团中心 = 固定世界锚点**：按下那一刻的坐标就定死，之后发射器再动，
  锚点**不动**。这正是 §15.3 协议（"捕获，然后只转相机"）的前提。
- **node 绑定 = 跟随 node**：锚点每帧读 node 的世界变换（**CPU 侧读**，
  没有 GPU 同步），node 动锚点就动。要在"点本身会动"的情况下量一个固定点，
  就按 **Freeze**：停止跟随、保持当前坐标，之后只转相机。

### §16.2 节点失效：不回落

node 解析不出来时（源没了、路径没了、发射器被重载后不再解析）：

- 锚点**保持上一次的位置**；
- 面板用橙色写明"the node is gone - the anchor stays where it was.
  It did not jump to the player and it did not jump to the origin"；
- **绝不**回落到玩家位置或原点——静默跳走会让数字描述一个屏幕上并不存在的点。

触发路径是现成的：`Reload Emitters` 与 `Detach` 都会重跑 `ApplyAttachments()`，
未解析的附着会把 `attachNode` 置空。

还有一条更隐蔽的：**发射器列表被重建后顺序变了**，索引可能指向**另一个**发射器。
绑定因此额外记了**发射器的文件名**——文件名才是跨重建稳定的身份——
对不上就当作失效处理，锚点同样不跳。

### §16.3 屏幕标记

锚点在屏幕上画一个**青色十字**（复用现有 overlay 机制）：

- 投影用**生产用的那套矩阵**（本特性上传的 `cameraView` / `cameraProj`），
  和 node 十字共用同一个 `ProjectToNdcUploaded()`；
- **相机背后不画**（clip W ≤ 0 的点没有屏幕位置）；
- 标上来源（eye forward / cloud centre / node + 名称）；
- 左上角另有一行给出世界坐标与屏幕坐标，屏幕外时写 `not on screen`。

**没有新增每帧 GPU 同步**：node 的世界变换是引擎状态（CPU 侧读），
标记走 ImGui 的绘制列表。

### §16.4 面板位置与按钮

锚点面板（**Shadow diagnostics** → **Fixed world anchor**）：

- **Anchor emitter**：锚点**自己的**发射器选择器。Node Attachment 段里那个
  是**另一个**，两者各管各的：这里选"锚点放在哪个云团"，那里选"锚点跟哪个 node"。
- **Place at cloud centre**：把锚点放到上面选中的发射器的**实际发射中心**（固定）。
- **anchor source**：一行说明锚点是谁放下的。
- 绑到 node 之后额外出现：**Freeze** / **Resume following** / **Release follow**。

node 绑定按钮放在 **Node Attachment (test)** 段里、**Detach** 旁边
（**Bind anchor to this node**）——node 在那里挑，绑定也在那里做。
绑定只对**已解析**的 node 有效：未解析的附着没有 node 可跟，
面板**拒绝**这次绑定而不是悄悄跟到 INI / 玩家源上去。

### §16.5 1-13-1 尚未在游戏内验证

和 §15.6 一样：1-13-1 **只改了 C++**（没有改 shader，也没有改受光模型），
全部结论来自代码审读，**没有进过游戏**。实机要核对的是：

1. **Place at cloud centre** 后面板的世界坐标与 Node Attachment 段的 **Origin:** 一致
   （同一个 `ResolveWorldOrigin()`）。
2. **Bind anchor to this node** 后面板显示 "following the node"，
   屏幕上的青色十字跟着 node 走。
3. **Freeze** 之后坐标不再变，数值随相机转而变（与 §15.3 的协议一致）。
4. node 失效（`Detach` 或 `Reload Emitters`）后面板变橙，坐标**没有跳**。

---
## §17 相关文档

- [`particle-lighting.md`](./particle-lighting.md) —— 光照模型本体（§4 是模型，§4.8 是上一轮的视角依赖复查）
- [`../issues/camera-space-saga.md`](../issues/camera-space-saga.md) —— 投影链的历史（§39/§40）
- [`../issues/blending-modes.md`](../issues/blending-modes.md) —— 混合模式与雾的方向
- [`../reference/CS-feature-map.md`](../reference/CS-feature-map.md) —— 引擎能力对照
- [`../PLAN.md`](../PLAN.md) —— 总纲

---

## §18 阴影采样与诊断的合同（1-13-4）

这一节是**稳定合同**：生产代码按它实现，离线回归按它判定，游戏内读数按它解释。

**验收状态：当前粒子接收光照、阴影与自发光能力已完成**（2026-10-29，用户实机确认）。此结论不扩展到尚未实现的集群点光、粒子照亮环境或粒子投射阴影；现场反馈与闭环范围见[实机验收记录](../issues/camera-space-saga.md#实机验收2026-10-29)。前文诊断过程中的“尚未证明修复”是当时的历史状态，不再作为当前待验收事项。

### §18.1 采样器的 LOD 范围

粒子 pass 只用**一个** sampler（`GPUParticles::linearClampSampler`，绑在 s1，`RenderPS.hlsl` 把它 alias 成 `LinearSampler`）：精灵贴图数组和**方差阴影图**都用它。

阴影图把两个 cascade 放在**两个 mip** 里（mip 0 = cascade 1，mip 1 = cascade 0，见 `VolumetricShadows.cpp`），生产用 `SampleLevel(LinearSampler, uv, 1u - cascadeIndex)` 读它们。

⇒ **合同：sampler 的 LOD 范围必须是完整合法区间（`MinLOD = 0`，`MaxLOD = D3D11_FLOAT32_MAX`）。**
`MaxLOD` 默认为 0，而 `MaxLOD = 0` 会把**每一次** mip 请求夹到 mip 0 —— cascade 0 于是读到 cascade 1 的 moments。

sampler 描述**只写一处**：`CommunityShaders/src/Utils/LinearClampSampler.h` 的 `Util::MakeLinearClampSamplerDesc()`。离线回归包含**同一个头文件**，所以它量的是生产自己的 sampler，不是副本。

> 副作用（已知）：精灵贴图数组有 mip 链，而 `MaxLOD = 0` 让它一直采 mip 0。放开范围后精灵会按 LOD 过滤。这是「漏设 MaxLOD」的真实后果，不是新的调色。

### §18.2 级联覆盖：只读被覆盖的级联

光空间位置是**纹理坐标**（x、y 是 UV，z 是深度，合法区间都是 [0, 1]）。越界的点**不在图里**；旧的 `saturate()` 会把它夹到**图边缘**，于是边缘读数被当成了这个点的读数。

⇒ **合同（`VolumetricShadows::IsInsideShadowMapVolume`，唯一实现）**：

- 一个 cascade **只有覆盖该点时才被读**；
- 两个 cascade **都覆盖时才做混合**；
- 只有一级覆盖时，**那一级就是读数**；
- 一级都不覆盖时，**不读图**，答案是「不被遮挡」；
- 有效区域的行为与距离 fade **不变**。

**级联选择只说「偏好哪一级」，不禁止另一级。** 首选级联**不覆盖**该点时，必须检查**另一级**是否覆盖：覆盖就读它（与是否混合无关），不覆盖才答「不被遮挡」。
（1-13-4 之前只在**混合**区间检查另一级，于是「首选不覆盖、另一级覆盖」的非混合情形被答成 1.0 —— 那是「什么都没读」，不是那一级的读数。）

诊断的 cascade / coverage / raw / final 视图必须反映**实际被读的那一级**（`VSMShadow2DResult::usedCascades`，位掩码：bit 0 = cascade 0，bit 1 = cascade 1，0 = 没读图）。
读数**实际来自哪一级**由 `VolumetricShadows::GetActualCascade(usedCascades, primaryCascade)` **从掩码派生**
（掩码 1 ↔ cascade 0，掩码 2 ↔ cascade 1，掩码 3 ↔ 首选级，掩码 0 ↔ 没读图）：不另存第二个数，于是两者不可能互相矛盾。
（顺带记一笔：给 `VSMShadow2DResult` **加一个成员**会让 fxc 报 X4000「可能未初始化」，
所以走派生而不是加字段 —— 见 [`../issues/camera-space-saga.md`](../issues/camera-space-saga.md) §41。）

3D 射线路径（`GetVSMShadow3D`）**不在本轮范围内**，保留自己的 `saturate()` 与混合。

### §18.3 ESRAM 阴影图是可选输入

`DownsampleShadowCS.hlsl` 把主阴影图和 **ESRAM** 阴影图按 `min()`（最近的深度胜）合并。ESRAM **不一定存在**：引擎没有它时那个槽是空的，而空视图读作 0 深度 —— 0 是**最近**的深度，`min()` 会把它选进**每一个** texel，整张阴影图于是说「全被遮挡」。

⇒ **合同：ESRAM 不可用时明确降级为主阴影图单独出图**（可用性由**资源本身**报告：未绑定的视图没有尺寸）。**合法深度 0 仍然是深度**，照常参与合并 —— 判据说的是**输入在不在**，不是它的值。

### §18.4 锚点探针：输入的身份，不是它的存在

固定世界锚点探针在**粒子 pass 内部**跑，读的就是**粒子读的那张图**（t18 槽）。

⇒ **合同**：

- 输入不可用（没有阴影图 / 没有方向光数据）时**不提交探针**，面板显示 **N/A / unavailable**，绝不显示一个「近零阴影」；
- 回读**迟到**时，输入已经消失的，旧的有效读数**不得**覆盖当前的缺失状态；
- 面板记录**输入的身份**：view 指针、mip 范围、生产者的 generation。**成员纹理存在**不等于生产可用 —— 两者甚至可能不是同一个资源；
- **输入缺失不是 GPU 故障**：没有输入就没有东西可测，探针在输入回来后照常再跑；「回读拿到不可用的数」才是故障。

判定只有一处：`CommunityShaders/src/Features/GPUParticlesShadowAnchorDecision.h` 的 `GPUParticlesShadowAnchor::DecideShadowAnchor()`。
生产在**两个**地方用它 —— 提交闸门（`GPUParticles.cpp` 的 `RunShadowAnchorProbe`）与回读（`ReadBackShadowAnchor`）—— 所以「能不能提交」与「能不能显示」不可能互相矛盾。
离线回归 `run_shadow_anchor_decision_probe.ps1` 直接包含**同一个头文件**，并检查生产确实在两处调用它。

### §18.5 样本属于它被采集时的锚点

Utility draw 探针的样本带着**采集时**的世界坐标和锚点的 **revision**。

⇒ **合同**：锚点被**重新放置 / 绑定 / 跳回节点 / 清除**时 revision 递增；**跟随节点移动不递增**（那还是同一个点，变的只是它在哪，而样本自己说它是在哪测的）。**旧 revision 的 pending 样本直接丢弃**，不得冒充当前锚点的读数；面板显示的是**实际采样世界点**。

**归属要在渲染时再问一次。** pending 样本被拒绝还不够：**已完成**的样本也是属于某个 revision 的，锚点换掉之后它就过期了。
所以生产把归属放进 `GPUParticlesUtilityProbe::SampleState`：回读时 `AcceptReadback()` 决定收不收，**每次画面板时** `CanDisplay()` 再问一次「它还属于当前锚点吗」。
不这样做的后果很具体：完成 A → 换到 B → 在 B 的第一次回读回来之前，面板上一直显示着 A 的读数。

