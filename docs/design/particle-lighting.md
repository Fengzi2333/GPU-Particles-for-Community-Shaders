# 粒子接收场景光照与阴影

> 状态：**当前粒子接收光照 / 阴影与自发光能力已完成，用户实机验收通过**（2026-10-29，GPUParticles 1-13-4）。
> 当前合同：在粒子自身世界位置接收 SH 环境光、方向光与方向光阴影，使用探针可见度；环境光采用固定世界 up、不做相机相关的球形法线 N·L；`Lit` 与 `Emissive` 控制受光及自发光，借用背景的屏幕空间间接光权重保持为零。
> 采样器完整 LOD 范围、2D 级联覆盖回退和诊断有效性以[阴影采样合同](./lighting-parameter-audit.md#18-阴影采样与诊断的合同1-13-4)为准。
> **L3a（IBL 环境光）已实现并于 2026-10-30 用户实机验收完成**：IBL 可用时替换 SH 环境项，不可用时回退原 SH＋探针路径。L3b（集群点光及局部阴影）已于 2026-11-03 在当前已测环境完成用户实机验收，见 [L3b 设计](./l3b-point-lighting.md)与[实机验收记录](../issues/l3b-point-shadows.md#12-实机验收2026-11-03)。L4（粒子投射阴影）以[透射场生产设计](./l4-transmittance-production-plan.md)及[消费接入设计](./l4-transmittance-consumption-plan.md)为准；F3（粒子照亮环境）仍为后续扩展。L3a 合同与验收见 [L3 设计](./l3-lighting.md)。
> **1-23-0 接入边界（新增行为待实机）**：T5 和透明 T2 默认关闭，分别由 `EnableScreenSpaceBounce`、`TransparentMotionVectors` 启用。透明粒子只借用同帧同视图的 EHF froxel，以 `1 - fog.w` 衰减预乘颜色和覆盖或体积显示权重；不可用时保留解析雾，不叠加已由场景合成的散射。
> 下文保留早期方案与迭代讨论，不能把其中已撤回的屏幕空间 AO、球形法线 N·L 或待办状态当作当前合同；实机验收与故障证据见[闭环记录](../issues/camera-space-saga.md#实机验收2026-10-29)。
> 依据：[`tech-design.md`](./tech-design.md) §5.7 的「光照 / 阴影 ⬜ 未做」，
> [`reference/CS-feature-map.md`](../reference/CS-feature-map.md) §3.5 的 CS 粒子光照事实，
> [`PLAN.md`](../PLAN.md) §7 排定的第一优先项。

## 1. 目标

粒子目前只有**自发光色**：颜色来源是发射器颜色键或 DDS 的 RGB（1-7-9 的正式开关），
两者都与场景光照无关。于是同一堆烟在室内、日照下、夜晚和火光旁看起来一模一样，
像贴在画面上而不是站在场景里。

本 feature 让粒子**接收 CS 场景里真实存在的光照与阴影**，并保留"自己发光"的能力：
每个发射器自己决定受光多少。

**两条用户已明确的要求**：

1. **不用"模拟光照"**。CS 有全局光照（IBL / Skylighting）和屏幕空间光追（SSGI），
   粒子应当被**这些真实光照**照亮，而不是被一个手写的简化模型照亮。
   否则开着 SSGI 时，不透明墙面被 GI 照亮、粒子却不是，粒子就会和背景对不上。
2. **本轮不碰材质诊断**。目前没有材质方面的错误，分阶段诊断的改动不进入本轮。

## 2. 两种阴影，先分清

| | 含义 | 本 feature 的定位 |
|---|---|---|
| **接收阴影** | 别的光源（太阳）照到粒子上，粒子处在阴影里会变暗 | **L2，已实现**：读 CS 已经算好的阴影图，不用自己算 |
| **投射阴影** | 粒子自己在地面 / 墙上留下阴影 | **L4，未实现**：要做，不是"引擎没做所以我们也不做" |

投射阴影比"接收"难得多（要往引擎的阴影图里写），路线见 §5。

## 3. 现状事实（已核实）

| 事实 | 出处 |
|---|---|
| 粒子绘制发生在**后处理 pass**（延迟合成之后、放大与色调映射之前） | `GPUParticles.h` `OnDeferredPassEnded()` / `DrawForPostProcess()` |
| 粒子 pass 在主 render target 上设**全屏 viewport**，因此像素着色器里的 `positionCS.xy` **就是**屏幕像素坐标 | `RenderPS.hlsl` 的 viewport 段与其注释 |
| 引擎自己的 `Particle.hlsl` 用的是**无 N·L 的平面光照**：`ambient + dirLight*shadow + 集群光` | `package/Shaders/Particle.hlsl` |
| **SSGI 的间接光与 AO** 在延迟合成里以 t10–t13 提供，消费者的解码是 `Color::YCoCgToRGB` + `SphericalHarmonics::SHHallucinateZH3Irradiance` | `package/Shaders/DeferredCompositeCS.hlsl`、`src/Deferred.cpp` |
| `ShadowSampling::GetLightingShadow()` **只有在定义 `VOLUMETRIC_SHADOWS` 时才真的取阴影**，否则恒返回 1.0 | `package/Shaders/Common/ShadowSampling.hlsli` |
| 方向光阴影数据是 `DirectionalShadowLights`（t98），每帧由 `Deferred::CopyShadowLightData` 写入 | `src/Deferred.cpp` |
| CS 的 VSM 阴影图是 `SharedShadowMap`（t18），由 VolumetricShadows feature 生成 | `src/Features/VolumetricShadows.cpp` |
| VSM 的取样位置约定是**相机相对**（shader 内部自己加回 `CameraPosAdjust`）；我们的 `positionWS` 是**绝对世界坐标** | `VolumetricShadows.hlsli` vs `RenderVS.hlsl` |
| `SharedData::GetAmbient()` / `ShadowSampling::GetDirectionalLighting()` 在 `Common/` 下，**RenderPS.hlsl 可以直接用** | `RenderPS.hlsl` 的 include 段 |
| `EmitterRenderData` 的 6 个 float4/uint4 成员（192 字节），C++ 与 HLSL 必须逐字段一致 | `GPUParticles.hlsli` |

**关键推论**：光照的大部分项**不需要新算法**，只需要**绑定 CS 已经算好的东西**
（SSGI 的 GI 贴图、SH 环境光、IBL 贴图、集群光表、VSM 阴影图）。
每一项都**独立降级**：对应的 feature 没启用就跳过那一项，其余照常。

## 4. 光照模型（已实现）

把 CS 自己给不透明表面用的光照项，搬到粒子上：

| 项 | 来源 | 依赖 | 没有时 |
|---|---|---|---|
| **屏幕空间间接光（GI）** | SSGI 的 `texIlY` / `texIlCoCg`（t11 / t12），按粒子的屏幕像素坐标采样，用 `Color::YCoCgToRGB` 解码 | SSGI feature | 跳过（indirect = 0） |
| **屏幕空间 AO** | SSGI 的 `texAo`（t10）的**可见度**，**再除以顶点 AO 的可见度**（t9 的 `Masks2Texture`），与延迟合成同式 | SSGI feature | 跳过（ao = 1） |
| **半球环境光** | `Color::Ambient(max(0, SharedData::GetAmbient(normal)))`（Skylighting 的 SH + 延迟合成的环境光修正） | 无，恒有 | — |
| **方向光** | `ShadowSampling::GetDirectionalLighting()`（带 LinearLighting 修正） | 无，恒有 | — |
| **方向光阴影** | `ShadowSampling::GetLightingShadow(positionWS_rel, out detailed)` | VolumetricShadows feature + t18 / t98 | shadow = 1 |
| **IBL 环境光** | `ImageBasedLighting::GetDiffuseIBL(ambient, normal)` | IBL feature + env/sky IBL 贴图 | **L3，未实现** |
| **集群点光** | `LightLimitFix` 的 `lightGrid` / `lightList` / `lights` | LightLimitFix feature | **L3b 已接入、离线门禁通过，待实机**，见 [L3b 设计](./l3b-point-lighting.md) |

**为什么必须有 SSGI 那一项**：SSGI 开着的时候，延迟合成已经把 GI 乘进了不透明表面
（`DeferredCompositeCS.hlsl`）。粒子若只拿环境光 + 方向光，就会和背后的墙亮度对不上 ——
那正是"模拟光照"露馅的地方。所以"接收真实光照"和"接收 SSGI 的 GI"是同一件事。

**法线**：GI 的 SH 锥需要方向。billboard 没有法线，这里用**朝向相机的法线**
（粒子可见的那一面），而不是引擎自己粒子用的固定"上"（`Particle.hlsl`）。
理由：billboard 是一块始终面向相机的四边形，本身没有法线；引擎的粒子用一个固定的世界"上"
来取环境光，于是它的环境光项**不随相机转动**。朝向相机的法线让环境光与场景其余部分
的行为一致——玩家绕着粒子走时，受光方向跟着走，而不是像贴纸一样钉死。
退化保护：`cameraWS - positionWS` 的长度小于 `1e-8`（粒子正好在相机位置）时回退到 `(0,0,1)`，
避免归一化出 NaN。

**阴影只作用于方向光**：环境光与屏幕空间间接光不在太阳的阴影图里，
把它们一起衰减会让"站在阴影里的粒子"被压暗两次。
**遮蔽只作用于直接光与环境光**：间接光是"弹过之后"的光，不该被它弹离的那张表面再遮一次 ——
这与延迟合成的顺序一致。

### 4.1 跟谁对齐：延迟合成，不是引擎的粒子

有两处**故意**跟延迟合成（`DeferredCompositeCS.hlsl`）一致，而**不**跟引擎自己的粒子
（`package/Shaders/Particle.hlsl` / `ShadowSampling::GetAmbientLighting()`）一致。
写清楚，免得下一个人以为漏了：

| 项 | 延迟合成（我们跟的） | 引擎的粒子（我们不跟的） |
|---|---|---|
| 环境光 | `Color::Ambient(max(0, SharedData::GetAmbient(normalWS)))` | `max(0, SharedData::GetAmbient(...))`，**没有** `Color::Ambient` 这一层 |
| 屏幕空间 AO | `saturate(ssgiAo / max(vertexAO, EPSILON_DIVISION))`，**还要除以顶点 AO** | 没有这一项 |

理由：目标是"粒子和它背后那面墙一致"。那面墙是延迟合成画出来的，
所以对齐的对象是延迟合成，不是引擎的粒子。少了 `Color::Ambient` 这一层，
LinearLighting 开着且环境光 gamma 不是默认值时，粒子的环境光就和墙对不上；
少了顶点 AO 的除法，两者的遮蔽强度就对不上。

`Color::Ambient` 是 LinearLighting 开着时的环境光 gamma / 倍率修正
（`Common/Color.hlsli`）。顶点 AO 来自引擎 G-buffer 的 `Masks2`（t9），
存的是 `1 - vertexAO`（`Lighting.hlsl` 这样存，清零即"无顶点遮蔽"），
延迟合成把它读成 `vertexAO = 1 - Masks2Texture.x` 再相除 —— 我们照抄这一步。


### 4.2 最终公式（实现即此，逐字对应 `ParticleLighting.hlsli`）

> 这是**当前已实现**的公式。它只有散射项，没有自发光项 ——
> 缺口与改法见 **§4.3**（发光烟雾的语义与光学模型）。

```
normalWS    = normalize(cameraWS - positionWS)                  // 长度 < 1e-8 → (0,0,1)
ambient     = Color::Ambient(max(0, SharedData::GetAmbient(normalWS)))
directional = ShadowSampling::GetDirectionalLighting()
shadow      = (shadowStrength > 0)
                  ? ShadowSampling::GetLightingShadow(
                        positionWS - FrameBuffer::CameraPosAdjust.xyz, detailed)
                  : 1
shadowMix   = lerp(1, shadow, saturate(shadowStrength))
ao          = SSGI ? saturate(
                        (1 - texAo[pixel].x)
                        / max(1 - texMasks2[pixel].x, EPSILON_DIVISION))
                  : 1
indirect    = SSGI ? max(0, Color::YCoCgToRGB(float3(
                        SHHallucinateZH3Irradiance(texIlY[pixel], normalWS),
                        texIlCoCg[pixel].xy)))           : 0
lighting   = (ambient + directional * shadowMix) * ao + indirect
material.rgb *= lerp(float3(1,1,1), lighting, saturate(litAmount))
```

**alpha 一个字节都不动**。乘法只作用在 RGB 上，预乘不变量
`material.rgb == straight * material.a` 依然成立（`straight` 变成被照亮后的颜色），
所以淡出、雾、软粒子、近距淡出的行为与加光照之前完全一致。

**材质链顺序**：`compose → 光照 → soft fade → near fade → fog`。
光照在淡出与雾之前，于是雾里衰减到雾色的过程是对的（雾色本身是场景光照过的颜色）。

### 4.3 发光烟雾的语义与光学模型（2026-10-26 讨论结论，**未实现**）

> 这一节是**讨论结论**，不是实现记录。它定义下一轮要做的东西。
> 下面 §4.2 的公式是**当前已实现**的；本节说明它为什么需要改，以及改成什么。

#### 4.3.1 语义：自发光是介质自己的属性

上古卷轴是魔法世界，"发光烟雾"指的是**烟雾本身在发光**，
不是"烟里混着发光体"——后者是两个发射器的事（一个烟、一个余烬），与本节无关。

对光而言，一个粒子只做两件事：

| | 作用 | 混合方式 | 对场景的影响 |
|---|---|---|---|
| **散射 / 吸收** | 接收场景的光并遮蔽背景 | alpha（遮挡） | 减少后面的辐射 |
| **自发光** | 自己输出光 | 加色 | 增加 GI 的辐射 |

**结论：不需要"烟雾类 / 发光类"这种类型系统，需要两个正交的量。**
类型系统会强制二选一，反而禁止了"发光烟雾"存在。

#### 4.3.2 物理形式：三项并存的标准模型

沿视线穿过参与介质，辐射传输方程解出来是三项：

```
L_out = T·L_bg + 散射项 + 自发光项
```

均匀介质、厚度 d 的薄板近似下并成：

```
α = 1 − T = 1 − exp(−σt·d)          // 消光（覆盖率）
L_out = α · ( ρ·L_in + L_e )         // ρ = 散射反照率，L_e = 自发光辐亮度
```

| 项 | 含义 |
|---|---|
| `T·L_bg` | **吸收**：背景被吞掉、变暗 |
| `ρ·L_in` | **散射**：体积感的来源 |
| `L_e` | **自发光**：介质自己产生的光 |

**散射与自发光是同一个括号里的加法项 —— 天然并存、天然可叠加。**
这就是"发光烟雾 = 散射 + 自发光"，不是近似，是标准模型。

#### 4.3.3 自发光项也乘 α（不是妥协）

介质发出的光在到达眼睛之前，也被介质自己的消光衰减（沿路径 `exp(−σt·s)` 积分），
所以自发光项与散射项**共享同一个 α**。以辐亮度为参数时：

```
src.rgb = α · ( ρ·L_in + L_e )
src.a   = α
result  = src.rgb + dst·(1 − α)
```

**这正是 premultiplied alpha 的结构本身。** 也就是说：

> 发光烟雾在 **premultiplied 单次 draw** 里就能正确表达，
> 不需要"既遮挡又发光就得画两趟"。

（附带好处：α=0 处自发光也是 0，辉光严格跟随精灵自己的形状，不会出现方形边。）

#### 4.3.4 不要为了发光而放弃吸收 / 散射

| 放弃 | 后果 |
|---|---|
| 放弃**吸收**（不乘 α、不遮挡） | 发光雾挡不住后面的地形 → 变成贴片，没有体积 |
| 放弃**散射**（不算 `L_in`） | 体积感消失，白天和夜里一个样 |

魔法语境下发光雾的价值恰恰在于**它既吞掉后面的东西，又自己发亮**：
黑暗中被自身照亮，同时把地形遮成一片 murky 的光。这是"雾"，不是"光斑"。

#### 4.3.5 混合模式的选择

| 粒子 | 混合模式 | 理由 |
|---|---|---|
| 纯烟 | Alpha / Premultiplied | 要遮挡 |
| **发光烟雾** | **Premultiplied** | 既遮挡（α）又加自发光（`L_e·α`） |
| 纯发光（火花、魔法光点） | Additive | 不需要遮挡，加色最直接 |

**发光烟雾用 Additive 是错的** —— 加色不遮挡，雾就没有体积了。

#### 4.3.6 当前模型的缺口：`Lit` 是插值，不是相加

§4.2 已实现的公式是

```
material.rgb *= lerp(float3(1,1,1), lighting, saturate(litAmount))
```

`litAmount = 1` 时自发光被**完全抹掉**。于是"要么自发光、要么被光照"，
两者不能同时——这正是"发光粒子毫无意义"的来源。

要变成相加，只需加一项：

```
L_out = albedo · ( lerp(1, L_in, lit) + emissive )
```

| lit | emissive | 结果 |
|---|---|---|
| 0 | 0 | `albedo` —— **与今天完全一致**（`emissive` 默认 0 ⇒ 零回归风险） |
| 1 | 0 | `albedo · L_in` —— 纯散射（烟） |
| 1 | 1 | `albedo · L_in + albedo` —— **散射 + 自发光（发光烟雾）** |
| 0 | 1 | `albedo · 2` —— 更亮的自发光 |

写成 §4.3.2 的形式就是：`material.rgb = ( ρ·albedo·L_in + L_e·albedo ) · α`。

#### 4.3.7 两层区分：材质层 vs 场景层

| 层 | 问题 | 对应物 |
|---|---|---|
| **材质层** | 粒子**看起来**多亮 | §4.3.6 的 `emissive` 项 |
| **场景层** | 粒子**照不照亮周围** | 路线 B：作为光源注入集群光（§4.4） |

两者很容易混：`emissive` 调大只会让粒子自己更亮，**不会**让地面变亮。
但一旦统一，方案就干净了：**同一个 `emissive` 值，既是粒子自己的发光强度，
也是它往场景里投的光强** —— 不用两个参数表达一件事。

#### 4.3.8 建模限制（如实记录）

- **一个发射器一份颜色**：自发光色与散射反照率共用同一个 albedo。
  "毒雾自带绿光"这类常见场景正好；"灰烟里带橙色"要拆两个发射器。
- **屏幕空间的 GI / AO 是背景表面的属性**，不是空间中某一点的属性。
  粒子借用它们是**近似**：粒子贴着墙时两者几乎一样，离开墙面就失真。
  更正宗的"空间中某一点的辐照度"需要体积渲染。
- **`L_e` 允许 > 1**（HDR）：夜里自发光要压过散射，白天散射要压过自发光。
  主 render target 是 HDR，自发光项 > 1 会被 Bloom 捡走 → 夜里自然晕开。
- **pre-composite 绘制的一帧延迟**：若将来做路线 A，粒子必须在 SSGI 之前画，
  而 SSGI 在延迟 pass 内、粒子模拟也在延迟 pass 内（`Deferred.cpp:331` SSGI →
  `:417` 粒子）⇒ 要么把模拟提前，要么用上一帧的粒子位置。

#### 4.3.9 用户实机报告的问题："像带颜色的蒙版 / 滤镜"（2026-10-26）

用户在 `Lit = 0.5 / 1` 下观察到：粒子像一个带颜色的蒙版或滤镜，**透过它能看到被它遮挡的环境中的阴影**。

拆开看是三条成因，性质不同：

| # | 成因 | 性质 |
|---|---|---|
| 1 | **屏幕空间 AO 借错了对象**：SSGI 的 AO 描述的是**背景那一像素的不透明表面**的自遮挡，被乘到了粒子上。粒子飘在墙前就继承了墙根的遮蔽，飘在角落就变暗 —— 粒子变成了它背后那个面的"阴影贴图" | **明确的设计错误，应修** |
| 2 | **indirect 借的是背景的辐照度**：GI 缓冲存的是"到达背景表面的间接光"，被当成"到达粒子的间接光" | 近似，屏幕空间没有深度信息可分 |
| 3 | **半透明本身**：粒子在合成之后画，背景的雾和 AO 已进颜色缓冲，按 alpha 混合上去 → 背景的阴影本来就透过来 | 半透明的固有行为，不是缺陷 |

**阴影项（VSM）不是成因**：它用的是粒子**自己**在阴影图里的位置，不是背景的。

#### 4.3.10 下一步的顺序（讨论结论）

> **已被 §4.4 取代**（同一天的复核给出了更根本的修正）。
> 这里保留最初的判断，便于看出结论怎么演进的。

1. **修 §4.3.9 的第 1 条**：粒子的光照不再乘背景的屏幕空间 AO。
   保留 indirect（近似）、保留粒子自己位置的阴影。成本低，直接改善"滤镜感"。
2. **加 `Emissive` 参数**，把模型从插值改成相加（§4.3.6）→ 发光烟雾成为可能，
   且默认行为不变。
3. **路线 B：把 `Emissive` 接到集群光**，让粒子真的照亮周围（§4.4）。

第 2 步与第 3 步共用同一个参数。

#### 4.3.11 路线 B 与路线 A（粒子进入 GI 的两条路）

**已核实的机制**：SSGI 的 radiance 输入是**主 render target**
（`ScreenSpaceGI.cpp:818` → `srvs.at(0) = rts[deferred->forwardRenderTargets[0]].SRV`），
里面存的是算好的直接光 + 自发光。引擎的自发光物体（火、魔法）就是靠把自发光颜色
写进这个目标，才被 SSGI 追踪到。

| 路线 | 做法 | 代价 |
|---|---|---|
| **B：作为真实光源注入集群光** | 把发射器作为光源注入 CS 的集群光（`LightLimitFix` + `InverseSquareLighting`）。地面被照亮 → 地面直接光进主 target → **SSGI 的 radiance 自然包含这份光** → SSGI 把它弹到周围 | 要动 `LightLimitFix`（跨 feature）；表达力是点光/球光近似 |
| **A：粒子写进主 target** | 在 SSGI 的 radiance pass **之前**把粒子的自发光写进主 target → SSGI 追踪到它 | 三块硬骨头：帧序（见 §4.3.8）、双重绘制（pre-composite 的自发光会被合成阶段处理，post-composite 又画一遍）、半透明粒子直接写主 target 会把墙的直接光混进去 |

**B 优先**：它**不用改 SSGI 一行 shader** 就让粒子进入了 GI 的因果链。
A 留到真的需要"粒子自身的颜色出现在 GI 里"（体积感）时才做；
干净的 A 需要**单独一张粒子辐射缓冲** + 改 SSGI 的 radiance pass（跨 feature 改动）。

**RT 那一侧**：粒子不在 GBuffer → 既不被屏幕空间反射追踪到，也不遮挡追踪。
要让粒子参与，得在 GBuffer 里写深度+法线（同一类 pre-composite pass，
但半透明粒子写深度会破坏半透明排序，代价最高）。**建议先不做**。

### 4.4 按总原则的复核与修正（2026-10-26）

> 本节推翻并修正了 §4.3 里的若干条。**以本节为准。**
>
> ⚠️ **但 §4.8 又推翻了本节的第 3、4 条与 §4.4.4**（"球形法线 / N·L"那条路线）——
> 涉及**球形法线、N·L、逐像素法线**的部分**以 §4.8 为准**；
> 本节其余的复核结论（七条走偏、位置正确性判据、路线 B vs A）仍然有效。

#### 4.4.1 总原则

> **在粒子自己的位置正确发光，或被正确照亮。**

"和背后的墙一致"只是这个正确目标在"粒子贴着墙"时的**副产品**，
不能反过来当成目标，更不能拿它当实现手段。§4.3 的几处走偏都源于此。

推论：**每一项光照都必须在粒子的位置（或朝向）上求值。**
凡是只能从"背景那一像素"拿到的量，要么换源，要么降权，要么去掉。

#### 4.4.2 复核结果：走偏的七条

| # | 走偏的地方 | 为什么错 | 修正 |
|---|---|---|---|
| 1 | **屏幕空间 AO** | 描述的是**背景那一像素的不透明表面**的自遮挡 | 换成 Skylighting 探针在**粒子位置**算的天空可见度 |
| 2 | **屏幕空间 GI（反弹光）** | 是背景位置的反弹光 | CS 没有粒子用的位置相关反弹光场 ⇒ **只能降权或去掉**，无法修正 |
| 3 | **方向光没有 N·L** | 只取了光的颜色 | 用**球形法线**算 N·L（见 4.4.4） |
| 4 | **法线取"朝向相机"** | 只是球形法线在 billboard 下的退化近似；将来 cross-billboard / ribbon / mesh 就不对 | 改用**球形法线** |
| 5 | **路线 B 若按发射器原点注入光源** | 一大团粒子把光集中在原点是**位置错误** | **逐粒子**注入集群光，位置用粒子的世界坐标 |
| 6 | **路线 A 的"直接写主 target"形态** | 半透明粒子按 alpha 混进主 target → 那一像素**墙的直接光**被粒子颜色污染 → GI 追到不属于墙的辐射 | 必须用**独立的粒子辐射缓冲** |
| 7 | **`Lit` 的插值结构** | `lerp(1, L_in, lit)` 不是物理量 | 物理形式是 `E + ρ·albedo·L_in`；插值只是它的参数化外壳（§4.3.6 的公式已经是对的，**不用改**） |

第 1、3、4 条由同一个改动解决（**T1**）：探针可见度 + 球形法线 + N·L。

#### 4.4.3 复核通过的那些（位置正确，不用动）

| 项 | 为什么对 |
|---|---|
| 方向光阴影（VSM） | 在**粒子的位置**采样阴影图 |
| 云影 / 地形影（`GetWorldShadow`） | 同样在粒子位置 |
| 雾 | 用粒子的世界位置与相机位置 → 远处的粒子雾更浓 |
| alpha 混合的吸收 | 由覆盖率给出，与位置无关 |
| 自发光项乘 α | 路径积分的结果（§4.3.3） |
| 颜色来源（1-7-9） | 与光照无关，不受本原则约束 |

#### 4.4.4 球形法线：不用换几何就能拿到的体积感

billboard 的可见面法线若取"朝向相机"，整个精灵亮度一致（平的）；
取**球形法线**（从粒子中心指向像素）则一侧亮一侧暗 ⇒ **体积感**。

- 成本极低：PS 已经有逐像素的 `positionWS`，只差**粒子中心**（VS 多传一个常量插值）。
- 球形法线与 **L4 投射阴影需要的球体 impostor 是同一个形状概念** —— 一次想清楚，两处用。
- 平面法线 + N·L 是"平的但正确"；球形法线 + N·L 是"有体积感的近似"。
  **默认用球形法线**。

#### 4.4.5 顺带查到的新事实

| 事实 | 出处 | 含义 |
|---|---|---|
| **Skylighting 的 3D SH 探针阵列**（256×256×128，覆盖 10000×10000×5000 单位） | `features/Skylighting/Shaders/Skylighting/Skylighting.hlsli` | **位置相关**的间接光 / 天空可见度，可按粒子世界坐标采样 |
| `Skylighting::Sample(positionMS, normalWS)` / `GetSkylightingDiffuse(sh, positionMS, normal, vertexAO)` | 同上 `:91` / `:162` | 引擎表面用的就是这两个（`Lighting.hlsl:2598`、`DeferredCompositeCS.hlsl:139`） |
| C++ 侧可取：`globals::features::skylighting.texProbeArray` | `src/Features/Skylighting.h:86` | 我们可以自己绑 |
| **探针的阴影可见度每帧都算了，但没有任何消费者** | `UpdateProbesCS.hlsl:22` 写 `outShadowVisibility`；`Skylighting.h:89` 有 `texShadowVisibility`；但 `SKYLIGHTING_SHADOW_VIS` 在现有 shader 里**无人使用** | 我们可以是第一个消费者 ⇒ 给粒子一个**位置相关的环境光阴影** |
| **室内探针直接返回 1.0** | `Skylighting.hlsli:164`（`if (InInterior) return 1.0;`） | 探针只在**室外**给出位置相关的遮蔽；室内没有 |
| 探针分辨率 ≈ **39 单位一格** | `ARRAY_SIZE / ARRAY_DIM` | 位置相关，但很粗 |

> ⚠️ **更正本项目此前的说法**：先前说过"探针里烘焙了阴影可见度"。
> 准确说法是：**数据每帧都算了，但还没有消费者**（见上表第 4 行）。

#### 4.4.6 修正后的统一模型

```
// 在粒子自己的位置 P、法线 N 上求值
L_in(P,N) = ambient(N) × probeVisibility(P,N)          // 位置相关遮蔽（探针）
           + dirLight × NdotL(N) × shadow(P)             // N·L 来自球形法线
           + bounce(screenSpace) × 降权                 // 唯一无法位置正确的项

straight     = albedo × [ (1−lit) + emissive + lit × L_in ]
material.rgb = straight × α                             // α 不动，预乘不变量保持
```

各量的位置正确性：

| 量 | 位置来源 |
|---|---|
| `probeVisibility` | ✓ 粒子位置（探针） |
| `NdotL` | ✓ 粒子朝向（球形法线） |
| `shadow` | ✓ 粒子位置（VSM） |
| `bounce` | ✗ 背景位置（降权） |
| 自发光照亮场景时 | ✓ 粒子位置（**逐粒子**注入集群光） |

#### 4.4.7 修正后的实施顺序

| | 内容 | 解决 |
|---|---|---|
| **T1** | 探针可见度替换屏幕空间 AO；球形法线 + N·L | 复核 ①②③④ |
| **T2** | 运动矢量（**用世界速度算，不用帧间索引差** —— 排序会跳，索引差会炸） | 管线一致 |
| **F2** | `Emissive` 参数（公式已对，§4.3.6） | 发光侧 |
| **F3** | **逐粒子**注入集群光（不是按发射器原点） | 发光照亮场景 |
| **T3a / L4** | 球体 impostor（与球形法线共用形状概念） | 体积感 / 投射阴影 |

T1 会动 `ParticleLighting.hlsli`（探针采样、球形法线、N·L、换掉 AO 项）、
`RenderVS.hlsl`（多传一个粒子中心）与 C++ 绑定（`texProbeArray` + `texShadowVisibility`），
**不新增配置面、不改混合模型**。

> **"球形法线 + N·L"原本被我放在 T3(a)（换几何）里**，
> 现在看它是 **T1 的一部分** —— 不用换几何就能拿到体积感的核心。

### 4.5 「自己求反弹光场」可行吗（2026-10-26 用户提问，落档）

用户的问题分两句：
**"我们能自己求吗"** 与 **"把粒子的位置放进 CS 求反弹光场的过程里，让 CS 求出来我们再拿"**。
结论先写：**能，但只能是"以粒子为中心的屏幕空间近似"**，不是真正的三维半球积分。

#### 4.5.1 先分清两个不同的诉求

| 诉求 | 是否受"CS 没有位置相关反弹光场"限制 | 路线 |
|---|---|---|
| **粒子接收反弹光**（粒子被墙、地面的间接光照亮） | **受**。CS 现成的两个来源都拿不到"粒子位置上的高频反弹光" | 本节讨论的方案 A / B |
| **场景接收粒子的反弹光**（粒子照亮周围） | **不受**。这条链不需要"现成的反弹光场"，只要粒子作为光源进入光照计算 | 路线 B（§4.3.11 / F3） |

即：**"没有位置相关反弹光场"限制的是粒子的接收侧，不限制场景的接收侧。**

#### 4.5.2 CS 现成的两个间接光来源，都不是"局部高频反弹光场"

| 来源 | 性质 | 位置相关性 | 能否用于粒子接收 |
|---|---|---|---|
| **SSGI**（`ScreenSpaceGI`） | **屏幕空间**锥形 gather：逐像素算，中心是那个像素的表面 | 绑定在**像素**上 | 目前是"借背景那一像素的 GI"（§4.4.2 第 2 条），**对象错了** |
| **Skylighting**（`Skylighting`） | 3D SH 探针网格（256×256×128，覆盖 10000×10000×5000 ≈ 39 单位/格） | 位置相关，但**低频**（网格级） | 可用作**遮蔽**（T1 的 `probeVisibility`），不能当高频反弹光 |

**"自己求一个真的位置相关反弹光场"意味着什么**：三维探针网格 + 射线追踪 + 逐帧更新，
等于把 Skylighting + 光线追踪重做一遍。**本项目现阶段不现实**（方案 D，见 §4.5.5）。

#### 4.5.3 但用户的直觉是对的：SSGI 的 gather 中心**可以**换成粒子

**已核实**（`features/Screen Space GI/Shaders/ScreenSpaceGI/gi.cs.hlsl`）：

- gather 是**屏幕空间锥形**：`NumSlices` 个 slice × `NumSteps` 步 × 2 侧（`:136` / `:173` / `:175`），
  采样 `srcWorkingDepth`（深度金字塔，t0）与 `srcRadiance`（辐射 mip 链，t2）。
- 中心由**三元组**决定：
  1. **屏幕像素坐标** `dtid`（`:332`）→ 决定锥形偏移落在屏幕的哪些像素（`:181` `sampleOffset`）；
  2. **视空间深度** `viewspaceZ`（`:336`）→ 决定遮挡比较的基准；
  3. **视空间法线** `viewspaceNormal`（`:338-339`）→ 决定锥的定向与偏移量。
- 粒子**恰好也能提供这三样**：屏幕坐标 = 投影得到；深度 = 粒子自己的视空间 z；
  法线 = **球形法线**（§4.4.4）——而且球形法线正是"球状粒子的法线分布"，本来就不该用背景面的法线。

⇒ **"把粒子的位置放进 CS 求反弹光的过程里"在技术上成立**，而且是当前信息量最高的一条路。

#### 4.5.4 四个方案

| 方案 | 做法 | 优点 | 代价 / 风险 | 结论 |
|---|---|---|---|---|
| **A**（推荐） | 在 **GPUParticles feature 自建 compute pass**，逐粒子做一次 gather，中心 = 粒子；直接绑定 SSGI 的 public 资源 `texWorkingDepth`（`ScreenSpaceGI.h:148`）与 `texRadiance`（`:151`，**public 成员**，不必改 SSGI 一行） | **SSGI 一行不动**；粒子位置/深度/法线全部自洽；成本极低 | ① 复制 gather 逻辑（两份实现要同步维护）；② 需要一个**逐粒子输出**（新 UAV 或扩粒子结构）→ 与本轮"不新增 UAV"的约束**冲突**，属范围决策；③ 依赖 SSGI 启用；④ 仍是屏幕空间近似 | **推荐**，排在 T1 之后 |
| **B** | 改 SSGI 的 `gi.cs`，把粒子当作**额外探针点**塞进 SSGI 的 dispatch | 复用现有 gather，零复制 | **跨 feature 改动**（SSGI 要认识粒子缓冲）；**帧序问题**：SSGI 在 `Deferred.cpp:331`，粒子模拟在 `:417` → 要么把模拟提前，要么用上一帧的粒子（快速运动时可见滞后） | 次选 |
| **C** | 用 Skylighting 的 SH 当作"位置相关间接光" | 零成本（探针已在） | SH 是**低频**的（39 单位/格），且 `GetSkylightingDiffuse` **室内直接返回 1.0**（`Skylighting.hlsli:164`）→ 恰恰在室内最需要间接光的地方没有数据 | **只做遮蔽**（T1 用），不做反弹光 |
| **D** | 自建三维局部辐射探针网格（真正的高频反弹光场） | 唯一"真"的解 | 等于重做 Skylighting + 光线追踪 + 每帧更新 | **不现实**，放弃 |

**方案 A 的时序**（已核实）：SSGI 的 `DrawSSGI()`（`ScreenSpaceGI.cpp:721`）在**一次调用内**完成
`PrefilterDepths`（`:808`，产出 `texWorkingDepth`）与 `Radiance Disocc`（`:815`，产出 `texRadiance`），
在 `Deferred.cpp:331` 被调用；粒子模拟在 `Deferred.cpp:417`（`OnDeferredPassEnded`）。
⇒ **同一帧内，粒子模拟时 SSGI 的两张贴图已是本帧的**，无帧序问题。

**方案 A 的成本**：SSGI 是**逐像素**（1080p ≈ 200 万次 gather）；
方案 A 是**逐粒子**（设计上限 1M，实际常用几千）⇒ 约为 SSGI 的**千分之几**。可接受。

#### 4.5.5 诚实边界：方案 A 得到的仍然不是"真反弹光"

即便中心换成粒子，**采样仍在屏幕空间**：

- 采样点来自屏幕上的像素，辐射来自**屏幕空间 mip 链**——它是"屏幕显示了什么"的代理，不是"那个方向上真实有什么"。
- 粒子飘在一面墙前 → 屏幕后面就是那面墙 → 采样到的辐射主要来自那面墙。
  这**恰好是墙的反弹光**，但锥形覆盖的是**屏幕上的角范围**，不是真实的半球分布 → 强度与方向分布都不严格。
- 与现状（借用背景像素的 GI）相比，改进是**实的**：
  遮挡比较用**粒子的深度**、锥的定向用**粒子的法线** → 至少"位置正确"了，不再是"背景那一像素的答案"。

⇒ 准确的说法是：**"以粒子为中心的屏幕空间辐射估计"**，而不是"半球积分"。
写进文档与 UI 时必须用这个措辞，不能宣传成"真实的反弹光"。

#### 4.5.6 对实施顺序的影响

- **T1 不含反弹光**：先把"位置正确的部分"（探针可见度、球形法线、N·L、阴影）做对；
  SSGI 的 GI 项暂时继续**降权**（§4.4.6 的 `bounce` 项仍标 ✗ 背景位置）。
- 反弹光（方案 A）依赖 T1 的**球形法线**与**粒子中心插值**，因此排在 T1 之后，
  记为 **T5**（§11）。
- 方案 A 的**逐粒子输出**是一个明确的范围决策点：
  新建独立 UAV 缓冲（1M × 16 B ≈ 16 MB VRAM）/ 扩粒子结构（+16 B/粒子，破坏 64 B 的紧致布局）/ 复用现有缓冲加 UAV 标志。
  **这一项需要单独决定，不夹带在 T1 里做。**

### 4.6 T1 的施工与实现记录（2026-10-26）

> ⚠️ 本节记录的是 **1-9-0 的实际实现**。其中"球形法线 + N·L"这条模型已被
> **§4.8 推翻**（实机证明它把相机姿态带进了光照）——
> **公式与模型以 §4.8.6 为准**；本节保留是因为"施工中被证据推翻的设想"本身是记录的一部分。

> 这一节是**施工前**把"怎么做"钉死的记录，写的是已核实的事实，不是猜测。

#### 4.6.1 落地后的公式

```
n        = normalize(pixelWorldPos - particleCenterWorldPos)   // 球形法线
probeVis = Skylighting::EvaluateDiffuse(Skylighting::Sample(particleCenterWorldPos, n), n)
NdotL    = saturate(dot(n, SharedData::DirLightDirection.xyz))
shadow   = lerp(1, vsmShadow, shadowStrength)                 // 现有逻辑不动

L_in = ambient(n) * probeVis
     + directionalLightColor * NdotL * shadow
     + ssgiIndirect * 0.5                                     // 降权

material.rgb *= lerp(1, L_in, litAmount)                      // 结构不动（F2 才改成相加）
material.a    不变                                             // 预乘不变量
```

#### 4.6.2 球形法线

- `RenderVS.hlsl` 的 `VSOutput` 新增 `float3 particleCenterWS`（TEXCOORD6）：**粒子自身的绝对世界坐标**，
  不是加了 billboard 角点偏移后的 `positionWS`。同一个 quad 的四个顶点带同一个值 ⇒ 插值结果恒定。
- 退化（像素正好落在粒子中心）时回退到现有的 `GPUParticles_CameraFacingNormal`。
- **不朝相机翻转**：径向法线就是球体 impostor 的法线；翻转会在精灵上制造一条硬缝。

#### 4.6.3 N·L 的方向约定（已核实）

`SharedData::DirLightDirection`（b5 cbuffer 里的 `float4`）**就是指向光源的方向**：
`src/State.cpp:1033` 写的是 `-direction` 再归一化，引擎自己的 `Lighting.hlsl:2186`
用 `dot(worldNormal, DirLightDirection)` 当 N·L。所以 `NdotL = saturate(dot(n, DirLightDirection.xyz))`。

#### 4.6.4 探针可见度：槽位、define、降级路径

| 项 | 事实 |
|---|---|
| 资源 | `globals::features::skylighting.texProbeArray`（`src/Features/Skylighting.h:86`），3D 贴图，`R16G16B16A16_FLOAT`（`Skylighting.cpp:92`） |
| **像素槽位** | **t50**（`Skylighting.hlsli` 的 `#elif defined(PSHADER)` 分支）。注意延迟合成走的是 **CS** 路径，用 `SKYLIGHTING_PROBE_REGISTER` 映射到 t8 —— **两个槽位不一样，别混** |
| 编译期 define | `SKYLIGHTING`，与现有 `SSGI` / `VOLUMETRIC_SHADOWS` 并列（`GPUParticles.cpp` 的 `lightingDefines`） |
| include | `#include "Skylighting/Skylighting.hlsli"`（目录名无空格），参考 `DeferredCompositeCS.hlsl:38` |
| 采样点 | **粒子中心**，不是背景像素 |
| 室内 | `SharedData::InInterior` ⇒ `Sample` 返回兜底 SH ⇒ 可见度饱和到 1 ⇒ 室内没有位置相关遮蔽（`Skylighting.hlsli:164`，既定行为，不特判） |
| 没定义时 | `probeVis = 1` |

#### 4.6.5 被删掉的两项

| 删掉的 | 为什么 |
|---|---|
| 屏幕空间 AO（SSGI 的 t10） | 描述的是背景那一像素的自遮挡 |
| 顶点 AO（引擎 G-buffer `Masks2`，t9）及其除法 | 同样是背景那一像素的量；那段除法是"屏幕空间可见度 ÷ 顶点可见度"，整段随 AO 一起消失 |

**SSGI 的间接光（t11/t12）保留但降权**：`GPUParticles_SsgiIndirectWeight = 0.5`。
它是**唯一一项位置仍然借自背景**的光照量（§4.4.6 的 `bounce`），
降权是"承认它不精确"而不是"假装它精确"。

#### 4.6.6 一个必须核实的坑：b6（FeatureData）

`SharedData::skylightingSettings`（`PosOffset` / `ArrayOrigin` / `MinDiffuseVisibility`）在 **b6**，
而 b6 是在 `src/Deferred.cpp:736-737` 用 `PSSetConstantBuffers(4, 3, ...)` 绑的（b4=permutation、b5=sharedData、b6=featureData）。
**粒子 pass 跑在后处理阶段**（`Main_PostProcessing` 钩子），不在延迟 pass 里。

⇒ b6 在粒子 pass 里是否仍是 CS 的 featureDataCB，**必须核实**；
不确定就显式绑 `globals::state->featureDataCB->CB()` 到 PS b6，并在离开时还原。
**绝不能让粒子 pass 之后 b6 变成别的 buffer**（那是引擎自己的东西）。

#### 4.6.7 故意不做的：探针阴影可见度（t53）

`Skylighting::texShadowVisibility` 每帧都算，但**全项目没有任何消费者** ⇒ 正确性未经验证。
把它乘进环境光，一旦数据有问题就会重演"滤镜感"。**单列为后续步骤**，不在 T1 里夹带。

#### 4.6.8 离线回归怎么覆盖探针可见度

`Skylighting::Sample` 有两条确定性的路径可用，不需要真的分配 256×256×128 的探针阵列（几百 MB）：

| 粒子位置 | `Sample` 的结果 | 可见度 |
|---|---|---|
| **阵列世界范围之外**（如 x = 100000） | 兜底 SH | 1（ambient 不被缩放） |
| **范围之内**，探针数据全 0 | 零 SH | 0（`MinDiffuseVisibility` 默认 0）⇒ ambient 被压成 0 |

探针用"范围外 / 范围内"两例即可确定性地覆盖两条路径；
**但必须在探针注释里写明哪些是物理覆盖、哪些只是结构覆盖**，不许悄悄跳过。

#### 4.6.9 施工中修正的三处（与施工前的设想不同）

**这一节记的是"施工前想错了什么"** —— 三处都在实现时被证据推翻，改法记在这里。

| # | 施工前的设想 | 实际情况 | 改法 |
|---|---|---|---|
| 1 | "PS 已经有逐像素的 `positionWS`"（§4.4.4 的原话） | **错**：`positionWS` 一直是**粒子中心**（整个 quad 一个值）。球形法线若用它，**每个像素的法线都一样**，球形法线等于没做 | VS 改为输出**逐像素**的世界位置：quad 的角点偏移在 view space，VS 用 `GPUParticles_CameraViewInverse` 把它转回 world space（与延迟合成把视空间法线转世界法线同一个矩阵）。quad 在世界空间是平面 ⇒ 透视校正插值给出精确的逐像素世界位置 |
| 2 | 探针采样点用**粒子的绝对世界坐标** | **错**：探针网格的坐标空间是 `worldPos - cellOrigin`，而 `PosOffset = cellOrigin - eyePos`（`Skylighting.cpp:213`）—— 引擎自己的表面与延迟合成传的都是**相机相对**位置（`Lighting.hlsl:2033`、`DeferredCompositeCS.hlsl:138`）。传绝对坐标会差出整个相机偏移量（上千单位 ⇒ 差几十个格子） | 传 `particleCenter - cameraPos` |
| 3 | b6（FeatureData）在后处理阶段的粒子 pass 里可能不是 CS 的 `featureDataCB`，需要显式绑定 | **不需要**：b5/b6 由 `Deferred.cpp:736-737` 的**同一次** `PSSetConstantBuffers(4, 3, …)` 绑定；而粒子 pass **本来就在读 b6**（`SharedData::exponentialHeightFogSettings` 在 b6，雾的 `.w` bug 在实机里出现过 ⇒ 那条路确实跑到了） | 不加绑定（避免多余的状态改动与还原路径）。只有 **t50** 需要自己的 `ScopedPixelResourceSlot`（共享备份只覆盖 t0–t15） |

**另外两个实现选择**（不是修正，是选择）：

- **探针在粒子中心采样，不逐像素**（格子约 39 单位，一个精灵内两个像素的差别远低于网格自身的分辨率）。
- **阴影仍然取在粒子中心**：体积的阴影是它中心的阴影 ⇒ 采样位置与 1-8-0 **逐字相同**。
- **副作用**：雾用的是 `positionWS`，它现在是逐像素的 ⇒ **雾也变成逐像素**（大精灵近相机时会看到雾的梯度）。这是更正确的行为，但属于 T1 的附带变化，实机要看一眼（§10 第 5 条）。

#### 4.6.10 离线回归的覆盖（已实现）

`tools/gpuparticles-regression/lighting_probe.{hlsl,cpp}` + `run_lighting_probe.ps1` 已重写：

- **19 个用例 × 3 个变体**（`ssgi` / `nossgi` / `skylighting`），三者互相比对。
- 探针网格用一张 **4×4×4 的替身**（一个常量 SH + 平移过的 `ArrayOrigin`），
  因此**物理覆盖**的是"网格真的被读了、SH 真的被余弦瓣卷积了"，
  **没有物理覆盖**的是网格自身的几何（39 单位的格子、阵列范围、位置落在哪一格、室内兜底）。
- 6 个故障注入点全部被捕获（"背景遮蔽不再到达粒子""alpha 不变式""降级路径""阴影强度""合成的环境光修正""天空可见度没有乘到环境光上"），
  注入后生产文件按 **SHA256 逐字节还原**。

### 4.8 实机问题：相机姿态改变了粒子的明暗（2026-10-26）

> **这一节推翻了 §4.4.4 的"球形法线"结论。以本节为准。**

#### 4.8.1 现象

用户在**同一个位置**只改变相机的俯仰（抬头 / 平视 / 低头），粒子整体明暗剧烈变化：

| 视角 | 现象 |
|---|---|
| 抬头（对着天空） | 粒子**过曝**，颜色被推成纯色（绿/黄/橙的饱和原色） |
| 平视（对着地平线） | 上半亮（黄绿）、下半黑 —— **每个精灵内部有垂直梯度** |
| 低头（对着地面） | 整体被压暗，颜色几乎消失 |

场景、太阳、粒子的位置都没变，变的只有**相机的姿态**。

#### 4.8.2 机制：四项里哪几项跟着相机走

`L_in = ambient(n)·probeVis + dirLight·NdotL(n)·shadow + ssgiIndirect·0.5`，
其中 `n` 是**逐像素的球形法线** = `normalize(pixelWS − 粒子中心)`。

| 项 | 位置 | 为什么随视角变 |
|---|---|---|
| **环境光 SH** | `ParticleLighting.hlsli:209` | `GetAmbient(n)` = 天空 SH 在方向 n 上的取值，其 l=1 项就是**天/地梯度**（朝上=天空亮度、朝下≈0）。球形法线的锥**以视角为轴** ⇒ 抬头整片朝天（全亮→过曝）、低头整片朝地（≈0→发黑） |
| **方向光 N·L** | `:219` | 逐像素 N·L 不改变平均亮度（亮面绕着精灵转），但"朝太阳看 vs 背太阳看"整体变亮/变暗 |
| **探针可见度** | `:248` | 同一个球形法线去卷积天空可见度 SH ⇒ 朝下的法线看见的天空更少 |
| **借来的 SSGI 间接光** | `:271` | 取的是**背景那一像素**的间接光：背景是天空 → 天空的 HDR 辐亮度 → **过曝饱和**；背景是地面 → 很暗。0.5 的降权挡不住 |

#### 4.8.3 结论一：矩阵没有用错

`GPUParticles_CameraViewInverse` 取自引擎帧缓冲的 `CameraViewInverse`（`GPUParticles.cpp:2496`），与投影用的 `CameraView` 同源；
`mul(..., float4(viewOffset, 0, 0))` 得到的就是角点偏移的**世界方向** ⇒ 逐像素世界位置是对的。
**这是模型的问题，不是矩阵的问题** —— 这一点必须先排除，否则会去改本来正确的东西。

#### 4.8.4 结论二：模型把粒子当成了"不透明朗伯球"

球形法线 + N·L 是**实心球**的着色：球有亮面暗面，绕着看亮面在动。
这对火星、石块一类**实心**粒子成立，对烟、雾一类**参与介质**不成立：

- 介质的亮度是"整个球面上入射光的积分" ⇒ **与视角无关**；
- 它的体积感来自**路径长度**（中间厚→中间亮）与**相函数**（朝太阳看更亮），**不是**"球面的明暗面"；
- 而烟的体积感其实已经由 **alpha 贴图**提供了。

⇒ §4.4.4 那句"取球形法线则一侧亮一侧暗 ⇒ 体积感"是**错的**：
它得到的是"不透明球的明暗面"，被当成了"体积感"。

> **补充**：（A）这一项在 1-8-0 就存在 —— 那时法线取"朝相机"，环境光同样跟着视角走，只是没有逐像素梯度。
> 1-9-0 换成球形法线后，依赖被放大并结构化了。

#### 4.8.5 结论三：真正违反总原则的是"借来的那一项"

总原则是"**在粒子自己的位置**正确发光或被照亮"。
**相机的姿态不是粒子的属性** ⇒ 亮度不该随相机变。

- 环境光 / 探针可见度 / 方向光：都能改成**与视角无关**的取法（固定的世界上方向、不做 N·L）。
- 借来的屏幕空间间接光：**位置借自背景像素**，只能"换源"（T5 的粒子中心 gather）或"去掉"。
  降权 0.5 挡不住它（天空的 HDR 辐亮度量级太大）。

#### 4.8.6 新的模型（1-10-0）：与引擎自己的粒子对齐 + 自发光

**"不要去想任何模拟光照"的落地依据在本仓库里已有现成范本** —— 引擎自己的粒子 shader
（`package/Shaders/Particle.hlsl:341-350`）：

```hlsl
float3 dirLightColor = SharedData::DirLightColor.xyz * ShadowSampling::GetLightingShadow(positionWS.xyz, unusedDetailedShadow);
float3 ambientColor  = max(0, SharedData::GetAmbient(float3(0, 0, 1)));   // 固定的世界 up
propertyColor += dirLightColor;
propertyColor += ambientColor;
```

新模型：

```
up          = float3(0, 0, 1)                                  // 固定的世界 up：与相机无关
ambient     = Color::Ambient(max(0, SharedData::GetAmbient(up)))
probeVis    = Skylighting::EvaluateDiffuse(Skylighting::Sample(particleCenter − cameraPos, up), up)
directional = ShadowSampling::GetDirectionalLighting() * shadow(particleCenter)      // 没有 N·L
L_in        = ambient * probeVis + directional                  // 借来的那一项权重 = 0
material.rgb = material.rgb * ( lerp(1, L_in, litAmount) + emissive )
material.a   不变
```

- **模型里不再有任何视角相关的量**：没有逐像素法线、没有 N·L、没有朝相机的法线。
- 阴影与探针可见度仍在**粒子的位置**采样 ⇒ 位置相关、相机无关。
- **自发光项**（F2）：`[Appearance] Emissive`（0~4，默认 0；1 = 与自身颜色同亮，>1 = HDR 发光），
  走 `lightParams.z`（本来就预留的槽位，`EmitterRenderData` 的大小不变）。
  它与 `Lit` 正交：`Lit` 说"接收多少场景的光"，`Emissive` 说"自己发出多少光"。
  在**预乘空间**里实现（`material.rgb × emissive` ⇒ 自发光也乘 α，§4.3.3），**不做反预乘**。
- 借来的屏幕空间间接光：**权重归零**（`GPUParticles_SsgiIndirectWeight = 0.0f`），
  取贴图的分支用常量守卫（编译期去掉，运行时不付代价）；等 **T5** 用粒子中心的 gather 换源后再接回来。

#### 4.8.7 这一轮**没有**做的

- 没有做体积渲染（路径长度 / 相函数）—— 那是"真体积渲染"，排在很后面。
- 没有做 T5（粒子中心的屏幕空间 gather）—— 已排期，等逐粒子输出的存储方式定下来。
- 没有动混合模型、排序、发射/模拟。

#### 4.8.8 对前文的更正

| 位置 | 原结论 | 现在的结论 |
|---|---|---|
| §4.4.2 第 3、4 条 | "用球形法线算 N·L""改用球形法线" | **推翻**（§4.8.4）：那是实心球的模型，会把视角带进光照 |
| §4.4.4 | "球形法线 ⇒ 体积感" | **推翻**：得到的是不透明球的明暗面；介质的体积感来自路径长度与相函数 |
| §4.4.6 的 `L_in` | 含 `dirLight × NdotL(N)` | **去掉 N·L**（§4.8.6） |
| §4.6 的公式 | 含 `NdotL` | 同上；另加 `+ emissive` |
| §4.5.1 | "场景接收粒子的反弹光不受限制" | 不变，仍成立（路线 B） |

#### 4.8.9 1-10-0 的实现（已落地）

**代码**：

| 位置 | 改动 |
|---|---|
| `ParticleLighting.hlsli` | 删掉 `GPUParticles_SphericalNormal` 与 `GPUParticles_CameraFacingNormal`、删掉 `terms.ndotl`；新增 `GPUParticles_UpNormal = float3(0,0,1)`（固定的世界 up）；环境光与探针可见度都用它；`GPUParticles_SsgiIndirectWeight = 0.0f` + 常量守卫把取贴图那段整段编译掉；`ApplyLighting` 增加 `a_emissive` 参数 |
| `RenderPS.hlsl` | 光照调用传**粒子中心**（不再传逐像素世界位置）；`Lit=0 且 Emissive=0` 才整段跳过 |
| `RenderVS.hlsl` | **零代码改动**（只改了描述已删除的球形法线的旧注释）；`particleCenterWS` 仍给阴影与探针用，`positionWS`（逐像素）仍给雾用 |
| `GPUParticles.hlsli` / `GPUParticles.h` | `lightParams` 的 z 槽从"预留"变成**自发光量**；结构与大小（208 B）不变，两侧 `static_assert` 仍成立 |
| `GPUParticles.cpp` | 解析 `[Appearance] Emissive`（clamp 0..4）；上传 `lightParams = float4(litAmount, shadowStrength, emissive, 0)`；面板文案去掉已归零的 SSGI、改报**天空可见度**（Skylighting），并补上 `Emissive` 的说明 |
| `default.ini` | `[Appearance] Emissive = 0.0`（默认关闭） |

**`lightParams` 四槽**：x = `litAmount`（接收多少场景的光）、y = `shadowStrength`（每帧 CPU 决定）、z = `emissive`（自己发多少光，0~4）、w = 预留。

**自发光在预乘空间里**：`material.rgb × (lerp(1, L_in, lit) + emissive)`
⇒ 自发光贡献 = 直线色×α×emissive ⇒ **自发光也乘 α**（§4.3.3），**全程没有反预乘除法**。

**回归探针新增的三条断言**（直接对着用户报的那个问题）：

1. `the camera does not change the terms` —— 同一粒子中心、第二台相机**故意偏离 up 轴** ⇒
   ambient / directional / shadow **逐位相同**。
2. `the screen pixel does not change the terms` —— 换一个屏幕像素 ⇒ 五项**逐位相同**。
3. `the background does not reach the particle` —— 绑**两组完全不同的 SSGI 贴图** ⇒ 整个输出 **memcmp 相同**；
   且 **SSGI 变体与 non-SSGI 变体的输出 digest 逐字节相同**（SHA256 `008D3691…DDB37`）。

再加上"C++ oracle 里没有任何法线/视向量"这一**独立实现**（27 例 × 3 变体三方一致），
⇒ "模型里没有视角相关的量"是**被证明的**，不是被假设的。

### 4.9 1-11-0：把粒子的光度拉回"和背后表面同一套"（已落地）

#### 4.9.1 实机症状再判读

1-10-0 交付后用户复拍，三张截图：

| 截图 | 现象 |
|---|---|
| 远距离 | **整墙**过曝 |
| 靠近 | 近处的粒子正常，远处的仍过曝 |
| 地下（暗处） | 只有**靠近摄像机**的一部分发黑成剪影 |

配合更早的 23:36 三张（抬头 / 平视 / 低头），分界线是**相机眼高平面**：
过曝的是"从下面看的那一面"，过曝像素数随仰角单调上升（528 → 244,564 → 609,918）。

**判读**：这不是视角依赖（1-10-0 已经把 N·L 与球形法线去掉了），
而是**绝对量级错了**——粒子比它背后的表面亮一大截，所以凡是被太阳照到的面都糊成一片；
而暗处（背光面）因为同一个 π 落差的另一侧，粒子比该暗的面还暗，于是读作剪影。

#### 4.9.2 根因一：方向光项少了一个归一化（P0）

**粒子拿到的量与表面拿到的量是同一个**，两边公式一致：

| | 公式 | 出处 |
|---|---|---|
| 粒子 | `Color::DirectionalLight(SharedData::DirLightColor.xyz / llDirLightMult, isDirLightLinear) * llDirLightMult` | `Common/ShadowSampling.hlsli:157-158` |
| 表面 | `Color::DirectionalLight(DirLightColor.xyz / llDirLightMult, isDirLightLinear) * llDirLightMult` | `Lighting.hlsl:2169-2170` |

（`SharedData::DirLightColor` 与表面的 `DirLightColor` 同源，见 `State.cpp:1026`。）

**差别只在一处**：表面的漫反射还乘了一个归一化因子，粒子没有。

```
表面： lightingOutput.diffuse = saturate(NdotL) * diffuseLightColor * Color::VanillaNormalization();
                                      Common/LightingEval.hlsli:136
因子： VanillaNormalization() = ENABLE_LL ? 1.0 / Math::PI : 1.0f
                                      Common/Color.hlsli:341-344
```

`ENABLE_LL` 是**运行期**开关，不是编译期 define：

```
#define ENABLE_LL SharedData::linearLightingSettings.enableLinearLighting
Common/Color.hlsli:7
```

⇒ **线性照明开**时：`Color::DirectionalLight` 给辐照度乘了 π（`Common/Color.hlsli:221-225`），
那个 π 本来要由朗伯 BRDF 的 1/π 抵消，表面抵消了，粒子没抵消 ⇒ **粒子比背后表面强 π 倍**。
这正是"受光处过曝（因子 ≈2.8）vs 阴影区发黑（因子 ≈0.3）"这个约 9 倍落差。

**⇒ 修法是补上同一个归一化因子，而不是写死 `1/π`**。
写死 `1/π` 在线性照明**关**时是反的：那时 `Color::DirectionalLight` 本来就不乘 π，
`VanillaNormalization()` 也是 1，再除一次会让粒子比表面**暗 π 倍**——把过曝换成发黑。

| `enableLinearLighting` | `isDirLightLinear` | 辐照度含 π | `VanillaNormalization()` | 表面 | 粒子（补因子后） |
|---|---|---|---|---|---|
| 开 | 否 | 是 | 1/π | `NdotL·irradiance` | `irradiance/π` ✓ |
| 开 | 是 | 否 | 1/π | `NdotL·irradiance/π` | `irradiance/π` ✓ |
| 关 | — | 否 | 1 | `NdotL·irradiance` | `irradiance` ✓ |

（只剩**已知的 N·L 差异**：billboard 没有法线 ⇒ 粒子比同位置表面亮 1/NdotL。引擎自己的粒子同样如此，1-9-0 起接受。）

**目标仍是对齐延迟合成给表面的那套**，不是对齐引擎自己的粒子
（`package/Shaders/Particle.hlsl:341` 用裸 `DirLightColor`，见 §4.1）。

#### 4.9.3 根因二：b5 / b6 从来没被绑过（P1，状态归属）

粒子 pass 只绑了 b0 / b1 / b12，可它读的**全部**光照输入都在别处：

| 槽位 | 内容 | 读它的项 |
|---|---|---|
| **b5** | `SharedData`（SH 环境光、太阳色、`DirLightColor`、雾设置、`InInterior`…） | **环境光 / 方向光 / 阴影可用性 / 探针 / 雾设置** |
| **b6** | `FeatureData`（`linearLightingSettings`、Skylighting 设置…） | **探针可见度 / 线性照明开关** |

1-10-0 之前这两个槽位是**上一个 pass 的残留**。这解释了 1-10-0 的一个现象：
`VanillaNormalization()` 要读 b6 里的 `enableLinearLighting`，而 b6 是脏的 ⇒
归一化因子本身取到的是垃圾值。**尺度错了不只是少乘一个 π，是乘了一个随机数。**

> 这一项与 §4.9.2 是**同一个病灶的两个面**：尺度对不对，取决于从一个没绑过的槽位里读到什么。

**⇒ 修法**：粒子 pass **显式**绑定 b5 / b6（写法照 `Deferred.cpp:736-737`），
并用 RAII 守卫把引擎原来的绑定还回去——粒子 pass 不许把自己的数据留在引擎的槽位里。

#### 4.9.4 根因三：雾的坐标空间错了（P1）

雾 API 的第一参数 `positionWS` 是**相机相对**的，证据来自函数内部的量纲：

| 内部量 | 代码 | 要求 |
|---|---|---|
| `viewToPosLength = length(viewToPos)` | `ExponentialHeightFog.hlsli:158` | 当**相机到点的距离**用 |
| `rayDirectionZ = viewToPos.z` | `:163` | 当**沿光线的高度变化**（Δ）用 |
| `exclusionIntersectionZ = cameraWS.z + cameraToExclusionIntersectionZ` | `:176` | `cameraWS.z` 绝对、Δ 相对 |

粒子位置是**绝对世界坐标**（§5 的铁律），⇒ 传进去的 `length` ≈ 73,000（应为 ~20），
`rayDirectionZ` 是粒子的**绝对海拔** ⇒ **雾的浓淡由相机海拔决定，而不是由距离决定**。

**⇒ 修法**：传 `input.positionWS - input.cameraWS`。

#### 4.9.5 代码改动

| 位置 | 改动 |
|---|---|
| `ParticleLighting.hlsli:129-132` | `static const float GPUParticles_DirectionalLightScale = 1.0f / Math::PI;` → **函数** `GPUParticles_DirectionalLightScale() { return Color::VanillaNormalization(); }`（运行期因子，不是编译期常量） |
| `ParticleLighting.hlsli:246` | `terms.directional = ShadowSampling::GetDirectionalLighting() * GPUParticles_DirectionalLightScale();` |
| `ParticleLighting.hlsli:240` | **环境光项一字未动**（`Color::Ambient(max(0.0f, SharedData::GetAmbient(GPUParticles_UpNormal)))`） |
| `RenderPS.hlsl:519` | 雾的第一个实参 `input.positionWS` → `input.positionWS - input.cameraWS` |
| `GPUParticles.cpp:151-188` | 新增 RAII 守卫 `ScopedPixelConstantBufferSlot`（与既有 `ScopedPixelSamplerSlot` / `ScopedPixelResourceSlot` 同构：Get → Set → Release） |
| `GPUParticles.cpp:5966-5987` | 粒子 pass 显式绑 b5（`SharedData`）/ b6（`FeatureData`），句柄取 `globals::state->sharedDataCB->CB()` / `featureDataCB->CB()`，两个守卫负责还原 |
| `GPUParticles.ini` | `[Info] Version = 1-11-0` |

**t17（深度纹理）仍然没绑**：D3D11 不允许同一张纹理同时作 DSV 与 SRV，
而粒子 pass 此刻正把主深度缓冲绑在 DSV 上（`GPUParticles.cpp:5832-5840` 记录了该降级）。
⇒ 软粒子淡出这一项仍然拿不到场景深度，**保持现状**，不在这轮解决。

#### 4.9.6 离线回归怎么覆盖这一轮

`tools/gpuparticles-regression/lighting_probe.{hlsl,cpp}` + `run_lighting_probe.ps1`：

1. **用例表 26 条**，"手写期望 / C++ oracle / shader"三方一致，一条没删。
   oracle 里的方向光期望值改成 `raw × (shader 自报的 enableLinearLighting ? 1/π : 1)`，**不写死**。
2. **新增一轮"线性照明关闭"**：把 FeatureData 块**复制**一份、**只翻 `enableLinearLighting` 一个字**
   （不能重拼块——那会清掉 skylighting 设置，把探针可见度变成 0），再跑一遍，5 条新断言：
   开关读到的确实是 0 / 环境光没被修正 / 方向光项**不被** ÷π / 且**不等于** ÷π 后的值 / 总因子逐通道相等。
   **这是唯一能防住"无条件 ÷π"这个 bug 的断言。**
3. **故障注入 7 条全部 `caught`**，第 7 条是新的：
   `Find = 'return Color::VanillaNormalization();'` / `Replace = 'return 1.0f;'`
   （语义 = "方向光不做归一化"，即线性照明开时的 π 倍过曝）。
   另已手工验证：注入 `return 1.0f / Math::PI;`（无条件 ÷π）**被 LL-关闭那轮抓住**（`PROBE_EXIT=2`）。

#### 4.9.7 这一轮**没有**做的

| # | 缺陷 | 为什么这轮不做 |
|---|---|---|
| R2 | 环境光项的 `Color::Ambient` 修正与引擎粒子不一致 | 目标是对齐**表面**，不是对齐引擎粒子；环境光项本身没有 π 的问题 |
| R4 | 阴影视深用 b12 矩阵、投影用 b1 | 级联选择问题，与本轮症状无关 |
| R5 | "无阴影信息" = 完全受光 | 语义决策，待拍板（§12） |
| R6 | 越界 UV 被夹取而非判越界 | 与本轮症状无关 |
| R7-t17 | 深度纹理未绑定 | D3D11 的 DSV/SRV 互斥，另有解法 |
| R8 | 探针网格越界有硬跳变 | 极端距离下的突变 |
| R9 | 缺 `GetSunlightFogAttenuation` | 雾中的粒子仍会比表面亮一截，值得下一轮做 |
| R10 | 没有 `InInterior` 门控 | 室内/室外跳变 |
| R11 / R12 | 缺 ENB 系数、缺集群光 / IBL | 功能缺失 |

#### 4.9.8 实机验收（由用户执行）

同一位置**抬头 / 平视 / 低头**各拍一张：

- 整体明暗一致，**没有"上亮下暗"的分界**；
- 过曝区消失（墙面细节可见，不再糊成白片）；
- 阴影区的粒子不再发黑成剪影；
- `Emissive` 生效且与 `Lit` 相加；
- alpha 不变式保持（半透明边缘不出现黑边）。

## 5. 投射阴影（L4，未实现）

> **2026-11-03 更新：以下为历史草案，不再作为施工合同。** L4 以半透明遮光和场景融合为目标；普通深度图/VSM 不能直接表达沿光线的半透明透射，也不能将圆盘投影当成烟雾软影。当前方案与源码证据见 [L4 半透明遮光设计](./l4-translucent-shadowing.md)，数据前置见[材质输入合同](./particle-material-inputs.md)。VDB/Volume 仅预留扩展边界，不宣称已实现。

历史设想认为：粒子要在地面 / 墙上留下影子，就必须**写进引擎的方向光阴影图**。这不是唯一方案，当前不再采用这一前提。
CS 里有三个现成的接入点（均已核实）：

| 接入点 | 出处 | 用途 |
|---|---|---|
| 引擎阴影图的 **RTV** | `globals::game::shadowState->GetRuntimeData().renderTargets` → `globals::game::renderer->GetRuntimeData().renderTargets[i].RTV` | 往里画 |
| 引擎阴影图的 **SRV** | `ExponentialHeightFog::CaptureDirectionalShadowMap()` 从 PS 槽 4 抓取 | 读它做接收阴影 |
| **每级联**的阴影渲染入口 | `BSShadowDirectionalLight_RenderShadowmaps_RenderCascade`（`ShadowmapCascadeRasterizerFix` 已挂） | 知道现在是第几级联 |
| **级联投影矩阵** | `DirectionalShadowLightData::ShadowProj[2]`（`Deferred::CopyShadowLightData` 每帧拷贝） | 把粒子投到阴影图空间 |

**做法**（待实机确认细节，见下）：

1. 在**引擎阴影图渲染之后**（`Deferred::Hooks::Main_RenderShadowMaps` 已经在那里挂钩子），
   把每个级联的阴影图 RTV 绑回去，把粒子用该级联的投影矩阵画进去。
2. 画的时候**开深度测试、关颜色写入以外的混合**，让已经画好的不透明几何能挡住粒子 ——
   墙后面的粒子就不会在墙上留下影子。
3. 粒子是**朝向相机的 billboard**，直接投到太阳视角会是一道薄片，影子是错的。
   必须按**球体 impostor** 画（朝向太阳的圆盘），影子才是一个合理的圆形软影。
4. 帧序：引擎在延迟 pass **之前**渲染阴影图，而粒子模拟在延迟 pass 里 ——
   所以阴影图里用的是**上一帧**的粒子位置。这是可接受的（一帧延迟，肉眼难辨），
   但必须写进文档，不能当成"就是当前帧"。
5. 每个级联只画落在该级联深度范围内的粒子。

**需要实机确认的三件事**（不能靠猜）：

| 待确认 | 怎么查 |
|---|---|
| 阴影图 RTV 的格式（深度是怎么编码的）、有没有可用的 DSV 做深度测试 | 抓 `renderTargets[i]` 的描述，看格式与深度缓冲 |
| 每个级联对应哪个 RT 索引、视口多大 | 从 `shadowState->renderTargets` 与级联数对照 |
| 引擎在级联渲染前是否会清 RT（决定我们的钩子必须放在级联渲染**之后**） | 实机看阴影图内容 |

**这一节的诚实边界**：接入点都存在，路线清楚；但**格式与时序必须实机确认**，
在确认之前不能说"粒子投影已经可用"。这与本项目其它"需要实机验证"的条目同性质。

## 6. 计算位置

**逐像素**（在 PS 里算）。VS 已经把 `positionWS` 传过来了；
逐像素取阴影与 GI 可以让跨过阴影边界或明暗交界的精灵出现柔和过渡，而不是整块一刀切。
环境光与方向光颜色本身与位置无关，逐像素算没有额外成本。

SSGI 的三张贴图按**屏幕像素坐标**索引（与 `DeferredCompositeCS.hlsl` 一致），
而粒子 pass 的全屏 viewport 让 `positionCS.xy` 正好就是那个坐标。

> **T1 更正（2026-10-26）**：上面那句"VS 已经把 `positionWS` 传过来了"在 1-8-0 时**是错的** ——
> `positionWS` 是**粒子中心**，整个 quad 一个值。T1 把 VS 改成了输出**逐像素**的世界位置
> （见 §4.6.9 第 1 条），所以现在这句话才成立。
> 仍然**逐粒子**的两项：阴影（体积的阴影取中心）与探针可见度（格子 39 单位，逐像素没有意义）。


## 7. 数据通路（已实现）

| 改动 | 位置 | 说明 |
|---|---|---|
| `EmitterRenderData` 增加 `float4 lightParams` | `GPUParticles.hlsli` + `GPUParticles.h` | x = `litAmount`，y = 阴影强度，z / w = 预留；**192 → 208 字节**，C++ 与 HLSL 逐字段一致（两侧 `static_assert`） |
| `EmitterDefinition` 增加 `float litAmount` | `GPUParticles.h` | 来自 `[Appearance] Lit`，`clamp(0,1)`，默认 0 |
| `UploadEmitterRenderData(float a_shadowStrength)` | `GPUParticles.h` / `GPUParticles.cpp` | 阴影强度由 CPU 每帧决定，随 `lightParams.y` 上传 |
| 新增 SRV 绑定 | `GPUParticles::Draw()` | **1-8-0**：SSGI 的 t10–t12、顶点 AO 的 t9（引擎 G-buffer 的 `Masks2`）、VSM 的 t18、方向光数据的 t98。**1-9-0（T1）**：删掉 t9 与 t10（背景的量），只剩 SSGI 的 t11–t12；新增**探针网格 t50**（Skylighting 的 3D SH 阵列）。**全部允许为 null** |
| 槽位保存/恢复 | `GPUParticles.cpp` 匿名命名空间 `ScopedPixelResourceSlot` | 共享备份只覆盖 PS t0–t15，**t18 / t50 / t98 不在内**，必须自己存回；t9 / t10 / t11 / t12 在备份范围内，自动恢复 |
| 编译期 define | `GPUParticles::CreateShaders()` | `SSGI`（`screenSpaceGI.loaded`）、`VOLUMETRIC_SHADOWS`（`volumetricShadows.loaded`）、**`SKYLIGHTING`**（`skylighting.loaded && texProbeArray`，1-9-0 新增），拼进 4 个 PS 变体 |
| VS 新增逐像素世界位置与粒子中心 | `RenderVS.hlsl` | `VSOutput` 增加 `particleCenterWS`（TEXCOORD6）；`positionWS` 由**粒子中心**改为**逐像素**（§4.6.9 第 1 条） |
| 新文件 `ParticleLighting.hlsli` | `features/GPUParticles/Shaders/GPUParticles/` | 光照计算的唯一实现；生产 PS 与离线探针都直接 include 它 |

**为什么阴影强度由 CPU 决定**：阴影图可能这一帧根本不存在（引擎没渲染阴影图），
而一张空的 VSM 读出来是 0，含义是"全部在阴影里"——那会让每个受光粒子瞬间变黑。
所以 `lightParams.y` 只在 **VolumetricShadows 已加载 + t18 槽确有 view +
`globals::deferred->directionalShadowLights` 非空** 时才为 1，否则为 0（完全不去阴影）。
阴影强度为 0 时 shader 连 `GetLightingShadow` 都不调用。

**不加全局总开关**：每发射器的 `Lit` 默认 0 已经等价于"整个系统关闭"，
再叠一个全局开关就是第二个旋钮，没有额外价值。

## 8. 配置面（已实现）

**[Appearance] 段**增加一个键（每发射器）：

| 键 | 范围 | 默认 | 含义 |
|---|---|---|---|
| `Lit` | 0–1 | `0` | 受光比例：0 = 完全自发光（现状），1 = 完全由场景光照决定 |

默认 0 ⇒ **装上就看不出任何变化**，不破坏已有内容。
这是本 feature 唯一的配置面，不加第二个"发光颜色"键（1-7-9 已经把颜色来源收敛成一个了）。

设置面板新增一个**只读**的 "Lighting" 段，写明当前有哪些光照项可用
（SSGI / 方向光阴影各自的 available / not loaded），并有 tooltip 说明 `Lit` 的语义与
"只影响颜色、不影响 alpha 与淡出"。

## 9. 与材质诊断的关系（已实现）

**诊断路径完全跳过光照。** `RenderPS.hlsl` 里整段光照被一个条件守住：

```hlsl
if (!stageDiagActive && renderData.lightParams.x > 0.0f) { ... }
```

因此：

- 分阶段材质诊断（1-7-8）的**判据与加光照之前逐位一致**——诊断读到的就是 compose → 淡出 → 雾
  这几段，不含任何光照，诊断结论不受光照影响。
- 没有新增诊断 stage、没有新增 UAV、没有新增同步读回。诊断代码本身**一行未改**。
- 早先的方案稿曾写"诊断在受光发射器上会少一段光照，是已知可接受的不一致"；
  实现选择了更严格的方案（诊断里根本没有光照），该已知不一致**不存在**。

## 10. 验收标准

**离线（可自动判定，已全部通过）**：

1. 编译零诊断；**15 项** shader 校验全 0。
2. 光照回归探针（`tools/gpuparticles-regression/`）：直接 include 生产 helper，在 WARP 上跑，
   主机侧另有一份**独立 oracle**（自己的公式与容差），三方一致。
   覆盖：`litAmount` 0 / 0.5 / 1、各项光照输入缺失时的降级、
   **两种 `litAmount` 下 alpha 覆盖率完全相同**、颜色来源为 emitter 与 DDS 两种时都成立、
   **环境光的 `max(0,·)` 钳位与 `Color::Ambient` 修正**（LinearLighting 开着、gamma≠1）、
   **顶点 AO 的除法**。
3. 可证伪：往生产 helper 注入错误，回归必须报失败（**7 个注入点全部被捕获**）。
4. **归一化因子的两个分支都要测**（1-11-0 新增）：探针跑两轮——
   一轮线性照明**开**（方向光项 ÷π）、一轮线性照明**关**（方向光项**不** ÷π）。
   关的那一轮是**唯一**能抓住"无条件 ÷π"这个 bug 的断言。

**探针怎么把 `Color::Ambient` 测成"非空洞"**：这一层只在 LinearLighting 开着时才起作用，
而开关与参数在 CS 自己的 FeatureData 常量块里，偏移是 CS 的内部布局，探针**不许猜**。
所以探针先做一次**发现**：把那块填成模式（第 n 个字存数字 n），让 shader 回报它读到的
ambientGamma —— 回报的数字本身就是那个字的下标；再用"gamma 与 multiplier 相距 11 个字"
这条结构约束做自校验，最后才写入真正的参数（LinearLighting 开、gamma = 2、mult = 0.5）。
SH 环境光则写进 SharedData 块（偏移 608 / 624 / 640），且**特意让其中一项为负**，
这样 `max(0, ·)` 的钳位也被覆盖到。

**实机（用户执行）**：

1. 同一个发射器，`Lit = 0` 与 `Lit = 1` 各看一次：颜色应随场景光照变化
   （室内 vs 室外、阴影里 vs 阳光里、GI 明显的角落 vs 开阔地）。
2. `Lit = 1` 时，粒子的 alpha 遮罩、淡出、雾与 `Lit = 0` 时**完全一样**。
3. 开启 VolumetricShadows 后，阴影里的粒子应变暗。
4. 帧率不应有可见下降。
5. **L4 实机（尚未实现）**：太阳下的粒子在地面 / 墙上留下圆形软影；转到阴影里影子消失；
   粒子在墙后时**不应该**在墙上留下影子（深度测试生效）。
6. **T1 实机（1-9-0）· 明暗变化**：同一个 `Lit = 1` 的发射器，把视角从"背光"转到"侧光"再到"顺光"，
   粒子应该有**可见的明暗变化**（球形法线 + N·L），而不是整块一个亮度。
   这是"体积感"的直接体现——**没有明暗变化就说明球形法线没生效**。
7. **T1 实机 · 不再继承背景的遮蔽**：把粒子放到柱子后 / 屋檐下 / 墙角，
   粒子的环境光**不应该跟着背后那面墙的阴影一起变**。
   室外站在屋檐下的粒子应当比曝在阳光下的粒子**暗**（探针可见度）；
   **室内没有位置相关遮蔽**（Skylighting 室内直接给 1.0），所以室内看不到这个差别是**预期**，不是 bug。
8. **T1 实机 · 间接光降权**：在 GI 明显的角落，粒子应当比 1-8-0 **稍暗一点**，
   但**不应完全失去环境色**（那说明降权过头或 SSGI 贴图没接上）。
9. **T1 实机 · 加法发射器的副作用**：`Additive` + `Lit > 0` 时，
   球形法线的"暗面"在加法混合下不是"变暗"而是"**不贡献**" ⇒ 精灵看起来左右不对称、整体偏暗。
   想要平整的火光，把该发射器的 `Lit` 保持 `0`（此时光照整段被跳过）。
10. **T1 实机 · alpha 不变式**：`Lit = 0/0.5/1` 三档下粒子的 alpha 遮罩、淡出、雾**完全一样**
    （与第 2 条同一条不变量，T1 改了法线与遮蔽的来源，这条更值得再看一眼）。
11. **1-10-0 实机 · 亮度与相机无关（这一条是本轮的核心验收）**：
    同一个位置，**抬头 / 平视 / 低头**各看一次，粒子的**整体明暗应当基本一致** ——
    不再有"抬头过曝饱和、低头整体发黑"。允许的差异只有雾（随距离）与探针可见度（随位置），
    而位置没变 ⇒ 也不该变。
12. **1-10-0 实机 · 环境光的位置性**：粒子放到柱子后 / 屋檐下，应当比曝在阳光下的**暗一点**
    （探针可见度），但这个"暗"**不随视角改变**。
13. **1-10-0 实机 · 自发光**：`Emissive = 0` 与 `Emissive = 1` 对比，
    粒子应当**整体亮一档**（不是变成纯白），alpha 遮罩、淡出、雾**完全不变**。
    `Emissive = 2` 应当是 HDR 的亮（可以用来做炭火/余烬）。
14. **1-10-0 实机 · 间接光归零的代价**：GI 明显的角落里，粒子会比 1-9-0 **暗一些**
    —— 那是借来的屏幕空间间接光被归零了，**这是预期**，等 T5 接回来。
15. **1-11-0 实机 · 过曝消失（这一条是本轮的核心验收）**：
    同一位置**抬头 / 平视 / 低头**各拍一张，整体明暗应当一致、**没有"上亮下暗"的分界**；
    **受光的墙面不应再糊成一片白**，细节可见；
    背光 / 阴影里的粒子**不再发黑成剪影**（此前过曝与发黑是同一个 π 落差的两极）。
    详见 §4.9.8。
16. **1-11-0 实机 · 雾的浓淡由距离决定**：同一距离的粒子与它背后的表面，
    雾的浓淡应当**一致**（此前雾的浓淡由**相机海拔**决定）。
17. **1-11-0 实机 · 线性照明开关**：把 `enableLinearLighting` **开 / 关**各看一次，
    粒子与它背后的表面的**相对亮度应当不变**（归一化因子跟着开关走，见 §4.9.2）。

## 11. 分阶段实施状态

| 阶段 | 内容 | 依赖 | 状态 |
|---|---|---|---|
| **L1** | 光照骨架：`ParticleLighting.hlsli`、SSGI GI + AO、SH 环境光、方向光、`Lit` 配置面、回归探针 | SSGI（可选） | **已实现** |
| **L2** | 方向光阴影（接收）：VSM（t18 + t98），位置转相机相对 | VolumetricShadows（可选） | **已实现** |
| **L3** | IBL 环境光 + 集群点光 | IBL / LightLimitFix（均可选） | **L3a IBL 已实现并于 2026-10-30 用户实机验收完成；L3b 集群点光已接入、离线门禁通过，待实机（[L3b 设计](./l3b-point-lighting.md)）**，见 [L3 合同](./l3-lighting.md) |
| **L4** | **粒子投射阴影**：把粒子画进引擎的方向光阴影图（球体 impostor + 每级联 + 深度测试） | 引擎阴影图；格式与时序**需实机确认**（见 §5） | **未实现** |

L1 → L2 已落地。L3 可插在 L2 与 L4 之间；L4 依赖 L1 的 `Lit` 与光照参数结构，
但**不依赖** L2／L3。

**下一轮（2026-10-26 讨论结论，见 §4.4.7；**以 §4.4 为准**）**：

| 阶段 | 内容 | 状态 |
|---|---|---|
| **T1** | 探针可见度替换屏幕空间 AO + **球形法线 + N·L**（同时解决"蒙版感"与"没有体积感"）；施工记录见 §4.6 | **已实现**（1-9-0）；⚠️ 其中"球形法线 + N·L"被 §4.8 推翻（实机：相机姿态会改变明暗） |
| **T1b** | **去掉视角依赖**：环境光与探针可见度改用**固定的世界 up**、**去掉 N·L**、借来的屏幕空间间接光**权重归零**；模型与引擎自己的粒子（`package/Shaders/Particle.hlsl:341-350`）对齐 | **已实现**（1-10-0，2026-10-26）；实现记录见 §4.8.9 |
| **F2** | **`Emissive` 参数**（`[Appearance] Emissive`，0~4，默认 0，走 `lightParams.z`）+ 模型从插值改成**相加**（`material.rgb × (lerp(1, L_in, lit) + emissive)`，预乘空间、不做反预乘） | **已实现**（1-10-0，2026-10-26） |
| **T2** | 透明运动沿用 `MotionBlur::GetSSMotionVector` 和引擎 `kMOTION_VECTOR`；按覆盖写 XY，使用世界速度估计上一帧，不用排序索引差，不重建自旋或形变。原生 Opaque Mesh 仍用自己的历史。 | **1-23-0 已接入，默认关闭；待实机。** 无匹配目标、相机或 VR 时不写新运动。 |
| **F2** | 加 `Emissive` 参数，模型从插值改成相加（§4.3.6）；默认 0，行为不变 | **未实现** |
| **S1** | **尺度与状态归属修正**：方向光项补上表面那个归一化因子（`Color::VanillaNormalization()`，**不是**写死 `1/π`）；粒子 pass **显式绑** b5 / b6（带 RAII 还原）；雾的位置改传**相机相对** | **已实现**（1-11-0，2026-10-27）；实现记录见 §4.9，对应审计稿的 R1 / R3 / R7 |
| **F3** | 路线 B：**逐粒子**注入集群光，粒子真的照亮周围（§4.3.11 / §4.4.2 第 5 条），详见[粒子照亮环境设计](./particle-scene-lighting.md)与[实机验收记录](../issues/particle-scene-lighting.md) | **已实现并于 2026-11-27 完成当前已测环境实机验收（`1-26-1`）** |
| **T5** | 复用 SSGI 同帧预过滤金字塔（`texWorkingDepth` / `texRadiance` / `texNormal`）与 `SSGICB` 参数（`NumSlices`/`NumSteps`/`IL Radius`/`GISaturation`/`DepthFadeRange`），按粒子中心/端点/非空 Froxel 做三维 `IL Radius` 约束的全向确定性聚集；不使用相机朝向法线，不直接消费单帧随机 `CalculateGI`，不借背景 GI。 | ✅ **`1-29-2` 已按方案 B 完成当前已测环境实机视觉验收（2026-11-28）**，见[实机验收与问题总账](../issues/t5-screen-space-bounce.md)。需 SSGI `EnableGI`、`Lit > 0` 和匹配的主视图输入。 |

T1 吸收了原先的 F1（"删掉 AO 项"升级为"换上位置正确的遮蔽"）。
F2 是 F3 的前提；F3 需要动 `LightLimitFix`（跨 feature）。
T5 的额外成本是按粒子中心／Ribbon 端点调用同一 SSGI gather，不是维护第二套采样算法。§4.5 保留早期方案对照，现行边界以本表为准。
L4 与这几项互不依赖，可按需插入。

**S1 是 T1b 的补正**：T1b 把"视角依赖"去掉了，但**量级**从来没对过——
1-10-0 的方向光项比背后表面强 π 倍（受光处过曝、背光处发黑），
而它的归一化因子要读的 b6 槽位**根本没被绑定**（读到的是上一个 pass 的残留）。
⇒ 光照模型"没有视角依赖"这件事在 1-10-0 就成立，但"和表面同一个光度"在 1-11-0 才成立。

## 12. 已知事实冲突

诚实记录三处与本文档写法不一致的事实：

1. **DC 项守卫在 WARP 上不可证伪。**
   `ParticleLighting.hlsli` 里对 SSGI 的 SH 直流项做 `abs(sh.x) > 1e-6` 的判断，
   目的是在全零 SH（没有轴向，归一化会除零）时**不调用** `SHHallucinateZH3Irradiance`，
   免得 NaN 顺着光照因子染到精灵颜色上。
   但探针的降级用例走的是"空 SRV"路径：空 SRV 读出来是 0，直流项就是 0，守卫直接生效，
   **根本走不到 NaN 那条路**；而即便把守卫去掉，WARP 上的 `max(0, NaN)` 也返回 0，
   结果照样是 0。**结论**：探针能证明"守卫不破坏结果"，**不能**证明"守卫是必要的"——
   真实 GPU 上 `max` 与 NaN 的行为不受 HLSL 规范保证，可能把 NaN 传播出去。
   这条守卫保留（它无害且在规范上更稳），但它的必要性**未经实机验证**。
2. **`Emitters/default.ini` 是 CRLF。**
   项目约定 `.ini` 用 LF，但该文件原本就是 CRLF，本次**按文件自身约定保留 CRLF**，
   避免产生整文件的无意义 diff。新增的 `Lit` 行与文件其余部分行尾一致。
3. **顶点 AO 的除法已实现，但"和背景完全一致"仍需实机确认。**
   除法本身与 `DeferredCompositeCS.hlsl` 逐字一致（同贴图、同槽位、同式），
   回归里也验证了除法确实发生（屏幕空间可见度 0.75 除以顶点可见度 0.9 得 0.8333，
   而不是 0.75 或饱和后的 1）。
   但"粒子与它背后那面墙的遮蔽强度一致"是**实机观感**，离线无法判定：
   粒子与墙毕竟不是同一块几何，两者的法线与自遮挡本就不同。
   这一条只能由用户实机比对（§10 的实机清单）。
4. **屏幕空间 AO 借错了对象，是设计错误而不是近似。**
   §4.2 的 `ao` 项来自 SSGI 的屏幕空间 AO，描述的是**背景那一像素的不透明表面**的自遮挡，
   却被乘到了粒子上。粒子于是继承了它背后那个面的遮蔽 —— 这正是用户实机看到的
   "带颜色的蒙版 / 滤镜"（§4.3.9 第 1 条）。
   它不是"精度不够"，是**对象错了**：粒子的遮蔽不该由背景的遮蔽决定。
   修法见 §4.4.7 的 **T1**（不是删掉这一项，而是换上位置正确的探针可见度）。
5. **目录名里的空格：`Common/Spherical Harmonics/`。**
   头文件目录**带空格**（`package/Shaders/Common/Spherical Harmonics/SphericalHarmonics.hlsli`），
   写 `Common/SphericalHarmonics/...` 会解析失败。
   同理 `Skylighting/Skylighting.hlsli` 的目录名**没有**空格。两条路径长得像，容易抄错。
6. **探针阵列有两个不同的槽位，别混。**
   延迟合成走 **CS** 路径，用 `SKYLIGHTING_PROBE_REGISTER` 把探针映射到 **t8**；
   像素着色器路径用的是 **t50**（`Skylighting.hlsli` 的 `#elif defined(PSHADER)` 分支）。
   我们的粒子 PS 是像素着色器 ⇒ **t50**。
7. **探针网格的坐标空间是"相机相对"，不是绝对世界。**
   `PosOffset = cellOrigin - eyePos`（`Skylighting.cpp:213`），而 `Sample` 把它减掉 ⇒
   网格空间 = `worldPos - cellOrigin`。引擎自己的表面（`Lighting.hlsl:2033`）与
   延迟合成（`DeferredCompositeCS.hlsl:138`）传的都是**相机相对**位置。
   传绝对世界坐标会差出整个相机偏移量 ⇒ 差几十个 39 单位的格子。
   而**本项目的粒子坐标一律是绝对世界坐标** ⇒ 采样前必须自己减掉相机位置。
8. **`positionWS` 曾经是粒子中心，不是逐像素。**
   1-8-0 的设计（§6）以为它已经是逐像素的，因此球形法线差点整个落空
   （每个像素的法线都一样 ⇒ 等于没做）。1-9-0 才把它改成逐像素（§4.6.9 第 1 条）。
   **教训**：写"某量已经逐像素了"之前先看代码，别看设计稿。
9. **`ENABLE_LL` 是运行期开关，不是编译期 define。**
   `Common/Color.hlsli:7`：`#define ENABLE_LL SharedData::linearLightingSettings.enableLinearLighting`。
   ⇒ **任何"线性照明下怎么算"的结论都不能写死成常量**。
   §4.9.2 的方向光归一化因子必须用 `Color::VanillaNormalization()`，
   写死 `1/π` 会在线性照明关时把粒子压暗 π 倍（把过曝换成发黑）。
   **教训**：改归一化之前，先确认那个"开/关"是编译期还是运行期。
10. **CS 着色器里的 `input.WorldPosition` 是相机相对的，不是绝对世界坐标。**
   本项目的粒子坐标是**绝对**世界坐标（§6 的铁律），CS 自己的不是。
   ⇒ 两边混用时必须显式转换（雾：传 `positionWS - cameraWS`；探针：减相机位置，见本节第 7 条）。
   **教训**：看到"传 `input.WorldPosition`"不能推断它是绝对的。

## 13. 风险

| 风险 | 缓解 |
|---|---|
| 某项光照的 feature 没启用 → 用户以为"没做" | 面板状态行写明当前有哪些光照项可用；tooltip 说明依赖 |
| VSM 位置约定搞错 → 阴影完全对不上 | 相机相对转换是显式一步；回归里有对应的采样检查 |
| SSGI 的 GI 与背景对不上 → 粒子比背景亮/暗 | 用与 `DeferredCompositeCS.hlsl` **完全相同**的解码（同一份 `Color::YCoCgToRGB`），不另写一套 |
| 环境光少了 `Color::Ambient` 修正 → 与墙对不上 | 跟延迟合成逐字一致；回归在 LinearLighting 开着、gamma≠1 的条件下验证这一层真的生效 |
| 顶点 AO 的贴图内容与合成时不是同一份 | 两者读的是同一个 `Masks2` 资源（引擎 G-buffer），且都在同一帧的延迟 pass 之后；粒子 pass 在后处理阶段，合成在此之前，中间没有东西改写它 |
| 采样坐标与合成不同空间 | 合成用 `dispatchID.xy`、粒子用 `SV_POSITION`，两者都是主 render target 的像素坐标；同一帧内主 RT 不会在两者之间改尺寸 |
| 光照把粒子整体压暗 → 看起来像"又变黑了" | `Lit` 默认 0；受光比例与阴影强度分别可调 |
| 逐像素阴影 / GI 采样有成本 | 只在 `litAmount > 0` 时才取；阴影强度为 0 时不取阴影 |
| 预乘不变量被破坏 | 光照只乘 RGB，alpha 不动；回归里断言两种模式的覆盖率相同 |
