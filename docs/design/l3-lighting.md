# L3 粒子受光扩展与 L3a 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans. 按任务执行并保留实际检查证据。

**Goal:** 接入 CS 现有 IBL 漫反射环境光，保持现有 Lit、Emissive、透明覆盖与方向阴影行为。

**Architecture:** L3a 替换环境光项，不把 IBL 与原 SH 环境光相加；复用 IBL 的 DALCMode、强度、饱和度与天空可见度规则。独立粒子 pass 显式绑定并恢复 IBL 资源，不继承上一个 draw 的槽位状态。L3b 集群点光另行实施，不属于本轮交付。

**Tech Stack:** C++23、D3D11、HLSL Shader Model 5、CS 1.9.0 fork、FXC、离线 D3D11 WARP 回归。

## 1. 全局约束与确认范围

- 唯一工作范围是 `D:\Documents\SSEMod\NewMod\`；不部署 MO2、不启动游戏、不读取运行期日志，`extern/` 只读。
- 2026-10-30 用户确认：本轮只实现 L3a；跟随 CS IBL 开关与场景限制；不增加每发射器 INI 键，依赖缺失或所需资源未就绪时保持原 SH＋探针路径。
- 回退后的跟踪基线：`f9a9543`，GPUParticles `1-13-4`。磁盘残余文件、旧二进制和旧测试结果不能作为实现完成的证据。用户删除的残余 IBL 探针不恢复，新增测试须针对当前实现重新设计。
- 保持既有文件行尾、资源命名和 RAII 约定；不启用 CullCS，不引入逐帧 GPU 读回、UAV 诊断或逐帧日志。
- 本文是当前 L3 范围依据；早期光照设计的历史状态以[粒子受光设计](./particle-lighting.md)开头的当前合同为准。

## 2. L3a 受光合同

### 2.1 环境项替换

```text
vanillaAmbient = Color::Ambient(max(0, GetAmbient(worldUp)))
fallbackAmbient = vanillaAmbient * probeVisibility
IBLAmbient = GetDiffuseIBLOccluded(vanillaAmbient, -worldUp, probeVisibility)
lighting = chosenAmbient + normalizedDirectional * directionalShadow
material.rgb *= lerp(1, lighting, Lit) + Emissive
material.a 不变
```

`chosenAmbient` 根据运行期 IBL 开关、当前场景可用性及实际所需输入的有效性选择。IBL 关闭或缺少必要输入时，保持 `fallbackAmbient`，不能从空 SRV 读出零后把烟雾压黑。固定世界 up，传 IBL 的采样方向为其相反方向，与延迟合成接口约定一致。

DALCMode 0/1 使用 Env＋Sky；2 使用 DALC＋Sky，只遮蔽 Sky；3 使用 DALC＋Sky，两者遮蔽。IBL 帮助函数已经处理遮蔽后，不得再次整体乘探针可见度。没有 Skylighting 时可见度为 1。室内天空项为零，资源要求应与实际会读取的项一致；有效的黑色 SH 不是资源缺失，不能以亮度非零判断就绪。

### 2.2 独立数值判据

以已完成强度／饱和度／ratio 处理后的 `Env=(0.1,0.2,0.3)`、`Sky=(0.6,0.4,0.2)`，未遮蔽 `vanillaAmbient=(0.4,0.8,1.2)`，`DALCAmount=0.5`、`visibility=0.25` 为例：

- mode 0/1：`Env + Sky * visibility = (0.25,0.30,0.35)`；两模式的 Env 生成／ratio 不同，本例只是给定其处理后结果，不能替代 ratio 测试。
- mode 2：`vanillaAmbient * DALCAmount + Sky * visibility = (0.35,0.50,0.65)`。
- mode 3：`(vanillaAmbient * DALCAmount + Sky) * visibility = (0.20,0.20,0.20)`。
- 关闭／缺输入回退：`vanillaAmbient * visibility = (0.10,0.20,0.30)`。

数值由独立公式得到，不从生产 helper 的输出反推预期。IBL 结果不再整体乘 visibility。

### 2.3 资源与时序

- IBL 非 deferred PS 接口使用 t76（Env）和 t77（Sky）；由生产者对象获取 SRV，使用现有 `ScopedPixelResourceSlot` 保存并恢复。
- 共用的 b5／b6 沿用现有显式绑定。IBL 可用性不能只判断 `loaded` 或纹理指针非空；必须核实当前生产者输入、场景限制及初始化／生产时序，防止读取未初始化或旧模式的 SH。
- 优先复用现有生产者能力；若必须新增就绪状态，应由 IBL 生产者发布，并在资源重建／源缺失／场景禁用时失效，不能由粒子消费者猜测“已生产”。有效 Enable／DALCMode 须与 b6 所用的 `GetCommonBufferData()` 快照一致（包括 ENB 覆写），不能只看原始 settings。
- IBL 投影发生在动态 cubemap 的后续更新之前，允许投影已有的有效 cube；“本帧有效 SH”不等于“cube 本帧刚更新”。IBL helper 自身已经处理其 π 因子，不能额外套方向光的归一化或对最终 IBL 再做 `Color::Ambient()`。
- Env 源的时间跳跃重置必须有单调变化的代次标记：投影记录源代次，消费时重新比对。仅检查 `resetCapture` 不足，因为同一帧 reset→capture→inference 后它可能已恢复 false，而 SH 仍来自 reset 前。普通连续捕获不使已有 SH 每帧失效；源重置／资源重建才使旧 epoch 作废。
- `IBL` 编译 define 按 feature 是否加载加入，与运行期开关分离；全部现有 PS 变体仍走同一光照实现。

## 3. L3b 设计保留（L3a 轮次不实现）

2026-10-30 L3a 实机验收后，用户已另行授权开始 L3b；新的范围、策略与实施状态见 [L3b 点光设计](./l3b-point-lighting.md)。以下保留 L3a 轮次形成的边界。

LLF 提供 t35 lights、t36 lightList、t37 lightGrid。候选路径是在粒子中心求视空间深度与投影 UV，读取对应集群并累加点光；不能混用片元 UV 与粒子中心距离。相机相对位置必须与 LLF 建光表时使用的眼睛位置一致。

点光颜色走 `Color::PointLight`、Linear 标志、light.fade 和 `Color::VanillaNormalization()`；ISL 可用时复用其距离衰减。保持无相机相关球形 N·L。

必须先解决以下边界，才能声称 L3b 完成：

1. `IsLightIgnored()` 的 b3 RoomIndex／ShadowBitMask 属于几何 draw，不能套用给一整个跨发射器粒子组；需要粒子位置正确的房间归属。
2. 点光阴影必须在粒子位置取值，不能借背景表面的屏幕空间阴影。跳过所有阴影光或 PortalStrict 光只能称受限版本，不是完整接入。
3. PS 内按中心计算仍是逐片元执行，需以实测决定是否迁到逐粒子求光；不承诺未测量的性能。

范围外：F3 粒子照亮场景、L4 粒子投射阴影、T2 运动矢量、T5 屏幕空间反弹光、镜面 IBL、raymarch 体积渲染。

## 4. 实施步骤

### Task 1：重新建立回归（先红后绿）

- [x] 检查当前跟踪的 lighting probe 与 runner，复用其实际生产 HLSL include 和 WARP 执行方式，不复用残余结果。
- [x] 先增加非零且有方向性的 Env／Sky SH 用例，调用生产 gather；CPU 独立 oracle 按 DALCMode 0–3 算预期，不用同一 helper 互证。
- [x] 覆盖关闭、输入缺失、有效全黑输入、室内、可见度、相机位置变化、Lit=0、Emissive 和 alpha 不变。
- [x] 在生产实现之前运行，记录 IBL 未接入导致的行为失败；不得以缺文件或编译错误代替行为失败。

### Task 2：接入 IBL

- [x] 在 `ParticleLighting.hlsli` 接入 IBL include、环境选择与一次性遮蔽，保持非 IBL 路径结果。
- [x] 在 `GPUParticles.cpp` 增加 IBL define、生产者 SRV 获取及 t76/t77 RAII 绑定；必要时在 `IBL.h/.cpp` 发布生产就绪状态。
- [x] 保持 CPU／HLSL 数据布局一致；若需要新状态字段必须有布局检查，不把每发射器状态复制到粒子结构。
- [x] 重跑回归获得真实 GPU 数值通过，检查错误路径和资源恢复。

### Task 3：门禁与交付

- [x] `tools/cs-check-shaders.bat` 增加 IBL、IBL＋Skylighting 及完整 define／预乘／probe 组合；读取日志中全部 EXIT 项，不依赖脚本退出码。
- [x] 运行相关回归及主 C++ 构建，读取 `TASK_BUILD_EXIT`；独立审查降级、布局、时序与资源生命周期。
- [x] 运行 `tools/cs-prepare-shaders.bat`，比较工作区与 aio 实际 shader 内容。
- [x] 更新本文实际状态与验收记录，不把离线通过写成实机验收通过；不自动提交、不部署。

## 5. 可判定的验收标准

- **AC-1 环境替换：** 非零 Env／Sky SH 的四种 DALCMode 输出符合独立公式，无旧 SH 额外相加；具有方向性的输入证明使用固定的 `-worldUp`。
- **AC-2 遮蔽：** 可见度为 0、部分可见及 1 时，mode 0–2 仅按上游规则影响 Sky，mode 3 影响 DALC＋Sky，不重复遮蔽。
- **AC-3 回退：** IBL 关闭、场景禁用、所需资源未就绪时保持当前 SH＋探针结果；有效黑色输入仍算就绪，不错误回退。
- **AC-4 材质不变式：** Lit=0 时 IBL 不改变颜色，Emissive 行为不变；受光不改变 alpha，现有淡出／雾／混合路径不变。
- **AC-5 相机稳定：** 固定粒子／光照输入，改变相机位置与像素坐标，IBL 环境项不变；不引入相机朝向法线。
- **AC-6 接入安全：** t76／t77 显式绑定并还原；不读上次几何 draw 的残留；无新增每帧同步回读。
- **AC-7 离线门禁：** C++ 构建成功、全部 shader EXIT 为 0、回归通过且 shader 打包内容与当前源码一致。实机结果另记。

## 6. 实机验证（用户执行）

1. 使用现有 Lit=1、Emissive=0 的非纯加法烟雾，在室外切换 CS IBL：开启时环境色随 IBL 设置响应，关闭时回到原 SH，不出现整团突然黑掉或双倍增亮。
2. 调整 IBL Env／Sky 强度和 DALCMode 0–3，在露天与遮蔽位置比较：表现符合各模式，不出现重复压暗；室内禁用条件生效时走原路径。
3. 固定粒子位置，抬头／低头／左右旋转相机：不出现由相机姿态驱动的明暗分界。
4. Lit=0 和带 Emissive 的现有发射器外观与原行为一致，透明覆盖、软粒子与雾边缘保持。
5. 本轮不期待火把／点光对粒子产生新影响；那是仍未实施的 L3b。

## 7. 当前状态

L3a 已实现；主 C++ 构建、11 组离线回归及 24 项 FXC 退出项全部通过，shader 已刷新进 aio 并与源码哈希一致。独立复审的 reset 代次阻断已闭合。检查证据与覆盖限制见 [L3a 接入记录](../issues/l3a-ibl.md)。2026-10-30 用户实机回报“粒子正确接受ibl光照，无异常”，L3a 已验收完成，见[实机记录](../issues/l3a-ibl.md#7-实机验收2026-10-30)。该回报不扩称为逐项执行全部边界测试或性能量化；后续 L3b 已于 2026-11-03 经用户实机确认并授权落档，当前已测环境验收完成，见 [L3b 设计](./l3b-point-lighting.md)与[实机验收记录](../issues/l3b-point-shadows.md#12-实机验收2026-11-03)。
