# 粒子受光统一架构与迁移计划

> For agentic workers: REQUIRED SUB-SKILL: 使用 `superpowers:subagent-driven-development` 或 `superpowers:executing-plans` 分任务实施；每步保留实际检查证据，不自行提交。

**Goal:** 将 GPUParticles 的 SH／IBL、天空可见度、方向光／方向阴影和集群点光／局部阴影整合为职责明确、资源描述驱动、可独立降级和测试的受光管线。

**Architecture:** 场景适配、资源能力与生命周期、消费输入快照、分项求值、材质合成与诊断五层协作。统一的是数据与有效性合同，不强迫所有来源采用同一有效期或执行阶段；保留点光 compute、环境与方向项像素阶段求值的现有安排。

**Tech Stack:** C++23、D3D11、Shader Model 5、FXC、CS 1.9.0 fork、离线 D3D11 WARP 回归。

> 实施状态：五层重构与运行时 include／失败重试回归修复已落地，既有18组回归及真实运行时编译门禁记录保留。2026-11-03 用户确认粒子正确接受光源投射阴影和环境阴影，无急需解决的性能问题，并要求 L3b 落档；当前已测环境验收完成。未将该反馈扩称为量化性能测试或全平台覆盖，见[实机验收记录](../issues/l3b-point-shadows.md#12-实机验收2026-11-03)；包及离线证据见[运行时编译回归记录](../issues/l3b-point-shadows.md#11-运行时编译回归)。

## 1. 范围与全局约束

用户于2026-11-02确认整个粒子受光架构重分层，并要求先写文档再改代码。本轮不是CS全局阴影服务，不是只给R16追加一个特判。

- 唯一工作范围为 `D:\Documents\SSEMod\NewMod\`；`extern/`只读、不编译；不操作MO2、不部署游戏、不启动实机、不读取范围外运行日志。
- 保留全部既有未提交改动、未跟踪文件和用户删除；不reset、不清理旧产物、不提交／推送。
- 粒子结构保持64B；沿用既有逐粒子float4点光结果缓冲，不新增第二份逐粒子光照结果。
- 私有局部阴影纹理总逻辑存储最多32 MiB；只持有一份，不扩成逐灯副本。重建先释放旧分配，再创建新资源；消费引用必须在重建前解除。
- 无新增CPU–GPU同步读回、生产PS UAV诊断、逐帧日志或CullCS启用。GPU读回只允许离线probe或原有用户显式诊断路径。
- L3a已验收效果、Lit／Emissive、alpha、雾、三种混合模式、排序global-slot语义保持。故障路径不得借上一个pass的残留资源伪装可用输入。
- 不新增用户INI键；不实现粒子照亮环境、粒子投射阴影、镜面IBL、屏幕背景GI、完整阴影调度／缓存或多D3D后端。
- 普通点光无阴影时仍贡献颜色。有效黑色IBL是合法数据，不能因亮度为零判缺失。
- 外部格式、尺寸、view范围、buffer容量必须检查；未知格式明确降级，不自动转格式、改游戏设置或放宽归属证明。
- 文档中文，交叉引用采用相对Markdown链接；沿用现有资源命名与RAII、C++／HLSL字段一致纪律。

历史受光数值合同见[粒子受光](./particle-lighting.md)、[L3a合同](./l3-lighting.md)及[L3b合同](./l3b-point-lighting.md)。现场格式阻断及实机证据单独记录于[局部阴影问题](../issues/l3b-point-shadows.md)，不在设计中展开排错日记。

## 2. 责任分层

### 2.1 场景输入适配

`ParticleLightingSources` 是粒子受光接触CS生产者的边界：

- 环境：IBL有效模式／源代次和Env／Sky资源由现有生产者API决定；没有有效IBL时仍走SH＋天空可见度。
- 天空可见度：从Skylighting生产者取得probe view，不借背景AO。
- 方向：取得共享常量和方向阴影输入。现有t18是VolumetricShadows明确发布的接口，不是任意前序pass的遗留；只由适配器知道此接口，调用者不自行猜测其用途。
- 局部：LLF灯表、cluster、房间及冻结局部影图仍由现有生产路径提供；记录与最终灯表按identity关联。

适配器不负责混合材质、不创建阴影、不修改源生产者的正常失败行为。普通LLF更新与粒子辅助失败保持隔离。

### 2.2 资源能力与生命周期

`ParticleLightingResources` 负责单通道深度资源的能力解析和快照计划。返回值应含明确reason、原图／view规格、bytesPerTexel、真实字节预算、合法复制格式与可复用分配键。

首批支持的格式族：

| 纹理格式 | SRV格式 | 每texel字节 | 采样语义 |
|---|---|---:|---|
| R16_TYPELESS | R16_UNORM | 2 | GPU读取归一化深度float |
| R32_TYPELESS | R32_FLOAT | 4 | GPU读取浮点深度 |

这是一份集中能力表，不是散落在Begin、Capture和消费者中的白名单。未来新增格式族只扩展能力解析及测试，不能要求材质消费者增加格式分支。未知族、错误纹理／SRV配对、非单mip、非单sample、无效array范围、超预算等返回可诊断拒绝。

复制保留源纹理格式和精度，不把R16数据重解释或隐式转换成R32。分配键至少包括device、宽高、arraySize、纹理格式、SRV格式、view起点与范围。格式变化即使尺寸相同也必须重建。

`CopyResource`返回void：成功状态只表示资源／参数已校验且健康device上的命令已排队，不代表CPU已确认GPU完成。

### 2.3 消费上下文与快照

统一的 `ParticleLightingFrame` 合同记录消费frame、分项状态与各来源的有效性证明；按实际消费阶段组装输入包，不为了接口整齐提前捕获尚未发布的资源。

- 帧级灯表和局部阴影：必须匹配当前frame与生产epoch；同帧新生产也使旧发布失效。
- IBL：沿用现有有效模式、当前SH发布和源代次规则，不误要求底层cubemap本帧重新捕获。
- 方向阴影：由适配器消费现有发布窗口；不能用COM强引用冒充纹理内容永不变化的证明。
- 资源强引用只管理生命周期；内容有效性由生产证明和消费时点保证。
- 分项状态的epoch只记生产者实际公开的代次。没有独立代次接口时用0明确表示未导出，消费仍调用生产者原有就绪API，不能把消费frame或任意递增计数伪装成生产epoch。
- 坐标以绝对世界位置为粒子内部基准；各适配／求值入口明确命名并进行所需的相机相对转换，不引入相机朝向相关的法线。

状态按项记录，不能只有一个全局complete：IBL失败只回退环境路径；局部阴影失败只移除该点光遮挡；点光compute失败返回空结果供消费者取零，绝不复用旧槽结果。

共享基础常量缺失是整个场景光照上下文不可用，不等同于某一光源关闭：显式解除该输入，不读取前序pass残留，并让本次材质使用既有Lit=0的中性响应，仍保留Emissive与alpha。该恢复规则不改变正常帧的Lit配置，也不通过新增每粒子字段实现；必须有缺共享上下文与普通单项缺失的区分测试。

### 2.4 分项GPU求值

HLSL按职责拆为环境、方向、合成模块，`ParticleLighting.hlsli`保留现有公共入口作为薄编排层，`PointLighting.hlsli`继续处理集群／房间／局部投影。

- 环境模块：SH校正、世界up、Skylighting和IBL模式替换；遮蔽只应用一次。
- 方向模块：颜色归一化、粒子中心的方向阴影；不引入N·L。
- 点光模块：集群／房间查询、点光色与距离衰减、局部影图采样；继续按global pool slot写结果。
- 编排层只组合分项结果，不重新读取feature状态，不另复制一套照明公式。
- 迁移不改当前历史局部投影模型；若资源链路接通后视觉仍不匹配，则按独立数值证据另修投影，而非混入架构重构。

只新增include模块、不新增shader stage；需要将新include一起打包，不可沿用旧ZIP固定文件清单而漏掉依赖。

**运行时编译契约：** 当前 `Util::CustomInclude` 忽略父文件目录，只按 `Data/Shaders/<include参数>` 查找。因此粒子模块之间的include也必须使用 `GPUParticles/...` 根相对路径，不能以FXC允许同目录短路径为依据。离线门禁须提取真实handler并调用D3DCompileFromFile，使用真实stage／feature宏，不以额外IBL_DEFERRED等离线宏掩盖运行差异。

**失败编译生命周期：** 主shader集合每次显式缓存失效／资源重建只尝试一次，失败后保留不可用状态，普通Draw／每帧Reset不得触发再次整套编译。ClearShaderCache与SetupResources允许新代次尝试，异常失败也必须锁存。点光compute独立遵守相同约束，并在其编译define实际变化时重新尝试；上传／缓冲分配失败仍可在后帧重试，不被shader失败锁误伤。可选shader失败保留现有降级，不使有效核心shader停止绘制。

### 2.5 材质合成与诊断

唯一合成合同：

```text
lighting = chosenAmbient + normalizedDirectional * directionalShadow + pointLighting
material.rgb *= lerp(1, lighting, saturate(Lit)) + Emissive
material.a 不变
```

IBL替换SH而非相加；IBL已经处理模式遮蔽后不再乘第二次probeVisibility。方向阴影只作用于方向项，点光阴影只作用于对应点光，自发光不受阴影削减。

统一分项状态可直接供面板显示，不另实现一套是否可用的猜测逻辑。保留局部影图现有细化诊断，补充全受光来源的frame和状态，使用户可区分IBL回退、方向阴影缺失与点光失败。细化诊断不参与接纳决策。

## 3. 文件责任与接口

以下名称是本轮迁移的目标边界；实施时若需调整名称，必须在本文件同步，不能保留两套相同职责实现。

- `src/Features/ParticleLightingFrame.h`：CPU-only帧／分项状态合同，可脱离游戏环境测试，不依赖feature全局单例。
- `src/Features/ParticleLightingSources.h/.cpp`：生产者适配、像素输入包与显式绑定恢复；不拥有逐粒子结果和阴影图。
- `src/Features/ParticleLightingResources.h`：D3D11资源能力解析／格式族／预算／分配键；不读取游戏状态。
- `ParticleShadowAtlasSnapshot.h`：执行资源计划并持有一份私有图；不自行发明第二份格式规则。
- `ParticleShadowRuntimeImplementation.h`：保持实际DSV归属、epoch和冻结时序；调用统一资源计划。
- `GPUParticlesPointLighting.h`：点光求值执行器，使用统一消费合同；原有buffer／CS状态RAII保留。
- `GPUParticles.cpp/.h`：只编排粒子阶段、传递上下文与展示状态；移出直接IBL／天空／方向光绑定细节。
- `features/GPUParticles/Shaders/GPUParticles/Particle{AmbientLighting,DirectionalLighting,LightingComposition}.hlsli`：分别实现对应求值／合成；原公共入口仍在 `ParticleLighting.hlsli`。

关键接口职责（均位于命名空间 `ParticleLighting`）：

```cpp
// CPU-only状态：每个来源独立记录，不以RGB为零判断缺失。
struct TermState {
    bool available;
    uint32_t frame;
    uint64_t epoch;
    const char* reason;
};

// Frame只保存分项CPU状态，PixelInputs的强引用只活在消费scope。
struct Frame;
struct PixelInputs;
PixelInputs CapturePixelInputs(ID3D11DeviceContext* context, Frame& frame);

// 绑定对象构造显式绑定，析构恢复每个被改动槽位。
class PixelBindings;

// 资源解析只读描述，所有调用者使用同一结果决定格式与预算。
DepthSnapshotPlan DescribeDepthSnapshot(
    const D3D11_TEXTURE2D_DESC& texture,
    const D3D11_SHADER_RESOURCE_VIEW_DESC& view);
```

生产实现须为公开API添加Doxygen；状态原因使用稳定技术token，面板自然语言用T/TKEY。值包不能仅携带可被随意改写的裸指针并声称“已冻结”。

## 4. 可判定验收标准

- **AC-1 环境等价：** DALCMode0–3、IBL关闭／缺输入／合法全黑、室内外、probe可见度0／部分／1，与现有独立oracle一致；已有L3a回归不退化。
- **AC-2 方向等价：** Linear Lighting开／关、方向阴影有／无、强度0／1符合现有数值合同；相机移动不引入球形法线或坐标漂移。
- **AC-3 点光独立：** 点光和阴影分别缺失时，只有对应项降级；不移除普通灯，不影响环境／方向项，旧slot结果不复用。
- **AC-4 格式端到端：** R16_TYPELESS＋R16_UNORM与R32_TYPELESS＋R32_FLOAT均经过真实Snapshot GPU复制和采样；篡改原图后私有副本仍保持捕获数据。
- **AC-5 规格切换：** 同宽高R16↔R32、view范围与设备变化触发正确重建；预算按2／4字节计算，等于32 MiB可用、超过拒绝；分配始终单份。
- **AC-6 错误配对：** 不兼容SRV格式、越界view、异常sample／mip、资源创建失败和过期epoch均明确拒绝；无D3D debug layer新错误或warning。
- **AC-7 时序：** 同帧新epoch、下一帧、源代次重置、灯重排／slice冲突不接受旧发布；已有真实Runtime提取回归通过。
- **AC-8 合成不变：** Lit=0、Emissive、alpha、雾、三混合模式及sorted-slot结果与迁移前一致。
- **AC-9 槽位隔离：** 像素和compute绑定不依赖任意残留状态；scope结束及异常退出均恢复被修改槽位，强引用无泄漏。
- **AC-10 交付：** 正式C++构建通过；所有FXC退出项为0（既有告警如实记录）；提取真实运行时include handler的D3DCompileFromFile门禁及编译失败生命周期回归通过；全回归通过；prepare／完整AIO后，新include和DLL／翻译均核对进入独立ZIP。实机由用户执行，离线通过不代表L3b已验收。

## 5. 分步迁移计划

### Task 1：统一深度资源能力和快照执行

**Files:** 新增 `ParticleLightingResources.h`；修改AtlasSnapshot与RuntimeImplementation；测试 `l3b_atlas_snapshot_probe.cpp`、`l3b_runtime_diagnostics_probe.cpp`及对应runner。

**Consumes:** 原D3D纹理／SRV描述、独立frame／epoch、现有32 MiB上限。

**Produces:** `DescribeDepthSnapshot`返回的唯一格式／字节／合法性计划；Atlas执行同格式CopyResource并按格式重建。

- [x] 先为现有Capture加入R16真实资源用例，运行得到“合法R16被拒”的行为红灯，不将缺符号或编译失败当红灯。
- [x] 建立格式族表，返回源格式、SRV格式、bytesPerTexel和拒绝reason；使用64位安全乘法，尺寸受D3D11上限约束。
- [x] Begin与Capture使用同一计划；删除固定R32创建及固定4字节预算；分配键含纹理／view格式。
- [x] WARP验证R16／R32私有复制内容与可采样性、源改写隔离、同尺寸格式切换、预算边界与错误配对；运行原Runtime／Atlas／冻结消费／Hook回归。
- [x] 审查无归属门禁放宽、无额外生产读回／复制、无双份分配。

### Task 2：拆分GPU环境、方向与材质合成

**Files:** 新增三个Particle光照include；修改 `ParticleLighting.hlsli`；必要时修改实际include提取的probe／runner以找到依赖，不改变旧期望公式。

**Consumes:** 原ParticleLightingTerms、共享CS shader helper、现有PS入口参数。

**Produces:** 独立环境／方向求值函数和唯一材质合成实现；原Gather／LightingFactor／ApplyLighting入口兼容。

- [x] 先运行现有生产HLSL数值回归记录迁移前基线；新增独立混合项oracle用例，必要时通过离线临时变体证明重复IBL遮蔽／阴影误乘会失败。
- [x] 将环境读取、IBL替换与probe处理移入环境模块；方向色／阴影移入方向模块；Terms及factor／material函数移入合成模块。
- [x] 原ParticleLighting.hlsli只保留依赖include和薄Gather编排，避免调用循环、重复声明和跨模块隐藏全局写入。
- [x] 对比原数值oracle及已运行的PS变体；完整26项FXC门禁留Task4，确认没有新stage、没有新每粒子数据和采样位置变化。
- [x] 审查材质只修改RGB、遮蔽不重复、线性照明归一化仍为运行期规则；故障注入必须同时匹配数值退出码和失败摘要，基础设施错误不得算作捕获。

### Task 3：统一CPU来源适配、消费状态及绑定

**Files:** 新增 `ParticleLightingFrame.h`、`ParticleLightingSources.h/.cpp`；修改 `GPUParticles.cpp/.h`和`GPUParticlesPointLighting.h`；新增真实合同／绑定回归及runner，接入统一全回归入口。

**Consumes:** 现有IBL生产者API、Skylighting view、方向阴影发布接口、LLF publication、局部冻结消费结果。

**Produces:** 分项TermState、消费阶段PixelInputs与RAII PixelBindings；主Draw只编排，不直接解读各生产者就绪规则。

- [x] 先用现有IBLAvailability和ShadowAvailability行为建立来源状态用例；测试各项独立失败、合法黑IBL、过期点光输入和绑定恢复。
- [x] 在纯合同头定义分项状态／frame快照；保持IBL的源代次规则与点光同帧epoch规则，不套统一“所有生产者必须本帧更新”的错误约束。
- [x] 将PS资源捕获、就绪判断和保存恢复移入适配模块；只从已声明的生产者接口读取资源，保留明确发布的方向图入口。
- [x] 点光执行器使用统一分项状态记录成功／降级结果，保留二维Dispatch、buffer上传失败隔离和null-result选择零的合同。
- [x] 主Draw从输入包取得方向阴影强度；面板展示实际使用的分项状态，不在DrawSettings重新推断生产者状态。
- [x] 运行真实WARP槽位保存／绑定／恢复、异常退出及来源合同测试；运行L3a、L3b与材质既有回归。

### Task 4：整合与交付

**Files:** `tools/gpuparticles-regression`入口、已有shader校验／打包脚本、设计索引和问题记录；不清理既有addon。

- [x] 独立审查三项任务的接口、依赖方向、状态有效期、错误隔离和真实测试覆盖；修正阻断项。
- [x] 串行执行 `tools/gpuparticles-regression/run_all_regressions.ps1`，确认 `ALL_REGRESSIONS_FAILED=0`。
- [x] 执行 `tools/cs-build-task.bat`，确认 `TASK_BUILD_EXIT=0`。
- [x] 执行 `tools/cs-check-shaders.bat`并读取根 `_shader-check.log`全部退出项；执行prepare及完整AIO；运行i18n extract／sort检查和 `git diff --check`。
- [x] ZIP保留既有增量包所需基础文件，并从最终源／aio补齐本轮新增shader include。逐项解压流SHA256对比aio，不只检查文件数量。
- [x] 记录实际证据与剩余实机边界；提供用户原场景复测步骤。每个已完成任务同步checkbox，不使用旧二进制结果冒充本轮门禁。

## 6. 设计自查

- 范围覆盖所有已确认的粒子受光来源，但未扩到CS共享服务或新图形功能。
- 环境／方向／点光具有不同的生产有效性合同，共用分项状态展示，不以统一frame比较替代来源证明。
- 资源解析与执行分开；复制格式、字节预算与重建键来自同一计划，消费者不增加格式判断。
- 首批格式有真实源描述与GPU回归目标，未知格式不猜测；投影语义不由纹理格式推断。
- 旧公共HLSL入口和现有求值阶段保持，避免接口迁移同时改变视觉／性能算法。
- 实施期间不提交；“文档先行”不等于代码已完成，最终进度以任务checkbox和对应问题记录中的门禁证据为准。
