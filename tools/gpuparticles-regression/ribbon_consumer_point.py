"""Real new endpoint CS, existing shared light evaluator, and actual VS interpolation."""
import ribbon_consumer_gpu as h
import struct,json
p=h.cases.p;g=h.g
def run():
    shader=g.compile_shader('consumer-endpoint-point',h.cases.PREFIX+'RibbonPointLightingCS.hlsl','cs_5_0')
    light=bytearray(80);g.putf(light,0,1,1,1,1);g.putf(light,16,10,.1,1,.01);g.putu(light,64,1<<11,0,0,0)
    parameters=bytearray(192);g.putu(parameters,176,1,0,2,7)
    points=p.endpoint((0.,0.,0.),tangent=(1.,0.,0.),next_slot=1)+p.endpoint((3.,0.,0.),tangent=(1.,0.,0.),previous=0,connected=1)
    result=g.execute('consumer-endpoint-point',shader,0,srvs=[(0,64,points),(1,80,bytes(light)),(2,4,g.u4([0])),(3,16,bytes(16)),(4,96,bytes(96)),(5,96,bytes(96))],uavs=[(0,16,bytes(32))],cbs=[(0,0,bytes(parameters)),(5,0,bytes(4096)),(6,0,bytes(4096)),(12,0,bytes(4096))])[0]
    values=[struct.unpack_from('<3fI',result,i*16) for i in range(2)]
    assert all(abs(v-1)<1e-5 for v in values[0][:3]),values
    assert all(abs(v-.91)<1e-5 for v in values[1][:3]),values
    assert values[0][3]==values[1][3]==7,values
    vs=g.compile_shader('consumer-point-interpolated-vs',h.cases.PREFIX+'RenderVS.hlsl','vs_5_0',('GPUPARTICLES_RIBBON_RENDER','GPUPARTICLES_SORTED_LIST'))
    config=bytearray(p.configuration(source=0,capacity=2,spawn=0));g.putu(config,4,1);g.putf(config,96,0,1,0)
    records=g.execute('consumer-point-subsegment-vs',vs,1,srvs=[(1,4,g.u4([0x80000000])),(2,272,g.render_data()),(6,64,points),(7,16,g.u4([0,1,0,2])),(8,192,bytes(config)),(9,16,result)],cbs=[(1,0,g.frame()),(3,0,h.cases.ribbon_draw(flags=3))])
    assert all(abs(v-.955)<1e-5 for v in records[2]['TEXCOORD7']),records
    stale=bytearray(result);g.putu(stale,12,6);g.putu(stale,28,6)
    records=g.execute('consumer-point-stale-epoch-vs',vs,1,srvs=[(1,4,g.u4([0x80000000])),(2,272,g.render_data()),(6,64,points),(7,16,g.u4([0,1,0,2])),(8,192,bytes(config)),(9,16,bytes(stale))],cbs=[(1,0,g.frame()),(3,0,h.cases.ribbon_draw(flags=3))])
    assert all(r['TEXCOORD7']==(0,0,0) for r in records),records
    (h.OUT/'point.json').write_text(json.dumps({'status':'PASS','endpoint_values':values,'checks':['real shared GatherPointLighting distance falloff','endpoint epoch=current frame','SourceHistory no main-slot input','actual VS endpoint interpolation at subsegment boundary','stale epoch selects zero']},indent=2)+'\n',encoding='utf-8')
    print('PASS 5 endpoint point-light assertions')
if __name__=='__main__':run()
