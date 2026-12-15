#define NOMINMAX
#include <cstdio>
#if __has_include("GPUParticlesMaterialTexture.h")
#	include "GPUParticlesMaterialTexture.h"
int main()
{
	using namespace GPUParticlesMaterial;
	int checks = 0, failed = 0;
	auto check = [&](bool ok, const char* name) {++checks;if(!ok){++failed;std::printf("FAIL %s\n",name);} };
	uint8_t pixel[4] = { 128, 64, 255, 0 };
	DirectX::Image src{ 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, 4, 4, pixel };
	DirectX::ScratchImage out;
	check(SUCCEEDED(PrepareTexture(src, false, 1, 1, out)), "linear color prepare");
	float texel[4]{};
	GPUParticlesSpritePrep::ReadTexel(out.GetImages()[0], 0, 0, true, texel);
	check(std::abs(texel[0] - 128.f / 255) < .006f && texel[2] == 1, "linear source converted to fixed sRGB pool; alpha zero keeps RGB");
	src.format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	check(SUCCEEDED(PrepareTexture(src, false, 1, 1, out)), "sRGB color prepare");
	GPUParticlesSpritePrep::ReadTexel(out.GetImages()[0], 0, 0, true, texel);
	check(std::abs(texel[0] - .2158605f) < .001f, "sRGB color decodes independently of other slices");
	check(FAILED(PrepareTexture(src, true, 1, 1, out)), "sRGB scalar rejected");
	for (auto format : { DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R8_SNORM, DXGI_FORMAT_R8_UINT }) {
		src.format = format;
		check(FAILED(PrepareTexture(src, false, 1, 1, out)), "float/signed/integer source rejected, not clipped");
	}
	src.format = DXGI_FORMAT_R8G8B8A8_UNORM;
	check(SUCCEEDED(PrepareTexture(src, true, 2, 2, out)), "scalar resize and mip");
	check(out.GetMetadata().format == DXGI_FORMAT_R8_UNORM && out.GetImageCount() == 2, "scalar output is R8_UNORM with 2 mips");
	check(out.GetImages()[0].format == DXGI_FORMAT_R8_UNORM && out.GetImages()[1].format == DXGI_FORMAT_R8_UNORM, "scalar mip formats are R8_UNORM");
	const auto* p0 = out.GetImages()[0].pixels;
	const auto* p1 = out.GetImages()[1].pixels;
	check(p0[0] == 128 && p0[1] == 128 && p0[2] == 128 && p0[3] == 128 && p1[0] == 128, "scalar uses R8 only, no premultiply");
	DirectX::TexMetadata meta{};
	meta.width = meta.height = 1;
	meta.depth = meta.arraySize = meta.mipLevels = 1;
	meta.dimension = DirectX::TEX_DIMENSION_TEXTURE2D;
	meta.format = src.format;
	check(ValidMetadata(meta), "plain DDS");
	meta.miscFlags = DirectX::TEX_MISC_TEXTURECUBE;
	check(!ValidMetadata(meta), "cube rejected");
	meta.miscFlags = 0;
	meta.arraySize = 2;
	check(!ValidMetadata(meta), "array rejected");
	meta.arraySize = 1;
	meta.dimension = DirectX::TEX_DIMENSION_TEXTURE3D;
	check(!ValidMetadata(meta), "volume rejected");
	meta.dimension = DirectX::TEX_DIMENSION_TEXTURE2D;
	meta.width = 16385;
	check(!ValidMetadata(meta), "hardware dimensions enforced");
	check(!ValidAllocation(16384, 16384, 2048, 16), "D3D11 resource byte limit and overflow enforced");
	uint8_t checker[16] = { 0, 0, 0, 0, 255, 255, 255, 0, 255, 255, 255, 0, 0, 0, 0, 0 };
	src = { 2, 2, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 8, 16, checker };
	check(SUCCEEDED(PrepareTexture(src, false, 1, 1, out)), "color shrink");
	GPUParticlesSpritePrep::ReadTexel(out.GetImages()[0], 0, 0, true, texel);
	check(std::abs(texel[0] - .5f) < .006f, "filter averages linear light even when all alpha zero");
	std::printf("MATERIAL_INPUTS_TEXTURE checks=%d failed=%d\n", checks, failed);
	return failed ? 1 : 0;
}
#else
int main()
{
	std::puts("FAIL independent non-premultiplied texture preparation absent");
	return 1;
}
#endif
