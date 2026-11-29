import hashlib,json,struct,sys
import ribbon_producer_gpu as gpu
from ribbon_producer_kernels import emitter,particle

phase=sys.argv[1] if len(sys.argv)>1 else 'green'
if phase not in ('red','green'):raise ValueError('phase must be red or green')
gpu.OUT=gpu.ROOT/'CommunityShaders/build/ALL/ribbon-20261111/worker/fix1'/phase
gpu.OUT.mkdir(parents=True,exist_ok=True)
chain,chain_sha=gpu.compile_stage('chain','RibbonChainCS.hlsl')
prepare,prepare_sha=gpu.compile_stage('prepare','RibbonPrepareCS.hlsl')
failures=[];observations=[]
def expect(condition,message):
 if not condition:failures.append(message)
def prepare_values(label,slots,stream,cb):
 result=gpu.run(label,prepare,srvs=[(0,64,particle(0)+particle(1)),(1,64,bytes(64)),(2,48,slots),(3,32,stream)],uavs=[(0,64,bytes([0xCD])*128)],cbs=[(3,0,cb)])
 return [struct.unpack_from('<I',result[0],i*64+44)[0] for i in range(2)]
for label,node_generations,current,expected_direct,expected_stream in [
 ('stale-low',[(8,0),(8,0)],(9,0),[0,0],0),
 ('stale-high',[(9,1),(9,1)],(9,0),[0,0],0),
 ('stale-tail',[(9,0),(8,0)],(9,0),[1,0],0),
 ('current-high',[(9,1),(9,1)],(9,1),[1,1],1)]:
 cb=emitter();struct.pack_into('<4I',cb,16,0,2,0,2);struct.pack_into('<2I',cb,48,*current);struct.pack_into('<I',cb,168,0)
 stream=gpu.words(0,1,2,1,*current,101,0)
 slots=b''.join(struct.pack('<8I2f2I',*generation,100+i,0,0xFFFFFFFF if i==0 else 0,1 if i==0 else 0xFFFFFFFF,i,1,float(i),0,0,1) for i,generation in enumerate(node_generations))
 result=gpu.run(label+'-chain',chain,srvs=[(0,64,particle(0)+particle(1)),(1,16,bytes(16))],uavs=[(3,48,slots),(4,32,stream),(5,4,bytes(32))],cbs=[(3,0,cb)])
 stream_valid=struct.unpack_from('<I',result[4],12)[0]
 chained=prepare_values(label+'-chained-prepare',result[3],result[4],cb)
 direct=prepare_values(label+'-direct-prepare',slots,stream,cb)
 identity_failures=struct.unpack_from('<I',result[5],20)[0]
 observations.append({'case':label,'stream_valid':stream_valid,'chained_endpoint_valid':chained,'direct_endpoint_valid':direct,'identity_failure_count':identity_failures})
 expect(stream_valid==expected_stream,label+': Chain must reject every stale node, comparing full uint2')
 expect(chained==([0,0] if expected_stream==0 else [1,1]),label+': device quarantine must propagate through Prepare')
 expect(direct==expected_direct,label+': direct ParticleChain Prepare must gate each own generation')
 expect(identity_failures==(0 if expected_stream else 1),label+': stale generation must latch one identity failure')
# A SourceHistory generation can remain older while its valid connected component fades.
history=bytearray(192)
for i in range(2):
 struct.pack_into('<4f',history,i*64,float(i),0,0,.25)
 struct.pack_into('<4I',history,i*64+16,8,7,100+i,0)
 struct.pack_into('<4f',history,i*64+32,float(i),0,float(i),0)
 struct.pack_into('<4I',history,i*64+48,0xFFFFFFFF if i==0 else 0,1 if i==0 else 0xFFFFFFFF,1 if i==0 else 3,0)
cb=emitter();struct.pack_into('<I',cb,0,0);struct.pack_into('<4I',cb,16,0,2,0,0);struct.pack_into('<I',cb,168,0)
result=gpu.run('history-old-generation',prepare,srvs=[(1,64,history)],uavs=[(0,64,bytes(192))],cbs=[(3,0,cb)])
history_valid=[struct.unpack_from('<I',result[0],i*64+44)[0] for i in range(3)]
expect(history_valid==[1,1,0],'SourceHistory must retain valid fading old-generation points')
summary={'status':'FAIL' if failures else 'PASS','phase':phase,'compiled_and_executed':True,'runtime_flags':'O3/Ges/WINPC/DX11/COMPUTESHADER','source_sha256':{'RibbonChainCS.hlsl':chain_sha,'RibbonPrepareCS.hlsl':prepare_sha},'observations':observations,'history_old_generation_valid':history_valid,'failures':failures}
(gpu.OUT/'node-generation.json').write_text(json.dumps(summary,indent=2)+'\n',encoding='utf-8')
print(json.dumps(summary))
sys.exit(1 if failures else 0)
