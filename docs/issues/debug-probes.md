# 调试探针 / 投影干预

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「把『哪一团在绕相机』从推理题变成读数题，再变成可干预的开关」这一路工具：
> 面板读数、5 → 11 模式投影探针、`Camera Origin` 三选项、发射源覆盖、四条日志探针，
> 以及「每一项都能单独切掉」的方法论。
> 原出处：`PLAN.md` §38 + `particle-emission-pool.md` §17 / §17.9 / §17.11（§17.10 已单独成册 →
> [`reference/deployed-paths.md`](../reference/deployed-paths.md)）。
> 相关排查：[相机/坐标空间](./camera-space-saga.md) · [软粒子/深度](./soft-particles-depth.md) · [发射池](./emission-pool.md)

---

## 38. 干预式投影探针：每一项都能单独切掉（2026-10-10）

设计细节落在 `docs/particle-emission-pool.md` **§17.11**；部署与哈希见 [`reference/deployed-paths.md`](../reference/deployed-paths.md)。

### 38.1 起点：用户要的是干预，不是第四份读数

§17.3~§17.9 的探针是**读**（日志 + 手算）：`eye` / `b12` / `cached` 三元在 §29 已被证过三次一致，再打印只是
把同一句话写第四遍。用户明确要求的是**干预式开关**：**改掉**某一项 → 看画面朝哪边动。
本轮把 `RenderVS.hlsl` 那一行换算里**每一个可能错的项**都做成运行期可切换项，`Off` 仍是出货路径。

### 38.2 两条正交轴

| 轴 | 控件 | 管什么 | 默认 |
|---|---|---|---|
| 1 | `Mode`（`DebugProjectionMode`，5 → **11** 项） | 表达式怎么算：减相机 / 旋转 / billboard 展开 / 粒子位置 | `Off` |
| 2 | `Camera Origin`（`CameraOriginSource`，新增 3 项） | 减**哪个**相机位置（`eye` / `cached(b12)` / 相机对象） | `Eye`（出货） |

轴 2 选择发生在 **CPU**（`Draw()` 写进 `PerFrameData::cameraPosAdjust`），**shader 看不见这个开关** ⇒
`DIAG` 里那条 CPU 侧 NDC 预测也自动跟着走，不存在「预测用一个相机、绘制用另一个」的可能。
轴 1 的 6 个新模式：

| 编号 | 模式 | 切掉/换掉的项 |
|---|---|---|
| 5 | `No View rotation` | `mul(CameraView,·)`（旋转） |
| 6 | `View twice` | 反向假设：表达式**少**一次旋转 |
| 7 | `Inverse view first` | 插入 `CameraViewInverse`（`b12` c28） |
| 8 | `No billboard (dots)` | 张角（缩到点阵，**不是** `size = 0`：零尺寸三角形不光栅化 = 空天） |
| 9 | `World axis billboard` | billboard 的基（视空间 → 世界空间） |
| 10 | `Emitter centre` | 粒子位置本身（全部钉到 `emitter.position`） |

### 38.3 文件改动

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `DebugProjectionMode` 追加 6 项；新增 `enum class CameraOriginSource`；`Settings` 增 `CameraOriginProbe`（int，进 JSON）；`kPerFrameFlagProjectionMask` `0x7` → **`0xF`**；`PerFrameData::cameraPosAdjust` 注释改为「默认 eye，可由探针切换」 |
| `src/Features/GPUParticles.cpp` | `Draw()`：新增相机源三分支（clamp + 三个候选值 + `cameraOriginName`）；投影 clamp 上限改 `EmitterCentre`；`DIAG` 增印 `originSrc=` 与 `origin=(…)`（本轮**实际上传**的那个值）；`DrawSettings()`：`Mode` 组合框扩到 11 项 + 新增 `Camera Origin` 组合框与工具提示；`BuildEmitterData()` 注释标注「那个来源是默认值，可被探针切换」 |
| `features/.../RenderVS.hlsl` | 掩码 `0x7` → `0xF`，新增 6 个模式常量与分支：`EMITTER_CENTRE`（世界位置改写）、`WORLD_BILLBOARD`（**投影前**用世界轴展开）、`INVERSE_VIEW_FIRST`（`ViewToWorld` 插在 `WorldToView` 前）、`NO_VIEW` / `VIEW_TWICE`（旋转项）、`NO_BILLBOARD`（`corner * 0.25` 点阵） |
| `features/.../EmitCS.hlsl` | **仅注释**：过时句「consumers … subtract `FrameBuffer::CameraPosAdjust`」改为 `PerFrameData::cameraPosAdjust`（b1，§28 起） |
| `docs/particle-emission-pool.md` | 新增 **§17.11**（11 模式表 / 两条轴 / 位预算 / 订正 / 门禁 / 实机三步） |
| `docs/deployed-paths.md` | §5 换成 2026-10-10 的产物哈希表（DLL + `RenderVS.hlsl` + `EmitCS.hlsl` 需拷贝） |
| **未动** | `PerFrameData` 布局（仍 48 B）、`EmitterData` / `ParticleData` 布局、`CullCS.hlsl`、混合路径、既有 INI 键、schema/版本号、`RenderPS.hlsl` 软粒子双路径、`Mode` 之外的其余探针 |

### 38.4 门禁实测（2026-10-10 12:1x）

- `tools\cs-check-shaders.bat` → **7/7 `EXIT=0`**（两种 define 的 VS 都过；仅两条历史 warning）；
- `tools\cs-build-task.bat` → **`TASK_BUILD_EXIT=0`**（0 error / 0 warning）；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`（**本轮改了 shader，必跑**）；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- 未增删 shader 文件 ⇒ **不抬** feature ini 版本；`Shaders\Features\GPUParticles.ini` 与 live 哈希仍一致。

### 38.5 撤回与保留

1. **保留**（§17.11.4 写明为「代码级排除，不再作为结论」）：① 双 View、② 缺逆变换、③ billboard 轴污染中心。
   三条在**结构上**已排除，本轮把它们改成**可在实机上证掉**的模式（5/6/7/8/9）—— 结构与实测都要有，**实测优先**；
2. **撤回**「粒子随相机移动是正常视差 / 透视」（与 §36.6 / §37.8 第 3 条同一条）：世界锚定的云在相机旋转时
   只改变**屏幕位置**，不粘在相机上；
3. 本轮**没有**新的日志证据，也没有新的读数结论 —— 只有**可干预的开关**。任何「根因是 X」的结论都必须来自
   §17.11.6 的实机切换结果，而不是来自再次阅读同一批读数。

### 38.6 下一步（不代做）

1. 用户按 `particle-emission-pool.md` §17.11.6 在游戏里逐项切换并回报「相对地形的位移」（**每次只改一项**）；
2. 若 `Camera Origin` 切到某一项后云相对地形不动 ⇒ 根因就是该来源与引擎 `b12` 的差值，修法是把那一份作为
   唯一源（并删掉探针）；
3. 若 `Mode = Emitter centre` 也画不到它自己的世界位置 ⇒ 投影侧与相机来源都无关，转查 `b12` 的
   `CameraView` / `CameraProj` 本身与该 draw 的绑定时刻；
4. 若 `No billboard (dots)` 与云的质量中心不重合 ⇒ sprite 张角参与定位，改查 `size` / `Scale` 与近处淡出。

---

## 附：`particle-emission-pool.md` §17 —— 调试读数与投影探针（设计细节版，2026-10-09）

> 本轮不改粒子行为，只做两件事：**把软粒子深度的来源改对**（§17.5），以及**把「哪一团在绕相机」
> 变成可读数、可注入**（§17.2–§17.4）。之所以从「继续推理」改成「上读数」：到本轮为止，渲染链上
> 的相机输入已经**逐项实测正确**（§4.2 / §4.6，`PLAN.md` §30.4 / §30.7 / §31.1）：`CameraView`
> 旋转 == 主相机、平移 == 0、`b12` 绑定 == 引擎 per frame 缓冲、`b1` 眼睛 == `b12` 的
> `CameraPosAdjust`、`ResolveWorldOrigin()` 与 GPU 侧 `particle.position` 都是绝对世界坐标。
> **输入全对而现象仍错**这一组合本身就说明：剩下的分歧只能在「**投影这一步**」或「**我们看错了
> 哪一团**」，而这两者只能靠直接读数分开。

### 17.1 一句话设计

粒子缓冲**一个字节都不动**，探针位置走 **`PerFrameData`（`register(b1)`）在绘制时注入** ⇒ 面板上的
`ParticlePos` 永远等于「仿真真的算出来的位置」，而画面上的云可以来自「注入的位置」。
**把「数据」和「画出来」分开摆在一屏里**，是这一轮全部工具的共同目的。

### 17.2 面板读数（`GPUParticles` → `Debug`）

| 读数 | 来源 | 说明 |
|---|---|---|
| `World source` | `ResolveWorldOrigin(emitters[0])` | 与 `Draw()` 同一函数、同一帧调用 |
| `Camera pos` / `dEye` | `lastCameraPos`（本帧 `Draw()` 真正上传的 `cameraPosAdjust`） | 不是现场再查一次相机；`dEye` = 源到相机距离 |
| `Source screen UV` | CPU 复刻顶点着色器的投影（`ProjectToNdc()`，矩阵取**引擎 per frame 缓冲回读**） | `n/a` = 回读失败或点在相机后方 |
| `[i] xxx.ini: particle (x,y,z) dEye UV` | GPU 粒子缓冲**窗口回读** | 该发射器区间**最新 32 槽**中第一个存活槽 |

窗口取**区间顶部**（`slotBase + quota - kProbeSlots`）的原因：`EmitCS.hlsl` 从 freelist 头部取槽，
新粒子落在**区间高位**；窗口若开在区间开头，恰好会在发射器最忙的时候读到一片空槽。

回读时机与代价：只在**面板打开**或**每 30 帧**（供日志）跑一次 `CopySubresourceRegion` + `Map`；
staging 缓冲随粒子池一起创建（**绝不在帧内新建资源** ← `Reset()` 的教训）。未回读时读数显示
`n/a` 并清零，**不会留下上一帧的值**（陈旧数字比没有数字更坏）。

### 17.3 投影探针（`Projection Probe` → `Mode`）

`RenderVS.hlsl` 里那一行换算被拆成 5 个可选表达式；默认 **`Off` == 出货路径**，
所以「没动过设置文件的用户」与改动前逐像素一致。

| Mode | 表达式 | 用它回答什么 |
|---|---|---|
| `Off` | `WorldToView(p.position − cam)` | 出货路径（对照基准） |
| `Absolute world position` | `WorldToView(inject − cam)` | **数据是否错**：固定世界点仍跟着相机转 ⇒ 不是数据问题 |
| `Camera relative offset` | `WorldToView(inject)` | **是否重复减相机**：注入 `(0,0,500)` 应稳定停在相机前 500；若「贴在屏幕上不动」⇒ `CameraView` 其实要的是绝对坐标 |
| `No camera subtract` | `WorldToView(p.position)` | 相机位置是否根本不该减 |
| `Camera minus world` | `WorldToView(cam − p.position)` | 减法方向是否反了 |

`Inject X/Y/Z` 三框（Ctrl+点击可键入精确值）+ 三个预设按钮 **`= Camera` / `= Player` / `= Particle`**
（分别复制上面的 `Camera pos`、玩家引用坐标、`ParticlePos`）。
**`= Particle` + `Mode = Absolute` 是最干净的自洽检查**：注入仿真自己产出的坐标，画出来的云应当与
刚才那一团**完全重合**；不重合 ⇒ 顶点阶段确实动了位置。

> **订正（2026-10-09 晚 → §17.9）**：上面这段描述的是**当初的意图**，而当时的实现**够不到**它：
> 三个按钮**只**写 `Settings::InjectX/Y/Z`，该三元的唯一消费者是 `PerFrameData::debugParticlePos`，
> 只有 `RenderVS.hlsl` 在 `projectionProbe ∈ {1,2}`（`Absolute` / `Camera relative`）时读它。
> **发射源**走 `ResolveWorldOrigin()`（INI `Position` + Offset，或 FollowPlayer），与这三个字段
> **没有任何连线**。所以实机上「按 `= Player` 后 `World source` 纹丝不动」是**必然结果**，
> 不是「源本来就该在那」。修法见 §17.9。

### 17.4 日志探针（每 30 帧一行）

| 标签 | 内容 | 判读 |
|---|---|---|
| `DIAG` | `srcOverride` / `mode` / `world` / `eye` / `b12Pos` / `b1MatchesB12` / `cached` / `cam` / `player` / `render` / `playerRender` / `dEyeCam` / `dEyePlayer` / `probe` / `probeValid` / `probeNdc` / `inject` / `injectNdc` / `perFrameUpload` / `perFrameBytes` | **`b1MatchesB12=false`** ⇒ 这一次绘制用的相机位置与引擎当帧不一致（独立的故障源）；`probeNdc` = CPU 预测的屏幕坐标；`srcOverride` = 发射源此刻是否来自探针三元（§17.9）；`playerRender = player − eye` 是「若源就是玩家引用位置」的那份相机相对坐标（与 `render` 对照即可判断三种源里谁在生效）；`perFrameUpload` = 本帧交给 `perFrameCB->Update()` 的 `debugParticlePos`（**CPU 侧**值，`perFrameBytes` 打印块大小 = 48，**不是** GPU 回读——动态常量缓冲不能拷进 staging） |
| `DIAGP` | 每个有存活槽的发射器：`particle=(x,y,z)` / `dEye` / `aliveInWindow=n/32` | **仿真真的写进缓冲的世界坐标** |
| `DIAGE` | 每个发射器：上传的 `EmitterData` 的 `position` / `prevPosition` / `spawnCount` / `travel` / `quota` | **CPU 真的发给 GPU 的那一块**。`prevPosition` 是子帧插值的起点（设计上一帧落后，§4.2），两条并排即可看出「源在移动」还是「发射器瞬移」 |
| `DIAGR` | 峰值格子 `peak=(u,v)`（屏幕 UV，左上为原点）+ 24×14 ASCII 亮度图 | **实际光栅化位置**（绘制前后主 RT 差分） |

`DIAGR` 每次测量会 resolve + 拷贝一次全屏 RT（绘制前后共两次），是全套工具里唯一**能看出卡顿**的
探针，因此默认关闭：面板勾 **`Measure On Screen (1 frame in 30)`** 才跑。

**判读闭环**：`probeNdc`（CPU 预测）↔ `DIAGR peak`（实测）。
一致 ⇒ 顶点阶段没问题，分歧只剩「看错对象」或「采样口径」；不一致 ⇒ 顶点阶段本身（下一步见 §17.7）。

### 17.5 软粒子深度：换来源，而不是猜符号

**症状**：`Softness` 几乎不动（`PLAN.md` §31.9 #1 的前半）。

**旧写法**（`RenderVS.hlsl`）：把 `-viewPosition.z` 当「视空间正深度」交给 PS。它依赖**视空间朝向的
手性**：前向为 −Z 则正确，为 +Z 则 `fade` 恒为 1（`sceneDepth − 负值` 永远 ≥ `softness`）⇒
**软粒子静默失效**，而 Sprite 本身看起来完全正常。本轮不再猜这个符号，直接换来源。

**新写法**（`RenderPS.hlsl`）：用**像素自己的 NDC 深度**线性化 ——
`SharedData::GetScreenDepth(input.positionCS.z)`：

1. `SV_POSITION.z` 就是该像素写进深度缓冲的那个值：**遮挡 pass 正是把这个值交给硬件深度测试**，
   而遮挡在实机上已确认逐像素正确 ⇒ 该值必然与深度缓冲同量纲、同域；
2. 与场景深度走**同一个** `GetScreenDepth()` 线性化 ⇒ 两边直接相减，**不含任何手性假设**；
3. CS 自己的引擎着色器就是这么取「像素自身线性深度」的：`Lighting.hlsl:956`
   `SharedData::GetScreenDepth(input.Position.z)`（地形混合）。

近处淡出 `SoftenNearFade` 同步改用 `particleDepth`（正的相机距离），语义不变。
`RenderVS.hlsl` 里的 `viewDepth` 输出与 `RenderPS.hlsl` 里的对应输入**整体删除**
（`screenUV` 保留：它是面板 `Soft Particle UV` 探针的对照路径）。

> **订正**：`PLAN.md` §35.2 第 2 条当时写「`GetScreenDepth(raw)` 仍给出与 `-viewPosition.z` 同量纲的
> 视空间线性深度」——「同量纲」成立，但**符号**这一前提**从未被验证**；本节的结论是**不依赖符号**。

### 17.6 代码结构改动

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | 新增 `enum class DebugProjectionMode`；`Settings` 增 `ProjectionProbe` / `InjectX/Y/Z`（并入 NLOHMANN 宏）；`PerFrameData` 追加 `float4 debugParticlePos`（**32 B → 48 B**）；`EmitterDefinition` 增 `probeParticlePosition` / `probeParticleValid` / `probeAliveInWindow`；新增 `kPerFrameFlagProjectionShift/Mask` / `kProbeSlots` / `particleProbeStaging` / `lastCameraPos` / `screenMeasureRequested` |
| `src/Features/GPUParticles.cpp` | 匿名命名空间新增 `MulRowMajor()` / `ReadEnginePerFrameBuffer()` / `ProjectToNdc()`（并删除已失效的 `NormalizeRows3x3`，其在 `#if 0` 里的调用方整块标注为「被 §17 探针取代」）；`CreateParticleBuffer()` 建 `particleProbeStaging`（32 槽 / 1536 B）；`Draw()` 上传 `debugParticlePos` + 投影位、记录 `lastCameraPos`、新增**窗口回读**、新增 live `DIAG` / `DIAGP`、`DIAGR` 改为按需启用；`DrawSettings()` 新增 `Debug` 读数区 + `Projection Probe` 组；`readbackCounts` 增「1/30 帧」条件 |
| `features/.../RenderVS.hlsl` | `PerFrameCB` 追加 `float4 GPUParticles_DebugParticlePos`；`GPUParticles_Padding0` 改名 `GPUParticles_Flags`（**同偏移，仅改名**）；新增 5 模式投影开关；**删除** `viewDepth` 输出；`positionWS` 改用（注入后的）`worldPosition` |
| `features/.../RenderPS.hlsl` | **删除** `viewDepth` 输入；新增 `particleDepth = SharedData::GetScreenDepth(input.positionCS.z)`；软粒子 fade 与近处淡出都改用它 |
| `features/.../SimulateCS.hlsl` / `EmitCS.hlsl` / `CullCS.hlsl` | `PerFrameCB` 追加同一 `float4`（**「四份逐字节一致」镜像纪律**；三个 pass 都不读它） |

**未动**：`ParticleData` / `EmitterData` 布局、`CullCS` 逻辑、混合路径、`GPUParticles.hlsli`、
Emitter INI 的任何键、`RenderPS` 的软 UV 双路径探针、`kNoTexture` 回退。

### 17.7 门禁与下一步

- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`；
- `tools\cs-check-shaders.bat` → **7/7** `EXIT=0`；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`（**本轮改了 shader，必跑**）；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- **无新增 / 删除 shader 文件** ⇒ 不抬 feature ini 版本号；INI 未动 ⇒ 哈希不变。

**Phase 2（仅当 `probeNdc` ≠ `DIAGR peak`）**：在 `RenderVS.hlsl` 挂一个 debug UAV（OM 槽位 1），
把每个实例算出的 `positionCS.xyww` 写出去回读，做**三方对比**（VS 自报 / CPU 预测 / 实测像素）。
动手前先在游戏里拿到 §17.8 的表。

### 17.8 实机待验（交给用户）

1. 打开 `Debug` 区，站在粒子团前记录一行：`World source` / `Camera pos` / `Source screen UV`
   以及 `[0] ...: particle (...) UV (...)`；
2. **只转视角不移动**（第三人称原地转圈）⇒ 再记一行。判读：
   - `World source` 与 `particle` 坐标**基本不变**、而 `UV` **明显变化** ⇒ 数据侧正常；
   - `particle` 坐标**跟着相机跑** ⇒ 数据侧（发射点）问题，回 §4.5 / §29；
3. 若第 2 步判为「数据正常」，勾上 `Measure On Screen (1 frame in 30)` 并记 `DIAGR peak`：
   - `DIAGR peak` ≈ 第 1/2 步的 `Source screen UV` ⇒ **顶点阶段正确**，剩下的只是「哪一团在绕」；
   - 明显不等 ⇒ 顶点阶段问题 ⇒ 进 Phase 2；
4. 顺带验 §17.5：`SoftenNearFade` 由 `0` 调到 `100` ⇒ 贴脸的粒子应当**消失**；`Softness` 在
   `12` / `48` 之间切换 ⇒ 地面交汇处淡出距离**单调变长**（即 §16.6 的 ③④ 在本轮之后**重验一次**）。

---

### 17.9 发射源改写与 1/30 帧 off-by-one（2026-10-09 晚）

> 对应 `PLAN.md` §37。

#### 17.9.1 用户实测与结论

实机反馈：按 `= Camera` / `= Player` / `= Particle` 之后，面板 **`World source` 纹丝不动**。
结论：这三个按钮与**发射源**从来就没有连线，按了没反应是**必然**，不是观感问题（§17.3 的订正）。

#### 17.9.2 三条根因（逐条能对回代码）

| # | 根因 | 依据 |
|---|---|---|
| ① | 三个按钮**只**写 `Settings::InjectX/Y/Z`，该三元唯一消费者是 `PerFrameData::debugParticlePos`（`perFrame.debugParticlePos = float4(settings.InjectX, …)`），而它只被 `RenderVS.hlsl` 在 `projectionProbe ∈ {1, 2}`（`Absolute` / `Camera relative`）时读取 | 按钮 → 上传 → shader 三段链路 |
| ② | **发射源**由 `ResolveWorldOrigin()` 决定（INI `Position` + `FollowOffset`，或 `FollowPlayer` 下的玩家引用坐标），与①的三元没有任何数据流 | 函数体 |
| ③ | 即便注入**真的**生效，现有预设语义本身也是退化的：`= Player` + `Absolute` 在源已在玩家处时**无变化**；`= Camera` + `Absolute` 会裁到 `w = 0`（点在眼睛上）；其余组合把云推到屏外 | 投影数学 |

#### 17.9.3 修法（本轮落地）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | 新增**运行期**成员 `bool sourceOverride = false`（**不进 `Settings`** ⇒ 不落盘；与 `screenMeasureRequested` 同纪律：诊断量不许被手改的设置文件带进出货安装）；`ResolveWorldOrigin()` 的声明注释补第三条分支 |
| `src/Features/GPUParticles.cpp` `ResolveWorldOrigin()` | **开头**短路：`if (sourceOverride) return float3(settings.InjectX, settings.InjectY, settings.InjectZ);` —— 绝对世界坐标，**不**叠加 `FollowOffset`，**不**看 `a_definition` |
| `src/Features/GPUParticles.cpp` `DrawSettings()` | `Projection Probe` 组标题改为 **`Projection Probe / Emission Source Override`**；`Mode` **不动**，其上方新增勾选 **`Override Emission Source`**；三个预设按钮点击时**同时**置 `sourceOverride = true`；新增按钮 **`= INI (clear)`** 置回 `false`；`World source` 行在覆盖生效时追加 `[override: the probe position below]`；涉及的工具提示改写（含 `[i] … particle …` 行那条，说明覆盖开启后「粒子读数 ≈ 源」不再构成证据） |
| **未动** | 投影 `Mode` 组合框及其下方的两条公式开关、`PerFrameData` 布局（仍 48 B）、`EmitterData` 布局（仍 240 B）、`CullCS`、混合路径、既有 INI 键 |

**语义（锁定，勿再回退）**：

1. 覆盖开启时**所有**发射器解析到**同一个**点（`a_definition` 完全不参与）——这正是读数不含糊的原因；
2. 它改的是**数据侧**：`EmitterData::position` / `prevPosition` 由该点生成 ⇒ `EmitCS.hlsl` 在那一点
   生成、`SimulateCS.hlsl` 从上一帧那一点插值 ⇒ 云**真的**从那里发射（不再只是投影阶段换坐标）；
3. `FollowOffset` 被**故意跳过**：绝对点若能被滑块悄悄平移，「按钮没生效」与「offset 吃掉差值」
   又会重新混成一种现象，而这正是本次要消灭的歧义；
4. `= INI (clear)` **只关覆盖**，不改三元值 —— 源与探针输入两半可对照，不必重打数字。

#### 17.9.4 off-by-one：回读与日志**永远不在同一帧**

`Draw()` 里 `perFrame.frameIndex = frameIndex++` 是**后置**自增，而：

| 位置 | 相对自增 | 命中的「已存帧号」 |
|---|---|---|
| `readbackCounts = … \|\| (frameIndex % 30) == 0`（窗口回读） | **之前** | 0 / 30 / 60 … |
| `diagFrame = (frameIndex % 30) == 0`（日志，原实现） | **之后** | 29 / 59 / 89 … |

⇒ 二者**交错**：日志描述的那一帧，窗口回读**刚被无关分支清空**（未回读分支会把
`probeParticleValid = false`）⇒ `DIAGP` 从不打印，面板 `ParticlePos` 显示 `n/a`，
`= Particle` 长期禁用或带着上一轮的值。

**修法**：在自增**之前**求一次 `const bool diagFrame = (frameIndex % 30) == 0;`，
`readbackCounts = countReadbackRequested || diagFrame;`，后面所有消费者共用同一个值
（共 3 处；其中 2 处在 `#if 0` 死代码里，已改成注释 + 局部改名，避免复活时重定义）。

#### 17.9.5 撤回

1. **撤回**「探针的注入在 `Mode != Off` 时总是生效」：从未实测，且按 §17.9.2 ① 的接线在
   `Mode = Off` 时根本不读注入；
2. **撤回**「源跟随玩家就是设计，所以 `World source` 不动属正常」：不动的原因是**没有连线**，
   不是语义正确（§17.9.2 ②）；
3. **撤回**（重复 `PLAN.md` §36.6）「粒子随相机移动是正常的视差 / 透视」：世界锚定的云在相机旋转时
   只改变**屏幕位置**，不会**粘在相机上**。

#### 17.9.6 门禁实测（2026-10-09 22:5x）

- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`（0 error / 0 warning；该工程的 warning-as-error 是打开的）；
- `tools\cs-check-shaders.bat` → **7/7** `EXIT=0`（warning 仍只有 `ExponentialHeightFog.hlsli` 与 `EmitCS.hlsl:64` 两条历史项）；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`（本轮未动 shader，跑一遍作保险）；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- **本轮纯 C++**：不抬 feature ini 版本，shader 哈希与 live 保持一致；**DLL 变了，必须重新拷**
  （哈希表见 §17.10 与 [`reference/deployed-paths.md`](../reference/deployed-paths.md)）。

#### 17.9.7 实机待验（交给用户，3 步）

1. `Debug` → `Projection Probe / Emission Source Override`：先记 `World source`；勾
   **`Override Emission Source`**，按 **`= Player`** ⇒ `World source` 应当**立刻**变成玩家引用坐标，
   且行尾出现 `[override: the probe position below]`；
2. 按 **`= INI (clear)`** ⇒ `World source` 回到 INI / 玩家源；再按 **`= Camera`** ⇒ 变成眼睛位置
   （云会糊在脸上，属预期；此时可切 `Mode = Camera relative offset` 把它挪到相机前方）；
3. 日志侧：同一条 `DIAG` 的 `frame=` 应与 `DIAGP` **同帧出现**（off-by-one 已修），
   `DIAGP` 不再永远缺失；`DIAG` 里新增的 `srcOverride` / `playerRender` / `perFrameUpload` /
   `perFrameBytes`（= 48）随行打印。

---

### 17.10 部署路径单独成册（2026-10-09 晚）

本轮把「三份树（源码 / 构建 / MO2 live）+ 拷贝清单 + **live `default.ini` 才是被手改的权威副本** +
`Emitters\backup\` 不被扫描的依据 + 哈希核对配方 + 本轮哈希表」写进新文档
**[`reference/deployed-paths.md`](../reference/deployed-paths.md)**，入口是 `PLAN.md` **§37**。

要点复述（避免再去翻）：`tools\cs-build-task.bat` **只**把 DLL / PDB 送进 `build\ALL\aio`，
**不刷 shader**；改了 `.hlsl` 必须再跑 `tools\cs-prepare-shaders.bat`；live 的
`Emitters\default.ini`（2026-10-09 22:09:28，7 947 B）与 aio / `package` 的模板**内容不同**
（前者被手改成玩家脚下的字面量），排查时**一律读 live 路径**。

---

### 17.11 干预式投影探针：每一项都能单独切掉（2026-10-10）

> **本轮的方法论转向**：用户否掉的不是结论，而是**手段**。§17.3~§17.9 的做法是「读日志 + 手算矩阵」，
> 而同一个 `eye` / `b12` / `cached` 三元已经被 §29 证过三次一致，再加读数只是把同一句话写第四遍。
> 用户要的是**干预**：把某一项**改掉**，看画面怎么变 —— 改哪一项、画面朝哪个方向动，结论自己就出来了。
> 所以本轮把 `RenderVS.hlsl` 那一行换算里**每一个可能错的项**都做成可切换的，默认 `Off` 仍是出货路径。

#### 17.11.1 投影 `Mode`：从 5 项扩到 11 项

`GPUParticles::DebugProjectionMode` 追加 6 项；`RenderVS.hlsl` 里那一行换算的**每一项**对应一个可切换分支：

| Mode | 表达式（相对出货路径的那一项） | 切掉/换掉的是什么 | 实测怎么读 |
|---|---|---|---|
| `Off` | `WorldToView(p.position − cam)` | —— | 出货基准 |
| `1 Absolute world position` | 注入坐标当绝对世界坐标 | 粒子自己的位置 | 固定世界点仍跟相机转 ⇒ 不是数据问题 |
| `2 Camera relative offset` | `WorldToView(inject)` | 减法本身 | 注入 `(0,0,500)` 停在相机前 500 ⇒ 消费端要的是相机相对 |
| `3 No camera subtract` | `WorldToView(p.position)` | 减相机这一步 | 相机位置是否根本不该减 |
| `4 Camera minus world` | `WorldToView(cam − p.position)` | 减法方向 | 符号是否反了 |
| `5 No View rotation` | `CameraProj · (p.position − cam)` | **`mul(CameraView,·)` 这一步** | 云不再随相机摆 ⇒ 旋转项有问题；仍随相机摆（或整体出屏）⇒ 旋转项无关 |
| `6 View twice` | `WorldToView(WorldToView(p.position − cam))` | 反向假设：**少**了一次旋转 | 一次错两次对 ⇒ 表达式缺一步变换 |
| `7 Inverse view first` | `WorldToView(ViewToWorld(p.position − cam))` | 插入**逆变换**（`CameraViewInverse`，`b12` c28） | 「少了 unproject」这条候选的可执行版本 |
| `8 No billboard (dots)` | 四边形保留但缩到 `corner * 0.25` | **billboard 张角** | 云的质量中心不在点阵上 ⇒ 可见位置被 sprite 尺寸推走了 |
| `9 World axis billboard` | `worldPosition += float3(corner*size*0.5, 0)` 后再投影 | billboard 的**基**（视空间 → 世界空间） | 换成世界轴展开后位置变了 ⇒ 张角参与定位 |
| `10 Emitter centre` | `WorldToView(emitter.position − cam)` | 粒子的位置本身（全部钉到发射点） | **最干净的一条**：已知世界点若画不到它在世界里的位置 ⇒ 投影错，且与仿真无关 |

`8` 为什么不是「`size = 0`」：**零尺寸三角形一个像素都不光栅化**，屏幕上会是**空天**，
而「空天」与「云坏了」在观察上无法区分 —— 缩到点阵才是「位置仍在、只看中心」的可观测版本（见 `NoBillboard`
的注释）。

> **`Off` 的保证**：`GPUParticles_Flags` 的投影位为 0 时，`RenderVS.hlsl` 逐分支不进，走的就是改动前那条
> 表达式；`Mode = Off` 时没有 `if` 命中，也没有多出来的矩阵乘。

#### 17.11.2 `Camera Origin`：减的相机位置本身也做成下拉（CPU 侧）

投影模式管的是「表达式怎么算」，第二个轴是「减**哪个**相机位置」，两者正交：

| 选项 | 值 | 说明 |
|---|---|---|
| `Eye (shadow state, shipping)` | `Util::GetEyePosition()` | 出货源（§28 选的） |
| `FrameBuffer::CameraPosAdjust (cached)` | `globals::game::frameBufferCached.GetCameraPosAdjust()` | §27 先出过货、§28 换掉的那一份；**零成本**（读缓存，不做回读） |
| `WorldRootCamera translation` | `RE::Main::WorldRootCamera()->world.translate` | 相机对象自己的平移列，**不是**任何常量缓冲的快照 |

- 选择发生在 **CPU**（`Draw()` 决定写进 `PerFrameData::cameraPosAdjust` 的值），**shader 看不见这个开关** ⇒
  连 `DIAG` 里那条 CPU 侧 NDC 预测（`eyeFloat`）也跟着走，两边永远同一个表达式；
- 从 `cached` 换成 `Eye` 那一处**差值**就是本 bug 的报告指纹：**两个都是每帧相机量**，云的相对地形位移
  正是它们之差；地形走引擎 `b12`，所以「换到地形用的那一份 ⇒ 云相对地形不动」是可判定的（`DIAG` 的
  `b1MatchesB12` 与 `originSrc` 同帧给出）；
- 选中 `cached` 时**不做**真正的 `b12` 回读：那条 `CopyResource + Map` 会停顿管线，按 §17.4 的纪律只允许
  出现在 1/30 帧的日志里（`ReadEnginePerFrameBuffer` 的注释写明「callers are the settings panel and one log
  line every 30th frame」）。所以「缓存是否已陈旧」靠日志里 `cached` 与 `b12Pos` 并列**看出来**，而不是靠每帧读。

#### 17.11.3 位预算与布局（不变的）

| 项 | 值 |
|---|---|
| `PerFrameData::padding0` | 仍 1 个 dword；bit 0 软粒子 UV，**bit 1-4 投影模式**（原 1-3） |
| `kPerFrameFlagProjectionMask` | `0x7` → **`0xF`**（4 bit，0-15，现有 11 个模式） |
| `PerFrameData` | **仍 48 B**（未加字段） |
| `EmitterData` / `ParticleData` / `CullCS` / 混合路径 / 既有 INI 键 | **未动** |
| feature ini 版本 | **不抬**（未增删 shader 文件，只改文件内容） |

新增的第二个下拉是 `Settings::CameraOriginProbe`（`int`，进 JSON；与 `ProjectionProbe` 同纪律 —— 本 feature
既有的探针设置本来就落盘，保持一致）。**命名注意**：字段叫 `...Probe` 而不是枚举名 `CameraOriginSource`，
因为同名成员会在 `Settings` 作用域里**遮住**枚举（编译期 `C2039` 那类）。

#### 17.11.4 顺带订正

1. **`EmitCS.hlsl` 的过时注释已修**：原写「consumers … each subtracting the current
   `FrameBuffer::CameraPosAdjust`」，实际消费端减的是 **`PerFrameData::cameraPosAdjust`（b1，§28 起）**；
2. `Draw()` 里 `diagFrame` 的 1/30 帧 off-by-one **已在 §17.9 修掉**（求值点在自增之前），本轮复核：仍是一处求值、
   所有消费者共用；
3. **三条候选的代码级排除（保留，但不再作为「结论」）**：① 双 View —— `EmitCS` / `SimulateCS` 全程无相机量、
   `RenderVS` 恰好一次 `WorldToView` + 一次 `CameraProj`；② 缺逆变换 —— 全链没有 NDC → 世界的反投影，
   `ViewToUV` 只喂软粒子 UV；③ billboard 轴污染中心 —— 角点来自 `SV_VertexID ±1`，中心在加角点**之前**就投出去了。
   这三条**结构上**已被排除，而 §17.11.1 的 `5/6/7/8/9` 是把它们**在实机上**证掉的手段 —— 结构与实测都要有，
   但实测优先。

#### 17.11.5 门禁实测（2026-10-10 12:1x）

- `tools\cs-check-shaders.bat` → **7/7 `EXIT=0`**（`RENDER_VS` / `RENDER_VS_CULLED` 两条都过；warning 仍只有
  `ExponentialHeightFog.hlsli(46,3)` 与 `EmitCS.hlsl(64,2)` 两条历史项）；
- `tools\cs-build-task.bat` → **`TASK_BUILD_EXIT=0`**（0 error / 0 warning，warning-as-error 打开）；
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`（**本轮改了 `.hlsl`，必跑**）；
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`；
- **DLL 与两个 shader 变了** ⇒ MO2 需拷 **3 个文件**（`CommunityShaders.dll`、`RenderVS.hlsl`、`EmitCS.hlsl`），
  哈希表见 [`reference/deployed-paths.md`](../reference/deployed-paths.md) §5。

#### 17.11.6 实机待验（交给用户：**同一个视点，逐项切换，看相对地形的位置**）

1. 站定**不要动**（视角也固定），先把 `Camera Origin` 在三个选项间来回切：**云的位移是否等于**
   `Camera pos` / `cached` 两行读数之差（`Debug` 读数区能直接对）；
2. 停在 `Off`（出货），切 `Mode = Emitter centre`：整团应当**缩成发射点上一个薄片**并**贴在世界里那个点**上
   （INI `Position` 或面板 `World source`）。它若是浮在空中/穿进地里，且随视角转就跟着动 ⇒ 投影侧，
   与粒子数据无关；
3. 切 `Mode = No View rotation`：云应当**停止随相机摆动**（大概率落到屏外，这不是问题，看它是否还「贴住相机」）；
4. 切 `Mode = No billboard (dots)`：点阵的位置 vs 原来那团的可见质量中心 —— 两者不重合 ⇒ sprite 张角参与了定位；
5. 每一步只改**一项**，其余保持不动，并记录「相对地形/相对世界锚点」的位移，而不是屏幕位置。
---

## 附：两个诊断探针的「输入身份」与「样本归属」（1-13-4）

### 现象

- 固定世界锚点面板在**没有阴影输入**时仍可能显示一个「有效的近零阴影」；
- Utility draw 探针换锚点后，**旧锚点的 pending 样本**可能以当前锚点的名义显示出来。

### 根因

**① 锚点提交不检查输入可用性**
锚点探针在粒子 pass 里提交，读的是 t18 —— 粒子读的那张图。但提交前**没有**问「这张图在不在」：
t18 为空时阴影图读作零 moments，而 Chebyshev 界把零 moments 读成**完全被遮挡**。
回读只检查「有限 + 锚点标记」，于是「近零阴影」被发布成 valid。

**② Utility 探针直接读成员纹理**
Utility 探针读 `volumetricShadows.shadowCopySRV`（成员），而锚点探针继承粒子 pass 当时的 t18
（`sharedShadowMapSlot.Saved()`）。`VolumetricShadows.cpp` 在没有方向光时**发布空 t18 但保留旧 shadowCopySRV**
⇒ 两个探针**不保证**是同一个资源。

**③ 样本没有归属**
Utility 探针的样本不记世界坐标、也不记锚点 revision ⇒ 换点后旧样本仍以当前点的名义显示。
而且**只问一次不够**：pending 样本被拒绝是对的，但**已完成**的样本也属于某个 revision ——
锚点换掉之后、下一次回读回来之前，面板一直显示着旧锚点的读数。

### 处置

- 锚点探针提交前求 `EvaluateShadowAvailability`：**不可用就不提交**，面板显示 N/A / unavailable；
  回读**迟到**且输入已消失时，旧的有效读数**不得**覆盖当前的缺失状态（`haveValues` 由「当时可用」与「现在可用」共同决定）。
- 判定**只写一处**：`CommunityShaders/src/Features/GPUParticlesShadowAnchorDecision.h` 的
  `GPUParticlesShadowAnchor::DecideShadowAnchor()`。提交闸门与回读**两处都调它**，
  所以「能不能提交」与「能不能显示」不可能互相矛盾；**输入缺失不是 GPU 故障**，输入回来就再跑。
- 锚点面板记录**输入的身份**：view 指针、mip 范围、生产者 generation —— 不再用「成员纹理存在」冒充「生产可用」。
- Utility 探针的样本带**采集时的世界坐标**与**锚点 revision**；锚点被重新放置 / 绑定 / 跳回节点 / 清除时 revision 递增，
  **跟随节点移动不递增**（还是同一个点）；**旧 revision 的 pending 样本丢弃**；面板显示**实际采样世界点**。
- 归属放进生产状态 `GPUParticlesUtilityProbe::SampleState`：回读时 `AcceptReadback()` 决定收不收，
  **每次画面板时** `CanDisplay()` 再问一次「它还属于当前锚点吗」；面板同时显示锚点的 enabled / captured / revision。

### 证据

- `run_utility_probe_sample_probe.ps1`（直接 include 生产自己的 `GPUParticlesUtilityProbe.h`）：
  采集 A → 换到 B → A 的 pending **不被接受**（`accepted = false`），且仍带着它**采集时**的世界坐标；
  **完成 A → 换到 B → 新采集回来之前**，已完成样本**不再显示**；B 的新样本正常显示 ⇒ **PASS**。
  红：去掉渲染时的归属校验 ⇒ `FAIL: the completed sample of the old anchor is still shown after the anchor was replaced`。
- `run_shadow_anchor_decision_probe.ps1`（新增，直接 include 生产判定头文件）：
  输入缺失 ⇒ 不提交、不显示、**不算 GPU 故障**；输入回来 ⇒ 可以再测；生产在两处都调用该判定 ⇒ **PASS**。
  红：把判定改回旧行为 ⇒ **4 项 FAIL**（含 `a completed measurement was shown although the shadow input is missing now`）。

合同见 [`../design/lighting-parameter-audit.md`](../design/lighting-parameter-audit.md) §18.4 / §18.5。