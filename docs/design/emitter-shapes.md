# 发射形状与每发射器贴图

> 📚 [文档中心](../README.md) > design/ > 本文
>
> 2026-10-18 落地。两件事共用一条原则：**N 个 emitter 是默认场景，任何一个都不特殊**。
> 贴图按 emitter 各取所需，形状是数据驱动的 `[Shape]` 块，新增形状不需要改解析器、发射器或绘制循环。
> 相关：[发射池](./emission-pool.md) · [技术方案 §5.2 / §5.4](./tech-design.md) · [外观功能](./appearance-features.md)

---

## 1. 每发射器贴图（D3）

> **2026-10-23 更新**：贴图从「每个发射器一张 2D 纹理」改成「**所有发射器共用一张 `Texture2DArray`**」。
> 原因：跨发射器的 alpha 排序要求几个发射器**合并成一次 draw**，
> 而一次 draw 只能绑一张贴图（详见 [depth-sorting.md §4.3](./depth-sorting.md)）。
> 归一化规则（格式 / 尺寸 / mip / 色彩空间）也在那一节里。
>
> **2026-10-24**：跨发射器的共享排序列表已临时停用（每组只装一个发射器），
> 但**贴图数组的形态不变** —— 组级 draw 仍然只绑一张贴图，
> 所以每发射器一个切片的规则照旧，见
> [issues/global-alpha-sorting.md](../issues/global-alpha-sorting.md)。

### 1.1 模型

不再有「只加载第一个 emitter 的贴图」，也不再有「每个 emitter 一张 2D 纹理」：

```cpp
struct EmitterTexture { std::string path; };          // 只记路径，贴图本体在数组里
std::vector<EmitterTexture> emitterTextures;           // 索引 = textureIndex（切片号）
std::unordered_map<std::string, uint32_t> textureIndexByPath; // 路径去重
eastl::unique_ptr<Texture2D> emitterTextureArray;      // 真正的贴图：一维数组
```

- 每个 `EmitterDefinition` 持有自己的 `textureIndex`（**数组切片号**）；
- 路径归一化（小写 + `\`）后查表：多个 emitter 写同一个 DDS 只加载一次、只占一个切片；
- `Draw()` 在整帧里**只绑一次**数组（PS 的 `t0`）；
  PS 按 `renderData.slotParams.x`（= 切片号）决定采样哪一张，
  `0xFFFFFFFF` 表示程序化圆形；
- `textureIndex` 一直是真实索引而不是「0 = 第一个 emitter」，
  现在它**就是** `Texture2DArray` 的切片号，语义没有变。

### 1.2 生命周期

| 时机 | 行为 |
|---|---|
| `DataLoaded()` / 面板 “Reload Emitters” | `LoadEmitters(true)`：清空贴图与点云缓存，重新读盘 |
| `Draw()` 发现 `ParticleCapacity` 变化 | `LoadEmitters(false)`：重建 definitions，复用缓存（改容量不该重读所有 DDS） |
| 设备重置（`SetupResources()`） | 清缓存 → 重新解析数组 / 点云缓冲（不重读 INI，避免重置发射状态） |
| 贴图缺失 / 损坏 | 该 emitter `textureIndex = kNoTexture`，warn 一次，程序化回退，其它 emitter 不受影响 |
| 色彩空间与数组不一致 | 该贴图被拒绝（warn），退回程序化精灵 |
| **一张贴图都没读到** | 数组仍然存在，里头是 1×1 全透明像素（`CreatePlaceholderTextureArray()`）；所有发射器走程序化精灵 |

### 1.3 资源路径解析

贴图（`[Emitter] Texture`）与点云（`[Shape] Cloud`）走同一套解析
（`GPUParticles::ResolveAssetCandidates`），**语义是「相对游戏 Data 根目录」**：

| INI 里写的 | 解析成 |
|---|---|
| `textures\effects\gpuparticles\fire.dds` | `<游戏根>\Data\textures\effects\gpuparticles\fire.dds` |
| `Data\textures\effects\gpuparticles\fire.dds` | 同上——多余的 `Data\` 前缀被**剥掉**，不会变成 `Data\Data\...` |
| `C:\abs\path\fire.dds` | 原样使用（绝对路径） |
| 上述都找不到 | 再试 **INI 自己所在目录**（`<…>\GPUParticles\Emitters\`），适合「贴图跟 ini 放一起」 |

实现要点：

- 根目录取自 `Util::PathHelpers::GetDataPath()`（`<游戏 exe 目录>\Data`），**不依赖进程当前工作目录**。
  旧的写法是 `std::filesystem::path(L"Data") / relative`，它相对 CWD 解析——进程从别的工作目录
  启动时就指向了错误的树，「文件明明在那儿却说读不到」正是这么来的。
- 仍然保留 `Data\...`（相对游戏根）这个候选，因为它是 Community Shaders 自己的资源寻址约定
  （`Util::CompileShader(L"Data\\Shaders\\...")`），在 Data 目录被虚拟化时它是还能工作的那种形式。
- **按顺序逐个尝试**（不是先 `exists()` 再加载）：能否打开文件正是要问的问题，
  所以每个候选都直接尝试打开 / 加载，第一个成功的即采用。
- 路径里出现 `..` 一律拒绝（INI 是用户可编辑的，不能让它跳出 Data 目录）。
- **成功时打印实际采用的路径，失败时打印尝试过的全部路径**：
  `[GPU Particles] Emitter texture 'y' loaded from '<path>' as slice N of the WxH texture array` /
  `Could not load texture 'y' for emitter 'x'; tried: <a> | <b>`。
  这两行是「文件到底读到没有」的一锤定音证据。

emitter INI 目录本身同样按这两条候选解析（`<游戏根>\Data\SKSE\Plugins\GPUParticles\Emitters`
与 `Data\SKSE\Plugins\GPUParticles\Emitters`），但**选目录的判据是「真能列出 .ini」，
不是「是个目录」**：

> 虚拟文件系统下，游戏安装目录里的 `Data\SKSE\Plugins\...` 物理存在却是空的，
> mod 的文件只存在于虚拟层。若按「是目录」选，会选中那个空目录，于是一个 emitter 都读不到。
> 所以逐个候选扫描，**取第一个真的列出了 .ini 的**；一个都没有才报「找不到」，
> 并把两条候选都打进日志。

扫描条目时**只用 `is_directory()` + 扩展名**，不用 `is_regular_file()`：后者走的是虚拟
文件系统没有挂钩的 API，会把 mod 的虚拟 .ini 判成「不是普通文件」而悄悄过滤掉
（Community Shaders 自己的 `CSEditor/LightEditor.cpp` 有同样的注释）。

### 1.4 两个踩过的坑

| 坑 | 症状 | 正解 |
|---|---|---|
| `std::filesystem::path::relative_path()` 用错 | 候选变成 `Data\Data\SKSE\...`，emitter 一个都读不到 | `relative_path()` **只剥根名与根目录**，对相对路径等于原样返回；剥第一个组件要自己按迭代器重建路径 |
| `path::erase(begin())` | 编译不过——`path` 没有这个操作 | `remove_filename()` 切的是**最后**一段；`resize()` 也是从尾部截；只能按迭代器重建 |

> 这两条已用独立小程序在真实路径 `C:\Mod Organizer 2\Stock Game\Data` 上验证过
> （`StripDataPrefix` / 候选列表 / emitter 目录列表，全部通过）。

## 2. 形状：数据驱动接口

### 2.1 一个表 + 一组通用键

`[Shape]` 的解析只做一件事：把 `Type` 名字查进 `kShapeKinds`，然后读**同一组通用键**。
形状只贡献默认 `Mode` 与自己的校验，不在解析器里留 `if (Type == "Box")`。

```
Type = Sphere | Point | Box | Cone | Cylinder | PointCloud | Mesh
```

| 键 | 语义 |
|---|---|
| `Type` | 形状类型；未知值 warn + 回退 Sphere |
| `Position` | 形状锚点（世界坐标，或节点附着后的位置） |
| `Direction` | 局部 +Z；Box / Cone / Cylinder / PointCloud 都跟着它转 |
| `Radius` | Sphere 半径；Cone / Cylinder 的底面半径 |
| `HalfExtents` | Box 的三个半边长（局部轴） |
| `Height` | Cone / Cylinder 沿 +Z 的高度 |
| `Angle` | Cone 半角（度）；给了就由 `Radius = Height * tan(Angle)` 推导 |
| `Mode` | `Volume` / `Surface` / `Volume|Surface` / `Both`，可加 `Sequential` |
| `SurfaceBias` | 两者都开时，每颗粒子选表面的概率（0..1） |
| `Scale` | PointCloud 点坐标的局部缩放 |
| `Jitter` | PointCloud 的 Volume 采样在点周围的抖动半径 |
| `Cloud` | PointCloud 的 CSV 路径（相对 `Data\`；`File` 也可）；路径解析见 §1.3 |

### 2.2 几何约定

所有形状共用同一个局部系：`Position` 是锚点，`Direction` 是 +Z。

| 形状 | 锚点 | Volume | Surface |
|---|---|---|---|
| Sphere / Point | 球心 | 球内均匀 | 球面均匀 |
| Box | 盒中心 | 盒内均匀 | 六个面按面积加权 |
| Cone | 底面中心 | 锥体内部 | 侧面（按面积） |
| Cylinder | 底面中心 | 柱体内部 | 侧面 + 两端盖按面积 |
| PointCloud | 点集原点 | 点 + `Jitter` 球内抖动 | 精确落在点上 |

`Direction` 缺省为 +Z 时，局部基是单位基，所以 Box 的 `HalfExtents` 就是世界轴；
节点附着的 `RotateDirection` 会旋转 `Direction`，形状随之旋转，不需要额外分支。

### 2.3 Volume / Surface 是位掩码

`Mode` 不是二选一，而是两个独立的位：

- `Volume`：只采体积；
- `Surface`：只采表面；
- `Volume|Surface`（或 `Both`）：每颗粒子按 `SurfaceBias` 选一种，默认 0.5；
- 再可叠加 `Sequential`（仅 PointCloud）：第 j 颗粒子取 `j % pointCount`，让
  `Burst.Count == pointCount` 时恰好一遍铺满点云。

选择表面/体积用的随机数与采样器用的随机数用不同 seed 派生，避免相关性。

### 2.3.1 `SurfaceBias` 到底在做什么

`SurfaceBias` 是**选表面的概率**（0..1），只在两个位都开（`Volume|Surface` / `Both`）时参与：

| `SurfaceBias` | 结果 |
|---|---|
| 0 | 全部体积采样 |
| 0.5 | 一半表面、一半体积 |
| 1 | 全部表面采样 |

GPU 侧只有一句（`EmitCS.hlsl` 的 `GPUParticles_SampleShape`）：

```hlsl
const bool surface = (mode & both) == both ? (GPUParticles_Rand(selectionSeed) < emitter.surfaceBias)
                                          : ((mode & GPUPARTICLES_SHAPE_SURFACE) != 0u);
```

`Random::pcg` 是均匀的，所以**表面比例就等于 bias**。用与 shader 逐行等价的独立程序实测
（4096 颗粒子 / 帧）：

| bias | 实测表面比例 |
|---|---|
| 0.00 | 0.00 % |
| 0.10 | 9.52 % |
| 0.25 | 25.71 % |
| 0.50 | 50.44 % |
| 0.75 | 75.24 % |
| 1.00 | 100.00 % |

**两个「看起来没效果」的原因，都不是 bug：**

1. **`Surface` 单模式下参数根本不参与**（没有体积可选），所以改了没反应。
2. **表面样本贴在边界上，体积样本铺在内部**。实测（Box，归一化深度 0 = 贴在壳上，1 = 中心）：
   表面样本的平均深度恒为 **0.000**，体积样本为 **0.247**。所以一个「一半表面」的云
   看上去是**一圈亮轮廓 + 一层较暗的内部薄雾**，轮廓最抢眼——很容易读成「只有 surface」。
   要单独看体积，把 `SurfaceBias` 设成 0。

**点云还有第三个，而且是真的坑**：点云的体积样本 = 授权点 + 半径 `Jitter` 的抖动球。
**`Jitter = 0` 时体积样本与表面样本是同一个点**（实测两者平均距离 **0.0000**；
`Jitter = 4` 时是 3.00，正好是球内均匀采样的期望半径 3R/4）。
所以点云不给 `Jitter`，`SurfaceBias` 在数学上就不可能产生任何差别。
**加载时会 warn 提示**（`PointCloud with Jitter = 0 … SurfaceBias has no effect`）。

> 另：点云 CSV **读失败**时，形状整体退回 Sphere（不只是一个空点集），
> 否则 shader 的点云采样器会用「球体体积」回答表面分支，emitter 就会无视自己的 Mode。
> 见 `LoadPointClouds()`。

### 2.4 自定义形状：点云 CSV

```
# rose.csv — one "x,y,z" per line; '#' or ';' starts a comment
0.00,0.00,0.00
0.12,0.34,0.56
...
```

- 逗号或空格分隔；空行/注释跳过；格式错误的行 warn 后跳过；
- 加载进 `StructuredBuffer<float3>`（12 B/点），上限 **1,000,000 点**，超出 warn 并截断；
- 按归一化路径缓存，多个 emitter 共用同一文件只占一份显存；
- 每 emitter 在 Emit pass 绑自己的点云到 `t0`，没有点云索引/共享表；
- 缺文件或空文件：warn + 回退球体，不会把整团粒子塌到原点。

`ShapeType::Mesh` 已于 `1-34-0`（2026-11-29）实现并完成当前已测环境实机验收，支持离线 `.nif`/`.obj` 与场景实时推模式 `VS Stream-Out` 表面面积加权发射；详情与 INI 扩展见 [Mesh 发射形状设计](./mesh-emission.md)。

### 2.4.1 点云 vs 网格模型：差在哪，要不要做 Mesh

> 结论先行（2026-10-22）：**接近，但不等价**；**本轮不实现 Mesh**，性能优先，需要时再做。
> 下面是当时的完整分析，免得下次重新推一遍。

**问题**：一个常规的蒙皮式 3D 模型，在 Volume 模式下是不是和点云一样？

**答案：接近，但有三个实质差别。**

1. **边界会外溢。** 点云的体积样本 = 授权点 + **各向同性抖动球**
   （`local += GPUParticles_RandomPointInSphere(seed) * emitter.shapeJitter`），
   所以粒子会跑到模型表面**之外**最多 `Jitter` 的距离；真实模型的 Volume 采样是严格在内部的。
2. **密度 ≠ 体积密度。** 点云的密度 = 撒点密度 × 抖动球体积：
   - 点从模型**表面**均匀撒 → Volume + Jitter 得到的是**厚壳**，不是实心体
     （这通常正是「烟雾壳 / 火焰外壳」想要的效果，但它不叫「体积」）；
   - 点从模型**内部**均匀撒 → 才接近真实的体积分布，误差 = 采样噪声 + 边界外溢。
3. **点云是死的，模型是活的。** 点云是一组**固定世界坐标**，不跟随骨骼。
   粒子贴在会动的盔甲 / 布料 / 头发上，**只有真正的 Mesh 形状能做到**。

**取舍**

| | 点云 | Mesh 形状（若实现） |
|---|---|---|
| 产出 | 离线导一次 CSV | 网格加载 + 采样实现 |
| 运行时成本 | 几乎为零 | 网格进 VRAM；Volume 每颗粒子一次求交 |
| Surface 采样 | —— | 三角形面积加权抽面（与现有 Box / Cone 同构，不难） |
| Volume 采样 | —— | **最难**：封闭网格内部均匀取点要射线奇偶判定（拒绝采样），凹形 / 非封闭网格额外处理 |
| 跟随蒙皮动画 | **不可能** | 需每帧传骨骼矩阵，比现有 `EmitterData`（一次性常量块）高一个量级 |
| 凹形 / 细杆 / 缝隙 | 取决于点怎么撒 | 天然贴合 |

**决策（2026-10-22）**

- 静态形状（火柱、烟团、图案）用点云完全够，比 Mesh 便宜一个量级；
  只有「贴合会动的蒙皮模型」才非 Mesh 不可。
- **2026-10-22 历史决策（当时暂缓）**：静态形状用点云，暂不实现 Mesh，也**不给 CSV 加法线列**，保留 `ShapeType::Mesh = 5`；它不是 [`RenderMode=Mesh`](./mesh-particles.md)。
- **后续实施与验收已落档（2026-11-29，`1-34-0`）**：见 [Mesh 发射形状设计（方案一：推模式 `VS Stream-Out` + GPU 离屏刚体缓存）](./mesh-emission.md) 与 [实机验收记录](../issues/mesh-emission.md)；Phase 2 延后项（`BSEffectShader` 捕获、遮罩权重、子网格名过滤、封闭体内部 `Volume` 采样）见该文档 §12。
- **未来实现不得另写模型导入器。** 复用现有 [MeshLoader](../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h) 的资源解析、游戏线程 `Pump`、NIF `BSModelDB::Demand`／OBJ 解析与归一化校验。发射侧消费同一代的只读 [`Asset::Data`](../../CommunityShaders/src/Features/GPUParticlesMeshAsset.h) 顶点与索引；如需仅加载几何，在共用加载器增加窄入口，不另开 NIF／OBJ 解析、路径规则或缓存。禁止跨帧持有借来的引擎节点或 VB／IB。
- **只补采样职责。** 在载入／换代时用同一网格建立面积加权的表面采样数据，出生时用发射器的世界变换；不依赖渲染材质、透明排序、摄像机或碰撞数据。封闭体积采样与蒙皮仍是独立范围，不能用表面点假装支持。验收需证明同一资产不重复导入、不同面积三角形的频率正确、换代不继续消费旧几何，且普通 Mesh 渲染和未启用的旧 INI 不变。
- 如果将来只想要「厚度可控、不外溢的实心壳」而**不需要**跟随骨骼，
  便宜的中间方案是给 CSV 加法线列（6 列），把各向同性球抖动换成
  「沿法线向内偏移 0..thickness」：改 CSV 解析器 + 点云缓冲 stride
  （`float3` → `float3 + float3`，24 B）+ 采样器一处，`EmitterData` 不用动
  （点云是独立 SRV）。**这条等真有需求再做。**

### 2.5 GPU 数据与绑定

`EmitterData` 尾部追加 48 B（240 → **288 B**，只追加不重排）：

| offset | 字段 |
|---|---|
| 240 | `float3 halfExtents` + `float shapeHeight` |
| 256 | `float3 shapeScale` + `float shapeJitter` |
| 272 | `uint shapeType` + `uint shapeMode` + `float surfaceBias` + `uint pointCount` |

C++ 与 `GPUParticles.hlsli` 逐字段一致，offset/大小由 `static_assert` 钉死。
`EmitCS.hlsl` 的 `GPUParticles_SampleShape()` 是唯一入口：

- `GPUParticles_SampleShapeVolume()` / `GPUParticles_SampleShapeSurface()` 各一个 `switch`；
- 每个形状一个 `GPUParticles_Sample*` 函数，统一签名；
- 新增程序化形状 = 表里一行 + 一个 sampler + 一个 `case`，发射/生命周期/速度逻辑不动。

## 3. 验收

- 4 个以上 emitter 同帧：不同贴图（含共享、缺失、无贴图）+ 不同形状 + 不同 BlendMode；
- 改 `ParticleCapacity` 不重读贴图/点云；"Reload Emitters" 才重读；
- 点云烟花：`Burst.Count = pointCount` + `Mode = Surface` 时轮廓完整；`Volume` + `Jitter` 时成团；
- `Volume|Surface` 下 `SurfaceBias` 0 / 1 / 0.5 可分别得到纯体积、纯表面、混合；
- 未知 `Type`、非法 `HalfExtents/Height/Angle`、空 `Cloud` → warn + 回退，不影响其它 emitter；
- 老 INI 不写 `Type`/`Height`/`Mode` → 仍是 Sphere、Volume，观感不变；
- `tools\cs-check-shaders.bat`、`tools\cs-build-task.bat` 全绿。

## 4. 已知限制

- `PointCloud` 每帧随机采样（`Sequential` 时按帧内 spawnIndex 顺序），没有跨帧持久游标；
- `Mesh` 形状当前支持 `Surface`（及沿法线 `Jitter` 偏移），封闭体内部 `Volume` 采样与 `BSEffectShader` 捕获列为 Phase 2 拓展项，详见 [mesh-emission.md](./mesh-emission.md)；
- 单点云上限 1M 点，超出截断；
- `Cone` 的 `Surface` 只覆盖侧面，不含底面；
- 形状只影响**出生位置**，不参与速度/碰撞；
- `PointCloud` 的 `Volume` 样本 = 授权点 + 各向同性抖动球：**会外溢到点集之外**，
  且密度取决于撒点方式而非模型体积密度（§2.4.1）；
- `PointCloud` 且 `Jitter = 0` 时，体积样本与表面样本**是同一个点**，
  `SurfaceBias` 因此没有任何效果（加载时 warn）；
- 点云是**静态**点集，不跟随骨骼变形或动画（§2.4.1）；
- `SurfaceBias` 只在 `Volume|Surface` / `Both` 时参与，单模式时是死值（§2.3.1）。
