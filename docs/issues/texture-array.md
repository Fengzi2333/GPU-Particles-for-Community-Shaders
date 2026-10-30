# 贴图数组与渲染数据缓冲：2026-10-23 闪退

> 📚 [文档中心](../README.md) > issues/ > 本文件
>
> 方案 B（跨发射器全局 alpha 排序）落地后，用户实机反馈：**存档加载结束直接闪退**。
> 本册记录那次闪退的定位过程、三个一起被暴露出来的缺陷，以及各自的处置。
> 相关设计见 [`design/depth-sorting.md`](../design/depth-sorting.md) 与
> [`design/emitter-shapes.md`](../design/emitter-shapes.md)。

---

## 1. 现象

| 项 | 内容 |
|---|---|
| 现象 | 进入存档、加载结束的瞬间闪退，游戏无提示退出 |
| 首次出现 | 方案 B（渲染组 + 组级全局排序 + `Texture2DArray` 精灵）打包后 |
| 触发条件 | 加载任意存档（进世界）即触发；不是菜单里，也不是开局 |
| 用户可见症状 | 直接闪退，没有任何日志行提示 |

**闪退不是渲染错，是进程没了。** 这决定了排查方向：先找「会终止进程的路径」，
而不是先找「画错了的路径」。

---

## 2. 根因：`StructuredBuffer::Update` 去 Map 一个不能 Map 的缓冲

### 2.1 机制

`CommunityShaders/src/Buffer.h` 的 `StructuredBuffer::Update` 是这样写的：

```cpp
void Update(void const* src_data, [[maybe_unused]] size_t data_size)
{
    auto ctx = globals::d3d::context;
    D3D11_MAPPED_SUBRESOURCE mapped_buffer{};
    DX::ThrowIfFailed(ctx->Map(resource.get(), 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped_buffer));
    memcpy(mapped_buffer.pData, src_data, desc.ByteWidth);
    ctx->Unmap(resource.get(), 0);
}
```

它**无条件**用 `D3D11_MAP_WRITE_DISCARD` 开缓冲。而 D3D11 的规则是：

> `D3D11_MAP_WRITE_DISCARD` 只能打开**为 CPU 写入而创建**的缓冲
> （`D3D11_USAGE_DYNAMIC` + `D3D11_CPU_ACCESS_WRITE`）。
> 对 `D3D11_USAGE_DEFAULT` 的缓冲，Map 返回 **`E_INVALIDARG` (0x80070057)**。

`DX::ThrowIfFailed`（`include/PCH.h`）把失败变成 `com_exception` 抛出。

### 2.2 为什么这条路径必然崩

方案 B 新增了「每发射器渲染数据」缓冲 `emitterRenderDataBuffer`，
描述符当时写的是：

```cpp
desc.Usage = D3D11_USAGE_DEFAULT;          // ← 错
desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
```

于是每一帧：

```
Draw() → UploadEmitterRenderData() → StructuredBuffer::Update() → Map() → E_INVALIDARG → throw
```

而 `UploadEmitterRenderData()` 的调用点（`Draw()` 内部）**不在任何 try/catch 里**，
异常一路逃出 `Draw()`，没有任何人接 ⇒ `std::terminate` ⇒ 闪退。

### 2.3 为什么时机恰好是「存档加载结束」

* `DataLoaded()` → `LoadEmitters(true)` → 发射器就位；
* 进世界后**第一帧**就会走 `Draw()`，也就第一次撞上这次 Map；
* 菜单阶段不画粒子，所以菜单里不崩；进存档必然崩。

时间点对得上，不是巧合。

### 2.4 实测证据

离线探针（`%TEMP%\gpuparticles_array_probe\Probe3.cpp`，直接用本机 D3D11）：

```
V1 CreateBuffer(DYNAMIC+WRITE) hr=0x00000000
V1 Map(WRITE_DISCARD) hr=0x00000000 (E_INVALIDARG=0x80070057)
V1 write ok
V2 CreateBuffer(DEFAULT) hr=0x00000000
V2 Map(WRITE_DISCARD) hr=0x80070057 (E_INVALIDARG=0x80070057) <-- 崩溃
V3 UpdateSubresource(DEFAULT structured) hr=0x00000000
V3 readback elem0.a=100.0 elem7.a=107.0 (expect 100 / 107)
V4 CreateBuffer(DYNAMIC 1MB) hr=0x00000000
V4 Map hr=0x00000000
```

四条结论：

1. `DEFAULT` 缓冲的 `Map(WRITE_DISCARD)` **确定**返回 `E_INVALIDARG`；
2. `DYNAMIC + CPU_ACCESS_WRITE` 的同样调用成功；
3. `UpdateSubresource` 对 `DEFAULT` 结构化缓冲也可行（读回数据一致）；
4. 动态缓冲没有尺寸上限（1 MB 正常）——排除了「DYNAMIC 太小」这条猜测。

### 2.5 处置

* **缓冲改成 `D3D11_USAGE_DYNAMIC` + `D3D11_CPU_ACCESS_WRITE`**，
  让 `StructuredBuffer::Update` 既有路可走（与仓库里其它 CPU 写结构化缓冲的写法一致）；
* **上传本身包 try/catch**：驱动层失败时降级成「不画粒子」而不是崩游戏——
  失败时丢掉缓冲，`sortReady` 变 false，alpha / premultiplied 退回 additive 绘制。

> 教训（已写进 `AGENTS.md` §6）：
> **「CPU 每帧写的结构化缓冲」必须建成 `DYNAMIC + CPU_ACCESS_WRITE`**，
> 否则 `Buffer.h` 的 `Update` 会在游戏里抛异常。

---

## 3. 同时暴露的缺陷二：DirectXTex 的 `GenerateMipMaps` / `Resize` 都是 `E_NOTIMPL`

### 3.1 现象

贴图数组要求「所有切片同尺寸、同格式、同一套 mip 链」。
原实现用 DirectXTex 归一化：

```cpp
DirectX::Resize(image, a_width, a_height, DirectX::TEX_FILTER_LINEAR, resized);
return DirectX::GenerateMipMaps(decoded.GetImages()[0], DirectX::TEX_FILTER_LINEAR, 0, a_out);
```

探针实测（真实贴图 `star_02.dds`，BC7_UNORM 512×512）：

```
B0 LoadFromDDSFile hr=0x00000000 dim=3 512x512 mips=10 array=1
B1 Decompress->RGBA8 hr=0x00000000
B2 Resize->256 hr=0x80004002                 <-- E_NOTIMPL
B3 GenerateMipMaps(LINEAR,0) hr=0x80004002    <-- E_NOTIMPL
```

`0x80004002` 就是 `E_NOTIMPL`。**两个卷积入口同时失效**，
不是「参数选错了」——于是 mip 链生成失败 → 每个 sprite 都进不了数组 →
**所有精灵贴图全丢**（发射器退回程序化精灵）。

> 这与 vcpkg 的 `directxtex` 端口**静态链接**有关：
> `vcpkg_installed\x64-windows-static-md-release\lib\DirectXTex.lib` 是唯一产物，
> `bin\` 下没有 `DirectXTex.dll`。所以游戏里跑的代码路径与探针**完全一致**，
> 探针结论可直接外推。

### 3.2 处置：自己写 mip 链与重采样

`src/Features/GPUParticles.cpp` 匿名命名空间里新增（替代 DirectXTex 卷积）：

| 函数 | 作用 |
|---|---|
| `MipLevelCount(w, h)` | 该尺寸的 mip 级数（512×512 → 10） |
| `SRGBToLinear` / `LinearToSRGB` | sRGB 传输函数，双向 |
| `ReadTexel` | 读一个纹素到 0..1；sRGB 图的颜色通道转到线性光 |
| `ResampleImage` | 缩小时按面积平均，放大时双线性；sRGB 图在线性光里滤波 |
| `BuildMipChain` | 用 `ResampleImage` 逐级生成完整 mip 链 |

要点：

* **缩小用面积平均**——这正是 mip 级的定义（每个目标纹素 = 覆盖到的源纹素均值）；
* **放大用双线性**，且采样点先 clamp 到源边缘再取邻居，
  否则边界会被「自己和自己混」，首行首列糊掉（探针抓到过这个 bug：角落 0 被算成 131）；
* **sRGB 图在线性光里滤波再转回**，否则 mip 链整体偏暗，柔和粒子外面挂一圈黑边。

### 3.3 数值验证（`Probe4.cpp`，函数体与出货代码一致）

```
4x4 -> 2x2 area average                        ok
    got 40 72 168 200 (want 40 72 168 200)
2x2 -> 4x4 keeps the border and interpolates   ok
BuildMipChain on 512x512                       ok
mip levels have the halved sizes               ok
mip 1 texel is the 2x2 average                 ok
sRGB round trip keeps a flat sprite flat       ok
FAILURES=0
```

另外 `Probe3.cpp` 端到端验证：自写 mip 链 → `UpdateSubresource` 逐 (mip, slice)
写进真实 `Texture2DArray` → staging 读回，**内容与源逐字节一致**。

---

## 4. 同时暴露的缺陷三：`raw.front()` 空 vector 解引用

### 4.1 现象

`LoadEmitterTextures()` 里算数组格式时直接取第一张贴图：

```cpp
const DXGI_FORMAT arrayFormat = DirectX::IsSRGB(raw.front().image.GetMetadata().format) ? ... ;
```

`raw` 为空（**所有**贴图都没加载成功）时 `raw.front()` 是未定义行为 → 访问违例 → 闪退。

这一行在「一张贴图都读不到」时必崩，与方案 B 无关，是新贴图路径自带的。

### 4.2 处置

* `raw.empty()` 时**提前返回**，走占位数组路径（1×1 全透明像素），
  不再碰 `raw.front()`；
* 占位数组的构造抽成独立方法 `CreatePlaceholderTextureArray()`，
  「一张都没有」和「全部归一化失败」两条路径共用它；
* 同一条路径上 `logger::warn` 里引用的 `raw.front().displayPath` 同样被这条提前返回保护住。

---

## 5. 同时暴露的缺陷四：每发射器渲染数据上传 ⇒ 模板实参推导成指针 ⇒ 越界读栈

**现象**：方案 B 的组级 draw 需要一张「每发射器渲染数据」表（`EmitterRenderData`，
192 B/发射器）。上传那一步写成

```cpp
emitterRenderDataBuffer->UpdateList(emitterRenderDataScratch.data(), count);
```

**根因**：`Buffer.h` 的 `UpdateList` 是**按元素类型**的模板，参数**按引用**收：

```cpp
template <typename T>
void UpdateList(T const& src_data, std::int64_t count) { Update(&src_data, sizeof(T) * count); }
```

传 `emitterRenderDataScratch.data()`（一个 `EmitterRenderData*`）时，`T` 被推导成
**指针类型**，`&src_data` 取到的是**指针变量本身的地址**（一个栈槽），不是数组首地址；
而 `Update()` 忽略字节数、按缓冲的 `desc.ByteWidth` 全量 `memcpy` ——
于是它从那个栈槽往后读 `sizeof(EmitterRenderData) * count` 字节，越界读栈。

**证据**（`tools/gpuparticles-regression/template_pointer_probe.cpp`，mock 版 `Update`
记录地址与字节数）：

```
OLD recorded_differs=1 size=32 expected_payload=768
OLD_POINTER_FAIL_CONFIRMED
DIRECT address_matches=1 size=768
DIRECT_UPLOAD_PASS
```

**处置**：

* 上传改成显式字节数：`Update(emitterRenderDataScratch.data(), scratch.size() * sizeof(EmitterRenderData))`；
* 上传前校验 staging 数组长度 == 发射器数（上传量由**缓冲**决定，不由数组决定，两者必须相等）；
* `Buffer.h` 的通用封装**未改**（全仓共用件，改它的语义面太大）。

---

## 6. 同时暴露的缺陷五：`RenderPS.hlsl` 的「静态采样器」从来没有被绑定

**现象**：`RenderPS.hlsl` 采样精灵贴图用的是

```hlsl
SamplerState GPUParticles_LinearClamp { Filter = MIN_MAG_MIP_LINEAR; AddressU = Clamp; AddressV = Clamp; };
```

注释写着「静态采样器已烘焙进 shader，C++ 侧不用建、也不用绑」。

**根因**：shader model 5 **不烘焙**内联采样器状态。fxc 给这种声明分配一个**自己的寄存器**
（雾的 `SampColorSampler` 占了 s0，于是它落到 s1），汇编里是

```
sampler s1
dcl_sampler s1 mode_default
```

即状态是**运行期**从 s1 槽上绑定的采样器状态读的，inline 块只留下一个 `mode_default`。
而 C++ 侧既没有 `CreateSamplerState` 也没有 `PSSetSamplers` —— s1 上什么都没绑，
采样未绑定的槽返回 0。

**处置**：

* HLSL 改成普通寄存器绑定：`SamplerState GPUParticles_LinearClamp : register(s1);`，
  并删掉那句错误的「已烘焙」注释；
* C++ 侧建 `MIN_MAG_MIP_LINEAR` + 三向 `CLAMP` 的采样器状态，在粒子 pass 绘制前绑到 s1；
* **状态还原**：`Effects11Util::D3D11ScopedPostFxBackup`（本 feature 用的轻量备份）只备份
  像素着色器的 **sampler 0**，s1 不在其中，所以在 GPUParticles 内部加了一个只管 s1 的
  局部 RAII（`ScopedPixelSamplerSlot`）做保存/还原，**通用备份文件未改**；
* 采样器建不出来时该帧**不画**（而不是画出全黑精灵）。

> shader 变了 ⇒ feature ini 版本 `1-6-0` → **`1-7-0`**（该版本号即 DLL 要求的最低数据包版本）。

---

## 7. 回归检查清单

改动落在「贴图加载 + 渲染数据上传」两条路径上，实机验收时按下列顺序看：

1. **不崩**：进存档 → 加载结束 → 画面出来，无闪退。
2. **贴图回来了**：日志出现
   `Loaded 2 emitter sprite(s) into a 512x512 texture array with 10 mip level(s)`
   （数字随贴图与尺寸变化）。
3. **没有降级**：日志**没有** `The depth sort is unavailable`。
4. **没有空数组警告**：日志**没有** `could not be prepared for the texture array`。
5. **精灵是对的**：发射器显示的是贴图内容，不是程序化的圆形光斑。
6. **方案 B 本身**：两个 Alpha 发射器同源重叠时按深度交错（见
   [`design/depth-sorting.md`](../design/depth-sorting.md) 的验收步骤）。

---

## 8. 遗留

* **贴图归一化仍然不做跨文件的尺寸统一重采样以外的事**：
  色彩空间不一致的 sprite 仍然被拒绝（退回程序化精灵），这是设计决定，不是缺陷。
* **mip 链是自写的 box filter**，没有 DirectXTex 那些更聪明的滤波核
  （kaiser 之类）。对柔和粒子精灵，肉眼不可分辨；若将来要更高质量，
  换掉 `ResampleImage` 一个函数即可。
* **解码路径的格式覆盖在 1-7-7 补过一次**：原来非压缩源一律被 `DirectX::Decompress`
  拒绝（`E_INVALIDARG`），`DirectX::Convert` 又不重排 8 bit 格式的通道，
  于是 `B8G8R8A8` 这类最常见的非压缩 DDS 会被整张丢弃。现在非压缩源由出货代码自己转，
  矩阵与数字见 [`blending-modes.md` §3.8.6](./blending-modes.md)。

---

## 9. 相关链接

* 设计：[`design/depth-sorting.md`](../design/depth-sorting.md)（渲染组 / 组级排序 / `Texture2DArray`）、
  [`design/emitter-shapes.md`](../design/emitter-shapes.md)（贴图解析与归一化规则）
* 其他坑：[`blending-modes.md`](./blending-modes.md)（混合模式实机问题）、
  [`deployment-packaging.md`](./deployment-packaging.md)（只挂 DLL 的后果）
* 索引：[`README.md`](./README.md)（问题总账）
