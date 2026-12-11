# 运行期实例化内核与三层解耦控制面设计（Runtime Control Plane）

> 📚 [文档中心](../README.md) > design/ > 本文
>
> **状态**：**Phase A / A+ / B / C 已实现并完成当前已测环境实机验收**（2026-12-03，`1-36-0`；保留边界见 [§9](#9-实现与实机验收落档2026-12-031-36-0)）。
> 本文取代早期“纯静态 INI + 模糊 Papyrus 开发者层”的设想，定义 GPUParticles 的**运行期实例化内核**与**一核三层控制面**（声明式规则绑定 / 版本化 C++ SKSE Messaging API / 托管式 Papyrus 薄触发器）。
>
> 相关前置设计：
> - [总体技术方案 §5.5](./tech-design.md#55-模块-4内容接口数据驱动mod-作者入口)
> - [发射子系统与全局粒子池](./emission-pool.md)
> - [粒子核心帧生命周期](./particle-frame-lifecycle.md)
> - [统一材质输入](./particle-material-inputs.md)
> - [Mesh 发射形状](./mesh-emission.md)

---

## 1. 背景与定位重塑

截至 `1-34-0`，数据与渲染面已具备 `EarlyPrepass`（含 `Main_RenderShadowMaps` 阴影前入口）唯一更新门禁、`L3a/L3b/L4/F3/T5` 受光与透射、Froxel 真体积渲染、8-MRT Deferred Opaque Mesh 及零帧延迟 `VS Stream-Out` 蒙皮网格发射；但控制面仍停留在启动期静态 INI + 面板测试入口。

不再以 Papyrus 作为主要开发者接口的原因：
1. **时序撕裂**：Papyrus VM 受 `fUpdateBudgetMS` 限制且存在 1~3 帧（高负载数百毫秒）延迟，破坏 `SourceHistory` 逐帧采样、挥砍轨迹与 `VS Stream-Out` 的零帧同步。
2. **所有权与存档污染**：传统 `Create / Destroy(handle)` 在脚本漏清理或中途卸载 mod 时会造成 `.ess` 存档残留、僵尸实例泄漏与跨代 ABA 误杀。
3. **生态错配**：现代 Skyrim VFX / 动画 / 灯光生态的主流是零脚本声明式配置（SPID / OAR / Light Placer）与 C++ SKSE 插件。

**总体架构（一核三层）**：

```
[ Layer 1：声明式规则绑定 ]   [ Layer 2：C++ SKSE API ]   [ Layer 3：Papyrus 薄触发器 ]
  Bindings/*.json (主力 80%)     GPUParticlesAPI.h (开发者)     GPUParticles.psc (CK 叙事)
             \                              |                              /
              +---- 同步 TokenTable + 线程安全 FIFO 帧前 Command Queue ----+
                                            |
              [ EnsureUpdatedForFrame() 最前端唯一消费点（含阴影前入口） ]
                                            |
              +================ 运行期实例化内核 (Core Kernel) ================+
              |  1. Archetype (只读原型) / Instance (运行期实例) 分离           |
              |  2. 两级 Superblock + Size-Class Slab 主池 + 形态子池原子预检   |
              |  3. DormantBinding <-> ActiveInstance 空间迟滞与优先级抢占      |
              |  4. 强制宿主绑定 + 纯模拟时间倒计时 (Active->Draining->Reaped)  |
              |  5. 四通道分格式定长图集 + 后台转码 + 切片引用计数延迟退役      |
              |  6. 解析形状快路径 (EmitPrefix/ActiveSlab) + 非 Bindless 专用路 |
              +================================================================+
```

**不可违反的既有硬约束**：
- **64B 主粒子结构不变**：`ParticleData` 维持 64B，不扩字段；复用 `emitterIndex` 语义为 `instanceSlot`。
- **零每帧 GPU 阻断读回**：生命周期回收与状态推进绝不回读 `deadCountBuffer`。
- **向后兼容**：现有 `Emitters\*.ini` 静态常驻配置继续作为“启动期常驻实例”运行，行为不变。

---

## 2. 运行期实例化内核（Core Kernel）

### 2.1 原型（Archetype）与运行期实例（Instance）分离

- `Data\SKSE\Plugins\GPUParticles\Emitters\*.ini` 定位为只读**原型资产（Archetype）**。
- 启动时全量解析轻量化标量与元数据进入 CPU `Archetype` 表（真正 0 动态显存）；不绑定场景的原型不占用主粒子槽位与形态侧车。
- 对 `Archetype` 名称表实施并发安全保护：采用 **`std::shared_mutex` 或不可变快照指针（`std::atomic<std::shared_ptr<const ArchetypeRegistry>>`）**，防止 Papyrus VM 线程同步预检原型名时与 ImGui `Reload Emitters` 发生数据竞争。

### 2.2 内存模型：两级 Slab 主池 + 多形态子池联邦

为同时满足「现有几十个 HLSL 硬依赖单段连续区间 `[slotBase, slotBase + quota)`」与「运行期 $O(1)$ 无外部碎片分配」，放弃裸非连续 Page 与单纯 Buddy Allocator，采用 **`kmem_cache` 风格的两级 Segregated Slab 分配器**：

1. **主粒子池（64B `ParticleData`）**：
   - 全局池拆分为**常驻静态区** + **动态 Superblock 池**（每个 Superblock 固定 **4096 槽**，默认 `256` 个 Superblock = `1,048,576` 槽）。
   - 动态实例单块配额固定档位：**`64 / 256 / 1024 / 4096`**。当 `MaxParticles > 4096` 时默认**自动钳位到 `4096`**（并输出 `warn` 日志），避免普通绑定浪费动态池；若单条绑定规则在 `Bindings/*.json` 中显式配置 `"allowLargeQuota": true`，则按 `ceil(MaxParticles / 4096)` 连续分配相邻的多个 Superblock。
   - 空闲 Superblock 归属全局池；被某档位认领后，内部仅服务该档位，用单条 `uint64_t` 位图实现真 $O(1)$ 分配与回收；Superblock 内子槽全部释放后整块归还全局池，供任意其他档位复用。
   - 效果：每实例必得主池内严格连续 `[slotBase, slotBase + quota)`、零外部碎片、小火花（64 槽）永远不会把大魔法（4096 槽）切碎。
2. **多形态子池联邦（Pool Arena）与原子事务预检**：
   - 现有 `1-34-0` 的 5 类侧车并非按主池等比切分（`CrossState` 32B、`Ribbon` 紧致流/点表且 `SourceHistory` 不占主池、`Mesh` 48B 状态 + Opaque 历史/桥接、`SurfaceBounce` 96B CPU 上传缓冲、`MeshEmission` SO 捕获目标池硬上限 `kMaxSceneTargets = 8`、`MaxParticleSceneLights = 64`）。
   - 各形态维护独立的轻量动态槽池；实例创建时执行**原子事务预检**——任意必需子池配额不足，整次实例化立刻回滚拒绝，不留下半成品分配。

### 2.3 资产常驻与动态图集策略（消除帧内 Atlas 重建卡顿）

严禁在运行期 `SpawnInstance` 时整张重建 `Texture2DArray` 或 3D `VolumeDensityAtlas`（避免数百毫秒卡顿与 `resourceGeneration` 递增导致同屏活粒子重置）：

1. **四通道分格式定长精灵图集 + 空闲切片链表**：
   按 [particle-material-inputs.md](./particle-material-inputs.md) 的真实通道语义拆分格式，无需耗时的 CPU BC 压缩即可控制显存：

   | 通道数组 | 固定 DXGI 格式 | 256×256 满 mip / 片 | 512×512 满 mip / 片 | 典型预算（256 档 / 512 档） |
   | --- | --- | --- | --- | --- |
   | `BaseColor` | `R8G8B8A8_UNORM_SRGB` | ~341 KB | ~1.33 MiB | 64 片：21.3 MiB / 85.3 MiB |
   | `Emission` | `R8G8B8A8_UNORM_SRGB` | ~341 KB | ~1.33 MiB | 32 片：10.7 MiB / 42.7 MiB |
   | `Opacity` | `R8_UNORM` | ~85 KB | ~341 KB | 64 片：5.3 MiB / 21.3 MiB |
   | `OpticalDepth` | `R8_UNORM` | ~85 KB | ~341 KB | 32 片：2.7 MiB / 10.7 MiB |
   | **四通道合计** | — | — | — | **~40 MiB / ~160 MiB** |

   - **按需占片**：纯色/无自发光原型不占多余通道的 slice。
   - **强制色彩空间转码**：`BaseColor` / `Emission` 锁死 `_SRGB`，后台线程解码线性 RGB DDS 时直接在重采样阶段做线性→sRGB 编码，彻底消除“先加载哪个 Mod 决定数组格式”的顺序依赖。
   - **单通道规范化**：现网 [GPUParticlesMaterialTexture.h](../../CommunityShaders/src/Features/GPUParticlesMaterialTexture.h#L70) 将 `scalar` 建为 `R8G8B8A8_UNORM`；切换为 `R8_UNORM` 时，后台预处理将源贴图对应通道提取至 `.r`，并确认 `MaterialInputs.hlsli` 统一读 `.r`（旧预设若从 `BaseColor.a` 读透明度则继续由 `RGBA8_SRGB` 兼容）。
   - **异步上传与延迟退役**：后台线程完成 CPU 解码/重采样/mip 生成后，渲染线程仅做单次 `UpdateSubresource` 写入空闲 slice；LRU 淘汰仅允许在 **`refCount == 0` 且使用该切片的全部实例已走完 `Draining → Reaped` 并延迟至少 1 帧**后执行，防止消散中粒子原地换贴图。
2. **重型资产（Volume `.gpvol` / Mesh `.nif/.obj`）**：
   - 采用**引用计数 + LRU 驻留缓存 + 异步加载**。
   - 资产后台加载未就绪期间，实例处于 **`PendingAsset`** 状态（不阻塞主线程、不卡顿），就绪后自动转入 `Active`。

### 2.4 调度合批：快路径 + 非 Bindless 专用路径

打破 `emission-pool.md` D5「每实例一次 CB Update + Dispatch/Draw」在 60+ 动态实例下的 CPU 提交瓶颈，同时尊重 D3D11 SM5 无 Bindless SRV 的物理限制：

1. **统一按 `instanceSlot` 查表**：
   - `ParticleData::emitterIndex`（64B 不变）直接复用为 `instanceSlot`（动态实例上限建议 512 或 1024）。
   - GPU 侧新增 `StructuredBuffer<InstanceSimData>`，并与既有 `EmitterRenderData`（272 B，[GPUParticles.h](../../CommunityShaders/src/Features/GPUParticles.h#L275)）和 `CrossEmitterData` 统一按 `instanceSlot` 索引。
2. **`EmitCS` 分两条路径**：
   - **解析形状合批快路径**（覆盖 Sphere / Point / Box / Cone / Cylinder 等 ~90% 动态实例）：CPU 对本帧 `spawnCount > 0` 的实例做前缀和，上传轻量 `EmitPrefixTable`，**1 次 `EmitCS` Dispatch** 完成全部发射（线程二分查表得 `instanceSlot` 与局部序号）。
   - **非 Bindless 专用路径**（`PointCloud` 绑各自 `t0`，`MeshEmission` 绑各自 `t1..t4`）：保持各自独立绑定与 Dispatch（场景 SO 目标硬上限仅 8 个，非瓶颈）。
3. **`SimulateCS` 与 `Additive Draw` 按活跃块扫描（不空扫全池、不重启 `CullCS`）**：
   - CPU 每帧上传轻量 **`ActiveSlabTable`**，并**统一按最小粒度 `64`（= `kThreadGroupSize`）展开**为 `(chunkBase, instanceSlot)` 条目（例如 4096 槽 Slab 拆成 64 条；即便 256K 动态池全满也仅 4096 × 8 B = 32 KB）。
   - `SimulateCS` 每 1 个 64 线程组精确处理 1 个 chunk；`Additive RenderVS` 用单一常数步长 `64` 查表得 `globalSlot`——全屏解析型 `Additive` 粒子按 `DepthTest` On/Off 整帧仅需 **2 次 `DrawInstanced`**。

### 2.5 宿主绑定、状态机与生命周期清场

1. **强制宿主绑定（严禁裸指针）**：
   - 物体 / 角色 / 投射物：触发线程立刻转为 `RE::ObjectRefHandle`（值类型）。
   - 节点附着：跨帧只存 `(ObjectRefHandle, nodeNameHash)`，帧前现查矩阵；玩家目标必须走 `1-33-4` 已验证的 **1P/3P 双骨骼对称解析**（`player->Get3D(false)` / `player->Get3D(true)`），切换人称时自动迁移发射点并触发 `SourceHistory` 断带。
   - `ActiveEffect`：绝不缓存裸 `RE::ActiveEffect*`；统一采用 **`(ActorHandle, usUniqueID, effectSettingFormID)` 三元组**作为逻辑键（防止 `uint16_t usUniqueID` 超长存档回绕撞键），并在 `ActiveEffect::Finish` / 析构钩子中按逻辑键投递 `StopByOwnerKey`。
2. **状态机（纯 CPU 模拟时间倒计时，零 GPU 回读）**：
   - `PendingAsset → Active → Draining → Reaped`
   - 进入 `Draining` 时停止继续发射，启动纯 CPU 倒计时 `drainRemaining = archetype.lifeMax`（Ribbon 取 `max(lifeMax, ribbon.lifetime)`），严格累加受暂停冻结的 `simDt`，归零即安全回收。
   - **强杀 / 清场 GPU 局部清零**：当 `drain == false`（强杀）或全局清场时，在回收 Slab 供复用前**必须派发一次 GPU 局部清零 CS**（置该段 `maxLife = 0`、重置该段 `deadList` 与侧车 `valid = 0`），防止旧实例残余活粒子在新实例复用该槽位时诈尸。
3. **帧前唯一消费点与清场边界**：
   - 命令队列消费锚定在 **`GPUParticles::EnsureUpdatedForFrame()` 最前端（门禁放行后、任何模拟前）**，覆盖 `Main_RenderShadowMaps` 阴影前入口与普通 `EarlyPrepass` 入口，每帧严格只消费一次。
   - **读档 / 新游戏**：挂接 [XSEPlugin.cpp](../../CommunityShaders/src/XSEPlugin.cpp#L142-L152) 的 `kPreLoadGame` / `kNewGame` 强制清场；`kPostLoadGame` 后对 Layer 1 执行一次**全场景再水合**（遍历已加载 `ObjectReference` 与活跃 `ActiveEffectList`，补齐不会再触发 `ActiveEffect::Start` 的已存盘魔法）。
   - **退出主菜单（两步清场）**：监听 `UI::MenuOpenCloseEvent` 的 `TESMainMenu` 打开（**严禁**放进每帧 `Present` 调用的 `Feature::Reset()`）。因主菜单期间 `EnsureUpdatedForFrame()` 会早退，清场分两步：① 事件到达时在 CPU 侧立刻释放所有动态实例记录、节点引用并重置 Slab 分配器，置 `pendingGpuPoolWipe = true`；② 下一次进入真实游戏世界帧且过门禁前，执行一次 GPU 全池清零再放行新实例。
   - **热重载（`Reload Emitters`）**：清空全部动态实例、使既有 `InstanceToken` 全部失效（后续调用安全返回 `false` / no-op），重载完成后对 Layer 1 自动执行一次全场景再水合。

### 2.6 空间迟滞与优先级准入调度（`DormantBinding` vs. `ActiveInstance`）

为避免大城/地牢加载上百个道具绑定瞬间挤爆 64 场景光、8 SO 槽或主池，Layer 1 绑定与 GPU 实例解耦：
- **`DormantBinding`**（纯 CPU 轻量记录，0 显存）↔ **`ActiveInstance`**（占 GPU Slab）。
- **距离迟滞切态**：例如 `< 2400` 单位激活、`> 3000` 单位转 `Draining` 休眠，消除临界距离抖动。
- **固定优先级层级与抢占**：
  `Combat / OneShot / Player` > `ActiveMagic` > `NearbyProp` > `DistantAmbient`
  当主池、F3 光源或 SO 8 槽紧张时，高优先级请求可将最远的低优先级实例强制打入 `Draining` 腾位，保证主角面前的刀光、法术与受击火花不被远处火盆饿死。

---

## 3. 三层解耦控制面规范

### 3.1 Layer 1：声明式规则绑定（`GPUParticles Binder`，主力 80% 生态）

- **配置路径**：`Data\SKSE\Plugins\GPUParticles\Bindings\*.json`（复用 CS 已有 `nlohmann::json`）。
- **USVFS 扫描与隔离铁律**：严格沿用 [deployment-packaging.md §14.9](../issues/deployment-packaging.md#L160-L183) 与 [GPUParticles.cpp](../../CommunityShaders/src/Features/GPUParticles.cpp#L724-L725) 的规范——使用抛出异常版 `std::filesystem::directory_iterator(path)`，**禁用**带 `error_code` 重载，**禁用** `is_regular_file()`，仅用 `is_directory()` 与 `extension()`；单条坏 JSON 或非法相对路径逐条隔离告警，不拖垮整个目录。
- **5 个原生事件/条件绑定维度**：
  1. **Model / Form / Node**（类 Light Placer）：挂接 `Load3D` / 装备变更 / Cell 加载，按 `.nif` 路径、`FormID`、`EditorID`、`Keyword` 匹配；正式收编 [mesh-emission.md](./mesh-emission.md) 的 `NodeAttachment` 与 Phase 2 `SubmeshFilter`。
  2. **Magic / Projectile / Explosion**：挂接 `ActiveEffect` 起止（含 `kPostLoadGame` 再水合）、`Projectile` 生成与命中、`Hazard` / `Explosion` 生命周期。
  3. **Animation Event**：监听 `BSAnimationGraphEvent`（工作线程立即转为 `ObjectRefHandle` 入队，0 帧延迟驱动 `SourceHistory` Ribbon 刀光、脚步扬尘、受击火花）。
  4. **Environment / Weather**：低频 CPU 门控轮询 `Weather` / `Interior` / `Location` / `TimeOfDay`。
  5. **Quest / World State**：支持 `QuestStage` / `GlobalVariable` / `ActorValue` 声明式条件——持久性剧情光柱、祭坛机关写 5 行 JSON 即可天然具备读档自动恢复，避免 Papyrus 读档丢失问题。

### 3.2 Layer 2：版本化 C++ SKSE Messaging API（`GPUParticlesAPI.h`，主开发者接口）

- **通道与时序**：
  - `GPUParticles` 编译在 `CommunityShaders.dll` 内，调用方在 `kPostLoad` 通过 `SKSE::GetMessagingInterface()->Dispatch("CommunityShaders", kGPUParticlesQueryInterfaceMsg, ...)` 请求版本化函数表指针（与 CS 既有消息 ID 空间隔离）。
  - `kPostLoad` 仅完成指针握手；所有实例化调用仅在 `kDataLoaded` 后有效，提前调用或 feature 未加载时稳定返回 `kInvalidToken (0)`。
- **跨 DLL ABI 红线**：
  - 零链接依赖单头文件 `GPUParticlesAPI.h`。
  - **严禁**出现 `std::string`、`std::vector`、`DirectX::SimpleMath` 或 `RE::*` 类型；全部采用 **C 风格 POD**（`uint32_t version`、`uint32_t structSize`、`const char*` UTF-8、`uint32_t refHandle`、`float[3]`/`float[16]`）与 `noexcept` 函数指针；结构体字段只追加、不改旧偏移。
- **防 ABA 同步令牌 + FIFO 队列**：
  - `using InstanceToken = uint64_t;`（高 32 位 `generation` + 低 32 位 `instanceSlot`）。
  - **`SpawnInstance` 在调用线程同步从轻量 `TokenTable` 分配令牌并压入 `InitInstance` 命令**，保证同帧连续调用 `SpawnInstance → SetDynamicOverrides → TriggerBurst` 按严格 FIFO 顺序在帧前生效。
- **核心函数表**：
  - `InstanceToken SpawnInstance(const SpawnDesc* desc) noexcept`
  - `bool SetDynamicOverrides(InstanceToken token, const DynamicOverrides* overrides) noexcept`（`rateScale` / `colorTint` / `emissiveScale` / `worldTransform` / `active`）
  - `bool TriggerBurst(InstanceToken token, uint32_t count) noexcept`（统一收编既有 `TriggerBurstByName/ByIndex`）
  - `bool StopInstance(InstanceToken token, bool drain) noexcept`

### 3.3 Layer 3：降级后的托管式 Papyrus 薄触发器（`GPUParticles.psc`）

面向 Creation Kit 任务 / 剧情 / 随从作者，锁死 **3 条红线**：
1. 仅作瞬态触发与托管附着，**绝不提供每帧轮询 setter**。
2. 绝不暴露裸句柄或手动 `Destroy`，统一用幂等键 `(ObjectReference target, String tag)`（同 key 重复 `Attach` 覆盖旧实例，宿主卸载自动回收）。
3. 纯 `native global`、**非 Latent**、**零 `.ess` / co-save 持久化**；调用在同步预检（通过原型名只读快照校验 `asPreset` 存在性与参数合法性）后直接转发至 Layer 2 FIFO Command Queue。

完整脚本接口（5 个函数）：

```papyrus
Scriptname GPUParticles Hidden

; 在目标（或节点）上播放一次性爆发/带 TTL 的特效，发射即忘；返回是否通过同步预检并入队
Bool Function PlayOneShot(String asPreset, ObjectReference akTarget, String asNodeName = "", Float afDuration = -1.0) global native

; 在指定世界坐标播放一次性特效，免去 CK 中额外 PlaceAtMe 隐形 XMarker
Bool Function PlayOneShotAtPosition(String asPreset, Float afX, Float afY, Float afZ, Float afDuration = -1.0) global native

; 按 (akTarget, asTag) 幂等附着持续型粒子；同 key 重复调用覆盖原实例，宿主卸载自动回收
Bool Function Attach(String asPreset, ObjectReference akTarget, String asNodeName, String asTag) global native

; 停止指定 (akTarget, asTag) 实例；abDrain = true 时停发并自然消散，false 时强杀清零
Bool Function Detach(ObjectReference akTarget, String asTag, Bool abDrain = true) global native

; 对已附着实例手动触发一次爆发（aiCount <= 0 使用原型默认爆发量：[Burst] Count，未设置或为 0 时为 32，均不超过 MaxParticles）；与 Detach 相同，返回是否已入队，不表示该标签已附着
Bool Function TriggerBurst(ObjectReference akTarget, String asTag, Int aiCount = -1) global native
```

---

## 4. 分期实施路线与验收门禁

| 阶段 | 目标 | 核心交付 | 必须通过的离线 / 实机门禁 |
| --- | --- | --- | --- |
| **Phase A（内核底座）** | 跑通动态实例化内存与生命周期 | 原型/实例分离、两级 Slab 主池 + 子池原子预检、`Active/Draining/Reaped` 纯模拟时间倒计时 + 强杀清零 CS、`EnsureUpdatedForFrame` 队列消费、主菜单两步清场、Reload 清空合同 | 离线单元测试（Slab 分配/回收/防碎片、Token ABA、状态机暂停冻结）；WARP 验证强杀清零后复用无诈尸粒子 |
| **Phase A+（资产与合批）** | 打破帧内重建与逐实例提交瓶颈 | 四通道分格式定长图集（`RGBA8_SRGB` + `R8_UNORM`）+ 后台转码 + 切片延迟退役；`EmitPrefixTable` + `ActiveSlabTable`（步长 64）快路径合批；`emitterIndex → instanceSlot` | 60+ 活跃动态实例离线/实机帧时间与 Draw/Dispatch 计数对比；新贴图懒加载零整表重建、消散期零贴图跳变 |
| **Phase B（Layer 2 + Layer 3）** | 交付开发者与叙事最小可用接口 | `GPUParticlesAPI.h`（`"CommunityShaders"` 通道 + 纯 C POD ABI）与 `GPUParticles.psc` 5 个 `native global` 函数（含 1P/3P 玩家对称路由） | 跨 DLL 最小测试插件验证同帧 `Spawn → Overrides → Burst`；CK 测试任务验证 `PlayOneShot` / `Attach` / `Detach` / 卸载回收 / 主菜单与读档清场 |
| **Phase C（Layer 1 规则引擎）** | 全面释放内容生态 | `Bindings/*.json`（USVFS 扫描 + 坏项隔离）、`DormantBinding ↔ ActiveInstance` 空间迟滞与优先级抢占、按 `Model/Node（含 SubmeshFilter）→ Magic/Projectile（含 kPostLoadGame 再水合）→ AnimEvent → Weather/QuestStage` 顺序落地 | 大城/地牢多火盆压测下主角高优先级法术不被饿死；读档后持续法术与任务光柱完整恢复；`cs-check-shaders.bat` 全矩阵 `FAILED=0` |

---

## 9. 实现与实机验收落档（2026-12-03，`1-36-0`）

### 9.1 落地文件清单

- **Phase A（内核底座）**：`CommunityShaders/src/Features/GPUParticlesRuntimeKernel.h`、`ClearSlabCS.hlsl`、`XSEPlugin.cpp`（`OnSceneReset`）、`GPUParticles.cpp`（`TESMainMenu` 清场事件）。
- **Phase A+（图集与合批）**：`GPUParticlesDynamicAtlas.h`、`GPUParticlesBatching.h`、`BatchCommon.hlsli`、`EmitBatchedCS.hlsl`、`SimulateBatchedCS.hlsl`、`RenderVS.hlsl`（`GPUPARTICLES_BATCHED_SLABS`）。
- **Phase B（C++ SKSE API + Papyrus 薄触发器）**：`GPUParticlesAPI.h`（纯 C POD ABI）、`GPUParticlesControlPlane.h`、`CommunityShaders/package/Scripts/Source/GPUParticles.psc`、`XSEPlugin.cpp`（`GPUPARTICLES_MSG_QUERY_INTERFACE` + Papyrus 注册）。
- **Phase C（零脚本规则引擎 + 热重载与配额策略）**：`GPUParticlesBinderCore.h`、`GPUParticlesBinderRuntime.h`、`CommunityShaders/package/SKSE/Plugins/GPUParticles/Bindings/examples.json.example`（含默认 `256` Superblocks、同优先级 +150 距离迟滞抢占、热重载 `StopAllAndClear` 无孤儿残留、单条规则 `"allowLargeQuota"`）。

### 9.2 离线门禁与单元测试

以下脚本均在最终代码改动后通过：
- `tools/gpuparticles-regression/run_runtime_kernel_tests.ps1`（`RUNTIME_KERNEL_UNIT_TESTS=PASS`）
- `tools/gpuparticles-regression/run_clear_slab_warp_probe.ps1`（`PASS`）
- `tools/gpuparticles-regression/run_phase_a_plus_tests.ps1`（`PASS`）
- `tools/gpuparticles-regression/run_dynamic_atlas_warp_probe.ps1`（`PASS`）
- `tools/gpuparticles-regression/run_batched_fastpath_warp_probe.ps1`（`PASS`）
- `tools/gpuparticles-regression/run_phase_b_api_tests.ps1`（`PASS`）
- `tools/gpuparticles-regression/run_phase_c_binder_tests.ps1`（`PHASE_C_BINDER_TESTS=PASS`）
- `tools/gpuparticles-regression/run_shader_bytecode_cache_probe.ps1 -Run usvfs-fix-1`（`ASSERTIONS=982, ASSERTION_FAILURES=0`）
- `tools/gpuparticles-regression/run_main_shader_cache_probe.ps1 -Run usvfs-fix-1`（`ASSERTIONS=1070, ASSERTION_FAILURES=0`）
- `tools/cs-build-task.bat`（`TASK_BUILD_EXIT=0`）

### 9.3 当前已测环境实机验收记录（2026-12-02 ~ 2026-12-03）

1. **玩家移动跟随**：`Attach` / `PlayOneShot` 跟随移动正常。
2. **场景物体自动绑定（`ModelForm`）**：蜡烛 / 火盆绑定生效。
3. **空间迟滞与同优先级距离抢占**：`400/800` 激活/退出距离与 `256` Superblocks 表现符合预期。
4. **生命周期与清场**：读档自动再水合、退回主菜单清场、重进存档恢复均符合预期。
5. **运行期热重载**：`Reload Bindings` 停止旧 `ModelForm` / `MagicEffect` / `Environment` / `QuestState` 实例，无孤儿残留。
6. **MO2 USVFS 着色器缓存**：修复 `weakly_canonical` 穿透虚拟目录后，跨重启正常命中磁盘缓存（详见 [deployment-packaging.md §16](../issues/deployment-packaging.md#16-mo2-usvfs-下着色器字节码缓存失效weakly_canonical-穿透虚拟目录)）。
7. **单条规则大配额（`"allowLargeQuota"`）**：以 `MaxParticles = 409600` 实机对比验证通过——默认自动钳位 `4096`，开启 `"allowLargeQuota": true` 时按多 Superblock 全量分配且视觉密度差异明显，全局 GUI 开关已移除。

### 9.4 交付身份与保留边界

- **Phase C 增量包（含 shader / Papyrus / 示例配置）**：`CommunityShaders\build\ALL\GPUParticles-1-36-0-ControlPlane-PhaseC-Delta.zip`（SHA-256 `61EC8DE0DDCFB2D9BEB8AD3DEC387223EFF1E484760211AAC298811F7617891E`）。
- **最终验收 DLL 增量包（覆盖于 Phase C 之上）**：`CommunityShaders\build\ALL\GPUParticles-1-36-0-BinderAllowLargeQuota-Delta.zip`（`SKSE\Plugins\CommunityShaders.dll`，`5,884,738 B`，SHA-256 `E0A0B43791B010B4CEC417E6345E2E3FF6723EDC6C08E3E27F1E485754F01770`）。
- **保留未扩验边界**：VR、第三方 C++ SKSE 插件跨 DLL 实机消费、完整 `AnimEvent` / `MagicEffect` / `QuestState` / `SubmeshFilter` 实机矩阵、多 Cell 大规模压测与 GPU 性能矩阵均未扩验。

---

## 10. 稀缺子池统一准入、自愈与正交溢出控制（`1-50-0`）

针对 `1-49-0` 将动态 `SurfaceContact`（`CpuNativePick`）接入控制面后暴露的「双脑调度、模板配额（4096）与稀缺 Tier-1 接触槽（默认 256）混绑、抢占与降级语义耦合、拒生后每帧重入空转、设置读取拆权竞争、以及 `DepthSort` 关闭时 `DrawDynamicUnsortedFallback` 漏画动态 `CpuNativePick` Billboard」问题，`1-50-0` 对控制面稀缺资源仲裁做了结构性收口（**已完成代码、离线门禁与增量打包，待实机验证**）。

### 10.1 三层单一职责重构

| 层级 | 模块 | 收口后的职责边界 |
| --- | --- | --- |
| **空间发现与门控层** | `BindingScheduler`（[GPUParticlesBinderCore.h](../../CommunityShaders/src/Features/GPUParticlesBinderCore.h)、[GPUParticlesBinderRuntime.h](../../CommunityShaders/src/Features/GPUParticlesBinderRuntime.h)） | 负责世界引用发现、激退距离迟滞与 `"maxQuota"` 透传；根据 `RuntimeKernel::ContactCapacity()` / `ContactStateEpoch()` 与 `ConsumeContactRejection()` 实施规则级与代次级重试门控（`lastAttemptRejected`、`lastRejectedContactEpoch`、`lastRejectedDistSq`），并在 `UpsertDormant()` 保留拒生状态，阻止不可行绑定每帧空转。 |
| **统一准入与抢占仲裁器** | `RuntimeKernel`（[GPUParticlesRuntimeKernel.h](../../CommunityShaders/src/Features/GPUParticlesRuntimeKernel.h)） | 成为主池、侧车与 `Tier1Contact` 稀缺子池的唯一仲裁者。`ConsumeAndAdvance(..., a_focusPos)` 接收真实焦点坐标，由 `PreemptionUtility`（优先级 → 距离平方 + `150.0f` 迟滞 → 最旧令牌）在 `HandleInitInstance()` 统一仲裁抢占；维护 `ContactStateEpoch()`、`lastContactRejectedTokens_` 与 `ContactAdmissionTelemetry`。 |
| **物理执行与自愈后端** | `NativeContactRuntime`（[GPUParticlesContactRuntime.h](../../CommunityShaders/src/Features/GPUParticlesContactRuntime.h)） | 按 `TotalContactSlots()` 自动运行；`PrepareNativeContactFrame()` 检测 `capacityMismatch`（`state.particles.size() != totalContactSlots || state.rows->desc.ByteWidth != uint64_t(totalContactSlots) * sizeof(Row)`）与 `variantMismatch`，不匹配时清 `state.attempted` 并原地自愈重建缓冲与 shader。 |

### 10.2 四态正交溢出策略与控制面约束

1. **四态 `CollisionOverflowPolicy`（[GPUParticlesRuntimeKernel.h](../../CommunityShaders/src/Features/GPUParticlesRuntimeKernel.h)）**：
   - `RejectSpawn = 0`（JSON `"reject"`）：Tier-1 满即拒生，不抢占不降级。
   - `DowngradeToGpu = 1`（JSON `"downgrade"`）：直接降级至 `GpuBatched`（渲染保留、不反弹）。
   - `PreemptThenReject = 2`（JSON `"preempt"` / `"preemptthenreject"`，**默认**）：先按 `PreemptionUtility` 抢占更低效用槽位，失败则拒生（不再静默降级）。
   - `PreemptThenDowngrade = 3`（JSON `"preemptthendowngrade"`）：先尝试抢占，失败再降级至 `GpuBatched`。
   - `InstanceRecord::desiredSimBackend` 显式记录期望后端（区别于实际退化后 `simBackend`）。
2. **`"maxQuota"` 配额解耦与加载期/重建期自检**：
   - 规则 JSON 新增 `"maxQuota"`（经 `BindingRule::maxQuota` → `DormantBinding::maxQuota` → `SpawnRequest::maxQuotaOverride`），统一收窄 `mainSlab`、`sidecarSlab` 与 `contactNeed`，避免轻量化绑定默认占满 `4096` 槽。
   - `ValidateContactBindingFeasibility()`（定义于 [GPUParticlesBinderRuntime.h](../../CommunityShaders/src/Features/GPUParticlesBinderRuntime.h)，在 `LoadBindings()`、`LoadEmitters()` 与 `CreateParticleBuffer()` 调用）对比有效 `Tier1Contact` 总容量与启用碰撞的绑定所需槽位，不满足时主动输出 `[W]` 告警。
3. **焦点采样与初始世界坐标补齐**：
   - [GPUParticles.cpp](../../CommunityShaders/src/Features/GPUParticles.cpp) 的 `EnsureUpdatedForFrame()` 向 `ConsumeAndAdvance()` 传入焦点位置；[GPUParticlesControlPlane.h](../../CommunityShaders/src/Features/GPUParticlesControlPlane.h) 的 `ApiSpawnInstance()`（`RawHandleToRef`）及 `GPUParticlesBinderRuntime.h` 的 `TryRegisterModelFormRef` / `OnBinderAnimEvent` / `MagicEffect` / `Environment` / `QuestState` 全部填充 `hasInitialWorldPos` 与初始世界坐标。
4. **设置权分离、UI 遥测与兜底绘制**：
   - `LoadSettings()` / `RestoreDefaultSettings()` 仅将 `DynamicCollisionOverflowPolicy` 限幅到 `[0, 3]` 并调用 `runtimeKernel.SetCollisionOverflowPolicy()`，由 `CreateParticleBuffer()` 独占 `ConfigureContactPool()` 调用。
   - `DrawSettings()` 新增 `Runtime Control Plane` 区域，暴露 `Tier-1 Bounce Slots` 滑块、`Collision Overflow Policy` 下拉框与实时 `Tier1Contact` 遥测；运行期对降级/拒生输出限频 `[W]` 日志。
   - 修复 `DrawDynamicUnsortedFallback()`（[GPUParticlesControlPlane.h](../../CommunityShaders/src/Features/GPUParticlesControlPlane.h)），通过 `dynamicFallbackDrawSlabsBuffer` 一并绘制 `DepthSort` 关闭或排序不可用时的动态 `CpuNativePick` Billboard。

### 10.3 `1-50-0` 离线门禁与交付身份

- **版本号**：[GPUParticles.ini](../../CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini) 更新为 `1-50-0`。
- **离线门禁（最终修改后全部实测通过）**：
  - `tools/gpuparticles-regression/run_runtime_kernel_tests.ps1`（含新增 `TestSpatialPreemptionHysteresis`、`TestOrthogonalOverflowMaxQuotaAndRetryGate`）：`RUNTIME_KERNEL_UNIT_TESTS=PASS`
  - `tools/gpuparticles-regression/run_phase_b_api_tests.ps1`：`PHASE_B_API_TESTS=PASS`
  - `tools/gpuparticles-regression/run_phase_c_binder_tests.ps1`：`PHASE_C_BINDER_TESTS=PASS`
  - 7 项 Unified WARP 探针（含 `run_unified_dynamic_contact_warp_probe.ps1` 等）：全部 `PASS`
  - `tools/cs-build-task.bat`：`TASK_BUILD_EXIT=0`
  - `tools/cs-prepare-shaders.bat`：`PREPARE_SHADERS_EXIT=0`
  - `tools/cs-check-shaders.bat`：`SHADER_CHECK_MATRIX=2160 SELECTED=2160 PARTIAL=0 planned=2160 CACHE_HIT=2160 FAILED=0`
- **增量包（基于 `GPUParticles-1-49-0-U4-DynamicContact-Delta.zip` 覆盖安装）**：
  - `CommunityShaders\build\ALL\GPUParticles-1-50-0-U4-DynamicContact-ControlPlane-Delta.zip`（`SKSE\Plugins\CommunityShaders.dll` `23,514,112 B` + `Shaders\Features\GPUParticles.ini` `24 B`；总长 `5,964,434 B`；SHA-256 `C4AA2D44F69D9C321D022961624CF00930A4FC6FB16233845FB38CB9413DB3CF`）。
- **状态**：待用户进游戏实机验证（检查 `Runtime Control Plane` 遥测、`"maxQuota"` / `Tier-1 Bounce Slots` 准入与 `[GPUParticles Contact]` `published_slots > 8192`，以及关闭 `DepthSort` 时动态 `CpuNativePick` Billboard 渲染）。
