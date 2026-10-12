# 部署路径与「哪一份文件才算数」

> 📚 [文档中心](../README.md) > reference/ > 本文
>
> 一句话：本仓库同时存在**三份树**——源码树、构建树、MO2 live 树。改源码只动第一份，
> 而**游戏读的是第三份**。本轮（2026-10-09，[`PLAN §37`](../issues/emission-pool.md#37-发射源改写预设按钮真的移动发射点2026-10-09-晚) /
> [`EMIT §17.9`](../issues/debug-probes.md#179-发射源改写与-130-帧-off-by-one2026-10-09-晚)）踩到的
> 正是这一类问题：改完代码「没效果」，第一件事应当是确认**自己盯的是哪一份文件**，
> 而不是继续推理渲染管线。
>
> 相关：[环境与依赖](./environment.md) · [CS 能力对照](./CS-feature-map.md)

---

## 0. 三份树

| 树 | 路径 | 谁写 | 谁读 |
|---|---|---|---|
| 源码树 | `d:\Documents\SSEMod\NewMod\CommunityShaders\`（`src\` / `features\` / `package\`） | 人 / Agent | 编译器、打包脚本 |
| 构建树 | `d:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\`（`Release\` / `aio\` / `gpuparticles-addon\`） | CMake + MSBuild | 打包脚本、人 |
| MO2 live | `C:\Mod Organizer 2\mods\GPUParticles-AIO\`（由 USVFS 挂成游戏的 `Data\`） | 人（手工拷贝） | **游戏** |

`features\GPUParticles\Shaders\...` 是 `.hlsl` 的**工作副本**，`package\...` 是随包模板，
两者都不是游戏编译的对象 —— 游戏编译的是 MO2 live 里的那一份（见 CS `FeatureIssues.cpp`
对 deployed shader 目录的扫描）。

---

## 1. 构建产物的来源与去向（四个门禁脚本）

| 脚本 | 写到哪里 | 内容 |
|---|---|---|
| `tools\cs-build-task.bat` | `build\ALL\Release\`，并由 POST_BUILD **只把 DLL / PDB** 拷进 `build\ALL\aio\SKSE\Plugins\` | 只编 `CommunityShaders` 目标 |
| `tools\cs-check-shaders.bat` | `%TEMP%\gp_check_*.bin` + 仓库根 `_shader-check.log` | 7 条 `fxc` 语法检查（运行时才编译 shader，HLSL 错误**不会**让 C++ 构建失败） |
| `tools\cs-prepare-shaders.bat` | `build\ALL\aio\Shaders\` | 把 `features\...\Shaders` 的工作副本刷进 aio |
| `tools\cs-build-gpuparticles-addon.bat` | `build\ALL\gpuparticles-addon\` | 从 aio 抓出 GPUParticles 增量包 |

> **关键**：`cs-build-task` **不刷 shader**（`cs-prepare-shaders.bat` 头注释与 [`issues/emission-pool.md`](../issues/emission-pool.md) 的
> 「着色器不在 DLL 里」都记着这条）。只要动了任何 `.hlsl`，就必须跑
> `cs-prepare-shaders.bat`，否则 `build\ALL\aio\Shaders\` 里仍是旧 shader，拷进 MO2 也白拷。

`build\ALL\aio` 与 `build\ALL\gpuparticles-addon` 是**两份不同产物**：前者是完整 AIO 树，
后者只有 `SKSE\Plugins\CommunityShaders.dll` + `Shaders\GPUParticles\*` + `Shaders\Features\GPUParticles.ini`
+ `SKSE\Plugins\GPUParticles\*`（核心 shader / 其它 feature 由基础 CS 安装提供）。
**改 GPUParticles 时 live 用的是 AIO 包，别拷错成 addon 的 DLL。**

---

## 2. 需要拷进 MO2 的文件清单

| 源（`build\ALL\aio\`） | 目标（`C:\Mod Organizer 2\mods\GPUParticles-AIO\`） |
|---|---|
| `SKSE\Plugins\CommunityShaders.dll` | `SKSE\Plugins\CommunityShaders.dll` |
| `SKSE\Plugins\CommunityShaders.pdb`（可选，仅用于看栈） | 同名 |
| `Shaders\GPUParticles\RenderVS.hlsl`、`RenderPS.hlsl`、`EmitCS.hlsl`、`SimulateCS.hlsl`、`CullCS.hlsl`、`GPUParticles.hlsli` | `Shaders\GPUParticles\` |
| `Shaders\Features\GPUParticles.ini` | `Shaders\Features\GPUParticles.ini` |
| `SKSE\Plugins\GPUParticles\Emitters\default.ini` | **不要覆盖**，见 §3 |

`SKSE\Plugins\GPUParticles\Emitters\` 是**玩家数据**（手改过的发射器定义），不是构建产物。

---

## 3. `default.ini` 特例：live 副本才是权威

实测（2026-10-09 22:0x）：

| 位置 | SHA256（前 16 位） | 体积 | 说明 |
|---|---|---|---|
| **live**：`C:\Mod Organizer 2\mods\GPUParticles-AIO\SKSE\Plugins\GPUParticles\Emitters\default.ini` | `DCE172A49B74BE0F` | 7 947 B | **被手改过**（`Position` 是玩家脚下的字面量，mtime 2026-10-09 22:09:28） |
| `build\ALL\aio\SKSE\Plugins\GPUParticles\Emitters\default.ini` | `9562C23C2105F241` | — | 出货模板 |
| `package\SKSE\Plugins\GPUParticles\Emitters\default.ini` | 同 aio（随包） | — | 仓库模板 |

⇒ 排查「游戏用的那份 INI 是哪个值」时**一律读 live 路径**；仓库里的副本**不是**权威，
也不要为了让仓库「看起来一致」而反向覆盖 live（那会丢掉手调参数）。

`Emitters\backup\` **不会被扫描**：`LoadEmitters()` 用的是**非递归**
`std::filesystem::directory_iterator`，并且 `!entry.is_regular_file() || extension() != L".ini"`
直接 `continue`（`GPUParticles.cpp:244-246`）⇒ 子目录被整段跳过，`backup\emitter1.ini` 等
只是手工归档，不会进池。

---

## 4. 哈希核对配方

> 时间戳会骗人（拷贝可以保留 mtime），**只信哈希**。下面这条列出 aio 与 live 不一致的文件：

```powershell
$b='d:\Documents\SSEMod\NewMod\CommunityShaders\build\ALL\aio'
$m='C:\Mod Organizer 2\mods\GPUParticles-AIO'
$f=@('SKSE\Plugins\CommunityShaders.dll',
     'Shaders\Features\GPUParticles.ini',
     'Shaders\GPUParticles\RenderVS.hlsl','Shaders\GPUParticles\RenderPS.hlsl',
     'Shaders\GPUParticles\EmitCS.hlsl','Shaders\GPUParticles\SimulateCS.hlsl',
     'Shaders\GPUParticles\CullCS.hlsl','Shaders\GPUParticles\GPUParticles.hlsli')
foreach($x in $f){
  $hb=(Get-FileHash (Join-Path $b $x) -Algorithm SHA256).Hash
  $mp=Join-Path $m $x
  $hm=if(Test-Path $mp){(Get-FileHash $mp -Algorithm SHA256).Hash}else{'MISSING'}
  '{0,-56} {1}' -f $x, $(if($hb -eq $hm){'OK'}else{'DIFF -> 需要拷贝'})
}
```

`Get-FileHash` 的两个参数版本（`-LiteralPath` / `-Path`）都行；路径含空格时**必须加引号**。

---

## 5. 本轮（2026-10-10）产物与哈希

`cs-build-task` → `TASK_BUILD_EXIT=0`（DLL 2026-10-10 12:12:04，21 393 920 B）：

| 文件（aio 相对路径） | SHA256 | 与 live 一致？ |
|---|---|---|
| `SKSE\Plugins\CommunityShaders.dll` | `44E9F6B5D0F808E15B341077B357C27CFF9F588A6A55D9A10C0A37543EA14F92` | ❌ 需拷贝（live 仍是 2026-10-09 的 `68241AFC83BBF70A…`） |
| `Shaders\GPUParticles\RenderVS.hlsl` | `174330C5F023692F2B069CB62EA591E43A19D5A50FD9ADB0D42CA95A3D3E0310` | ❌ 需拷贝（live 仍是 `782939FB881D1778…`） |
| `Shaders\GPUParticles\EmitCS.hlsl` | `30850A7E07C4E2EA8F2B3C247227478E515EE05056C228DA2B7061DF4144D6FA` | ❌ 需拷贝（live 仍是 `2101F3DE610765C0…`） |
| `Shaders\GPUParticles\RenderPS.hlsl` | `D2241BB2CDE2DB8F2EDB9CB9576FFC0A426E8938852FF8FE1B9A48FE1A53C6F5` | ✅ |
| `Shaders\GPUParticles\SimulateCS.hlsl` | `F427CF50E39F46EB16995D0C8ECD314E693CACF52F7A824954CFB53F1B0B22EE` | ✅ |
| `Shaders\GPUParticles\CullCS.hlsl` | `2B69F2A3944926033D4250591CBA40097DC7E246D354832319477E028DDB5BC8` | ✅ |
| `Shaders\GPUParticles\GPUParticles.hlsli` | `DB9B8A7A8ABC33BED8E215585CE4B4C4535FBB67A812106023978DFD66936891` | ✅ |
| `Shaders\Features\GPUParticles.ini` | `32C773501F9E18390BB89D30D6E238341BFE10AFDD2E558CEAC9908BA00AA85F` | ✅ |

**本轮是「C++ + 2 个 shader」改动**（`GPUParticles.h` / `GPUParticles.cpp` / `RenderVS.hlsl` /
`EmitCS.hlsl` 注释）：要拷 **3 个文件** —— DLL + `Shaders\GPUParticles\RenderVS.hlsl` +
`Shaders\GPUParticles\EmitCS.hlsl`。`build\ALL\gpuparticles-addon` 里的 `CommunityShaders.dll` 与 aio
**同哈希**（`44E9F6B5…`），但 live 用的是 AIO 包，别按 §1 第 4 条拷错成 addon 的那一份。

> 上一轮（2026-10-09 22:54:51，21 391 360 B）的 DLL = `68241AFC83BBF70A…`，与本轮 live 值一致 ⇒
> 用户上一轮拷过的那版就是它；本轮这三个文件**尚未拷入 live**。

`build\ALL\Release\CommunityShaders.pdb` 随 DLL 一起更新（仅调试用）。

---

## 6. 常见坑（每条都踩过或核过）

1. **shader 不在 DLL 里**：改 `.hlsl` 只重编 C++ 是没用的（runtime 编译 + aio 里的打包副本）；
2. **INI 有多份**（§3）：live 手改副本 ≠ aio 模板 ≠ repo 模板；
3. **`Emitters\backup\` 不被扫描**（§3）：往那里放测试 INI 不会生效，也不会报错；
4. **别拿 addon 包当 AIO 包**（§1）：两者 DLL 同名但内容不同步；
5. **MO2 `overwrite\` / 左侧优先级**：同名 shader 可能被更靠后的 mod 覆盖，`FeatureIssues`
   面板能列出「部署目录里实际有哪些 .hlsl」；
6. **只看文件时间戳不够**：拷贝保留 mtime，用 §4 的哈希脚本。
