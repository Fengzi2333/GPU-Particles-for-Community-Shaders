#include "../../CommunityShaders/src/Features/GPUParticlesMeshLoader.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshFiles.h"
#include "../../CommunityShaders/src/Features/GPUParticlesMeshObj.h"
#include <fstream>
#include <iostream>
#include <thread>
using namespace GPUParticlesMesh;
static int assertions = 0;
static void Check(bool value, const char* message) { ++assertions; if (!value) throw std::runtime_error(message); }
static void Write(const std::filesystem::path& path, const char* text) { std::ofstream file(path, std::ios::binary); file << text; if (!file) throw std::runtime_error("fixture write"); }
static MeshLoadRequest Request(uint64_t generation, uint64_t emitter, std::string path = "nested/a.obj")
{
	MeshLoadRequest request; request.generation = generation; request.emitter = emitter;
	request.mesh.asset = std::move(path); request.mesh.format = AssetFormat::OBJ; request.mesh.valid = true; return request;
}
int main(int argc, char** argv)
{
	try {
		Check(argc == 2, "evidence argument");
		const auto content = std::filesystem::path(argv[1]) / "content";
		std::filesystem::create_directories(content / "nested/textures");
		Write(content / "nested/a.obj", "mtllib a.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nusemtl red\nf 1/1 2/2 3/3\n");
		Write(content / "nested/a.mtl", "newmtl red\nKd 0.8 0.1 0.2\nmap_Kd textures/base.dds\n");
		Write(content / "nested/textures/base.dds", "physical pin fixture, not GPU texture decode");
		Write(content / "nested/bad.obj", "v 0 0 0\nf 1 2 3\n");
		Write(content / "nested/absent-texture.obj", "mtllib missing.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl bad\nf 1 2 3\n");
		Write(content / "nested/missing.mtl", "newmtl bad\nmap_Kd textures/missing.dds\n");
		auto capability = Files::ContentRoot::Open(content); Check(bool(capability), "authorized root open");
		auto root = std::make_shared<Files::ContentRoot>(std::move(*capability));
		MeshLoader loader;
		Check(!loader.Submit(Request(1, 1)), "uninitialized rejection");
		Check(bool(loader.Reset(1, root)), "reset");
		Check(!loader.Reset(1, root), "same generation rejected");
		Check(!loader.Submit(Request(0, 1)), "stale request rejected");
		Check(!loader.Submit(Request(1, 1, "../outside.obj")), "parent path rejected");
		Check(bool(loader.Submit(Request(1, 1))), "submit good");
		Check(bool(loader.Submit(Request(1, 2, "NESTED\\A.OBJ"))), "case alias submit");
		Check(bool(loader.Submit(Request(1, 1))), "repeat emitter idempotent");
		Check(bool(loader.Submit(Request(1, 3, "nested/bad.obj"))), "bad isolate submit");
		Check(bool(loader.Submit(Request(1, 4, "nested/absent-texture.obj"))), "missing texture submit");
		Check(bool(loader.PumpGameThread()), "real production OBJ pump");
		Check(loader.Usage().imports == 3, "case aliases imported only once");
		Check(loader.Drain(0).empty(), "stale drain cannot steal results");
		auto results = loader.Drain(1); Check(results.size() == 4, "one result per emitter");
		const MeshLoadResult* first = nullptr; const MeshLoadResult* second = nullptr;
		for (const auto& result : results) {
			if (result.emitter == 1) first = &result;
			if (result.emitter == 2) second = &result;
			if (result.emitter >= 3) Check(result.error.has_value() && !result.asset, "localized content failure");
		}
		Check(first && second && first->asset && !first->error, "good asset ready");
		Check(first->asset == second->asset, "same immutable shared data");
		Check(first->asset->source.path == "nested/a.obj" && first->asset->source.contentGeneration == 1, "normalized source generation");
		Check(first->asset->indices.size() == 3, "actual triangle");
		Check(first->asset->materials.at(1).baseColor[0] == .8f, "actual MTL import");
		Check(first->asset->materials.at(1).baseColorTexture.path == "nested/textures/base.dds", "actual dependency resolution");
		Check(loader.Usage().cpuBytes > 0 && loader.Usage().retainedBufferBytes == 0 && loader.Usage().stagingPeakBytes == 0, "CPU accounting and no engine GPU pin/staging");
		Check(bool(loader.PumpGameThread()) && loader.Usage().imports == 3 && loader.Drain(1).empty(), "no per-frame imports");
		bool wrong = false; std::thread foreign([&] { wrong = !loader.PumpGameThread(); }); foreign.join();
		Check(wrong, "game owner thread mismatch rejected");
		Check(!loader.ScheduleGameThread(), "offline SKSE not claimed");
		Check(bool(loader.Submit(Request(1, 5))), "late shared submit");
		auto late = loader.Drain(1); Check(late.size() == 1 && late[0].asset == first->asset, "late shared publication");
		const auto oldBytes = loader.Usage().cpuBytes;
		Check(bool(loader.Submit(Request(1, 6, "nested/bad.obj"))), "old result queued");
		Check(bool(loader.Reset(2, root)), "generation replacement");
		Check(loader.Drain(1).empty() && loader.Drain(2).empty(), "old queued results cancelled");
		Check(loader.Usage().cpuBytes > 0 && loader.Usage().cpuBytes < oldBytes, "external old asset lease still charged");
		Check(bool(loader.Submit(Request(2, 7))), "new gen submit");
		Check(bool(loader.PumpGameThread()), "new gen pump");
		auto next = loader.Drain(2); Check(next.size() == 1 && next[0].asset && next[0].asset != first->asset, "new gen own data");
		Check(next[0].asset->source.contentGeneration == 2, "new gen source identity");
		Check(bool(loader.Reset(3, root)), "reset for flip");
		auto flip = Request(3, 8); flip.mesh.flipV = true;
		Check(bool(loader.Submit(flip)) && bool(loader.PumpGameThread()), "flip import");
		auto flipped = loader.Drain(3); Check(flipped.size() == 1 && flipped[0].asset, "flipped ready");
		Check(flipped[0].asset->vertices[0].uv[1] == 1 && flipped[0].asset->vertices[0].tangent[3] == -first->asset->vertices[0].tangent[3], "UV flip recomputes tangent handedness");
		Check(flipped[0].asset->source.importOptions != first->asset->source.importOptions, "import option identity differs");
		Check(bool(loader.Reset(4, root)), "reset explicit map");
		auto mapped = Request(4, 9); Asset::MaterialSource material; material.baseColor = { .2f, .3f, .4f, .5f }; material.metallic = .7f; mapped.materials["red"] = material;
		Check(bool(loader.Submit(mapped)) && bool(loader.PumpGameThread()), "explicit map pump");
		auto mapping = loader.Drain(4); Check(mapping.size() == 1 && mapping[0].asset && mapping[0].asset->materials[1].metallic == .7f, "explicit slot mapping precedence");
		MeshLoader concurrent; Check(bool(concurrent.Reset(1, root)), "concurrent reset");
		std::array<bool, 8> submitted{}; std::vector<std::thread> writers;
		for (size_t i = 0; i < submitted.size(); ++i) writers.emplace_back([&, i] { submitted[i] = bool(concurrent.Submit(Request(1, i))); });
		for (auto& writer : writers) writer.join();
		for (bool success : submitted) Check(success, "concurrent owned request");
		Check(bool(concurrent.PumpGameThread()), "concurrent requests pump");
		auto shared = concurrent.Drain(1); Check(shared.size() == 8 && concurrent.Usage().imports == 1, "concurrent same path deduplicated");
		for (const auto& result : shared) Check(result.asset == shared[0].asset, "concurrent shared publication");
		Write(content / "nested/heavy.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\n");
		{ std::ofstream file(content / "nested/heavy.obj", std::ios::app | std::ios::binary); for (int i = 0; i < 1000; ++i) file << "f 1 2 3\n"; }
		MeshLoader bounded; Limits ceilings; ceilings.cpuPeakBytes = 16ull * 1024 * 1024;
		Check(bool(bounded.Reset(1, root, ceilings)), "bounded reset");
		for (uint64_t i = 0; i < 80; ++i) { auto item = Request(1, i, "nested/heavy.obj"); item.mesh.surface.roughness = .04f + float(i) / 100; item.material = Asset::MaterialSource{}; Check(bool(bounded.Submit(std::move(item))), "bounded request admitted"); }
		Check(bool(bounded.PumpGameThread()), "aggregate CPU pump");
		auto boundedResults = bounded.Drain(1); size_t successes = 0, failures = 0;
		for (auto& result : boundedResults) { if (result.asset) ++successes; if (result.error && result.error->code == Asset::ErrorCode::Memory) ++failures; }
		Check(successes > 0 && failures > 0, "aggregate assets cannot each allocate independent CPU ceiling");
		Check(bounded.Usage().cpuBytes <= ceilings.cpuPeakBytes, "aggregate resident CPU bounded");
		std::cout << "AGGREGATE_READY=" << successes << "\nAGGREGATE_MEMORY_REJECTED=" << failures << '\n';
		// Replacement is exercised through the production Loader, not a patched MTL string.
		const char* triangle = "v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl steel\nf 1 2 3\n";
		const std::string mixed = std::string(triangle) + "usemtl wood\nf 1 2 3\n";
		Write(content / "nested/no-library.obj", triangle);
		Write(content / "nested/missing-library.obj", (std::string("mtllib absent.mtl\n") + triangle).c_str());
		Write(content / "nested/mixed-missing.obj", (std::string("mtllib absent.mtl\n") + mixed).c_str());
		Write(content / "nested/mapped.obj", (std::string("mtllib mapped.mtl\n") + mixed).c_str());
		Write(content / "nested/unsafe-library.obj", (std::string("mtllib ../outside.mtl\n") + triangle).c_str());
		Asset::MaterialSource steel; steel.metallic = .8f; steel.roughness = .15f;
		const MeshMaterialMap steelOnly{ { "steel", steel } }, complete{ { "steel", steel }, { "wood", steel } };
		auto scenario = [&](const char* path, const MeshMaterialMap& map, bool expected, const char* message) {
			MeshLoader instance; Check(bool(instance.Reset(1, root)), "replacement scenario reset");
			auto request = Request(1, 1, path); request.materials = map;
			Check(bool(instance.Submit(std::move(request))) && bool(instance.PumpGameThread()), "replacement scenario submit/pump");
			auto output = instance.Drain(1); Check(output.size() == 1, "replacement scenario result");
			Check(bool(output[0].asset) == expected && output[0].error.has_value() != expected, message);
			std::cout << "CASE=" << message << " READY=" << bool(output[0].asset);
			if (output[0].error) std::cout << " ERROR=" << output[0].error->message;
			std::cout << '\n';
			return std::move(output[0]);
		};
		auto noLibrary = scenario("nested/no-library.obj", steelOnly, true, "complete mapping resolves undefined usemtl");
		Check(noLibrary.asset->materials[1].metallic == .8f && noLibrary.asset->materials[1].roughness == .15f, "replacement constants preserved");
		scenario("nested/no-library.obj", {}, false, "unmapped undefined usemtl rejected");
		scenario("nested/missing-library.obj", steelOnly, true, "complete mapping does not consume missing library");
		scenario("nested/missing-library.obj", {}, false, "unmapped missing library rejected");
		scenario("nested/mixed-missing.obj", steelOnly, false, "partial mapping still requires missing library");
		scenario("nested/unsafe-library.obj", steelOnly, false, "full coverage cannot bypass authored library path validation");
		Write(content / "nested/mapped.mtl", "newmtl steel\nbump bad.dds\nmap_Kd ../unconsumed.dds\nnewmtl wood\nKd 0.4 0.5 0.6\n");
		auto partial = scenario("nested/mapped.obj", steelOnly, true, "partial mapping ignores only covered bad semantics and source texture");
		Check(partial.asset->materials[2].baseColor[0] == .4f, "uncovered material actually imported");
		scenario("nested/mapped.obj", {}, false, "uncovered bump remains unsupported");
		Write(content / "nested/mapped.mtl", "newmtl steel\nbump ignored.dds\nnewmtl wood\nbump rejected.dds\n");
		scenario("nested/mapped.obj", complete, true, "complete mapping replaces unsupported materials");
		scenario("nested/mapped.obj", steelOnly, false, "mixed uncovered bad material is not skipped");
		Write(content / "nested/mapped.mtl", "newmtl steel\nbump ignored.dds\nnewmtl wood\nmap_Kd ../consumed.dds\n");
		scenario("nested/mapped.obj", steelOnly, false, "consumed dangerous source texture rejected");
		Write(content / "nested/mapped.mtl", "newmtl steel\nbump ignored.dds\nnewmtl wood\nmap_Kd textures/missing.dds\n");
		scenario("nested/mapped.obj", steelOnly, false, "consumed absent source texture rejected");
		auto dangerous = steelOnly; dangerous["steel"].baseColorTexture.path = "../consumed.dds";
		scenario("nested/no-library.obj", dangerous, false, "consumed dangerous replacement texture rejected");
		dangerous["steel"].baseColorTexture.path = "C:/outside.dds";
		scenario("nested/no-library.obj", dangerous, false, "consumed absolute replacement texture rejected");
		std::filesystem::create_directories(content / "Textures"); Write(content / "Textures/a.dds", "physical uppercase texture pin");
		auto uppercase = NifTextureReference("Textures\\a.dds");
		Check(uppercase && *uppercase == "Textures/a.dds", "production NIF prefix accepts ASCII case and separators");
		Check(bool(root->OpenFile(*uppercase, 1024)), "uppercase NIF texture passes actual physical capability open");
		Check(bool(NifTextureReference("tExTuReS/a.dds")), "mixed-case NIF prefix admitted");
		Check(!NifTextureReference("Textures/../a.dds") && !NifTextureReference("C:/Textures/a.dds") && !NifTextureReference("TexturesX/a.dds"), "NIF prefix fix retains confinement");
		auto upperMaterial = steelOnly; upperMaterial["steel"].baseColorTexture.path = *uppercase;
		scenario("nested/no-library.obj", upperMaterial, true, "uppercase consumed replacement texture physically opened");
		const Asset::MaterialReplacement resolve = [&](std::string_view name) -> const Asset::MaterialSource* { return name == "steel" ? &steel : nullptr; };
		Check(!Asset::ParseMtl("newmtl steel\nbump x\nnewmtl steel\n", "a.mtl", {}, resolve), "covered MTL duplicate names still rejected");
		Asset::Limits strict; strict.materials = 1;
		Check(!Asset::ParseMtl("newmtl steel\nbump x\nnewmtl wood\n", "a.mtl", strict, resolve), "covered MTL count cap retained");
		strict = {}; strict.lineBytes = 12;
		Check(!Asset::ParseMtl("newmtl steel\nbump overly-long-ignored-field\n", "a.mtl", strict, resolve), "covered MTL line cap retained");
		strict = {}; strict.fileBytes = 8;
		Check(!Asset::ParseMtl("newmtl steel\n", "a.mtl", strict, resolve), "covered MTL file cap retained");
		strict = {}; strict.cpuBytes = 4096;
		Check(!Asset::ImportObj(triangle, { "a.obj" }, {}, strict, resolve), "complete replacements do not bypass parser CPU cap");
		// Preserve explicit imported PBR before the host applies its authored-field masks.
		Write(content / "nested/pbr.obj", (std::string("mtllib pbr.mtl\n") + mixed).c_str());
		Write(content / "nested/textures/ao.dds", "physical AO pin fixture");
		Write(content / "nested/pbr.mtl", "newmtl steel\nPm 0.8\nPr 0\nmap_AO textures/ao.dds\nnewmtl wood\nPm 0.8\nPr 0.15\n");
		auto pbr = scenario("nested/pbr.obj", {}, true, "explicit MTL Pm/Pr survives production Loader");
		Check(pbr.asset->materials[1].metallic == .8f && pbr.asset->materials[1].roughness == 0, "explicit Pr zero is not default/missing");
		Check(pbr.asset->materials[2].metallic == .8f && pbr.asset->materials[2].roughness == .15f, "explicit Pr 0.15 preserved");
		Check(pbr.asset->materials[1].ambientOcclusion == 1 && pbr.asset->materials[1].ambientOcclusionTexture.path == "nested/textures/ao.dds", "explicit source AO and its physical pin retained");
		MeshLoader hostMaskBoundary; Check(bool(hostMaskBoundary.Reset(1, root)), "host mask boundary reset");
		auto authored = Request(1, 1, "nested/pbr.obj"); authored.mesh.surface.metallic = .2f; authored.mesh.surface.roughness = .9f; authored.mesh.surface.occlusion = .3f;
		Check(bool(hostMaskBoundary.Submit(authored)) && bool(hostMaskBoundary.PumpGameThread()), "host mask boundary pump");
		auto unmasked = hostMaskBoundary.Drain(1);
		Check(unmasked.size() == 1 && unmasked[0].asset && unmasked[0].asset->materials[1].metallic == .8f && unmasked[0].asset->materials[1].roughness == 0 && unmasked[0].asset->materials[1].ambientOcclusion == 1, "leaf does not infer authored masks from Surface values");
		Asset::MaterialSource completeOverride; completeOverride.metallic = .35f; completeOverride.roughness = .6f;
		auto explicitOverride = scenario("nested/pbr.obj", { { "steel", completeOverride } }, true, "complete replacement still outranks imported PBR");
		Check(explicitOverride.asset->materials[1].metallic == .35f && explicitOverride.asset->materials[1].roughness == .6f && explicitOverride.asset->materials[2].roughness == .15f, "replacement and uncovered imported PBR priorities");
		Write(content / "nested/polygon.obj", "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n");
		auto workScenario = [&](uint64_t work, bool expected) {
			MeshLoader instance; Limits limits; limits.polygonWork = work;
			Check(bool(instance.Reset(1, root, limits)), "nonzero bounded polygon limit admitted");
			Check(bool(instance.Submit(Request(1, 1, "nested/polygon.obj"))) && bool(instance.PumpGameThread()), "polygon work request pump");
			auto output = instance.Drain(1); Check(output.size() == 1 && bool(output[0].asset) == expected, "configured work budget reaches ParseObj");
			if (!expected) Check(output[0].error && output[0].error->code == Asset::ErrorCode::Limit && output[0].error->message == "Polygon operation limit", "low polygon work is deterministic Limit failure");
			else Check(output[0].asset->indices.size() == 6, "high polygon budget produces complete quad");
		};
		workScenario(1, false); workScenario(4096, true); workScenario(Asset::MaximumPolygonWork, true);
		MeshLoader invalidWork; Limits invalid; invalid.polygonWork = 0;
		Check(!invalidWork.Reset(1, root, invalid), "zero polygon budget rejected by Reset");
		invalid.polygonWork = Asset::MaximumPolygonWork + 1;
		Check(!invalidWork.Reset(1, root, invalid), "polygon budget above supported maximum rejected");
		invalid.polygonWork = UINT64_MAX;
		Check(!invalidWork.Reset(1, root, invalid), "polygon budget cannot wrap uint64 work counter");
		Check(!Asset::ImportObj(triangle, { "a.obj" }, {}, {}, {}, 0), "direct ImportObj zero work rejected");
		Check(!Asset::ImportObj(triangle, { "a.obj" }, {}, {}, {}, UINT64_MAX), "direct ImportObj wrapping work rejected");
		std::cout << "CONFIGURABLE_POLYGON_WORK_AND_SOURCE_PBR=1\n";
		std::cout << "REPLACEMENT_AND_PATH_CASE_COMBINATIONS=1\n";
		std::cout << "ASSERTIONS=" << assertions << "\nPRODUCTION_OBJ_LOADER=1\nREAL_BSMODELDB_DEMAND=0\nSKSE_TASK_EXECUTED=0\n"; return 0;
	} catch (const std::exception& failure) { std::cerr << "FAIL after " << assertions << ": " << failure.what() << '\n'; return 1; }
}
