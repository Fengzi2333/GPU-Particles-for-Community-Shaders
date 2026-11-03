# L3a IBL 接入：离线检查与边界

> 2026-10-30；回退基线 `f9a9543`，本轮只实现 L3a，不包含集群点光 L3b。
> 系统合同与实机步骤见 [L3 设计](../design/l3-lighting.md)。**L3a 已于 2026-10-30 经用户实机确认完成**，现场回报见[实机验收](#7-实机验收2026-10-30)。

## 1. 基线与范围

用户已删除旧 `ibl_availability_probe.cpp` 和对应 runner，本轮不恢复。新的 `l3a_*` 测试从当前生产 helper 建立，不依赖残余二进制或旧日志。

接入内容：IBL 环境项替换、DALCMode 遮蔽、显式 t76/t77 绑定恢复、按有效 GPU 配置和本帧生产状态判定回退。`Lit`／`Emissive` 接口及 GPU 数据布局保持不变。

## 2. 先红后绿证据

执行任务先建立调用生产 gather 的 WARP 回归：shader 与宿主编译成功，初始 84 用例中 37 项行为失败，退出码 1；接入后有／无 Skylighting 两变体各 84 项通过。独立 CPU oracle 计算 SH、ratio 与各 DALCMode 的结果，不用生产 helper 的两次调用互证。

生产就绪判据另有 16,416 个 CPU 组合；后续增加 15 项状态转换，其中修复前两项失败：源 reset 后同帧完成 recapture，以及源重建后恢复 view，旧 SH 均被错误接受。源代次修复后 15 项通过。

## 3. 构建发现：CPU 快照的对齐

**现象：** 主构建在 `IBL.h` 报 C4324，因 `/WX` 升为 C2220。

**根因：** 把 `alignas(16)` 的 GPU `PerFrame` 类型直接作为 IBL 对象的 CPU 配置快照，增加类布局填充。

**处置：** 用自然对齐的 `DiffuseSettingsSnapshot` 仅保存有效 EnableIBL／DALCMode。GPU `PerFrame` ABI 不变，不屏蔽警告、不修改编译门禁。

## 4. 审查发现：reset 标志不是源代次

**触发：** IBL Prepass 投影旧 Env → 动态 cube 检测时间跳跃并 reset → 同帧 capture／inference／copy 后 resetCapture 已恢复 false → 粒子错误接受重置前的 SH。

**根因：** 只检查当前 reset 布尔值、SRV 指针和帧号，无法辨别同帧完成的源重置。

**处置：** DynamicCubemaps 发布源失效代次，在加载结束重置、时间跳跃、资源重建和 shader cache 清理时推进；正常持续捕获不推进。IBL 投影记录代次，Env 模式消费时必须匹配。额外就绪限制只保护粒子，保留原场景投影调度，不把粒子缺资源回退扩称为所有场景消费者均已加固。

## 5. 检查覆盖与局限

- WARP 数值测试验证生产 gather／apply，包括 mode 0–3、输入缺失、有效黑 SH、室内、可见度、Lit=0、Emissive、alpha 与相机位置稳定。
- CPU 测试直接编译生产状态合同，并执行 reset／重建／模式变换等转换；它不等于实际游戏调度端到端测试。
- 现有光照回归覆盖线性照明开／关及旧路径；七种故障注入均被检出，生产 shader 恢复后的 SHA256 与注入前一致。
- 新 IBL 数值 oracle 当前主要覆盖线性照明关闭、饱和度为 1；高槽位 t76/t77 的 RAII 由代码审查检查，WARP helper 使用 compute 重映射，不宣称已自动执行真实游戏粒子 draw。
- FXC 仍有既有雾路径和 EmitCS 的 X4000 警告；不将全部 EXIT=0 写成 shader 零警告。
- Agent 未部署 MO2、未启动游戏、未读取游戏运行日志；实机由用户执行。用户已确认 IBL 受光正确、无异常；具体边界场景和性能未提供逐项或量化回报。

## 6. 最终门禁状态

- `tools/cs-build-task.bat`：`TASK_BUILD_EXIT=0`，最终构建未输出 C++ 编译诊断。
- `tools/gpuparticles-regression/run_all_regressions.ps1`：11 组全部 PASS，`ALL_REGRESSIONS_FAILED=0`；日志位于 `tools/gpuparticles-regression/logs/`。
- 本轮 L3a：`L3A_TRANSITION_CASES=15`、`L3A_AVAILABILITY_CASES=16416`、两组 `L3A_CASES=84`，各自 FAILED 均为 0。
- `tools/cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`。
- 打包后重跑 `tools/cs-check-shaders.bat`：根目录 `_shader-check.log` 共 24 项 EXIT，均为 0；既有 X4000 警告仍在。
- 工作区与 aio 的 `ParticleLighting.hlsli` SHA256 相同：`6D7674F4B3801497B79F18775E3FC7A6873930085307FB130F21066E7F4F770E`。
- Release 与 aio 的 `CommunityShaders.dll` SHA256 相同：`3DFDE6957A1B52A5301287DEB09098A7C8284650242D928355A4D30CACB6CE70`。
- 最终只读复审未发现新的必须修复项；reset generation 阻断已闭合。用户实机回报及闭合范围见下文。

## 7. 实机验收（2026-10-30）

用户原始回报：

> 粒子正确接受ibl光照，无异常，l3a可以落档

**结论：L3a IBL 受光已完成并经用户实机验收，当前事项闭合。** 此回报确认粒子正确接收 IBL 且用户未观察到异常，不推定已逐项执行全部 DALCMode、场景切换、时间跳跃或缺资源测试，也不构成性能量化结果。

L3b 集群点光仍未实现；本次验收不包含粒子照亮环境、粒子投射阴影或其他后续扩展。保留前文离线检查证据及其覆盖限制，后续若有新故障，另记现象与条件，不抹去本次验收事实。

相关设计：[L3 光照扩展](../design/l3-lighting.md)。
