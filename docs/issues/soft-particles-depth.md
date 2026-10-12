# 软粒子与深度遮挡

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「粒子永远画在场景之上（墙后也看得见）」「软粒子几乎不生效、`Softness=1000` 时团中央出现玩家形状亮斑」
> 这两条老账的排查与修复：绑定 DSV 做硬件深度测试、把软粒子取样点从 `ViewToUV` 链改成
> PS 的 `positionCS.xy` 直接 `Load` 深度、以及「粒子自身深度」改用 `SV_POSITION.z`。
> 原出处：`PLAN.md` §35、§36 + `particle-emission-pool.md` §16。
> 相关设计：[外观功能（原 §16.3 的软粒子推导）](../design/appearance-features.md) · [相机/坐标空间](./camera-space-saga.md)

---

## 35. 深度遮挡 + 软粒子取样修正（2026-10-08）

承接 §34（实机 5/5 通过）。本轮修 `§31.9` 的两条老账 **#1 / #2**，并执行用户口径：
**凡是「不确定」的都做成运行时开关**，不写死、不做二选一。设计细节落在
`docs/particle-emission-pool.md` **§16**（含「不确定项 → 开关」表与临时 / 永久标签）。

### 35.1 两条老账

| # | 症状 | 根因 |
|---|---|---|
| 1 | 粒子永远画在场景之上（墙后也看得见整根柱） | `Draw()` 的 `OMSetRenderTargets(..., nullptr)` 没绑 DSV，绘制时没有深度测试 |
| 2 | 软粒子几乎不生效；`Softness = 1000` 时粒子团**中央**出现「玩家形状」亮斑 | `RenderVS.hlsl` 的 `FrameBuffer::ViewToUV` 与实际光栅化投影不一致 ⇒ PS 采错深度的像素 |

共同点是「**深度该按哪个坐标读**」。

### 35.2 修法一：软粒子取样点（#1 的诚实修法）

**不再用 VS 的 `ViewToUV` 链条**，改在 PS 里用 **`positionCS.xy` 直接 `Load` 深度纹理**：

- 依据（推导，非猜测）：本 pass 的视口是**全屏** `0,0,W,H`（`Draw()` 里的 `D3D11_VIEWPORT` 由
  `main.texture` 的 desc 构造）⇒ 光栅化交给 PS 的 `positionCS.xy` **就是**深度纹素坐标，
  不经 NDC→UV→动态分辨率（`GetDynamicResolutionAdjustedScreenPosition`）那一串；
- 量纲不变：`SharedData::GetScreenDepth(raw)` 仍给出与「粒子自身深度」同量纲的视空间线性深度
  **【§36.2 订正（2026-10-09）】**：当时这里写的是 `-viewPosition.z`，但那个符号**从未被验证**；
  现已改为**不依赖符号**的写法（PS 用自己的 `SV_POSITION.z` 过同一个 `GetScreenDepth()`），见 §36.2；
- 旧路径**保留为临时探针**（面板 `Soft Particle UV`），实机对照一次后删掉错的那条（§16.4）。

### 35.3 修法二：遮挡（#2）

- 绑 `depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]` 作 OM 的 DSV（与
  `TerrainBlending.cpp:149` 同一取法），配 `DepthEnable = TRUE` / `DepthWriteMask = ZERO` /
  `DepthFunc = LESS_EQUAL` 的深度状态。**用硬件逐像素测试，不是 PS `discard`**；
- 语义：`occlude = DepthOcclusion ? (depthTest != Off) : (depthTest == On)`；`Inherit` 跟随面板总开关，
  `On` / `Off` 是内容侧显式覆盖（`[Emitter] DepthTest`，非法值告警 + 回退 `Inherit`）；
- DSV **只绑一次**（有发射器要遮挡时），循环里逐发射器只交换深度状态指针。**「不遮挡」要显式给一个
  `DepthEnable = FALSE` + 写掩码 ZERO 的状态**：传 `nullptr` 等于恢复 D3D11 默认态（= 开测试 + 写深度），
  那样 `DepthTest = Off` 的发射器仍会被墙挡住，还会把粒子深度写进场景深度缓冲；
- **两个新发现的坑**（本轮实测 / 静态复核得到，已处理）：
  1. `D3D11ScopedPostFxBackup` 覆盖 PS `b0..b1`（`kPSCBs = 2`）⇒ 软粒子探针走
     `PerFrameData::padding0` 这一个**闲置 dword** + `PSSetConstantBuffers(0, 2, ...)`，
     **不动** 任何结构体布局、不加 define 变体（2 轴 × 2 值会变成 4 份 PS）；
  2. **同一纹理不能同时是 DSV 与 SRV**，D3D11 会**静默解绑**冲突的 SRV。软粒子读的 `t17`
     可能正是主深度缓冲（TB 关时）⇒ 同资源那帧 `fade` 读到空槽。处理：一行诊断日志
     （`t17IsSameResource=`）+ 同资源时一条 `warn` 说明后果与绕法 + 绘制后**重绑 `t17`**。

### 35.4 验证

- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`；
- `tools\cs-check-shaders.bat` → **7/7** `EXIT=0`；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`（**本轮改了 shader，必跑**）；
  `RenderPS.hlsl` 3770 B → 5569 B；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- `default.ini` × 4 份同哈希 `9562C23C…`（7941 B）；
- **实机待验六条**见 `docs/particle-emission-pool.md` **§16.6**（墙后遮挡 / 半穿遮挡 / 软 UV 对照 /
  地面交汇单调性 / 逐发射器开关 / 一行日志）。

### 35.5 明确不做（下一轮）

近裁剪面裁切；粒子与地形的碰撞；遮挡的性能档位。

---

## 36. 软粒子深度来源修正 + 投影探针 / 面板读数（2026-10-09）

承接 §35（实机 5/5 通过）。本轮**不修改粒子行为**，只做两件事：**(A)** 把软粒子深度的来源改对
（§35 遗留的 `#1` 前半「`Softness` 几乎不动」）；**(B)** 把「哪一团在绕相机」从推理题变成读数题 ——
渲染链上的相机输入已逐项实测正确（§4.2 / §4.6 / §30.4 / §30.7 / §31.1），
继续纸面推理的边际收益已经为零。

设计细节落在 `docs/particle-emission-pool.md` **§17**（读数表 / 5 个投影模式 / 日志判读 / 门禁 / 实机待验）。

### 36.1 本轮的两条产出

| # | 产出 | 性质 |
|---|---|---|
| A | 软粒子 fade 与近处淡出改用 **PS 自己的 `SV_POSITION.z`** 过 `SharedData::GetScreenDepth()` | **永久修复**（消除手性假设） |
| B | `Debug` 区读数（源 / 相机 / `dEye` / 预测 UV / 每个发射器的 `ParticlePos` 与 UV）+ `Projection Probe`（5 模式 + 注入坐标 + 3 预设）+ live `DIAG` / `DIAGP` / `DIAGR` | **临时探针**（拿到表即删） |

### 36.2 为什么不是「把符号改回来」，而是换来源

`§35.2` 的写法是 VS 传 `-viewPosition.z` 当正深度。它**只在视空间前向为 −Z 时**成立；
前向为 +Z 时 `fade` 恒为 1（`sceneDepth − 负值` 永远 ≥ `softness`）⇒ 软粒子**静默失效**，
而 Sprite 本身看不出异常。当时**从未验证过这个符号**，本轮也不再猜：

- `SV_POSITION.z` **就是**该像素写进深度缓冲的值（遮挡 pass 把它交给硬件深度测试，实机已证明逐像素正确）；
- 场景深度与粒子深度因此走的是**同一个** `GetScreenDepth()` ⇒ 相减不含任何手性假设；
- 这正是 CS 自带引擎着色器的做法：`Lighting.hlsl:956` `SharedData::GetScreenDepth(input.Position.z)`。

`viewDepth` 这条通道（VS `TEXCOORD2` → PS）**整体删除**；`screenUV` 保留，供 `Soft Particle UV` 探针对照。

### 36.3 探针为什么不写进粒子缓冲

注入位置走 **`PerFrameData::debugParticlePos`（`b1`）**，在 **Emit / Simulate 之后**上传，
`RenderVS.hlsl` 是它唯一的消费者 ⇒

1. 粒子缓冲里永远是**仿真自己的输出**，面板的 `ParticlePos` 读数因此可以和「画在哪」直接对比；
2. `PerFrameData` 32 B → **48 B**，四个 shader 的镜像块同步（「四份逐字节一致」纪律不变）；
3. 探针关闭时该字段为 0、模式位为 0 ⇒ **出货路径逐像素不变**。

> **订正（2026-10-09 晚 → [§37.3](./emission-pool.md)）**：第 1 条「粒子缓冲里永远是仿真自己的输出」在当前实现下
> **只在面板的 `Override Emission Source` 关闭时成立**。该勾选（[§37](./emission-pool.md) 新增，运行期、不落盘）会让
> `ResolveWorldOrigin()` 直接返回探针三元，于是仿真**就在那一点生成**、`EmitterData::position` /
> `prevPosition` 也由它生成 ⇒ 此时「粒子读数 ≈ 注入位置」是构造使然，**不再**是「仿真独立产出」的证据。
> 探针本身（`debugParticlePos` → `RenderVS` 的 5 个模式）依旧不写粒子缓冲，这部分不变。

### 36.4 验证（门禁实测）

- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`；
- `tools\cs-check-shaders.bat` → **7/7** `EXIT=0`（warning 仅 `ExponentialHeightFog.hlsli` 与
  `EmitCS.hlsl:64` 的两条历史项）；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`（**改了 shader，必跑**）；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- 未新增 / 删除 shader 文件 ⇒ **不抬** feature ini 版本；Emitter INI 与 `default.ini` × 4 **未动** ⇒ 哈希不变。

> 途中一个编译错误值得记：`globals::game::perFrame` 是 `REL::Relocation<ID3D11Buffer**>`，
> **不能**当 bool 用（`error C2440`）；沿用 `Draw()` 里既有的 `*globals::game::perFrame` 写法即可。

### 36.5 实机待验（交给用户，四步）

见 `docs/particle-emission-pool.md` **§17.8**：① 面板读数一行 → ② 只转视角再读一行 →
③ 勾 `Measure On Screen`，把 `DIAGR peak` 与预测 `UV` 对比 → ④ 顺手重验软粒子
（`SoftenNearFade = 100` 应让贴脸粒子消失；`Softness` 12 ↔ 48 淡出距离单调）。
**结论只有三种**：数据侧问题（回 §4.5 / §29）／顶点阶段问题（进 §17.7 Phase 2）／
「我们看错了另一团云」（改去看正确对象）。

### 36.6 订正与撤回

1. **撤回**：本轮讨论初期曾把「粒子随相机移动」解释为「**正常的视差 / 透视效应**」。该解释**是错的**，
   也不被用户接受 —— 世界锚定的云在相机旋转时只会**改变屏幕位置**，不会**粘在相机上**。
   §17 的读数区正是为了不再出现这类口头解释而做。
2. `§35.2` 第 2 条「与 `-viewPosition.z` 同量纲」中的**符号前提**未经验证，已在 §36.2 改为不依赖符号。
3. `§31.9 #1` 的**后半**（`Softness = 1000` 时团中央出现「玩家形状」亮斑）此前归因于 `ViewToUV` 错位，
   §35 已改用 `positionCS.xy` 直接 `Load` 深度；本轮 §17.5 只动**粒子自身深度**这一侧。
   两条合起来构成 `#1` 的完整闭合 —— 状态更新为「**待 §17.8 ④ 实机确认后关闭**」。
4. 新增的**每帧不变量** `DIAG ... b1MatchesB12=`：若出现 `false`，说明这次绘制用的相机位置与引擎当帧
   不一致，那是一条**独立**故障线，必须先处理。

### 36.7 明确不做（下一轮）

1. `RenderVS` 的 debug UAV 三方对比（Phase 2）—— **只在** `probeNdc ≠ DIAGR peak` 时才做；
2. 清理 `#if 0` 的旧 `DIAG / DIAGM / DIAGB` 探针块（已标注「被 §17 取代、且已不能编译」）——
   等 §17 读数定案后与临时探针一并删；
3. `FollowOffset` / `FollowPlayer` 语义重整（与本轮无关）。

---

## 附：`particle-emission-pool.md` §16 —— 深度遮挡 + 软粒子取样修正（设计细节版，2026-10-08）

> §14/§15 把粒子的**发射与可观测性**做对了；本轮动的是**画面正确性**的两条老账（`PLAN.md` §31.9 的
> #1 / #2），并顺手把「不确定的东西」全部做成**运行时开关**（用户口径：不写死就不需要二选一）。
> 与上文 `PLAN.md §35` 是**同一轮工作的两个视角**：§35 是任务记录，本节是设计细节（含「不确定项 → 开关」表）。

### 16.1 要修的两件事（都是实机看到的，不是推测）

| # | 现象 | 老结论（当时的诊断） |
|---|---|---|
| 1 | 粒子永远画在场景之上：站在墙后的粒子柱也能看见整根 | `OMSetRenderTargets(..., nullptr)` 没绑 DSV，绘制时**根本没有深度测试** |
| 2 | 软粒子几乎不生效：改 `Softness` 基本没反应；`Softness = 1000` 时粒子团**中央**出现一块「玩家形状」的亮斑 | `RenderVS.hlsl` 的 `FrameBuffer::ViewToUV(viewPosition)` 与实际光栅化投影不一致，PS 按错误的 UV 采样深度 |

两者是同一类问题的两面：**深度数据该被谁读、按哪个坐标读**。

### 16.2 改动面（本轮）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | 新增 `enum class DepthTest { Inherit, On, Off }`、`EmitterDefinition::depthTest`；新增探测枚举 `DepthFunc` / `SoftParticleUV`；`Settings` 新增 `DepthOcclusion`（bool）+ `DepthFuncMode` / `SoftParticleUVPath`（int）；新增 `occludeDepthStates[2]` / `depthStateFunc` / `depthDiagnosticsLogged` / `kPerFrameFlagSoftUVPositionCS`；新增 `EnsureDepthStates()` |
| `src/Features/GPUParticles.cpp` | `LoadEmitterIni()` 解析 `[Emitter] DepthTest`（非法值告警 + 回退 `Inherit`）；新增 `EnsureDepthStates()`；`SetupResources()` 调用它；`Draw()` 绑 `kMAIN` DSV、逐发射器换深度状态、打一行诊断、结束后重绑 `t17`、把软粒子 UV 探针写进 `PerFrameData::padding0`；PS 常量缓冲改为绑 `b0..b1`；面板新增 `Depth` 分组（总开关 + 两个探测下拉）与每行 `depth:` |
| `features/.../RenderPS.hlsl` | 声明 `cbuffer PerFrameCB : register(b1)`（只声明头 16 B）；软粒子取样按 `GPUParticles_Flags` bit0 在 **`positionCS.xy` 直接 `Load`** 与旧的 `screenUV` 之间分支 |
| `features/.../RenderVS.hlsl` | **一字未改**：`screenUV` 仍照旧算出来，给上面那条旧路径当探针对照用 |
| `default.ini` × 4 份仓库副本 | `[Emitter]` 新增 `DepthTest = Inherit` + 三种取值的用例注释 |

### 16.3 遮挡的语义（锁定，勿再回退）

1. **用硬件逐像素深度测试，不是 PS `discard`**。绑
   `depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]` 作 OM 的 DSV，配一个深度状态。
   理由：`discard` 放弃早期深度剔除，sprite 仍留在本 pass 的深度缓冲里，而「一半在柱子后面被切掉」
   固定功能管线本来就做对了；
2. **深度状态**：`DepthEnable = TRUE` / `DepthWriteMask = ZERO` / `StencilEnable = FALSE` /
   `DepthFunc = LESS_EQUAL`。写掩码为零有两条理由：粒子是透明 sprite（写深度会把后面的粒子也遮掉），
   而且**本 pass 之后的所有效果**都会拿一个「没有几何体产生过的深度」去比；
3. **比较方向是推导出来的**：主深度缓冲非 reversed Z（`SharedData::GetScreenDepth` 的线性化
   `CameraData.w / (-depth * CameraData.z + CameraData.x)` 就是这个前提）⇒ 近处存的值更小 ⇒ `LESS_EQUAL`。
   它是推导值不是猜测，但仍做成开关（§16.4）；
4. **遮挡语义（总开关与逐发射器的关系）**：

   ```
   occlude = settings.DepthOcclusion ? (depthTest != Off) : (depthTest == On)
   ```

   `Inherit` 跟随面板总开关；`On` / `Off` 是内容侧的**显式覆盖**，任何情况下都赢。默认 `Inherit`
   ⇒ 一份没写这一行的 INI，行为完全由面板决定（这就是「总开关有意义」的意思）。面板每行显示
   **解析后的结果**（`on` / `off` / `on (inherit)` / `off (inherit)`），不是 INI 里的原始字；
5. **DSV 只绑一次，深度状态逐发射器换**。绑 DSV 与「要不要测试」是两件事：没有深度状态时绑了 DSV
   也不会测。所以「至少有一个发射器要遮挡」时才去取 DSV，循环里只做指针交换；
6. **「不遮挡」必须是一个显式状态，不能是 `nullptr`**（本轮改代码时抓到的一个真坑）：传 `nullptr` 给
   `OMSetDepthStencilState` 是**恢复 D3D11 默认态**，而默认态是**开深度测试 + 写掩码 ALL**。
   于是只要绑了 DSV，`DepthTest = Off` 的发射器照样被墙挡住，而且**把粒子深度写进了场景深度缓冲**，
   后面所有 pass 都会拿它去比。所以另建 `noDepthTestState`（`DepthEnable = FALSE` + 写掩码 ZERO），
   只有「一个 DSV 都没绑」时 `nullptr` 才与旧行为等价。

### 16.4 不确定项 → 运行时开关（本轮的纪律）

> 原则：**凡是「我想不出唯一正确答案」的，就做成开关 + 写出观测判据 + 写清何时删除**。
> 由此分两类：**临时探测**（观测一次就删）与**永久开关**（内容 / 性能权衡，长期保留）。

| 项 | 为什么不确定 | 类型 | 默认值 | 观测判据 | 何时删 |
|---|---|---|---|---|---|
| 深度比较方向（`Settings::DepthFuncMode`） | 推导是 `LESS_EQUAL`，但读法错**不是画面变难看，而是整团粒子消失** —— 代价太大，不值得赌 | **临时探测** | `Less Equal` | 开遮挡后粒子**成片消失** ⇒ 翻成 `Greater Equal`；翻对了就是它 | 实机对照一次后，把赢的写死、删掉枚举与下拉 |
| 软粒子取样点（`Settings::SoftParticleUVPath`） | `positionCS.xy` 是推导值（全屏视口 ⇒ 等于深度纹素坐标），但这是**上次栽过的地方**（§31.9 #1） | **临时探测** | `positionCS` | 同场景切两次：`positionCS` 能否让墙 / 地面交界柔和淡出，`viewToUV` 是否复现「玩家亮斑」 | 对照一次后删掉输的那条分支 |
| 遮挡总开关（`Settings::DepthOcclusion`） | 内容 / 性能权衡，且用户可能想随时对比开 / 关 | **永久开关** | 开 | —— | 不删 |
| 每发射器 `[Emitter] DepthTest` | 内容语义（光柱要能穿墙、尘要在墙角被挡） | **永久键** | `Inherit` | —— | 不删 |
| DSV 与 `t17` 是否同一资源 | 依赖加载顺序（TB 开 ⇒ `t17` 是它自己的 16 位深度副本，不冲突） | **日志观测项** | —— | 日志 `t17IsSameResource=` | 观察到「不同资源」后删掉那条警告，只留一行 info |

**为什么软粒子的探针走 `b1` 的一个闲置 dword，而不是 PS 的 define 变体**：`BlendMode` 与
`SoftParticleUV` 是两个**独立**的轴，用 define 变体就成了 2 × 2 = 4 份 PS（4 个成员、4 次编译、4 种回退），
而 `PerFrameData::padding0` 本来就是一个**没有任何消费者**的 dword ⇒ 布局零改动、绑定零新增
（`D3D11ScopedPostFxBackup` 已覆盖 PS `b0..b1`，见 [CS-feature-map.md §3.4](../reference/CS-feature-map.md)、`D3D11StateBackup.h:182`），
探针要删的时候就是「去掉一个 if 分支 + 一个赋值」。（`BlendMode` 那条轴仍是 define 变体，那是**永久**特性。）

**已知副作用（写下来，别让下一个人重新发现）**：D3D11 **不允许同一张纹理同时是 DSV 与 SRV**，而且它的
处理方式是**静默把冲突的 SRV 解绑**（资源级判定，`views[0]` 与 `views[1]` 也算同一资源）。软粒子读的
`t17` 就可能正好是主深度缓冲 ⇒ 绑 DSV 的那一帧 `fade` 读到空槽。`Draw()` 因此：① 打一行诊断
（`dsv` / `depthStates` / `comparison` / `softUV` / `t17` / `t17IsSameResource`）；② 同资源时补一条 `warn`
说明后果与两个绕法（开 TB，或 `Softness = 0`）；③ 绘制结束后**重绑 `t17`**，避免把空槽留给本帧后续的
pass —— 这类「状态没还回去」正是本项目两次「场景全黑」的成因（[PLAN.md §14.9](./deferred-state-backup.md)）。

### 16.5 门禁与部署实测

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`（`GPUParticles.cpp` 重编，无 `: error`） |
| Shader 门禁 | `tools\cs-check-shaders.bat` | **7/7** `EXIT=0`；既有 `X4000` 告警照旧（`ExponentialHeightFog.hlsli:46`、`EmitCS.hlsl:61`） |
| Shader 打包 | `tools\cs-prepare-shaders.bat` | `PREPARE_SHADERS_EXIT=0`，`Copying changed shaders into AIO/Shaders`；`RenderPS.hlsl` 3770 B → **5569 B** |
| addon 包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`，`Shaders\GPUParticles\RenderPS.hlsl` = **5569 B** |
| INI 一致性 | `Get-FileHash` × 4 份 | 同哈希 `9562C23C2105F241148724847C65F7AEACA7F3BD27FF5B5E2C84949496E94CF7`，**7941 B** |

> 本轮**动了 shader**，所以 `cs-prepare-shaders.bat` 是**必跑项**（不跑，游戏里跑的仍是旧的
> `RenderPS.hlsl`）。没有新增 / 删除 shader 文件 ⇒ 数据包里的 shader 集合未变 ⇒ **不抬** feature ini
> 的版本号（与 §15.2 同一判据）。

### 16.6 实机待验（交给用户，六条）

1. **墙后遮挡**：把粒子柱挪到墙 / 柱子后面 ⇒ 被挡住的部分**整块消失**（不是变淡）。若**整团**消失，
   去面板把 `Depth Function` 翻成 `Greater Equal`；
2. **半穿遮挡**：粒子柱**一半**插进柱子 / 地面 ⇒ 沿几何轮廓切开，**露出的另一半照旧正常**
   （这条才证明是逐像素，而不是整团开 / 关）；
3. **软粒子取样对照**：同一场景把 `Soft Particle UV` 在 `positionCS` / `viewToUV` 之间各切一次
   ⇒ 记录哪一条能让墙 / 地面交界出现柔和淡出、哪一条复现「玩家亮斑」；
4. **软粒子地面交汇**：粒子团穿过地面 ⇒ 底部**柔和淡出**；把 `Softness` 从 `12` 调到 `48`
   ⇒ 淡出**距离明显变长**（单调）；
5. **逐发射器开关**：拿两份 INI（一份不动、一份写 `DepthTest = Off`），粒子柱穿墙时 ⇒ **只** `Off`
   的那份穿墙；再把面板 `Depth Occlusion` 关掉 ⇒ 两份都穿墙（`Inherit` 跟随总开关）；
6. **一行日志**：日志里应有且仅有一条
   `[GPU Particles] Depth occlusion: dsv=... depthStates=true comparison=... softUV=... t17=... t17IsSameResource=...`，
   外加一条 `Occlusion depth states built`。

> 拿到 1–4 的结果后，本轮的**两个临时探针就可以删**（§16.4 的「何时删」列），
> 剩下的就是两个永久开关 + 一列 `depth:` 显示。

> **§17 追记（2026-10-09）**：上面 **③ ④** 依赖的软粒子深度在 §17.5 **换了来源**
> （VS 的 `-viewPosition.z` → PS 自己的 `SV_POSITION.z`），因此这两条的结论要在 §17 落地后**重验一次**；
> **① ② ⑤ ⑥**（遮挡侧）不受影响。

### 16.7 明确不做（下一轮）

1. **近裁剪面裁切**（粒子贴脸时的硬切）；
2. **粒子与地形的碰撞 / 贴合**；
3. 遮挡的**性能档位**（现在是「要么全测、要么不测」；真出现瓶颈再说）。