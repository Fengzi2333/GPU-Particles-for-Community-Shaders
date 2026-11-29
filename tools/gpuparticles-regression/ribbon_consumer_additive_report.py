"""Append R3-01 fix1 evidence without rewriting the original consumer source/SHA snapshot."""
import ribbon_consumer_gpu as h
import json,hashlib,re
ROOT=h.ROOT;OUT=h.OUT;FIX=OUT/'fix1'
def digest(raw):return hashlib.sha256(raw).hexdigest()
def log(path):
    raw=path.read_bytes();return raw.decode('utf-16') if raw.startswith((b'\xff\xfe',b'\xfe\xff')) else raw.decode('utf-8-sig',errors='replace')
cpp='CommunityShaders/src/Features/GPUParticles.cpp'
material=h.cases.PREFIX+'MaterialInputs.hlsli'
red=json.loads((FIX/'red/results.json').read_text(encoding='utf-8'))
green=json.loads((FIX/'green/results.json').read_text(encoding='utf-8'))
assert len(red['cases'])==len(green['cases'])==12
assert red['failures']==11 and green['failures']==0 and green['checks']==60
assert all(row['geometry'] and row['legacy_geometry'] and row['current_pool_published'] and row['t0_restored'] for row in green['cases'])
assert red['debug_errors']==green['debug_errors']==red['debug_warnings']==green['debug_warnings']==0
for phase in ['red','green']:
    compile_text=log(FIX/phase/'compile.log');assert not re.search(r'\b(?:error|warning) C\d+',compile_text)
    assert 'CHECKS=60' in log(FIX/phase/'run.log')
    identities=json.loads((FIX/phase/'source-sha256.json').read_text(encoding='utf-8'))
    for relative,sha in identities.items():assert digest((FIX/phase/'source'/relative).read_bytes())==sha
before=(FIX/'red/source'/cpp).read_bytes();after=(ROOT/cpp).read_bytes()
addition=b'\t\t\t\tID3D11ShaderResourceView* mainParticleView = particleBuffer ? particleBuffer->srv.get() : nullptr;\r\n\t\t\t\tcontext->VSSetShaderResources(0, 1, &mainParticleView);\r\n'
assert after.count(addition)==1 and after.replace(addition,b'')==before,'production delta is not exactly the two t0 binding lines'
assert after==(FIX/'green/source'/cpp).read_bytes()
original=json.loads((OUT/'source-sha256.json').read_text(encoding='utf-8'))
assert material not in original,'historical omission unexpectedly backfilled'
# Verify every original immutable source snapshot still has its original identity.
for relative,identity in original.items():assert digest((OUT/'source'/relative).read_bytes())==identity['sha256']
shader_paths=[h.cases.PREFIX+name for name in ['RenderVS.hlsl','RenderPS.hlsl','RibbonRender.hlsli','Ribbon.hlsli','RibbonPrepareCS.hlsl','GPUParticles.hlsli','MaterialInputs.hlsli']]
supplement={}
for relative in shader_paths+['CommunityShaders/src/Features/GPUParticlesRibbonRender.h','CommunityShaders/src/Features/GPUParticlesStateBackup.h','CommunityShaders/src/Features/Effects11/D3D11StateBackup.h']:
    raw=(ROOT/relative).read_bytes();review_path=h.EVIDENCE/'consumer-review01/source'/relative
    comparison=review_path if review_path.is_file() else FIX/'red/source'/relative
    assert raw==comparison.read_bytes(),relative+' unexpectedly changed relative to captured source'
    destination=FIX/'supplement/source'/relative;destination.parent.mkdir(parents=True,exist_ok=True);destination.write_bytes(raw)
    supplement[relative]={'sha256':digest(raw),'identical_to_consumer_review01':review_path.is_file(),'comparison_base':'consumer-review01/source' if review_path.is_file() else 'fix1/red/source (not included in review01)'}
assert digest((ROOT/material).read_bytes())!=digest((h.EVIDENCE/'producer-review02/source'/material).read_bytes())
for name in ['ribbon.dxbc','legacy.dxbc','prepare.dxbc']:
    assert (FIX/'red'/name).read_bytes()==(FIX/'green'/name).read_bytes(),name+' shader changed between RED and GREEN'
test_tools={}
for name in ['ribbon_consumer_additive.cpp','ribbon_consumer_additive.py','ribbon_consumer_additive.ps1','ribbon_consumer_additive_report.py']:
    relative='tools/gpuparticles-regression/'+name;raw=(ROOT/relative).read_bytes();destination=FIX/'supplement/source'/relative;destination.parent.mkdir(parents=True,exist_ok=True);destination.write_bytes(raw);test_tools[relative]=digest(raw)
receipt={
 'test_tool_identities':test_tools,'original_source_sha_manifest_sha256_unchanged':digest((OUT/'source-sha256.json').read_bytes()),
 'finding':'R3-01','status':'TARGETED_GREEN_PENDING_SCOPED_REVIEW','production_files_changed':[cpp],
 'production_delta':'Exactly two additive Ribbon lines publish current main pool SRV to VS t0, or explicit null when SourceHistory has no main pool; existing ScopedParticleStateBackup owns restoration.',
 'before_sha256':digest(before),'after_sha256':digest(after),'crlf_preserved':after.count(b'\n')==after.count(b'\r\n'),
 'commands':['tools/gpuparticles-regression/ribbon_consumer_additive.ps1 -Label red','tools/gpuparticles-regression/ribbon_consumer_additive.ps1 -Label green'],
 'red':red,'green':green,'shader_bytecode_identical_between_red_green':True,'supplemental_source_identities':supplement,
 'material_inputs_omission':{'original_path_table_and_source_sha_manifest_omitted':True,'original_manifest_not_backfilled':True,'actual_authorized_changes':'RIBBON_RENDER-only sample signature parameters and Tile radial frac; original consumer review/source already contained actual file.','source_snapshot':'supplement/source/'+material,'sha256':supplement[material]['sha256'],'identical_to_parent_review01':True},
 'test_contract':{'actual_production_blocks':'Entire additive emitter loop extracted verbatim, including legacy branch and unchanged disabled #if 0 code; actual BindRibbonDraw extracted verbatim.','actual_gpu':'Real production RibbonPrepareCS, additive Ribbon RenderVS, and old Billboard RenderVS; WARP SO capture per actual production DrawInstanced call.','t0_policy':'Only test seed is null or deliberately wrong pool SRV. Context forwarding adapter never publishes a correct SRV independently; all VS resource setters forward calls made by the extracted production loop/binder.','instrumentation':'DrawInstanced adapter selects reflection-based passthrough GS and point-list IA/SO for capture/readback, without setting any SRV or CB.','restore':'Actual Effects11 D3D11ScopedPostFxBackup + ScopedParticleStateBackup + existing Cross/Render guards; original VS t0 identity verified after scope in all 12 cases.','matrix':'SourceHistory standalone with no pool, or with an old Billboard before/after; ParticleChain with current real main pool standalone or old Billboard before/after; each with null/poison entry t0.','gpu_oracles':'Prepared world endpoints (10,20,30)/(14,20,30), Chain widths6/8 and RGB(.25,.5,.75)/(.5,.25,1), History widths2/2 RGB1, invalid dense segment hidden, legacy Billboard world/color preserved.'},
 'engine_boundaries':['Definition/loading/camera/frame query/prepared immutable constants are narrow fixture inputs; no real game objects or full Draw entry/deferred pipeline.','Old-shape representative is Billboard through the actual legacy branch; Cross-specific geometry/binding is not rerun in this fix.','No PS pixels, sorted groups, full build, 75-matrix, global FXC batch, prepare, deployment, game, VR or hardware performance rerun.'],
 'parent_reported_not_rerun':['consumer02 TASK_BUILD_EXIT=0; first PowerShell stderr capture failure was not source compilation failure','producer643/render227/sort10/old5/Cross499+2mutants/25oldDXBC/239source+3layouts+5producer invariants PASS'],
 'blockers':[]
}
(FIX/'tests.json').write_text(json.dumps(receipt,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
report=f'''# Task3 fix1 / R3-01 additive 主池绑定

**状态：定向 GREEN，等待父 scoped 复审与后续门禁；不是整份游戏 Draw/实机验收。**

## 1. 已确认缺陷与最小修复

完整读取 [review01](../../consumer-review01/review.md) 与 review.json 后核对成立：首个 additive ParticleChain 没有发布VS t0，原guard只保存状态，旧分支/排序分支稍后绑定不能补救已经提交的带。旧VS测试手工提供t0，不能证明提交接线。

唯一生产修改：`{cpp}:8200-8201` 在实际 additive Ribbon 分支 `BindRibbonDraw` 后增加两行，绑定当帧 `particleBuffer->srv` 到VS t0；无主池History显式null。未改binder/guard/shader/stage列表。退出沿用原 `GPUParticlesStateBackup.h` 的真实 t0 保存/恢复，没有新增另一套守卫。

- 修复前SHA：`{digest(before)}`
- 修复后SHA：`{digest(after)}`
- 逐字节反向移除两行后与RED快照完全相同；CRLF保持。shader、binder、粒子t0 guard与consumer-review01/source逐字节相同；共享Effects11 guard（review01未收录）与本次RED源副本相同；RED/GREEN三份定向DXBC亦全等。

## 2. 真实 RED→GREEN

从工作区根：

```powershell
tools/gpuparticles-regression/ribbon_consumer_additive.ps1 -Label red
tools/gpuparticles-regression/ribbon_consumer_additive.ps1 -Label green
```

RED在修复前实际编译成功、WARP运行，12场景60断言有11失败；不是缺文件或编译错误。首个/旧形态在后时Chain：入口null得到宽度0/0，入口错误池得到18/20（颜色也来自错误池）；旧Billboard在前则偶然得到正确6/8。History几何一直2/2，但部分场景仍未发布正确当前t0/null。原始[RED结果](./red/results.json)、[日志](./red/run.log)、每draw `.so.bin`、DXBC、fixture/生产源与SHA均保留在red目录。

GREEN在两行修复后实际编译/运行：**12场景、60断言全部通过，debug error=0 / warning=0**，C++ /W4 /WX编译零诊断。Chain宽度始终6/8，两个端点RGB分别(.25,.5,.75)/(.5,.25,1)；History宽度2/2、RGB1；端点世界位置、旧Billboard前/后几何和RGB、无效段退化以及退出t0原始身份全部符合断言。[GREEN结果](./green/results.json)、[日志](./green/run.log)。

### 联测目标不是重写模仿运行时

- 直接逐字抽取**整个实际additive生产循环**（保留旧分支和原样 #if 0）以及实际 `BindRibbonDraw`，存为 `additive-loop.h` / `actual-binder.h`。没有删除/替换绑定语句来迎合测试。
- 真实 `RibbonPrepareCS` 读取当前主池/链侧车或历史点，写真实端点UAV；随后该生产循环真正提交实际RenderVS。主池在准备阶段只绑CS t0，**不替生产代码绑VS t0**。
- 上下文forwarding adapter原样转发生产Set调用；其DrawInstanced instrumentation只设IA point-list、匹配反射签名的passthrough GS、SO及读回。它不设置任何SRV/CB，不补t0。每draw保存原始SO数据。
- 使用实际Effects11 shared backup、实际ScopedParticleStateBackup与现有窄guards；全部12场景退出后通过真实VSGet核验t0等于入场null/错误池，不是自写恢复stub。
- SourceHistory独立场景确实无主池；与旧形态共存时主池只为旧形态存在。Chain独立/旧形态前/后均有真实主池。每种入场null/错误残留各覆盖；旧形态代表为Billboard，Cross特有几何未在此fix重跑。

## 3. MaterialInputs 原清单遗漏补记

原 `consumer/implementation-report.md` 路径表、`source-sha256.json` / `tests.json.sources` **确实漏列** `{material}`；原consumer/source也未包含该文件。其R_RENDER专有采样签名与Tile径向frac是初次Task3的真实授权改动，不是本fix新改；父consumer-review01/source原本已包含正确身份。本次没有改该shader，也**没有回填原自报清单或原source快照、伪称原已包含**。

补充SHA：`{supplement[material]['sha256']}`。当前文件与父review01快照逐字节相同，独立快照在 [supplement/source](./supplement/source/)；[fix1/tests.json](./tests.json) 保存身份、与producer02差异存在的核验以及原遗漏标志。原consumer/source所有已列文件SHA已逐项核验仍保持原始快照。

## 4. 边界、父回报与剩余风险

- 真实绑定/GPU几何/生产守卫在此联测执行；发射器加载、frame query、相机常量等是窄engine输入，不代表完整引擎入口/晚期Draw/PS/游戏对象寿命已运行。
- 本修没有改任何shader或75矩阵/fullbatch，不重跑全build、全FXC或prepare，不触及父四旧fixture、父工具、MO2/游戏/extern/部署/软件安装/commit/index/worktree。
- 父回报consumer02 `TASK_BUILD_EXIT=0`；首轮PowerShell捕获普通stderr异常不是源码错误。父producer643/render227/sort10/旧5/Cross499+2mutant/25旧DXBC及239源/3布局/5producer保护PASS是父执行，不冒称本worker重跑。当前父全FXC仍由父确认结果。
- scoped fix无已知生产阻塞；等待父复审/完整门禁。原Task3历史raw覆盖等证据限制仍保留，未借本次修复抹除。
'''
(FIX/'implementation-report.md').write_text(report,encoding='utf-8')
# Append only: retain original status/source hashes as historical claims, including the omission.
summary=json.loads((OUT/'tests.json').read_text(encoding='utf-8'))
assert 'fix1' not in summary,'fix1 was already appended; inspect before replacing'
summary['fix1']=receipt
(OUT/'tests.json').write_text(json.dumps(summary,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
parent_report=OUT/'implementation-report.md'
text=parent_report.read_text(encoding='utf-8');assert '## 8. fix1 / R3-01' not in text
text+='\n\n## 8. fix1 / R3-01（2026-11-12 增量）\n\n独立review01发现首个additive ParticleChain缺VS t0，初次GREEN未覆盖真实提交接线。本次真实生产additive循环 + 实际PrepareCS/RenderVS SO先复现RED，再仅增加两行显式当前主池/null绑定；12场景60项GREEN，debug error/warning均0，原t0守卫实际恢复。完整源码SHA、原始RED/GREEN、边界与父回报见 [fix1报告](./fix1/implementation-report.md) 和 [fix1机器证据](./fix1/tests.json)。\n\n**清单遗漏纠正**：上文原路径表及原source/SHA清单没有列MaterialInputs.hlsli，不能称原清单完整。其Task3授权签名/radial改动本就存在于父review快照；本fix不改shader，补充身份与独立快照放fix1/supplement，原source快照和原SHA字段保留不回填。当前仅定向修复GREEN，待父scoped复审/门禁，不提前改称review通过。\n'
parent_report.write_text(text,encoding='utf-8')
print('fix1 reports appended; exact two-line production delta, original snapshots and supplemental MaterialInputs identity verified')
