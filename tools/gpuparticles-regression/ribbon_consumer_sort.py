"""Worker real mixed-reference sort evidence, using only read-only host protocol."""
import ribbon_consumer_gpu as harness
import struct,json
from pathlib import Path
g=harness.g;p=harness.cases.p
PREFIX=harness.cases.PREFIX
checks=[]
def check(value,name):
    assert value,name
    checks.append(name)
def run():
    old=g.compile_shader('consumer-old-build',PREFIX+'SortBuildCS.hlsl','cs_5_0')
    new=g.compile_shader('consumer-ribbon-build',PREFIX+'RibbonSortBuildCS.hlsl','cs_5_0')
    positions=[90.,10.,70.,30.]
    particles=b''.join(g.particle((0.,0.,z)) for z in positions)
    output=g.execute('consumer-old-build',old,0,srvs=[(0,64,particles)],uavs=[(0,4,bytes(28)),(1,4,bytes(28))],cbs=[(0,0,g.emitter(quota=4)),(1,0,g.frame())])
    points=b''.join(p.endpoint((0.,0.,z),tangent=(0.,0.,-1.),length=i/3,arc=(float(i),0.),previous=i-1 if i else p.INVALID,next_slot=i+1 if i<3 else p.INVALID,connected=int(i>0)) for i,z in enumerate([85.,75.,25.,15.]))
    refs=b''.join(g.u4([i,i+1,0,1]) for i in range(3))
    config=p.configuration(source=0,capacity=3,subdivisions=1,spawn=0)
    output=g.execute('consumer-mixed-build',new,0,srvs=[(0,64,points),(1,16,refs)],uavs=[(0,4,output[0]),(1,4,output[1])],cbs=[(1,0,g.frame()),(3,0,config),(4,0,g.u4([4,0,3,0]))])
    slots=list(struct.unpack('<7I',output[0]));keys=list(struct.unpack('<7I',output[1]))
    check(slots==[0,1,2,3,0x80000000,0x80000001,0x80000002],'disjoint old slot and segment output ranges')
    expected=[32767-(struct.unpack('<I',struct.pack('<f',z))[0]>>16) for z in positions+[80.,50.,20.]]
    check(keys==expected,'unchanged radial key and segment midpoint')
    histogram=g.compile_shader('consumer-histogram',PREFIX+'SortHistogramCS.hlsl','cs_5_0')
    scan=g.compile_shader('consumer-scan',PREFIX+'SortScanCS.hlsl','cs_5_0')
    scatter=g.compile_shader('consumer-scatter',PREFIX+'SortScatterCS.hlsl','cs_5_0')
    hist=g.execute('consumer-histogram',histogram,0,srvs=[(0,4,output[1])],uavs=[(0,4,bytes(4*32768))],cbs=[(0,0,g.emitter(quota=7))])
    prefix=g.execute('consumer-scan',scan,0,uavs=[(0,4,hist[0])])
    final=g.execute('consumer-scatter',scatter,0,srvs=[(0,4,output[1]),(1,4,output[0]),(2,4,prefix[0])],uavs=[(0,4,bytes(4*32768)),(1,4,bytes(28))],cbs=[(0,0,g.emitter(quota=7))])
    check(list(struct.unpack('<7I',final[1]))==[0,0x80000000,2,0x80000001,3,0x80000002,1],'real shared counting-sort interleaves typed identities')
    (harness.OUT/'sort.json').write_text(json.dumps({'status':'PASS','checks':checks},indent=2)+'\n',encoding='utf-8')
    print('PASS',len(checks),'mixed sort assertions')
if __name__=='__main__':run()
