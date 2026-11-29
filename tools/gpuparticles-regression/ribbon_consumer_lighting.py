"""Actual UpdatePointLighting control-flow adapter; endpoint shader math is tested separately."""
import ribbon_consumer_gpu as h
root=h.ROOT;out=h.OUT
text=(root/'tools/gpuparticles-regression/particle_lighting_point_execution_probe.cpp').read_text(encoding='utf-8')
production=(root/'CommunityShaders/src/Features/GPUParticlesPointLighting.h').read_text(encoding='utf-8')
production=production.replace('#include "LightLimitFix.h"','').replace('#include "InverseSquareLighting.h"','')
(out/'ribbon_consumer_point_under_test.h').write_text(production,encoding='utf-8')
text=text.replace('static unsigned compileCalls=0;','static unsigned compileCalls=0,shadowCaptures=0,endpointCalls=0;static bool endpointFailure=false;')
text=text.replace('if(failShadow)throw','++shadowCaptures;if(failShadow)throw')
text=text.replace(' ID3D11ShaderResourceView* UpdatePointLighting(ParticleLighting::Frame& frame);',''' struct RibbonBoundary {bool available=false,pointReady=false;uint32_t pointCount=2;}ribbonConsumer;
 void EvaluateRibbonPointLighting(ID3D11ShaderResourceView* const* inputs,ID3D11Buffer* parameters){++endpointCalls;if(!parameters || inputs[0]!=(particleBuffer?particleBuffer->srv.get():nullptr))throw std::runtime_error("mismatched frozen input boundary");ribbonConsumer.pointReady=ribbonConsumer.available&&!endpointFailure;}
 ID3D11ShaderResourceView* UpdatePointLighting(ParticleLighting::Frame& frame);''')
text=text.replace('#include "particle_lighting_point_execution_under_test.h"','#include "ribbon_consumer_point_under_test.h"')
text=text.replace(' unsigned messages=0;',''' particles.emitters[0].litAmount=1;particles.ribbonConsumer.available=true;particles.bufferCapacity=0;particles.particleBuffer.reset();auto captures=shadowCaptures;auto endpointBefore=endpointCalls;result=invoke();check(!result.first&&result.second.point.available&&particles.ribbonConsumer.pointReady,"history-only endpoint admission has no main buffer or capacity");check(shadowCaptures==captures+1&&endpointCalls==endpointBefore+1,"single frozen shadow capture feeds endpoint boundary");
 particles.bufferCapacity=64;particles.particleBuffer=ParticlePointDetail::MakeBuffer(64,64,false,"main");endpointFailure=true;captures=shadowCaptures;result=invoke();check(result.first&&result.second.point.available&&!particles.ribbonConsumer.pointReady,"endpoint failure preserves healthy main point result");check(shadowCaptures==captures+1,"mixed outputs do not recapture engine shadows");endpointFailure=false;
 unsigned messages=0;''')
(out/'ribbon_consumer_lighting.cpp').write_text(text,encoding='utf-8')
print('Generated actual shared-snapshot control-flow adapter; endpoint numerical kernel covered independently')
