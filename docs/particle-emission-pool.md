# 发射子系统与全局粒子池：重构设计（D1 / D2 / D4 / D5 / D6 / D7）

> 📌 **本文已按主题拆分**（原文件 130 KB，主体已迁出；下面每个章节只保留同名存根，旧锚点仍可命中）。
>
> | 原章节 | 新位置 |
> |---|---|
> | 全文导语（本文与 `PLAN.md` / `tech-design.md` 的关系与回链） | [`design/emission-pool.md`](./design/emission-pool.md) 开头 |
> | §0–§11 设计主体（范围决策 / 现状盘点 / 数据模型 / D4 / D1 / D2·D5·D7 / D6 / 改动清单 / INI / 实施顺序 / 验收） | [`design/emission-pool.md`](./design/emission-pool.md) |
> | §12–§15 落地记录与踩点（Step 3、多发射器同点、爆发模型、本轮落地） | [`issues/emission-pool.md`](./issues/emission-pool.md) |
> | §16 深度遮挡 + 软粒子取样修正 | [`issues/soft-particles-depth.md`](./issues/soft-particles-depth.md) |
> | §17 / §17.9 / §17.11 调试读数与投影探针 | [`issues/debug-probes.md`](./issues/debug-probes.md) |
> | §17.10 部署路径 | [`reference/deployed-paths.md`](./reference/deployed-paths.md) |
>
> 目录地图见 [`README.md`](./README.md)，旧「`particle-emission-pool.md` §N」→ 新路径对照见
> [`SECTION_INDEX.md`](./SECTION_INDEX.md#emit-n)。
>
> 与 `PLAN.md` 的关系（原导语摘要）：目标形态（模块划分 / 混合模式 / INI 接口）见 `PLAN §5` 与
> [`design/tech-design.md`](./design/tech-design.md)；「死列表 / 槽位回收」的原始设想见 `PLAN §5.3`；
> 视锥剔除见 [`design/culling-indirect.md`](./design/culling-indirect.md)；每帧 `Reset()` 重建资源的性能教训见
> [`issues/performance.md`](./issues/performance.md)（本线的所有 buffer **只允许在 `SetupResources()` /
> 容量变化时创建一次**）。

## 0. 本轮范围与锁定决策

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#0-本轮范围与锁定决策)（D1–D8 决策表）。

## 1. 现状盘点：为什么当前发射还不够用

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#1-现状盘点为什么当前发射还不够用)（死亡即重生 / 只有 `front()` / 单 buffer / 相机相对 / CullCS 注释 / 布局铁律 / `EmitterData` 208 B 基线）。

## 2. 目标分层（Layer 0 / 1 / 2）

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#2-目标分层layer-0--1--2)。

## 3. 数据模型

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#3-数据模型)（`EmitterData` 208→240 B / `ParticleData` 不变 / CPU 结构增补 / 池与 freelist 缓冲）。

## 4. D4：世界空间子帧插值

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#4-d4世界空间子帧插值)（§4.1–§4.9，含「相机相对空间跨帧漂移」与相机链逐段排除收口）。

## 5. D1：发射核心（余数累加器 + 三模式 + cap）

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#5-d1发射核心余数累加器--三模式--cap)。

## 6. D2 / D5 / D7：全局池 + 每发射器配额 + 硬分区 + FCFS

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#6-d2--d5--d7全局池--每发射器配额--硬分区--fcfs)。

## 7. D6：爆发（随 D5 一起做）

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#7-d6爆发随-d5-一起做)（含 §7.4 自动挡 / 手动挡两个入口与信号 API 契约）。

## 8. 改动清单（文件级）

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#8-改动清单文件级)。

## 9. INI schema 增补

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#9-ini-schema-增补)。

## 10. 实施顺序（3 步，每步都能独立编译）

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#10-实施顺序3-步每步都能独立编译)（Step 1 地基 / Step 2 完整发射 / Step 3 多发射器）。

## 11. 验收标准与待定子决策

> 📦 **本节已移出** → [`design/emission-pool.md`](./design/emission-pool.md#11-验收标准与待定子决策)。

## 12. Step 3 落地记录与踩点（本轮）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#12-step-3-落地记录与踩点本轮)（含 §12.5 容量缩小时 freelist 越界闪退复盘）。

## 13. 多发射器同点渲染定位：A+B+C 探针（2026-10-07）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#13-多发射器同点渲染定位abc-探针2026-10-07)（§13.6 修法 D 定案）。

## 14. 爆发触发模型与「INI 不许骗人」：本轮范围与已核实事实（2026-10-08）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#14-爆发触发模型与ini-不许骗人本轮范围与已核实事实2026-10-08)（含 14.7 Step A/B/C）。

## 15. 本轮落地记录与踩点（2026-10-08）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#15-本轮落地记录与踩点2026-10-08)。

## 16. 深度遮挡 + 软粒子取样修正（2026-10-08）

> 📦 **本节已移出** → [`issues/soft-particles-depth.md`](./issues/soft-particles-depth.md#附particle-emission-poolmd-16--深度遮挡--软粒子取样修正设计细节版2026-10-08)。

## 17. 调试读数与投影探针（2026-10-09）

> 📦 **本节已移出** → [`issues/debug-probes.md`](./issues/debug-probes.md#附particle-emission-poolmd-17--调试读数与投影探针设计细节版2026-10-09)（读数表 / 5 模式 / 日志判读 / 门禁 / 实机待验）。

### 17.9 发射源改写与 1/30 帧 off-by-one（2026-10-09 晚）

> 📦 **本节已移出** → [`issues/debug-probes.md`](./issues/debug-probes.md#179-发射源改写与-130-帧-off-by-one2026-10-09-晚)。

### 17.10 部署路径单独成册（2026-10-09 晚）

> 📦 **本节已移出** → [`reference/deployed-paths.md`](./reference/deployed-paths.md)（三份树 / 拷贝清单 / live ini 才是权威副本 / `Emitters\backup\` 不被扫描的依据 / 哈希核对配方）。

### 17.11 干预式投影探针：每一项都能单独切掉（2026-10-10）

> 📦 **本节已移出** → [`issues/debug-probes.md`](./issues/debug-probes.md#1711-干预式投影探针每一项都能单独切掉2026-10-10)（11 模式表 / `Camera Origin` 三选项 / 位预算 / 订正 / 实机待验）。
