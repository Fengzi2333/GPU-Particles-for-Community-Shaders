# 粒子碰撞：原生表面反弹的验收与结案

**2026-11-25 按用户确认结案。** 实机功能基线为 `1-22-0`，当前收尾包为 `1-22-3`；实机性能观察与暂缓决定见[阶段结案](#7-阶段结案与实机负载观察2026-11-25)。

## 1. 用户实机回报

2026-11-25（香港时间），用户对已交付的 `1-22-0` 表面反弹回报：“功能没问题，这不就完成了吗”。**当前已测环境的表面反弹功能验收完成。** 这是总体功能回报，不追认为 `Kill`、各渲染形态、具体场景、换区/读档或全部运行时已经逐项实机验收，也不证明目标机性能或支持 VR。`1-21-1` 仍未接入；本次落档不升版本、不发新包。

## 2. 交付身份与可继承证据

- 已交付 `CommunityShaders/build/ALL/gpuparticles-addon/GPUParticles-1-22-0-native-contact-candidate.zip`：5,982,049 字节、87 项，SHA-256 `aed7f83efddb687ee9cea587684e7dd6d490dd9865fe1d8d4bbe742cc570ac64`。含匹配 DLL、`NativeContactPublishCS.hlsl` 和不自动加载的示例，默认 `Off`；[交付审计](../../CommunityShaders/build/ALL/gpuparticles-native-contact/run04-sealed/package-audit.json)。
- 同一候选的离线证据：15 个受影响编译单元和隔离链接成功；11 个相关 shader 实编通过；CPU 接触/出生/寿命回归、250 项回执检查、Opaque Mesh WARP 发布读回及 ZIP 内容校验通过。这些是交付时跑的，不记为本次重跑。打包审计 `real_game=NOT_RUN` 指构建者未启动游戏，不否定此后用户的实机回报。
- 旧深度配对和批量导出不是当前方案的依赖；不为它们重复发探针或要求用户重测。

## 3. 核对出的缺陷与性能边界

- **空发射器时反复重建（`1-22-3` 修复，离线验证）。** 旧版启用功能、未扫描到任何 `.ini`，且 `quotaCapacity` 与当前配置容量不同时，`LoadEmitters()` 提前返回漏记容量；零槽分支虽清除重建标记，下一安全更新仍反复扫目录、清空池并刷告警。修正版在[空扫描分支](../../CommunityShaders/src/Features/GPUParticles.cpp#L738-L745)记录当前已处理容量，实际池仍为零；不跳过显式重载，也不压掉真正的资源创建异常。参见[零发射器重建约定](camera-space-saga.md#处置边界1-16-3)。[提取生产分支的回归](../../CommunityShaders/build/ALL/gpuparticles-native-contact/empty-emitters/run02/receipt.json)中旧行为复现重复扫描，修正版通过空目录冷启动、改容量、添加/移除 INI 后重载、仅示例与失败重试。[修复包 `1-22-3`](../../CommunityShaders/build/ALL/gpuparticles-addon/GPUParticles-1-22-3-empty-emitters-fix.zip)基于 `1-22-2`，88 项、5,991,847 字节，SHA-256 `67466c438cff81fdb793047aec4fa315b80cb44de1a507364e6cfa39f5aee343`；[隔离构建与封包审计](../../CommunityShaders/build/ALL/gpuparticles-native-contact/run10-empty-emitters/empty-emitters-package-audit.json)核对 DLL 和版本文件之外完全不变。不是反弹或距离场性能改动，未运行游戏。
- **满配性能和查询覆盖（未实测）。** 在已验收 `1-22-0` 中，64 是显式启用槽数与单批查询的上限，不保证每帧完成 64 次查询。`1-22-0`、`1-22-1` 的 350 µs 软预算耗尽后，后续运动线段会记为 `Unknown`，[按未碰撞轨迹继续步进](../../CommunityShaders/src/Features/GPUParticlesContactCore.h#L399-L420)，因此有穿面可能，不能计为已判定无命中。尚无目标机满配的有效命中覆盖、查询与发布耗时及整帧 p95 对照；软预算不是实测耗时。

## 4. 成组盒查询优化（2026-11-25，未接入）

- 本轮只评估 Havok 盒查询，不使用地形阴影高度图、Skylighting 探针或草地碰撞纹理。目标是用一只保守盒包住一组实际运动线段；**只有确认整盒无候选才省掉逐线 `TES::Pick`**。有候选、无法确认或超出查询覆盖均走原路径；盒不提供命中点和法线，也不提前过滤可能挡住首个命中的对象。
- 本地 [Havok 盒查询声明](../../CommunityShaders/extern/CommonLibSSE-NG/include/RE/H/hkpBroadPhase.h#L85-L90) 未说明可调用的读取窗口。[SKSE 任务实现](../../extern/skse64_src/skse64/Hooks_Threads.cpp#L19-L54) 只表明任务队列的执行位置；[`worldLock` 字段](../../CommunityShaders/extern/CommonLibSSE-NG/include/RE/B/bhkWorld.h#L73-L75) 不能证明物理写入持同一把锁。[`TES::Pick` 封装](../../CommunityShaders/extern/CommonLibSSE-NG/src/RE/T/TES.cpp#L200-L205) 只是转调，也不能证明盒查询和逐线查询覆盖同一物理世界（含地形、跨区轨迹及边界）。独立只读核对未发现满足两项条件的现成调用先例。
- 继续接入需要目标运行时的可核对实现或反汇编，证实读取保护、查询覆盖和空结果语义。之后用现有 `TES::Pick` 作同批对照，先验证空盒不漏命中、查不到不冒充空盒，再比较省下的射线数、盒查询自身开销和整批耗时。本轮保留已经过用户验收的逐线实现，未改碰撞代码、未构建或发包，不要求重跑已通过的功能验收。

## 5. `1-22-1` 取消独立槽限的实机性能测试候选

- 本轮按用户要求取消独立 64 槽与 64 次查询上限，仍走 `TES::Pick`，不接盒查询或其他碰撞源。只给显式启用的发射器分配接触资源，受原共享池与形态资源约束；保留 350 µs 软预算。后台 shader 热重载由帧更新接管清理，退到零槽时释放渲染侧接触缓冲，关闭功能不再每帧清零。
- [独立测试 ZIP](../../CommunityShaders/build/ALL/gpuparticles-addon/GPUParticles-1-22-1-collision-slot-perf-test.zip)：88 项、5,960,927 字节，SHA-256 `1074f9fbcaef67b50260fb6c90316e9afe95317a8eea6bf03540918213382c19`。[封包审计](../../CommunityShaders/build/ALL/gpuparticles-native-contact/run06-slot-perf-sealed/slot-perf-package-audit.json)记录最终 DLL、四个从解压成品重新编译的 shader 与测试字节码一致，未改 `1-22-0` 包或用户发射器。最终 15 个编译单元加链接无编译/链接诊断；CPU 夹具覆盖 265 次模拟查询及预算跳过；WARP 四变体读回覆盖 257 槽和边界哨兵。这些不证明真实引擎性能。
- 包内 `Examples/NativeContactSlotPerf.ini.example` 不会自动加载。以已经验证的岩面源位置测试 128 槽（`SpawnRate=256`），再按需要试 256（`SpawnRate=512`）；每个槽数用同一视角、同一设置做 `Off → Bounce → Off`，每段重载后关面板，稳定后比较帧时间。日志 `slot_limit=shared_pool` 标识新路径；`stage=published` 样本看 `published_slots`、`rays` 和 `budget`。`rays` 是实际 `TES::Pick` 数，`budget` 是软预算跳过数，`game_ms` 是碰撞任务 CPU 时间，不是整帧或 GPU 时间。实机性能由用户测试，本轮未运行游戏。

## 6. `1-22-2` 全量压测：去掉时间截断

- 用户用现有 `NativeContactSlotPerf.ini` 在 `1-22-1` 看到仅一部分粒子碰撞。该版虽然解绑 64 槽，350 µs 后仍跳过运动线段，不能用于测全量查询成本。`1-22-2` 完全移除独立数量与时间截断，不改现有发射器的配置要求、命中筛选或 shader。它是压测版，不是全池容量可无代价开启的承诺。
- 游戏任务只有一件在途；同场景、池和修订的完整结果允许迟到发布，不因下一帧到达或未暂停的零步长丢弃。暂停在粒子更新及 Present 观测当前工作单并撤销；换区、读档和重建继续隔离旧结果。外景端点未加载仍可在原生查询前拒绝，不把拒绝或未命中冒充预算跳过。
- [全量 CPU 回归](../../CommunityShaders/build/ALL/gpuparticles-native-contact/full-query/cpu/run01/receipt.json)在首条模拟查询阻塞约 5.98 ms 后处理了 513/513 条运动轨迹，最后一槽执行 Kill，并验证迟到与跨世代拒收。实机用原 INI；启动标识 `mode=NativePickFullQuery`、`query_budget_us=0`，运行看 `stage=published`、`rays=segments` 和 `precheck_reject=0`，不是要求 `bounce=rays`。不把该夹具当作目标机耗时。
- [全量压测 ZIP](../../CommunityShaders/build/ALL/gpuparticles-addon/GPUParticles-1-22-2-collision-full-query-perf-test.zip)：88 项、5,991,722 字节，SHA-256 `ff7ca38c944046c6a53a842f70dca9cd1f1231ba6164a84f2858b7af304be613`。[封包审计](../../CommunityShaders/build/ALL/gpuparticles-native-contact/run09-full-query-final/full-query-package-audit.json)记录 15 个编译单元及链接零诊断、解压逐字节核对；发布 shader 与 `1-22-1` 成品完全相同，继承原 WARP 结果，不记为本次重跑。只替换 DLL、特性版本和非自动加载样例的注释，不包含用户活动发射器。未访问 MO2 或运行游戏。

## 7. 阶段结案与实机负载观察（2026-11-25）

用户要求「行了，把碰撞这部分落档吧」。**原生表面反弹阶段结案：`1-22-0` 是用户功能验收基线；`1-22-3` 是当前已交付的收尾包。** `1-22-3` 保留 `1-22-2` 的查询行为，独立的 64 槽限制和 350 µs 截断均未恢复；仍受共享粒子池、形态资源、场景加载和合法命中约束，碰撞默认 `Off`。空发射器修复仅有本地编译、回归和包验收，不将本次落档指令记作该修复或最新包的独立实机回归通过。

- **用户实机观察：** 用 `NativeContactSlotPerf.ini` 压测时报告明显掉帧。原附件为 `MaxParticles=409600`、`SpawnRate=1024`、`LifeMin=5`、`LifeMax=8`、`Mode=Bounce`。将 `MaxParticles` 降到 **10,000** 后，用户报告启用发射器时**室外帧时间增加 10 ms 以上、FPS 约降 20，室内影响不大**。这是一次室内外场景下的用户观察，不是逐项的 CPU/GPU 计时、全场景 p95 或性能通过结论。回报未注明同一发射器的 `Off`/`Bounce` 分段，本次未读实机日志。
- **已核实的代码和计算边界：** 初始发射率和寿命若保持不变，稳态约 6,656 颗活粒子，不等于 409,600 颗。按实际配额上传的发布行每槽 96 B，若全额获配，409,600 槽每批为 37.5 MiB，10,000 槽约为 0.92 MiB；这是[上传实现](../../CommunityShaders/src/Features/GPUParticlesContactRuntime.h#L215)的字节推算，不是实测耗时。[室外端点检查](../../CommunityShaders/src/Features/GPUParticlesContactNative.h#L38-L52)多两次 `TES::GetCell`，室内外都做碰撞查询、模拟和绘制。`TES::GetCell` 内部是否走直接索引及各阶段耗时未证，不能把室外差值全归给查 cell、`TES::Pick`、上传或绘制中的任何一项。
- **后续取舍：** 用户明确「优化先跳过，之后引进距离场再说」。保留当前可用的原生查询，不再推进盒查询或端点缓存，也不借恢复预算来掩盖漏查。CS 的地形阴影高度图、Skylighting 探针和草地碰撞纹理没有作为本阶段的场景碰撞输入；场景距离场尚未实现。优化及其验收留到引入距离场时另议，不是本阶段的结案条件。

本次仅整理文档，不改代码、发射器或已交付包，不补跑旧探针、游戏或离线门禁。实际接触的归属、支持范围与性能验收标准见[原生世界查询设计](../design/surface-bounce.md)。

---

## 8. 动态控制面并轨与 `1-50-0` 控制面自愈（2026-12-07）

- **既有静态结论保持不变**：`1-22-0`（当前环境静态 `SurfaceContact` 功能验收基线）与 `1-22-3`（空发射器修复收尾）的结案范围和性能观察不受动态控制面并轨影响。
- **动态 `SurfaceContact` 并轨（`1-49-0` ~ `1-50-0`）**：
  - `1-49-0` 通过 [NativeContactPublishCS.hlsl](../../CommunityShaders/features/GPUParticles/Shaders/GPUParticles/NativeContactPublishCS.hlsl) 的 `ContactPublishSpan` / `ActiveSlabChunk` 将动态实例接入原生表面接触合批发布，交付 [GPUParticles-1-49-0-U4-DynamicContact-Delta.zip](../../CommunityShaders/build/ALL/GPUParticles-1-49-0-U4-DynamicContact-Delta.zip)（`5,957,895 B`，SHA-256 `015A3D9405ED79D9EE8AA570BAF5771432F5C8C0BC4A63D37DDA53C14724565C`）。
  - `1-49-0` 实机排查发现三处控制面/绘制问题：① 未配 `"maxQuota"` 的动态规则默认按 `4096` 索要槽位，超过默认 `256` 槽 Tier-1 上限后直接静默降级；② 溢出策略未正交区分「拒生 / 降级 / 先抢占后拒生 / 先抢占后降级」，且缺失代次门控与 `NativeContactRuntime` 自愈；③ `DepthSort` 关闭时 `DrawDynamicUnsortedFallback()` 漏掉动态 `CpuNativePick` Billboard。
  - `1-50-0` 已在 [runtime-control-plane.md §10](../design/runtime-control-plane.md#10-稀缺子池统一准入自愈与正交溢出控制1-50-0) 与 [unified-instance-pipeline.md §5.5](../design/unified-instance-pipeline.md#55-阶段-u4-实施记录1-46-0--1-50-0) 完成控制面重构、自愈及兜底绘制修复，通过全部离线编译、FXC（`2160/2160`）与单元/WARP 门禁，交付增量包 [GPUParticles-1-50-0-U4-DynamicContact-ControlPlane-Delta.zip](../../CommunityShaders/build/ALL/GPUParticles-1-50-0-U4-DynamicContact-ControlPlane-Delta.zip)（`5,964,434 B`，SHA-256 `C4AA2D44F69D9C321D022961624CF00930A4FC6FB16233845FB38CB9413DB3CF`，基于 `1-49-0` 覆盖安装），**待实机验证**。
