# 性能归因与修复

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「装了 GPUParticles 后 57 → 13 fps」的完整归因链：从现象、假设、归因实验，
> 到最终锁定「CS 每帧调 `Reset()` ⇒ 每帧重建 1 MiB buffer + 重编译 3 个 shader」。
> 原出处：`PLAN.md` §17、§19（本次整理**原样搬移**，仅调整标题层级）。
> 相关设计：[MVP 蓝图](../design/mvp-blueprint.md) · [视锥剔除](../design/culling-indirect.md) · [外观功能](../design/appearance-features.md)

---

> 2026-11-02补充：五层受光首包出现约2.7fps且无粒子，已离线复现为运行时include失败触发Draw逐帧整套重编；不是Reset重建重新启用。修复与真实后端门禁见[运行时编译回归](./l3b-point-shadows.md#11-运行时编译回归)，实机恢复待用户确认。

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

### 19.12 附带观察：自建视锥剔除开启时 `Upscaling::EncodeTexture` 计时累积（2026-10-18）

**观察**：把 GPUParticles 的自建剔除（`CullCS` + 间接绘制）恢复启用后，overlay 里
`Upscaling::EncodeTexture` 的耗时**看起来是累积的**（不是稳定的单帧读数）；关闭 `Frustum Culling` 后不再出现。
同时无论开关，背后 / 屏幕外粒子都已经不可见 ⇒ 引擎 / CS 自身剔除 + 硬件深度测试已经接管可见性。

**判定**：自建剔除**没有收益**，项目不需要它。`Upscaling::EncodeTexture` 计时为何累积**未确认**：
最可能是逐发射器 cull 这个额外 compute pass 让 GPU 时间戳边界移动，剔除耗时被记到紧随其后的
upscaling pass 上；也可能是 profiler pass 计时与逐发射器 `BeginPass/EndPass` / 间接绘制交互。
但不再为它投入 —— 没有收益的优化不值得换一个来源不明的性能异常。

**处置**：剔除整块再次注释（面板开关一并隐藏），`Settings::FrustumCulling` 默认 `false` 且不再读取。
细节与恢复方法见 [design/culling-indirect.md §20.16](../design/culling-indirect.md)。

---

## 20. 方案 B 落地后的持续掉帧（2026-10-23，四项代码审查发现）

用户实机反馈：**进游戏后大量掉帧**，同时**鼠标消失**（见
[`menu-input.md`](./menu-input.md)）。代码审查（外部 review）列出四条，本章记录三条
性能相关的核实与处置。

> 处置原则：**逐条核实后再改**，不盲从。每条都给了「为什么成立」的机制与「怎么量的」。

### 20.1 [P1] 每帧阻塞式回读引擎 per-frame 缓冲 ⇒ 持续掉帧

**机制**：`GPUParticles::ResolveCameraMatrices()` 每帧调用 `ReadEnginePerFrameBuffer()`，
后者是 `CreateBuffer → CopyResource → Map(D3D11_MAP_READ) → Release`。
紧跟拷贝的**阻塞式** `Map` 必须等 GPU 走到队列里的那一点，于是 **CPU 每帧都等一次 GPU**，
CPU/GPU 并行被彻底打掉。

**为什么它一直存在**：§39.11 为了「零推导」把**每帧回读**定为矩阵的参考源，
并在同章标注了代价：「参考源现在每帧做一次 `CopyResource` + `Map` 的 staging 回读（4 KiB），
会引入 CPU–GPU 同步……**定案后应改为一次性取矩阵**」。
而项目自己的 [`debug-probes.md` §17.4](./debug-probes.md) §17.11.2 早就写着纪律：
「那条 `CopyResource + Map` 会停顿管线，**只允许出现在 1/30 帧的日志里**」。
矩阵问题定案（§39.12 / §40）之后，这条每帧回读**没有**被撤掉 —— 属于规范外的残留。

**处置**：改用 **CS 已经维护的 CPU 侧镜像** `globals::game::frameBufferCached`
（引擎每次 `Unmap` per-frame 缓冲时，CS 的 hook 都会把内容拷一份）。
它就是**引擎写进那个缓冲的同一批字节**，所以答案不变，代价归零：

| | 旧（每帧回读） | 新（CPU 镜像） |
|---|---|---|
| 取源 | GPU 缓冲的 staging 回读 | `frameBufferCached.data`（引擎 unmap 时的 CPU 侧拷贝） |
| 字节 | 同一批 | 同一批 |
| 代价 | 每帧一次 CPU–GPU 同步 | 0 |
| 失效场景 | 读失败 → 保留上一帧矩阵 | 镜像为空（全零）→ **回退**到旧回读路径 |

镜像为空的判据用 `HasUsableProjection()`（两个矩阵全零 ⇒ 不可用）。
真出现这种情况时仍然走原来的 staging 回读，所以**最坏情况与改动前一致**。

### 20.2 [P1] 像素着色器每片元写 UAV ⇒ 出货路径丢掉 early-Z

**机制**：`RenderPS.hlsl` 的 clip probe 让**每个片元**往两个 `RWByteAddressBuffer`
写 5 个 word。D3D11 的规则是：**像素着色器写了 UAV，深度测试就必须放在着色器之前**，
于是整个粒子 pass 失去 early-Z 拒绝；而且所有重叠的片元在**同一个地址**上串行。
这些写在**出货路径**上，**每帧、每个粒子片元**都发生（探针开关管不着它）。

**处置**：clip probe 拆成**独立的 shader 变体**（`GPUPARTICLES_CLIP_PROBE`）：

| 变体 | 定义 | 用途 |
|---|---|---|
| `renderPS` | — | 出货路径，**不声明任何 UAV** |
| `renderPSPremultiplied` | `GPUPARTICLES_PREMULTIPLIED` | 出货路径（预乘） |
| `renderPSProbe` | `GPUPARTICLES_CLIP_PROBE` | 探针 |
| `renderPSPremultipliedProbe` | 两者 | 探针（预乘） |

探针变体只在**面板勾了 `Clip Probe (GPU position readout)` 且当帧是 1/30 诊断帧**时绑定；
其余时间绑出货变体。UAV 的绑定 / 清零 / 回读也跟着这个条件走 ——
探针没跑时缓冲里是上一帧的值，回读它只会报告一个过期帧。

> 代价：feature ini 版本从 `1-5-0` 抬到 **`1-6-0`**，`cs-check-shaders.bat` 的 stage 列表
> 从 12 项变 **14 项**。shader 集合变了 ⇒ 数据包必须跟着换，旧数据包会被大声拒绝。

### 20.3 [P2] 每 30 帧自动跑阻塞读回 ⇒ 周期性卡顿

**机制**：`diagFrame = (frameIndex % 30) == 0` **无条件**成立，它同时触发了
计数读回、逐发射器窗口读回、clip probe 读回 —— 每一次都是 `Copy → Map` 的阻塞。
60 fps 下约**每半秒**一轮，即使游戏菜单没开、没人看任何读数。

**处置**：把「谁在读」和「什么时候读」拆开：

* `diagFrame` 仍然每 30 帧成立 —— 它只管**日志行**（打印不阻塞）；
* 阻塞读回改为 `readbackCounts = countReadbackRequested && diagFrame`：
  **只有面板开着（面板每帧请求）且落在 1/30 帧上**才跑；
* clip probe 的回读只跟着探针变体的绑定走（§20.2）。

面板的读数因此最多滞后 0.5 s，这是诊断读数可以接受的代价。

### 20.4 核实后的结论与验收

| 改前 | 改后 |
|---|---|
| 每帧一次 CPU–GPU 同步 | **0**（镜像为空时才回退到回读） |
| 每帧每片元写 UAV | **0**（出货变体不声明 UAV） |
| 每 30 帧无条件阻塞读回 | 仅面板打开时、每 30 帧 |

**实机验收（交给用户）**

1. 进游戏 → **鼠标能用**、能点选项、能转视角（若仍不能，见 [`menu-input.md`](./menu-input.md)）。
2. 粒子开着 → 帧率应**明显回升**，且**没有每半秒一次的尖峰**。
3. 粒子不动 → 帧率与升级前同量级。
4. 勾上 `Clip Probe (GPU position readout)` → 日志出现 `DIAGV` 行（这行只在探针跑的那帧出现）。

### 20.5 遗留

* **clip probe 现在默认关闭**，附件 overlay 的第二个十字（GPU 位置）默认不画 ——
  需要时在 Debug 区勾选。CPU 侧的十字一直画。
* 矩阵改成取 CPU 镜像后，**实机需要确认粒子仍然落在正确的位置**（§39.11 那一整套矩阵结论
  是用回读量的）。若粒子位置不对，看 `DIAG` 行的 `b1MatchesB12` 与 `pairDiff`。

---

## 21. 诊断周期工作与面板门控（2026-10-24）

**机制**：诊断这一侧有四类**周期性**工作，原来的触发条件都不看「面板在不在」：

| 工作 | 原来 | 代价 |
|---|---|---|
| 计数 + 逐发射器窗口读回 | `countReadbackRequested && diagFrame` | `Copy → Map` 阻塞 |
| 全屏测量（`Measure On Screen`） | `diagFrame && screenMeasureRequested` | 全屏 resolve + 两次 `Copy` + CPU 全像素比对 |
| clip probe | `diagFrame && clipProbeRequested` | 像素着色器写 UAV ⇒ 该帧丢 early-Z |
| `DIAG` / `DIAGM` / `DIAGE` / `DIAGA` 日志 | `diagFrame` | 每 30 帧格式化 + 写日志（`flush_on(info)` ⇒ 每行都 flush） |

`screenMeasureRequested` / `clipProbeRequested` 是**粘性 checkbox**：勾过一次就一直是真的，
所以**关掉菜单之后**全屏 Copy/Map/CPU 像素循环照样每 30 帧跑一轮；日志那一组更是
完全不依赖面板，菜单关着也每半秒写一批。

**处置**：所有昂贵诊断统一挂到**一个**门控上：

* `GPUParticles::diagnosticsPanelVisible` —— 由 `DrawSettings()` 置位，而 `DrawSettings()`
  只在**这个 feature 的面板被绘制**时运行，所以它就是「面板在不在」的信号；
* `Draw()` 里再叠一个**实时**检查 `globals::menu->IsEnabled`（菜单是否开着）。
  只靠置位标志不够：标志只会被置上，面板关掉后它仍然是 true；
* 合并成一个 `diagnosticFrame = diagFrame && panelVisible`，四类工作全部改用它。

面板读数的节奏没变（仍是 1/30 帧、最多滞后 0.5 s），但**没有人看着的时候一项都不跑**。

### 21.1 探针读数不再逐帧翻成 n/a

非测量帧原来会把 `probeParticleValid` 清掉，于是面板在两次测量之间显示 `n/a`，
读数在「有值」和「n/a」之间跳。改为：**没有测量的帧保留上一次的有效读数**，
只在**它描述的东西被重建**时失效 —— 池/缓冲重建（`CreateParticleBuffer()` →
`InvalidateParticleProbes()`）与发射器重建（定义本身是新建的）。

### 21.2 相机失败路径不再上传零矩阵

`ResolveCameraMatrices()` 在「CPU 侧镜像为空 **且** staging 回读失败」时只 `warn` 一句，
把**零矩阵**留在块里继续上传，调用方还把 `lastPerFrameValid` 置 true ——
零矩阵被当成「这一帧的有效矩阵」上报。改为：函数返回**可用性**，
失败时调用方用**上一次的有效块**（矩阵与 `kPerFrameFlagTerrainViewProj` 选择位一起恢复），
连一次有效块都没有就**跳过本帧 draw**。

### 21.3 结论与验收（实机交给用户）

**已移除的是正常渲染路径上的周期性工作**；这**不是**「用户卡顿的唯一根因」的证明 ——
本节只记录代码层面确定存在的周期工作及其移除。

1. 不开菜单、正常游戏 60 s：日志**不应**出现 `DIAG` / `DIAGM` / `DIAGE` / `DIAGA` 行，
   也不应有 `DIAGR`（全屏测量）行；
2. 开菜单并选中 GPUParticles 面板：这些行**应当**每 30 帧出现一次；
3. 勾 `Measure On Screen` 后关掉菜单：全屏测量行停止出现；
4. 勾 `Clip Probe` 后关掉菜单：不再有 clip probe 的 `DIAGV` 行；
5. 面板上的 `particle (...)` 读数在两次测量之间**不再**翻成 `n/a`。

## 22. 主 Shader 队列仍因版本变化全量重编（2026-11-20）

**现象**：用户安装 `1-21-1` 后看到约3473项 Shader 重新编译。授权只读的本次启动日志明确记录 `Installed 1-21-1 but 1-21-0 in Disk Cache`，随后 `feature validation failed`、`Deleted disk cache`。此前已经实现公共 `Util::CompileShader` 的内容指纹缓存和离线增量 FXC 校验，不能把“存在旧全清规则”解释成“已达到用户要求的增量行为”。

**根因**：增量缓存改造未覆盖主 CS 的 `SShaderCache::CompileShader`；Lighting 等仍走裸 DXBC／mtime 路径。启动校验又把任一 feature 版本差异视为整个目录失效，删除 `Data/ShaderCache`，连新增 `CustomShaders` 也一并清空。`Info.ini` 原先要等前台编译结束或转后台才保存，早退时可能再次因元信息缺失清掉已完成工作。

**处置**：主队列复用公共依赖指纹缓存，保留原 include 查找、宏／flags、strip、去重与统计；缓存命中恢复 include 监听依赖。feature／插件版本与 `Info.ini` 只作为诊断信息，不自动全盘删除；快照前移至启动队列前保存，实际条目仍各自校验完整编译输入。文件监听器的广域失效改为清内存而非清盘；手动清缓存保留。首次面对没有依赖记录的旧裸 DXBC 不盲信，可能需要重建一次，之后仅版本号改变必须复用安全条目。

**独立审查补充**：[首轮审查](../../CommunityShaders/build/ALL/main-shader-cache-20261120/review01/review.json)复现两个热重载缺口：同一 HLSL 的 warm 变体覆盖其他驻留变体的条件 include，以及 ACP936／中文安装路径下 UTF-8 缓存依赖与既有 watcher 编码不匹配。已改为保守合并各变体依赖，并在恢复边界转回原 `path.string()` 编码；修前证据保留，最终状态必须以修后新完整轮及独立复审为准。

**终态证据**：本轮证据根为 `CommunityShaders/build/ALL/main-shader-cache-20261120/`。工作开始前冻结实际脏工作树，不用 HEAD 覆盖已有改动。

- [修后 Release](../../CommunityShaders/build/ALL/mesh-cs-integration/20261118-1537/project-compile/run09-main-shader-cache-watcher/result.json)：真实 `TASK_BUILD_EXIT=0`，398项输入稳定，日志未见C++ warning／error。首版run08的原生构建也成功，但外层对空`$LASTEXITCODE`的误判保留为[包装器裁定](../../CommunityShaders/build/ALL/main-shader-cache-20261120/build-adjudication.json)，不把外层失败当作产品编译RED。
- [最终主队列完整回归 frozen05](../../CommunityShaders/build/ALL/main-shader-cache-20261120/probe-worker/frozen05/run-summary.json)：1070条正例／0失败、73次实际逻辑编译（含旧参考与受控miss）；[原933条断言](../../CommunityShaders/build/ALL/main-shader-cache-20261120/probe-worker/frozen05/original-oracle-retention.json)全部在本轮重跑保留，8个host均`/W4 /WX`编译成功。五个成功编译负例均被指定原断言拒绝；两个新增热重载负例还先证明条目已落盘／B确实零编译暖命中等前置成立，不拼接frozen02／04的PASS。
- [真实Lighting版本单独更新日志](../../CommunityShaders/build/ALL/main-shader-cache-20261120/probe-worker/frozen05/real-version.stdout.txt)：VS／PS均零实际编译、使用磁盘条目，两个D3DCompiler导出均0调用；新冷／暖与旧直接编译的stripped DXBC／反射一致。源／include来自当前AIO逐字节复制，但宏注册、全局／RE状态与生命周期仍为受控夹具；不冒称真实TruePBR场景或完整游戏启动已通过。
- [独立修后复审](../../CommunityShaders/build/ALL/main-shader-cache-20261120/review02/review.json)：ACP65001及局部manifest ACP936／中文路径共126断言／0失败，修前同断言分别失败7／15项；执行真实提取的`UpdateCache`，改A的include后A重编一次，未变B保持零编译命中，登记异常时COM正常释放。Clear为驻留状态／调用记录夹具，不替代真实efsw投递或GPU对象释放验收。
- [原共享／自定义入口回归](../../CommunityShaders/build/ALL/shader-cache-improvement/runtime-main-queue-compat01/run-summary.json)：949断言／0失败，原生产接线、跨进程与真实编译器DLL身份等矩阵完整执行；共享实现与该轮最终输入仍相同。
- [匹配AIO／prepare／addon](../../CommunityShaders/build/ALL/main-shader-cache-20261120/stage01/result.json)：三阶段退出0，628项构建／Shader／INI输入稳定，自动部署OFF；最终运行包／七文件源码修复快照的身份与逐项字节／SHA以[归档清单](../../CommunityShaders/build/ALL/main-shader-cache-20261120/archive01/package-result.json)为准。保留feature版本`1-21-1`，只修缓存、不修改HLSL；源码快照需已有匹配源码树，不是独立工程。

不拿历史725／2377项或旧完整37＋8门禁冒充本轮全量重跑。未修改MO2／游戏文件、未清现场缓存、未启动游戏；首次迁移无依赖记录的旧裸缓存仍可能冷编译一次，本补丁不保证首次冷编译耗时。尚无新的实机启动耗时、性能、原Mesh斑驳或VR结论。

设计合同回链：[主 Shader 队列与公共编译入口的缓存合同](../design/tech-design.md#556-主-shader-队列与公共编译入口的缓存合同)。