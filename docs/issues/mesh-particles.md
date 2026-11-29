# Mesh 粒子：原生接入、可见性修复与实机验收

> 状态：**2026-11-22，Mesh `1-21-1` 在当前用户已测环境的实机验收完成。**
> 结论来自用户回报，不是 agent 运行游戏所得；不扩大为全部资产／参数组合、GPU 性能、VR 或真实引擎对象寿命均已通过。

## 1. 实机验收记录（2026-11-22）

用户原话：

> 看起来没什么问题了，把mesh粒子落档吧

承接最近的 Mesh `1-21-1` 修复及交付，将本轮 Mesh 在用户已测范围的可见性／表面画面问题闭合，并按用户要求落档。不能继续仅凭旧截图把当前状态写成“实机仍待验收”或“雕像仍不可见”。

本次没有新增截图、日志、逐项测试清单或 GPU 计时，不补造这些证据。此前的 Premultiplied PBR 斑驳保留为历史现象，不据本条总体回报推断旧透明分支已逐项复测，也不把斑驳根因归为本次修复的数组预检错误。当前已测环境的视觉验收与所有路径／场景都已验证是不同结论。

## 2. 现象、根因与处置

| 阶段 | 现象／证据 | 处置与结论边界 |
|---|---|---|
| 旧透明表面异常 | PBR 出现大片黑区和零碎强亮斑，Unlit 轮廓完整；关闭 Upscaling 或 DepthTest 仍有异常 | 实际配置当时为 Premultiplied，并未进入新 Opaque 原生路径；`Opacity=1` 不会自动切换混合模式。这些截图不能证明法线正确，也不能唯一定位某项光照输入 |
| 切为 Opaque 后不可见 | 用户确认 `alive=1`；日志先出现模型资源提交及原生 Shader 编译成功，随后报 `Native Opaque preflight unavailable: Native surface material array unavailable; transparent Mesh retained` | 原预检错误要求七类贴图数组全部非空，而常量／部分贴图材质会合法保留未使用数组为空。改按材质实际读取的 Base／Emission／Normal／Metallic／Roughness／AO selector、view 与 slice 范围校验；Opaque 不采样连续 Opacity。不补假贴图、不改成 Unlit、不取消首深度前拒绝保护 |
| `spawned=0` 的解释 | 单次 Burst 后可正常出现 `alive=1`、`spawned=0` | `spawned` 是上一模拟帧新增数，不是累计存活数；不能据此认定没有粒子或把可见性故障归为发射失败 |

现场证据见[受控观察摘录](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/site-observation.json)。更早的运行期 include 根问题单独保留在[部署排查记录](./deployment-packaging.md#1410-mesh-桥接-cs-的运行期-include-根不一致2026-11-16)，不与本次数组预检根因混合。

## 3. 实现与离线证据归属

- `1-21-0` 是 Opaque 从晚期私有前向移入 CS 原生 Lighting／八 MRT／主深度及后续消费者的基线，旧 Additive／Alpha／Premultiplied 路径保留。2377 项 Shader、final05 完整 37 项＋8 专项及各接入检查属于该基线，详细链接保留在[设计交付索引](../design/mesh-particles.md#12-当前交付与关联)。
- `1-21-1` 仅修正未使用贴图数组被误拒，保持 HLSL、64／304／272B 主布局、112B SurfaceGpu、发射排程和旧透明语义。[Release 构建](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/project-compile/run07-optional-material-arrays/result.json)成功；[AIO／prepare／addon](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/stage01/result.json)三阶段成功，自动部署 OFF。
- [独立定向回归](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/regression01/verification-result.json)：扩展生产版 129770 断言、0 失败，包含原 11 场景 30586 断言，另有 25 材质场景／208 项真实像素检查；实际 `Atlas::Build` 独立矩阵为 11 场景／382 断言。三组故障负例均编译成功后被行为断言拒绝；未引用空数组可用，引用缺失／越界仍在首深度前零提交。229 个 Shader 文件／246 条 include 边一致，复用原 SDK 字节码，不冒充完整 2377／37＋8 已为补丁重跑。
- [独立归档审计](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/archive-review01/audit-result.json)：1650 项检查、0 失败；87 个运行文件＋6 个源码快照文件的路径／CRC／字节／SHA 一致，DLL 与保留的实际构建包、Release、AIO、addon 及交付 ZIP 匹配。该审计是交付时冻结状态，不将今天更新的文档倒写进历史源码包。

离线回调的引擎资源、帧准入和部分全局状态仍有受控夹具边界；真实 Atlas 矩阵与回调矩阵不是同一个游戏资产端到端实例。本次用户回报补充的是当前已测环境的实机视觉结论，不替代上述边界说明。

## 4. 交付身份与本次落档核对

原 Mesh 修复归档见[清单](../../CommunityShaders/build/ALL/mesh-mottle-20261120/optional-material-arrays/archive01/package-result.json)；后续主 Shader 缓存修复仍使用 feature 版本 `1-21-1`，见[缓存归档清单](../../CommunityShaders/build/ALL/main-shader-cache-20261120/archive01/package-result.json)和[独立缓存排查记录](./performance.md#22-主-shader-队列仍因版本变化全量重编2026-11-20)。同一个 feature 版本不代表 DLL 哈希相同，不能要求已用缓存补丁的环境退回旧 Mesh DLL。

| 交付文件 | SHA-256 |
|---|---|
| `GPUParticles-Mesh-1-21-1-optional-materials-fix.zip` | `8492901941dc9a599b6acc0b4aac5ba15caf06fdcd7631570f0aa40c6e5b9380` |
| `GPUParticles-Mesh-1-21-1-source-fix.zip` | `13cc8ecafe57de8db08d1768e8fd777f57b4a73aa98ee3e363d46596bec040e4` |
| `GPUParticles-1-21-1-main-shader-cache-fix.zip` | `9bd70a41eed03e6868d5c76b46e5f34b56d0d6613d1af1b6cc696314738ed409` |
| `GPUParticles-1-21-1-main-shader-cache-source-fix.zip` | `a190ea11395c8a54d13d3ce927db47d823e4bef702632e77bab9e3bf22e41e65` |

2026-11-22 落档前只读核对：上述四包均保持交付 SHA；当前两个 Mesh Surface 生产 header 与定向回归冻结副本逐字节相同，feature INI 仍为 `1-21-1`。这不是对 MO2／游戏安装树的逐文件核查；本次用户没有提供实际安装 DLL 的哈希，不把总体反馈绑定成对某个 ZIP 的精确安装证明。

本轮只更新文档与项目指引，不改 C++／HLSL／INI，不重编译、升版或重打交付 ZIP，不部署、启动游戏或操作 Git 索引。历史源码包内的文档保留交付时状态，本次验收记录以工作区本文为准。

## 5. 保留边界与独立待办

- 当前已测环境的 Mesh 实机视觉验收已完成；完整 NIF／OBJ、材质、姿态、重载、恢复、多视图和 CS 消费者矩阵并未由本条回报逐项签收，G6 不扩大为全部组合通过。
- 真实 NIF Demand、线程／引擎对象／VB／IB 寿命的完整 G0 证据，以及 GPU 耗时、额外 Decal draw 成本和 VR 仍需各自证据；不以“看起来没问题”追认这些结论。
- 主 Shader 缓存补丁的首次冷编译耗时、真实热重载和性能结论单独判断，不由本次 Mesh 落档代为验收。
- [生命周期故障注入](../../CommunityShaders/build/ALL/mesh-mottle-20261120/lifecycle-review01/probe.stdout.log)另发现：`UpdateBurst` 消耗单次 Burst 后，若提交前 `bind.emit` 检查点抛异常，零 dispatch 的失败路径不会恢复该发射机会。正常准备失败可恢复，正常次帧 `alive=1/spawned=0` 也正确；此项不是本次不可见的现场原因，仍是独立待办，未混入 `1-21-1` 数组修复。其[故障模型](../../CommunityShaders/build/ALL/mesh-mottle-20261120/lifecycle-review01/verification-result.json)是生产检查点异常注入，不是复现真实驱动故障；本次视觉落档不将它标为已修。

设计与合同回链：[Mesh 粒子设计](../design/mesh-particles.md)／[CS 职责边界](../design/mesh-particles.md#11-mesh-与-cs-的职责边界)／[问题总账](./README.md)。
