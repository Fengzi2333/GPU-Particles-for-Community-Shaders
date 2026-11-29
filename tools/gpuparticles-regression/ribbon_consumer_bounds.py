"""Actual maximum new dispatch rows; no production allocation or CPU simulation substitute."""
import ribbon_consumer_gpu as h
import struct,json
p=h.cases.p;g=h.g
checks=[]
def check(ok,name):
    assert ok,name
    checks.append(name)
count=1048576;capacity=16384
config=p.configuration(source=0,capacity=capacity,subdivisions=64,spawn=0)
points=bytearray(64*(capacity+1));points[(capacity-1)*64:capacity*64]=p.endpoint((0.,0.,10.),tangent=(0.,0.,1.),next_slot=capacity);points[capacity*64:]=p.endpoint((0.,0.,20.),tangent=(0.,0.,1.),previous=capacity-1,connected=1)
segments=bytearray(16*count);segments[-16:]=g.u4([capacity-1,capacity,63,64])
shader=g.compile_shader('consumer-sort-max-dispatch',h.cases.PREFIX+'RibbonSortBuildCS.hlsl','cs_5_0')
result=g.execute('consumer-sort-max-dispatch',shader,0,srvs=[(0,64,points),(1,16,segments)],uavs=[(0,4,bytes(count*4)),(1,4,bytes(count*4))],cbs=[(1,0,g.frame()),(3,0,config),(4,0,g.u4([0,0,count,0]))],dispatch=(1024,4,1))
check(struct.unpack_from('<I',result[0],0)[0]==0xFFFFFFFF,'first invalid dense segment explicitly overwritten')
check(struct.unpack_from('<I',result[0],count*4-4)[0]==0x800FFFFF,'maximum D final row writes complete tagged identity')
distance=10+(63.5/64)*10
expected=32767-(struct.unpack('<I',struct.pack('<f',distance))[0]>>16)
check(struct.unpack_from('<I',result[1],count*4-4)[0]==expected,'maximum D final subsegment midpoint radial key')
point_count=262144;parameters=bytearray(192);g.putu(parameters,176,0,0,point_count,7)
shader=g.compile_shader('consumer-point-max-dispatch',h.cases.PREFIX+'RibbonPointLightingCS.hlsl','cs_5_0')
result=g.execute('consumer-point-max-dispatch',shader,0,srvs=[(0,64,bytes(point_count*64))],uavs=[(0,16,bytes(point_count*16))],cbs=[(0,0,parameters),(5,0,bytes(4096)),(6,0,bytes(4096)),(12,0,bytes(4096))],dispatch=(1024,4,1))[0]
check(struct.unpack_from('<3fI',result,0)==(0.,0.,0.,7),'invalid first endpoint writes neutral current epoch')
check(struct.unpack_from('<3fI',result,(point_count-1)*16)==(0.,0.,0.,7),'maximum N final row writes neutral current epoch')
(h.OUT/'dispatch-bounds.json').write_text(json.dumps({'status':'PASS','checks':checks,'maximum_segments':count,'maximum_endpoints':point_count,'dispatches':[[1024,4,1],[1024,4,1]]},indent=2)+'\n',encoding='utf-8')
print('PASS',len(checks),'maximum new dispatch boundary assertions')
