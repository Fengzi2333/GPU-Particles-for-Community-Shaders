# 统一粒子材质输入：修订与迁移计划

> 状态：2026-11-03 **1-15-1统一材质迁移与离线门禁完成，实机仍待用户验收**。发光颜色显式来源与BaseColor回退已接入唯一材质流程；本次证据见[迁移结果](#8-本次迁移结果与检查边界)，1-15-0的历史记录不代替新合同验收。

**Goal:** 统一材质结构与生产求值流程，输入采用“有效贴图，否则emitter保底”，保留颜色来源显式切换及旧emitter的可观察行为。

**Architecture:** 加载层将旧键、单DDS的RGB/A、程序化覆盖及旧发光语义转换成统一的属性来源描述；shader只解析属性来源并执行同一个材质合成。删除Legacy/Independent完整材质分支和Material.Mode配置，不把兼容逻辑简单改名后继续留在第二套求值器中。

**Tech Stack:** C++23、D3D11、HLSL SM5、DirectXTex解码、现有PowerShell/C++/WARP回归。

## 1. 全局约束

- 唯一工作目录为 `D:\Documents\SSEMod\NewMod\`；不部署、不启动游戏、不改extern、MO2或docs/reference。
- 保留所有既有未提交改动与文件行尾，不提交/推送。
- 新合同以[材质定义](./particle-material-inputs.md)为准。贴图有效时保底常量不参与该输入；黑色/零值采样不等于输入缺失。
- 颜色来源保留现有UseTextureColor显式开关和全局作用域；Emitter来源保留emitter颜色/曲线的便利，Texture来源采用贴图或颜色保底。该开关不选择整套材质模型。
- 常量或曲线、贴图、程序化覆盖、颜色引用是输入来源，不是多个完整材质系统。用途纹理池可以保留，不需要为了统一求值强迫所有数据塞进同一张图。
- 发光色有独立的逐emitter `EmissionColorSource = Emitter | Texture`，默认Emitter。Emitter选择显式EmissionColor否则BaseColor；Texture选择有效EmissionTexture，否则显式EmissionColor，否则BaseColor。未配置与显式黑色必须区分，BaseColor取受光/覆盖/雾之前的解析值。
- 生命周期、Lit、显式EmissionStrength与观察淡出仍为独立后续运算，不能以这些乘法为理由恢复“保底×贴图”。EmissionStrength缺省0，未配置时才可适配旧Emissive，显式0必须保留。
- ParticleData保持64B，无新增逐帧读回/UAV诊断；C++/HLSL布局同步、逐字段断言，新增槽位RAII恢复。
- L4以半透明遮光为目标；本迁移不接未经确认的阴影写入，不实现VDB/Volume空壳。

## 2. Task 1：先改输入合同与回归

**涉及文件：** `GPUParticlesMaterial.h`、`MaterialInputs.hlsli`，`tools/gpuparticles-regression/material_inputs*` 与相应runner。

- [x] 建立选择语义反例：Opacity保底0.3、图R=0.5，期望0.5；图有效时改保底不改变结果；图缺失/失败时回0.3；有效零图不回退。
- [x] BaseColor、OpticalDepth分别验证贴图/保底选择；EmissionColorSource的Emitter/Texture两路及三级回退独立验证，EmissionStrength作为独立强度继续作用。
- [x] 验证EmissionColor未配置、空值、非法值、显式黑色的差异，以及有效黑色发光图、未启用但存在的发光图、坏图告警回退、BaseColor变化和Lit变化；不能将缺省白色误当作者明确输入。
- [x] 用当前1-15-0观察预期失败，再修改生产helper；预期独立书写，不能调用生产helper自证。
- [x] 数据定义移除Mode；输入保底、来源/通道、有效性与运行时索引明确分离。非法值/路径逐字段处理。
- [x] 解析回归同时在Windows头先包含的环境编译，防止函数名与RGB等系统宏冲突；颜色曲线识别与实际加载复用相同合法性规则。混合合法Color1与NaN/Inf Color0时逐字段告警/保底，不能只检查“是否有任一合法曲线键”而继续上传非法值。

## 3. Task 2：加载适配与颜色来源

**涉及文件：** `GPUParticles.h/.cpp`、材质资源准备helper、默认emitter INI，必要的统一输入描述。

- [x] 把旧Texture的RGB/A映射成统一颜色/覆盖来源，保留旧预乘过滤的边缘行为；不能直接将旧预乘RGB当直色。
- [x] 新输入按属性独立覆盖：对应新Texture键未提供时继承旧通道绑定，显式空键解绑，非法/失败的新图告警回该属性保底而不再借旧图。只写Opacity常量只改变保底，不解绑有效旧覆盖；强制常量需写空OpacityTexture。默认INI新贴图示例注释掉，未配置新覆盖时保留旧径向兜底。
- [x] 未配置RGB曲线时emitter颜色取BaseColor常量；明确配置Color0..3/旧两点RGB时取曲线并保留旧粒子RGB调制，不与BaseColor叠乘。
- [x] UseTextureColor关闭时采用emitter颜色；开启时有效颜色图直接供值，无图/失败回emitter颜色。alpha、遮光、发光输入不受开关误改。
- [x] 将旧无贴图径向覆盖绑定为程序化覆盖来源；旧Emissive绑定为“发光颜色缺省回退所选BaseColor＋独立强度”，进入同一合成式。
- [x] 解析发光色来源与EmissionColor有效配置标记；按属性覆盖旧输入，默认INI不要写入默认白EmissionColor而阻断BaseColor回退。新强度显式0不被旧Emissive覆盖。
- [x] 旧Material.Mode识别为废弃配置并告警，不再驱动GPU完整材质分支；新默认INI移除此字段，说明本次语义变化。
- [x] 缺失、坏图、重载、资源创建失败均按输入保底，检查索引清空与世代；无效资源不得冒充有效黑图。

## 4. Task 3：合并生产求值与诊断

**涉及文件：** `GPUParticles.hlsli`、`RenderPS.hlsl`、材质helper、上传与绑定代码、材质诊断回归。

- [x] 移除完整Legacy/Independent分支及模式字段，统一获得C/A/τ/发光输入，再执行同一合成。
- [x] 颜色来源选择只发生在颜色输入，不能变成两套光照、淡出或材质合成流程。
- [x] 保留 `rgb=(C*lighting+E)*coverage`、`coverage=A*a_life`；颜色图不预乘源A，统一合成时只预乘一次。
- [x] τ_ref与τ_live分离，生命周期消散按合同作用；不混入soft/near/fog，不宣称已完成L4场景投影。
- [x] 诊断按统一输入/阶段建立独立预期，删除“Independent一律不适用”的模式判断；仅在具体来源确实未覆盖时明确提示边界。
- [x] 保持272B或调整后的真实结构与反射/offset断言一致；不为了保留旧模式强留DepthMode.y的模式职责。若布局变更，检查全部GPU消费者及变体。

## 5. Task 4：重新验收与产物同步

- [x] 更新CPU、helper WARP、纹理准备、真实生产PS离屏测试；同帧混合旧/新配置只应产生不同输入绑定，不是不同材质系统。
- [x] 覆盖Emitter/Texture颜色切换、常量与曲线、共享贴图多颜色、有效零值、坏图保底、旧Emissive/覆盖兼容和新字段逐项优先。
- [x] 运行完整粒子回归与主构建，读取TASK_BUILD_EXIT；shader脚本读取所有*_EXIT，不能仅看脚本退出码。
- [x] prepare和AIO构建后核对DLL、shader、feature版本、默认INI哈希；不部署游戏。
- [x] 新语义不是1-15-0已通过行为的重述；实施时更新feature版本与交付说明，旧源码快照不得覆盖为“已修订版本”。
- [ ] 用户实机检查颜色切换、共享贴图不同emitter颜色、无图/坏图保底、重载，以及既有L3受光/排序；agent不代跑。**此项未执行，待用户回报。**

## 6. 历史实现与证据（不是新合同验收）

2026-11-03早先的1-15-0实现使用Legacy/Independent双分支与常量×贴图，已被当前设计纠正。以下记录仅证明**旧实现当时**的状态，不因文档修订自动作废为故障，也不能当作新语义的通过证据：

- 旧实现新增 `GPUParticlesMaterial{,Texture,Bindings}.h` 与 `MaterialInputs.hlsli`，render-data从208B增至272B，新增PS槽t20..t23；ParticleData未扩张。
- 当时TASK_BUILD_EXIT=0、26项shader退出值为0、21组回归进程退出0；有既有Fog/Emit X4000警告。
- 当时新增CPU26项、helper WARP163项、纹理准备18项、真实RenderPS离屏89项均通过；错误emitter索引故障注入触发32项失败。
- 离屏测试用测试VS与手工D3D绑定，未覆盖生产VS或游戏装载/重载/设备重建；其Lit为0，不替代L3实机验收。
- 当时prepare/AIO构建通过，6项产物SHA-256一致，未部署。旧快照 `CommunityShaders/build/ALL/material-inputs-delivery/material-inputs-source-1-15-0.zip` 保持历史内容，本轮不重打包。

## 7. L4后续门槛

半透明场景投影需要深度相关透射，不是一张每光线总alpha图。详见[L4设计](./l4-translucent-shadowing.md)。统一输入完成后，仍须收口Billboard光向形态近似、透射资源预算、早期更新帧序与场景/粒子消费合同；不能把材质数据迁移完成宣称为L4已实现。

## 8. 本次迁移结果与检查边界

- 实现版本1-15-1：Mode不再决定运行时材质流程，只作废弃告警。常量/贴图选择、BaseColor显式来源、EmissionColorSource及三级回退已进入同一个生产合成式。
- `EmitterRenderData`仍为272B；偏移240字段改为`materialParams`，x为τ_ref、y为来源位（1颜色曲线、2显式发光色、4发光贴图来源、8旧预乘RGB解码、16旧A、32径向覆盖），不是材质模式。ParticleData仍为64B，PS槽t20..t23及s1不变。
- 未覆盖的旧RGB/A配对继续使用原预乘过滤；新Opacity输入覆盖旧A时，继承的旧RGB从源DDS另行准备直色，避免A=0区域丢色。坏新图使用对应输入的fallback，不偷偷借旧图。
- CPU解析/适配88项、helper WARP741项、真实生产PS离屏233项、纹理准备18项检查全部通过。宏冲突回归先包含Windows.h并保留系统RGB宏可调用；实际颜色曲线加载和识别共用严格有限0..255解析，混合合法/NaN键逐字段告警保底。
- 真实PS使用测试VS，反射核对272B及全部字段偏移，覆盖旧/新来源混用、独立颜色选择、黑值、常量/图互斥、三级发光回退及微弱alpha过滤能量；构建副本的合成错误注入能触发失败并使阶段诊断由绿转红。
- 阶段诊断从解析后输入开始，明确关闭场景受光/自发光，不用于证明来源选择正确；来源由CPU与真实PS回归另测。UI/en已同步为resolved input/coverage，不再误称原始DDS采样。i18n提取检查、孤立键检查和全部语言排序检查通过。
- 主构建`TASK_BUILD_EXIT=0`；shader日志26个`*_EXIT=0`，无非零退出项，仍有既有Fog/Emit X4000警告，不宣称shader零诊断。完整21组runner通过，`ALL_REGRESSIONS_FAILED=0`。
- `PREPARE_SHADERS_EXIT=0`、`AIO_BUILD_EXIT=0`；DLL、新材质helper、共享布局、RenderPS、feature版本、默认emitter INI和en.json共7项SHA-256与对应来源一致。产物仅在工作区`CommunityShaders/build/ALL/aio/`，没有部署到MO2/游戏。
- 可查日志：`CommunityShaders/build/ALL/material-unified-build.log`、`material-inputs-unified-regressions.log`、`material-unified-prepare.log`、`material-unified-aio.log`，以及`tools/gpuparticles-regression/logs/`中的单项日志。
- 独立审查发现的宏环境/非法曲线缺口已修复并复查；旧Mode/双分支规则已删除，不以旧1-15-0测试数字冒充新证据。1-15-0快照保留为历史，不覆盖。
- **未覆盖：** 实际生产VS执行、真实游戏INI重载/设备重建、完整blend/受光/淡出画面仍需用户实机。离屏PS测试不能代替这些检查，L4场景投影仍未实现。

