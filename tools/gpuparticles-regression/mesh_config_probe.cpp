#include "GPUParticlesMeshGpu.h"
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	unsigned assertions = 0;
	void Check(bool value, const char* message)
	{
		++assertions;
		if (!value) throw std::runtime_error(message);
	}
	using Values = std::map<std::pair<std::string, std::string>, std::string>;
	GPUParticlesMesh::Config Parse(const Values& values, unsigned& warnings)
	{
		return GPUParticlesMesh::Parse([&](const char* section, const char* key) -> const char* {
			const auto found = values.find({ section, key });
			return found == values.end() ? nullptr : found->second.c_str();
		}, [&](const char*, const char*, const char*) { ++warnings; });
	}
}

int main()
{
	try {
		using namespace GPUParticlesMesh;
		Check(Limits{}.polygonWork == 64'000'000, "polygon work default");
		for (const auto* path : { "meshes/effects/chip.nif", "mesh\\shape.OBJ", "a b/c.dds", "abc/file", "leaf.nif" })
			Check(Paths::SafeRelative(path), "valid relative path rejected");
		for (const auto* path : { "", "/root.nif", "\\root.nif", "C:\\a.nif", "C:a.nif", "\\\\server\\share", "../a.nif", "dir/../a.nif", "dir/./a", "dir//a", "dir/", "dir\\", "dir/.. /a", "dir./a", "file ", "file.", "a:stream", "a?b", "a*b", "a|b", "a\nb", "con", "NUL.dds", "folder/AUX.dat", "COM1.nif", "lpt9.dat", "CONIN$", "con .txt", "COM1 .obj", "COM\xC2\xB9.nif" })
			Check(!Paths::SafeRelative(path), "unsafe relative path accepted");
		Check(Paths::NormalizeRelative("meshes\\leaf.nif") == "meshes/leaf.nif", "path normalization");
		Check(Paths::ResolveDependency("models/leaf.obj", "textures/leaf.dds") == "models/textures/leaf.dds", "relative dependency");
		Check(Paths::ResolveDependency("models/leaf.obj", "../textures/leaf.dds").empty(), "dependency traversal");
		std::string nulPath("a\0b", 3);
		Check(!Paths::SafeRelative(nulPath), "embedded NUL path accepted");

		unsigned warnings = 0;
		auto empty = Parse({}, warnings);
		Check(!empty.valid && warnings == 1, "missing asset must reject");
		Values values{ { { "Mesh", "Asset" }, "meshes\\effects\\shard.NIF" } };
		warnings = 0;
		auto config = Parse(values, warnings);
		Check(config.valid && config.format == AssetFormat::NIF && warnings == 0, "valid NIF/default parse");
		Check(config.asset == "meshes/effects/shard.NIF", "asset identity slashes");
		Check(config.axisScale.x == 1 && config.axisScale.y == 1 && config.axisScale.z == 1, "scale default");
		Check(config.surface.shading == Shading::PBR && config.surface.roughness == .5f && config.surface.metallic == 0, "PBR defaults");
		Check(config.surface.dielectricF0 == .04f && config.surface.occlusion == 1, "PBR F0/AO defaults");
		Check(config.rotationSpace == RotationSpace::Local && config.angularDegreesMax.x == 0, "rotation defaults");
		values[{ "Mesh", "Asset" }] = "different.obj";
		Check(Parse(values, warnings).format == AssetFormat::OBJ, "OBJ format");
		for (const auto* asset : { "../escape.nif", "C:/escape.obj", "a.fbx", "CON.nif", "" }) {
			values[{ "Mesh", "Asset" }] = asset;
			Check(!Parse(values, warnings).valid, "invalid asset admission");
		}
		values[{ "Mesh", "Asset" }] = "part.obj";
		values[{ "Mesh", "AxisScale" }] = "-2, 0, 4";
		values[{ "Orientation", "Source" }] = "Emitter";
		values[{ "Orientation", "UpdateMode" }] = "AtSpawn";
		values[{ "Orientation", "EulerDegrees" }] = "10,20,30";
		values[{ "MeshRotation", "RandomMin" }] = "10,20,30";
		values[{ "MeshRotation", "RandomMax" }] = "-1,40,-3";
		values[{ "MeshRotation", "AngularVelocityMin" }] = "-90,-60,-30";
		values[{ "MeshRotation", "AngularVelocityMax" }] = "90,60,30";
		values[{ "MeshRotation", "Space" }] = "World";
		values[{ "MeshMaterial", "Shading" }] = "Unlit";
		values[{ "MeshMaterial", "DoubleSided" }] = "true";
		values[{ "MeshMaterial", "NormalEncoding" }] = "BC5";
		values[{ "MeshMaterial", "RoughnessChannel" }] = "G";
		values[{ "MeshMaterial", "MetallicChannel" }] = "B";
		values[{ "MeshMaterial", "OcclusionChannel" }] = "A";
		config = Parse(values, warnings);
		Check(config.axisScale.x == -2 && config.axisScale.y == 0 && config.axisScale.z == 4, "signed/zero scale lost");
		Check(config.orientationSource == GPUParticlesCross::Source::Emitter && config.orientationUpdate == GPUParticlesCross::UpdateMode::AtSpawn, "orientation sources");
		Check(config.eulerDegrees.y == 20, "orientation offset");
		Check(config.randomDegreesMin.x == -1 && config.randomDegreesMax.x == 10 && config.randomDegreesMin.z == -3, "random component ordering");
		Check(config.randomDegreesMin.y == 20 && config.randomDegreesMax.y == 40, "unreversed random component");
		Check(config.angularDegreesMin.x == -90 && config.angularDegreesMax.z == 30 && config.rotationSpace == RotationSpace::World, "three-dimensional rotation");
		Check(config.surface.shading == Shading::Unlit && config.surface.doubleSided && config.surface.normalEncoding == NormalEncoding::BC5, "surface modes");
		Check(config.surface.channels == std::array<uint32_t, 3>{ 2, 1, 3 }, "scalar channel mapping");
		for (const auto* invalid : { "nan,1,2", "1,2", "1,2,3,4", "1,2,", "1e300,2,3", "1junk,2,3" }) {
			values[{ "Mesh", "AxisScale" }] = invalid;
			config = Parse(values, warnings);
			Check(config.axisScale.x == 1 && config.axisScale.y == 1 && config.axisScale.z == 1, "invalid vector partial write");
		}
		for (const auto* invalid : { "nan", "inf", "-1", "1.1", "1junk", "" }) {
			values[{ "MeshMaterial", "Metallic" }] = invalid;
			Check(Parse(values, warnings).surface.metallic == 0, "invalid scalar fallback");
		}
		values[{ "MeshMaterial", "Roughness" }] = "0";
		Check(Parse(values, warnings).surface.roughness == .5f, "roughness domain");
		values[{ "MeshMaterial", "Roughness" }] = "0.04";
		Check(Parse(values, warnings).surface.roughness == .04f, "CS roughness minimum");
		values[{ "MeshMaterial", "NormalTexture" }] = "../unsafe.dds";
		Check(!Paths::SafeRelative(Parse(values, warnings).surface.textures[0]), "unsafe texture silently became default material");
		values[{ "MeshMaterial", "NormalTexture" }] = "";
		Check(Parse(values, warnings).surface.textures[0].empty(), "explicit texture unbind");
		values[{ "MeshMaterial", "NormalTexture" }] = "textures\\normal.dds";
		Check(Parse(values, warnings).surface.textures[0] == "textures/normal.dds", "normal texture path");

		Limits limits;
		Check(limits.gpuPeakBytes == 268435456 && limits.trianglesPerGroup == 1048576, "confirmed GPU ceilings");
		Check(limits.cpuPeakBytes == 536870912 && limits.fileBytes == 134217728, "CPU guard defaults");
		Check(sizeof(State) == 48 && offsetof(State, valid) == 44, "sidecar layout");
		config.randomDegreesMin = { 0, -720, 350 };
		config.randomDegreesMax = { 720, 0, 370 };
		config.angularDegreesMin = { -90, 0, -180 };
		config.angularDegreesMax = { 90, 0, 180 };
		config.flipV = true; // Asset loader bakes UVs and regenerates tangent handedness once.
		const auto gpu = BuildEmitterGpu(config, Quaternion{}, 5, 9, 100, 7, 0x123456789ABCDEF0ull, 17, 19);
		Check(gpu.axisScale.w == 0, "baked FlipV applied a second time by draw metadata");
		Check(sizeof(EmitterGpu) == 208 && sizeof(SurfaceGpu) == 112, "GPU metadata layout");
		Check(gpu.states.x == 5 && gpu.states.y == 9 && gpu.states.z == 100 && gpu.states.w == 7, "GPU identity ranges");
		Check(gpu.publication.x == 0x9ABCDEF0u && gpu.publication.y == 0x12345678u && gpu.publication.z == 17 && gpu.publication.w == 19, "full resource generation publication");
		Check(std::abs(gpu.randomAnglesMax.x - gpu.randomAnglesMin.x - 12.566370614f) < .00001f, "random range independently wrapped");
		Check(std::abs(gpu.randomAnglesMax.y - gpu.randomAnglesMin.y - 12.566370614f) < .00001f, "negative random range span lost");
		Check(std::abs(gpu.randomAnglesMax.z - gpu.randomAnglesMin.z - .34906585f) < .00001f, "random boundary range lost");
		Check(std::abs(gpu.angularVelocityMin.x + 1.57079633f) < .00001f && std::abs(gpu.angularVelocityMax.z - 3.14159265f) < .00001f, "angular units");
		SurfaceGpu surfaceGpu;
		Check(surfaceGpu.normalParameters.z == 1 && surfaceGpu.normalParameters.w == 1 && surfaceGpu.textures0.x == UINT32_MAX, "surface GPU neutral defaults");
		uint64_t product = 23;
		Check(CheckedProduct(0, UINT64_MAX, product) && product == 0, "zero product");
		Check(CheckedProduct(1048576, 8, product) && product == 8388608, "triangle reference bytes");
		Check(!CheckedProduct(UINT64_MAX, 2, product), "overflow product accepted");
		PeakBudget budget(256);
		Check(budget.Acquire(255) && budget.Resident() == 255, "budget max-1");
		Check(budget.Acquire(1) && budget.Peak() == 256, "budget maximum");
		Check(!budget.Acquire(1) && budget.Resident() == 256, "budget max+1 accepted");
		Check(!budget.Release(257) && budget.Resident() == 256, "invalid release");
		Check(budget.Release(256) && budget.Resident() == 0 && budget.Peak() == 256, "retire peak accounting");
		PeakBudget overlap(256);
		Check(overlap.Acquire(128) && !overlap.Acquire(129) && overlap.Resident() == 128, "candidate/live overlap omitted");
		PeakBudget overflow(UINT64_MAX);
		Check(overflow.Acquire(UINT64_MAX) && !overflow.Acquire(1), "budget wrap accepted");
		std::cout << "MESH_CONFIG_ASSERTIONS=" << assertions << "\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "MESH_CONFIG_FAIL after " << assertions << ": " << error.what() << "\n";
		return 1;
	}
}
