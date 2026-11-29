# 发射子系统与全局粒子池：重构设计（D1 / D2 / D4 / D5 / D6 / D7）

> 📚 [文档中心](../README.md) > design/ > 本文
>
> 本文是 `PLAN.md` 的**独立分册**，只覆盖「发射（emission）」与「粒子内存池（pool）」这条线。
> [tech-design.md](./tech-design.md) 讲的是**整体目标形态**（§5 的分册版），本文讲的是**在这次重构里具体怎么改、按什么顺序改**。
> 原出处：`particle-emission-pool.md` §0–§11（本次整理**原样搬移**，仅调整标题层级与链接）。
> 落地记录与踩点（原 EMIT §12–§15）见 [发射/粒子池问题](../issues/emission-pool.md)。

> 与其它文档的关系与回链：
>
> - 目标形态（模块划分 / 混合模式 / INI 接口）见 [tech-design.md](./tech-design.md)（`PLAN §5` 分册版）；
> - 当前发射器字段现状（`EmitterData` **288 B**、`SpawnRate` **已生效**）见 [tech-design.md §5.2.1](./tech-design.md)；
> - 「死列表 / 槽位回收」的原始设想见 [tech-design.md §5.3](./tech-design.md)；
> - 视锥剔除（本轮**仍保持注释状态**）见 [culling-indirect.md](./culling-indirect.md)（`PLAN §20`）；
> - 每帧 `Reset()` 重建资源的性能教训见 [性能归因 §19](../issues/performance.md)，本文的所有新增 buffer **只允许在 `SetupResources()` / 容量变化时创建一次**。

---

## 0. 本轮范围与锁定决策

| 编号 | 主题 | 决策 | 状态 |
|---|---|---|---|
| **D1** | 发射模型 | 余数累加器 + 三种模式（Time / Distance / Burst）+ 子帧插值 + `MaxSpawnPerFrame` 上限 | ✅ 已实现（2026-10-08）：余数累加器 + Time / Distance / Burst 三模式 + `MaxSpawnPerFrame`（只夹速率，不夹爆发）；**实机已验收 5/5**（[发射池 §15.2](../issues/emission-pool.md#152-门禁实测)）—— 但那 5 条验的是**面板可观测性**（读数 / `STARVED` / `Trigger`），**小数速率**（`SpawnRate = 0.5` 真能每秒 0.5 个）与 **`SpawnRateDistance`** 两条细口径**仍未单独验过** |
| **D2** | 粒子内存池 | 全局池（`ParticleCapacity`）+ 每发射器配额（`MaxParticles`）+ 预检 / 分配 / 回收 | ✅ 已实现：池 + freelist + 每发射器 `slotBase` / `quota`（§10 Step 3）；**实机已验收**（`STARVED` 显红 = 池耗尽路径确实工作，见 §15.2 ②） |
| **D4** | 插值空间 | **世界空间**。`EmitterData.position` 改存世界坐标，新增 `prevPosition`；子帧插值在**世界空间**完成，粒子 `position` 全程保持世界坐标，只在**消费端**（`RenderVS` / `CullCS`）减当前相机位置（取自 `PerFrameData::cameraPosAdjust`，见 §4.6；早先的实现写的是 `FrameBuffer::CameraPosAdjust`） | ✅ 已实现 |
| **D5** | 多发射器 | 前缀和槽位区间（硬分区）+ 每发射器 freelist + **每发射器独立 dispatch / draw**；保留单 `emitter` CB 架构（**不引入** emitter 表；`EmitterData::emitterIndex` 只做 freelist 分段寻址，不做查表） | ✅ 已实现：`Draw()` 逐发射器 Emit → Simulate → Draw；索引公式见 [发射池 §13.6](../issues/emission-pool.md#136-定案施加修法-d2026-10-07)（修法 D） |
| **D6** | 爆发 | 随 D5 一起做：`[Burst] Count / Interval / Cycles`；默认把一次爆发的 `Count` 个粒子**沿本帧路径均匀铺开**（点扩散延后）。**`Cycles` 只管自动时间轴的排程**（`-1` 无限 / `0` 不自动发 / `N` 发 N 次），与手动触发是两条互不干涉的入口（§7.4） | ✅ 已实现（2026-10-08）：`UpdateBurst()` + `[Burst]` INI；面板自测入口改为「每发射器一行 + Trigger 按钮」，原 `Debug Burst Source` 方案作废 |
| **D7** | 超配 | **先到先得（FCFS）硬截断**，按 INI 装载顺序；池耗尽 → `logger::warn` + 丢弃/截断后续发射器 | ✅ 已实现（2026-10-08）：FCFS 截断 + 逐发射器告警 + **池耗尽汇总告警**（§10 Step 3） |
| **D8** | 触发输入 | 爆发有两个入口：**自动挡** = INI 的 `Cycles` 时间排程；**手动挡** = 外部强制触发信号。信号打在**已有**发射源上（按名 / 按下标 / 全体），**不新建**发射源；运行期按事件新建发射源属于**实例化**特性，单独一轮，届时直接复用同一套信号 API（§7.4 / [发射池 §14](../issues/emission-pool.md#14-爆发触发模型与ini-不许骗人本轮范围与已核实事实2026-10-08)） | ✅ 已实现（2026-10-08） |
| **D3** | 每发射器贴图 | 纹理注册表：每个 emitter 自己的 DDS / SRV，按路径去重；不做纹理数组（逐 emitter draw 不需要） | ✅ **已实现（2026-10-18）**，见 [发射形状与每发射器贴图](./emitter-shapes.md) |

**一句话概括本轮目标**：把「死亡即重生（恒满槽）」的占位实现，换成「按 `SpawnRate` 精确发射 + 多发射器共享一个全局池 + 世界空间子帧插值」的真实发射子系统。

---

## 1. 现状盘点：为什么当前发射还不够用

这一节把**真实代码**摆出来，后面每一处改动都能对回这里。

### 1.1 发射 = 「死亡即重生」，`SpawnRate` 完全没生效

`features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl` 目前**一个 dispatch 同时干发射与模拟**：

```hlsl
[numthreads(64, 1, 1)] void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint slotIndex = dispatchThreadID.x;
    if (slotIndex >= emitter.maxParticles) return;

    ParticleData particle = particles[slotIndex];
    if (particle.maxLife <= 0.0 || particle.life >= particle.maxLife) {
        particle = GPUParticles_Spawn(seed);   // ← 死了就地重生
    } else {
        particle.velocity += emitter.gravity * deltaTime;
        particle.position += particle.velocity * deltaTime;
        particle.life     += deltaTime;
    }
    particles[slotIndex] = particle;
}
```

后果（`PLAN.md` §5.2.1 / §17 已记录）：

| 现象 | 根因 |
|---|---|
| `SpawnRate = 256/s` 形同虚设 | 没有任何代码读它；`BuildEmitterData` 上传了，shader 不消费 |
| 恒有 `MaxParticles`（默认 4096）个活粒子 | 槽位一空就立刻重生，**任何时候都是满载** |
| 粒子数量无法「细水长流」地控制 | 没有「本帧该发几个」的概念，只有「这个槽死没死」 |

**结论**：D1 的核心不是「调参」，而是**把发射从「per-slot 事件」改成「per-emitter 速率积分」** —— 这必须引入一个 `EmitCS` pass。

### 1.2 只有 `emitters.front()` 参与模拟

`GPUParticles::Draw()`：

```cpp
const auto& definition = emitters.front();                       // ← 只取第一个
const uint32_t activeParticles = std::min(definition.maxParticles, bufferCapacity);
...
context->Dispatch((activeParticles + kThreadGroupSize - 1) / kThreadGroupSize, 1, 1);
```

`LoadEmitters()` 与 `LoadEmitterTexture()` 也只用 `emitters.front()`。
⇒ **多发射器 = 现在只能画一个**；D5 要把它改成「遍历所有发射器，各自一段槽位区间、各自 dispatch / draw」。

### 1.3 单 buffer + 单 `activeParticles`，没有「配额」概念

`CreateParticleBuffer()` 只有一个 `particleBuffer`，大小 = `GetParticleCapacity()`（默认 1048576）；
`EmitterDefinition::maxParticles` 在解析时被 `std::min(..., GetParticleCapacity())` 夹住（`LoadEmitterIni`），
但它**既不是硬预留、也不与其它发射器协调** —— 因为在单发射器模型下根本不需要协调。

⇒ D2 要做的是：**全局池 + 每发射器配额（硬分区）**，让 N 个发射器在同一个 buffer 里各占一段。

### 1.4 当前坐标系：**相机相对**，且没有上一帧位置

`GPUParticles::BuildEmitterData()`：

```cpp
float3 worldOrigin = a_definition.position;                 // 或 FollowPlayer 的玩家世界坐标
...
const auto& cameraPosAdjust = globals::game::frameBufferCached.GetCameraPosAdjust();
const float3 origin = worldOrigin - float3(cameraPosAdjust.x, cameraPosAdjust.y, cameraPosAdjust.z);
data.position = origin;                                     // ← 存进 GPU 的是「相机相对」坐标
```

⇒ 现在的 `EmitterData.position` **是相机相对坐标**。发射器移动时，如果直接对相机相对坐标做子帧插值，
会让整个发射器在相机移动时将粒子"拖走"（因为相机相对原点每帧都在平移）。
D4 因此要求：**存世界坐标，插值后、写入前再减一次 `CameraPosAdjust`**（用本帧的相机位置）。

### 1.5 剔除（CullCS）当前**整体注释**，本轮仍不打开

- `CreateShaders()`：`cullCS` / `renderVSCulled` 的编译被注释；
- `SetupResources()` / `Draw()`：`CreateCullingResources()`、cull pass、`DrawInstancedIndirect` 全部注释；
- `Draw()` 里 `cullParticles` 的定义与所有分支被注释，实际路径恒为 `DrawInstanced(4, activeParticles, 0, 0)`。

⇒ **本文的所有改动都不依赖 CullCS**。多发射器时，每个发射器的 draw 也走「全量区间 + `DrawInstanced`」即可
（由 `slotBase` + 配额决定 instance 数）。**是否重新启用剔除留给后续单独一轮**，不要和 D1/D2/D4 混做。

### 1.6 布局铁律（务必遵守，否则「参数看起来乱掉」）

`src/Features/GPUParticles.h` 的 `EmitterData` 与 `GPUParticles.hlsli` 的 `EmitterData` **必须逐字段一致**：

- C++ 侧走 **constant buffer 打包规则**（成员不跨 16 B 行；`float3` + `float` 恰好填满一行）；
- 现有断言只钉了 4 个 offset + 总大小 208（见 1.7）；**新增字段必须同步补断言**；
- `STATIC_ASSERT_ALIGNAS_16` **只校验总大小**，字段顺序写错它不会报错 —— 这正是断言存在的理由。

### 1.7 现有 `EmitterData` 布局（208 B，作为改动基线）

| offset | 类型 | 字段 | 语义 |
|---|---|---|---|
| 0 | float3 | `position` | 发射原点（**当前：相机相对**） |
| 12 | float | `radius` | 球体发射半径 |
| 16 | float3 | `direction` | 主发射方向（世界空间向量） |
| 28 | float | `spread` | 0 = 沿 direction，1 = 整个半球 |
| 32 | float3 | `gravity` | 恒定世界空间加速度 |
| 44 | float | `spawnRate` | 每秒粒子数（**当前未使用**） |
| 48 | float | `lifeMin` | |
| 52 | float | `lifeMax` | |
| 56 | float | `softness` | 深度淡出距离 |
| 60 | float | `softenNearFade` | 近处淡出 |
| 64 | float4[4] | `sizeKeys` | 四点尺寸曲线 |
| 128 | float4[4] | `colorKeys` | 四点颜色曲线 |
| 192 | float2 | `speedMinMax` | 初速范围 |
| 200 | uint | `maxParticles` | **当前：本发射器槽位数** |
| 204 | uint | `textureIndex` | `0xFFFFFFFF` = 程序化贴图 |

现有断言：

```cpp
static_assert(offsetof(EmitterData, sizeKeys)     == 64);
static_assert(offsetof(EmitterData, colorKeys)    == 128);
static_assert(offsetof(EmitterData, speedMinMax)  == 192);
static_assert(offsetof(EmitterData, textureIndex) == 204);
static_assert(sizeof(EmitterData) == 208);
```

注：后续版本已扩到 **240 B** 并追加 `prevPosition` / `slotBase` / `quota` / `emitterIndex` / `spawnCount` /
`blendMode` 等字段（见 §4 / §7 / §8 与 [发射池 §15.1](../issues/emission-pool.md)）。

---

## 2. 目标分层（Layer 0 / 1 / 2）

```
┌─ Layer 0：全局池（每帧一次，CPU 侧预检）
│    ParticleCapacity 个槽位  →  按发射器顺序切成若干连续区间
│    slotBase_i / quota_i 由前缀和得出，硬分区，互不重叠
│
├─ Layer 1：每发射器状态（CPU，每帧）
│    acc_i（余数累加器） / prevPosition_i（上帧世界原点）
│    nextBurstTime_i（爆发计时） / spawnCount_i（本帧发射数）
│
└─ Layer 2：每帧 GPU pass（逐发射器）
     EmitCS(i)      ← 消费 freelist_i，按 spawnCount_i 发射，写世界坐标 - CameraPosAdjust
     SimulateCS(i)  ← 只处理区间 [slotBase_i, slotBase_i + quota_i)，死亡 push 回 freelist_i
     Draw(i)        ← DrawInstanced(4, aliveOrQuota_i)
```

关键点：**Layer 0 的切分只在装载 / 容量变化时重算**，每帧只做一次 O(发射器数) 的薄循环，
不做任何 CPU 侧读回，也不重建 buffer（对齐 [§19 的教训](../issues/performance.md)）。

---

## 3. 数据模型

### 3.1 `EmitterData`：208 → **240 B**（只在尾部追加，不重排）

不重排任何既有字段（重排会让所有旧 offset 断言 + HLSL 同步全部失效），**只在末尾追加两行**：

| offset | 类型 | 字段 | 语义 |
|---|---|---|---|
| 208 | float3 | `prevPosition` | **上帧**发射原点（**世界坐标**） |
| 220 | float | `spawnRateDistance` | 距离模式：每世界单位发射数（0 = 关闭） |
| 224 | uint | `slotBase` | 本发射器在全局池中的起始槽位（硬分区） |
| 228 | uint | `maxSpawnPerFrame` | 本帧发射数上限（防止 `dt` 抖动造成瞬时爆量） |
| 232 | uint | `spawnCount` | **本帧实际要发射的粒子数**（CPU 每帧算好写入） |
| 236 | uint | `emitterIndex` | 本发射器在 `deadCount[]` 中的下标（**只用来索引 freelist 头，不是 emitter 表查询**） |

> ⚠️ `position` 与 `prevPosition` 的语义都要改成**世界坐标**（见 §4.2）。
> `maxParticles`（offset 200）语义收紧为 **per-emitter 配额 `quota_i`**（不再只是"想要的槽位数"，而是"池里真实分到的那一段"）。
> `spawnRate`（offset 44）语义明确为 **Time 模式速率**。

**必须同步新增的断言**（C++ 侧，紧跟现有 5 条）：

```cpp
static_assert(offsetof(EmitterData, prevPosition)      == 208, "prevPosition must sit at offset 208");
static_assert(offsetof(EmitterData, slotBase)          == 224, "slotBase must sit at offset 224");
static_assert(offsetof(EmitterData, spawnCount)        == 232, "spawnCount must sit at offset 232");
static_assert(offsetof(EmitterData, emitterIndex)      == 236, "emitterIndex must sit at offset 236");
static_assert(sizeof(EmitterData) == 240, "EmitterData must stay 240 bytes, see GPUParticles.hlsli");
```

**`GPUParticles.hlsli` 侧**：`EmitterData` 同步追加这 6 个字段（顺序 / 类型一致）。
`ConstantBufferDesc<EmitterData>` 会自动按新大小分配 —— 无需手工改字节数。

### 3.2 `ParticleData`：**保持不变（64 B）**

硬分区模型下，每个发射器的槽位区间**由 `slotBase` + 配额决定**，`SimulateCS`/`RenderVS` 通过
（`slotBase + 局部下标`）访问，**不需要** per-particle 的 `emitterIndex` 查表。
因此 `emitterIndex` 继续闲置（恒 0），`padding` 保留，**不改结构、不改两处 `static_assert`**。
这是一次刻意的取舍：换取「不引入 emitter 表 / 不引入 `emitterIndex` 间接寻址」的实现简单性（对齐 D5 锁定决策）。

### 3.3 CPU 侧结构增补

**`EmitterDefinition`**（`src/Features/GPUParticles.h`）追加：

```cpp
// 发射模式与参数（对应 INI [Emission]）
float spawnRateDistance = 0.0f;     // 距离模式：每世界单位发射数
uint32_t maxSpawnPerFrame = 64;     // 本帧上限（保守默认，可被 INI 覆盖）
// 上一帧的世界原点，用于 Distance 模式测距与子帧插值（运行期状态，不来自 INI）
float3 previousWorldPosition = float3(0.0f, 0.0f, 0.0f);
// 爆发（对应 INI [Burst]）
uint32_t burstCount = 0;            // 0 = 无爆发
float burstInterval = 1.0f;         // 秒
int32_t burstCycles = -1;           // -1 = 无限
// 运行期发射状态（每帧更新）
float emissionAccumulator = 0.0f;   // 余数累加器 acc_i
float burstTimer = 0.0f;            // 距下一次爆发的计时
int32_t burstsFired = 0;            // 已触发次数（配合 burstCycles）
bool emitterInitialized = false;    // 首帧标志：prev 未初始化前不得用于插值（见 §4.3）
```

> 这些**运行期状态**刻意放在 `EmitterDefinition` 上（而非全局静态），因为 `LoadEmitters()` 会重建 list；
> 若放在别处会与 `emitters` 的生命周期脱节。

**`Settings`**：本轮**不新增字段**（`MaxSpawnPerFrame` 的全局默认可用常量，见 §5.4）。

### 3.4 池与 freelist 缓冲（新增，只在 `SetupResources()` / 容量变化时创建）

| 资源 | 类型 | 大小 | 说明 |
|---|---|---|---|
| `particleBuffer` | `StructuredBuffer<ParticleData>`（UAV+SRV） | `ParticleCapacity` | **已有**，不改 |
| `deadListBuffer` | `RWStructuredBuffer<uint>`（UAV） | `ParticleCapacity` | **新增**。按发射器分区，区 i = `[slotBase_i, slotBase_i+quota_i)`，区内元素存**局部下标** `0..quota_i-1` |
| `deadCountBuffer` | `RWStructuredBuffer<uint>`（UAV） | `发射器数` | **新增**。每个元素 = 该发射器 freelist 的栈顶指针 `head_i` |
| `deadCountStaging` | `Buffer`（STAGING，可选） | `发射器数` | 调试用；本轮可**不做** |

初始化（CPU 侧，`CreateParticleBuffer()` 内一并完成，**每帧不做**）：

- `deadList`：区 i 内第 k 个元素 = `k`（即 `0..quota_i-1`）→ 全槽空闲；
- `deadCount[i] = quota_i`（`head_i` 指向栈顶外一位）；
- **实现提醒**：`Buffer.h` 的 `StructuredBufferDesc(UINT, bool)` 重载**不适用于此**（注释见
  `CreateCullingResources()` 第 544-549 行），`deadListBuffer` / `deadCountBuffer` 需按
  `CreateParticleBuffer()` 的样子**手工填 `D3D11_BUFFER_DESC`**（`DEFAULT` + `SHADER_RESOURCE|UNORDERED_ACCESS` + `BUFFER_STRUCTURED`）。

> 区间大小与粒子槽位区间**完全一致**（都是 `slotBase_i` 起、`quota_i` 个），所以一个 `deadListBuffer`
> 就能承载所有发射器的 freelist，无需为每个发射器各建一个 buffer。

---

## 4. D4：世界空间子帧插值

### 4.1 Shader 侧事实（已核实，无需改）

- `FrameBuffer.hlsli` 的 `PerFrame` cbuffer（`register(b12)`）**已经**带这两个槽：

  ```hlsl
  float4 CameraPosAdjust        : packoffset(c40);   // 本帧眼睛位置
  float4 CameraPreviousPosAdjust : packoffset(c41);  // 上帧眼睛位置（w = fDRClampOffset）
  ```

- C++ 侧访问器：`Globals.h:186 GetCameraPosAdjust()` / `Globals.h:188 GetCameraPreviousPosAdjust()`（`const float4&`）。
- `RenderVS.hlsl` 用 `FrameBuffer::CameraView` 把粒子位置提升到裁剪空间 —— 它消费的就是**相机相对空间**。

> ⚠️ **2026-10-02 修正（见 §4.4）**：早先这里写的「只需改发射这一步，`SimulateCS` / `RenderVS` / `RenderPS` 一律不动」
> 是**错的**。粒子若在出生时就被减到相机相对空间，`SimulateCS` 会**跨帧**在相机相对坐标上积分，
> 而该坐标系每帧随相机漂移 ⇒ 第三人称转视角时粒子被镜头拖拽（贴相机 + 拖尾）。
> 正确做法是**粒子全程存绝对世界坐标**，只在消费端减相机，见 §4.4。

### 4.2 变更点

| 位置 | 现在 | 改成 |
|---|---|---|
| `BuildEmitterData()` | `data.position = worldOrigin - CameraPosAdjust` | `data.position = worldOrigin`（**世界坐标**） |
| `EmitterData` | 只有 `position` | 增 `prevPosition`（**上帧世界坐标**） |
| `EmitCS` | 不存在 | 世界空间 `lerp(prevPosition, position, t_j)`，`particle.position` **保持世界坐标**写入 |
| `RenderVS` / `CullCS` | 直接消费 `particle.position` | 消费前减本帧相机位置（**唯一一处**空间换算；取值来源见 §4.6） |

`EmitCS` 写入片段（示意）：

```hlsl
RWStructuredBuffer<ParticleData> particles : register(u0);

// 发射位置：世界空间子帧插值
float3 worldOrigin = lerp(emitter.prevPosition, emitter.position, t_j);
// spawn 抖动（球体/锥体）同样是世界空间偏移
float3 spawnPos    = worldOrigin + GPUParticles_RandomPointInSphere(seed) * emitter.radius;

particle.position = spawnPos;   // ← 保持世界坐标；减相机推迟到消费端

// RenderVS.hlsl（消费端，唯一一次空间换算）：
// float3 viewPosition = FrameBuffer::WorldToView(particle.position - GPUParticles_CameraPosAdjust.xyz);  // 取值来源见 §4.6
```

> **为什么整个仿真都必须留在世界空间**：相机相对坐标每帧都在动（相机移动 / 转向都会让 `CameraPosAdjust` 变化）。
> 不只是**插值**：`SimulateCS` 的 `position += velocity * dt` 若跑在相机相对坐标上，就是把上一帧（相对旧相机）
> 的坐标当基准继续累加，而本帧渲染又按**新相机**投影它。第三人称相机绕角色转时，这份「参考系漂移」正好
> 表现为**粒子被镜头拖拽**（贴相机 + 拖尾）；第一人称相机与角色几乎重合，才看不出。
> 把 `position` 全程留在世界空间、只在消费端减一次相机，才是这个问题的正解。

> **速度 / 重力不受影响**：`velocity` 和 `gravity` 都是**向量**，与坐标系原点无关，仍是世界空间方向，不需要任何改动。

### 4.3 首帧与"瞬移"处理（CPU 侧，`Draw()` 每帧计算 `prevPosition`）

```cpp
// 每帧在写 EmitterData 之前：
if (!definition.emitterInitialized) {
    definition.previousWorldPosition = worldOrigin;   // 首帧：prev == cur，插值退化为原地
    definition.emitterInitialized = true;
}
data.prevPosition = definition.previousWorldPosition;
data.position     = worldOrigin;
definition.previousWorldPosition = worldOrigin;       // 本帧结束时 cur 变成下帧的 prev
```

- **首帧**：`prev == cur` ⇒ `lerp` 结果等于 `cur`，不会出现"从原点飞来"的鬼影；
- **FollowPlayer 瞬移 / 传送**：若两帧间距骤大，可在 `|cur - prev|` 超过阈值时同样令 `prev = cur`（可选，见 §11 待定项）。

### 4.4 修正：粒子全程存世界坐标，相机相对空间只在消费端瞬时使用（2026-10-02）

§4.1 早先的结论「只需改发射这一步、`SimulateCS` 一律不动」是**错的**，实机验证在此暴露：

| 项 | 内容 |
|---|---|
| 现象 | 第一人称正常；**第三人称**粒子源贴住相机、转视角留下拖尾 |
| 根因 | `EmitCS` 在出生时把 `particle.position` 减到**相机相对空间**，`SimulateCS` 随后**跨帧**在这个坐标上 `+= velocity * dt`。相机相对空间的参考点（`CameraPosAdjust`）每帧随相机变化，而粒子的相对坐标只在出生时算过一次 ⇒ 上一帧的坐标被本帧的新相机投影，粒子被镜头拖拽。第一人称相机与角色几乎重合、`CameraPosAdjust` 基本不动，故不可见 |
| 修复 | `EmitCS` **不再减** `CameraPosAdjust`，`particle.position` 全程保持**绝对世界坐标**；`SimulateCS` 的世界空间积分因此正确；**唯一**一次空间换算挪到消费端 —— `RenderVS.hlsl`（`WorldToView`）与 `CullCS.hlsl`（视锥测试）各自减当前相机位置（**相机值的取值来源见 §4.6**） |
| 附带 | `EmitCS.hlsl` 不再 `#include "Common/FrameBuffer.hlsli"`，`Draw()` 也去掉了给 EmitCS 绑 `register(b12)` 的那两行；`register(b12)` 仍为 `RenderVS` / `CullCS` 绑定，但现在**只**供 `FrameBuffer::CameraView` / `CameraProj` 等**矩阵**使用（相机位置改由 `register(b1)` 的 `PerFrameData::cameraPosAdjust` 提供，见 §4.6） |
| 未动 | `SimulateCS.hlsl`（积分写法不变，只是 `position` 现在真的是世界坐标）、`RenderPS.hlsl`、取点 `ResolveWorldOrigin()`（见 §4.5） |

> 教训：**相机相对空间是「每帧漂移」的参考系，只能当渲染时的瞬时投影坐标用，绝不能跨帧持久化并累积**。
> 任何要被多帧修改的状态（粒子 `position`）都必须存在**绝对世界坐标**里。

### 4.5 取点复查（同日一并核对）

| 项 | 结论 |
|---|---|
| 取点实现 | `ResolveWorldOrigin()` 用 `player->GetPosition()`（= `TESObjectREFR::data.location`，**绝对世界坐标**、人称无关） |
| 要不要改成 `Get3D(false)`（身体根节点）？ | **不需要**。`data.location` 与 `Get3D(false)->world.translate` 同为绝对世界坐标、同空间；`data.location` 不依赖 3D 加载，更稳，且与 INI `Position` 同空间 |
| 为何不用 `Get3D()`（无参）？ | 无参在第一人称返回**第一人称机位节点**（≈眼睛），减相机后 ≈ 0 ⇒ 源贴眼睛、不可见 |
| 取点是否是本次第三人称故障的原因？ | **不是**。第三人称贴相机完全由「相机相对空间跨帧漂移」解释；取点已正确 |
| `prevPosition` 更新顺序 | 复核 `Draw()`：`BuildEmitterData()`（读**上一帧**的 `previousWorldPosition`）先于 `previousWorldPosition = worldOrigin` ⇒ 顺序正确，无额外一帧拖尾 |

### 4.6 二次修正：相机位置改由 CPU 提供（`register(b1)`，2026-10-02）

§4.4 的「消费端减相机」方向正确，但**减的相机值取自 `register(b12)`**（引擎 `perFrame` buffer），
这在 **VS 阶段不可靠**：GPUParticles 是全 CS **唯一在 VS 阶段读 `b12`** 的 feature，
`b12` 里那份 `CameraPosAdjust` 与同块 `CameraView` 可能不同帧 / 非主相机。结果第一人称正常
（相机 ≈ 角色，误差 ≈ 0），**第三人称 / `TFC` 下源被拉到「玩家与相机之间的固定比例位置」**。

| 项 | 内容 |
|---|---|
| 新数据源 | `Draw()` 每帧填 `perFrame.cameraPosAdjust`，经 `PerFrameCB`（`register(b1)`）下发。**首版**取 `globals::game::frameBufferCached.GetCameraPosAdjust()`，**实机被否**（见 §4.7）；**现用** `Util::GetEyePosition()`（== `shadowState->GetRuntimeData().posAdjust.getEye()`） |
| 消费端 | `RenderVS.hlsl` / `CullCS.hlsl` 读 `GPUParticles_CameraPosAdjust.xyz`（**不再**读 `b12` 的 `CameraPosAdjust`） |
| 矩阵 | `CameraView` / `CameraProj` 仍走 `b12`（纯旋转 + 透视，不含相机世界位置，错帧影响远小于位置） |
| `PerFrameData` | 追加一个 `float4`（16 B → 32 B）；`SimulateCS` / `EmitCS` / `RenderVS` / `CullCS` 四份 `PerFrameCB` 副本同步 |
| 架构不变 | `particle.position` 仍是**绝对世界坐标**；本修正只换**相机值的来源**，不把相机相对坐标跨帧持久化（那会回到 §4.4 的拖尾） |

> 详见 [相机/坐标空间 §27](../issues/camera-space-saga.md)。

### 4.7 三次修正：相机值改取渲染器 shadow state 的眼睛位置（2026-10-02）

§4.6 首版的数据源 `frameBufferCached` 快照**被实机否定**：第三人称 / `TFC` 下源仍跟相机。
原因是该快照由 `Map` / `Unmap` hook 抓取，而 `GPUParticles::Draw()` 跑在 deferred 末尾，
此前 shadow / water / cubemap 等 pass 也会 `Map` / `Unmap` 引擎的 per frame buffer，
缓存因此可能停在**非本帧主相机**上。

修正是最小改动，只换取值来源：

| 项 | 内容 |
|---|---|
| 现数据源 | `Util::GetEyePosition()`（== `shadowState->GetRuntimeData().posAdjust.getEye()`）：渲染器 shadow state 里引擎**当前正在用的**相机眼睛位置，不随 `Map` / `Unmap` 时序漂 |
| 同类范例 | `GrassCollision.cpp:43`（VS 阶段）、`TerrainBlending.cpp:268`、`Skylighting.cpp:196`、`DynamicCubemaps.cpp:324` 都用它做相机相对换算 |
| 未动 | `PerFrameData` 布局、`PerFrameCB`（`register(b1)`）绑定、`b12` 的 `CameraView` / `CameraProj`、`EmitCS` / `SimulateCS` / `CullCS` / `RenderPS` 逻辑 |

> 详见 [相机/坐标空间 §28](../issues/camera-space-saga.md)。

### 4.8 取点语义修正：FollowPlayer 关闭时 offset 不再折叠（2026-10-02）

§4.5 / §4.6 / §4.7 都在纠「相机值取自哪里」，但三次相机来源（`register(b12)` →
`frameBufferCached` → `Util::GetEyePosition()`）在**第三人称 / `TFC` 下表现完全一致**，
说明故障不在相机来源，而在**取点 `ResolveWorldOrigin()` 的 offset 施加逻辑**。

| 项 | 内容 |
|---|---|
| 旧行为 | `FollowOffsetX/Y/Z` **只在 `settings.FollowPlayer == true` 的分支内**应用到 `worldOrigin`：FollowPlayer **关闭时 offset 被整段丢弃**（折叠回裸 INI `Shape/Position`）；UI 三个滑块被 `ImGui::Indent()` 缩进并裹在同一 `if` 内，关闭后看不到也改不了，范围仅 ±512 |
| 新行为 | `offset` 在分支**之外**解析一次，`worldOrigin = a_definition.position + offset`（关闭时）与 `worldOrigin = playerPos + offset`（开启时）**都叠加** ⇒ 关闭 FollowPlayer 不再折叠；滑块**始终可见、不缩进**；范围 **−4096 ~ 4096**（后于 [发射池 §37.4](../issues/emission-pool.md) 扩到 ±500000） |
| 与 §4.4 / §4.6 / §4.7 的关系 | 只改**取点**（emission origin）在 CPU 侧的合成，**不动**「粒子全程存世界坐标 + 消费端减相机」的架构 |
| 不动 shader | 本改动纯 CPU 侧（`GPUParticles.cpp` / `GPUParticles.h`），shader 一字未改 |

> 详见 [相机/坐标空间 §29](../issues/camera-space-saga.md)。§4.6 / §4.7 的「相机来源」根因结论已被三次实机一致表现否决（见 §29），保留作历史记录。

### 4.9 相机链逐段排除收口：λ 现象不是「相机数据错」（2026-10-05）

§4.4–§4.8 一路在纠「相机值取自哪里 / 取点怎么合成」，但它们都**默认相机链上有一环是错的**。
`PLAN.md` §30 改用逐段实测（GPU 侧 `b12` staging 回读 + VS 槽位绑定检查），把这个前提也排除：

| 环节 | 实测 | 结论 |
|---|---|---|
| `b12` `CameraView` 旋转 | `gpuB12rot == camW2Crot` | ✅ 主相机 |
| `b12` `CameraView` 平移 | `viewT=(0,0,0,1)` | ✅ 纯旋转（无「双重减相机」） |
| `b12` `CameraPosAdjust` | `gpuPosAdjust == eye == cam` | ✅ |
| `b1` `cameraPosAdjust` | `eye == cam` | ✅ 同源 |
| VS 槽 12 绑定 | `vsIsEngine=true` | ✅ == `*globals::game::perFrame` |
| `SetCameraData` 前后 | 无变化 | ✅（`b12` 本就对） |

⇒ 位置 / 旋转 / 平移 / 绑定 / 帧时序**全部逐值验证正确**：§4.6 / §4.7 的「相机来源」与「`b12` 矩阵」两条根因
**最终排除**；§4.4 的「粒子全程世界坐标 + 消费端减相机」架构本身没有问题。

**剩余唯一未验证的渲染输入：GPU 侧粒子 buffer 的 `particle.position`**（§30 的日志只回读了 CPU 侧
`ResolveWorldOrigin()` 的返回值）。另一条线索：实机 `world − player = (0,0,64)`（`FollowOffsetZ` 默认值），
emitter 天然落在「玩家 → 相机」连线上 λ≈0.27。判读与下一步见 [相机/坐标空间 §30.7](../issues/camera-space-saga.md)。

**补记（2026-10-06，对齐 `PLAN.md` §31）**：上面「唯一未验证」其实**漏了一项** ——
`b12` 的 `CameraProj`（投影矩阵）**从未回读**（DIAGM 只验旋转，DIAGB 只回读 `CameraView` + `CameraPosAdjust`）。
§31 据此提出「deferred 末尾 `CameraProj` 是 stale 投影 ⇒ 透视错配 ⇒ 视觉 λ 假象」。但：
（a）§31 正文把「修复」误写成**已实施**，实际 `PerFrameData` 无 `cameraViewProj`、`RenderVS.hlsl` 未改、探针仍在；
（b）其修复方案用 `frameBufferCached` 取投影，而 §28 已证该 Map/Unmap 快照不可靠（正是 §30 淘汰的来源）；
（c）`CameraView` 与 `CameraProj` 在**同一 buffer**，前者已证对，故「仅 `CameraProj` stale」需 §31 未论证的机制。
现已在 `GPUParticles.cpp` `DIAGB` 内**新增 `CameraProj` 对角回读**（`gpuProjDiag` / `cacheProjDiag` / `camProjScale`），
判读见 [相机/坐标空间 §31.1](../issues/camera-space-saga.md)：若 `gpuProjDiag` 跟随 `camProjScale`（主相机投影对角）则 stale 假设排除，
否则须为 GPUParticles 自备投影（用主相机数据，**不用** `frameBufferCached`）。该探针与 DIAG / DIAGM 同为诊断专用，
根因确认后一并移除（§30.4）。

---

## 5. D1：发射核心（余数累加器 + 三模式 + cap）

### 5.1 累加公式（每发射器、每帧、CPU 侧）

```
acc_i += spawnRate_i        * dt                              // Time 模式
       + spawnRateDistance_i * length(cur_i - prev_i)         // Distance 模式（世界空间测距，故必须在世界坐标下算）

count_i = floor(acc_i)
acc_i  -= count_i                 // 余数保留到下一帧，避免"低速率 > 0 却永远发不出"
count_i = min(count_i, maxSpawnPerFrame_i)
count_i = min(count_i, quota_i)   // 不能超过自己的池区间
```

要点：

1. **余数累加器 `acc_i` 必须持久**（存在 `EmitterDefinition` 上，见 §3.3），否则低速率（如 0.5/s）会因
   `floor(0.5) = 0` 每帧归零而**永远发不出**。
2. **Distance 模式必须用世界坐标测距**：这也是 `prevPosition` 存在的第二个理由（第一个是子帧插值）。
3. `count_i` 写进 `EmitterData.spawnCount`，`EmitCS` 的 dispatch 组数由它决定。

### 5.2 三种模式（可叠加：Time 与 Distance 可同时开，Burst 独立）

| 模式 | 触发量 | 关键参数（INI） | 说明 |
|---|---|---|---|
| **Time** | `spawnRate × dt` | `[Emission] SpawnRate` | 现有字段，语义正式生效 |
| **Distance** | `spawnRateDistance × 位移` | `[Emission] SpawnRateDistance`（**新增**） | 拖尾 / 车轮痕 / 飞行轨迹 |
| **Burst** | 计时间隔触发 `burstCount` 个 | `[Burst] Count / Interval / Cycles` | 见 §7 |

**`SpawnRateDistance` 的单位与量级**（写 INI 之前必读）：

- 单位是**每世界单位**（既不是每帧，也不是每秒）：`SpawnRateDistance = 1` 表示发射源每移动 1 个世界单位就吐 1 个粒子。
  它与 `SpawnRate`（每秒）**量纲不同**，两个数字之间没有任何换算关系，所以"照抄 `SpawnRate` 的值"必然错一个量级。
- 参考量级：常态跑速约 350 世界单位/秒，此时 `SpawnRateDistance = 1` ≈ **350 粒/秒**。所以**合理范围是 0.5 – 5**：
  `0.5` 是稀疏的点状拖尾，`5` 已经很密。`100` 在这个尺度上是 35000 粒/秒 —— 远超任何 `MaxParticles`，
  一帧就把配额打满，看起来像"卡住不动"（饱和语义见 §11.3）。
- **该模式只在发射源真的移动时才有输入**：位移取的是**世界空间**原点差（`worldOrigin - previousWorldPosition`），
  而原点来自 `[Shape] Position` 或 `FollowPlayer` 时的玩家位置。`FollowPlayer = false` 且 `Position` 固定时
  位移恒为 0，`SpawnRateDistance` **永远不发射** —— 这不是 bug，是"距离模式需要位移"的直接结果。

### 5.3 子帧时间 `t_j`（让本帧发射的粒子"分布在这一帧内"）

同一帧里发射的 `count_i` 个粒子**不该全部落在同一瞬间**，否则高速移动的发射器会变成"一串同样的点"。
做法：第 `j` 个线程（`j ∈ [0, count_i)`）用

```
t_j = (j + 0.5) / count_i          // ∈ (0, 1)
```

去插值，得到 `worldOrigin_j = lerp(prev_i, cur_i, t_j)`（见 §4.2），并且：

```
该粒子的初始 life 偏移 = (1 - t_j) * dt      // 越晚生成的粒子，"已经活了"的时间越短
```

> 这样粒子会沿本帧的运动路径铺开，而不是"瞬移一步再吐出所有粒子"。
> `t_j` 的另一种取法（加抖动 `+ 随机量/count`）可作为后续调参项，**默认先用上式**。

### 5.4 `MaxSpawnPerFrame`

- 作用：`dt` 抖动（卡顿、加载、断点调试）时，`floor(acc)` 可能瞬间变成一个很大的数，
  一次性把配额打满并造成视觉"爆喷"。`maxSpawnPerFrame` 给它一个上限。
- 默认值：**64**（保守；对应 60 fps 下约 3840/s 的上限，够大多数发射器用）。
- 溢出策略：**直接截断**（`count = min(count, maxSpawnPerFrame)`），不排队、不跨帧补偿 —— 与 D7 的 FCFS 精神一致。
- 来源：INI `[Emission] MaxSpawnPerFrame`（**新增**），缺省用常量 `kDefaultMaxSpawnPerFrame = 64`。

---

## 6. D2 / D5 / D7：全局池 + 每发射器配额 + 硬分区 + FCFS

### 6.1 三个动作：预检 → 分配 → 回收（都在 `LoadEmitters()` 完成，**不在每帧**）

`GPUParticles::LoadEmitters()` 末尾追加三个阶段（**帧内绝不做**，对齐 [§19 教训](../issues/performance.md)）：

```
① 预检（precheck）
   demand_i = min(definition.maxParticles, ParticleCapacity)      // 需求先各自夹一次
   totalDemand = Σ demand_i
   if (totalDemand > ParticleCapacity)                            // 池不够
       logger::warn("[GPU Particles] Pool exhausted: {} demanded > {} capacity, truncating by INI order", ...)

② 分配（alloc，FCFS 前缀和）
   cursor = 0
   for i in 0..N-1:                       // ← 按装载顺序，先到先得
       quota_i     = min(demand_i, ParticleCapacity - cursor)     // 池不够就截断到 0
       slotBase_i  = cursor
       cursor     += quota_i
       if (quota_i < demand_i) logger::warn("... emitter '{}' truncated {} -> {}", ...)

③ 回收/重建（仅当 totalSlots ≠ bufferCapacity）
   totalSlots = cursor
   if (totalSlots != bufferCapacity) → CreateParticleBuffer()（重建 buffer + 初始化 freelist）
```

> **`CreateParticleBuffer()` 只在尺寸变化时调用**（`totalSlots != bufferCapacity`），
> 与现在 `Draw()` 里的容量变化重建条件并列，不引入新的每帧路径。
> ⚠️ **落地时的订正（[发射池 §12.5](../issues/emission-pool.md)）**：`ComputeTotalSlots()` 最终用 **Σ`maxParticles`（INI 请求量）**
> 再夹 `ParticleCapacity`，并把 `LoadEmitters()` 排在 `CreateParticleBuffer()` **之前**，否则容量缩小时会用旧 `quota` 填新尺寸 buffer ⇒ 越界闪退。

### 6.2 硬分区（prefix-sum 槽位区间）

```
全局池（particleBuffer，容量 = ParticleCapacity）
┌────────────┬────────────┬───────────┬────────────────────────┐
│ emitter 0  │ emitter 1  │ emitter 2 │        空闲尾部         │
│ [0, q0)    │ [q0, q1)   │ ...       │                         │
└────────────┴────────────┴───────────┴────────────────────────┘
     ↑ slotBase_i               ↑ totalSlots                ↑ ParticleCapacity
```

- **硬分区**：区间一旦切好，发射器之间**互不侵占**（不会出现"emitter 0 用光了 emitter 1 的槽"）；
- `slotBase_i` + `quota_i`（写进 `EmitterData`）就是发射器 i 的全部内存视野；
- **空闲尾部**（`[totalSlots, ParticleCapacity)`）**闲置**，不参与任何 dispatch / draw。

### 6.3 freelist 时序（一帧延迟回收，天然规避同帧竞争）

每个发射器 i 的 freelist 是 `deadListBuffer` 中区 `[slotBase_i, slotBase_i + quota_i)`，
栈顶指针是 `deadCountBuffer[i] = head_i`。**初始** `head_i = quota_i`，区内第 k 项 = `k`（局部分配下标）。

一帧内的顺序（**Emit 在 Simulate 之前**，两者是**两个独立 dispatch**）：

| 步骤 | 对 freelist 的操作 | 说明 |
|---|---|---|
| `EmitCS(i)` | **pop**：原子读取 `available`；非零时尝试 `InterlockedCompareExchange(head_i, available, available - 1, observed)`；只有 `observed == available` 才领取 `deadList[slotBase_i + available - 1]`，否则沿 `observed` 重试；0 时直接放弃 | 只消费**上一帧**死掉的槽；不允许先减再回滚 |
| `SimulateCS(i)` | **push**：粒子死亡时 `deadList[slotBase_i + InterlockedAdd(head_i, +1)] = localSlot`（并置 `maxLife = 0`） | 本帧死的槽，下帧才可能被复用 |

> **为什么不会发生 pop/push 同帧竞争**：Emit 与 Simulate 是两个先后执行的 dispatch（D3D11 会为共用 UAV 排序）。
> 帧 N 的 Emit **只** pop（此时 Simulate 尚未跑，没有本帧 push 干扰）；帧 N 的 Simulate **只** push。
> 于是帧 N 的 push 恰好是帧 N+1 的 Emit 可 pop 的 —— 这就是 `PLAN.md` **§5.3** 设想的"一帧延迟回收"。

> **pop 仍有并发**：同一 Emit dispatch 内的线程／线程组仍会争用 `head_i`。合法初值下必须始终保持 `0 <= head_i <= quota_i`，只有非零 CAS 成功者可以读对应栈项；不能靠事后回滚掩盖短暂下溢。该 pass 内只减不增，下一 dispatch 才 push，因此无需处理同 pass 的 push/pop ABA。
>
> **兜底**：若某发射器一帧内发的比回收的多（`spawnCount_i > head_i`），Emit 会在 `head_i` 触底时**放弃多出的发射**（不覆盖活粒子）。这正是"配额"该有的硬边界。
>
> 相关故障与证据：[长寿命满池后的闪烁](../issues/emission-pool.md#freelist-saturation-underflow)。

### 6.4 D7 超配：先到先得（FCFS）硬截断

- 顺序 = **INI 文件装载顺序**（`std::filesystem::directory_iterator` 的顺序；同一目录内的顺序不保证稳定，**若要严格可复现的顺序，需显式按文件名排序**，见 §11 待定项）。
- 池不够时：**靠前的发射器优先拿满**，靠后的被截断到 `quota_i`，必要时截到 0；
- 每次截断都 `logger::warn`，日志内容包含：发射器名、需求、实得、池总量；
- **不做**任何"按比例削减 / 轮转 / 动态抢占"——D7 明确要求 FCFS + 硬截断。

> 好处：行为**可预测、可复现、易解释**；坏处：一个超大发射器放前面会饿死后面的发射器（这是刻意的取舍，写进公开文档即可）。

### 6.5 每帧循环（`Draw()` 从"只处理第一个"改为"遍历所有"）

```
for each emitter i:
    ── CPU：更新发射状态（§5.1 / §4.3 / §7），填 EmitterData（含 spawnCount / slotBase / emitterIndex）
    emitterCB->Update(data_i)
    ── Pass 1a：EmitCS(i)      Dispatch(ceil(spawnCount_i / 64))        // spawnCount_i == 0 则跳过
    ── Pass 1b：SimulateCS(i)  Dispatch(ceil(quota_i / 64))
             局部线程 j ↔ 全局槽 slotBase_i + j
    ── Pass 2：Draw(i)         DrawInstanced(4, quota_i, 0, 0)          // 全量区间（剔除仍关闭）
```

- `SimulateCS` 需要知道 `slotBase_i`：从 `emitter.slotBase` 读，`globalSlot = emitter.slotBase + j`；
- `RenderVS` 同样用 `SV_InstanceID + slotBase`（或直接把 `slotBase` 放进 `EmitterData` 供 VS 读取 —— VS 本来就绑了 `EmitterCB@b0`）；
- **每发射器独立 dispatch / draw** = D5 锁定的方案（**不**引入 emitter 表 + `emitterIndex` 间接寻址）。

> **纹理（D3，2026-10-18 已落地）**：`LoadEmitterTextures()` 遍历**全部** emitter，每个都按自己的
> `[Emitter] Texture` 解析进共享注册表（同一路径只加载一次），`textureIndex` 是真实索引；
> `Draw()` 在每轮 draw 前绑该 emitter 的 SRV，不再有「只加载 front」或「非首发射器退化」的限制。
> 详见 [发射形状与每发射器贴图 §1](./emitter-shapes.md)。

> ⚠️ **落地订正（[发射池 §32.5](../issues/emission-pool.md)）**：`DrawInstanced` 的第四个参数（`StartInstanceLocation`）
> **不会**抬升 `SV_InstanceID` ⇒ 最终写法是 `DrawInstanced(4, quota, 0, 0)` + `slotIndex = emitter.slotBase + instanceID`。

---

## 7. D6：爆发（随 D5 一起做）

### 7.1 INI schema

```ini
[Burst]
Count    = 0        ; 0 = 无爆发；> 0 = 每次触发的粒子数
Interval = 1.0      ; 两次爆发之间的秒数
Cycles   = -1       ; 触发次数上限；-1 = 无限
```

### 7.2 触发逻辑（CPU，每发射器）

```
if (burstCount > 0 && (burstCycles < 0 || burstsFired < burstCycles)):
    burstTimer -= dt
    if (burstTimer <= 0):
        burstTimer += burstInterval        // 用 += 而非 = 0，避免长时间卡顿时"欠账"丢失
        burstsFired++
        burstSpawnThisFrame += burstCount  // 叠加进本帧 spawnCount
```

> 落地时补两条（[性能归因/发射池](../issues/emission-pool.md)）：
> `burstTimer` 初值 = **0**（装载后第一帧就爆）；单帧长于一个间隔时把 timer 拉回一个间隔，避免卡顿后连发一串。
> `Interval` 夹到 ≥ 0.01 s，防止 0 变成"每帧无限爆发"。

### 7.3 与子帧铺开的配合（默认行为）

一次爆发在**帧内某一瞬间**发生，但帧是离散的。默认做法：把这次爆发的 `Count` 个粒子
**沿本帧的世界空间路径均匀铺开**（复用 §5.3 的 `t_j`）：`t_j = (j + 0.5) / burstCount`，
位置 = `lerp(prev_i, cur_i, t_j)`，初始 `life` 偏移 = `(1 - t_j) * dt`。

> **点扩散（全部落在同一个精确时刻的同一位置）延后**，因为它需要「爆发时刻 → 帧内插值参数」的精确映射，
> 收益有限而复杂度高。当前"沿路径铺开"已经能让高速/移动中的爆发看起来连续。

### 7.4 两个入口：自动挡（`Cycles`）与手动挡（触发信号）

爆发只有一个**执行**路径（`UpdateBurst()` 返回 `burstCount`，与速率模式的余数相加后一起被 `quota` 夹住），
但有两个**触发来源**，二者互不干涉：

| 入口 | 谁决定何时发 | 受哪个参数约束 | 说明 |
|---|---|---|---|
| **自动挡** | 发射源自己的时间轴 | `[Burst] Interval` / `Cycles` | `Cycles` **只**管这条排程：`-1` 无限、`0` 一次都不发、`N` 发 N 次后停止。它**不是**"爆发功能的开关" |
| **手动挡** | 外部信号（游戏事件：挥砍、施法、踩地、脚本） | 无（复用同一份 `[Burst] Count`） | CPU 侧信号，下一帧 `Draw()` 消费，给该发射源**额外**加一发 `burstCount`；**不受 `Cycles` 限制** —— 事件驱动的爆发不该被排程计数器拦住 |

手动挡的运行期表示是 `EmitterDefinition::pendingManualBursts`（**不读 INI**，纯运行期计数）：

```
autoBurst   = UpdateBurst(definition, dt)                     // 自动挡：唯一受 Cycles / Interval 约束的路径
manualBurst = definition.pendingManualBursts * definition.burstCount
definition.pendingManualBursts = 0                            // 消费即清零，不排队、不跨帧欠账
spawnCount  = min(rateCount + autoBurst + manualBurst, quota)
```

一帧内被触发 N 次就发 N 发（计数累加，不是布尔开关），因为"连击打了三下"应该看到三团火花。

**信号 API（对外契约，将来不返工）**：提供**按名** / **按下标** / **全体**三个入口，
全部是 CPU 侧函数，**只在游戏线程调用**（它们只改 `EmitterDefinition` 的计数器，不碰任何 D3D 状态），
语义是"给这个**已有**发射源记一发待发爆发"，下一帧 `Draw()` 时消费。返回值是**被记账的发射源数**
（`0` = 没找到 / 没有可用源），调用方据此自测。

> **范围声明（重要）**：本轮**只做信号层**，不涉及"运行期按事件新建发射源"。
> 也就是说，今天能表达的是「让**已经存在**的爆发源响一下」（法杖挥砍 → 已有的枪口焰响一发），
> **不是**「每次施法都长出一个新的发射源」。后者属于**实例化**特性（发射源 ↔ 光源/法术的来源关联、
> 动态池分区、生命周期回收），单独一轮设计；届时实例化出来的新源**直接复用同一套信号**即可，本层不作废。

---

## 8. 改动清单（文件级）

### 8.1 `CommunityShaders/src/Features/GPUParticles.h`

| 项 | 改动 |
|---|---|
| `EmitterData` | 尾部追加 `prevPosition` / `spawnRateDistance` / `slotBase` / `maxSpawnPerFrame` / `spawnCount` / `emitterIndex`；新增 4 条 offset/大小断言（总 240 B） |
| `EmitterDefinition` | 追加 §3.3 的 10 个字段（发射参数 + 运行期状态） |
| 常量 | 新增 `static constexpr uint32_t kDefaultMaxSpawnPerFrame = 64;` |
| 成员 | 新增 `eastl::unique_ptr<Buffer> deadListBuffer;` / `deadCountBuffer;` |
| 注释 | `EmitterData.position` 的注释由「render space」改为「**world space**」；`maxParticles` 注释改为「**per-emitter quota**」 |

### 8.2 `CommunityShaders/src/Features/GPUParticles.cpp`

| 函数 | 改动 |
|---|---|
| `LoadEmitters()` | 末尾追加 **预检 / 分配 / 回收** 三阶段（FCFS 前缀和 + `logger::warn`），产出每发射器 `slotBase_i` / `quota_i`；必要时重建 buffer |
| `LoadEmitterIni()` | 解析 `[Emission] SpawnRateDistance` / `MaxSpawnPerFrame`、`[Burst] Count / Interval / Cycles` |
| `BuildEmitterData()` | **不再**减 `CameraPosAdjust`（`position`/`prevPosition` 存世界坐标）；填 `slotBase` / `maxSpawnPerFrame` / `spawnCount` / `emitterIndex`；`spawnRateDistance` 一并写入 |
| `CreateParticleBuffer()` | 一并创建并**初始化** `deadListBuffer` / `deadCountBuffer`（手工填 `D3D11_BUFFER_DESC`，见 §3.4）；粒子 buffer 大小按 `totalSlots` |
| `Draw()` | 由「只处理 `emitters.front()`」改为 **逐发射器循环**（§6.5）：更新 CPU 发射状态 → `EmitCS` → `SimulateCS` → `Draw` |
| `CreateShaders()` | 追加编译 `EmitCS.hlsl`；失败时整体降级（与现有 `renderVS/renderPS/simulateCS` 同处理） |

### 8.3 `CommunityShaders/features/GPUParticles/Shaders/GPUParticles/`

| 文件 | 改动 |
|---|---|
| `EmitCS.hlsl` | **新建**。`u0` = particles（RW）、`u1` = deadList、`u2` = deadCount；读 `EmitterCB@b0` / `PerFrameCB@b1`；**不需要** `FrameBuffer`（粒子保持世界坐标，见 §4.4） |
| `SimulateCS.hlsl` | **去掉"死亡即重生"分支**；`slotIndex = emitter.slotBase + dispatchThreadID.x`；粒子死亡时 `push` 回 freelist 并置 `maxLife = 0`；不再需要 `GPUParticles_Spawn`（迁到 `EmitCS`） |
| `GPUParticles.hlsli` | `EmitterData` 同步追加 6 个字段；`GPUParticles_Spawn` 若被 `EmitCS` 复用则保留，否则迁走 |
| `RenderVS.hlsl` | ~~fallback 路径**不改索引**：`slotIndex = instanceID` 保持不变，`+ slotBase` 交给 `DrawInstanced` 的 `StartInstanceLocation`~~ —— **已作废（见 [发射池 §13.6](../issues/emission-pool.md#136-定案施加修法-d2026-10-07)）**：实测 `StartInstanceLocation` 并不抬升 `SV_InstanceID`；改为 `slotIndex = emitter.slotBase + instanceID`，`DrawInstanced` 第四个参数固定 `0`；投影前减当前相机位置（见 §4.4 / §4.6） |
| `CullCS.hlsl` | 视锥测试前减当前相机位置（见 §4.4 / §4.6；当前整体注释，本轮不启用） |

### 8.5 `CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini`

| 项 | 改动 |
|---|---|
| `[Info] Version` | `1-1-0` → **`1-2-0`**（本轮 shader 集合新增 `EmitCS.hlsl`） |

沿 `PLAN.md` **§20** 的既有约定：**shader 集合变了就抬 feature ini 版本号**，用户与打包都能一眼看出数据包内容不同。
这不只是标注 —— `Feature::Load()`（`src/Feature.cpp:83-100`）拿数据包里的版本与**构建期烘焙**
的 `FeatureVersions::FEATURE_MINIMAL_VERSIONS`（`CMakeLists.txt` glob `features/*/Shaders/Features/*.ini`
→ `cmake/FeatureVersions.h`）比对，数据包版本低于烘焙值即报错禁用。于是
「只换 DLL、没换数据包」的旧安装会**明确报版本过旧**（并提示用户去更新数据包），
而不是静默地少编译一个 `EmitCS.hlsl`、在运行期才崩。

> 门禁脚本同步：`tools/cs-check-shaders.bat` 的 stage 列表也要跟着 shader 集合走，
> 本轮已从 5 项加到 **6 项**（新增 `EMIT_CS_EXIT`）。
> 顺带修掉该脚本一个**预存缺陷**：`where fxc` 失败时（即没跑过 `vcvars64.bat` 的 shell）会回退到
> 带空格的 SDK 路径（`C:\Program Files (x86)\Windows Kits\...\fxc.exe`）却没加引号，
> 6 项会**全部**以 `9009`（`'C:\Program' 不是内部或外部命令`）收场，**看起来像 shader 报错其实不是**。
> 实测过程留档：先补 5 处引号 → `5/6` 通过、只剩 `CULL_CS_EXIT=9009`；补上第 6 处（`CullCS`）后 **6/6**。
> 现在所有调用都写成 `"%FXC%"`。判定纪律依旧：看 `_shader-check.log` 末尾的 6 个 `*_EXIT=`。
> 该日志新增一行 `FXC=` 记录本次实际解析到的编译器（`FXC=fxc` = PATH 命中，绝不会出现 9009），
> 便于区分「没找到 fxc」与「shader 有错」。

---

## 9. INI schema 增补

在现有 `[Emission]` 段后追加（保持 `default.ini` 现有的"注释即文档"风格）：

```ini
[Emission]
; Particles per second (time mode). Emitted by a remainder accumulator, so a
; fractional rate such as 0.5 still works: the leftover carries to the next frame.
SpawnRate           = 256
; Distance mode: particles per world unit travelled. 0 turns it off. Useful for
; trails behind moving emitters. Time and distance mode can be combined.
SpawnRateDistance   = 0.0
; Hard cap on how many particles one emitter may spawn in a single frame. Keeps a
; frame spike (a stall, a load, a breakpoint) from dumping the whole quota at once.
MaxSpawnPerFrame    = 64

[Burst]
; Periodic bursts on top of the continuous rate. Count = 0 disables bursts.
; Interval is in seconds, Cycles limits how many bursts fire (-1 = unlimited).
; The particles of one burst are spread evenly along the frame's path, so a burst
; from a moving emitter still looks continuous.
Count               = 0
Interval            = 1.0
Cycles              = -1
```

> `MaxParticles`（`[Emitter]` 段）语义收紧：从"想要多少槽位"变为"**在全局池中最多分到多少**"；
> 池不够时按 INI 顺序先到先得（§6.4），被截断时会写 `logger::warn`。

---

## 10. 实施顺序（3 步，每步都能独立编译）

> **每一步结束后都应能编译通过**（`cs-build-task.bat`，输出直接打到控制台），
> 便于把"编译错误"与"运行期行为"两类问题分开定位。**本轮不以实机验证为前提**（先保证编译与逻辑自洽）。

### Step 1 —— 地基（D4 空间 + freelist + EmitCS + SimulateCS 回收，**单发射器 + Time 模式**）✅ 已完成

1. `EmitterData` 加字段 + 断言 + HLSL 同步；
2. `BuildEmitterData()` 改为世界坐标 + `prevPosition`；
3. 新建 `EmitCS.hlsl`（只做 Time 模式 + freelist pop + 世界空间插值）；
4. `SimulateCS.hlsl` 去掉重生、`+slotBase`、死亡 push；
5. `CreateParticleBuffer()` 建 freelist；`CreateShaders()` 编译 `EmitCS`；
6. `Draw()` 单发射器：Emit → Simulate → Draw；
7. `features/GPUParticles/Shaders/Features/GPUParticles.ini` 版本 `1-1-0` → `1-2-0`（shader 集合变了，理由见 §8.5）。

**验收**：编译通过；游戏内粒子仍能出现（数量由 `SpawnRate` 决定，不再是"恒满槽"）。

### Step 2 —— 完整发射（D1 余数 + Distance + Burst + `MaxSpawnPerFrame` + INI）✅ 已完成（2026-10-08）

1. `EmitterDefinition` / `LoadEmitterIni()` 补 `SpawnRateDistance` / `MaxSpawnPerFrame` / `[Burst]` ✅
   （另加 `GetIniInt()` 辅助函数：`Cycles = -1` 这类负值会被 `GetIniUInt()` 当"非法"退回默认值，不能复用）；
2. `Draw()` 的 CPU 侧实现 §5.1 累加公式 + §7.2 爆发 ✅
   （拆成两个成员函数：`ComputeSpawnCount()` 管两种速率 + 余数，`UpdateBurst()` 管爆发计时；
   `Draw()` 把两者相加后再夹 `quota`。**`MaxSpawnPerFrame` 只约束速率、不约束爆发**，见 §5.4 / §7.2）；
3. `EmitCS` 支持 `t_j` 铺开 + 爆发（复用同一 `spawnCount` 通道）—— Step 1 的 `EmitCS` 本来就是按
   `spawnCount` 派发、并在 shader 内用 `t_j` 插值，所以**本步 shader 一行未改**，只是把
   `spawnCount` 的算法补齐。

**验收**：`SpawnRate = 0.5` 能真的每秒发 0.5 个；`SpawnRateDistance` 生效；爆发按 Interval 触发。

> **实机状态（2026-10-22 核对）**：爆发路径（面板 `Trigger` / `Trigger All Burst Sources`）**已实机通过**
> （[发射池 §15.2](../issues/emission-pool.md#152-门禁实测) ③）；
> **小数速率**（`SpawnRate = 0.5` 真的每秒 0.5 个）与 **`SpawnRateDistance`**（按位移发射）两条
> **仍未单独验过** —— 那次 5/5 验的是面板可观测性，不是这两条细口径。

> **实机自测入口（当时顺带加的调试开关，**已被 Step A 取代**）**：设置面板新增 `Debug` 分组。
> 勾上 `Debug Burst Source` 会往发射器列表**末尾**追加一个手写定义 `debug_burst`
> （`SpawnRate = 0` / `SpawnRateDistance = 0` / `Burst.Count = 256` / `Burst.Cycles = 0`，
> 也就是"永不自动爆发"），点 `Trigger Test Burst` 才发一发（256 粒、半球喷发、品红→蓝）。
> 它是**普通 `EmitterDefinition`**，走同一套 Emit / Simulate / Draw 与同一套配额规则，
> 所以验证的是真通路；位置跟随 `Follow Player`，因此**不需要为了试爆发去写一个 INI**。
> 它排在最后，所以池不够时它先被饿死，不会影响真实内容。
>
> ⚠️ **该方案已作废**（[发射池 §14.5 / §14.7 Step A](../issues/emission-pool.md#147-本轮三步每步都能独立编译)）：
> 它把"爆发"和一个**假发射源**绑在一起，于是"要验爆发先得有一个能拿到配额的 debug 源" —— 正是"饿死在面板上
> 完全不可见"那条因果链的起点。现改为**信号打在任意真实源上** + 面板每行一个 `Trigger` 按钮。

### Step 3 —— 多发射器（D2/D5/D7 池 + 配额 + FCFS + 每发射器循环）✅ 已完成（2026-10-08：D7 汇总告警补齐）

本步定死 CPU / shader 的分工：**CPU 完全拥有池的切分与每帧发射量，shader 只从 `EmitterData`
读回 `slotBase` / `emitterIndex` / `maxParticles` / `spawnCount`**。`EmitCS.hlsl` 已经用
`emitter.slotBase + deadList[...]` 取全局槽位，`SimulateCS.hlsl` 已经用
`emitter.slotBase + dispatchThreadID.x` 遍历本发射器的槽，所以本步**只改 CPU 侧，shader 一行不动**。

1. `EmitterDefinition` 加 `slotBase`（本发射器在全局池中的起始槽）与 `quota`（FCFS 分配到的槽数）；
2. `LoadEmitterIni()` **去掉** `maxParticles` 的 `std::min(..., GetParticleCapacity())` 夹取：保留 INI 的
   原始请求量，真正的截断交给第 3 步的 FCFS；
3. `LoadEmitters()`：`directory_iterator` 的结果**先按文件名排序**（§6.4 的 FCFS 要可复现），再按顺序做
   前缀和分配：`slotBase_i = Σ_{k<i} quota_k`、`quota_i = min(requested_i, capacity - slotBase_i)`；
   任何被截断的发射器写一条 `logger::warn`；
4. `ComputeTotalSlots()` 改为 **Σ`maxParticles` 再夹 `ParticleCapacity`**（== Σ`quota` == `min(Σrequested, capacity)`；用请求量以便 `Draw()` 能感知容量双向变化，见 [发射池 §12.5](../issues/emission-pool.md)），不再是 `front().maxParticles`；
5. `CreateParticleBuffer()` 把 freelist 修正为**局部索引**（见下方陷阱）；
6. `BuildEmitterData()` 的 `textureIndex` 按发射器给：**每个 emitter 自己的注册表索引**（D3 已于 2026-10-18
   落地，不再有「仅首发射器」的限制，见 [发射形状与每发射器贴图](./emitter-shapes.md)）；
7. `Draw()` 把 `emitters.front()` 换成 **for 循环遍历每个发射器**：每轮取 `definition`，
   `ComputeSpawnCount(..., definition.quota)` → `BuildEmitterData(..., emitterIndex, definition.slotBase, spawnCount)`
   → 更新 CB → `Emit`(dispatch `spawnCount`) → `Simulate`(dispatch `definition.quota`) → `Draw`；
   收尾用 `DrawInstanced(4, definition.quota, 0, definition.slotBase)`；
8. `default.ini` 补文档键。

> **陷阱：freelist 必须是局部索引。** `CreateParticleBuffer()` 现在写的是 `initialDeadList[slot] = slot`
> （全局索引）、`deadCount[0] = totalSlots`。单发射器（`slotBase == 0`）下两者和局部索引等价，所以
> 现在看不出问题；一旦多发射器，`EmitCS` 算的是 `slotBase + entry`，全局 entry 会让后一个发射器
> **覆盖前一个的槽**。第 5 步要改成第 i 段 `[slotBase_i, slotBase_i + quota_i)` 的 entry 存
> `0..quota_i-1`，并把 `deadCount[i]` 初始化为 `quota_i`。

> **`RenderVS.hlsl` 不需要改。** 顶点着色器用 `slotIndex = instanceID` 索引粒子 buffer，而
> `DrawInstanced` 的第 4 个参数 `StartInstanceLocation` 会把 `SV_InstanceID` 的起点抬到
> `definition.slotBase`，等于由引擎替它做"加 slotBase"。§7 表里原先写的"改 `+ emitter.slotBase`"作废：
> 那种写法只有 shader 内能拿到当前发射器 slotBase 时才必要，而 `StartInstanceLocation` 更省，
> 也不会牵动已注释的 `CullCS` 路径。
>
> **⚠ 本段结论已被实机否证（见 [发射池 §13.6](../issues/emission-pool.md#136-定案施加修法-d2026-10-07)）。** D3D11 的 `StartInstanceLocation` **不会**把起点加进
> `SV_InstanceID`，三次 draw 都从 0 起 ⇒ 全读 emitter 0。**正解恰是这段原先判为"作废"的写法**：
> `slotIndex = emitter.slotBase + instanceID`（`slotBase` 从 `EmitterCB@b0` 读），`DrawInstanced`
> 第四个参数固定 `0`。所以 §7 表里的写法才是对的，本段"不需要改"的结论错误。

**验收**：放多个 INI，各自按配额发射；把 `ParticleCapacity` 调小到不够用时，日志出现 FCFS 截断告警，前面发射器优先。

> **D7 汇总告警（2026-10-08 补）**：`LoadEmitters()` 在 FCFS 循环**之前**先把所有请求求和，一旦
> `Σ requested > capacity` 就先打一条
> `Pool exhausted: N emitter(s) ask for X particle(s) in total but the pool capacity is Y; ...`。
> 逐发射器的截断告警只说明症状（"我这个被砍到 Z 了"），读不出整套 INI 总共要多少，
> 所以"池不够用"这件事必须先单独说一次，否则只能靠人把 N 条告警加总。

---

## 11. 验收标准与待定子决策

### 11.1 验收标准（本轮）

| # | 标准 |
|---|---|
| 1 | `SpawnRate` 精确生效（含小数）：`0.5/s` 的长周期内计数符合预期，余数不丢 |
| 2 | 发射粒子沿本帧路径铺开（移动发射器不出现"一串同点"） |
| 3 | 相机移动 / 快转时，粒子**不随镜头被拖拽**（D4 世界空间插值） |
| 4 | 多个 emitter INI 各自生效；超出池容量时按 INI 顺序 FCFS 截断并打警告 |
| 5 | 编译零诊断；每帧**不**重建任何 GPU buffer（`Reset()` 仍为空实现，对齐 [§19](../issues/performance.md)） |

### 11.2 待定子决策（实现时确认，不影响主结构）

| 项 | 选项 | 决定 |
|---|---|---|
| INI 装载顺序是否显式排序 | 保持 `directory_iterator` 原序 / 按文件名排序 | **按文件名排序**（FCFS 需可复现；见 §6.4、§10 Step 3） |
| 传送 / 瞬移时是否强制 `prev = cur` | 阈值判断 / 不做 | 初版**不做**（FollowPlayer 连续移动，瞬移极少） |
| `t_j` 是否加抖动 | `(j+0.5)/count` / 加随机 | 初版 `(j+0.5)/count`，留作调参 |
| `deadCountStaging`（调试读回） | 做 / 不做 | **不做**（避免引入读回停顿）；后期为面板计数读数补了 staging（[发射池 §23.3](../issues/camera-space-saga.md)） |
| 邻接发射器贴图（D3） | 共用首张 / 程序化 | **已改为每个 emitter 独立贴图**（2026-10-18，见 [发射形状与每发射器贴图](./emitter-shapes.md)） |
| 是否重新启用 CullCS | 本轮启用 / 延后 | **延后**单独一轮（见 §1.5） |

### 11.3 已知限制（写进公开文档）

- 本轮**不引入** emitter 表 / `emitterIndex` 间接寻址（D5 决策）；
- 每发射器贴图已落地（D3，2026-10-18）：每个 emitter 独立 DDS / SRV，按路径去重；
- 池耗尽时**后到的发射器会被饿死**（FCFS 的刻意取舍）；
- `MaxParticles` 是**存活上限**（ceiling），不是"要保持填满的槽数"：饱和时稳态发射率 = `quota / 平均寿命`
  （由 `LifeMin` / `LifeMax` 决定），多余的新生请求在 `EmitCS` 抢不到空槽（freelist pop 失败）时**直接丢弃**，
  没有队列、也没有跨帧补偿。所以 `SpawnRate` 调到与 `MaxParticles` 同量级后看到"数字不再增长"，
  是**设计如此**，不是卡住（详见 [发射池 §14.3](../issues/emission-pool.md)）。