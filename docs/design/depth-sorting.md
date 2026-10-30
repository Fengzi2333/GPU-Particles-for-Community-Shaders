# 深度排序与 Alpha 混合

> 📚 [文档中心](../README.md) > design/ > 本文
>
> 2026-10-22 落地（**每发射器排序**）→ 2026-10-23 升级为 **跨发射器全局排序**
> → 2026-10-24 上午临时停用共享列表 → **2026-10-24 下午审计后恢复，1-7-3 后用户确认排序相关问题全部解决**。
> 两件事解决同一个问题：**`Alpha` 混合模式终于可用**，并且两个 alpha 粒子源重叠时不再「后画的盖先画的」。
> 相关：[技术方案 §5.4 混合模式](./tech-design.md) · [发射池](./emission-pool.md) · [发射形状与每发射器贴图](./emitter-shapes.md)
> 相关排查：[相机/坐标空间](../issues/camera-space-saga.md)（排序键为什么用径向距离而不是视空间 Z） ·
> [跨发射器全局排序：停用 → 审计 → 恢复](../issues/global-alpha-sorting.md)（共享列表的停用、审计结论与恢复代价）

---

## 1. 为什么需要排序

按 alpha 混合的公式是 `src.a * src + (1 - src.a) * dst`。这个式子**不是可交换的**：
先画远处的 A 再画近处的 B，与先画 B 再画 A，结果不同。

而 D3D11 的绘制顺序是**实例顺序**（`SV_InstanceID` 递增），粒子缓冲里的槽位顺序
= 发射顺序 = 与深度无关。所以「按深度从后往前画」这件事，必须由 GPU 把粒子**重排**一遍。

| 混合模式 | 公式 | 是否需要排序 |
|---|---|---|
| `Additive` | `src + dst` | ❌ 顺序无关（可交换） |
| `Premultiplied` | `src + dst * (1 - src.a)` | ✅ 需要 |
| `Alpha` | `src.a * src + (1 - src.a) * dst` | ✅ 需要 |

2026-10-08 之前 `Premultiplied` 是「不排序也上线」的权宜之计 —— 那时排序根本不存在。
排序落地后它一并纳入排序：它和 `Alpha` 一样需要 back-to-front，
只是错时的表现轻一些（见 [tech-design.md §5.4](./tech-design.md)）。

## 2. 为什么自己写排序，而不是用 FidelityFX Parallel Sort

`CommunityShaders\extern\FidelityFX-SDK` 里**确实有** `ffx_parallelsort` 组件
（`sdk\src\components\parallelsort\ffx_parallelsort.cpp`），但**用不了**：

- 该组件的实现建立在 `FfxPipelineState` / `FfxDispatchPayload` 抽象上，
  而这层只有 **DX12 与 Vulkan** 后端；
- SDK 的 **DX11 后端**（`sdk\src\backends\dx11`）只覆盖 FSR1/2/3、FrameInterpolation、
  OpticalFlow —— **没有 parallelsort**；
- Community Shaders 主线是 **D3D11**。

> 本项目的工具链同时钉住了 `FidelityFX-SDK`（`d3fc8bcd…`）与 `Streamline-DX12`，
> 前者已经在编译 FSR3（`cmake/FidelityFX-SDK.cmake` 里 `ffx_backend_dx11_x64`）。
> 但排序组件不在 DX11 后端的覆盖范围内。

于是排序自己写。代价是四个 shader 文件，收益是：**全部落在本项目自己的 shader 目录里**，
能被 `tools\cs-check-shaders.bat` 在**编译期**校验（CS 的 shader 是运行时编译的，
一个 HLSL 笔误只会在进游戏后才炸），并且随 CS 数据包一起分发，不引入新依赖。

## 3. 算法：按距离分桶的计数排序

不用比较排序（bitonic / radix），用**计数排序**：因为粒子数量事先不知道，
而桶的数量是固定的。

### 3.1 排序键

键 = 粒子到相机的**径向距离**，再取 IEEE 754 位模式的**高 15 位**：

```hlsl
const float distance = length(particlePosition - cameraPosition);
const uint magnitude = asuint(distance) >> 16;      // 符号位 + 8 位指数 + 7 位尾数
const uint bin = (GPUPARTICLES_SORT_BIN_COUNT - 1u) - magnitude;
```

三个性质：

1. **单调**：正浮点数的位模式随数值单调递增，所以分桶天然继承了大小关系 —— 不需要比较排序。
2. **反向取补**：bin 越小 = 距离越远 ⇒ **升序 bin = 从后往前**（far first），正是 alpha 混合要的顺序。
3. **分辨率**：15 位 ⇒ 距离的 **1/128**。两个粒子近到 0.8% 以内才可能换序，
   而这个距离差远小于精灵图自身的厚度，看不出来。

> **为什么是径向距离，不是视空间 Z？**
> 视空间 Z 的符号依赖视空间手性、平移分量依赖 `CameraView` 的第 4 行是否为零 ——
> 这两件事在 [camera-space-saga](../issues/camera-space-saga.md) 里都曾是悬案，
> 且**错了不会崩，只会静默地把整个顺序反过来**（渲染上表现为「alpha 看起来像没排序」）。
> 相机世界坐标是干净的：整条绘制管线都在减它（`GPUParticles_CameraPosAdjust`），
> 它错了画面早就歪了，不会只剩排序错。
> 代价是斜视角下径向距离与视空间深度有差异 —— 对 alpha 混合来说，前者反而更接近「到相机的距离」的物理含义。

### 3.2 桶数

`GPUPARTICLES_SORT_BIN_COUNT = 32768`（15 位能取到的最大值）。

- 分辨率 = 距离的 1/128；
- 桶表 = 32768 × 4 B = **128 KB**（两份：直方图 + 计数器，共 256 KB）；
- 扫描 pass 用 **1 个 workgroup / 256 线程**，每线程 128 个桶。

桶数在两处定义，必须一致：

| 位置 | 常量 |
|---|---|
| `features\GPUParticles\Shaders\GPUParticles\SortCommon.hlsli` | `GPUPARTICLES_SORT_BIN_COUNT` |
| `src\Features\GPUParticles.h` | `GPUParticles::kSortBinCount` |

### 3.3 渲染组：一个 draw 只能绑一套状态

D3D11 的**一次 draw 只能绑一个混合状态、一张贴图、一个深度状态**。
所以「两个 alpha 发射器按深度交错」这件事，只有在**它们共享同一次 draw** 时才做得出来 ——
也就是先把它们合成一个「渲染组」：

| 组的键 | 成员 |
|---|---|
| 混合模式 | `Alpha` 或 `Premultiplied`（两者是**不同的**混合状态与像素着色器变体） |
| 深度状态 | 测试场景深度 / 不测试 |

> **`Additive` 不成组**：加法混合与顺序无关（可交换），既不需要排序，也不需要合批。
> 它保持**逐发射器一次 draw**，因此不必为它引入 build pass 与合批开销。

组的划分在 `GPUParticles::BuildRenderGroups()` 里完成，每个发射器拿到一个
**组内偏移** `groupEntryBase`：它的粒子占据组列表的
`[groupEntryBase, groupEntryBase + quota)` 区间。

> **共享列表（2026-10-24 恢复）**：组合并模式与深度状态都相同的
> alpha / premultiplied 发射器**共用一份直方图、一份每桶计数器、一张排序列表**，
> 粒子在**同一张列表**里按深度交错。
> 组内偏移 `groupEntryBase` 就是这份列表的分配依据 ——
> 排序 pass 用它偏移数组访问，于是「一个直方图服务多个发射器」成立。
>
> 停用与恢复的过程、审计结论与代价见
> [跨发射器全局排序：停用 → 审计 → 恢复](../issues/global-alpha-sorting.md)。

### 3.4 四个 pass：**按组排序**，不是按发射器

排序的对象是「一个渲染组」。组内所有发射器**共享一份直方图与一份每桶计数器**，
所以它们的粒子在**同一张列表**里按深度交错，而不是「一个发射器的整块盖在另一个上面」。

| # | shader | 作用 | 频次 |
|---|---|---|---|
| 0 | （CPU 清零） | 清直方图 + 每桶计数器 | 每组一次 |
| 1 | `SortBuildCS.hlsl` | 粒子缓冲 → **槽位列表** + **每个槽位的 bin**（写到组内偏移处） | 每发射器一次 |
| 2 | `SortHistogramCS.hlsl` | bin → **每个桶的计数**（直方图，组共享） | 每发射器一次 |
| 3 | `SortScanCS.hlsl` | 直方图 → **每个桶的起始偏移**（原地改写直方图） | 每组一次 |
| 4 | `SortScatterCS.hlsl` | (bin, 槽位) → **排好序的槽位列表** | 每发射器一次 |

几个实现要点：

- **组内偏移**：`emitter.groupParams.x`（在 `EmitterData` 里）就是该发射器在组列表里的起点。
  build / histogram / scatter 三个 pass 的数组访问都用它偏移，
  这正是「一个直方图服务多个发射器」的实现方式。
- **列表不压缩**：列表长度恒等于组的配额之和，**死槽位也在里面**（顶点着色器把
  `maxLife <= 0` 的槽位缩成零尺寸四边形，本来就不产生任何片元）。
  好处是**不需要读回存活数量**、不需要间接绘制参数 —— 实例数还是配额之和，和排序前完全一样。
- **直方图原地变成偏移表**：扫描 pass 里每个线程只读自己的桶、且**先读后写**，
  所以一份 buffer 同时当直方图和偏移表用，省一份 128 KB。
- **桶内顺序任意**：散布 pass 用每桶一个原子计数器取名次，桶内谁先谁后不确定 ——
  但同一桶里的粒子相差不到距离的 1/128，顺序不可见。
- **绑定必须干净**：D3D11 不允许同一 buffer 同时是 UAV 和 SRV（运行时会静默解绑冲突的那个），
  所以每个 pass 前都把 compute 阶段的 UAV / SRV / CB 全部置空
  （compute 阶段的绑定不在 `D3D11ScopedPostFxBackup` 的覆盖范围内）。
- **组之间串行**：排序缓冲只有一份，组 A 排完 → 画完 → 组 B 才能覆盖它。
  D3D11 的命令流保证「读 → 写」的顺序，不需要额外屏障。

## 4. 绘制侧：一次 draw 画一个组

> **不变量：每条绘制路径都要自己绑它读的常量缓冲。**
> 组级 draw 与逐发射器 draw 共用同一对常量缓冲（`b0` = 每发射器块、`b1` = 每帧块），
> 所以这两对绑定写在**两条路径之前**，一次绑定两条共用 ——
> 写在其中一条路径内部，另一条路径就可能在它一次都没执行时拿到引擎遗留的内容。
> 组级 draw 尤其不能依赖 additive 循环：全 alpha 配置下那个循环体一次都不进。
> 见 [`issues/deferred-state-backup.md` 附加](../issues/deferred-state-backup.md)。

### 4.1 顶点着色器

排序产出的列表被顶点着色器按 `SV_InstanceID` 读取：

```hlsl
RenderVS.hlsl  +  /D GPUPARTICLES_SORTED_LIST=1
    StructuredBuffer<uint> GPUParticles_ParticleList : register(t1);
    uint slotIndex = GPUParticles_ParticleList[instanceID];
```

与「视锥剔除」那条（已停用）路径的可见列表**形状完全一样**（元素是全局池槽位），
所以两个 define 共用同一个资源声明与同一段代码，
区别只在于 C++ 侧往 `t1` 绑哪一份 buffer —— 不复制两套顶点着色器逻辑。

### 4.2 每发射器渲染数据：合成一次 draw 之后，参数从哪来

组级 draw **没有「当前发射器」这回事** —— 一次 draw 里可以混着好几个发射器的粒子。
所以每发射器的参数（尺寸曲线、颜色曲线、柔化距离、精灵切片）改成放在一个
**按 `emitterIndex` 索引的结构化缓冲**里，由粒子自己携带的 `emitterIndex` 查出来：

```hlsl
struct EmitterRenderData      // GPUParticles.hlsli，192 B
{
    float4 sizeKeys[4];      // 尺寸曲线
    float4 colorKeys[4];     // 颜色曲线
    float4 position;         // 发射原点（投影探针用）
    float4 softParams;       // x = softness, y = softenNearFade
    uint4  slotParams;       // x = 贴图切片, y = 发射器索引, z = 池槽位基址, w = 配额
    float4 uvScale;          // 精灵在切片里的相对尺寸
};
```

**为什么另立一个结构体，而不是复用 `EmitterData`？**
`EmitterData` 是常量缓冲：常量缓冲的打包规则给 `float3` 16 字节，
结构化缓冲只给 12 字节 —— 同一份字段表在两种容器里布局不同，一个声明伺候不了两边。
`EmitterRenderData` 的成员**全是 `float4` / `uint4`**，两种容器里布局一致，
于是它可以被 `static_assert` 逐字段钉死（192 B，7 个 offset 断言）。

> 两级数据分离的铁律仍然成立：**每粒子结构里只放 `emitterIndex`**，
> 发射器的常量一个字节都没有塞进去。

> **这张表与分组方式无关。** 顶点着色器读的是
> `emitterRenderData[particle.emitterIndex]` ——
> 粒子的 `emitterIndex` 是全局发射器下标，所以无论组里有一个还是多个发射器，
> 查出来的曲线、切片、软化距离都完全一致。
> 共享列表的停用与恢复都不需要动这张表，也不需要动 shader。

**这个缓冲是 CPU 每帧写的，用法标志不是随便填的。**
`Buffer.h` 的 `StructuredBuffer::Update` 走 `Map(D3D11_MAP_WRITE_DISCARD)`，
D3D11 只允许这样打开 `D3D11_USAGE_DYNAMIC` + `D3D11_CPU_ACCESS_WRITE` 的缓冲；
建成 `D3D11_USAGE_DEFAULT` 会让 Map 返回 `E_INVALIDARG`，
异常从 `Draw()` 逃逸出去直接闪退（2026-10-23 实机踩中，
见 [`issues/texture-array.md` §2](../issues/texture-array.md)）。
上传语句另外包了 try/catch：驱动层失败时丢掉缓冲 ⇒ 排序不可用 ⇒ 退回 additive，
**而不是把游戏带走**。

### 4.3 精灵贴图：一张 `Texture2DArray`

组级 draw 只能绑**一张**贴图，所以所有发射器的精灵合成**一张纹理数组**，
一个不同的 DDS 文件占一个切片：

| | |
|---|---|
| 数组格式 | `DXGI_FORMAT_R8G8B8A8_UNORM`（或 `_SRGB`，取决于源文件） |
| 切片尺寸 | 所有精灵里**最大的宽 × 高** |
| mip | 整条链，按数组尺寸重新生成 |
| 采样 | `particleTextures.Sample(samp, float3(uv * uvScale, slice))` |

归一化规则（`GPUParticles::LoadEmitterTextures()`）：

- **格式统一**：切片必须同格式，所以 DDS 一律**解码到 8 位 RGBA**（DirectXTex `Decompress`）。
- **尺寸统一**：尺寸不同的精灵被**重采样**到统一尺寸
  （取最大宽高，不缩小任何一张）。**不是 padding** —— padding 会让 mip 选择偏一档，
  而重采样没有这个问题。副作用：长宽比与数组长宽比不同的精灵会被拉伸。
  要避免就**让所有精灵同尺寸**。
- **mip 重新生成**：文件自带的 mip 链属于它自己的尺寸，重采样后不能直接用，
  所以整条链重新生成一遍。
- **色彩空间**：数组只有一个格式，sRGB 标志是格式的一部分。
  与数组色彩空间不一致的精灵**被拒绝**（退回程序化精灵）而不是被悄悄转换。

> **重采样与 mip 链是自写的，不是 DirectXTex 的 `Resize` / `GenerateMipMaps`。**
> 这两个入口在本项目的 vcpkg `directxtex` 构建里**都返回 `E_NOTIMPL`**
> （实测，见 [`issues/texture-array.md` §3](../issues/texture-array.md)），
> 用它们的结果是**整条 mip 链生成失败 → 所有精灵贴图全丢**。
> 自写实现在 `src/Features/GPUParticles.cpp` 匿名命名空间：
> `ResampleImage`（缩小时面积平均、放大时双线性、sRGB 图在线性光里滤波）
> 与 `BuildMipChain`（逐级 `ResampleImage`）。
> 数值验证见 [`issues/texture-array.md` §3.3](../issues/texture-array.md)。

**切片怎么写进去**：只能走 `UpdateSubresource` + `D3D11CalcSubresource(mip, slice, mipLevels)`。
`CopySubresourceRegion` **做不到** —— 实测它只写 slice 0，其余切片留空。
这条是**实测结论**，不是推测（探针见 §8）。

**一张贴图都读不到时**：数组仍然存在，里头是一个 1×1 的全透明像素
（`CreatePlaceholderTextureArray()`）。像素着色器每帧都要采样这张数组，
所以它必须始终存在；切片号为 `kNoTexture` 的发射器在采样前就分支走了，
占位像素永远不会被读到。

### 4.4 混合模式对照表

| 发射器混合模式 | 分组 | 排序 | 顶点着色器 | 混合状态 | 像素着色器 |
|---|---|---|---|---|---|
| `Additive` | ❌ 逐发射器 | ❌ | `renderVS` | `ONE / ONE` | `renderPS` |
| `Premultiplied` | ✅ | ✅ | `renderVSSorted` | `ONE / INV_SRC_ALPHA` | `renderPSPremultiplied` |
| `Alpha` | ✅ | ✅ | `renderVSSorted` | `SRC_ALPHA / INV_SRC_ALPHA` | `renderPS`（直 alpha，无需变体） |

> `Alpha` 不需要新的像素着色器变体：直 alpha 正是 `renderPS` 本来就输出的东西。
> 目标缓冲的 alpha 通道三项混合保持 `ZERO / ONE` 不动 —— 与另外两种模式一致，
> 这个 pass 没有业务去扰动整帧累积的 alpha。

**绘制顺序**：`Additive` 先，`Alpha` / `Premultiplied` 的组后。
两种混合模式**无法互相排序** —— 它们是不同的混合状态，一次 draw 只能绑一个，
所以两者之间的先后是**决策**而不是计算结果。
选「additive 先」是因为它读作「辉光在后、烟在前」。

> alpha 组之间**按组首次出现的顺序**依次画，
> 一个 `Alpha` 组与一个 `Premultiplied` 组的先后也跟着组的顺序走
> （两种混合模式仍然无法互排）。

## 5. 缓冲

排序是**逐渲染组**进行的，所以缓冲只需要 **最大渲染组** 那么大（组 = 组内各发射器配额之和），
不是整个池：

| 缓冲 | 大小 | 用途 |
|---|---|---|
| `GPUParticles::SortSlots` | maxGroup × 4 B | 每个槽位的池槽位号 |
| `GPUParticles::SortKeys` | maxGroup × 4 B | 每个槽位的 bin |
| `GPUParticles::SortSortedSlots` | maxGroup × 4 B | 排好序的槽位列表（顶点着色器读这个） |
| `GPUParticles::SortBins` | 32768 × 4 B | 直方图 → 桶偏移（扫描 pass 原地改写） |
| `GPUParticles::SortRank` | 32768 × 4 B | 每桶已放置的个数 |

> **显存登记**：缓冲按**最大组**而不是最大发射器分配。
> 1M 粒子池、且所有发射器都进同一个组时，三张列表各 4 MB，合计 **约 12 MB**。
> 分成多个组反而更省（每组只装自己那几个发射器）。
>
> 这就是共享列表的**真实代价**：列表长度从「最大单发射器配额」变成「最大组合配额之和」。
> 1M 池、每发射器 4096 槽时，单发射器形状是三张列表各 16 KB，共享列表形状是各 4 MB。

**资源生命周期**：跟随 `CreateParticleBuffer()`，在设备初始化与容量变化时重建，
**绝不每帧创建**（`Reset()` 那条铁律，见
[性能归因 §19](../issues/performance.md)）。
`Draw()` 每次比对「最大组配额」与 `sortCapacity`，不一致就重建 ——
最大组配额可以在**池总大小不变**的情况下变化（两个发射器互换份额）。
**变小也会触发重建**（`sortCapacity != maxEntries` 是相等判断，不是大于判断），
所以组变小后缓冲仍然会被正确重建。

> **容量门禁**（2026-10-24）：重建失败时（catch）`sortCapacity` 被清零，
> 但成员里可能还是上一帧那批**更小**的缓冲。
> 所以 `sortReady` 不再只查指针，而是额外要求
> `sortCapacity >= 本帧最大组的 totalEntries`，并要求每个缓冲的 SRV / UAV 齐全
> （`GPUParticles::SortResourcesUsable()`）。
> 不满足就不进入组排序也不进入组级 draw，发射器退回 additive。
> 详见 [跨发射器全局排序 §3](../issues/global-alpha-sorting.md)。

每发射器渲染数据（`GPUParticles::EmitterRenderData`）放在一个结构化缓冲里，
**每帧上传一次**（`UploadEmitterRenderData()`），大小 = 发射器数 × 192 B。

## 6. 已知限制

1. **跨混合模式的相对顺序没有解**：`Additive` 与 `Alpha` 之间的先后是固定约定
   （additive 先），不是按深度算的。两种模式要真正互排只能上 WBOIT 之类的近似合成，
   那是改变合成语义的另一条路，不在本次范围内。
2. **精度**：距离的 1/128。同桶内顺序任意（见 §3.4）。
3. **排序只针对 alpha / premultiplied**：additive 不排序（也不需要）。
4. **排序失败即退回 additive**：shader 编译失败、缓冲缺失、或面板开关关掉时，
   alpha / premultiplied 发射器退回 additive 绘制（错但稳定），并打**一次**日志。
   面板开关：`Depth Sort`（`Settings::DepthSort`，默认开）。
5. **每组每帧 1 次 scan dispatch + 每发射器 3 次 dispatch**（build + histogram + scatter）：
   组多了是固定开销。直方图清零是每组一次 128 KB。
6. **精灵尺寸被归一**：不同尺寸的精灵会被重采样到统一尺寸，长宽比与数组不一致的会被拉伸。
7. **色彩空间必须一致**：与数组 sRGB 标志不一致的精灵被拒绝（退回程序化精灵）。
8. **同桶内的顺序任意**：桶的分辨率是距离的 1/128，同桶粒子的先后由原子计数器决定，
   **不可见**。跨发射器的交错也只在**桶之间**成立。
9. **共享列表的显存变大**：列表长度从「最大单发射器配额」变成「最大组合配额之和」
   （见 §5）。这是真实开销。

## 7. 门禁与实机验收

### 7.1 编译期

- `tools\cs-check-shaders.bat`：**14** 个 stage 全 0（`RENDER_VS_EXIT` /
  `RENDER_VS_CULLED_EXIT` / `RENDER_VS_SORTED_EXIT` / `RENDER_PS_EXIT` /
  `RENDER_PS_PREMULTIPLIED_EXIT` / `RENDER_PS_PROBE_EXIT` /
  `RENDER_PS_PREMULTIPLIED_PROBE_EXIT` / `SIMULATE_CS_EXIT` / `EMIT_CS_EXIT` /
  `CULL_CS_EXIT` / `SORT_BUILD_CS_EXIT` / `SORT_HISTOGRAM_CS_EXIT` /
  `SORT_SCAN_CS_EXIT` / `SORT_SCATTER_CS_EXIT`）。
  后两项是 **clip probe 的像素着色器变体** —— 探针写 UAV 会让出货路径失去 early-Z，
  所以探针必须是独立变体（见 [`issues/performance.md` §20.2](../issues/performance.md)）。
- `tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`，零诊断。
- `features\GPUParticles\Shaders\Features\GPUParticles.ini` 的 `[Info] Version`
  `1-7-0` → **`1-7-1`**（2026-10-24 恢复共享列表 + 容量门禁）。
  版本号由 CMake 从这个 ini 读出来当作**该 DLL 要求的最低版本**，
  所以只换 DLL 不换数据包时，旧的数据包会被**大声拒绝**，
  而不是安静地用旧 shader 跑新渲染路径。
- 本轮**没有改任何 `.hlsl`** ⇒ shader stage 列表不变，
  `tools\cs-check-shaders.bat` 的 14 项**本轮未跑**。

### 7.2 实机（交给用户执行）

> 验收分两段：**段一验证「跨发射器交错」**，
> **段二验证「单个发射器自己的排序没有坏」**。
> 两者不能互相替代 —— 段二通过不代表段一通过。

0. **先确认不崩**：进任意存档 → 加载结束 → 画面正常出来，没有闪退。
   （2026-10-23 版本的闪退就发生在这一步，根因见
   [`issues/texture-array.md` §2](../issues/texture-array.md)。）

**段一：跨发射器交错**

1. 两份 `BlendMode = Alpha` 的发射器（直 alpha 的烟 / 尘），发射源**放在同一位置**，
   粒子要**互相重叠**才看得出顺序。
2. **期望**：两个源的精灵**按深度交错** —— 近处的粒子压在远处粒子之上，
   不再是「一个源整块盖住另一个源」。
   离线探针已验证这一层（组内发射器切换次数：每发射器一组 = 1，共享列表 = 10），
   见 [跨发射器全局排序 §2.1](../issues/global-alpha-sorting.md)。
3. 若两个源仍然是整块盖整块 ⇒ 共享列表**没有**生效，代码改动没进去，先看 DLL 时间戳。

**段二：每个发射器自己的排序仍然正确**

4. **单个** alpha 发射器，发射源在相机附近、粒子沿视线方向铺开（前后都有），
   让同一个发射器的远近粒子互相重叠。
5. **期望**：近处的粒子合成在远处粒子**之上**（远处粒子被近处的半透明覆盖后变淡），
   而不是反过来。这是 back-to-front 排序的直接证据。
6. 把面板的 `Depth Sort` 关掉再对比 → **期望**：整个发射器变成**加法**（明显变亮、
   背景被穿透、彼此不再互相遮挡），并打出**一次**日志
   `[GPU Particles] The depth sort is unavailable (the panel's Depth Sort switch is off); the alpha and premultiplied emitters are drawn additively instead`。
   注意这不是「顺序错乱」，而是**整个退回 additive**（兜底路径，见 §6 第 4 条）。
7. `BlendMode = Premultiplied` 同样要过一遍段二。
8. `Additive` 的发射器要**没有回归**：亮度、观感与升级前一致。
9. 日志应出现
   `[GPU Particles] Loaded N emitter sprite(s) into a WxH texture array with M mip level(s)`，
   且**不应**出现 `The depth sort is unavailable`（那说明排序链路没起来），
   也**不应**出现 `could not be prepared for the texture array`
   （那说明精灵贴图没能进数组，所有发射器都在画程序化圆形）。
10. 帧率**无实机数据**。共享列表下 dispatch 变少（`4m → 3m+1`），
    但排序列表变长 ⇒ 显存与带宽上升；两者方向相反，
    净效果**待实测** —— 本轮**不声称**任何帧率结论。

## 8. 相关文档

- 混合模式语义与取舍：[tech-design.md §5.4](./tech-design.md)
- 相机位置的来源（排序键依赖它）：[camera-space-saga.md §40](../issues/camera-space-saga.md)
- 每帧不重建资源的铁律：[performance.md §19](../issues/performance.md)
- 精灵贴图的解析路径与生命周期：[emitter-shapes.md §1](./emitter-shapes.md)
- **跨发射器共享列表的停用 / 恢复**：[global-alpha-sorting.md](../issues/global-alpha-sorting.md)
