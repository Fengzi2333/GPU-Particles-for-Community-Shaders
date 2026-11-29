#include <cmath>
#include <iostream>
#include <map>
#include <string>
#include <stdexcept>
#ifdef RIBBON_PRODUCTION_CHRONO_CONTEXT
#include <chrono>
using namespace std::chrono;
#endif
#ifdef RIBBON_BAD_PARSER
namespace GPUParticlesRibbon { inline bool Number(const char*, double& value) { value = 0; return true; } }
#else
#include "GPUParticlesRibbon.h"
#endif
static unsigned assertions;
static void Check(bool value, const char* message) { ++assertions; if (!value) throw std::runtime_error(message); }
int main() try {
 using namespace GPUParticlesRibbon;
 double n=0;
 Check(!Number("nan",n),"nonfinite must be rejected");
 Check(!Number("2garbage",n),"partial scalar must be rejected");
 Check(!Number("1e-5000",n),"underflow must not masquerade as explicit zero");
 Check(Number(" 2.5 ",n)&&n==2.5,"complete scalar");
#ifndef RIBBON_BAD_PARSER
 std::map<std::string,std::string> input;
 unsigned warnings=0;
 auto parse=[&] {return Parse([&](const char*,const char* key)->const char* {auto i=input.find(key);return i==input.end()?nullptr:i->second.c_str();},[&](const char*,const char*,const std::string&){++warnings;});};
 auto c=parse();Check(c.historyCapacity==128&&c.subdivisions==16,"defaults");
 Check(PublicationFlags(0)==1&&PublicationFlags(262143)==1048573,"dense flags exact 18-bit encoding");
 bool overflow=false;try{PublicationFlags(262144);}catch(const std::overflow_error&){overflow=true;}Check(overflow,"dense overflow rejected");
 input={{"HistoryCapacity","-1"},{"SampleTime","nan"},{"SampleDistance","0"},{"ReferenceDirection","0,0,0"},{"Facing","nope"},{"JoinLimit","9"}};
 c=parse();Check(c.historyCapacity==128&&c.sampleTime>0&&c.reference.z==1&&c.facing==0&&c.joinLimit==2&&warnings==5,"invalid fields fall back");
 input={{"SampleTime","0"},{"SampleDistance","0"}};c=parse();Check(c.sampleTime>0&&c.sampleDistance==8,"both thresholds disabled rejected");
 Check(!Budget(0,0,65537,1,16).valid,"chain quota rejected, not truncated");
 Check(!Budget(65536,4,0,0,64).valid,"point/segment hard budget");
 Check(!Budget(UINT64_MAX,1,0,0,64).valid,"wide overflow inputs rejected before multiply");
 Check(Budget(128,1,0,0,16).endpoints==129,"history temporary endpoint capacity");
 Check(Budget(128,1,0,0,16).cpuBytes==9752,"CPU birth-time storage is included in 72B history budget");
 Config timing;timing.historyCapacity=8;timing.sampleTime=.25f;timing.sampleDistance=100;timing.lifetime=100;History oneFrame,twoFrames;oneFrame.Initialize(timing,0,1);twoFrames.Initialize(timing,1,2);Source linear;linear.valid=true;linear.identity=1;linear.position={0,0,0};oneFrame.Advance(timing,linear,0,false,1);twoFrames.Advance(timing,linear,0,false,2);linear.position.x=8;oneFrame.Advance(timing,linear,1,false,1);linear.position.x=4;twoFrames.Advance(timing,linear,.5,false,2);linear.position.x=8;twoFrames.Advance(timing,linear,.5,false,2);Check(oneFrame.count==5&&twoFrames.count==5&&oneFrame.points[1].position.x==2&&std::abs(oneFrame.points[1].age-.75f)<1e-6,"time thresholds interpolate known chord");for(unsigned i=0;i<5;++i)Check(oneFrame.points[i].position.x==twoFrames.points[i].position.x&&oneFrame.points[i].age==twoFrames.points[i].age,"dt partition numerical reference");
 timing.sampleTime=1;timing.sampleDistance=2;History distanceFirst;distanceFirst.Initialize(timing,2,3);linear.position.x=0;distanceFirst.Advance(timing,linear,0,false,3);linear.position.x=8;distanceFirst.Advance(timing,linear,1,false,3);Check(distanceFirst.count==5,"distance OR triggers before time threshold");
 Config precise;precise.lifetime=2;History smallStep;smallStep.Initialize(precise,0,1);linear.position.x=0;smallStep.Advance(precise,linear,0,false,1);smallStep.Advance(precise,linear,1,false,1);for(unsigned i=0;i<100;++i)smallStep.Advance(precise,linear,1e-8,false,1);Check(smallStep.points[0].age>1,"double birth clock preserves sub-float-ulp dt");
 Config cfg;cfg.historyCapacity=3;cfg.sampleTime=0;cfg.sampleDistance=2;cfg.breakDistance=100;cfg.lifetime=100;
 History h;h.Initialize(cfg,0,1);Source source;source.valid=true;source.identity=1;source.position={10,0,0};
 h.Advance(cfg,source,0,false,1);Check(h.count==1,"first source anchors nonzero");
 source.position={15,0,0};h.Advance(cfg,source,1,false,1);
 Check(h.count==3&&h.points[3].flags==3,"samples plus temporary head");
 Check(std::abs(h.points[3].position.x-15)<1e-6,"temporary follows source");
 double before=h.arc;source.position={20,0,0};h.Advance(cfg,source,1,false,1);
 Check(h.count==3&&h.arc>before,"ring wrap retains arc");
 unsigned count=h.count;h.Advance(cfg,source,1,false,1);Check(h.count==count,"stationary no duplicate samples");
 auto old=h.generation;source.identity=2;h.Advance(cfg,source,0,false,2);Check(h.generation!=old,"node rebind new generation");
 source.valid=false;h.Advance(cfg,source,1,false,2);Check(h.points[3].flags==0,"missing source no temporary head");
 source.valid=true;source.position={30,0,0};h.Advance(cfg,source,0,false,3);Check(h.generation==3,"recovery new generation");
 auto age=h.points[h.tail].age;source.position={90,0,0};h.Advance(cfg,source,5,true,3);Check(h.points[h.tail].age==age,"paused age frozen");
 h.Advance(cfg,source,0,false,3);Check(h.points[3].flags==0,"paused movement not bridged");
 cfg.maxSamples=1;source.position={98,0,0};h.Advance(cfg,source,1,false,4);Check(h.budgetBreaks>0&&h.points[3].flags==0,"budget exhaustion breaks unknown remainder");
 Config spaced;spaced.historyCapacity=8;spaced.sampleTime=0;spaced.sampleDistance=1000;spaced.breakDistance=10;spaced.lifetime=100;
 History sparse;sparse.Initialize(spaced,0,10);Source moving;moving.valid=true;moving.identity=1;moving.position={0,0,0};sparse.Advance(spaced,moving,0,false,10);moving.position.x=6;sparse.Advance(spaced,moving,1,false,11);moving.position.x=12;sparse.Advance(spaced,moving,1,false,12);
 Check(sparse.points.back().flags==0&&sparse.generation==12,"candidate head gap must break even with short frame motion");
 moving.position.x=1000;sparse.Advance(spaced,moving,1,false,13);Check(sparse.generation==13&&sparse.points.back().flags==0&&sparse.teleportBreaks>=2,"teleport starts at current source without filling chord");
 Config expired;expired.historyCapacity=8;expired.sampleTime=0;expired.sampleDistance=1;expired.lifetime=.1f;History restart;restart.Initialize(expired,0,30);moving.position.x=0;restart.Advance(expired,moving,0,false,30);restart.Advance(expired,moving,1,false,31);moving.position.x=5;restart.Advance(expired,moving,.1,false,32);Check(restart.count>0,"movement recovers after all historical points expire");
 Config folded;folded.historyCapacity=8;folded.sampleTime=0;folded.sampleDistance=1;folded.lifetime=100;History turn;turn.Initialize(folded,0,20);moving.position.x=0;turn.Advance(folded,moving,0,false,20);moving.position.x=2;turn.Advance(folded,moving,1,false,21);moving.position.x=1;turn.Advance(folded,moving,1,false,22);Check((turn.points[3].flags&2u)==0,"180 degree reversal must sever outgoing edge");
#endif
 std::cout<<"PASS assertions="<<assertions<<'\n';return 0;
} catch(const std::exception& e) {std::cout<<"ASSERTION: "<<e.what()<<'\n';return 1;}
