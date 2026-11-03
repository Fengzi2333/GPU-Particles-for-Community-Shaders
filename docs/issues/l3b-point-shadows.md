# L3b：点光受光正常但局部阴影记录为零

> 状态：2026-11-03 用户实机确认粒子正确接受光源投射阴影和环境阴影，无急需解决的性能问题，并明确要求 L3b 落档；当前已测环境验收完成。历史故障与修复过程保留，最终结论见[实机验收记录](#12-实机验收2026-11-03)。设计合同见 [L3b 点光](../design/l3b-point-lighting.md)。

## 1. 用户实测

使用 L3b 1-14-0 增量测试包后的反馈：

- 场景存在能投影的局部光源，但面板 `shadow records=0`。
- 粒子可正常被有色光照亮，与 IBL／自发光共存。
- 粒子仍接收既有环境／方向光阴影，但不接收局部点光投射的阴影。
- 移动未发现漂移；房间试用未发现异常。
- 未发现随 `Point lights` 数量相关的帧数变化。这是本次目视观察，不扩称量化性能结论。

本轮没有收到运行版本／是否 VR、具体灯类型与拒绝条件计数，不能据此认定所有场景均已覆盖。

## 2. 术语与验收边界

- **粒子投射阴影**：粒子挡光，在环境上留下阴影；属于 L4，不是本轮目标。
- **粒子接收方向光阴影**：已存在的路径，不能作为点光阴影成功的证据。
- **粒子接收局部光阴影**：遮挡物阻断火把等局部光后，按粒子自身世界位置计算是否被挡；属于 L3b，当前实机失败。

原版投影光也必须纳入接收范围。生产代码读取引擎 `BSShadowLight` 与 `kSHADOWMAPS`，没有按“CS 新增／原版”来源分类；因此不能把零记录解释成设计上只支持 CS 阴影。

## 3. 当前证据与未知项

`LightLimitFixParticleLighting.h` 的路径为 EarlyPrepass 遍历 activeShadowLights → 检查源 SRV → MakeShadow 描述符校验 → 重复切片失效 → GetParticleShadows 按最终光表身份和本帧资源重新校验 → compute 消费。任何一层拒绝都会安全降级为无局部阴影，点光颜色仍然存在。

已有 `l3b_state_probe.cpp` 主要检查 publication／ownership 的纯数据合同；GPU probe 使用构造的有效记录验证采样。它们没有证明真实引擎描述符会通过完整 MakeShadow，也没有证明捕获阶段存在该灯。之前离线门禁通过不构成这条真实生产链的闭环。

首次排查时尚未确定现场拒绝条件；2026-11-02 诊断截图已确认下面两道失败。仍不能直接放松 isEnabled、viewport、切片、矩阵或帧校验，也不能改采样公式后把记录非零当成阴影正确。

只读历史参考的 `ShadowCasterManager.cpp:735–763` 明确记载过“引擎源 SRV 使用非 array view，但底层纹理是 array”，并用 `GetResource → QueryInterface(ID3D11Texture2D) → GetDesc` 读取真实 ArraySize。当前 DescribeShadow 则要求源 view 必须为 `TEXTURE2DARRAY`。若现场也如此，这一维度门禁就足以让捕获和消费全部提前退出；但历史分支记录不能替代当前 fork 实机描述，因此先通过诊断读取真实 ViewDimension 与底层 ArraySize，未提前修改接纳规则。

另已核对 NiRect 的左右上下字段与 GetWidth／GetHeight，尚无字段次序误读证据；也没有足够证据说明应把 activeShadowLights 改成 accumulated 数组。后者有物理槽、双抛物面跨槽及逻辑 size 不更新的历史约束，不能直接 range-for。

### 3.1 实机诊断截图：两盏光在不同阶段失败（2026-11-02）

截图来源：工作区 `Temp/debug capture/Skyrim Special Edition 2026_11_2 10_22_16.png`，与用户文字回报对照。

- SE；Point lights=18、shadow records=0；capture／consume 均为 frame 10614，面板 current=10615。两阶段各调用一次，显示晚一帧不等于捕获跨帧失效。
- Active shadow entries=2、captured=1、duplicate-invalidated=0；consumer shadow lights=2、accepted=0。
- 原因：capture `PartSlice=1`；consume `DescriptorTarget=1`、`IdentityMissing=1`、`RevalidationRejected=1`；另 16 个普通灯为 IdentityNotShadow。
- 捕获失败光 A（地址尾 `0F00`）：D/P/F=0/1/0、mapCount=2、descriptors=2，failedPart=1；两个描述符 target=4（kSHADOWMAPS），index 分别为 1、0。当前 MakeShadow 要求两个 index 相同，明确在此拒绝。不能据此直接断定实际影图用了两张 slice，第二字段也可能是非权威或陈旧数据。
- 消费失败是另一盏光 B（地址尾 `1600`）：已捕获成功，消费复验时两个描述符 target=4294967295，即 `kNONE`，index 均为 0，enabled 仍为 1；上下半张 port 分别为 `(0,1024,1024,512)`、`(0,1024,512,0)`。当前重新读取 renderTarget 的校验明确在此拒绝。说明 descriptor 不是可以跨两阶段假定不变的权威快照，但仍需核实何时回收及影图内容是否被复用。
- 两阶段源 view 均为 dimension=5（Texture2DArray）、first=0、count=8，底层为 1024×1024、ArraySize=8、mip=1、samples=1。因此此前“非 array SRV”假设在本次现场已被排除，不能据历史注释修这个不存在的现场问题。

当前 Utility 的 DPB 分支只用上传的 `EndSplitDistances.x` 作为采样 slice，不按 descriptor 数组逐半球读取 shadowmapIndex。下一步必须核实其实际生产参数／资源绑定，解决捕获归属与消费生命周期；不能只把两个拒绝条件删掉。

### 3.2 只读时序调查与下一步采证

历史 SCM 会主动统一所有 descriptor 的 index（导出参考 `ShadowCasterManager.cpp:1681–1699`、`:2766–2792`），因此其“两个半球同 slot”不能直接当原版 descriptor 字段不变式。其他历史统计又按 omni 两 slice 计数，材料内部有冲突；未找到原版 RenderCascade／ReturnShadowmaps 函数体，不能据此判定第二 index 的 0 是陈旧值还是实际图层。

历史逐图 hook 的 SE 地址和未知首参不直接移植。当前 fork 的 `src/FrameAnnotations.cpp:145–169`、`:932–937` 已 hook 局部光 Render，拥有明确灯指针，可复用而无需二次覆盖同一 vtable 槽。已开始实现一次性、固定上限的写图元数据采证：在此灯 Render scope 内记录实际 draw 的 DSV 资源／slice／viewport，并和 Render 入口／出口、EarlyPrepass、消费阶段的描述符快照关联。仅在用户触发的一次采集期间查询，不常驻查询每个 draw，不复制影图、不读回 GPU，也不改变现有阴影接纳规则。完成构建与回归前不作为可用新包交付。

实施前另核实 `FrameAnnotations::OnPostPostLoad()` 在 `frameAnnotations=false` 时直接返回：现有局部 Render wrappers 不是默认安装。采证接入需只把两条局部 Render hook 注册移到此开关判断之前，并移除其原位置注册，不能重复覆盖同槽，也不能无条件启用整套 frame annotations。首轮实现子任务因缺少技能加载工具停在只读调查，没有修改代码；父会话已提供确切技能文件路径后继续，不能把该任务的 succeeded 状态当作代码完成。

### 3.3 实际写图事件确认两项接纳假设错误（2026-11-02）

截图位于工作区 `Temp/debug capture/`，文件时间 11:05:40、11:05:54、11:06:03。一次性 trace 已完成：frame=7062、events=13/64、truncated=0。该冻结帧与截图下方实时诊断的后续帧号不同，不能混为同一次观测。

- 光 EB00 的上／下半球 Draw 绑定同一资源 `…25F3B0`、DSV first=0/count=1，viewport 分别为 y=0／512、宽1024／高512；实际是单 slice 的上下半张。
- 光 DD00 的两半球同样绑定该资源，但实际 DSV first=1/count=1；即使第二半球已在 Draw，其 Descriptor[1].index 仍为0，而 Descriptor[0].index=1。因此至少在这次 SE 1.5.97 现场，第二描述符 index 不代表实际 DSV slice，不能用于“两个字段必须相等”的接纳条件。
- 两光 RenderExit 与 EarlyPrepass 的 target 均为4（kSHADOWMAPS），Consume 时均变为 `kNONE`。因此将消费时 live descriptor 的 target 不变作为本帧捕获有效性的要求，会拒绝已实际生成的阴影。
- 这次证据定位了原 PartSlice／DescriptorTarget 误拒绝，不能单独证明主 producer 返回之后影图内容绝不会被其他操作复用，也没有证明具体是谁写入 kNONE。

用户已授权按定位结果尝试修复。候选为写图阶段获取实际资源／slice 归属，保存本帧不可变映射和变换，并用私有 GPU 影图快照隔离后续复用；不再从消费时 live descriptor 重新决定有效性。当前 1024×1024×8、32位影图的完整副本占32 MiB，另有必要时每帧一次 GPU 内复制；不引入CPU回读。此额外预算独立于此前16 MB粒子结果缓冲；用户于2026-11-02确认“预算可接受，实现新方案给我测试”，现已授权实施。只读设计审查支持有条件的单数组快照方案：主 producer 返回并解绑 OM 后、其他 feature 写入前复制；用独立生产 epoch（不能只用 frameCount）关联真实 DSV 资源／mip／slice、灯身份与两半覆盖，生产证据不依赖一次性诊断 Arm。复制前校验全部 D3D 资源兼容条件，因为 CopyResource 返回 void，不能把未抛异常当成功。目标快照 SRV 写入前应解除绑定；消费者使用冻结记录和自有 SRV，不再复读 live descriptor。

同一 slice 在复制前若被其他灯／clear 重用，整数组复制无法恢复早先内容；要识别冲突并明确降级，不能声称解决所有复用情况。图中两灯分别写slice0/1，未显示这类冲突。生产每draw采集不能照搬一次性诊断的重复QI/GetDesc开销：须缓存不可变view元数据；省略OM／RS getters需另补setter／ClearState等失效覆盖，不能虚构现成hook。审查未运行真实GPU复制、未验证矩阵视觉效果或AE/VR，性能仍需实测。预算已确认，生产／测试实现进行中；需要红绿回归、独立复审与最终门禁后交付，不把方案授权视作代码完成或实机修复成功。

## 4. 排查处置

先补充固定大小的 CPU 侧分阶段计数与失败样本，区分：

1. EarlyPrepass 是否执行、候选局部光是否存在。
2. 阴影 SRV／资源描述与 MakeShadow 的具体拒绝原因。
3. 重复切片失效、光表身份对不上、帧／资源变化或消费时描述符变化。
4. 最终有效 record 数。

仅观察现有 CPU 元数据，不新增每帧 GPU 回读、PS UAV 诊断或逐帧日志；不改变原接纳条件和原 LLF 灯表。下一次用户实机回报应先提供面板计数和首个失败描述符，再据证据修复根因。

本次不操作 MO2、部署、游戏启动或范围外日志。用户原始实机结果保留，诊断包不标记为阴影修复包。

## 5. 诊断接入检查（2026-11-02）

新增面板 `Local shadow diagnostics` 与可展开的 `Local shadow diagnostic details`，展示捕获／消费阶段帧号、候选／成功／接纳数、拒绝原因计数、首个失败样本的原始 SRV 与底层 Texture2D 元数据，以及灯描述符类型／切片／viewport。非 array SRV 不解释其 Texture2DArray union，仍可观察底层纹理 ArraySize；原接纳条件不因诊断而放宽。

初次独立运行诊断回归为 133 项通过。复审发现方向光可能占据首个完整失败样本，遮住真正局部光参数；补充真实生产捕获／消费方法的混合列表回归后，156 项中 2 项失败。已仅调整诊断样本资格：方向光拒绝仍进入计数，但不占局部光的首失败详情，不改变原 gate。重跑输出 `L3B_SHADOW_DIAGNOSTIC_CHECKS=156 FAILURES=0`，独立复审通过。

测试提取生产方法并与冻结的原策略对照，不是当前游戏真实描述符采样。主构建首次被新观察循环的 size_t→BSTArray size_type 警告拦截，已将最多两项的索引改为 uint32_t，不关闭 /WX。新增 14 个 i18n 词条已登记，extract／sort 检查通过。诊断回归已加入统一 L3b runner。

最终主构建 `TASK_BUILD_EXIT=0`；完整 12 组回归 `ALL_REGRESSIONS_FAILED=0`，含新增 156 项诊断检查；26 项 FXC 退出项全零（保留既有 shader 告警）；prepare／完整 AIO 构建退出项均为 0。独立复审通过，i18n extract／sort 通过。19 个粒子 shader、DLL、feature ini、英文翻译与 aio 哈希一致。

诊断包：`CommunityShaders/build/ALL/gpuparticles-l3b-shadow-diagnostics-20261102.zip`，共 26 个 Data 相对路径文件，每项 ZIP 解压流已与最终 aio 做 SHA256 对比。包 SHA256 为 `1B35969DB1B1E87CB78D10261C7BCFA47D2DFA1B92F2DFEDF74DDE684E8F16C9`。仍需 CS 1.9.0 基础数据；feature 版本仍为 1-14-0（本轮没有新增或修改 shader stage）。

原 `gpuparticles-l3b-1-14-0.zip` 不包含此次面板，不能用它采集新计数。新包另名、不覆盖原始故障复现包，也没有清理旧 addon 目录；不是阴影修复版。主构建因新增头文件触发 CMake 重配，自动生成的 dist 包不作为本次诊断交付；只使用上述单独核对的 ZIP。未部署、未启动游戏、未提交或推送。

## 6. 第一轮诊断包采证步骤（已收到截图）

1. 使用本次诊断包后，进入先前能复现的投影局部光场景；保留现有能正常受色的粒子，不需要调整 Lit、Emissive 或换光源。
2. 打开 GPUParticles 面板，展开 `Local shadow diagnostic details`。截取顶部原有 Point lights／shadow records、两行 Local shadow diagnostics／Active shadow entries，以及展开后的非零原因计数。
3. 继续截取 `Capture first failure` 与 `Consume first failure` 的全部内容，包含 View／Texture／Light／Descriptor 行；显示不下时分多张截图即可。无需开启其他 GPU 探针或额外日志。
4. 期望看到当前 capture／consume 帧号持续更新，候选与拒绝分类能解释零记录。若 `ViewDimension` 非零，结合 View 的 dimension／array 与 Texture 的 arraySize 判断视图门禁假设；不要只报最终记录数，也不要把根因未修时仍为零误认为诊断没有生效。

静态本轮不改变受光效果，因此不期待此包直接恢复点光阴影。用户回报实际拒绝原因后再修根因；本轮无 MO2 部署或游戏代跑。

## 7. 一次性写图归属采证（已通过离线门禁，待实机）

新增会话按钮 `Capture next local-shadow write frame`：在下一次主阴影入口开始采集，在下一帧主入口封存。实际 draw 元数据查询仅发生于主 producer 内、且在局部灯 Render 的线程局部 scope 内；主 producer 返回后不再查询 D3D，但保留同帧 EarlyPrepass／Consume 描述符事件。未触发时不查询 DSV／viewport，不创建 GPU 资源、不 Copy／Map、不写逐帧日志。

事件固定上限 64，按灯身份关联 RenderEntry／Draw／RenderExit／EarlyPrepass／Consume；Draw 显示实际 DSV 切片及 viewport，重复状态聚合，超限置 truncated。它不能单独证明跨线程 deferred playback 的身份，也不能解释 shader 自选多层 DSV 的具体输出层；没有 hook ReturnShadowmaps，不能声称直接观察到了该函数的因果。

实现者报告首轮 41 项检查中 21 项红灯；收窄 producer 窗口的补测为 43 项中 1 项红灯。父会话重跑生产 helper 检查：`WRITE_TRACE checks=47 failures=0`，旧 gate 诊断回归仍为 156 项无失败。父会话重新主构建与 i18n 检查通过，包含采证的完整 12 组回归也通过。但独立复审判定暂不通过：Draw 全历史去重会将 A→B→A 改成 A(2次)→B，跨 Render 阶段也可能合并；Consume 事件位于 DescribeShadow gate 后，SRV 被拒绝时缺少阶段证据。已由同一实现者先补反例回归再修：初始 trace 58 项中 11 项失败，真实 Consume 的无效 SRV 测试 159 项中 2 项观测失败；再补截断边界，59 项中 1 项失败。修复后只聚合紧邻且完整同状态 Draw，截断后禁止继续聚合；Consume 观察移到 SRV gate 前，保持 records.assign 异常、原拒绝计数与 neutral 输出。父会话最终串行重跑：trace 59 项、诊断 159 项全绿，完整 12 组回归 `ALL_REGRESSIONS_FAILED=0`；独立复审 PASS。主构建 `TASK_BUILD_EXIT=0`，26 项 FXC 退出项全零（仍有既有告警），prepare 与完整 AIO 构建退出项均为 0，i18n 与 diff 空白检查通过。19 个粒子 shader、DLL／feature ini／英文翻译均与最终 aio 哈希一致。

交付：`CommunityShaders/build/ALL/gpuparticles-l3b-write-trace-20261102.zip`，26 项 ZIP 解压流与 aio 逐条 SHA256 一致，包 SHA256 为 `F4A44E2267BDCF660410B8DBE9904E3852362BF981DD50CDE3937CD48FBDA43B`。独立另名包，原复现包及第一轮诊断包未覆盖，旧 addon 目录未清理；仍需 CS 1.9.0 基础数据。未部署、未启动游戏、未提交／推送。采证默认 Idle，仅用户按钮触发；原 PartSlice／DescriptorTarget 接纳行为未改变，本包不是阴影修复版。

后续实机步骤：在原两盏投影光场景打开 GPUParticles，点击按钮，关闭菜单让游戏实际渲染片刻，再重新打开面板，确认 `status=3`，展开 `Local-shadow write events`，截图摘要与全部事件；重点比较同一灯的 DSV slice／viewport 和 descriptor target／index 的变化。若无事件或 truncated=1，保留摘要，不据残缺列表作最终结论。此轮仍不是阴影修复版。

## 8. 实际修复：独立生产证据与私有影图（2026-11-02）

实际代码已接入，不再只是诊断包：

- `ParticleShadowProduction.h` 按独立 epoch 记录实际 resource／mip／slice 与覆盖。每次主 producer 进入均撤销旧发布；双半球使用实际 DSV 归属，第二描述符 index 不再作为实际 slice 的凭据。
- `Hooks.cpp` 保留原 Draw/probe，增加当前 immediate context 的 Draw、深度 clear、Copy／Update／Resolve 目标及未知 command list 观察。安装不完整时整组生产观察关闭；原插件调用照常。未知写入、冲突或证据不足拒绝受影响记录。
- `ParticleShadowRuntimeImplementation.h` 缓存不可变 DSV 元数据并持有 COM／灯强引用；主阴影返回、OM 解绑后且其他 feature 前，冻结记录并复制一份自有整数组。消费改为 `GetFrozenParticleShadows`，按最终灯表 identity 和精确 frame／epoch 取冻结记录，不再用 live target 判定；旧 GetParticleShadows／PartSlice 诊断仍保留作对照，不是新生产输入。
- `ParticleShadowAtlasSnapshot.h` 严格限制最多32 MiB、一份 DEFAULT texture＋SRV，验证格式／mip／sample／设备／view 范围，重建先释放旧分配，整数组 CopyResource；不引入 CPU 回读。仅内容启用且存在 Lit 粒子时采集／复制，失败不发布旧帧结果。
- 面板新增 `Private shadow snapshot` 的 epoch、frozen records、storage MiB；原捕获计数明确标为 legacy descriptor captures。新消费的 accepted frozen 与 shadow records 才反映修复后接纳数。

验证证据：真实 DSV 构建反例先得到162项中1项失败，修正后全绿；tracker初次38项中14项失败、补充40项中1项失败后40项全绿；真实WARP快照初始39项中18项失败后50项全绿、debug layer零warning/error；Hook真实wrapper初始13项失败，修正后26项行为＋13项安装合同通过。新增真实冻结消费者提取测试为40项通过：描述符变kNONE、第二index为0、source改写、灯表重排及frame／epoch失效均按私有快照和冻结身份处理。上述GPU staging读回只存在于离线probe，不在游戏生产代码。

整合首次主构建被 Candidate 对齐填充警告阻断，已显式布局修正，未关闭 /WX；完整插件已编译成功。独立复审初次通过后又检查了主producer嵌套失效：发现 Freeze 不可再次 End 递减深度，已改为只停止观察，复核 outer/inner1/inner2 序列通过。该次嵌套复核仅静态推演，当时没有动态引擎fixture；后续阶段诊断probe补充了真实Runtime提取后的模拟嵌套调用，不等同于实机嵌套验证。最终完整12组回归 `ALL_REGRESSIONS_FAILED=0`（含诊断162、trace59、production40、WARP快照50、Hook行为26＋安装合同13、冻结消费者40项检查）；复审修正后主构建 `TASK_BUILD_EXIT=0`。26项FXC退出项全零（仍有既有Fog／Emit告警），shader prepare、完整AIO、i18n extract／sort与diff空白检查通过。不把离线结果等同于实机阴影视觉／性能验收。

修复测试包：`CommunityShaders/build/ALL/gpuparticles-l3b-shadow-fix-20261102.zip`，5,301,159字节，SHA256为 `D27D093CF978B83276204DDF9209699AA1A6A6EE4526D70CE1D1E62E24F70B5A`。Release DLL、英文翻译、feature ini和19个粒子shader均与最终aio哈希一致；ZIP共26个Data相对路径文件，解压流逐项SHA256与aio一致。仍需CS 1.9.0基础数据，feature版本保持1-14-0；这是修复测试版，不是前两轮只采证的包。独立另名生成，旧包与旧addon目录未覆盖／清理；未部署、未启动游戏、未提交／推送。

### 8.1 复测重点

无需点击一次性采证按钮。进入原来的两盏投影点光场景，打开 GPUParticles，查看 Private shadow snapshot 的 frozen records、storage 及原 shadow records／accepted frozen。原截图条件下预期出现有效冻结记录（资源规格未变时约32 MiB），而不是仍全零；legacy captures／PartSlice 可能仍反映旧校验，不能用旧诊断是否消失判断新路径。

再观察遮挡物两侧粒子：被局部光遮挡处应减弱该点光贡献，环境光／IBL／自发光不应被一并熄灭。对照“背景有阴影但粒子未被挡”和“粒子被挡但背景明亮”，确认依粒子位置而非背景 ShadowMask。移动视角、进出场景／读档、多个投影灯、Lit=0、三混合模式均检查有无串灯、残影或闪烁；记录相同粒子数／场景的开销变化。

若仍为零，优先回报 Private snapshot 全行、shadow records、accepted frozen 和具体场景；若记录非零但阴影视觉不对，则进入投影／深度公式对照，不再重复排查已修正的live descriptor gate。SE已见布局之外的AE／VR、Context1／其他context写入以及跨线程回放未实机验收，不扩称全环境无风险。复制前slice被复用的历史内容无法恢复，冲突按安全策略降级。

## 9. 私有快照修复版实机仍为零（2026-11-02）

用户回报视觉无变化、accepted frozen=0。截图 `Temp/debug capture/Skyrim Special Edition 2026_11_2 12_55_17.png` 已核对：Point lights=18、shadow records=0（面板顶部同一行）；私有快照epoch=10826、frozen records=0、storage=0.0 MiB；active shadow entries=2、legacy descriptor captures=1、consumer shadow lights=0、accepted frozen=0。capture／consume均frame39188，面板current39189，仍符合已有晚一帧的显示时序，不能仅凭此认定帧失配。

结论只到“没有有效私有快照可供消费”。storage=0不能单独区分尚未调用Capture与Capture创建失败；冻结零记录也不能区分Begin前置拒绝、观察失效、归属证据不足和MakeShadow拒绝。当前消费在进入identity循环前存在多项无原因返回，零候选不能直接解释为场景没有投影灯。本次实机否定了上一版已接通的预期，L3b继续未验收。

用户同意先补阶段退出原因。诊断增量保持现有接纳／失效／复制行为，不改阴影公式、不放宽gate；使用固定大小CPU状态，复用已读取元数据，不增加GPU读回／复制、资源分配或逐帧日志。需要显示生产frame／epoch、hook安装状态、Begin前置结果、观察和失效计数、Freeze／proof／MakeShadow结果、Capture具体拒绝与消费早退原因，防止下一帧Begin把上次完成结果掩盖。实现使用 `ParticleShadowRuntimeDiagnostics.h` 的固定大小值快照，最新Begin与最近完成production／consume分别标识frame／epoch；ReuseMetadata模式仅复用已有getter取得的资料，默认legacy诊断保持。真实Runtime提取探针先出现19项中4项失败，最终25项全绿，覆盖源拒绝、Draw／clear、proof、MakeShadow、Atlas失败、跨帧消费、成功发布、foreign／nesting及getter次数／输出不变。父串行完整12组回归 `ALL_REGRESSIONS_FAILED=0`，含Runtime25、旧诊断162、WARP快照50、冻结消费者40项检查；26项FXC退出项均0，仍保留既有Fog／Emit告警。主插件构建 `TASK_BUILD_EXIT=0`，prepare与完整AIO退出项为0，i18n extract／sort及diff空白检查通过。独立静态复审发现新增HRESULT解释未同步en.json，已重新生成并复核解除，最终无阻断发现；因runtime／atlas此前尚未入Git，审查没有增量前完整副本，不能将静态未发现变化扩称为逐调用全等证明。实机零记录的具体原因仍待新面板回报。

阶段诊断包：`CommunityShaders/build/ALL/gpuparticles-l3b-snapshot-diagnostics-20261102.zip`，5,315,056字节；SHA256为 `28EE883BAC7BDD9B134B361CDEAA51856F0AC0D571562832B9CCA9B54AEF8EE5`。Release DLL、en.json、feature ini及19个粒子shader与最终aio哈希一致；ZIP内26个Data相对路径文件解压流逐项SHA256与aio一致。仍依赖CS 1.9.0基础数据，feature版本保持1-14-0。独立另名，不覆盖旧包／旧addon目录；未部署、未启动游戏、未提交／推送。本包用于判因，不是新一轮已验证的阴影修复。

### 9.1 新阶段诊断的采集步骤

无需点击 `Capture next local-shadow write frame`。使用本轮阶段诊断包后，进入相同两盏投影灯场景，打开GPUParticles面板：

1. 截取顶部Point lights／shadow records、Private shadow snapshot及 `Snapshot pipeline` 摘要。
2. 展开 `Snapshot pipeline diagnostics`，从Latest Begin到Completed consume全部截图，可滚动分图；保留各自frame／epoch、begin／freeze／consume原因token与hook mask。全13项hook安装时mask应为 `0x1FFF`；缺位不代表某一个特定调用已执行。
3. 同时保留first invalidation、观察／目标draw与clear计数、source writes／unknown command lists、proof缺失／无效计数、MakeShadow拒绝原因及首样本、Atlas reason／HRESULT和原图规格。未进入读取阶段的源字段可为零，不能据零字段反推真实资源为零。
4. 本轮未改变受光／阴影接纳策略，视觉仍可能不变；验收目标是零记录时出现可追溯的具体阶段及原因，而非要求本轮阴影立即恢复。若成功路径实际触发，应看到freeze／atlas为 `captured`、consume为 `accepted`，但仍需另验视觉。

## 10. 阶段诊断确认R16资源被固定R32假设拒绝（2026-11-02）

新截图 `Temp/debug capture/Skyrim Special Edition 2026_11_2 14_11_45.png`：frame8918、epoch6160，Begin为source_specification，Freeze为source_view_missing，consume为production_not_ready；hooks=0x1FFF。源纹理1024×1024×8、format=53（R16_TYPELESS）、mip1、sample1、quality0、usage0、bind0x48、cpu0、misc0；SRV dimension5、format56（R16_UNORM）、first0、count8、mip0／1。Atlas为not_called，候选、Draw和proof计数均0。

与实际分支对应：Begin限定R32_TYPELESS而拒绝该合法R16源，尚未保存sourceView和开启观察；后续两项拒绝是连带结果，不是独立根因。Atlas内部同时限定R32源／view、固定创建R32私有纹理且按4字节计算预算，因此不能只删除Begin检查。该R16整数组副本逻辑存储为16 MiB；此前32 MiB是按32位源估算的授权上限，不能继续将当前现场写成R32。新截图只证明当前格式，不证明引擎曾在两轮之间更换格式。

用户要求不要逐点补丁，并选择整个粒子受光架构重分层，涵盖方向光、IBL和点光。已先写入[统一受光架构与迁移计划](../design/particle-lighting-architecture.md)，再实施中央资源能力／格式族计划、分项输入契约和消费适配。当前重构正在进行，尚未重新交付或实机验收；投影模型不在本次架构迁移中盲改。

### 10.1 五层重构分阶段证据

资源底层已集中为 `ParticleLighting::DescribeDepthSnapshot`，Runtime与Atlas共用同一格式族、预算和分配键。R16真实Capture先红51项中1项失败；实现后Atlas81、Runtime33、冻结消费者40、Hook行为26与production40共220项，以及13项Hook注册检查通过。离线probe验证了R16／R32 typed SRV实际GPU采样、源改写隔离、同尺寸双向格式切换、真实R16 Begin→归属观察→Freeze→消费。WARP debug layer未见warning／error，资源创建失败／device removal未动态注入。独立规格／代码质量审查通过，父正式构建 `TASK_BUILD_EXIT=0`。

GPU层已拆为环境、方向与材质合成三个include，旧入口只编排；原三变体结果digest不变。L3a两组各84例及新增混合项断言通过，七项原mutation与三项新mutation均能触发数值失败。独立审查发现旧runner把任何非零退出视为caught，真实缺失shader的host退出1也被误接纳；已改为lighting要求退出2＋精确MISMATCH摘要，L3a要求退出1＋唯一非零失败摘要且无ERROR。六个负对照被拒绝，十项mutation在严格gate下重新通过，并逐模块校验finally恢复后的原字节哈希；复审无剩余阻断。未跟踪L3a旧测试的基线来自实现者改动前完整工具read文本恢复，不冒称改动前字节快照或Git历史；相对该文本的旧oracle差异已核对未放宽。

CPU层已接入实际Draw、point执行和EmitterRenderData上传：Frame只保存分项CPU verdict，PixelInputs只在PS消费scope持强引用，PixelBindings显式绑定并恢复3个CB和7个SRV（含null）；IBL仍调用原权威API，不伪造未导出的epoch。新增Frame20、Sources155、point11、material16共202项检查通过；禁用析构恢复的离线负控检出59项失败，WARP debug warning／error为0。缺核心常量本次有效Lit=0，配置、Emissive与alpha不变。Task3独立规格与质量审查通过。

首次正式构建在CMake重生成后未见新适配器TU进入编译，链接缺三个外部符号；重新调用生成后的项目，明确编译ParticleLightingSources.cpp后链接成功，`TASK_BUILD_EXIT=0`，期间未修改生产源码。额外旧IBL runner因既有host源 `ibl_lighting_probe.cpp` 缺失未运行，不恢复用户文件；真实L3a与生产者就绪合同的既有覆盖已通过。最终完整16组回归 `ALL_REGRESSIONS_FAILED=0`；其中新增CPU合同／来源绑定／点光执行／材质202项，以及Atlas81、Runtime33等既有定向检查均通过。全部26项FXC退出值0，仍有既有Fog／Emit X4000告警；prepare、完整AIO、i18n extract／sort与diff空白检查通过。最终独立跨层审查PASS，未发现可确认新增must-fix，且只读核对了最终回归／AIO日志及新include、DLL哈希；没有将语法检查或agent报告当正式构建。以上仍不宣称局部阴影已实机恢复。

### 10.2 重构增量包与复测

> 此首个重构包已实机确认严重卡顿且粒子缺失，仅保留故障复现，不再建议使用；已由[运行时编译回归修复包](#11-运行时编译回归)替代。

交付包：`CommunityShaders/build/ALL/gpuparticles-lighting-architecture-20261102.zip`，5,306,019字节，SHA256为 `6559183264E4F8530AA241D10924036DFC060432638734A7806B76C5F0F6F58F`。

本包保留原增量依赖文件并补齐三个新光照include，共29个Data相对路径文件。22个粒子shader／include、feature ini、英文翻译和Release DLL均与最终aio哈希一致；29项ZIP解压流逐项SHA256与aio一致。仍需CS 1.9.0基础数据；本轮没有新增stage或define，feature版本仍1-14-0。没有覆盖旧包／旧addon目录，没有部署、启动游戏或提交／推送。

用户复测步骤：

1. 使用本次完整增量ZIP，不只替换DLL；新include是实际依赖。回到相同两盏投影局部光场景，无需点一次性采证按钮。
2. 截取Point lights／shadow records、Private shadow snapshot和Snapshot pipeline摘要。当前1024×1024×8的R16规格下，若生产归属和冻结均通过，预期storage为16 MiB、frozen records与accepted frozen非零、freeze／atlas为captured、consume为accepted；这不是对记录数恰好等于2的强制承诺。若仍为零，保留展开后的整套阶段原因，不再次猜格式。
3. 展开新增 `Last consumed lighting inputs`，记录Shared context、SH ambient、Diffuse IBL、Sky visibility、Directional light／shadow、Point lighting、Local shadows的frame／epoch／reason。epoch0表示该来源未导出代次，不等于过期；各行是输入可用性，不表示SH和IBL被相加。
4. 对照原已验收场景检查IBL四模式／开关、方向光与阴影、Lit=0、Emissive及三混合模式；不应因职责拆分改变原效果。移动视角和切换场景后不应串灯或出现上一帧残影。
5. 在局部光遮挡物两侧观察粒子自身遮挡，IBL／方向光／自发光不应被局部阴影一起熄灭。若记录已非零而位置／形状错误，转入投影模型对照，不重复修改资源格式或删除安全门禁；记录相同粒子数／场景的性能变化。

尚未完整动态验证：OOM／纹理创建HRESULT失败／device removal、任意RTV/UAV与SRV冲突组合、AE／VR、完整游戏引擎生产时序和视觉／性能。旧IBL额外runner缺已有host源的限制保留；主16组门禁包含实际L3a数值与就绪合同，不以缺失文件当通过。

## 11. 运行时编译回归

用户反馈重构包约2.7fps、粒子消失。截图 `Temp/debug capture/Skyrim Special Edition 2026_11_2 16_19_23.png` 中，全部Last consumed项都是available=0、frame=0、epoch=0、reason=not_evaluated；局部consume从未调用（frame0/called0），当前8917。Private snapshot保留16 MiB；Begin已collecting、当前Freeze为no_candidates。左侧ImageSpace桶约355.20ms、CS Passes约1.95ms；该分类桶不能独立证明GPU光照／overdraw是根因。

**根因与放大链：** `Utils/D3D.cpp` 的真实CustomInclude忽略parentData，一律从 `Data/Shaders/<include参数>` 打开文件；新拆模块的四处同目录短include只在标准FXC相对解析下成立。实际D3DCompileFromFile返回0x80004005，明确报X1507无法打开ParticleLightingComposition.hlsli。核心PS为空，使Draw在点光求值和PS来源捕获前返回，因而面板始终保留初始frame0/not_evaluated，而不是“全部光照资源真实读取为零”。旧Draw每帧因核心shader为空而重新调用整套CreateShaders，持续编译与报错，形成固定开销；不是本轮重新启用了Reset每帧重建。

这是本次交付的实际缺陷：旧离线FXC与数值probe没有覆盖游戏使用的include后端，不能以此前16组通过否定用户实机反馈。没有归咎于部署或游戏配置，也没有读取范围外游戏日志。

修复保持五层架构与光照公式：

- 仅将薄入口三处及环境模块一处include改为GPUParticles/根相对路径，不改CS公共解析器。
- 主shader每个显式cache／resource代次只尝试一次，空返回和异常都锁存；每帧Reset不解锁，ClearShaderCache和SetupResources允许新尝试。后者先释放旧shader再重建。
- 点光shader单独锁存，cache清理或实际define变化时可重新尝试；普通buffer／upload失败仍可后帧恢复，不被锁存误伤。失败返回null，不消费旧点光结果。
- 核心shader不可用时面板明确提示编译失败／自动逐帧重试暂停，不再让全零输入状态成为唯一信息。

验证：新增runtime probe原样提取真实CustomInclude并调用D3DCompileFromFile；红灯能编译host但真实PS include失败（1检查／1失败）。修后16种光照组合×4种PS变体，加VS／compute／anchor共78次真实编译全部成功、blob非空；不存在include负控通过，22个源／测试镜像文件前后SHA256一致。不伪造IBL_DEFERRED，默认空用户宏；自定义宏、VR／开发编译选项未完整模拟。

主重试probe提取真实Create／Clear／Reset、Setup前缀与Draw准入段，编译器仅外部spy；同一含120连续失败帧及显式恢复／异常／可选失败的序列，旧11检查中4失败、1766次编译调用，修后11检查零失败、71次调用，其中连续失败帧不新增编译。该数字不是GPU耗时或实机FPS测量。点光真实WARP执行反例14检查中3失败，修后14项全部通过、debug warning／error为0。

最终正式构建TASK_BUILD_EXIT=0；18组完整回归ALL_REGRESSIONS_FAILED=0，包含runtime78、主重试11、point14；26项FXC退出值全0，保留既有Fog／Emit X4000；prepare、完整AIO、i18n同步／排序与diff检查通过。独立spec／quality审查PASS，已检查真实字段初始化、公共cache-clear接线、恢复路径与test真实性；实机帧率和粒子恢复仍待用户确认。

完整门禁原日志 `CommunityShaders/build/ALL/shader-runtime-regression/final-full-regressions.log` 含编译器诊断blob的65个NUL终止符，已保留原文件；可读副本 `final-full-regressions-text.log` 只去除这65个终止符，未删除任何告警或失败文本，确认18项PASS及最终失败数0。

### 11.1 修复包与首轮复测

新包：`CommunityShaders/build/ALL/gpuparticles-lighting-runtime-fix-20261102.zip`，5,315,615字节；SHA256为 `BAFA124CFA0BE87D8E78014B141E737F5A750AFCC8649701421A6EEAE19D4A70`。22个粒子shader／include、ini、英文翻译及Release DLL与aio一致，29个ZIP条目解压流逐项SHA256与aio一致。仍需CS 1.9.0基础数据，feature版本1-14-0；无新stage、无公式或buffer布局改动。旧包／addon未覆盖，未部署／实机代跑／提交／推送。

1. 不再使用首个architecture包；使用完整runtime-fix ZIP，不仅替换DLL。先在原可显示粒子的场景验证基本渲染与帧率，不必马上进入阴影采证。
2. 初次shader编译完成后，期望不再持续约2–3fps、粒子重新出现；Last consumed项应有实际消费帧／原因，不应长期全为frame0/not_evaluated。单项available=0或epoch0仍可能合法，不要求所有灯光都可用。
3. 若仍有长期严重卡顿或无粒子，停止延长测试，截图新的shader失败提示、Last consumed区和性能摘要；不要求用户反复点击重载来掩盖失败循环。
4. 基本渲染恢复后，再回原两盏投影灯场景看snapshot storage／frozen／accepted及粒子遮挡。若记录非零而投影错误，另按模型审计，不在本次编译修复中猜改公式。

## 12. 实机验收（2026-11-03）

用户在运行时编译回归修复包交付后回报：

> 现在粒子能正确接受光源投射的阴影和环境阴影，没有需要急需解决的性能问题，如果没有别的需要检查的点，l3b应该算是完成了

随后明确授权：“行，把l3b落档”。据此，**L3b 在当前已测环境验收完成并落档**，局部阴影未接通及首个五层架构包严重回归不再列为当前阻断项。后续具体缺陷按维护问题处理，不继续扩大本阶段范围。

- 对应交付为上节记录的 `gpuparticles-lighting-runtime-fix-20261102.zip`；旧首包继续保留历史故障标记，不重新推荐。
- 实机证据来源是用户反馈；agent 未部署、启动游戏或代跑测试。反馈确认正确受阴影且无急需解决的性能问题，不等同于提供了具体 FPS、GPU 耗时或逐项性能基准。
- 不将本次反馈扩称为全部验收用例逐项执行：AE／VR、所有投影类型、特殊房间／Portal 边界、切片复用及场景切换等未单独回报的场景仍保留覆盖限制。此前建议的移动视角／人称切换／读档快速检查未收到独立结果，不记为已执行，也不作为继续扩展 L3b 的理由。
- L3a 已验收基线保留；本次不包含 L4 粒子投射阴影、F3 粒子照亮环境或 CS 全局光照服务。
- 本次落档仅修改文档，不改生产代码、重建包或重新执行先前离线门禁；既有构建／回归记录为历史执行证据。

相关设计：[统一受光架构](../design/particle-lighting-architecture.md)、[L3b 点光合同与验收](../design/l3b-point-lighting.md)、[粒子光照](../design/particle-lighting.md)。
