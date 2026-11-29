from pathlib import Path
import hashlib, json, struct, subprocess, sys
ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'CommunityShaders/build/ALL/ribbon-20261111/worker'
OUT.mkdir(parents=True,exist_ok=True)
FXC=Path(r'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe')
HOST=OUT.parent/'gpu_host.exe'
def words(*v): return struct.pack('<'+'I'*len(v),*v)
def floats(*v): return struct.pack('<'+'f'*len(v),*v)
def run(label, shader, srvs=(),uavs=(),cbs=(),dispatch=(1,1,1)):
 req=OUT/(label+'.request.bin'); resp=OUT/(label+'.response.bin')
 data=words(0x31504758,0,len(srvs),len(uavs),len(cbs),*dispatch,4,1)
 for group in (srvs,uavs,cbs):
  for slot,stride,payload in group: data+=words(slot,stride,len(payload))+payload
 req.write_bytes(data)
 p=subprocess.run([str(HOST),str(shader),str(req),str(resp)],capture_output=True)
 (OUT/(label+'.host.log')).write_bytes(p.stdout+p.stderr)
 if p.returncode: raise RuntimeError('host execution failed: '+p.stdout.decode(errors='replace')+p.stderr.decode(errors='replace'))
 blob=resp.read_bytes(); magic,mode,count=struct.unpack_from('<3I',blob); assert magic==0x31504758 and mode==0
 pos=12; results={}
 for _ in range(count):
  slot,size=struct.unpack_from('<2I',blob,pos);pos+=8;results[slot]=blob[pos:pos+size];pos+=size
 return results

def compile_stage(label,name,defines=()):
 src=ROOT/'CommunityShaders/features/GPUParticles/Shaders/GPUParticles'/name
 sha=hashlib.sha256(src.read_bytes()).hexdigest()
 dependencies=[src,src.with_name('Ribbon.hlsli'),src.with_name('GPUParticles.hlsli'),ROOT/'CommunityShaders/package/Shaders/Common/Random.hlsli']
 fingerprint=hashlib.sha256(b''.join(p.read_bytes() for p in dependencies)).hexdigest()[:12]
 binary=OUT/(label+'-'+fingerprint+'.dxbc')
 (OUT/(label+'-'+fingerprint+'.source.hlsl')).write_bytes(src.read_bytes())
 (OUT/(label+'-'+fingerprint+'.identity.json')).write_text(json.dumps({str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in dependencies},indent=2)+'\n',encoding='utf-8')
 args=[str(FXC),'/nologo','/T','cs_5_0','/E','main','/O3','/Ges','/D','WINPC','/D','DX11','/D','COMPUTESHADER']
 for d in defines: args+=['/D',d]
 args+=['/I',str(ROOT/'CommunityShaders/features/GPUParticles/Shaders'),'/I',str(ROOT/'CommunityShaders/package/Shaders'),'/Fo',str(binary),str(src)]
 p=subprocess.run(args,capture_output=True);(OUT/(label+'.compile.log')).write_bytes(p.stdout+p.stderr);(OUT/(label+'-'+fingerprint+'.compile.log')).write_bytes(p.stdout+p.stderr)
 if p.returncode: raise RuntimeError('compile failed: '+p.stdout.decode(errors='replace')+p.stderr.decode(errors='replace'))
 (OUT/(label+'.dxbc')).write_bytes(binary.read_bytes())
 return binary,sha

def emit(label):
 binary,sha=compile_stage(label,'EmitCS.hlsl',['GPUPARTICLES_RIBBON_CHAIN=1'])
 emitter=bytearray(304)
 struct.pack_into('<4f',emitter,16,0,0,1,0)
 struct.pack_into('<4f',emitter,48,1,1,0,0)
 struct.pack_into('<2f',emitter,192,1,1)
 struct.pack_into('<4I',emitter,224,0,4,4,0)
 struct.pack_into('<4f',emitter,240,1,1,1,1)
 struct.pack_into('<4f',emitter,256,1,1,1,0)
 struct.pack_into('<4I',emitter,272,0,1,0,0)
 frame=bytearray(304);struct.pack_into('<f',frame,0,.1);struct.pack_into('<I',frame,8,7)
 ribbon=bytearray(192);struct.pack_into('<4I',ribbon,160,0xFFFFFFFE,3,4,16)
 sentinel=bytes([0xCD])*64
 result=run(label,binary,uavs=[(0,64,bytes(256)),(1,4,words(2,0,3,1)),(2,4,words(2)),(3,16,sentinel)],cbs=[(0,0,emitter),(1,0,frame),(3,0,ribbon)])
 receipts=[struct.unpack_from('<4I',result[3],i*16) for i in range(4)]
 expected=[(0xFFFFFFFE,3),(0xFFFFFFFF,3),(0,4),(1,4)]
 assert all(r[2:]==seq for r,seq in zip(receipts,expected)),('receipt sequence/carry missing',receipts)
 assert sum(r[1]==1 for r in receipts)==2,('success receipt count',receipts)
 assert all(r[1] in (0,1) and (r[1]==1 or r[0]==0xFFFFFFFF) for r in receipts),('failure receipt must overwrite sentinel',receipts)
 assert sorted(r[0] for r in receipts if r[1])==[0,2],receipts
 return {'source_sha256':sha,'receipts':receipts,'assertions':4}
if __name__=='__main__':
 label=sys.argv[1] if len(sys.argv)>1 else 'emit-green'
 try:
  result=emit(label);result['status']='PASS';print(json.dumps(result));code=0
 except Exception as e:
  result={'status':'FAIL','error':str(e)};print(json.dumps(result));code=1
 (OUT/(label+'.json')).write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')
 sys.exit(code)
