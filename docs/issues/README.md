# 问题总账（Issues）

> 📚 [文档中心](../README.md) > issues/ > 本文件
>
> 本目录是「**发生了什么 / 怎么修的**」记录层。设计文档只讲「应该怎么工作」，两者不混。
> 索引自原 `PLAN.md §14 问题总账` 汇总，并补上后续的排查记录。
> 相关设计见 [`design/`](../design/)（原 `PLAN §5` / `particle-emission-pool`）。

## 按主题分册

| 分册 | 主题 | 原出处 |
|---|---|---|
| [deployment-packaging.md](./deployment-packaging.md) | 部署 / 打包 / 「只挂 DLL」类 | `PLAN §12`、`§13`、`§14.1–14.6` |
| [deferred-state-backup.md](./deferred-state-backup.md) | 渲染状态备份 / 场景全黑 / **draw 路径没绑自己要的常量缓冲** | `PLAN §14.9`、`§18.2` |
| [performance.md](./performance.md) | 性能归因与修复 | `PLAN §17`、`§19` |
| [camera-space-saga.md](./camera-space-saga.md) | 相机 / 坐标空间 / FollowPlayer 长链 | `PLAN §22–§31` + **§39**（粒子 pass 视图变换定位，进行中） |
| [emission-pool.md](./emission-pool.md) | 发射 / 粒子池 / 多发射器 / 容量 | `PLAN §21`、`§32–§34`、`§37` + `EMIT §12–§15` |
| [soft-particles-depth.md](./soft-particles-depth.md) | 软粒子 / 深度遮挡 | `PLAN §35`、`§36` + `EMIT §16` |
| [debug-probes.md](./debug-probes.md) | 探针 / 面板读数 / 干预式投影 | `PLAN §38` + `EMIT §17`、`§17.9`、`§17.11` |
| [node-attachment-test.md](./node-attachment-test.md) | 节点附着测试：把「相机空间 vs 投影」变成目视判定 | 新增（2026-10-18） |
| [blending-modes.md](./blending-modes.md) | 混合模式实机问题：alpha 暗边 / 亮度差异 / 跨发射器遮挡 + 雾项方向反了 | 新增（2026-10-22） |
| [texture-array.md](./texture-array.md) | 贴图数组与渲染数据缓冲：存档加载完**直接闪退**（Map 不可 Map 的缓冲）+ mip 链生成全丢 | 新增（2026-10-23） |
| [menu-input.md](./menu-input.md) | 进游戏后**鼠标消失**：首次设置吞掉了输入，而那个对话框没有被画出来（上游 CS 的条件不一致） | 新增（2026-10-23） |
| [l3a-ibl.md](./l3a-ibl.md) | L3a IBL 接入：独立数值回归、CPU 快照对齐与源重置代次；用户确认受光正确、无异常 | 已实机闭合（2026-10-30） |
| [l3b-point-shadows.md](./l3b-point-shadows.md) | L3b 局部阴影接通、R16 快照与运行时编译回归修复；用户确认正确受阴影、无急需解决的性能问题 | 当前已测环境实机验收完成（2026-11-03） |
| [global-alpha-sorting.md](./global-alpha-sorting.md) | 跨发射器全局 alpha 排序：停用、审计、恢复；1-7-3 后用户确认相关问题全部解决 | 已实机闭合（2026-10-24） |

## 原 `PLAN §14` 六条坑（一句话索引）

| # | 现象 | 分册 |
|---|---|---|
| 14.1 | 游戏内所有 feature 被禁用 + 核心 shader 报 `does not exist`（**只挂了 DLL，没挂 CS 数据包**） | [deployment-packaging.md](./deployment-packaging.md#141-游戏内所有-feature-被禁用--核心-shader-报-does-not-exist) |
| 14.2 | 「能否像 SKSE 插件那样做成独立 feature DLL？」→ **不能**（feature 硬编码进 `CommunityShaders.dll`） | [deployment-packaging.md](./deployment-packaging.md#142-能不能像-skse-插件那样做成独立-feature-dll) |
| 14.3 | 用「完整 CS AIO」覆盖是错的形态，应为「增量 addon」 | [deployment-packaging.md](./deployment-packaging.md#143-用完整-cs-aio-覆盖是错的形态应为增量-addon) |
| 14.4 | `extern\` 一度被写入 feature 代码与 `build/`（已还原） | [deployment-packaging.md](./deployment-packaging.md#144-extern-一度被写入-feature-代码与-build已还原) |
| 14.5 | 构建环境：submodule / 嵌套 submodule / vcpkg / CMake 版本 | [deployment-packaging.md](./deployment-packaging.md#145-构建环境submodule--嵌套-submodule--vcpkg--cmake-版本) |
| 14.6 | 构建产物的位置反复（`Dev-Fast` 清空 `dist/`） | [deployment-packaging.md](./deployment-packaging.md#146-构建产物的位置反复) |

> 其余分册的完整现象 / 根因 / 处置见各自文件。

## 时间线

| 日期 | 事件 | 分册 |
|---|---|---|
| 2026-10-29 | **1-13-4 用户实机验收通过**：粒子正确接收光照和阴影，自发光正确；当前光照 / 阴影 / 自发光能力完成，本轮异常闭合，未扩展为粒子投射阴影或照亮环境已完成 | [实机验收记录](./camera-space-saga.md#实机验收2026-10-29) / [光照设计](../design/particle-lighting.md) |
| 2026-10-28 | **阴影采样三处缺陷 + 两个探针的输入/归属**：① 采样器漏设 `MaxLOD`（默认 0 ⇒ cascade 0 读到 cascade 1 的 moments，cascade 0 错读 mip0，而非两个级联互换）；② 2D 点采样路径无覆盖判据（越界点读**图边缘**）；②′ 级联选择被当成「只准读这一级」（非混合时首选不覆盖就答 1.0，不看另一级）；③ ESRAM 阴影图无条件参与 `min()` 合并（缺失时零深度＝最近，整图说「全被遮挡」）；④ 锚点探针提交前不查输入可用性（空 t18 被读成「完全被遮挡」并发布为 valid）—— 收口时判定抽到共享头文件 `GPUParticlesShadowAnchorDecision.h`，提交与回读两处共用；⑤ Utility 探针样本不记世界坐标/revision（换点后旧样本冒充当前锚点），且**已完成**的样本也只在回读那一刻问过一次归属。**当日离线红/绿已通过，实机验收于次日闭合，见上一行** | [camera-space-saga.md §41](./camera-space-saga.md) / [debug-probes.md](./debug-probes.md) |
| 2026-09-28 | shader 编译失败（只挂 DLL）；打包改为 addon；问题总账建档 | [deployment-packaging.md](./deployment-packaging.md) |
| 2026-09-29 | 方向 A 功能完善；性能问题记录；版本基线与「全黑」结论 | [performance.md](./performance.md) / [deferred-state-backup.md](./deferred-state-backup.md) |
| 2026-09-30 | 性能根因（每帧 `Reset()` 重建 + 重编译）；视锥剔除 + 间接绘制落地 | [performance.md](./performance.md) |
| 2026-10-01 | `ParticleCapacity` 可配置；`FollowPlayer` 系列；停用 CullCS | [emission-pool.md](./emission-pool.md) / [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-02 | 相机 / 坐标空间连锁修复（§25–§29） | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-05 | 根因锁定 `register(b12)` 的 `CameraView` 矩阵 | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-06 | Phase 5 定案：绘制未绑深度缓冲 | [camera-space-saga.md](./camera-space-saga.md) |
| 2026-10-07 | 多发射器同点渲染 A+B+C 探针 + 修法 D | [emission-pool.md](./emission-pool.md) |
| 2026-10-08 | Step 2 完整发射；爆发触发模型；深度遮挡 + 软粒子修正 | [emission-pool.md](./emission-pool.md) / [soft-particles-depth.md](./soft-particles-depth.md) |
| 2026-10-09 | 软粒子深度来源修正；发射源改写；部署路径单独成册 | [soft-particles-depth.md](./soft-particles-depth.md) / [debug-probes.md](./debug-probes.md) |
| 2026-10-10 | 干预式投影探针 | [debug-probes.md](./debug-probes.md) |
| 2026-10-11 | 「相对地形漂移」收敛到**粒子 draw 的视图变换**（§39）；自包含矩阵 + GUI 矩阵源切换落地（§39.10） | [camera-space-saga.md](./camera-space-saga.md#39-定位粒子云相对地形漂移收敛到粒子那次-draw-的视图变换2026-10-11) |
| 2026-10-18 | 节点附着（NPC/对象/相机 NiAVObject）+ GUI 选择器落地；把投影差异变成目视判定 | [node-attachment-test.md](./node-attachment-test.md) |
| 2026-10-18 | **破案**：矩阵/相机/投影链全部正确，错在粒子 pass 自设的**视口**（NDC→像素）；改用引擎当前视口后位置修正 | [camera-space-saga.md §40](./camera-space-saga.md#40-破案视口变换ndc像素2026-10-18) |
| 2026-10-18 | 自建视锥剔除恢复后又停用：引擎 / CS 剔除 + 深度测试已覆盖，开启时 `Upscaling::EncodeTexture` 计时累积（未解释）；结论**不需要额外剔除** | [culling-indirect.md §20.16](../design/culling-indirect.md) / [performance.md §19.12](./performance.md) |
| 2026-10-18 | 每发射器贴图（D3）+ 数据驱动发射形状（Box / Cone / Cylinder / PointCloud CSV；Volume·Surface 可组合）落地 | [emitter-shapes.md](../design/emitter-shapes.md) |
| 2026-10-20 | **贴图 / 点云读不到**：路径改为相对游戏 `Data` 根目录（`GetDataPath()`，非 CWD），兼容 `Data\` 前缀与绝对路径，逐候选尝试并打印实际路径 | [emitter-shapes.md §1.3](../design/emitter-shapes.md) |
| 2026-10-20 | 路径解析自身翻车：`relative_path()` 不剥首个组件 ⇒ 候选成了 `Data\Data\...`，**emitter ini 全读不到**；改为按迭代器重建 + 选目录判据改成「真能列出 .ini」（VFS 下物理目录可能是空的）+ `is_regular_file` 改 `is_directory` | [emitter-shapes.md §1.4](../design/emitter-shapes.md) |
| 2026-10-20 | **「另一个 emitter 也跟着节点走」**：附着链本身逐 emitter 正确；成因是全局 `FollowPlayer` / 设置文件残留 spec。已加固（清空→逐条匹配、重名唯一化、附着表日志、Clear all attachments、读数不再只反映 emitter 0） | [node-attachment-test.md §5.1](./node-attachment-test.md) |
| 2026-10-20 | 修 `deadCountBuffer` 越界：freelist 头按 **emitter 数**重建（新增 emitter 而总槽位不变时不再与末元素共用） | [node-attachment-test.md §5.2](./node-attachment-test.md) |
| 2026-10-22 | **`SurfaceBias` 「没效果」**：实测表面比例严格等于 bias（0→0%、0.5→50.4%、1→100%），参数没坏；两个真缺陷已修——点云 CSV 读失败时**形状整体退回 Sphere**（原先表面分支也被球体体积顶替，emitter 无视自己的 Mode）、`Jitter = 0` 时**加载 warn**（体积样本与表面样本是同一个点） | [emitter-shapes.md §2.3.1](../design/emitter-shapes.md) |
| 2026-10-22 | **点云 vs 网格模型**的取舍落档：三个实质差别（边界外溢 / 密度≠体积密度 / 点云不跟随骨骼）与 Mesh 的实现成本；**决定暂不做 Mesh**，枚举值保留 | [emitter-shapes.md §2.4.1](../design/emitter-shapes.md) |
| 2026-10-22 | **深度排序 + `Alpha` 混合落地**：自研 D3D11 计数排序（按相机距离分桶，4 个 compute pass，逐发射器）；`Alpha` 从「告警回退 Additive」变成真正可用，`Premultiplied` 一并纳入排序。**FFX Parallel Sort 不可用** —— SDK 的 DX11 后端不覆盖 parallelsort | [depth-sorting.md](../design/depth-sorting.md) |
| 2026-10-22 | **实机三条混合问题**：① 暗边 = alpha 合成只能压暗不能提亮（数学性质）；② 亮度差异 = 两个模型各自正常；③ Cone 遮挡 Box = 每发射器排序的已知限制。**附带修掉一个潜伏缺陷**：`RenderPS.hlsl` 把雾当成了透射率（`fog.w` 实为雾浓度），晴天会把粒子乘黑 | [blending-modes.md](./blending-modes.md) |
| 2026-10-23 | **方案 B：跨发射器全局 alpha 排序落地**（#3 根治）。排序粒度从「每发射器」升级为「每渲染组」＝（混合模式 × 深度状态），组内共享直方图，粒子在**同一张列表**里按深度交错；alpha 组合并成一次 draw。为此新增第三个数据容器 `EmitterRenderData`（192 B 结构化缓冲，按 `emitterIndex` 索引）与 `Texture2DArray` 精灵贴图（每个 DDS 一个切片）。**实测**：`CopySubresourceRegion` 不能往数组指定切片写（只写 slice 0），只能用 `UpdateSubresource` + `D3D11CalcSubresource` | [depth-sorting.md](../design/depth-sorting.md) |
| 2026-10-23 | **存档加载完直接闪退**：根因是 `Buffer.h` 的 `StructuredBuffer::Update` 无条件 `Map(WRITE_DISCARD)`，而新加的渲染数据缓冲建成了 `D3D11_USAGE_DEFAULT` ⇒ `E_INVALIDARG` ⇒ 抛异常 ⇒ `Draw()` 没有 catch ⇒ `std::terminate`。**同时暴露**：`DirectX::Resize` / `GenerateMipMaps` 在本项目 vcpkg 构建里都返回 `E_NOTIMPL`（贴图全丢）、`raw.front()` 空 vector 解引用。处置：缓冲改 `DYNAMIC + CPU_ACCESS_WRITE`、上传包 try/catch 降级不自崩、mip 链与重采样自写、贴图为空时走占位数组 | [texture-array.md](./texture-array.md) |
| 2026-10-23 | **持续掉帧 + 鼠标消失**（外部代码审查四条，逐条核实后全部属实）。① 每帧阻塞式回读引擎 per-frame 缓冲（CPU-GPU 每帧同步）⇒ 改用 CS 已有的 CPU 侧镜像 `frameBufferCached`，镜像为空才回退回读；② clip probe 让**每个片元**写 UAV ⇒ 出货路径失去 early-Z ⇒ 拆成独立 PS 变体（`GPUPARTICLES_CLIP_PROBE`），版本抬 `1-6-0`、shader 校验 12→14 项；③ 每 30 帧无条件阻塞读回 ⇒ 改为「面板打开且落在 1/30 帧」；④ **鼠标消失** = 上游 CS 的 `ShouldSwallowInput()` 认首次设置、`ShouldSkipRendering()` 不认 ⇒ 输入被吞而窗口没画 ⇒ 补齐渲染条件 | [performance.md §20](./performance.md) / [menu-input.md](./menu-input.md) |
| 2026-10-23 | **alpha / premultiplied 粒子不可见**：`VSSetConstantBuffers` / `PSSetConstantBuffers` 只写在 **additive 循环体内**，而组级 draw 之前每个 alpha 发射器都被 `continue` 跳过 ⇒ 全 alpha 配置下那两条绑定**一次都没发生**，组级 draw 拿的是引擎遗留的 `b1`（相机矩阵 + flags）⇒ 外来矩阵投影 ⇒ 粒子不知落向何处。处置：绑定上提到两条绘制循环之前，**一次绑定、两条路径共用**（每发射器内容仍由 `emitterCB->Update()` 重发，Map 的是同一个 buffer）。**掉帧是否同根未证实** | [deferred-state-backup.md 附加](./deferred-state-backup.md) |
| 2026-10-24 | **跨发射器全局 alpha 排序停用**（用户要求）：`BuildRenderGroups()` 不再把同（混合模式 × 深度状态）的发射器并进一个组，**每个 alpha / premultiplied 发射器自成一个组**，`groupEntryBase` 恒为 0 ⇒ 两个发射器的精灵不再按深度交错（回到「一个源整块盖住另一个源」）。排序算法、直方图、每桶计数器、组结构、混合模式、贴图数组**全部未动**，共享列表的代码以 `#if 0 // TEMP DISABLED` 原样保留可一键恢复。**每发射器自己的 back-to-front 与 alpha / premultiplied 合成保持正确**；未改任何 `.hlsl`，feature 版本仍 `1-6-0` | [global-alpha-sorting.md](./global-alpha-sorting.md) |
