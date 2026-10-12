# CommunityShaders 特性对照表（CS Feature Map）

> 📚 [文档中心](../README.md) > reference/ > 本文
>
> 配套文档：[`PLAN.md`](../PLAN.md)（总纲） · [`design/tech-design.md`](../design/tech-design.md)（技术方案）。
> 本文系统梳理 CommunityShaders（CS）已有的能力，逐条对照本项目 **GPU 粒子系统**的
> 设计需求，标注「🟢 直接复用 / 🟡 参考改写 / 🔴 自研」，用于**避免重复造轮子**，
> 并作为后续开发时的**速查参考**。
>
> - CS 源码根：`D:\Documents\SSEMod\extern\CommunityShaders\`
> - 下文路径一律相对 CS 源码根（如 `src/Buffer.h` 即 `<根>\src\Buffer.h`）
> - 基线：以当前 `extern\CommunityShaders` 工作副本为准

## 0. 复用分级图例

| 标记 | 含义 |
| :--: | --- |
| 🟢 | **直接复用**：CS 已有现成封装 / 实现，按原方式调用即可，不需要改 |
| 🟡 | **参考改写**：CS 有相近实现或可借鉴范式，需读其源码改写 / 扩展后使用 |
| 🔴 | **自研**：CS 无对应能力，需从零实现 |

## 1. 速览：轮子清单

### 🟢 白拿（CS 已备好，直接用）

- **Feature 框架**：生命周期、设置 JSON 序列化、ImGui 设置面板、缓存 / 版本管理。
- **GPU 资源封装**（`src/Buffer.h`）：`StructuredBuffer<T>` / `ConstantBuffer<T>` / `Buffer` /
  `Texture1D/2D/3D`（均带 SRV / UAV / RTV / DSV）。
- **Shader 编译**：`Util::CompileShader`（`Utils/D3D.h`）。
- **屏幕分派**：`Util::GetScreenDispatchCount`（`Utils/Game.h`）。
- **场景深度访问**：`Util::GetCurrentSceneDepthSRV`（`Utils/D3D.h`）——软粒子用。
- **深度采样（像素着色器，零绑定）**：CS 每帧把深度绑到 PS `t17`；`Common/SharedData.hlsli` 直接提供
  `SharedData::GetDepth(uv)` / `GetScreenDepth(uv)`（自带视空间线性化）——**软粒子首选路径，详见 §3.4**。
- **贴图加载**：`Util::LoadTextureFromFile`（`Utils/D3D.h:90`，DDS → 纹理 + SRV）——粒子贴图用。
- **粒子光照**：`package/Shaders/Particle.hlsl` 已集成方向光 + 阴影、环境光、IBL、
  LightLimitFix 集群光、ISL 衰减——直接作为粒子 shader 基底。
- **雾**：`ExponentialHeightFog` 提供指数高度雾 + 体积雾的参数与纹理。
- **性能分析**：Tracy 集成（`TRACY_ENABLE` + `TracyD3D11`）。

### 🟡 参考改写（读 CS 源码，改写 / 扩展）

- **渲染 pass 注入**：参考 `Effects11::DrawVolumetricRays`（`Deferred.cpp:406` 处调用）
  + `Deferred` 渲染循环 + `Deferred::Hooks` + `D3D11StateBackup`。
- **真体积渲染**（§5.6 的"光柱 / 体积光"模块）：参考 `VolumetricLighting` 的 raymarch 框架。
- **内容配置加载**：复用 Feature 的 `ini` + `LoadSettings / SaveSettings` 范式。
- **GPU 遮挡查询**（可选）：参考 `HiZPyramid`（位于 `src/Features/GrassOptimizations/`）。

### 🔴 自研（CS 没有）

- **粒子模拟 Compute Shader**：积分运动、生命周期、发射。
- **Dead List**：append / consume 计数缓冲（且需扩展 `Buffer.h`，见 §4）。
- **视锥剔除 CS**：Gribb–Hartmann 平面提取 + GPU 剔除。
- **半透明排序**：GPU Radix Sort / Weighted Blended OIT。
- **DrawIndirect 参数组装**：间接绘制参数缓冲。

## 2. 主对照表（按粒子系统组件组织）

| 我们的组件 / 需求 | CS 现成能力（源码位置） | 复用 |
| --- | --- | :--: |
| **Feature 框架**（生命周期 / 设置 / UI / 版本 / 缓存） | `Feature` 基类（`src/Feature.h`）+ 官方 5 步注册模板（`docs/new-feature-template/`） | 🟢 |
| **粒子状态缓冲 / emitter 表 / 视锥平面 / 间接参数** | `Buffer.h`：`StructuredBuffer<T>` / `ConstantBuffer<T>` / `Buffer` / `Texture2D` / `Texture3D` | 🟢 |
| **Shader 编译** | `Util::CompileShader(FilePath, Defines, "cs_5_0", "main")`（`Utils/D3D.h`） | 🟢 |
| **屏幕空间分派** | `Util::GetScreenDispatchCount(bool dynamic)`（`Utils/Game.h`） | 🟢 |
| **软粒子深度** | `SharedData::GetScreenDepth(uv)`（PS `t17`，CS 每帧已绑好，**零绑定首选**）/ `Util::GetCurrentSceneDepthSRV(bool)` / `renderer->GetDepthStencilData()`（详见 §3.4） | 🟢 |
| **粒子光照**（方向光 + 阴影 / 环境光 / IBL / 集群光 / ISL 衰减） | `package/Shaders/Particle.hlsl` 已全部集成（详见 §3.5） | 🟢 |
| **粒子受雾** | `ExponentialHeightFog`：指数高度雾 + 体积雾参数与 3D 纹理（详见 §3.6） | 🟢 |
| **渲染 pass 注入** | `Deferred` 渲染循环 + `Deferred::Hooks`（`Main_RenderWorld` / `..._BlendedDecals` 等）+ `Effects11::DrawVolumetricRays` 先例 + `D3D11StateBackup`（详见 §3.8） | 🟡 |
| **真体积渲染模块**（体积光柱 / god rays） | `VolumetricLighting`（raymarch：generate / raymarch / blurH / blurV 四阶段）+ `Effects11::DrawVolumetricRays`（详见 §3.7） | 🟡 |
| **内容配置加载** | Feature 的 `ini` + `LoadSettings / SaveSettings`（JSON）范式 | 🟡 |
| **GPU 遮挡查询**（可选优化） | `HiZPyramid`（Hierarchical-Z 深度金字塔，`src/Features/GrassOptimizations/`） | 🟡 |
| **粒子模拟 CS**（积分 / 生命周期 / 发射） | ❌ 无 | 🔴 |
| **Dead List**（append / consume 回收） | ❌ 无；且 `Buffer.h` 的 `CreateUAV` 不设 append flag（见 §4） | 🔴 |
| **视锥剔除 CS** | ❌ 无（可借鉴 `HiZPyramid` 的 dispatch 模式） | 🔴 |
| **半透明排序** | ❌ 无 | 🔴 |
| **DrawIndirect 组装** | ❌ 无（`Buffer` 可承载，但间接参数组装逻辑自写） | 🔴 |
| **性能分析** | Tracy 集成（`TRACY_ENABLE` + `TracyD3D11`） | 🟢 |

## 3. CS 关键能力速查

### 3.1 Feature 框架与生命周期（`src/Feature.h`）

**生命周期（按调用顺序）**：

```
Load() → PostPostLoad()（装 hook）→ DataLoaded() → GameLoaded()
      → SetupResources()（建 GPU 资源）
      → 每帧：EarlyPrepass() / Prepass() / ReflectionsPrepass()
      → Reset()
```

**其他可覆写虚函数**：

| 函数 | 用途 |
| --- | --- |
| `DrawSettings()` / `DrawUnloadedUI()` | ImGui 设置面板 |
| `SaveSettings(json&)` / `LoadSettings(json&)` / `RestoreDefaultSettings()` | 设置持久化 |
| `GetShaderDefineName()` / `GetShaderDefineOptions()` / `HasShaderDefine(RE::BSShader::Type)` / `GenerateShaderPermutations()` | shader 宏 / 排列 |
| `RegisterWeatherVariables()` | 把参数注册为天气可插值变量 |
| `ClearShaderCache()` / `ValidateCache(CSimpleIniA&)` / `WriteDiskCacheInfo(CSimpleIniA&)` | 缓存管理 |
| `GetName()` / `GetShortName()` / `GetDisplayName()` / `GetCategory()` / `IsCore()` / `GetReleaseStage()` / `GetFeatureSummary()` | 元信息 |

**注册新 feature 的 5 步**（`docs/new-feature-template/NewFeatureReadme.md`）：

1. `src/Globals.h` 前向声明 + `globals::features` extern；
2. `src/Globals.cpp` 实例定义；
3. `src/Feature.cpp` 的 `GetFeatureList()` 加指针；
4. `features/<FeatureName>/` 目录（shader + ini + 可选 CORE 标记）；
5. 自定义渲染 pass 参考 `Effects11::DrawVolumetricRays`。

### 3.2 GPU 资源封装（`src/Buffer.h`）

| 类型 | 建议用途 | 关键接口 |
| --- | --- | --- |
| `StructuredBuffer<T>` | 粒子状态 / per-emitter 表 / deadList | `SRV(i)` / `UAV(i)` / `CreateSRV()` / `CreateUAV()` / `Update(data)` |
| `ConstantBuffer<T>` | 视锥平面 / 每帧参数 | 构造时按 `sizeof(T)` 建 |
| `Buffer` | 间接参数 / 通用缓冲 | `CreateSRV(desc)` / `CreateUAV(desc)` |
| `Texture1D` / `Texture2D` / `Texture3D` | 排序辅助 / 体积光辅助 | `CreateSRV` / `CreateUAV` / `CreateRTV`（2D/3D 另有 `CreateDSV`） |

**辅助工厂 / 宏**：

- `StructuredBufferDesc<T>(uint64_t count, bool uav = true, bool dynamic = false)` —— 生成 SLOTD 描述。
- `STATIC_ASSERT_ALIGNAS_16(structName)` —— 断言结构体为 16 字节整数倍，**做常量缓冲结构必用**。

> ⚠️ `CreateUAV()` 里 `uav_desc.Buffer.Flags = 0;` → **不支持 append / consume 计数**（影响 Dead List，见 §4）。

### 3.3 Shader 编译与分派（`src/Utils/D3D.h` / `Game.h`）

```cpp
ID3D11DeviceChild* Util::CompileShader(
    const wchar_t* FilePath,
    const std::vector<std::pair<const char*, const char*>>& Defines,
    const char* ProgramType,          // 例如 "cs_5_0"
    const char* Program = "main");

DispatchCount Util::GetScreenDispatchCount(bool a_dynamic = true);
```

- 典型用法（`Deferred.cpp:334`）：`auto [numGroupsX, numGroupsY] = Util::GetScreenDispatchCount(true);`

### 3.4 场景深度访问（软粒子）

- `ID3D11ShaderResourceView* Util::GetCurrentSceneDepthSRV(bool prefer16bit = false)`（`Utils/D3D.h:102`）
  - 内部实现（`Utils/D3D.cpp:15`）：
    `renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY].depthSRV`
  - `prefer16bit = true` 时优先取 16bit 深度副本。
- 用途：软粒子边缘淡出、深度碰撞、遮挡判断。

**⚠️ 2026-09-29 复核 —— 软粒子其实可以「零绑定」白拿（推荐路径）**：

CS 每帧已经把场景深度 SRV 绑到**像素着色器 `t17`**，feature 无需自己绑：

| 事实 | 位置 |
| --- | --- |
| `State::UpdateSharedData()` 末尾执行 `auto* srv = Util::GetCurrentSceneDepthSRV(true); context->PSSetShaderResources(17, 1, &srv);` | `State.cpp:1140-1141` |
| 每帧调用点（世界渲染 / prepass / 反射） | `Deferred.cpp:255`（`UpdateSharedData(true, false)`）、`:222`、`:202` |
| `SharedData` 声明 `Texture2D<float4> DepthTexture : register(t17);` | `Common/SharedData.hlsli:377` |
| 现成的读取 + **线性化** helper：`SharedData::GetDepth(uv)` / `GetScreenDepth(depth)` / `GetScreenDepth(uv)` | `Common/SharedData.hlsli:387-406` |
| **消费者证据** —— CS 自带着色器在**引擎自己的 PS pass** 里真的读这个槽位 | `package/Shaders/Effect.hlsl:580`（`max(0, SharedData::GetScreenDepth(depth))`）、`package/Shaders/Lighting.hlsl:955-958`（地形混合 `saturate((depthSampledLinear - depthPixelLinear) / 10.0)`） |
| **边界**：`t17` 会被临时改写 | `Features/CloudShadows.cpp:183` 把 **cubemap 深度**顶到 `t17` 再画云层 ⇒ 软粒子若「恒不淡出 / 恒全淡出」，先怀疑这里；回退方案见 `PLAN.md` §16.3 第 7 条 |

结论：像素着色器里 `#include "Common/SharedData.hlsli"` 后直接写
`float sceneDepth = SharedData::GetScreenDepth(screenUV);` 就能拿到**视空间线性深度**（单位与世界坐标一致）：
不需要自己绑 SRV、不需要自己处理 `TERRAIN_BLENDING` 的 R32/R16 分支、不需要自己线性化。

**状态备份的槽位边界（决定谁必须手动解绑）** —— `Effects11Util::D3D11ScopedPostFxBackup`
（`Features/Effects11/D3D11StateBackup.h:181-184`）：

| 保存范围 | 值 | 对我们的含义 |
| --- | --- | --- |
| `kPSSRVs` | 16（PS **t0..t15**） | 我们绑的 PS 贴图 SRV 会被自动恢复 → **PS 侧无需手动解绑** |
| `kPSCBs` | 2（PS **b0..b1**） | 同上 |
| `kCSSRVs` / `kCSCBs` | 2 / 2 | 模拟 pass 绑在 CS 0..1 → 自动恢复 |
| VS 侧 | **只保存 shader**，不保存 CB / SRV | 我们绑的 VS `t0` / `b0` **必须手动解绑**（见 PLAN §10.10） |
| PS `t17`（深度）/ PS `b5`（SharedData） | **不在保存范围** | 只读使用是安全的；若我们也绑 PS `b5`，它会残留（本来就该绑着，无副作用） |

### 3.5 粒子光照（`package/Shaders/Particle.hlsl` 已集成）

现成可用的 include 与调用（新粒子 shader 直接沿用即可获得整套 CS 光照）：

| 能力 | 调用 / 符号 | 条件宏 |
| --- | --- | --- |
| 颜色空间 | `Color::Diffuse` / `Color::IrradianceToLinear` / `Color::IrradianceToGamma` | `Common/Color.hlsli` |
| 帧缓冲 | `FrameBuffer::CameraViewProjInverse` / `WorldToView` / `ViewToUV` | `Common/FrameBuffer.hlsli` |
| 公共数据 | `SharedData::DirLightColor` / `GetAmbient(dir)` / `BufferDim` | `Common/SharedData.hlsli` |
| 方向光 + 阴影 | `ShadowSampling::GetLightingShadow(positionWS, out unusedDetailedShadow)` | 常开 |
| 环境光 | `SharedData::GetAmbient(float3(0, 0, 1))` | 常开 |
| IBL 环境光 | `ImageBasedLighting::GetDiffuseIBL(ambientColor, float3(0,0,-1))` | `IBL` |
| 集群光（点光） | `LightLimitFix::GetClusterIndex(screenUV, viewZ, clusterIndex)` → `lightGrid[clusterIndex].lightCount` / `.offset` → `lightList[...]` → `lights[...]`；`LightLimitFix::IsLightIgnored(light)` / `light.lightFlags & LightLimitFix::LightFlags::Shadow` | `LIGHT_LIMIT_FIX` |
| 距离衰减 | `InverseSquareLighting::GetAttenuation(lightDist, light)`（缺省则按 `light.radius` 线性衰减） | `ISL` |
| 动态立方体反射 | `DynamicCubemaps::EnvReflectionsTexture.SampleLevel(...)` | `ENVCUBE` + `DYNAMIC_CUBEMAPS` |

> 结论：新粒子 shader 只要沿用 `Particle.hlsl` 的 include 与光照段，即可**免费获得 CS 的完整光照体系**
> （方向光 / 阴影 / IBL / 集群光 / ISL），无需自己实现光照。

### 3.6 雾（`src/Features/ExponentialHeightFog.h`）

- shader 宏 `EXP_HEIGHT_FOG`，`HasShaderDefine()` 恒 `true` → 游戏 shader 内亦可用。
- **普通指数高度雾**参数：`fogDensity` / `fogHeight` / `fogHeightFalloff` / `startDistance` /
  `inscatteringTint` / `disableVanillaFog` / `respectVanillaFogFade` 等。
- **体积雾**（`volumetricFogEnabled`）：独立管线，4 个 CS
  （`materialSetupCS` / `conservativeDepthCS` / `lightScatteringCS` / `integrationCS`），
  资源：`Texture3D vBufferA / lightScattering / integratedLightScattering` +
  `Texture2D conservativeDepth`，并带**时域重投影**（`volumetricHistoryWeight`、`*History` 纹理）。
- 对外取值：`Settings::GetCommonBufferData()`。
- 用途：粒子 shader 采样雾 / 体积雾 → 粒子与环境氛围一致，避免"粒子像贴上去的"。

### 3.7 体积光 / 真体积渲染（两套实现，勿混淆）

| 实现 | 位置 | 说明 |
| --- | --- | --- |
| `VolumetricLighting` | `src/Features/VolumetricLighting.h` | **Core feature**。完整 raymarch：`generateCS` / `raymarchCS` / `blurHCS` / `blurVCS`，四个 `RE::BSImagespaceShader` 包装 CS；区分内外景（`ExteriorEnabled` / `InteriorEnabled`）+ 质量档（Low / Medium / High / Custom）+ 自定义 3D 纹理尺寸（默认 320×192×90）。做"光柱 / 体积光"**首选参考**。 |
| `Effects11::DrawVolumetricRays` | `src/Features/Effects11/Effects11.cpp:624` | Effects11 内的 god rays，由 `Deferred.cpp:406` 主动调用 —— **自定义 pass 写法先例**。 |

> PLAN §5.6 的"真体积渲染模块"应基于 `VolumetricLighting` 的 raymarch 框架改写；
> 若只需氛围光雾，也可直接采样 `ExponentialHeightFog` 的体积雾（§3.6）。

### 3.8 渲染 pass 注入（Deferred 循环 + Hooks + 状态备份）

- `Deferred::Hooks`（`src/Deferred.h:106`）现有 hook 点：

| Hook | 签名 | 说明 |
| --- | --- | --- |
| `Main_RenderShadowMaps` | `thunk()` | 阴影贴图渲染 |
| `Main_RenderWorld` | `thunk(bool a1)` | 世界渲染 |
| `Main_RenderWorld_Start` | `thunk(RE::BSBatchRenderer*, uint32_t StartRange, uint32_t EndRanges, uint32_t RenderFlags, int GeometryGroup)` | 世界渲染起点 |
| `Main_RenderWorld_BlendedDecals` | `thunk(RE::BSShaderAccumulator*, uint32_t RenderFlags)` | **透明 / 混合阶段（粒子最相关）** |
| `BSCubeMapCamera_RenderCubemap` | `thunk(RE::NiAVObject* camera, int, bool, bool, bool)` | 立方体贴图渲染 |
| `Main_RenderFirstPersonView` | `thunk(bool a1, bool a2)` | 第一人称视图 |
| `Renderer_ResetState` | `thunk(void* This)` | 渲染器状态重置 |

- **自定义 pass 范例**：`Deferred.cpp:406` 调用 `globals::features::effects11.DrawVolumetricRays();`。
- **管线状态保存 / 恢复**：`src/Features/Effects11/D3D11StateBackup.h` —— 只保存/恢复自定义 pass 会改的
  管线状态。**画自定义 pass 前务必使用**，避免破坏游戏渲染状态。

### 3.9 GPU 遮挡查询（`HiZPyramid`，可选）

- 位置：`src/Features/GrassOptimizations/HiZPyramid.{h,cpp}`（**不在 src 顶层**，引用时注意路径）。
- 内容：Hierarchical-Z 深度金字塔，做 GPU 遮挡剔除（草优化用它）。
- 数据来源：`kPOST_ZPREPASS_COPY` 深度副本（`R24_UNORM_X8_TYPELESS`）。
- 对粒子系统的可能用途：粒子被不透明几何遮挡时的剔除优化、碰撞 / 穿透查询。属**优化项**，非 MVP 必需。

### 3.10 配置与序列化

- Feature 内置：`SaveSettings(json&)` / `LoadSettings(json&)` / `RestoreDefaultSettings()`，
  由 CS 统一落盘用户设置（详见 §3.1）。
- Feature 行为 ini 范式见 `docs/new-feature-template` 中的 ini 文件。
- 我们的 emitter 内容配置可直接复用这套 JSON 范式（见 PLAN §9 待办：配置文件 schema）。

### 3.11 性能分析

- Tracy 集成：`TRACY_ENABLE` 编译开关 + `TracyD3D11`（GPU 区域标记）。
- 另有 `Utils/LegitProfiler.h` / `Utils/PerfUtils.h`。
- 用途：给粒子系统的模拟 / 剔除 / 渲染各 pass 打 GPU 区域，定位瓶颈。

## 4. 轮子边界（必须自研 & 唯一需扩展点）

**必须自研**：粒子模拟 CS、Dead List、视锥剔除 CS、半透明排序、DrawIndirect 组装（见 §1）。

**唯一需要扩展 CS 封装的地方**：

- `src/Buffer.h` 的 `StructuredBuffer<T>::CreateUAV()` 中 `uav_desc.Buffer.Flags = 0;`，
  **不支持 `D3D11_BUFFER_UAV_FLAG_APPEND` / `COUNTER`**。
  → Dead List 的 append / consume 缓冲需要：**扩展 `Buffer.h`**（为 `CreateUAV` 增加 flags 参数），
  或对 deadList 直接用原生 D3D11 API 创建。**这是本项目唯一一处 CS 封装不够用的点**。

**注意事项**：

1. CS 有**两套体积光**（`VolumetricLighting` 与 `Effects11::DrawVolumetricRays`），勿混用。
2. `HiZPyramid` 在 `Features/GrassOptimizations/` 子目录，引用时注意路径。
3. `D3D11StateBackup` 在 `Features/Effects11/` 子目录，画自定义 pass 前务必保存 / 恢复状态。

## 5. 源码索引（路径速查）

> 路径均相对 CS 源码根 `D:\Documents\SSEMod\extern\CommunityShaders\`。

| 路径 | 内容 |
| --- | --- |
| `src/Feature.h` | Feature 基类 / 生命周期 / 设置虚函数 |
| `docs/new-feature-template/` | 新 feature 脚手架（5 步注册 + ini + shader） |
| `src/Buffer.h` | GPU 资源封装（StructuredBuffer / ConstantBuffer / Buffer / Texture1D/2D/3D） |
| `src/Utils/D3D.h` / `D3D.cpp` | `Util::CompileShader` / `Util::GetCurrentSceneDepthSRV` |
| `src/Utils/Game.h` / `Game.cpp` | `Util::GetScreenDispatchCount` |
| `src/Utils/VersionedRelocation.h` | 版本化地址选择（`Util::VersionedRelocation::Select`） |
| `src/Deferred.h` / `Deferred.cpp` | 渲染循环 + Hooks + 自定义 pass 调用点 |
| `src/Features/Effects11/Effects11.h` / `Effects11.cpp` | `DrawVolumetricRays` 先例 |
| `src/Features/Effects11/D3D11StateBackup.h` | 管线状态保存 / 恢复 |
| `src/Features/VolumetricLighting.h` | raymarch 体积光（Core） |
| `src/Features/ExponentialHeightFog.h` | 指数高度雾 + 体积雾 |
| `src/Features/GrassOptimizations/HiZPyramid.h` / `HiZPyramid.cpp` | Hierarchical-Z 深度金字塔 |
| `package/Shaders/Particle.hlsl` | 粒子 shader 光照集成（本项目 shader 基底） |
| `package/Shaders/Common/*.hlsli` | `Color` / `FrameBuffer` / `SharedData` / `ShadowSampling` 等公共库 |
