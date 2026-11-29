"""Assemble evidence from observed logs and immutable production/source hashes."""
import ribbon_consumer_gpu as h
import hashlib,json,re,sys
from pathlib import Path
ROOT=h.ROOT;OUT=h.OUT
runtime_label=sys.argv[1] if len(sys.argv)>1 else 'consumer-runtime14-final'
production=[
'CommunityShaders/src/Features/GPUParticles.h','CommunityShaders/src/Features/GPUParticles.cpp',
'CommunityShaders/src/Features/GPUParticlesPointLighting.h','CommunityShaders/src/Features/GPUParticlesRibbonRuntime.h',
'CommunityShaders/src/Features/GPUParticlesRibbonBindings.h','CommunityShaders/src/Features/GPUParticlesRibbonRender.h',
'CommunityShaders/src/Features/GPUParticlesRibbonRenderBindings.h',
*[h.cases.PREFIX+name for name in ['RenderVS.hlsl','RenderPS.hlsl','Ribbon.hlsli','RibbonRender.hlsli','RibbonSortBuildCS.hlsl','RibbonPointLightingCS.hlsl']],
'CommunityShaders/features/GPUParticles/Shaders/Features/GPUParticles.ini','tools/cs-check-shaders.bat','docs/design/ribbon.md']
tools=['ribbon_consumer_'+name for name in ['gpu.py','geometry.py','sort.py','point.py','bounds.py','shaders.py','protection.py','runtime.py','runtime.ps1','ps.py','ps.ps1','ps.cpp','lighting.py','lighting.ps1','diagnostics.py','replay_failures.py','manifest.py']]+['ribbon_state_probe.cpp','run_ribbon_state_probe.ps1']
paths=production+['tools/gpuparticles-regression/'+name for name in tools]
hashes={}
for relative in paths:
    raw=(ROOT/relative).read_bytes();target=OUT/'source'/relative;target.parent.mkdir(parents=True,exist_ok=True);target.write_bytes(raw)
    hashes[relative]={'sha256':hashlib.sha256(raw).hexdigest(),'bytes':len(raw),'crlf':raw.count(b'\r\n'),'bare_lf':raw.count(b'\n')-raw.count(b'\r\n')}
(OUT/'source-sha256.json').write_text(json.dumps(hashes,indent=2)+'\n',encoding='utf-8')
base=h.EVIDENCE/'producer-review02/source'
invariants=['CommunityShaders/src/Features/GPUParticlesRibbon.h','CommunityShaders/src/Features/GPUParticlesCross.h','CommunityShaders/src/Features/GPUParticlesCrossRuntime.h','CommunityShaders/src/Features/GPUParticlesCrossBindings.h',*[h.cases.PREFIX+name for name in ['GPUParticles.hlsli','EmitCS.hlsl','SimulateCS.hlsl','RibbonChainCS.hlsl','RibbonPrepareCS.hlsl','RibbonSegmentsCS.hlsl','CrossBillboard.hlsli','SortBuildCS.hlsl','SortHistogramCS.hlsl','SortScanCS.hlsl','SortScatterCS.hlsl','PointLighting.hlsli']],*[('CommunityShaders/package/Shaders/Common/'+name) for name in ['GPUParticlesTransmittance.hlsli','GPUParticlesTransmittanceQuery.hlsli','ShadowSampling.hlsli']]]
unchanged={}
for relative in invariants:
    current=(ROOT/relative).read_bytes();frozen=(base/relative).read_bytes();assert current==frozen,relative+' producer/core invariant changed'
    unchanged[relative]=hashlib.sha256(current).hexdigest()
def struct_bytes(raw,name):
    begin=raw.index(('struct '+name).encode());cursor=raw.index(b'{',begin);depth=1;index=cursor+1
    while depth:
        depth+=(raw[index:index+1]==b'{')-(raw[index:index+1]==b'}');index+=1
    return raw[begin:index+1]
layouts={}
for name,size in [('ParticleData',64),('EmitterData',304),('EmitterRenderData',272)]:
    current=struct_bytes((ROOT/production[0]).read_bytes(),name);frozen=struct_bytes((base/production[0]).read_bytes(),name)
    assert current==frozen,name+' full field declaration changed'
    layouts[name]={'bytes':size,'declaration_identical_to_producer_review02':True,'declaration_sha256':hashlib.sha256(current).hexdigest()}
def readlog(name):
    raw=(OUT/name).read_bytes()
    return raw.decode('utf-16') if raw.startswith((b'\xff\xfe',b'\xfe\xff')) else raw.decode('utf-8-sig',errors='replace')
def log_check(label,pattern):
    text=readlog(label+'.run.log');match=re.search(pattern,text);assert match,(label,text)
    compile_text=readlog(label+'.compile.log');assert not re.search(r'\b(?:error|warning) C\d+',compile_text),compile_text
    return {'status':'PASS','label':label,'checks':int(match.group(1)),'run_log':label+'.run.log','compile_log':label+'.compile.log'}
results={}
for key,file in [('geometry','geometry.json'),('expanded_geometry','geometry-expanded.json'),('sort','sort.json'),('point','point.json'),('bounds','dispatch-bounds.json'),('shaders','shaders.json'),('old_bytecode','protected-bytecode.json')]:
    value=json.loads((OUT/file).read_text(encoding='utf-8'));assert value['status']=='PASS',(file,value);results[key]=value
results['runtime']=log_check(runtime_label,r'assertions=(\d+)')
results['state']=log_check('consumer-state03-final',r'assertions=(\d+)')
results['ps']=log_check('consumer-ps06-final',r'assertions=(\d+)')
results['shared_lighting']=log_check('consumer-lighting03-final',r'POINT_EXECUTION_CHECKS=(\d+) POINT_EXECUTION_FAILED=0')
assert 'errors=0' in readlog('consumer-state03-final.run.log') and 'errors=0' in readlog('consumer-ps06-final.run.log')
mutant_log=readlog('consumer-runtime13-final-mutant.run.log');assert 'ASSERTION: CPU failure restores native plan by move without any fallback allocation' in mutant_log
assert 'error C' not in readlog('consumer-runtime13-final-mutant.compile.log')
shader_warnings=[warning for variant in results['shaders']['variants'] for warning in variant['warnings']]
assert len(results['shaders']['variants'])==43 and len(results['old_bytecode']['variants'])==25
assert all('warning X4000' in warning and ('ExponentialHeightFog.hlsli' in warning or 'EmitCS.hlsl' in warning) for warning in shader_warnings)
ac=[
['AC-1','Task2 inherited, producer source identical','Logical sequence/freelist/stream algorithm not modified; prior producer-review02 PASS, not rerun here.'],
['AC-2','Task2 inherited, producer source identical','Death gap/slot reuse/generation producer checks untouched.'],
['AC-3','Task2 inherited + no-main consumer GREEN','History remains world-space; actual Early source publication and no-main additive/sorted VS covered.'],
['AC-4','GREEN consumer identities + inherited producer','Full resource/main high words, frame pairing and stale endpoint point epoch; producer rebind/node quarantine unchanged.'],
['AC-5','GREEN consumer + inherited lifecycle','Draw binder with Map failure armed does not Map/allocate/advance; no per-frame sort shrink/recreate; pause/Early algorithms unchanged.'],
['AC-6','GREEN bounds/budgets','Maximum D=1048576 and N=262144 real 2D dispatch final rows, P overflow strips only Ribbon; runtime producer logical budget helper remains unchanged and consumer adds its actual resources.'],
['AC-7','GREEN offline geometry','Shared turn edges, subdivisions, finite camera-parallel fallback, full emitter quaternion, twist, independent curves, full width, real chain size/RGB multipliers; producer reversal/zero-edge handling inherited.'],
['AC-8','GREEN VS and PS','Stretch/Tile, integer seam, 2^40 +/- .25, periods 4/7/.375, exact float significand modulo, real Texture2DArray mips/SampleGrad, four material textures and radial local period.'],
['AC-9','GREEN offline mixed references','Real old/new build + shared histogram/scan/scatter interleave; actual mixed VS handles old Billboard/Cross/Ribbon and P empty planes; additive kept in definition loop order.'],
['AC-10','GREEN offline receiver tests; engine boundary unverified','Real endpoint shared point function + VS interpolation, actual PS smooth point and spatial L4 T=.5/.25 once; nonzero ambient/emission/point negative control. Actual game native shadow/skylighting/IBL resource producers not exercised.'],
['AC-11','GREEN scoped faults/state','bad_alloc/Map/null shader/sort expansion/std::vector allocation/define invalidation; main point output retained; native plan rollback without allocation; actual GS/HS/DS dynamic instances and all new state slots restored.'],
['AC-12','GREEN declared invariants; parent gates pending','64/304/272 declarations exact, Task2/Cross/L4 source invariants exact, 25 old DXBC byte-identical. Full production TU, old four fixtures and packaging deliberately delegated to parent.']]
receipt={'status':'TASK3_IMPLEMENTED_TARGETED_GREEN_PARENT_GATES_AND_REVIEW_PENDING_WITH_EVIDENCE_GAP','source_baseline':'producer-review02/source (not Git HEAD)','sources':hashes,'unchanged_sources':unchanged,'layouts':layouts,'results':results,'new_shader_warnings':0,'retained_existing_shader_warnings':len(shader_warnings),'ac_matrix':ac,'resource_contract':{'VS':'t6 endpoints/t7 segments/t8 compact configs/t9 endpoint point; b3 32B draw; existing t0..t5 unchanged','CS_sort':'t0 endpoints/t1 segments/u0 slots/u1 keys/b1 frame/b3 192B config/b4 16B existing SortOutput type','CS_point':'t0 endpoints; existing frozen t1..t6/b0/b5/b6/b12/s0; u0 16B RGB+uint frame epoch','PS':'s2 wrap-U clamp-V only Tile; old s1 retained; TEXCOORD8 nointerpolation mode and macro-only interpolated TEXCOORD7'},'budget_amendments':['192R preuploaded per-stream b3 config CBs, distinct from reserved 16R b4','16Kc preuploaded matching existing Cross b2 geometry constants for mixed groups only','Actual shared bins/rank fixed 262144B included once in transaction peak; native/mixed CPU plans retained concurrently only during preparation'], 'evidence_gaps':['The initial invalid RepeatLength=0 raw response was overwritten before timestamped execute artifacts were introduced; retained original compiled DXBC/source snapshot is replayed under a distinct immutable name. See invalid-repeat-red-replay.json.','Early fixture compiler failures and early runtime adapter failures preserve logs but not a complete per-attempt include snapshot; later runtime labels preserve source/members/methods/render header.','Not every initial implementation branch was strict test-first: real old VS RED preceded geometry, later discovered defects had actual REDs; PS/mixed sort tests were added after initial production branches.'], 'not_run':['full C++ build','global FXC batch','prepare/package/deploy','four parent-owned old fixtures','parent candidate scripts as CLI','game/VR/hardware performance'], 'blockers':[]}
(OUT/'tests.json').write_text(json.dumps(receipt,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
ac_rows='\n'.join('| '+ ' | '.join(row)+' |' for row in ac)
file_rows='\n'.join('- `'+path+'`' for path in production)
report=f'''# Task3 Ribbon 消费实施报告

**结果：生产实现已完成；本 worker 定向 GREEN，待父全门禁与独立 review。不是游戏/VR/性能验收。**

机器证据与全部源 SHA：[tests.json](./tests.json)、[source-sha256.json](./source-sha256.json)。当前源副本在 `consumer/source/`；比较基线是 [producer-review02](../producer-review02/review.md) 的 source，绝非 Git HEAD。主粒子64B、Emitter304B、Render272B逐字段声明已逐字节比对一致；Task2 parser/历史/链/Prepare/Segments、Cross 私有文件、旧排序 kernels、公共 L4 接口均逐字节不变。未写四旧 fixture、父工具、MO2/游戏/extern，未部署/安装/commit/index/worktree。

## 1. 变更路径
{file_rows}

新增 worker 测试均在 `tools/gpuparticles-regression/ribbon_consumer*`、`ribbon_state_probe.cpp` 和 `run_ribbon_state_probe.ps1`；完整清单和 SHA 见机器证据。无新用户菜单字符串，不需要翻译变更。

## 2. 接口、资源与生命周期

- `GPUParticlesRibbonRender.h`：`PrepareRibbonConsumerResources`、`PrepareRibbonDraws`、`BindRibbonDraw`、`EvaluateRibbonPointLighting`。正常提交循环只绑定/Dispatch/Draw，不 Map、不分配、不推进历史；304J旧发射器常量只为实际 sprite/sort 参与者预上传复用。
- 几何：统一64B端点/16B段；`RibbonRenderPrepared` 显式初始化 out 输出，`RibbonRender` 是窄包装。共享原始端点边缘后再插值子段；Camera/World/Emitter、完整 quaternion、twist、有界 miter、Age/Length独立驱动。History 不读取/伪造主槽；Chain 保留主槽 size/RGB。Scale 只来自原曲线常量的一次处理。
- VS 新 `t6..t9` = endpoints/segments/compact emitter configs/endpoint point；`b3`=32B draw identity，完整 resource/main generation + frame。新宏 `GPUPARTICLES_RIBBON_RENDER`；旧宏路径保持25个旧DXBC相同。新宏的 pointLighting 为插值量；TEXCOORD8是不可插值的Tile模式，旧条目显式为0。
- 新 `RibbonSortBuildCS`：`t0/t1` 端点/段，`u0/u1` slots/keys，`b1`原帧数据、`b3`完整192B配置、`b4`独立16B `GPUParticlesRibbon::SortOutput`（复用已有类型，不做字段别名）。bit31 tagged段；0xFFFFFFFF独立无效。同 blend×depth 的原 Histogram/Scan/Scatter 一张列表；旧主槽与径向 key 不动。P=floor/mod按组分发，非Cross只plane0；超预算只剔Ribbon并保留原组。
- Additive 保留原发射器循环顺序；Alpha/Premultiplied仍其后。DepthSort关闭/缺失时Ribbon透明缺席，健康旧形态沿用旧fallback。
- UV：Stretch当前分量；Tile用原始段起点的补偿相位+未wrap delta，再对子段插值。新增 `RibbonArcModulo` 按 float 有效位/指数做整数模余，避免GPU `fmod(high,period)`在大商时丢相位；2次幂快路径，其余最多137步。PS只在Tile选s2 wrap-U/clamp-V，分歧前求导、SampleGrad；prepared及四材质贴图均覆盖，径向Opacity明确局部周期，slice不插值。
- 点光：新 `RibbonPointLightingCS` 调用原 `GPUParticles_GatherPointLighting`，同一份 light/shadow/room/grid快照，不二次抓引擎阴影；无主池也可准入。16N输出是RGB+uint frame epoch；失败选0，健康主槽输出保留。inverse-square define变化按旧主槽策略仅允许一次新编译尝试；同define失败锁存。
- 受光/雾/软交界/近距淡出复用旧PS；Ribbon传沿带展开世界位置，旧Billboard/Cross仍中心。L4生产/公共算法不改，Ribbon显式不进入物理密度候选；真实PS证明太阳仅乘一次T，其他非零项不受影响。
- 事务：native组计划保留至mixed准备成功；CPU bad_alloc后无分配move还原。sort三表局部创建后提交，既有bins/rank不复制；首帧/后续临时native计划不再每帧缩小再扩容。GPU quarantine继续由Prepare.valid传到消费，不以CPU ready冒充GPU完成。
- 绑定：窄 `RenderBindings` 保存VS t6..t9/b3、PS s2及rasterizer；复用原Cross `DrawBindings`的GS/HS/DS动态实例守卫。扩展ProducerBindings到CS b4和实际触及SRV/UAV槽并按资源身份清理六stage SRV/OM UAV alias。混组Cross使用预上传且匹配entries/P的原b2契约及原t4/t5，不修改Cross私有文件、不复制Cross几何。

## 3. 冻结预算的窄工程修正

[设计合同](../../../../../docs/design/ribbon.md)已同步：完整CS b3配置且提交零Map必须额外192R不可变配置CB；混组Cross需16Kc匹配b2，否则旧Cross计划只有native entries，会丢整组。二者都计入256MiB及实际事务峰值，16R的b4仍独立。共享sort固定bins/rank实际为两表262144B（Scan就地），只计一份峰值。CPU临时保留native/mixed两份组索引，成功释放旧计划，失败不再分配。`GPUParticlesRibbon::Budget`仍是已冻结Task2逻辑保留量 helper；完整消费实际增量/峰值由本消费准备函数补齐检查，没有改其parser/历史/身份算法或3主布局。共同点光输入仍归原PointLighting持有，不复制第二套灯/阴影/房间/网格。

## 4. 实际验证与命令

从工作区根执行，均只写consumer证据：

```powershell
python -B tools/gpuparticles-regression/ribbon_consumer_gpu.py --red
python -B tools/gpuparticles-regression/ribbon_consumer_gpu.py
python -B tools/gpuparticles-regression/ribbon_consumer_geometry.py
python -B tools/gpuparticles-regression/ribbon_consumer_sort.py
python -B tools/gpuparticles-regression/ribbon_consumer_point.py
python -B tools/gpuparticles-regression/ribbon_consumer_bounds.py
tools/gpuparticles-regression/ribbon_consumer_runtime.ps1 -Label {runtime_label}
tools/gpuparticles-regression/run_ribbon_state_probe.ps1 -Label consumer-state03-final
tools/gpuparticles-regression/ribbon_consumer_ps.ps1 -Label consumer-ps06-final
tools/gpuparticles-regression/ribbon_consumer_lighting.ps1 -Label consumer-lighting03-final
python -B tools/gpuparticles-regression/ribbon_consumer_shaders.py
python -B tools/gpuparticles-regression/ribbon_consumer_protection.py
```

观察：VS基础/UV **{len(results['geometry']['checks'])}**、扩展几何/混组 **{len(results['expanded_geometry']['checks'])}**；真实混表排序3、端点点光5、最大二维dispatch5；实际消费控制流/故障 **{results['runtime']['checks']}**；状态还原19（真实GS/HS/DS class instances）、离屏真实PS72、共享快照控制流18。状态/PS均DEBUG_LAYER=ON、error/corruption=0，快照fixture warning/error=0。runtime故意对不可Map资源执行Map，预期E_INVALIDARG，不能把该fixture称为全程debug零错误。

43 个去重后的可达 runtime O3/Ges/WINPC/DX11/stage 宏组合成功，**新增警告 0；保留既有 X4000 共 {len(shader_warnings)} 条**。25旧变体与父冻结DXBC逐字节一致。本worker没有运行父candidate CLI全套，仅借用只读host/protocol和部分case构造器，所有新增输出都重定向consumer。

### RED/负对照及历史失败

- [geometry-red.json](./geometry-red.json)：真实冻结旧VS成功编译/执行后tagged段中心错误，是行为RED，不是缺文件。
- 普通GPU `fmod` 的任意周期7、大arc真实RED已保存时间戳geometry-result与协议响应；整数有效位模余后周期7/.375、负低位和原周期4均GREEN。
- [consumer-runtime07-sizing-red.run.log](./consumer-runtime07-sizing-red.run.log)：真实Draw容量块每帧缩扩容RED；之后GREEN。
- [consumer-runtime13-final-mutant.run.log](./consumer-runtime13-final-mutant.run.log)：恢复旧“失败后重新构组”的可编译mutant被真实operator new一次故障/无分配回滚断言拒绝；独立GPU generation/UV两个可编译mutant也被数值拒绝。连接mutant沿用Task2已有证据，不冒称本次重跑。
- `consumer-ps01`测试漏<string>编译失败、`consumer-ps02`旧PS匹配错VS插值限定导致linkage debug errors，修正fixture后GREEN，原log保留。runtime04/05暴露旧adapter未清rebuild-pending导致未到扩容故障点；runtime06起增加实际Buffer构造计数并GREEN，早期结果不用于证明扩容隔离。
- 早期75编译出现新X3578（旧条目Tile未初始化）及Ribbon结构体返回X4000：前者实际补0，后者经[compiler-diagnostics.json](./compiler-diagnostics.json)隔离、等价out结果改写后清除，再跑相同GPU数值与严格75矩阵；不屏蔽warning。
- **证据缺口**：[invalid-repeat-red-replay.json](./invalid-repeat-red-replay.json)明确记录初次RepeatLength=0失败raw被同名GREEN覆盖。原DXBC和source snapshot保留，已用它重放并单独归档NaN UV的RED；不把重放称为第一份raw。之后执行/编译均采用时间戳，runtime后期另保存每次cpp/members/methods/render源。早期各失败并非都有完整include快照。
- TDD顺序不夸大：旧VS RED先于几何；后续发现的repeat/容量等缺陷有真实RED；最初PS/混组测试是在初版分支后加入，不声称所有分支严格test-first。

## 5. AC矩阵

| AC | 实际状态 | 证据/边界 |
|---|---|---|
{ac_rows}

## 6. engine-stub与尚未覆盖

资源fixture直接抽取实际Prepare/Early/Query/BuildRenderGroups/CreateSortResources及Draw容量块、include完整生产Ribbon runtime/render/guards；D3D资源/Map/shader/Dispatch均真实WARP。源节点API、旧主池创建/推进、旧BuildEmitterData等是窄engine边界，不能据此宣称整份Draw、旧物理或引擎对象寿命已通过。共享快照fixture执行真实UpdatePointLighting控制流，但endpoint回调和原主槽shader在该fixture是边界；另有真实endpoint kernel/VS数值测试，不混称同一项。PS是独立synthetic输入VS→真实RenderPS；第四材质tau在sprite正常输出不可观察，另以原MaterialInputs采样实现的可观察PS适配器证明四通道，未伪称正常sprite输出消费tau。

未运行全C++ TU、全FXC batch、prepare/AIO、父四旧fixture/独立candidate CLI、游戏/VR/独显性能，均按合同由父/用户统筹。任意周期模余非幂2最坏137步、密集D×P空实例、J/R常量上传和大规模点光成本需实际硬件测量，不承诺帧率。没有生产阻塞，但一次原始raw覆盖是不可倒置的历史证据风险。

## 7. 四旧fixture新增符号交接（本worker未修改）

- `particle_frame_lifecycle_probe.cpp` / `emitter_reload_probe.cpp`：InvalidateRibbon现在直接触及 `ribbonConsumer.ready/pointReady` 与allowRebuild清空；抽取Ribbon成员时请带实际 `RibbonConsumer/RibbonDrawPlan/RibbonDrawData/RibbonPointData` 和复用的 `GPUParticlesRibbon::SortOutput` 类型及拥有资源的可move语义。
- 若fixture抽取分组/排序，还新增 `RenderGroup.hasRibbon`、`ribbonConsumer.ready/emitters/configurations/outputs`、`settings.DepthSort`、sort shader/blend可用性、kSortBinCount依赖；消费头的方法声明为上述四个精确名字，不能过滤生产if/call来过编译。
- `run_particle_frame_lifecycle_probe.ps1` / `run_emitter_reload_probe.ps1`：仅在实际抽取范围触及消费定义时补相应真实头/边界；ProducerBindings原9资源brace构造仍兼容，扩展template支持新资源列表和b4，无需改旧断言。无需把本worker测试专用operator new、伪时钟或shader适配器带入生产。

下一步：父执行完整C++/全stage gate/prepare、旧fixture与独立review；用户实机按已确认Ribbon设计验证两点源、暂停/节点恢复/混合遮挡/相机与Tile/长带局部光。期望：带不跨失效身份连接、相机变化不改历史中心、混组按深度交错、Tile尾淘汰不跳相位、L4只压太阳，故障只让Ribbon缺席。未编造运行期日志行。
'''
(OUT/'implementation-report.md').write_text(report,encoding='utf-8')
print('Evidence manifest/report written; all listed current files, layout declarations, inherited source hashes and observed logs verified.')
