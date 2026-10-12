# 问题总账（Issues）

> 📚 [文档中心](../README.md) > issues/ > 本文件
>
> 本目录是「**发生了什么 / 怎么修的**」记录层。设计文档只讲「应该怎么工作」，两者不混。
> 索引自原 `PLAN.md §14 问题总账` 汇总，并补上后续的排查记录。
> 相关设计见 [`design/`](../design/)（原 `PLAN §5` / `particle-emission-pool`）。

## 按主题分册

| 分册 | 主题 | 原出处 |
|---|---|---|
| [deployment-packaging.md](./deployment-packaging.md) | 部署 / 打包 / 「只挂 DLL」类 | `PLAN §12`、`§13`、`§14.1–14.6` |
| [deferred-state-backup.md](./deferred-state-backup.md) | 渲染状态备份 / 场景全黑 | `PLAN §14.9`、`§18.2` |
| [performance.md](./performance.md) | 性能归因与修复 | `PLAN §17`、`§19` |
| [camera-space-saga.md](./camera-space-saga.md) | 相机 / 坐标空间 / FollowPlayer 长链 | `PLAN §22–§31` + **§39**（粒子 pass 视图变换定位，进行中） |
| [emission-pool.md](./emission-pool.md) | 发射 / 粒子池 / 多发射器 / 容量 | `PLAN §21`、`§32–§34`、`§37` + `EMIT §12–§15` |
| [soft-particles-depth.md](./soft-particles-depth.md) | 软粒子 / 深度遮挡 | `PLAN §35`、`§36` + `EMIT §16` |
| [debug-probes.md](./debug-probes.md) | 探针 / 面板读数 / 干预式投影 | `PLAN §38` + `EMIT §17`、`§17.9`、`§17.11` |

## 原 `PLAN §14` 六条坑（一句话索引）

| # | 现象 | 分册 |
|---|---|---|
| 14.1 | 游戏内所有 feature 被禁用 + 核心 shader 报 `does not exist`（**只挂了 DLL，没挂 CS 数据包**） | [deployment-packaging.md](./deployment-packaging.md#141-游戏内所有-feature-被禁用--核心-shader-报-does-not-exist) |
| 14.2 | 「能否像 SKSE 插件那样做成独立 feature DLL？」→ **不能**（feature 硬编码进 `CommunityShaders.dll`） | [deployment-packaging.md](./deployment-packaging.md#142-能不能像-skse-插件那样做成独立-feature-dll) |
| 14.3 | 用「完整 CS AIO」覆盖是错的形态，应为「增量 addon」 | [deployment-packaging.md](./deployment-packaging.md#143-用完整-cs-aio-覆盖是错的形态应为增量-addon) |
| 14.4 | `extern\` 一度被写入 feature 代码与 `build/`（已还原） | [deployment-packaging.md](./deployment-packaging.md#144-extern-一度被写入-feature-代码与-build已还原) |
| 14.5 | 构建环境：submodule / 嵌套 submodule / vcpkg / CMake 版本 | [deployment-packaging.md](./deployment-packaging.md#145-构建环境submodule--嵌套-submodule--vcpkg--cmake-版本) |
| 14.6 | 构建产物的位置反复（`Dev-Fast` 清空 `dist/`） | [deployment-packaging.md](./deployment-packaging.md#146-构建产物的位置反复) |

> 其余分册的完整现象 / 根因 / 处置见各自文件。

## 时间线

| 日期 | 事件 | 分册 |
|---|---|---|
| 2026-09-28 | shader 编译失败（只挂 DLL）；打包改为 addon；问题总账建档 | [deployment-packaging.md](./deployment-packaging.md) |
| 2026-09-29 | 方向 A 功能完善；性能问题记录；版本基线与「全黑」结论 | [performance.md](./performance.md) / [deferred-state-backup.md](./deferred-state-backup.md) |
| 2026-09-30 | 性能根因（每帧 `Reset()` 重建 + 重编译）；视锥剔除 + 间接绘制落地 | [performance.md](./performance.md) |
| 2026-10-01 | `ParticleCapacity` 可配置；`FollowPlayer` 系列；停用 CullCS | [emission-pool.md](./emission-pool.md) / [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-02 | 相机 / 坐标空间连锁修复（§25–§29） | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-05 | 根因锁定 `register(b12)` 的 `CameraView` 矩阵 | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-06 | Phase 5 定案：绘制未绑深度缓冲 | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-07 | 多发射器同点渲染 A+B+C 探针 + 修法 D | [emission-pool.md](./emission-pool.md) |
| 2026-10-08 | Step 2 完整发射；爆发触发模型；深度遮挡 + 软粒子修正 | [emission-pool.md](./emission-pool.md) / [soft-particles-depth.md](./soft-particles-depth.md) |
| 2026-10-09 | 软粒子深度来源修正；发射源改写；部署路径单独成册 | [soft-particles-depth.md](./soft-particles-depth.md) / [debug-probes.md](./debug-probes.md) |
| 2026-10-10 | 干预式投影探针 | [debug-probes.md](./debug-probes.md) |
| 2026-10-11 | 「相对地形漂移」收敛到**粒子 draw 的视图变换**（§39，进行中） | [camera-space-saga.md](./camera-space-saga.md#39-定位粒子云相对地形漂移收敛到粒子那次-draw-的视图变换2026-10-11) |
