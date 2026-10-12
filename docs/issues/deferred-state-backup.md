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

