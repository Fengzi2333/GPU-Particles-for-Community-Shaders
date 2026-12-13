# 老滚5 GPU 粒子系统 —— 项目方案与调研纪要

> 本文档记录"给上古卷轴5写 mod，将 billboard 特效升级为粒子特效"方向上的
> 技术调研结论、方案设计与决策点。持续更新。

> ⚠️ **工作边界（先读这条）**：本项目**只负责 `D:\Documents\SSEMod\NewMod\` 内的
> 代码 / 构建 / 打包 / 文档**。**Mod Organizer 2 及其配置、启用了哪些 mod、
> 游戏启动与实机测试，一律由用户自己负责；本项目不介入、不代劳、不擅自改动。**
> 详见 [§15 工作边界与协作约定](#15-工作边界与协作约定用户划定2026-09-28)。

> 📌 **本文是总纲，只放稳定结论**。细化内容已拆到 `design/` / `reference/` / `issues/` 三个目录，
> 每份只讲一个主题；目录地图见 [`README.md`](./README.md)，旧「`PLAN.md` §N」→ 新路径对照见
> [`SECTION_INDEX.md`](./SECTION_INDEX.md)。**本文里移出的章节只保留同名存根，旧链接仍可命中。**

## 0. 项目目标

最初目标：把老滚5 中大量"面向摄像机贴图（billboard / EffectShader）"实现的特效
（如召唤仆从紫色光门、黎明守卫先祖林地巨大光柱）改成粒子特效。

**最终收敛方向**：不逐个替换特效，而是**做一个新的 GPU 粒子系统 + 数据驱动内容接口**，
升级天际原生粒子系统的能力上限，让其他 mod 作者来填充内容（基础设施 / 框架类 mod）。

### 0.1 设计哲学：粒子要融入场景

**粒子是游戏场景的一部分，不是画面上的叠加层。** 按粒子自身的世界位置和所需行为，接入引擎与 CS 已有的遮挡、材质、受光、阴影、雾和场景交互链路；不能借用背景像素的结果来冒充粒子自身参与场景。

**画面遮挡和真实接触是两件事。** 深度测试、软粒子仍用场景深度处理可见性；碰撞、反弹改变的是世界空间里的运动，不默认用屏幕深度反推表面。技术边界与行为验收见[粒子是场景的一部分](./design/tech-design.md#50-粒子是场景的一部分)。

**先复用引擎的原生结果，只让需要该能力的粒子承担成本。** 用实际场景行为验收，不把某个备选实现跑通当作完成标准。反弹实例见[原生世界查询设计](./design/surface-bounce.md#设计哲学)。

## 1. 目录结构

> 📦 **本节已移出** → [`reference/environment.md`](./reference/environment.md#1-目录结构)（含 `extern` Junction 说明）。

## 1.1 目录与 extern 只读约定（2026-09-28 调整）

> 📦 **本节已移出** → [`reference/environment.md`](./reference/environment.md#11-目录与-extern-只读约定2026-09-28-调整)（fork / extern 只读 / `tools\` 构建脚本 / Dev-Fast 未 configure）。

## 2. 核心结论速览

1. 老滚5 的 billboard 特效 = **EffectShader**（`TESEffectShader` / `BSEffectShaderProperty`），
   是 `.fx` 编译的、始终面向摄像机的四边形，**不含任何粒子运动学信息**。
2. "把 billboard 换成粒子"发生在**数据 / 逻辑层**，不是渲染层；CommunityShaders 是**渲染层**框架。
3. 因此本项目主体 = **新 GPU 粒子系统**，渲染平台依托 CommunityShaders。
4. 新粒子系统以 **CS 官方 Feature 模板**接入（feature 生命周期、Buffer / ConstantBuffer、compute shader 均已备好）。
5. 项目命门是**内容接口设计**；已定：**配置优先（面向所有人）+ Papyrus 仅开发者层**。
6. 单张 billboard 画不了"一团体积光"；体积光走"**体积发射器 + 软粒子堆叠**"（属粒子系统）或
   独立的**真体积渲染**模块，详见 [`design/tech-design.md`](./design/tech-design.md) §5.6。
7. 流水线为 **5 阶段**（发射 / 模拟+DeadList / 剔除 / 排序 / 渲染）；数据分**两级**
   （Per-Particle 状态 + Per-Emitter 参数）；**排序仅 alpha 需要，additive 跳过**。
8. 与 CS 的能力分工对照（哪些**直接复用 / 参考改写 / 自研**）见配套速查表
   [`reference/CS-feature-map.md`](./reference/CS-feature-map.md)——**避免重复造轮子**。
9. **当前状态（截至 2026-10-22）**：MVP 闭环已在游戏内画出粒子；方向 A 三项功能完善已落地
   （贴图 / 软粒子 / 曲线，见 [`design/appearance-features.md`](./design/appearance-features.md)）；
   **性能问题已定位并修复** —— 根因是 `GPUParticles::Reset()` 被 CS 每帧调用（`Present` hook）
   而每帧重建资源 + 重编译 3 个 shader（56-57 → 13-14 fps），修复后实机 **55-56 fps**、日志零
   `Failed to compile shader`，见 [`issues/performance.md`](./issues/performance.md)；
   发射子系统与全局粒子池重构（D1/D2/D4/D5/D6/D7/D8）已实现，见
   [`design/emission-pool.md`](./design/emission-pool.md)；
   **每发射器贴图 + 数据驱动发射形状**（Sphere/Point/Box/Cone/Cylinder/PointCloud，Volume·Surface 可组合）
   已落地，见 [`design/emitter-shapes.md`](./design/emitter-shapes.md)；
   **相机 / 坐标空间长链已闭合** —— 「粒子相对地形漂移」的根因是粒子 pass 自设视口（NDC→像素），
   改用引擎当前视口后位置正确，见 [`issues/camera-space-saga.md`](./issues/camera-space-saga.md) §40；
   **节点附着**（发射源跟随引擎节点的世界变换）已落地，见
   [`issues/node-attachment-test.md`](./issues/node-attachment-test.md)。
   **深度排序与 `Alpha` 混合已落地**（2026-10-22）：自研 D3D11 计数排序（按相机距离分桶），
   `Alpha` 终于可用，`Premultiplied` 一并纳入排序，见
   [`design/depth-sorting.md`](./design/depth-sorting.md)。
   **跨发射器全局 alpha 排序已恢复，1-7-3 后用户实机确认相关问题全部解决**
   （2026-10-24）：同混合模式与深度状态的发射器共享列表与直方图，
   合并为组级 draw；保留 `EmitterRenderData` 与 `Texture2DArray`。
   见 [`design/depth-sorting.md`](./design/depth-sorting.md) §3.3 / §4 与
   [`issues/global-alpha-sorting.md`](./issues/global-alpha-sorting.md)。
   **仍未实现**：render mode 扩展（cross-billboard / ribbon / mesh）、碰撞、速度继承、
   自旋 / 阻力 / UV 动画、运行期实例化、接收 CS 光照 / 阴影、Papyrus 开发者层接口。
   **已实现但停用**：自建视锥剔除（引擎 / CS 剔除 + 硬件深度测试已够，见
   [`design/culling-indirect.md`](./design/culling-indirect.md) §20.16）。
10. **发射子系统与全局粒子池的重构设计（D1 / D2 / D4 / D5 / D6 / D7）**已独立成册：
    [`design/emission-pool.md`](./design/emission-pool.md)——**现状盘点 / 数据模型 / 改动清单 / 3 步实施顺序**
    都在其中；本文不再展开该线细节，只保留交叉引用。

## 3. 背景：老滚5 的特效体系

- billboard 特效引用链：

  ```
  Spell → MagicEffect → castingArt / hitEffectArt
  天气 → BGSReferenceEffect ─┬─ BGSArtObject ─→ NIF 粒子系统 或 EffectShader
  场景静态放置 / Activator ──┴─ TESEffectShader ─→ .fx billboard
  ```

- EffectShader 数据仅有：贴图、填充 / 边缘色、混合模式、运行时少量参数（fill / emissive / alpha）。
  没有"粒子数量 / 发射源 / 速度 / 生命周期 / 轨迹"。

## 4. CommunityShaders 架构调研（渲染平台）

- CS 是 SKSE 插件，hook `BSShader::BeginTechnique`、`BSEffectShader_SetupGeometry`、
  `RenderPassImmediately` 等，替换 / 增强 shader（光照、阴影、PBR、体积光、SSGI…）。
- 现有粒子相关能力：
  - `package/Shaders/Particle.hlsl` 已做：方向光 + 阴影、环境光 + IBL、LightLimitFix 集群光、降水 / 雨滴。
  - **缺失**：软粒子（soft particles）、粒子投射阴影、强模拟能力（原生 NiParticleSystem 上限低）。
- Feature 生命周期（`src/Feature.h`）：
  `Load → PostPostLoad（装 hook）→ DataLoaded → SetupResources（建 GPU 资源）→
  EarlyPrepass / Prepass / ReflectionsPrepass（每帧）→ Reset`，另含 `DrawSettings`（ImGui）、
  `LoadSettings / SaveSettings / RestoreDefaultSettings`（JSON 序列化）。
- 资源封装（`src/Buffer.h`）：`StructuredBuffer`（SRV / UAV）、`Buffer`、`ConstantBuffer`、`Texture1D / 2D / 3D`（SRV / UAV / RTV / DSV）。
- 注册新 feature 的 5 步（见 `docs/new-feature-template/NewFeatureReadme.md`）：
  1. `src/Globals.h` 前向声明 + `globals::features` extern；
  2. `src/Globals.cpp` 实例定义；
  3. `src/Feature.cpp` 的 `GetFeatureList()` 加指针；
  4. `features/<FeatureName>/` 目录（shader + ini + 可选 CORE 标记）；
  5. 自定义渲染 pass 参考 `Effects11::DrawVolumetricRays`。

> 📎 **CS 能力对照表**：CS 现有能力 vs 本项目「复用 / 参考 / 自研」的完整清单与速查，
> 见 [`reference/CS-feature-map.md`](./reference/CS-feature-map.md)（GPU 资源封装、深度接口、粒子光照集成点、
> 雾 / 体积光、pass 注入 Hooks、HiZ 遮挡、需自研清单、源码索引等）。

## 5. 技术方案：新 GPU 粒子系统（已拆出为独立文档）

> 📦 **本节已移出** → [`design/tech-design.md`](./design/tech-design.md)。
>
> 原简表（5.1 总体流水线 / 5.2 粒子状态缓冲 / 5.3 模拟 Compute / 5.4 粒子渲染 / 5.5 内容接口 /
> 5.6 体积光 / 5.7 Creation Engine 接驳 / 5.8 视锥剔除）请直接读该文档；
> 「方向 A」的功能完善（贴图 / 软粒子 / 曲线）见 [`design/appearance-features.md`](./design/appearance-features.md)，
> 视锥剔除的落地见 [`design/culling-indirect.md`](./design/culling-indirect.md)。

## 6. 关键技术决策点

| 决策 | 结论 / 倾向 |
|---|---|
| 模拟位置 | **GPU**（compute shader），几十万粒子 + DrawIndirect |
| 渲染形态 | 第一版只实现 **billboard**；做成**可插拔 render mode**（billboard / cross-billboard / ribbon / mesh） |
| 体积光 / 光柱 | 拆两条路：① 粒子体积（体积发射器 + 软粒子，属模块 1/2/4）；② 真体积渲染（raymarch，独立模块，参考 CS `DrawVolumetricRays`） |
| 发射源 | 第一版"配置世界坐标 + 触发源传位置"；动态绑定（魔法 / 骨骼）留迭代二 |
| 碰撞 | [原生世界接触](./design/surface-bounce.md)处理显式启用的粒子，默认 `Off`；`1-22-0` 当前环境实机功能通过，`1-22-3` 为当前收尾包。[本阶段已结案](./issues/surface-bounce.md#7-阶段结案与实机负载观察2026-11-25)，性能优化等引入距离场再议；不以屏幕深度或场景网格导出作为前置条件 |
| **数据分层** | **Per-Particle 状态**（~64 B）+ **Per-Emitter 参数表**（blendMode / 贴图 / 曲线），粒子只存 `emitterIndex` |
| **死亡回收** | **Dead List**（`AppendStructuredBuffer`）：死亡 Append、发射 Consume，一帧延迟回收 |
| **半透明排序** | 按混合分流：additive **不排序**（第一版）；alpha / premultiplied 走 **GPU Radix Sort**（后续）或 Weighted Blended OIT |
| **深度 / pass 接驳** | MVP／既有透明路径采用主动绘制与场景深度；不将该晚期入口直接推广为不透明 Mesh 的目标。Opaque 按 [Mesh 与 CS 的职责边界](./design/mesh-particles.md#11-mesh-与-cs-的职责边界)选择实际可复用的表面链路及必要适配 |
| **视锥剔除** | Culling CS 提取 6 平面点积 → `visibleList` + indirect count |
| **内容接口** | **配置优先 + Papyrus 仅开发者层**（已定，见 §9） |

## 7. 分阶段实施计划

> 状态快照（2026-10-25）：阶段 1 ✅ 完成；阶段 2 🟡 主体完成（Papyrus 接口后置）；阶段 3 🟡 部分完成（颜色来源、生命周期淡出、混合与组内排序已整体验收）；阶段 4 ⬜ 未开始。
>
> **当前优先级（用户决定，2026-11-06；验收状态更新，2026-11-11）**：先完善图形能力，Papyrus API靠后。[公共粒子帧生命周期1-16-4](./design/particle-frame-lifecycle.md)已获用户实机通过；[L4 透射场生产](./design/l4-transmittance-production-plan.md)、[全材质与粒子方向光消费及 CS 公共入口](./design/l4-transmittance-consumption-plan.md)均已实现。用户于 2026-11-11 确认本次阴影效果完全正确，**当前已测环境阴影视觉验收完成**，具体回报、交付身份、离线证据及 Git 索引恢复见[实机验收记录](./issues/l4-transmittance-shadows.md)。默认关闭、无效场中性，不压暗环境/发光/局部光；GPU性能、VR及未逐项回报的恢复路径仍不扩验。历史索引受阻门禁不追认为通过。不做F3；阶段编号不代表执行顺序。

1. **MVP（范围：additive + 软粒子 + 视锥剔除）** —— ✅ **已完成**：新 Feature `GPUParticles`，跑通
   "配置声明 emitter → 发射 / 模拟（含 Dead List）→ 视锥剔除 → instanced billboard 渲染"最短闭环
   （先做固定世界坐标粒子柱 / 光团）。这是历史 MVP 范围；当前已支持三种混合模式及渲染组内排序，自建视锥剔除保持停用。
2. **接口完善（配置优先）** —— 🟡 **主体完成**：配置文件 emitter 参数完整化（生命周期 / 重力 / 颜色曲线 / 大小曲线 / 贴图 / 混合）+ **体积发射器**（数据驱动形状）；⬜ **底层 Papyrus API（仅开发者层）未做**，动态触发 / 传位置目前只能走 C++ API（`TriggerBurstByName` / `ByIndex` / `All`）。
3. **能力扩展** —— 🟡 **部分完成**：✅ 绑定游戏对象（节点附着，见 [`issues/node-attachment-test.md`](./issues/node-attachment-test.md)）；
   ✅ Alpha / Premultiplied 的渲染组内跨发射器排序（D3D11 深度分桶计数排序）；✅ 颜色来源选择、生命周期淡出与混合/排序已于 1-7-9 整体验收，见[验收记录](./issues/blending-modes.md#3107-实机回报2026-10-25)。
   **后续图形能力（按用户决定的顺序，2026-10-25；2026-10-29 更新状态）**：
   1. **接收 CS 光照 / 阴影与自发光** —— ✅ **已完成并实机验收**（2026-10-29，1-13-4）：用户确认粒子能正确接收光照、阴影，自发光也正确。
      当前能力及边界见[粒子光照设计](./design/particle-lighting.md)，采样合同见[阴影采样合同](./design/lighting-parameter-audit.md#18-阴影采样与诊断的合同1-13-4)，现场闭环见[实机验收记录](./issues/camera-space-saga.md#实机验收2026-10-29)。
      T2（✅ **已完成并于 2026-11-28 完成当前已测环境实机验收（`1-28-4`）**，覆盖 Billboard/Ribbon/Mesh/Froxel Volume `kMOTION_VECTOR` 写入与位移矢量可视化调试，见[T2 实机验收记录](./issues/transparent-motion-vectors.md)）、F3（[粒子照亮环境](./design/particle-scene-lighting.md)，✅ **注入基线已于 2026-11-27 验收（`1-26-1`）；全 6 形态受光收编（`1-51-0`）与[双桶 3D 光照代理 Phase 1（`1-52-0`）](./design/particle-light-proxy-architecture.md)已于 2026-12-09 验收；Step C（`1-53-0` ~ `1-53-2`：时域重投影平滑、`LocalLightAtlas3D`、可读通道掩码与单通道 Debug View）已于 2026-12-10 完成当前已测环境实机验收**，见[实机验收记录](./issues/particle-scene-lighting.md)）、T5（✅ **已完成并于 2026-11-28 完成当前已测环境实机视觉验收（`1-29-2`）**，见[T5 实机验收与问题总账](./issues/t5-screen-space-bounce.md)）保留为独立后续扩展，不阻塞本项完成；L4 后续已独立实现，并于 2026-11-11 完成当前已测环境的[阴影视觉验收](./issues/l4-transmittance-shadows.md)，不追溯扩大本项原有受光范围；L3（IBL / 集群点光）已按后续授权完成，见下述验收记录；F2（`Emissive`）不再列为待办。2026-10-30 用户另行确认的 L3a（IBL）已实现并通过离线门禁，且于当日经用户实机确认“粒子正确接受ibl光照，无异常”，验收完成；L3b（集群点光）于 2026-11-03 经用户实机确认粒子正确接受光源投射阴影和环境阴影、无急需解决的性能问题，并授权落档，当前已测环境验收完成；范围与覆盖边界见 [L3b 设计](./design/l3b-point-lighting.md)，证据见[实机验收记录](./issues/l3b-point-shadows.md#12-实机验收2026-11-03)。L3a 范围与验收见 [L3 设计](./design/l3-lighting.md)。2026-11-02 用户确认整个粒子受光的五层重构，范围及迁移验收见 [统一受光架构](./design/particle-lighting-architecture.md)；不改变L3a已验收基线，不扩为CS共享光照服务。
   2. **更多渲染形态**（cross-billboard / ribbon / mesh）—— 拖尾、流星、剑气、雨丝一类效果。[Cross-billboard 候选实现](./design/cross-billboard.md)已于2026-11-11完成：可配置平面/姿态/旋转，保持64B主粒子，采用Cross辅助状态及共享径向排序；离线门禁与独立审查通过，实机/性能/VR仍待用户验收，不扩验L4既有结论。[Ribbon 1-19-0 候选](./design/ribbon.md)已于2026-11-12完成实现、离线门禁与独立审查：两种点来源、可靠身份/断带、统一段渲染与局部受光；主粒子64B不变、不参与L4密度生产，实机/性能/VR仍待用户。
      [Mesh 粒子](./design/mesh-particles.md)—— ✅ **已完成并于2026-11-22按用户回报完成当前已测环境实机视觉验收**，验收基线`1-21-1`。保留静态NIF＋OBJ、PBR子集与Unlit、256MiB默认新增名义GPU峰值／每组1,048,576三角形；Opaque接入既有Lighting／八MRT／主深度与后续消费，旧透明混合／排序／淡出保留。用户确认“看起来没什么问题了，把mesh粒子落档吧”，本轮画面问题闭合；[实机记录与保留边界](./issues/mesh-particles.md)／[各版本门禁与交付身份](./design/mesh-particles.md#12-当前交付与关联)分别留档，不把历史完整门禁记成本轮重跑。完整G0／G6矩阵、引擎寿命、额外Decal draw成本、GPU性能及VR不扩验；与此前暂缓的Mesh发射形状是不同能力。2026-11-27 另完成不透明 Mesh `CastShadows=On` 原生太阳深度阴影（`1-25-2`，级联 `VS b12` 投影）及 L4 空场提示分流的当前已测环境实机验收，见[原生太阳阴影验收记录](./issues/mesh-native-sun-shadow.md)。
   3. **表面碰撞** —— 已实现原生表面反弹与命中消亡，静态基准 `1-22-0` 已验收、`1-22-3` 修复空发射器重复重建（[本阶段结案](./issues/surface-bounce.md#7-阶段结案与实机负载观察2026-11-25)）；后续已通过 U4-C（`1-49-0` / `1-50-0`）接入统一实例控制面与 Tier-1 稀缺槽位准入（[控制面升级](./design/runtime-control-plane.md#10-稀缺子池统一准入自愈与正交溢出控制1-50-0)、[动态落档记录](./issues/surface-bounce.md#8-动态控制面并轨与-1-50-0-控制面自愈2026-12-07)，待实机验证）。距离场与性能优化留待后续，沿面停留和更多碰撞对象不属于本次验收。
   4. **真体积渲染** —— ✅ **已完成并于 2026-11-28 完成当前已测环境实机视觉验收（`1-28-3` 主体 + `1-29-3` 硬编码清理）**，见[真体积渲染架构与升级设计](./design/volume-rendering.md)与[实机验收记录](./issues/volume-rendering.md)。包含路线 2 实例化 OBB 实时重构（`1-27-0`）、阶段 V1 自阴影/HG 散射/Volume AO（`1-27-1`/`1-27-2`）、阶段 V2 `160×90×64` 视锥 Froxel 统一体素管线（`1-28-0`）、去抖动 2 点超采样/`[Volume] Type` 介质预设/`Color::Diffuse` 线性对齐与太阳光 $1/(4\pi)$ 归一化（`1-28-1`/`1-28-2`）、复用真 3D `PointShadowMap` + `PointRooms`（`1-28-3`），以及 `1-29-3` 移除点光 `48.0f` 软化、尺度自适应自阴影/AO 与逐 Froxel 高度雾清理。VR 与全分辨率/全场景性能压测矩阵不扩验。

   跨混合模式统一逐粒子排序当前不支持，用户已接受组间覆盖限制。
4. **生态**：文档 + 2~3 示例 + 配合内容 mod 推广 —— ⬜ **未开始**。

## 8. extern 依赖清单与定性

> 📦 **本节已移出** → [`reference/environment.md`](./reference/environment.md#8-extern-依赖清单与定性)（含各目录定性表与 Papyrus 工具链归属）。

## 9. 已定决策 / 待办

### 已定

- [x] **内容接口形态**：**配置优先 + Papyrus 屏蔽到开发者层**。
  - 面向内容作者 / 普通用户：**纯配置**（JSON / INI），零代码声明 emitter，公开文档**不提 Papyrus**。
  - 面向开发者 / 高级作者：底层 Papyrus API（或直接 C++），用于动态触发、运行时控制、绑定游戏对象。
  - 设计意图：**Papyrus 对所有层级用户屏蔽，只有开发者才接触**。
- [x] Papyrus 工具链已放入 extern（见 [environment.md](./reference/environment.md)）。
- [x] 体积光不走单张 billboard，见 [tech-design.md](./design/tech-design.md) §5.6 的两条路径设计。
- [x] **系统架构**（见 [tech-design.md](./design/tech-design.md)）：5 阶段流水线；数据**两级分离**（Per-Particle + Per-Emitter）；
  **Dead List** 一帧延迟回收；Additive 先绘制，Alpha / Premultiplied 按渲染组排序后绘制；深度 / pass 接驳用 CS 现成能力；自建视锥剔除保持停用。
- [x] **配置文件格式 = INI**，emitter 内容路径 = `Data\SKSE\Plugins\GPUParticles\Emitters\*.ini`。
- [x] **混合模式**：`Additive` / `Alpha` / `Premultiplied` 均已实现；`1-37-0` 起三者统一并入 PMA 排序渲染组（`ONE / INV_SRC_ALPHA` + `[Appearance] Additivity ∈ [0,1]`），见[深度排序设计](./design/depth-sorting.md)与[跨混合模式统一深度排序设计](./design/unified-blend-sorting.md)。
- [x] **开发优先级（2026-10-25）**：先完善图形能力，Papyrus API 后置；不因阶段 2 尚有接口缺口而先开展 Papyrus 工作。

### 待办

- [ ] **通用第三方 Mod 事件监听（`RE::BSAnimationGraphEvent` + `SKSE::ModCallbackEvent`）**：在 `GPUParticlesNativeInputs` 接入通用动画事件与 SKSE Mod 事件通道，支持按事件名字符串触发爆发（如 `Anim:TKDodgeStart` 等第三方闪避/战斗 Mod 事件），无需针对单个 Mod 写专属补丁，见 [U5 §6.4](./design/unified-instance-pipeline.md#64-后续拓展待办通用第三方-mod-事件监听)。
- [x] **Dead List 回收能力已落地**：当前采用[一帧延迟回收 freelist](./design/emission-pool.md)，原先扩展 `Buffer.h` append / consume 的提案不再作为未完成前置任务。
- [ ] **图形能力扩展优先**：顺序已定（用户决定，2026-10-25）——
  ① 接收 CS 光照 / 阴影 → ② 更多渲染形态（cross-billboard / ribbon / mesh）→
  ③ 碰撞 → ④ 真体积渲染。
  **第 ① 项当前范围已完成**：接收光照、接收阴影与 `Emissive` 自发光已于 2026-10-29 经用户实机验收（1-13-4），见[验收记录](./issues/camera-space-saga.md#实机验收2026-10-29)。
  不再将 F2 或本轮光照异常列为当前阻塞；后续实现项由用户另行决定，不因本次落档自动启动。独立扩展边界见[光照设计](./design/particle-lighting.md)。
- [x] **运行期实例化内核与三层控制面（`1-36-0`）** —— ✅ **Phase A / A+ / B / C 已实现并于 2026-12-03 完成当前已测环境实机验收**：详见 [design/runtime-control-plane.md](./design/runtime-control-plane.md)（两级 Slab 主池 256×4096 + 单条规则 `"allowLargeQuota"`、四通道动态图集与解析快路径合批、版本化 C++ SKSE API `GPUParticlesAPI.h`、5 个托管 Papyrus 函数 `GPUParticles.psc`、零脚本 JSON 规则引擎 `Bindings/*.json` 及热重载清场；保留 VR、跨 DLL 第三方实机消费、全规则矩阵与性能未扩验）。
- [x] **跨混合模式统一深度排序（阶段 1 `1-37-0` + 阶段 2 `1-38-0`）** —— ✅ **均已实现并于 2026-12-03 完成当前已测环境实机视觉验收**：详见 [design/unified-blend-sorting.md](./design/unified-blend-sorting.md)（阶段 1：单 `ONE/INV_SRC_ALPHA` 硬件混合态 + `[Appearance] Additivity ∈ [0,1]`，将 `Additive` 并入现有 1 趟 32768 桶计数排序组，L4 透射率跳过纯加法，同步修复 `OnSceneMeshDrawIndexed` 误清 `sort*CS` 缺陷；阶段 2：32-bit `VisiblePrimitive` 逐平面入池 + `kMaxSortPrimitives` 硬上限，固定 `planeBudget = 1` 零空 quad 膨胀，同粒子多平面确定性邻桶防互闪；保留动态实例入组、`Cross+Ribbon+Mesh` 同组画面、`TransparentMotionVectors` TAA 矩阵、密集爆炸热桶性能、L4 实机对照、`0 < additivity < 1` 与 VR 未扩验）。
- [x] **统一实例数据接口与表驱动合批主干（U1 ~ U4：`1-39-0` ~ `1-50-0`）** —— ✅ **U1 ~ U4-B（`1-39-0` ~ `1-47-2`）已完成当前已测环境实机验收（2026-12-03 ~ 2026-12-06）；后续 `1-47-3` ~ `1-50-0` 已实现并完成 `1-50-0` 离线门禁与增量打包（待实机验证）**：详见 [design/unified-instance-pipeline.md](./design/unified-instance-pipeline.md)（U1 `1-39-0` ~ U3-A `1-42-4`：统一 `instanceId`、`SlabMetaTable` / `SidecarSlabArena`、透明 `Mesh` 统一排序、`ColdCache` 与 `512–4096 MiB` 可配显存预算、`ModelForm` 动态透明 `Mesh`；U3-B `1-43-0` ~ `1-45-2`：动态 `Volume` / `Opaque Mesh` / `Ribbon` / `F3 L3b` / `L4`、帧内四相位契约与冻结单次渲染组规划；U4-A/B `1-46-0` ~ `1-47-2`：按流分片 `Ribbon` 全局四相位合批、常规静态 `Pinned Instance` 并入主干、第一人称 Opaque Mesh 世界相机 `Unmap` 锁存与 `MinDepth..MaxDepth` 归一化；`1-47-3` ~ `1-50-0`：`EmitCommon.hlsli` 发射公共数学/出生收口、动态 `Opaque Mesh` SoA `MeshMotionHistory` 与单次 `MeshMotionCaptureCS` 合批捕获、U4-C 动态 `SurfaceContact` 并轨及 `1-50-0` Tier-1 稀缺槽位统一准入/四态正交溢出/代次防空转/自愈与 `DrawDynamicUnsortedFallback` 修复；保留特殊静态兼容路径、实机性能矩阵、VR 与全量 Release 打包未完成）。
- [x] 确定配置文件格式与 schema → **已定 INI**（原 JSON/INI 议题关闭）。
- [x] 写文档：MVP 骨架蓝图（见 [design/mvp-blueprint.md](./design/mvp-blueprint.md)）。
- [x] **落地 MVP 代码**：`GPUParticles` Feature 骨架 + "配置 → 模拟 → billboard" 最短闭环。
- [x] **编译验证** MVP 闭环（零诊断）。
- [x] **游戏内验证** MVP 闭环：粒子已能在场景中正常绘制。
- [x] **方向 A · 任务 1/2/3**（贴图 / 软粒子 / 4 点曲线）—— 见 [design/appearance-features.md](./design/appearance-features.md)。
- [x] **性能归因与优化**：每帧 `Reset()` 重建 + 重编译 ⇒ 已修，见 [issues/performance.md](./issues/performance.md)。
- [x] **多 emitter 同屏 + 每 emitter 独立 slot 区间** —— 见 [design/emission-pool.md](./design/emission-pool.md)（D2/D5/D7）。
- [x] **每发射器贴图（D3）**：纹理注册表 + 每 emitter 独立 SRV，按路径去重 —— 见 [design/emitter-shapes.md](./design/emitter-shapes.md)。
- [x] **数据驱动发射形状**：Sphere / Point / Box / Cone / Cylinder / PointCloud（CSV），
  Volume / Surface 可任选或都选 —— 见 [design/emitter-shapes.md](./design/emitter-shapes.md)。
- [x] **Mesh 形状（场景实时 + 静态模型发射）** —— ✅ **已完成并于 2026-11-29 完成当前已测环境实机视觉验收（`1-34-0`）**：
  详见 [design/mesh-emission.md](./design/mesh-emission.md) 与 [issues/mesh-emission.md](./issues/mesh-emission.md)。已打通离线 `.nif`/`.obj`（复用 `GPUParticlesMeshLoader` + GPU 面积 CDF）与场景运行时推模式 `VS Stream-Out`（`Static` + `Skinned` 5 变体、空间半径平滑法线场 `MeshEmissionSmoothCS`、部分视锥安全静态缓存与显式偏移子网格追加、离屏 `OffscreenCached` 刚体跟随、1P 世界眼位 `b5` 对齐与 1P/3P 对称附着、`[Emission] SpawnRateArea` 4 字节非阻塞异步面积回读）。保留边界：VR 跳过、HDT-SMP / 跨 Cell 压力 / GPU 性能矩阵未全量展开；4 项 Phase 2 可选拓展项（`BSEffectShader` 捕获、顶点色/贴图遮罩权重、子网格名过滤、封闭体内部 `Volume` 采样）已登记在 [mesh-emission.md §12](./design/mesh-emission.md#12-后续可选拓展项phase-2-延后清单)。早期点云对比取舍见 [design/emitter-shapes.md §2.4.1](./design/emitter-shapes.md)。
- [x] `Alpha` 混合模式与跨发射器共享排序。
  → **✅ 已实现（2026-10-22）**：自研 D3D11 计数排序（按相机距离分桶），非 FFX Parallel Sort
  （它没有 DX11 后端）；`Premultiplied` 一并纳入排序。
  → **✅ 已升级（2026-10-23，方案 B）**：排序粒度从 **每发射器** 改为 **每渲染组**，
  跨发射器的全局 alpha 顺序**已实现**。
  → **✅ 已恢复并实机验收（2026-10-24，1-7-3）**：用户确认跨发射器排序相关问题全部解决。
  见 [design/depth-sorting.md](./design/depth-sorting.md) 与
  [issues/global-alpha-sorting.md](./issues/global-alpha-sorting.md)。
- [x] 视锥剔除 + `DrawInstancedIndirect` —— **已实现，但 2026-10-18 实机后再次停用**：引擎 / CS 自身剔除 +
  硬件深度测试已覆盖可见性，自建剔除无收益，且开启时 `Upscaling::EncodeTexture` 计时出现未解释的累积。
  **本项目不需要额外剔除**，代码整块保留注释。见 [design/culling-indirect.md](./design/culling-indirect.md) §20.16。
- [ ] **深度遮挡 / 软粒子取样** 的两条老账已修，实机六条待验 —— 见 [issues/soft-particles-depth.md](./issues/soft-particles-depth.md)。
- [x] **相机 / 坐标空间「粒子相对地形漂移」** 已闭合：根因是粒子 pass 自设视口（NDC→像素），
  改用引擎当前视口后位置正确 —— 见 [issues/camera-space-saga.md](./issues/camera-space-saga.md) §40。

## 10. MVP 骨架蓝图（`GPUParticles` Feature）

> 📦 **本节已移出** → [`design/mvp-blueprint.md`](./design/mvp-blueprint.md)（MVP 范围 / 文件清单 / 已核实 CS API / 数据布局 / 每帧数据流 / 实现状态与验证清单 / 构建环境 / 实现记录）。

## 11. 环境备注

> 📦 **本节已移出** → [`reference/environment.md`](./reference/environment.md#11-环境备注)（工具链 / 构建入口 / 构建产物位置 / 版本基线）。

## 12. 游戏内验证：shader 编译失败的根因与修复（2026-09-28）

> 📦 **本节已移出** → [`issues/deployment-packaging.md`](./issues/deployment-packaging.md#12-游戏内验证shader-编译失败的根因与修复2026-09-28)（「只挂 DLL，没挂 CS 数据包」的完整日志与修复）。

## 13. 打包形态改为「CS 增量 addon」（方向 A，2026-09-28）

> 📦 **本节已移出** → [`issues/deployment-packaging.md`](./issues/deployment-packaging.md#13-打包形态改为cs-增量-addon方向-a2026-09-28)（addon 边界 / 7 文件内容 / 构建脚本 / MO2 部署组合）。

## 14. 问题总账（踩坑记录，2026-09-28 汇总）

> 📦 **本节已移出** → 索引见 [`issues/README.md`](./issues/README.md#原-plan-14-六条坑一句话索引)；
> §14.1–§14.8（部署 / 打包 / MO2 / USVFS）→ [`issues/deployment-packaging.md`](./issues/deployment-packaging.md)；
> §14.9 / §14.9.1（全黑）→ [`issues/deferred-state-backup.md`](./issues/deferred-state-backup.md)。

## 15. 工作边界与协作约定（用户划定，2026-09-28）

> **唯一工作范围 = `D:\Documents\SSEMod\NewMod\`（本项目空间）。**
> 用户原话：「你不要管我 MO2 的事，也不要管我启动了什么 mod，这和你没关系，
> 你只需要管这个项目空间内的东西。」

### 15.1 范围内（本项目负责）

- **代码**：`CommunityShaders\`（fork）内的 `src\`、`src\Features\GPUParticles\`
  （C++ / HLSL / ini）及为它服务的构建配置。
- **构建**：configure / build / 产物生成（`CommunityShaders\build\<preset>\`）。
- **打包**：把产物整理成**可部署的形态**（如 `CommunityShaders\build\ALL\gpuparticles-addon\`）
  + 打包脚本（`tools\*.bat`）。
- **文档**：`docs\` 全目录（总纲 / `design\` / `reference\` / `issues\`）。
- **只读对照**：`extern\`（查 API / 对照上游，不改、不编译）。

### 15.2 范围外（用户自己负责，本项目不介入）

- **Mod Organizer 2 的一切**：`mods\`、`profiles\<profile>\modlist.txt`、
  `ModOrganizer.ini`；mod 的创建 / 启用 / 禁用 / 排序 / 优先级。
- **把产物装进 MO2 或游戏目录**（部署动作本身）。
- **游戏启动与实机测试**：启动 SKSE、看菜单、看画面、取运行期日志
  （`CommunityShaders.log` 等）。
- **实机环境判断**：当前启用了哪些 mod、基础 CS 用哪个版本、是否装了 jiaye 分支等。

### 15.3 交互方式

- **项目内的事**：本项目直接做（读写代码 / 构建 / 打包 / 文档），做完给结论与产物路径。
- **需要实机验证的**：本项目**只输出「怎么验证」+「期望看到什么」**
  （如日志应出现哪一行、菜单应出现哪个开关），由**用户执行后回报结果**；
  本项目据回报改项目内的代码 / 文档。
- **疑似 MO2 侧问题**：**只在文档里说明**（现象 + 建议），**不动手改**。

### 15.4 已发生的越界（记录在案，不再复现）

在识别出「只发 DLL」根因（[issues/deployment-packaging.md](./issues/deployment-packaging.md) §14.1）后，
本项目曾做过**直接作用于用户 MO2 环境**的操作：

- 用 fork 的**完整 AIO 树**覆盖 MO2 mod `CommunityShaderTest`；
- 在 `C:\Mod Organizer 2\mods\` 下新建 `GPUParticles-Addon` 并拷入增量包；
- 备份 `profiles\mod test\modlist.txt` 并计划直接编辑它（增删 mod、改启用状态）。

**这些 MO2 侧改动一律留给用户自行处置，本项目不再触碰。**
本项目对「方向 A」的交付物**只到 `build\ALL\gpuparticles-addon\` + 打包脚本为止**。

## 16. 方向 A：功能完善实施计划（贴图 / 软粒子 / 曲线，2026-09-29）

> 📦 **本节已移出** → [`design/appearance-features.md`](./design/appearance-features.md)
> （任务 1 贴图采样 / 任务 2 软粒子 / 任务 3 四点曲线、数据布局变化、门禁与实机验收清单）。

## 17. 性能问题记录与优化路线（待优化，2026-09-29）

> 📦 **本节已移出** → [`issues/performance.md`](./issues/performance.md#17-性能问题记录与优化路线待优化2026-09-29)
> （现象与基线 / 已核实事实 / 归因假设 / A/B/C 实验设计 / 优化路线）。

## 18. 版本基线与「全黑」结论（2026-09-29）

> 📦 **本节已拆分**：§18.1 版本基线 → [`reference/environment.md`](./reference/environment.md#181-版本基线对齐)；
> §18.2「全黑」的最终结论 → [`issues/deferred-state-backup.md`](./issues/deferred-state-backup.md#182-全黑的最终结论)。

## 19. 性能根因定位与修复：每帧 `Reset()` 重建资源 + 重编译 shader（2026-09-30）

> 📦 **本节已移出** → [`issues/performance.md`](./issues/performance.md#19-性能根因定位与修复每帧-reset-重建资源--重编译-shader2026-09-30)
> （调用链 / 日志铁证 / §17 更正 / 修复 / 门禁 / 实机验证结果）。

## 20. 任务：视锥剔除（§5.8）+ `DrawInstancedIndirect` —— 已实现（2026-09-30）

> 📦 **本节已移出** → [`design/culling-indirect.md`](./design/culling-indirect.md)
> （含四次崩溃复盘：`StructuredBufferDesc` 误用 / `DRAWINDIRECT_ARGS` 组合坑）。

## 21. 任务：把粒子硬上限做成可配置（`ParticleCapacity`，2026-10-01）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#21-任务把粒子硬上限做成可配置particlecapacity2026-10-01)。

## 22. 任务：修复 `FollowPlayer` 不可见 + 让 `ParticleCapacity` 真正运行时生效（2026-10-01）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#22-任务修复-followplayer-不可见--让-particlecapacity-真正运行时生效2026-10-01)。

## 23. 任务：`FollowPlayer` 的真正相机相对修复 + 粒子计数读数（2026-10-01 续）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#23-任务followplayer-的真正相机相对修复--粒子计数读数2026-10-01-续)。

## 24. 任务：暂时停用自定义视锥剔除（CullCS，2026-10-01 续）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#24-任务暂时停用自定义视锥剔除cullcs2026-10-01-续)。

## 25. 修复：FollowPlayer 发射源改用玩家引用坐标（2026-10-02）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#25-修复followplayer-发射源改用玩家引用坐标2026-10-02)。

## 26. 修复：粒子 `position` 全程改用绝对世界坐标（相机相对空间跨帧漂移）（2026-10-02）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#26-修复粒子-position-全程改用绝对世界坐标相机相对空间跨帧漂移2026-10-02)。

## 27. 二次修复：VS 阶段的 `register(b12)` 相机位置不可靠（2026-10-02）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#27-二次修复vs-阶段的-registerb12-相机位置不可靠2026-10-02)。

## 28. 三次修复：相机位置改取渲染器 shadow state 的眼睛位置（2026-10-02）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#28-三次修复相机位置改取渲染器-shadow-state-的眼睛位置2026-10-02)。

## 29. 语义修正：FollowPlayer 关闭时 offset 不再折叠，范围扩到 ±4096（2026-10-02）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#29-语义修正followplayer-关闭时-offset-不再折叠范围扩到-40962026-10-02)。

## 30. 定位中：CPU 侧全部排除，根因锁定 `register(b12)` 的 `CameraView` 矩阵（2026-10-05）

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#30-定位中cpu-侧全部排除根因锁定-registerb12-的-cameraview-矩阵2026-10-05)。

## 31. The Real Root Cause & Fix (Phase 5)

> 📦 **本节已移出** → [`issues/camera-space-saga.md`](./issues/camera-space-saga.md#31-the-real-root-cause--fix-phase-5)
> （原文为 `###` 三级标题；含 §31.1–§31.9 探针、雾采样落地、`SampColorSampler` 编译错误等）。

## 32. Step 3 多发射器同点渲染：A+B+C 探针（2026-10-07）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#32-step-3-多发射器同点渲染abc-探针2026-10-07)。

## 33. Step 2 完整发射：D6 爆发 + D1 余数/Distance + D7 汇总告警 + 调试入口（2026-10-08）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#33-step-2-完整发射d6-爆发--d1-余数distance--d7-汇总告警--调试入口2026-10-08)。

## 34. 爆发触发模型 + 面板可见性 +「INI 不许骗人」（2026-10-08）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#34-爆发触发模型--面板可见性--ini-不许骗人2026-10-08)。

## 35. 深度遮挡 + 软粒子取样修正（2026-10-08）

> 📦 **本节已移出** → [`issues/soft-particles-depth.md`](./issues/soft-particles-depth.md#35-深度遮挡--软粒子取样修正2026-10-08)。

## 36. 软粒子深度来源修正 + 投影探针 / 面板读数（2026-10-09）

> 📦 **本节已移出** → [`issues/soft-particles-depth.md`](./issues/soft-particles-depth.md#36-软粒子深度来源修正--投影探针--面板读数2026-10-09)。

## 37. 发射源改写：预设按钮真的移动发射点（2026-10-09 晚）

> 📦 **本节已移出** → [`issues/emission-pool.md`](./issues/emission-pool.md#37-发射源改写预设按钮真的移动发射点2026-10-09-晚)。

## 38. 干预式投影探针：每一项都能单独切掉（2026-10-10）

> 📦 **本节已移出** → [`issues/debug-probes.md`](./issues/debug-probes.md#38-干预式投影探针每一项都能单独切掉2026-10-10)。
