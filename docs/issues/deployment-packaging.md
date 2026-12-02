# 部署与打包问题（Deployment & Packaging）

> 📚 [文档中心](../README.md) > [issues/](./README.md) > 本文
>
> 汇总「部署 / 打包 / MO2 / USVFS / 构建环境」类问题：CS feature 的正确分发形态、
> 只挂 DLL 的坑、`extern` 只读约定、USVFS 下目录枚举失效。
> 原出处：`PLAN.md` §12、§13、§14.1–§14.8（本次整理**原样搬移**，仅调整标题层级）。
> 相关设计：[MVP 蓝图 §10.8 / §10.9](../design/mvp-blueprint.md) · [环境与依赖](../reference/environment.md)

---

## 12. 游戏内验证：shader 编译失败的根因与修复（2026-09-28）

**现象**（`CommunityShaders.log`）：CS `v1-9-0-0` 正常加载、hook 全部装上，但
**所有 feature 都 `failed to load, feature disabled`**（含 `GPUParticles.ini`），
并报 `Data\Shaders\RunGrass.hlsl` / `Utility.hlsl` / `DeferredCompositeCS.hlsl` /
`Menu\BackgroundBlurHorizontal.hlsl` **does not exist**。

**根因**：不是 GPUParticles 的 shader 写错，而是**游戏里只挂了 DLL、没挂 CS 数据包**。
`Feature::Load()`（`src/Feature.cpp:61`）读的是 `Data\Shaders\Features\<ShortName>.ini`，
找不到即禁用；而 `RunGrass.hlsl` 等全是 CS `package/Shaders/` 提供的核心 shader。
MO2 活动 profile **`mod test`** 的 `modlist.txt`：
```
318:+CommunityShaderTest                          ← 唯一启用：只含 SKSE\Plugins\CommunityShaders.dll
1029:-CommunityShaders_AIO                        ← 禁用：本应提供全套 Shaders\
1030:-community shader aio jiaye                  ← 禁用
331:-社区着色器嘉嘉分支-CommunityShaders_AIO 11.17  ← 禁用
```
→ `Data\Shaders\` 实际为空，于是所有 feature 被禁用 + 核心 shader 缺失。

**修复**：用 fork 构建出的 AIO 树（`CommunityShaders\build\ALL\aio\`，`AIO_BUILD_EXIT=0`）
覆盖**已启用**的 `CommunityShaderTest`（356 文件 / 272.9 MB），补齐
`Shaders\Features\GPUParticles.ini`、`Shaders\GPUParticles\*.hlsl`、
`Shaders\RunGrass.hlsl` 等核心 shader、`SKSE\Plugins\GPUParticles\Emitters\default.ini`、
新 `CommunityShaders.dll`（21.3 MB）。

**验证进展**（重启游戏，MO2 profile `mod test`）：

- [x] 日志出现 `GPUParticles.ini 1-0-0 successfully loaded`（2026-09-28 用户确认）—— 说明 shader / ini 编译与 feature 加载路径已通，§14.1 的「核心 shader does not exist」已修复。
- [ ] 日志出现 `[GPU Particles] Loaded 1 emitter(s)`（emitter 解析 / `DataLoaded()` 计数）—— **曾经恒为 0**：USVFS（MO2）下用了非抛出枚举，已修（**§14.8**）；需用**重打后的 addon 包**复验
- [ ] 菜单出现「GPU Particles」
- [ ] 粒子可见、改 ini 生效

---

## 13. 打包形态改为「CS 增量 addon」（方向 A，2026-09-28）

**背景**：§12 的修复是用**完整 CS AIO** 覆盖了 MO2 mod `CommunityShaderTest`，
这不是期望的分发形态。目标改为：GPUParticles 做成 **CS 的增量 addon**，
不携带 CS 其余内容。

**代码事实（决定 addon 边界）**：
- GPUParticles 是**编译进 `CommunityShaders.dll` 的 feature**（`Feature.cpp:268`
  硬编码注册、`Globals.h:43` 前向声明），CS **没有**外部 feature 加载器
  （`RegisterAllFeatures` / `ADD_FEATURE` 均不存在）。
- 因此 addon 的本质 = **换一个含 GPUParticles 的 DLL** + 追加 GPUParticles 数据。
- `GPUParticles.hlsli` → `#include "Common/Random.hlsli"`、
  `RenderVS.hlsl` → `#include "Common/FrameBuffer.hlsli"`，这两个是 **CS 核心 include**，
  由基础 CS 提供，addon **不含**。

**Addon 内容（仅 7 个文件）**：
```
SKSE\Plugins\CommunityShaders.dll                                  ← 覆盖基础 CS 的 DLL
SKSE\Plugins\GPUParticles\Emitters\default.ini
Shaders\Features\GPUParticles.ini
Shaders\GPUParticles\{GPUParticles.hlsli, RenderVS.hlsl, RenderPS.hlsl, SimulateCS.hlsl}
```

**构建脚本**：`tools\cs-build-gpuparticles-addon.bat`
（从 `build\ALL\aio\` 挑出上述文件 → `build\ALL\gpuparticles-addon\`）。

**MO2 部署（profile `mod test`，基础用官方版）**：
- `+CommunityShaders_AIO`（官方，提供核心 shader / 39 个 feature ini / settings / themes）
- `+GPUParticles-Addon`（新 mod，`C:\Mod Organizer 2\mods\GPUParticles-Addon`）
- `-CommunityShaderTest`（已无必要）
- `-community shader aio jiaye`（暂不兼容 jiaye，用户指示）

> 该组合下全局只有一个 DLL 提供者、一份 GPUParticles 文件，无优先级冲突。

---

## 14. 问题总账（以下 §14.x 原属 `PLAN.md` §14）

> 把散落在各节的坑汇总成「现象 → 根因 → 处置」，避免重复踩。本册收录 §14.1–§14.8；
> §14.9 / §14.9.1（全黑）见 [deferred-state-backup.md](./deferred-state-backup.md)。

### 14.1 游戏内：所有 feature 被禁用 + 核心 shader 报 `does not exist`

- **现象**：`CommunityShaders.log` 里 CS `v1-9-0-0` 正常加载、hook 全部装上，
  但**所有 feature 都 `failed to load, feature disabled`**（含 `GPUParticles.ini`），
  并报 `Data\Shaders\RunGrass.hlsl`、`Utility.hlsl`、`DeferredCompositeCS.hlsl`、
  `Menu\BackgroundBlurHorizontal.hlsl` **does not exist**。
- **根因**：**只挂了 DLL、没挂 CS 数据包**。
  `Feature::Load()`（`src/Feature.cpp`）读的是 `Data\Shaders\Features\<ShortName>.ini`，
  找不到即禁用；而 `RunGrass.hlsl` 等是 CS `package/Shaders/` 提供的**核心 shader**，
  不在本 feature 的 `features/` 目录里，自然也不会随 DLL 一起出现。
- **处置**：见 §12（当时用完整 AIO 补齐）；形态问题见 §13。
- **教训**：**CS feature 不能「只发 DLL」**。运行期需要的三样东西缺一不可 ——
  ① 含该 feature 的 `CommunityShaders.dll`；② 该 feature 自己的数据
  （`Shaders\Features\<ShortName>.ini` + 该 feature 的 shader + 内容 ini）；
  ③ **基础 CS** 提供的核心 shader 与公共 include（`Common\*.hlsli` 等）。

### 14.2 「能不能像 SKSE 插件那样做成独立 feature DLL？」

- **结论：不能。** GPUParticles 是**编译进 `CommunityShaders.dll` 的 feature**：
  - `src/Feature.cpp` 的 `GetFeatureList()` 里**硬编码**注册（`globals::features::gpuParticles`，`Feature.cpp:268`）；
  - `src/Globals.h` 前向声明（`Globals.h:43`）+ `Globals.cpp` 实例定义；
  - CS **不存在**外部 feature 加载器（没有 `RegisterAllFeatures` / `ADD_FEATURE` 之类的导出接口）。
- **推论（本项目的固有约束）**：任何新 feature 的「插件化」只能是
  **换掉 `CommunityShaders.dll`**，即「上游 CS 源码 + 本 feature」的重编译产物。
  因此 §13 的方向 A 定义为「换 DLL + 追加该 feature 的数据」，而非「独立 DLL」。

### 14.3 用「完整 CS AIO」覆盖是错的形态，应为「增量 addon」

- **问题**：§12 的修复把 fork 打出的 **356 文件 / 272.9 MB 完整 AIO 树**整个覆盖进了一个
  MO2 mod，等于**把整个 CS 又发行了一遍**，不是期望的分发形态。
- **处置**：确立 **方向 A —— 增量 addon**：只发 `CommunityShaders.dll`（含 GPUParticles）
  + GPUParticles 自己的 ini / shader / emitter；其它 feature 与核心 shader 由**基础 CS** 提供。
  打包脚本 `tools\cs-build-gpuparticles-addon.bat`。详见 §13。

### 14.4 `extern\` 一度被写入 feature 代码与 `build/`（已还原）

- **问题**：把 GPUParticles 代码和 `build/` 写进了 `extern\CommunityShaders`，
  而它本应是**只读参考**（对照上游 API）。
- **处置**：已还原 `extern`。约定：`CommunityShaders\`（NewMod 下）= **fork / 唯一构建地**，
  `extern\` = **只读**（不写、不编译）。见 [environment.md §1.1](../reference/environment.md#11-目录与-extern-只读约定2026-09-28-调整)。

### 14.5 构建环境：submodule / 嵌套 submodule / vcpkg / CMake 版本

- **submodule 拉取失败**：`git submodule update --init` 在本机（git 2.34.1）稳定失败于
  `could not get a repository handle for submodule 'extern/CommonLibSSE-NG'`。
  根因：首轮中断在 `.git/modules/<name>` 留下半成品仓库（只有 `objects`/`refs`，
  缺 `HEAD`/`config`/`index`），而 `.git/config` 已写入注册；清掉残留 + `submodule.*` 段后仍复现。
  **处置**：改用等价但可用的方式，保持标准 submodule 布局 ——
  `git clone --separate-git-dir=... ` / `git init --separate-git-dir=...` + 按 SHA fetch。
- **嵌套 submodule 漏拉**：`extern/CommonLibSSE-NG` 自身还含 `extern/openvr`；
  单层 `--init` 不会拉它，**链接阶段直接失败**
  （`openvr_api.lib ... missing and no known rule to make it`）。**处置**：必须 `--recursive`（或手工补齐）。
- **工具链版本**：CMake 需 ≥ 4.2.0（`cmake_minimum_required`），本机用 `cmake 4.2.3-msvc3`；
  vcpkg 用 VS 自带的 `VC\vcpkg` 并先 bootstrap 出 `vcpkg.exe`。详见 [MVP 蓝图 §10.9](../design/mvp-blueprint.md)。

### 14.6 构建产物的位置反复

- `Dev-Fast` 预设（`ZIP_TO_DIST=OFF`）会**清空 `dist/`**，把 `ALL` 打出的
  `dist/GPUParticles-<UTC>.zip` 冲掉；需要时用 `cmake --build --preset=Package`
  或 `--target Package-GPUParticles` 重新产生。
- 现在统一规则：**构建只在 `CommunityShaders\` 内进行，产物在 `CommunityShaders\build\<preset>\`**，`extern\` 不编译。见 [environment.md §11](../reference/environment.md#11-环境备注)。

### 14.7 MO2 侧「谁覆盖谁」的认知（**仅供理解，不属于本项目工作范围**）

- 排查 §14.1 时，曾花时间判断 `modlist.txt` 的优先级方向，以及
  `CommunityShaderTest` / `CommunityShaders_AIO` / `community shader aio jiaye`
  三者谁覆盖谁 —— 这类问题**一律归用户**（见 [PLAN §15](../PLAN.md#15-工作边界与协作约定用户划定2026-09-28)），本项目不参与判断与调整。
- 本项目只保证**产物本身**正确、可独立部署、不与他人冲突：
  - 增量包只含**本 feature 独有**的文件 + 一个 DLL；
  - **不提供**任何核心 shader / 公共 include（`Common\*.hlsli`），因此不会与基础 CS 打架。

### 14.8 USVFS（MO2）下 emitter 目录扫不到文件 —— 恒报 `Loaded 0 emitter(s)`（已修复，2026-09-28）

- **现象**：MO2（USVFS）下 `Emitters\default.ini` 明明存在，`DataLoaded()` 仍只报
  `[GPU Particles] Loaded 0 emitter(s)`（即 [MVP 蓝图 §10.8](../design/mvp-blueprint.md) / §12 那两条待验证项的失败形态）。
- **根因**：`LoadEmitters()` 用的是**非抛出**重载 `std::filesystem::directory_iterator(dir, ec)`。
  该重载走的是**绕过 USVFS 虚拟化层**的底层枚举 API，MO2 挂载进来的虚拟文件因此**看不见**。
  CS 自己早就记录过这条约束（`src/CSEditor/LightEditor.cpp:1001-1002`）：

  > *Mirrors LightPlacer's USVFS-safe scanning: relative path (not GetDataPath),
  > throwing iterator (no error_code), is_directory()/extension() only
  > (is_regular_file(ec) hits an unhookable API, hiding virtual files).*

  注：`exists(dir, ec)` **不受影响**（`LightEditor` 也用 `ec` 版）；`is_regular_file()`（**不带** `ec`）同样安全
  —— 只有「枚举」这一步必须用抛出版本。
- **处置**：改为 `directory_iterator(emitterDirectory)`（抛出重载）+ `try { … } catch (const std::filesystem::filesystem_error& e) { logger::warn("[GPU Particles] Emitter scan error: {}", e.what()); }`，
  与 CS 内部主流写法一致（`LightEditor` / `FeatureIssues` / `ThemeManager` / `I18n` / `WeatherManager` /
  `FileSystem.h` 等 **12 处**均为该形态；只有缓存 / RenderDoc / 场景配置等**非虚拟目录**才用 `ec` 版）。
- **影响面审计**：全库 `directory_iterator` 共 **26 处**，`GPUParticles` 是**唯一**一处
  「扫游戏 `Data\` 下虚拟目录却用 `ec`」的写法；其余 `ec` 用法都在非虚拟目录，无需改动。
- **验证**：`tools\cs-build-aio.bat` → `AIO_BUILD_EXIT=0`（DLL `2026-09-28 23:52:27`，21,311,488 B）；
  `tools\cs-build-gpuparticles-addon.bat` → `GPUPARTICLES_ADDON_DONE`，`build\ALL\gpuparticles-addon\` **7 文件**。
  实机复验（日志出现 `Loaded 1 emitter(s)`）**已通过**：用户实机日志确认
  `[GPU Particles] Emitter 'fire_pillar' (4096 particles) loaded` +
  `Loaded 1 emitter(s) from 'Data\SKSE\Plugins\GPUParticles\Emitters'`，粒子已可见。
- **教训**：**枚举游戏 `Data\` 下的目录一律用抛出版本 + `try/catch`**；带 `error_code` 的重载在 USVFS 下会
  **静默漏文件**（不报错、不抛异常，最难排查）。

### 14.10 Mesh 桥接 CS 的运行期 include 根不一致（2026-11-16）

- **现象**：用户日志已出现 `Mesh asset source: Skyrim resource system`，随后
  `MeshTriangleCountCS.hlsl(1): error X1507: failed to open source file: 'GPUParticles.hlsli'`，
  再报 `Mesh post-sort bridge aggregate resource transaction rejected`。这不是旧的资产物理同根拒绝。
- **根因**：[生产 include 处理器](../../CommunityShaders/src/Utils/D3D.cpp)的 `CustomInclude::Open`
  忽略父文件位置，一律从 `Data/Shaders/<include 名>` 打开；五个 `MeshTriangle*CS` 却使用裸文件名。
  普通 FXC 会额外搜索源文件同目录，因而语法门禁可通过，不能代替运行期 include 契约。
- **处置**：Count 的公共粒子头改为 `GPUParticles/GPUParticles.hlsli`；Count／Scan／Add／Expand／Args
  的桥接头均改为 `GPUParticles/MeshTriangleCommon.hlsli`。只修 include，不修改公共处理器、计算算法、
  粒子布局、DLL 或 stage 集合；不用往 `Shaders/` 根目录复制同名替身来掩盖错误。
- **连带消息**：桥接 shader 编译失败会令资源事务不提交，随后被上层统一报告为 aggregate transaction
  rejected；不能仅凭这个统一错误增加 GPU 预算。
- **校验**：[运行期正例](../../CommunityShaders/build/ALL/mesh-shader-include/run-20261116-runtime-include-02/positive/results.tsv)
  使用原文提取的生产处理器，五阶段均成功编译并创建 WARP compute shader；[旧写法负例](../../CommunityShaders/build/ALL/mesh-shader-include/run-20261116-runtime-include-02/negative/results.tsv)
  在子目录依赖仍存在、根级无替身的条件下，五阶段均准确复现 X1507。修前旧 SHA 精确还原后，仅在测试 baseline 放根别名让其可编译，
  [五份 DXBC 均与修后逐字节一致](../../CommunityShaders/build/ALL/mesh-shader-include/run-20261116-runtime-include-02/dxbc-comparison.tsv)。
  [全量 FXC 记录](../../CommunityShaders/build/ALL/mesh-shader-include/gate01/result.json)在1800秒超时：已完成105项均0，含完整15项基础门禁；不能称661项矩阵全部通过。
  `PREPARE_SHADERS_EXIT=0`；[补丁与源码快照清单](../../CommunityShaders/build/ALL/mesh-shader-include/package01/package-result.json)逐项核对 AIO／源码／已编译正例与 ZIP 字节。
  以上未执行实际 dispatch 或游戏画面验证，真实游戏复验仍由用户执行。
- **用户复验**：手动覆盖本次 shader 补丁并重启，保留上一版引擎资源读取 DLL 和匹配基础数据。
  预期不再有上述两个 include 名的 X1507，随后出现 `Mesh resource <generation> matched main <generation>:`；
  资源准备成功也不单独证明画面／GPU 完成。若仍失败，反馈第一条新的 shader／asset 错误。

设计与边界回链：[Mesh 粒子设计与实机步骤](../design/mesh-particles.md#11-用户实机步骤与证据边界)。

---

## 15. Release Addon 打包硬规则（2026-11-29）

### 15.1 事故回顾（`GPUParticles-1-34-0-Release` 配 CS 1.9.1.0）

- **现象**：启动游戏后 `GPUParticles.ini 1-34-0` 虽能加载，但粒子渲染编译失败（`the feature will not draw`），同时原生物体 `Lighting.hlsl` 出现 552 个变体编译错误：
  - `Lighting.hlsl(2239)`: `error X3004: undeclared identifier 'ShadowSampling::GetWorldShadowWithVolume'`（552 次）
  - `GPUParticles/ParticleDirectionalLighting.hlsli(26)`: `error X3004: undeclared identifier 'ShadowSampling::GetLightingShadowWithVolume'`（2 次）
  - `GPUParticles/ParticleSceneFog.hlsli(11)`: `error X1507: failed to open source file: 'ExponentialHeightFog/ExponentialHeightFog.hlsli'`（2 次）
- **根因**：
  1. **公共头文件漏打包**：`GPUParticles-1-34-0-Release.zip` 携带了 fork 修改过的 `Lighting.hlsl`，却未携带它所依赖的 fork 新增/修改公共头 `Shaders\Common\ShadowSampling.hlsli`、`GPUParticlesTransmittance.hlsli`、`GPUParticlesTransmittanceQuery.hlsli`。
  2. **可选 feature 缺少宏门控**：`ParticleSceneFog.hlsli` 与 `MeshOpaqueFog.hlsli` 直接 `#include` / 调用了 `ExponentialHeightFog`（用户环境未安装 EHF：`ExponentialHeightFog.ini failed to load, feature disabled`），未按 `EXP_HEIGHT_FOG` 门控。
  3. **基础 CS 版本混装**：fork 基于 CS **1.9.0**，包内 `CommunityShaders.dll` 覆盖 1.9.1 DLL 后导致 `1.9.0 DLL + 1.9.1 基础 shader + 部分 fork shader` 混跑。
- **临时修复（已离线验证，待实机复验）**：
  - [ParticleSceneFog.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/ParticleSceneFog.hlsli) 与 [MeshOpaqueFog.hlsli](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/MeshOpaqueFog.hlsli) 补齐 `#if defined(EXP_HEIGHT_FOG)` 门控；C++ 侧 4 处编译点按 `globals::features::exponentialHeightFog.loaded` 动态传入 `EXP_HEIGHT_FOG`。
  - [cs-build-gpuparticles-addon.bat](../../tools/cs-build-gpuparticles-addon.bat) 补齐上述 3 个 `Common` 头文件的校验与拷贝。
  - 从干净 `--stage-only` 目录打出 `GPUParticles-1-34-0-Release-Hotfix.zip`（116 文件 / 6,100,720 B / SHA-256 `3CD65644D0D36F2267C2407FC97164089EBC7F58642D64FC891B851842F29FF5`），`cs-check-shaders.bat` 全矩阵 2153 项 `FAILED=0`。

### 15.2 后续 Release 打包 4 条硬规则

1. **修改/新增文件的传递完整性（防漏文件）**
   - 包内携带的任意 shader（含 `Lighting.hlsl`、`DeferredCompositeCS.hlsl` 等）只要直接或间接 `#include` 了相对上游 `extern\CommunityShaders` 有修改或新增的文件，该文件**必须**一并打入 Release 包。
   - 打包前必须跑一次「**包内 `#include` 闭包 vs 上游 diff**」校验：凡被引用到、相对上游有改动/新增、却既不在包内又未被对应 feature 宏门控的文件，直接阻断打包。
   - 对 `package/Shaders/` 下其余被 fork 改过但未入包的文件（如 `DistantTree.hlsl`、`Effect.hlsl`、`ISVolumetricLightingGenerateCS.hlsl`、`Particle.hlsl`、`RunGrass.hlsl`、`Water.hlsl`），必须在发布清单中明确是否随本包分发。
2. **可选 Feature 零硬依赖（防缺 feature 炸编译）**
   - Addon 不捆绑其他独立 feature（`ExponentialHeightFog`、`IBL`、`Skylighting`、`VolumetricShadows` 等）。所有随包 shader **严禁**无条件 `#include` 或调用可选 feature 的符号。
   - **双端门控**：HLSL 侧用对应宏（如 `#if defined(EXP_HEIGHT_FOG)`）包住 `#include` 与调用并在未定义时退回中性值/原版路径；C++ 侧所有 `Util::CompileShader` 调用点按 `globals::features::<name>.loaded` 动态传入该宏。
   - 发布前必须跑通 `tools\cs-check-shaders.bat` 全矩阵并确认 `FAILED=0`。
3. **基础 CS 版本绑定契约（防跨版本混装）**
   - Addon 会替换 `CommunityShaders.dll` 及部分核心 shader，强绑定其基于的上游 CS 版本（当前 fork 为 **1.9.0**）。
   - 每次 Release 须在发布说明中明确要求的基础 CS 版本；未做上游对齐前，不宣称支持跨版本（如 1.9.1）混装。
4. **打包源洁净度与交付清单**
   - Release ZIP 必须直接从通过 `cs-build-task.bat` + `cs-prepare-shaders.bat` + `cs-check-shaders.bat` 的 `--stage-only` 干净目录生成，**禁止**直接压缩平时测试用的 `build\ALL\gpuparticles-addon`（避免混入历史 `.zip` 或测试探针）。
   - 每次交付须记录：ZIP 完整路径、文件总数、字节数、SHA-256，以及当前是「仅离线验证」还是「已实机验证」。

---

## 16. MO2 USVFS 下着色器字节码缓存失效（weakly_canonical 穿透虚拟目录）

- **时间**：2026-12-02
- **现象**：用户每次重启游戏都会重新触发大面积 shader 编译。实机 `CommunityShaders.log` 显示磁盘缓存元数据校验本身正常（`Using dependency-validated disk cache (metadata unchanged)`），`BloodSplatter` / `Sky` / `ScreenSpaceGI` / `Skylighting` / `IBL` / `Upscaling` 等正常 `HIT`，但以下两类 shader 每次启动都无法读/写缓存：
  - **`unavailable`**：126 个 `Lighting:Pixel`、全部 16 个 `GPUParticles\*.hlsl`，以及 `VolumetricShadows\DownsampleShadowCS.hlsl`、`LightLimitFix\ClusterCullingCS.hlsl`。
  - **`compiled-without-persistence`**：30 个 `DistantTree` / `Grass` / `Particle` / `Effect` 与 `LightLimitFix\ClusterBuildingCS.hlsl`。
- **根因**：[ShaderBytecodeCache.h](../../CommunityShaders/src/Utils/ShaderBytecodeCache.h) 的 `Detail::Canonical()` 调用了 `std::filesystem::weakly_canonical(std::filesystem::absolute(path))`。Windows 上 `weakly_canonical` 底层会调用 `GetFinalPathNameByHandleW` 解析真实物理路径，**直接穿透 MO2 的 USVFS 虚拟文件系统**：
  - `includeRoot`（`Data\Shaders`）解析到 Stock Game 或基础 CS mod 的物理目录；
  - 而位于独立 MO2 mod 文件夹（如 GPUParticles 增量包、`VolumetricShadows`、`LightLimitFix`）中的 `.hlsl` / `.hlsli` 被还原为 `...\mods\<ModName>\Shaders\...`。
  - 随后的 `Detail::Within(path, root)` 逐段对比前缀失败并抛出异常：主 `.hlsl` 在独立 mod 文件夹时触发 `unavailable`（整文件跳过缓存）；基础目录内的 `.hlsl` `#include` 独立 mod 文件夹的头文件（如增量包覆盖的 `ShadowSampling.hlsli`）时将 `TrackingInclude::cacheable` 置为 `false`，触发 `compiled-without-persistence`（能编译但不落盘）。
- **修复**：
  1. [ShaderBytecodeCache.h](../../CommunityShaders/src/Utils/ShaderBytecodeCache.h) 中 `Detail::Canonical()` 改为词法规范化 `std::filesystem::absolute(path).lexically_normal()`（若路径非根目录且末尾带分隔符则取 `parent_path()`），在保留防 `..` 穿越能力的同时不穿透 USVFS 虚拟路径。
  2. `Detail::CompilerIdentity()` 针对系统 DLL（`d3dcompiler_47.dll`）保留 `std::filesystem::weakly_canonical(file.path)`，保证磁盘已有缓存 key 的大小写兼容（`C:/Windows/System32/d3dcompiler_47.dll`）。
  3. [shader_bytecode_cache_probe.cpp](../../tools/gpuparticles-regression/shader_bytecode_cache_probe.cpp) 新增 `redirected-mod-overlay` 回归用例，通过 NTFS Junction（`mklink /J`）把外部目录挂载进 `includeRoot\mod_overlay`，验证跨目录主 `.hlsl` 与跨目录 `#include` 均能正常落盘并二次命中（`hit`），同时原有的 `../external.hlsli` 越界用例仍被拒绝持久化。
- **离线验证与交付**：
  - `tools\gpuparticles-regression\run_shader_bytecode_cache_probe.ps1 -Run usvfs-fix-1`：`ASSERTIONS=982, ASSERTION_FAILURES=0, RUNNER_FAILURES=0`（`PASS`）。
  - `tools\gpuparticles-regression\run_main_shader_cache_probe.ps1 -Run usvfs-fix-1`：`ASSERTIONS=1070, ASSERTION_FAILURES=0, RUNNER_FAILURES=0`（`PASS`）。
  - `tools\cs-build-task.bat`：`TASK_BUILD_EXIT=0`，`Release\CommunityShaders.dll` 与 `aio\SKSE\Plugins\CommunityShaders.dll` SHA-256 一致（`47F7003D9532135451C02F4D46AE90DD64E7E48DB0645D82C43B9A3DEBF9D74A`）。
  - 增量交付包：`CommunityShaders\build\ALL\GPUParticles-1-36-0-ShaderCache-USVFS-Fix-Delta.zip`（仅含 `SKSE/Plugins/CommunityShaders.dll`，`5,937,628` 字节，SHA-256 `9166D626E66C178F8F430DE6FF491B10F02354262592DE02139D54BDFDA09411`），覆盖在 `1-36-0`（Phase C 增量包）之上。
  - **已实机验证通过**（2026-12-02 用户实机确认「shader 缓存：通过」）。该修复已合入最终 `1-36-0` 落档 DLL 增量包 `GPUParticles-1-36-0-BinderAllowLargeQuota-Delta.zip`（SHA-256 `E0A0B43791B010B4CEC417E6345E2E3FF6723EDC6C08E3E27F1E485754F01770`）。


