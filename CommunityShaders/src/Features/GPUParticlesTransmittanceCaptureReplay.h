#pragma once
#include "GPUParticlesTransmittanceCaptureProbes.h"
#include "GPUParticlesTransmittanceCaptureStages.h"

namespace GPUParticlesTransmittance
{
	/** @brief Request-only paired PS replay, never a production field or an instruction trace. */
	class CaptureReplay
	{
		template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
	public:
		using Status = CaptureProbes::Status;
		static constexpr uint32_t Channels = 11, RecordWords = 32;
		struct Record { uint32_t nonzero, maximumBits, nan, infinity, negative, visited, token, marker, histogram[16], reserved[8]; };
		static_assert(sizeof(Record)==128);
	private:
		struct DrawState {
			Ptr<ID3D11VertexShader> vertex; Ptr<ID3D11GeometryShader> geometry; Ptr<ID3D11PixelShader> pixel;
			Ptr<ID3D11Buffer> vertexConstants, pixelConstants;
			std::array<Ptr<ID3D11ShaderResourceView>,3> vertexViews;
			std::array<Ptr<ID3D11ShaderResourceView>,9> pixelViews;
			Ptr<ID3D11SamplerState> sampler;
			Ptr<ID3D11RenderTargetView> target;
			Ptr<ID3D11BlendState> blend; Ptr<ID3D11DepthStencilState> depth; Ptr<ID3D11RasterizerState> raster;
			FLOAT factors[4]{}; UINT mask=0, stencil=0, viewportCount=16;
			std::array<D3D11_VIEWPORT,16> viewports{};
			void Bind(ID3D11DeviceContext* c) const
			{
				Bindings::UnbindOutputs(c);
				ID3D11ShaderResourceView* empty=nullptr;c->CSSetShaderResources(0,1,&empty);
				c->VSSetShader(vertex.Get(),nullptr,0);c->GSSetShader(geometry.Get(),nullptr,0);c->PSSetShader(pixel.Get(),nullptr,0);
				c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
				c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
				c->RSSetState(raster.Get());c->RSSetViewports(viewportCount,viewports.data());
				c->OMSetDepthStencilState(depth.Get(),stencil);c->OMSetBlendState(blend.Get(),factors,mask);
				auto* b=vertexConstants.Get();c->VSSetConstantBuffers(3,1,&b);b=pixelConstants.Get();c->PSSetConstantBuffers(3,1,&b);
				auto* s=sampler.Get();c->PSSetSamplers(1,1,&s);
				for(UINT i=0;i<3;++i){auto* v=vertexViews[i].Get();c->VSSetShaderResources(i==2?4:i,1,&v);}
				for(UINT i=0;i<9;++i){auto* v=pixelViews[i].Get();c->PSSetShaderResources(i<4?i:i==4?16:20+i-5,1,&v);}
				auto* rt=target.Get();c->OMSetRenderTargets(1,&rt,nullptr);
			}
		};
		DrawState actual;
		CaptureStages stages;
		Status status=Status::NotRequested;
		HRESULT hr=S_OK;std::string detail;
		uint32_t frame=0,token=0,lastPoll=UINT32_MAX,width=0,height=0,slices=0;
		bool observed=false,queued=false,decoded=false,restored=false;
		Ptr<ID3D11Buffer> result,staging,parameters;
		Ptr<ID3D11UnorderedAccessView> output;
		Ptr<ID3D11PixelShader> traceShader;Ptr<ID3D11ComputeShader> reductionShader;
		std::array<Ptr<ID3D11Query>,2> queries;
		std::array<D3D11_QUERY_DATA_PIPELINE_STATISTICS,2> pipeline{};
		std::array<bool,2> queryReady{};
		std::vector<Record> records;
		uint64_t originalDXBC=0,traceDXBC=0,reductionDXBC=0;
		uint32_t draws=0,dispatches=0,copies=0,queryCommands=0;
		static void Check(HRESULT h){if(FAILED(h))throw h;}
		bool Waiting() const{return status==Status::Pending||status==Status::NotReady;}
		void Fail(const char* why,HRESULT h){status=Status::Error;detail=why;hr=h;}
		void Unsupported(const char* why){status=Status::Unsupported;detail=why;stages.Unsupported(why);actual=DrawState{};}
		void Parameters(ID3D11DeviceContext* c,uint32_t channel)
		{
			const uint32_t values[8]{width,height,slices,channel*slices,token,channel,0,0};
			c->UpdateSubresource(parameters.Get(),0,nullptr,values,0,0);auto* b=parameters.Get();c->CSSetConstantBuffers(4,1,&b);
		}
		void Draw(ID3D11DeviceContext* c,ID3D11PixelShader* ps)
		{
			actual.Bind(c);c->PSSetShader(ps,nullptr,0);c->DrawInstanced(1,slices,0,0);++draws;
		}
		void RestoreScratch(ID3D11DeviceContext* c) noexcept
		{
			// Original draw is deterministic and side-effect-free. This is replay restoration,
			// NOT a GPU per-pixel proof of original bits. Only supported for one unpredicated batch.
			actual.Bind(c);const float zero[4]{};c->ClearRenderTargetView(actual.target.Get(),zero);
			c->DrawInstanced(1,slices,0,0);++draws;restored=true;
		}
	public:
		/** @brief CPU-only initialization for the same manual capture request. */
		void Request(uint32_t f,uint32_t t){frame=f;token=t;status=Status::Pending;stages.Request(f);}
		/** @brief True only for outstanding independent replay evidence. */
		bool InFlight() const{return Waiting()||stages.InFlight();}
		/** @brief Original capture rejected its dimensions before an actual draw observation. */
		void UnsupportedCapture(){if(Waiting())Unsupported("original capture configuration unsupported");}
		/** @brief Cancels lifecycle-owned evidence and releases original borrowed views. */
		void Invalidate(){stages.Invalidate();if(status!=Status::NotRequested)status=Status::Invalidated;decoded=false;actual=DrawState{};}
		/** @brief Observe actual bindings immediately before real Draw; no replay GPU commands here. */
		void Observe(ID3D11DeviceContext* c,uint32_t eligible,uint32_t slot,uint32_t metadata,uint32_t material,uint64_t psDXBC,uint64_t vsDXBC,uint64_t gsDXBC) noexcept
		{
			if(!Waiting()||observed)return;observed=true;originalDXBC=psDXBC;
			try{
				stages.Observe(c,slot,metadata,vsDXBC,gsDXBC);
				if(!stages.InFlight()){Unsupported("inherited SO binding: conservative no-takeover policy");return;}
				if(eligible!=1||slot>=16777216u||metadata>=16777216u||material>=16777216u){Unsupported("requires exactly one active flattened volume and exact float identity+1 encoding");return;}
				Ptr<ID3D11Predicate> predicate;BOOL comparison=FALSE;c->GetPredication(&predicate,&comparison);
				if(predicate){Unsupported("inherited predication: replay restoration cannot reproduce potentially stale scratch");return;}
				UINT n=0;c->VSGetShader(&actual.vertex,nullptr,&n);if(n){Unsupported("dynamic VS instances");return;}
				n=0;c->GSGetShader(&actual.geometry,nullptr,&n);if(n){Unsupported("dynamic GS instances");return;}
				n=0;c->PSGetShader(&actual.pixel,nullptr,&n);if(n){Unsupported("dynamic PS instances");return;}
				Ptr<ID3D11HullShader> hs;Ptr<ID3D11DomainShader> ds;c->HSGetShader(&hs,nullptr,nullptr);c->DSGetShader(&ds,nullptr,nullptr);
				Ptr<ID3D11InputLayout> layout;D3D11_PRIMITIVE_TOPOLOGY topology{};c->IAGetInputLayout(&layout);c->IAGetPrimitiveTopology(&topology);
				if(hs||ds||layout||topology!=D3D11_PRIMITIVE_TOPOLOGY_POINTLIST){Unsupported("unsupported actual geometry pipeline");return;}
				Ptr<ID3D11DepthStencilView> dsv;c->OMGetRenderTargets(1,&actual.target,&dsv);
				if(!actual.target||dsv){Unsupported("requires actual R32 array RTV without DSV");return;}
				Ptr<ID3D11Resource> resource;actual.target->GetResource(&resource);Ptr<ID3D11Texture2D> texture;Check(resource.As(&texture));
				D3D11_TEXTURE2D_DESC td{};texture->GetDesc(&td);D3D11_RENDER_TARGET_VIEW_DESC vd{};actual.target->GetDesc(&vd);
				if(td.Format!=DXGI_FORMAT_R32_FLOAT||td.SampleDesc.Count!=1||td.MipLevels!=1||vd.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2DARRAY||vd.Texture2DArray.FirstArraySlice!=0||vd.Texture2DArray.ArraySize!=td.ArraySize||td.Width>512||td.Height>512||td.ArraySize>128){Unsupported("unsupported actual scratch shape/view");return;}
				width=td.Width;height=td.Height;slices=td.ArraySize;
				c->OMGetBlendState(&actual.blend,actual.factors,&actual.mask);D3D11_BLEND_DESC bd{};if(actual.blend)actual.blend->GetDesc(&bd);
				const auto& rt=bd.RenderTarget[0];if(!actual.blend||!rt.BlendEnable||rt.SrcBlend!=D3D11_BLEND_ONE||rt.DestBlend!=D3D11_BLEND_ONE||rt.BlendOp!=D3D11_BLEND_OP_ADD||rt.RenderTargetWriteMask!=D3D11_COLOR_WRITE_ENABLE_RED||bd.AlphaToCoverageEnable||actual.mask!=UINT(-1)){Unsupported("requires observed original ONE+ONE RED full-mask state");return;}
				c->OMGetDepthStencilState(&actual.depth,&actual.stencil);c->RSGetState(&actual.raster);c->RSGetViewports(&actual.viewportCount,actual.viewports.data());
				c->VSGetConstantBuffers(3,1,&actual.vertexConstants);c->PSGetConstantBuffers(3,1,&actual.pixelConstants);c->PSGetSamplers(1,1,&actual.sampler);
				for(UINT i=0;i<3;++i)c->VSGetShaderResources(i==2?4:i,1,&actual.vertexViews[i]);
				for(UINT i=0;i<9;++i)c->PSGetShaderResources(i<4?i:i==4?16:20+i-5,1,&actual.pixelViews[i]);
			}catch(HRESULT h){Fail("actual replay observation failed",h);actual=DrawState{};}catch(...){Fail("actual replay observation exception",E_FAIL);actual=DrawState{};}
		}
		/** @brief After original prefix/statistics and c calibration: layered sentinel then paired channels, finally original scratch replay restoration. */
		template<class ComputeGuard>
		void Replay(ID3D11Device* d,ID3D11DeviceContext* c,ID3D11ShaderResourceView* scratch) noexcept
		{
			if(!Waiting()||queued||!observed)return;
			ID3D11Buffer* inheritedSO[4]{};c->SOGetTargets(4,inheritedSO);bool hasSO=false;for(auto* target:inheritedSO)if(target){hasSO=true;target->Release();}
			if(hasSO){Unsupported("inherited replay SO binding: conservative no-takeover policy");return;}
			Ptr<ID3D11Predicate> inheritedPredicate;BOOL inheritedComparison=FALSE;c->GetPredication(&inheritedPredicate,&inheritedComparison);
			if(inheritedPredicate)stages.Unsupported("inherited replay predication; stage replay not submitted");
			try{
				if(!actual.target||!scratch)throw E_INVALIDARG;
				Ptr<ID3D11Resource> a,b;actual.target->GetResource(&a);scratch->GetResource(&b);if(a!=b)throw E_INVALIDARG;
				ComputeGuard computeSaved(c);Bindings graphicsSaved(c,{a.Get(),nullptr});
				records.resize(size_t(Channels)*slices);D3D11_BUFFER_DESC bd{};bd.ByteWidth=UINT(records.size()*sizeof(Record));bd.StructureByteStride=16;bd.BindFlags=D3D11_BIND_UNORDERED_ACCESS;bd.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				D3D11_SUBRESOURCE_DATA initial{records.data(),0,0};Check(d->CreateBuffer(&bd,&initial,&result));Check(d->CreateUnorderedAccessView(result.Get(),nullptr,&output));
				Util::SetResourceName(result.Get(),"GPUParticles::ReplayStatistics");Util::SetResourceName(output.Get(),"GPUParticles::ReplayStatisticsUAV");
				bd={};bd.ByteWidth=UINT(records.size()*sizeof(Record));bd.Usage=D3D11_USAGE_STAGING;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;Check(d->CreateBuffer(&bd,nullptr,&staging));Util::SetResourceName(staging.Get(),"GPUParticles::ReplayReadback");
				bd={};bd.ByteWidth=32;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;Check(d->CreateBuffer(&bd,nullptr,&parameters));Util::SetResourceName(parameters.Get(),"GPUParticles::ReplayParameters");
				traceShader.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceDeltaPS.hlsl",{{"GPUPARTICLES_TRANSMITTANCE_REPLAY","1"}},"ps_5_0","main",&traceDXBC)));
				reductionShader.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittancePrefixCS.hlsl",{{"GPUPARTICLES_TRANSMITTANCE_CAPTURE","1"},{"GPUPARTICLES_TRANSMITTANCE_CAPTURE_REPLAY","1"}},"cs_5_0","main",&reductionDXBC)));
				if(!traceShader||!reductionShader)throw E_FAIL;
				Util::SetResourceName(traceShader.Get(),"GPUParticles::PairedReplayPS");Util::SetResourceName(reductionShader.Get(),"GPUParticles::ReplayReductionCS");
				D3D11_QUERY_DESC q{D3D11_QUERY_PIPELINE_STATISTICS,0};for(auto& query:queries){Check(d->CreateQuery(&q,&query));Util::SetResourceName(query.Get(),"GPUParticles::ReplayDrawQuery");}
				struct Restore {CaptureReplay* self;ID3D11DeviceContext* context;~Restore(){self->RestoreScratch(context);}} restore{this,c};
				const float zero[4]{};
				for(uint32_t channel=0;channel<Channels;++channel){
					actual.Bind(c);c->ClearRenderTargetView(actual.target.Get(),zero);
					const uint32_t values[8]{channel,0,0,0,token,0,0,0};c->UpdateSubresource(parameters.Get(),0,nullptr,values,0,0);auto* cb=parameters.Get();c->PSSetConstantBuffers(4,1,&cb);
					if(channel<2){c->Begin(queries[channel].Get());++queryCommands;}
					Draw(c,traceShader.Get());
					if(channel<2){c->End(queries[channel].Get());++queryCommands;}
					Bindings::UnbindOutputs(c);Parameters(c,channel);auto* u=output.Get();c->CSSetShaderResources(0,1,&scratch);c->CSSetUnorderedAccessViews(0,1,&u,nullptr);c->CSSetShader(reductionShader.Get(),nullptr,0);c->Dispatch(slices,1,1);++dispatches;
					ID3D11UnorderedAccessView* none=nullptr;c->CSSetUnorderedAccessViews(0,1,&none,nullptr);ID3D11ShaderResourceView* empty=nullptr;c->CSSetShaderResources(0,1,&empty);
				}
				c->CopyResource(staging.Get(),result.Get());++copies;queued=true;status=Status::NotReady;
			}catch(HRESULT h){Fail("paired replay setup/submission failed",h);}catch(...){Fail("paired replay exception",E_FAIL);}
			try{
				if(actual.target){ComputeGuard computeSaved(c);Ptr<ID3D11Resource> resource;actual.target->GetResource(&resource);Bindings graphicsSaved(c,{resource.Get(),nullptr});stages.Submit(d,c,slices,[this,c]{actual.Bind(c);});}
				else stages.Unsupported("actual draw state unavailable");
			}catch(...){stages.Unsupported("stage graphics guard unavailable");}
			actual=DrawState{};
		}
		/** @brief Independent nonflushing query and nonblocking small readback polling. */
		void Poll(ID3D11DeviceContext* c,uint32_t current) noexcept
		{
			stages.Poll(c,current);
			if(!Waiting()||current==frame||current==lastPoll)return;lastPoll=current;
			if(uint32_t(current-frame)>180){status=Status::Timeout;detail="finite replay poll limit";actual=DrawState{};return;}if(!queued||!c)return;
			for(UINT i=0;i<2;++i)if(!queryReady[i]){hr=c->GetData(queries[i].Get(),&pipeline[i],sizeof(pipeline[i]),D3D11_ASYNC_GETDATA_DONOTFLUSH);if(hr==S_FALSE)return;if(FAILED(hr)){Fail("replay query failed",hr);return;}queryReady[i]=true;}
			D3D11_MAPPED_SUBRESOURCE mapped{};hr=c->Map(staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
			if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;if(FAILED(hr)){Fail("replay nonblocking read failed",hr);return;}
			std::memcpy(records.data(),mapped.pData,records.size()*sizeof(Record));c->Unmap(staging.Get(),0);
			for(const auto& r:records)if(r.marker!=0x44524550u||r.token!=token||r.visited!=width*height){Fail("replay marker/token/visited mismatch",E_FAIL);return;}
			decoded=true;status=Status::Completed;
		}
		/** @brief Diagnostic-only accounting; never counted inside original production queries. */
		std::array<uint32_t,4> Commands() const{const auto extra=stages.Commands();return {dispatches,copies+extra[0],queryCommands+extra[1],draws+extra[2]};}
		/** @brief Compact paired-variant evidence, with background and unavailable states explicit. */
		std::string Report() const
		{
			static constexpr const char* names[]{"NotRequested","Pending","NotReady","Completed","Error","Timeout","Unsupported","Invalidated"};
			static constexpr const char* channels[]{"sentinel","reason","slot+1","metadata+1","material+1","OpticalDepth-last-evaluated-or-material-before-loop","maxSampleDensity","tintAlpha","loopIterations","positiveSamples","scaledResult"};
			static constexpr const char* reasons[]{"background","rayLengthInvalid","physicalIntervalFalse","binIntervalEmpty","maximumVelocityInvalid","tintAlphaInvalid","ratioInvalid","densityInvalid","opticalDepthInvalid","deltaInvalid","finalNonfinite","completedPositive","completedZeroLoopNever","completedZeroSamplesAllZero","completedZeroPositiveDensity","unknownOrOutOfRange"};
			std::ostringstream out;out<<stages.Report()<<std::scientific<<std::setprecision(9);
			out<<"psReplay="<<names[uint32_t(status)]<<" HRESULT=0x"<<std::hex<<uint32_t(hr)<<std::dec<<" detail="<<detail<<" support=single-active-volume paired-PS-variant-NOT-original-instruction-trace\n";
			out<<"replayDXBC originalPS/tracePS/reduction="<<std::hex<<originalDXBC<<','<<traceDXBC<<','<<reductionDXBC<<std::dec<<" scratchRestore=original-PS-same-input-replay submitted="<<restored<<" (no GPU per-pixel bit verification; prefix untouched)\n";
			if(!decoded){out<<"replayStatistics=n/a\n";return out.str();}
			std::array<uint64_t,16> histogram{};
			for(UINT s=0;s<slices;++s)for(UINT r=1;r<16;++r)histogram[r]+=records[slices+s].histogram[r];
			out<<"PS reason histogram (uncovered zero excluded):";uint64_t covered=0;for(UINT r=1;r<16;++r){out<<' '<<reasons[r]<<'='<<histogram[r];covered+=histogram[r];}uint64_t sentinel=0;for(UINT s=0;s<slices;++s)sentinel+=records[s].nonzero;out<<" covered="<<covered<<" sentinelCovered="<<sentinel<<" pairedCoverageValid="<<(sentinel>0&&sentinel==covered)<<" branchEvidence="<<(sentinel>0&&sentinel==covered&&histogram[15]==0?"observed":"unavailable-or-unknown")<<'\n';
			for(UINT channel=0;channel<Channels;++channel){uint64_t nonzero=0,nan=0,inf=0,negative=0,finiteCount=0;uint32_t maxKey=0,supportedSlices=0;for(UINT s=0;s<slices;++s){const auto& r=records[channel*slices+s];nonzero+=r.nonzero;nan+=r.nan;inf+=r.infinity;negative+=r.negative;finiteCount+=uint64_t(r.visited)-r.nan-r.infinity;supportedSlices+=r.nonzero?1u:0u;if(r.visited>r.nan+r.infinity){uint32_t key=(r.maximumBits&0x80000000u)?~r.maximumBits:(r.maximumBits^0x80000000u);maxKey=std::max(maxKey,key);}}uint32_t bits=maxKey==0?0:((maxKey&0x80000000u)?(maxKey^0x80000000u):~maxKey);float maximum;std::memcpy(&maximum,&bits,4);out<<"replayChannel["<<channel<<"] "<<channels[channel]<<" nonzero="<<nonzero<<" max=";if(finiteCount)out<<maximum;else out<<"n/a";out<<" NaN="<<nan<<" Inf="<<inf<<" negative="<<negative<<" nonzeroSlices="<<supportedSlices<<'/'<<slices<<'\n';}
			for(UINT i=0;i<2;++i)out<<"replayQuery["<<i<<"] "<<channels[i]<<" VS="<<pipeline[i].VSInvocations<<" GS="<<pipeline[i].GSInvocations<<" triangles="<<pipeline[i].GSPrimitives<<" PS="<<pipeline[i].PSInvocations<<" CS="<<pipeline[i].CSInvocations<<" (separate from original production query)\n";
			return out.str();
		}
	};
}
