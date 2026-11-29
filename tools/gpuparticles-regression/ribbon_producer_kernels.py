from pathlib import Path
import hashlib,json,struct,subprocess,sys
from ribbon_producer_gpu import ROOT,OUT,FXC,run,words,compile_stage

def particle(x,alive=True):
 return struct.pack('<12fI3f',x,0,0,.25 if alive else 2,0,0,0,1,1,1,1,1,0,0,0,0)
def emitter():
 b=bytearray(192)
 struct.pack_into('<4I',b,0,1,0,0,0);struct.pack_into('<4I',b,16,0,4,0,4);struct.pack_into('<4I',b,32,0,0,4,0);struct.pack_into('<4I',b,48,9,0,1,0)
 struct.pack_into('<4f',b,64,1/60,8,1,512);struct.pack_into('<4f',b,80,8,2,64,0);struct.pack_into('<4I',b,160,100,0,4,16);struct.pack_into('<4I',b,176,10,1,0,1)
 return b

def chain(shader,label,slots,stream,particles,receipts,cb):
 result=run(label,shader,srvs=[(0,64,particles),(1,16,receipts)],uavs=[(3,48,slots),(4,32,stream),(5,4,bytes(32))],cbs=[(3,0,cb)])
 return result[3],result[4],result[5]
def case(shader,label):
 cb=emitter();slots=bytes(192);stream=words(0xFFFFFFFF,0xFFFFFFFF,0,1,9,0,0,0)
 receipts=words(2,1,100,0,0xFFFFFFFF,0,101,0,0,1,102,0,1,1,103,0)
 particles=particle(20)+particle(30)+particle(10)+particle(0,False)
 slots,stream,counters=chain(shader,label,slots,stream,particles,receipts,cb)
 a=[struct.unpack_from('<8I2f2I',slots,i*48) for i in range(4)]
 assert a[0][6]==0,('failed logical birth must not bridge',a)
 assert a[1][6]==1 and a[1][8]==10 and a[1][10:]==(0,1),('arc/component',a)
 assert a[2][5]==0 and a[0][5]==1,('logical order not main slot order',a)
 struct.pack_into('<I',cb,168,0)
 particles=particle(20)+particle(50)+particle(10)+particle(0,False)
 slots,stream,counters=chain(shader,label+'-deform',slots,stream,particles,receipts,cb)
 assert abs(struct.unpack_from('<f',slots,48+32)[0]-30)<1e-6,'dynamic arc must use current world distance'
 particles=particle(20,False)+particle(50)+particle(10)+particle(0,False)
 slots,stream,counters=chain(shader,label+'-death',slots,stream,particles,receipts,cb)
 assert struct.unpack_from('<I',slots,48+24)[0]==0,'dead middle never bridges'
 struct.pack_into('<4I',cb,160,104,0,1,16)
 particles=particle(60)+particle(50)+particle(10)+particle(0,False)
 slots,stream,counters=chain(shader,label+'-slot-reuse',slots,stream,particles,words(0,1,104,0),cb)
 reused=struct.unpack_from('<8I2f2I',slots,0)
 assert reused[2]==104 and reused[4]==1 and reused[6]==1,'reused slot receives new sequence and only adjacent tail'
 assert struct.unpack_from('<I',slots,48+24)[0]==0,'reuse never repairs earlier death gap'
 struct.pack_into('<I',cb,168,0)
 particles=particle(60)+particle(50)+particle(10,False)+particle(0,False)
 slots,stream,counters=chain(shader,label+'-tail-eviction',slots,stream,particles,bytes(16),cb)
 assert struct.unpack_from('<f',slots,48+32)[0]==30 and struct.unpack_from('<f',slots,32)[0]==40,'oldest eviction preserves surviving world arc phase'
 return slots,stream,cb,particles

def main():
 stages={}
 for label,file,defs in [('chain','RibbonChainCS.hlsl',()),('chain-reset','RibbonChainCS.hlsl',('GPUPARTICLES_RIBBON_RESET=1',)),('prepare','RibbonPrepareCS.hlsl',()),('segments','RibbonSegmentsCS.hlsl',())]:
  stages[label]=compile_stage(label,file,defs)[0]
 slots,stream,cb,particles=case(stages['chain'],'chain-green')
 prepared_chain=run('chain-prepare',stages['prepare'],srvs=[(0,64,particles),(1,64,bytes(64)),(2,48,slots),(3,32,stream)],uavs=[(0,64,bytes(256))],cbs=[(3,0,cb)])[0]
 assert struct.unpack_from('<f',prepared_chain,28)[0]==1 and struct.unpack_from('<f',prepared_chain,64+28)[0]==0,'chain normalized current length follows surviving component'
 assert struct.unpack_from('<f',prepared_chain,12)[0]==.25 and struct.unpack_from('<f',prepared_chain,32)[0]==40,'chain age/arc fields use actual main particle and preserved phase'
 # A stale count can otherwise survive all head/tail bounds checks: it is a device identity fault.
 count_bad=bytearray(stream);struct.pack_into('<I',count_bad,8,1)
 _,count_bad,_=chain(stages['chain'],'chain-count-quarantine',slots,count_bad,particles,bytes(64),cb)
 assert struct.unpack_from('<I',count_bad,12)[0]==0,'stream count mismatch must quarantine'
 reverse_cb=emitter();struct.pack_into('<I',reverse_cb,168,3)
 reverse_slots,_,_=chain(stages['chain'],'chain-reverse',bytes(192),words(0xFFFFFFFF,0xFFFFFFFF,0,1,9,0,0,0),particle(0)+particle(1)+particle(0)+particle(0,False),words(0,1,100,0,1,1,101,0,2,1,102,0),reverse_cb)
 assert struct.unpack_from('<I',reverse_slots,2*48+24)[0]==0,'chain reversal must sever outgoing edge'
 # Deliberately corrupted stream identity must latch device quarantine and invalidate every endpoint.
 bad=bytearray(stream);struct.pack_into('<I',bad,16,8)
 slots,bad,counters=chain(stages['chain'],'chain-generation-quarantine',slots,bad,particles,bytes(64),cb)
 assert struct.unpack_from('<I',bad,12)[0]==0,'generation quarantine'
 prepare=run('prepare-quarantine',stages['prepare'],srvs=[(0,64,particles),(1,64,bytes(64)),(2,48,slots),(3,32,bad)],uavs=[(0,64,bytes([0xCD])*256)],cbs=[(3,0,cb)])
 assert all(struct.unpack_from('<I',prepare[0],i*64+44)[0]==0 for i in range(4)),'GPU quarantine must reach Prepare through t3'
 # Reset only the admitted local quota, reinitializing its own freelist and stream identity.
 reset=run('chain-local-reset',stages['chain-reset'],uavs=[(0,64,particles),(1,4,words(3,3,3,3)),(2,4,words(0)),(3,48,slots),(4,32,bad)],cbs=[(3,0,cb)])
 assert reset[0]==bytes(256) and reset[1]==words(0,1,2,3) and reset[2]==words(4),'local reset main/freelist'
 assert struct.unpack_from('<4I',reset[4])==(0xFFFFFFFF,0xFFFFFFFF,0,1),'local reset stream'
 # History endpoints include the replaceable head; outgoing original-point edges own subdivision ranges.
 history=bytearray(192)
 for i,(x,previous,nxt,flags,arc) in enumerate([(10,0xFFFFFFFF,1,1,0),(20,0,2,3,10),(25,1,0xFFFFFFFF,3,15)]):
  struct.pack_into('<4f',history,i*64,x,0,0,0)
  struct.pack_into('<4I',history,i*64+16,9,0,i,0)
  struct.pack_into('<4f',history,i*64+32,arc,0,arc/15,0)
  struct.pack_into('<4I',history,i*64+48,previous,nxt,flags,3)
 hcb=emitter();struct.pack_into('<I',hcb,0,0);struct.pack_into('<4I',hcb,16,0,2,0,0);struct.pack_into('<I',hcb,188,1|(3<<2))
 endpoints=run('history-prepare',stages['prepare'],srvs=[(1,64,history)],uavs=[(0,64,bytes(192))],cbs=[(3,0,hcb)])[0]
 assert all(struct.unpack_from('<I',endpoints,i*64+44)[0]==1 and struct.unpack_from('<I',endpoints,i*64+48)[0]==3 for i in range(3)),'history valid/dense flags offsets'
 segments=run('history-segments',stages['segments'],srvs=[(0,64,endpoints)],uavs=[(0,16,bytes(128)),(1,4,bytes(32))],cbs=[(3,0,hcb)])[0]
 values=[struct.unpack_from('<4I',segments,i*16) for i in range(8)]
 assert values[0]==(0,1,0,2) and values[1]==(0,1,1,2) and values[4]==(1,2,0,1),'actual subdivision references'
 assert all(values[i][3]==0 for i in (2,3,5,6,7)),'unused fixed-budget references invalid'
 struct.pack_into('<f',hcb,80,1)
 overflow=run('history-subdivision-overflow',stages['segments'],srvs=[(0,64,endpoints)],uavs=[(0,16,bytes(128)),(1,4,bytes(32))],cbs=[(3,0,hcb)])
 assert all(struct.unpack_from('<I',overflow[0],i*16+12)[0]==0 for i in range(8)) and struct.unpack_from('<I',overflow[1],16)[0]==2,'unrepresentable edges are omitted and counted, not stretched'
 # Execute the production compensated arc helper, including an addend larger than the anchor.
 helper=(ROOT/'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/Ribbon.hlsli').read_bytes();helper_sha=hashlib.sha256(helper).hexdigest()[:12];(OUT/('ribbon-helper-'+helper_sha+'.hlsli')).write_bytes(helper)
 arc_source=OUT/('ribbon_producer_arc_probe-'+helper_sha+'.hlsl');arc_binary=OUT/('ribbon_producer_arc_probe-'+helper_sha+'.dxbc')
 arc_source.write_text('#include "GPUParticles/Ribbon.hlsli"\nStructuredBuffer<float4> inputValues:register(t0);RWStructuredBuffer<float2> outputValues:register(u0);[numthreads(1,1,1)]void main(uint3 id:SV_DispatchThreadID){float4 value=inputValues[0];outputValues[0]=RibbonArcAdd(value.xy,value.z);}\n',encoding='utf-8')
 arc_compile=subprocess.run([str(FXC),'/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/D','WINPC','/D','DX11','/D','COMPUTESHADER','/I',str(ROOT/'CommunityShaders/features/GPUParticles/Shaders'),'/Fo',str(arc_binary),str(arc_source)],capture_output=True)
 (OUT/('arc-helper-'+helper_sha+'.compile.log')).write_bytes(arc_compile.stdout+arc_compile.stderr)
 if arc_compile.returncode:raise RuntimeError('arc helper compilation failed, NOT behavior RED')
 arc_result=run('arc-helper-'+helper_sha,arc_binary,srvs=[(0,16,struct.pack('<4f',.001,0,1000000,0))],uavs=[(0,8,bytes(8))])[0]
 arc_high,arc_low=struct.unpack('<2f',arc_result)
 assert abs((float(arc_high)+arc_low)-1000000.001)<1e-7,('compensated world arc lost small anchor',arc_high,arc_low)
 # Same assertions against a successfully compiled wrong connection algorithm.
 source=ROOT/'CommunityShaders/features/GPUParticles/Shaders/GPUParticles/RibbonChainCS.hlsl'
 text=source.read_text();old='node.connected=RibbonEqual(tail.generation,node.generation)&&RibbonEqual(RibbonAdd(tail.sequence,1),sequence)?1u:0u;'
 assert old in text
 mutant=OUT/'chain-connected-mutant.hlsl';mutant.write_text(text.replace(old,'node.connected=1u;'),encoding='utf-8')
 binary=OUT/'chain-connected-mutant.dxbc'
 args=[str(FXC),'/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/D','WINPC','/D','DX11','/D','COMPUTESHADER','/I',str(ROOT/'CommunityShaders/features/GPUParticles/Shaders'),'/I',str(ROOT/'CommunityShaders/package/Shaders'),'/Fo',str(binary),str(mutant)]
 p=subprocess.run(args,capture_output=True);(OUT/'chain-mutant.compile.log').write_bytes(p.stdout+p.stderr)
 if p.returncode:raise RuntimeError('mutant failed compilation, not behavior RED')
 rejected=False
 try:case(binary,'chain-mutant-red')
 except AssertionError as e:rejected=True;(OUT/'chain-mutant.assertion.log').write_text(str(e),encoding='utf-8')
 assert rejected,'compiled connection mutant survived'
 result={'status':'PASS','stages':[str(v.relative_to(ROOT)) for v in stages.values()],'compiled_connection_mutant_rejected':True,'quarantine_prepare':True,'source_sha256':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in [source,source.with_name('RibbonPrepareCS.hlsl'),source.with_name('RibbonSegmentsCS.hlsl'),source.with_name('Ribbon.hlsli')]}}
 (OUT/'producer-kernels.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8');print(json.dumps(result))
if __name__=='__main__':
 try:main()
 except Exception:
  import traceback,datetime
  (OUT/('producer-kernels-failure-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S')+'.log')).write_text(traceback.format_exc(),encoding='utf-8')
  raise
