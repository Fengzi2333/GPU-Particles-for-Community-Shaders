# MVP 骨架蓝图（`GPUParticles` Feature）

> 📚 [文档中心](../README.md) > design/ > 本文
>
> 本文是 **写代码的蓝图**：MVP 范围、文件清单、已核实的 CS API、数据布局、每帧数据流、
> 分步落地顺序、打包与部署、风险与验证。
> 原出处：`PLAN.md` §10（本次整理**原样搬移**，仅调整标题层级）。
> 相关：[技术方案](./tech-design.md) · [发射池设计](./emission-pool.md) · [视锥剔除](./culling-indirect.md)
> 相关排查：[部署与打包](../issues/deployment-packaging.md) · [状态备份/全黑](../issues/deferred-state-backup.md)

---

## 10. MVP 骨架蓝图（`GPUParticles` Feature）

> 本节是**写代码的蓝图**，所有 API 均已对 CS 源码逐一核实（见 10.3）。
> 代码落地在 **CS 源码树内**（`NewMod/extern/CommunityShaders/`，junction 指向 `D:\Documents\SSEMod\extern\CommunityShaders`），
> 理由：① `NewMod/.vscode/settings.json` 的 `cmake.sourceDirectory` 指向 `CommunityShaders`，这是当前唯一可构建的目标；
> ② CS 的 `features/` 机制本就支持**独立 feature 开发 + 独立打包**（`CMakeLists.txt` 有 `${FEATURE}-${UTC_NOW}.zip` 单 feature 打包目标）。

> ⚠️ **历史注（2026-09-28 后被 §1.1 覆盖）**：上面「代码落地在 `extern/CommunityShaders`」的表述已作废 ——
> 现行约定是 `CommunityShaders\`（NewMod 下）= **fork / 唯一构建地**，`extern\` **只读**。
> 见 [environment.md §1.1](../reference/environment.md#11-目录与-extern-只读约定2026-09-28-调整)。

### 10.1 MVP 范围

**最短闭环**：`ini 配置 → 读入 → GPU 模拟 CS → billboard 渲染`

**明确砍掉**（结构预留、逻辑不做）：

| 砍掉项 | MVP 替代 |
|---|---|
| Dead List 回收（需扩展 `Buffer.h`） | **死亡即重新发射**（`life >= maxLife` 时按 emitter 参数重置该槽位） |
| 视锥剔除 + `DrawInstancedIndirect` | 固定 `MaxParticles` 的 `DrawInstanced`（先全量画）—— **已由 [§20 视锥剔除](./culling-indirect.md) 补齐**（现为 `CullCS.hlsl` + `DrawInstancedIndirect`，且把死槽也一并剔除） |
| 半透明排序 | 仅 `Additive`（顺序无关，天然正确） |
| 软粒子 / CS 光照接入 / 雾 | 不做，优先验证几何与闭环正确性 |
| 多 emitter 同屏 | **单 emitter**，但 `ParticleData` 保留 `EmitterIndex`（多 emitter 时不返工） |

### 10.2 文件清单

**新增**

| 文件 | 作用 |
|---|---|
| `src/Features/GPUParticles.h` | Feature 声明（元数据 / Settings / CB 结构 / 资源成员） |
| `src/Features/GPUParticles.cpp` | Feature 实现（ini 解析 / 资源创建 / 每帧模拟 + 绘制） |
| `features/GPUParticles/Shaders/Features/GPUParticles.ini` | feature 行为 ini（`[Info] Version`），CMake 自动收集进版本表 |
| `features/GPUParticles/Shaders/GPUParticles/GPUParticles.hlsli` | 共享结构 + hash/工具函数 |
| `features/GPUParticles/Shaders/GPUParticles/SimulateCS.hlsl` | 粒子模拟（compute） |
| `features/GPUParticles/Shaders/GPUParticles/RenderVS.hlsl` | billboard 展开（vertex） |
| `features/GPUParticles/Shaders/GPUParticles/RenderPS.hlsl` | 采样贴图 + 生命期颜色（pixel） |
| `package/SKSE/Plugins/GPUParticles/Emitters/default.ini` | 示例 emitter（内容作者入口） |

**修改（注册 3 处）**

1. `src/Globals.h`：前向声明 `struct GPUParticles;` + `namespace features { extern GPUParticles gpuParticles; }`
2. `src/Globals.cpp`：`#include "Features/GPUParticles.h"` + `GPUParticles gpuParticles{};`
3. `src/Feature.cpp`：`#include "Features/GPUParticles.h"` + `&globals::features::gpuParticles,`（加进 `GetFeatureList()`）

> ✅ **无需改 `CMakeLists.txt`**（已核实 `cmake/AddCXXFiles.cmake`）：
> `GLOB_RECURSE src/*.cpp` 自动纳入新源文件；`features/*/Shaders/Features/*.ini` 自动 glob 进 `FEATURE_MINIMAL_VERSIONS`；
> `features/*/Shaders` 自动加入 shader include 路径。**新增 feature 零 CMake 改动。**

### 10.3 已核实的 CS API（写代码依据）

| 用途 | API | 出处 |
|---|---|---|
| 设备 / 上下文 | `globals::d3d::device` / `globals::d3d::context` | `Globals.h:88-89` |
| 渲染器 | `globals::game::renderer`（`RE::BSGraphics::Renderer*`） | `Globals.h:199` |
| 相机数据 | `globals::game::frameBufferCached` | `Globals.h:229` |
| 主 RT | `renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].RTV` | `Effects11.cpp:695,862` |
| 帧时间 | `globals::game::deltaTime`（`float*`） | `Globals.h:208` |
| 编译 shader | `Util::CompileShader(L"Data\\Shaders\\X\\Y.hlsl", defines, "cs_5_0")` | `DynamicCubemaps.cpp:217` |
| 常量缓冲 | `eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<T>(), name)` → `.Update(T)` | `Buffer.h:57-119` |
| 结构化缓冲 | `eastl::make_unique<Buffer>(desc, nullptr, name)` → `CreateSRV(desc)` / `CreateUAV(desc)` | `Buffer.h:221-258`、`LightLimitFix.cpp:128-170` |
| 16 B 对齐断言 | `STATIC_ASSERT_ALIGNAS_16(StructName)` | `Buffer.h:31` |
| 状态保存恢复 | `Effects11Util::D3D11ScopedPostFxBackup`（`Save` / `Restore` / `Release`；同 `DrawVolumetricRays`） | `Features/Effects11/D3D11StateBackup.h:179` |
| 性能标记 | `globals::profiler->BeginPass("...")` / `EndPass()` | `Profiler.h`、`Effects11.cpp:772` |
| **shader 侧相机矩阵** | `FrameBuffer::CameraView` / `CameraProj` / `CameraViewProj`（`register(b12)`，CS 常驻绑定） | `package/Shaders/Common/FrameBuffer.hlsli:7-18` |
| shader 侧世界→视图 | `FrameBuffer::WorldToView(float3, bool)` | `FrameBuffer.hlsli:118-122` |
| feature ini 载入 | `Feature::Load()` 自动读 `Data\Shaders\Features\<ShortName>.ini` 并校验 `[Info] Version` | `Feature.cpp:54-71` |
| ini 解析库 | `CSimpleIniA`（`SetUnicode()` / `LoadFile()` / `GetValue()`） | `Feature.cpp:62-64` |
| Feature 虚函数 | `SetupResources` / `Reset` / `Prepass` / `DataLoaded` / `ClearShaderCache` / `DrawSettings` / `LoadSettings` / `SaveSettings` / `RestoreDefaultSettings` | `Feature.h:168-294` |

> ⚠️ **不要用 `Buffer.h` 的 `StructuredBuffer<T>` / `StructuredBufferDesc<T>`**：
> 全树检索显示 CS 自身**零处使用**，且 `Buffer.h` 存在**两个同名模板重载**
> （`StructuredBufferDesc(uint64_t count, bool uav, bool dynamic)` @ 行 36，与
> `StructuredBufferDesc(UINT a_count, bool cpu_access)` @ 行 123），单/双参数调用会**重载歧义**编译失败。
> → MVP 改用**被广泛使用的 `Buffer` 类 + 手填 `D3D11_BUFFER_DESC`**（`LightLimitFix.cpp` 同款模式）。

> 💡 **相机矩阵不必自己塞 CB**：shader 里 `register(b12)` 的 `FrameBuffer` 由 CS 每帧上传，
> 直接用 `FrameBuffer::CameraViewProj` 即可（`GrassCullingCS.hlsl:187`、`RaymarchVolumetricRaysPS.hlsl:29` 均如此证明 b12 在 CS/PS 阶段常驻）。
> ⚠️ 但 VS 阶段**不常驻**（`b12` 从未 `VSSetConstantBuffers`），见 [状态备份/全黑 §14.9.1](../issues/deferred-state-backup.md)。

### 10.4 数据布局（两级分离）

```hlsl
// GPUParticles.hlsli
struct ParticleData             // Per-Particle → 结构化缓冲（UAV 可写）
{
    float3 position;   float life;          // 0..15
    float3 velocity;   float maxLife;       // 16..31
    float  size;       float3 color;        // 32..47
    uint   emitterIndex; float3 _pad;       // 48..63
};                                          // = 64 B

struct EmitterData              // Per-Emitter → 常量缓冲
{
    float3 position;   float radius;                     // 0..15
    float3 direction;  float spread;                     // 16..31
    float3 gravity;    float spawnRate;                  // 32..47
    float  lifeMin;    float lifeMax;                    // 48..55
    float  sizeStart;  float sizeEnd;                    // 56..63
    float4 colorStart;                                   // 64..79
    float4 colorEnd;                                     // 80..95
    float2 speedMinMax; uint maxParticles; uint _pad0;   // 96..111
};                                                       // = 112 B
```

C++ 侧一一对应结构体，逐个加 `STATIC_ASSERT_ALIGNAS_16(...)`（宏由 `Buffer.h` 提供）。
`float3` 在 C++（`DirectX::SimpleMath::Vector3`）与 HLSL 均为 12 B，后接 `float` 时可打包进同一 16 B 行，
两侧布局一致（与 `NewFeature.h` 的 `CbData` 同款写法）。

### 10.5 每帧数据流（`Prepass()`）

> ⚠️ **后续变更注**：方法已由 `Prepass()` 改名为 `Draw()`，并在 `Deferred::DeferredPasses()` 末尾调用；
> 状态备份也已从 `D3D11FullStateBackup` 换成 `D3D11ScopedPostFxBackup`。
> 见 [状态备份/全黑 §14.9 / §14.9.1](../issues/deferred-state-backup.md)。

```
if (!loaded || !settings.Enabled || emitters.empty()) return;

1. 更新 CB：emitterCb.Update(...)、frameCb.Update(...)
2. D3D11ScopedPostFxBackup stateBackup; stateBackup.Save(context);

3. ---- 模拟 pass（compute）----
   profiler->BeginPass("GPUParticles::Simulate");
   context->CSSetShader(simulateCs, nullptr, 0);
   ID3D11UnorderedAccessView* uavs[] = { particlesUav };
   context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
   ID3D11Buffer* csCbs[] = { emitterCb.Buffer(), frameCb.Buffer() };
   context->CSSetConstantBuffers(0, 2, csCbs);
   context->Dispatch((MaxParticles + 63) / 64, 1, 1);
   // 解绑（置 null），避免 D3D11 hazard
   ID3D11UnorderedAccessView* nullUavs[] = { nullptr };
   context->CSSetUnorderedAccessViews(0, 1, nullUavs, nullptr);
   ID3D11Buffer* nullCbs[] = { nullptr, nullptr };
   context->CSSetConstantBuffers(0, 2, nullCbs);
   profiler->EndPass();

4. ---- 渲染 pass（instanced billboard）----
   profiler->BeginPass("GPUParticles::Render");
   auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
   ID3D11RenderTargetView* rtv = main.RTV;
   context->OMSetRenderTargets(1, &rtv, nullptr);
   D3D11_VIEWPORT vp{ 0, 0, (float)width, (float)height, 0, 1 };
   context->RSSetViewports(1, &vp);
   context->OMSetBlendState(additiveBlendState, nullptr, 0xFFFFFFFF);  // MVP: Additive
   context->OMSetDepthStencilState(nullptr, 0);                        // MVP: 无深度
   context->IASetInputLayout(nullptr);          // 输入全靠 SV_VertexID / SV_InstanceID
   context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   context->VSSetShader(renderVs, nullptr, 0);
   context->PSSetShader(renderPs, nullptr, 0);
   ID3D11ShaderResourceView* vsSrvs[] = { particlesSrv };
   context->VSSetShaderResources(0, 1, vsSrvs);
   ID3D11ShaderResourceView* psSrvs[] = { particleTextureSrv };   // 无贴图时跳过
   context->PSSetShaderResources(0, 1, psSrvs);
   context->PSSetSamplers(0, 1, &sampler);
   context->VSSetConstantBuffers(0, 1, &vsCb);
   context->PSSetConstantBuffers(0, 1, &psCb);
   context->DrawInstanced(4, MaxParticles, 0, 0);  // 4 顶点 = 三角形带 1 quad，每实例一粒子
   // 解绑 SRV / RTV
   profiler->EndPass();

5. stateBackup.Restore(context); stateBackup.Release();
```

### 10.6 shader 结构

**`SimulateCS.hlsl`**（`[numthreads(64,1,1)]`）

```hlsl
RWStructuredBuffer<ParticleData> particles : register(u0);
cbuffer EmitterCB  : register(b0) { EmitterData emitter; };
cbuffer PerFrameCB : register(b1) { PerFrameCBData perFrame; };

[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= emitter.maxParticles) return;
    uint seed = i * 747796405u + perFrame.frameIndex * 2891336453u;

    ParticleData p = particles[i];
    if (p.maxLife <= 0.0f || p.life >= p.maxLife)   // MVP：死亡即重发（替代 Dead List）
        p = SpawnParticle(i, seed, emitter);
    else {
        p.velocity += emitter.gravity * perFrame.deltaTime;
        p.position += p.velocity * perFrame.deltaTime;
        p.life     += perFrame.deltaTime;
    }
    particles[i] = p;
}
```

`SpawnParticle`：按 `emitter.radius` 在球内随机取起始位置、`direction` + `spread` 做锥形随机取方向、
`speedMinMax` 取速率、`[lifeMin, lifeMax]` 取寿命，写入 `size` / `color` / `emitterIndex`。
**`life` 初值给一个随机小偏移**（`hash(seed) * maxLife * 0.02f`）打散首帧同步爆发。
随机用整数 hash（如 `seed = seed * 747796405u + 2891336453u; return (seed >> 16) / 65535.0f;`），避免 `rand` 依赖。

**`RenderVS.hlsl`**（无 GS、无顶点缓冲）

```hlsl
StructuredBuffer<ParticleData> particles : register(t0);
cbuffer EmitterCB : register(b0) { EmitterData emitter; };

struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; float4 color : COLOR0; };

VSOut main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ParticleData p = particles[instanceId];
    float  t    = saturate(p.life / max(p.maxLife, 1e-5));
    float  size = lerp(emitter.sizeStart, emitter.sizeEnd, t);
    float4 col  = lerp(emitter.colorStart, emitter.colorEnd, t);

    float2 corner  = float2((vertexId & 1) ? 1.0 : -1.0, (vertexId & 2) ? 1.0 : -1.0);
    float3 viewPos = FrameBuffer::WorldToView(p.position);   // 世界 → 视图（b12 常驻）
    viewPos.xy += corner * size * 0.5;                       // 视图空间展开 → 恒面向相机

    VSOut o;
    o.pos   = mul(FrameBuffer::CameraProj, float4(viewPos, 1.0));
    o.uv    = corner * 0.5 + 0.5;
    o.color = col;
    return o;
}
```

**`RenderPS.hlsl`**：`tex.Sample(samp, uv) * color` 直接输出（MVP 不接光照 / 雾 / 软粒子）。

> ⚠️ **`mul` 顺序**：CS 的 `FrameBuffer` 矩阵声明为 `row_major`，全 CS 统一写成
> `mul(Matrix, float4(...))`（**矩阵在左**）。照抄此顺序，不要写 `mul(vector, matrix)` —— 否则坐标全错。

### 10.7 注册与生命周期映射

| Feature 基类虚函数 | `GPUParticles` 实现 |
|---|---|
| `GetName` / `GetShortName` / `GetCategory` / `GetFeatureSummary` | `"GPU Particles"` / `"GPUParticles"` / `"Effects"` / 简介 |
| `SetupResources()` | 建 `ParticleData` 缓冲（SRV+UAV）、两个 CB、采样器、**Additive** 混合状态；调用 `CompileShaders()` |
| `ClearShaderCache()` | 释放 3 个 shader → `CompileShaders()` |
| `DataLoaded()` | 遍历 `Data\SKSE\Plugins\GPUParticles\Emitters\*.ini`，用 `CSimpleIniA` 解析 → 填充 emitter 列表 |
| `Prepass()` | 见 §10.5（**后已改名 `Draw()`**，见 [状态备份/全黑](../issues/deferred-state-backup.md)） |
| `Reset()` | 释放并重建全部 GPU 资源 |
| `LoadSettings` / `SaveSettings` / `RestoreDefaultSettings` | 全局 `Enabled` / `Scale`（走 CS 的 JSON，与 emitter ini 无关） |
| `DrawSettings()` | ImGui 开关 + 已加载 emitter 只读列表 + "Reload Emitters" 按钮 |

### 10.8 实现状态与验证清单

**代码已落地**（写入 `NewMod` ↔ `D:\Documents\SSEMod\extern\CommunityShaders` junction 指向的 CS 源码树）：

- [x] `src/Features/GPUParticles.h` / `GPUParticles.cpp`（172 / 457 行）
- [x] `features/GPUParticles/Shaders/Features/GPUParticles.ini`（`Version = 1-0-0`）
- [x] `features/GPUParticles/Shaders/GPUParticles/{GPUParticles.hlsli, SimulateCS.hlsl, RenderVS.hlsl, RenderPS.hlsl}`
- [x] `package/SKSE/Plugins/GPUParticles/Emitters/default.ini`（示例 emitter）
- [x] **注册 6 处**：`Globals.h`（前向声明 + `extern`）、`Globals.cpp`（include + 定义）、`Feature.cpp`（include + `GetFeatureList()`）
- [x] 静态自检：6 个新文件花括号 / 圆括号配平

**编译验证：已通过（2026-09-28）**

- [x] `cmake -S . --preset=ALL` → `CONFIGURE_EXIT=0`（VS 18 2026 生成器，244.7 s；产出 `build/ALL/CommunityShaders.slnx`）
- [x] `cmake --preset=Dev-Fast` → `DEVFAST_CONFIGURE_EXIT=0`（Ninja，54.7 s）
- [x] `cmake --build --preset=Dev-Fast` → `DEVFAST2_BUILD_EXIT=0`，`[1479/1479] Linking CXX shared library CommunityShaders.dll`
- [x] **`GPUParticles.cpp` 实际参与编译且零诊断**：
  `[1379/1479] Building CXX object CMakeFiles\CommunityShaders.dir\src\Features\GPUParticles.cpp.obj`
- [x] 注册链路编译期生效：`src/Features/GPUParticles.h` 被 `Globals.cpp`、`Feature.cpp`、`GPUParticles.cpp` 三处 include 均通过
- [x] CS 构建系统自动收集本 feature（**无需改 `CMakeLists.txt`**，已核实 `cmake/AddCXXFiles.cmake`）：
  - `build/ALL/Package-GPUParticles.vcxproj` 已生成
  - `build/ALL/feature_shader_paths.txt` 含 `features/GPUParticles/Shaders`
  - configure `ALL` 时（`ZIP_TO_DIST=ON`）会打出 `dist/GPUParticles-<UTC>.zip`；
    注意随后跑 `Dev-Fast`（其 `ZIP_TO_DIST=OFF`）会清空 `dist/`，
    需要时用 `cmake --build --preset=Package` 或 `--target Package-GPUParticles` 重新产生
- [x] Shader 部署路径与运行时代码一致（见 `CMakeLists.txt` 的 `_shader_copy_cmds`）：
  `features/GPUParticles/Shaders/GPUParticles/*.hlsl` → `Data/Shaders/GPUParticles/*.hlsl`，
  正是 `Util::CompileShader(L"Data\\Shaders\\GPUParticles\\RenderVS.hlsl", ...)` 读取的位置
- [x] 编译期 API 逐一核对通过：`Util::CompileShader` 4 参签名、`Effects11Util::D3D11ScopedPostFxBackup`、
  `Profiler::BeginPass/EndPass`、`globals::game::deltaTime`（`float*`）、`Buffer(desc, init, name)` +
  public `srv`/`uav` + `CreateSRV/CreateUAV`、`ConstantBufferDesc<T>` / `ConstantBuffer::CB()` / `Update<T>`、
  `FeatureCategories::kOther`、`Feature::loaded`

**待游戏内验证**（需真实 Skyrim SE/AE 运行环境）：

- [x] CS 日志出现 `GPUParticles.ini 1-0-0 successfully loaded`（2026-09-28 用户确认，feature 加载路径 ✓）
- [ ] CS 日志出现 `[GPU Particles] Loaded N emitter(s)`（emitter ini 解析与计数）—— 若恒为 0，见 [部署与打包 §14.8](../issues/deployment-packaging.md) 的 USVFS 枚举问题（**已修**）
- [ ] 设置菜单出现 "GPU Particles"，开关 / 缩放 / 偏移可存读
- [x] 游戏内跟随玩家的 emitter 喷出 additive 粒子柱，随生命缩小淡出（2026-09-29 用户确认粒子已可见）
- [ ] 改 ini 的 `Gravity` / `Spread` / 颜色 → 重进游戏行为变化（验证数据驱动）
- [ ] 退出无崩溃、无 D3D11 资源泄漏（`Reset()` 干净）
- [ ] **（方向 A · 贴图）** ini 写 `Texture = ...` 后粒子呈贴图外观；路径无效时回退程序化圆形衰减且日志有 warn —— 见 [外观功能](./appearance-features.md)
- [ ] **（方向 A · 软粒子）** 粒子与墙壁 / 人物 / 地面交界处呈**柔和淡出**，而不是被硬边缘切断 —— 见 [软粒子/深度](../issues/soft-particles-depth.md)
- [ ] **（方向 A · 曲线）** `Color0..3` / `Size0..3` 四点生效，颜色与尺寸沿生命周期分段线性变化 —— 见 [外观功能](./appearance-features.md)

### 10.9 构建环境与依赖准备（已全部解决）

**工具链**：`cmake 4.2.3-msvc3`（≥ 4.2.0，满足 `cmake_minimum_required`）、
Visual Studio 18 2026（generator `Visual Studio 18 2026`）、`cl.exe 14.50.35717`、
`VCPKG_ROOT = <VS18>\VC\vcpkg`（VS 自带 vcpkg，已 bootstrap 出 `vcpkg.exe`）。

**3 个 submodule 已按 CS 期望的 commit 就位**（对照 `.gitmodules`）：

| submodule | 期望 commit | 实际 | 备注 |
|---|---|---|---|
| `extern/CommonLibSSE-NG` | `70c1acd5261210982bd52f6d4468a082fe04d798` | 一致 | v6.7.1，2789 个文件 |
| `extern/FidelityFX-SDK` | `d3fc8bcd27050a4a77a664b6e40d4ac3538b032f` | 一致 | 分支 `optiscaler-build` |
| `extern/Streamline-DX12` | `a9ed1f58436864891f68b0458300464dc53d9a69` | 一致 | Streamline SDK 2.10.3 |

**嵌套 submodule**：`CommonLibSSE-NG` 自身还有 `extern/openvr`
（`https://github.com/ValveSoftware/openvr.git`，期望 `60eb187801956ad277f1cae6680e3a410ee0873b`）。
缺它会直接卡住链接阶段：`ninja: error: '.../extern/openvr/lib/win64/openvr_api.lib', needed by
'CommunityShaders.dll', missing and no known rule to make it`。
**单层 `git submodule update --init` 不会拉它，必须 `--recursive`。**

**实际采用的填充方式（绕开本机 git 2.34.1 的 submodule 故障）**：

`git submodule update --init` 在本机稳定失败于
`fatal: could not get a repository handle for submodule 'extern/CommonLibSSE-NG'`。
根因是首轮中断在 `.git/modules/<name>` 里留下半成品仓库（只有 `objects`/`refs`，缺 `HEAD`/`config`/`index`），
而 `.git/config` 已写入注册；清掉 `.git` 残留 + `submodule.*` 段后仍复现。
故改用**等价但可用**的方式，保持标准 submodule 布局：

```bat
rem 本机已有同 commit 的本地副本（d:\Documents\SSEMod\extern\CommonLibSSE-NG）
git clone --separate-git-dir="<CS>/.git/modules/extern/CommonLibSSE-NG" ^
          "d:/Documents/SSEMod/extern/CommonLibSSE-NG" "extern/CommonLibSSE-NG"

rem 另两个需联网：init + 按 SHA 浅抓单 commit（GitHub 支持按 SHA fetch）
git init --separate-git-dir="<CS>/.git/modules/extern/Streamline-DX12" "extern/Streamline-DX12"
git -C "extern/Streamline-DX12" remote add origin https://github.com/NVIDIAGameWorks/Streamline.git
git -C "extern/Streamline-DX12" fetch --depth 1 origin a9ed1f58...
git -C "extern/Streamline-DX12" checkout -f FETCH_HEAD
```

`openvr` 直接用本地同 commit 副本填充（`robocopy /E /XD .git`），无需联网。

**网络**：本机直连 GitHub 不通。git 已配 `http.proxy = http://127.0.0.1:7890`；
vcpkg 走 libcurl，**必须额外设 `HTTP_PROXY` / `HTTPS_PROXY`**（libcurl 优先读小写变体），
否则 configure 会停在 `Fetching registry information from https://github.com/microsoft/vcpkg`。

**vcpkg 依赖**：`cmake -S . --preset=ALL` 自动安装 manifest 的全部 28 个包
（含 overlay ports `clib-util` / `devbench-api` / `renderdoc` / `tracy`），
`builtin-baseline = dddca6fa87f177e0678e2545c4b4636a44aa05bd`，
triplet `x64-windows-static-md-release`（静态库 + 动态 CRT + 仅 Release），首次约 15 min。

> ⚠️ 本机 git 是 `2.34.1.windows.1`，`git submodule update` 行为异常（见上）。
> 升级 git 后应可回退到标准 `git submodule update --init --recursive` 流程。

**构建命令（已验证可用）**：

```bat
rem 完整配置 + 生成 VS 方案（首次会装 vcpkg 依赖）
cmake -S . --preset=ALL            rem → build/ALL/CommunityShaders.slnx

rem 最快的「能否编译」反馈：Ninja + /Od + 无 LTO，只编 DLL
cmake --preset=Dev-Fast
cmake --build --preset=Dev-Fast   rem → build/Dev-Fast/CommunityShaders.dll
```

### 10.10 实现记录（相对蓝图的偏离）

编码过程中因应真实 API 约束做了 6 处调整，均已逐一核实：

| 蓝图 | 实际实现 | 原因 |
|---|---|---|
| 分类 `"Effects"` | `FeatureCategories::kOther` | `FeatureCategories.h` **没有** Effects 分类（只有 Characters / Display / Grass / Landscape & Textures / Lighting / Materials / Other / Sky / Utility / Water）；新增分类要改 CS 核心文件并影响 UI 分组，故不侵入 |
| emitter 的 `MaxParticles` 决定缓冲容量 | ~~编译期常量 `kMaxParticles = 16384`（1 MiB）~~，2026-10-01 起改为可配置的 `Settings::ParticleCapacity`（见 [§21 发射池/容量](../issues/emission-pool.md)） | `SetupResources()` 早于 `DataLoaded()` 运行，此时 emitter 尚未加载，缓冲大小无法依据内容决定。emitter 的 `MaxParticles` 改为只作为 dispatch 上的活跃上限 |
| 自写整数 hash | 复用 `Common/Random.hlsli` 的 `Random::pcg` | CS 已有 17 处使用，`pcg` 恰好是所需形态（`inout uint` 状态）；只在其上加一层 `[0, 1)` 浮点封装 |
| 无「跟随玩家」 | 新增 `settings.FollowPlayer` + `FollowOffsetX/Y/Z` | 纯世界坐标 emitter 默认落在 `(0,0,0)` 地图原点，玩家几乎看不到，**无法验证闭环**。跟随玩家后新装即见（默认开） |
| PS 采样贴图 | 程序化圆形软衰减 | 避免引入 DDS 加载路径（`Texture` 字段保留在 ini 但 MVP 未实现），先把「配置 → 模拟 → billboard」闭环跑通 |
| Settings 用 `float3` | 拆成 3 个 `float` | `NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT` 需要 `to_json` / `from_json`，而 `DirectX::SimpleMath::Vector3` 没有；用标量零成本规避 |

**其他实现细节**：

- `ParticleData` / `EmitterData` 的 HLSL ↔ C++ 逐字段布局已手动核对，并对齐 CS 既有约定
  （`float3` = 12 B，参见 `LightLimitFix.h` 的 `PositionOpt { float3 data; uint pad0; }`）：
  `ParticleData` = 64 B（structured buffer 紧凑布局），`EmitterData` = 112 B（cbuffer 每行 16 B），
  两者均过 `STATIC_ASSERT_ALIGNAS_16`。
  > 这里的 112 B 是 **MVP 当时**的尺寸；**当前 `EmitterData` = 288 B**（发射 / 池 / 形状字段陆续追加），
  > 权威布局见 [发射形状 §2.5](./emitter-shapes.md#25-gpu-数据与绑定)。
- 粒子缓冲创建时**显式填零**（`memset` + `D3D11_SUBRESOURCE_DATA`）：D3D11 新建缓冲内容未定义，
  而模拟把 `maxLife == 0` 当作「该槽位从未模拟过」，不填零会在首帧积分垃圾数据。
- 模拟 pass 结束**显式解绑 UAV 与 CB**，避免同一资源同时作为输出与输入绑定。
- `FrameBuffer::WorldToView` 用默认 `is_position = true`（世界位置需要 `w = 1` 才能正确应用平移）；
  `mul(Matrix, vector)` 顺序与全 CS 一致（矩阵在左）。
- `ClearShaderCache()` 释放后**立即重建**，避免某帧在渲染线程上编译 shader。
- 状态恢复用 `D3D11ScopedPostFxBackup`（与 `Effects11::DrawVolumetricRays` 同一份），**而不是**
  `D3D11FullStateBackup`：后者在 `DeferredPasses()` 末尾存/恢复 OM 的 8 个 RTV 与全部 UAV，
  相当于在 deferred 循环里把渲染目标状态机整个推回去一次，正是「场景全黑」的触发点（见 [§14.9 状态备份/全黑](../issues/deferred-state-backup.md)）。
  代价：`ScopedPostFxBackup` **不保存 VS 的 CB / SRV**（只存 VS 的 shader），所以 Pass2 绑的
  VS `t0`（粒子 SRV）与 `b0`（emitter CB）必须**手动解绑**，且绘制前要**显式绑定 VS `b12`**。
- 设置菜单的 "Reload Emitters" 直接重跑 `LoadEmitters()`，改 ini 无需重启游戏即可再验证。


