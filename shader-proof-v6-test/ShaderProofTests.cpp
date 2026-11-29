#include "../CommunityShaders/build/ALL/particle-collision-g0/diagnostic01/CollisionShaderProof.h"

// This byte-for-byte snapshot predates the instrumentation; use the same COM metadata in both proofs.
#define ParticleCollisionDiagnostic ShaderProofBaseline
#include "CollisionShaderProof.baseline.h"
#undef ParticleCollisionDiagnostic

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace Proof = ParticleCollisionDiagnostic::ShaderProof;
namespace Baseline = ShaderProofBaseline::ShaderProof;
namespace Metadata = Util::D3D11ShaderMetadata;
using Microsoft::WRL::ComPtr;
using Text = std::string_view;

struct Checks
{
	unsigned total = 0, failed = 0;
	bool Expect(const char* label, const char* requirement, bool pass)
	{
		++total;
		if (!pass) {
			++failed;
			std::printf("FAIL %s: %s\n", label, requirement);
		}
		return pass;
	}
};

static bool SameReason(const char* lhs, const char* rhs)
{
	return lhs && rhs ? Text{ lhs } == Text{ rhs } : lhs == rhs;
}

static bool SafeSite(const Proof::FailureSite& site)
{
	const auto end = std::find(site.text.begin(), site.text.end(), '\0');
	return end != site.text.end() && (site.ordinal == 0) == (end == site.text.begin()) &&
		std::all_of(end, site.text.end(), [](char c) { return c == '\0'; }) &&
		std::all_of(site.text.begin(), end, [](char c) {
			return c >= ' ' && c <= '~' && c != '\\' && c != '"' && c != '\'';
		});
}

static bool ExactSite(const Proof::FailureSite& site, UINT ordinal, Text row)
{
	return SafeSite(site) && site.ordinal == ordinal && Text{ site.text.data() } == row;
}

static Proof::FailureSite Scan(Checks& checks, const char* label, Text text, const char* expected,
	UINT ordinal = 0, Text row = {}, bool terrain = false)
{
	const Proof::detail::PositionRegisters position{ 0, 0, 15 };
	const Baseline::detail::PositionRegisters original{ 0, 0, 15 };
	Proof::FailureSite site{ 491 };
	site.text.fill('x');  // Reused outputs must not retain evidence on non-line failures or success.
	const auto* withSite = Proof::detail::ProveWithSite(text, position, terrain, &site);
	const auto* noSite = Proof::detail::Prove(text, position, terrain);
	checks.Expect(label, "original and both v6 entry points agree", SameReason(Baseline::detail::Prove(text, original, terrain), expected) &&
		SameReason(withSite, expected) && SameReason(noSite, expected));
	checks.Expect(label, "exact safe owned site", ExactSite(site, ordinal, row));
	return site;
}

static void TestScan(Checks& checks)
{
	const std::string declarations =
		"  // header\r\n\r\nvs_5_0\t\r\n"
		"dcl_globalFlags refactoringAllowed\n"
		"dcl_constantbuffer CB12[12], immediateIndexed\n"
		"  // ignored between declarations\r\n"
		"dcl_input v0.xyzw\n"
		"dcl_output_siv o0.xyzw, position\n";
	const std::string projection =
		"dp4 o0.x, cb12[8].xyzw, v0.xyzw\n"
		"dp4 o0.y, cb12[9].xyzw, v0.xyzw\n"
		"dp4 o0.z, cb12[10].xyzw, v0.xyzw\n"
		"dp4 o0.w, cb12[11].xyzw, v0.xyzw\n";
	const auto complete = declarations + projection + "ret \r\n // ignored after return\n";
	Scan(checks, "direct proof + terminal NUL", complete + '\0', nullptr);
	Scan(checks, "strict mode without offset", complete, "vs-terrain-offset-provenance", 0, {}, true);
	Scan(checks, "valid operations but no position provenance", declarations + "mov o0.xyzw, v0.xyzw\nret\n", "vs-position-provenance");
	Scan(checks, "missing ret", declarations + projection, "vs-incomplete");
	Scan(checks, "missing position declaration", "vs_5_0\ndcl_constantbuffer CB12[12], immediateIndexed\nret\n", "vs-incomplete");
	Scan(checks, "short projection declaration but no rejected line", "vs_5_0\ndcl_constantbuffer CB12[11], immediateIndexed\n"
		"dcl_output_siv o0.xyzw, position\nret\n", "vs-incomplete");
	Scan(checks, "wrong profile", "// header\nvs_4_0\nret\n", "vs-profile");
	Scan(checks, "first bad declaration", declarations + " \t// skip\r\n\n\tdcl_constantbuffer\tCB10[240], dynamicIndexed\r\nif_nz r0.x\n",
		"vs-declaration", 5, "dcl_constantbuffer CB10[240], dynamicIndexed");
	Scan(checks, "first bad op with suffix", declarations + "dcl_temps 1\n // skip\nmovc_sat r0.x, v0.x, v0.y, v0.z\nelse\n",
		"vs-unsupported-op", 6, "movc_sat r0.x, v0.x, v0.y, v0.z");
	Scan(checks, "late declaration is still an unsupported op", declarations + projection + "dcl_temps 1\n",
		"vs-unsupported-op", 9, "dcl_temps 1");
	Scan(checks, "unsupported modifier", declarations + "mov [unsupported] o0.x, v0.x\n",
		"vs-unsupported-modifier", 5, "mov [unsupported] o0.x, v0.x");
	Scan(checks, "operand count", declarations + "dp4 o0.x, cb12[8].xyzw\n", "vs-operands", 5, "dp4 o0.x, cb12[8].xyzw");
	Scan(checks, "undeclared destination", declarations + "dp4 o1.x, cb12[8].xyzw, v0.xyzw\n",
		"vs-destination", 5, "dp4 o1.x, cb12[8].xyzw, v0.xyzw");
	Scan(checks, "undeclared source", declarations + "dp4 o0.x, cb3[8].xyzw, v0.xyzw\n",
		"vs-source", 5, "dp4 o0.x, cb3[8].xyzw, v0.xyzw");
	Scan(checks, "after ret", complete + "\nmov o0.x, v0.x\n", "vs-after-ret", 10, "mov o0.x, v0.x");

	auto atLimit = declarations;
	for (UINT i = 0; i < 4091; ++i) atLimit += "mov o0.x, v0.x\n";
	Scan(checks, "limit reached with ret at 4096", atLimit + "ret\n", "vs-position-provenance");
	Scan(checks, "first over limit", atLimit + "mov o0.x, v0.x\n // skip\nadd o0.x, v0.x, v0.y\nret\n",
		"vs-instruction-limit", 4097, "add o0.x, v0.x, v0.y");
	Scan(checks, "after ret wins over limit", atLimit + "ret\nmov o0.x, v0.x\n", "vs-after-ret", 4097, "mov o0.x, v0.x");

	constexpr char dirty[] = "\tdummy\tr7.x, A\x1b\0\x7f\x80'\"\\x\rZ  \r\nret\n";
	auto transient = declarations + std::string(dirty, sizeof(dirty) - 1);
	const auto snapshot = Scan(checks, "printable normalization", transient, "vs-unsupported-op", 5, "dummy r7.x, A???????x Z");
	transient.assign(transient.size(), '_');
	checks.Expect("source overwritten", "site remains independent of disassembly storage",
		ExactSite(snapshot, 5, "dummy r7.x, A???????x Z"));
	const std::string longRow = "long_op r0.x, " + std::string(150, 'a');
	Scan(checks, "long row bounded at 127 ASCII bytes", declarations + longRow + "\nret\n",
		"vs-unsupported-op", 5, Text{ longRow }.substr(0, 127));
}

struct VertexFixture
{
	const char* name;
	Text normalReason{}, terrainReason{};
	UINT ordinal = 0;
	Text row{};
};

static bool SameVertex(const Proof::VertexResult& result, const Baseline::VertexResult& baseline)
{
	return result.projectsWithB12 == baseline.projectsWithB12 && result.fingerprint == baseline.fingerprint && SameReason(result.reason, baseline.reason);
}

static void TestVertex(Checks& checks, ID3D11Device& device, const VertexFixture& test, Text bytes)
{
	ComPtr<ID3D11VertexShader> shader;
	const HRESULT created = bytes.empty() ? E_INVALIDARG : device.CreateVertexShader(bytes.data(), bytes.size(), nullptr, &shader);
	if (!checks.Expect(test.name, "WARP CreateVertexShader", SUCCEEDED(created))) return;
	if (Text{ test.name } == "Direct.cso") {
		const auto unregistered = Proof::Vertex(shader.Get());
		checks.Expect(test.name, "unregistered rejects without evidence", SameVertex(unregistered, Baseline::Vertex(shader.Get())) &&
			SameReason(unregistered.reason, "vs-metadata") && ExactSite(unregistered.site, 0, {}));
	}
	if (!checks.Expect(test.name, "metadata register/reflect", Metadata::Register(shader.Get(), bytes.data(), bytes.size(), Metadata::Stage::Vertex))) return;
	for (const bool terrain : { false, true }) {
		const auto result = Proof::Vertex(shader.Get(), terrain);  // Disassembly is already released when examining the site.
		const auto baseline = Baseline::Vertex(shader.Get(), terrain);
		checks.Expect(test.name, "same accept/reject, reason and fingerprint", SameVertex(result, baseline) && result.fingerprint != 0);
		const auto expectedReason = terrain ? test.terrainReason : test.normalReason;
		if (!expectedReason.empty()) checks.Expect(test.name, "pinned reason", Text{ result.reason } == expectedReason);
		const Text reason = result.reason;
		const bool lineFailure = reason == "vs-declaration" || reason == "vs-unsupported-op" || reason == "vs-unsupported-modifier" ||
			reason == "vs-source" || reason == "vs-destination" || reason == "vs-operands" || reason == "vs-after-ret" || reason == "vs-instruction-limit";
		const bool safe = checks.Expect(test.name, "empty site unless a line was rejected", SafeSite(result.site) && (result.site.ordinal != 0) == lineFailure);
		if (test.ordinal != 0) checks.Expect(test.name, "exact DXBC rejection site", ExactSite(result.site, test.ordinal, test.row));
		std::printf("VS %-28s terrain=%d accept=%d reason=%s fp=%016llx ordinal=%u text=\"%s\"\n", test.name, terrain,
			result.projectsWithB12, result.reason, static_cast<unsigned long long>(result.fingerprint), result.site.ordinal,
			safe ? result.site.text.data() : "<invalid>");
	}
}

static std::string ReadFixture(const std::filesystem::path& path)
{
	std::ifstream input(path, std::ios::binary);
	return { std::istreambuf_iterator<char>{ input }, std::istreambuf_iterator<char>{} };
}

static void TestWarp(Checks& checks, ID3D11Device& device, const std::filesystem::path& fixtures)
{
	const auto noShader = Proof::Vertex(nullptr);
	checks.Expect("null VS", "unchanged reason and empty evidence", SameVertex(noShader, Baseline::Vertex(nullptr)) &&
		SameReason(noShader.reason, "no-vs") && ExactSite(noShader.site, 0, {}));
	const VertexFixture vertex[] = {
		{ "Direct.cso", "b12-position-proven", "vs-terrain-offset-provenance" }, { "Homogeneous.cso" }, { "PositionLater.cso" },
		{ "utility-depth.cso" }, { "utility-base.cso" }, { "lighting-base.cso" }, { "lighting-landscape.cso" },
		{ "OnlyUV.cso" }, { "Partial.cso" }, { "SameRow.cso" }, { "MatrixMixed.cso" }, { "NoVertex.cso" },
		{ "WrongOrientation.cso" }, { "Transposed.cso" },
		{ "Branch.cso", "vs-unsupported-op", "vs-unsupported-op", 6, "lt r0.x, v0.w, l(0x00000000)" },
		{ "Select.cso" }, { "Cancel.cso" }, { "ZeroProduct.cso" }, { "Reorder.cso" }, { "NearOne.cso" },
		{ "wrong-column.cso", "b12-layout", "b12-layout" }, { "wrong-slot.cso", "b12-binding", "b12-binding" }, { "wrong-name.cso" },
		{ "utility-shadowmask.cso" },
		{ "utility-skinned.cso", "vs-declaration", "vs-declaration", 3, "dcl_constantbuffer CB10[240], dynamicIndexed" },
		{ "lighting-skinned.cso" }, { "utility-landlod.cso" }, { "lighting-lod.cso" },
		{ "utility-offset-depth.cso", "vs-position-provenance", "b12-position-proven-offset-z10" },
		{ "utility-offset-base.cso" }, { "utility-offset-alpha.cso" }, { "utility-offset-landlod.cso" }, { "utility-offset-clamped.cso" },
		{ "OffsetWrongLiteral.cso" }, { "OffsetWrongRow.cso" }, { "OffsetXY.cso" }, { "OffsetMismatch.cso" }
	};
	for (const auto& test : vertex) TestVertex(checks, device, test, ReadFixture(fixtures / test.name));

	// Reflect a shader whose projection layout is good but whose input has no POSITION semantic.
	constexpr Text source = "cbuffer Frame : register(b12) { row_major float4x4 ViewProj : packoffset(c8); };"
		"float4 main(float4 p : TEXCOORD) : SV_Position { return mul(ViewProj, p); }";
	for (const auto& test : { VertexFixture{ "vs_5_0", "vs-signature", "vs-signature" }, VertexFixture{ "vs_4_0", "vs-profile", "vs-profile" } }) {
		ComPtr<ID3DBlob> dxbc, messages;
		const auto status = D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", test.name,
			D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &dxbc, &messages);
		if (checks.Expect(test.name, "D3DCompile", SUCCEEDED(status) && dxbc))
			TestVertex(checks, device, test, { static_cast<const char*>(dxbc->GetBufferPointer()), dxbc->GetBufferSize() });
		else if (messages) std::printf("D3DCompile: %s\n", static_cast<const char*>(messages->GetBufferPointer()));
	}

	checks.Expect("null PS", "both proofs permit null PS", Proof::RasterDepth(nullptr) && Baseline::RasterDepth(nullptr));
	for (const auto* name : { "Colour.cso", "Depth.cso", "DepthGreater.cso", "DepthLess.cso" }) {
		const auto bytes = ReadFixture(fixtures / name);
		ComPtr<ID3D11PixelShader> shader;
		const auto created = bytes.empty() ? E_INVALIDARG : device.CreatePixelShader(bytes.data(), bytes.size(), nullptr, &shader);
		if (!checks.Expect(name, "WARP CreatePixelShader", SUCCEEDED(created))) continue;
		checks.Expect(name, "both proofs reject unregistered PS", !Proof::RasterDepth(shader.Get()) && !Baseline::RasterDepth(shader.Get()));
		if (!checks.Expect(name, "metadata register/reflect", Metadata::Register(shader.Get(), bytes.data(), bytes.size(), Metadata::Stage::Pixel))) continue;
		const auto allow = Proof::RasterDepth(shader.Get());
		checks.Expect(name, "same RasterDepth verdict", allow == Baseline::RasterDepth(shader.Get()) && allow == (Text{ name } == "Colour.cso"));
		std::printf("PS %-28s allow=%d\n", name, allow);
	}
	std::printf("WARP: %zu existing VS fixtures x 2 roles, 2 newly compiled VS x 2 roles, 4 existing PS\n", std::size(vertex));
}

int main(int argc, char** argv)
{
	if (argc != 2) {
		std::puts("Usage: ShaderProofTests.exe <existing shader-proof-test directory>");
		return 2;
	}
	Checks checks;
	TestScan(checks);
	std::printf("Parser: %u checks, %u failures before WARP\n", checks.total, checks.failed);
	ComPtr<ID3D11Device> device;
	const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
	const auto status = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &device, nullptr, nullptr);
	if (!checks.Expect("D3D11", "WARP device creation", SUCCEEDED(status))) {
		std::printf("D3D11CreateDevice: 0x%08lx\n", static_cast<unsigned long>(status));
		return 2;
	}
	TestWarp(checks, *device.Get(), argv[1]);
	std::printf("%u checks, %u failures\n", checks.total, checks.failed);
	return checks.failed ? 1 : 0;
}
