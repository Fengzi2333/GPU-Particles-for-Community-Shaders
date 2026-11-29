#pragma once

#include "Utils/D3D11ShaderMetadata.h"

#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace ParticleCollisionDiagnostic::ShaderProof
{
	struct VertexResult
	{
		bool projectsWithB12 = false;
		uint64_t fingerprint = 0;
		const char* reason = "unknown";
	};

	namespace detail
	{
		using Text = std::string_view;
		inline constexpr UINT ProjectionSlot = 12, FirstRow = 8, PositionMask = 0xf;
		inline constexpr UINT MaxRegisters = 32, MaxTemps = 64;
		inline constexpr size_t MaxBytecode = 256 * 1024, MaxDisassembly = 512 * 1024;

		inline const char* ProjectionLayout(ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& shader) noexcept
		{
			bool found = false;
			for (UINT i = 0; i < shader.BoundResources; ++i) {
				D3D11_SHADER_INPUT_BIND_DESC binding{};
				if (FAILED(reflection.GetResourceBindingDesc(i, &binding))) return "vs-reflection";
				if (binding.Type != D3D_SIT_CBUFFER || binding.BindPoint != ProjectionSlot) continue;
				if (found || binding.BindCount != 1 || !binding.Name) return "b12-binding";
				auto* buffer = reflection.GetConstantBufferByName(binding.Name);
				D3D11_SHADER_BUFFER_DESC desc{};
				constexpr UINT start = FirstRow * 16, size = 4 * 16;
				if (!buffer || FAILED(buffer->GetDesc(&desc)) || desc.Type != D3D_CT_CBUFFER || desc.Size < start + size) return "b12-layout";
				for (UINT j = 0; j < desc.Variables; ++j) {
					auto* variable = buffer->GetVariableByIndex(j);
					D3D11_SHADER_VARIABLE_DESC field{};
					if (!variable || FAILED(variable->GetDesc(&field))) return "b12-layout";
					if (field.StartOffset >= start + size || uint64_t(field.StartOffset) + field.Size <= start) continue;
					// Reject any overlapping alias, even if the named field was also found.
					const Text name = field.Name ? field.Name : "";
					if (found || (name != "FrameBuffer::CameraViewProj" && name != "CameraViewProj" && name != "ViewProj") ||
						field.StartOffset != start || field.Size != size || !(field.uFlags & D3D_SVF_USED)) return "b12-layout";
					auto* type = variable->GetType();
					D3D11_SHADER_TYPE_DESC matrix{};
					if (!type || FAILED(type->GetDesc(&matrix)) || matrix.Class != D3D_SVC_MATRIX_ROWS || matrix.Type != D3D_SVT_FLOAT ||
						matrix.Rows != 4 || matrix.Columns != 4 || matrix.Elements || matrix.Members) return "b12-layout";
					found = true;
				}
				if (!found) return "b12-layout";
			}
			return found ? nullptr : "b12-binding";
		}

		struct PositionRegisters { UINT input = MaxRegisters, output = MaxRegisters, inputMask = 0; };

		inline bool GetPositionRegisters(ID3D11ShaderReflection& reflection, const D3D11_SHADER_DESC& shader, PositionRegisters& registers) noexcept
		{
			for (UINT i = 0; i < shader.InputParameters; ++i) {
				D3D11_SIGNATURE_PARAMETER_DESC param{};
				if (FAILED(reflection.GetInputParameterDesc(i, &param)) || !param.SemanticName) return false;
				if (param.SemanticIndex || _stricmp(param.SemanticName, "POSITION") != 0) continue;
				if (registers.input != MaxRegisters || param.Register >= MaxRegisters || param.SystemValueType != D3D_NAME_UNDEFINED ||
					param.ComponentType != D3D_REGISTER_COMPONENT_FLOAT32 || param.MinPrecision != D3D_MIN_PRECISION_DEFAULT || (param.Mask & 7) != 7) return false;
				registers.input = param.Register;
				registers.inputMask = param.Mask;
			}
			for (UINT i = 0; i < shader.OutputParameters; ++i) {
				D3D11_SIGNATURE_PARAMETER_DESC param{};
				if (FAILED(reflection.GetOutputParameterDesc(i, &param))) return false;
				if (param.SystemValueType != D3D_NAME_POSITION) continue;
				if (registers.output != MaxRegisters || param.Register >= MaxRegisters || param.SemanticIndex || param.Stream ||
					param.ComponentType != D3D_REGISTER_COMPONENT_FLOAT32 || param.MinPrecision != D3D_MIN_PRECISION_DEFAULT || param.Mask != PositionMask) return false;
				registers.output = param.Register;
			}
			return registers.input < MaxRegisters && registers.output < MaxRegisters;
		}

		inline Text Trim(Text text) noexcept
		{
			constexpr Text whitespace = " \t\r";
			const auto start = text.find_first_not_of(whitespace);
			return start == Text::npos ? Text{} : text.substr(start, text.find_last_not_of(whitespace) - start + 1);
		}

		inline Text Cut(Text& text, size_t at) noexcept
		{
			const auto prefix = text.substr(0, at);
			text.remove_prefix(prefix.size() + (prefix.size() < text.size()));
			return prefix;
		}

		inline bool Take(Text& text, Text prefix) noexcept
		{
			if (!text.starts_with(prefix)) return false;
			text.remove_prefix(prefix.size());
			return true;
		}

		inline bool Number(Text& text, UINT& value) noexcept
		{
			if (text.empty()) return false;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
			if (result.ec != std::errc{}) return false;
			text.remove_prefix(static_cast<size_t>(result.ptr - text.data()));
			return true;
		}

		inline UINT Lane(char component) noexcept
		{
			constexpr Text lanes = "xyzw";
			const auto index = lanes.find(component);
			return index == Text::npos ? 4 : static_cast<UINT>(index);
		}

		inline UINT Mask(Text text) noexcept
		{
			UINT mask = 0;
			for (const auto component : text) {
				const UINT lane = Lane(component);
				if (lane >= 4 || mask >= (1u << lane)) return 0;
				mask |= 1u << lane;
			}
			return mask;
		}

		inline bool CBuffer(Text& text, Text prefix, UINT& slot, UINT& row) noexcept
		{
			return Take(text, prefix) && Number(text, slot) && slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT &&
				Take(text, "[") && Number(text, row) && Take(text, "]");
		}

		inline bool MaskedRegister(Text text, Text prefix, UINT& index, UINT& mask) noexcept
		{
			return Take(text, prefix) && Number(text, index) && Take(text, ".") && (mask = Mask(text)) != 0;
		}

		// Find a *top-level* operand separator, not the commas inside an immediate vector.
		inline bool Arguments(Text text, std::array<Text, 4>& args, UINT count) noexcept
		{
			bool inLiteral = false;
			UINT index = 0;
			size_t start = 0;
			for (size_t i = 0; i < text.size(); ++i) {
				if (text[i] == '(') {
					if (inLiteral) return false;
					inLiteral = true;
				} else if (text[i] == ')') {
					if (!inLiteral) return false;
					inLiteral = false;
				} else if (text[i] == ',' && !inLiteral) {
					if (index + 1 >= count || (args[index++] = Trim(text.substr(start, i - start))).empty()) return false;
					start = i + 1;
				}
			}
			return !inLiteral && index + 1 == count && !(args[index] = Trim(text.substr(start))).empty();
		}

		enum class Kind : uint8_t { Other, Input, Zero, One, Projection, B2, Compose4, Compose3, ClipDirect, Clip4, Clip3, Clip4OffsetZ };
		struct Value
		{
			Kind kind = Kind::Other;
			uint8_t row = 0, lane = 0, terms = 0;
			bool inputW = false;
		};
		using Quad = std::array<Value, 4>;

		// The only recognized composition is P * cb2[c1..c4], or P * (cb2[c0..c2], [0 0 0 1]).
		// Each composed scalar tracks which DISTINCT columns of one row of P are present, with
		// the exact cb2 element (or affine literal) as its coefficient. This is not additive taint.
		inline Value Multiply(Value a, Value b, uint8_t destination) noexcept
		{
			if (b.kind == Kind::Projection) { const auto swap = a; a = b; b = swap; }
			if (a.kind != Kind::Projection) return {};
			const auto term = static_cast<uint8_t>(1u << a.lane);
			if (b.kind == Kind::B2 && b.row == a.lane + 1) return { Kind::Compose4, a.row, b.lane, term };
			if (a.lane < 3 && b.kind == Kind::B2 && b.row == a.lane) return { Kind::Compose3, a.row, b.lane, term };
			if (a.lane == 3 && b.kind == (destination == 3 ? Kind::One : Kind::Zero)) return { Kind::Compose3, a.row, destination, term };
			return {};
		}

		inline Value Add(Value a, Value b) noexcept
		{
			if ((a.kind != Kind::Compose4 && a.kind != Kind::Compose3) || a.kind != b.kind ||
				a.row != b.row || a.lane != b.lane || (a.terms & b.terms)) return {};
			a.terms |= b.terms;
			return a;
		}

		inline Value Dot4(const Quad& matrix, const Quad& position) noexcept
		{
			const auto kind = matrix[0].kind;
			if (kind != Kind::Projection && kind != Kind::Compose4 && kind != Kind::Compose3) return {};
			for (UINT i = 0; i < 4; ++i) {
				const auto m = matrix[i];
				if (m.kind != kind || m.row != matrix[0].row || m.lane != i || (kind != Kind::Projection && m.terms != 0xf)) return {};
				const auto p = position[i];
				if (i == 3 && p.kind == Kind::One) continue;
				if (p.kind != Kind::Input || p.lane != i) return {};
			}
			const auto clip = kind == Kind::Projection ? Kind::ClipDirect : (kind == Kind::Compose4 ? Kind::Clip4 : Kind::Clip3);
			return { clip, matrix[0].row, 0, 0, position[3].kind == Kind::Input };
		}

		struct Dataflow
		{
			PositionRegisters position;
			std::array<Quad, MaxTemps> temps{};
			Quad output{};
			std::array<UINT, MaxRegisters> inputMasks{}, outputMasks{};
			std::array<UINT, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> bufferSizes{};
			UINT tempCount = 0;
			bool sawPosition = false, sawTemps = false;

			bool Declare(Text op, Text args) noexcept
			{
				UINT index = 0, mask = 0;
				if (op == "dcl_globalFlags") return args == "refactoringAllowed";
				if (op == "dcl_temps") {
					if (sawTemps || !Number(args, tempCount) || !args.empty() || tempCount > MaxTemps) return false;
					sawTemps = true;
					return true;
				}
				if (op == "dcl_constantbuffer") {
					if (!CBuffer(args, "CB", index, mask) || !mask || mask > D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT || bufferSizes[index] ||
						!Take(args, ",") || Trim(args) != "immediateIndexed") return false;
					bufferSizes[index] = mask;
					return true;
				}
				if (op == "dcl_input") {
					if (!MaskedRegister(args, "v", index, mask) || index >= MaxRegisters || (inputMasks[index] & mask)) return false;
					inputMasks[index] |= mask;
					return true;
				}
				if (op != "dcl_output" && op != "dcl_output_siv") return false;
				const auto reg = Trim(Cut(args, args.find(',')));
				if (!MaskedRegister(reg, "o", index, mask) || index >= MaxRegisters || (outputMasks[index] & mask)) return false;
				if (op == "dcl_output_siv") {
					if (sawPosition || index != position.output || mask != PositionMask || Trim(args) != "position") return false;
					sawPosition = true;
				} else if (index == position.output || !args.empty()) return false;
				outputMasks[index] |= mask;
				return true;
			}

			bool Source(Text text, Quad& result) const noexcept
			{
				// Modifiers are permitted for unrelated arithmetic, but never preserve proof tags.
				bool modified = Take(text, "-");
				if (Take(text, "|")) {
					if (!text.ends_with('|')) return false;
					text.remove_suffix(1);
					modified = true;
				}
				if (Take(text, "l(")) {
					if (!text.ends_with(')')) return false;
					text.remove_suffix(1);
					const UINT count = text.find(',') == Text::npos ? 1 : 4;
					for (UINT i = 0; i < count; ++i) {
						const auto separator = text.find(',');
						if ((i + 1 == count) != (separator == Text::npos)) return false;
						const auto literal = Trim(Cut(text, separator));
						if (literal.size() != 10 || !literal.starts_with("0x") || literal.find_first_not_of("0123456789abcdefABCDEF", 2) != Text::npos) return false;
						if (!modified && literal == "0x00000000") result[i].kind = Kind::Zero;
						if (!modified && (literal == "0x3f800000" || literal == "0x3F800000")) result[i].kind = Kind::One;
					}
					if (count == 1) result.fill(result[0]);
					return true;
				}
				UINT index = 0, row = 0;
				Kind kind = Kind::Other;
				UINT validMask = PositionMask;
				const Quad* temp = nullptr;
				if (Take(text, "v")) {
					if (!Number(text, index) || index >= MaxRegisters || !inputMasks[index]) return false;
					if (index == position.input) {
						validMask = inputMasks[index] & position.inputMask;
						kind = Kind::Input;
					}
				} else if (Take(text, "r")) {
					if (!Number(text, index) || index >= tempCount) return false;
					temp = &temps[index];
				} else {
					if (!CBuffer(text, "cb", index, row) || row >= bufferSizes[index]) return false;
					if (index == ProjectionSlot && row >= FirstRow && row < FirstRow + 4) { kind = Kind::Projection; row -= FirstRow; }
					else if (index == 2 && row <= 4) kind = Kind::B2;
				}
				if (!Take(text, ".") || (text.size() != 1 && text.size() != 4)) return false;
				for (UINT i = 0; i < 4; ++i) {
					const UINT lane = Lane(text[text.size() == 1 ? 0 : i]);
					if (lane >= 4) return false;
					if (!modified && (validMask & (1u << lane)))
						result[i] = temp ? (*temp)[lane] : Value{ kind, static_cast<uint8_t>(row), static_cast<uint8_t>(lane) };
				}
				return true;
			}

			const char* Step(Text op, Text text) noexcept
			{
				const bool saturated = op.ends_with("_sat");
				if (saturated) op.remove_suffix(4);
				const UINT count = op == "mad" ? 4 :
					(op == "mul" || op == "add" || op == "dp4" || op == "dp3" || op == "dp2" || op == "min" || op == "max") ? 3 :
					(op == "mov" || op == "sqrt" || op == "rsq" || op == "log" || op == "exp") ? 2 : 0;
				if (!count) return "vs-unsupported-op";  // Includes conditional returns, branches and calls.
				if (text.starts_with('[')) {
					const auto flag = Cut(text, text.find_first_of(" \t"));
					if (flag != "[precise]" && (!flag.starts_with("[precise(") || !flag.ends_with(")]") || !Mask(flag.substr(9, flag.size() - 11))))
						return "vs-unsupported-modifier";
					text = Trim(text);
				}
				std::array<Text, 4> args{};
				if (!Arguments(text, args, count)) return "vs-operands";
				UINT index = 0, mask = 0;
				Quad* destination = nullptr;
				if (MaskedRegister(args[0], "r", index, mask) && index < tempCount) destination = &temps[index];
				else if (MaskedRegister(args[0], "o", index, mask) && index < MaxRegisters && !(mask & ~outputMasks[index])) {
					if (index == position.output) destination = &output;
				} else return "vs-destination";
				std::array<Quad, 3> source{};
				for (UINT i = 1; i < count; ++i) if (!Source(args[i], source[i - 1])) return "vs-source";
				if (!destination) return nullptr;
				// Snapshot the swizzled operands above before overwriting any lanes (including in-place DP4).
				for (uint8_t i = 0; i < 4; ++i) {
					if (!(mask & (1u << i))) continue;
					Value value{};
					if (!saturated) {
						const auto a = source[0][i], b = source[1][i];
						if (op == "mov") value = a;
						else if (op == "mul") value = Multiply(a, b, i);
						else if (op == "add") {
							value = Add(a, b);
							// Utility OFFSET_DEPTH: final scalar ADD of the c10 clip result and exact +10.0f.
							// This tag can only arise on the z output itself, never in a temporary or another lane.
							if (destination == &output && mask == 4 && a.kind == Kind::Clip4 && a.row == 2 && !a.inputW && args[2] == "l(0x41200000)") {
								value = a;
								value.kind = Kind::Clip4OffsetZ;
							}
						}
						else if (op == "mad") value = Add(Multiply(a, b, i), source[2][i]);
						else if (op == "dp4") {
							value = Dot4(source[0], source[1]);
							if (value.kind == Kind::Other) value = Dot4(source[1], source[0]);
						}
					}
					// Every other allowed instruction writes an unproven value to its exact destination lanes.
					(*destination)[i] = value;
				}
				return nullptr;
			}

			bool Projected(bool knownTerrainOffset) const noexcept
			{
				const auto form = output[0].kind;
				if (form != Kind::ClipDirect && form != Kind::Clip4 && form != Kind::Clip3) return false;
				if (knownTerrainOffset && (form != Kind::Clip4 || output[0].inputW)) return false;
				for (UINT i = 0; i < 4; ++i) {
					const auto required = (knownTerrainOffset && i == 2) ? Kind::Clip4OffsetZ : form;
					if (output[i].kind != required || output[i].row != i || output[i].inputW != output[0].inputW) return false;
				}
				return true;
			}
		};

		inline const char* Prove(Text text, const PositionRegisters& position, bool knownTerrainOffset) noexcept
		{
			Dataflow data{ position };
			bool profile = false, instructions = false, returned = false;
			UINT steps = 0;
			if (text.ends_with('\0')) text.remove_suffix(1);
			while (!text.empty()) {
				auto line = Trim(Cut(text, text.find('\n')));
				if (line.empty() || line.starts_with("//")) continue;
				if (!profile) {
					if (line != "vs_5_0") return "vs-profile";
					profile = true;
					continue;
				}
				if (returned) return "vs-after-ret";
				if (++steps > 4096) return "vs-instruction-limit";
				const auto op = Cut(line, line.find_first_of(" \t"));
				line = Trim(line);
				if (!instructions && op.starts_with("dcl_")) {
					if (!data.Declare(op, line)) return "vs-declaration";
					continue;
				}
				instructions = true;
				if (op == "ret" && line.empty()) returned = true;
				else if (const auto* why = data.Step(op, line)) return why;
			}
			if (!profile || !returned || !data.sawPosition || data.bufferSizes[ProjectionSlot] < FirstRow + 4) return "vs-incomplete";
			if (data.Projected(knownTerrainOffset)) return nullptr;
			return knownTerrainOffset ? "vs-terrain-offset-provenance" : "vs-position-provenance";
		}
	}

	/** @brief Witness only the four final position lanes' dependence on the named b12 matrix.
	 *  Exact DXBC from this shader instance; no device/context calls or cache ownership here.
	 *  knownTerrainOffset must come from the caller's exact COM role; it requires Utility's +10 z form, never the plain form.
	 *  Does not attest stage pairing, bound constant values, coordinate space, or terrain identity.
	 */
	inline VertexResult Vertex(ID3D11VertexShader* shader, bool knownTerrainOffset = false) noexcept
	{
		namespace Metadata = Util::D3D11ShaderMetadata;
		Metadata::Record record;
		if (!shader) return { false, 0, "no-vs" };
		if (!Metadata::Query(shader, record) || record.stage != Metadata::Stage::Vertex) return { false, 0, "vs-metadata" };
		const auto size = record.bytecode->GetBufferSize();
		const auto* bytes = static_cast<const uint8_t*>(record.bytecode->GetBufferPointer());
		if (!bytes || size < 4 || std::memcmp(bytes, "DXBC", 4) != 0) return { false, 0, "vs-format" };
		if (size > detail::MaxBytecode) return { false, 0, "vs-bytecode-limit" };
		uint64_t fingerprint = 14695981039346656037ull;  // Logging only; never use this as shader identity.
		for (size_t i = 0; i < size; ++i) { fingerprint ^= bytes[i]; fingerprint *= 1099511628211ull; }
		D3D11_SHADER_DESC desc{};
		if (FAILED(record.reflection->GetDesc(&desc))) return { false, fingerprint, "vs-reflection" };
		if (D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_VERTEX_SHADER || D3D11_SHVER_GET_MAJOR(desc.Version) != 5 ||
			D3D11_SHVER_GET_MINOR(desc.Version) != 0) return { false, fingerprint, "vs-profile" };
		if (const auto* why = detail::ProjectionLayout(*record.reflection.Get(), desc)) return { false, fingerprint, why };
		detail::PositionRegisters position;
		if (!detail::GetPositionRegisters(*record.reflection.Get(), desc, position)) return { false, fingerprint, "vs-signature" };
		Microsoft::WRL::ComPtr<ID3DBlob> disassembly;
		// Hex is essential: decimal disassembly may round a nonzero literal to zero (or nearly-one to one).
		const UINT flags = D3D_DISASM_DISABLE_DEBUG_INFO | D3D_DISASM_PRINT_HEX_LITERALS;
		if (FAILED(D3DDisassemble(bytes, size, flags, nullptr, &disassembly)) || !disassembly || !disassembly->GetBufferPointer())
			return { false, fingerprint, "vs-disassemble" };
		if (disassembly->GetBufferSize() > detail::MaxDisassembly) return { false, fingerprint, "vs-disassembly-limit" };
		const detail::Text text{ static_cast<const char*>(disassembly->GetBufferPointer()), disassembly->GetBufferSize() };
		if (const auto* why = detail::Prove(text, position, knownTerrainOffset)) return { false, fingerprint, why };
		return { true, fingerprint, knownTerrainOffset ? "b12-position-proven-offset-z10" : "b12-position-proven" };
	}

	/** @brief Null PS or known PS with no depth export; not a claim about coverage or writes. */
	inline bool RasterDepth(ID3D11PixelShader* shader) noexcept
	{
		if (!shader) return true;
		namespace Metadata = Util::D3D11ShaderMetadata;
		Metadata::Record record;
		if (!Metadata::Query(shader, record) || record.stage != Metadata::Stage::Pixel) return false;
		D3D11_SHADER_DESC desc{};
		if (FAILED(record.reflection->GetDesc(&desc)) || D3D11_SHVER_GET_TYPE(desc.Version) != D3D11_SHVER_PIXEL_SHADER) return false;
		for (UINT i = 0; i < desc.OutputParameters; ++i) {
			D3D11_SIGNATURE_PARAMETER_DESC param{};
			if (FAILED(record.reflection->GetOutputParameterDesc(i, &param))) return false;
			switch (param.SystemValueType) {
			case D3D_NAME_DEPTH:
			case D3D_NAME_DEPTH_GREATER_EQUAL:
			case D3D_NAME_DEPTH_LESS_EQUAL:
				return false;
			default: break;
			}
		}
		return true;
	}
}
