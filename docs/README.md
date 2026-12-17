# docs 文档中心

> **入口**：先读 [`PLAN.md`](./PLAN.md)（项目总纲），再按需进入下面子文档。
> 旧「`PLAN.md` §N」「`particle-emission-pool.md` §N」引用 → 新路径对照见 [`SECTION_INDEX.md`](./SECTION_INDEX.md)。
> 目录重构的计划与进度见 [`REFACTOR-PLAN.md`](./REFACTOR-PLAN.md)。

本项目文档按**生命周期**分四层组织，每份文档只讲一个主题：

| 层 | 目录 / 文件 | 回答的问题 | 写作纪律 |
|---|---|---|---|
| 总纲 | [`PLAN.md`](./PLAN.md) | 做什么、不做什么、怎么分期、边界在哪 | 只放**稳定结论**；细化内容一律链接子文档 |
| 设计 | [`design/`](./design/) | 系统**应该**怎么工作 | 只写规范与原理；**不写**排错日记，相关故障只留一行链接 |
| 速查 | [`reference/`](./reference/) | 事实基线是什么 | 只查不改（CS 对照 / 部署路径 / 环境） |
| 排查 | [`issues/`](./issues/README.md) | 发生过什么、怎么修的 | 记录现象 / 根因 / 处置 / 证据；末尾回链设计 |

## design/ —— 设计（该怎么造）

| 文档 | 主题 |
|---|---|
| [tech-design.md](./design/tech-design.md) | 总体技术方案：5 阶段流水线 / 两级数据 / 渲染与接驳（原 `PLAN §5` 独立版） |
| [runtime-control-plane.md](./design/runtime-control-plane.md) | 运行期实例化内核与「一核三层」控制面（`1-36-0` 已实现并完成当前已测环境实机验收；`1-50-0` 新增 Tier-1 稀缺槽位统一准入/空间抢占、四态正交溢出、`maxQuota`、代次防空转与自愈，待实机验证；**`§11` Batch 1（`1-64-0`）与 Batch 2（`1-65-0`）均已完成当前已测环境实机验收**，Deferred 明确暂缓）：两级 Slab 池、动态图集、合批快路径、Layer 1 `Bindings/*.json` / Layer 2 C++ SKSE API / Layer 3 托管 Papyrus 薄触发器 |
| [surface-bounce.md](./design/surface-bounce.md) | 世界空间表面反弹：复用原生碰撞查询、有界 opt-in 批次、沿用 GPU 渲染和实机验收 |
| [mvp-blueprint.md](./design/mvp-blueprint.md) | MVP 骨架蓝图（原 `PLAN §10`） |
| [emission-pool.md](./design/emission-pool.md) | 发射子系统与全局粒子池设计 D1/D2/D4/D5/D6/D7/D8（原 `particle-emission-pool §0–§11`） |
| [appearance-features.md](./design/appearance-features.md) | 方向 A：贴图 / 软粒子 / 颜色·尺寸曲线（原 `PLAN §16`） |
| [emitter-shapes.md](./design/emitter-shapes.md) | 每发射器贴图（**一张 `Texture2DArray`**）+ 数据驱动形状（Sphere / Box / Cone / Cylinder / PointCloud，Volume·Surface 可组合） |
| [mesh-emission.md](./design/mesh-emission.md) | Mesh 发射形状（`ShapeType::Mesh`）：`1-34-0` 已于 2026-11-29 完成当前已测环境实机视觉验收并落档，见[实机记录](./issues/mesh-emission.md)；支持离线 `.nif`/`.obj` 与场景推模式 `VS Stream-Out`（Static/Skinned）、空间半径平滑法线场、离屏刚体/静态分批缓存、1P 世界眼位对齐与 `SpawnRateArea` 面积比例发射；4 项 Phase 2 拓展项已登记；VR 与全压测矩阵不扩验 |
| [depth-sorting.md](./design/depth-sorting.md) | 深度排序与 `Alpha` 混合：按相机径向距离分桶的 D3D11 计数排序，每 blend×depth 渲染组共享列表与直方图、跨发射器交错；[Ribbon 段](./design/ribbon.md#7-材质受光与透明组)与旧粒子/Cross 同组排序 |
| [unified-blend-sorting.md](./design/unified-blend-sorting.md) | 跨混合模式统一深度排序（**阶段 1 `1-37-0` 与阶段 2 `1-38-0` 均已于 2026-12-03 完成当前已测环境实机视觉验收并落档**）：单 `ONE/INV_SRC_ALPHA` 混合态 + 连续 `additivity ∈ [0,1]`、`VisiblePrimitive` 逐平面入池（零 `planeBudget` 膨胀与同粒子邻桶防互闪），同步修复 `OnSceneMeshDrawIndexed` 误清排序着色器；保留动态实例入组、`Cross+Ribbon+Mesh` 同组画面、TAA 矩阵、密集爆炸热桶性能、L4 实机对照、`0 < additivity < 1` 与 VR 未扩验 |
| [unified-instance-pipeline.md](./design/unified-instance-pipeline.md) | 统一实例数据接口与表驱动合批主干（**U1 `1-39-0` ~ U5 `1-57-0` 已全部完成并于 2026-12-13 实机验收落档**）：统一 `instanceId`、64 槽页粒度 `SlabMetaTable`、全局四相位合批、`ResolvedInstanceFrame` + `BackendPlan` 三段式事务、独立同级 CPU Contact 后端、`dedicatedSlots` 特化发射及彻底退役 `AdvanceParticles()` |
| [particle-dynamics-and-spaces.md](./design/particle-dynamics-and-spaces.md) | 粒子动力学、运动学与坐标空间演进设计（**`P0a ~ P5`（`1-58-0 ~ 1-70-0`）均已完成当前已测环境实机验收落档**）：三层物理归属（世界环境场 / 发射器喷嘴 / 粒子个体）、解除 `Gravity` 旋转、`Drag` / `AxialAccel` / 解析五次 Curl Noise `Turbulence`、`NodeDelta` 运动学速度源、`[Shape]` 姿态解耦、`SimulationSpace = World \| Local`、按需半分辨率 GPU `Depth` 碰撞、统一 `poseDiscontinuous` 门控、爆发点扩散、全局风场与 P5 世界空间差分跟随（`HostFollow`） |
| [cross-billboard.md](./design/cross-billboard.md) | Cross-billboard 候选已实现：可配置平面/完整姿态/旋转、32B Cross 辅助状态、保持64B主粒子与共享径向排序；2026-11-11 离线门禁及独立审查通过，实机/性能/VR待用户 |
| [ribbon.md](./design/ribbon.md) | Ribbon 1-19-0 候选已实现：源历史/模拟粒子连带、可靠身份/断带、共享端点、Tile/曲线、统一段排序与局部受光；64B主粒子不变，不参与L4密度生产。2026-11-12 离线门禁和独立审查完成；实机/性能/VR待用户 |
| [mesh-particles.md](./design/mesh-particles.md) | Mesh `1-21-1` 已于2026-11-22完成当前用户已测环境实机视觉验收并落档，见[实机记录](./issues/mesh-particles.md)；NIF＋OBJ、PBR＋Unlit，Opaque接入Lighting／八MRT／主深度与CS后续消费，预算及旧透明保留。各版本离线门禁／交付身份分别保留，不冒称本次重跑；完整G0／G6矩阵、真实引擎寿命、GPU性能及VR不扩验 |
| [culling-indirect.md](./design/culling-indirect.md) | 视锥剔除 + `DrawInstancedIndirect`（原 `PLAN §20`） |
| [particle-lighting.md](./design/particle-lighting.md) | 当前粒子接收光照 / 阴影与 `Emissive` 自发光：**1-13-4 已完成并于 2026-10-29 用户实机验收**；L3a IBL 于 2026-10-30 实机验收完成，L3b 集群点光及局部阴影于 2026-11-03 在当前已测环境实机验收完成；L4 已独立实现，并于 2026-11-11 获用户确认当前已测环境阴影视觉正确，见[实机记录](./issues/l4-transmittance-shadows.md)；不扩为性能/VR已验收 |
| [particle-material-inputs.md](./design/particle-material-inputs.md) | 统一材质输入1-15-1：贴图或保底、BaseColor/发光色独立来源切换、多DDS、覆盖与光学厚度分离；[离线检查已完成，实机待用户](./design/particle-material-inputs-plan.md#8-本次迁移结果与检查边界) |
| [particle-frame-lifecycle.md](./design/particle-frame-lifecycle.md) | 粒子核心帧生命周期 1-16-4：唯一更新、早期状态发布、帧号/世代/来源和晚期消费；29 组离线回归通过，2026-11-05 用户实机回报通过；不是 L4 专用，不实现 L4/F3；[实施计划](./design/particle-frame-lifecycle-plan.md) |
| [l4-translucent-shadowing.md](./design/l4-translucent-shadowing.md) | L4 半透明遮光：[生产](./design/l4-transmittance-production-plan.md)、[全材质与粒子消费及 CS 公共入口](./design/l4-transmittance-consumption-plan.md)均已实现；2026-11-11 用户确认当前已测环境阴影视觉正确并授权落档，见[实机记录](./issues/l4-transmittance-shadows.md)。GPU性能/VR及未逐项回报的恢复链仍不扩验；不做F3 |
| [l3-lighting.md](./design/l3-lighting.md) | L3a IBL 已于 2026-10-30 用户实机验收完成；L3b 于 2026-11-03 在当前已测环境验收完成 |
| [l3b-point-lighting.md](./design/l3b-point-lighting.md) | L3b 集群点光及局部阴影已于 2026-11-03 实机验收落档；合同、历史离线证据与覆盖边界 |
| [particle-scene-lighting.md](./design/particle-scene-lighting.md) | F3 粒子照亮环境（`1-26-0`/`1-26-1` 注入 + `1-51-0`/`1-52-0` 全 6 形态接收收编与 3D 代理 Phase 1 均已实机验收落档） |
| [particle-light-proxy-architecture.md](./design/particle-light-proxy-architecture.md) | F3 扩展四层架构（**Phase 1 `1-52-0`、Step C `1-53-0` ~ `1-53-2` 与 `§6` 补丁 A/B（`1-71-0`）均已完成当前已测环境实机验收落档**）：光源通道掩码契约、数据面解耦 `PrepareFrozenPointInputs`、双桶视锥 3D 代理、时域重投影平滑、`LocalLightAtlas3D` 与单通道隔离调试视图 |
| [particle-lighting-architecture.md](./design/particle-lighting-architecture.md) | 整个粒子受光五层架构；真实 include 后端与失败重试门禁已补齐，修复包随 L3b 在当前已测环境实机验收闭合 |
| [lighting-parameter-audit.md](./design/lighting-parameter-audit.md) | 光照 / 阴影参数审计与诊断历史；当前以末尾 1-13-4 阴影采样稳定合同为准，相关能力已实机验收 |

## reference/ —— 速查（事实基线）

| 文档 | 主题 |
|---|---|
| [CS-feature-map.md](./reference/CS-feature-map.md) | CommunityShaders 能力对照表（复用 / 改写 / 自研） |
| [deployed-paths.md](./reference/deployed-paths.md) | 三份树 / 拷贝清单 / 哈希核对 |
| [environment.md](./reference/environment.md) | 目录约定 / 工具链 / extern 依赖 / 版本基线（原 `PLAN §1`、§1.1、§8、§11、§18.1） |

## issues/ —— 排查记录（发生了什么）

见 [issues/README.md](./issues/README.md)（问题总账索引）。

---

## 维护约定

1. 新增细化内容 → 进对应子文档，不在 `PLAN.md` 里展开。
2. 跨文档引用一律用**相对 Markdown 链接**，不写「见 §N」纯文本。
3. 旧引用（含源码注释 93 处 `docs/.../PLAN.md section N`）靠 [`SECTION_INDEX.md`](./SECTION_INDEX.md) + 原文件存根兜底。
