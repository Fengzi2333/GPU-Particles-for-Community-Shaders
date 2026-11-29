# Ribbon Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development to implement this plan task-by-task. Keep progress in `CommunityShaders/build/ALL/ribbon-20261111/progress.md`; do not create commits or mutate the Git index.

**Goal:** 实现已确认的 SourceHistory 与 ParticleChain Ribbon，保持现有 Billboard/Cross/Volume/L4 行为，提供真实 CPU/GPU 行为证据。

**Architecture:** 两种点源保留各自状态所有权，共用可靠身份、连续段、沿带曲线与程序化几何。透明消费扩展现有 blend×depth 组内引用，复用排序骨架、投影、材质和公共受光；无 Ribbon 时保持原变体与资源路径。

**Tech Stack:** 现有 C++23、D3D11／Shader Model 5、HLSL、Windows PowerShell 5.1、MSVC、FXC、WARP／stream output；不新增依赖。

## Global Constraints

- 唯一工作范围 `D:\Documents\SSEMod\NewMod\`；extern 只读，不编译参考项目；不操作 MO2／游戏／运行期游戏日志。
- 不部署、不安装软件、不 commit/push、不修改 Git index、不建外部 worktree。
- 基线是当前未提交工作树，不是 HEAD；保留全部已有 Cross、L4、发射回收及用户改动。
- 主粒子64B、EmitterData304B、EmitterRenderData272B均不扩大，不挪 padding；保留原 CRLF/LF。
- 严格以 [Ribbon 合同](./ribbon.md)为准，尤其 AC-1..AC-12、两种点源、临时头段、动态弧长、混组、失败隔离与全部范围外项目。
- 不重复实现 CS 投影、场景受光或材质系统；Ribbon 只补缺口。不以调用同名函数或源码字符串代替行为证明。
- 正常路径无阻塞 GPU 读回／PS UAV／逐帧资源重建／逐帧编译；每帧最多一次推进，暂停不补债。
- 一次只有一个生产代码写入者；父会话拥有独立验证工具与文档索引。测试夹具修复者只拥有已明确分配的四个测试文件。
- 所有真实失败日志保留；未运行或未通过的项目不得记 PASS。实机、VR、性能结论由实际用户回报界定。

## Evidence and baseline

证据根：`CommunityShaders/build/ALL/ribbon-20261111/`。255 文件基线在 `baseline/`，SHA 清单 `baseline-sha256.json`。旧路径五组 runtime GPU 用例与 Cross499数值断言／两个编译后mutant已在当前源运行通过；25个旧shader变体已冻结。原生命周期／重载fixture缺Cross接口而编译失败，原日志见 `baseline-regressions/`，不是行为RED或Ribbon回归。

## Task 1: 冻结精确布局、配置与生产接口

**Files:** 修改 `docs/design/ribbon.md`；新增证据 `architecture-report.md`。

**Consumes:** 已确认合同与当前生产控制流。**Produces:** 文档中的精确键名／默认值／范围、全部CPU/HLSL布局／offset／stride、预算公式、状态所有权、资源槽位表、生产方法与新stage列表、失败／恢复图、测试接入接口。

- [ ] 核对实际 Emit/Simulate、节点解析、分组／排序、Cross事务、PointLighting和MaterialInputs，不把参考类型定义当生产生成器。
- [ ] 证明逻辑序号不依赖freelist原子到达顺序，槽复用和序号回绕不会别名；明确失败出生缺口。
- [ ] 明确历史临时头段与补点预算／阈值余数；动态链的当前世界弧长与尾淘汰后的Tile相位；共享端点与细分引用。
- [ ] 逐项给出sidecar容量、最坏实例和带宽成本，拒绝溢出及不可表示预算，保持三项既有结构大小。
- [ ] 更新合同后由父自查所有AC覆盖；有真实冲突先解决，不以缩水功能换少改文件。

## Task 2: 测试先行实现点源与连接状态

**Files:** 新增 `CommunityShaders/src/Features/GPUParticlesRibbon.h` 及按职责拆分的 Ribbon 运行期／绑定头文件；新增 Ribbon compute shader/include；修改 `GPUParticles.h/.cpp` 与 `EmitCS.hlsl` 的显式Ribbon变体。测试放 `tools/gpuparticles-regression/ribbon*`，产物只进证据根的 `worker/`。

**Consumes:** Task1冻结布局／配置／预算。**Produces:** 通过统一帧生命周期发布、可独立执行测试的两种点源状态；可解析出生身份与段端点；生产helper签名按Task1报告使用。

- [ ] 先建立CPU配置／预算／历史采样用例与真实shader身份fixture，记录正确原因的RED；生产实现前不能用编译错误冒称行为RED。
- [ ] 实现完整解析与字段回退、SourceHistory源采样、临时头段、时间／距离阈值、旧尾淘汰、节点身份／瞬移断带。
- [ ] 实现ParticleChain逻辑请求序号、失败出生缺口、槽复用保护和死亡断带；保留已有CAS freelist与随机流。
- [ ] 接入Early唯一更新、冻结、reload／失步恢复；局部异常不撤销健康旧形态。
- [ ] 运行同一测试到GREEN，再做细分与共享逻辑重构；保存命令、源SHA和数值输出。不得留TODO／占位路径。

## Task 3: 实现段几何、统一排序、材质与受光

**Files:** Ribbon专用几何／compute include及stage；按需修改 `RenderVS.hlsl`、`RenderPS.hlsl`、`MaterialInputs.hlsli`、`SortBuildCS.hlsl`、`GPUParticles.cpp/.h` 与窄状态守卫；不改L4生产与公共透射算法。

**Consumes:** Task2状态和身份发布；既有blend×depth组与Cross实际Pbudget。**Produces:** 同组统一段／粒子引用、实际RenderVS展开、沿带PS输入、Tile采样及点光结果，Draw前资源事务与绑定恢复。

- [ ] 先写几何／UV／混组／点光插值真实GPU fixture与数值期望，再实现相应生产shader分支。
- [ ] 生成共享端点的双面四顶点段；覆盖急转／反向／视线平行退化、扭转、宽度／颜色驱动和MaxSegmentLength细分。
- [ ] 计算当前弧长与稳定Tile相位，重复采样保持正确导数；Stretch单独定义，不改变旧材质默认sampler。
- [ ] 扩展统一排序引用，不按形态拆组；旧粒子键与Cross平面语义不变。新增Ribbon故障在消费组之前隔离。
- [ ] 复用公共材质、雾、软交界、环境／太阳及点光函数；沿带局部位置采样、端点点光插值；L4仅太阳一次。
- [ ] 完成所有新资源的名字、窄RAII、SRV/UAV alias与异常退出，Draw不Map/分配/推进。

## Task 4: 独立数值、负对照与代码审查

**Files:** 父拥有证据根的 `gpu_validation.py`、`gpu_host.cpp/.exe`、`baseline_cases.py`、`cross_gpu_cases.py`、`protect_bytecode.py`、`review_snapshot.py` 与独立Ribbon GPU测试；worker拥有各自分配的测试。审查报告只写指定review目录。

**Consumes:** 生产源、Task1合同、RED/GREEN日志与不可变源码快照。**Produces:** AC矩阵、每项命令／结果／身份、spec/quality/verdict、可定位的审查发现及修复复审记录。

- [ ] WARP执行真实compute，SO捕获实际RenderVS；按AC1..AC10逐项判断位置、身份、段数、弧长、UV、曲线和受光输入，不以源码匹配替代。
- [ ] 至少构造连接／世代／UV错误的可编译mutant，真实运行并要求数值断言拒绝；错误编译不算成功负对照。
- [ ] 用真实生产控制流注入CPU分配／Map／shader／世代故障，检查旧形态消费和状态还原；D3D debug errors必须单独报告。
- [ ] 在runtime O3/Ges/WINPC/DX11/stage配置重跑；运行旧路径和Cross数值回归；以`protect_bytecode.py --candidate`比较25个冻结变体。
- [ ] 修复旧fixture适配但保留原断言／原负对照；实际重跑发射回收、唯一更新、重载、光照／材质相关旧回归。
- [ ] `review_snapshot.py review01`冻结当前未提交变更；独立verifier读patch、合同与证据，分别给spec和quality结论。实现者处理P0/P1/P2后只对修复差异复审，未解决问题不得宣布完成。

核心父验证命令（从仓库根执行）：

```powershell
$ErrorActionPreference = 'Stop'
$env:GPUPARTICLES_RUNTIME_CHECK = '1'
Push-Location '.\CommunityShaders\build\ALL\ribbon-20261111'
try {
    python -B baseline_cases.py --candidate
    if ($LASTEXITCODE -ne 0) { throw 'old-path GPU regression' }
    python -B cross_gpu_cases.py
    if ($LASTEXITCODE -ne 0) { throw 'Cross GPU regression' }
    python -B protect_bytecode.py --candidate
    if ($LASTEXITCODE -ne 0) { throw 'protected bytecode regression' }
} finally { Pop-Location }
```

## Task 5: 全量门禁、打包与交付

**Files:** `tools/cs-check-shaders.bat`；`features/GPUParticles/Shaders/Features/GPUParticles.ini`；按需翻译JSON与提取工具结果；`docs/design/ribbon.md`／README／PLAN；产物只在`CommunityShaders/build/ALL/`。

**Consumes:** 审查后冻结生产源。**Produces:** 完整build／FXC／prepare日志、AIO源字节核对、交付包SHA清单、AC状态及用户实机步骤。

- [ ] 新stage加入fxc调用与版本升级（原版本1-18-0）；所有新增define组合被独立覆盖。若新增用户菜单字符串，运行extract/check/orphans/sort检查并保留实际结果。
- [ ] 运行`tools\cs-build-task.bat`；日志真实`TASK_BUILD_EXIT=0`且编译诊断单独统计。
- [ ] 运行`tools\cs-check-shaders.bat`；用证据根`record_shader_gate.py final`读取每项EXIT与DONE，不能依赖wrapper退出0。警告如实统计。
- [ ] 运行`tools\cs-prepare-shaders.bat`；精确核对源shader、ini和最终DLL与AIO。保持AUTO_PLUGIN_DEPLOYMENT=OFF。
- [ ] 生成仅工作区内可部署增量及回滚／源码证据包；验证ZIP CRC、每项SHA和最终包SHA，不把产物安装进MO2。
- [ ] 文档标注已执行离线检查、未执行实机／性能／VR；实机给具体配置、动作和期望，不虚构日志行。

## Review and stop conditions

正常细节由实现者决定，不反复问用户。若必须扩大64B主结构、改变旧配置／已验收L4，或合同出现不可同时成立的实质冲突，停止该改动并报告。实现者自测不替代独立审查；任何未解决的关键缺陷和未运行门禁都必须保留为未完成。未经用户明确要求不提交、不清理历史证据或用户文件。
