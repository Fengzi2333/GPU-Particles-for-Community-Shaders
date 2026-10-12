# 旧章节号 → 新路径 对照表

> 源码注释与旧文档里有 93+ 处形如 `docs/PLAN.md section N` / `docs/particle-emission-pool.md section N` 的引用。
> 本表把它们映射到拆分后的新路径。
>
> **命名空间**：`PLAN-N` = 原 `PLAN.md §N`；`EMIT-N` = 原 `particle-emission-pool.md §N`
> （两个文件**都有** §12–§17，必须带前缀区分）。
> 拆分后 `PLAN.md` / `particle-emission-pool.md` **保留同名同号的存根标题**，旧链接仍可命中，再由存根跳到新文档。

## PLAN-N

| 旧引用 | 新位置 |
|---|---|
| `PLAN.md §0` 项目目标 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §1` 目录结构 | [`reference/environment.md`](./reference/environment.md) |
| `PLAN.md §1.1` 目录与 extern 只读约定 | [`reference/environment.md`](./reference/environment.md) |
| `PLAN.md §2` 核心结论速览 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §3` 背景 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §4` CS 架构调研 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §5` 技术方案 | [`design/tech-design.md`](./design/tech-design.md) |
| `PLAN.md §6` 关键技术决策点 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §7` 分阶段实施计划 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §8` extern 依赖清单 | [`reference/environment.md`](./reference/environment.md) |
| `PLAN.md §9` 已定决策 / 待办 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §10` MVP 骨架蓝图 | [`design/mvp-blueprint.md`](./design/mvp-blueprint.md) |
| `PLAN.md §11` 环境备注 | [`reference/environment.md`](./reference/environment.md) |
| `PLAN.md §12` shader 编译失败 | [`issues/deployment-packaging.md`](./issues/deployment-packaging.md) |
| `PLAN.md §13` 打包形态 addon | [`issues/deployment-packaging.md`](./issues/deployment-packaging.md) |
| `PLAN.md §14` 问题总账 | [`issues/README.md`](./issues/README.md) |
| `PLAN.md §14.1–14.6` | [`issues/deployment-packaging.md`](./issues/deployment-packaging.md) |
| `PLAN.md §14.9` 全黑 | [`issues/deferred-state-backup.md`](./issues/deferred-state-backup.md) |
| `PLAN.md §15` 工作边界 | [`PLAN.md`](./PLAN.md) |
| `PLAN.md §16` 方向 A 功能完善 | [`design/appearance-features.md`](./design/appearance-features.md) |
| `PLAN.md §17` 性能问题记录 | [`issues/performance.md`](./issues/performance.md) |
| `PLAN.md §18.1` 版本基线 | [`reference/environment.md`](./reference/environment.md) |
| `PLAN.md §18.2` 全黑结论 | [`issues/deferred-state-backup.md`](./issues/deferred-state-backup.md) |
| `PLAN.md §19` 性能根因 | [`issues/performance.md`](./issues/performance.md) |
| `PLAN.md §20` 视锥剔除 | [`design/culling-indirect.md`](./design/culling-indirect.md) |
| `PLAN.md §21` ParticleCapacity | [`issues/emission-pool.md`](./issues/emission-pool.md) |
| `PLAN.md §22`–§31 | [`issues/camera-space-saga.md`](./issues/camera-space-saga.md) |
| `PLAN.md §32`–§34 | [`issues/emission-pool.md`](./issues/emission-pool.md) |
| `PLAN.md §35`–§36 | [`issues/soft-particles-depth.md`](./issues/soft-particles-depth.md) |
| `PLAN.md §37` | [`issues/emission-pool.md`](./issues/emission-pool.md) |
| `PLAN.md §38` | [`issues/debug-probes.md`](./issues/debug-probes.md) |

## EMIT-N

| 旧引用 | 新位置 |
|---|---|
| `particle-emission-pool.md §0`–§14 | [`design/emission-pool.md`](./design/emission-pool.md) |
| `particle-emission-pool.md §12`–§15 | [`issues/emission-pool.md`](./issues/emission-pool.md) |
| `particle-emission-pool.md §16` | [`issues/soft-particles-depth.md`](./issues/soft-particles-depth.md) |
| `particle-emission-pool.md §17` / §17.9 / §17.11 | [`issues/debug-probes.md`](./issues/debug-probes.md) |
| `particle-emission-pool.md §17.10` | [`reference/deployed-paths.md`](./reference/deployed-paths.md) |

## 读写规则

- 源码注释**本次不改**；旧路径 + 旧章节号继续有效（靠存根）。
- 后续若要改源码注释，按本表把 `docs/<file> section N` 替换为 `docs/<新路径>#<锚点>`。
