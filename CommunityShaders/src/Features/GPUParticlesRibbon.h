#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

namespace GPUParticlesRibbon
{
 constexpr uint32_t Invalid = UINT32_MAX, MaximumPoints = 262144, MaximumSegments = 1048576;
 struct Vector { float x=0,y=0,z=0; };
 struct UInt4 { uint32_t x=0,y=0,z=0,w=0; };
 struct Float4 { float x=0,y=0,z=0,w=0; };
 enum class SourceKind : uint32_t { SourceHistory, ParticleChain };
 struct Config {
  SourceKind source=SourceKind::SourceHistory;
  uint32_t historyCapacity=128,maxSamples=16,facing=0,widthDriver=0,colorDriver=0,uvMode=0,subdivisions=16;
  float sampleTime=1.f/60.f,sampleDistance=8,lifetime=1,breakDistance=512,angle=0,speed=0,repeatLength=64,segmentLength=64,joinLimit=2;
  Vector reference{0,0,1};
 };
 struct HistoryPoint {
  Vector position; float age=0;
  uint32_t generationLow=0,generationHigh=0,sequenceLow=0,sequenceHigh=0;
  float arcHigh=0,arcLow=0,normalizedLength=0,twist=0;
  uint32_t previous=Invalid,next=Invalid,flags=0,emitterDense=0;
 };
 struct ChainSlot {
  uint32_t generationLow=0,generationHigh=0,sequenceLow=0,sequenceHigh=0;
  uint32_t previous=Invalid,next=Invalid,connected=0,valid=0;
  float arcHigh=0,arcLow=0; uint32_t componentStart=Invalid,componentEnd=Invalid;
 };
 struct BirthReceipt { uint32_t slot=Invalid,valid=0,sequenceLow=0,sequenceHigh=0; };
 struct ChainStream { uint32_t head=Invalid,tail=Invalid,count=0,valid=1,generationLow=0,generationHigh=0,lastSequenceLow=0,lastSequenceHigh=0; };
 struct Endpoint {
  Vector position; float age=0; Vector tangent; float normalizedLength=0;
  float arcHigh=0,arcLow=0,twist=0;uint32_t valid=0;
  uint32_t emitterDense=0,previous=Invalid,next=Invalid,connected=0;
 };
 struct Segment { uint32_t endpointA=Invalid,endpointB=Invalid,subdivisionIndex=0,subdivisionCount=0; };
 struct EmitterData {
  UInt4 mode,ranges,render,generation;
  Float4 sampling,geometry;
  Vector reference;uint32_t uvMode=0;
  Float4 orientation{0,0,0,1};
  Vector previousSource;uint32_t sourceValid=0;
  Vector currentSource;float deltaTime=0;
  UInt4 birth,publication;
 };
 struct SortOutput { uint32_t sortOutputBase=0,segmentBase=0,entryCount=0,emitterDense=0; };
#define RIBBON_OFFSET(T,F,O) static_assert(offsetof(T,F)==O)
 RIBBON_OFFSET(Vector,x,0);RIBBON_OFFSET(Vector,y,4);RIBBON_OFFSET(Vector,z,8);
 RIBBON_OFFSET(UInt4,x,0);RIBBON_OFFSET(UInt4,y,4);RIBBON_OFFSET(UInt4,z,8);RIBBON_OFFSET(UInt4,w,12);RIBBON_OFFSET(Float4,x,0);RIBBON_OFFSET(Float4,y,4);RIBBON_OFFSET(Float4,z,8);RIBBON_OFFSET(Float4,w,12);
 RIBBON_OFFSET(HistoryPoint,position,0);RIBBON_OFFSET(HistoryPoint,age,12);RIBBON_OFFSET(HistoryPoint,generationLow,16);RIBBON_OFFSET(HistoryPoint,generationHigh,20);RIBBON_OFFSET(HistoryPoint,sequenceLow,24);RIBBON_OFFSET(HistoryPoint,sequenceHigh,28);RIBBON_OFFSET(HistoryPoint,arcHigh,32);RIBBON_OFFSET(HistoryPoint,arcLow,36);RIBBON_OFFSET(HistoryPoint,normalizedLength,40);RIBBON_OFFSET(HistoryPoint,twist,44);RIBBON_OFFSET(HistoryPoint,previous,48);RIBBON_OFFSET(HistoryPoint,next,52);RIBBON_OFFSET(HistoryPoint,flags,56);RIBBON_OFFSET(HistoryPoint,emitterDense,60);
 RIBBON_OFFSET(ChainSlot,generationLow,0);RIBBON_OFFSET(ChainSlot,generationHigh,4);RIBBON_OFFSET(ChainSlot,sequenceLow,8);RIBBON_OFFSET(ChainSlot,sequenceHigh,12);RIBBON_OFFSET(ChainSlot,previous,16);RIBBON_OFFSET(ChainSlot,next,20);RIBBON_OFFSET(ChainSlot,connected,24);RIBBON_OFFSET(ChainSlot,valid,28);RIBBON_OFFSET(ChainSlot,arcHigh,32);RIBBON_OFFSET(ChainSlot,arcLow,36);RIBBON_OFFSET(ChainSlot,componentStart,40);RIBBON_OFFSET(ChainSlot,componentEnd,44);
 RIBBON_OFFSET(BirthReceipt,slot,0);RIBBON_OFFSET(BirthReceipt,valid,4);RIBBON_OFFSET(BirthReceipt,sequenceLow,8);RIBBON_OFFSET(BirthReceipt,sequenceHigh,12);
 RIBBON_OFFSET(ChainStream,head,0);RIBBON_OFFSET(ChainStream,tail,4);RIBBON_OFFSET(ChainStream,count,8);RIBBON_OFFSET(ChainStream,valid,12);RIBBON_OFFSET(ChainStream,generationLow,16);RIBBON_OFFSET(ChainStream,generationHigh,20);RIBBON_OFFSET(ChainStream,lastSequenceLow,24);RIBBON_OFFSET(ChainStream,lastSequenceHigh,28);
 RIBBON_OFFSET(Endpoint,position,0);RIBBON_OFFSET(Endpoint,age,12);RIBBON_OFFSET(Endpoint,tangent,16);RIBBON_OFFSET(Endpoint,normalizedLength,28);RIBBON_OFFSET(Endpoint,arcHigh,32);RIBBON_OFFSET(Endpoint,arcLow,36);RIBBON_OFFSET(Endpoint,twist,40);RIBBON_OFFSET(Endpoint,valid,44);RIBBON_OFFSET(Endpoint,emitterDense,48);RIBBON_OFFSET(Endpoint,previous,52);RIBBON_OFFSET(Endpoint,next,56);RIBBON_OFFSET(Endpoint,connected,60);
 RIBBON_OFFSET(Segment,endpointA,0);RIBBON_OFFSET(Segment,endpointB,4);RIBBON_OFFSET(Segment,subdivisionIndex,8);RIBBON_OFFSET(Segment,subdivisionCount,12);
 RIBBON_OFFSET(EmitterData,mode,0);RIBBON_OFFSET(EmitterData,ranges,16);RIBBON_OFFSET(EmitterData,render,32);RIBBON_OFFSET(EmitterData,generation,48);RIBBON_OFFSET(EmitterData,sampling,64);RIBBON_OFFSET(EmitterData,geometry,80);RIBBON_OFFSET(EmitterData,reference,96);RIBBON_OFFSET(EmitterData,uvMode,108);RIBBON_OFFSET(EmitterData,orientation,112);RIBBON_OFFSET(EmitterData,previousSource,128);RIBBON_OFFSET(EmitterData,sourceValid,140);RIBBON_OFFSET(EmitterData,currentSource,144);RIBBON_OFFSET(EmitterData,deltaTime,156);RIBBON_OFFSET(EmitterData,birth,160);RIBBON_OFFSET(EmitterData,publication,176);
 RIBBON_OFFSET(SortOutput,sortOutputBase,0);RIBBON_OFFSET(SortOutput,segmentBase,4);RIBBON_OFFSET(SortOutput,entryCount,8);RIBBON_OFFSET(SortOutput,emitterDense,12);
 static_assert(sizeof(HistoryPoint)==64&&sizeof(ChainSlot)==48&&sizeof(BirthReceipt)==16&&sizeof(ChainStream)==32&&sizeof(Endpoint)==64&&sizeof(Segment)==16&&sizeof(EmitterData)==192&&sizeof(SortOutput)==16);
#undef RIBBON_OFFSET
 /** @brief Encode a compact Ribbon index without touching the original emitter index. */
 inline uint32_t PublicationFlags(uint32_t dense) { if(dense>=MaximumPoints)throw std::overflow_error("Ribbon dense index");return 1u|(dense<<2); }
 /** @brief Reject nonfinite source coordinates before sampling or interpolation. */
 inline bool Finite(Vector a) {return std::isfinite(a.x)&&std::isfinite(a.y)&&std::isfinite(a.z);}
 /** @brief Measure world distance in double precision without float subtraction overflow. */
 inline double Distance(Vector a,Vector b) {return std::hypot(double(a.x)-b.x,double(a.y)-b.y,double(a.z)-b.z);}
 /** @brief Interpolate only the known frame chord, never an inferred curved path. */
 inline Vector Lerp(Vector a,Vector b,double t) {return {float(double(a.x)+(double(b.x)-a.x)*t),float(double(a.y)+(double(b.y)-a.y)*t),float(double(a.z)+(double(b.z)-a.z)*t)};}
 /** @brief Detect near-opposite incident edges without imposing a material-facing axis. */
 inline bool ForwardTurn(Vector a,Vector b,Vector c) {double first=Distance(a,b),second=Distance(b,c);if(first<=1e-6||second<=1e-6)return true;double dot=(double(b.x)-a.x)*(double(c.x)-b.x)+(double(b.y)-a.y)*(double(c.y)-b.y)+(double(b.z)-a.z)*(double(c.z)-b.z);return dot/(first*second)>-.999;}
 /** @brief Remove surrounding INI whitespace without accepting a partial value. */
 inline std::string_view Trim(std::string_view s) {auto p=s.find_first_not_of(" \t\r\n");return p==s.npos?std::string_view{}:s.substr(p,s.find_last_not_of(" \t\r\n")-p+1);}
 /** @brief Parse a complete finite scalar, rejecting trailing text and overflow. */
 inline bool Number(std::string_view text,double& value) {text=Trim(text);if(text.empty())return false;std::string copy(text);char* end=nullptr;errno=0;value=std::strtod(copy.c_str(),&end);return errno!=ERANGE&&end==copy.c_str()+copy.size()&&std::isfinite(value)&&std::abs(value)<=std::numeric_limits<float>::max();}
 /** @brief Compare documented ASCII enum spellings, case-insensitively. */
 inline bool Equal(std::string_view a,std::string_view b) {a=Trim(a);if(a.size()!=b.size())return false;for(size_t i=0;i<a.size();++i){char c=a[i];if(c>='A'&&c<='Z')c=char(c-'A'+'a');char d=b[i];if(d>='A'&&d<='Z')d=char(d-'A'+'a');if(c!=d)return false;}return true;}
 /** @brief Parse all Ribbon-only fields with explicit field-local fallback. */
 template<class Get,class Warn> Config Parse(Get get,Warn warn) {
  Config c;
  auto warning=[&](const char* key){warn("Ribbon",key,std::string("documented default"));};
  auto scalar=[&](const char* key,float fallback,double minimum,double maximum,bool zero=false){auto p=get("Ribbon",key);double n;if(!p)return fallback;if(!Number(p,n)||!((zero&&n==0)||(n>=minimum&&n<=maximum))){warning(key);return fallback;}return float(n);};
  auto integer=[&](const char* key,uint32_t fallback,uint32_t minimum,uint32_t maximum){auto p=get("Ribbon",key);if(!p)return fallback;auto s=Trim(p);uint32_t n=0;auto r=std::from_chars(s.data(),s.data()+s.size(),n);if(r.ec!=std::errc{}||r.ptr!=s.data()+s.size()||n<minimum||n>maximum){warning(key);return fallback;}return n;};
  auto enumeration=[&](const char* key,std::initializer_list<const char*> names){auto p=get("Ribbon",key);if(!p)return 0u;uint32_t n=0;for(auto name:names){if(Equal(p,name))return n;++n;}warning(key);return 0u;};
  c.source=SourceKind(enumeration("PointSource",{"SourceHistory","ParticleChain"}));
  c.historyCapacity=integer("HistoryCapacity",128,2,65536);c.maxSamples=integer("MaxSamplesPerFrame",16,1,256);c.subdivisions=integer("MaxSubdivisions",16,1,64);
  c.sampleTime=scalar("SampleTime",c.sampleTime,.0001,3600,true);c.sampleDistance=scalar("SampleDistance",8,.001,1000000,true);
  if(c.sampleTime==0&&c.sampleDistance==0){c.sampleTime=1.f/60;c.sampleDistance=8;warning("SampleTime/SampleDistance");}
  c.lifetime=scalar("Lifetime",1,.001,3600);c.breakDistance=scalar("BreakDistance",512,.001,1000000);
  c.facing=enumeration("Facing",{"Camera","World","Emitter"});c.widthDriver=enumeration("WidthDriver",{"Age","Length"});c.colorDriver=enumeration("ColorDriver",{"Age","Length"});c.uvMode=enumeration("UVMode",{"Stretch","Tile"});
  c.angle=scalar("TwistAngle",0,-360000,360000);c.speed=scalar("TwistSpeed",0,-360000,360000);c.repeatLength=scalar("RepeatLength",64,.001,1000000);c.segmentLength=scalar("MaxSegmentLength",64,.001,1000000);c.joinLimit=scalar("JoinLimit",2,1,8);
  if(auto p=get("Ribbon","ReferenceDirection")){auto s=Trim(p);double values[3]{};bool good=true;for(unsigned i=0;i<3;++i){auto comma=s.find(',');if((i<2)==(comma==s.npos)){good=false;break;}auto part=i==2?s:s.substr(0,comma);if(!Number(part,values[i])||std::abs(values[i])>1000000){good=false;break;}if(i<2)s=s.substr(comma+1);}double length=std::hypot(values[0],values[1],values[2]);if(!good||length<1e-6)warning("ReferenceDirection");else c.reference={float(values[0]/length),float(values[1]/length),float(values[2]/length)};}
  const char* historyKeys[]={"HistoryCapacity","MaxSamplesPerFrame","SampleTime","SampleDistance","Lifetime"};
  if(c.source==SourceKind::ParticleChain)for(auto key:historyKeys)if(get("Ribbon",key))warn("Ribbon",key,std::string("not applicable to ParticleChain"));
  if(c.source==SourceKind::SourceHistory){
   const std::pair<const char*,const char*> unused[]={{"Emitter","MaxParticles"},{"Emission","SpawnRate"},{"Emission","SpawnRateDistance"},{"Emission","MaxSpawnPerFrame"},{"Life","LifeMin"},{"Life","LifeMax"},{"Velocity","SpeedMin"},{"Velocity","SpeedMax"},{"Velocity","Spread"},{"Velocity","Direction"},{"Forces","Gravity"},{"Burst","Count"},{"Burst","Interval"},{"Burst","Cycles"},{"Shape","Type"},{"Shape","Mode"},{"Shape","Radius"},{"Shape","HalfExtents"},{"Shape","SurfaceBias"},{"Shape","Jitter"},{"Shape","Height"},{"Shape","Angle"},{"Shape","Cloud"},{"Shape","File"},{"Shape","Scale"}};
   for(auto [section,key]:unused)if(get(section,key))warn(section,key,std::string("not applicable to SourceHistory"));
  }
  return c;
 }
 struct BudgetResult {bool valid=false;uint64_t endpoints=0,segments=0,gpuBytes=0,cpuBytes=0;};
 /** @brief Check exact additional logical bytes; callers add draw/sort capacity before allocation. */
 inline BudgetResult Budget(uint64_t history,uint64_t historyStreams,uint64_t chain,uint64_t chainStreams,uint64_t subdivisions,uint64_t maxBirth=0,uint64_t sortIncrement=0,uint64_t draws=0,uint64_t oldConstants=0) {
  BudgetResult b;if(history>MaximumPoints||historyStreams>MaximumPoints||chain>MaximumPoints||chainStreams>MaximumPoints||subdivisions<1||subdivisions>64||maxBirth>65536||draws>MaximumPoints||oldConstants>MaximumPoints||sortIncrement>UINT32_MAX)return b;
  if(chainStreams&&chain>65536*chainStreams)return b;
  b.endpoints=history+historyStreams+chain;b.segments=(history+chain)*subdivisions;auto streams=historyStreams+chainStreams;
  b.gpuBytes=64*(history+historyStreams)+48*chain+16*maxBirth+32*chainStreams+80*b.endpoints+16*b.segments+208*streams+32*draws+304*oldConstants+32+12*sortIncrement+192;
  b.cpuBytes=72*(history+historyStreams)+464*streams+32*draws+304*oldConstants;
  b.valid=b.endpoints<=MaximumPoints&&b.segments<=MaximumSegments&&b.gpuBytes<=256ull*1024*1024;return b;
 }
 struct Source {Vector position;Float4 orientation{0,0,0,1};uint64_t identity=0;bool valid=false;};
 struct History {
  std::vector<HistoryPoint> points;
  std::vector<double> birthTimes;
  double simulationTime=0;
  uint32_t tail=0,count=0,dense=0;uint64_t generation=0,sequence=0,sourceIdentity=0;
  double arc=0,timeRemainder=0,distanceRemainder=0,phase=0;
  Vector previous{};bool sourceValid=false,pausedPreviously=false,needsBreak=false;
  uint64_t budgetBreaks=0,teleportBreaks=0,missingSources=0;
  /** @brief Allocate only this stream's fixed historical ring plus replaceable head. */
  void Initialize(const Config& c,uint32_t index,uint64_t identity) {points.assign(size_t(c.historyCapacity)+1,{});birthTimes.assign(points.size(),0);simulationTime=0;tail=count=0;dense=index;generation=identity;sequence=0;arc=timeRemainder=distanceRemainder=0;phase=c.angle*0.017453292519943295;sourceValid=pausedPreviously=needsBreak=false;}
  /** @brief Append one persistent identity, evicting only the oldest ring entry. */
  void Push(const Config& c,Vector p,float age,bool connected) {
   if(sequence==UINT64_MAX)throw std::overflow_error("Ribbon sequence exhausted");
   uint32_t index;if(count==c.historyCapacity){index=tail;tail=(tail+1)%c.historyCapacity;}else{index=(tail+count)%c.historyCapacity;++count;}
   auto& point=points[index];point={};point.position=p;point.age=age;birthTimes[index]=simulationTime-age;point.generationLow=uint32_t(generation);point.generationHigh=uint32_t(generation>>32);point.sequenceLow=uint32_t(sequence);point.sequenceHigh=uint32_t(sequence++>>32);point.arcHigh=float(arc);point.arcLow=float(arc-double(point.arcHigh));point.flags=1u|(connected?2u:0u);point.emitterDense=dense;
  }
  /** @brief Advance known source motion once; paused/missing sources never become origin samples. */
  void Advance(const Config& c,const Source& source,double dt,bool paused,uint64_t nextGeneration) {
   if(!std::isfinite(dt)||dt<0)throw std::invalid_argument("Ribbon invalid simulation dt");
   if(points.size()!=size_t(c.historyCapacity)+1||birthTimes.size()!=points.size())throw std::logic_error("Ribbon history layout mismatch");
   if(paused){previous=source.position;pausedPreviously=true;return;}
   points[c.historyCapacity]={};
   simulationTime+=dt;
   if(!std::isfinite(simulationTime))throw std::overflow_error("Ribbon simulation clock exhausted");
   for(uint32_t j=0;j<count;++j){uint32_t i=(tail+j)%c.historyCapacity;points[i].age=float(simulationTime-birthTimes[i]);}
   while(count&&simulationTime-birthTimes[tail]>=c.lifetime){points[tail].flags=0;tail=(tail+1)%c.historyCapacity;--count;}
   phase=std::remainder(phase+c.speed*0.017453292519943295*dt,6.283185307179586);
   bool valid=source.valid&&Finite(source.position);
   if(!valid){sourceValid=false;needsBreak=true;++missingSources;Rebuild(c);return;}
   bool start=!sourceValid||source.identity!=sourceIdentity||needsBreak||count==0;
   if(pausedPreviously){previous=source.position;pausedPreviously=false;needsBreak=true;start=true;}
   double travel=Distance(previous,source.position);
   if(!start&&travel>c.breakDistance){start=true;++teleportBreaks;}
   if(start){generation=nextGeneration;sourceIdentity=source.identity;timeRemainder=distanceRemainder=0;arc=0;Push(c,source.position,0,false);needsBreak=false;sourceValid=true;previous=source.position;Rebuild(c);return;}
   double fraction=0;uint32_t samples=0;bool exhausted=false;
   while(fraction<1){double remaining=1-fraction;double t=2;
    if(c.sampleTime>0&&dt>0)t=std::min(t,std::max(0.0,(c.sampleTime-timeRemainder)/dt));
    if(c.sampleDistance>0&&travel>0)t=std::min(t,std::max(0.0,(c.sampleDistance-distanceRemainder)/travel));
    if(t>remaining||travel<=1e-6){timeRemainder=std::min(double(c.sampleTime>0?c.sampleTime:3600),timeRemainder+dt*remaining);distanceRemainder+=travel*remaining;break;}
    if(samples==c.maxSamples){exhausted=true;break;}
    fraction+=t;timeRemainder+=dt*t;distanceRemainder+=travel*t;
    Vector p=Lerp(previous,source.position,fraction);uint32_t lastSampleIndex=(tail+count-1)%c.historyCapacity;
    double length=count?Distance(points[lastSampleIndex].position,p):0;
    if(length>1e-6){bool connected=length<=c.breakDistance;if(connected)arc+=length;else{generation=nextGeneration;arc=0;++teleportBreaks;}Push(c,p,float(dt*(1-fraction)),connected);++samples;}
    timeRemainder=distanceRemainder=0;
    if(t==0&&length<=1e-6)continue;
   }
   if(exhausted){++budgetBreaks;needsBreak=true;timeRemainder=distanceRemainder=0;}
   else if(count){auto lastSampleIndex=(tail+count-1)%c.historyCapacity;double length=Distance(points[lastSampleIndex].position,source.position);if(length>c.breakDistance){generation=nextGeneration;arc=0;timeRemainder=distanceRemainder=0;++teleportBreaks;Push(c,source.position,0,false);}else if(length>1e-6){auto& p=points[c.historyCapacity];p=points[lastSampleIndex];p.position=source.position;p.age=0;double a=arc+length;p.arcHigh=float(a);p.arcLow=float(a-double(p.arcHigh));p.previous=lastSampleIndex;p.next=Invalid;p.flags=3;}}
   previous=source.position;sourceValid=true;Rebuild(c);
  }
  /** @brief Build explicit ring-independent adjacency and current per-component length. */
  void Rebuild(const Config& c) {
   uint32_t previousIndex=Invalid;
   for(uint32_t j=0;j<count;++j){uint32_t i=(tail+j)%c.historyCapacity;auto& p=points[i];p.previous=Invalid;p.next=Invalid;p.twist=float(phase);if(previousIndex!=Invalid&&points[previousIndex].previous!=Invalid&&!ForwardTurn(points[points[previousIndex].previous].position,points[previousIndex].position,p.position))p.flags&=~2u;if(previousIndex!=Invalid&&(p.flags&2)&&p.generationLow==points[previousIndex].generationLow&&p.generationHigh==points[previousIndex].generationHigh){p.previous=previousIndex;points[previousIndex].next=i;}else p.flags&=~2u;previousIndex=i;}
   if(points[c.historyCapacity].flags&&previousIndex!=Invalid&&points[previousIndex].previous!=Invalid&&!ForwardTurn(points[points[previousIndex].previous].position,points[previousIndex].position,points[c.historyCapacity].position))points[c.historyCapacity].flags=0;
   if(points[c.historyCapacity].flags){auto& p=points[c.historyCapacity];p.twist=float(phase);if(previousIndex!=Invalid){p.previous=previousIndex;points[previousIndex].next=c.historyCapacity;}else p.flags=0;}
   for(uint32_t j=0;j<count;++j){uint32_t first=(tail+j)%c.historyCapacity;if(points[first].previous!=Invalid)continue;uint32_t componentEndIndex=first;for(uint32_t k=0;k<=count&&points[componentEndIndex].next!=Invalid;++k)componentEndIndex=points[componentEndIndex].next;double start=double(points[first].arcHigh)+points[first].arcLow;double total=double(points[componentEndIndex].arcHigh)+points[componentEndIndex].arcLow-start;uint32_t i=first;for(uint32_t k=0;k<=count;++k){points[i].normalizedLength=total>1e-9?float((double(points[i].arcHigh)+points[i].arcLow-start)/total):0;if(points[i].next==Invalid)break;i=points[i].next;}}
  }
 };
}
