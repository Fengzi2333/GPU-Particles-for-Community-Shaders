#pragma once
#include "GPUParticlesTransmittanceCaptureProbes.h"
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <cmath>
#include <set>

namespace GPUParticlesTransmittance
{
	/** @brief Request-only, same-input/same-DXBC SO replay; not capture of the original production draw. */
	class CaptureStages
	{
		template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
	public:
		using Status = CaptureProbes::Status;
	private:
		struct Stage {
			Ptr<ID3D11GeometryShader> shader;
			Ptr<ID3D11Buffer> output, staging;
			Ptr<ID3D11Query> query;
			D3D11_QUERY_DATA_SO_STATISTICS statistics{};
			bool queryReady=false, ready=false, numeric=false;
			uint64_t fingerprint=0, bytevectorHash=0;
			size_t bytevectorSize=0;
			std::vector<uint32_t> words;
		};
		std::array<Stage,2> stages;
		Status status=Status::NotRequested;
		HRESULT hr=S_OK;
		std::string detail;
		uint32_t frame=0,lastPoll=UINT32_MAX,slices=0,slot=0,metadata=0;
		std::array<uint64_t,2> expected{};
		bool queued=false,decoded=false;
		uint32_t draws=0,copies=0,queries=0;
		static void Check(HRESULT h){if(FAILED(h))throw h;}
		bool Waiting() const{return status==Status::Pending||status==Status::NotReady;}
		void Fail(const char* why,HRESULT h){status=Status::Error;detail=why;hr=h;}
		static uint64_t Hash(const std::vector<uint8_t>& bytes){uint64_t h=14695981039346656037ull;for(auto b:bytes){h^=b;h*=1099511628211ull;}return h;}
		static bool Identity(uint32_t raw,bool numeric,uint32_t& value)
		{
			if(!numeric){value=raw;return value<=4194303u;}
			float f;std::memcpy(&f,&raw,4);
			if(!std::isfinite(f)||f<0||f>4194303.f||std::floor(f)!=f)return false;
			value=uint32_t(f);return true;
		}
		void Prepare(ID3D11Device* d,UINT index,const std::vector<uint8_t>& bytes)
		{
			auto& s=stages[index];
			Ptr<ID3D11ShaderReflection> reflection;Check(D3DReflect(bytes.data(),bytes.size(),__uuidof(ID3D11ShaderReflection),reinterpret_cast<void**>(reflection.GetAddressOf())));
			D3D11_SHADER_DESC desc{};Check(reflection->GetDesc(&desc));bool identity=false,slice=index==0;
			for(UINT i=0;i<desc.OutputParameters;++i){D3D11_SIGNATURE_PARAMETER_DESC p{};Check(reflection->GetOutputParameterDesc(i,&p));
				if(_stricmp(p.SemanticName,"TEXCOORD")==0&&p.SemanticIndex==0){
					identity=(index==0?p.Mask==15:(p.Mask==3||p.Mask==15))&&p.Stream==0&&(p.ComponentType==D3D_REGISTER_COMPONENT_UINT32||(index==1&&p.ComponentType==D3D_REGISTER_COMPONENT_FLOAT32));s.numeric=p.ComponentType==D3D_REGISTER_COMPONENT_FLOAT32;
				}
				if(index==1&&p.SystemValueType==D3D_NAME_RENDER_TARGET_ARRAY_INDEX)slice=p.Mask!=0&&(p.Mask&(p.Mask-1))==0&&p.Stream==0&&p.ComponentType==D3D_REGISTER_COMPONENT_UINT32;
			}
			if(!identity||!slice){Unsupported("unsupported VS/GS output reflection");return;}
			if(index==1&&desc.BoundResources!=0){Unsupported("GS resources are not captured by this narrow replay");return;}
			if(index==1&&(desc.GSOutputTopology!=D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP||desc.GSMaxOutputVertexCount!=4)){Unsupported("requires original four-vertex triangle strip GS");return;}
			const D3D11_SO_DECLARATION_ENTRY declaration[]{{0,"TEXCOORD",0,0,BYTE(index==0?4:2),0},{0,"SV_RenderTargetArrayIndex",0,0,1,0}};
			const UINT stride=index==0?16:12;
			Check(d->CreateGeometryShaderWithStreamOutput(bytes.data(),bytes.size(),declaration,index==0?1:2,&stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,&s.shader));
			Util::SetResourceName(s.shader.Get(),index==0?"GPUParticles::StageVSPassthroughSO":"GPUParticles::StageGSSO");
			D3D11_BUFFER_DESC bd{};bd.ByteWidth=index==0?128*16:128*6*12;bd.BindFlags=D3D11_BIND_STREAM_OUTPUT;Check(d->CreateBuffer(&bd,nullptr,&s.output));Util::SetResourceName(s.output.Get(),"GPUParticles::StageSOBuffer");
			bd.BindFlags=0;bd.Usage=D3D11_USAGE_STAGING;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Check(d->CreateBuffer(&bd,nullptr,&s.staging));Util::SetResourceName(s.staging.Get(),"GPUParticles::StageSOReadback");
			D3D11_QUERY_DESC q{D3D11_QUERY_SO_STATISTICS,0};Check(d->CreateQuery(&q,&s.query));Util::SetResourceName(s.query.Get(),"GPUParticles::StageSOStatistics");
		}
	public:
		/** @brief CPU-only request initialization. */
		void Request(uint32_t f){frame=f;status=Status::Pending;}
		/** @brief Independent outstanding evidence, including after the PS replay has completed. */
		bool InFlight() const{return Waiting();}
		/** @brief Refuse unsupported input without inventing zero-valued records. */
		void Unsupported(const char* why){if(Waiting()){status=Status::Unsupported;detail=why;}}
		/** @brief Explicit lifecycle cancellation. */
		void Invalidate(){if(status!=Status::NotRequested)status=Status::Invalidated;decoded=false;}
		/** @brief Observe expected producer identity and refuse unknown inherited SO offsets before any replay binds. */
		void Observe(ID3D11DeviceContext* c,uint32_t particle,uint32_t volume,uint64_t vs,uint64_t gs)
		{
			if(!Waiting())return;slot=particle;metadata=volume;expected={vs,gs};
			ID3D11Buffer* targets[4]{};c->SOGetTargets(4,targets);bool bound=false;for(auto* target:targets)if(target){bound=true;target->Release();}
			if(bound)Unsupported("inherited SO target: conservative no-takeover policy (append restoration deliberately not used)");
		}
		/** @brief Submit two small no-raster SO draws after production/c calibration, under the existing graphics/compute guards. */
		template<class Bind>
		void Submit(ID3D11Device* d,ID3D11DeviceContext* c,uint32_t count,Bind bind) noexcept
		{
			if(!Waiting()||queued)return;
			try{
				if(!count||count>128){Unsupported("unsupported slice count");return;}slices=count;
				ID3D11Buffer* targets[4]{};c->SOGetTargets(4,targets);bool bound=false;for(auto* target:targets)if(target){bound=true;target->Release();}if(bound){Unsupported("inherited SO target at replay");return;}
				Ptr<ID3D11Predicate> predicate;BOOL comparison=FALSE;c->GetPredication(&predicate,&comparison);if(predicate){Unsupported("inherited predication");return;}
				std::array<std::vector<uint8_t>,2> bytes;
				for(UINT i=0;i<2;++i){Ptr<ID3D11DeviceChild> shader;shader.Attach(Util::CompileShader(i==0?L"Data\\Shaders\\GPUParticles\\TransmittanceDeltaVS.hlsl":L"Data\\Shaders\\GPUParticles\\TransmittanceDeltaGS.hlsl",{},i==0?"vs_5_0":"gs_5_0","main",&stages[i].fingerprint,&bytes[i]));
					if(!shader||bytes[i].empty())throw E_FAIL;
					stages[i].bytevectorHash=Hash(bytes[i]);stages[i].bytevectorSize=bytes[i].size();
					if(!expected[i]||stages[i].fingerprint!=expected[i]||stages[i].bytevectorHash!=expected[i]){Unsupported("recompiled DXBC mismatch with actual producer; not same instruction chain");return;}
				}
				for(UINT i=0;i<2;++i){Prepare(d,i,bytes[i]);if(!Waiting())return;}
				struct RestoreSO {ID3D11DeviceContext* c;~RestoreSO(){c->SOSetTargets(0,nullptr,nullptr);}} restore{c};
				for(auto& s:stages){bind();Bindings::UnbindOutputs(c);c->PSSetShader(nullptr,nullptr,0);c->GSSetShader(s.shader.Get(),nullptr,0);auto* output=s.output.Get();const UINT offset=0;c->SOSetTargets(1,&output,&offset);c->Begin(s.query.Get());++queries;c->DrawInstanced(1,slices,0,0);++draws;c->End(s.query.Get());++queries;c->SOSetTargets(0,nullptr,nullptr);c->CopyResource(s.staging.Get(),s.output.Get());++copies;}
				queued=true;status=Status::NotReady;
			}catch(HRESULT h){Fail("stage SO setup/submission failed",h);}catch(...){Fail("stage SO exception",E_FAIL);}
		}
		/** @brief Finite subsequent-frame polling, never flushing or blocking. Query proves records before any zero is interpreted. */
		void Poll(ID3D11DeviceContext* c,uint32_t current) noexcept
		{
			if(!Waiting()||current==frame||current==lastPoll)return;lastPoll=current;
			if(uint32_t(current-frame)>180){status=Status::Timeout;detail="finite stage poll limit";return;}if(!queued||!c)return;
			try{for(UINT i=0;i<2;++i){auto& s=stages[i];if(s.ready)continue;
				if(!s.queryReady){hr=c->GetData(s.query.Get(),&s.statistics,sizeof(s.statistics),D3D11_ASYNC_GETDATA_DONOTFLUSH);if(hr==S_FALSE)return;Check(hr);s.queryReady=true;}
				if(s.statistics.NumPrimitivesWritten!=s.statistics.PrimitivesStorageNeeded||s.statistics.NumPrimitivesWritten>(i==0?128u:256u)){Fail("SO overflow or invalid record count",E_FAIL);return;}
				const size_t words=size_t(s.statistics.NumPrimitivesWritten)*(i==0?4:9);
				if(words){s.words.resize(words);D3D11_MAPPED_SUBRESOURCE mapped{};hr=c->Map(s.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;Check(hr);std::memcpy(s.words.data(),mapped.pData,words*4);c->Unmap(s.staging.Get(),0);}s.ready=true;
			}decoded=true;status=Status::Completed;
			}catch(HRESULT h){Fail("stage nonblocking query/read failed",h);}catch(...){Fail("stage decode exception",E_FAIL);}
		}
		/** @brief Extra copy/query/draw accounting, separate from original production queries. */
		std::array<uint32_t,3> Commands() const{return {copies,queries,draws};}
		/** @brief Complete bounded per-slice summary plus raw samples; never asserts a production or hardware root cause. */
		std::string Report() const
		{
			static constexpr const char* names[]{"NotRequested","Pending","NotReady","Completed","Error","Timeout","Unsupported","Invalidated"};
			std::ostringstream out;out<<"stageBoundaryCapture=L4STAGE-20261110b status="<<names[uint32_t(status)]<<" HRESULT=0x"<<std::hex<<uint32_t(hr)<<std::dec<<" detail="<<detail<<"\nsupport=same-input same-instruction-DXBC SO replay NOT-original-production-draw; NOT-hardware-or-production-root-cause-proof\nstageExpected slot="<<slot<<" metadata="<<metadata<<" slices="<<slices<<"\n";
			for(UINT i=0;i<2;++i)out<<"stageDXBC["<<i<<"] producer/compiler/actualSOBytes="<<std::hex<<expected[i]<<'/'<<stages[i].fingerprint<<'/'<<stages[i].bytevectorHash<<std::dec<<" bytes="<<stages[i].bytevectorSize<<'\n';
			if(!decoded){out<<"stageRecords=n/a ObservedBoundaryCandidate=Unavailable\n";return out.str();}
			std::array<std::array<uint32_t,128>,2> counts{},mismatches{};std::array<uint32_t,2> bad{},mismatch{};uint32_t valid=0,invalid=0;
			std::array<std::set<uint32_t>,2> uniqueSlots,uniqueMetadata;
			std::array<std::array<std::set<std::array<uint32_t,2>>,128>,2> identities;
			for(UINT stage=0;stage<2;++stage){const auto& s=stages[stage];const UINT stride=stage==0?4:3;out<<"stage["<<stage<<"] "<<(stage==0?"VS":"GS")<<" primitivesWritten/needed="<<s.statistics.NumPrimitivesWritten<<'/'<<s.statistics.PrimitivesStorageNeeded<<" records="<<s.words.size()/stride<<" format="<<(s.numeric?"numeric-float":"uint")<<'\n';
				for(size_t r=0;r<s.words.size()/stride;++r){const auto* w=s.words.data()+r*stride;const UINT slice=w[2];const bool active=stage!=0||w[3]!=0;if(stage==0){if(active)++valid;else ++invalid;}
					uint32_t particle=0,volume=0;const bool identity=Identity(w[0],s.numeric,particle)&&Identity(w[1],s.numeric,volume);const bool wrong=active&&(!identity||particle!=slot||volume!=metadata);
					if(slice>=slices||(stage==0&&w[3]>1)){++bad[stage];}else if(active){++counts[stage][slice];if(wrong)++mismatches[stage][slice];if(identity)identities[stage][slice].insert({particle,volume});}if(wrong)++mismatch[stage];
					if(active&&identity){uniqueSlots[stage].insert(particle);uniqueMetadata[stage].insert(volume);}
					if(r<12){out<<"stageRecord["<<stage<<','<<r<<"] raw="<<std::hex<<w[0]<<','<<w[1]<<','<<w[2];if(stage==0)out<<','<<w[3];out<<std::dec<<" interpretedSlot=";if(!active)out<<"n/a-invalid-VS";else if(identity)out<<particle<<" metadata="<<volume;else out<<"invalid-numeric-identity";out<<" slice="<<slice<<" valid="<<active<<" mismatch="<<wrong<<'\n';}
				}
			}
			for(UINT i=0;i<2;++i){out<<"stageIdentitySummary["<<i<<"] uniqueSlots="<<uniqueSlots[i].size()<<" slotMin/Max=";if(uniqueSlots[i].empty())out<<"n/a";else out<<*uniqueSlots[i].begin()<<'/'<<*uniqueSlots[i].rbegin();out<<" uniqueMetadata="<<uniqueMetadata[i].size()<<" metadataMin/Max=";if(uniqueMetadata[i].empty())out<<"n/a";else out<<*uniqueMetadata[i].begin()<<'/'<<*uniqueMetadata[i].rbegin();out<<'\n';}
			bool consistent=stages[0].words.size()==size_t(slices)*4&&bad[0]==0&&bad[1]==0&&stages[1].words.size()==size_t(valid)*18;
			for(UINT s=0;s<slices;++s){if(counts[0][s]>1||counts[1][s]!=counts[0][s]*6||identities[1][s].size()>(counts[1][s]?1u:0u))consistent=false;out<<"stageSlice["<<s<<"] VSvalid/GStriangleVertices="<<counts[0][s]<<'/'<<counts[1][s]<<" VSmismatch/GSmismatch="<<mismatches[0][s]<<'/'<<mismatches[1][s]<<" VS/GSuniqueIdentityTuples="<<identities[0][s].size()<<'/'<<identities[1][s].size()<<'\n';}
			out<<"stageSummary VSvalid="<<valid<<" VSinvalid="<<invalid<<" VSmismatch="<<mismatch[0]<<" GSmismatch="<<mismatch[1]<<" malformedVS/GS="<<bad[0]<<'/'<<bad[1]<<" crossReplayShapeConsistent="<<consistent<<"\nObservedBoundaryCandidate=";
			if(!consistent||!valid)out<<"Unavailable";else if(mismatch[0])out<<"VS-output-in-SO-replay";else if(mismatch[1])out<<"VS-to-GS-output-in-SO-replay";else out<<"no-loss-through-GS-in-SO-replay (compare separate PS evidence; production boundary remains unproven)";
			out<<'\n';return out.str();
		}
	};
}
