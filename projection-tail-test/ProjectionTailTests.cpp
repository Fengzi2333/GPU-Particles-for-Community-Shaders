#include "../CommunityShaders/build/ALL/particle-collision-g0/diagnostic01/CollisionProjectionTail.h"

#include <d3d11sdklayers.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace Tail = ParticleCollisionDiagnostic::ProjectionTail;
namespace Metadata = Util::D3D11ShaderMetadata;
using Microsoft::WRL::ComPtr;
using Text = std::string_view;
using Path = std::filesystem::path;

static_assert(noexcept(Tail::Examine(nullptr)));

namespace
{
	constexpr Text Proved = "direct-projection-tail";
	constexpr UINT DisasmFlags = D3D_DISASM_DISABLE_DEBUG_INFO | D3D_DISASM_PRINT_HEX_LITERALS;
	UINT made = 0, textCases = 0;

	void Check(bool pass, const char* name, const char* requirement)
	{
		if (pass) return;
		std::fprintf(stderr, "FAIL %s: %s\n", name, requirement);
		std::exit(1);
	}

	struct Case
	{
		const char* name;
		Text reason = Proved;
		bool b10 = false, origin = false, reflected = true;
		Text site{};
	};

	void Expect(const char* scope, const Case& test, const Tail::Result& r)
	{
		std::printf("%s %-22s proved=%d reflectedB12=%d dynamicB10=%d origin=%d reason=%s fnv1a=%016llx ordinal=%u %s\n", scope, test.name,
			r.proved, r.reflectedB12, r.usesDynamicB10, r.usesOrigin, r.reason, static_cast<unsigned long long>(r.fingerprint), r.site.ordinal, r.site.text.data());
		Check(r.proved == (test.reason == Proved) && r.reason == test.reason, test.name, "exact verdict and reason");
		Check(r.usesDynamicB10 == test.b10 && r.usesOrigin == test.origin && r.reflectedB12 == test.reflected, test.name, "independent reflection and live-Q markers");
		Check(!r.proved || (!r.site.ordinal && !r.site.text[0]), test.name, "no failure site on success");
		if (!test.site.empty()) Check(r.site.ordinal && Text(r.site.text.data()).find(test.site) != Text::npos, test.name, "expected DXBC failure line");
	}

	std::string Read(const Path& path)
	{
		std::ifstream input(path, std::ios::binary);
		Check(input.is_open(), "fixture", path.string().c_str());
		return { std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
	}

	ComPtr<ID3DBlob> Disassemble(Text bytes, const char* name)
	{
		ComPtr<ID3DBlob> asmBlob;
		Check(SUCCEEDED(D3DDisassemble(bytes.data(), bytes.size(), DisasmFlags, nullptr, &asmBlob)) && asmBlob, name, "SDK disassembly");
		return asmBlob;
	}

	Text Blob(ID3DBlob& blob) { return { static_cast<const char*>(blob.GetBufferPointer()), blob.GetBufferSize() }; }

	void IR(Text assembly, const char* name, Text fragment)
	{
		while (!assembly.empty()) {
			const Text line = Tail::detail::Trace::Line(assembly);
			if (!line.empty() && line.find(fragment) != Text::npos) {
				std::printf("  IR %.*s\n", static_cast<int>(line.size()), line.data());
				return;
			}
		}
		Check(false, name, std::string(fragment).c_str());
	}

	void Real(ID3D11Device& device, const Case& test, Text bytes, const char* scope = "WARP_FXC")
	{
		ComPtr<ID3D11VertexShader> shader;
		const auto hr = device.CreateVertexShader(bytes.data(), bytes.size(), nullptr, &shader);
		if (FAILED(hr)) std::printf("CreateVertexShader(%s)=0x%08lx\n", test.name, static_cast<unsigned long>(hr));
		Check(SUCCEEDED(hr) && shader, test.name, "real WARP Debug CreateVertexShader");
		if (Text(test.name) == "Direct") {
			const auto missing = Tail::Examine(shader.Get());
			Expect("WARP", { "NoMetadata", "vs-metadata", false, false, false }, missing);
			Check(!missing.fingerprint, "NoMetadata", "no guessed bytes");
		}
		Check(Metadata::Register(shader.Get(), bytes.data(), bytes.size(), Metadata::Stage::Vertex), test.name, "register exact DXBC with its reflection");
		const auto r = Tail::Examine(shader.Get());
		Expect(scope, test, r);
		Check(r.fingerprint && r.fingerprint == ParticleCollisionDiagnostic::ShaderProof::Vertex(shader.Get()).fingerprint, test.name, "same logging fingerprint of the exact object");
		++made;
		const Text name = test.name;
		if (name == "Live" || name == "DeadToPosition" || name.ends_with("-skinned.cso")) {
			const auto instructions = Disassemble(bytes, test.name);
			const auto assembly = Blob(*instructions.Get());
			for (const auto fragment : { "CB10[", "cb10[r", "cb12[40]", "ftoi ", "iadd ", "cb12[8].xyzw", "cb12[11].xyzw" }) IR(assembly, test.name, fragment);
			if (name == "Live" || name == "DeadToPosition") for (const auto fragment : { "frc ", "movc ", "dp2 ", "dp3 " }) IR(assembly, test.name, fragment);
			if (name == "DeadToPosition" || name == "lighting-skinned.cso") IR(assembly, test.name, "cb9[r");
		} else if (name == "WrongW") {
			const auto instructions = Disassemble(bytes, test.name);
			IR(Blob(*instructions.Get()), test.name, "0x3f800001");
		}
	}

	UINT GetWord(Text bytes, size_t offset)
	{
		Check(offset <= bytes.size() && bytes.size() - offset >= 4, "UndefinedLane", "test DXBC container bounds");
		UINT word = 0;
		std::memcpy(&word, bytes.data() + offset, 4);
		return word;
	}

	ComPtr<ID3DBlob> UndefinedLane(std::string bytes)
	{
		// FXC rejects the undefined HLSL fixture. In the compiled Direct fixture remove the one z write
		// from mov r0.xyz, v0.xyzx, leaving the four DP4 reads intact. No production bytecode is edited.
		constexpr auto name = "UndefinedLane";
		Check(bytes.starts_with("DXBC") && GetWord(bytes, 24) == bytes.size(), name, "FXC container");
		UINT patched = 0;
		for (UINT i = 0; i < GetWord(bytes, 28); ++i) {
			const size_t chunk = GetWord(bytes, 32 + size_t(i) * 4);
			if (Text(bytes).substr(chunk, 4) != "SHEX" && Text(bytes).substr(chunk, 4) != "SHDR") continue;
			const size_t start = chunk + 8, end = start + GetWord(bytes, chunk + 4);
			Check(end <= bytes.size() && end - start == 4ull * GetWord(bytes, start + 4), name, "shader token boundaries");
			for (size_t offset = start + 8; offset < end;) {
				const UINT opcode = GetWord(bytes, offset);
				const size_t width = 4ull * ((opcode >> 24) & 127);
				Check(width && width <= end - offset, name, "instruction length");
				// SM5 MOV opcode 54; its first operand here is direct temporary r0 with the xyz write mask.
				if ((opcode & 2047) == 54 && width >= 12 && GetWord(bytes, offset + 4) == 0x00100072 && GetWord(bytes, offset + 8) == 0) {
					constexpr UINT xy = 0x00100032;
					std::memcpy(bytes.data() + offset + 4, &xy, 4);
					++patched;
				}
				offset += width;
			}
		}
		Check(patched == 1, name, "exactly one Q.z definition removed");
		ComPtr<ID3DBlob> out;
		Check(SUCCEEDED(D3DStripShader(bytes.data(), bytes.size(), D3DCOMPILER_STRIP_DEBUG_INFO | D3DCOMPILER_STRIP_TEST_BLOBS, &out)) && out,
			name, "SDK reserialize modified test container, keeping reflection");
		const auto instructions = Disassemble(Blob(*out.Get()), name);
		IR(Blob(*instructions.Get()), name, "mov r0.xy, v0.");
		IR(Blob(*instructions.Get()), name, "dp4 o0.x, cb12[8].xyzw, r0.xyzw");
		return out;
	}

	void TextCase(const Case& test, const std::string& code, const Tail::detail::Layout& layout, UINT step = 0)
	{
		Tail::Result r;
		r.reason = Tail::detail::Analyze(r, code, layout);
		Expect("TEXT_ONLY", test, r);
		if (step) Check(r.site.ordinal == step, test.name, "original assembly ordinal after profile");
		++textCases;
	}

	void LaneAndAliasControls()
	{
		Tail::detail::Layout layout;
		layout.position = 0;
		layout.inputs[0] = layout.outputs[0] = 15;
		layout.bufferRows[10] = 16;
		layout.bufferRows[12] = 41;
		layout.boneArray = layout.originVector = true;
		const std::string declarations = "// text control, not COM metadata\r\nvs_5_0\r\n"
			"dcl_constantbuffer CB12[41], immediateIndexed\r\ndcl_constantbuffer CB10[16], dynamicIndexed\r\n"
			"dcl_input v0.xyzw\r\ndcl_output_siv o0.xyzw, position\r\ndcl_temps 4\r\n";
		const std::string q = declarations + "mov r0.xyz, v0.xyzx\nmov r0.w, l(0x3f800000)\n";
		const std::string x = "dp4 o0.x, cb12[8].xyzw, r0.xyzw\n";
		const std::string yzw = "dp4 o0.y, cb12[9].xyzw, r0.xyzw\ndp4 o0.z, cb12[10].xyzw, r0.xyzw\ndp4 o0.w, cb12[11].xyzw, r0.xyzw\nret\n";
		TextCase({ "CopiesOfQAndRow", Proved, false, false, false }, q + x +
			"mov r1.xyzw, r0.xyzw\nmov r0.xyz, cb12[13].xyzx\nmov r2.xyzw, cb12[9].xyzw\n"
			"dp4 o0.y, r1.xyzw, r2.xyzw\ndp4 o0.z, cb12[10].xyzw, r1.xyzw\ndp4 o0.w, cb12[11].xyzw, r1.xyzw\nret\n", layout);
		TextCase({ "KilledOriginAndOtherLane", Proved, false, false, false }, declarations +
			"mov r0.x, cb12[40].x\nmov r0.xyz, v0.xyzx\nmov r0.w, l(0x3f800000)\n"
			"mov r1.x, r0.x\nmov r1.y, r2.w\nmov r0.x, r1.x\n" + x + yzw, layout);
		TextCase({ "InPlaceSwizzle", Proved, false, false, false }, q +
			"mov r0.xy, r0.yxxx\nmov r1.xyzw, r0.yxzw\ndp4 o0.x, r1.yxzw, cb12[8].xyzw\n" + yzw, layout);
		TextCase({ "InPlaceRecompute", "mixed-q", false, false, false, "dp4 o0.y" }, q + x +
			"add r0.x, r0.x, l(0x00000000)\n" + yzw, layout, 10);
		TextCase({ "WPatch", "q-w-not-one", false, false, false, "dp4 o0.y" }, q + x + "mov r0.w, l(0x3f7fffff)\n" + yzw, layout, 10);
		TextCase({ "RelativeUndefined", "undefined-live-temp", false, false, false, "cb10[r1.x + 0]" }, q +
			"mov r1.y, v0.x\nmov r0.x, cb10[r1.x + 0].x\n" + x + yzw, layout, 9);
		TextCase({ "AliasedProjectionLane", "projection-row-lanes", false, false, false, "dp4 o0.x" }, q +
			"mov r1.xyzw, cb12[8].xyzw\nmov r1.y, cb12[9].y\ndp4 o0.x, r1.xyzw, r0.xyzw\n" + yzw, layout, 10);
		TextCase({ "SaturatedProjection", "clip-modified", false, false, false, "dp4_sat o0.x" }, q +
			"dp4_sat o0.x, cb12[8].xyzw, r0.xyzw\n" + yzw, layout, 8);
		TextCase({ "WritePositionTwice", "duplicate-position-write", false, false, false, "dp4 o0.x" }, q + x + x + yzw, layout, 9);
		TextCase({ "UnknownEvenIfDead", "unsupported-op", false, false, false, "sincos" }, q +
			"sincos r1.x, r1.y, r0.x\n" + x + yzw, layout, 8);
		TextCase({ "AfterReturn", "after-ret", false, false, false, "mov r2.x" }, q + x + yzw + "mov r2.x, v0.x\n", layout, 13);
	}
}

int main(int argc, char** argv)
{
	Check(argc == 3, "arguments", "new fixture directory, read-only stock fixture directory");
	const Path newFixtures = argv[1], stockFixtures = argv[2];
	std::puts("Scope: local shader creation/analysis, not a draw, in-game fingerprint, or collision match.");
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11InfoQueue> messages;
	constexpr D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
	D3D_FEATURE_LEVEL level{};
	const auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_DEBUG, &requested, 1, D3D11_SDK_VERSION, &device, &level, nullptr);
	std::printf("WARP_CREATE_HRESULT=0x%08lx feature=0x%x debug=required\n", static_cast<unsigned long>(hr), static_cast<UINT>(level));
	Check(SUCCEEDED(hr) && device && level == requested && SUCCEEDED(device.As(&messages)) && messages &&
		(device->GetCreationFlags() & D3D11_CREATE_DEVICE_DEBUG), "WARP Debug", "feature 11.0 and actual D3D11 Debug Layer, no fallback");
	Expect("WARP", { "NullVS", "no-vs", false, false, false }, Tail::Examine(nullptr));

	for (const auto& test : {
		Case{ "Direct" }, Case{ "Live", Proved, true, true }, Case{ "RelativeOnly", Proved, true }, Case{ "FixedB10" },
		Case{ "OriginOnly", Proved, false, true }, Case{ "OriginInAddress", Proved, true, true }, Case{ "DeadToPosition" },
		Case{ "WrongW", "q-w-not-one", false, false, true, "dp4" }, Case{ "InputW", "q-w-not-one" },
		Case{ "WrongRow", "projection-row-order" }, Case{ "WrongChannels", "projection-row-lanes" }, Case{ "WrongQChannels", "mixed-q" },
		Case{ "MixedQ", "mixed-q" }, Case{ "ClampClip", "clip-modified" }, Case{ "OffsetClip", "clip-modified" }, Case{ "ReprojectClip", "clip-modified" },
		Case{ "ProjectionInQ", "projection-in-q" }, Case{ "ProjectionInAddress", "projection-in-q" },
		Case{ "OtherB12", "other-b12-in-q" }, Case{ "OtherCameraSlot", "other-cb-in-q" }, Case{ "OriginW", "other-b12-in-q" },
		Case{ "MatrixAtOrigin", "origin-layout" }, Case{ "MatrixAtB10", "b10-layout" }, Case{ "OtherRelative", "other-cb-in-q" },
		Case{ "DynamicB12", "dynamic-b12", false, false, true, "dynamicIndexed" }, Case{ "Branch", "control-flow", false, false, true, "if_" },
		Case{ "SideOutput", "side-output" }, Case{ "WrongName", "b12-layout", false, false, false }, Case{ "WrongOrientation", "b12-layout", false, false, false },
		Case{ "WrongSlot", "b12-binding", false, false, false }, Case{ "SM4", "vs-profile", false, false, false } }) {
		Real(*device.Get(), test, Read(newFixtures / (std::string(test.name) + ".cso")));
	}
	const auto direct = Read(newFixtures / "Direct.cso");
	const auto undef = UndefinedLane(direct);
	Real(*device.Get(), { "UndefinedLane", "undefined-live-temp", false, false, true, "dp4 o0.x" }, Blob(*undef.Get()), "WARP_SYNTHETIC_DXBC");
	ComPtr<ID3DBlob> stripped;
	Check(SUCCEEDED(D3DStripShader(direct.data(), direct.size(), D3DCOMPILER_STRIP_REFLECTION_DATA, &stripped)) && stripped, "NoRDEF", "strip only reflection");
	Real(*device.Get(), { "NoRDEF", "b12-binding", false, false, false }, Blob(*stripped.Get()), "WARP_STRIPPED_DXBC");

	std::puts("Local equivalence class only, NOT field fingerprints:");
	for (const auto* stock : { "utility-skinned.cso", "lighting-skinned.cso" })
		Real(*device.Get(), { stock, Proved, true, true }, Read(stockFixtures / stock), "WARP_LOCAL_STOCK");
	LaneAndAliasControls();
	const auto count = messages->GetNumStoredMessagesAllowedByRetrievalFilter();
	std::printf("WARP_DEBUG_MESSAGES=%llu\n", static_cast<unsigned long long>(count));
	Check(count == 0, "WARP Debug", "no D3D11 debug messages");
	std::printf("PASS real_objects=%u exact_text=%u\n", made, textCases);
}
