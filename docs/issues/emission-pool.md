# 发射 / 粒子池 问题（Emission & Pool）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「粒子硬上限可配置」「多发射器渲染到同一世界位置」「Step 2 完整发射」「爆发触发模型」「发射源改写」
> 这一组与**发射子系统 / 全局粒子池**有关的问题。
> 原出处：`PLAN.md` §21、§32–§34、§37 + `particle-emission-pool.md` §12–§15。
> 相关设计：[发射池设计 D1/D2/D4/D5/D6/D7](../design/emission-pool.md) · [MVP 蓝图](../design/mvp-blueprint.md)
> 相关排查：[相机/坐标空间](./camera-space-saga.md) · [软粒子/深度](./soft-particles-depth.md) · [调试探针](./debug-probes.md)

---

## 21. 任务：把粒子硬上限做成可配置（`ParticleCapacity`，2026-10-01）

> 背景：§5 决策表把「缓冲容量」定成**编译期常量** `kMaxParticles = 16384`（1 MiB），理由是
> `SetupResources()` 早于 `DataLoaded()` 运行，那时 emitter 还没载入，缓冲大小无法依据内容决定。
> 本节把该常量换成**用户可编辑、运行时可生效**的 `Settings::ParticleCapacity`，目的是给 [§20 剔除](../design/culling-indirect.md)路径留出足够的压力测试空间 —— 16384 槽位太小，开不开剔除都看不出差别，这也是 §20.10 一直
> 没能给出定论的原因之一。

### 21.1 目标与边界

| 项 | 内容 |
|---|---|
| **做** | 硬上限从常量改为设置项（GUI 滑块 + 设置文件 `ParticleCapacity`）；值域钳制；运行时「Apply Capacity」重建缓冲并重载 emitter |
| **不做** | 按 emitter 分别分配（仍是所有 emitter 共用一个槽位池）；不重建的原地 resize；把容量写进 HLSL —— 着色器只认 CB 里的 `emitter.maxParticles`，**无需重编**（已核对 `CullCS.hlsl` 第 38 行） |

### 21.2 改动清单

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `#include <algorithm>`；`kMaxParticles = 16384` → `kDefaultParticleCapacity = 1048576` / `kMinParticleCapacity = 1024` / `kMaxParticleCapacity = 4194304`；`Settings` 增 `uint32_t ParticleCapacity`；增 `GetParticleCapacity()`（`std::clamp`） |
| `src/Features/GPUParticles.cpp` | NLOHMANN 宏加 `ParticleCapacity`（持久化）；`kMaxParticles` 的 4 处使用改为 `GetParticleCapacity()`（INI 钳制 / 粒子缓冲 / 可见列表 / dispatch 活跃上限）；`DrawSettings()` 增 `SliderInt` + 「Apply Capacity」按钮 |

默认值 1048576 槽位 × 64 B = **64 MiB**；上限 4194304 × 64 B = **256 MiB**。

### 21.3 三个关键点

1. **所有消费者都走 `GetParticleCapacity()`**：设置文件人工可编辑、能写任意整数，所以在唯一入口做
   `std::clamp`，避免越界尺寸进 D3D。
2. **容量只在「创建缓冲」时读取**：`CreateParticleBuffer()` / `CreateCullingResources()` 各读一次并
   缓存进局部变量，保证缓冲与其 SRV/UAV 尺寸一致，不会中途变化。
3. **「Apply Capacity」= 重建 + 重载**：按钮里 `CreateParticleBuffer()` → `CreateCullingResources()`
   （try/catch 降级）→ `LoadEmitters()`；后者让 `LoadEmitterIni()` 用新容量重新钳制每个 INI 的
   `MaxParticles`，所以改完滑块不必重启。

### 21.4 验证记录（2026-10-01，命令 + 产物）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量门禁 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`；`Deferred.cpp` / `GPUParticles.cpp` / `Globals.cpp` / `Feature.cpp` 四个 TU 重编，**零错误零警告** |
| AIO 打包 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`Generating prepare_aio.stamp` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` **7 文件** |
| 产物 | `dir` 三处 DLL | `21,330,944 B / 2026-10-01 01:07`，三处**完全一致**（`build\ALL\Release`、`aio\SKSE\Plugins`、`gpuparticles-addon\SKSE\Plugins`） |

### 21.5 实机验证步骤（交给用户执行）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 打开 GPU Particles 设置，把 `Particle Capacity` 拉大到 ~1000000，点「Apply Capacity」 | 不崩；日志出现 emitter 重载；INI 的 `MaxParticles` 按新容量重新钳制 |
| 2 | 在提高后的容量下对比 `Frustum Culling` 开 / 关 | 此时应有**可见的**帧率差异（16384 槽位时差异过小） |
| 3 | 退出游戏后检查设置文件 | `ParticleCapacity` 被正确持久化 |

### 21.6 遗留

- 诊断用的 4 条 `logger::info`（含 `Culling: visible list ready`）仍在，**待实机确认后再删**（与 §20.12 的遗留同批处理）；`CreateCullingResources` 外层 try/catch **保留**（剔除失败应降级不崩）。
- §5 决策表中「编译期常量 `kMaxParticles = 16384`」已加删除线并前向引用到本节。
- ⚠️ 本节的「Apply Capacity」按钮**已被 [§22](./camera-space-saga.md) 删除**：容量改为「编辑落定后由 `Draw()` 自动重建」，
  所以 §21.3 ③ 与 §21.5 步骤 1 的「点按钮」描述作废（现在只需松开滑块）。

---

## 32. Step 3 多发射器同点渲染：A+B+C 探针（2026-10-07）

> 继 §31 之后的新故障：**三个 emitter（INI 各自不同的 `[Shape] Position`）渲染到同一世界位置**，
> 三团粒子重叠。`GPUParticles.cpp` / `EmitCS.hlsl` / `SimulateCS.hlsl` / `RenderVS.hlsl` / `GPUParticles.h`
> 已逐行静态审计，**未发现代码 bug**。唯一未证实的假设是 `particle-emission-pool.md` §12.1 的
> 「`StartInstanceLocation` 抬升 `SV_InstanceID`」。

### 32.1 根因假设

`RenderVS.hlsl:58` 用 `slotIndex = instanceID`（**不加** `slotBase`），`slotBase` 交给
`GPUParticles.cpp:1564` 的 `DrawInstanced(4, quota, 0, definition.slotBase)` 的第四个参数抬升。
MSDN 只说 `StartInstanceLocation` 是「added to each index」，**没有明确它抬升 `SV_InstanceID` 的起始值**。
若 D3D11 不这么做，三次 draw 都从 `SV_InstanceID = 0` 起，全部读 emitter 0 的 `[0, quota)` ⇒
**三团重叠**，与现象完全吻合。

### 32.2 探针 A / B / C（本轮加入，`src/Features/GPUParticles.cpp`）

- **A**：`LoadEmitterIni():305` 的 loaded 日志追加 `Shape.Position / radius / spawnRate`；
  `LoadEmitters()` 在 FCFS 循环之后（`:171` 之后）追加**每发射器一行**汇总 `name / slotBase / quota / pos`。
- **B**：`BuildEmitterData():411` 的**一次性** `Origin` 日志由 `static bool loggedOriginSpace` 改为
  **按 `emitterIndex` 各一次**（`eastl::vector<uint8_t>` 记录），并补打 `emitterIndex / name / INI pos /
  radius / spawnRate`。
- **C**：`Draw()` 在 Emit+Simulate 之后、渲染循环之前，用 `#if 1` 的 `DIAGP` 块回读 `particleBuffer`
  （staging + `Map`）：每个 emitter 区间前 2 个存活槽的 `pos / dEye / vel / life` + 存活计数，另回读
  `deadCountBuffer` 打每发射器 `head_i`。原先的 `#if 0` 旧块引用已不存在的 `activeSlots`，本轮重写为
  逐 emitter 扫描。

### 32.3 安全修法 D（不在本轮实施）

```
GPUParticles.cpp: DrawInstanced(4, quota, 0, definition.slotBase)  →  DrawInstanced(4, quota, 0, 0)
RenderVS.hlsl:    slotIndex = instanceID                          →  slotIndex = emitter.slotBase + instanceID
```

`slotBase` 已在 `EmitterData`（`EmitterCB@b0`，VS 本就绑定），修法 D **无需新增绑定**，且与 D3D 语义无关、
恒正确。待 A/B/C 实机数据区分「INI 数据问题」与「渲染偏移问题」后再决定是否施加。

> 注：本节写于决定之前。实机数据已定案，**修法 D 已施加**，见 §32.5。

### 32.4 部署提醒

`build\ALL\aio\` / `build\ALL\gpuparticles-addon\` 的 `Emitters\default.ini` 与 AIO shader 为**旧副本**
（10/1、10/2），与 `package\` / 源码不一致。实机测试前必须先刷新部署。

### 32.5 定案与施加修法 D（2026-10-07）

实机探针数据的合并判据：**A 不同 + C 不同 + 仍只有一团** ⇒ 坐实 §32.1 的假设
（`StartInstanceLocation` **不**抬升 `SV_InstanceID`），三次 draw 全读 emitter 0。据此**施加修法 D**：

- `src/Features/GPUParticles.cpp` `Draw()`：`DrawInstanced(4, quota, 0, definition.slotBase)`
  → `DrawInstanced(4, quota, 0, 0)`；订正循环上方旧注释。
- `features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl`：`slotIndex = instanceID`
  → `slotIndex = emitter.slotBase + instanceID`（`GPUPARTICLES_VISIBLE_LIST` 分支同步为
  `GPUParticles_VisibleList[slotIndex]`）；订正文件头注释。

`slotBase` 已在 `EmitterCB@b0`，无新绑定；`EmitCS` / `SimulateCS` / `RenderVS` 三处索引公式现已一致。
`tools/cs-check-shaders.bat`（两种 define）→ `RENDER_VS_EXIT=0` / `RENDER_VS_CULLED_EXIT=0`；
`tools/cs-build-task.bat` → `TASK_BUILD_EXIT=0`。AIO shader（`RenderVS.hlsl`）与 `default.ini` 已刷新部署。

**部署提醒**：本轮只刷新了仓库内 `build\ALL\aio` / `gpuparticles-addon`；实机测试前需把 `build\ALL\aio\`
覆盖进游戏 `Data\`（含 `Shaders\GPUParticles\RenderVS.hlsl` 与 `SKSE\Plugins\GPUParticles\Emitters\default.ini`）。
三发射器测试台的 INI 在游戏 `Data\`（不在本仓库），其 `[Shape] Position` 需在游戏侧改到近玩家坐标以便观察。

**待办**：实机复验三团分离；通过后删除探针 A/B/C（§32.2）。**本源后续接场景光源**（`niLight` → REFR 世界坐标，
见 `src/CSEditor/LightEditor.cpp`）是独立特性，不在本轮。

---

## 33. Step 2 完整发射：D6 爆发 + D1 余数/Distance + D7 汇总告警 + 调试入口（2026-10-08）

承接 §32.5（修法 D 施加、三团分离实机通过）后的下一轮：把 `docs/particle-emission-pool.md` §10 的
**Step 2** 从"只有固定速率 Time 模式"补齐为完整发射模型，顺手收掉 Step 3 遗留的 D7 汇总告警，
并删除 §32.2 的三条探针。**本轮一行 shader 都没动**。

### 33.1 代码改动（`src/Features/GPUParticles.{h,cpp}`）

| 位置 | 改动 |
|---|---|
| `LoadEmitterIni()` | 新增解析 `[Emission] SpawnRateDistance` / `MaxSpawnPerFrame` 与 `[Burst] Count / Interval / Cycles`；`Interval` 夹到 ≥ 0.01 s，防止 0 变成"每帧无限爆发" |
| 新增 `GetIniInt()` | `Cycles = -1`（无限）必须解析出负值，而 `GetIniUInt()` 把负数当非法值退回默认，所以另开一个 `strtol` 版本 |
| `ComputeSpawnCount()` | 改为**余数累加器**：`acc += spawnRate*dt + spawnRateDistance*位移`，先取整（`floor`）再把小数留在 `acc`，最后夹 `maxSpawnPerFrame` 与 `quota`。cap **只砍整数部分**（§5.4 的"截断不排队"），当前帧的小数余数保留 |
| 新增 `UpdateBurst()` | `burstTimer -= dt`；`≤ 0` 时 `burstTimer += interval`（不赋 0，保住长周期节奏）、`burstsFired++`、返回 `burstCount`；`burstCycles >= 0 && burstsFired >= burstCycles` 直接返回 0。单帧长于一个间隔时把 timer 拉回一个间隔，避免卡顿后连发一串 |
| `Draw()` | 每发射器先算本帧原点位移 `(worldOrigin - previousWorldPosition).Length()`（世界空间；`prevPosition` 是 D4 就有的，这里第二次复用），再 `rateCount + burstCount` 相加后夹 `quota` |
| `LoadEmitters()` | FCFS 循环**之前**先求 `Σ maxParticles`，超 `ParticleCapacity` 就先打一条汇总告警（D7） |
| `Settings` | 新增 `DebugBurstSource`（进 NLOHMANN 列表，可存盘） |
| 新增 `MakeDebugBurstEmitter()` | 调试用 `debug_burst` 定义，见 §33.2 |

**锁定语义**（本轮与用户确认过，后续改动不要"顺手优化"掉）：

1. `burstTimer` 初值 = **0**（运行期状态，不来自 INI）：装载/重载后**第一帧就爆**，
   符合"爆发源一出现就响"的直觉；
2. `MaxSpawnPerFrame` **只约束速率模式**（Time / Distance），**不约束爆发**——爆发是一次离散事件，
   用速率上限去削它等于悄悄砍掉一次火山喷发；爆发的上限只有 `quota`。

### 33.2 面板调试入口

`DrawSettings()` 新增 `Debug` 分组：

- `Debug Burst Source` 勾选/取消后立即 `LoadEmitters()`（发射器是池切分的一部分，只能整表重建）；
  列表**末尾**追加 `debug_burst`：`SpawnRate = 0`、`SpawnRateDistance = 0`、`Burst.Count = 256`、
  `Burst.Cycles = 0`（= 永不自动爆发），位置沿用 `Follow Player` 语义；
- `Trigger Test Burst` → `debugBurstRequested = true`，下一帧 `Draw()` 给该发射器**额外**加一发
  `burstCount`，随后清零该标志（与面板粒子计数同样的"一帧交棒"）；
- 它排在 FCFS 最后，所以池不够时它先被饿死，不会挤压真实内容；
- 勾选框关闭时按钮走 `BeginDisabled()`。

### 33.3 探针清理（§32.2 的 A / B / C）

- **A**：`LoadEmitters()` 的每发射器 summary 循环删除；`LoadEmitterIni()` 的 loaded 日志还原为单行；
- **B**：`BuildEmitterData()` 的 `Origin` 日志还原为 §23.1 的**一次性**形式（`static bool`）；
- **C**：`Draw()` 的 `DIAGP` 回读块由 `#if 1` 改回 `#if 0` 并**保留**——它已经是"逐发射器区间"的正确
  版本（旧 §31.2 版本引用的 `activeSlots` 早已删除），是唯一有性能代价的探针（每 30 帧一次 staging 回读），
  禁用即可，需要时一行改回。

### 33.4 验证

- `tools/cs-build-task.bat` → `TASK_BUILD_EXIT=0`；
- `tools/cs-check-shaders.bat` → 与改动前一致（本轮未动 shader，应为 no-op）；
- **实机待验**：① `SpawnRate = 0.5` 是否真能出粒子（验余数累加器）；② `SpawnRateDistance` 移动时生效；
  ③ 面板 `Trigger Test Burst` 每点一次是否出一发；④ 把 `ParticleCapacity` 调到小于 `Σ MaxParticles` 时，
  日志是否只有**一条**汇总告警 + 若干条逐发射器告警。

### 33.5 部署

`package\SKSE\Plugins\GPUParticles\Emitters\default.ini` 与 `build\ALL\{aio,gpuparticles-addon,zip}\` 三份副本
均已补 `SpawnRateDistance` / `MaxSpawnPerFrame` / `[Burst]`；`build\ALL\aio` 的 `CommunityShaders.dll`
已由 `cs-build-task.bat` 自动刷新。实机测试前把 `build\ALL\aio\` 覆盖进游戏 `Data\`。

---

## 34. 爆发触发模型 + 面板可见性 +「INI 不许骗人」（2026-10-08）

§33 把 Step 2 的爆发做了出来，但实机暴露出来的**不是**"爆发算错了"，而是三件与算法无关的事。
本轮因此**重定范围**（用户口径）：不再设计"运行期新建发射源"，先把**粒子特性本身**做对、**可验证**。
设计细节落在 `docs/particle-emission-pool.md` **§14**（决策表新增 **D8 触发输入**）。

### 34.1 范围重定（用户口径，勿再回退）

| 项 | 结论 |
|---|---|
| 本轮目标 | 「把已有粒子**特性**做正确、并在面板上可判定」，不是「运行期按事件创建发射源」 |
| 手动爆发 | = **给一个已经存在的发射源强制打一个触发信号**，**不是**新建发射源 |
| `[Burst] Cycles` | **只管自动时间轴的排程**（`-1` 无限 / `0` 不自动发 / `N` 发 N 次），与手动触发是两条互不干涉的入口。不要再把它当"爆发开关"来讨论 |
| 将来的实例化 | 独立一轮（来源关联 + 动态池分区 + 生命周期回收）；届时新源**复用同一套信号 API**，本轮信号层不返工 |

### 34.2 已核实事实（每条都能对回代码行）

| # | 事实 | 证据 |
|---|---|---|
| 1 | `[Emitter] BlendMode` 被 ini 声明、被注释承认，但**解析器一行没读**；blend 硬编码 additive | `LoadEmitterIni()`（`GPUParticles.cpp:259-365`）；`Draw()` 里只有 `additiveBlendState`（`:1751`） |
| 2 | `[Emitter] RenderMode` 同理：只实现 billboard | `RenderVS.hlsl` 就是 billboard 展开 |
| 3 | `[Shape] Type` 同理：只有 `Sphere`，`Point` = 半径 0 的球 | `LoadEmitterIni()` 只读 `[Shape] Radius`（`:292`）与 `Position`（`:318`） |
| 4 | **沉默才是主要问题**：写 `BlendMode = Alpha` 得到 additive 的结果，日志里一个字都没有 | 解析器没有任何 else / 告警分支 |
| 5 | **不存在**（不是"没接线"）：per-particle 自旋/角速度、UV 动画、drag/turbulence、**速度继承** | 无对应 shader 字段与代码路径 |
| 6 | `MaxParticles` 是**存活上限**；饱和时稳态发射率 = `quota / 平均寿命`；抢不到空槽直接丢（`GPUPARTICLES_NO_SLOT`），无队列、无跨帧补偿 | `EmitCS.hlsl` 的 freelist pop；`ComputeSpawnCount()` 夹 `quota` |
| 7 | `SpawnRateDistance` 单位是**每世界单位**，合理范围 **0.5 – 5**；`100` ≈ 35000 粒/秒 | `ComputeSpawnCount()` 的 `spawnRateDistance * travelDistance` |
| 8 | 该模式只在发射源**真的移动**时才有输入（`FollowPlayer = false` + 固定 `Position` ⇒ 位移恒 0） | `Draw()` 的 `travelDistance = (worldOrigin - previousWorldPosition).Length()`（`:1400`） |
| 9 | `debug_burst` 面板可见、游戏不可见：四份 ini 名字相同 → 容量 1024 被 4096 级请求挤爆 → 排最后的假源 `quota = 0` → `Draw()` 直接 `continue` → 面板显示的是 `maxParticles`（请求）而非 `quota`（实得） | `:1379`、`:711` |
| 10 | `default.ini` 有 4 份仓库副本 + 1 份游戏侧 `Data\` 副本，只改仓库副本不生效 | 与 §13.5 同一个坑 |

### 34.3 本轮三步（详见 particle-emission-pool.md §14.7）

- **Step A**：`EmitterDefinition::pendingManualBursts` + `Draw()` 的 `autoBurst + manualBurst` 公式 +
  信号 API（按名 / 按下标 / 全体；**游戏线程**调用、下一帧消费、返回被记账数）；
  **删除** §33.2 的整套调试入口（`DebugBurstSource` / `MakeDebugBurstEmitter()` / `isDebugSource` /
  `debugBurstRequested` / 两个 `kDebugBurst*` 常量 / `Trigger Test Burst` 按钮）。§33.2 自此作废。
- **Step B**：面板每行显示 文件名 / `quota / maxParticles` / `Count-Interval-Cycles` / 本帧实发数 + 存活数 +
  一个 Trigger 按钮；另加一行 `Trigger All Burst Sources`。**把实得量摆到屏幕上**是第一优先级。
- **Step C**：`BlendMode` 接线（`Additive` 现状 + `Premultiplied` 新增，`Alpha` 明确标注未实现并告警）；
  `Shape.Type` 与 `RenderMode` 的未实现值**装载时告警**，不再静默。
  `Premultiplied` 的实现是**同一份 `RenderPS.hlsl` 的 define 变体**（`GPUPARTICLES_PREMULTIPLIED`，
  与 `RenderVS.hlsl` 的 `GPUPARTICLES_VISIBLE_LIST` 同一套手法）：**不动 `EmitterData` 布局**、
  不动 emitter CB、不动其它 shader，`EmitterDefinition` 只多一个 `blendMode` 用来选 blend state + PS。
  变体不是新文件 ⇒ 数据包 shader 集合未变 ⇒ **不抬 feature ini 版本号**，但 `cs-check-shaders.bat`
  加了对应的一行（7 项）。

**锁定语义不改**（承接 §33）：`burstTimer` 初值 0、`MaxSpawnPerFrame` 只夹速率不夹爆发、
爆发只被 `quota` 夹；手动爆发同样只被 `quota` 夹，且**不受 `Cycles` 限制**（事件驱动的爆发不该被排程计数器拦住）。

### 34.4 明确不做（下一轮，按内容影响力排序）

1. 速度继承（挂载类特效观感差距最大）；2. per-particle 自旋 / 角速度；3. 形状 `Cone` / `Box` 的采样；
4. drag / turbulence；5. UV 动画；6. 运行期实例化。

### 34.5 文档同步

- `docs/particle-emission-pool.md`：§0 决策表（D6 行修订 + **新增 D8**）、**§5.2**（Distance 单位与范围）、
  **§7.4**（自动挡 / 手动挡 + 信号 API）、**§11.3**（饱和语义）、**§14**（本轮范围与事实清单，全新）；
- `default.ini`（4 份仓库副本 + 游戏侧）：`[Burst]` 用例表、`SpawnRateDistance` 范围标注、
  三个未接线键的"已实现 / 未实现"标注；
- `tools/cs-check-shaders.bat`：新增 `RENDER_PS_PREMULTIPLIED_EXIT`（7 项）；
- `tools/cs-prepare-shaders.bat`：**新建**（把 `prepare_shaders` 目标封成一条命令，堵上"改了 shader 没重新打包"的坑）。

### 34.6 落地记录（2026-10-08）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`（首轮曾因 `BlendMode` 限定名报 `C3083/C2039/C2065`，见下） |
| Shader 门禁 | `tools\cs-check-shaders.bat` | **7/7**，含新增的 `RENDER_PS_PREMULTIPLIED_EXIT=0` |
| Shader 打包 | `tools\cs-prepare-shaders.bat` | `PREPARE_SHADERS_EXIT=0`；`build\ALL\aio\Shaders\GPUParticles\RenderPS.hlsl` 由 10/6 的 3084 B 刷成 **3770 B @ 19:13** |
| addon 包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`（shader + DLL + INI 齐） |
| INI 一致性 | `Get-FileHash` × 4 份 | 同哈希 `B470EFE478CFCD06…`（7099 B） |
| **实机验收** | 用户实机复验（2026-10-08） | **5/5 通过**：① 面板每行读到 `quota / maxParticles`、`alive`、`spawned`；② 被池饿死的源显红 `STARVED`；③ 每行 `Trigger` 与 `Trigger All Burst Sources` 各出一发；④ `BlendMode = Premultiplied` 的烟 / 尘不再过曝相加；⑤ `BlendMode = Alpha` 与 `Shape.Type = Box` 各在日志里报一条 "not implemented" 告警 |

**踩点（值得记住的两条）**：

1. **`cmake` 不在普通 PowerShell 的 PATH 里**（由 `vcvars64.bat` 带入），而 PowerShell 5.1 不认 `.bat` 风格的
   `&&` 串联 —— 这类命令一律走 `cmd /c` 并封装成 `tools\` 脚本，于是有了 `cs-prepare-shaders.bat`；
2. **枚举挂在哪一层决定限定名怎么写**：`BlendMode` 放在 `GPUParticles` 作用域，写成
   `EmitterDefinition::BlendMode::Additive` 会编译失败（`C3083 / C2039 / C2065`，外加连锁的
   `C2737`），成员函数里的正确写法是 `BlendMode::Additive`。

改动面清单、实测数字与**实机验收（5/5 通过，2026-10-08）**见 `docs/particle-emission-pool.md` **§15**。

---

## 37. 发射源改写：预设按钮真的移动发射点（2026-10-09 晚）

设计细节落在 `docs/particle-emission-pool.md` **§17.9 / §17.10**，部署路径单独成册
**[`reference/deployed-paths.md`](../reference/deployed-paths.md)**。本轮**不改 shader**、不改任何布局。

### 37.1 起点：用户实测

按 `= Camera` / `= Player` / `= Particle`，面板 **`World source` 不动**。
⇒ 这三个按钮**从来没有**接在发射源上，按了没反应是**必然**，不是观感差异。

### 37.2 根因（一句话能对上代码）

| 环节 | 事实 |
|---|---|
| 按钮写什么 | `Settings::InjectX/Y/Z` |
| 谁读它 | **只有** `PerFrameData::debugParticlePos`（`Draw()` 上传处），而它只被 `RenderVS.hlsl` 在 `projectionProbe ∈ {1, 2}` 时读 |
| 发射源读什么 | `ResolveWorldOrigin()`：INI `Shape/Position` + `FollowOffset`，或 `FollowPlayer` 下的 `player->GetPosition()` |
| 结论 | 两条链路**没有数据流**；而且 `= Player` + `Mode = Absolute` 即使注入生效也是**退化组合**（源本就在玩家处），`= Camera` + `Absolute` 会裁到 `w = 0` |

### 37.3 修法（四条语义，锁定）

1. 新增 **运行期** `GPUParticles::sourceOverride`（**不**进 `Settings` ⇒ 不落盘：诊断量不许被手改的
   设置文件带进出货安装，与 `screenMeasureRequested` 同纪律）；
2. `ResolveWorldOrigin()` **开头短路**：覆盖开启时返回探针三元的**绝对世界坐标**，不叠
   `FollowOffset`、不看 `a_definition`；因此**所有**发射器解析到同一个点；
3. 三个预设按钮点击时**同时**置 `sourceOverride = true`；新增 `= INI (clear)` 置回 `false`；
   面板新增 `Override Emission Source` 勾选；`World source` 行追加 `[override: the probe position below]`；
4. **未动**：投影 `Mode` 组合框及其下方两条公式开关、`PerFrameData`（48 B）/ `EmitterData`（240 B）
   布局、`CullCS`、混合路径、既有 INI 键。

**语义要点**：它改的是**数据侧** —— `EmitterData::position` / `prevPosition` 由该点生成，
`EmitCS.hlsl` 在那一点生成、`SimulateCS.hlsl` 从上一帧那一点插值，云**真的**从那里发射。

### 37.4 顺带修掉：1/30 帧 off-by-one

`Draw()` 的 `perFrame.frameIndex = frameIndex++` 是后置自增：`readbackCounts` 在它**之前**求值
（命中已存帧号 0 / 30 / 60），而 `diagFrame` 原来在它**之后**求值（命中 29 / 59 / 89）⇒ 窗口回读与
日志**永远交错**，日志那一帧的回读刚被清空 ⇒ `DIAGP` 从不打印、`ParticlePos` 显示 `n/a`、
`= Particle` 长期禁用/读旧值。
**修法**：自增**之前**求一次 `const bool diagFrame = (frameIndex % 30) == 0;`，`readbackCounts` 与
后面所有消费者（含 2 处 `#if 0` 死代码，已改注释/改名）共用同一个值。

### 37.5 日志新增

- `DIAG` 增：`srcOverride`（发射源此刻是否来自探针三元）、`playerRender = player − eye`
  （与 `render` 并排 ⇒ 一眼看出三种源里谁在生效）、`perFrameUpload` / `perFrameBytes`
  （本帧交给 `perFrameCB->Update()` 的 `debugParticlePos` 与块大小 48；**CPU 侧**值 —— 动态常量缓冲
  不能拷进 staging，故不谎称为 GPU 回读）；
- 新增 `DIAGE`：每发射器**上传的 `EmitterData`** 的 `position` / `prevPosition` / `spawnCount` /
  `travel` / `quota`，在 `previousWorldPosition` 推进**之前**打印（`prevPosition` 是子帧插值起点）。

### 37.6 新增文档

[`reference/deployed-paths.md`](../reference/deployed-paths.md)：三份树（源码 / 构建 / MO2 live）、四个门禁脚本各写哪里、
需要拷贝的文件清单、**live `Emitters\default.ini` 才是被手改的权威副本**（与 aio / `package`
模板哈希不同）、`Emitters\backup\` 不被扫描的代码依据（非递归 `directory_iterator`）、
哈希核对脚本、本轮产物哈希表。

### 37.7 门禁实测（2026-10-09 22:5x）

- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`（0 error / 0 warning，warning-as-error 已开）；
- `tools\cs-check-shaders.bat` → **7/7** `EXIT=0`（仍只有两条历史 warning）；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- **纯 C++ 改动** ⇒ 不抬 feature ini 版本、shader 哈希与 live 一致；**DLL 变了，需重新拷贝**
  （新 DLL `68241AFC83BBF70A…`，21 391 360 B，2026-10-09 22:54:51）。

### 37.8 撤回

1. 「探针的注入在 `Mode != Off` 时总是生效」——未实测，且 `Mode = Off` 时 shader 根本不读注入；
2. 「源跟随玩家是设计，所以 `World source` 不动正常」——不动的原因是**没有连线**；
3. （重复 §36.6）「粒子随相机移动是正常视差 / 透视」。

### 37.9 实机待验

见 `particle-emission-pool.md` **§17.9.7** 三步：① 勾 `Override Emission Source` + 按 `= Player`
⇒ `World source` 立刻变成玩家坐标；② 按 `= INI (clear)` ⇒ 回到 INI / 玩家源；③ 日志里
`DIAG frame=` 与 `DIAGP` 同帧出现。

### 37.10 明确不做（下一轮）

1. 覆盖的**持久化**（刻意不做，见 §37.3 第 1 条）；
2. 投影 `Mode` 语义重整与两条公式开关（本轮锁定不动）；
3. `RenderVS` debug UAV 三方对比（Phase 2，只在 `probeNdc ≠ DIAGR peak` 时做）；
4. `FollowOffset` / `FollowPlayer` 语义重整。

---

## 12. Step 3 落地记录与踩点（本轮）

> 本节记录实现 Step 3 时确认的事实、必须修掉的隐患，以及顺带发现的遗留问题，作为 review 与回链。
> 原出处：`particle-emission-pool.md` §12。

### 12.1 已确认的 shader 契约（本步不改 shader）

| 文件 | 现状 | 含义 |
|---|---|---|
| `EmitCS.hlsl` | `slotIndex = emitter.slotBase + deadList[deadIndex]` | freelist 的 entry 必须是**局部索引** |
| `SimulateCS.hlsl` | `slotIndex = emitter.slotBase + dispatchThreadID.x` | 每发射器只 dispatch 自己的 `quota` 个线程 |
| `GPUParticles.hlsli` | `EmitterData` 已含 `slotBase` / `emitterIndex` / `maxParticles` / `spawnCount` | 常量块字段齐了 |
| `RenderVS.hlsl` | **已改为** `slotIndex = emitter.slotBase + instanceID`（原为 `slotIndex = instanceID`） | `StartInstanceLocation` **不会**抬升 `SV_InstanceID` 的起始值（原假设已被实机否证，见 §13.2 / §13.6），故 `slotBase` 由 VS 自己加；`DrawInstanced` 第四个参数固定为 `0` |

### 12.2 必须在 Step 3 修掉的隐患

1. **freelist 全局 vs 局部索引**：`CreateParticleBuffer()` 现在写 `initialDeadList[slot] = slot`（全局）。
   单发射器（`slotBase == 0`）下无害，多发射器下会让后一个发射器覆盖前一个的槽；改为第 i 段存
   `0..quota_i-1`。
2. **`deadCount` 初值**：现在 `deadCount[0] = totalSlots`、其余为 0；改为 `deadCount[i] = quota_i`。
3. **`LoadEmitters()` 顺序**：`directory_iterator` 无序 → FCFS 结果不可复现；Step 3 先按文件名排序。
4. **`ComputeTotalSlots()` 单一来源**：现在读 `front().maxParticles`；Step 3 改为 **Σ`maxParticles`（请求量）再夹
   `ParticleCapacity`**（数值上 == Σ`quota` == `min(Σrequested, capacity)`），否则
   `CreateParticleBuffer()` / `Draw()` 的容量判断仍以首发射器为准。**用请求量而不是 Σ`quota` 的原因见 §12.5**：
   `quota` 只在 `LoadEmitters()` 里更新，若以它为准，`Draw()` 就检测不到容量**变大**，被 FCFS 饿死的发射器不会恢复。

### 12.3 顺带发现的遗留问题（不属于本步，别顺手改）

- 高度雾 / 软粒子改动一度让 GPUParticles 的像素着色器**编译失败**：`ExponentialHeightFog.hlsli`
  引用 `SampColorSampler`，而 GPUParticles 的 PS 没有声明该采样器。**已修**：`RenderPS.hlsl` 在
  `#include ExponentialHeightFog.hlsli` **之前**声明了 `SampColorSampler`，`fxc ps_5_0` 与
  `tools\cs-check-shaders.bat` 均为 `EXIT=0`（只剩上游 fog 的无害 `X4000`）。检查脚本原先的 include
  根只挂了 `package\Shaders`（仅含 `Common`/`Menu`），解析不了跨 feature 的 fog 头，已改为挂
  `build\ALL\aio\Shaders`（实机真正编译的打包树）。
- `RenderVS.hlsl` 的软粒子 `screenUV` 与最终描画目标可能存在半像素错位（待实机验证）。
- 当前绘制未绑定深度缓冲（`OMSetDepthStencilState(nullptr, 0)`），粒子不会穿墙遮挡。

### 12.4 本轮落地清单（Step 3）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterDefinition` 追加 `slotBase` / `quota`（运行期，非 INI） |
| `src/Features/GPUParticles.cpp` | `LoadEmitterIni()` 去掉 `maxParticles` 的 `ParticleCapacity` 夹取；`LoadEmitters()` 按文件名排序 + FCFS 前缀和分配并 `logger::warn`；`ComputeTotalSlots()` 改 **Σ`maxParticles` 再夹 `ParticleCapacity`**（== Σ`quota`）；`CreateParticleBuffer()` 的 freelist 改**局部索引**、`deadCount[i] = quota_i`；`BuildEmitterData()` 的 `maxParticles` 取 `quota`、`textureIndex` 仅首发射器给 0；`Draw()` 的 Emit / Simulate / Render 全改逐发射器循环，`DrawInstanced(4, quota, 0, slotBase)`；重建块内 **`LoadEmitters()` 置于 `CreateParticleBuffer()` 之前**（容量缩小时防止 freelist 越界，见 §12.5） |
| `tools/cs-check-shaders.bat` | include 根 `package\Shaders` → `build\ALL\aio\Shaders` |
| `package/.../Emitters/default.ini` | 补 `MaxParticles` 的池 / FCFS 语义注释 |
| **未改** | 全部 shader（`EmitCS` / `SimulateCS` / `RenderVS` / `RenderPS` / `CullCS` / `GPUParticles.hlsli` 已支持多发射器） |

### 12.5 实机踩点：容量缩小时闪退（freelist 越界写）

> 记录一次实机崩溃的根因与修复，作为回链（D2 / D5）。

**现象**：放 3 个 emitter（各 `MaxParticles=4096`，默认容量下日志 `occupying 12288 pool slot(s)`），
在游戏内把 `ParticleCapacity` 从默认值拉到 **1024** 后**闪退**；`CommunityShaders.log` 停在重建后第一帧的
`Origin: ... spawnCount=4 slotBase=0`，之后再无输出。

**根因**：`Draw()` 的重建块原本是 **先 `CreateParticleBuffer()`、后 `LoadEmitters()`**：

- 拉小容量后 `ComputeTotalSlots()` 返回 `min(Σquota=12288, 1024) = 1024`，与 `bufferCapacity=12288` 不等，
  于是**正确地**触发了重建；
- 但 `CreateParticleBuffer()` 遍历的还是**上一轮**的 `emitters`（`quota` 仍是 `4096×3`，因为 `LoadEmitters()`
  排在它后面），而 `initialDeadList` 已按新的 `totalSlots=1024` 分配。`initialDeadList[slotBase + local] = local`
  的写入落在 `slotBase = 0 / 4096 / 8192` 三段上，即写到了 `[4096..12287]` ——
  **越界写一个只有 1024 个元素的 `eastl::vector` → 堆损坏 → 闪退**。
- 附带隐患：旧的 `ComputeTotalSlots() = Σquota` 里 `quota` 只在 `LoadEmitters()` 更新，所以容量**变大**时
  `min(Σquota, capacity)` 不变，`Draw()` 检测不到变化，被 FCFS 饿死的发射器无法恢复（见 §12.2 第 4 点）。

**修复**（两处，均在 `src/Features/GPUParticles.cpp`）：

1. `ComputeTotalSlots()` 改用 **Σ`maxParticles`（INI 请求量）再夹 `ParticleCapacity`**。请求量是 INI 内容、不随
   容量变化，因此该值能**双向**反映 `ParticleCapacity`（缩小 / 放大都会变），`Draw()` 的容量判断恢复可靠。
   FCFS 之后 Σ`quota` 恰等于 `min(Σrequested, capacity)`，与它数值一致，`CreateParticleBuffer()` 仍可用它定尺寸。
2. `Draw()` 重建块**先 `LoadEmitters()`、再 `CreateParticleBuffer()`**：先按新容量重算每发射器 `quota`，再按新
   `quota`（此时 `Σquota == totalSlots`）填 freelist / `deadCount`，彻底消除"用旧 quota 填新尺寸 buffer"的越界。

**验证**：`tools/cs-build-task.bat` 零诊断、DLL 复制到 `build\ALL\aio\SKSE\Plugins\`；实机复测——
缩小容量 → 无闪退、日志出现 FCFS 截断告警；放大容量 → 先前被饿死的发射器恢复配额。

> 备注：`LoadEmitters()` 会清空并重建 `emitters`，所以容量变化时会重置运行期状态（`prevPosition` / 余额累加器）。
> 这是既有设计（重建本就走这条路径），本轮不改；若后续实机发现粒子"瞬移"，再单独处理（对齐 §11.2 的瞬移子决策）。

---

## 13. 多发射器同点渲染定位：A+B+C 探针（2026-10-07）

> **现象**：三个 emitter（各自 INI 里 `[Shape] Position` 值不同）在游戏里**渲染到同一个世界位置**，
> 三团粒子重叠。本节记录静态审计结论、唯一未证实的假设，以及随之加入的三个探针与一个安全修法。
> 原出处：`particle-emission-pool.md` §13。（对应 `PLAN.md` §32 的执行记录。）

### 13.1 静态审计已排除

对 `LoadEmitters` / `LoadEmitterIni` / `ParseFloat3` / `ResolveWorldOrigin` / `BuildEmitterData` /
`CreateParticleBuffer`（freelist 按**局部下标**初始化、per-emitter `deadCounts[i] = quota`）/
Emit·Simulate·Draw 三个循环 / `EmitCS.hlsl` / `SimulateCS.hlsl` / `RenderVS.hlsl` / `GPUParticles.h`
**逐行核对，未发现静态代码 bug**。

| 已排除 | 依据 |
|---|---|
| 容量 / `quota == 0` | 默认 `ParticleCapacity = 4194304`，3×4096 = 12288 slot，远未耗尽 |
| INI 括号语法 / `ParseFloat3` 格式 | §6 / §12 已核对 |
| freelist「全局下标」写坏相邻发射器 | §12.2 第 1 点已改为**局部下标**（`slotBase + local`） |
| `GPUPARTICLES_VISIBLE_LIST` 宏 | CullCS 本轮关闭，走**全量**路径 |
| `BuildEmitterData` 字段赋值 | 逐字段核对，`slotBase` / `emitterIndex` / `spawnCount` 均正确 |

### 13.2 唯一未证实的假设：`StartInstanceLocation` 抬升 `SV_InstanceID`

§12.1 的 shader 契约写着：`RenderVS.hlsl` 用 `slotIndex = instanceID`（**不加** `slotBase`），
`slotBase` 由 `DrawInstanced(4, quota, 0, definition.slotBase)` 的 **`StartInstanceLocation`** 抬升。
`GPUParticles.cpp:1564` 确实这样调用。

**这条契约从未被证实。** MSDN 对 `StartInstanceLocation` 只说「added to each index」，
并未明确写出它抬升 `SV_InstanceID` 的**起始值**。若 D3D11 **不**把 `StartInstanceLocation` 加进 `SV_InstanceID`，
则三次 `DrawInstanced` 都从 `SV_InstanceID = 0` 开始，**全部读 emitter 0 的 slot `[0, quota)`** ——
这正好产生「三团重叠在 emitter 0 的位置」这一现象。这是本轮的第一嫌疑。

### 13.3 三个探针（本轮加入，全部落在 `src/Features/GPUParticles.cpp`）

| 探针 | 位置 | 打印内容 | 判据 |
|---|---|---|---|
| **A** | `LoadEmitterIni()` 的 loaded 日志（`:305`）+ `LoadEmitters()` 末尾每发射器汇总（`:171` 之后） | 每发射器 `name / slotBase / quota / Shape.Position / radius / spawnRate` | 三者 `pos` **相同** ⇒ INI 数据问题；**不同** ⇒ 转查 GPU/渲染侧 |
| **B** | `BuildEmitterData()` 的一次性 `Origin` 日志（`:411`）改为**每 emitterIndex 各一次** | `emitterIndex / name / INI pos / world / prev / radius / spawnRate / slotBase / spawnCount` | 确认 CPU 侧每发射器解析出的**绝对世界原点确实不同** |
| **C** | `Draw()` 在 Emit+Simulate **之后**、渲染循环**之前**回读 `particleBuffer`（`#if 1` DIAGP，`:1259` 位置） | 每个 emitter 区间前 2 个存活槽的 `pos / dEye / vel / life` 与存活计数；另回读 `deadCountBuffer` 打每发射器的 `head_i` | CPU 侧不同而这里**也**不同 ⇒ 施加修法 D；这里**相同** ⇒ 上游把数据写坏了 |

合并判据：**A 不同 + C 不同 + 仍只有一团 ⇒ 施加修法 D。**

### 13.4 安全修法 D（与 D3D 语义无关，本轮先不施加）

```
// GPUParticles.cpp Draw()
- context->DrawInstanced(4, quota, 0, definition.slotBase);        // 依赖 StartInstanceLocation 抬升
+ context->DrawInstanced(4, quota, 0, 0);                         // 不依赖

// RenderVS.hlsl
- uint slotIndex = instanceID;                                     // 依赖
+ uint slotIndex = emitter.slotBase + instanceID;                  // slotBase 从 EmitterCB@b0 读
```

`EmitterData.slotBase` 已在常量缓冲里，VS 本来就绑了 `EmitterCB@b0`，所以修法 D **不需要新增绑定**，
且无论 D3D11 是否抬升 `SV_InstanceID` 都**恒正确**。本轮先不动它，是要用 A/B/C 的实机数据区分
「INI 数据问题」与「渲染偏移问题」，避免改错层。

### 13.5 部署提醒（务必先做）

`build\ALL\aio\` 与 `build\ALL\gpuparticles-addon\` 下的 `Emitters\default.ini`（10/1，2865 B）与 AIO shader
（10/2）都是**旧副本**，与 `package\`（10/7，3110 B）和源码（10/5）**不一致**。实机测试前必须先刷新部署，
否则跑的不是当前代码 / 资产。

### 13.6 定案：施加修法 D（2026-10-07）

实机三段日志（探针 A / B / C）给出合并判据的结果：**A 不同 + C 不同 + 仍只有一团** ——
CPU 侧三个发射器解析出的世界原点确实不同，`particleBuffer` 各区间里的内容也确实不同，
但渲染出来仍重叠。这坐实了 §13.2 的假设：**D3D11 `DrawInstanced` 的 `StartInstanceLocation`
不会把起始值加进 `SV_InstanceID`**，三次 draw 都从 0 起、全读 emitter 0 的 slot `[0, quota)`。

因此 §13.4 的修法 D **已施加**（两处代码 + 两处注释订正）：

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.cpp` `Draw()` | `DrawInstanced(4, quota, 0, definition.slotBase)` → `DrawInstanced(4, quota, 0, 0)`；订正循环上方那段「`StartInstanceLocation` 抬升 `SV_InstanceID`」的旧注释 |
| `features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl` | `uint slotIndex = instanceID;` → `uint slotIndex = emitter.slotBase + instanceID;`（`GPUPARTICLES_VISIBLE_LIST` 分支同步改为 `GPUParticles_VisibleList[slotIndex]`）；订正文件头契约注释 |

`EmitterData.slotBase` 本就在 `EmitterCB@b0`（VS 已绑定），**未新增任何绑定**。
`EmitCS.hlsl` 写 `particles[emitter.slotBase + local]`、`SimulateCS.hlsl` 读 `emitter.slotBase + dispatchThreadID.x`，
现在 VS 也按同一公式读 —— 三处对齐，pool 区间与渲染索引不再依赖任何 D3D 隐含语义。

**构建验证**：`tools/cs-check-shaders.bat` → `RENDER_VS_EXIT=0` / `RENDER_VS_CULLED_EXIT=0`（两种 define 路径都过）；
`tools/cs-build-task.bat` → `TASK_BUILD_EXIT=0`，DLL 复制进 `build\ALL\aio`。**实机复验（三团分离）待办**。

> 说明：本源（世界原点）目前来自 `ResolveWorldOrigin()`（INI `Shape.Position`，或 `FollowPlayer` 时的玩家参考位置）。
> 后续要把原点接到**场景光源**（`niLight` → `GetUserData()` → REFR → 世界坐标，路径见 `src/CSEditor/LightEditor.cpp`），
> 那是一个**独立特性**（发射器 ↔ 光源 的关联机制需另行设计），不在本轮；本轮只修「同点渲染」这一步。

---

## 14. 爆发触发模型与「INI 不许骗人」：本轮范围与已核实事实（2026-10-08）

承接 §13.6（修法 D 施加、三团分离实机通过）与 [PLAN.md §33](./emission-pool.md#33-step-2-完整发射d6-爆发--d1-余数distance--d7-汇总告警--调试入口2026-10-08)（Step 2 完整发射落地）之后。
实机暴露出来的**不是**"爆发算错了"，而是三件与算法无关的事：

1. 想验爆发，必须先有一个**假发射源**能拿到池配额 —— 而它被池饿死，什么都看不见；
2. 池被若干 `MaxParticles = 4096` 的请求挤爆之后，**面板读不出来**谁被砍了；
3. 有三个 INI 键（`BlendMode` / `RenderMode` / `Shape.Type`）**解析器一行都没读**，写别的值连告警都没有。

于是本轮**重定范围**（用户口径）：不再设计"运行期新建发射源"，先把**粒子特性本身**做对、做**可验证**。
顺序是：本节落档 → [PLAN.md §34](./emission-pool.md#34-爆发触发模型--面板可见性--ini-不许骗人2026-10-08) → 代码（Step A/B/C）→ `default.ini` 与公开文档回填（§14.10）。

### 14.1 范围重定（用户口径，勿再回退）

| 项 | 结论 |
|---|---|
| 本轮目标 | 「把已有粒子**特性**做正确，并在面板上可判定」，而不是「运行期按事件创建发射源」 |
| 手动爆发 | = **给一个已经存在的发射源强制打一个触发信号**，**不是**新建发射源（§7.4） |
| `[Burst] Cycles` | **只管自动时间轴的排程**（`-1` / `0` / `N`），与手动触发是两条互不干涉的入口。不要再把它当"爆发开关"来讨论 |
| 将来的实例化 | 独立一轮（来源关联 + 动态池分区 + 生命周期回收）；实例化出来的新源**复用同一套信号 API**，本轮信号层不返工 |

### 14.2 已核实事实之一：INI 在「沉默地丢键」

`LoadEmitterIni()`（`GPUParticles.cpp:259-365`）实际读取的键**只有**这些：
`[Emitter] Name / Texture / MaxParticles`、`[Emission] SpawnRate / SpawnRateDistance / MaxSpawnPerFrame`、
`[Life] LifeMin / LifeMax`、`[Shape] Radius / Position`、`[Velocity] SpeedMin / SpeedMax / Spread / Direction`、
`[Forces] Gravity`、`[Appearance] Size0-3 / SizeStart / SizeEnd / Color0-3 / ColorStart / ColorEnd / Softness / SoftenNearFade`、
`[Burst] Count / Interval / Cycles`。

`default.ini` 里**写了、但一行都没被读**的键：

| INI 键 | 现状 | 后果 |
|---|---|---|
| `[Emitter] BlendMode` | **硬编码 additive**（`Draw()` 只有 `additiveBlendState` 一个 blend state，没有第二份） | 本轮**最硬的缺口**：烟、尘、血、雾这类"不发光、靠 alpha 叠"的效果今天做不出来 —— 它们的正确画法是 `ONE / INV_SRC_ALPHA`（预乘）或排序后的 straight alpha，而 additive 会把暗部相加成一片白 |
| `[Emitter] RenderMode` | 只有 billboard（`RenderVS.hlsl` 就是 billboard 展开） | 没有 mesh / ribbon 路径；写别的值无效果 |
| `[Shape] Type` | 只有球（`Sphere`）；`Point` 靠 `radius = 0` 退化得到 | `Box` / `Cone` 没有采样代码；写别的值无效果 |

> **"INI 在骗人"的准确含义**：ini 的注释其实**是诚实的**（"only Additive is implemented so far"），
> 但解析器**连告警都不打** —— 用户把 `BlendMode` 改成 `Alpha`，得到的是 additive 的结果，
> 日志里一个字都没有。**沉默比一句错误注释更糟**：它让"我按文档改了却没反应"变成无从下手的问题。
> 本轮要修的就是这个沉默（§14.7 Step C）。

### 14.3 已核实事实之二：**没有声明、也不存在**的东西

不是"没接线"，而是"没有这条路"：per-particle 自旋 / 角速度、UV 动画（子图 / 翻页）、drag / turbulence、
**速度继承**。最后一条是"挂在施法者 / 抛射物上的法术特效"看起来最不对的原因：
飞行中的发射源每帧吐出的粒子初速度是相对**世界系**的固定值（`[Velocity] Direction / Speed`），
粒子一出生就被甩在后面，而不是"跟着发射源一起走"。

### 14.4 已核实事实之三：三条"像 bug 其实是设计"的读数（要写进公开文档）

1. **`SpawnRate ≈ MaxParticles` 时"数字卡住"是正确行为。** `MaxParticles` 是**存活上限**（ceiling），
   不是"要保持填满的槽数"；饱和状态下稳态发射率 = `quota / 平均寿命`（由 `LifeMin` / `LifeMax` 决定）。
   速率开到上限，看到的就是"不再增长"。
2. **超出的部分被无声丢弃。** `EmitCS` 抢不到空槽（freelist pop 失败）时直接丢（`GPUPARTICLES_NO_SLOT`），
   没有队列、没有跨帧补偿 —— 与 §5.4 的"截断不排队"是同一条精神。
3. **`SpawnRateDistance` 的量级容易写错一个数量级**（详见 §5.2）：单位是**每世界单位**，合理范围 **0.5 – 5**；
   而且 `FollowPlayer = false` 且 `[Shape] Position` 固定时位移恒为 0，该模式**永远不发射**。

### 14.5 已核实事实之四：`debug_burst` 面板可见、游戏不可见 —— 完整因果链

| # | 环节 | 代码 / 数据 |
|---|---|---|
| 1 | `default.ini` 的四份副本 `[Emitter] Name` **都是 `fire_pillar`** | 面板几行长得一模一样，读不出谁被砍了 |
| 2 | `ParticleCapacity` 被调小（如 1024），而多个源的 `MaxParticles = 4096` | `Σ requested ≫ capacity`，FCFS 只喂饱排前面的 |
| 3 | 假源 `debug_burst` 追加在**列表末尾** | 它永远是第一个被饿死的，`quota = 0` |
| 4 | `Draw()` 对 `quota == 0` 直接 `continue`（`GPUParticles.cpp:1379`） | 它**一次都不发射**，Emit / Simulate / Draw 全跳过 |
| 5 | 面板那行显示的是 `maxParticles`（**请求量**）而不是 `quota`（**实得量**）（`GPUParticles.cpp:711`） | 面板写着 `debug_burst (512 particles)`，其实它有 0 个槽 —— **饿死在面板上完全不可见** |

> 结论：这不是爆发功能坏了，是「**诊断面不可见**」+「池被一堆 4096 的请求挤爆」两件事叠加。
> 所以 §14.7 Step B 的第一优先级不是加功能，而是**把实得量（`quota`）摆到屏幕上**。

### 14.6 部署提醒：INI 有多份副本

`default.ini` 在仓库里有 **4 份**：`CommunityShaders\package\SKSE\Plugins\GPUParticles\Emitters\` 与
`build\ALL\{aio,gpuparticles-addon,zip}\SKSE\Plugins\GPUParticles\Emitters\`；
游戏侧还有 `Data\SKSE\Plugins\GPUParticles\Emitters\` 一份（**实机读的是这一份**）。
**只改仓库副本不会在游戏里生效**（与 §13.5 同一个坑）。
（完整部署路径见 [`reference/deployed-paths.md`](../reference/deployed-paths.md)。）

---

### 14.7 本轮三步（每步都能独立编译）

#### Step A —— 触发信号 + 删掉坏掉的调试源

1. `EmitterDefinition` 追加运行期字段 `pendingManualBursts`（`uint32_t`，**不读 INI**）；
2. `Draw()` 按 §7.4 的公式把 `autoBurst + manualBurst` 加进 `spawnCount`，消费即清零；
3. 新增信号 API：`TriggerBurstByName()` / `TriggerBurstByIndex()` / `TriggerAllBursts()`，
   返回被记账的发射源数；注释里写明**只在游戏线程调用**、下一帧生效；
4. **删除** `Settings::DebugBurstSource` / `MakeDebugBurstEmitter()` / `EmitterDefinition::isDebugSource` /
   `kDebugBurstCapacity` / `kDebugBurstParticles` / `debugBurstRequested` / `Trigger Test Burst` 按钮
   （**PLAN.md §33.2 作废**）。理由：它把"爆发"和一个**假发射源**绑在一起，于是"要验爆发先得有一个
   能拿到配额的 debug 源" —— 正是 §14.5 那条因果链的起点。改成"信号打在**任意真实源**上"之后，
   调试面变成面板上每行一个 Trigger 按钮（Step B），不再需要假源。

> 既有语义**不改**（与 [PLAN.md §33](./emission-pool.md#33-step-2-完整发射d6-爆发--d1-余数distance--d7-汇总告警--调试入口2026-10-08) 的"锁定语义"一致）：`burstTimer` 初值 0（装载后第一帧就爆）、
> `MaxSpawnPerFrame` 只夹速率不夹爆发、爆发只被 `quota` 夹。

#### Step B —— 面板可见性（让"判断"成为可能）

- 每发射器一行：`Name` + **INI 文件名**（默认四份都叫 `fire_pillar`，不显示文件名就分不清）、
  **`quota / maxParticles`**（不一致时标出"被截断"）、`Count / Interval / Cycles`、一个 **Trigger** 按钮；
- Trigger 按钮的禁用条件：`Count == 0`（零粒子的爆发没有意义）或 `quota == 0`（被池饿死，给出提示）；
- 一行 `Trigger All Burst Sources`；
- 每发射器本帧 `spawnCount`（CPU 侧已有，**零成本**）+ 存活数（复用已禁用的探针 C 回读，仅面板打开时）。
  这样"存活 ≈ `quota`、发射 ≈ `quota / (平均寿命 × fps)`"的饱和关系**直接写在屏幕上**，
  不用再靠推断（§14.4 第 1 条）。

#### Step C ——「INI 不许骗人」（三件小事）

1. **`BlendMode` 接线**：`Additive`（现状）+ **`Premultiplied`**（blend = `ONE / INV_SRC_ALPHA`，
   PS 里把 straight alpha 预乘后再输出，**不需要排序**，烟 / 尘 / 血靠它就能出）。
   实现方式是**同一个 `RenderPS.hlsl` 的 define 变体**（`GPUPARTICLES_PREMULTIPLIED`，与 `RenderVS.hlsl`
   的 `GPUPARTICLES_VISIBLE_LIST` 同一套做法），所以**不动 `EmitterData` 布局**、不动 emitter CB、
   也不动其它任何 shader —— `EmitterDefinition` 上只多一个 `blendMode` 字段，用来选 blend state 与 PS；
   `Alpha` 需要按深度**从后往前排序**才能正确混合，明确标注**未实现**并在解析时告警，不再静默接受；
2. **`Shape.Type` 不再静默**：`Sphere` / `Point`（= 半径 0 的球）照旧；其他类型**装载时告警**
   （采样代码下一轮做）；
3. **`RenderMode` 同理**：只接受 `Billboard`，其他值**装载时告警**。

> "告警一次"就够了：`LoadEmitterIni()` 每个文件只跑一次，所以 `logger::warn` 天然是"装载时一条"，
> 不会每帧刷屏。

### 14.8 明确不做（下一轮，按内容影响力排序）

1. **速度继承**（发射源自身速度传给新生粒子）—— 挂载类特效（施法者 / 抛射物上的法术）观感差距最大；
2. **per-particle 自旋 / 角速度**；
3. **形状 `Cone` / `Box`** 的采样；
4. **drag / turbulence**（现在 `[Forces]` 只有重力）；
5. **UV 动画**（子图 / 翻页）；
6. **运行期实例化**（按事件新建发射源，见 §14.1）。

### 14.9 验收（本轮）

- `tools/cs-build-task.bat` → `TASK_BUILD_EXIT=0`；`tools/cs-check-shaders.bat` → **7/7**
  （Step C 给 `RenderPS.hlsl` 加了 `GPUPARTICLES_PREMULTIPLIED` 变体，门禁同步多了一行
  `RENDER_PS_PREMULTIPLIED_EXIT`。它是**同一个文件的 define 变体**，数据包里的 shader 集合没变，
  所以**不需要**抬 feature ini 的版本号）；
- 面板每行能读到 `quota / maxParticles`、本帧实发数与存活数；**被饿死的源（`quota = 0`）一眼可见**，
  不再是"看起来有 512 个粒子"；
- 每行 `Trigger` 按钮对**任意**真实源都能出一发；`Trigger All Burst Sources` 一次把所有源各打一发；
- `BlendMode = Premultiplied` 在游戏里能看出"不再过曝相加"（烟 / 尘可读）；
- `BlendMode = Alpha` 与 `Shape.Type = Box` 各在日志里报**一次**"未实现"，而不是静默。

> **实机确认（2026-10-08）**：以上五条逐条通过（用户回报 **5/5**）。命令、数字与验收口径见 §15.2。

### 14.10 落地后要回填的文档

| 文件 | 内容 |
|---|---|
| 本文 §5.2 | `SpawnRateDistance` 单位与合理范围（本轮已补） |
| 本文 §7.4 / §14 | 手动挡触发模型、信号 API（本轮） |
| 本文 §11.3 | `MaxParticles` = 存活上限、饱和语义、超出即丢（本轮已补） |
| [PLAN.md §34](./emission-pool.md#34-爆发触发模型--面板可见性--ini-不许骗人2026-10-08) | 本轮任务记录与用户口径修正 |
| `default.ini`（**4 份仓库副本 + 游戏侧 Data 目录**） | `[Burst]` 三个键的**用例表**（自动挡 / 手动挡 / 混合）、`SpawnRateDistance` 范围标注、`BlendMode` / `RenderMode` / `Shape.Type` 的**已实现值 vs 未实现值**（本轮已补，仓库 4 份哈希一致） |
| `tools/cs-check-shaders.bat` | 新增 `RENDER_PS_PREMULTIPLIED_EXIT` 阶段（本轮已补，共 7 项） |
| `tools/cs-prepare-shaders.bat` | **新建**：把 `cmake --build build\ALL --target prepare_shaders` 封成一条命令 —— "改了 shader 必须重新打包"这件事以前只写在文档里，现在有脚本（见 §15.3） |

---

## 15. 本轮落地记录与踩点（2026-10-08）

> 本节是 §14 的**执行结果**，不是计划。纪律同前：只记录实测到的数字与命令。
> 原出处：`particle-emission-pool.md` §15。

### 15.1 改动面（3 个文件 + 1 个新脚本 + 5 份 INI）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | 新增 `EmitterDefinition::fileName` / `blendMode` / `pendingManualBursts` / `lastSpawnCount` / `lastAliveCount`；新增 `enum class BlendMode`；新增 `TriggerBurstByName / ByIndex / All`；新增 `premultipliedBlendState` / `renderPSPremultiplied` / `deadCountStaging`（+`deadCountStagingCapacity`）；**删除** `kDebugBurstCapacity` / `kDebugBurstParticles` / `Settings::DebugBurstSource` / `isDebugSource` / `debugBurstRequested` / `MakeDebugBurstEmitter()` |
| `src/Features/GPUParticles.cpp` | `LoadEmitterIni()` 解析 `BlendMode` / `RenderMode` / `Shape.Type` 并对未实现值告警（新增 `EqualsIgnoreCase()` / `WarnUnimplementedValue()` 两个匿名命名空间辅助函数）；`LoadEmitters()` 去掉 debug 源追加；**删除** `MakeDebugBurstEmitter()`；`Draw()` 改成 `rateCount + autoBurst + manualBurst` 并记录 `lastSpawnCount`，末尾新增逐发射器存活数回读；渲染循环按发射器切 blend state + PS；`CreateParticleBuffer()` 建 `deadCountStaging`；`CreateShaders()` 编译预乘 PS 变体；`SetupResources()` 建预乘 blend state；`ClearShaderCache()` / NLOHMANN 列表 / `Reset()` 注释同步 |
| `features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl` | 末尾加 `#ifdef GPUPARTICLES_PREMULTIPLIED` 预乘输出；文件头注释改成"blend 由状态决定" |
| `tools/cs-prepare-shaders.bat` | **新建**（见 §15.3） |
| `tools/cs-check-shaders.bat` | 新增预乘变体一行（7 项） |
| `default.ini` × 4 份仓库副本 | `[Emission] SpawnRate` / `SpawnRateDistance` 注释补饱和语义与单位/范围；`[Burst]` 补自动挡 / 手动挡 / 混合**用例表**；`[Emitter] BlendMode` / `RenderMode` / `[Shape] Type` 标注"已实现 / 未实现 + 会告警" |

### 15.2 门禁实测

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，`=== TASK BUILD DONE ===`；无 `: error`，DLL 拷进 AIO 树 |
| Shader 门禁 | `tools\cs-check-shaders.bat` | **7/7**：`RENDER_VS_EXIT=0` / `RENDER_VS_CULLED_EXIT=0` / `RENDER_PS_EXIT=0` / **`RENDER_PS_PREMULTIPLIED_EXIT=0`** / `SIMULATE_CS_EXIT=0` / `EMIT_CS_EXIT=0` / `CULL_CS_EXIT=0`（既有 `X4000` 告警与 `FXC=` 路径记录照旧） |
| Shader 打包 | `tools\cs-prepare-shaders.bat` | `PREPARE_SHADERS_EXIT=0`，`Copying changed shaders into AIO/Shaders`；`build\ALL\aio\Shaders\GPUParticles\RenderPS.hlsl` 刷新为 **3770 B @ 19:13**（此前是 10/6 的 3084 B 旧版） |
| addon 包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`Shaders\GPUParticles\RenderPS.hlsl` = 3770 B，`SKSE\Plugins\GPUParticles\Emitters\default.ini` 一并带上 |
| INI 一致性 | `Get-FileHash` × 4 | `package\` 与 `build\ALL\{aio,gpuparticles-addon,zip}\` 四份**同哈希 `B470EFE478CFCD06…`，7099 B** |

**实机验收：通过（2026-10-08，用户回报 5/5）**。判定口径就是上面那张表下面的五项：

① 面板每行读到 `quota / maxParticles`、`alive`、`spawned`；
② 被池饿死的源显红 `STARVED`；
③ 每行 `Trigger` 与 `Trigger All Burst Sources` 各出一发；
④ `BlendMode = Premultiplied` 的烟 / 尘不再过曝相加；
⑤ `BlendMode = Alpha` 与 `Shape.Type = Box` 各在日志里报一条 "not implemented"。

**默认内容自证截断标记**：四份 `default.ini` 的 `[Emitter] MaxParticles` 都是 `4096`，
而 `ParticleCapacity` 默认 `1048576`（§11.3 的饱和语义），所以默认内容**不可能**被截断 ——
面板上的 `quota / maxParticles` 一旦出现不等，那就是**真的**被前面的发射源吃掉了份额，
不用再专门造一份"故意写大"的测试 INI 来验证这个标记。

### 15.3 踩点一：`cmake` 不在普通 PowerShell 的 PATH 里

`cmake --build build\ALL --target prepare_shaders` 直接在 PowerShell 里跑会得到
`无法将"cmake"项识别为 cmdlet`（cmake 由 `vcvars64.bat` 带进 PATH），而 PowerShell 5.1 又不认
`.bat` 风格的 `&&` 串联（`标记"&&"不是此版本中的有效语句分隔符`）。**结论**：这类需要工具链的命令一律走
`cmd /c`，并封装成 `tools\` 下的脚本 —— 于是有了 **`tools\cs-prepare-shaders.bat`**（结构照抄
`cs-build-task.bat`：`vcvars64` → `cmake --build ... --target prepare_shaders` → 打印 `*_EXIT=`）。
这也顺手堵上了 §23 那个坑：**shader 改了不重新打包，游戏里跑的还是旧 shader**。

### 15.4 踩点二：`BlendMode` 的限定名（一次编译失败，已修）

新枚举放在 **`GPUParticles`** 作用域（不是嵌套在 `EmitterDefinition` 里），所以第一版代码里写的
`EmitterDefinition::BlendMode::Additive` 让 MSVC 连报 `C3083 / C2039 / C2065`，外加一条
`C2737: "premultiplied" 必须初始化 const 对象`（前者导致的连锁错误）。**正确写法是 `BlendMode::Additive`**
—— `LoadEmitterIni()` 与 `Draw()` 都是 `GPUParticles` 的成员函数，名字查找会命中外层类作用域。
改完即 `TASK_BUILD_EXIT=0`。**教训**：给某个结构体加枚举时，先决定它挂在**类**还是**结构体**上，
再决定限定名 —— 两者在成员函数里的写法不同。

<a id="freelist-saturation-underflow"></a>

## 16. 长寿命满池后的闪烁：freelist 并发下溢（2026-11-11）

### 16.1 现象与触发条件

用户提供的 Box 配置：`MaxParticles=256`、`SpawnRate=256`、`LifeMin=LifeMax=9999`，
速度与重力均为 0。粒子团中既有长期固定的粒子，也有不断闪变的粒子。
未被全局池截断时，约 1 秒即填满该发射器配额，随后仍每帧请求约 4–5 个粒子（60 fps）。
零速度／零重力使位置固定是正常行为；9999 秒不是导致短命的数值溢出。

### 16.2 根因

旧 `GPUParticles_AcquireSlot()` 用 `InterlockedAdd(-1)` 抢槽，看到旧值 0 才回滚 `+1`。
回滚不是和减法一起原子执行：A 把 0 减为 `UINT_MAX` 后，B 可先观察到这个下溢值，
将其误当成合法正计数并读取错误的 freelist 项，覆盖仍存活的粒子。
大多数原槽不变、少数槽被反复重新发射，于是看起来像同一发射器有两种寿命。
Emit 与 Simulate 分属独立 dispatch，只排除了 pop/push 竞争，并未排除 Emit 内部的并发 pop。

### 16.3 处置

只修改 `EmitCS.hlsl` 的空闲槽领取：原子读取计数，非零时 CAS 扣减，成功才读取对应栈项；
失败沿新观察值重试，0 时直接丢弃请求。保留寿命初始偏移、64B 粒子布局、形状、排序与回收时序。
所有渲染模式共用这一领取函数；未改用户 INI、MO2 或其他发射器的寿命配置。

### 16.4 离线证据与边界

- 新回归 [runner](../../tools/gpuparticles-regression/run_emission_freelist_probe.ps1) 与
  [WARP host](../../tools/gpuparticles-regression/emission_freelist_probe.cpp) 编译并运行真实生产 EmitCS／SimulateCS，
  以反射填入 emitter 字段、读回计数及完整粒子数据；没有复制分配算法作为被测实现。
- [修复前记录](../../tools/gpuparticles-regression/build/emission-freelist-baseline-lifecycle/results.log)：
  空池 4 请求使 head 变成 `4294967293` 并覆盖 1 个存活槽；真实 Simulate 回收正常，
  但再次分配后下溢，8 帧中 7 帧改写粒子。共 8 个场景组失败。
- [修复后记录](../../tools/gpuparticles-regression/build/emission-freelist-fixed/results.log)：
  **15 项 PASS**，`EMISSION_FREELIST_FAILURES=0`；包括空池、刚好填满、部分空闲、非零 slotBase、
  4096 请求多组竞争、113 空槽／1024 请求、真实死亡回收及连续 8 帧满池；无存活槽覆盖或寿命错误。
- 独立审查使用隔离的 `review` 目录重跑相同 15 项，全部通过；旧 HEAD shader 负对照失败。
  Cylinder／PointCloud 的两条 FXC X4000 经 HEAD 对照确认为原有警告，本次未扩张修改。
- Shader 门禁：原 wrapper 触及 1200 秒运行时限，并非 shader 编译报错。保留已完成的 47 项，
  按原 profile／define／优化选项续跑剩余 12 项；[完整记录](../../_shader-check.log) 合计 **59 个 `*_EXIT=0`**，
  无非零退出码。仍有既有 FXC 警告，不能称为零诊断。
- AIO 刷新：`tools/cs-prepare-shaders.bat` 返回 `PREPARE_SHADERS_EXIT=0`；
  `build/ALL/aio/Shaders/GPUParticles/EmitCS.hlsl` 与工作源码 SHA-256 完全一致：
  `A8BA1053B650CFF8E1FC4D526078C83421E11C05679E1D69FEDF0EA680BC42D9`。
  只刷新工作区产物，未部署到 MO2／游戏。
- 回归已注册到 `run_all_regressions.ps1`；本次不声称整个总回归套件、游戏实机或物理 GPU 性能已验收。
  生产 C++ 未改，不需要仅为此修复重编 DLL。

### 16.5 用户实机验收（待执行）

1. 由用户部署工作区 AIO 的 `Shaders/GPUParticles/EmitCS.hlsl`，确保实际加载新 shader；必要时清 shader cache 或重启游戏。
2. 保持该 Box 配置，点击 `Reload Emitters` 重建池，丢弃旧版本已经破坏的 freelist；只换 shader 不会修复旧计数。
3. 等待填满后观察：`alive` 应稳定在实得 quota（未截断时 256），已有粒子不再因持续请求而重置位置或闪变。
   `spawned` 当前显示 CPU 发射请求数，满池仍可能显示 4–5，不能据此认定仍在实际重生。
4. 保留左侧短寿命发射器作对照，确认其正常死亡／重生；回报 Box 是否仍闪烁及当时的 `quota/alive`。
   其他深度、软粒子或光照造成的可见性变化需另行区分，单帧截图不能证明每颗粒子的身份与寿命。

设计回链：[freelist 时序与并发契约](../design/emission-pool.md#63-freelist-时序一帧延迟回收天然规避同帧竞争)。

<!-- APPEND -->
