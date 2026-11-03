#define NOMINMAX
#include <d3d11.h>
#include <cstdio>
#include <stdexcept>
#include "ParticleLightState.h"
using namespace ParticleShadowDiagnostics;
static int checks, failures;
static void Expect(bool value, const char* name) { ++checks; if (!value) { ++failures; std::printf("FAIL %s\n", name); } }
int main()
{
 WriteTrace trace;
 int queries=0;
 auto query=[&] { ++queries; WriteEvent e; e.kind=WriteKind::Draw; e.light.identity=11; e.depthView=22; e.resource=33; e.viewportCount=1; e.viewports[0]={0,0,1024,512,0,1}; return e; };
 trace.Draw(7,11,query);
 Expect(queries==0 && trace.count==0,"unarmed never queries D3D");
 trace.Arm();
 trace.Draw(7,11,query);
 Expect(queries==0,"armed waits for complete main shadow entry");
 trace.Begin(8);
 Expect(trace.status==WriteStatus::Collecting && trace.frame==8,"armed begins next main frame");
 trace.Draw(8,0,query);
 Expect(queries==0,"no local scope never queries");
 trace.Draw(8,11,query); trace.Draw(8,11,query);
 Expect(queries==2 && trace.count==1 && trace.events[0].draws==2,"same light DSV viewport aggregates");
 WriteEvent changed=query(); changed.viewports[0].TopLeftY=512; trace.Add(8,changed);
 Expect(trace.count==2,"second hemisphere viewport remains distinct");
 changed=query(); changed.depthView=23; trace.Add(8,changed);
 Expect(trace.count==3,"different DSV remains distinct");
 changed=query(); changed.light.identity=12; trace.Add(8,changed);
 Expect(trace.count==4,"different light remains distinct");
 trace.EndProducer();
 auto endedQueries=queries; trace.Draw(8,11,query);
 Expect(queries==endedQueries,"after main producer ends unrelated shadows never query");
 WriteEvent consumed; consumed.kind=WriteKind::Consume; consumed.light.identity=11; consumed.draws=0; trace.Add(8,consumed);
 Expect(trace.count==5 && trace.events[4].kind==WriteKind::Consume,"consume snapshots remain observable after producer ends");
 for (unsigned i=0;i<200;++i) { WriteEvent e; e.kind=WriteKind::RenderEntry; e.light.identity=100+i; trace.Add(8,e); }
 Expect(trace.count==trace.events.size() && trace.truncated,"fixed capacity reports truncation");
 trace.Begin(9);
 Expect(trace.status==WriteStatus::Complete && trace.frame==8,"next frame completes rather than replacing evidence");
 auto oldQueries=queries; trace.Draw(9,11,query);
 Expect(queries==oldQueries,"completed never queries D3D");
 trace.Arm(); trace.Begin(10);
 Expect(trace.count==0 && !trace.truncated && trace.frame==10,"rearm clears old evidence");
 trace.Draw(11,11,query);
 Expect(trace.count==0 && trace.status==WriteStatus::Complete,"stale frame never masquerades as captured frame");
 Expect(currentWriteLight==0,"scope initially clear");
 { WriteLightScope outer(41); Expect(currentWriteLight==41,"outer scope sets light");
   try { WriteLightScope inner(42); Expect(currentWriteLight==42,"nested scope sets light"); throw std::runtime_error("test"); } catch (...) {}
   Expect(currentWriteLight==41,"exception restores outer light"); }
 Expect(currentWriteLight==0,"outer exit restores empty light");
 WriteTrace scoped; scoped.Arm();
 try {
   WriteProducerScope main(scoped,20);
   Expect(scoped.producerActive,"main scope opens query window");
   { WriteProducerScope nested(scoped,20); }
   Expect(scoped.producerActive,"nested producer restores outer query window");
   throw std::runtime_error("producer exception");
 } catch (...) {}
 Expect(!scoped.producerActive && scoped.status==WriteStatus::Collecting,"producer exception closes only draw window");
 WriteEvent directional; directional.kind=WriteKind::RenderEntry; directional.light.identity=50; directional.light.lightTypeFlags=1;
 scoped.Add(20,directional);
 Expect(scoped.count==0,"directional lights do not occupy local event budget");
 // A/B/A must preserve overwrite chronology rather than revisiting an older event.
 WriteEvent a=query(), b=a; b.viewports[0].TopLeftY=512;
 WriteTrace ordered; ordered.Arm(); ordered.Begin(30);
 ordered.Add(30,a); ordered.Add(30,b); ordered.Add(30,a);
 Expect(ordered.count==3 && ordered.events[0].draws==1 && ordered.events[1].viewports[0].TopLeftY==512 && ordered.events[2].viewports[0].TopLeftY==0,"A B A preserves all three ordered writes");
 WriteTrace phases; phases.Arm(); phases.Begin(30);
 WriteEvent exit=a, entry=a; exit.kind=WriteKind::RenderExit; entry.kind=WriteKind::RenderEntry;
 phases.Add(30,a); phases.Add(30,exit); phases.Add(30,entry); phases.Add(30,a);
 Expect(phases.count==4 && phases.events[0].draws==1 && phases.events[1].kind==WriteKind::RenderExit && phases.events[2].kind==WriteKind::RenderEntry && phases.events[3].kind==WriteKind::Draw,"draws never merge across Render exit entry boundary");
 a.depth={4,45,0,1,1,true};
 auto distinctMetadata=[&](const WriteEvent& changedEvent,const char* name) {
   WriteTrace local; local.Arm(); local.Begin(30); local.Add(30,a); local.Add(30,changedEvent);
   Expect(local.count==2 && local.events[0].draws==1,name);
 };
 b=a; b.depth.dimension=3; distinctMetadata(b,"same DSV address changed dimension stays distinct");
 b=a; b.depth.format=40; distinctMetadata(b,"same DSV address changed format stays distinct");
 b=a; b.depth.mip=1; distinctMetadata(b,"same DSV address changed mip stays distinct");
 b=a; b.depth.firstSlice=2; distinctMetadata(b,"same DSV address changed first slice stays distinct");
 b=a; b.depth.sliceCount=2; distinctMetadata(b,"same DSV address changed array size stays distinct");
 b=a; b.depth.arrayView=false; distinctMetadata(b,"same DSV address changed array interpretation stays distinct");
 b=a; b.texture.width=2048; distinctMetadata(b,"same resource address changed texture dimensions stays distinct");
 b=a; b.texture.textureFormat=40; distinctMetadata(b,"same resource address changed texture format stays distinct");
 b=a; b.light.shadowMapCount=2; distinctMetadata(b,"changed light shadow map count stays distinct");
 // A dropped event is also a chronology boundary; never merge back across it.
 WriteTrace full; full.Arm(); full.Begin(30);
 for (unsigned i=0;i<63;++i) { WriteEvent boundary; boundary.kind=WriteKind::RenderEntry; boundary.light.identity=100+i; full.Add(30,boundary); }
 b=a; b.viewports[0].TopLeftY=512;
 full.Add(30,a); full.Add(30,b); full.Add(30,a);
 Expect(full.count==64 && full.truncated && full.events[63].draws==1,"overflow never coalesces across an omitted write");
 // Poison union members: non-array dimensions must not interpret array members.
 for (unsigned dim=0;dim<=7;++dim) {
   D3D11_DEPTH_STENCIL_VIEW_DESC d{}; d.ViewDimension=static_cast<D3D11_DSV_DIMENSION>(dim); d.Texture2DArray={3,4,5};
   const auto r=DecodeDepthView(d);
   Expect(r.arrayView==(dim==2 || dim==4 || dim==6),"only array dimensions expose array fields");
   if (dim==2 || dim==4) Expect(r.mip==3 && r.firstSlice==4 && r.sliceCount==5,"array decodes correct union");
   else if(dim==6) Expect(r.mip==0 && r.firstSlice==3 && r.sliceCount==4,"MS array decodes correct union");
   else Expect(r.firstSlice==0 && r.sliceCount==0,"non-array never reads array union");
   if(dim==1 || dim==2 || dim==3) Expect(r.mip==3,"non-MS mip is decoded");
   if(dim==5 || dim==0 || dim==7) Expect(r.mip==0,"MS unknown dimensions have no mip");
 }
 ParticleLightState::ShadowOwnership gate{11,33,8,1,true};
 Expect(gate.Ready(11,33,8,0,8) && !gate.Ready(11,33,9,0,8) && !gate.Ready(12,33,8,0,8),"original ownership gate unchanged");
 std::printf("WRITE_TRACE checks=%d failures=%d\n",checks,failures);
 return failures?1:0;
}
