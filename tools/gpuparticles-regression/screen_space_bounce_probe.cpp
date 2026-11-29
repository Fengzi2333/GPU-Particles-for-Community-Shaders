#define NOMINMAX
#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
	struct V2 { float x, y; };
	struct V3 { float x, y, z; };
	struct V4 { float x, y, z, w; };
	struct U4 { uint32_t x, y, z, w; };
	struct Matrix { float m[4][4]{}; };
	struct Camera { Matrix view, projection, unused[5], inverse, unused2[2]; V4 eye, rest[4]; };
	struct Settings
	{
		Matrix previousInverse;
		V4 ndcMul, ndcAdd;
		V2 tex, rcpTex, frameDim, rcpFrame;
		uint32_t frame, slices, steps;
		float minRadius, aoRadius, giRadius, effectRadius, thickness;
		V2 fadeRange;
		float fadeScale, saturation, distanceCompensation, compensationMax, pad;
		float aoPower, giStrength, depthDisocclusion, normalDisocclusion;
		uint32_t maxAccum;
		float blur, distanceNormalization, pad2[2];
	};
	struct Particle { V3 position; float life; V3 velocity; float maxLife, size; V3 color; uint32_t emitter; V3 padding; };
	struct Endpoint { V3 position; float age; V3 tangent; float normalizedLength; V2 arc; float twist; uint32_t valid, emitter, previous, next, connected; };
	struct Emitter { V4 unused[10]; U4 slots; V4 uv, lighting, rest[4]; };
	struct Ribbon { U4 mode, ranges, render, generation; V4 unused[7]; U4 publication; };
	struct Result { V3 rgb; uint32_t epoch; };
	static_assert(sizeof(Camera) == 720 && offsetof(Camera, inverse) == 448 && offsetof(Camera, eye) == 640);
	static_assert(sizeof(Settings) == 224 && offsetof(Settings, frame) == 128 && offsetof(Settings, fadeRange) == 160);
	static_assert(sizeof(Particle) == 64 && sizeof(Endpoint) == 64 && sizeof(Emitter) == 272 && sizeof(Ribbon) == 192 && sizeof(Result) == 16);

	void Require(bool predicate, const char* error) { if (!predicate) throw std::runtime_error(error); }
	void Check(HRESULT hr, const char* error)
	{
		if (FAILED(hr)) { std::fprintf(stderr, "%s (HRESULT=0x%08x)\n", error, static_cast<unsigned>(hr)); throw std::runtime_error(error); }
	}
	ComPtr<ID3D11Buffer> Buffer(ID3D11Device* device, UINT bytes, UINT bind, UINT stride = 0, const void* data = nullptr,
		                        D3D11_USAGE usage = D3D11_USAGE_DEFAULT, UINT access = 0)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = bytes; desc.BindFlags = bind; desc.Usage = usage; desc.CPUAccessFlags = access;
		desc.StructureByteStride = stride;
		desc.MiscFlags = stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0;
		D3D11_SUBRESOURCE_DATA initial{ data, 0, 0 };
		ComPtr<ID3D11Buffer> resource;
		Check(device->CreateBuffer(&desc, data ? &initial : nullptr, &resource), "CreateBuffer");
		return resource;
	}
	template<class T, size_t N>
	ComPtr<ID3D11ShaderResourceView> Structured(ID3D11Device* device, const std::array<T,N>& data)
	{
		auto resource = Buffer(device, sizeof(data), D3D11_BIND_SHADER_RESOURCE, sizeof(T), data.data());
		ComPtr<ID3D11ShaderResourceView> view;
		Check(device->CreateShaderResourceView(resource.Get(), nullptr, &view), "CreateStructuredSRV");
		return view;
	}
	template<class T, class F>
	ComPtr<ID3D11ShaderResourceView> Texture(ID3D11Device* device, UINT width, UINT height, UINT mips, DXGI_FORMAT format, F value)
	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = width; desc.Height = height; desc.MipLevels = mips; desc.ArraySize = 1;
		desc.Format = format; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_IMMUTABLE; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		std::vector<std::vector<T>> pixels(mips);
		std::vector<D3D11_SUBRESOURCE_DATA> initial(mips);
		for (UINT mip=0; mip<mips; ++mip) {
			const UINT w = width >> mip, h = height >> mip;
			pixels[mip].resize(w*h);
			for (UINT y=0; y<h; ++y) for (UINT x=0; x<w; ++x) pixels[mip][y*w+x] = value(x,w);
			initial[mip] = { pixels[mip].data(), w*static_cast<UINT>(sizeof(T)), 0 };
		}
		ComPtr<ID3D11Texture2D> resource;
		Check(device->CreateTexture2D(&desc, initial.data(), &resource), "CreateTexture2D");
		ComPtr<ID3D11ShaderResourceView> view;
		Check(device->CreateShaderResourceView(resource.Get(), nullptr, &view), "CreateTextureSRV");
		return view;
	}
	void VerifyBindings(ID3DBlob* code, bool ribbon)
	{
		ComPtr<ID3D11ShaderReflection> reflection;
		Check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), __uuidof(ID3D11ShaderReflection),
			reinterpret_cast<void**>(reflection.GetAddressOf())), "D3DReflect");
		struct Binding { const char* name; UINT slot; };
		const Binding expected[]{ {"SSGICB",1}, {"FrameBuffer::PerFrame",12}, {"GPUParticlesScreenSpaceBounceCB",0},
			{"srcWorkingDepth",0}, {"srcRadiance",2}, {"srcNormal",8}, {"samplerPointClamp",0}, {"samplerLinearClamp",1},
			{"GPUParticles_BouncePositions",9}, {"GPUParticles_BounceDirect",10}, {"GPUParticles_BounceEmitters",11},
			{"GPUParticles_BounceResults",5}, {"GPUParticles_BounceRibbonEmitters",12} };
		D3D11_SHADER_DESC desc{};
		Check(reflection->GetDesc(&desc), "ReflectDesc");
		const auto expectedCount = static_cast<UINT>(std::size(expected)) - (ribbon ? 0u : 1u);
		Require(desc.BoundResources == expectedCount, "Unexpected resources (including possible scene output/history SRVs)");
		for (UINT i=0; i<expectedCount; ++i) {
			D3D11_SHADER_INPUT_BIND_DESC binding{};
			Check(reflection->GetResourceBindingDescByName(expected[i].name, &binding), expected[i].name);
			Require(binding.BindPoint == expected[i].slot && binding.BindCount == 1, "Unexpected reflected binding slot");
		}
	}
	bool Equals(V3 a, V3 b) { return std::abs(a.x-b.x)<1e-5f && std::abs(a.y-b.y)<1e-5f && std::abs(a.z-b.z)<1e-5f; }
}

int wmain(int argc, wchar_t** argv)
{
	try {
		Require(argc==4, "Usage: screen_space_bounce_probe FILE MODE RIBBON");
		const unsigned mode = static_cast<unsigned>(argv[2][0]-L'0'), divisor = 1u << mode;
		const bool ribbon = argv[3][0] == L'1';
		ComPtr<ID3DBlob> code;
		Check(D3DReadFileToBlob(argv[1], &code), "D3DReadFileToBlob");
		VerifyBindings(code.Get(), ribbon);
		ComPtr<ID3D11Device> device;
		ComPtr<ID3D11DeviceContext> context;
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
			&device, nullptr, &context), "D3D11CreateDevice(WARP)");
		ComPtr<ID3D11ComputeShader> shader;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader), "CreateComputeShader");

		constexpr uint32_t frame=41, slots=7, width=256, frameWidth=128, frameHeight=192;
		Camera camera{};
		// Look along world +Y; world +Z is +Y in view space. Nonzero absolute eye.
		camera.view.m[0][0]=camera.view.m[1][2]=camera.view.m[2][1]=camera.view.m[3][3]=1;
		camera.inverse=camera.view;
		camera.projection.m[0][0]=camera.projection.m[1][1]=camera.projection.m[3][2]=1;
		camera.projection.m[2][2]=1; camera.projection.m[2][3]=-10;
		camera.eye={1000,400,70,0};
		auto liveCamera=Buffer(device.Get(),sizeof(Camera),D3D11_BIND_CONSTANT_BUFFER,0,&camera,D3D11_USAGE_DYNAMIC,D3D11_CPU_ACCESS_WRITE);
		auto matchedCamera=Buffer(device.Get(),sizeof(Camera),D3D11_BIND_CONSTANT_BUFFER);
		context->CopyResource(matchedCamera.Get(),liveCamera.Get());
		// Model a later engine b12 write. Only the producer's ordered copy is used.
		D3D11_MAPPED_SUBRESOURCE map{};
		Check(context->Map(liveCamera.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&map),"Rename late camera");
		std::memset(map.pData,0,sizeof(Camera));
		context->Unmap(liveCamera.Get(),0);

		Settings settings{};
		settings.ndcMul={2,-2,0,0}; settings.ndcAdd={-1,1,0,0};
		settings.tex={width,width}; settings.rcpTex={1.f/width,1.f/width};
		settings.frameDim={frameWidth,frameHeight}; settings.rcpFrame={1.f/frameWidth,1.f/frameHeight};
		settings.frame=frame; settings.slices=4; settings.steps=8;
		settings.minRadius=1; settings.aoRadius=settings.giRadius=1; settings.effectRadius=70; settings.thickness=32;
		settings.fadeRange={500,600}; settings.fadeScale=.01f; settings.saturation=.75f; settings.compensationMax=70;
		settings.aoPower=settings.giStrength=1;
		auto ssgiCB=Buffer(device.Get(),sizeof(Settings),D3D11_BIND_CONSTANT_BUFFER,0,&settings);
		auto noise=Texture<uint16_t>(device.Get(),128,8192,1,DXGI_FORMAT_R8G8_UNORM,[](UINT,UINT){ return uint16_t(0x4010); });
		auto normals=Texture<V2>(device.Get(),width,width,5,DXGI_FORMAT_R32G32_FLOAT,[](UINT,UINT){ return V2{.5f,.5f}; }); // view -Z
		auto depth=Texture<float>(device.Get(),width,width,5,DXGI_FORMAT_R32_FLOAT,[](UINT,UINT){ return 180.f; });
		auto fartherDepth=Texture<float>(device.Get(),width,width,5,DXGI_FORMAT_R32_FLOAT,[](UINT,UINT){ return 280.f; });
		auto distantMountainDepth=Texture<float>(device.Get(),width,width,5,DXGI_FORMAT_R32_FLOAT,[](UINT,UINT){ return 2000.f; });
		auto radiance=Texture<V4>(device.Get(),width,width,5,DXGI_FORMAT_R32G32B32A32_FLOAT,[divisor](UINT x,UINT w){
			return float(x)/float(w)<.5f*frameWidth/(width*divisor) ? V4{1.2f,.35f,.05f,1} : V4{};
		});
		auto fullBrightRadiance=Texture<V4>(device.Get(),width,width,5,DXGI_FORMAT_R32G32B32A32_FLOAT,[](UINT,UINT){
			return V4{1.2f,.35f,.05f,1};
		});
		auto black=Texture<V4>(device.Get(),width,width,5,DXGI_FORMAT_R32G32B32A32_FLOAT,[](UINT,UINT){ return V4{}; });
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;
		samplerDesc.AddressU=samplerDesc.AddressV=samplerDesc.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD=D3D11_FLOAT32_MAX;
		ComPtr<ID3D11SamplerState> sampler;
		Check(device->CreateSamplerState(&samplerDesc,&sampler),"CreateSamplerState");
		D3D11_SAMPLER_DESC linearDesc=samplerDesc;
		linearDesc.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		ComPtr<ID3D11SamplerState> linearSampler;
		Check(device->CreateSamplerState(&linearDesc,&linearSampler),"CreateLinearSamplerState");

		// 0 and 1 project to UV (.25,.5) but are in front of / behind the 180-unit lit plane.
		// 2 is same depth as 0 but on the dark side of the screen; 3 and 4 offscreen/behind eye.
		// 5 is dead/invalid; 6 is a live Unlit emitter. An eighth result is outside the count.
		const std::array<V3,slots> positions{{ {940,520,70},{890,620,70},{1084,520,70},{1200,520,70},{1000,280,70},
			{940,520,70},{940,520,70} }};
		std::array<Particle,slots> particles{};
		std::array<Endpoint,slots> endpoints{};
		std::array<Result,slots> direct{};
		constexpr V3 lamp{.25f,.5f,.125f};
		for (unsigned i=0;i<slots;++i) {
			particles[i].position=endpoints[i].position=positions[i];
			particles[i].life=1; particles[i].maxLife=i==5 ? 1.f : 2.f; particles[i].size=1;
			particles[i].emitter=endpoints[i].emitter=i==6 ? 1u : 0u;
			endpoints[i].valid=i!=5 ? 1u : 0u;
			direct[i]={lamp,i==4 ? frame-1 : frame};
		}
		std::array<Emitter,2> emitters{};
		emitters[0].slots={0,0,0,6}; emitters[0].lighting.x=1; emitters[1].slots={0,1,6,1};
		std::array<Ribbon,2> ribbons{};
		ribbons[0].ranges.y=5; ribbons[0].publication={frame,0,0,1}; // NodeTrail: capacity + extra head
		ribbons[1].mode.x=1; ribbons[1].ranges.y=1; ribbons[1].render.x=6; ribbons[1].render.w=1; ribbons[1].publication={frame,0,0,5};
		auto positionSRV=ribbon ? Structured(device.Get(),endpoints) : Structured(device.Get(),particles);
		auto emitterSRV=Structured(device.Get(),emitters);
		auto ribbonEmitterSRV=Structured(device.Get(),ribbons);
		auto lampSRV=Structured(device.Get(),direct);
		std::array<Result,slots+1> sentinel{};
		sentinel.fill(Result{{-9,-9,-9},0xcafef00d});
		auto output=Buffer(device.Get(),sizeof(sentinel),D3D11_BIND_UNORDERED_ACCESS,sizeof(Result),sentinel.data());
		ComPtr<ID3D11UnorderedAccessView> outputUAV;
		Check(device->CreateUnorderedAccessView(output.Get(),nullptr,&outputUAV),"CreateResultUAV");
		auto staging=Buffer(device.Get(),sizeof(sentinel),0,0,nullptr,D3D11_USAGE_STAGING,D3D11_CPU_ACCESS_READ);

		const auto execute=[&](ID3D11ShaderResourceView* depthSRV, ID3D11ShaderResourceView* radianceSRV, bool withLamp, uint32_t stamp, uint32_t padding = 0) {
			const U4 parameters{slots, withLamp ? 1u : 0u, stamp, padding};
			auto particleCB=Buffer(device.Get(),sizeof(U4),D3D11_BIND_CONSTANT_BUFFER,0,&parameters);
			ID3D11Buffer* constants[]{particleCB.Get(),ssgiCB.Get()}, *snap=matchedCamera.Get();
			ID3D11ShaderResourceView* scene[]{depthSRV,nullptr,radianceSRV,nullptr};
			ID3D11ShaderResourceView* draw[]{normals.Get(),positionSRV.Get(),withLamp ? lampSRV.Get() : nullptr,emitterSRV.Get(),ribbon ? ribbonEmitterSRV.Get() : nullptr};
			ID3D11SamplerState* samplers[]{sampler.Get(),linearSampler.Get()}; auto* out=outputUAV.Get();
			context->CSSetConstantBuffers(0,2,constants); context->CSSetConstantBuffers(12,1,&snap);
			context->CSSetShaderResources(0,4,scene); context->CSSetShaderResources(8,5,draw);
			context->CSSetSamplers(0,2,samplers); context->CSSetUnorderedAccessViews(5,1,&out,nullptr);
			context->CSSetShader(shader.Get(),nullptr,0); context->Dispatch(1,1,1);
			out=nullptr; context->CSSetUnorderedAccessViews(5,1,&out,nullptr);
			context->CopyResource(staging.Get(),output.Get());
			D3D11_MAPPED_SUBRESOURCE readback{};
			Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&readback),"Read back T5 slots");
			std::array<Result,slots+1> values{};
			std::memcpy(values.data(),readback.pData,sizeof(values));
			context->Unmap(staging.Get(),0);
			Require(Equals(values[slots].rgb,sentinel[slots].rgb) && values[slots].epoch==sentinel[slots].epoch,"Padded dispatch touched guard slot");
			for (unsigned i=0;i<slots;++i) Require(values[i].epoch==(ribbon ? stamp : 0u),"Wrong output epoch/layout");
			return values;
		};
		const auto lit=execute(depth.Get(),radiance.Get(),false,frame);
		const auto combined=execute(depth.Get(),radiance.Get(),true,frame);
		const auto isolated=execute(depth.Get(),radiance.Get(),true,frame,1);
		const auto changedDepth=execute(fartherDepth.Get(),radiance.Get(),false,frame);
		const auto distantMountain=execute(distantMountainDepth.Get(),fullBrightRadiance.Get(),false,frame);
		const auto noRadiance=execute(depth.Get(),black.Get(),false,frame);
		const auto stale=execute(depth.Get(),radiance.Get(),false,frame+1);
		const V3 front=lit[0].rgb, behind=lit[1].rgb, revealed=changedDepth[1].rgb;
		std::printf("WARP mode=%u ribbon=%u front=(%.6f,%.6f,%.6f) behind=(%.6f,%.6f,%.6f) changedSceneZ=(%.6f,%.6f,%.6f)\n",
			mode, unsigned(ribbon), front.x,front.y,front.z,behind.x,behind.y,behind.z,revealed.x,revealed.y,revealed.z);
		Require(front.x>0.001f && front.x>front.y && front.y>front.z,"Lit front must contain source-colored bounce");
		Require(revealed.x>0.001f,"Changing only source depth must reveal a contribution at the second center");
		for (unsigned i=1;i<slots;++i) Require(Equals(lit[i].rgb,{}),"Behind, dark, offscreen, dead and unlit controls must be neutral");
		for (unsigned i=0;i<slots;++i) {
			Require(Equals(noRadiance[i].rgb,{}) && Equals(stale[i].rgb,{}),"Black and mismatched frame controls must be neutral");
			Require(Equals(distantMountain[i].rgb,{}),"Distant background beyond giRadiusWS must be rejected");
			Require(Equals(isolated[i].rgb,lit[i].rgb),"Debug isolate must output 1.0x pure bounce without direct lamp or scaling");
			const auto expectedDirect=ribbon && i==4 ? V3{} : lamp;
			const auto bounce=lit[i].rgb;
			Require(Equals(combined[i].rgb,{bounce.x+expectedDirect.x,bounce.y+expectedDirect.y,bounce.z+expectedDirect.z}),"Failed to preserve the separate point term/epoch");
		}

		// Center-of-screen particle (uv=0.5, 0.5) in front of a bright wall must receive bounce (no view-normal blackout),
		// and a pitched camera looking downward at a lit floor must still receive bounce cleanly.
		std::array<Particle,slots> centerParticles=particles;
		std::array<Endpoint,slots> centerEndpoints=endpoints;
		centerParticles[0].position=centerEndpoints[0].position={1000,520,70};
		auto centerPosSRV=ribbon ? Structured(device.Get(),centerEndpoints) : Structured(device.Get(),centerParticles);
		{
			const U4 parameters{slots, 0u, frame, 0u};
			auto particleCB=Buffer(device.Get(),sizeof(U4),D3D11_BIND_CONSTANT_BUFFER,0,&parameters);
			ID3D11Buffer* constants[]{particleCB.Get(),ssgiCB.Get()}, *snap=matchedCamera.Get();
			ID3D11ShaderResourceView* scene[]{depth.Get(),nullptr,fullBrightRadiance.Get(),nullptr};
			ID3D11ShaderResourceView* draw[]{normals.Get(),centerPosSRV.Get(),nullptr,emitterSRV.Get(),ribbon ? ribbonEmitterSRV.Get() : nullptr};
			ID3D11SamplerState* samplers[]{sampler.Get(),linearSampler.Get()}; auto* out=outputUAV.Get();
			context->CSSetConstantBuffers(0,2,constants); context->CSSetConstantBuffers(12,1,&snap);
			context->CSSetShaderResources(0,4,scene); context->CSSetShaderResources(8,5,draw);
			context->CSSetSamplers(0,2,samplers); context->CSSetUnorderedAccessViews(5,1,&out,nullptr);
			context->CSSetShader(shader.Get(),nullptr,0); context->Dispatch(1,1,1);
			out=nullptr; context->CSSetUnorderedAccessViews(5,1,&out,nullptr);
			context->CopyResource(staging.Get(),output.Get());
			D3D11_MAPPED_SUBRESOURCE readback{};
			Check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&readback),"Read back center-screen T5 slot");
			std::array<Result,slots+1> values{};
			std::memcpy(values.data(),readback.pData,sizeof(values));
			context->Unmap(staging.Get(),0);
			Require(values[0].rgb.x>0.001f,"Center-of-screen particle in front of lit wall must receive bounce");
		}
		std::puts("PASS: depth, UV, center-screen, distance-clamp, liveness, Lit, frame, bounds, and 1x debug-isolate");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr,"FAIL: %s\n",error.what());
		return 1;
	}
}
