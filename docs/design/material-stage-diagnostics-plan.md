# 材质分阶段诊断实施计划

> 执行：M3.1 Flash 子 agent 实现，父审查与构建；不提交。

**目标：**在游戏实际粒子 pass 内区分素材 RGB、材质阶段额外压暗和仍未覆盖的混合/后处理问题。用户于 2026-10-25 批准分阶段对照设计。

**架构：**扩展现有 runtime-only MaterialDiagnostics 与 per-frame flags，不改变 GPU 结构布局、blend、排序、viewport、入口。普通模式数学保持不变；诊断预期值独立于被测材质 helper。保留 emitter blend，Alpha 为本次主要测试对象。

## 实施与验收

- [ ] 1. 检查现有 MaterialDiagnostics、RenderPS、ParticleFade、回归脚本和 i18n 约定。保留所有历史未提交改动。生产编辑仅 worker 所有，父不并行写相同文件。
- [ ] 2. 先添加离线回归：已知预乘输入、非白 tint 与 tint alpha、非平凡 fade/fog、多组 alpha 和零覆盖。独立公式预期；错误注入 RGB-only fade 必须被检测，正确路径通过。不可拿同一 helper 的两次调用互证。自动测试仅证明判据和覆盖范围，不等价实机验收。
- [ ] 3. 增加互斥诊断预设，选择时排除旧 white/alpha0/straight 等开关干扰；恢复按钮复位所有新字段。包括保留采样 alpha 的固定 RGB 输入（线性固定色，预乘为 fixedRGB * alpha）、采样/ tint 后/ soft-near fade 后/ fog 后的直色阶段视图，以及各阶段误差判据。视图处理零 alpha 和 NaN/Inf，不把零覆盖黑色误当错误。误差独立计算实际阶段与预期 RGB/alpha，正常显示明确绿色，超阈值红色，零/近零覆盖明确蓝色，不以相对除零噪声判断。图例说明 Alpha 下 opaque 诊断覆盖背景，保留 blend，非最终美术效果。
- [ ] 4. 材质阶段误差预期公式：sample -> tint: RGB=sample.rgb*tint.rgb*tint.a，A=sample.a*tint.a；fade: before * softNearFactor；fog: before * fogFactor。不要通过调用生产 Compose/ApplyCoverage 构造预期。记录全部阶段预期与累积预期的关系，避免只测局部漏掉中间额外操作。注意判据不证明 fade/depth/fog 因子本身正确，也不证明 DDS 原始语义、blend/postprocess 正确。
- [ ] 5. 普通模式不计算诊断专用除法/残差；无新 UAV/readback/逐帧日志。保持 cpp/h/RenderPS CRLF。所有新 UI T/TKEY，运行 extract/sort 检查。版本由 1-7-7 升 1-7-8，明确为诊断扩展不是已修复黑边。
- [ ] 6. 文档在 issues/blending-modes.md 记录用户最新纠正：黑边消失是原区域填色，不是裁剪或精灵消失。写清每个测试操作、期望颜色、正反结论和局限，不宣称自动定位所有实机故障。
- [ ] 7. 父独立审查、跑回归、主 C++ build（TASK_BUILD_EXIT）、14 shader 退出项、prepare（确认工作区 shader 已入 aio），需要时 AIO。生成测试包必须遵循权限，删除被拒不绕过。不能改/部署 MO2，实机交由用户。

## 文件范围

- CommunityShaders/src/Features/GPUParticles.{h,cpp}：runtime flags 与 GUI。
- CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl：在真实 pass 记录与显示阶段。
- 可新增同目录 MaterialDiagnostics.hlsli：独立诊断数学，不改变 ParticleFade 正常数学。
- CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini：版本。
- CommunityShaders/package/SKSE/Plugins/CommunityShaders/Translations/en.json：提取 UI。
- tools/gpuparticles-regression/：复用现有 harness 或添加独立判据测试。
- docs/issues/blending-modes.md：用户步骤与有限解释。

**不做：**正常材质修复、提高亮度、改贴图内容/精度、改解码、启用剔除、改排序/状态恢复/viewport、部署、游戏运行、提交。
