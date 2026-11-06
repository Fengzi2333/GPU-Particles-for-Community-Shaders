# 粒子材质输入与形态资产合同

> 状态：2026-11-03 **统一材质合同已在1-15-1实现，离线门禁通过，实机待用户验收**。已移除Legacy/Independent完整材质分支，采用贴图/保底选择与独立发光色来源。1-15-0的历史通过结果不是本修订证据；本次检查与覆盖边界见[实施计划](./particle-material-inputs-plan.md#8-本次迁移结果与检查边界)。L4场景投影仍未实现。
> 目标：让粒子与场景的受光、遮光和消散关系自洽，而不是仅在场景上添加阴影图案。

## 1. 范围与分层

- `[Shape]` 只定义出生位置，与单粒子外形无关。
- `[Emitter] RenderMode = Billboard` 定义当前可用的渲染形态。
- `[Material]` 定义统一的颜色、显示不透明度、参考光学厚度及自发光输入，支持多 DDS 与常量保底。
- **一套材质结构、一套生产求值流程，不设 Legacy/Independent 两种材质模式，移除 Material.Mode。** 旧配置只在加载/资产准备边界映射到同一组输入，不保留第二套完整材质求值器。
- 颜色来源的显式切换保留，它只选择一个属性的来源，不选择整套材质系统。
- Mesh、Volume、VDB 导入不在此次迁移范围。预留形态资产的几何/密度查询边界，不添加不可用的枚举或空实现。
- 阴影生产、场景受光与粒子受光接入属于 [L4 设计](./l4-translucent-shadowing.md)，不由 BlendMode 决定。

### 1.1 形态资产的设计级接口

- 公共实例输入：绝对世界中心、形态局部到世界变换、实际尺寸、归一化生命进度和 `a_life`；材质通过 emitter 索引访问，实例不复制体素资产。
- 形态资产输入：稳定资产标识、局部包围盒、局部坐标与世界单位换算，以及版本化属性绑定。未来 VDB 的 grid 名、单位、背景值由导入合同显式映射，不靠文件名猜 density。
- 外观查询：给定世界空间观察射线，形态提供有效相交区间与局部采样坐标；Billboard 提供平面 UV/覆盖近似，Volume 提供体积区间和密度样本。材质解释颜色与发光。
- 遮光查询：给定光源方向射线与接收距离，形态提供接收点之前的相交区间及相对于参考路径的积分权重；材质提供参考光学厚度与消散。参考长度须明确世界单位。
- 无交、不支持的形态或无效资产明确返回无可用贡献，消费端取中性透射，不伪造球体。外观与遮光的可用性分别记录。

两种查询使用同一实例变换和资产世代，不强迫采用相同算法。二维 Billboard 不能唯一恢复三维密度，其光向代理仍是 L4 生产前待决项。这是设计级边界，不代表已有 Volume/VDB 后端。

## 2. 贴图或常量：输入解析规则

每个输入槽定义贴图来源及 emitter 侧保底值。**有效贴图直接提供属性值，常量不是贴图乘数。**

```text
ResolveInput(texture, fallback):
    有有效且已启用的贴图输入 → 贴图采样
    没有贴图输入           → emitter 保底值
    贴图加载/资源创建失败   → 告警 + emitter 保底值
```

- 例如 `Opacity = 0.3`、有效 OpacityTexture 的 R=0.5，属性值是 **0.5，不是0.15**；移除或损坏贴图后才取0.3。
- 有效贴图采样为0或黑色是合法数据，不因为数值为0而回退。
- 无图不是错误；显式请求的素材失败须在装载期告警并说明对应字段回退，不逐帧刷日志，也不关闭整个 emitter。
- 常量的校验和保留不因贴图存在而省略，保证贴图失效时有可靠保底；但贴图有效时不得混入该常量。
- 颜色来源主动选 emitter 时，颜色贴图输入被显式停用，见[颜色来源](#3-颜色来源与统一显示模型)。这是用户选择来源，不是把贴图与常量相乘。
- 生命周期消散、场景受光、显式发光强度及观察淡出属于后续运算，不能与输入选择混为一谈。未来若要贴图强度/缩放，应定义单独参数并说明用途，不让保底常量兼任乘数。

RGB 常量在线性空间书写；标量不用 gamma。数字必须有限；非法/越界字段告警并使用该字段缺省值，不上传 NaN/Inf。

| 字段 | 缺省 | 定义域 / 通道 | 含义 |
|---|---|---|---|
| `BaseColor` | `1,1,1` | RGB各0..1，线性 | emitter颜色常量及颜色图的保底；现有RGB曲线的优先规则见下一节 |
| `BaseColorTexture` | 空 | DDS RGB，按文件sRGB标志解码，忽略A | 颜色贴图输入；来源选贴图且资源有效时直接使用 |
| `Opacity` | `1` | 0..1 | 显示不透明度保底 |
| `OpacityTexture` | 空 | DDS R，必须线性，GBA不用 | 直接提供显示不透明度，不是物理密度 |
| `OpticalDepth` | `0` | 有限非负，量纲一 | 参考路径光学厚度τ的保底；0不遮光 |
| `OpticalDepthTexture` | 空 | DDS R，必须线性，GBA不用 | 直接提供参考光学厚度，不乘OpticalDepth常量 |
| `EmissionColorSource` | `Emitter` | `Emitter` / `Texture`，逐emitter配置 | 显式选择发光颜色来源，不随BaseColor来源开关切换 |
| `EmissionColor` | 未配置（回退BaseColor） | RGB各0..1，线性；保留“是否配置”标记 | emitter发光颜色；显式黑色是有效值，不等于缺失 |
| `EmissionStrength` | `0` | 有限非负，无量纲艺术控制 | 明确独立的发光强度，不是EmissionTexture的保底值，也不是瓦数 |
| `EmissionTexture` | 空 | DDS RGB，按文件sRGB标志解码，忽略A | 所选来源为Texture时直接提供发光颜色，不乘EmissionColor保底 |

发光颜色使用与BaseColor相同的**显式来源选择原则**，但有自己的选择字段和缺省链，详细规则见[发光颜色来源](#32-发光颜色来源与basecolor回退)。随后统一计算 `E = EmissionInput × EmissionStrength`。强度是独立属性，不是颜色保底乘数；其存在不允许把其他输入恢复为“保底×贴图”。

表面BxDF描述入射光的散射，自发光是独立发射项。Diffuse/BaseColor、EmissionColor、EmissionStrength可以分别定义；回退BaseColor只是有意的艺术关联，不是物理必然关系。当前Billboard的强度不绑定物理单位，未来体积发射需要沿路径积分，不能直接套用此显示公式。参考：[PBRT的BSDF与Le分离](https://pbr-book.org/3ed-2018/Introduction/pbrt_System_Overview)、[Blender的Base Color与Emission Color/Strength参数](https://docs.blender.org/manual/fr/5.0/render/shader_nodes/shader/principled.html)。

`OpticalDepth` 仍只是 L4 输入，不是已生效的投影开关。`T_ref=exp(-τ_ref)`；参考路径到实际路径的映射由形态提供，不把相机朝向UV当作三维密度。指数可做下溢保护，不修改源材质值。

## 3. 颜色来源与统一显示模型

### 3.1 保留显式颜色来源

保留现有 `UseTextureColor` 的显式切换及其全局作用域，本修订不擅自增加逐emitter覆盖开关：

- **Emitter 来源（UseTextureColor关闭）**：忽略颜色贴图RGB，采用该emitter定义的颜色。已有 `Color0..3` RGB（含旧两点颜色键的加载展开）继续提供生命周期色彩曲线，并保留现有粒子RGB调制；未配置RGB曲线时使用BaseColor常量。曲线与BaseColor不叠乘。
- **Texture 来源（UseTextureColor开启）**：有有效颜色图时直接采用图RGB，不叠乘emitter RGB曲线、粒子RGB或BaseColor保底。无图/失败时采用上述emitter颜色作为保底。
- 因此同一张形状/透明度图可以供多个不同颜色的emitter共享，不必为纯颜色差异制作多套DDS。
- 只切换颜色来源；Opacity、OpticalDepth、Emission输入不随它切换。禁止用这项开关选择两套完整的shader材质流程。

RGB曲线是否配置由加载层识别明确键，而不是把结构体中预置的白色曲线误当成作者输入。曲线与静态常量的选择在统一颜色输入描述中表达，运行时只求值所选来源。

### 3.2 发光颜色来源与BaseColor回退

`[Material] EmissionColorSource` 是逐emitter的来源选择，默认Emitter；保留BaseColor现有全局UseTextureColor开关，不将两个颜色开关绑成一个，不新增第二套材质流程。定义 `C_base` 为已经完成BaseColor来源选择、尚未经过受光/透明度/雾的直色值：

```text
EmissionColorSource = Emitter:
    有合法且显式配置的EmissionColor → EmissionColor
    否则                           → C_base

EmissionColorSource = Texture:
    有有效EmissionTexture          → 贴图RGB
    否则有合法且显式配置的EmissionColor → EmissionColor
    否则                           → C_base

E = 上述选定颜色 × EmissionStrength
```

- 来源选Emitter时，不因EmissionTexture路径存在而偷偷启用贴图；显式切换必须有实际意义。
- 未填写/空EmissionColor不等于白色；非法值告警后按未提供处理，进入上述缺省链。显式`0,0,0`是有效黑色，必须保留，不再回退BaseColor。
- 贴图失败须告警，资源不可用与有效黑色采样分开；未配置贴图不是错误。
- 回退`C_base`时，BaseColor来源切换与emitter RGB曲线会影响发光色；配置有效独立发光色或选中有效发光图后则解耦。
- 不能回退到已受光颜色、预乘RGB、最终屏幕颜色，也不能把Opacity、life alpha、soft/near/fog先乘进发光色后又在合成时重复衰减。
- 默认EmissionStrength=0，没有发光颜色不会使普通粒子自动发光。显式0强度也必须覆盖旧Emissive非零值；只有未配置新强度时才从旧字段适配。新强度字段已提供但数值非法时，告警并用新字段缺省0，不以旧非零值掩盖错误。

### 3.3 单一合成模型

令 `C` 为所选颜色输入、`A` 为解析后的Opacity、`E` 为解析后的发光颜色乘独立强度。

`a_life = saturate(SampleCurve4(Color0..3, saturate(life/max(maxLife,1e-5))).a)`，即现有四点生命周期alpha曲线，无额外隐含消散因子。RGB来源切换不改变该alpha；死亡/未初始化槽位不产生贡献。

```text
lighting = lerp(1, sceneLighting, Lit)
coverage = saturate(A) × a_life
rgb = (C × lighting + E) × coverage
a = coverage
τ_live = τ_ref × a_life       // 为未来L4定义，不等于已实现投影
```

- `[Appearance] Lit` 及L3降级合同保留；自发光不被受光/阴影因子削弱。
- 软交界、近相机淡出及观察路径fog只影响显示输出，不改变基础遮光输入。
- Additive/Alpha/Premultiplied仍是合成方式，不是材质类型；后两者沿用预乘输出。
- Opacity与OpticalDepth不自动互推，Billboard模型仍为艺术控制近似，不宣称完整体积散射。
- 没有新Opacity图、也没有映射的旧精灵覆盖输入时，采用Opacity常量，完整方形覆盖；旧程序化径向覆盖通过加载层绑定显式的覆盖来源保留，不按整套材质模式分叉。

### 3.4 配置示意

以下示例适用于**1-15-1统一材质合同**，不是1-15-0的双分支语义。没有Mode字段；BaseColor来源继续在现有UseTextureColor设置中显式选择，发光色使用本emitter的EmissionColorSource。

```ini
[Material]
BaseColor = 0.2, 0.4, 0.6
BaseColorTexture =
Opacity = 0.3
OpacityTexture =
OpticalDepth = 0.69314718
OpticalDepthTexture =
EmissionColorSource = Emitter
; 未填写EmissionColor时跟随解析后的BaseColor；以下蓝色常量仅为可选示例。
; EmissionColor = 0.0, 0.0, 1.0
EmissionStrength = 0.3
EmissionTexture =
```

配置Color0..3 RGB时使用曲线替代静态emitter颜色。填写有效OpacityTexture后，其R直接替代0.3；EmissionColorSource改为Texture后，才启用有效EmissionTexture，其RGB直接供值。否则采用显式发光色，或回退BaseColor；独立EmissionStrength继续控制强度。OpticalDepth=ln(2)只定义参考路径输入，不会使当前代码在地面产生阴影。

## 4. 资源合同

- 统一材质求值输入使用直色/独立覆盖语义，最终合成时预乘一次。源素材解码/兼容转换不暴露成第二套材质shader。
- 新颜色图的A不能抹掉RGB；标量不做sRGB解码或预乘，错误sRGB数据图告警并回对应常量。
- 当前实现的8位UNORM/BC UNORM准备能力可作为迁移起点；颜色按各源sRGB标志处理，标量线性R，拒绝float/SNORM/integer格式的限制不得悄悄扩大或隐瞒。
- **取消乘数后，现有0..1贴图不能靠保底OpticalDepth常量放大到τ>1。** 这是当前存储能力的限制；高范围/精度遮光图须另外设计明确的格式或单位转换，不偷偷恢复常量相乘。EmissionStrength则是已有明确独立的HDR强度属性。
- 颜色/标量按用途管理资源；相同路径、不同用途不能误共用处理后的数据。保留用途资源池并不等于平行材质系统。
- 多图共用归一化UV `[0,1]²`，内容制作时对齐；当前不新增单图平铺、旋转、偏移、flipbook。
- 旧DDS的RGB与A可以在加载准备时拆成颜色与覆盖输入；不能仅丢掉A而改变旧精灵形状。旧预乘资源必须正确转换或重新从源准备，不能假装其RGB是直色。
- 缺图、坏图、资源重建分别更新每个输入的有效性/索引；不能读取旧世代或其他emitter切片。未指定用途通道忽略，不暗藏属性。
- 拒绝目录穿越，校验普通二维DDS、硬件尺寸/切片上限、字节溢出；失败告警并取该输入保底。
- 沿用公共资源命名、RAII状态恢复；CPU每帧写的结构化缓冲采用DYNAMIC+CPU_ACCESS_WRITE并捕获上传异常。
- ParticleData不扩张；材质按emitter索引访问，C++/HLSL布局逐字段一致。

## 5. 旧配置适配与诊断

兼容工作只发生在配置/资产边界，输出统一的属性来源描述，不下发Legacy/Independent整套材质模式。

| 旧输入 | 加载适配目标 |
|---|---|
| `[Emitter] Texture` | 未显式配置对应新输入时，作为颜色RGB与覆盖A的来源；新BaseColorTexture、OpacityTexture各自覆盖对应旧绑定，不能整套二选一 |
| `UseTextureColor` | 保留为颜色来源开关，使用统一颜色选择器 |
| `Color0..3` / 旧两点颜色键 | RGB成为emitter颜色曲线；A仍作为共同生命周期消散 |
| 无旧Texture时的程序化精灵 | 映射为显式径向覆盖来源；不保留旧材质合成器 |
| `[Appearance] Emissive` | 适配为统一发光输入：发光颜色引用所选颜色、强度取旧参数；显式新发光字段优先，不能重复相加 |
| 旧 `Material.Mode` | 不再决定运行时分支；迁移时识别并提示废弃，不能据它忽略其他已配置字段 |

旧Emissive要保持的公式是 `C×lighting + C×oldEmissive`；映射成“发光颜色引用C＋强度”即可进入同一合成式，无需旧专用求值器。旧字段与新字段冲突按**每个属性**处理，新字段优先；同一属性只解析/求值一次。

对应新Texture键**未提供**时，才继承旧Texture的该通道绑定；**显式空键**表示解绑，非法/加载失败的新图告警并采用对应保底，不重新借旧图掩盖错误。因此仅配置Opacity常量时，它仍只是现有有效覆盖图的保底；要强制常量覆盖，应显式写空OpacityTexture。默认INI的新图示例需注释掉，避免空默认行意外解绑旧Texture。只使用旧覆盖配置时，旧素材缺失后的径向覆盖兜底通过同一输入描述保留，不另走旧合成器。

**1-15-0过渡配置注意：** 当时Mode=Legacy会屏蔽Material字段，统一后Mode不再屏蔽它们。原文件里显式存在的EmissionStrength=0、新空Texture键等会按新合同生效；需检查并删除/注释原先仅作示例的行。默认INI的新EmissionStrength也以注释示例提供，避免作者只改旧Emissive却被默认新0覆盖。不能为掩盖这项过渡差异而恢复旧Mode分支。

旧材质阶段诊断的预期须同步到统一输入选择、颜色选择和合成阶段，不再以Independent模式统一返回“不适用”。某项诊断确实不覆盖某输入来源时，应按具体来源标识覆盖边界，不给出虚假通过。阴影诊断不能宣称验证未实现的L4。

## 6. 修订后的验收

1. 生产材质结构/合成只有一套，无Material.Mode驱动的完整Legacy/Independent分支；旧字段通过适配进入统一输入。
2. 无Opacity图、保底0.3时输出基础A=0.3；有效R=0.5图时A=0.5，与保底改成0.1或0.9无关；坏图告警后回0.3。有效黑图得到0，不触发回退。
3. BaseColor、Opacity、OpticalDepth和EmissionColor分别验证“贴图或保底”，不是相乘。EmissionStrength的后续独立强度运算单独验证。
4. 同一张覆盖图供两个emitter共享，BaseColor来源选Emitter后可呈现不同常量/颜色曲线，选Texture后取图RGB且不乘emitterRGB；颜色图失效回emitter颜色。EmissionColorSource独立切换：Emitter忽略发光图，Texture优先有效发光图，否则按显式EmissionColor→受光前BaseColor回退。显式黑色不回退，两种发光色都缺失时正确跟随BaseColor；改变Lit不改变其发射色。来源切换不直接改变alpha/遮光；BaseColor回退关联对发光色的影响是有意行为。
5. 同帧不同emitter输入不串用；Color0..3 alpha仍同步作用于显示消散和未来τ_live，soft/near/fog不影响基础τ。
6. 旧Texture的A、旧径向覆盖、颜色来源和Emissive适配后保持原可观察行为；新贴图键独立覆盖/解绑对应旧贴图绑定，新常量键只覆盖该输入的保底，不因此停用有效图。显式空OpacityTexture配Opacity=0.3时采用0.3，而只提供Opacity=0.3时仍保留继承的有效旧覆盖输入；不需要切材质模式。
7. 颜色图alpha=0不抹RGB；非法数值、畸形DDS、目录穿越、标量sRGB、重建失败分别按输入告警/保底，不崩溃。
8. 新的独立公式及真实生产PS回归先证明旧实现违反本合同，再实现并转绿；此前1-15-0乘数/双分支的通过结果不能沿用。
9. 重新运行C++构建、shader全部变体、相关L3/兼容回归与prepare/AIO一致性检查；用户再执行无图/有图/坏图、颜色切换、重载与场景验证。

### 6.1 用户实机操作与期望

只在工作区产物完成门禁后，由用户自行安装和测试，agent不操作MO2/游戏。选一个可见的测试emitter，固定尺寸和位置，Lit=0，保持观察位置与背景一致；比较的是材质贡献而不是屏幕经过曝光/色调映射后的严格倍数。

1. 测试静态BaseColor时移除显式Color0..3/旧两点RGB键，否则会按合同采用曲线而不是BaseColor。UseTextureColor关闭、发光颜色未配置、EmissionColorSource=Emitter，EmissionStrength从0改1：应保持色相并增加同色发光；不存在默认白发光。
2. 显式配置EmissionColor=0,0,0，保持Strength=1：应不增加发光，不因黑色而回退BaseColor。改为0,0,1后出现独立蓝色发光；BaseColor可以保持红色，不能把蓝光乘成黑色。
3. 提供一张已知不同颜色的EmissionTexture：Emitter来源仍使用显式颜色，改Texture才使用图。删除/损坏路径并重载：应告警，回显式EmissionColor；再清空EmissionColor后回到受光前BaseColor。
4. 显式空OpacityTexture并设Opacity=0.3，观察统一常量覆盖；提供有效R=0.5数据图后，改变Opacity保底不应改变当前图覆盖。坏图重载后才恢复0.3；选择线性数据图，避免错误sRGB标志。
5. 恢复只含旧Texture的配置并移除新贴图键（不是保留空键）：旧精灵形状和软边应保留。两个emitter共享同一贴图、颜色来源选Emitter时，可用各自颜色曲线区分；切换颜色来源不会意外改变覆盖或遮光输入。

记录异常时注明使用的来源选择、字段是否缺失/空值、贴图是否有效和重载操作；不要把“没有产生地面阴影”当作本材质迁移失败，L4场景投影仍未接入。
