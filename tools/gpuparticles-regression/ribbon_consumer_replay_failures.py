"""Re-execute retained pre-fix DXBC; explicitly not a claim that overwritten first raw output survived."""
import ribbon_consumer_gpu as h
import hashlib,json,math
p=h.cases.p;g=h.g
label='consumer-geometry-expanded-1794407633686448500'
binary=h.OUT/'runtime-candidate-bytecode'/(label+'.bin')
assert binary.is_file()
config=bytearray(p.configuration(source=0,capacity=2,spawn=0));g.putu(config,4,1);g.putf(config,96,1,0,0);g.putu(config,8,1,0);g.putf(config,88,0);g.putu(config,108,1)
points=p.endpoint((0.,0.,10.),age=.25,tangent=(0.,0.,1.),length=0,next_slot=1)+p.endpoint((0.,0.,14.),age=.25,tangent=(0.,0.,1.),length=1,previous=0,connected=1)
records=g.execute('consumer-invalid-repeat-red-replay',binary,1,srvs=[(0,64,g.particle()),(1,4,g.u4([0x80000000])),(2,272,g.render_data()),(6,64,points),(7,16,g.u4([0,1,0,1])),(8,192,bytes(config))],cbs=[(1,0,g.frame()),(3,0,h.cases.ribbon_draw())])
assert any(r['COLOR0']!=(0,0,0,0) for r in records)
receipt={'status':'RED_REPLAY_CONFIRMED','original_raw_preserved':False,'note':'Initial same-label raw response was overwritten before timestamped execute artifacts were introduced. This is a separately named replay of retained original compiled DXBC, not the first raw response.','shader_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),'nonfinite_uv_components':sum(not math.isfinite(v) for r in records for v in r['TEXCOORD0']),'failure':'invalid repeat length was not hidden','source_sha256':{name:hashlib.sha256((h.OUT/'source-snapshots'/label/name).read_bytes()).hexdigest() for name in ['entry.hlsl','RibbonRender.hlsli','Ribbon.hlsli']}}
(h.OUT/'invalid-repeat-red-replay.json').write_text(json.dumps(receipt,indent=2)+'\n',encoding='utf-8')
print('RED REPLAY CONFIRMED: retained pre-fix DXBC still exposes invalid repeat length; nonfinite UV count',receipt['nonfinite_uv_components'])
