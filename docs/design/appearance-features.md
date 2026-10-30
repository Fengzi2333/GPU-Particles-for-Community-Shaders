# 方向 A：功能完善（贴图 / 软粒子 / 曲线）

> 📚 [文档中心](../README.md) > design/ > 本文
>
> 把 MVP 的「纯色片」升级为「有贴图、边缘融入场景、颜色/尺寸沿生命曲线变化」的粒子，
> 向「体积光 = 体积发射器 + 软粒子堆叠」推进。
> 原出处：`PLAN.md` §16（本次整理**原样搬移**，保留当时的推导与后续订正）。
> 相关设计：[技术方案](./tech-design.md) · [MVP 蓝图](./mvp-blueprint.md) · [CS 能力对照 §3.4](../reference/CS-feature-map.md)
> 相关排查：[软粒子/深度](../issues/soft-particles-depth.md) · [性能归因](../issues/performance.md) · [相机/坐标空间](../issues/camera-space-saga.md)

---

## 16. 方向 A：功能完善实施计划（贴图 / 软粒子 / 曲线，2026-09-29）

> 用户选定：**先把功能做完整**（贴图采样、软粒子、颜色/尺寸曲线），MVP 验收、性能、文档随后统一处理。
> 本章是**写代码的依据**；文中所有 CS API 均于 2026-09-29 逐条核实（行号对 `CommunityShaders\` 与 `extern\CommunityShaders`，两者同版本，见 [environment.md §18.1](../reference/environment.md#181-版本基线对齐)）。

### 16.1 目标与范围

| 项 | 内容 |
|---|---|
| 目标 | 把 MVP 的「纯色片」升级为「有贴图、边缘融入场景、颜色/尺寸沿生命曲线变化」的粒子，向「**体积光 = 体积发射器 + 软粒子堆叠**」（[§5.6](./tech-design.md) 路径①）推进 |
| 现状 | `RenderPS.hlsl` 只有程序化圆形软衰减；`RenderVS.hlsl` 只用 `sizeStart/sizeEnd`、`colorStart/colorEnd` 两点线性；PS 完全不采样深度 |
| **做** | ① 贴图采样 ② 软粒子（深度淡出） ③ 颜色/尺寸 4 点曲线 |
| **不做**（明确边界） | 多 emitter、`SpawnRate` 落地、Alpha/Premultiplied + GPU 排序、视锥剔除（[§5.8](./tech-design.md)）、Papyrus 接口、性能优化（另见 [性能归因](../issues/performance.md)） |

### 16.2 任务 1：贴图采样

**改动文件**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterData` 增 `uint textureIndex`；`EmitterDefinition` 增 `std::string texturePath`（CPU 侧）；新增 `winrt::com_ptr<ID3D11ShaderResourceView> particleTexture` 成员 |
| `src/Features/GPUParticles.cpp` | `LoadEmitterIni` 解析 `[Emitter] Texture`；`SetupResources` / `LoadEmitters` 后用 `Util::LoadTextureFromFile`（`Utils/D3D.h:90`）加载 `.dds` → SRV；失败则 `logger::warn` + 回退「无贴图」 |
| `features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl` | 有贴图时 `Texture2D<float4> particleTexture : register(t0);` + `SamplerState particleSampler : register(s0);` → `color *= particleTexture.Sample(particleSampler, input.uv);`；无贴图走原 `falloff` |
| `package/SKSE/Plugins/GPUParticles/Emitters/default.ini` | 增加 `Texture` 行（**先留空**）并注释说明相对 `Data\` 的 DDS 路径 |

**关键点**

1. **路径基准**：`Texture` 写**相对游戏 `Data\` 的路径**（例：`textures\effects\fire.dds`）。加载时需拼上 `Data\` 前缀
   （实现前先看 CS 内 `Util::LoadTextureFromFile` 的既有调用点，照抄其取 Data 路径的方式，不要自创）。
2. **无贴图必须照常工作**：用哨兵值 `0xFFFFFFFF` 表示「无贴图」，PS 用 `[branch] if (emitter.textureIndex != 0xFFFFFFFFu)` 分支。
   这样 `default.ini` 不改也能跑通，且给用户「渐进启用」的余地。
3. **PS 侧无需手动解绑**：`D3D11ScopedPostFxBackup` 保存 PS `t0..t15` 与 `b0..b1`，绑过的贴图 SRV / CB 会被
   `Restore()` 自动恢复（见 [CS 能力对照 §3.4](../reference/CS-feature-map.md)）。
4. **只吃 DDS**：`LoadTextureFromFile` 是 CS 既有的 DDS 加载路径；ini 里写 `.png` 会加载失败 → 走 fallback。
   这一条必须写进 `default.ini` 注释，否则内容作者会踩。

**验收**：ini 填 `Texture` 后粒子呈贴图外观；路径写错 → 日志有 warn、回退程序化衰减、不崩、不黑屏。

### 16.3 任务 2：软粒子（深度淡出）

> **本节已被 §35 取代（2026-10-08）**：软粒子 + 遮挡的实现细节以 **[§35 软粒子/深度](../issues/soft-particles-depth.md)** 与
> `docs/particle-emission-pool.md` **§16** 为准。下面保留当时的推导过程，但**两处结论已作废**
> （正文里已划掉并给出订正）：① 「零绑定白拿、一行深度绑定代码都不用加」；② 「`screenUV` 在 VS 用
> `FrameBuffer::ViewToUV` 算」。

**改动文件**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterData` 增 `float softness`（淡出距离，世界单位）+ `float softenNearFade`（近处整体淡出距离）；`EmitterDefinition` 同步两个 ini 字段 |
| `src/Features/GPUParticles.cpp` | 解析 `[Appearance] Softness` / `SoftenNearFade`。~~**不需要任何深度绑定代码**（见下）~~ **【§35.3 订正】遮挡部分必须自己绑 `kMAIN` 的 DSV + 建两个深度状态** |
| `features/.../RenderVS.hlsl` | 把视空间正深度 `-viewPosition.z` 与屏幕 UV 经 `TEXCOORD1` / `TEXCOORD2` 传给 PS |
| `features/.../RenderPS.hlsl` | `#include "Common/SharedData.hlsli"` → `SharedData::GetScreenDepth(screenUV)` → 算 `fade` |

**关键点（这是整章最重要的技术结论）**

1. ~~**零绑定白拿**：CS 每帧已在 `State::UpdateSharedData()` 末尾把深度绑到 **PS `t17`**
   （`State.cpp:1140-1141`），并提供了自带线性化的 `SharedData::GetScreenDepth(uv)`
   （`Common/SharedData.hlsli:387-406`）。~~
   **【§35.3 订正】**：**读深度**那一半仍然成立（`t17` 就是 CS 绑好的场景深度 SRV，软粒子继续 `Load` 它）；
   但「`GPUParticles.cpp` 里一行深度绑定代码都不用加」**不成立** —— 遮挡要做的是**硬件逐像素深度测试**，
   必须由 `GPUParticles::Draw()` 自己把 `depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].views[0]`
   绑成 OM 的 DSV，并挂一个 `DepthWriteMask = ZERO` 的深度状态。附带一个当时没看到的坑：
   **同一纹理不能同时是 DSV 与 SRV**（D3D11 资源级互斥，运行时会静默把冲突的 SRV 解绑），
   ⇒ Draw() 里加了「同资源检测 + 结束后重绑 `t17`」两行（§35.3）。
2. ~~**`screenUV` 从哪里来**：VS 里用 `FrameBuffer::ViewToUV(...)` 算好（或 PS 里用 `input.positionCS.xy / BufferDim.xy`）。
   **推荐在 VS 算**，避免 PS 里每像素做除法。~~
   **【§35.2 订正】**：`FrameBuffer::ViewToUV` 这条 NDC→UV 链在实机上是**错的**（[§31.9 #1](../issues/camera-space-saga.md)：`Softness` 改了
   基本没反应；`Softness = 1000` 时粒子团中央出现「玩家影子」）。改为 **PS 里用 `positionCS.xy` 直接
   `Load` 深度纹理**：视口是全屏（`0,0,W,H`，见 `Draw()` 里的 `D3D11_VIEWPORT`）⇒ 光栅化给 PS 的
   `positionCS.xy` **就是**深度纹素坐标，不经过 NDC→UV→动态分辨率那一串。旧路径作为**临时探测开关**保留
   （面板 `Soft Particle UV`），实机对照一次后删掉错的那条（§16.4）。
3. **动态分辨率自动处理**：`SharedData::ConvertUVToSampleCoord` 内部已调
   `FrameBuffer::GetDynamicResolutionAdjustedScreenPosition`，直接用 `GetScreenDepth(uv)` 即可。
4. **公式与量纲**：`fade = saturate((sceneDepth - particleDepth) / softness)`，两者都是**视空间线性深度**，
   **同一空间直接相减**。`softness` 典型 `8~32`（老滚单位）；越小边缘越硬。
5. **`softenNearFade`**：`particleDepth < softenNearFade` 时整体淡出，避免粒子贴到相机糊满屏幕。
   `0` = 关闭。它顺带缓解 overdraw（[§17.5](../issues/performance.md)）。
6. **不需要特判深度缺失**：深度读到 `0` 时 `GetScreenDepth` 返回极大值（远平面），`fade` 自然为 1。
7. **`t17` 是「谁绑的、活到什么时候」**（2026-09-29 落码时的静态复核，结论：**在本项目的绘制点上仍然有效**）：
   - CS 侧：`State::UpdateSharedData()` 末尾 `PSSetShaderResources(17, 1, &Util::GetCurrentSceneDepthSRV(true))`
     （`State.cpp:1140-1141`），而 `Deferred::StartDeferred()`（`Deferred.cpp:255`）在**本帧 deferred 之前**就调用过它；
   - **消费侧证据**：CS 自带着色器里确实有**PS 阶段**在读这个槽位 ——
     `package/Shaders/Effect.hlsl:580`（`max(0, SharedData::GetScreenDepth(depth))`）与
     `package/Shaders/Lighting.hlsl:955-958`（地形混合），两者都是**引擎自己的 PS pass**，时点晚于 deferred 合成；
   - **边界（反例）**：`Features/CloudShadows.cpp:183` 会把 **cubemap 深度**临时顶到 `t17` 再画云层
     ⇒ 该槽位由 CS 显式管理，但**存在被临时改写的可能**。若实机出现「软粒子完全不生效（`fade` 恒 1）」或
     「粒子整片消失（`fade` 恒 0）」，**先按 `t17` 读到脏数据排查**；
   - **回退方案（只补绑定，不改公式）**：在 `GPUParticles::Draw()` 的第一条 `profiler->BeginPass` 之前加
     `auto* srv = Util::GetCurrentSceneDepthSRV(true); context->PSSetShaderResources(17, 1, &srv);`。
     仍然是 `SharedData::GetScreenDepth`，不做手动线性化、不做 R32/R16 分支；
     `ScopedPostFxBackup` 只备份 PS `t0..t15`，`t17` 不在其中 ⇒ 这一行**无需手工还原**。

**验收**：粒子与墙壁 / 人物 / 地面交界处呈**柔和淡出**而非硬边；走进粒子团不会整屏发白。

### 16.4 任务 3：颜色 / 尺寸 4 点曲线

**改动文件**

| 文件 | 改动 |
|---|---|
| `src/Features/GPUParticles.h` | `EmitterData`：`colorStart/colorEnd` → `float4 colorKeys[4]`；`sizeStart/sizeEnd` → `float4 sizeKeys[4]`（**只读 `.x`**：float4 让每个键独占一条 16 B 常量缓冲行，shader 才能直接数组下标）；`EmitterDefinition` 同步 |
| `src/Features/GPUParticles.cpp` | ini 解析优先读 `Color0..3` / `Size0..3`；**不存在则回退** `ColorStart/ColorEnd` / `SizeStart/SizeEnd` |
| `features/.../GPUParticles.hlsli` | 新增共享曲线函数 `GPUParticles_SampleCurve4(float4 keys[4], float t)` |
| `features/.../RenderVS.hlsl` | 用曲线函数替换 `lerp(sizeStart, sizeEnd, t)` 与 `lerp(colorStart, colorEnd, t)` |

**4 点曲线的插值约定（C++ 与 HLSL 只在 hlsli 一处实现，C++ 侧只做解析）**

```
t ∈ [0,1] 均分 3 段，段宽各 1/3：
段 0：t ∈ [0,   1/3) → lerp(keys[0], keys[1], t * 3)
段 1：t ∈ [1/3, 2/3) → lerp(keys[1], keys[2], (t - 1/3) * 3)
段 2：t ∈ [2/3, 1  ] → lerp(keys[2], keys[3], (t - 2/3) * 3)
```

HLSL 实现（无分支）：

```hlsl
// 四点等距分段线性曲线；keys[i] 对应 t = i/3
float4 GPUParticles_SampleCurve4(float4 keys[4], float t)
{
    t = saturate(t) * 3.0;
    float seg = min(floor(t), 2.0);   // 0 / 1 / 2
    int   i   = (int)seg;
    return lerp(keys[i], keys[i + 1], t - seg);
}
```

**关键点**

1. **向后兼容必须保留**：老 ini 的 `ColorStart/ColorEnd`（本项目自己的 `default.ini` 就在用）必须继续工作。
   解析顺序：`Color0..3` 齐全 → 用它；否则由 `ColorStart/ColorEnd` 映射为
   `keys[0] = keys[1] = Start`、`keys[2] = keys[3] = End` —— 与原来的两点线性**完全等价**，不会改变现有观感。
2. **`Size0..3` 语义** = **世界单位尺寸**（不是倍率），与现有 `SizeStart/SizeEnd` 一致（仍乘 `settings.Scale`）。
3. **`Color0..3` 写法** = ini 的 `r, g, b, a`（0~255），解析为 `float4` 0~1，复用现有 `ParseColor`。
4. **`EmitterData` 从 112 B 增至 256 B**，仍远低于 D3D11 constant buffer 上限（64 KB）。

### 16.5 数据布局变化（C++ ↔ HLSL 必须同步）

> ⚠️ **本节是 2026-09-29 的历史推导**（任务 1+2+3 完成时的布局，`sizeof(EmitterData)` = **208 B**）。
> **当前实况 = 288 B** —— 之后又追加了「发射 / 池」6 个字段（→ 240 B）与「形状」48 B（→ 288 B）。
> **权威布局见 [发射形状与每发射器贴图 §2.5](./emitter-shapes.md#25-gpu-数据与绑定)**；本节只保留当时的推导过程。

`EmitterData` 在 HLSL 里是 constant buffer 成员（走 16 B 行打包）。任务 1+2+3 完成后的**目标布局**：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0 | `float3` + `float` | `position`, `radius` |
| 16 | `float3` + `float` | `direction`, `spread` |
| 32 | `float3` + `float` | `gravity`, `spawnRate` |
| 48 | `float` × 4 | `lifeMin`, `lifeMax`, `softness`, `softenNearFade` |
| 64 | `float4[4]` | `sizeKeys[4]` |
| 128 | `float4[4]` | `colorKeys[4]` |
| 192 | `float2` + `uint` + `uint` | `speedMinMax`, `maxParticles`, `textureIndex` |
| 208 | — | `sizeof(EmitterData)` = **208**（208 已是 16 的倍数 ⇒ **不需要**再补 48 B 填充；以 §16.5.1 的说明为准） |

> ⚠️ `STATIC_ASSERT_ALIGNAS_16` **只校验总大小**，字段顺序写错它不会报错。
> **2026-09-29 起已把关键偏移钉死**（`src/Features/GPUParticles.h` 里的
> `static_assert(offsetof(EmitterData, …) == …)`：`sizeKeys` 64 / `colorKeys` 128 /
> `speedMinMax` 192 / `textureIndex` 204 / `sizeof == 208`，并补了 `#include <cstddef>`）
> ⇒ 之后若插入 / 删除 / 重排字段却忘了同步 `GPUParticles.hlsli`，**会直接编译失败**，
> 不再依赖「人工逐字段比对」这条纪律。
> 改完仍建议把两侧结构体并排放进同一屏（或 diff 工具）对一遍，并回来更新本表。

### 16.5.1 任务 1 + 2 完成后的**中间**布局（128 B；任务 3 会再改成 §16.5 的目标布局）

| 偏移 | 类型 | 字段 | 备注 |
|---|---|---|---|
| 0 | `float3` + `float` | `position`, `radius` | |
| 16 | `float3` + `float` | `direction`, `spread` | |
| 32 | `float3` + `float` | `gravity`, `spawnRate` | |
| 48 | `float` × 4 | `lifeMin`, `lifeMax`, `softness`, `softenNearFade` | 与 §16.5 目标布局**一致，任务 3 不再动** |
| 64 | `float` × 2 | `sizeStart`, `sizeEnd` | 任务 3 → `float4 sizeKeys[4]` |
| 72 | `float2` | `padding` | **必须显式写**，见下方警告 |
| 80 | `float4` | `colorStart` | 任务 3 → `colorKeys[0]` / `colorKeys[1]` |
| 96 | `float4` | `colorEnd` | 任务 3 → `colorKeys[2]` / `colorKeys[3]` |
| 112 | `float2` + `uint` + `uint` | `speedMinMax`, `maxParticles`, `textureIndex` | 与目标布局一致（且目标布局里 208 后面那 48 B 填充**并不需要**，见下） |
| 128 | — | `sizeof(EmitterData)`，`% 16 == 0` ⇒ `STATIC_ASSERT_ALIGNAS_16` 通过 | |

> ⚠️ **offset 72 的 `padding` 是本版最容易写错的一处**：constant buffer 里 `float4` 只能从 16 B 行首开始，
> 而 HLSL 会把 `sizeEnd` 之后的 72..79 空掉。**C++ 侧不显式写 `padding` 的话 `colorStart` 会落在 72**，
> 之后每个字段**整整齐齐错 8 字节**，而编译器与 `STATIC_ASSERT_ALIGNAS_16`（只校验总大小，见 §16.5）
> **都不会报错**。改这两个结构体时务必并排逐字段核对。

> 📌 修正 §16.5 目标布局的两处小账：`sizeKeys`/`colorKeys` 到位后 `speedMinMax` 落在 **192**、
> `textureIndex` 结束于 **207** ⇒ `sizeof` 天然是 **208**（已是 16 的倍数）。
> 因此「208..255 填充、总 256 B」并非必需；**以「C++ 与 HLSL 两边一致」为准**，任务 3 落地时二选一并回写本表。

### 16.6 实施顺序与验证

1. **每个任务做完跑两条命令**（脚本与理由见 **§16.8**）：
   - `tools\cs-check-shaders.bat` → 看 `_shader-check.log` 末尾的 `RENDER_VS_EXIT` / `RENDER_PS_EXIT` / `SIMULATE_CS_EXIT` 是否全为 `0`；
   - `tools\cs-build-task.bat` → 看控制台末尾 `TASK_BUILD_EXIT=0`，且输出里**无 `error` / `warning`**。

   （原写的 `tools\cs-build-devfast.bat` 在本项目环境**不可用**：preset 目录 `build\Dev-Fast` 未配置，会直接失败。）
2. 三个任务都绿后：`tools\cs-build-aio.bat` + `tools\cs-build-gpuparticles-addon.bat` 出完整 AIO + 增量包。
3. 实机验收清单见 **[§10.8](./mvp-blueprint.md)**（已含方向 A 的三条新验收项）。

> **每个任务单独编过再进下一个**：三者都动 `EmitterData`，一次性写完出问题极难定位。

### 16.7 决策点（已定）

| # | 决策 | 结论 | 理由 |
|---|---|---|---|
| ① | 软粒子深度来源 | **`SharedData::GetScreenDepth(uv)`（PS `t17`，零绑定）** | 2026-09-29 复核发现 CS 已每帧绑好并自带线性化；比原设想「自己 `GetCurrentSceneDepthSRV(false)` + 自己绑 + 自己处理 R32/R16 分支」**更短、更不易错**（**注：遮挡部分后被 §35.3 订正，见 §16.3**） |
| ② | 曲线 ini 兼容 | **保留 `ColorStart/ColorEnd` 作回退，新增 `Color0..3`** | 已有 `default.ini` 与文档都用旧字段，破坏它没有收益 |
| ③ | `default.ini` 的 `Texture` | **先留空 + 注释说明相对 `Data\` 的 DDS 路径** | 仓库里没有贴图资产；留空走 fallback，装了贴图的用户可直接填 |

### 16.8 实施进度（滚动更新，2026-09-29）

| 任务 | 状态 | 验证方式 / 结果 |
|---|---|---|
| 1 贴图采样 | ✅ 完成 | `tools\cs-check-shaders.bat` VS/PS/CS 全过；`tools\cs-build-task.bat` → `TASK_BUILD_EXIT=0`，零诊断 |
| 2 软粒子 | ✅ 完成 | 同上（构建 22:16 / 着色器校验 22:28）；**实机验收待做**，清单见 [§10.8](./mvp-blueprint.md) |
| 3 颜色 / 尺寸 4 点曲线 | ✅ 完成 | 同上（着色器校验 22:30 / 构建通过）；**实机验收待做** |

**任务 3 的解析顺序（向后兼容到底落在哪一步）**

1. 先读老键：`SizeStart` / `SizeEnd`（缺省取 `keys[0]` / `keys[3]` 的默认值）；
2. 展开成四点：`keys[0] = keys[1] = Start`、`keys[2] = keys[3] = End`
   ⇒ 这四点落在一条直线上，**与原来的两点 `lerp` 逐像素等价**；
3. 再读 `Size0..3` / `Color0..3`，**只覆盖它出现过的槽位**
   ⇒ 允许「保留 `SizeStart/SizeEnd` 写整体走势，只用 `Size1`/`Size2` 微调中段」。

颜色键一律是 `r, g, b, a`（0~255），复用现有的 `ParseColor`；`Settings.Scale` 仍然只乘尺寸、不乘颜色。
曲线插值**只在 `GPUParticles.hlsli::GPUParticles_SampleCurve4` 一处实现**，C++ 侧只解析键值（§16.4）。

**本项目实际可用的两条命令（替代 §16.6 里写的 `cs-build-devfast.bat`）**

| 脚本 | 作用 | 为什么必需 |
|---|---|---|
| `tools\cs-check-shaders.bat` | 用 `fxc` 把 `RenderVS` / `RenderPS` / `SimulateCS` 分别按 `vs_5_0` / `ps_5_0` / `cs_5_0` 编一遍，日志 `_shader-check.log`（读末尾三个 `*_EXIT=`） | CS 的着色器走**运行时编译**（`Util::CompileShader` + `ShaderCache`），HLSL 语法错误**不会**让 C++ 构建失败，只会在游戏里报错 ⇒ 必须单独校验 |
| `tools\cs-build-task.bat` | 只增量编 `CommunityShaders` 目标、复用已配置的 `build\ALL`；输出直接打到控制台（读末尾 `TASK_BUILD_EXIT=`） | `tools\cs-build-devfast.bat` 依赖 preset `build\Dev-Fast`，本项目**未配置**该目录，直接用会失败 |

> ⚠️ **着色器不在 DLL 里**：`CommunityShaders` 目标的 POST_BUILD 只把 **DLL / PDB** 拷进 AIO 树；
> `build\ALL\aio\Shaders\GPUParticles\*.hlsl|*.hlsli` 要等 **`tools\cs-build-aio.bat`** 的打包步骤才刷新。
> **2026-09-29 实测**：三个任务都跑完 `cs-build-task.bat` 之后，AIO 树里的 `RenderPS.hlsl` **仍是 MVP 版原文**
> ⇒ **实机测试前必须先跑一次 `tools\cs-build-aio.bat`**（+ 增量包脚本），否则游戏里加载的是旧着色器，
> 现象会非常有误导性（例如「贴图/软粒子/曲线全都不生效」）。

> 判「真的重编了」的方法：比对 `build\ALL\CommunityShaders.dir\Release\GPUParticles.obj` 与
> `src\Features\GPUParticles.cpp`、`build\ALL\Release\CommunityShaders.dll` 的**时间戳递增**。

**任务 2 的三处几何 / 量纲约定（实机若不生效，先查这三条）**

1. **向后兼容**：INI 未写 `Softness` ⇒ `softness = 0` ⇒ `[branch]` 分支不进 ⇒ 与任务 2 之前**逐像素一致**。
2. **量纲必须同空间**：`fade = saturate((sceneDepth - viewDepth) / softness)`，两者都是**视空间世界单位**。
   VS 传 `-viewPosition.z`；PS 的 `SharedData::GetScreenDepth(uv)` 内部是
   `CameraData.w / (-depth * CameraData.z + CameraData.x)`（`CameraData = { far, near, far-near, far*near }`，见 `Utils/Game.cpp:147`）。
   同一套「采样深度线性化 − 像素自身线性深度，再除以世界单位常量」的写法就在 CS 自己的
   `package/Shaders/Lighting.hlsl:955-958`（`saturate((depthSampledLinear - depthPixelLinear) / 10.0)`）里。
3. **屏幕 UV**：VS 里 `FrameBuffer::ViewToUV(viewPosition)`（内部带 `float2(0.5,-0.5)` 的 Y 翻转，与深度纹理的 UV 方向一致）；
   `SharedData::ConvertUVToSampleCoord` 会自己处理动态分辨率，**不要再手动乘 `BufferDim`**。
   （**注：这条后被 §35.2 推翻，见 §16.3 第 2 点**）

### 16.9 验证记录（2026-09-29，命令 + 产物）

| 步骤 | 命令 | 结果 |
|---|---|---|
| 着色器校验（**最终一次**，已含任务 1/2/3 的全部 HLSL） | `tools\cs-check-shaders.bat` | `_shader-check.log`：`RUN=2026/09/29 22:30:05`，`RENDER_VS_EXIT=0` / `RENDER_PS_EXIT=0` / `SIMULATE_CS_EXIT=0` |
| C++ 增量构建（任务 3 + `offsetof` 静态断言） | `tools\cs-build-task.bat` | 控制台输出：`TASK_BUILD_EXIT=0`，**零诊断**；`build\ALL\Release\CommunityShaders.dll` 刷新为 22:33 |
| 完整 AIO + 打包 | `tools\cs-build-aio.bat` | `AIO_BUILD_EXIT=0`，日志含 `Generating prepare_aio.stamp` + `Copying changed shaders into AIO/Shaders` |
| 增量包 | `tools\cs-build-gpuparticles-addon.bat` | `GPUPARTICLES_ADDON_DONE`，7 文件 |

**产物核对（`dir /T:W` 实测）**

| 产物 | 大小 / 时间 | 说明 |
|---|---|---|
| `build\ALL\aio\SKSE\Plugins\CommunityShaders.dll` | 21,324,288 / 22:33 | 含三个任务的新代码（任务 1 时为 21,320,704 / 22:18） |
| `build\ALL\aio\Shaders\GPUParticles\RenderPS.hlsl` | 2,172 / 22:33 | **已含** `particleTexture` 采样 + `SharedData::GetScreenDepth` 软粒子 |
| `build\ALL\aio\SKSE\Plugins\GPUParticles\Emitters\default.ini` | 含 `Size0..3` / `Color0..3` / `Softness` / `SoftenNearFade` | 证明 `prepare_aio.stamp` 也刷新了 INI |
| `build\ALL\gpuparticles-addon\Shaders\GPUParticles\{GPUParticles.hlsli, RenderPS.hlsl, RenderVS.hlsl}` | 4,791 / 2,172 / 2,470，22:33 | 增量包已同步 |
| 同上 `SimulateCS.hlsl` | 2,640 / **09-28 20:52** | **正常**：本轮未改该文件，robocopy 保留源时间戳 |

> ⚠️ **实测坑（务必按此操作）**：把两个脚本写成一条 `tools\cs-build-aio.bat && tools\cs-build-gpuparticles-addon.bat`
> 时，**第二条没有真的执行**（实测增量包里的 `RenderPS.hlsl` 仍是 09-28 的 **560 B** 旧文件）。
> 单独重跑增量包脚本后刷新为 **2,172 B / 22:33**。
> ⇒ **两个脚本分开跑**，并用 `dir /T:W` 核对时间戳；**不要只看脚本打印的 `DONE` 字样**
> （增量包脚本的日志是覆盖写的，但内容与上一次完全相同，看不出是否真的跑过）。

**实机验证步骤（交给用户执行，逐条回报即可；对应 [§10.8](./mvp-blueprint.md) 的三条方向 A 条目）**

| # | 步骤 | 期望结果 |
|---|---|---|
| 0 | 部署：把 `build\ALL\gpuparticles-addon\`（7 文件）覆盖进基础 CS 所在的 MO2 mod；或整树用 `build\ALL\aio\` | CS 日志出现 `GPUParticles.ini 1-0-0 successfully loaded` |
| 1 | 进游戏（跟玩家的 emitter） | 日志 `[GPU Particles] Loaded 1 emitter(s)`；粒子柱可见 |
| 2 | **曲线**：看尺寸 / 颜色是否**分段**变化（现 `default.ini`：`Size0..3 = 24/22/12/2`、`Color0..3 = 亮黄 → 暗红 + alpha 0`） | 前 1/3 几乎不缩、后 1/3 快速缩小；颜色由亮黄转暗红并溶解 |
| 3 | **曲线向后兼容**：注释掉 `Size0..3` / `Color0..3`，改回 `SizeStart = 24.0` / `SizeEnd = 2.0` / `ColorStart` / `ColorEnd`，点菜单 **Reload Emitters** | 观感回到「两点直线」＝任务 3 之前的样子 ⇒ 老 ini 未被破坏 |
| 4 | **软粒子**：贴着墙 / 柱子 / 地面看粒子柱与之相交处 | 交界处**柔和淡出**，不再被硬边缘切断；远离遮挡物时外观不变 |
| 5 | **近处淡出**：`SoftenNearFade` 改 `64`，**走进**粒子团 | 贴近相机的粒子整体淡出，画面不再糊成一片白（顺带缓解 overdraw） |
| 6 | **贴图**：放一个 `.dds` 到 `Data\textures\effects\...`，ini 写 `Texture = textures\effects\....dds`，**Reload Emitters** | 粒子呈贴图外观（**只吃 DDS**）；路径写错 → 日志 warn + 回退程序化圆形，不崩、不黑屏 |
| 7 | **回归**：`Softness` 改 `0` + `Texture` 留空 | 与「方向 A 之前」的 MVP 完全一致（纯程序化圆形 + 两点曲线） |
| 8 | fps 归因实验 **A / B / C** | 见 [§17.4](../issues/performance.md)；回报后按 §17.5 决定优化顺序 |

> 若第 4 条**完全不生效**（边界照旧是硬的）或**粒子整片消失**：按 **§16.3 第 7 条**排查 PS `t17`
> 是否被别的 pass 改写 —— 回退方案（在 `GPUParticles::Draw()` 里补一行 `PSSetShaderResources(17, ...)`）
> 已经写在那里，**不需要改 PS 公式**。

### 16.10 颜色来源：发射器颜色 / 精灵颜色（1-7-9）

材质的颜色**只来自一个地方**。这不是"两套流程"，是**一个来源的选择**：

| 开关 `Settings::UseTextureColor` | 材质的颜色 | 实现 |
|---|---|---|
| **关**（默认） | **发射器的颜色键** | `sample.rgb = sample.a` —— 精灵是预乘到达的，在这个表示里**白色 == 覆盖率**，所以这一行同时做到「丢掉 DDS 的 RGB、保留形状与覆盖率」 |
| **开** | **DDS 的 RGB** | `tint.rgb = 1` —— 丢掉发射器的 RGB，**保留它的 alpha** |

发射器的颜色键 = 发射器的 `[Appearance] Color0..3` 曲线，乘上粒子自身的颜色
（顶点着色器算好，见 `RenderVS.hlsl`）。

**三条不变量**

1. **alpha 永远不动**：DDS 的 alpha 是**覆盖率**，发射器的 alpha 是**寿命与淡出**。
   来源的选择只动 RGB，两种模式下 alpha 的走向完全一样。
2. **只有一次 compose**：来源选完之后，compose / coverage / 淡出 / 雾 / 混合是**同一条链**，
   两种模式的差别**只在链子最前面那一步**。
3. **决定只有一处**：`ParticleFade.hlsli` 的 `GPUParticles_SelectColourSource`。
   `RenderPS.hlsl` 在 compose **之前**调用它一次 —— 在 legacy 诊断视图**之后**
   （那个视图要看到**原始 DDS 采样**，不是被换成白色的那份），在 compose 之前
   （后面只有一条链）。

**三处例外**（都是**换来源**，不是"再乘一次"）

| 情形 | 规则 | 理由 |
|---|---|---|
| 发射器**没有贴图** | 永远用**发射器颜色** | 程序化回退是白色径向衰减，没有自己的颜色可留 |
| legacy 诊断「Ignore DDS RGB (use emitter colour only)」 | **覆盖**全局开关，强制发射器颜色 | 诊断明确要求发射器颜色，就不该用精灵颜色回答它 |
| 分阶段诊断的 **fixed input**（固定颜色） | 在发射器颜色模式下**保留** | 否则固定颜色被白色吞掉，诊断就没有可分辨的东西；tint 仍按所选来源处理，颜色键那一段仍被测量 |

**旗标与设置**

- 旗标：`PerFrameData::padding0` 的**第 24 位**（`kPerFrameFlagUseTextureColor`），
  与其它开关共用同一个备用字，**GPU 结构布局不变**（不新增字段、不加长 buffer）。
- 设置：`Settings::UseTextureColor`（布尔，默认 `false`），写入社区着色器设置文件；
  面板在设置区的 `Colour` 段。**全局**，没有逐发射器开关，也没有第二个配置项。

**读这一节时的两个提醒**

- legacy 诊断的「alpha 在颜色里被应用了几次」这一轴**只在精灵颜色模式下有意义**
  （发射器颜色模式下 DDS 的 RGB 根本不在材质里）。
- 实机对照步骤、期望现象与局限见
  [`issues/blending-modes.md` §3.10](../issues/blending-modes.md)。
