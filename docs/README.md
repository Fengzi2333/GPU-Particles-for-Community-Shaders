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
| [mvp-blueprint.md](./design/mvp-blueprint.md) | MVP 骨架蓝图（原 `PLAN §10`） |
| [emission-pool.md](./design/emission-pool.md) | 发射子系统与全局粒子池设计 D1/D2/D4/D5/D6/D7/D8（原 `particle-emission-pool §0–§11`） |
| [appearance-features.md](./design/appearance-features.md) | 方向 A：贴图 / 软粒子 / 颜色·尺寸曲线（原 `PLAN §16`） |
| [emitter-shapes.md](./design/emitter-shapes.md) | 每发射器贴图（**一张 `Texture2DArray`**）+ 数据驱动形状（Sphere / Box / Cone / Cylinder / PointCloud，Volume·Surface 可组合） |
| [depth-sorting.md](./design/depth-sorting.md) | 深度排序与 `Alpha` 混合（按相机距离分桶的 D3D11 计数排序；**每渲染组**一份，跨发射器全局排序**临时停用**，当前为每发射器排序） |
| [culling-indirect.md](./design/culling-indirect.md) | 视锥剔除 + `DrawInstancedIndirect`（原 `PLAN §20`） |
| [particle-lighting.md](./design/particle-lighting.md) | 当前粒子接收光照 / 阴影与 `Emissive` 自发光：**1-13-4 已完成并于 2026-10-29 用户实机验收**；L3a IBL 于 2026-10-30 实机验收完成，L3b 集群点光及局部阴影于 2026-11-03 在当前已测环境实机验收完成；L4 粒子投射阴影等仍未实现 |
| [particle-material-inputs.md](./design/particle-material-inputs.md) | 统一材质输入1-15-1：贴图或保底、BaseColor/发光色独立来源切换、多DDS、覆盖与光学厚度分离；[离线检查已完成，实机待用户](./design/particle-material-inputs-plan.md#8-本次迁移结果与检查边界) |
| [particle-frame-lifecycle.md](./design/particle-frame-lifecycle.md) | 粒子核心帧生命周期 1-16-4：唯一更新、早期状态发布、帧号/世代/来源和晚期消费；29 组离线回归通过，2026-11-05 用户实机回报通过；不是 L4 专用，不实现 L4/F3；[实施计划](./design/particle-frame-lifecycle-plan.md) |
| [l4-translucent-shadowing.md](./design/l4-translucent-shadowing.md) | L4 半透明遮光设计：[阶段B生产原型](./design/l4-transmittance-production-plan.md)1-17-0已交付，离线门禁通过，用户确认Off/室外诊断和receiver端点反应；GPU耗时及部分恢复链待测。用户已批准并执行[阶段C全材质与粒子双端消费](./design/l4-transmittance-consumption-plan.md)，当前实现公共消费接口，尚无阶段C运行包；不做F3 |
| [l3-lighting.md](./design/l3-lighting.md) | L3a IBL 已于 2026-10-30 用户实机验收完成；L3b 于 2026-11-03 在当前已测环境验收完成 |
| [l3b-point-lighting.md](./design/l3b-point-lighting.md) | L3b 集群点光及局部阴影已于 2026-11-03 实机验收落档；合同、历史离线证据与覆盖边界 |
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
