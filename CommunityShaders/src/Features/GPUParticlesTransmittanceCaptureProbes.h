#pragma once
#include "GPUParticlesTransmittanceBindings.h"
#include "Utils/D3D.h"
#include <sstream>
#include <iomanip>
#include <cstring>

namespace GPUParticlesTransmittance
{
	/** @brief Request-owned c probes. Never publishes field readiness or owns a texture. */
	class CaptureProbes
	{
		template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
	public:
		enum class Status { NotRequested, Pending, NotReady, Completed, Error, Timeout, Unsupported, Invalidated };
		struct Record { uint32_t nonzero, maximum, nan, infinity, negative, visited, token, marker; };
		struct Transfer {
			Status status = Status::NotRequested; HRESULT hr = S_OK; std::string detail;
			Ptr<ID3D11Buffer> gpu, staging; Ptr<ID3D11UnorderedAccessView> output;
			std::vector<uint32_t> data; bool queued = false;
		};
	private:
		Transfer density, calibration;
		Ptr<ID3D11Buffer> parameters;
		Ptr<ID3D11ComputeShader> densityShader, pixelShader;
		Ptr<ID3D11VertexShader> vertexShader;
		Ptr<ID3D11PixelShader> calibrationShader;
		Ptr<ID3D11ShaderResourceView> calibrationInput;
		Ptr<ID3D11RenderTargetView> actualTarget;
		Ptr<ID3D11BlendState> actualBlend;
		Ptr<ID3D11DepthStencilState> actualDepth;
		Ptr<ID3D11RasterizerState> actualRaster;
		FLOAT blendFactor[4]{}; UINT sampleMask = 0, stencil = 0;
		uint32_t frame = 0, token = 0, lastPoll = UINT32_MAX, width = 0, height = 0, depth = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		uint64_t nonzero = 0, nan = 0, infinity = 0, negative = 0, visited = 0;
		uint32_t maximum = 0, firstNonzero = UINT32_MAX, lastNonzero = 0;
		bool densityDecoded = false, calibrationDecoded = false, observed = false;
		uint32_t dispatches = 0, copies = 0, draws = 0;
		std::string drawFacts;
		std::array<uint64_t,4> dxbc{};
		std::array<bool,4> calibrationBlendMatches{};
		static bool Waiting(Status s) { return s == Status::Pending || s == Status::NotReady; }
		static void Check(HRESULT h) { if (FAILED(h)) throw h; }
		static void Error(Transfer& t, const char* why, HRESULT h) { t.status=Status::Error; t.hr=h; t.detail=why; }
		void Prepare(ID3D11Device* d, Transfer& t, UINT bytes)
		{
			D3D11_BUFFER_DESC b{}; b.ByteWidth=bytes; b.StructureByteStride=16; b.BindFlags=D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE; b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
			t.data.assign(bytes/4,0); D3D11_SUBRESOURCE_DATA initial{t.data.data(),0,0};
			Check(d->CreateBuffer(&b,&initial,&t.gpu)); Check(d->CreateUnorderedAccessView(t.gpu.Get(),nullptr,&t.output));
			Util::SetResourceName(t.gpu.Get(),"GPUParticles::CaptureProbeResult"); Util::SetResourceName(t.output.Get(),"GPUParticles::CaptureProbeResultUAV");
			b={}; b.ByteWidth=bytes; b.Usage=D3D11_USAGE_STAGING; b.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
			Check(d->CreateBuffer(&b,nullptr,&t.staging)); Util::SetResourceName(t.staging.Get(),"GPUParticles::CaptureProbeReadback");
			if (!parameters) { b={};b.ByteWidth=32;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;Check(d->CreateBuffer(&b,nullptr,&parameters));Util::SetResourceName(parameters.Get(),"GPUParticles::CaptureProbeParameters"); }
		}
		void Parameters(ID3D11DeviceContext* c, uint32_t x, uint32_t y, uint32_t z, uint32_t at)
		{
			const uint32_t data[8]{x,y,z,at,token,0,0,0}; c->UpdateSubresource(parameters.Get(),0,nullptr,data,0,0);
			auto* b=parameters.Get(); c->CSSetConstantBuffers(4,1,&b);c->PSSetConstantBuffers(4,1,&b);
		}
		// Density modifies only CS b4, not PS b4; parameter upload is shared without rebinding PS.
		void DensityParameters(ID3D11DeviceContext* c)
		{
			const uint32_t data[8]{width,height,depth,0,token,0,0,0};c->UpdateSubresource(parameters.Get(),0,nullptr,data,0,0);
			auto* b=parameters.Get(); c->CSSetConstantBuffers(4,1,&b);
		}
		void Read(Transfer& t, ID3D11DeviceContext* c)
		{
			if (!Waiting(t.status) || !t.queued) return;
			D3D11_MAPPED_SUBRESOURCE map{};t.hr=c->Map(t.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&map);
			if (t.hr==DXGI_ERROR_WAS_STILL_DRAWING) {t.status=Status::NotReady;return;}
			if (FAILED(t.hr)) {Error(t,"nonblocking staging read failed",t.hr);return;}
			std::memcpy(t.data.data(),map.pData,t.data.size()*4);c->Unmap(t.staging.Get(),0);t.status=Status::Completed;
		}
		void Pixel(ID3D11DeviceContext* c, ID3D11ShaderResourceView* source, uint32_t at)
		{
			c->OMSetRenderTargets(0,nullptr,nullptr); ID3D11ShaderResourceView* none=nullptr;c->PSSetShaderResources(0,1,&none);
			Parameters(c,1,1,1,at);auto* out=calibration.output.Get();c->CSSetShaderResources(0,1,&source);c->CSSetUnorderedAccessViews(0,1,&out,nullptr);c->CSSetShader(pixelShader.Get(),nullptr,0);c->Dispatch(1,1,1);++dispatches;
			ID3D11UnorderedAccessView* empty=nullptr;c->CSSetUnorderedAccessViews(0,1,&empty,nullptr);c->CSSetShaderResources(0,1,&none);
		}
		void DrawPixel(ID3D11DeviceContext* c, uint32_t mode, bool additive)
		{
			Parameters(c,mode,0,0,0);auto* source=calibrationInput.Get();c->PSSetShaderResources(0,1,&source);
			auto* target=actualTarget.Get();c->OMSetRenderTargets(1,&target,nullptr);c->OMSetBlendState(additive?actualBlend.Get():nullptr,blendFactor,sampleMask);
			c->PSSetShader(calibrationShader.Get(),nullptr,0);c->Draw(3,0);++draws;
		}
	public:
		/** @brief Initializes only CPU request state. */
		void Request(uint32_t f,uint32_t requestToken) {frame=f;token=requestToken;density.status=calibration.status=Status::Pending;}
		/** @brief True while either independent readback is outstanding. */
		bool InFlight() const {return Waiting(density.status)||Waiting(calibration.status);}
		/** @brief Explicit lifecycle cancellation, with no fabricated readings. */
		void Invalidate() {calibrationDecoded=false;actualTarget.Reset();actualBlend.Reset();actualDepth.Reset();actualRaster.Reset();if(density.status!=Status::NotRequested)density.status=Status::Invalidated;if(calibration.status!=Status::NotRequested)calibration.status=Status::Invalidated;}
		/** @brief Mark unsupported original capture configuration without starting auxiliary work. */
		void Unsupported() {density.status=calibration.status=Status::Unsupported;}
		/** @brief Actual draw-state observation and one whole-atlas, read-only reduction. */
		template<class ComputeGuard>
		void BeforeDraw(ID3D11Device* d,ID3D11DeviceContext* c,ID3D11ShaderResourceView* atlas,uint32_t batch,ID3D11VertexShader* expectedVS,ID3D11GeometryShader* expectedGS,ID3D11PixelShader* expectedPS) noexcept
		{
			if(!observed&&!InFlight())return;
			try {
				Ptr<ID3D11SamplerState> sampler;c->PSGetSamplers(1,1,&sampler);D3D11_SAMPLER_DESC sd{};if(sampler)sampler->GetDesc(&sd);
				Ptr<ID3D11RenderTargetView> target;Ptr<ID3D11DepthStencilView> dsv;c->OMGetRenderTargets(1,&target,&dsv);
				Ptr<ID3D11BlendState> blend;FLOAT factors[4]{};UINT mask=0;c->OMGetBlendState(&blend,factors,&mask);D3D11_BLEND_DESC bd{};if(blend)blend->GetDesc(&bd);else {auto& rt=bd.RenderTarget[0];rt.SrcBlend=rt.SrcBlendAlpha=D3D11_BLEND_ONE;rt.DestBlend=rt.DestBlendAlpha=D3D11_BLEND_ZERO;rt.BlendOp=rt.BlendOpAlpha=D3D11_BLEND_OP_ADD;rt.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;}
				Ptr<ID3D11VertexShader> vs;Ptr<ID3D11GeometryShader> gs;Ptr<ID3D11PixelShader> ps;c->VSGetShader(&vs,nullptr,nullptr);c->GSGetShader(&gs,nullptr,nullptr);c->PSGetShader(&ps,nullptr,nullptr);
				std::ostringstream out;out<<"actualDraw["<<batch<<"] s1="<<sampler.Get();if(sampler)out<<" filter="<<sd.Filter<<" address="<<sd.AddressU<<','<<sd.AddressV<<','<<sd.AddressW<<" LOD="<<sd.MipLODBias<<','<<sd.MinLOD<<','<<sd.MaxLOD<<" border="<<sd.BorderColor[0]<<','<<sd.BorderColor[1]<<','<<sd.BorderColor[2]<<','<<sd.BorderColor[3]<<" anisotropy="<<sd.MaxAnisotropy<<" comparison="<<sd.ComparisonFunc;else out<<" descriptor=n/a";
				out<<" RTV="<<target.Get()<<" DSV="<<dsv.Get()<<" blend="<<blend.Get()<<" enabled="<<bd.RenderTarget[0].BlendEnable<<" src/dst/op="<<bd.RenderTarget[0].SrcBlend<<','<<bd.RenderTarget[0].DestBlend<<','<<bd.RenderTarget[0].BlendOp<<" alphaSrc/dst/op="<<bd.RenderTarget[0].SrcBlendAlpha<<','<<bd.RenderTarget[0].DestBlendAlpha<<','<<bd.RenderTarget[0].BlendOpAlpha<<" alphaToCoverage="<<bd.AlphaToCoverageEnable<<" independentBlend="<<bd.IndependentBlendEnable<<" factors="<<factors[0]<<','<<factors[1]<<','<<factors[2]<<','<<factors[3]<<" writeMask="<<uint32_t(bd.RenderTarget[0].RenderTargetWriteMask)<<" sampleMask="<<mask<<" shaderMatchesProducer="<<(vs.Get()==expectedVS)<<','<<(gs.Get()==expectedGS)<<','<<(ps.Get()==expectedPS);
				if(target) {D3D11_RENDER_TARGET_VIEW_DESC vd{};target->GetDesc(&vd);Ptr<ID3D11Resource> r;target->GetResource(&r);Ptr<ID3D11Texture2D> texture;Check(r.As(&texture));D3D11_TEXTURE2D_DESC td{};texture->GetDesc(&td);out<<" resource="<<r.Get()<<" dimensions="<<td.Width<<','<<td.Height<<" format="<<td.Format<<" viewFormat="<<vd.Format<<" viewDimension="<<vd.ViewDimension<<" firstSlice="<<vd.Texture2DArray.FirstArraySlice<<" sliceCount="<<vd.Texture2DArray.ArraySize;
					if(!observed) {actualTarget=target;actualBlend=blend;std::memcpy(blendFactor,factors,sizeof(factors));sampleMask=mask;c->OMGetDepthStencilState(&actualDepth,&stencil);c->RSGetState(&actualRaster);if(dsv||td.Format!=DXGI_FORMAT_R32_FLOAT||td.SampleDesc.Count!=1||vd.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2DARRAY||vd.Texture2DArray.FirstArraySlice!=0||vd.Texture2DArray.MipSlice!=0){calibration.status=Status::Unsupported;calibration.detail="calibration requires original slice-zero single-sample R32 RTV and no DSV";}}
				}
				out<<'\n';drawFacts+=out.str();if(observed)return;observed=true;
				if(!actualTarget){calibration.status=Status::Unsupported;calibration.detail="no actual production RTV observed";}
				if(!atlas){density.status=Status::Unsupported;density.detail="no actual t3 SRV";return;}
				D3D11_SHADER_RESOURCE_VIEW_DESC vd{};atlas->GetDesc(&vd);Ptr<ID3D11Resource> r;atlas->GetResource(&r);Ptr<ID3D11Texture3D> t;
				if(vd.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE3D||FAILED(r.As(&t))){density.status=Status::Unsupported;density.detail="actual t3 is not Texture3D";return;}
				D3D11_TEXTURE3D_DESC td{};t->GetDesc(&td);width=td.Width;height=td.Height;depth=td.Depth;format=td.Format;
				const uint32_t bytesPerVoxel=format==DXGI_FORMAT_R16_FLOAT?2u:format==DXGI_FORMAT_R32_FLOAT?4u:0u;
				if(!bytesPerVoxel||td.MipLevels!=1||vd.Texture3D.MostDetailedMip!=0||uint64_t(width)*height*depth*bytesPerVoxel>128ull*1024*1024){density.status=Status::Unsupported;density.detail="unsupported atlas format/mip or exceeds 128 MiB";return;}
				ComputeGuard saved(c);Prepare(d,density,depth*32);
				densityShader.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittancePrefixCS.hlsl",{{"GPUPARTICLES_TRANSMITTANCE_CAPTURE","1"},{"GPUPARTICLES_TRANSMITTANCE_CAPTURE_DENSITY","1"}},"cs_5_0","main",&dxbc[0])));if(!densityShader)throw E_FAIL;Util::SetResourceName(densityShader.Get(),"GPUParticles::CaptureDensityCS");
				DensityParameters(c);auto* output=density.output.Get();c->CSSetShaderResources(0,1,&atlas);c->CSSetUnorderedAccessViews(0,1,&output,nullptr);c->CSSetShader(densityShader.Get(),nullptr,0);c->Dispatch(depth,1,1);++dispatches;
				ID3D11UnorderedAccessView* empty=nullptr;c->CSSetUnorderedAccessViews(0,1,&empty,nullptr);c->CopyResource(density.staging.Get(),density.gpu.Get());++copies;density.queued=true;density.status=Status::NotReady;
			}catch(HRESULT h){Error(density,"density setup/observation failed",h);}catch(...){Error(density,"density exception",E_FAIL);}
		}
		/** @brief Runs only after final real prefix and original field statistics are enqueued; prefix is never a write target. */
		template<class ComputeGuard>
		void Calibrate(ID3D11Device* d,ID3D11DeviceContext* c,ID3D11ShaderResourceView* scratch) noexcept
		{
			if(!Waiting(calibration.status)||calibration.queued){if(calibration.status==Status::Unsupported)actualTarget.Reset();return;}
			try {
				if(!actualTarget||!scratch)throw E_INVALIDARG;
				Ptr<ID3D11Resource> a,b;actualTarget->GetResource(&a);scratch->GetResource(&b);if(a!=b)throw E_INVALIDARG;
				ComputeGuard computeSaved(c);Bindings graphicsSaved(c,{a.Get(),nullptr});Prepare(d,calibration,160);
				Check(d->CreateShaderResourceView(calibration.gpu.Get(),nullptr,&calibrationInput));Util::SetResourceName(calibrationInput.Get(),"GPUParticles::CapturePixelBackupSRV");
				pixelShader.Attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittancePrefixCS.hlsl",{{"GPUPARTICLES_TRANSMITTANCE_CAPTURE","1"},{"GPUPARTICLES_TRANSMITTANCE_CAPTURE_PIXEL","1"}},"cs_5_0","main",&dxbc[1])));
				vertexShader.Attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\VolumeVS.hlsl",{},"vs_5_0","main",&dxbc[2])));
				calibrationShader.Attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\GPUParticles\\TransmittanceDiagnosticPS.hlsl",{{"GPUPARTICLES_TRANSMITTANCE_CALIBRATION","1"}},"ps_5_0","main",&dxbc[3])));
				if(!pixelShader||!vertexShader||!calibrationShader)throw E_FAIL;
				Util::SetResourceName(pixelShader.Get(),"GPUParticles::CapturePixelCS");Util::SetResourceName(vertexShader.Get(),"GPUParticles::CaptureCalibrationVS");Util::SetResourceName(calibrationShader.Get(),"GPUParticles::CaptureCalibrationPS");
				c->VSSetShader(vertexShader.Get(),nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);c->GSSetShader(nullptr,nullptr,0);c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
				D3D11_VIEWPORT viewport{0,0,1,1,0,1};c->RSSetViewports(1,&viewport);c->RSSetState(actualRaster.Get());c->OMSetDepthStencilState(actualDepth.Get(),stencil);
				Pixel(c,scratch,0);
				for(uint32_t i=0;i<4;++i){DrawPixel(c,0,false);Pixel(c,scratch,1+i*2);DrawPixel(c,i<2?1u:2u,(i&1)!=0);Ptr<ID3D11BlendState> observedBlend;FLOAT observedFactors[4]{};UINT observedMask=0;c->OMGetBlendState(&observedBlend,observedFactors,&observedMask);calibrationBlendMatches[i]=observedBlend.Get()==((i&1)?actualBlend.Get():nullptr)&&observedMask==sampleMask;Pixel(c,scratch,2+i*2);}
				DrawPixel(c,3,false);Pixel(c,scratch,9);
				c->CopyResource(calibration.staging.Get(),calibration.gpu.Get());++copies;calibration.queued=true;calibration.status=Status::NotReady;
			}catch(HRESULT h){Error(calibration,"calibration setup/submission failed (no production repair attempted)",h);}catch(...){Error(calibration,"calibration exception",E_FAIL);}
			actualTarget.Reset();actualBlend.Reset();actualDepth.Reset();actualRaster.Reset();
		}
		/** @brief Independent bounded nonblocking probe polling, even after the original field has completed. */
		void Poll(ID3D11DeviceContext* c,uint32_t current) noexcept
		{
			if(!InFlight()||current==lastPoll||current==frame)return;lastPoll=current;
			if(uint32_t(current-frame)>180){if(Waiting(density.status))density.status=Status::Timeout;if(Waiting(calibration.status))calibration.status=Status::Timeout;return;}if(!c)return;
			try {
				Read(density,c);Read(calibration,c);
				if(density.status==Status::Completed&&!densityDecoded){densityDecoded=true;uint32_t maxKey=0;for(uint32_t z=0;z<depth;++z){Record record{};std::memcpy(&record,density.data.data()+z*8,32);if(record.marker!=0x44454e43u||record.token!=token||record.visited!=width*height){Error(density,"invalid density completion marker or visited count",E_FAIL);break;}visited+=record.visited;nonzero+=record.nonzero;nan+=record.nan;infinity+=record.infinity;negative+=record.negative;if(record.nonzero){firstNonzero=std::min(firstNonzero,z);lastNonzero=z;}if(record.visited>record.nan+record.infinity){uint32_t key=(record.maximum&0x80000000u)?~record.maximum:(record.maximum^0x80000000u);maxKey=std::max(maxKey,key);}}maximum=maxKey==0?0:((maxKey&0x80000000u)?(maxKey^0x80000000u):~maxKey);}
				if(calibration.status==Status::Completed){for(uint32_t i=0;i<10;++i)if(calibration.data[i*4+1]!=token||calibration.data[i*4+2]!=0x50495843u){Error(calibration,"invalid pixel completion marker",E_FAIL);break;}if(calibration.status==Status::Completed){calibrationDecoded=true;if(calibration.data[0]!=calibration.data[36])Error(calibration,"scratch pixel restoration bit mismatch; prefix was not modified",E_FAIL);}}
			}catch(...){if(Waiting(density.status))Error(density,"probe poll exception",E_FAIL);if(Waiting(calibration.status))Error(calibration,"probe poll exception",E_FAIL);}
		}
		/** @brief Auxiliary GPU work accounting; no request produces zero. */
		std::array<uint32_t,3> Commands() const {return {dispatches,copies,draws};}
		/** @brief Compact independent probe statuses, not evidence that production generated a nonzero field. */
		std::string Report() const
		{
			static constexpr const char* names[]{"NotRequested","Pending","NotReady","Completed","Error","Timeout","Unsupported","Invalidated"};std::ostringstream out;out<<std::scientific<<std::setprecision(9);
			out<<"densityProbe="<<names[uint32_t(density.status)]<<" HRESULT=0x"<<std::hex<<uint32_t(density.hr)<<std::dec<<" detail="<<density.detail<<" dimensions="<<width<<','<<height<<','<<depth<<" format="<<format<<" method=Texture3D.Load-full-mip0 (nonzero counts finite nonzero voxels)";
			if(density.status==Status::Completed){float value;std::memcpy(&value,&maximum,4);out<<" visited="<<visited<<" expectedVisited="<<uint64_t(width)*height*depth<<" nonzero="<<nonzero<<" NaN="<<nan<<" Inf="<<infinity<<" negative="<<negative;if(visited>nan+infinity)out<<" max="<<value;else out<<" max=n/a";if(firstNonzero!=UINT32_MAX)out<<" nonzeroZ="<<firstNonzero<<".."<<lastNonzero;else out<<" nonzeroZ=none";}else out<<" densityStatistics=n/a";
			out<<"\ncalibrationProbe="<<names[uint32_t(calibration.status)]<<" HRESULT=0x"<<std::hex<<uint32_t(calibration.hr)<<std::dec<<" detail="<<calibration.detail<<" (capture-only scratch pixel 0,0,slice0 AFTER final prefix; does not change original field status)\n";
			if(calibrationDecoded){for(uint32_t i=0;i<4;++i){uint32_t expected=i<2?0x3f800000u:0x27800000u;float value,expectedValue;const uint32_t bits=calibration.data[(2+i*2)*4];std::memcpy(&value,&bits,4);std::memcpy(&expectedValue,&expected,4);out<<"calibration["<<i<<"] blend="<<((i&1)?"actual production additive":"replace")<<" baselineBits=0x"<<std::hex<<calibration.data[(1+i*2)*4]<<" expectedBits=0x"<<expected<<" observedBits=0x"<<bits<<std::dec<<" expected="<<expectedValue<<" observed="<<value<<" blendBindingMatches="<<calibrationBlendMatches[i]<<" matches="<<(bits==expected&&calibration.data[(1+i*2)*4]==0)<<'\n';}out<<"scratchRestore originalBits=0x"<<std::hex<<calibration.data[0]<<" restoredBits=0x"<<calibration.data[36]<<std::dec<<" exact="<<(calibration.data[0]==calibration.data[36])<<'\n';}else out<<"calibrationValues=n/a\n";
			out<<"probeCompiledDXBC="<<std::hex;for(auto h:dxbc)out<<h<<',';out<<std::dec<<'\n'<<drawFacts;return out.str();
		}
	};
}
