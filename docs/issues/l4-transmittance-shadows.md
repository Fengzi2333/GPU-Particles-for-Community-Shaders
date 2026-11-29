# L4 体积透射阴影：排查与实机视觉验收

> 状态：**2026-11-11，当前用户已测环境的阴影视觉验收完成。**
> 此结论来自用户实机回报，不是 agent 运行游戏所得；不扩大为 GPU 性能、VR、所有场景或全部恢复路径已通过。

## 1. 实机验收记录（2026-11-11）

用户原话：

> 这次的阴影效果完全正确，可以落档了，另外现在git的索引恢复了

据此将本轮 L4 阴影在当前已测环境的视觉问题闭合。2026-11-10 曾观察到的准星附近多边形直边属于先前排查记录，不再据旧截图将当前已测环境标成“仍未验收”。本次没有新增截图、捕获、逐项操作清单或 GPU 计时，不补造这些证据。

“视觉正确”不等于证明接口重构本身产生了新的软阴影算法；也不表示体积消光已被 CS 的不透明深度阴影替代。当前仍是 L4 生产 τ，CS 公共受光链路按显式入口消费 T。

## 2. 现象、已确认机制与处置

| 阶段 | 现象与证据 | 处置及结论边界 |
|---|---|---|
| 无阴影 | 小容量 VS/GS Stream Output 观测到有效槽，而 PS 诊断观测为 0；原始 scratch/prefix 全零 | GS→PS identity 改为数值 float4 独占完整寄存器后，用户确认阴影恢复，实际场转为非零。保留该修复；未据此证明原共享布局违反规范或定位到具体驱动根因 |
| 方块／硬直边 | 公共查询的 nearest XY 有固定阶跃；非嵌套级联存在 near-only 区，旧逻辑绕过退场，覆盖退出时非中性 T 硬跳到 1。真实生产→前缀→消费的离线案例分别复现 | 改为 texel-center 四邻点未提前 cap 的 τ 双线性重建，最后一次 exp；近远级联分别按固定 4 XY texel／1 depth bin 向中性退场。不扩域、不加纹理预算；这些机制证据不等于截图逐像素唯一归因 |
| 数值端点 | 满权重 lerp 对 τ50／cap80 的极小 T 发生抵消，真实 consumer 六例输出 0，而 raw Query 非零 | 满权重直接返回原 T；六例及移除保护的 mutant 均有真实 RED/GREEN，保留 cap80 |
| 临时寄存器压力 | 同一 1024 线程 engine root：旧基线 8 temps；数组候选 9 temps 加四个 indexableTemp 声明并新增 X4714 | tap 局部数组改为显式初始化 float4。8 个 compute 变体均为 11 temps、无 indexableTemp、零诊断。数值读回与数组版逐字节一致；不等于硬件性能无回归 |
| CS 复用收敛 | CS VSM 存深度矩，天气云影存云层数据，不能替代局部体积前方 τ；太阳矩阵已来自 CS/引擎 | 在 ShadowSampling 增加显式 T-only／World×T／Lighting×T 入口，迁移 8 个 shader。旧 native-only 入口、散射权重及 EHF 已接受的时间降噪保持；这是行为不变接口重构，不单独宣称修复硬边 |

## 3. 最近交付与身份核对

本次落档关联最近完成的 CS 公共阴影入口收敛及此前透射场连续性修复。feature 配置仍为 `1-18-0`，本次不修改版本、代码或运行资产。

2026-11-11 落档前只读核对：当前 8 项消费源码与 17 项生产／查询／绑定／散射保护源码，**25/25 均与最近候选冻结清单一致**；最近三包的 SHA-256 也与交付时一致。未检查 MO2、游戏目录或实际安装树，不能把工作区身份核对当作实机安装逐字节核验。

最近交付位于本地 [release01](../../CommunityShaders/build/ALL/l4-cs-reuse-20261110/release01/)：

| 文件 | SHA-256 |
|---|---|
| `GPUParticles-L4-CS-shadow-reuse-CANDIDATE-delta.zip` | `a3801ce3c5c02d33950824008dd8c1432fd85d3a0a935c3d1215adc6645740b3` |
| `GPUParticles-L4-CS-shadow-reuse-ROLLBACK.zip` | `a0dd6cf699e8445892273268585ba3354b70312d5fd93e14da619236e42a5e6a` |
| `GPUParticles-L4-CS-shadow-reuse-source-evidence.zip` | `cc4c732e7389556cee1c77b77b97820d65b0d1f8980612d2ed2ca9ce160431c2` |

运行差异包仅包含 8 个 shader 和校验清单，无 DLL；还原包仅撤销本轮接口重构。源码证据包是依赖原工作区的 delta，不是独立完整 fork。构建目录中的证据可能随 build 清理而消失，本记录保留身份摘要，不承诺本地链接永久存在。

## 4. 离线证据与门禁边界

最近一轮 CS 复用收敛已封存：

- 19 对 baseline/candidate 观测输出一致，包含 14 个完整材质 PS main 夹具；6 组增强公共 API 实际资源检查通过。
- 13 个语义 mutant 编译成功、生成不同 DXBC，并被实际数值断言拒绝；独立宿主复跑及 1241 项证据工件哈希核验完成。
- 234 项真实 FXC 编译全部退出 0；217 条历史 X4000 逐根无增量，无新增公共查询诊断或 X4714。私有夹具既有 X3577／X4000 另在实现摘要披露，不称零诊断。
- 4 个 producer 与 37 个未改散射根 DXBC 逐位一致。另 12 个间接变化的消费根中，3 个 DXBC 变化，按批准合同以数值等价核验，不要求所有消费者字节码相同。
- 旧包装脚本把 49 个 scattering 条目全部要求 DXBC 相同，因过严聚合检查失败；原失败保留，由正确分类的后处理及独立审查闭合，没有伪造编译成功或削弱 producer 保护。
- 8 文件 AIO 精确副本、三包 CRC／SHA、原 DLL、体积查询和先前交付包保护均已核验。Spec／Quality 独立审查通过。

主要本地证据：

- [实现摘要](../../CommunityShaders/build/ALL/l4-cs-reuse-20261110/implementation/summary.json)
- [最终分类编译复核](../../CommunityShaders/build/ALL/l4-cs-reuse-20261110/consumer-compile01/final-postcheck.json)
- [独立最终审查](../../CommunityShaders/build/ALL/l4-cs-reuse-20261110/review/final-review.json)
- [此前连续性修复的交付记录](../../CommunityShaders/build/ALL/l4-zero-field/block-fix-20261110/vector-final-release.json)

2026-11-10 对标准 build／prepare 的“Git 索引损坏受阻”记录是历史事实；当时采用私有 FXC 与精确 AIO 复制，**不能因索引后来恢复而追认为历史标准门禁通过**。

## 5. Git 索引恢复（2026-11-11）

用户回报索引已恢复。agent 随后只读执行 `git status --short --untracked-files=no` 成功；普通调用出现 `Empty last update token` 警告，使用仅作用于该命令的 `git -c core.fsmonitor=false status --short --untracked-files=no` 再次核对，退出 0、无输出。分支为 `master`，文档改动前 HEAD 为 `1d0e34c`。

结论限定为：**Git 索引当前可正常读取；落档前已跟踪文件没有待提交变更**。未以该命令检查未跟踪文件，未修改 fsmonitor 配置，未修复／重建索引，未提交或推送。

索引损坏不再作为当前已知的门禁阻塞。后续需要构建时应优先恢复使用项目标准包装脚本；本次仅文档落档，未重新执行 configure、DLL 构建、全量 shader 或标准 prepare，不增加任何新的标准构建通过结论。

## 6. 仍保留的边界

- 验收仅覆盖当前用户已测环境的阴影视觉效果，不扩为所有场景、所有天气／视图、VR 或完整恢复链通过。
- 未提供新的分 pass GPU 计时，不登记硬件性能／预算驻留峰值已验收。
- 32 层的层内近似、有限覆盖、外带退场减弱阴影及域外不恢复的设计边界仍保留；不声称真实太阳面积半影、任意接收点精确积分或完整体积自阴影已实现。
- EHF 正常时间降噪及动态遮光可能拖尾的已接受约定不变。
- 不把 L4 T 隐式加入旧 `GetWorldShadow()`；不降级成不透明代理，不启用已停用 Cull，不扩展 F3。

相关规范：[L4 设计](../design/l4-translucent-shadowing.md)、[透射场生产](../design/l4-transmittance-production-plan.md)、[消费与 CS 公共入口](../design/l4-transmittance-consumption-plan.md)。
