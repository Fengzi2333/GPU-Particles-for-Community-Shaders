# 视锥剔除 + `DrawInstancedIndirect`

> 📚 [文档中心](../README.md) > design/ > 本文
>
> ⚠️ **当前状态（2026-10-18 实机结论）：本功能已实现、但整块停用** —— 引擎 / CS 自身的可见性剔除
> + 硬件深度测试已经覆盖可见性，自建剔除收益为 0，且开启时 `Upscaling::EncodeTexture` 计时出现
> 未解释的累积。**代码整块保留注释**，设置项 `FrustumCulling` 保留但默认 `false` 且不再读取。
> 结论与恢复方法见 **§20.16**；下文 §20.1–§20.15 是当时的**实施记录**，其中的「开关」「默认值」
> 等描述是历史快照，不代表现状。
>
> 原稿描述：死槽不进 VS、视锥外粒子不进 VS、instance count 由 GPU 自己发布（CPU 不读回）。
> 原出处：`PLAN.md` §20（本次整理**原样搬移**，含四次崩溃复盘 §20.11–§20.14）。
> 相关设计：[技术方案 §5.8 剔除](./tech-design.md) · [外观功能](./appearance-features.md) · [MVP 蓝图](./mvp-blueprint.md)
> 相关排查：[性能归因](../issues/performance.md)

---

## 20. 任务：视锥剔除（§5.8）+ `DrawInstancedIndirect` —— 已实现（2026-09-30），**2026-10-18 实机后再次停用**

> 本条落地的是 **[§5.8](./tech-design.md)** 的 Culling CS，并顺带解掉 **[§17.5](../issues/performance.md) 的第 3、4 条**（死槽不进 VS / 视锥剔除）。
> 设计方案不变，**实现细节以本节为准**；§17.5 那张优化清单在本节之后按 **§20.7** 生效。
> 与 [§16](./appearance-features.md) 的关系：§16 只做「贴图 / 软粒子 / 四点曲线」，当时**明确不做**剔除（§16.1 的边界）；本节是那一块的第一刀。

### 20.1 目标与边界

| 项 | 内容 |
|---|---|
| **做** | ① 死槽（未模拟 / 已过期）不进 VS；② 视锥外粒子不进 VS；③ instance count **由 GPU 自己发布**（`DrawInstancedIndirect`），CPU 全程不读回、不知道有多少粒子存活 |
| **不做**（明确边界） | 多 emitter 的 per-emitter slot 区间（2026-10-18 曾补齐，但整块剔除随后再次停用，见 §20.16）；排序；Hi-Z / occlusion culling；把可见数量 readback 给 CPU（本设计刻意不需要；**例外**：设置面板的 `Visible after cull` 读数会在面板打开时回读一次，见 §20.15） |
| **开关** | `Settings::FrustumCulling`（**历史**：默认 `true`，GUI 首页可关 ⇒ 关掉即回到 §16 的「全量 `DrawInstanced`」，这就是实机 A/B 的对照手段）→ **现状**：默认 `false`、GUI 开关与读数行均已注释、代码不再读取，见 §20.16 |

### 20.2 改动清单

| 文件 | 改动 |
|---|---|
| `features/GPUParticles/Shaders/GPUParticles/CullCS.hlsl` | **新增**（4,042 B）。`[numthreads(64,1,1)]`、一线程一槽位；先丢死槽，再做 Gribb-Hartmann 六平面点积（含 billboard 半径），存活者 `InterlockedAdd` 原子追加进可见列表，同一步发布 instance count |
| 同上 `RenderVS.hlsl` | 新增 `GPUPARTICLES_VISIBLE_LIST` 条件分支：`slotIndex = GPUParticles_VisibleList[instanceID]`（替代直接索引粒子缓冲）；并加 `t1` SRV（3,282 B） |
| `src/Features/GPUParticles.h` | `kDrawArgsCount = 4` / `kInstanceCountIndex = 1`；`Settings::FrustumCulling = true`；`CreateCullingResources()`；新成员 `visibleListBuffer` / `indirectArgsBuffer` / `renderVSCulled` / `cullCS` |
| `src/Features/GPUParticles.cpp` | JSON 键 `FrustumCulling`；`CreateCullingResources()`；`CreateShaders()` 多编一份 VS 变体 + 编译 `CullCS.hlsl`（失败降级）；`DrawSettings()` 开关 + tooltip；`Draw()` 新增 **Pass 1.5**；绘制侧二选一（间接 / 全量） |
| `features/GPUParticles/Shaders/Features/GPUParticles.ini` | 版本 `1-0-0` → **`1-1-0`**（shader 集合变了，用户与打包都能一眼看出内容不同） |
| `tools/cs-check-shaders.bat` | 编译门禁从 3 项加到 **5 项**：新增 culled VS 变体 + `CullCS.hlsl` |

> 打包脚本**无需改动**：`cs-build-gpuparticles-addon.bat` 是 `robocopy /E` 整目录、
> CMake 侧是 `*.hlsl` 通配，新增文件自动进包（本轮已实测，见 §20.6）。

### 20.3 四个关键实现细节（每一条都是踩点，不是随手写的）

**① 「窗口化 UAV」—— 只让 instance count 落在 UAV 里**

`DrawInstancedIndirect` 的参数块是 4 个 uint，顺序固定为
`VertexCountPerInstance / InstanceCount / StartVertexLocation / StartInstanceLocation`（对应头文件里的 `kDrawArgsCount` / `kInstanceCountIndex`）：

- 缓冲：`ByteWidth = 16`、`Usage = DEFAULT`、`BindFlags = UNORDERED_ACCESS`、
  `MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS`；
  **两个 flag 缺一不可**：前者让 `DrawInstancedIndirect` 能读该缓冲，后者让 shader 能用
  `RWByteAddressBuffer` 写它（`ALLOW_RAW_VIEWS` 不隐含 `DRAWINDIRECT_ARGS`，反之亦然）；
- 初始数据 `{ 4, 0, 0, 0 }`：顶点数恒为 4（三角形带 quad），**只有**第 2 个 uint 每帧变；
- UAV 描述**只覆盖第 2 个 uint**：`D3D11_UAV_DIMENSION_BUFFER` +
  `Buffer.FirstElement = kInstanceCountIndex(1)` + `Buffer.NumElements = 1` + `Flags = D3D11_BUFFER_UAV_FLAG_RAW`；
  ⇒ 于是 `CullCS.hlsl` 里**地址 0 = instance count**；
  ⇒ `ClearUnorderedAccessViewUint(uav, {0,0,0,0})` 只把计数清 0，**不会碰顶点数**
  （若 UAV 覆盖整块、清整块，顶点数会被清成 0 ⇒ 画面直接全黑）。

> 这个写法抄的是 CS 自己的 `GrassBucketStore.cpp`（间接参数 + raw UAV + 清计数 + `DrawInstancedIndirect`）。
> ⚠️ **后来被 §20.12–§20.14 推翻**：`DRAWINDIRECT_ARGS` 不能与任何视图标志（`ALLOW_RAW_VIEWS` / `BUFFER_STRUCTURED`）组合，
> 计数最终改为走**独立的结构化 count 缓冲 + `CopySubresourceRegion`**。以下保留原始推理供对照。

**② `RenderVS.hlsl` 编两遍，而不是写两份文件**

`CreateShaders()` 用同一份源码编译两次：`{}`（全量路径）与 `{ {"GPUPARTICLES_VISIBLE_LIST","1"} }`（紧凑列表路径）。
唯一差别是 `SV_InstanceID` 的去向：全量路径直接索引粒子缓冲，剔除路径先查可见列表再索引。
**这么做的理由**：billboard 的数学（`GPUParticles_SampleCurve4` 取尺寸、`FrameBuffer::CameraViewProj` 投影、UV 翻转）
只存在一份，两条路径不可能算出不同观感 —— 这正是下面「开/关观感应一致」这条验收标准的实现保障。

**③ `b12` 必须在 CS 里显式绑定**

`CullCS.hlsl` 用 `FrameBuffer::CameraViewProj` 提平面，而该常量块位于 **`register(b12)`**。
`Deferred::DeferredPasses()` 只为它自己的 compute 阶段绑过 b12，**不保证**我们这会儿还能拿到，
所以 Pass 1.5 里显式 `CSSetConstantBuffers(12, 1, { *globals::game::perFrame })`；
同一个指针在 VS 侧也是这么绑的（`PLAN §15` 的老写法），与 `Deferred.cpp:308` / `GrassCollision.cpp:373` 的既有用法一致。

**④ 平面必须归一化 + 半径必须与 VS 同源（否则会「剔除掉本该看到的粒子」）**

- 共享矩阵是**行主序**、shader 里**左乘**（`FrameBuffer::GetShadowDepth` 同样处理），所以六个裁剪面是**行的和差**：
  `left = row3 + row0`、`right = row3 - row0`、`bottom = row3 + row1`、`top = row3 - row1`、`near = row2`、`far = row3 - row2`；
- 这些行组合**不是单位长**，必须 `planes[p] /= length(planes[p].xyz)` 之后再比较 ——
  否则拿「未归一化的平面值」去比「世界单位半径」会**误剔**；
- 半径与 `RenderVS.hlsl` 完全同源：
  `t = saturate(life / max(maxLife, 1e-5))`、`radius = GPUParticles_SampleCurve4(emitter.sizeKeys, t).x * particle.size * 0.5`；
- 判定是**保守版**「billboard 与视锥相交」：`for(p in 6) if (dot(planes[p], position) < -radius) return;`
  ⇒ 只要粒子中心离任一平面不超过一个半径就保留 ⇒ 不会出现「粒子刚进屏幕边缘就被切掉」的硬边。

### 20.4 四级降级（任一环缺失都不致命）

| 情况 | 行为 |
|---|---|
| 用户关掉 `FrustumCulling` | `Draw()` 走全量路径：`VSSetShader(renderVS)` + `DrawInstanced(4, activeParticles, 0, 0)` —— **A/B 对照开关** |
| `cullCS` 或 `renderVSCulled` 编译失败 | `Draw()` 走全量路径 + `logger::warn("[GPU Particles] Culling shaders failed to compile, drawing every slot instead")` ⇒ **只损失剔除，不损失画面** |
| 可见列表 / 间接参数缓冲未建（设备初始化未跑完／重建中） | 同上（`cullParticles` 为 false） |
| `renderVS` / `renderPS` / `simulateCS` 任一失败 | 维持原行为：`logger::error(...)` + 整个 feature 不画（与 §19 一致，不动） |

> 也就是说：**剔除是「锦上添花」路径**，任何一环出问题都只是退回到 §16 的画法，不会黑屏、不会崩。

### 20.5 验证记录（2026-09-30，命令 + 结果）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 着色器编译门禁（**5 项**） | `tools\cs-check-shaders.bat` | `_shader-check.log`：`RUN=2026/09/30 20:51:01`，`RENDER_VS_EXIT=0` / **`RENDER_VS_CULLED_EXIT=0`** / `RENDER_PS_EXIT=0` / `SIMULATE_CS_EXIT=0` / **`CULL_CS_EXIT=0`** ⇒ **5/5 通过**。旁证：日志里 5 条 `compilation object save succeeded`，且 `%TEMP%\gp_check_{vs,vs_culled,ps,cs,cull_cs}.bin` **5 个文件时间戳全部 20:51**（fxc 只在编译成功时才写出 .bin） |
| C++ 增量构建 | `tools\cs-build-task.bat` | 控制台输出：`TASK_BUILD_EXIT=0`，**零诊断**（零 warning / 零 error）；`build\ALL\Release\CommunityShaders.dll` = 21,329,408 B @ 20:36 |
| 完整 AIO（含 shader 拷贝） | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`；日志含 `Generating prepare_aio.stamp` + `Copying changed shaders into AIO/Shaders` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `%TEMP%\cs-build-gpuparticles-addon.log` 的 `===TREE===` 列出 **8 个路径**，含 `Shaders\GPUParticles\CullCS.hlsl`；旁证见 §20.6 的 `dir` |

> ⚠️ **不要相信脚本的返回值**：`cs-check-shaders.bat`、`cs-build-gpuparticles-addon.bat` 都以 `exit /b 0` 结尾
> （恒为 0），`cs-build-aio.bat` 的 `AIO_BUILD_EXIT` 则是**单独一行**取 `%ERRORLEVEL%`（这一处可信）。
> ⇒ 判定标准永远是**日志内容 + 产物时间戳 / 大小**（同 §16.9 的纪律），不是「返回值 0」也不是「打印了 DONE」。

> ⚠️ 仍按 §16.9 的坑操作：**两个脚本分开跑**（不要把 `cs-build-aio.bat` 与
> `cs-build-gpuparticles-addon.bat` 串成一条 `&&`，第二条会「假装跑过」）。
> 本轮还多确认了一条：**`cs-build-task.bat` 只编 DLL，不会把新 shader 拷进 AIO 树** ——
> 第一次 `dir` 时 `build\ALL\aio\Shaders\GPUParticles\` 里**没有** `CullCS.hlsl`，
> 跑完 `cs-build-aio.bat`（生成 `copy_shaders.stamp` 那一侧的拷贝动作）之后才出现。
> ⇒ **新增 shader 文件后，AIO/增量包必须重跑一次 AIO 脚本。**

### 20.6 产物核对（`dir` 实测，2026-09-30）

| 产物 | 大小 / 时间 | 说明 |
|---|---|---|
| `build\ALL\Release\CommunityShaders.dll` | 21,329,408 / 20:36 | `build\ALL\aio\SKSE\Plugins\` 那份**同大小、同时间** ⇒ 构建后拷贝到位 |
| `build\ALL\aio\Shaders\GPUParticles\CullCS.hlsl` | 4,042 / 20:44 | **新增文件已进 AIO 树**（跑 AIO 前该文件不存在） |
| `build\ALL\aio\Shaders\GPUParticles\RenderVS.hlsl` | 3,282 / 20:44 | 已含 `GPUPARTICLES_VISIBLE_LIST` 分支（旧版 2,470 B） |
| `build\ALL\aio\Shaders\GPUParticles\{GPUParticles.hlsli, RenderPS.hlsl, SimulateCS.hlsl}` | 4,791 / 2,172 / 2,640 | 本轮未改这三个文件，时间戳保持旧值属**正常**（`copy_if_different` 保留源时间戳） |
| `build\ALL\gpuparticles-addon\`（整树） | **8 文件**，合计 21,349,124 B | 5 × shader + `Shaders\Features\GPUParticles.ini` + `SKSE\Plugins\CommunityShaders.dll` + `Emitters\default.ini` |

源码侧时间戳对照（用于判断「DLL 是否已含本轮改动」）：
`CullCS.hlsl` 4,042 / 20:29、`RenderVS.hlsl` 3,282 / 20:30、`GPUParticles.h` 11,849 / 20:30、`GPUParticles.cpp` 31,535 / 20:32
⇒ 全部**早于** DLL 的 20:36 ⇒ 打出来的 DLL 已包含本轮全部改动。

### 20.7 与 §17 / §17.5 的关系（本节生效后的状态）

| §17 处 | 原条目 | 现在的状态 |
|---|---|---|
| §17.5 优化 3 | 死槽不进 VS | ✅ **本轮落地**：`CullCS.hlsl` 的 `maxLife <= 0 \|\| life >= maxLife` 判定（不再依赖「退化成零尺寸 quad」） |
| §17.5 优化 4 | 视锥剔除 + `DrawInstancedIndirect` | ✅ **本轮落地**（实现层面）；**实机收益仍待测** |
| §17.3 假设 3 | 「无剔除 + 死槽仍进 VS」 | ⏸ 仍标待证：**归因**要等实机「开 / 关 `Frustum Culling`」的 A/B 数据（实现了 ≠ 已证明它是掉帧主因） |
| §17.3 假设 1 / 2 | overdraw / 恒定满额粒子数 | ⏸ 不变（剔除**顺带**缓解第 1 条，但未验证） |
| §17.5 优化 2 | `default.ini` 的 `MaxParticles` 从 4096 下调 | 🟡 仍未做；有了剔除之后优先级降低，但仍是**零风险**的内容侧一行改动 |
| §17.5 优化 5 | 近处淡出 | ✅ 已由 §16.3 的 `SoftenNearFade` 落地（与本轮无关） |
| §17.5 优化 6 | 状态备份瘦身 | ❌ 已由 §19.5 判定不需要 |
| §17.5 优化 7 | Tracy 标记 | ✅ 且本轮**新增** `GPUParticles::Cull` pass 标记 ⇒ overlay 里能直接看到剔除这一段的耗时 |

> 上述 §17 / §17.5 / §19 的完整内容见 [性能归因](../issues/performance.md)。

### 20.8 实机验证步骤（交给用户执行，逐条回报即可）

| # | 步骤 | 期望结果 |
|---|---|---|
| 0 | 部署：把 `build\ALL\gpuparticles-addon\`（**8 文件**）覆盖进装有基础 CS 的 MO2 mod；或整树用 `build\ALL\aio\` | 日志出现 `GPUParticles.ini 1-1-0 successfully loaded`（**版本号已从 1-0-0 变化**） |
| 1 | 进游戏（跟玩家的 emitter 开着） | 粒子照旧可见；日志**零** `Failed to compile shader`，且**零** `Culling shaders failed to compile` |
| 2 | GUI：`Frustum Culling` **开 → 关** 来回切 | 开 / 关两态画面**应当一致**（剔除只减少「不可见 / 死槽」的 VS 调用，不该改变可见粒子的外观） |
| 3 | 观感硬标准 | 开态**不得**出现「粒子在屏幕边缘被切掉 / 突然少一半」—— 若出现 ⇒ 回 §20.3 ④（平面归一化 / 半径同源）排查 |
| 4 | 把相机**背对**粒子柱（粒子在身后） | 屏幕上没有粒子；fps 与「正面看」相比更好或持平（被剔掉的实例不进 VS） |
| 5 | fps 对照（沿用 §17.4 的同一场景 / 同一观察方式） | 记录 **开 / 关** 两个数值，回填 **§20.10**，并同步进 §17.5 |
| 6 | 回归：`Enabled` 关掉 | 与加剔除之前一致（不画、无报错） |

### 20.9 风险与注意点（下次改这段代码先看这里）

1. **顶点数不能被清**：间接参数块的 UAV 必须保持「**只窗口到 `InstanceCount`**」。
   若有人图省事把 UAV 改成覆盖整块、再 `ClearUnorderedAccessViewUint`，顶点数会被清成 0 ⇒ **整屏无粒子且不报错**（最难查的一类）。
2. **可见列表刻意不清零**：`CullCS` 每帧只覆盖自己写过的前 `count` 项，绘制也**只读** `instance count` 那么多项 ⇒ 无需清缓冲。
   若将来引入「按 emitter 分段」或「把列表读回 CPU」，这条前提就变了，必须重新评估。
3. **b12 只管绑、不解绑**：Pass 1.5 结束后显式解绑了 CS 的 `u0/u1`、`t0`、`b0`
   （`D3D11ScopedPostFxBackup` **不覆盖 compute 阶段**的绑定），但 `b12` 是引擎自己的 per-frame CB，
   与 `Deferred.cpp:308` 一样留在原位；若日后出现别的 compute feature 异常，先查这里。
4. **`FrustumCulling` 存在 feature 设置 JSON 里**（`NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT` 字段列表的第 2 项），
   与 emitter 的 INI **无关** —— 不要在 `default.ini` 里找它。
5. **`activeParticles` 仍是「第一个 emitter」的槽位数**（多 emitter 未做，见 §20.1）：
   本轮的剔除只作用于这一段连续槽位；将来做 per-emitter 区间时，CullCS 里的 `emitter.maxParticles`
   与可见列表的原子追加都要跟着改成「按 emitter 分组」。
6. **可见列表缓冲必须手填 descriptor，不能用 `StructuredBufferDesc<T>`**：
   `Buffer.h:123` 的 `cpu_access` 重载会产出「有 SRV、无 `D3D11_BIND_UNORDERED_ACCESS`」的 buffer，
   随后的 `CreateUAV()` 必然 `E_INVALIDARG` 并被 `DX::ThrowIfFailed` 抛成 C++ 异常 ⇒ **启动即 CTD**。
   完整复盘见 §20.11 —— 这一条已经真实发生过一次。

### 20.10 实机结果（待填）

| 场景 | `Frustum Culling` 关 | 开 | 结论 |
|---|---|---|---|
| 正面看粒子柱（同 §17.4 的场景） | —— | —— | 待测 |
| 背对粒子柱 | —— | —— | 待测 |

### 20.11 启动崩溃复盘（2026-09-30，本节第一版打进游戏后 CTD）

**现象**：`GPUParticles-AIO` 与 `GPUParticles-Addon+cs` 两个包**都进不了游戏**。
`CommunityShaders.log` 停在 HDR 渲染目标重建那一段，**没有** `Validating GPU Particles`、
更没有 `[GPU Particles] Loaded 1 emitter(s)` ⇒ 崩在 `SetupResources()` 阶段，
既不是 emitter 加载、也不是绘制阶段的问题。

**根因**：`visibleListBuffer` 的 descriptor 当时写成了

```cpp
D3D11_BUFFER_DESC visibleDesc = StructuredBufferDesc<uint32_t>(kMaxParticles, true);
```

`kMaxParticles` 是 `uint32_t`，两个同名重载里**精确匹配**的是 `Buffer.h:123` 那个
（`StructuredBufferDesc(UINT a_count, bool cpu_access)`）。而它：

- `cpu_access = true` ⇒ `Usage = D3D11_USAGE_DYNAMIC`、`BindFlags = D3D11_BIND_SHADER_RESOURCE`；
  只有 `if (!cpu_access)` 成立时才补 `D3D11_BIND_UNORDERED_ACCESS`；
- ⇒ 这个 buffer **没有 UAV bind flag**，随后 `CreateUAV()` 必然返回 `E_INVALIDARG`；
- `Buffer.h` 的 `CreateUAV()` 用 `DX::ThrowIfFailed` ⇒ **抛 C++ 异常**；
- 异常从 `GPUParticles::SetupResources()` 一路冒到 `State::Setup()`，无人 catch ⇒ **启动即 CTD**。

两个包内是同一份 DLL，所以症状完全一致。

> 这个重载的**两条路都是坏的**：`cpu_access = true` 丢 UAV flag；
> 传 `cpu_access = false` 虽然加上了 UAV，却把 `CPUAccessFlags = D3D11_CPU_ACCESS_WRITE`
> 无条件写在 `Usage = D3D11_USAGE_DEFAULT` 上（**非法组合**）⇒ 连 buffer 都创建不出来。
> 这正是 §10.2 那条「不要用 `Buffer.h` 的 `StructuredBufferDesc`」警告的实例化。

**修复**：手填 descriptor，与同文件 `CreateParticleBuffer()` 同形（`GPUParticles.cpp` 的
`CreateCullingResources()` 内）：

```cpp
D3D11_BUFFER_DESC visibleDesc{};
visibleDesc.Usage = D3D11_USAGE_DEFAULT;
visibleDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
visibleDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
visibleDesc.StructureByteStride = sizeof(uint32_t);
visibleDesc.ByteWidth = static_cast<UINT>(sizeof(uint32_t) * kMaxParticles);
```

间接参数 buffer（`argsDesc`）本来就是**手填**的、与
`GrassOptimizations/GrassBucketStore.cpp:779-796` 同款（`DEFAULT` + `UNORDERED_ACCESS` +
`DRAWINDIRECT_ARGS | BUFFER_ALLOW_RAW_VIEWS`，UAV 用 `R32_TYPELESS` + `FLAG_RAW` 窗口到
`kInstanceCountIndex`），无需改动；`CreateSRV` / `CreateUAV` 的两段 view desc 也保持不变。

**重跑验证（2026-09-30 21:36 ~ 22:00，全部通过）**：

| 步骤 | 命令 | 结果 |
|---|---|---|
| shader 语法 | `tools\cs-check-shaders.bat` | 5/5 `EXIT=0`（含新增的 culled VS 变体与 `CullCS`） |
| 任务增量编译 | `tools\cs-build-task.bat` | `TASK_BUILD_EXIT=0`，`GPUParticles.cpp` 已重编、DLL 已拷回 AIO 树 |
| AIO 树刷新 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`，`prepare_aio.stamp` 已生成 |
| 增量包重出 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`，8 文件（含 `CullCS.hlsl`） |

产物一致性：`build\ALL\Release` / `build\ALL\aio` / `build\ALL\gpuparticles-addon` 三处的
`CommunityShaders.dll` **同为 21:37:24 / 21,329,408 B**；两个 `GPUParticles.ini` 均为 `1-1-0`。

**脚本踩坑（补 §20.5，这次新增两条）**：

1. `tools\cs-build-aio.bat` 与 `cs-build-task.bat` 内部会 `cd /d` 到 `CommunityShaders`，
   串联下一个脚本时**必须给绝对路径**，否则相对路径在切目录后失效（这次就踩到：
   `cs-build-gpuparticles-addon.bat` 报了「不是内部或外部命令」，增量包仍是上一轮的旧产物）。
2. **不要用外层 `> 日志 2>&1` 重定向这两个脚本**：脚本自己会写同名日志文件，
   外层占用会让脚本内部的 `echo ... > "%LOG%"` 报「另一个程序正在使用此文件」，
   看起来像构建失败，实际只是重定向冲突。（2026-10-02 更新：`cs-build-task.bat` 已改成只打控制台、不再写日志文件，此条现在只对仍写日志的 `cs-build-aio.bat` / `cs-build-gpuparticles-addon.bat` 成立。）

### 20.12 第二次崩溃复盘（args 缓冲 E_INVALIDARG，2026-09-30）

**现象**：修掉 §20.11 后仍崩；加 try/catch 后日志打出 `Culling resources failed (Failure with HRESULT of 80070057)`，且在 `visible list ready` 之后、`args ready` 之前失败。

**根因**：`indirectArgsBuffer` 用了 `DRAWINDIRECT_ARGS | BUFFER_ALLOW_RAW_VIEWS` 并建了 `FLAG_RAW` 裸 UAV。`DRAWINDIRECT_ARGS` 不能与裸/结构化视图标志混用，该组合在驱动上返回 `E_INVALIDARG`。CS 自家 `GrassBucketStore.cpp:781` 用同一组合，但它用 `if (FAILED(...))` 静默降级，从没暴露。

> `DrawInstancedIndirect` 的参数缓冲 `MiscFlags` 只能写 `DRAWINDIRECT_ARGS`，不能在上面建 raw/structured UAV。

**修复（标准套路）**：GPU 写计数改走可见列表的 hidden counter —— `visibleListBuffer` UAV 加 `D3D11_BUFFER_UAV_FLAG_COUNTER`；`CullCS.hlsl` 删 `RWByteAddressBuffer GPUParticles_DrawArgs`，改用 `uint idx = GPUParticles_VisibleList.IncrementCounter()`；`Draw()` 每帧 `ClearUnorderedAccessViewUint(visibleListUAV, 0)` 归零 counter，`Dispatch` 后 `CopyStructureCount(argsBuffer, 4, visibleListUAV)` 把计数拷进 instance count 槽；`indirectArgsBuffer` 只留 `DRAWINDIRECT_ARGS`、不再建 UAV。

> 途中验证：`RWBuffer<uint>`（类型化 UAV）没有 `InterlockedAdd`（fxc X3088），原子自增只在 `RWByteAddressBuffer`/`RWStructuredBuffer` 上 —— 所以必须用 `IncrementCounter`（结构化）。

**验证（22:55）**：task/aio/增量包全绿；`CullCS.hlsl` fxc `EXIT=0`；DLL `22:55:00 / 21,331,456 B`。实机待回报。

**遗留**：诊断用四条 `logger::info` 与 `CreateCullingResources` 外层 try/catch 还在；try/catch 保留（剔除失败应降级不崩），四条 info 待实机确认后删。

### 20.13 第三次修正：真正的根因与最终修复（2026-09-30 深夜）

**纠正 §20.12**：§20.12 的「CopyStructureCount + IncrementCounter」方案**被推翻**——实机跑出「全屏粒子不可见 + 偶尔一个占满屏幕的巨大粒子」，那套 hidden counter 方案在本机不可靠（`ClearUnorderedAccessViewUint` 对 counter 的复位行为 MSDN 无记载）。

**真正根因**：`DRAWINDIRECT_ARGS` 不能与 `BUFFER_ALLOW_RAW_VIEWS` 组合，但**可以和 `BUFFER_STRUCTURED` 组合**。最初崩溃就是因为 args 缓冲用了 `DRAWINDIRECT_ARGS | ALLOW_RAW_VIEWS` + 裸 UAV → `E_INVALIDARG`。

**最终修复（最小改动：裸 → 结构化）**：
- `argsDesc.MiscFlags = DRAWINDIRECT_ARGS | BUFFER_STRUCTURED`，`StructureByteStride = 4`；
- args UAV 用结构化视图（`UNKNOWN`），窗口到 `FirstElement = kInstanceCountIndex`；
- `CullCS.hlsl`：`RWStructuredBuffer<uint> GPUParticles_DrawArgs : register(u0)`，原子自增用内建函数形式 `InterlockedAdd(GPUParticles_DrawArgs[0], 1u, visibleIndex)`；
- 每帧 `ClearUnorderedAccessViewUint(argsUAV, 0)` 只清窗口内的 instance count（顶点数不动）。

**踩坑补充**：`RWBuffer<uint>` 无 `InterlockedAdd`；`RWStructuredBuffer` 无 `.InterlockedAdd()` **方法**（fxc X3088），要用 `InterlockedAdd(buf[i], …)` 内建函数；原子自增只在 `RWByteAddressBuffer`/`RWStructuredBuffer` 上。

**验证（23:35）**：fxc `EXIT=0`；task/aio/增量包全绿；DLL `23:35:35 / 21,331,968 B`。实机待回报。

### 20.14 第四次修正：DRAWINDIRECT_ARGS 不能配任何视图标志（2026-10-01 00:05）

**纠正 §20.13**：`BUFFER_STRUCTURED` 组合也报 `E_INVALIDARG`。结论：`DRAWINDIRECT_ARGS` **既不能配 `ALLOW_RAW_VIEWS` 也不能配 `BUFFER_STRUCTURED`**，args 缓冲只能写 `DRAWINDIRECT_ARGS` 一个标志、不能带任何 UAV。

**最终修复**：计数放到**独立的普通结构化缓冲**（1 个 uint），再 `CopySubresourceRegion` 拷进 args 缓冲的 instance count 槽：
- 新增 `countBuffer`：`STRUCTURED`、`StructureByteStride=4`、`ByteWidth=4`、`BIND_UNORDERED_ACCESS`，建 1 元素结构化 UAV；
- `CullCS.hlsl`：`RWStructuredBuffer<uint> GPUParticles_Counter : register(u0)`，`InterlockedAdd(GPUParticles_Counter[0], 1u, visibleIndex)`；可见列表回到 `u1`；
- `Draw()`：`ClearUnorderedAccessViewUint(countBuffer->uav, 0)` 每帧归零 → bind `{count, visibleList}` → dispatch → `CopySubresourceRegion(argsBuffer, 0, 4, 0,0, countBuffer, 0, &box)`（`box.right=4`）把计数拷进 instance count 槽（顶点数 4 不动）。

**彻底避开**：hidden counter（`ClearUnorderedAccessViewUint` 复位行为文档无记载）和 `DRAWINDIRECT_ARGS` 的组合坑。

**验证（00:05）**：fxc `EXIT=0`；task/aio/增量包全绿；DLL `00:05:13 / 21,332,480 B`。实机待回报。

### 20.15 恢复启用与按发射器剔除（2026-10-18）

**背景**：2026-10-01 曾以「引擎已剪裁屏幕外粒子、CullCS 重复劳动」为由把整块剔除注释停用
（见 [issues/camera-space-saga.md §24](../issues/camera-space-saga.md)）。2026-10-18 定位到「粒子相对地形漂移」
的真正根因是粒子 pass 自设全屏视口（[§40](../issues/camera-space-saga.md)），剔除本身没有被证伪；
现恢复启用，并补齐停用期间新增的两件事（多发射器、自包含矩阵）。

| 项 | 恢复 / 改动 |
|---|---|
| 视口 | `Draw()` 用 `RSGetViewports` 继承引擎当前视口；CullCS 不依赖视口，视口修复只影响绘制侧 |
| 多发射器 | 停用期间 `Draw()` 已改成逐发射器循环，所以剔除也改成**每发射器一次**：`ClearUnorderedAccessViewUint` → `Dispatch(ceil(quota/64))` → `CopySubresourceRegion` 拷 instance count，全部在该发射器 draw 之前 |
| CullCS | 线程 id 是**局部 slot**：读写粒子缓冲与可见列表都用 `emitter.slotBase + localSlot`；列表写**全局 slot** |
| RenderVS | culled 变体改为 `slotIndex = VisibleList[instanceID]`。原写法先 `slotBase + instanceID` 再查表，会让列表被二次偏移（恢复时必须改） |
| b12 | CullCS 不再读 `register(b12)`：相机位置与矩阵全部来自 b0 / b1，Pass 不再绑 b12 |
| 矩阵选择 | 平面矩阵跟随 `GPUPARTICLES_FLAG_TERRAIN_VIEWPROJ`，与 VS 用同一表达式（否则探针模式下会误剔） |
| 面板 | 恢复 `Frustum Culling` 开关；新增 `Visible after cull` 读数（各发射器之和，仅面板打开 / 诊断帧回读） |

**验证（2026-10-18）**：`tools\cs-check-shaders.bat` 8/8 `EXIT=0`（含 `RENDER_VS_CULLED_EXIT` / `CULL_CS_EXIT`）；
C++ 增量构建见本轮 `TASK_BUILD_EXIT`。实机待验：开 / 关观感一致、背对粒子柱无粒子、`Visible after cull`
随观察方向变化、fps A/B（回填 §20.10）。

> ⚠️ **本节在实机后被 §20.16 推翻**：开启剔除没有收益，且出现未解释的 profiler 现象，已再次停用。

### 20.16 再次停用：本项目不需要额外剔除（2026-10-18 实机）

**现象（用户实机，开启 `Frustum Culling` 后）**：

1. 无论开关，背后 / 屏幕外的粒子都已经不再被绘制 —— 引擎 / CS 自己的可见性剔除与硬件深度测试已经接管了可见性，
   粒子 pass 看到的「看不见的槽位」本来就不产生可见贡献；
2. overlay 里 `Upscaling::EncodeTexture` 的耗时**像是累积的**（不是单帧读数），关闭 `Frustum Culling` 后不再出现。
   具体机制未确认。最可能的解释：逐发射器的 cull 是一个**额外的 compute pass**，GPU 时间戳边界随之移动，
   剔除的 GPU 时间被记到紧随其后的 upscaling pass 上，于是看起来像 `EncodeTexture` 在累积；
   另一种可能是 profiler 的 pass 计时与逐发射器 `BeginPass/EndPass` 或间接绘制交互。
   两种都未证实，但**不打算为了一项没有收益的优化去排查它**。

**结论**：本项目**不需要自建视锥剔除**。引擎 / CS 的剔除 + 硬件深度测试已经覆盖；`CullCS` 只增加
两份运行时 shader 编译、三份缓冲和一次逐发射器 dispatch，收益为 0。

**处置（2026-10-18）**：

| 位置 | 处理 |
|---|---|
| `CreateShaders()` | 不编译 culled VS 变体与 `CullCS.hlsl`；两行保留注释 |
| `SetupResources()` / 容量重建 | 不创建 `visibleListBuffer` / `indirectArgsBuffer` / `countBuffer` / `countStagingBuffer` |
| `Draw()` | 恒走全量 `DrawInstanced(4, quota, 0, 0)`；逐发射器剔除 pass 用 `#if 0` 整块保留（含拍平后的计数拷贝与回读） |
| 渲染段 | 恒绑全量 VS；culled VS + 可见列表 SRV 绑定保留注释 |
| 面板 | `Frustum Culling` 开关与 `Visible after cull` 行注释 |
| `Settings::FrustumCulling` | 字段保留以维持旧设置文件往返，**默认改为 `false`**，代码不再读取 |

**恢复方法**：反向操作上表；`Draw()` 里删除 `#if 0 / #endif`、重新加回 `cullParticles` 门控，
并确认 `CullCS.hlsl` / `RenderVS.hlsl` 的可见列表变体已随数据包更新。

**验证（2026-10-18）**：C++ 增量构建 `TASK_BUILD_EXIT=0`、零诊断。运行时只编译 5 个着色器
（`RenderVS` / `RenderPS` / `RenderPS` premultiplied 变体 / `SimulateCS` / `EmitCS`），不再编译 culled VS 变体与
`CullCS.hlsl`；`tools\cs-check-shaders.bat` 仍会检查这两个文件，因为它们作为恢复用的源码保留在数据包里。
日志不会再出现 `Culling: ...` 字样。
