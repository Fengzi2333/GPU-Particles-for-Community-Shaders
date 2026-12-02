# Changelog

All notable changes to **GPUParticles** (built on Community Shaders **1.9.0**) are documented in this file.

---

## [1-36-0] - 2026-12-03

### 安装要求与兼容性

- **强绑定基础 Community Shaders 1.9.0**：本增量包会替换 `CommunityShaders.dll` 及部分核心着色器，请在 MO2 中覆盖安装于 **Community Shaders 1.9.0** 基础包之上，切勿与 1.9.1 或其他版本混装。
- **可选 Feature 零硬依赖**：未安装 `ExponentialHeightFog`、`IBL`、`Skylighting`、`VolumetricShadows` 等可选 feature 时，相关着色器自动走中性/原版分支，不会阻断编译。

### 新增功能：运行期实例化内核与三层控制面

详见 [运行期实例化内核与三层控制面设计](docs/design/runtime-control-plane.md)。

- **Phase A — 运行期实例化内核**
  - 原型（`Emitters/*.ini`）与运行期实例分离：启动期不绑定场景的原型不占用动态显存，现有静态 INI 行为保持兼容。
  - **两级 Slab 动态主池**：默认 `256` 个 Superblock × `4096` 槽（`1,048,576` 槽），单块档位 `64 / 256 / 1024 / 4096`，$O(1)$ 分配与回收，零外部碎片；同步提供形态子池原子事务预检。
  - **纯模拟时间生命周期与清场**：`Active → Draining → Reaped` 状态机（暂停时冻结），停止/淘汰通过 `ClearSlabCS.hlsl` 强杀清零槽位；支持退回主菜单（`TESMainMenu`）两步清场与读档（`OnSceneReset`）清场。
- **Phase A+ — 动态图集与解析快路径合批**
  - 四通道分格式定长精灵图集（`BaseColor` / `Emission` 锁 `R8G8B8A8_UNORM_SRGB`，`Opacity` / `OpticalDepth` 锁 `R8_UNORM`），支持后台转码与切片引用计数延迟退役，避免运行期整表重建卡顿。
  - 解析形状（Sphere / Box / Cone / Cylinder）走 `EmitBatchedCS.hlsl`（`EmitPrefixTable`）、`SimulateBatchedCS.hlsl`（`ActiveSlabTable` 64 槽分块）与 `RenderVS.hlsl`（`GPUPARTICLES_BATCHED_SLABS`）合批路径。
- **Phase B — 开发者 C++ SKSE API 与 Papyrus 薄触发器**
  - 版本化纯 C POD SKSE Messaging API（`GPUParticlesAPI.h`，`GPUPARTICLES_MSG_QUERY_INTERFACE`）。
  - 托管式 Papyrus `native global` 接口（`Scripts\Source\GPUParticles.psc`）：`PlayOneShot`、`Attach`、`Detach`、`TriggerBurst`、`SetOverrides`，支持玩家 1P/3P 对称路由。
- **Phase C — 零脚本声明式 JSON 规则引擎**
  - 扫描 `SKSE\Plugins\GPUParticles\Bindings\*.json`（附 `examples.json.example`），支持 **5 类触发规则**：`ModelForm`、`MagicEffect`、`AnimEvent`、`Environment`、`QuestState`。
  - **空间迟滞与优先级抢占**：支持按距离自动激活/休眠（如 `400 / 800`）及同优先级距离抢占，防止远处特效饿死近处/高优先级特效。
  - **读档再水合与热重载**：读档后自动重新扫描并恢复持续绑定；CS 菜单点击 `Reload Bindings` 即可热重载规则。
  - **按单条规则配置超 4096 配额（`"allowLargeQuota"`）**：`MaxParticles > 4096` 的预设在动态绑定中默认自动钳位至 `4096`（1 个 Superblock）并输出日志提示；单条 JSON 规则显式设置 `"allowLargeQuota": true` 时，按 `ceil(MaxParticles / 4096)` 连续分配多个相邻 Superblock。

### 重要修复

- **修复 MO2 USVFS 下着色器字节码缓存失效**（[deployment-packaging.md §16](docs/issues/deployment-packaging.md#16-mo2-usvfs-下着色器字节码缓存失效weakly_canonical-穿透虚拟目录)）：`ShaderBytecodeCache.h` 的 `Detail::Canonical()` 从 `std::filesystem::weakly_canonical` 改为 `std::filesystem::absolute(path).lexically_normal()`，避免穿透 MO2 虚拟目录将独立 mod 文件夹中的 `.hlsl` / `.hlsli` 误判为越界（`unavailable` / `compiled-without-persistence`），消除每次重启游戏重复编译着色器的问题。
- **修复运行期 `Reload Bindings` 残留孤儿实例**：`BindingScheduler::StopAllAndClear()` 在清空规则表前主动对所有已激活实例入队停止并 drain，`LoadBindings()` 同步停用旧的 `MagicEffect` / `Environment` / `QuestState` 实例。
- **合并 `1-34-0` 热修**：`ParticleSceneFog.hlsli` 与 `MeshOpaqueFog.hlsli` 补齐 `#if defined(EXP_HEIGHT_FOG)` 门控，打包脚本补齐 `Shaders\Common\ShadowSampling.hlsli`、`GPUParticlesTransmittance.hlsli`、`GPUParticlesTransmittanceQuery.hlsli`。

### 已知保留边界

- 本次实机已验证玩家移动跟随、蜡烛/火盆 `ModelForm` 绑定、空间迟滞与抢占、退回主菜单与读档清场/恢复、热重载无孤儿残留、MO2 USVFS 着色器缓存二次命中，以及 `MaxParticles = 409600` 下 `"allowLargeQuota"` 对比效果。
- **尚未全量扩验**：VR、第三方 C++ SKSE 插件跨 DLL 实机消费、完整 `AnimEvent` / `MagicEffect` / `QuestState` / `SubmeshFilter` 实机矩阵、多 Cell 大规模压测与 GPU 性能矩阵。

### 发布包校验信息

- **文件**：`CommunityShaders\build\ALL\GPUParticles-1-36-0-Release.zip`
- **内容**：`122` 个运行期文件（含 `CommunityShaders.dll`、`GPUParticles.ini`、`Shaders/`、`GPUParticles.psc`、`Bindings\examples.json.example`、`en.json` 等）
- **字节数**：`6,179,651 B`
- **SHA-256**：`B0050A0A67D04701E62181C4A54C5FCA928CE93AD4A10E08690B49B95B4C36E0`

---

## [1-34-0-Hotfix] - 2026-12-01

- 修复 `1-34-0-Release.zip` 漏打 `ShadowSampling.hlsli` / `GPUParticlesTransmittance*.hlsli` 及无 `ExponentialHeightFog` 环境下 `ParticleSceneFog.hlsli` / `MeshOpaqueFog.hlsli` 缺宏门控导致的编译失败。
- 建立 Release Addon 打包 4 条硬规则（见 [deployment-packaging.md §15.2](docs/issues/deployment-packaging.md#152-后续-release-打包-4-条硬规则)）。
