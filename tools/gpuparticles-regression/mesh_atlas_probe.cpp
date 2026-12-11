#include <filesystem>
#include <fstream>
#include "../../CommunityShaders/src/Features/GPUParticlesMeshAtlas.h"
#include <cstdarg>
#include <cstdio>
#include <iostream>
#include <map>
#include <stdexcept>

namespace Atlas = GPUParticlesMesh::Atlas;
namespace Asset = GPUParticlesMesh::Asset;
using GPUParticlesMesh::SurfaceGpu;
using Microsoft::WRL::ComPtr;
namespace
{
	int assertions = 0, failures = 0;
	std::vector<std::string> resourceNames;
	void Check(bool value, const char* label) { ++assertions; if (value) std::cout << "PASS " << label << '\n'; else { ++failures; std::cerr << "FAIL " << label << '\n'; } }
	void Hr(HRESULT result, const char* label) { if (FAILED(result)) { std::cerr << "HRESULT=" << std::hex << static_cast<unsigned long>(result) << std::dec << ' ' << label << '\n'; throw std::runtime_error(label); } }
	struct Device { ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; };
	Device Warp()
	{
		Device result; D3D_FEATURE_LEVEL level{};
		Hr(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, result.device.GetAddressOf(), &level, result.context.GetAddressOf()), "Create WARP device");
		if (level < D3D_FEATURE_LEVEL_11_0) throw std::runtime_error("WARP feature level below 11"); return result;
	}
	using Pixel = std::array<uint8_t, 4>;
	std::string Save(const DirectX::ScratchImage& image)
	{
		DirectX::Blob blob;
		Hr(DirectX::SaveToDDSMemory(image.GetImages(), image.GetImageCount(), image.GetMetadata(), DirectX::DDS_FLAGS_FORCE_DX10_EXT, blob), "Save actual DDS memory");
		return { reinterpret_cast<const char*>(blob.GetBufferPointer()), blob.GetBufferSize() };
	}
	std::string DDS(size_t width, size_t height, Pixel color, bool checker = false, bool xyz = false, bool bc5 = false)
	{
		DirectX::ScratchImage image; Hr(image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, 1), "Initialize DDS fixture");
		const auto& base = image.GetImages()[0];
		for (size_t y = 0; y < height; ++y) for (size_t x = 0; x < width; ++x) {
			auto p = color;
			if (checker) { const auto v = static_cast<uint8_t>(((x + y) % 2) ? 255 : 0); p = { v, v, v, 255 }; }
			if (xyz) p = x % 2 ? Pixel{128,255,128,255} : Pixel{255,128,128,255};
			std::memcpy(base.pixels + y * base.rowPitch + x * 4, p.data(), 4);
		}
		if (!bc5) return Save(image);
		DirectX::ScratchImage compressed;
		Hr(DirectX::Compress(base, DXGI_FORMAT_BC5_UNORM, DirectX::TEX_COMPRESS_DEFAULT, .5f, compressed), "Compress actual BC5 DDS fixture");
		return Save(compressed);
	}
	std::string MultiDDS(bool cube)
	{
		DirectX::ScratchImage image;
		if (cube) Hr(image.InitializeCube(DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, 1, 1), "Initialize cube DDS");
		else Hr(image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, 2, 1), "Initialize array DDS");
		std::memset(image.GetPixels(), 128, image.GetPixelsSize()); return Save(image);
	}
	uint64_t Bytes(uint32_t w, uint32_t h, uint32_t layers)
	{
		uint64_t sum = 0; do { sum += uint64_t(w) * h * 4 * layers; if (w == 1 && h == 1) break; w = std::max(1u,w/2); h = std::max(1u,h/2); } while (true); return sum;
	}
	std::vector<Pixel> Read(Device& device, const Atlas::TextureArray& array, uint32_t slice, uint32_t mip)
	{
		D3D11_TEXTURE2D_DESC description{}; array.texture->GetDesc(&description);
		description.Usage = D3D11_USAGE_STAGING; description.BindFlags = 0; description.CPUAccessFlags = D3D11_CPU_ACCESS_READ; description.MiscFlags = 0;
		ComPtr<ID3D11Texture2D> staging; Hr(device.device->CreateTexture2D(&description,nullptr,staging.GetAddressOf()),"Create array staging readback");
		device.context->CopyResource(staging.Get(),array.texture.Get());
		D3D11_MAPPED_SUBRESOURCE map{}; const UINT subresource = D3D11CalcSubresource(mip,slice,array.mips);
		Hr(device.context->Map(staging.Get(),subresource,D3D11_MAP_READ,0,&map),"Map actual array slice/mip");
		const uint32_t w = std::max(1u,array.width >> mip), h = std::max(1u,array.height >> mip);
		std::vector<Pixel> pixels(size_t(w)*h);
		// Map is per D3D11CalcSubresource, never pretend slices are rowPitch*height apart.
		// The runtime's actual DepthPitch bounds every mapped byte access.
		for (uint32_t y=0;y<h;++y) for (uint32_t x=0;x<w;++x) {
			const size_t offset = size_t(y)*map.RowPitch + size_t(x)*4;
			if (offset+4 > map.DepthPitch) { device.context->Unmap(staging.Get(),subresource); throw std::runtime_error("Mapped DepthPitch does not cover requested texel"); }
			std::memcpy(pixels[size_t(y)*w+x].data(),static_cast<const uint8_t*>(map.pData)+offset,4);
		}
		if (slice == 2 && mip == 0) std::cout << "STAGING_SLICE=" << slice << " ROW_PITCH=" << map.RowPitch << " DEPTH_PITCH=" << map.DepthPitch << '\n';
		device.context->Unmap(staging.Get(),subresource); return pixels;
	}
	uint32_t Slot(const SurfaceGpu& s, size_t kind)
	{
		switch(kind) { case 0:return s.textures0.x;case 1:return s.textures0.y;case 2:return s.textures0.z;case 3:return s.textures0.w;case 4:return s.textures1.x;case 5:return s.textures1.y;default:return s.textures1.z; }
	}
	bool Near(int actual,int expected,int tolerance=2) { return std::abs(actual-expected)<=tolerance; }
	bool ShaderCheck(Device& device, const Atlas::Prepared& atlas, const std::filesystem::path& bytecode)
	{
		std::ifstream stream(bytecode,std::ios::binary); if (!stream) throw std::runtime_error("Missing compiled probe shader");
		const std::string code((std::istreambuf_iterator<char>(stream)),{});
		ComPtr<ID3D11ComputeShader> shader; Hr(device.device->CreateComputeShader(code.data(),code.size(),nullptr,shader.GetAddressOf()),"Create compiled probe compute shader");
		D3D11_BUFFER_DESC desc{}; desc.ByteWidth=static_cast<UINT>(atlas.surfaces.size()*sizeof(SurfaceGpu)); desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.StructureByteStride=sizeof(SurfaceGpu);
		D3D11_SUBRESOURCE_DATA initial{atlas.surfaces.data(),0,0}; ComPtr<ID3D11Buffer> surfaces; Hr(device.device->CreateBuffer(&desc,&initial,surfaces.GetAddressOf()),"Create actual 112B surface buffer");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};srvDesc.Format=DXGI_FORMAT_UNKNOWN;srvDesc.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;srvDesc.Buffer.NumElements=static_cast<UINT>(atlas.surfaces.size());
		ComPtr<ID3D11ShaderResourceView> surfaceView;Hr(device.device->CreateShaderResourceView(surfaces.Get(),&srvDesc,surfaceView.GetAddressOf()),"Create surface buffer SRV");
		desc.ByteWidth=6*16;desc.StructureByteStride=16;desc.BindFlags=D3D11_BIND_UNORDERED_ACCESS;ComPtr<ID3D11Buffer> output;Hr(device.device->CreateBuffer(&desc,nullptr,output.GetAddressOf()),"Create shader output");
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};uavDesc.Format=DXGI_FORMAT_UNKNOWN;uavDesc.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;uavDesc.Buffer.NumElements=6;
		ComPtr<ID3D11UnorderedAccessView> uav;Hr(device.device->CreateUnorderedAccessView(output.Get(),&uavDesc,uav.GetAddressOf()),"Create shader output UAV");
		ID3D11ShaderResourceView* views[]{atlas.arrays[0].view.Get(),atlas.arrays[1].view.Get(),surfaceView.Get()};ID3D11UnorderedAccessView* targets[]{uav.Get()};
		device.context->CSSetShader(shader.Get(),nullptr,0);device.context->CSSetShaderResources(0,3,views);device.context->CSSetUnorderedAccessViews(0,1,targets,nullptr);device.context->Dispatch(1,1,1);
		ID3D11ShaderResourceView* nullViews[3]{};ID3D11UnorderedAccessView* nullUav[1]{};device.context->CSSetShaderResources(0,3,nullViews);device.context->CSSetUnorderedAccessViews(0,1,nullUav,nullptr);device.context->CSSetShader(nullptr,nullptr,0);
		desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.MiscFlags=0;desc.StructureByteStride=0;ComPtr<ID3D11Buffer> staging;Hr(device.device->CreateBuffer(&desc,nullptr,staging.GetAddressOf()),"Create shader staging");
		device.context->CopyResource(staging.Get(),output.Get());D3D11_MAPPED_SUBRESOURCE map{};Hr(device.context->Map(staging.Get(),0,D3D11_MAP_READ,0,&map),"Read actual GPU shader results");
		std::array<std::array<float,4>,6> values{};std::memcpy(values.data(),map.pData,sizeof(values));device.context->Unmap(staging.Get(),0);
		bool valid = true;
		for(size_t i=0;i<3;++i) {
			bool color=true;for(size_t channel=0;channel<4;++channel) { const float expected=channel==i || channel==3 ? 1.0f:0.0f;color &= std::abs(values[i*2][channel]-expected)<.0001f; }
			Check(color,"GPU semantic slice and SurfaceGpu112 mapping");valid &= color;
			Check(std::abs(values[i*2+1][0]-.5f)<.01f,"GPU scalar mip remains linear data");
		}
		return valid;
	}
}
// Observational shim ONLY: records calls/names. It does not set GUID private data,
// and this test does not claim the production Utils/D3D naming implementation ran.
namespace Util
{
	void SetResourceName(ID3D11DeviceChild* resource,const char* format,...)
	{
		if (!resource) throw std::runtime_error("Null resource passed for naming");
		std::array<char,256> text{};va_list args;va_start(args,format);vsnprintf_s(text.data(),text.size(),_TRUNCATE,format,args);va_end(args);resourceNames.emplace_back(text.data());
	}
}
int wmain(int argc,wchar_t** argv)
{
	try {
		if(argc!=3) throw std::runtime_error("Usage: mesh_atlas_probe.exe shader.bin positive|negative");
		const bool negative=std::wstring_view(argv[2])==L"negative";
		std::cout << "RESOURCE_NAMING=observation shim only; no GUID naming claim\nSCOPE=actual Atlas::Build with WARP, no main/PBR/game integration claim\nATLAS_CREATES_ARRAYS_ONLY=1 SURFACE_BUFFER_BYTES_ARE_FUTURE_RESERVATION=1\n";
		auto device=Warp();
		std::map<std::string,std::string> sources;
		sources["red.dds"]=DDS(3,5,{255,0,0,255});sources["green.dds"]=DDS(5,3,{0,255,0,255});sources["blue.dds"]=DDS(1,1,{0,0,255,255});
		sources["shared.dds"]=DDS(2,2,{0,0,0,255},true);sources["middle.dds"]=DDS(1,1,{128,128,128,255});
		sources["normal-bc5.dds"]=DDS(4,4,{128,128,255,255},false,false,true);sources["normal-xyz.dds"]=DDS(3,2,{128,128,255,255},false,true);sources["normal-xy.dds"]=DDS(2,3,{128,128,0,255});
		std::vector<Atlas::SurfaceInput> inputs(8);
		const auto request=[](const char* path,Asset::ColorSpace color=Asset::ColorSpace::Linear,bool xy=false){return Atlas::TextureRequest{path,color,xy};};
		for(size_t i=0;i<3;++i) { inputs[i].textures[0]=request(i==0?"red.dds":i==1?"green.dds":"blue.dds",Asset::ColorSpace::SRGB); for(size_t k:{size_t(1),size_t(4),size_t(5),size_t(6)})inputs[i].textures[k]=request("shared.dds"); }
		inputs[0].textures[2]=request("shared.dds",Asset::ColorSpace::SRGB);inputs[1].textures[2]=request("red.dds");inputs[2].textures[2]=request("blue.dds",Asset::ColorSpace::SRGB);
		inputs[0].textures[3]=request("normal-bc5.dds");inputs[1].textures[3]=request("normal-xyz.dds");inputs[2].textures[3]=request("normal-xy.dds",Asset::ColorSpace::Linear,true);
		inputs[3].textures[0]=inputs[0].textures[0];inputs[4].textures[0]=request("shared.dds",Asset::ColorSpace::SRGB);inputs[4].textures[2]=request("shared.dds");inputs[4].textures[3]=request("normal-xyz.dds",Asset::ColorSpace::Linear,true);
		inputs[5].textures[0]=request("middle.dds",Asset::ColorSpace::SRGB);inputs[6].textures[0]=request("middle.dds");
		inputs[7].constants.baseOpacity={.2f,.3f,.4f,.6f};inputs[7].constants.emission={2,1,0,1};inputs[7].constants.parameters={.2f,.35f,.8f,.04f};
		std::map<std::string,size_t> reads;
		Atlas::ReadSource reader=[&](std::string_view path,uint64_t maximumBytes)->Asset::Result<std::string>{auto& count=reads[std::string(path)];if(++count!=1)return Asset::Fail(Asset::ErrorCode::Path,"Source reopened after immutable snapshot");auto found=sources.find(std::string(path));if(found==sources.end())return Asset::Fail(Asset::ErrorCode::Path,"Missing DDS fixture");if(found->second.size()>maximumBytes)return Asset::Fail(Asset::ErrorCode::Limit,"DDS fixture exceeds requested read ceiling");return found->second;};
		const auto build=[&](std::span<const Atlas::SurfaceInput> surfaces,uint64_t gpu=268435456,uint64_t cpu=536870912,uint64_t file=134217728){reads.clear();return Atlas::Build(device.device.Get(),device.context.Get(),surfaces,reader,gpu,cpu,file);};
		auto atlas=build(inputs);Check(bool(atlas),"actual Atlas::Build accepts real DDS sources");if(!atlas)throw std::runtime_error(atlas.error().message);
		Check(reads.size()==sources.size() && std::all_of(reads.begin(),reads.end(),[](const auto& p){return p.second==1;}),"each unique DDS read once across all semantic candidates");
		Check(sizeof(SurfaceGpu)==112 && atlas->surfaces.size()==inputs.size(),"SurfaceGpu112 material cardinality");
		Check(atlas->arrays[0].slices==6 && atlas->arrays[2].slices==4 && atlas->arrays[3].slices==4,"semantic dedup includes color space and normalXY");
		Check(Slot(atlas->surfaces[0],0)==Slot(atlas->surfaces[3],0) && Slot(atlas->surfaces[5],0)!=Slot(atlas->surfaces[6],0),"source identity dedup and distinct color-space slices");
		Check(Slot(atlas->surfaces[1],3)!=Slot(atlas->surfaces[4],3),"same normal DDS distinct XYZ versus XY options");
		uint64_t required=inputs.size()*sizeof(SurfaceGpu);
		for(size_t kind=0;kind<7;++kind) {
			const auto& array=atlas->arrays[kind];Check(array.texture && array.view && array.slices>0,"all seven semantic arrays are real GPU resources");
			D3D11_TEXTURE2D_DESC desc{};array.texture->GetDesc(&desc);D3D11_SHADER_RESOURCE_VIEW_DESC srv{};array.view->GetDesc(&srv);
			const auto format=kind==0 || kind==2 ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:DXGI_FORMAT_R8G8B8A8_UNORM;
			Check(desc.Format==format && srv.Format==format && srv.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2DARRAY && srv.Texture2DArray.ArraySize==array.slices,"color SRGB versus linear data resource and SRV formats");
			const auto bytes=Bytes(desc.Width,desc.Height,desc.ArraySize);Check(bytes==array.bytes,"exact NPOT mip and array byte accounting");required+=bytes;
			for(const auto& surface:atlas->surfaces) Check(Slot(surface,kind)==UINT32_MAX || Slot(surface,kind)<array.slices,"every surface texture index lies in its semantic array");
		}
		Check(required==atlas->gpuBytes,"GPU total includes all arrays mips plus future surface buffer");
		Check(resourceNames.size()==14 && std::all_of(resourceNames.begin(),resourceNames.end(),[](const auto& n){return n.starts_with("GPUParticles::MeshTextureArray");}),"all array and SRV naming calls observed without GUID assertion");
		Check(atlas->arrays[0].width==5 && atlas->arrays[0].height==5 && atlas->arrays[0].mips==3,"NPOT sources normalized to semantic maximum extent");
		for(uint32_t slice=0;slice<3;++slice) for(uint32_t mip=0;mip<atlas->arrays[0].mips;++mip) {const Pixel expected=slice==0?Pixel{255,0,0,255}:slice==1?Pixel{0,255,0,255}:Pixel{0,0,255,255};auto pixels=Read(device,atlas->arrays[0],slice,mip);Check(std::all_of(pixels.begin(),pixels.end(),[&](Pixel p){return p==expected;}),"actual staging each slice and mip contains its own solid color");}
		const auto colorMip=Read(device,atlas->arrays[0],Slot(atlas->surfaces[4],0),atlas->arrays[0].mips-1)[0];
		const auto scalarMip=Read(device,atlas->arrays[1],0,atlas->arrays[1].mips-1)[0];
		std::cout << "FILTER_SRGB=" << int(colorMip[0]) << " FILTER_SCALAR=" << int(scalarMip[0]) << '\n';
		Check(Near(colorMip[0],188) && Near(scalarMip[0],128),"sRGB linear-light mip oracle versus scalar linear average");
		const auto srgbMiddle=Read(device,atlas->arrays[0],Slot(atlas->surfaces[5],0),0)[0];const auto linearMiddle=Read(device,atlas->arrays[0],Slot(atlas->surfaces[6],0),0)[0];
		Check(Near(srgbMiddle[0],128) && Near(linearMiddle[0],188),"source color-space conversion happens exactly once");
		for(uint32_t slice=0;slice<atlas->arrays[3].slices;++slice) for(uint32_t mip=0;mip<atlas->arrays[3].mips;++mip) {const auto pixels=Read(device,atlas->arrays[3],slice,mip);bool unit=true;for(auto p:pixels){double length=0;for(size_t k=0;k<3;++k){const double n=double(p[k])/127.5-1;length+=n*n;}unit &= std::isfinite(length) && std::abs(std::sqrt(length)-1)<.018;}Check(unit,"BC5 XY XYZ normal slice and mip stays finite unit length");}
		const auto bc5Normal=Read(device,atlas->arrays[3],Slot(atlas->surfaces[0],3),0)[0];const auto xyNormal=Read(device,atlas->arrays[3],Slot(atlas->surfaces[2],3),0)[0];
		Check(bc5Normal[2]>250 && xyNormal[2]>250,"BC5 and explicit XY reconstruct positive Z instead of losing blue");
		for(size_t kind=0;kind<7;++kind)Check(Slot(atlas->surfaces[7],kind)==UINT32_MAX,"missing texture stays UINTMAX no radial substitute");
		Check(atlas->surfaces[7].baseOpacity.w==.6f && atlas->surfaces[7].emission.x==2 && atlas->surfaces[7].parameters.y==.35f,"resolved fallback material constants retained");
		const bool shaderValid=ShaderCheck(device,*atlas,argv[1]);
		if(negative){std::cout << "NEGATIVE_TARGET_REJECTED=" << (!shaderValid?1:0) << '\n';std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << '\n';return !shaderValid && failures?1:2;}
		Check(shaderValid,"compiled positive GPU consumer accepts atlas mapping");
		const uint64_t peak=atlas->cpuPeakBound;std::cout << "GPU_REQUIRED=" << required << " CPU_PEAK_BOUND=" << peak << '\n';
		Check(bool(build(inputs,required)),"exact GPU budget accepted");Check(bool(build(inputs,required+1)),"GPU budget plus one accepted");auto gpuLow=build(inputs,required-1);Check(!gpuLow && gpuLow.error().code==Asset::ErrorCode::Limit,"GPU budget minus one refuses candidate");
		Check(bool(build(inputs,required,peak)),"exact CPU peak bound accepted");Check(bool(build(inputs,required,peak+1)),"CPU peak bound plus one accepted");auto cpuLow=build(inputs,required,peak-1);Check(!cpuLow,"CPU peak bound minus one refuses candidate");
		uint64_t borrowed = inputs.size() * (sizeof(Atlas::SurfaceInput) + sizeof(SurfaceGpu));
		for (const auto& input : inputs) for (const auto& texture : input.textures) borrowed += texture.path.capacity();
		uint64_t snapshots = 0; for (const auto& source : sources) snapshots += source.second.size() + 64;
		Check(peak >= borrowed + snapshots, "CPU peak covers borrowed records strings and unique encoded snapshots");
		auto fatInput = inputs; const auto originalCapacity = fatInput[7].textures[0].path.capacity(); fatInput[7].textures[0].path.reserve(131072);
		const auto capacityDelta = fatInput[7].textures[0].path.capacity() - originalCapacity;
		auto fat = build(fatInput); Check(fat && fat->cpuPeakBound >= peak + capacityDelta, "unused borrowed string capacity is charged in CPU peak");
		Check(!build(fatInput, required, peak), "borrowed string capacity cannot hide behind empty texture path");
		D3D11_BUFFER_DESC overlapDesc{};overlapDesc.ByteWidth=4096;overlapDesc.Usage=D3D11_USAGE_DEFAULT;overlapDesc.BindFlags=D3D11_BIND_VERTEX_BUFFER;ComPtr<ID3D11Buffer> other;Hr(device.device->CreateBuffer(&overlapDesc,nullptr,other.GetAddressOf()),"Create real other resident overlap buffer");
		const uint64_t total=required*2+overlapDesc.ByteWidth;const uint64_t remaining=total-atlas->gpuBytes-overlapDesc.ByteWidth;
		std::cout << "OVERLAP_TOTAL=" << total << " OLD_ATLAS_NOMINAL=" << atlas->gpuBytes << " OTHER_RESOURCE=" << overlapDesc.ByteWidth << " CALL_REMAINING=" << remaining << '\n';
		auto replacement=build(inputs,remaining);Check(bool(replacement) && atlas->arrays[0].texture,"remaining budget admits candidate while actual old atlas and other buffer stay alive");Check(!build(inputs,remaining-1),"overlap remaining budget minus one refuses candidate");
		std::vector<Atlas::SurfaceInput> noTextures(1);reads.clear();auto fallback=build(noTextures);Check(fallback && reads.empty() && fallback->gpuBytes==112 && std::all_of(fallback->arrays.begin(),fallback->arrays.end(),[](const auto& a){return !a.texture && !a.view && a.slices==0;}),"constants-only material creates no fallback texture and charges surface bytes");
		auto malformed=inputs;malformed[0].constants.baseOpacity.x=NAN;Check(!build(malformed),"NaN surface rejected");malformed=inputs;malformed[0].constants.parameters.y=.039f;Check(!build(malformed),"roughness below frozen range rejected");malformed=inputs;malformed[0].constants.channelsAndFlags.z=4;Check(!build(malformed),"invalid scalar channel rejected");
		for(auto path:{"../bad.dds","C:/bad.dds","//host/share/a.dds","a.dds:stream"}){malformed=noTextures;malformed[0].textures[0]=request(path);auto invalid=build(malformed);Check(!invalid && invalid.error().code==Asset::ErrorCode::Path && reads.empty(),"unsafe source path rejected before callback");}
		auto another=Warp();reads.clear();auto mismatch=Atlas::Build(device.device.Get(),another.context.Get(),inputs,reader,required,peak);Check(!mismatch && mismatch.error().code==Asset::ErrorCode::Unsupported && reads.empty(),"cross-device context rejected before loading");
		auto readFailure=Atlas::Build(device.device.Get(),device.context.Get(),inputs,[](auto,uint64_t)->Asset::Result<std::string>{return Asset::Fail(Asset::ErrorCode::Path,"fixture read failure");},required,peak);Check(!readFailure && readFailure.error().message=="fixture read failure","source read failure remains structured");
		const auto testEncoded=[&](std::string encoded,uint64_t gpu=268435456,uint64_t cpu=536870912,uint64_t maxFile=134217728){auto one=noTextures;one[0].textures[0]=request("test.dds",Asset::ColorSpace::SRGB);return Atlas::Build(device.device.Get(),device.context.Get(),one,[&](auto,uint64_t maximumBytes)->Asset::Result<std::string>{if(encoded.size()>maximumBytes)return Asset::Fail(Asset::ErrorCode::Limit,"DDS fixture exceeds requested read ceiling");return encoded;},gpu,cpu,maxFile);};
		Check(!testEncoded("not DDS"),"bad DDS metadata rejected");Check(!testEncoded(MultiDDS(false)),"DDS array source rejected");Check(!testEncoded(MultiDDS(true)),"DDS cube source rejected");
		const auto& red=sources.at("red.dds");Check(bool(testEncoded(red,268435456,536870912,red.size())),"exact encoded file byte cap accepted");Check(!testEncoded(red,268435456,536870912,red.size()-1),"encoded file cap minus one rejected");
		std::string huge=red;const uint32_t dimension=16384;std::memcpy(huge.data()+12,&dimension,4);std::memcpy(huge.data()+16,&dimension,4);DirectX::TexMetadata hugeMetadata{};const HRESULT metadataStatus=DirectX::GetMetadataFromDDSMemory(reinterpret_cast<const uint8_t*>(huge.data()),huge.size(),DirectX::DDS_FLAGS_NONE,hugeMetadata);
		Check(SUCCEEDED(metadataStatus) && hugeMetadata.width==16384 && hugeMetadata.height==16384,"huge metadata negative control generated without huge payload allocation");auto hugeRejected=testEncoded(huge,1024*1024);Check(!hugeRejected && hugeRejected.error().code==Asset::ErrorCode::Limit,"metadata-only extreme resource refused by GPU budget before allocation");
		Check(!testEncoded(red,268435456,1),"tiny CPU budget rejects before source/decode allocations");
		uint64_t invalidBytes=0;Check(!Atlas::MipBytes(16385,1,1,invalidBytes) && !Atlas::MipBytes(1,1,2049,invalidBytes),"hardware dimension and layer limits reject metadata-only extremes");
		{
			Atlas::ColdCache coldCache{};
			auto cachedBuilt=Atlas::Build(device.device.Get(),device.context.Get(),inputs,reader,required,peak,134217728,&coldCache);
			Check(bool(cachedBuilt) && coldCache.device.Get()==device.device.Get() && coldCache.textureBytes>0,"ColdCache populated on Atlas::Build");
			auto hotInputs=inputs;
			hotInputs[0].constants.baseOpacity.w=0.42f;
			hotInputs[0].constants.emission.x=3.5f;
			Atlas::Prepared reused{};
			Check(Atlas::TryReuseColdCache(device.device.Get(),coldCache,hotInputs,reused) &&
				reused.arrays[0].texture.Get()==cachedBuilt->arrays[0].texture.Get() &&
				reused.surfaces[0].baseOpacity.w==0.42f && reused.surfaces[0].emission.x==3.5f &&
				reused.surfaces[0].textures0.x==cachedBuilt->surfaces[0].textures0.x,
				"TryReuseColdCache reuses texture arrays across hot material changes");
			auto missInputs=inputs;
			missInputs[0].textures[0].path="textures/nonexistent_cache_miss.dds";
			Atlas::Prepared missed{};
			Check(!Atlas::TryReuseColdCache(device.device.Get(),coldCache,missInputs,missed),"TryReuseColdCache misses when texture path changes");
		}
		std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << '\n';return failures?1:0;
	}catch(const std::exception& error){std::cerr << "FATAL " << error.what() << '\n';std::cout << "ASSERTIONS=" << assertions << " FAILURES=" << failures << " FATAL=1\n";return 2;}
}
