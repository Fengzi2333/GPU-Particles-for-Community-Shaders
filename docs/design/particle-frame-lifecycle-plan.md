# 粒子帧生命周期与更新／消费解耦 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox syntax for tracking. 用户已要求本会话更新文档后直接实施，不再等待执行方式选择。

**Goal:** 将一次粒子状态更新与晚期显示解耦，建立可供不同消费者查询的帧号、世代与来源契约，不实现 L4/F3。

**Architecture:** Feature::EarlyPrepass 是首选更新入口；晚期只在本帧从未尝试更新时补跑同一入口。成功提交状态通过当前 frame/generation 查询，Early 与 LateFallback 明确区分；相机、受光采样、排序、显示和诊断读回保持晚期职责。

**Tech Stack:** C++23、D3D11、现有 Community Shaders feature 生命周期；PowerShell 回归 runner、真实生产控制块提取和 WARP。

## Global Constraints

- 唯一工作范围 `D:\Documents\SSEMod\NewMod\`；根 extern 只读，不改、不单独编译。
- 保留已有未提交改动、CRLF/LF；不 commit/push、不部署、不启动游戏或读取外部运行日志。
- 不改 HLSL、GPU 数据布局、深度/材质/受光公式、默认 emitter、密度缓存或现有世界空间运动语义。
- 不实现 L4、F3，不新增假消费者开关。体积资产预算 128 MiB、未来遮光预算 32 MiB 保持不变。
- 用户可见新增字符串使用 T/TKEY；更新 en.json。逐帧 Reset 不得创建资源或编译 shader。
- 以[设计合同](./particle-frame-lifecycle.md)为验收依据；先行为 RED，再最小实现 GREEN，不用缺头文件/编译失败充当 RED。

---

## Task 1：唯一更新状态机与回归

**Files:** Create `CommunityShaders/src/Features/GPUParticlesFrameLifecycle.h`、`tools/gpuparticles-regression/particle_frame_lifecycle_probe.cpp`、`run_particle_frame_lifecycle_probe.ps1`。

**Interfaces:** namespace `GPUParticlesFrame`，`enum class Phase { Early, LateFallback }`；纯 CPU `Lifecycle` 至少提供以下语义（实现可增加只读访问器，不增加测试专用生产接口）：

```cpp
bool TryBegin(uint32_t frame, Phase phase); // 同帧最多一次尝试，失败也占闸门
void Publish(uint32_t frame, bool advanced); // 当前尝试提交成功；记录当前资源世代
void Fail(); // 不发布，但不释放本帧尝试闸门
void Invalidate(); // 撤销发布并增加世代；保留本帧尝试闸门
bool IsReady(uint32_t frame, bool requireEarly) const;
```

- [x] 写可执行行为用例：Early→Early→Late 只推进一次；Late→Early 仍只一次且不能升级为 Early；失败后当帧不重试；旧 frame 与旧 generation 不可用；Invalidate 后同帧不再开始，下一帧可开始；Frozen 发布 advanced=false。
- [x] 在生产接入尚缺时用旧生产控制块的测试夹具复现“晚期模拟并非早期发布”，记录可编译的行为 RED。纯头测试本身另验证状态机全部分支；不能只检查字符串。
- [x] 实现纯状态机，Publish 必须检查确有本帧尝试，不能凭调用伪造就绪。generation 采用足够宽的无符号整数，状态默认未发布。
- [x] runner 在 `CommunityShaders/build/ALL/particle-frame-tests` 生成提取夹具并编译运行；保留故障注入副本负对照，删除防重或失效检查必须导致明确断言失败。

## Task 2：生产更新、状态发布和晚期消费

**Files:** Modify `CommunityShaders/src/Features/GPUParticles.cpp`、`.h`；Create `GPUParticlesUpdateBindings.h`；按实际提取边界同步 emitter reload、shader retry、volume diagnostics 的 probe/runner，保留旧断言。

**Interfaces:** `GPUParticles::EarlyPrepass() override` 调用唯一更新入口 `EnsureUpdatedForFrame(GPUParticlesFrame::Phase)`。提供带 Doxygen 的只读状态查询，返回当前 frame/generation/phase/advanced/slotCount 和持有引用的粒子 SRV；requireEarly 查询拒绝 LateFallback。不得以此接口开放可写 UAV 或声称 GPU 完成。

- [x] 从 Draw 迁出资源/池准备、唯一 deltaTime/frameIndex 准备与完整 Emit/Simulate 循环。BuildRenderGroups 写 groupEntryBase，保持先于 BuildEmitterData；不要让缺失 renderPS/MAIN/viewport/相机解析阻止 compute 更新。保留 shader generation 懒编译及失败锁存。
- [x] EarlyPrepass 校验 loaded/enabled、context/state、主菜单/加载、世界相机存在；不读取相机矩阵和颜色/深度目标作为更新前置条件。暂停不推进物理/发射；可发布冻结状态供显示。无可用资源不发布。
- [x] 更新使用独立 compute 状态守卫，保存实际触碰 CS shader（含 class instances）、b0/b1、t0、u0/u1/u2，正确恢复原 UAV 计数器语义。处理因自有粒子/死列表 UAV 绑定而自动解绑的跨阶段 SRV 别名；不依赖晚期 PostFx 守卫。用 WARP 的非默认绑定验证退出/异常恢复，不做每帧 GPU 回读。
- [x] 核心更新只上传 timing 所需 PerFrameData；晚期在原时点补全 camera 和显示 flags，保留同一 simulation frameIndex。诊断 panel/readback 请求只消费一次、保留节流；点光 UpdatePointLighting、VertexResultSlot、相机及排序留晚期。
- [x] Draw 在资源消费之前要求本帧当前世代状态。Early 缺失时通过同一入口 LateFallback；若 Early 已尝试失败或更新后又失效，同帧不补跑。旧的绘制闸门继续只管理绘制，不再承担模拟防重。
- [x] LoadEmitters、池/设备重建、shader 世代变化撤销发布；保持 1-16-3 一次性重载和失败关闭。中途失效不允许再次推进本帧时间。Reset 不改成逐帧重建。
- [x] GUI 显示最新更新 frame/generation/来源、推进/冻结/不可用及 CPU 提交边界，全部走 T/TKEY；未实现 L4/F3 不出现可用开关。
- [x] 提取并执行真实 Early/Ensure/Draw 编排代码，证明更新在无 MAIN/viewport、无相机矩阵但有世界相机时独立成功；早期失败、重复入口、重载、暂停、无早期补跑和世代拒绝路径符合合同。真实节点解析仍交用户，不把空桩断言当验证。
- [x] 同步 `run_emitter_reload_probe.ps1` 的资源准备提取入口、`run_particle_shader_retry_probe.ps1` 的 compute/render 准入提取；volume 相机构造及 late Draw 诊断锚点应保持或以等价行为测试替换，不删原断言。

## Task 3：门禁、文档与交付

**Files:** Modify `docs/PLAN.md`、`docs/README.md`、`docs/design/l4-translucent-shadowing.md` 与本设计/计划；`CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini`；`en.json`；`run_all_regressions.ps1`。全量门禁中若发现夹具自身时序缺陷，仅修正测试 host，不放宽生产结果断言；本轮涉及 `shadow_diagnostic_probe.cpp` 的 WARP 非阻塞回读等待间隔。

- [x] 版本设为 `1-16-4`，不改 CMake VERSION；把生命周期定位从 L4 专用前置工作移到核心设计文档，L4 只引用公共契约；记录 1-16-3 重载用户验收。
- [x] 注册新 runner。执行 `python CommunityShaders/tools/extract-i18n.py --write`、`--check`、`--orphans` 和 `sort-i18n.py --check`，查看实际退出码。
- [x] 先运行新增/被改专项，再独立审查生产编排和测试证据；关闭具体缺陷后运行 `run_all_regressions.ps1`，检查全部 runner 汇总为 PASS、ALL_REGRESSIONS_FAILED=0。
- [x] 执行 `tools/cs-build-task.bat` 和 `tools/cs-check-shaders.bat`；后者恒退出 0，逐项读取 `_shader-check.log` 的 43 个 EXIT。保留既有 X4000 警告，不宣称零警告。
- [x] 全回归会临时注入 shader 故障，必须结束并恢复后才运行 `tools/cs-prepare-shaders.bat`、`tools/cs-build-aio.bat`。核对 PREPARE_SHADERS_EXIT/AIO_BUILD_EXIT、AIO DLL/版本/翻译与生产源一致，shader 载荷未变。
- [x] `git diff --check`；ZIP 用独占创建、CRC 和逐字节输入比对。只打包 DLL/feature ini/英文源/许可证的增量包，另附源码及检查记录，不覆盖 emitter 配置/缓存，不部署。
- [x] 用户实机步骤：关闭旧诊断绕过，检查 Sprite/Volume 显示与寿命、同帧无双倍发射、暂停/恢复、移动相机、节点源与长寿命 Reload；回报更新/绘制 GPU 耗时。未经用户回报不写实机验收完成，不泛称 VR 已验证。

## 实机验收状态

- [x] 用户于 2026-11-05 对 1-16-4 回报“通过，下一步”，核心生命周期按本轮用户回报验收通过。对应[实机验收步骤](./particle-frame-lifecycle.md#8-用户实机验收步骤)。用户未提供逐项测量或 GPU 耗时数值，不据此声称性能达标或 VR 已验证。

## 自检

本计划只交付生命周期基础设施；所有 scope 点均对应上述回归或门禁。接口名字跨任务保持一致，未实现的消费者只列边界，不留 TODO/占位实现。执行方式为本会话单写者实现＋独立只读审查，父会话负责文档、门禁与整合；不提交或新建范围外 worktree。
