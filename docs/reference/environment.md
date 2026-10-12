# 环境、目录约定与依赖清单

> 📚 [文档中心](../README.md) > reference/ > 本文
>
> 本文汇总项目的**目录约定 / 外部依赖 / 工具链 / 版本基线**，是排查环境问题的速查基线。
> 原出处：`PLAN.md` §1、§1.1、§8、§11、§18.1（本次整理**原样搬移**，仅调整标题层级）。
> 相关：[部署路径与哈希](./deployed-paths.md) · [CS 能力对照](./CS-feature-map.md)

---

## 1. 目录结构

> 原 `PLAN.md` §1。

```
D:\Documents\SSEMod\NewMod\
├── .vscode\                       → settings.json（cmake.sourceDirectory 指向 CommunityShaders）
├── docs\                          → 文档目录（见 docs/README.md 的目录地图）
├── extern\  ──Junction──▶  D:\Documents\SSEMod\extern\   （集中管理外部依赖）
└── skse-clibng-template\          → SKSE 插件脚手架（当前未用）
```

- `extern` 是 NTFS **Junction**（目录联接），不是 `.lnk` 快捷方式；文件系统 / CMake / VS Code 均可透明访问。
- 外部依赖统一放在 `D:\Documents\SSEMod\extern\`。

## 1.1 目录与 extern 只读约定（2026-09-28 调整）

> 原 `PLAN.md` §1.1。

- **`CommunityShaders\`（本目录下）** = CS 的 **工作副本 / fork**：GPUParticles feature 的
  代码、shader、emitter 内容都放这里，**编译也在这里**（产物 `CommunityShaders\build\<preset>\`）。
- **`extern\`**（NTFS Junction → `D:\Documents\SSEMod\extern\`）= **只读参考**：只用于查 API /
  对照上游，**不再修改、不再编译**。（原先误把 feature 代码与 `build/` 写进了 extern，已还原。）
- **构建脚本在 `tools\`**：`cs-configure-all.bat`（configure ALL，装 vcpkg 依赖）、
  `cs-build-aio.bat`（构建 `AIO` 目标 → `CommunityShaders\build\ALL\aio\` 可直接拷贝的部署树）、
  `cs-build-task.bat`（**推荐**的增量门禁：只编已配置好的 `build\ALL` 里的 `CommunityShaders` 目标，
  输出直接打到控制台（不再写 `_build-task.log`），几秒~几分钟出结果，专用于「改完能否编过」的快速往返）、
  `cs-build-devfast.bat`（Ninja 快速 DLL，仅用于「能否编过」）。
- ⚠️ `build\Dev-Fast`（Ninja）**尚未 configure**，直接跑 `cs-build-devfast.bat` 会报
  `not a CMake build directory (missing CMakeCache.txt)`；要用它须先手工执行一次
  `cmake -S . --preset=Dev-Fast`（需 vcpkg / 代理，耗时较长）。日常增量验证请优先用
  `cs-build-task.bat`（复用它已存在的 `build\ALL` 配置，**无需**重新 configure）。
- fork 不带 `.git`（纯拷贝），因此 `CMakeLists.txt` 的 `git describe` 会命中 **NewMod 仓库**，
  `Build version` 显示为 NewMod 的短 hash（如 `f41b00f-dirty`），属预期、仅影响版本字符串。

## 8. extern 依赖清单与定性

> 原 `PLAN.md` §8。

| 目录 | 定性 | 说明 |
|---|---|---|
| `CommonLibSSE-NG` | ✅ **必用**（基础依赖） | C++23 SKSE 插件库；`RE::` 类型、hook 工具、`SKSE::GetPapyrusInterface()` |
| `CommunityShaders` | ✅ **渲染平台** | 粒子系统作为其 Feature 接入 |
| `SSEEngineFixs` | ⚠️ **参考**（非依赖） | hook / 内存补丁写法范本；注意它用老 CommonLibSSE，API 与 NG 有差异 |
| `Papyrus Compiler` | ✅ **工具链（用）** | `PapyrusCompiler.exe` / `PapyrusAssembler.exe` / `PCompiler.dll` / `ScriptCompile.bat` |
| `CreationKit_Scripts` | ✅ **工具链（用）** | CK 附带的**原版脚本源**（海量 `.psc`），编译 Papyrus 时的继承 / 引用依赖 |
| `skse64_Scripts` | ✅ **工具链（用）** | SKSE 脚本（`Source/` 源码 + 编译好的 `.pex`） |
| `skse64_src` | ✅ **参考（用）** | SKSE 完整源码（skse64 / loader 等），查 Papyrus 原生函数注册机制 |
| `SkyUICommunity_v6.11_权威源` | ❌ **本项目不用** | 另一项目涉及 |
| `SkyUISrc_github旧版` | ❌ **本项目不用** | 另一项目涉及 |
| `SkyUIUnofficialSDK_github旧版` | ❌ **本项目不用** | 另一项目涉及 |
| `SkyUI_最新版bsa解包` | ❌ **本项目不用** | 另一项目涉及 |
| `InventoryRefreshFix` | ❌ **本项目不用** | 另一项目涉及 |
| `TracyProfiler` | ❌ **本项目不用** | 另一项目涉及 |

> ⚠️ 注意：SkyUI 相关目录、`InventoryRefreshFix`、`TracyProfiler` 是**另一个项目**涉及的，
> 本项目基本不可能用到，**不要在这几个目录上浪费时间**。

### Papyrus 工具链的归属

- 工具链（编译依赖）→ **放 extern**，**现已齐备**：
  - `Papyrus Compiler`：编译器（`PapyrusCompiler.exe` + 依赖 dll + `ScriptCompile.bat`）；
  - `CreationKit_Scripts`：CK 附带的**原版脚本源**（`.psc`），编译时的继承 / 引用依赖；
  - `skse64_Scripts`：SKSE 脚本（`Source/` 源码 + 编译好的 `.pex`）；
  - `skse64_src`：SKSE 完整源码，供查 Papyrus 原生函数注册机制。
- **本项目自己的 `.psc` 脚本** → 属项目内容，**放 mod 项目目录**，不放 extern。

## 11. 环境备注

> 原 `PLAN.md` §11。

> 📌 **2026-09-28 起构建位置变更**：所有构建都在 `CommunityShaders\`（fork）内进行，产物在
> `CommunityShaders\build\<preset>\`；`extern\` **不再编译**。等价命令：
> `cmake -S CommunityShaders --preset=ALL` + `cmake --build CommunityShaders\build\ALL --config Release --target AIO`
> （或直接用 `tools\cs-configure-all.bat` + `tools\cs-build-aio.bat`）。

### 11.1 工具链与构建入口

- **本机实测工具链**：cmake `4.2.3-msvc3`、Visual Studio **18 2026**（`CMakePresets.json` 的
  generator 正是 `Visual Studio 18 2026`，与 README 提到的 VS 2026 一致）、`cl.exe 14.50.35717`、
  Windows SDK `10.0.26100.0`、vcpkg（VS 自带，`VCPKG_ROOT=<VS18>\VC\vcpkg`）、git `2.34.1.windows.1`。
- **构建入口**（等价，二选一）：
  - `BuildRelease.bat [PRESET]`（预设 ALL / SE / AE / FLATRIM / ALL-TRACY）；
  - 直接 `cmake -S . --preset=ALL` + `cmake --build --preset=ALL`（CI 也走这条）。
  - 只要「能不能编过」的快速反馈：`cmake --build --preset=Dev-Fast`（Ninja + `/Od`，无 LTO，只编 DLL）。
- **代理**：本机需经 `127.0.0.1:7890` 访问 GitHub。git 侧靠 `http.proxy` 配置项；
  vcpkg 侧靠 `HTTP_PROXY` / `HTTPS_PROXY` 环境变量，两者缺一不可（详见 [MVP 蓝图 §10.9](../design/mvp-blueprint.md)）。
- CommonLibSSE-NG 支持 SE / AE / VR 多运行时（`ENABLE_SKYRIM_SE/AE/VR`、`SKYRIM_CROSS_VR`）；
  `ALL` 预设三者全开，故同一份产物可同时覆盖 SE + AE + VR。
- **构建产物位置**：`build/ALL/`（VS 方案 `CommunityShaders.slnx` + `aio/` 预部署树）、
  `build/Dev-Fast/CommunityShaders.dll`、`dist/`（feature 与 AIO 压缩包）。
- **本项目实际使用的封装脚本**：
  - `tools\cs-build-devfast.bat` —— 快速验证「能不能编过」（Ninja + `/Od`，产出 `build\Dev-Fast\CommunityShaders.dll`）；
  - `tools\cs-build-aio.bat` —— 产出可直接部署的 `build\ALL\aio\` 完整树；
  - `tools\cs-build-gpuparticles-addon.bat` —— 从 `aio\` 抽出增量包 `build\ALL\gpuparticles-addon\`。

### 11.2 版本基线（2026-09-29 复核）

- fork（`NewMod\CommunityShaders`）与 `extern\CommunityShaders` 的 `VERSION` **均为 `1.9.0`**，无漂移。
- 游戏内日志 `CS v1-9-0-0` 与本基线一致（见 [issues/deployment-packaging.md](../issues/deployment-packaging.md)）。
- 含义：本项目 = 「上游 1.9.0 + GPUParticles feature」，任何行为差异都能直接与上游对照排查。
- 详见 [§18.1 版本基线](#181-版本基线对齐) 与 [issues/deferred-state-backup.md](../issues/deferred-state-backup.md)。

## 18.1 版本基线对齐

> 原 `PLAN.md` §18.1。§18.2「全黑」结论见 [issues/deferred-state-backup.md](../issues/deferred-state-backup.md)。

- fork（`NewMod\CommunityShaders`）与 `extern\CommunityShaders` 的 `VERSION` **均为 `1.9.0`**，无漂移。
- 因此本项目 = 「上游 1.9.0 + GPUParticles feature」，与上游的任何行为差异都能直接对照排查。
- 游戏日志 `CS v1-9-0-0` 与之一致（见 [issues/deployment-packaging.md](../issues/deployment-packaging.md)）；环境细节见 [§11.2](#112-版本基线2026-09-29-复核)。

