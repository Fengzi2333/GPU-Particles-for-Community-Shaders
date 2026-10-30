# 渲染状态备份与「场景全黑」

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 「粒子画出来了，但整个 deferred 场景变全黑」这一类问题的完整排查链：绘制时机、
> 状态备份类的选择、VS `b12` 常量缓冲从未绑定。
> 原出处：`PLAN.md` §14.9、§14.9.1、§18.2（本次整理**原样搬移**，仅调整标题层级）。
> 相关设计：[技术方案 · 渲染与接驳](../design/tech-design.md) · [部署与打包](./deployment-packaging.md)

---

## 14.9 粒子能画出来了，但整个场景变全黑（已修复，2026-09-29）

- **现象**（§14.8 修复后的**下一个**回归）：`Loaded 1 emitter(s)` 正常、粒子可见，
  但画面里**除了粒子之外的一切都是黑的**。
- **根因**：**渲染时机错了一整个 pass。** `GPUParticles` 把 additive 粒子画在
  `virtual void Prepass() override` 里，而 CS 的 `Prepass` 由
  `Deferred::StartDeferred()` → `PrepassPasses()`（`Deferred.cpp`）在**第一个不透明物体开始渲染、
  G-buffer 之前**调用。此时主渲染目标 `kMAIN` **还没被 deferred composite 合成**，
  粒子就抢先以 **RTV** 方式写了 `kMAIN`，打乱了 CS deferred 的渲染目标状态机，
  导致紧随其后的 composite 输出异常 → **场景全黑，只剩 Prepass 阶段画的粒子残留**。
- **判据（为什么不是状态泄漏）**：逐行核对过 `Effects11Util::D3D11FullStateBackup::Save/Restore`
  （`src/Features/Effects11/D3D11StateBackup.h`），IA/VS/RS/PS/OM/CS 六段状态全部完整恢复
  ——所以**不是**备份丢项。且 CS 里**所有**挂在 `Prepass` / `EarlyPrepass` / `ReflectionsPrepass` 的
  feature（`Skylighting` / `LightLimitFix` / `ScreenSpaceShadows` / `HairSpecular` / `Skin` /
  `WetnessEffects` / `WaterEffects` / `IBL` / `TruePBR` / `CSEditor` / `Effects11` …）**只做 compute
  或 SRV/CB 绑定，没有任何一个在该阶段绑 RTV 画东西**。真正「画到 `kMAIN`」的**唯一**先例是
  `Effects11::DrawVolumetricRays()`，它被显式调用于 `Deferred::DeferredPasses()`
  **末尾**（composite 之后、`Deferred.cpp` 里 `dynamicCubemaps.PostDeferred()` 之后）。
- **处置（仿 `DrawVolumetricRays`，把绘制整体搬到 composite 之后）**：

  | # | 文件 | 改动 |
  |---|---|---|
  | 1 | `src/Features/GPUParticles.h` | `virtual void Prepass() override;` → `void Draw();`（主动调用，不走虚表；补注释说明时机） |
  | 2 | `src/Features/GPUParticles.cpp` | `GPUParticles::Prepass()` → `GPUParticles::Draw()`（模拟 Pass1 + 绘制 Pass2） |
  | 3 | `src/Deferred.cpp` | 加 `#include "Features/GPUParticles.h"`；在 `DeferredPasses()` 末尾与 `effects11.DrawVolumetricRays()` 并列处加 `if (globals::features::gpuParticles.loaded) globals::features::gpuParticles.Draw();` |

  说明：本次只改「何时调用」；内部状态备份随后在第二次修复里换成 `D3D11ScopedPostFxBackup`（见 §14.9.1）。
- **验证**：`tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`（`Globals.cpp` / `Feature.cpp` /
  `GPUParticles.cpp` / `Deferred.cpp` 四个文件重编，零诊断），DLL `2026-09-29 12:49:41`，**21,314,560 B**；
  `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`，`build\ALL\gpuparticles-addon\` **7 文件**。
  实机复验：**仍然全黑**（绘制时机改对了，但状态备份没换）→ 见 §14.9.1。
- **教训**：**后处理 / 透明叠加类 feature 的「绘制点」只有一个正确位置 = `Deferred::DeferredPasses()`
  末尾（composite 之后）**。`Prepass` / `EarlyPrepass` / `ReflectionsPrepass` 三个阶段的契约是
  **「只做 compute / 只绑 SRV·CB，不碰 RTV·DSV」**；一旦在这里 `OMSetRenderTargets(kMAIN)` 并 draw，
  就会在 composite 之前污染主渲染目标。判断某 feature 该挂哪个阶段时，
  **先看它要不要 `Draw*`**，而不是看它「逻辑上算不算前置准备」。

## 14.9.1 绘制时机改对后**仍然全黑** —— 真凶是备份类与 VS `b12`（已修复，2026-09-29）

- **现象**：按 §14.9 把绘制搬进 `Deferred::DeferredPasses()` 末尾后，用户实机复验**依旧全黑**
  （原版前向粒子如炼金台烟雾、烛光正常，只有 deferred 场景黑）。说明「绘制时机」是**必要条件**，
  不是**充分条件**。
- **排查（三条线交叉锁定）**：
  1. **材质线**：`default.ini` 是橙火（`ColorStart=255,160,60`），`RenderPS` 不采样贴图、
     不做光照、混合固定 `(ONE, ONE)` 加色 → 用户假设 1/2/3（lit/unlit 材质、预乘 alpha、贴图 SRV）
     **都不适用**；坏的是 deferred **合成输出**，不是粒子外观。
  2. **时机/残留线**：`Deferred::EndDeferred()` 在 `DeferredPasses()` **之后**才
     `stateUpdateFlags.set(DIRTY_RENDERTARGET)` + `ResetBlendStates()` → 单纯的「绑了没解」
     会被引擎自己纠正，黑屏不是残留造成的（也解释不了为何前向特效正常）。
  3. **差异对比线**：同一位置、同样绑 `kMAIN` RTV 的 `Effects11::DrawVolumetricRays()` **工作正常**，
     唯一差别是它用 `D3D11ScopedPostFxBackup`，而 GPUParticles 用 `D3D11FullStateBackup`
     → 嫌疑人锁定为**备份类**。全树审计：`FullStateBackup` 只剩两个使用者，其中
     `EffectManager.cpp:355` **永不执行**（其上方 `enbeffect.fx not found` 早退），
     所以 GPUParticles 是 deferred 热路径里**唯一**活着的使用者。
- **根因（两处，互相独立，缺一不可）**：
  1. **`D3D11FullStateBackup` 过重**：`Save` 里 `OMGetRenderTargets(8, …)` +
     `CSGetUnorderedAccessViews(64, …)`，`Restore` 时原样推回 → 在 `DeferredPasses()` 末尾等于
     **把 deferred 之后的渲染目标状态机整个回滚**一次，合成输出因此异常。
     `ScopedPostFxBackup` 只按需覆盖（OM 的 RTV/DSV/blend/depth + PS·CS 的少量槽位），
     这正是 `DrawVolumetricRays` 能正常工作的原因。
  2. **VS `b12` 从未绑定**：`RenderVS.hlsl` 靠 `FrameBuffer::WorldToView` / `CameraProj`
     （`register(b12)`）把粒子送入裁剪空间；但全树 **6 处 `*SetConstantBuffers(12, …)` 全是
     `CSSetConstantBuffers`**（deferred 只为 compute 阶段绑），**没有任何 `VSSetConstantBuffers(12, …)`**
     → VS 阶段读到的是引擎上一次留在槽 12 的、结构不匹配的内容，粒子变换不可靠。
- **处置**：

  | # | 文件 | 改动 |
  |---|---|---|
  | 1 | `src/Features/GPUParticles.cpp` | 状态备份 `D3D11FullStateBackup` → `Effects11Util::D3D11ScopedPostFxBackup`（对齐 `DrawVolumetricRays`） |
  | 2 | `src/Features/GPUParticles.cpp` | Pass1 末尾补 `CSSetShader(nullptr, nullptr, 0)`；Pass2 绘制前显式 `VSSetConstantBuffers(12, 1, { *globals::game::perFrame })`；Pass2 后**手动解绑** VS `t0` / `b0`（补偿 `ScopedPostFxBackup` 只保存 VS 的 *shader*，不保存其 CB/SRV） |

  注：`*globals::game::perFrame`（`Globals.cpp:211` = `REL::RelocationID(524768, 411384)`）就是引擎的
  per-frame 常量缓冲，CS 的 `CacheFramebuffer` 已把 `FrameBuffer` 布局写进去，与
  `Deferred.cpp:308` / `GrassCollision.cpp:373` 的用法一致。
- **验证**：`tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`（`GPUParticles.cpp` 重编，零诊断），
  DLL `2026-09-29 13:42:23` / **21,317,632 B**；`tools\cs-build-gpuparticles-addon.bat` →
  `GPUPARTICLES_ADDON_DONE`，7 文件。实机复验（场景正常 + 粒子）**待用户回报**。
- **教训**：
  - **deferred 循环内的状态备份只用 `D3D11ScopedPostFxBackup`**；`D3D11FullStateBackup` 只在
    「整条后处理链的外层」（如 `EffectManager` 应用 effect）才安全 —— 它会把 8 个 RTV 与 64 个 UAV
    整体推回，在 deferred 中途执行必然打乱状态机。
  - **跨 stage 的 `b12` 必须分 stage 绑**：CS 绑了 `b12` ≠ VS 能读到；feature 用哪个 stage 的
    `FrameBuffer`，就在那个 stage 自己 `*SetConstantBuffers(12, …)`。
  - **「同位置 + 同目标」的功能对照排查**：`DrawVolumetricRays` 是唯一同类先例，与它逐项 diff
    （这里就是备份类）比凭空猜测快得多。

---

## 18.2 「全黑」的最终结论

> 原 `PLAN.md` §18.2。（§18.1 版本基线见 [environment.md](../reference/environment.md#181-版本基线对齐)。）

排查过程中出现过**两类**「全黑」，必须分开看：

| # | 现象 | 根因 | 状态 |
|---|---|---|---|
| 1 | 粒子能画出来，但**整个 deferred 场景全黑** | **本项目代码问题**：`D3D11FullStateBackup` 在 `DeferredPasses()` 里整体回滚渲染目标状态机；且 VS `b12`（`FrameBuffer`）从未绑定 | ✅ **已修**（见 §14.9.1） |
| 2 | 换用 MO2 里现成的基础 CS 版本后，**仍然全黑** | **MO2 侧基础 CS 版本问题**，与本项目代码无关（用户实测确认） | ⛔ 项目外（`PLAN §15.2`），本项目不介入 |

**教训**：同一现象要按「本项目代码 / 运行环境」两条线分别验证 ——

- 第 1 类：靠「同位置 + 同目标」的 `DrawVolumetricRays` 逐项 diff 锁定（§14.9.1 的排查法）；
- 第 2 类：靠「换回基础 CS 是否复现」区分；
- 判定为环境侧问题后，**只记录现象与建议，不动手改**（`PLAN §15.3`）。

---

## 附加（2026-10-23）：alpha / premultiplied 的**组级 draw 没有绑定自己的常量缓冲**

> 与 §14.9.1 同族：**「某个 draw 阶段没绑它要读的东西」**。
> 那次是 VS `b12` 从未绑定；这次是 VS / PS 的 `b0` / `b1` 只在**另一条**绘制路径里绑。

### 1. 触发条件

- 发射器**全部**是 `BlendMode = Alpha`（或全部 `Premultiplied`），且深度排序可用
  （面板 `DepthSort` 开、排序 shader 与缓冲齐）⇒ **粒子完全不可见**。
- 混合配置（既有 additive 又有 alpha）⇒ **可能**看起来正常 —— 那是**巧合**，不是保证。

### 2. 根因

`GPUParticles::Draw()` 有两条绘制路径：① additive 逐发射器 draw，② alpha / premultiplied 的
**组级 draw**。两者读**同一对**常量缓冲（`b0` = 每发射器块、`b1` = 每帧块），
但绑定**只写在第 ① 条路径里**（原 `VSSetConstantBuffers(0, 2, …)` / `PSSetConstantBuffers(0, 2, …)`
在 additive 循环体内）。第 ② 条路径拿不到：

- 全 alpha 配置下，additive 循环里每个发射器都被 `continue` 跳过（它们归组级 draw 画），
  **循环体一次都不执行** ⇒ 那两条绑定从未发生；
- 组级 draw 本身只绑了 `VSSetShader(renderVSSorted)` 与 `VSSetShaderResources(0, 3, …)`，
  **一个常量缓冲都没绑**；
- `SortRenderGroup()` 只动 compute 阶段的绑定，**不能代替** VS / PS；
- `D3D11ScopedPostFxBackup` **不保存也不恢复 VS 的 CB / SRV**，且它的 `Restore()` 在两条
  绘制路径**之后**才执行；PS 的 CB 0..1 虽在备份范围内，但备份只保证「画完还原」，
  **不保证「画之前是我们自己的」**；
- `Draw()` 末尾还把 VS `b0` / `b1` 手动清空 ⇒ 下一帧同样拿不到。

⇒ VS `b1`（`GPUParticles_CameraView` / `CameraProj` / `CameraPosAdjust`）与 PS `b1`（flags）
读到的是**引擎遗留**的内容：**用外来矩阵投影**，粒子不知落到何处 ⇒ 不可见。

### 3. 哪个 stage 真的读哪个寄存器（fxc 实测，非推测）

`fxc /Fc` 导出反汇编，看 `dcl_constantbuffer`：

| 变体 | 实际声明的 cbuffer |
|---|---|
| `RenderVS.hlsl`（未排序，additive 路径） | `cb0` = `EmitterCB`、`cb1` = `PerFrameCB` |
| `RenderVS.hlsl` + `GPUPARTICLES_SORTED_LIST`（**组级路径**） | **只有 `cb1`** = `PerFrameCB`（`cb0` 被 fxc 整个剥掉） |
| `RenderPS.hlsl` | `cb12` = 引擎 `FrameBuffer`、`cb5` / `cb6` = `SharedData`、**`cb1` = `PerFrameCB`** |

⇒ **组级路径必须自己拿到 `b1`**（相机矩阵 + flags），否则投影与 flags 全是外来值。

### 4. 处置

`src/Features/GPUParticles.cpp`（`GPUParticles::Draw()`）：把 `VSSetConstantBuffers(0, 2, …)` /
`PSSetConstantBuffers(0, 2, …)` 从 additive 循环体内**上提**到两条绘制循环之前
（与 sprite / render data 的 SRV 绑定放在一起），**一次绑定、两条路径共用**：

- 每条绘制路径在使用前**明确**拿到 VS / PS 需要的常量缓冲，
  不再依赖「additive 循环有没有跑过」，也不依赖引擎遗留状态；
- 每发射器的**内容**仍由循环内的 `emitterCB->Update()` 重发 —— 它 Map 的是**同一个**
  `ID3D11Buffer`（资源不变，只换内容），所以绑定一次就够，不需要逐发射器重绑；
- 组级 draw 处补注释：排序后的 VS 变体**不读 `b0`**（fxc 已剥离），但仍然绑上，
  以免将来变体变化时又出现「读了错误的发射器块」这种静默错误。

### 5. 验证

- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`（`GPUParticles.cpp` 重编，零诊断）。
- `tools\cs-prepare-shaders.bat` → `PREPARE_SHADERS_EXIT=0`。
- `tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`。
- `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`，
  `build\ALL\gpuparticles-addon\` **14 个文件**（11 个 shader + `Shaders\Features\GPUParticles.ini`
  + `CommunityShaders.dll` + `Emitters\default.ini`）。
- 三处 DLL **同哈希**（`EB5240D38BFD7657…`，21,559,808 B，2026-10-23 23:10:29）：
  `build\ALL\Release\`、`build\ALL\aio\SKSE\Plugins\`、`build\ALL\gpuparticles-addon\SKSE\Plugins\`。
- `build\ALL\gpuparticles-addon.zip` 已刷新（5,156,690 B，**14 条目**，布局与上一版一致；
  包内 DLL 的 SHA256 与新构建的 DLL 逐位相同）。
- **本轮未改任何 `.hlsl`**，shader 校验（14 个 stage）未重跑，feature 版本保持 `1-6-0`。

### 6. 实机待验（交给用户，本轮未跑游戏）

1. 用 `build\ALL\gpuparticles-addon\` 覆盖基础 CS 所在 mod
   （**本轮只改了 DLL**，shader 未动 ⇒ 只需覆盖 `SKSE\Plugins\CommunityShaders.dll`）。
2. 把全部发射器改成 `BlendMode = Alpha`（或 `Premultiplied`），`DepthSort` 保持开。
3. **期望看到**：粒子出现在发射源处，并按深度排序合成 —— 而不是「什么都没有」。
4. 再切回 `Additive` 确认 additive 路径没被这次改动带坏。
5. 同时看一眼 fps：**掉帧是否同根仍未证实**（见下）。

### 7. 与掉帧的关系：**未证实**

本轮**不声称**掉帧已解决。理论上「外来矩阵 ⇒ 精灵被投影成巨大四边形 ⇒ 巨量 overdraw」
可以同时解释「粒子不可见 + 源进视锥就掉帧」，但这只是**假设**：
必须由实机 fps 读数判定，不能由本条修复反推。

### 8. 教训

**每条绘制路径都要自己绑它读的常量缓冲。**「另一条路径反正会绑」不成立 ——
那条路径可能一次都不执行（`continue` / 早退 / 条件分支）。
把绑定写在**所有路径之前**，而不是写在某一条路径内部。

