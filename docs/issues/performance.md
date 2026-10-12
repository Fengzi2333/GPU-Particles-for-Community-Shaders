# 性能归因与修复

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「装了 GPUParticles 后 57 → 13 fps」的完整归因链：从现象、假设、归因实验，
> 到最终锁定「CS 每帧调 `Reset()` ⇒ 每帧重建 1 MiB buffer + 重编译 3 个 shader」。
> 原出处：`PLAN.md` §17、§19（本次整理**原样搬移**，仅调整标题层级）。
> 相关设计：[MVP 蓝图](../design/mvp-blueprint.md) · [视锥剔除](../design/culling-indirect.md) · [外观功能](../design/appearance-features.md)

---

## 17. 性能问题记录与优化路线（待优化，2026-09-29）

> 用户要求：**先把问题记下来，最后统一优化**。本章只做**归因与验证设计**，暂不做优化实现。
>
> ⚠️ **本章已被 §19 更新（2026-09-30）**：根因已定位为「每帧 `Reset()` 重建 + 重编译 shader」，
> §17.2 / §17.3 / §17.5 的部分判断已更正或重新定级，见 **§19.5**。阅读本章请与 §19 合看。

### 17.1 现象与基线

| 场景 | 配置 | 帧率 |
|---|---|---|
| 主菜单（开始界面） | 仅基础 CS | **58 fps** |
| 主菜单（开始界面） | 基础 CS + `GPUParticles-Addon` | **17 fps** |

- 跌幅约 **−70%**（每帧 17.2 ms → 58.8 ms，**净增约 41 ms**）。
- 主菜单场景本身很轻，**净增 41 ms 与场景复杂度无关** ⇒ 指向「固定开销」或「与场景无关的填充量」。

### 17.2 已核实的事实（先纠正两个误判）

| 疑点 | 核实结果 | 依据 |
|---|---|---|
| 「每帧重建 buffer」 | ✅ **成立（§19 更正）** | ❌ 原判断有误：前提「`SetupResources()` 只在设备初始化调用一次」不成立 —— CS 每帧经 `Present` hook 调 `State::Reset()` → `GPUParticles::Reset()` → `SetupResources()`，**每帧重建** buffer 并**重编译 3 个 shader**（见 §19）。每帧只 `emitterCB->Update()` / `perFrameCB->Update()` 的部分仍成立 |
| 「每帧全量发射」 | ✅ **成立** | `SpawnRate` 已解析但**未参与模拟**；`SimulateCS` 的规则是「`life >= maxLife` 就地重生」⇒ **恒有 `maxParticles`（默认 4096）个活粒子**，`SpawnRate = 256/s` 完全没生效 |
| 每帧 compute | 是，但很小 | `Dispatch((4096+63)/64, 1, 1)` = **64 组** × 64 线程，读写 1 MiB buffer |
| 每帧 draw | 是，且含死槽 | `DrawInstanced(4, 4096)` = **16384 顶点**；`maxLife == 0` 的死槽虽被压成退化 quad，**仍进 VS** |
| 视锥剔除 | ❌ 未做 | §5.8 的 Culling CS 尚未实现 ⇒ 视锥外的粒子照样全量进 VS |

### 17.3 归因假设（按可能性排序）

| # | 假设 | 为什么怀疑 | 快速验证 |
|---|---|---|---|
| 1 | **像素填充率（overdraw）** | `MaxParticles = 4096` + `SizeStart = 24`（世界单位）+ `FollowOffsetZ = 64`（粒子贴在玩家身前 64 单位，屏幕占比极大）；additive 混合是 read-modify-write，**同一像素被重复着色数百次** | 把 `MaxParticles` 4096 → 64，或 `SizeStart` 24 → 2 |
| 2 | **恒定满额粒子数（`SpawnRate` 未生效）** | 见 §17.2：粒子数被打满到 4096，而非按 `SpawnRate` 收敛的稳态 ⇒ 把假设 1 的后果**放大 16 倍** | 与假设 1 同一实验（降 `MaxParticles`） |
| 3 | **无剔除 + 死槽仍进 VS** | 视锥外与退化 quad 也走 VS；相对填充率通常次要，但补起来是 0 成本 | Tracy / 对比 draw 前后耗时 |
| 4 | **每帧状态备份与 RTV 切换** | `D3D11ScopedPostFxBackup` 每帧 Save/Restore + `OMSetRenderTargets` 切到 `kMAIN` 再切回；Skyrim 的 deferred 状态机可能因此触发昂贵重建 | 菜单里 `Enabled = false` ⇒ 若**回不到 58 fps**，说明有常驻开销 |
| 5 | 每帧两次 `profiler->BeginPass/EndPass` | Tracy 关闭时开销很小 | 同假设 4（`Enabled = false` 实验可一并排除） |

### 17.4 归因实验（实机执行，回报结果）

> 三个实验互相独立，**一次只改一件事**，每步记录帧率。
> 实验 B / C 改的是 ini，可用菜单里的 **"Reload Emitters"** 热重载，**不必重启游戏**。

| 实验 | 改什么 | 判定 |
|---|---|---|
| **A** | 设置菜单里把 `GPU Particles` 关掉（`Enabled = false`） | 回到 **58 fps** ⇒ 开销全在粒子本身；**回不去** ⇒ 存在常驻开销（假设 4 / 5） |
| **B** | `Emitters\default.ini` 的 `MaxParticles`: `4096` → `64` | 接近 58 fps ⇒ **主因是粒子数量 / 填充率**（假设 1+2 成立） |
| **C** | `[Appearance] SizeStart`: `24.0` → `2.0`（`MaxParticles` 改回 4096） | 接近 58 fps ⇒ **主因是 overdraw**（假设 1 成立） |

B / C 组合判定：

| B | C | 结论 | 优先修什么 |
|---|---|---|---|
| 恢复 | 恢复 | 填充率主导 | 降尺寸上限 + 落地 `SpawnRate` + 剔除 |
| 恢复 | 未恢复 | 粒子**数量**（VS / 模拟侧）主导 | `SpawnRate` + 剔除 + 死槽不 draw |
| 未恢复 | 恢复 | 尺寸（overdraw）主导 | 尺寸上限 + 近处淡出 |
| 未恢复 | 未恢复 | 回到实验 A 的结论 | 查常驻开销（状态备份 / RTV 切换 / shader 残留） |

### 17.5 优化路线（归因之后，按预计收益排序）

> ⚠️ **本清单已被 §19 修正**：第 6 项（状态备份瘦身）**不需要做**；本列表**未**包含真正的根因
> —— 帧率暴跌（56-57 → 13-14）来自 `GPUParticles::Reset()` 每帧重建资源 + 重编译 shader，
> 修复见 **§19.6**，编译通过见 **§19.9**，实机实测数据见 **§19.11**。
> 下面 1-5、7 项仍是**修复根因之后**的「继续提性能」路线，不是本次掉帧的原因。

**实测记录（2026-09-30，按 §17.6 记录纪律）**

| 场景 | fps | 说明 |
|---|---|---|
| 基线（未挂本 feature 时的参考值） | 56-57 | —— |
| 修复前（`Enabled = true`） | 13-14 | 每帧 `Reset()` 重建资源 + 重编译 3 个 shader（§19.4 实验 C） |
| 修复后（`Enabled = true`） | **55-56** | §19.6 三处改动；日志零 `Failed to compile shader` |

> 净损耗 ~1-2 fps 属「渲染 4096 粒子 + 逐帧模拟」的正常开销；完整证据见 **§19.11**。

1. **`SpawnRate` 落地** —— 让粒子数按「每秒 256 个」稳态运行，而不是恒定 4096。
   要点：按 `SpawnRate * deltaTime` 决定本帧发射数，与「死亡即重发」解耦（需 dead list 或独立计数）。
2. **`MaxParticles` 默认值下调** —— `default.ini` 从 4096 降到 512~1024；上限交给内容作者按需调。
3. **死槽不进 VS** —— 死槽 `size = 0` 仍占一个 instance。改为紧凑 `visibleList`（与 §5.8 合并做）。
4. **视锥剔除（§5.8）** —— Culling CS + `DrawInstancedIndirect`，顺带解决第 3 条。
5. **近处淡出**（§16.3 的 `softenNearFade`）—— 顺带缓解「粒子贴脸」造成的极端 overdraw。
6. **状态备份瘦身** —— 若实验 A 证明有常驻开销，缩小备份范围（只存 OM + 我们要碰的槽位）。
7. **度量基建** —— 用 Tracy（`profiler->BeginPass/EndPass` 已在用）标记 `GPUParticles::Simulate` /
   `GPUParticles::Render`，把两段耗时与总帧时间对上。

### 17.6 记录纪律

- 每次优化前后都记 **fps + 改动项**，补进 §17.5；
- **不要**在缺少归因数据时先动手优化 —— 三个假设的修法完全不同，猜错等于白做。

---

## 19. 性能根因定位与修复：每帧 `Reset()` 重建资源 + 重编译 shader（2026-09-30）

> 本章是 §17「性能问题记录与优化路线」的**归因终点**。结论：**§17.3 假设 4（常驻开销）方向命中，
> 但具体归因需改写** —— 根因不是绘制状态备份 / RTV 切换，而是 **CS 每帧调用 `Reset()`**；
> §17.2 的「每帧重建 buffer ❌ 不成立」**判断有误，已更正**（见 §19.5）。

### 19.1 结论

`GPUParticles::Reset()` 被 **CS 每帧**调用（`IDXGISwapChain::Present` hook → `State::Reset()`），
而它被实现成「销毁全部 GPU 资源 → `SetupResources()`」⇒ **每帧**重建 1 MiB 粒子 buffer，
并**重新编译 3 个 HLSL shader**。`Util::CompileShader` **无任何内存缓存**，每次都是完整的
`D3DCompileFromFile`（CPU 重活，几十 ms 级）⇒ 帧率 56-57 → 13-14。

### 19.2 调用链（逐环已核对源码）

| 层 | 位置 | 行为 |
|---|---|---|
| 每帧入口 | `Hooks.cpp:385`（`IDXGISwapChain::Present` thunk） | `globals::state->Reset();` ⇒ **每个 Present 一次** |
| 派发 | `State.cpp:237`（`State::Reset()`） | `Feature::ForEachLoadedFeature("Reset", [](Feature* f) { f->Reset(); })` |
| 本 feature | `GPUParticles.cpp:367`（`Reset()`） | `particleBuffer` / `emitterCB` / `perFrameCB` `.reset()`；`additiveBlendState` / `particleTexture` 置空；再 `SetupResources()` |
| 重建 | `GPUParticles.cpp:339`（`SetupResources()`） | `CreateParticleBuffer()` + `CreateShaders()` + 2× `ConstantBuffer` + `CreateBlendState` + `LoadEmitterTexture()` |
| 重建细节 | `GPUParticles.cpp:392`（`CreateParticleBuffer()`） | 每帧新建 1 MiB structured buffer + `memset` 初始化 + `CreateSRV` + `CreateUAV` |
| 编译 | `GPUParticles.cpp:430`（`CreateShaders()`） | `Util::CompileShader(...)` ×3（VS / PS / CS） |
| 编译实现 | `Utils/D3D.cpp:144`（函数体 213 行） | `D3DCompileFromFile(...)` —— **无缓存，每次完整编译** |

**正确时机对照**：`SetupResources()` 只应在**设备初始化**时调用一次 ——
即 `State::Setup()`（`State.cpp:280`）里的 `ForEachLoadedFeature("SetupResources", ...)`（`State.cpp:294`）。

**CS 对 `Reset()` 的语义**：`State::Reset()` 的文档写明是 **per-frame state**（`State.cpp:225-232`）；
`Feature.h:170` 的 `Reset()` 注释是 "Releases and recreates **transient** state"。CS 上游各 feature 的
`Reset()` 实现都是**轻量**的（重置计数 / 清队列），**没有任何一个**在 `Reset()` 里重建 buffer 或编译 shader。

### 19.3 日志铁证（用户实机，2026-09-30）

撤掉 GPUParticles 的 shader 源码后，`CommunityShaders.log` 出现**每 ~18 ms 重复一遍**的 4 条错误：

```
[12:58:23.806] [E] Failed to compile shader; Data\Shaders\GPUParticles\RenderVS.hlsl does not exist
[12:58:23.806] [E] Failed to compile shader; Data\Shaders\GPUParticles\RenderPS.hlsl does not exist
[12:58:23.806] [E] Failed to compile shader; Data\Shaders\GPUParticles\SimulateCS.hlsl does not exist
[12:58:23.806] [E] [GPU Particles] One or more shaders failed to compile, the feature will not draw
[12:58:23.824] （同样 4 条，18 ms 后又是一遍，持续刷屏……）
```

- 18 ms ≈ 57 fps 的帧间隔 ⇒ **每帧一次**；
- 前 3 条来自 `Utils/D3D.cpp:208-211` 的 `exists()` 前置检查；
- 第 4 条来自 `GPUParticles.cpp:436-437`（`CreateShaders()` 末尾的失败日志）；
- ⇒ **`CreateShaders()` 正在每帧被调用**，`Reset()` 每帧重建 = 铁证。

> 同段日志仍有 `GPUParticles.ini 1-0-0 successfully loaded`（feature 设置 ini 仍在，
> 路径 `Data\Shaders\Features\GPUParticles.ini`，见 `Feature.cpp:61`）。
> 关键证据是上面 4 条**每帧**重复的错误，与 ini 加载与否无关。

### 19.4 三个实验的复核

| 实验 | 操作 | 结果 | 与根因的吻合 |
|---|---|---|---|
| 1 | 撤掉 GPUParticles 的 shader 资源（`Shaders\GPUParticles`） | **57-58 fps** | `Reset()` 仍每帧跑，但 `CompileShader` 在 `exists()` 处**立刻失败返回** ⇒ 只剩 1 MiB buffer 重建（开销小到测不出） |
| 2 | GUI 取消勾选 `Enabled` | overlay 里 `Simulate` / `Render` 消失、**`Other` 不变**、帧率仍低 | `Draw()` 的 `if (!loaded \|\| !settings.Enabled \|\| emitters.empty()) return`（`GPUParticles.cpp:445`）只跳过**绘制**；`State::Reset()` 不检查 `Enabled`，**每帧照样重建 + 编译** |
| 3 | 用**不含** GPUParticles 代码的同版 DLL | 56-57 fps | 无该 feature ⇒ `Reset()` 派发为空，无此开销 |

实验 2 是**闭合式**实验：它一次性关掉了几乎全部绘制路径（模拟 CS、渲染 VS/PS、RTV 切换、状态备份、overdraw），
结果仍回不到基线 ⇒ 开销必然落在**与绘制无关的每帧路径**上，即 `Reset()`。

### 19.5 §17 的更正

| §17 处 | 原文 | 更正 |
|---|---|---|
| §17.2 表 | 「每帧重建 buffer」❌ **不成立** | ✅ **成立**：原判断基于「`particleBuffer` 只在 `SetupResources()` 创建一次」这一**错误前提** —— `Reset()` 每帧调 `SetupResources()`，故**每帧重建**（见 §19.2） |
| §17.3 假设 1 | 像素填充率（overdraw） | ⏸ **未证实、也未被否定**：属**绘制侧**开销，被本次编译开销**掩盖**；修完 `Reset()` 后若仍低于基线，再按 §17.5 验证 |
| §17.3 假设 2 | 恒定满额粒子数（`SpawnRate` 未生效） | ⏸ 同上（模拟 / 绘制侧，非本次根因） |
| §17.3 假设 3 | 无剔除 + 死槽仍进 VS | ⏸ 同上（绘制侧） |
| §17.3 假设 4 | 每帧状态备份与 RTV 切换 | ❌ **排除**：实验 2 关绘制后 `Other` 不变、帧率不恢复；`D3D11ScopedPostFxBackup` 已正确保存 / 恢复 depth-stencil 与 blend |
| §17.3 假设 5 | 每帧两次 `BeginPass` / `EndPass` | ❌ **排除**：Tracy 关闭时开销可忽略，且与 ≥40 ms 量级不符 |
| §17.4 实验 A | 「`Enabled = false` 回不到 58 ⇒ 常驻开销」 | ✅ 判定命中（属「回不去」分支）；当时归因到「状态备份 / shader 残留」，实为 **`Reset()` 每帧重编译** |
| §17.5 优化 6 | 「状态备份瘦身」 | ❌ 不需要（假设 4 已排除）；优先做 §19.6 的修复 |
| §17.5 优化 7 | 「Tracy 标记 `Simulate` / `Render`」 | ✅ 仍值得做，但**不足以**定位本 bug —— 开销在 `Reset()`（`Present` hook）里，不在 `Simulate` / `Render` 内 |

> 注：`GPUParticles::Draw()` 内确有 `profiler->BeginPass/EndPass("GPUParticles::Simulate"/"::Render")` 标记，
> 所以 overlay 里这两项消失 = `Draw()` 提前返回；但它们**从来不是**掉帧主因。

### 19.6 修复（最小改动）

**核心：`GPUParticles::Reset()` 改为空实现。**

理由：本 feature 的资源（粒子 buffer / 常量缓冲 / 混合状态 / 贴图 / shader）**全部固定大小、
与分辨率无关**，只需在设备初始化时由 `SetupResources()` 建一次；唯一的每帧状态是 `frameIndex`
（单调递增，用于给 CS 的 RNG 提供帧种子，**不需要重置**）。

```cpp
// src/Features/GPUParticles.cpp —— Reset()
void GPUParticles::Reset()
{
    // State::Reset() 每帧经 Present hook 调用所有 loaded feature 的 Reset()。
    // 本 feature 没有「与分辨率相关」或需要每帧重建的临时资源：粒子 buffer、
    // 常量缓冲、混合状态、贴图与 shader 都是固定大小，已在 SetupResources()
    // （设备初始化，State::Setup() → ForEachLoadedFeature("SetupResources")）建好。
    // 原先在此重建它们、并每次重编译 3 个 HLSL shader，正是掉帧的根因。
}
```

**次要（推荐）：`ClearShaderCache()` 改惰性。** `GPUParticles.cpp:377` 的 `ClearShaderCache()`
也直接 `CreateShaders()`（立即编译），与 CS 其余 feature「置空指针、下次用到时惰性编译」的约定不一致。
改为只置空，并在 `Draw()` 资源检查前惰性补编译：

```cpp
void GPUParticles::ClearShaderCache()
{
    renderVS = nullptr;
    renderPS = nullptr;
    simulateCS = nullptr;
}
```

```cpp
// Draw() 里，在既有资源检查之前惰性补编译
if (!renderVS || !renderPS || !simulateCS)
    CreateShaders();
```

> 注意：`ClearShaderCache()` **不是**本次掉帧的原因（它只在用户点「清缓存」或文件监视器命中时触发，
> 非每帧）；此条属顺手对齐约定。

### 19.7 验证计划

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 重新编译 `CommunityShaders.dll`（`tools\cs-build-aio.bat`），恢复 `Shaders\Features\GPUParticles.ini` 与 `Shaders\GPUParticles\` | ✅ **通过**（增量编译零诊断，见 §19.9）；打包请走 `tools\cs-build-aio.bat` |
| 2 | 进游戏（`Enabled = true`），与基线对比帧率 | ✅ **55-56 fps**（基线 56-57，净损耗 ~1-2 fps 属正常），粒子正常显示 —— 见 §19.11 |
| 3 | 查 `CommunityShaders.log` | ✅ **零** `Failed to compile shader`（`findstr` 计数 = 0；GPUParticles 仅 4 条良性日志）—— 见 §19.11 |
| 4 | GUI 开 / 关 `Enabled` | ✅ 用户已实测开/关对照，均正常（`Reset()` 不再做重活） |
| 5 | 记录实测 fps + 改动项 | ✅ 已补进 §17.5 与 §19.11 |

### 19.8 教训

- **「每帧回调」必须逐帧审计**：CS 的生命周期里，`Reset()` 挂在 `Present`（每帧），`SetupResources()`
  挂在设备初始化（一次）。把一次性工作写进每帧钩子 = 灾难。
- **代码里写了「只在 X 时调用一次」的注释，不等于调用方真的只调一次** —— 必须**追到调用点**
  （本次追到 `Hooks.cpp:385` 的 `Present` thunk）。
- **验证设计要能区分「绘制侧」与「非绘制侧」开销**：`Enabled = false` 这种**闭合式**实验
  （关掉全部绘制路径）一旦「回不去」，就把嫌疑直接指向非绘制路径 —— 这是本次定位的关键一步。
- **昂贵 CPU 操作（HLSL 编译）绝不能出现在每帧路径**：`Util::CompileShader` 无缓存，
  调用点必须自己保证「只编译一次」。
- **命名与语义要一致**：CS 里 `Reset()` = 「每帧 / 临时状态」，`SetupResources()` = 「设备资源（一次）」。
  把资源重建放进前者，是语义错配。

### 19.9 编译验证结果（2026-09-30）

| 项 | 值 |
|---|---|
| 命令 | `tools\cs-build-task.bat`（= `cmake --build build\ALL --config Release --target CommunityShaders`） |
| 输出 | 控制台（脚本不再写日志文件） |
| 结果 | `TASK_BUILD_EXIT=0` |
| 诊断 | `GPUParticles.cpp` 编译**零 warning / 零 error** |
| 产物 | `build\ALL\Release\CommunityShaders.dll`（21,324,288 B，已由构建后步骤复制到 `build\ALL\aio\SKSE\Plugins\`，两者大小一致） |

改动文件（本任务唯一改动的源码文件）：`src/Features/GPUParticles.cpp`

- `Reset()`：原本 `particleBuffer.reset(); SetupResources();` ⇒ 现在**空实现**（保留解释性注释）；
- `ClearShaderCache()`：原本置空后立刻 `CreateShaders()` ⇒ 现在**只置空**三个指针；
- `Draw()`：新增惰性补编译 `if (!renderVS || !renderPS || !simulateCS) CreateShaders();`，
  并把既有的「shader 为空则 return」检查移到补编译之后（否则刚重建的 shader 会被自己的检查挡掉）。

> `GPUParticles.h` 未改动：`virtual void Reset() override;` 声明保留（空实现仍是合法 override），
> 满足 `Feature` 基类契约，且让「本 feature 的 Reset 故意不做任何事」在头文件处仍然可见。

### 19.10 剩余待办（需在游戏内确认）—— ✅ 已实机确认（2026-09-30）

> ✅ 已确认 `build\ALL\aio\` **已自带**本次改动所需的全部内容：
> `SKSE\Plugins\CommunityShaders.dll`（新，13:22）、`Shaders\GPUParticles\{GPUParticles.hlsli,
> RenderPS.hlsl, RenderVS.hlsl, SimulateCS.hlsl}`、`Shaders\Features\GPUParticles.ini`。
> 所以**不需要**再从源码树手工恢复 shader —— 只需把 `build\ALL\aio\` 的内容整体拷进游戏 Data。

| # | 步骤 | 期望 |
|---|---|---|
| 1 | 把 `build\ALL\aio\` 内容整体拷进游戏 `Data`（或按 MO2 的方式挂载该目录） | ✅ 就位（新 DLL + shader + INI 一起） |
| 2 | 进游戏（`Enabled = true`） | ✅ **55-56 fps**，且粒子仍正常显示 |
| 3 | 查 `SKSE\CommunityShaders.log` | ✅ 零 `Failed to compile shader` |
| 4 | GUI 开 / 关 `Enabled` | ✅ 用户已实测开/关对照，均正常 |
| 5 | 记录实测 fps | ✅ 补进 §17.5 与 **§19.11** |

> 若需要重新出包（含 shader 打包与 zip），走 `tools\cs-build-aio.bat`。

### 19.11 实机验证结果（2026-09-30）

**结论：根因修复已在实机闭环 —— 掉落的帧率完全恢复，且不再有每帧 shader 编译刷屏。**

**（1）帧率**

| 场景 | fps | 相对基线 |
|---|---|---|
| 基线（未挂本 feature 的参考值） | 56-57 | —— |
| 修复前（`Enabled = true`） | 13-14 | **-43 fps（约 -75%）** |
| 修复后（`Enabled = true`） | **55-56** | **-1~2 fps（正常损耗）** |

> 剩余 ~1-2 fps 来自「4096 粒子逐帧模拟 + 绘制」本身，属正常渲染开销，不是 bug。

**（2）日志证据**（`SKSE\CommunityShaders.log`，全 592 行）

| 检查项 | 命令 | 结果 |
|---|---|---|
| `Failed to compile shader` 计数 | `findstr /c:"Failed to compile shader" <log> \| find /c /v ""` | **`0`** |
| 任意 `Failed to compile*` | `findstr /i /c:"Failed to compile" <log>` | **0 条** |
| GPUParticles 相关日志 | `findstr /i /c:"GPU Particles" <log>` | **仅 4 条，全部良性** |

GPUParticles 的全部日志（无一条错误）：

```
153: Loading GPU Particles settings
357: Validating GPU Particles
590: [GPU Particles] Emitter 'fire_pillar' (4096 particles) loaded from 'default.ini'
591: [GPU Particles] Loaded 1 emitter(s) from 'Data\SKSE\Plugins\GPUParticles\Emitters'
```

对照 **§19.3**：修复前是**每帧 × 多条**的 `Failed to compile shader` 刷屏；现在整局日志为 **0**。
这是「`Reset()` 空实现 + `Draw()` 惰性补编译」在**真实运行时**（而非仅靠代码审查）生效的直接证据。

**（3）附带观测：`FollowPlayer` 关闭后的观感变化（用户同步，判定为「非 bug」）**

用户在本次测试中同步了三点视觉差异（关闭「跟随玩家」后）：

| # | 变化 | 维度 |
|---|---|---|
| 1 | 粒子由「光球」变为「火花」 | 外观 |
| 2 | 分布由「右下角」变为「铺满全屏」 | 位置 / 覆盖范围 |
| 3 | 单个粒子尺度明显变大 | 尺寸 |

**判定：与本次修复无关，暂不处理。** 理由：

- 本次仅改动 `GPUParticles.cpp` 的三处（`Reset()` / `ClearShaderCache()` / `Draw()` 惰性补编译），
  **未触碰** emitter 参数、发射逻辑、粒子尺寸计算或 `FollowPlayer` 分支（对照 §19.9 的改动清单）；
- 「跟随玩家」关闭后，发射源回到 `default.ini` 的**固定世界坐标**，相机与粒子团的相对距离 / 角度改变，
  在透视投影下自然表现为「更大、更分散、更易布满屏幕」—— 属正常几何 / 投影结果；
- 用户明确定性：**不是问题，至少目前不算**。

> 若之后要主动调整观感，建议从**内容侧**入手（`Data\SKSE\Plugins\GPUParticles\Emitters\default.ini`
> 的 emitter 坐标 / `FollowPlayer` / 尺寸曲线 / 贴图），而不是改绘制代码；届时按 §17.6 记录纪律补记录。
