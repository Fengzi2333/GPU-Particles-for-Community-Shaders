# 相机 / 坐标空间长链（`FollowPlayer` 与渲染空间）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「开了 Follow Player 反而一个粒子都看不见」开始的连环排查：从坐标空间误用、相机相对换算，
> 到 `b12` 的 `CameraView` 矩阵、绘制时未绑深度缓冲。含 §22–§31 全过程。
> **§39（2026-10-11）**：「粒子云相对地形漂移」——定位到粒子那次 draw 的**视图变换**，
> 并把矩阵改为**自包含**（三份来源 + 面板 `Matrix Source` 切换，实现与门禁见 §39.10）。
> **§40（2026-10-18）是最终结论**：矩阵 / 相机 / 投影链全部正确，真正错的是粒子 pass
> **自己设的 viewport**（NDC→像素这一层，所有 NDC 空间探针都看不到它）。修法与教训见 §40.4/§40.5。
> 原出处：`PLAN.md` §22–§31（本次整理**原样搬移**，仅调整标题层级；§39 为新增，无原出处）。
> 相关设计：[MVP 蓝图](../design/mvp-blueprint.md) · [技术方案](../design/tech-design.md) · [外观功能](../design/appearance-features.md)

---

## 22. 任务：修复 `FollowPlayer` 不可见 + 让 `ParticleCapacity` 真正运行时生效（2026-10-01）

### 22.1 Bug A：`FollowPlayer` 的发射源用错了坐标空间

| 项 | 内容 |
|---|---|
| 现象 | 开「Follow Player」粒子**完全不可见**；关掉后（`Position = 0,0,0`）反而可见；`Offset X/Y/Z` 拖动无任何变化 |
| 根因 | `BuildEmitterData()` 用 `player->GetPosition()`（= `TESObjectREFR::data.location`，**引用自身坐标**）当发射源；而 `RenderVS.hlsl` 用 `FrameBuffer::CameraView` 把 `particle.position` 提到裁剪空间 —— 该矩阵消费的是**渲染空间**，CS 其它 feature 一律传 `NiAVObject::world.translate`（`GrassBucketStore.cpp:399` 的 `shape->world.translate`、`LightLimitFix.cpp:849` 的 `geometry->world.translate`、`LightLimitFix.cpp:275/481` 的 `niLight->world.translate`）。两个空间相差数千单位，发射源落到视野外 ⇒ 一个粒子都进不了屏幕；`(0,0,0)` 恰好贴着相机原点，才显得「正常」 |
| 旁证 | `State.h:357` 注释明确写 `TES::GetWaterHeight in camera-relative Z`，确认 shader 侧世界空间是相机相对；`OFF` 用 `(0,0,0)` 可见而 `ON` 用「数千」不可见，正好是该空间的两种表现 |
| 修复 | `GPUParticles.cpp` 的 `BuildEmitterData()` 改用 `player->Get3D()->world.translate`（+ `FollowOffsetX/Y/Z`），补 `Get3D()` 空判断；另加一条**一次性** `logger::info`，把 `world.translate` 与 `data.location` 同时打印，实机一眼就能核对两个空间 |
| 未动 | Ini 的 `Position` 语义（`OFF` 分支）未改：它当前也按渲染空间解释，`(0,0,0)` 即相机处。若日后要「按绝对世界坐标摆 emitter」，需要额外减一次相机偏移，属独立改动 |

### 22.2 Bug B：`ParticleCapacity` 只有重启才生效（而且会越界）

| 项 | 内容 |
|---|---|
| 现象 | 改容量后「Apply Capacity」/「Reload Emitters」/设置面板 Apply 都不生效，只能重启；GUI 曾显示 `MaxParticles = 4194304` 却画面全无 |
| 根因 | ① 容量只在 `CreateParticleBuffer()` 里被消费，而它**只**由「Apply Capacity」按钮调用 —— 通用 Apply / Reload 都不重建缓冲；② `Draw()` 的活跃上限直接取 `GetParticleCapacity()`，与缓冲**真实**槽位数可以不一致（先 `Reload Emitters` 把 `MaxParticles` 钳到 4194304、缓冲却还是 1048576）⇒ dispatch 越界写 UAV，画面直接废掉 |
| 修复 1 | 新增 `bufferCapacity` 成员，`CreateParticleBuffer()` **成功后**记录真实槽位数 |
| 修复 2 | `Draw()` 每帧比对 `bufferCapacity != GetParticleCapacity()`，不一致就 `CreateParticleBuffer()`（try/catch）→ `CreateCullingResources()`（try/catch 降级）→ `LoadEmitters()`（按新容量重新钳制每个 INI 的 `MaxParticles`）。⇒ 改完**下一帧**生效，滑块 / 手改设置文件 / 重载设置三种来源全覆盖，无需重启 |
| 修复 3 | `activeParticles = min(emitter.maxParticles, bufferCapacity)`：按**缓冲真实尺寸**钳制，彻底杜绝越界 |
| 修复 4 | 滑块改为「编辑落定才提交」（`capacityEditValue` 暂存 + `IsItemDeactivatedAfterEdit` 提交）：拖动时不提交，避免每帧重建最多 256 MiB 缓冲把游戏卡死；`Draw()` 的重建条件也就只在落定时命中一次 |
| 修复 5 | 删除已冗余的「Apply Capacity」按钮（自动重建取代），tooltip 改为说明「编辑落定即重建」 |

### 22.3 验证记录（构建，2026-10-01 19:23）

| 步骤 | 命令 | 结果 |
|---|---|---|
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`GPUParticles.cpp` 重编；日志中 `: warning` / `: error` **零命中**；`Generating prepare_aio.stamp` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` **9 文件** |
| 产物 | `dir` 两处 DLL | `21,329,920 B / 2026-10-01 19:23`，`build\ALL\aio` 与增量包**完全一致** |

> ⚠️ 坑（本次踩到）：把两条 bat 用 `&` 串成一条命令时必须用**绝对路径**。`cs-build-aio.bat` 内部会
> `cd /d` 到 `CommunityShaders\`，此后相对路径 `tools\cs-build-*.bat` 找不到，脚本被静默跳过，
> 而 `&` 仍会继续执行后面的命令 —— 表现为「AIO 是新的、增量包还是旧的」。

### 22.4 实机验证步骤（交给用户执行）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 把 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖进 MO2 里的 mod | **shader 本次未改动**，只需覆盖 `SKSE\Plugins\CommunityShaders.dll` |
| 2 | 进游戏，保持「Follow Player」开启 | 粒子柱出现在**玩家身上**（此前完全不可见）；日志出现**一次** `FollowPlayer origin: world.translate=(...) data.location=(...)` |
| 3 | 拖动 `Offset X / Y / Z` | 粒子柱随偏移实时移动（此前毫无反应，因为粒子压根没画出来） |
| 4 | 把 `Particle Capacity` 拉大后**松开鼠标** | 无需重启；次日志出现 `Loaded N emitter(s)`（按新容量重钳每个 INI 的 `MaxParticles`） |
| 5 | 不做任何操作，直接改设置文件里的 `ParticleCapacity`，再触发一次设置重载 | 容量同样生效（`Draw()` 每帧比对 `bufferCapacity`） |
| 6 | 反证：关掉「Follow Player」，把 `Position` 改成一个明显偏移 | 粒子团按该偏移移动（`OFF` 分支语义未改，见 §22.1 的「未动」一行） |

---

## 23. 任务：`FollowPlayer` 的真正相机相对修复 + 粒子计数读数（2026-10-01 续）

### 23.1 Bug A 的真正根因：shader 世界空间是**相机相对**的（§22.1 的换算是空操作）

§22.1 把 `data.location` 换成 `world.translate` 后被实机日志证伪：两者**完全相同**
（`world.translate == data.location == (2020.98, 1993.17, 6976.34)`），所以那一步没有产生任何位移。
真正的变换在 `LightLimitFix.cpp:340`：

```cpp
auto worldPos = a_initialPosition - eyePosition;   // eyePosition = frameBufferCached.GetCameraPosAdjust()
```

即：`NiAVObject::world.translate` 是**绝对世界坐标**，而 shader 侧（`FrameBuffer::CameraView`，
`register(b12)`，见 `package/Shaders/Common/FrameBuffer.hlsli:9`）消费的是**相机相对世界坐标**。
CS 的每个 feature 都显式减掉眼睛位置（`LightLimitFix::SetLightPosition`、`GrassCollision.cpp:43`），
`RenderVS.hlsl:66`（`FrameBuffer::WorldToView(particle.position)`）也不例外。此前 `(0,0,0)`
之所以"看起来正常"，只是因为绝对原点恰好贴着相机——在相机相对空间里 `(0,0,0)` 就是相机位置。

| 项 | 落地 |
|---|---|
| 相机访问器 | `globals::game::frameBufferCached.GetCameraPosAdjust()`（`Globals.h:186`，`const float4&`）。与 `LightLimitFix.cpp:414` 同源；**不用** `shadowState::posAdjust`，因为第一人称下可能过期 |
| 换算 | `render = world − camera`，**统一**施加（`ON` / `OFF` 两条分支都减） |
| `ON` 分支 | `worldOrigin = player->Get3D()->world.translate + (FollowOffsetX/Y/Z)`，再减相机 |
| `OFF` 分支 | `worldOrigin = Ini[Shape]Position`（**绝对世界坐标**），再减相机 |
| 一次性日志 | 改为 `Origin: world=(...) camera=(...) render=(...) followPlayer=...`；§22.1 那条 `world.translate / data.location` 日志已删除 |

> ⚠️ **2026-10-02 更新（见 §25）**：`ON` 分支的**取点**已从 `player->Get3D()->world.translate`
> 改为 `player->GetPosition()`（`TESObjectREFR::data.location`）。换算方式（`render = world − camera`）
> 不变；只是 `Get3D()` 在第一人称返回的是第一人称机位节点，用它会让发射源贴到眼睛上（不可见）。
> §22.1 / §23 里所有 `world.translate` 的说法都以此条为准。

### 23.2 语义决定：INI `Position` 视为**绝对世界坐标**（收尾 §22.1「未动」行）

对 §22.1 遗留的「`OFF` 分支语义」按**方案 A** 落地（用户确认）：`Ini[Shape]Position` 与
`world.translate` 同为绝对世界坐标，`− camera` 只做一次、两条分支共用。

- 代价：`default.ini` 的 `Position = 0,0,0` 在 `OFF` 时落到**地图原点**（远离相机）⇒ 看不到。
  这是**预期语义**（作者写的就是世界原点）；要看粒子请保持 `Follow Player`（默认开）。
- 好处：只有一套心智模型，且与 `LightLimitFix` / `GrassCollision` 的写法完全一致。
- 若日后想回到旧观感（`OFF` 也按相机相对解释），只需在 `OFF` 分支跳过减相机这一步。

### 23.3 粒子计数读数（GUI，两个都加）

| 读数 | 来源 | 说明 |
|---|---|---|
| `Simulated slots` | `activeParticles`（CPU 已知） | 本帧仿真的槽位数，零成本、无需回读 |
| `Visible after cull` | `countBuffer` 回读 | 剔除后存活数，**精确**；`CopyResource` → `Map(D3D11_MAP_READ)` → `memcpy`，1 帧延迟 |

- 新增 `countStagingBuffer`（`D3D11_USAGE_STAGING` + `CPU_ACCESS_READ`，descriptor 镜像 `countBuffer`），
  在 `CreateCullingResources()` 里创建，并随剔除资源在两处降级 catch 中一并置 `nullptr`。
- 回读**只在设置面板打开时**执行：`DrawSettings()` 置 `countReadbackRequested = true`，`Draw()` 消费并清零。
  `DrawSettings` 在菜单渲染阶段执行（同帧 `Draw` 之后），所以是"上一帧置位、本帧消费"，对读数无影响。
- `CopyResource` 放在剔除 UAV 解绑之后（资源仍绑着 UAV 时不能复制）；该数字**不在绘制路径上**
  （instance count 早由 `CopySubresourceRegion` 发布）。
- 剔除关闭时没有存活列表，显示 `Visible after cull: <activeParticles> (culling off, every slot is drawn)`。

### 23.4 改动文件

- `src/Features/GPUParticles.cpp`
  - `BuildEmitterData()`：`worldOrigin`（绝对）→ 减 `GetCameraPosAdjust()` → `origin`（渲染空间）；一次性日志改写。
  - `CreateCullingResources()`：新增 `countStagingBuffer`。
  - `Draw()`：写 `lastActiveParticles`、消费 `countReadbackRequested`、剔除后精确回读；两处降级 catch 追加 `countStagingBuffer = nullptr`。
  - `DrawSettings()`：置回读请求；新增 `SeparatorText("Particle Counts")` 小节。
- `src/Features/GPUParticles.h`：新增 `countStagingBuffer` / `lastActiveParticles` / `visibleParticleCount` / `countReadbackRequested`。

### 23.5 验证记录（构建，2026-10-01）

| 步骤 | 命令 | 结果 |
|---|---|---|
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`GPUParticles.cpp` 重编；无 `: error` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` 共 8 文件 |
| 产物 | 两处 `CommunityShaders.dll` | `21,331,456 B / 2026-10-01 20:28`，AIO 与增量包**完全一致** |

> ⚠️ 本轮构建再次踩到同一条坑（§22.3 已记）：这套 shell 的终端无法稳定等待长命令，
> `cmake --build` 必须用 `start /min` 脱离前台，再轮询 `%TEMP%\cs-build-aio.log` 的 `AIO_BUILD_EXIT=`
> 与 `=== DONE ===`；否则下一条前台命令会把构建进程一起杀掉（日志出现 `User interrupt`）。

### 23.6 实机验证步骤（交给用户）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod | 本轮**未改 shader**，只需覆盖 `SKSE\Plugins\CommunityShaders.dll` |
| 2 | 保持「Follow Player」开启进游戏 | 粒子柱出现在**玩家身上**；日志一次性出现 `Origin: world=(...) camera=(...) render=(...)`，其中 `render` 应是**小的玩家局部量**（相机就在附近） |
| 3 | 拖动 `Offset X / Y / Z` | 粒子柱随偏移实时移动（±512 足够，因为已是玩家局部尺度，不需要 ±4096） |
| 4 | 打开 GPU Particles 设置面板 | 「Particle Counts」同时显示 `Simulated slots` 与 `Visible after cull`；关掉「Frustum Culling」时后者等于前者 |
| 5 | 反证：关掉「Follow Player」且 `Position` 留 `0,0,0` | 粒子落到地图原点 ⇒ **看不到**（§23.2 的预期语义）；把 `Position` 改成玩家附近的世界坐标才可见 |

---

## 24. 任务：暂时停用自定义视锥剔除（CullCS，2026-10-01 续）

> **2026-10-18 恢复后又停用**：§40 定位到视口根因后曾恢复剔除（改为每发射器一次、不再读 `register(b12)`，
> 见 [design/culling-indirect.md §20.15](../design/culling-indirect.md)），但实机发现引擎 / CS 自身剔除 +
> 硬件深度测试已经覆盖可见性，自建剔除没有收益，且开启时 `Upscaling::EncodeTexture` 计时出现未解释的累积。
> 结论：**不需要额外剔除**，代码整块保留注释，见 [§20.16](../design/culling-indirect.md)。
> 下面保留 2026-10-01 的停用记录。

> 背景：引擎自身的视锥剔除已经能把屏幕外粒子挡在绘制之前，[§20](../design/culling-indirect.md) 引入的自定义 CullCS
> 剔除因此成了重复劳动，还额外带来两份运行时着色器编译（CullCS.hlsl 与 RenderVS.hlsl
> 的 GPUPARTICLES_VISIBLE_LIST 变体）以及一份剔除缓冲。按用户要求：先注释掉而不是删除，
> 方便随时恢复；本轮不构建。

### 24.1 决定与做法

- 整块注释：把与剔除有关的实现与引用全部用 // 注释，并在关键位置留说明注释，恢复时
  逐块取消注释即可。
- 修改前已把原文件备份为 `CommunityShaders\src\Features\GPUParticles.cpp.bak`（验证通过后可删）。
- 不改头文件：`GPUParticles.h` 的成员（`renderVSCulled` / `cullCS` / `visibleListBuffer` /
  `indirectArgsBuffer` / `countBuffer` / `countStagingBuffer` / `visibleParticleCount`）与
  `Settings::FrustumCulling` 都保留声明。因为 `CreateShaders()` 的 catch 分支仍会写
  `renderVSCulled = nullptr;` 与 `cullCS = nullptr;`，成员一旦删除就编译不过；保留声明既
  不影响编译，也让恢复更省事。

### 24.2 改动清单（`GPUParticles.cpp`）

| 位置 | 处理 |
|---|---|
| `DrawSettings()` 的 Frustum Culling 复选框与 tooltip | 注释，并加说明 |
| `DrawSettings()` 的 Visible after cull 两行（含 `if (settings.FrustumCulling)`） | 注释；只保留 `Simulated slots` |
| `SetupResources()` 里的 `try { CreateCullingResources(); }` 降级块 | 注释 |
| `CreateShaders()`：`culledDefines`、`renderVSCulled.attach`、`cullCS.attach`、剔除失败 warn | 注释（不再编译两份着色器） |
| `Draw()` 重建缓冲处的 `try { CreateCullingResources(); }` 降级块 | 注释 |
| `Draw()` 的 `const bool cullParticles = ...` 门控 | 注释，并加说明 |
| `Draw()` 的 `readbackCounts` | 注释（剔除停用后已无人使用） |
| Pass 1.5（`if (cullParticles) {...}`：逐槽位压缩 + 写间接参数 + 计数回读） | 整块注释 |
| `Draw()` 渲染段的 VS 选择（`if (cullParticles)` 压缩列表变体 / `else` 全量变体） | 注释整块，改为无条件绑定全量变体 |
| `Draw()` 的绘制调用（`DrawInstancedIndirect` / `DrawInstanced` 二选一） | 注释整块，改为无条件 `DrawInstanced(4, activeParticles, 0, 0)` |

> 关键：最后两项不能只注释，必须补回无条件的全量路径，否则 VS 未绑定 / 不发起 DrawCall，
> 会直接看不到粒子。脚本已在注释块之后插入等价回退代码。

### 24.3 恢复方法

1. 取消 `CreateShaders()` 中被注释的 `culledDefines` / `renderVSCulled.attach` / `cullCS.attach` / 剔除 warn；
2. 取消 `SetupResources()` 与 `Draw()` 里的 `CreateCullingResources()` 降级块；
3. 取消 `Draw()` 的 `cullParticles` 门控与 Pass 1.5 整块；
4. 把渲染段无条件全量 VS 绑定的两行换回 `if (cullParticles) {...} else {...}`；
5. 取消 `DrawSettings()` 的复选框与 Visible after cull；
6. 确认 `Data\Shaders\GPUParticles\CullCS.hlsl` 与 `RenderVS.hlsl` 的可见列表变体仍在。

### 24.4 构建状态

- 本轮未构建（按用户要求先不急着编译）。
- 预期效果：不再在运行时编译 `CullCS.hlsl` 与 `RenderVS.hlsl` 的第二份变体，启动略快，少一份 compute shader 与剔除缓冲。
- `Settings::FrustumCulling` 仍照常序列化到设置文件，只是当前没有 GUI 入口。

### 24.5 实机验证（构建后）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 按 §23.5 的方式构建并覆盖 dll | 编译通过，无 `: error` |
| 2 | 进游戏，打开 GPU Particles 面板 | 无 Frustum Culling 与 Visible after cull，其余项不变 |
| 3 | 观察粒子 | 外观与停用前完全一致（全量路径），帧率不低于之前 |
| 4 | 查看日志 | 不再出现 CullCS / culling 字样 |

---

## 25. 修复：FollowPlayer 发射源改用玩家引用坐标（2026-10-02）

> 背景：§23 把发射源从「引用坐标」改成 `player->Get3D()->world.translate` 后，实机表现为
> **第一人称看不到粒子、第三人称才可见**，且源看起来像「贴住第三人称相机」。复查结论：
> 空间换算**没有**错（§23.1 的 `render = world − camera` 与 Step 1 挪进 shader 的
> `− FrameBuffer::CameraPosAdjust` 数学等价），错的是**取的是哪一份世界坐标**。

### 25.1 根因

| 项 | 事实 |
|---|---|
| 两个 3D 节点 | `RE::DrawWorld` 中 `pcFirstPerson3D`（`+0x18`）与 `pcThirdPerson3D`（`+0x20`）是**两个独立节点**（`DrawWorld.h:21-22`） |
| 重载语义 | `TESObjectREFR::Get3D()`（无参）默认取含第一人称的那一份；`Get3D(false)` 才是身体根节点（`TESObjectREFR.h:376-377`） |
| 既有先例 | 要「角色身体」的地方一律显式 `Get3D(false)`：`GrassCollision.cpp:81`、`Utils/ActorUtils.h:58` |
| 第一人称 | `Get3D()` 返回第一人称机位节点，其 `world.translate ≈ 相机位置` ⇒ 减 `CameraPosAdjust` 后 ≈ 0，粒子落在眼睛处 / 近裁剪面之后 ⇒ **不可见** |
| 第三人称 | `world.translate` 是身体根节点（落脚点），离第三人称相机仅 1–2 单位 ⇒ 转视角时读起来像「源被相机牵着」 |
| 正确取值 | `TESObjectREFR::data.location`（`player->GetPosition()`，`TESObjectREFR.h:420`）＝玩家自己的**绝对世界坐标**，与 INI `Position` 同空间（§23.2），且**不随人称模式变化**；`GrassCollision.cpp:48` 以它作世界距离比较即先例 |
| 与 §23.1 日志的关系 | §23.1 实测的 `world.translate == data.location == (2020.98, 1993.17, 6976.34)` 是**第三人称**下的结果；两种取点只在人称切换时才分叉，故「换算对、取点错」正好解释两种人称的不同表现 |

### 25.2 改动清单

| 文件 | 位置 | 处理 |
|---|---|---|
| `src/Features/GPUParticles.cpp` | `ResolveWorldOrigin()` | `FollowPlayer` 分支由 `player->Get3D()->world.translate` 改为 `player->GetPosition()`；去掉 `Get3D()` 空判断；doc 注释改写为「为何弃用 `world.translate`」 |
| `src/Features/GPUParticles.cpp` | `BuildEmitterData()` 顶部注释 | 「player's NiAVObject::world.translate」→「player's reference position」 |
| `src/Features/GPUParticles.cpp` | 一次性日志 | 按 §23.1 的设计表补回 `camera=` 与 `render=`，并加 `followPlayer=`（Step 1 实现时漏掉了这三项） |
| `src/Features/GPUParticles.h` | `ResolveWorldOrigin()` 声明注释 | 同步为 `GetPosition()`（`data.location`） |
| 未动 | `prevPosition` / 世界空间子帧插值 / `EmitCS.hlsl` 的 `- FrameBuffer::CameraPosAdjust` | 三者已正确：b12 与 `frameBufferCached` **同源**（`Globals.cpp:266` 从被映射的 `perFrame` 拷贝，`:284` 用同一指针判定），故 shader 侧减相机 ≡ 原 CPU 侧减相机 |

> 备注：`FrustumCulling`（§24 已停用）与本 bug 无关，无需改动。

### 25.3 构建与门禁记录（2026-10-02）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 增量编译 #1（当时还是日志版脚本） | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`；`GPUParticles.cpp` 重编；无 `: error`；`build\ALL\Release\CommunityShaders.dll` = **21,330,432 B @ 19:47**，`build\ALL\aio\` 内同尺寸同时刻（POST_BUILD 拷贝已执行 ⇒ 链接成功） |
| 头文件注释同步后复编 | `tools\cs-build-task.bat`（已改为控制台输出） | ✅ 完成（`build\ALL\Release\CommunityShaders.dll` 与 `build\ALL\aio\SKSE\Plugins\` 那份同尺寸同时刻前移，原为 19:47）；**§26/§27 二轮又复编一次**：21,330,432 B @ **22:03**，见 §27.3 |
| AIO 构建 | `tools\cs-build-aio.bat` | ✅ 完成（§27 二轮实测；本项目 **`COPY_SHADERS` 目标未定义**，shader 侧改跑 `cmake --build build\ALL --target prepare_shaders`，`build\ALL\aio\Shaders\GPUParticles\` @ 22:05），见 §27.3 |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | ✅ 完成：`GPUPARTICLES_ADDON_DONE`（§27 二轮：6 个 shader + `CommunityShaders.dll` + `default.ini`） |
| Shader 门禁 | `tools\cs-check-shaders.bat` | ✅ **6/6 `EXIT=0`**（§27 二轮改过 HLSL，实测记录见 §27.3；EmitCS 那条既有 `X4000` 无关） |

> **脚本变更（2026-10-02，用户要求）**：`tools\cs-build-task.bat` 不再把构建输出写进
> `_build-task.log`（该文件已从项目删除）。脚本里 `set "LOG=..."`、`> "%LOG%" 2>&1`、
> `>> "%LOG%" echo ...`、`type "%LOG%"` 全部移除，`cmake --build` 的输出与结尾的
> `TASK_BUILD_EXIT=` 直接打到控制台；新脚本会额外打一行 `=== TASK BUILD DONE ===` 便于识别结尾。
> 本文档与 `particle-emission-pool.md` 里「读 `_build-task.log`」的说明已同步改为「输出直接打到控制台」。
>
> ⚠️ 副作用：本项目这个终端环境**无法观测长命令是否结束**（命令会提前返回，新开命令又会关掉上一个
> 终端），所以改用控制台后，构建结果只能从**终端里最后一行 `TASK_BUILD_EXIT=`** 读取，
> 不能再由日志文件旁证。

### 25.5 顺带清理：构建脚本不再往项目里写日志（用户要求）

> （注：原文此节编号与下一节同为 `25.5`，此处**逐字保留**。）

| 项 | 处理 |
|---|---|
| `_build-task.log` | **删除**（项目根目录；删后核对输出 `BUILD_TASK_LOG=REMOVED`，复查 `NO_GONE`） |
| `tools\cs-build-task.bat` | 移除 `set "LOG=..."` 与所有 `> "%LOG%" 2>&1` / `>> "%LOG%" echo ...` / `type "%LOG%"`；`cmake --build` 的输出与结尾 `TASK_BUILD_EXIT=<RC>` 直接打到控制台，并新增 `=== TASK BUILD DONE ===` 作为结尾标记 |
| 文档同步 | `docs/PLAN.md` 6 处 + `docs/particle-emission-pool.md` 1 处：把「读 `_build-task.log`」改为「输出直接打到控制台」；§23.1 的旧设计表加了指向 §25 的取点更正注 |
| **仍写项目内日志的脚本** | `tools\cs-check-shaders.bat` → `_shader-check.log`（本轮**未改**：用户只点名 `_build-task.log`，如需一并改成控制台，见下） |
| 仍写日志但在项目外 | `tools\cs-build-aio.bat` / `cs-build-gpuparticles-addon.bat` → `%TEMP%\*.log`（不在项目里，未动） |

> ⚠️ 代价（已知并接受）：这个终端环境本就**看不到长命令何时结束**，日志文件是当时唯一的旁证手段；
> 改成控制台后，`cs-build-task.bat` 的结论只能从终端最后一行读取。作为替代旁证，本轮改用
> **产物时间戳**：`build\ALL\Release\CommunityShaders.dll` 与 `build\ALL\aio\SKSE\Plugins\` 里那份
> 同尺寸同时刻即表示 POST_BUILD 拷贝已执行（= 链接成功）。

### 25.5 实机验证步骤（交给用户）

> （注：原文此节编号与上一节同为 `25.5`，此处**逐字保留**。）

| # | 步骤 | 期望结果 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod | 本轮**未改 shader**，只需覆盖 `SKSE\Plugins\CommunityShaders.dll` |
| 2 | 第一人称、开「Follow Player」进游戏 | 粒子出现在**玩家脚下**（约在相机下方 1.6 世界单位）；低头即可看到粒子柱 |
| 3 | 切第三人称 | 源仍是**同一个世界点**（角色脚下），不再随人称切换而跳到相机上 |
| 4 | 查看日志 `[GPU Particles] Origin:` | `world=` 是玩家**绝对世界坐标**（数千量级，与 §23.1 的 2020.98 / 1993.17 / 6976.34 同量级）；`render = world − camera` 应为**约 1–2 单位**的玩家局部量，**不再**是几厘米（几厘米即代表仍贴在眼睛上） |
| 5 | 调 `Offset Z`（±128） | 粒子柱整体升降；第一人称下把它抬到视线高度即可正视看到 |

> 若第 2 步在第一人称**仍**看不到，且日志的 `render` 仍是「几厘米」，说明该场景下 `data.location`
> 也贴住了眼睛；届时改用 `Get3D(false)`（强制身体根节点，`GrassCollision.cpp:81` 同款写法）作锚点。

---

## 26. 修复：粒子 `position` 全程改用绝对世界坐标（相机相对空间跨帧漂移）（2026-10-02）

> 背景：§25 修好**取点**后，实机表现为 **第一人称正常、第三人称异常** —— 粒子源像**贴住相机**，
> 转动视角时留下可见**拖尾**。§25 的结论「换算没错、只是取点错」不足以解释第三人称的失败，
> 遂把整条 `EmitCS → SimulateCS → RenderVS` 链路重新过一遍（同时把**空间**与**取点**一起复查）。

### 26.1 根因：相机相对空间被跨帧累积

| 阶段 | 原先实现 | 问题 |
|---|---|---|
| `EmitCS.hlsl` 出生 | `particle.position -= FrameBuffer::CameraPosAdjust.xyz` | 把粒子降到**相机相对空间** |
| `SimulateCS.hlsl` 积分 | 每帧 `particle.position += particle.velocity * deltaTime` | 在**相机相对坐标**上**跨帧**累加 |
| `RenderVS.hlsl` 投影 | `WorldToView(particle.position)`（`CameraView` 消费相机相对） | 用**本帧**相机投影**上一帧参考系**的坐标 |

`CameraPosAdjust` 是**每帧眼睛位置**，第三人称下相机绕角色大幅移动 ⇒ 相机相对空间的参考点每帧都在漂移。
粒子的相对坐标只在出生时算过一次，之后 `SimulateCS` 只做 `+= velocity * dt`，**从不补偿这个漂移**。
结果：粒子像被镜头拖拽（**贴相机 + 拖尾**）。

- **第一人称**：相机 ≈ 角色，`CameraPosAdjust` 几乎不动 ⇒ 看不出；
- **第三人称**：相机绕角色转，`CameraPosAdjust` 帧间大幅变化 ⇒ 明显。

> 这正是 `docs/particle-emission-pool.md` §4.2 那句「在相机相对空间对 `position` 运算 = 把相机位移误算成
> 发射器位移，粒子随镜头被拖拽」的**完整版**：早先只把它套用到了 spawn 的**插值**上，漏了 `SimulateCS` 的**积分**
> 同样（且更严重地）踩了这个坑。§4.1 的「只需改发射这一步，`SimulateCS` 一律不动」是错误结论。

### 26.2 取点复查（一并过一遍）

| 项 | 结论 |
|---|---|
| 取点实现 | `ResolveWorldOrigin()` 用 `player->GetPosition()`（= `TESObjectREFR::data.location`，**绝对世界坐标**、人称无关） |
| 是否要改成 `Get3D(false)`（身体根节点）？ | **不需要**。`data.location` 与 `Get3D(false)->world.translate` 同为绝对世界坐标、同空间，二者第三人称下数值相等（§23.1 实测）。`data.location` 更稳（不依赖 3D 加载），且与 INI `Position` 同空间 |
| 为何不用 `Get3D()`（无参）？ | 无参在第一人称返回**第一人称机位节点**（≈眼睛），减相机后 ≈ 0 ⇒ 源贴眼睛、不可见（§25） |
| 取点是否是本次第三人称故障的原因？ | **不是**。第三人称贴相机完全由「相机相对空间跨帧漂移」解释；取点已正确，**不改** |
| `prevPosition` 更新顺序 | 复核 `Draw()`：`BuildEmitterData()`（读**上一帧**的 `previousWorldPosition`）先于 `previousWorldPosition = worldOrigin` ⇒ 顺序正确，无额外一帧拖尾 |

### 26.3 改动清单

| 文件 | 位置 | 处理 |
|---|---|---|
| `features/.../EmitCS.hlsl` | `main()` 写入前 | **删除** `particle.position -= FrameBuffer::CameraPosAdjust.xyz;`，`position` 保持世界坐标；改注释 |
| `features/.../EmitCS.hlsl` | 文件头 | **删除** `#include "Common/FrameBuffer.hlsli"`（不再需要） |
| `features/.../EmitCS.hlsl` | `GPUParticles_Spawn()` 注释 | 「before the space conversion in main()」→「matches the world space origin」 |
| `features/.../RenderVS.hlsl` | `viewPosition` 计算 | `WorldToView(particle.position)` → `WorldToView(particle.position - FrameBuffer::CameraPosAdjust.xyz)` |
| `features/.../CullCS.hlsl` | 视锥测试 | `float4(particle.position, 1.0)` → `float4(particle.position - FrameBuffer::CameraPosAdjust.xyz, 1.0)` |
| `features/.../GPUParticles.hlsli` | `ParticleData.position` / `EmitterData.position` 注释 | 明确「**absolute** world space；consumers subtract CameraPosAdjust」 |
| `src/Features/GPUParticles.cpp` | `BuildEmitterData()` 顶部注释 | 「EmitCS performs the conversion」→「consumers subtract CameraPosAdjust」 |
| `src/Features/GPUParticles.cpp` | 一次性日志注释 | 「EmitCS.hlsl reads back out of register(b12)」→「RenderVS.hlsl (and CullCS.hlsl) subtract」 |
| `src/Features/GPUParticles.cpp` | `Draw()` EmitCS pass | **删除**给 EmitCS 绑 `register(b12)` 的两行 + 对应 unbind（EmitCS 不再读 FrameBuffer） |
| `src/Features/GPUParticles.h` | `BuildEmitterData()` 声明注释 | 同步为「consumers subtract CameraPosAdjust」 |
| `docs/particle-emission-pool.md` | §0 D4 表 / §4.1 / §4.2 / §8.3 | 同步「粒子全程世界坐标、消费端减相机」；§4.1 纠错；新增 §4.4 / §4.5 |
| **未动** | `SimulateCS.hlsl` | 其世界空间积分现在**正确**（`position` 已是世界坐标），无需改动 |
| **未动** | 取点 `ResolveWorldOrigin()` | 已正确（§26.2） |

### 26.4 影响面与兼容性

- **相机位置的来源（§26.7 二次修订）**：`RenderVS` / `CullCS` 减的相机位置**不再**取自 `register(b12)` 的
  `FrameBuffer::CameraPosAdjust`。CPU 每帧把 `frameBufferCached.GetCameraPosAdjust()` 写进
  `PerFrameData::cameraPosAdjust`（`register(b1)`），两个消费端改读它。原因见 §26.7；
- `register(b12)` 仍绑定（`VSSetConstantBuffers(12, 1, { *globals::game::perFrame })`，§19 起就在），
  但现在**只**供 `FrameBuffer::CameraView` / `CameraProj` / `CameraViewProj` 等矩阵使用；
- GPU 侧 `ParticleData` **结构体布局未变**（只改语义），CPU 镜像与 `STATIC_ASSERT_ALIGNAS_16` 不受影响；
  `PerFrameData` 追加一个 `float4`（16 B → 32 B），`PerFrameCB` 块的 4 份副本同步
  （`SimulateCS` / `EmitCS` / `RenderVS` / `CullCS`）；
- `SimulateCS` / `RenderPS` 绑定模式未改（`SimulateCS` / `EmitCS` 早已是 `CSSetConstantBuffers(0, 2, …)`，
  只是块里多了一个字段）；
- 需**重新编译 shader**（HLSL 走运行时编译，不随 DLL）：`tools\cs-check-shaders.bat` 必须全通过，
  再把新 shader 拷进 AIO 树；
- **无需**改 emitter INI：`FollowPlayer` / `Offset` / 各空间语义对外不变（只是内部换了一次换算位置）。

### 26.5 验证步骤

| 步骤 | 动作 | 预期 |
|---|---|---|
| 1 | `tools\cs-check-shaders.bat` | VS / PS / CS 全部编译通过（**本轮实测 6/6 通过**，见 §26.6） |
| 2 | `tools\cs-build-task.bat` | 控制台末尾出现 `=== TASK BUILD DONE ===`；`Release\CommunityShaders.dll` 时间戳更新（**本轮实测通过**，见 §26.6） |
| 3 | `tools\cs-build-aio.bat` | 新 shader 进入 `build\ALL\aio\Shaders\...` |
| 4 | 进游戏，**第一人称** | 粒子源在角色身上、运动独立（不回归） |
| 5 | 进游戏，**第三人称**，左右转视角 | 粒子源**稳定贴在角色身上**，**不再贴相机、不再有拖尾** |
| 6 | 一次性日志 `[GPU Particles] Origin:` | `world=` 为数千尺度（绝对世界坐标）；`render = world − camera` 的量级等于**相机到取点的距离** —— 第一人称约 1–2 单位，**第三人称 / TFC 约 100–200 单位**（机位距离），**不是**几厘米 |

### 26.6 门禁实测记录（2026-10-02）

| 步骤 | 命令 | 结果 |
|---|---|---|
| Shader 门禁 | `tools\cs-check-shaders.bat` | **6/6 通过**：`RENDER_VS_EXIT=0` / `RENDER_VS_CULLED_EXIT=0` / `RENDER_PS_EXIT=0` / `SIMULATE_CS_EXIT=0` / `EMIT_CS_EXIT=0` / `CULL_CS_EXIT=0`。EmitCS 仍有一条 `X4000: use of potentially uninitialized variable (GPUParticles_AcquireSlot)`，属既有告警（`previous = 0u` 的 out 参数写法，与本轮改动无关） |
| 增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，`=== TASK BUILD DONE ===` 出现；重编 `GPUParticles.cpp` / `Globals.cpp` / `Feature.cpp` / `Deferred.cpp`；链接产出 `build\ALL\Release\CommunityShaders.dll`，并执行 `Copying built DLL and PDB to AIO package`；无 `: error` |
| AIO 打包 | `tools\cs-build-aio.bat` + `cmake --build build\ALL --target prepare_shaders` | `build\ALL\Release\CommunityShaders.dll` = 21,330,432 B @ **22:03**（链接成功，POST_BUILD 已拷进 `build\ALL\aio\SKSE\Plugins\` 同尺寸同时刻）；本项目 **`COPY_SHADERS` 目标未定义**（`MSB1009: 项目文件不存在`），改跑 `prepare_shaders`，`build\ALL\aio\Shaders\GPUParticles\` 的 `CullCS` / `EmitCS` / `GPUParticles.hlsli` / `RenderVS` / `SimulateCS` 5 个文件 @ **22:05** 全部刷新（`RenderPS` 本轮未改，保持 09-29） |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`；`build\ALL\gpuparticles-addon\` 含 6 个 shader + `CommunityShaders.dll` + `Emitters\default.ini` |
| 实机 | MO2 起游戏，第一 / 第三人称 + `TFC` | 待用户验收 |

---

## 27. 二次修复：VS 阶段的 `register(b12)` 相机位置不可靠（2026-10-02）

> ⚠️ **本节结论已被 §28 修订**：把相机位置改由 CPU 提供（`register(b1)`）的**方向**成立，但
> 选用的数据源 `globals::game::frameBufferCached.GetCameraPosAdjust()` **被实机否决**
> （第三人称 / `TFC` 仍跟相机、`TFC 1` 仍缩放）。§28 改用 `Util::GetEyePosition()`
> （= `shadowState->posAdjust.getEye()`）。下方 §27.2 的「数据源」一行只作历史记录保留。

§26 把粒子改成「全程世界坐标 + 消费端减相机」后，**第一人称恢复正常**，但
**第三人称 / `TFC` 仍复现**：源停在玩家与相机之间的一个**固定比例位置**（`TFC 1` 把相机飞离时，
源被拉成一条从角色延伸到相机的轨迹）。第一人称相机 ≈ 角色不动 ⇒ 误差 ≈ 0，所以第一轮看不出。

### 27.1 根因

| 项 | 内容 |
|---|---|
| 根因 | 消费端减的 `FrameBuffer::CameraPosAdjust` 来自 **`register(b12)`**，即引擎的 `perFrame` buffer。GPUParticles 是**全 CS 唯一在 VS 阶段读 `b12`** 的 feature（§19：其余 6 处 `SetConstantBuffers(12)` 全是 `CSSetConstantBuffers`）⇒ VS 阶段 `b12` 里那份 `CameraPosAdjust` 与同块里的 `CameraView` 可能不同帧 / 非主相机，**减相机减错了值**；差值随 `TFC` 相机飞离距离线性增长 |
| 为何第一人称不显 | 第一人称相机与角色几乎重合，`CameraPosAdjust` 基本不动 ⇒ 误差 ≈ 0 |
| 为何只错位置不错方向 | `CameraView`（`b12`）是**纯旋转 + 透视**，不含相机世界位置，错帧影响远小于 `CameraPosAdjust`；`KCD` 式的「减相机」才是决定源落在哪里的那一项 |
| 反证（空间语义） | `RaymarchVolumetricRaysPS.hlsl:60` 的 `samplePos + cameraOffset`（`cameraOffset = CameraPosAdjust.xyz`）证明 `CameraView` / `CameraViewProj` 消费**相机相对**坐标 ⇒ `WorldToView(position − camera)` 的**数学**本来就对，错的只是 `camera` 的**取值来源** |

### 27.2 修复：相机位置改由 CPU 提供（`register(b1)`）

| 项 | 内容 |
|---|---|
| 数据源 | `Draw()` 每帧 `perFrame.cameraPosAdjust = globals::game::frameBufferCached.GetCameraPosAdjust()`（与一次性日志、`LightLimitFix.cpp:414` **同源**），经 `PerFrameCB`（`register(b1)`）传给 shader |
| 消费端 | `RenderVS.hlsl` / `CullCS.hlsl` 改读 `GPUParticles_CameraPosAdjust.xyz`，**不再**碰 `b12` 的 `CameraPosAdjust` |
| 矩阵仍走 `b12` | `FrameBuffer::CameraView` / `CameraProj` 保持原样（见 §27.1「为何只错位置」） |
| 为何不照搬「CPU 端预减后存 buffer」 | 那会把相机相对坐标重新引入**跨帧持久化**，直接回到 §26.1 的拖尾问题。本方案只换**相机值的来源**，`particle.position` 仍是绝对世界坐标，§4.4 的架构不动 |

改动文件：

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `PerFrameData` 追加 `float4 cameraPosAdjust`（16 B → 32 B；`STATIC_ASSERT_ALIGNAS_16` 仍成立） |
| `src/Features/GPUParticles.cpp` | `Draw()` 填 `perFrame.cameraPosAdjust`；Render pass 的 `VSSetConstantBuffers(0, 1, …)` → `(0, 2, …)`（b0 emitter + b1 per frame），解绑同步为 2 个；`b12` 仍绑（矩阵）；`BuildEmitterData()` 与 CullCS 注释块同步 |
| `features/.../RenderVS.hlsl` | 新增 `cbuffer PerFrameCB : register(b1)`；`WorldToView(particle.position - GPUParticles_CameraPosAdjust.xyz)` |
| `features/.../CullCS.hlsl` | 新增同一 `PerFrameCB`；视锥测试改减 `GPUParticles_CameraPosAdjust.xyz` |
| `features/.../SimulateCS.hlsl` / `EmitCS.hlsl` | `PerFrameCB` 追加同一 `float4`（这两个 pass 不读它，但块必须**逐字节一致**） |
| `features/.../GPUParticles.hlsli` | `ParticleData.position` / `EmitterData.position` 注释 → 「absolute world space; consumers subtract `PerFrameData::cameraPosAdjust`」 |

### 27.3 门禁实测（2026-10-02 22:0x）

| 步骤 | 命令 | 结果 |
|---|---|---|
| Shader 门禁 | `tools\cs-check-shaders.bat` | **6/6 `EXIT=0`**（EmitCS 那条既有 `X4000` 无关） |
| C++ 编译 | `tools\cs-build-task.bat` / `cs-build-aio.bat` | `build\ALL\Release\CommunityShaders.dll` = 21,330,432 B @ **22:03** |
| AIO shader 同步 | `cmake --build build\ALL --target prepare_shaders` | `build\ALL\aio\Shaders\GPUParticles\` 5 文件 @ **22:05** |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE` |

### 27.4 待实机验收

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod（本轮**改了 shader**，DLL + `Shaders\GPUParticles\` 都要覆盖） | — |
| 2 | 第一人称、开「Follow Player」 | 粒子源在角色身上（不回归） |
| 3 | **第三人称**左右转视角 | 源**稳定贴在角色身上**，**不再贴相机、不再有拖尾** |
| 4 | `TFC 1` 把自由相机**飞离**角色 | 源**留在角色身上**，**不跟随相机**（这是本轮的判定性用例） |

---

## 28. 三次修复：相机位置改取渲染器 shadow state 的眼睛位置（2026-10-02）

> ⚠️ **本节结论已被 §29 修订**：§27 的 `register(b12)`、§28 的 `Util::GetEyePosition()` 与 §27 首版的
> `frameBufferCached`，**三者在第三人称 / `TFC` 下表现完全一致**（源都跟相机、`TFC 1` 都缩放）⇒
> 指向「相机取值来源」的根因判断**不成立**，故障不在「减哪个相机」。§28.1「正确来源」一行只作历史记录保留。

§27 把相机位置从 `register(b12)` 挪到 CPU 侧的 `register(b1)` 后，**第一人称正常，但第三人称 /
`TFC` 仍复现**：源依旧跟着相机走，`TFC 1` 把相机飞离时源被拉成从角色延伸到相机的轨迹。
这直接否定了 §27 选用的数据源 `globals::game::frameBufferCached.GetCameraPosAdjust()`。

### 28.1 根因（修订 §27）

| 项 | 内容 |
|---|---|
| §27 的隐含假设 | `frameBufferCached`（`Map` / `Unmap` hook 抓的 per frame 快照）就是「当前正在渲染的相机」 |
| 实机结论 | **假设不成立**。第三人称 / `TFC` 下源仍跟相机、`TFC 1` 仍缩放 ⇒ 该快照在 `GPUParticles::Draw()` 执行的那一刻**不是本帧主相机** |
| 为什么 | `GPUParticles::Draw()` 跑在 deferred 末尾，此前 shadow / water / cubemap 等 pass 同样会 `Map` / `Unmap` 引擎的 per frame buffer，缓存因此可能停在**别的相机**上。这与 `LightLimitFix.cpp:411` 的注释互为对偶：那里写明 `shadowState::posAdjust` 在**第一人称**可能 stale（偏差约 1.6 单位，肉眼看不出），而第三人称 / `TFC` 恰恰是 `posAdjust` **可靠**、per frame 快照**会错帧**的场景 |
| 正确来源 | `Util::GetEyePosition()` == `shadowState->GetRuntimeData().posAdjust.getEye()`：渲染器 shadow state 里引擎**实时维护的当前渲染相机**眼睛位置，不随 `Map` / `Unmap` 时序漂 |
| 同类范例 | `GrassCollision.cpp:43`（**VS 阶段**、同类型操作）、`TerrainBlending.cpp:268`、`Skylighting.cpp:196`、`DynamicCubemaps.cpp:324` 都用它做相机相对换算 |
| 数据侧已排除 | `ResolveWorldOrigin()` / `BuildEmitterData()` / `EmitCS` / `SimulateCS` 全程无相机量，`particle.position` 是绝对世界坐标 ⇒ 故障只在**渲染侧**（VS 投影时减错了相机位置） |

### 28.2 修复（最小改动）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.cpp` | 新增 `#include "Utils/Game.h"`；`Draw()` 内 `perFrame.cameraPosAdjust` 来源由 `globals::game::frameBufferCached.GetCameraPosAdjust()` 改为 `Util::GetEyePosition()`，写成 `float4(eye.x, eye.y, eye.z, 0.0f)`；一次性日志同时打印 `eye=` 与 `cachedCamera=`，便于对照两者在第三人称 / `TFC` 下是否分歧 |
| `src/Features/GPUParticles.h` | `PerFrameData::cameraPosAdjust` 的文档注释更新（来源改为 shadow state 眼睛位置） |
| `features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl` | **仅注释**更新（`PerFrameCB` 块头与 `main()` 内说明），**逻辑不变** —— 仍读 `register(b1)` 的 `GPUParticles_CameraPosAdjust` |

**未动**：`PerFrameData` 布局（仍 32 B）、`PerFrameCB` 绑定与解绑、`b12` 的 `CameraView` / `CameraProj`
绑定、`EmitCS` / `SimulateCS` / `CullCS` / `RenderPS` 逻辑、emitter INI、`ResolveWorldOrigin()`。

### 28.3 门禁实测（2026-10-02 23:0x）

| 步骤 | 命令 | 结果 |
|---|---|---|
| Shader 门禁 | `tools\cs-check-shaders.bat` | **6/6 `EXIT=0`**（VS / VS-culled / PS / SimulateCS / EmitCS / CullCS；EmitCS 那条既有 `X4000` 与本轮无关） |
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`，无 `: error`；`build\ALL\Release\CommunityShaders.dll` → `build\ALL\aio\SKSE\Plugins\CommunityShaders.dll` = **21,331,456 B @ 23:07**（较 §27 的 21,330,432 B 增长 1,024 B，符合新增调用与日志）；`prepare_aio` 同时把改动后的 `RenderVS.hlsl` 拷进 `build\ALL\aio\Shaders\GPUParticles\`（@ 23:07） |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `ADDON_EXIT=0`，`GPUPARTICLES_ADDON_DONE`（6 个 shader + `CommunityShaders.dll` + `Emitters\default.ini`） |

> **构建脚本踩坑（本轮）**：`tools\cs-*.bat` 必须用**独立进程**启动（PowerShell
> `Start-Process -FilePath cmd.exe -ArgumentList '/c','<bat>' -WindowStyle Hidden`）。
> 用 `start /B` 会共享同一控制台，之后任何新命令关闭该终端时**会把编译一起杀掉** —— 本轮因此
> 出现一次 `User interrupt`（日志停在 23:04 且无 `AIO_BUILD_EXIT`），改用独立进程后一次通过。

### 28.4 待实机验收

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 用 `build\ALL\gpuparticles-addon\`（或整树 `build\ALL\aio\`）覆盖 MO2 里的 mod（本轮 DLL 与 `Shaders\GPUParticles\` 都改了，两处都要覆盖） | — |
| 2 | 第一人称、开「Follow Player」 | 粒子源在角色身上（不回归） |
| 3 | **第三人称**左右转视角 | 源**稳定贴在角色身上**，不再贴相机、无拖尾 |
| 4 | `TFC 1` 把自由相机**飞离**角色 | 源**留在角色身上**、**不跟随相机**（本轮判定性用例） |
| 5 | 一次性日志 `[GPU Particles] Origin:` | `eye=` 与 `cachedCamera=` 在第三人称 / `TFC` 下**应不同**（这就是 §27 失败的直接证据）；`render = world − eye` 的模长 ≈ **相机到取点的距离** ⇒ 第一人称约 1–2 单位，**第三人称 / `TFC` 为几十~几百单位**，绝不是几厘米 |

### 28.5 若本轮仍无效（次候选）

放弃对 `b12` 的依赖：给 `PerFrameData` 追加 `CameraView` / `CameraProj`（CPU 侧取，保证与相机位置
**同帧同源**），`RenderVS.hlsl` / `CullCS.hlsl` 完全不读 `b12`，对齐 `GrassCollision.cpp` 的
自包含 per frame 范式。届时 `b12` 绑定可一并去掉。

---

## 29. 语义修正：FollowPlayer 关闭时 offset 不再折叠，范围扩到 ±4096（2026-10-02）

§27 / §28 换相机来源（`register(b12)` → `frameBufferCached` → `Util::GetEyePosition()`）后，
**三者在第三人称 / `TFC` 下表现完全一致**（源都跟相机、`TFC 1` 都缩放）⇒ 故障**不在**「减哪个相机」，
而在**取点（emission origin）的施加 / 合并逻辑**。结合用户指令，本轮先修正 offset 语义。

### 29.1 问题

| 项 | 内容 |
|---|---|
| 取点 | `ResolveWorldOrigin()` 只在 `settings.FollowPlayer == true` 的分支内应用 `FollowOffsetX/Y/Z` ⇒ **关闭 FollowPlayer 时 offset 被整段丢弃**（折叠回裸 INI `Shape/Position`） |
| UI | 三个 offset 滑块被 `ImGui::Indent()` 缩进且裹在 `if (settings.FollowPlayer)` 内：关闭后看不到、改不了，范围还只有 ±512 |
| 用户指令 | FollowPlayer 关闭时 offset **不要折叠**；范围扩到 **−4096 ~ 4096** |

### 29.2 修复（本轮）

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.cpp` | `ResolveWorldOrigin()`：`const float3 offset(...)` 提到 `if (settings.FollowPlayer)` **之外**；关闭时 `worldOrigin = a_definition.position + offset`，开启时 `worldOrigin = playerPos + offset` ⇒ **两种分支都叠加 offset** |
| `src/Features/GPUParticles.cpp` | `DrawSettings()`：三个 `SliderFloat` 去掉 `if (settings.FollowPlayer) { ImGui::Indent(); … ImGui::Unindent(); }` 包裹，**始终可见、不缩进**；范围 `-512.0f, 512.0f` → **`-4096.0f, 4096.0f`**；补 hover tooltip |
| `src/Features/GPUParticles.h` | `FollowOffsetX/Y/Z` 文档注释改为「**两种 FollowPlayer 分支都生效**」（Z 默认值仍 64） |

**未动**：相机来源（仍 §28 的 `Util::GetEyePosition()`）、`PerFrameData` / `PerFrameCB`、`b12` 绑定、
`EmitCS` / `SimulateCS` / `CullCS` / `RenderPS`、emitter INI、**全部 shader**（本改动纯 CPU 侧）。

### 29.3 门禁实测（2026-10-02 23:4x）

| 步骤 | 命令 | 结果 |
|---|---|---|
| C++ 编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，**零诊断**（`GPUParticles.cpp` / `GPUParticles.h` 参与编译） |
| AIO 构建 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；`build\ALL\Release\CommunityShaders.dll` → `build\ALL\aio\SKSE\Plugins\CommunityShaders.dll` = **21,332,480 B @ 23:49** |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`（新 DLL + INI + 6 shader + `Emitters\default.ini`） |

> 本轮**未改 shader**，故未跑 `tools\cs-check-shaders.bat`。

### 29.4 待实机验收

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 覆盖 MO2 里的 mod（本轮**只改了 DLL**：覆盖 `SKSE\Plugins\CommunityShaders.dll` 即可，用整树 `build\ALL\aio\` 或增量包 `build\ALL\gpuparticles-addon\`） | — |
| 2 | 第一人称、开「Follow Player」 | 源在角色身上 + offset（不回归） |
| 3 | **关闭** Follow Player，把 offset X/Y/Z 拖到 ±4096 | offset **立即生效**（不再折叠回裸 INI 位置），滑块**始终可见** |
| 4 | 第三人称 / `TFC 1` | 观察 offset 是否改变源相对相机的表现；若源仍跟相机 ⇒ §28.5（CPU 侧提供同帧同源 `CameraView` / `CameraProj`、完全不读 `b12`）为下一候选 |

> ⚠️ **§27 / §28 的根因结论撤回**：三次相机来源在第三人称 / `TFC` 下表现完全一致，
> 「相机取值来源错」不成立。§28.5 的「自包含 per frame」仍是**未验证**的下一候选；
> 本轮先落地用户要求的 offset 语义修正。

---

## 30. 定位中：CPU 侧全部排除，根因锁定 `register(b12)` 的 `CameraView` 矩阵（2026-10-05）

> ⚠️ **本轮不改任何修复逻辑**，只加**定位探针**。§28.5 的「自包含 per frame」与 `SetCameraData`
> 两条修复路径都**暂不实施**，先把「到底是哪一份数据错」钉死。

§27 / §28 / §29 反复更换相机来源都无效后，本轮改用**逐段排除**：把渲染链每一段的实际数值
打出来，确认到 CPU 侧全对为止，把故障收敛到剩下那一个变量上。

### 30.1 已排除项（诊断日志 `[GPU Particles] DIAG[...]`）

| 变量 | 来源 | 日志实测（第三人称 / `TFC`） | 结论 |
|---|---|---|---|
| `world` | `ResolveWorldOrigin()` | 恒定 = 玩家位置 `(2020.98, 1993.18, 7040.34)` | ✅ 正确（绝对世界坐标，不随相机动） |
| `eye` | `Util::GetEyePosition()` | 与 `cam` 逐值相等 ⇒ `dEyeCam=0` | ✅ 减的相机 = 主相机 |
| `cached` | `frameBufferCached.GetCameraPosAdjust()` | 与 `eye` / `cam` 相等 | ✅ `b12` 的**位置**分量是主相机 |
| `cam` | `WorldRootCamera()->world.translate` | — | ✅ 引擎当前渲染相机 |
| `player` | `player->GetPosition()` | — | ✅ FollowPlayer 参考点正确 |
| `before` / `after` | `SetCameraData(WorldRootCamera(), 1)` 两侧 | **逐字段相同** | ⚠️ 该调用对**位置**无影响（inert） |

CPU 侧（`ResolveWorldOrigin()` / `BuildEmitterData()` / 减相机 `eye`）全部正确，`render = world − eye`
的数学也正确 ⇒ **故障不在「减哪个相机」**（§29 已确认三次来源表现完全一致）。

### 30.2 剩余唯一嫌疑：`register(b12)` 的 `CameraView` 矩阵

- `RenderVS.hlsl`：`viewPos = WorldToView(particle.position − GPUParticles_CameraPosAdjust)`，
  其中 `WorldToView(x) = mul(CameraView, float4(x,1))`（`FrameBuffer.hlsli`），`CameraView` **走 `b12`**。
- 同一条算式里：**减的相机位置**来自 `shadowState`（已证正确），**旋转矩阵**来自 `b12`。
- 日志的 `cached` 只证明了 `b12` 的 `CameraPosAdjust`（位置）正确，**证明不了 `CameraView` 矩阵**：
  `Draw()` 跑在 deferred 末尾，此前 shadow / water / cubemap 等 pass 同样会 `Map` / `Unmap` 引擎
  per frame buffer；引擎可能**分开更新位置与矩阵** ⇒ 位置已是主相机，矩阵仍是上一个 pass 的相机。
- 位置对 + 矩阵错 ⇒ `R·(world−eye)` 用了不匹配的 `R` 与 `eye` ⇒ 粒子投影随相机漂移（λ 定比分点）。

### 30.3 探针 v1（`DIAGM`）与它的判据错误

第一版在 `GPUParticles::Draw()` 的 `diagLog` 内、`SetCameraData` 前后各加一条矩阵对比：

| 打印项 | 取值 |
|---|---|
| `camW2C` | `WorldRootCamera()->GetRuntimeData().worldToCam` 左上 **3×3**（主相机 `worldToCam`） |
| `b12View` | `frameBufferCached.GetCameraView()` 左上 **3×3**（`register(b12)` 快照） |
| `b12ProjDiag` | `frameBufferCached.GetCameraProj()` 对角 4 值 |

**实测（第三人称）**：`camW2C` 3×3 **≠** `b12View` 3×3，且 `before == after`。

**但这组「≠」是判据设计错误，不是故障**（复盘更正）：

- `NiCamera::worldToCam` **不是纯旋转**——它**含投影缩放**：3 行长度 = `{1.1918, 2.1187, 1.0}`，
  恰好是投影对角。
- `FrameBuffer::CameraView`（`b12`）是**纯旋转**，3 行长度恒 = `1.0`。
- 逐行相除：`camW2C行i ÷ b12View行i = projDiag[i]`；**归一化后两块逐元素相等（误差 < 1e-4）**。
- ⇒ 日志里的「≠」只是量纲差异：`cached` 的 `CameraView` 旋转 **== 主相机旋转**，矩阵**没有 stale**。
- `before == after` 只说明 **`frameBufferCached`（CPU 侧快照）** 没变，而它只在 Map/Unmap hook 里刷新
  （`Globals.cpp: CacheFramebuffer`）；`SetCameraData` 若不经过 Map/Unmap，快照当然不变
  ⇒ **不能据此判定「`SetCameraData` 对 GPU 侧 `b12` inert」**。

### 30.4 探针 v2（本轮改造，`GPUParticles.cpp`）

针对 v1 的两个缺陷（量纲错配 + 读的是 CPU 快照），探针改造为：

1. **`DIAGM` 归一化**：`camW2Crot` / `cacheB12rot` 两块的每行**先除以自身行长度**再打印，二者
   **同量纲**、可直接逐元素比对。
2. **新增 `DIAGB`：直接观测 shader 实际消费的 GPU 侧 `b12`**（不再读 CPU 快照）：
   - `VSGetConstantBuffers(12,1,&p)` / `CSGetConstantBuffers(12,1,&p)`：打印槽 12 当前绑定，并标注它
     是否 `== *globals::game::perFrame`（`vsIsEngine` / `csIsEngine`）。
   - 把 `*globals::game::perFrame` `CopyResource` 进一个 `STAGING` 镜像再 `Map(D3D11_MAP_READ)` 回读
     （引擎 per-frame buffer 是 dynamic，直接 `MAP_READ` 会被拒），打印 `gpuB12rot`（归一化）与 `gpuPosAdjust`。

> 关键认识：`frameBufferCached` 只是 **Map/Unmap hook 捕获的 CPU 侧副本**，**不能代表 VS 在那个时刻
> 真正读到的 GPU 侧 buffer**；`DIAGB` 才是对 GPU 侧的**直接观测**。

判读（**同量纲、同对象**）：

| 观测 | 含义 | 下一步 |
|---|---|---|
| `gpuB12rot` == `camW2Crot`，且 `before == after` | GPU 侧 `b12` 就是主相机 ⇒ **矩阵无故障** | 嫌疑转回 `RenderVS` 顶点数据 / 粒子生命周期 / b1(`eye`) 与 b12 混用 |
| `gpuB12rot` ≠ `camW2Crot`，且 `after` 变对 | `SetCameraData` 能修但没生效 / 被覆盖 | Fix A |
| `gpuB12rot` ≠ `camW2Crot`，且 `before == after` | GPU 侧 `b12` **确为 stale** | Fix B（§30.5，自包含 per frame） |
| `vsIsEngine == 0` | VS 阶段槽 12 根本不是 `perFrame` | 先修**绑定**，再谈矩阵 |

### 30.5 修复（**不在本轮实施**，预留）

- **Fix A**：确认 `SetCameraData` 的 flag 语义（能否刷新 `CameraView` 矩阵）。已读到的线索：
  CommunityShaders 的 `State_SetCameraData` hook（`LegacyGraphicsCompatibility.cpp:120-145`）**仅在**
  `a_flags & usePreservedCameraProjectionScale`（bit 9）时替换 `projectionPosScale`，否则**直接透传**
  ⇒ `SetCameraData(WorldRootCamera(), 1)`（flag=1）走的**就是原始引擎函数**，插件**未干预**；flag=1 的
  确切语义仍需逆向（CommonLibSSE 无注释）。
- **Fix B（§28.5）**：`PerFrameData` 追加 `CameraView` / `CameraProj`，CPU 侧取（保证与相机位置
  **同帧同源**），`RenderVS.hlsl` / `CullCS.hlsl` 完全不读 `b12`，对齐 `GrassCollision.cpp` 自包含范式。

### 30.6 实测结论与下一嫌疑（`CameraView` 平移分量，2026-10-05）

DIAGB 实测（第三人称）：

| 项 | 值 | 含义 |
|---|---|---|
| `vsIsEngine` | `true` | VS 槽 12 绑定 == `*globals::game::perFrame` |
| `gpuB12rot` | `== camW2Crot` | GPU 侧 `b12` 旋转 == 主相机 |
| `csIsEngine` | `false` | CS 槽 12 ≠ perFrame（EmitCS/SimulateCS 不读 b12，CullCS 已注释，无影响） |
| `gpuRead` | `true` | staging 回读成功 |
| `before` / `after` | `gpuB12rot` 相同 | `SetCameraData` 对 b12 无影响（b12 本来就对） |

**结论**：GPU 侧 `b12` 就是主相机，旋转正确、无 stale ⇒ **§30.2「b12 矩阵 stale」整条假设排除**。

**下一嫌疑：`CameraView` 的第 4 行（平移分量）从未验证**。

`RenderVS.hlsl:91`：

```hlsl
float3 viewPosition = FrameBuffer::WorldToView(particle.position - GPUParticles_CameraPosAdjust.xyz);
// WorldToView(x) = mul(CameraView, float4(x, 1))   即 CameraView · x
```

若 `CameraView` 是**完整 world→view 矩阵**（第 4 行含平移 `-R·eye`），则 `mul(CameraView, x)` 已经完成
「减相机」，外面再手动减 `GPUParticles_CameraPosAdjust` 就是**双重减相机**：

```
CameraView · (P − eye) = R·P − 2·R·eye = R·(P − 2·eye)
```

投影后粒子朝屏幕中心收缩 λ 倍（`w` 翻倍、`NDC.xy = xy/w` 减半）——**正是 λ 定比分点症状**。
§30.3 里「CameraView 是纯旋转」只凭「3 行长度=1.0」，**从未验证第 4 行**。

本轮给 DIAGB 补打 `viewT=({:.4f},{:.4f},{:.4f},{:.4f})`（`CameraView` 第 4 行 x,y,z,w）。判读：

| `viewT` | 含义 | 下一步 |
|---|---|---|
| `≈ (0,0,0,1)` | `CameraView` 纯旋转、平移为 0 | 平移不是问题，另查粒子生命周期 / b1-b12 帧错位 |
| `≈ (−R·eye)` 非零 | `CameraView` 含平移 ⇒ RenderVS **双重减相机** | 修 `WorldToView`：直接传绝对世界坐标（去掉手动减 `GPUParticles_CameraPosAdjust`） |

### 30.7 实测收口：`viewT=(0,0,0,1)` ⇒ 相机输入全部验证正确，λ 根因不在相机数据（2026-10-05）

DIAGB 本轮补打的 `viewT`（`CameraView` 第 4 行 x,y,z,w，`gpuViewFlat[12..15]`）实机返回（第三人称 / `TFC`，
`before` / `after` 与多帧一致）：

| 项 | 值 | 含义 |
|---|---|---|
| `viewT` | `(0.0000, 0.0000, 0.0000, 1.0000)` | `CameraView` **平移分量 = 0，纯旋转** |

⇒ §30.6 提出的「`WorldToView(P − eye)` 双重减相机」（`CameraView · (P − eye) = R·(P − 2·eye)`）**排除**。

**至此渲染链里所有相机相关输入全部验证正确：**

| 输入 | 来源 | 实测 | 结论 |
|---|---|---|---|
| b12 `CameraView` 旋转 | GPU `perFrame` staging 回读 | `gpuB12rot == camW2Crot` | ✅ 主相机 |
| b12 `CameraView` 平移 | 同上（`viewT`） | `(0,0,0,1)` | ✅ 纯旋转 |
| b12 `CameraPosAdjust` | 同上 | `gpuPosAdjust == eye == cam` | ✅ |
| b1 `GPUParticles_CameraPosAdjust` | `Util::GetEyePosition()` | `eye == cam`（差 0） | ✅ 同源 |
| VS 槽 12 绑定 | `VSGetConstantBuffers(12)` | `vsIsEngine=true`，指针 == `*globals::game::perFrame` | ✅ |
| `SetCameraData` 影响 | `before` / `after` | 无变化 | ✅（b12 本就对） |

⇒ **λ 现象不可能来自「相机数据错」**：位置 / 旋转 / 平移 / 绑定 / 帧时序全部逐值验证正确。
§27/§28/§29 反复更换相机来源「三者表现完全一致」的现象由此得到解释——**相机这条链本来就没有故障**。

**日志里一直被忽略的一条线索：**

```
world =(2020.9844, 1993.1763, 7040.3433)
player=(2020.9844, 1993.1763, 6976.3433)   ← world − player = (0, 0, 64)
```

`world`（emitter 世界位置）= `player` + `(0,0,64)`，正是 `FollowOffsetZ` 默认值 **64**；相机在玩家上方后方约
240–630（`dCamPlayer`）⇒ emitter 天然落在「玩家 → 相机」连线上距玩家 64 处（λ≈0.27）。
**先确认「λ 悬停」是就这个 offset 造成的静态效果，还是仍随相机动态移动**，再决定下一步方向。

**剩余唯一未验证的渲染输入：GPU 侧粒子 buffer 的 `particle.position`。**
DIAG 打印的 `world` 只是 `ResolveWorldOrigin()` 的 **CPU 侧**返回值；从未回读 GPU 侧 buffer 里粒子实际
写入 / 读出的 `position`。若现象确为动态，下一探针应 `CopyResource` particle buffer 到 staging、`Map(READ)`
回读前 N 个 slot 的 `position`，与 CPU 侧 `world` 比对。

判读分支（待实机确认现象后再选）：

| 现象 | 含义 | 下一步 |
|---|---|---|
| emitter 固定悬停玩家上方 ~64、不随相机动 | 即 `FollowOffsetZ=64` 的静态效果 | 调默认 offset / UI 语义，**非相机 bug** |
| 随相机移动 / `TFC` 拉成角色→相机轨迹（动态） | 相机数据已排除 ⇒ 收敛到粒子 buffer 内容 / 生命周期 | 回读 GPU `particle.position`；查 `EmitCS`/`SimulateCS` 与 b1-b12 帧错位 |

> ⚠️ DIAG / DIAGM / DIAGB 探针（每 30 帧一次 `CopyResource` + `Map` 的同步回读 = GPU stall）**代码仍留在
> `GPUParticles.cpp`，属诊断专用**；根因确认后必须整体移除（见 §30.4）。

---

## 31. The Real Root Cause & Fix (Phase 5)

> （注：原文此节用的是 `###` 三级标题，此处提升为 `##` 以纳入本节层级；标题文字逐字保留。）

**Background:** DeepSeek correctly identified that during third-person or TFC (Free Camera) modes, the camera orbits the player, meaning the camera's position (eye) and rotation are constantly changing.

**Root Cause (Stale Projection Matrix):**
We originally used the engine's per-frame buffer \b12 to supply the CameraView and CameraProj matrices for rendering particles in RenderVS.hlsl. While we verified via diagnostic probes (DIAGB) that the CameraView rotation was correct, we never validated CameraProj.
Because the GPUParticles pass is executed at the very end of the deferred rendering pipeline, the engine's \b12 buffer can often contain a **stale projection matrix** (e.g., left over from a shadow map, water pass, or UI rendering pass).
This stale CameraProj matrix has a different Field of View (FOV) and perspective scale than the actual main camera view.

**The "Fixed Proportion" Illusion:**
When the particles are rendered using a stale projection matrix with incorrect scaling, their projected position on the screen drifts at a different rate compared to the properly-rendered background geometry when the camera orbits or translates.
This perspective mismatch creates an optical illusion: the particles appear to follow the camera and lock into a fixed proportional distance between the player and the camera, because their relative screen-space movement is consistently scaled differently than the world.

**The Fix (proposed — NOT implemented; see corrected Status below):**
To completely eliminate any possibility of matrix frame mismatches or stale data:
1.  **Unified Matrix Injection:** We added \float cameraViewProj[4][4] to our custom PerFrameData struct in C++.
2.  **Direct Synchronization:** In GPUParticles::Draw(), we calculate the true, synchronized CameraViewProj matrix using the known-good globals::game::frameBufferCached data and memcpy it directly into our PerFrameCB block (\b1).
3.  **Shader Rewrite:** We updated EmitCS.hlsl, SimulateCS.hlsl, CullCS.hlsl, and RenderVS.hlsl to use this new layout. Specifically, RenderVS.hlsl now multiplies directly by our custom GPUParticles_CameraViewProj matrix, completely bypassing FrameBuffer::WorldToView, CameraProj, and the unreliable engine \b12 buffer.
4.  **Removed Diagnostics:** All DIAG, DIAGM, DIAGB, and row-normalization diagnostic hacks have been removed to restore performance and code cleanliness.

**Status (corrected 2026-10-06):** The section above was a **proposal only, never implemented**. Reconciled against the actual tree: `PerFrameData` (`GPUParticles.h`) still has no `cameraViewProj` field, `RenderVS.hlsl:91/95` still uses `FrameBuffer::WorldToView` + `mul(FrameBuffer::CameraProj, ...)` (b12), and the DIAG / DIAGM / DIAGB probes are still present. Nothing described under "The Fix" was landed; only this analysis was written.

Two further problems with the proposal as written:
1. Step 2 sources `CameraViewProj` from `globals::game::frameBufferCached`, which §28 already showed is a Map/Unmap snapshot that can hold whichever pass uploaded last — the exact source §30 retired. A real fix must build the projection from the active camera (`WorldRootCamera()->worldToCam`, whose rotation §30.3 proved == `CameraView` and whose row lengths are the projection diagonal) or `Util::GetEyePosition()`, not from the cache.
2. CameraView (rotation + translation) and CameraPosAdjust are both already verified correct on the GPU side (§30.4 / §30.7). CameraView and CameraProj live in the *same* buffer, so "CameraProj is stale while CameraView is fresh" needs a mechanism the section never argues.

### 31.1 CameraProj readback probe added (2026-10-06)

Before trusting §31's hypothesis, the one genuinely unverified register(b12) block — `CameraProj` — is now read back. `GPUParticles.cpp` `DIAGB` already copies the engine per-frame buffer into a staging mirror, so it now also prints:

| field | source |
|---|---|
| `gpuProjDiag` | GPU side `CameraProj` diagonal: `gpuFrame.CameraProj` `[0][0]`,`[1][1]`,`[2][2]`,`[3][3]` |
| `cacheProjDiag` | CPU snapshot `frameBufferCached.GetCameraProj()` diagonal |
| `camProjScale` | main camera `worldToCam` row lengths (= the projection diagonal, §30.3) |

**Reading:** a perspective projection has `[0][0] == f / aspect` and `[1][1] == f`. If `gpuProjDiag` tracks `camProjScale` (e.g. `[1][1] ≈ 2.1187`, `[0][0] ≈ 1.1918`), the b12 `CameraProj` is the main camera's and §31's stale-projection theory is dead; if it tracks a shadow / water / UI camera instead, the projection really is stale and the draw needs its own copy.

**Note:** diagnostic-only (per-30-frame `CopyResource` + `Map` = GPU stall); remove together with DIAG / DIAGM once the source is settled (§30.4).

### 31.2 Particle buffer readback probe added (2026-10-06)

With `CameraProj` confirmed correct (§31.1), the camera chain (view / proj / posAdjust / binding / frame timing) is fully verified on the GPU side. The only unverified rendering input left is the particle buffer field `particle.position`, which §30.7 flagged but never read back. `GPUParticles.cpp` now adds a `DIAGP` probe after `SimulateCS` that copies the structured particle buffer into a staging mirror and prints the first live slots:

| field | meaning |
|---|---|
| `pos` | GPU side `ParticleData.position` (the absolute world space it is supposed to hold) |
| `dEye` | distance from `pos` to the camera (`Util::GetEyePosition()`) |
| `vel` / `life` / `maxLife` | raw slot state, to tell live slots from dead ones |

**Reading:** `world` in `DIAG[after]` is the CPU published origin (`player + FollowOffset`), a few hundred units off the camera. If `DIAGP` `dEye` tracks that (hundreds of units), the buffer holds the right world position and the fault is not in the simulation; if `dEye` collapses toward zero, the buffer is camera-relative and the emission or simulation is the culprit.

**Note:** diagnostic-only (per-30-frame `CopyResource` + `Map` = GPU stall); remove together with DIAG / DIAGM / DIAGB once the source is settled (§30.4).

### 31.3 Screen-space readback probe added + render-target question closed (2026-10-06)

Two results this pass: one hypothesis eliminated by reading code, one new probe added.

**Eliminated — the particle draw does not target the wrong buffer.** `Deferred::StartDeferred` backs up the engine's bound slots via `forwardRenderTargets[i] = shadowState->renderTargets[i]` (i = 0..3) *before* it repoints slots 2..7, so slot 0 keeps the engine value `kMAIN`. `Deferred::DeferredPasses` composites the scene to `renderTargets[forwardRenderTargets[0]]` == `renderTargets[kMAIN]`, and `GPUParticles::Draw()` renders to `renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN]` — the same texture. No viewport / camera mismatch there, so this lead is closed.

**Added — `DIAGR`, a screen-space readback probe.** The composite writes `kMAIN` before `gpuParticles.Draw()` runs at the tail of `DeferredPasses`, and the particle draw is additive, so reading `kMAIN` once just before the draw and once just after, then subtracting, leaves the particle contribution alone. `GPUParticles.cpp` does exactly that on every 30th frame:

| step | detail |
|---|---|
| capture A | `CopyResource` `kMAIN` -> staging, before `OMSetRenderTargets` / `DrawInstanced` |
| capture B | same again after the draw, RTV unbound first |
| diff | per cell of a 24x14 grid, `max(captureB) - max(captureA)` |
| output | `DIAGR peak=(u,v) cell=(gx,gy) mag=... fmt=... msaa=...` plus a 14-row ASCII luminance map |

MSAA targets are `ResolveSubresource`d into a single-sampled mirror first (a multisampled texture cannot be `Map`ped). Brightness is a monotonic proxy — the sum of the raw packed channels, valid for every packed float format (`R11G11B10_FLOAT`, `R16G16B16A16_FLOAT`) without decoding.

**Reading:** capture a grid at one camera heading, orbit, capture again. If the peak cell / ASCII blob **walks across the grid**, the cluster is world anchored on screen and the fault is elsewhere. If it **keeps the same cell while the background moves**, the particles really are glued to the frustum and the fault is in the draw's camera inputs. This is the on-screen counterpart to `DIAGP` (§31.2), which only proves the buffer holds world-space numbers.

**Note:** diagnostic-only, same GPU-stall caveat as `DIAG` / `DIAGM` / `DIAGB` / `DIAGP`; remove all five together once the source is settled. The same capture can also be taken in RenderDoc (select the 4-vertex x N-instance draw in the deferred tail, then compare the render target's additive blob across two camera headings) — that path needs no code changes.

### 31.4 Offset slider range widened (2026-10-06)

`DrawSettings` clamped the FollowOffset X/Y/Z sliders to `-4096 .. 4096` (`GPUParticles.cpp:471-473`), a leftover from §29 with no technical basis — the world origin can sit further than 4096 units from the player (the §28/§30 probes already logged a `world` about 7000 units out). The sliders are now `-500000 .. 500000`, so any plausible world coordinate is reachable. It is still a hard range, because an ImGui `SliderFloat` needs one; Ctrl+click the slider to type an exact value.

### 31.5 收口：五个探针全部注释移除（2026-10-06）

§30 / §31 的五个探针（`DIAG` / `DIAGM` / `DIAGB` / `DIAGP` / `DIAGR`）已一次性注释停用，随之停掉每 30 帧一次的 staging 回读（`CopyResource` + `Map`）GPU stall。改动全部落在 `src/Features/GPUParticles.cpp`：

| 区域 | 行（改后） | 内容 |
|---|---|---|
| `NormalizeRows3x3` | 29–51 | 仅被 DIAGM / DIAGB 使用的行归一化辅助函数 |
| DIAG / DIAGM / DIAGB | 939–1089 | `diagFrame` + `diagLog` lambda + `diagLog("before")` |
| `diagLog("after")` | 1100 | 单行，改为 `//` 行注释 |
| DIAGP | 1190–1234 | 粒子缓冲回读 |
| DIAGR（draw 前 / 后） | 1328–1412 / 1485–1529 | 屏幕网格采样 + 差分 + ASCII 亮度图 |

做法：每块用 `#if 0 // TEMP DISABLED ... #endif` 包裹（比逐行 `//` 干净、可逆，且避免"未用函数"告警）。`frameIndex` 计数器保留（`perFrame.frameIndex = frameIndex++` 仍在使用）。编译结果：仅 `GPUParticles.cpp` 重编，`CommunityShaders` 目标 **0 error / 0 warning**，产物 `build\ALL\Release\CommunityShaders.dll`（21:37:30，体积比带探针版小约 20 KB），已随 AIO 拷贝步骤部署到 `build\ALL\aio\SKSE\Plugins\`。

> 注：§31 正文「The Fix」第 4 条「Removed Diagnostics」此前写成已完成但实际未做；直到本节才真正注释掉。§31 本体仍作为**未实施的提案**保留，勿当作已落地。

### 31.6 定案：真正的根因是「绘制未绑深度缓冲」——记为待实现 feature，本轮不修（2026-10-06）

DIAGR 证明粒子投影是**世界锚定**的：手算的屏幕位置与 DIAGR 峰值吻合到 3 位小数，团块随 `dEyePlayer` 缩放 —— 所以此前「贴在视锥里」的观感其实是 FollowPlayer=ON 的正常表现（发射点在玩家头顶上方约 40 单位，第三人称相机盯着玩家，团块自然贴近屏幕中心），**不是渲染 bug**。

真正让粒子「浮在最上层、不参与场景」的原因只有一个：`GPUParticles::Draw()` **没有绑定深度缓冲** ——

```cpp
context->OMSetRenderTargets(1, renderTargets, nullptr);   // 第三个参数（DSV）为 nullptr
context->OMSetDepthStencilState(nullptr, 0);
```

深度测试因此关闭，粒子永远画在背景之上（用户 RenderDoc 轨迹 API 调用 6660 / 6663 佐证）。

**这一条的准确状态需要澄清（初版误判，见 §31.7）**：tech-design §5.2.1 的「方向 A 三大件」（任务 1 贴图采样、任务 2 软粒子、任务 3 颜色/尺寸曲线）其实**已在 [§16（2026-09-29）](../design/appearance-features.md) 全部落地**——`RenderPS.hlsl` 有 `particleTexture.Sample` 与 `SharedData::GetScreenDepth` 软粒子 fade，`RenderVS.hlsl` 有 `GPUParticles_SampleCurve4` 曲线采样，`GPUParticles.cpp` 解析 `Texture` / `Size0..3` / `Color0..3` / `Softness` / `SoftenNearFade`；§5.2.1 表格里的「❌ 无 / 任务 1/2/3」是**旧状态**。因此「浮在顶层」不是「软粒子未实现」，而是：光栅化深度测试关闭（无 DSV）⇒ 无硬遮挡，加上软粒子 fade 依赖的 t17 场景深度在 deferred 末尾 draw 时**是否仍可用**尚未验证——若 t17 被顶掉/读到 0，`GetScreenDepth` 返回远平面 ⇒ fade 恒 1 ⇒ 不淡出，恰是「浮在顶层」的表现（[CS-feature-map.md §3.4](../reference/CS-feature-map.md) 已点明 CloudShadows 会临时改写 t17）。

**决定（用户，2026-10-06）**：本轮**不实现**深度遮挡修复，把它当作 roadmap 上的待办。修正后的「未实现 feature」清单见 **§31.7**；方向 A 三大件不在其列（已实现）。

### 31.7 审计修正：方向 A 三大件已实现，「未实现」清单重列（2026-10-06 晚）

§31.6 初版把「方向 A 三大件」误判为未实现（被 tech-design §5.2.1 表格的旧状态误导）。对照源码与 schema 修正如下。

**已实现（[§16](../design/appearance-features.md)，2026-09-29）**：

| 项 | 证据 |
|---|---|
| 任务 1 贴图采样 | `RenderPS.hlsl:12,37-48` `particleTexture.Sample`；`GPUParticles.cpp` `LoadEmitterTexture()` + `texturePath` 解析；`default.ini` `Texture`（空则回退程序化圆形） |
| 任务 2 软粒子 | `RenderPS.hlsl:54-63` `softness` / `softenNearFade`（读 `SharedData::GetScreenDepth`）；`RenderVS.hlsl:44-45,103-104` 传 `screenUV`/`viewDepth`；`GPUParticles.cpp:231-232,403-404`；`default.ini` `Softness=24` |
| 任务 3 颜色/尺寸曲线 | `RenderVS.hlsl:64-65` `GPUParticles_SampleCurve4`；`GPUParticles.cpp:218-249` 解析 `Size0..3`/`Color0..3`（兼容旧 `SizeStart/End`）；`default.ini` 四点曲线 |

**真正未实现（下一步候选）**：

| 项 | 位置 | 说明 |
|---|---|---|
| GPU Radix Sort（排序） | §5.4 维度 B | `Alpha` / `Premultiplied` 的前置；additive 无需 |
| `Alpha` / `Premultiplied` 混合 | §5.4 | 需 back-to-front 排序，粒子才能「遮挡背景」 |
| deadList 槽位回收 | §5.3 | MVP 用「死亡即重发」替代 |
| 渲染形态扩展（cross-billboard / ribbon / mesh） | §5.4 维度 A | 仅 `Billboard` |
| 发射器形状（Box / Cone） | `default.ini` Shape | 仅 `Sphere`（Point=半径 0 球） |
| 雾采样混合 | §5.7 | `RenderPS.hlsl` 未接 CS 的 `ExponentialHeightFog`（`Particle.hlsl` 已提供）—— **已被 §31.8 落地** |
| 体积光 / 光柱（多 billboard） | §5.6 | 单 billboard 不够 |
| Papyrus API | §5.5 | 不对外，仅 INI |
| 视锥剔除 | §5.8 | **已实现**（`CullCS.hlsl` + `GPUPARTICLES_VISIBLE_LIST`），但 C++ 侧 `cullParticles` 已注释禁用（注释理由：引擎已剪屏幕外粒子） |

**「浮在顶层」的定性收窄**：不是「缺功能」，而是「软粒子 fade 依赖的 t17 深度在粒子 draw 阶段是否可用」待实机确认（见 §31.6 修订）。确认 t17 可用却仍浮顶 → 查 `Softness` 量纲；t17 被顶掉 → 修法见 [CS-feature-map.md §3.4](../reference/CS-feature-map.md) / [PLAN §16.3 第 7 条回退方案](../design/appearance-features.md)。

### 31.8 雾采样 feature 落地（§5.7，2026-10-06 晚）

粒子现在受 CS 指数高度雾（`ExponentialHeightFog`）影响：远处粒子按雾透射率衰减，融入场景氛围，不再像贴上去的。

| 文件 | 改动 |
|---|---|
| `RenderVS.hlsl` | VSOutput 增 `positionWS`(TEXCOORD3) / `cameraWS`(TEXCOORD4)，传粒子与相机世界坐标 |
| `RenderPS.hlsl` | include `ExponentialHeightFog/ExponentialHeightFog.hlsli`；补 `SampColorSampler : register(s0)` 声明；`main` 末尾 `if (enabled) color.rgb *= GetExponentialHeightFogNoVolumetric(...).w` |
| `GPUParticles.cpp` | `Draw()` 给 PS 也绑 `b12`（FrameBuffer），供雾内部 `CameraViewProj` 用 |

要点：
1. 用 `GetExponentialHeightFogNoVolumetric`（非体积雾），避免采样未绑定的体积雾纹理 t19。
2. additive 粒子只乘透射率 fog.w，不加雾色（加色会让粒子变亮，语义不对）。
3. 雾关闭（enabled=0）跳过，避免雾关闭时内部返回 0 把粒子乘黑。
4. `SampColorSampler` 是 `ExponentialHeightFog.hlsli` 的 `SampleVolumetricFog` 引用但未声明的符号，RenderPS 需自行声明；**且必须声明在 `#include ExponentialHeightFog.hlsli` 之前**（HLSL 全局资源先声明后使用，否则实机 `error X3004`，见 §31.9 #3）。

验证：实机看远处火柱是否随雾淡出；日志应无 Failed to compile shader。雾用 CS 全局 ExponentialHeightFog 设置，非 emitter 级 ini。

### 31.9 测试发现的 bug 落档（2026-10-06 晚）

汇总实机 / RenderDoc 测试中发现的 bug（含未修与已修），供后续排期。

| # | bug | 位置 | 现象 / 证据 | 状态 |
|---|---|---|---|---|
| 1 | 软粒子 UV 错位（深度采错像素） | `RenderVS.hlsl:103` `screenUV = FrameBuffer::ViewToUV(viewPosition)` | 改 `Softness` 基本无效果；`Softness=1000` 时粒子团中央出现「玩家影子」，而团块离玩家很远 | **已修**（2026-10-08，[§35](../issues/soft-particles-depth.md)）：PS 改用 `positionCS.xy` 直接 `Load` 深度纹理；旧的 `ViewToUV` 链降级为**临时探针**（面板 `Soft Particle UV`），实机对照一次后删除 |
| 2 | 粒子绘制未绑深度缓冲（浮在场景之上） | `GPUParticles::Draw()`：`OMSetRenderTargets(1, rts, nullptr)`（DSV=nullptr）+ `OMSetDepthStencilState(nullptr, 0)` | 粒子永远画在背景之上，无场景遮挡 | **已修**（2026-10-08，[§35](../issues/soft-particles-depth.md)）：绑 `depthStencils[kMAIN].views[0]` + `LESS_EQUAL` / 写掩码 ZERO 的深度状态，逐发射器可覆盖（`[Emitter] DepthTest`） |
| 3 | 雾采样 shader 编译错误 `SampColorSampler` | `RenderPS.hlsl`（声明位置） | 实机日志 `error X3004: undeclared identifier SampColorSampler`（`ExponentialHeightFog.hlsli:79`） | **已修**（2026-10-06 晚）：声明前移到 `#include ExponentialHeightFog.hlsli` 之前；fxc `ps_5_0` 验证 EXIT=0 |

**非 bug（澄清，勿再排查）**：

- 日志 `particleTexture No Resource`：正常。`default.ini` 的 `Texture` 为空即走程序化圆形回退，无需贴图资源。
- t17 = `TerrainBlending::BlendedDepth16`（R16_UNORM, 2560x1440）：**by design**（TB 开启时 `D3D.cpp:18-22` 优先返回 TB 深度），内容为 `min(MainDepth, TerrainDepth)`（含墙体）。

**上游 warning（可忽略）**：`ExponentialHeightFog.hlsli:46` `warning X4000: use of potentially uninitialized variable (projectedDepth)` —— CS 上游自身告警，不阻断编译。

---

## 39. 定位：「粒子云相对地形漂移」收敛到**粒子那次 draw 的视图变换**（2026-10-11）

> 接 §30–§31 未闭合的那条。§31.6 曾把结论写成「绘制未绑深度缓冲」（已由 §35 修掉），但用户此刻复测的现象
> 与它无关：**只旋转相机（TFC 原地转视角、玩家不动）就能看到粒子云相对地形移动**，且云团的扩散半径
> 远小于偏移量 ⇒ 现象是**整团的刚体位移**，不是遮挡、不是软粒子、不是扩散。

### 39.1 症状的三条硬指纹

| # | 指纹 | 数值 / 依据 |
|---|---|---|
| 1 | 云「看起来的方向」与玩家真实方向的夹角 | **15.5° ± 1.2°**（六组不同相机姿态，距离 319–620，高度跨 406 单位） |
| 2 | 该偏移在相机坐标系里的方向 | **恒为屏幕左下**（六组全一致） |
| 3 | 触发条件 | **只旋转相机即可**（TFC 原地转视角）；平移相机同样有。云团扩散 ≪ 偏移量 ⇒ 刚体位移 |

第 1、2 条合起来意味着：**偏移是一个严格与相机绑定的角度量**。世界空间里的任何固定补偿（`FollowOffset`、
`Position` 一类）都只能凑对某一个相机姿态——这正是用户「相机转 90° 后 `offset` 必须从 `(0,-155,110)`
改成 `(110,0,100)`」的原因。

### 39.2 用同一帧的真实数值把着色器算式算成屏幕像素

样本：`DIAG frame=1980` 那一帧（log 与 RenderDoc 同帧）。

| 项 | 值 |
|---|---|
| `eye`（b1 = b12 `CameraPosAdjust` = `cached` = `WorldRootCamera` 平移） | `(2023.75208, 2001.69519, 7295.61914)`，四者逐值相等（`b1MatchesB12=true`） |
| `particle.position`（RenderDoc 粒子 draw 的 VS slot 0） | `(2020.97998, 1993.18005, 6976.33984)` |
| `world` / `player`（log） | `(2020.98, 1993.18, 6976.34)` / `(2020.98, 1993.18, 6976.35)` |
| 相机 → 玩家方向 | `(0.0087, 0.0267, -0.9996)` ⇒ 俯仰 **−88.39°**（几乎垂直向下） |

按 `RenderVS.hlsl:150` / `:168` / `:189` 三步代入：

| 步骤 | 结果 |
|---|---|
| `world − eye` | `(−2.7721, −8.5151, −319.2793)` |
| `· CameraView` | `(−8.4938, +2.8369, 319.2793)` |
| `· CameraProj` | `(−10.1703, 6.1956, 304.2914, w = 319.2793)` |
| NDC | `(−0.031854, +0.019405)` |
| **屏幕像素（2560×1440）** | **`(1239.2, 706.0)`**（中心 = `(1280, 720)`） |

**读法**：按这份矩阵 + 这份粒子位置，云应当落在屏幕中心偏左约 42 像素处；而实测需要再补 86 个世界单位
（≈15.1°）才能落到玩家脚下。**矩阵、相机位置、粒子世界坐标三者逐位正确，输出却偏 15°** —— 这就是要定位的那个矛盾。

### 39.3 同一帧里已被逐位证实正确的输入

| 输入 | 值 | 判定 |
|---|---|---|
| 粒子 draw VS slot 12 `CameraView` | 纯旋转，平移行 `(0,0,0,1)` | ✅ |
| 粒子 draw VS slot 12 `CameraProj` | 对角线 `1.19175 / 2.11867`，偏心项 0.7 px | ✅ |
| `mul(CameraProj, CameraView)` | 与同帧 `CameraViewProj` **逐元素相等**（HLSL `row_major` 规则核过） | ✅ |
| 粒子 draw VS slot 0 | `particles GPUParticles::Particles StructuredBuffer[4096]` | ✅ 绑定存在（见 §39.4） |
| VS slot 1 `GPUParticles_CameraPosAdjust` | `(2023.75, 2001.70, 7295.62)`，与 b12 的 `CameraPosAdjust` 相等 | ✅ |
| `world` / `player` / `render` / `playerRender` | `render == playerRender`（差 0.01） | ⚠️ 见 §39.6 |
| `injectNdc`（世界原点注入） | `(-0.324, 0.592)` | ✅ 与手算 `CameraView·(−eye) → CameraProj` 逐项相符 |

### 39.4 结构性证据：两次 draw 的 VS `b12` 内容**不是同一种东西**

| draw | VS slot 12 内容 | VS resource |
|---|---|---|
| **地形（深度）** | 仅 `ScreenProj`（`float3x3`）+ `ViewProj`（`float4x4`）—— 屏幕矩阵 + 预乘 ViewProj 的紧凑布局 | **空** |
| **粒子** | 整个 `globals::FrameBuffer`（10 个 `float4x4`，偏移 0/64/…/576，含 `CameraView` / `CameraProj`） | `t0 = particles`（`GPUParticles::Particles`） |

同一条链上被逐位验证正确的 b12 值，与「两次 draw 的 b12 内容不同」这件事并不冲突——它们的差别是
**缓冲/布局的来源不同**，而不是数值不同。这个观察把嫌疑锁定在**绑定层面**，见 §39.5。

### 39.5 结论（本轮定位）

> **粒子这次 draw 实际用到的「视图变换」，与地形那次 draw 实际用到的，不是同一个变换；两者相差一个约
> 15.5° 的旋转（轴随相机姿态变化，因此必为相机相关空间中的旋转）。**
>
> 因为 `particle.position`、`CameraPosAdjust`、`CameraView`、`CameraProj`、`ViewProj = mul(CameraProj, CameraView)`
> 全部逐位正确，这个 15.5° 不可能来自这些数值本身，只能来自**粒子 pass 在 `b12` 上读到的旋转矩阵与地形
> pass 在 `b12` 上读到的那一份不是同一份**（`GPUParticles.cpp:2613` 把 `*globals::game::perFrame` 绑到
> `b12`，而该缓冲会被 water / cubemap / shadow 等 pass 反复 `Map`/`Unmap`）。

### 39.6 已否掉的假设（不要重复投入）

| 假设 | 否掉的依据 |
|---|---|
| 恒定**世界**位移 | 拟合残差 rms 8.7°（偏角本身才 15.5°）；e4 里相机水平移动 12.5 单位就让补偿方向翻转 |
| 恒定**世界**旋转（绕玩家或绕相机） | 代回实测偏角只给出 2–5°，实测 13–17°；偏转向量不共面 |
| 视空间/屏幕空间恒定偏移 | 六组的视空间偏移向量方向互相矛盾（夹角 30°–100°） |
| 投影缩放/偏心 | 只使偏心项能造成该效果，需要偏心约 3.0，实测 `CameraProj[0][2] = -0.00015`（0.7 px） |
| 世界空间等比缩放 | e4 的正负号翻转否掉 |
| 矩阵转置 / 抖动 / 宽高比错 | `mul(Proj,View)` 逐元素相等；抖动 0.22 px；aspect = 9/16 正确 |
| 「相机位置被减错」 | 需要被减的相机位置比真实脚点低约 135 单位、且方向随相机水平位置反向，固定平移量做不到 |
| `render == playerRender` 这一读数 | 两者只差 0.01 单位，**在设计上就无法区分任何东西**（§30.7 已埋下同一个坑）；判据必须换成屏幕像素量 |

### 39.7 待办（下一步）

1. **确认绑定（决定性）**：在 RenderDoc 里对比「地形几何 draw」与「粒子 draw」两次的 **VS slot 12 缓冲指针**
   是否为同一个 `ID3D11Buffer`，并逐元素对比两者的 `CameraView` 前三行。只要有任何差异 ⇒ §39.5 成立。
2. **修法方向（设计待评审，见 §39.8）**：把一份**同帧、同来源**的 `CameraView` / `CameraProj` 注入我们自己的
   `PerFrameData`（`src/Features/GPUParticles.h:156`，现 48 B），让 `RenderVS.hlsl` **完全不读 `b12`**；
   同时可删掉 `GPUParticles.cpp:1825` 的 `SetCameraData()`（在这条链上已无作用）。
3. **不要在修法里照抄引擎的「深度 pass + 颜色 pass」两段式**：粒子是 additive、不写深度，引擎那套是
   deferred 的深度预通道语义，与我们的接驳点无关（详见 §39.8）。

### 39.8 设计讨论：为什么**不**照抄「深度 pass + 颜色 pass」两段式（2026-10-11，待评审）

引擎把地形分成「深度 draw + 几何 draw」两段：前者 VS slot 12 只有 `ScreenProj` + `ViewProj`、VS resource 为空；
后者画颜色。这套结构解决的是 **deferred 的深度预通道 / early-Z** 问题。对 GPUParticles **不适用**：

| 观察 | 含义 |
|---|---|
| `RenderPS.hlsl:131-135` 只有两个输出分支：additive `color`、premultiplied `color.rgb*color.a, color.a` | **没有 alpha 混合**，两者都是 order-independent |
| `GPUParticles.cpp:2574-2578` 注释与代码：`DepthWriteMask = ZERO`，这里从不写深度 | 我们没有"深度 pass"可拆 |
| 遮挡由硬件深度测试完成（读 `depthStencils[kMAIN]`，§35），**不需要自己先写一遍深度** | 拆两段不解决遮挡 |
| 唯一产物是颜色 | 一段足够 |

**结论**：两段式会带来两次绑定、两次状态切换，反而**把 §39.5 那类"绑定来源错位"的窗口变成两倍**。本 bug 的
根因在**矩阵来源**，不在"少了哪一段"。正确修法是让矩阵**自包含**（注入我们自己的 `register(b1)`），
而不是模仿引擎的 pass 结构。

**为什么不直接复用引擎的 `ViewProj`**：`ScreenProj` / `ViewProj` 是地形专用的屏幕空间约定（含 16:9 信箱、
可能的 DR / 抖动处理），我们若照抄，就会把地形专属的约定带进粒子；而 `CameraView` / `CameraProj` 的乘积
已在同帧被证实等于 `ViewProj`，所以自建一份**同帧同源**的 `CameraProj` / `CameraView` 是等价且更小的改动。

**§39.7 第 1 步的判据**：若两次 draw 的 slot 12 是同一个缓冲且 `CameraView` 逐元素相同，则本节的绑定假设被否，
嫌疑回到「粒子 pass 实际读到的缓冲内容在 draw 前被覆写」——两种情形都指向同一个修法（自包含），
所以**修法不必等判别结果**，但判别结果决定是否还有第二处要改。

### 39.9 落地方案（2026-10-11，用户已定：三份矩阵都注入 + GUI 切换，实测决定）

§39.8 否掉了两段式；§39.4 的槽位差异则说明**不能靠"绑对一次 b12"来解决**——唯一稳的做法是
**让粒子 pass 自包含**：把矩阵放进我们自己的 `PerFrameData`（`register(b1)`），shader 完全不读 `b12`。
由于"哪一份矩阵才是地形真正在用的"无法靠推理定案，**三份都注入，并在面板里做运行期切换**，
一次游戏会话内四种组合即可对照（沿用 §38 的"可干预开关"方法论）。

| # | 源 | 取值 | 用途 |
|---|---|---|---|
| 0 | **缓存快照（默认）** | `frameBufferCached.GetCameraView()` / `GetCameraProj()`（jittered） | 与出处一致，改动最小 |
| 1 | **相机对象自建** | `RE::Main::WorldRootCamera()->GetRuntimeData().worldToCam` + 由 `GetCameraProjUnjitteredInverse()` 反解 | 唯一不依赖任何缓冲快照 / Map-Unmap 时序 |
| 2 | **剔除抖动** | `frameBufferCached` 的 unjittered 版本（`GetCameraView` + 反解的 unjittered proj） | 排除抖动矩阵造成的单帧差 |

`PerFrameData` 因此扩容为（48 → 240 B，全部 16 B 对齐，仍满足常量缓冲打包规则）：

```text
float2 deltaTimeAndTime;  uint frameIndex;  uint padding0;      // 0..15
float4 cameraPosAdjust;                                          // 16..31
float4 debugParticlePos;                                         // 32..47
float4x4 cameraView;        // 源相关                                48..111
float4x4 cameraProj;        // 源相关                               112..175
float4x4 cameraViewProjUnjittered;  // 给 RenderPS 的雾用            176..239
```

同时把 `Source::CameraViewProj` 这条渲染路径从 shader 里移除，改由 CPU 写入**同一个选择器**决定的
`cameraView` / `cameraProj`，避免"选择器被绕过"这类新坑。`EmitCS` / `SimulateCS` / `CullCS` 三处块布局
必须同步扩容（它们不读矩阵，但布局必须逐字节一致）。

**修完的验收判据**（§39.7 第 1 步改为可自动判定，不再依赖目测）：

1. `Mode = Emitter centre` + `Position = player`，绕着玩家转一圈：云钉在玩家身上，屏幕位移 **< 2 px**；
2. 四个矩阵源各切一次，**记录"相对地形的位移"**，位移为 0 的那一个就是地形真正在用的那对矩阵；
3. `DIAG` 的 `probeNdc` 与屏幕实测像素一致（±2 px）。

> 本轮**只改文档**，代码改动等这份设计确认后单独提交；改动前的门禁命令按
> [`reference/deployed-paths.md`](../reference/deployed-paths.md) 执行。

### 39.10 落地记录（2026-10-11，三份矩阵 + GUI 切换已实现并通过门禁）

按用户决定（"取哪个矩阵不好说，都写上，GUI 加切换，测过才知道"）实现。

**矩阵源（`GPUParticles::MatrixSource`）**

| # | 枚举值 | 取值 | 角色 |
|---|---|---|---|
| 0 | `CachedUnjittered` | `frameBufferCached.GetCameraView()` + `GetCameraProjUnjitteredInverse().Invert()` | 参考（默认，未抖动） |
| 1 | `CameraObject` | `WorldRootCamera()->worldToCam`（行归一化）+ 由 `NiFrustum` 重建投影 | 唯一非缓冲快照来源 |
| 2 | `CachedJittered` | `frameBufferCached` 的 `GetCameraView()` + `GetCameraProj()` | 探针（旧 b12 那一份） |

无法解析（相机对象缺失 / 视锥不可用）时**回落到参考对**，而不是上传半空矩阵：错的投影会画出错的云，
空矩阵什么都不画。

**块布局（`PerFrameData` 48 → 304 B，全部 16 B 对齐）**

```text
  0..15   float2 deltaTimeAndTime; uint frameIndex; uint padding0;
 16..31   float4 cameraPosAdjust;
 32..47   float4 debugParticlePos;
 48..111  float4x4 cameraView;
112..175  float4x4 cameraProj;
176..239  float4x4 cameraViewProjUnjittered;
240..303  float4x4 cameraViewInverse;
```

`GPUParticles.h` 用 `static_assert(offsetof(...))` 把上面每个偏移与 `sizeof == 304` 钉住；
`RenderVS.hlsl` 声明到 `cameraViewInverse`（探针 7 用它），`EmitCS` / `SimulateCS` / `CullCS`
三处同步声明到同一长度（不读矩阵，但布局必须逐字节一致），`RenderPS.hlsl` 仍只声明前 16 B。

**改动清单**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | 新增 `enum class MatrixSource`；`Settings::MatrixSourceProbe`（进 JSON）；`PerFrameData` 追加 4 个 `float4x4` + 5 条 `static_assert`；新增 `ResolveCameraMatrices()` 声明与 `lastPerFrame` / `lastPerFrameValid` 成员 |
| `src/Features/GPUParticles.cpp` | 新增 `viewMatrixInverse()`（正交矩阵转置）；新增 `ResolveCameraMatrices()` 三分支；`Draw()` 填充矩阵与逆、保存 `lastPerFrame`；`DIAG` 增 `matrixSrc=`，新增 **DIAGM** 行同时打印 `b1ViewRot` / `b12ViewRot`（行归一化）与两侧投影对角线；`DrawSettings()` 新增 **Matrix Source** 下拉框；CPU 侧 NDC 预测改用 `ProjectToNdcUploaded()`（读我们自己的块）；**移除** VS 的 `register(b12)` 绑定（PS 仍绑，供雾的编译期引用） |
| `features/.../RenderVS.hlsl` | 删除 `#include Common/FrameBuffer.hlsli`；块扩到 304 B；`WorldToView` → `mul(GPUParticles_CameraView, …)`；`CameraProj` → `GPUParticles_CameraProj`；探针 7 改用我们自己的逆矩阵；`ViewToUV` 改由 `positionCS` 推导 |
| `features/.../CullCS.hlsl` | 删除 FrameBuffer include；块同步；`viewProj = mul(GPUParticles_CameraProj, GPUParticles_CameraView)` |
| `features/.../EmitCS.hlsl` / `SimulateCS.hlsl` | 块同步扩容（仅声明与注释，不读矩阵） |
| `RenderPS.hlsl` | **未改动**：只声明前 16 B；雾走 `GetExponentialHeightFogNoVolumetric`，其 `useScreenPosition = false` ⇒ 不执行 `GetSceneDepthForFog`，故不读 `FrameBuffer::CameraViewProj` |

**门禁实测**

| 检查 | 结果 |
|---|---|
| fxc 7 个 stage（`vs_5_0` ×2、`ps_5_0` ×2、`cs_5_0` ×3） | **全部 EXIT=0**；只有两条历史 warning（`ExponentialHeightFog.hlsli:46` X4000）与一条历史 `EmitCS` X4000 |
| `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`（0 error / 0 warning） |
| `tools\cs-prepare-shaders.bat` | `PREPARE_SHADERS_EXIT=0` |
| `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`（DLL + 5 个 shader + `GPUParticles.ini` + `default.ini`） |

**实机验收（待用户执行）**：站定 → `Mode = Emitter centre` + `Position = player` → 绕玩家转一圈，
云应钉在玩家身上（屏幕位移 **< 2 px**）；然后**四个矩阵源各切一次**，记录"相对地形的位移"，
位移为 0 的那一个就是地形真正在用的那对矩阵。日志侧对照 `DIAG matrixSrc=` 与 `DIAGM` 的
`b1ViewRot` / `b12ViewRot`：两者若不等，说明共享寄存器的内容确实与我们的块不同。

> ⚠️ 一条**未闭合**的遗留：§39.9 曾提出删掉 `GPUParticles.cpp` 的
> `SetCameraData(WorldRootCamera(), 1)`（§30.1 已证其对位置 inert）。本轮**未删**——它与"矩阵来源"
> 没有因果关系，留待矩阵源定案后一并清理。

### 39.11 纠错：§39.10 那三个矩阵源**全部是错的**，重做为"零推导"取法

用户实机把三个源各试一次，结论：**三个都不对**。逐条复盘后确认**全部是 §39.10 自己的 bug**，
不是引擎的问题，必须落档以免再犯：

| 源 | 用户现象 | 根因（我的错） |
|---|---|---|
| `Cached unjittered`（当时的面板默认） | `world=player` **找不到云**；`world=camera` 云在相机上 | 我对 `GetCameraProjUnjitteredInverse()` 又求了一次逆。**引擎把未抖动投影只以"逆"的形式存着**——它的对角是投影对角的**倒数**（`0.8391 / 0.47199 = 1/1.19175, 1/2.11867`）。再逆一次得到退化的半空矩阵：`world−eye = 0` 仍能投到屏幕中心（所以"云在相机上"可见），而距相机 319 单位的云被压没了（所以"找不到云"）。**两个现象同源于一个坏投影** |
| `Camera object (worldToCam + frustum)` | 极远、`render=(0,0,0)` 时像在世界原点，旋转影响最重 | 我用 `fRight−fLeft` 当宽高比、`fTop−fBottom` 当视角，再把后者当半角 `tan`。**这两个量在原版里不是这个含义**，投影尺度整体错掉 |
| `Cached jittered` | 仍有旋转 bug | 它读的 `GetCameraView()`/`GetCameraProj()` **就是旧出货路径读的同一对值** ⇒ 复现旧症状是预期的，不含新信息 |

**同时撤回 §39.4 / §39.5 / §39.9 的一个错误推论**：我曾断言"地形深度 draw 的 slot12 是紧凑布局、
与粒子的 `FrameBuffer` 全布局不是同一个缓冲"。用户 dump 里那两行 `ScreenProj @0` / `ViewProj @128`
**就是** `FrameBuffer` 的成员（`CameraViewProj` 正在 128，`CameraViewProjUnjittered` 在 192 = 64+128），
RenderDoc 只是只列该 draw 引用到的成员。**"共享寄存器被换过"这条没有任何直接证据。**

**重做后的取法（零推导）**

| 决策 | 内容 |
|---|---|
| 取源 | **每帧从引擎 per-frame 缓冲回读**（`ReadEnginePerFrameBuffer()` 复用为参考源），逐字节拷贝 `CameraView` / `CameraProj` / `CameraViewProj` / `CameraViewInverse`。不求逆、不重建、不归一化 |
| 不再有"三个源" | `MatrixSource` 只剩两项，且**只决定表达式怎么算**，不决定取哪份矩阵：`CachedPair`（`mul(cameraProj, mul(cameraView, p))`）与 `TerrainViewProj`（引擎预乘的 `mul(cameraViewProj, p)`，即地形几何 draw 用的那一个） |
| 块布局 | `PerFrameData` 304 B：`cameraView@48` / `cameraProj@112` / **`cameraViewProj@176`** / `cameraViewInverse@240`（原来的 `cameraViewProjUnjittered` 位置改为引擎预乘矩阵，^C++ 侧与 4 个 shader 同步） |
| 选择器 | bit 5（`kPerFrameFlagTerrainViewProj`），与 bit 0（软粒子 UV）、bits 1-4（投影探针）共用 `padding0` |
| 诊断 | `DIAG` 新增 `enginePos=`（引擎缓冲自己的 `CameraPosAdjust`）与 **`probeNdcTerrain`**（同一点用预乘矩阵投影的 NDC），并**移除**那两个只差 0.01 单位、无法区分任何东西的 `render`/`playerRender`；`DIAGM` 新增 `b1/b12ViewProjDiag` 与 **`pairDiff`**＝引擎预乘矩阵与两矩阵之积的逐元素最大差 |
| CPU 侧预测 | `ProjectToNdcUploaded()` 走我们上传的块，与绘制完全同源 |

**判读规则**：`pairDiff ≈ 0` 且两个 `probeNdc` 一致 ⇒ 两个表达式等价，若云仍漂则**矩阵不是变量**，
必须转查粒子输入/减数；`pairDiff` 大 ⇒ 引擎的预乘矩阵与两矩阵之积不一致，问题在"乘法/取源"这一侧。

> ⚠️ **代价**：参考源现在每帧做一次 `CopyResource` + `Map` 的 staging 回读（4 KiB），
> 会引入 CPU–GPU 同步。这是"拿到引擎真正在用的矩阵"的唯一办法，属于本轮探针的临时代价；
> 定案后应改为一次性取矩阵（或把 `CameraViewProj` 作为唯一路径）。

**门禁（本轮重做后实测）**

| 检查 | 结果 |
|---|---|
| fxc 7 个 stage | **全部 EXIT=0**（仅历史 warning） |
| `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`（0 error / 0 warning） |
| `tools\cs-prepare-shaders.bat` + `cs-build-gpuparticles-addon.bat` | `PREPARE_SHADERS_EXIT=0` / `GPUPARTICLES_ADDON_DONE` |

**实机验收（待用户执行）**：同一视点，`Matrix Source` 两项各切一次，看云相对**地形特征**的位置是否变化，
并把 `DIAGM` 整行贴回（`pairDiff` 是关键）；再把 `DIAG` 的 `probeNdc` / `probeNdcTerrain` 与画面实测位置对照。

### 39.12 实测复核：矩阵与投影**全对**，测量工具精度不够（2026-10-13）

用户按 §39.11 重测，两个源各一帧，日志如下（节选关键字段）：

| 字段 | `matrixSrc=cachedPair`（frame=8370） | `matrixSrc=terrainViewProj`（frame=18180） |
|---|---|---|
| `origin` / `eye` / `b12Pos` / `enginePos` / `cached` / `cam` | `(2025.74, 2002.06, 7295.61)` **六者相等**（`b1MatchesB12=true`） | `(2031.65, 2015.31, 7295.42)` **六者相等** |
| `world` / `player` | `(2020.98, 1993.18, 6976.34)` | 同 |
| `b1ViewRot` vs `b12ViewRot` | **逐元素相同** | **逐元素相同** |
| `b1ProjDiag` vs `b12ProjDiag` | `(1.191754, 2.118673, 1.000042, 0)` **相同** | 同 |
| `pairDiff`（引擎预乘 vs 两矩阵之积） | **0.000000** | **0.000000** |
| `DIAGR` | `peak=(0.479,0.464) cell=(11,6) mag=155` | `peak=(0.021,0.036) cell=(0,0) mag=0` |

**逐位复算（`mul` 全按 HLSL `row_major`）**

| 量 | cachedPair | terrainViewProj |
|---|---|---|
| view 空间 `(r, u, fwd)` | `(−9.557, 3.190, 319.27)` | `(−23.305, 7.776, 319.08)` |
| clip = `mul(CameraProj, view)` 与 `mul(CameraViewProj, p)` 之差 | **0.0（完全一致）** | **0.0** |
| NDC | `(−0.035823, +0.021752)` | `(−0.087193, +0.052212)` |
| 预测像素（2560×1440） | **(1234.1, 704.3)** | **(1168.4, 682.4)** |

**结论一：矩阵、相机位置、粒子世界位置三者逐位正确，两个投影表达式在数值上完全等价**
（`pairDiff = 0`，clip 差为 0）。既然两个表达式给出同一个 clip 坐标，那么"`terrainViewProj` 找不到云、
`cachedPair` 找得到"**不可能**由投影解释——它是一条**独立的异常**，与投影无关，需单独查
（`terrainViewProj` 那帧 `DIAGR` 的 `mag=0` 意味着差分图全空，即云**一个像素都没落上**）。

**结论二（更重要）：我们的测量工具精度不够，过去的"偏角"数据不可用于亚像素判断。**
`DIAGR` 是 **24×14** 的亮度网格 ⇒ 在 2560×1440 上**每格约 107×103 像素**。它给出的
"peak 像素"本质上是格子中心，误差量级 ±50 像素。因此：

- `cachedPair` 帧：预测 (1234.1, 704.3) vs peak (1226.2, 668.2)，差 `(7.9, 36.2)` 像素
  —— **完全在格子粒度之内**，既不能证明有偏差，也不能证明没有；
- **此前一切基于 `DIAGR` peak 推断"15° 偏转"的论证都超出该工具的分辨率**，必须重做。

**新增探针 `DIAGV`（像素级实测）**

| 项 | 内容 |
|---|---|
| 目的 | 把"云到底落在哪个像素"从"最亮格子"升级为**精确像素**，分辨率 < 1 px |
| 实现 | `GPUParticles::clipProbeBuffer`（`RWStructuredBuffer<uint>`，3 字）由 `RenderPS.hlsl` 写：word0 = `(y << 12) \| x`（覆盖到的最大像素）、word1 = 该片元的线性视空间深度、word2 = 写入标志；`Draw()` 在绘制前 `ClearUnorderedAccessViewUint`、绘制后 `CopyResource` 到 staging 并 `Map` 回读，打一行 `DIAGV` |
| 为什么在**像素**阶段 | D3D11 **没有顶点阶段 UAV 槽**（`ID3D11DeviceContext` 无 `VSSetUnorderedAccessViews`），第一次实现即因此编译失败；写在 PS 反而更准——拿到的是**光栅化后的真实像素**，也顺带覆盖了视口变换可能带来的偏差 |
| 绑定 | OM UAV 槽 1（`OMSetRenderTargetsAndUnorderedAccessViews`，`D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL`），与粒子纹理 `t0`/雾的 `u0` 不冲突；绘制前绑、绘制后解绑再回读 |

**门禁（本轮）**：fxc 7 stage 全 `EXIT=0`；`TASK_BUILD_EXIT=0`（0 error / 0 warning）；
`PREPARE_SHADERS_EXIT=0`；`GPUPARTICLES_ADDON_DONE`。

**下一步（一次即可定案）**：同一视点、`Mode = Emitter centre`，读 `DIAGV` 的 `px` 与 `DIAG` 的
`probeNdc` 换算像素相比：

- 两者一致（< 2 px）⇒ 投影与绘制**完全正确**，此前"相对地形漂移"的判据必须改用像素级对比重测；
- 两者不一致 ⇒ 差值就是真正要修的量，且已经精确到像素；
- `wrote=0` ⇒ 该投影下没有任何片元落屏，配合 `terrainViewProj` 的 `mag=0` 一起查。

**踩坑（2026-10-13）**：`DIAGV` 第一次实机**一行都没有**，原因是回读被我写在了
`if (measureFrame)` 的分支语义旁边、并且缓冲区取不到时**静默跳过**——"没有这一行"与"这一行报 0"
无法区分，浪费了一轮实测。修法：① 清空缓冲改为**无条件**执行（回读在诊断帧必跑，留着上一帧的值
就是报错数据）；② 缓冲区任一为空时打 **warn** 并附带三个指针名；③ 回读成功时把原始三个 word 一并打印。
凡"探针可能不存在"的地方都必须自己出声，否则读数缺失会被当成读数正常。

**真正的根因（2026-10-13 第二次实测）**：加了 warn 之后立刻定位到 `uav=0x0` ——
**`Buffer` 类不会在构造时创建视图**，必须显式调用 `clipProbeBuffer->CreateUAV(desc)`。
漏掉这一步是**静默失败**：缓冲区建出来了、`resource` 非空、只有视图为空，于是像素阶段的每次写入
都落到未绑定的 UAV 槽上，唯一症状就是"读数不出现"。已在 `CreateParticleBuffer()` 补上
`D3D11_UNORDERED_ACCESS_VIEW_DESC`（`Format = UNKNOWN` / `BUFFER` 维度 / `NumElements = kClipProbeWords`）。

同时修掉 warn 刷屏：它原本落在 `diagFrame` 判断之外，于是每帧都打（用户看到的"之前没有的报错"
就是它）；现在 warn 与回读都只在诊断帧执行（1/30 帧）。

**教训**：CS 里凡是"新建 `Buffer` 之后要用 UAV"的地方，都必须显式建视图；
"缓冲区指针非空"**不等于**"视图可用"。

### 39.13 探针修正：像素与深度必须同源 + 一条硬矛盾（2026-10-14）

**修正前的旧版探针有一个设计错误**：`word0` 用**两个 `InterlockedMax`** 分别取最大 x 与最大 y，
那是**包围盒的两个不同角**；`word1` 是**最后写入者**的深度。把两者当作"同一个片元"联立是无效的
——前两轮据此推出的"转置""旋转 25°"等结论**全部作废**。

**新版（00:10:36 构建）**：每个片元把 `(深度键 << 24) | (y << 12) | x` 打进**同一个 word**，
用 `InterlockedMin` 只保留**最靠近相机的片元**。因此存活 word 里的像素与深度**必然同源**，
`word1` 存该片元的精确 float 深度。这才使"实测像素 + 实测深度 vs CPU 预测"成为可判定的联立。

**同一帧里唯一被数据硬性支撑的结论**（`frame=1710`，一般视角）：

| 量 | 值 |
|---|---|
| `diag(P·V)`（按日志矩阵复算） | `(-0.612333, -0.574350, -0.527302, -15.000636)` |
| 日志 `b1ViewProjDiag` | `(-0.612501, -0.574391, -0.527306, -15.000636)` ✅ 吻合 |
| `V[2] · (world − eye)`（正确的线性深度） | **381.93** |
| `DIAGV word1` 实测线性深度 | **333.21** |
| 用正确矩阵预测的像素 | **(1202, 1104)** |
| `DIAGV word0` 实测像素 | **(1125, 1421)** |

⇒ **CPU 侧矩阵、相机位置、世界位置三者自洽（预测与日志吻合），但渲染器实际产出的
深度与像素都不是该表达式的结果。** 这正是"渲染器用的变换"与"日志里的矩阵"不一致的直接证据，
也是旋转 bug 应当被锁定的方向。

> ⚠️ 上表两个实测值取自**旧版探针**，因此**不能**直接当作"同一点"联立（见上面的设计错误）。
> 新版探针的第一次读数才是可用于联立的数据；在此之前不要用 39.13 的数做进一步推断。

**探针的第三次修正（2026-10-14 00:18:46）**：把深度键放到**低位**的版本实测 `raw=(0,…,1)`，
即 `word0` 被**初始值 0 永久锁死**。原因是上一版把深度键放在 bit 24-31：`InterlockedMin` 保留最小值，
而缓冲被清成 0，**任何键都不可能小于 0**，于是第一个写入者就赢定了（且它的像素恰为 0）。结论：
**用 `InterlockedMin` 做"最近优先"时，比较键必须位于最低位**；放在高位等于把选择权交给了初值。
现版本布局为 `bits 0-9 深度键 | bits 10-20 x | bits 21-31 y`。

**另一条必须记住的量纲问题**：`word1` 的深度来自 `SharedData::GetScreenDepth(positionCS.z)`，
那是**场景深度缓冲的线性化结果**，取决于引擎的深度缓冲与 `posScale`，**不是**我们投影矩阵算出的
视空间 z。因此它只能作为**一致性检查**，不能当作"投影矩阵的独立测量"。上一版把它与像素当同源联立
之所以得不到结论，一半原因在此。

---

## 40. 破案：视口变换（NDC→像素，2026-10-18）

> 本文档此前 §22–§39 把这条 bug 归到"矩阵来源 / 相机位置 / 投影链"。§40 是**最终结论**：
> 那三样从头到尾都是对的，错的只有一处——我们自己给粒子 pass 设的 **viewport**。

### 40.1 症状（用户视角，最终版）

- 把 emitter 挂到引擎节点后，粒子不落在节点上：一会儿在柱子右侧墙角、一会儿跑到桌子下、一会儿又在桌上；
- **只转相机**就能看到它"移动"，停下后又"吸附"回去；
- 挂钩子（附魔台 `EnchantingWorkStation`，z=6976）和挂蜡烛辉光（`OrbOrangeGlow01`，z=7057.81）表现一致。

### 40.2 决定性证据：同一帧里三个数互相对不上

用 `Debug: tint particles magenta`（面板开关，PS 直出纯品红）确认：**画面里的白球就是本 feature 画的粒子**
（开品红后白球消失、原位出现品红方块）。同一帧屏幕数据（`Temp\debug capture tint\tint particle on.png`）：

| 量 | 值 |
|---|---|
| CPU 黄叉（我们上传的矩阵，NDC→DisplaySize） | `(1086.4, 399.2)` |
| 品红方块（GPU 实际画出的粒子） | 约 `(1627, 585)` |
| **差** | **≈ (540, 186) px** |

而在 NDC / clip 空间里，**所有**量都一致：

- `b1ViewRot == b12ViewRot`、`pairDiff = 0.000000`；
- `DIAGV`：VS 报的球心 NDC 与 PS 实际光栅化像素差 < 2 px；
- 引擎自己的 `NiCamera::WorldPtToScreenPt3` 与 CPU 投影（y 约定修正后）差 < 1 px。

⇒ 唯一没有被任何探针覆盖的一步，就是 **NDC → 像素的视口变换**。

### 40.3 根因

`GPUParticles::Draw()` 之前**自己造了一个全屏视口**：

```cpp
D3D11_VIEWPORT viewport{ 0.0f, 0.0f,
                         (float)mainTextureDesc.Width, (float)mainTextureDesc.Height, 0.0f, 1.0f };
context->RSSetViewports(1, &viewport);
```

而引擎在本帧渲染场景时用的是**另一个视口矩形**（动态分辨率：场景渲染在 MAIN 的子矩形里，最后升采样到全屏）。
两者不一致导致：

1. 场景几何按 `viewport_engine` 做 NDC→像素，升采样后与屏幕一致；
2. 我们的粒子被映射到**整张 MAIN**，升采样之后相对场景被**按比例放大 + 偏移**（不是单纯平移）；
3. 相机移动时视口/DR 状态变化，这个比例与偏移随之变化 —— 表现就是"跟着相机走、停下吸附"；
4. 所有探针都在 clip/NDC 空间里比较，**视口错误对它们完全不可见** —— 于是出现"数据全对、画面不对"。

### 40.4 修法（已落地）

`GPUParticles.cpp:3258-3268`（视口），绑定在 `:3459`：

```cpp
UINT viewportCount = 1;
D3D11_VIEWPORT viewport{};
context->RSGetViewports(&viewportCount, &viewport);          // 继承引擎当前视口
if (viewportCount == 0 || viewport.Width <= 0.0f || viewport.Height <= 0.0f) {
    /* 拿不到时才回退到主纹理尺寸 */
}
```

结果：黄叉与粒子重合，附魔台/蜡烛两处均正确。

### 40.5 为什么会绕这么久（必须记住的教训）

1. **探针全在同一坐标系里自证**：`DIAGV` 写的是 `positionCS`（视口**之前**）；`DIAGR` 是屏幕差分，
   但拿它与同坐标系的预测比；overlay 的十字把 NDC 用 `DisplaySize` 换算（等价于全屏视口）；
   引擎函数也返回 NDC。**没有一层测量视口变换**，而 bug 只在那里。
2. **错误的参考系比没有更糟**：我画的"引擎红叉"用错了 y 约定（引擎返回 y 自下而上），
   制造了"引擎与我们对不上"的假象，浪费了数轮。
3. **像素级自证必须跨坐标系**：让 GPU 自己报"光栅化到哪个像素"（`positionCS`/品红），
   再与 CPU 的 NDC→像素比较；同一帧一分开，就只剩视口这一种解释。
4. **用户的眼睛是最早、最准的证据**："只转相机就动"从一开始就是视口/DR 类错误的典型指纹，
   被日志的"一致"压了太多轮。

### 40.6 防再犯

- 自定义 pass **禁止**按 RT 尺寸自设视口；一律 `RSGetViewports` 继承，或显式取引擎视口。
- 新探针至少覆盖两层：**clip/NDC** 与 **NDC→像素（含升采样/DR）**；只测一层等于自证。
- overlay 若画在最终画面上，NDC→屏幕必须走与绘制**相同的视口链**，否则它永远显示"正确"。
- 完整写法的节点附着测试步骤见 [`node-attachment-test.md`](./node-attachment-test.md)（该功能保留）。

---

## §41 阴影采样三处缺陷（1-13-4）

### 现象

用户的 Box 云团在**固定世界锚点**（11894.6, -71871.5, 6064.3）上，随视角**整体变暗/变亮**，并有锐利分界。
1-13-3 的 Utility draw 捕获显示：official LS 与 descriptor LS 三次差 ≤ 3e-6（矩阵与相机都对），
receiverZ .229649/.129225/.471260，source main 线性深度 .222948/.120662/.463642，bias .0045，
VSM mip1 mean .282183/.181216/.514328、variance .001859/.002486/.001866；Raw VSM .0002/1/1，fade 全 1。

用户**静置后**拍摄，9–12 帧的差不是主因；相机位置随第三人称俯仰移动。

### 根因

**① 采样器漏设 `MaxLOD`（P1）**
`GPUParticles.cpp` 的 `D3D11_SAMPLER_DESC samplerDesc{}` 没设 `MaxLOD`，默认 0。
`MaxLOD = 0` 会把**每次** mip 请求夹到 mip 0，而阴影图的两个 cascade 分居 mip 0（cascade 1）与 mip 1（cascade 0），
生产用 `SampleLevel(LinearSampler, uv, 1u - cascadeIndex)` 读 —— **cascade 0 读到的是 cascade 1 的 moments**。
这不是两个 cascade 的读数互换，而是 cascade 0 也被迫读 mip0，用 cascade 0 的坐标采 cascade 1 数据；两级投影随相机更新，错误配对可导致云团整体明暗变化。

**② 级联覆盖没有判据（P2）**
`VolumetricShadows.hlsli` 的 2D 点采样路径无条件 `saturate(xy)` 后采样：越界点读的是**图边缘**，
混合也无条件把无效级联混进来。

**②′ 级联选择被当成了「只准读这一级」（P2，收口时补上）**
覆盖判据落地后，「只读被覆盖的级联」只在**混合区间**成立：非混合时（`cascadeSelect` 恰好 0 或 1）
另一级根本不看。于是**首选不覆盖、另一级覆盖**的点被答成 1.0 —— 那是「什么都没读」，
不是那一级的读数。级联选择说的是**偏好哪一级**，不是「禁止另一级」。

**③ ESRAM 阴影图无条件参与合并（P2）**
`DownsampleShadowCS.hlsl` 无条件读 ESRAM 并 `min()`。ESRAM SRV 为空时读作 0 深度（**最近**的深度），
`min()` 把它选进每个 texel ⇒ 整张阴影图说「全被遮挡」。当前截图 ESRAM valid = 1，**本项不是现场主因**。

**④ 锚点探针提交前不查输入可用性（P2）**
空 t18 被读成「完全被遮挡」并发布为 valid；回读迟到时旧的 valid 还能覆盖当前的缺失状态。
根因是**判定没有共享**：提交闸门与回读各写各的，两者可能对「输入缺失」给出不同答案。

**⑤ Utility 探针样本不记归属（P2）**
样本不带锚点身份，换点后旧点数据冒充当前锚点。更细一层：**已完成的**样本也属于某个 revision，
而面板只在回读那一刻问过一次 —— 换锚点后、下一次回读回来之前，面板一直显示旧锚点的读数。

### 处置

- ① sampler 描述抽到 `CommunityShaders/src/Utils/LinearClampSampler.h`，显式设 `MinLOD = 0` / `MaxLOD = D3D11_FLOAT32_MAX`；
  生产与离线回归**共用同一个头文件**（回归量的是生产自己的 sampler）。
- ② `VolumetricShadows::IsInsideShadowMapVolume` 成为覆盖判据的**唯一实现**：只读被覆盖的级联、
  两者都覆盖才混合、一级都没覆盖就不读图；有效区行为与距离 fade 不变。诊断的 cascade 视图改为反映**实际被读的级联**
  （`usedCascades` 位掩码）。3D 射线路径不在本轮范围。
- ②′ **首选不覆盖时去看另一级**：覆盖了就读它（与是否混合无关），不覆盖才答 1.0。
  「实际来自哪一级」由 `VolumetricShadows::GetActualCascade()` **从掩码派生**，不另存一个数 ——
  于是掩码与实际级联不可能互相矛盾。
  （顺带发现：fxc 对给 `VSMShadow2DResult` 加成员会报 X4000「可能未初始化」，所以走派生而不是加字段。）
- ③ ESRAM 的可用性由**资源本身**报告（未绑定的视图没有尺寸），不可用时降级为主图单独出图；
  **合法深度 0 照常合并**。
- ④ 判定抽到**共享头文件** `CommunityShaders/src/Features/GPUParticlesShadowAnchorDecision.h`
  （`GPUParticlesShadowAnchor::DecideShadowAnchor`）：提交闸门与回读**两处都调它**，所以「能不能提交」与
  「能不能显示」不可能互相矛盾；**输入缺失不是 GPU 故障**，输入回来就再跑。
  离线回归 `run_shadow_anchor_decision_probe.ps1` 直接 include 同一个头文件，并检查生产确实在两处调用它。
- ⑤ 归属进生产状态 `GPUParticlesUtilityProbe::SampleState`：回读时 `AcceptReadback()` 决定收不收，
  **每次画面板时** `CanDisplay()` 再问一次「它还属于当前锚点吗」；面板同时显示锚点的 enabled / captured / revision。

### 证据（离线，红/绿）

| 探针 | 旧行为 | 新行为 |
|---|---|---|
| `run_shadow_sampler_probe.ps1`（新增，WARP） | `MaxLOD=0` ⇒ cascade 0 读到 mip 0：读数 1.0000000，**FAIL** | `MaxLOD=3.4e38` ⇒ cascade 0 读到 mip 1：读数 0.0000178，**PASS** |
| `run_shadow_camera_probe.ps1`（四种模式） | 旧行为（永远采样夹边）：consistent/divergent/spatial/coverage **全部 FAIL**（110–162 项） | 四种模式全 **0**；coverage 模式覆盖到「都不覆盖 / 只有 0 / 只有 1 / 都覆盖」四种组合 |
| `run_shadow_camera_probe.ps1` coverage 模式（去掉回退后重跑） | 去掉 ②′ 的回退：`the used cascades and the oracle disagree` / `the actual cascade and the oracle disagree` / `the shadow and the oracle disagree` 等**成片 FAIL**；另外三模式仍 0（回退只影响覆盖不同的情形） | 回退在位：四种模式全 **0**；且**非混合**区间也覆盖到「都不覆盖 / 只有 0 / 只有 1」三种组合 |
| `run_downsample_shadow_probe.ps1`（新增，WARP，真实生产 shader） | ESRAM 缺失 ⇒ moments (0, 0) 而非 (0.75, 0.5625)，**FAIL** | 三种情形（缺失 / 都在 / 合法零值）× 两级输出全 **PASS** |
| `run_shadow_anchor_decision_probe.ps1`（新增，直接 include 生产判定） | 旧判定（不看输入就显示 / 把缺失当故障）：**4 项 FAIL**（`a completed measurement was shown although the shadow input is missing now` / `the missing input was reported as a GPU failure` ×2 / `the missing input was treated as a failure that stops the probe for good`） | 四项行为全 **PASS**（缺失不提交、缺失不显示、恢复可再测、缺失不是 GPU 故障），并校验生产在两处调用该判定 |
| `run_utility_probe_sample_probe.ps1`（扩写） | 去掉渲染时的归属校验：`FAIL: the completed sample of the old anchor is still shown after the anchor was replaced` | pending 与**已完成**两种归属都 **PASS**：换锚点后旧样本不再显示，新锚点的新样本正常显示 |

合同见[阴影采样与诊断合同](../design/lighting-parameter-audit.md#18-阴影采样与诊断的合同1-13-4)。

### 实机验收（2026-10-29）

**状态：已闭合，当前粒子接收光照 / 阴影与自发光能力完成。**

用户在 1-13-4 交付后明确回报：“现在粒子能正确的接受光照和阴影，自发光也正确，这部分feature可以认为完成，落档吧”。据此关闭本轮光照 / 阴影异常与该能力的实机待验收状态；不是仅凭离线探针或编译通过宣称完成。

本次闭环的关键已证缺陷是 sampler 漏设 `MaxLOD`，使 cascade 0 的坐标采到 cascade 1 的 moments；覆盖回退、ESRAM 缺失降级及诊断有效性同时加固。用户回报是整包复测结果，不代表每项边界降级都被单独实机触发验证，也不提供新的逐帧数值或性能结论。

验收仅覆盖当前接收光照、接收阴影与 `Emissive` 自发光；不等同于粒子投射阴影、粒子作为光源照亮环境、IBL / 集群点光或 3D 射线路径已完成。功能边界见[粒子光照设计](../design/particle-lighting.md)。

---

## 42. Volume 相机桥接错误

日期：2026-11-04；修复版本：1-16-1。状态：相机数学缺陷已离线复现并修正；用户随后回报实机仍不可见，因此它不是已证明的唯一根因。后续隔离测试见 [Volume 可见性隔离测试](#43-volume-可见性隔离测试)。

### 现象与排除项

用户回报 cloud08 的 `.vdb.gpvol` 能读取，但云不可见；CS 面板为 `1 slots，alive 1`。指定部署配置仅作只读检查，确认 RenderMode=Volume、Size=500、四个颜色键均为 255 RGBA、Opacity=1、OpticalDepth=4。未修改 MO2 配置或读取游戏运行日志。

原样例 SpawnRate=0 通过 Burst Count=1、Cycles=1 在首次有效模拟时发出一颗；MaxParticles=1、Life=3600，改 SpawnRate=256 也不会在槽位被占用期间持续生成新云。面板已有存活粒子，因此不能把问题归为未发射或粒子池没有槽位。

### 根因

`ToMatrix` 原样复制引擎矩阵。生产 RenderVS 的 `row_major` 只规定存储，实际数学使用列向量：普通路径 `clip = P × V × relativeWorld`，地形选择器路径 `clip = VP × relativeWorld`。VolumePS 使用行向量 `clipRow × volumeInverseClip`。

1-16-0 构造了 `inverse(V × P)` 并直接上传，误把存储规则当成隐式转置，还忽略了地形 VP 选择器。所需矩阵应为 `transpose(inverse(F))`，其中 F 为实际选中的 `P × V` 或 `VP`。错误会把反投影射线送往错误位置，足以导致已存活的云被错过；这仍不是实机唯一原因已被逐项排除的证明。

旧 VolumePS 离屏回归直接提供人工逆矩阵，覆盖了积分/深度等后端，却没有验证游戏侧 C++ 构造链，因此漏掉此缺陷。

### 处置与证据

- 仅修正工作区 Volume 的前向矩阵选择、逆矩阵转置和有限性 guard；不改旧 Sprite 投影、发射逻辑、材质或用户配置。奇异/非有限的选中矩阵仍不画 Volume。
- 新增 [相机桥接 runner](../../tools/gpuparticles-regression/run_volume_camera_probe.ps1)：逐次提取实际 C++ 构造块及生产 `VolumeUnproject`，GPU wrapper 调用实际 RenderVS 的主函数，再调用实际反投影；另用独立标量列乘核对前向结果，避免两端错误互相抵消。
- 108 次 GPU dispatch，覆盖对称/非对称/反向深度透视、旋转、非零眼睛位置、普通 V/P 与独立 VP 选择、奇异与非有限输入。旧生产代码为 **777 checks / 325 failed**；最小修复后同一回归为 **777 / 0**，未放宽 0.02 世界单位的往返容差。
- 独立审查 Spec/Quality 均通过；完整发布门禁与哈希记录随 1-16-1 交付，不把离线通过写成实机已恢复。

用户应退出游戏后更新 DLL 与 feature 版本文件，再用原 cloud08 配置复测 `alive 1` 时的可见性、转动相机及场景深度遮挡；无需重转 VDB 或继续提高 SpawnRate。设计回链：[静态体积接入合同](../design/l4-translucent-shadowing.md#静态体积接入的实现约束)。

## 43. Volume 可见性隔离测试

### 现象与调查边界

1-16-1 后用户仍看不到 cloud08，且明确排除出生位置问题（包括世界原点测试）。`slots=1 / alive=1` 的统计发生在渲染前，只证明粒子槽位已占用，不证明 Volume draw 已提交或像素非零。此次不修改发射配置、不重转缓存，不把诊断绕过作为正式修复。

### 三条待证路径

- Sprite 的 MAIN RTV/DSV 兼容性检查在模拟之后、Volume 之前；失败时原实现返回整个 `Draw()`，连带跳过独立 Volume pass。
- Volume 额外要求 CPU 相机镜像有效且本次 resolve 成功；普通 Sprite 允许 GPU 回读或上一有效帧回退。因此相机回退成功不等于 Volume 闸门通过。
- Volume 按目标像素直接读取场景深度。深度缺失、格式不支持、像素网格不一致或场景截断均可令 DepthTest=On 的实例没有积分区间。

以上均为源码支持的条件性路径，尚不是实机根因结论。现有离屏 Volume PS 回归手动绑定资源和状态，没有覆盖整个游戏调用环境。

### 隔离原则与实机判定

1-16-2 在 `GPUParticles → Debug → Volume visibility tests` 提供三个独立的会话内开关：`Bypass sprite depth compatibility gate`（绕过 Sprite 深度兼容闸门）、`Relax volume camera gate`（放宽 Volume 相机闸门）、`Disable volume scene-depth clipping`（禁用 Volume 场景深度裁剪）。全部默认关闭、不保存到 JSON、不改 INI；正常路径保持不变。即使测试开启，也不得绑定不兼容的 RTV/DSV，不得用单位矩阵伪造相机，不得绕过奇异/非有限矩阵检查。第一个测试遇到不兼容时跳过 Sprite 实际绘制，仅允许 Volume 继续，避免 Sprite 意外穿墙。

用户按同一场景依次记录全关、只开 1、只开 2、只开 3，单项无效后再测试组合。记录“是否出现云”及 GUI 最新尝试状态；若多项必须同时开启才出现，说明可能有多个关口共同阻断。状态里的 `-1` 表示尚未执行到该关口，`0` 表示否/失败，`1` 表示是/通过；`frame / age` 标明最近一次 CPU 尝试的新鲜度。切换开关立即清掉旧状态并等待新尝试。若第一个测试开启后 `mismatch=1`、Renderer 从未到达变为提交，即证明该测试确实绕过了原提前退出；若第三个测试使云出现，只能先归入深度相关路径，还需区分缺失、网格不一致与真实遮挡。CPU 的 `Draw submitted` 只表示发出了绘制命令，不代表 GPU 命中正密度或最终像素可见。全部开启仍不可见时，不可宣称三个根因全部排除，需先核对状态是否表明相关绕过实际生效。

### 离线证据（1-16-2）

- [诊断回归 runner](../../tools/gpuparticles-regression/run_volume_diagnostics_probe.ps1) 执行实际生产 mismatch 分支、两条 Sprite 提交语句、Draw 入口状态重置、无相机早退及 GUI 等待/frame-age 分支，覆盖 8 种开关组合与无 Volume 边界。仅在生成的测试副本中删除入口 reset，负对照明确报出旧 Submitted 未清除；恢复后通过，不修改生产文件。
- 全部 27 组回归退出 0；相机生产构造回归为 777 项、108 次 GPU dispatch、0 失败，包含奇异矩阵和 NaN。未把显式 Inf 输入写成已动态测试。
- 主构建 `TASK_BUILD_EXIT=0`；43 项 shader 校验退出值均为 0；`PREPARE_SHADERS_EXIT=0`、`AIO_BUILD_EXIT=0`。保留既有 Fog/Emit X4000 警告，不声称整个回归输出零警告。
- 19 个新增翻译键提取后共 2551 键，extract/check/orphans/sort 与 `git diff --check` 通过；生产逻辑和补充测试独立审查通过。
- 工作区和 AIO 的 27 个 GPUParticles shader 文件均与 1-16-0 包逐字节相同。诊断增量包仅 DLL、feature 版本文件、英文翻译和许可证，不含 emitter 配置、密度缓存或 shader 变更；ZIP CRC 与输入字节匹配检查通过。

这些检查证明诊断开关可构建且通过离线回归，不证明云体实机已恢复可见。用户后续确认短寿命重新发射后位置与深度裁剪均正常，故不修改深度裁剪；最终原因与重载处置见 [同容量重载遗留旧粒子](#44-同容量重载遗留旧粒子)。实机由用户执行；不代为部署、启动游戏或读取范围外运行日志。设计回链：[静态体积接入合同](../design/l4-translucent-shadowing.md#静态体积接入的实现约束)。

## 44. 同容量重载遗留旧粒子

### 现象与实机证据

2026-11-05，用户提供工作区截图：cloud08 绑定的 World source 为 `(78.42, -189.71, 192.29)`，particle 仍为 `(0,0,0)`，并确认点击过 Reload Emitters。用户随后将 Life 从 3600 改为 1，旧槽位到期释放、重新发射后，云的位置正常，场景深度裁剪无需关闭。这一回报闭合了“长寿命旧粒子占满唯一槽位”的原因；不再把关闭深度裁剪当作修复。

### 根因

Reload Emitters 仅调用 `LoadEmitters(true)`，替换 CPU 定义并重载资产；Draw 原先仅比较总槽数及发射器数量。两者不变时，GPU 粒子、freelist 和已占用槽位保持不变。CPU 的 burst/emitter 时间线已重置，但旧粒子仍占满 MaxParticles=1 的池，新 Burst 申请不到槽位。因此“按过 Reload”不等于“已重新生成”。同总槽数的发射器配额交换也不能仅靠尺寸比较判断池布局仍可用。

此前建议用 Reload 确保重新生成不准确；正确的判定应包括 GPU 池世代，而不仅是 CPU 定义已读取。旧粒子最初为什么出生在原点未由这项修复证明；本次修复目标是让用户明确重载后能够从当前源重新开始。

### 处置边界（1-16-3）

- 发射器定义重载使粒子池失效，在下一安全 Draw 入口、任何发射/模拟/绘制之前重建池和 freelist。成功后清除一次性标记，正常后续帧不得反复重建；零发射器/零槽位的成功清空也同步完成失效处理。
- 重载会清空所有发射器现有粒子并重启发射时间线，不仅影响 Volume。节点绑定规格和源覆盖设置保留；容量变化仍先重新执行 FCFS 分配，避免用旧 quota 写小缓冲。
- 重建失败时跳过当帧发射、模拟与绘制并保留待重建状态，不继续使用新定义配旧缓冲或部分创建的资源。
- 不修改 shader、深度裁剪、材质、VDB 缓存、样例寿命或世界空间粒子的运动语义；不把已有粒子改为实时跟随节点。三个诊断开关仍默认关闭且只在本次会话有效。

### 离线回归证据

- [重载回归 runner](../../tools/gpuparticles-regression/run_emitter_reload_probe.ps1) 提取生产 Load/Draw/ComputeTotalSlots/FCFS/池初始化与成功提交路径。旧代码成功编译后，在“同数量、同槽数必须重建旧满池”断言失败；修复后通过。永久负对照仅改构建副本，不回退生产源。
- 覆盖同尺寸重载、首发、正常帧仅重建一次、连续重载合并、同总数配额交换、容量缩小及无 pending 扩容、空列表/非空零配额、禁用延期、失败停止与成功重试、SetupResources 成功清标记。
- WARP 编译并执行未修改的生产 EmitCS：旧满池拒绝发射，使用生产初始化得到的 freelist 重置后，首次发射为非零世界源 `(78.42,-189.71,192.29)`。节点绑定只动态验证到实际生产恢复调用边界，真实引擎节点解析仍属用户实机验收，不把桩函数恒真断言当作证明。
- 全部 28 组回归退出 0；主构建 `TASK_BUILD_EXIT=0`；43 项 shader 校验退出值均为 0；`PREPARE_SHADERS_EXIT=0`、`AIO_BUILD_EXIT=0`。保留既有 Fog/Emit X4000 警告。生产重载状态机、测试和英文键的独立只读审查通过；英文源提取后为 2553 键，extract/check/orphans/sort 与 `git diff --check` 通过。
- AIO 的 DLL、feature 版本与英文翻译均与当前输入逐字节匹配；27 个 GPUParticles shader 文件与 1-16-0 包保持一致。增量包只含 DLL、版本文件、英文源与许可证，ZIP CRC/输入字节检查通过，不覆盖 emitter 配置和密度缓存。单独 DLL 构建不保证版本/翻译同步，必须在完整 AIO 更新后打包。

### 用户验收

2026-11-05 用户回报“reload后粒子重建确认”，1-16-3 重载行为在当前已测环境验收闭合；此前 Life=1 实机回报已确认正常深度裁剪无需修改。GPU 耗时和其他场景覆盖不据此扩为已验收。

复测步骤：把 cloud08 恢复为长寿命（例如 Life=3600），关闭三个 Volume visibility tests，指定明确的非零源/节点，点击 Reload Emitters。应观察到旧云清掉、新粒子的 particle 坐标与当前源相符，深度遮挡正常；再次改变源并重载也应生效，无需等待旧粒子自然死亡或提高 SpawnRate。节点运动后已有世界空间粒子不追随，下一次重载/新发射才使用新源位置。实机仍由用户执行。

设计回链：[静态体积接入合同](../design/l4-translucent-shadowing.md#静态体积接入的实现约束)。