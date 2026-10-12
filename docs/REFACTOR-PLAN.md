# docs 重构方案（融合版）—— 计划与进度单一事实源

> 本文件是 `docs/` 目录重构的**计划 + 进度**记录。若上下文被压缩，**只读本文件**即可恢复全部上下文并继续。
> 目标产出结构见 §3，映射表见 §4，执行清单见 §6，原文行号锚见 §8。

## 0. 目标（用户要求）

1. 保持每个文档主题鲜明（一个文档只讲一件事）。
2. 所有细化的内容都放进子文档，主文档只留总纲 / 索引。
3. **bug 记录与设计分离**，两者不混。
4. 文档之间可以互相引用的内容，做成**超链接**。

## 1. 现状诊断

| 文件 | 体量 | 主题 | 问题 |
|---|---|---|---|
| `PLAN.md` | 260 KB / 3338 行 | 混合体：总纲 + 决策 + MVP 蓝图 + 逐日 bug/任务日志 | 稳定结论与当日踩坑混在一起 |
| `particle-emission-pool.md` | 131 KB / 1624 行 | 前 11 节纯设计，§12–§17.11 混入落地记录 / 探针 / 闪退 | 设计 + bug 记录混在一起 |
| `tech-design.md` | 31 KB | 技术方案（`PLAN §5` 独立版） | 含少量已作废旧结论（划掉保留） |
| `CS-feature-map.md` | 19 KB | CS 能力对照速查 | 干净 |
| `deployed-paths.md` | 8 KB | 部署路径 / 哈希核对（**未纳入 git 跟踪**） | 干净 |

## 2. 硬约束（不得违反）

1. **章节号不得重排**：源码注释里有 **93 处** `docs/PLAN.md section N` / `docs/particle-emission-pool.md section N` 引用
   （`GPUParticles.cpp` 53、`GPUParticles.h` 27、6 个 HLSL 13）。拆分后原文件必须保留**逐字标题存根**，旧锚点才继续命中。
2. **命名空间**：`PLAN.md` 与 `particle-emission-pool.md` **都有 §12–§17**，引用需带前缀 `PLAN-N` / `EMIT-N`。
3. **原样搬移**：搬移内容时保留原文（行号 / 哈希 / 日志等证据不得改写），只调整标题层级并加「原出处」说明。
4. **工具规则**：读写文件内容一律用 `read_files` / `editor`；**不用命令行读写内容**。整文件搬运用 `Move-Item`（不改内容）。
5. 源码注释**本次不改**（列为可选后续步骤，见 §6 末）。

## 3. 目标结构

```
docs/
├── README.md                    # 导航入口（全景 + 每篇一句话 + 链接）
├── SECTION_INDEX.md             # 兼容映射：旧「文件§N」→ 新「路径」
├── REFACTOR-PLAN.md             # 本文件（计划 + 进度）
├── PLAN.md                      # 总纲：§0–§9、§15 主体保留；其余 = 逐字标题存根 + 链接
├── particle-emission-pool.md    # 同上；§0–§14 存根 → design/，§15+ 存根 → issues/
├── design/                      # 设计（该怎么造；不写排错日记）
│   ├── tech-design.md           #   ← 现有（已搬）
│   ├── mvp-blueprint.md         #   ← PLAN §10
│   ├── emission-pool.md         #   ← EMIT §0–§14
│   ├── appearance-features.md   #   ← PLAN §16
│   └── culling-indirect.md      #   ← PLAN §20
├── reference/                   # 速查 / 事实基线
│   ├── CS-feature-map.md        #   ← 现有（已搬）
│   ├── deployed-paths.md        #   ← 现有（已搬）
│   └── environment.md           #   ← PLAN §1 / §1.1 / §8 / §11 / §18.1
└── issues/                      # 排查记录（一个主题一册）
    ├── README.md                #   问题总账索引（← PLAN §14 + 时间线）
    ├── deployment-packaging.md  #   ← PLAN §12 / §13 / §14.1–14.6
    ├── deferred-state-backup.md #   ← PLAN §14.9 / §18.2
    ├── performance.md           #   ← PLAN §17 / §19
    ├── camera-space-saga.md     #   ← PLAN §22–§31
    ├── emission-pool.md         #   ← PLAN §21 / §32–§34 / §37 + EMIT §12–§15
    ├── soft-particles-depth.md  #   ← PLAN §35 / §36 + EMIT §16
    └── debug-probes.md          #   ← PLAN §38 + EMIT §17 / §17.9 / §17.11
```

## 4. 章节 → 文件 映射表

### 4.1 `PLAN.md`

| 章节 | 新位置 |
|---|---|
| §0 项目目标 | `PLAN.md`（保留） |
| §1 目录结构 | `reference/environment.md` |
| §1.1 目录与 extern 只读约定 | `reference/environment.md` |
| §2 核心结论速览 | `PLAN.md`（保留） |
| §3 背景：老滚5 特效体系 | `PLAN.md`（保留） |
| §4 CS 架构调研 | `PLAN.md`（保留） |
| §5 技术方案（已拆出） | `design/tech-design.md`（存根） |
| §6 关键技术决策点 | `PLAN.md`（保留） |
| §7 分阶段实施计划 | `PLAN.md`（保留） |
| §8 extern 依赖清单 | `reference/environment.md` |
| §9 已定决策 / 待办 | `PLAN.md`（保留） |
| §10 MVP 骨架蓝图 | `design/mvp-blueprint.md` |
| §11 环境备注 | `reference/environment.md` |
| §12 shader 编译失败（只挂 DLL） | `issues/deployment-packaging.md` |
| §13 打包形态改为 addon | `issues/deployment-packaging.md` |
| §14 问题总账 | `issues/README.md`（索引）+ 各分册 |
| §14.1–14.8 具体坑（含 USVFS 扫描） | `issues/deployment-packaging.md` |
| §14.9 全黑（状态备份 / b12） | `issues/deferred-state-backup.md` |
| §15 工作边界与协作约定 | `PLAN.md`（保留） |
| §16 方向 A 功能完善 | `design/appearance-features.md` |
| §17 性能问题记录 | `issues/performance.md` |
| §18.1 版本基线 | `reference/environment.md` |
| §18.2 全黑结论 | `issues/deferred-state-backup.md` |
| §19 性能根因与修复 | `issues/performance.md` |
| §20 视锥剔除 + 间接绘制 | `design/culling-indirect.md` |
| §21 ParticleCapacity 可配置 | `issues/emission-pool.md` |
| §22–§31 相机 / 坐标空间长链 | `issues/camera-space-saga.md` |
| §32 多发射器同点渲染 | `issues/emission-pool.md` |
| §33 Step2 完整发射 | `issues/emission-pool.md` |
| §34 爆发触发模型 | `issues/emission-pool.md` |
| §35 深度遮挡 + 软粒子修正 | `issues/soft-particles-depth.md` |
| §36 软粒子深度来源 + 探针 | `issues/soft-particles-depth.md` |
| §37 发射源改写 | `issues/emission-pool.md` |
| §38 干预式投影探针 | `issues/debug-probes.md` |

### 4.2 `particle-emission-pool.md`（EMIT）

| 章节 | 新位置 |
|---|---|
| §0–§11 设计主体 | `design/emission-pool.md` |
| §12 Step3 落地记录与踩点 | `issues/emission-pool.md` |
| §13 多发射器同点渲染 A+B+C | `issues/emission-pool.md` |
| §14 爆发触发模型与已核实事实 | `issues/emission-pool.md` |
| §15 本轮落地记录与踩点 | `issues/emission-pool.md` |
| §16 深度遮挡 + 软粒子修正 | `issues/soft-particles-depth.md` |
| §17 调试读数与投影探针 | `issues/debug-probes.md` |
| §17.9 发射源改写 + off-by-one | `issues/debug-probes.md` |
| §17.10 部署路径单独成册 | `reference/deployed-paths.md`（已存在） |
| §17.11 干预式投影探针 | `issues/debug-probes.md` |

## 5. 链接规范

- 跨文件：Markdown 相对链接，如 `[技术方案](./design/tech-design.md)`、`[性能定位](../issues/performance.md)`。
- 同文件：`#锚点`（标题逐字，锚点按 GitHub / VS Code 规则生成：小写、空格→`-`、去标点）。
- 每个子文档顶部加面包屑：`> 📚 [文档中心](../README.md) > 本目录 > 本文`。
- **设计文档**提到故障时只留单行链接（`*见 [xxx](../issues/xxx.md)*`）；**issue 文档**末尾回链设计。
- **存根**：原文件里每个移出的章节保留**标题原文** + 一句话 + 链接（标题逐字，保证旧锚点可用）。

## 6. 执行步骤与进度

- [x] 建目录 `design/` `reference/` `issues/`
- [x] `Move-Item`：`tech-design.md`→`design/`；`CS-feature-map.md`、`deployed-paths.md`→`reference/`
- [x] `REFACTOR-PLAN.md`（本文件）
- [x] `README.md`
- [x] `SECTION_INDEX.md`
- [x] `issues/README.md`
- [x] `design/mvp-blueprint.md` ← PLAN §10
- [x] `design/culling-indirect.md` ← PLAN §20
- [x] `design/appearance-features.md` ← PLAN §16
- [x] `design/emission-pool.md` ← EMIT §0–§11
- [x] `reference/environment.md` ← PLAN §1 / §1.1 / §8 / §11 / §18.1
- [x] `issues/deployment-packaging.md` ← PLAN §12 / §13 / §14.1–14.8
- [x] `issues/deferred-state-backup.md` ← PLAN §14.9 / §18.2
- [x] `issues/performance.md` ← PLAN §17 / §19
- [x] `issues/camera-space-saga.md` ← PLAN §22–§31
- [x] `issues/emission-pool.md` ← PLAN §21 / §32–§34 / §37 + EMIT §12–§15
- [x] `issues/soft-particles-depth.md` ← PLAN §35 / §36 + EMIT §16
- [x] `issues/debug-probes.md` ← PLAN §38 + EMIT §17 / §17.9 / §17.11
- [x] 瘦身 `PLAN.md`（保留 §0–§9、§15 主体；其余存根）—— 260 KB → **24 KB**
- [x] 瘦身 `particle-emission-pool.md`（§0–§17 存根）—— 131 KB → **6.7 KB**
- [x] 修正已搬文件内部链接（`tech-design.md` / `CS-feature-map.md` / `deployed-paths.md`）
- [x] 校验：无断链、无重复主题
- [ ] （可选）批量把源码注释 93 处引用改为新路径

## 6.5 完成情况（2026-10-10）

全部完成。最终 `docs/` 结构与体量：

```
docs/PLAN.md                      24 KB   总纲（§0–§9、§15 主体 + §10–§38 存根）
docs/particle-emission-pool.md   6.7 KB   重定向桩（§0–§17 存根）
docs/README.md                   2.7 KB   导航
docs/SECTION_INDEX.md            4.1 KB   旧 §N → 新路径对照
docs/REFACTOR-PLAN.md             12 KB   本文件
docs/design/{tech-design,mvp-blueprint,emission-pool,appearance-features,culling-indirect}.md
docs/reference/{CS-feature-map,deployed-paths,environment}.md
docs/issues/{README,deployment-packaging,deferred-state-backup,performance,
             camera-space-saga,emission-pool,soft-particles-depth,debug-probes}.md
```

**兼容性保证**：`PLAN.md` / `particle-emission-pool.md` 的**路径与章节标题逐字保留**，
因此源码注释里 93 处 `docs/<file> section N` 引用**全部继续有效**（旧锚点 → 存根 → 新文档）。

**后续可选**：把源码注释里的 `docs/PLAN.md section N` / `docs/particle-emission-pool.md section N`
批量改成新路径（按 [`SECTION_INDEX.md`](./SECTION_INDEX.md)）；不占用本次交付。

## 7. 与 Gemini 方案的关系（决策记录）

- **采纳**：旧文件降级为「重定向桩」保证旧引用不断链；`SECTION_INDEX.md` 映射表；README + 映射双入口；设计 / 排查双向解耦与面包屑。
- **不采纳**：`tasks/` 目录（会造成二次混编）；数字前缀文件名（插删要重编号，违背现有 kebab-case 约定）；issues 一题一文件（20+ 文件过重）→ 改为**按主题合册约 7 册**。
- **修正 Gemini 的错误**：其示例标题（如 `14.2 爆发模式参数设计`）与真实文档不符（真实 `EMIT §14.2` = 「已核实事实之一：INI 在「沉默地丢键」」），属臆造；其全局编号 `ISSUE-0xx` 未处理 `PLAN` / `EMIT` 的 §12–§17 撞号。

## 8. 原文行号锚（**仅历史存档**）

> ⚠️ 下面这些行号是**重构之前**的 `PLAN.md` / `particle-emission-pool.md` 里的位置。
> 两个文件已被替换为总纲 / 重定向桩（体量从 260 KB / 131 KB 降到 24 KB / 6.7 KB），**行号已失效**；
> 保留于此只为追溯「这一节当初在原文件里的位置」。当前内容请按 [`SECTION_INDEX.md`](./SECTION_INDEX.md) 找。

`PLAN.md`：
§0=11, §1=19, §1.1=32, §2=50, §3=75, §4=88, §5=111, §6=124, §7=140, §8=149, §9=179,
§10=214, §11=588, §12=624, §13=658, §14=694, §15=886, §16=932, §17=1227, §18=1318, §19=1343,
§20=1581, §21=1864, §22=1924, §23=1974, §24=2064, §25=2127, §26=2209, §27=2301, §28=2361, §29=2424,
§30=2474, §31≈2654, §32=2832, §33=2899, §34=2961, §35=3047, §36=3109, §37=3192, §38=3279

`particle-emission-pool.md`：
§0=16, §1=33, §2=156, §3=178, §4=265, §5=441, §6=509, §7=601, §8=667, §9=725, §10=756, §11=844,
§12=879, §13=960, §14=1050, §15=1210, §16=1268, §17=1392, §17.9=1531, §17.10=1612, §17.11=1624

> 注：`PLAN §31` 在原文件里是 **h3**（`### 31.`），不是 h2；拆分时要单独注意。

