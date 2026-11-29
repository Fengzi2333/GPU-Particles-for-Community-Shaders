// Five runtime CS stages only: production include lookup, no dispatch or game access.
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace Util
{
	// Keep the extracted production handler unchanged, including its legacy
	// delete[] void*. Suppress only that MSVC warning around the extraction.
#pragma warning(push)
#pragma warning(disable : 4150)
#include "mesh_shader_custom_include.h"
#pragma warning(pop)
}

namespace
{
	using Microsoft::WRL::ComPtr;
	constexpr UINT compileFlags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
	constexpr D3D_SHADER_MACRO macros[]{ { "COMPUTESHADER", "" }, { "WINPC", "" }, { "DX11", "" }, { nullptr, nullptr } };
	constexpr const char* stages[]{ "MeshTriangleCountCS", "MeshTriangleScanCS", "MeshTriangleAddCS", "MeshTriangleExpandCS", "MeshTriangleArgsCS" };

	void WriteFile(const std::filesystem::path& path, const void* data, std::size_t bytes)
	{
		std::ofstream file(path, std::ios::binary | std::ios::out);
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
		file.close();
	}

	std::string Hex(HRESULT result)
	{
		std::ostringstream text;
		text << "0x" << std::hex << std::uppercase << std::setfill('0') << std::setw(8) << static_cast<unsigned long>(result);
		return text.str();
	}

	void Require(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
}

int wmain(int argc, wchar_t** argv)
{
	try {
		Require(argc == 3, "Usage: mesh_shader_include_probe positive|negative|baseline ABSOLUTE_FIXTURE_ROOT");
		const std::wstring mode = argv[1];
		const bool negative = mode == L"negative";
		Require(negative || mode == L"positive" || mode == L"baseline", "Unknown fixture mode");
		const std::filesystem::path output = argv[2];
		Require(output.is_absolute() && std::filesystem::equivalent(output, std::filesystem::current_path()), "Process WorkingDirectory must be the fixture root");
		std::cout << "WORKING_DIRECTORY=" << std::filesystem::current_path().string() << '\n'
			<< "PROFILE=cs_5_0 ENTRY=main FLAGS=" << compileFlags << " FLAGS2=0\n"
			<< "MACROS=COMPUTESHADER=;WINPC=;DX11=\n"
			<< "CONFIG=nondeveloper;partial_precision=off;avoid_flow_control=off;skip_validation=off\n";

		for (const char* name : { "GPUParticles.hlsli", "MeshTriangleCommon.hlsli" }) {
			Require(std::filesystem::is_regular_file(std::filesystem::path("Data/Shaders/GPUParticles") / name), "Required include missing from GPUParticles subdirectory");
			Require(std::filesystem::exists(std::filesystem::path("Data/Shaders") / name) == (mode == L"baseline"), "Root aliases allowed only in test baseline");
		}
		Require(std::filesystem::is_regular_file("Data/Shaders/Common/Random.hlsli"), "Random include dependency missing");

		ComPtr<ID3D11Device> device;
		D3D_FEATURE_LEVEL actualLevel{};
		const D3D_FEATURE_LEVEL requested[]{ D3D_FEATURE_LEVEL_11_0 };
		if (!negative) {
			const HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, requested, 1,
				D3D11_SDK_VERSION, device.GetAddressOf(), &actualLevel, nullptr);
			std::cout << "WARP_CREATE_DEVICE=" << Hex(result) << " FEATURE_LEVEL=" << static_cast<unsigned>(actualLevel) << '\n';
			Require(SUCCEEDED(result) && device && actualLevel == D3D_FEATURE_LEVEL_11_0, "WARP feature level 11.0 unavailable");
		}

		std::ofstream results(output / "results.tsv", std::ios::binary);
		results.exceptions(std::ios::failbit | std::ios::badbit);
		results << "stage\tcompile_hresult\tbytecode_bytes\tcreate_compute_hresult\texpected_include_failure\tpass\n";
		unsigned failures = 0;
		for (const char* stage : stages) {
			const auto source = std::filesystem::path("Data/Shaders/GPUParticles") / (std::string(stage) + ".hlsl");
			ComPtr<ID3DBlob> bytecode;
			ComPtr<ID3DBlob> diagnostics;
			Util::CustomInclude include;
			const HRESULT result = D3DCompileFromFile(source.c_str(), macros, &include, "main", "cs_5_0", compileFlags, 0,
				bytecode.GetAddressOf(), diagnostics.GetAddressOf());
			const std::string messages = diagnostics ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()), diagnostics->GetBufferSize()) : std::string{};
			WriteFile(output / (std::string(stage) + ".compile.log"), messages.data(), messages.size());
			const std::size_t bytes = bytecode ? bytecode->GetBufferSize() : 0;
			const char* expectedInclude = std::string(stage) == "MeshTriangleCountCS" ? "GPUParticles.hlsli" : "MeshTriangleCommon.hlsli";
			const bool expectedFailure = FAILED(result) && !bytecode && messages.find("X1507") != std::string::npos &&
				(messages.find("failed to open") != std::string::npos || messages.find("cannot open") != std::string::npos) &&
				(messages.find(std::string("'") + expectedInclude + "'") != std::string::npos ||
					messages.find(std::string("\"") + expectedInclude + "\"") != std::string::npos);
			HRESULT createResult = E_UNEXPECTED;
			ComPtr<ID3D11ComputeShader> shader;
			if (!negative && SUCCEEDED(result) && bytes > 0) {
				WriteFile(output / (std::string(stage) + ".dxbc"), bytecode->GetBufferPointer(), bytes);
				createResult = device->CreateComputeShader(bytecode->GetBufferPointer(), bytes, nullptr, shader.GetAddressOf());
			}
			const bool pass = negative ? expectedFailure : SUCCEEDED(result) && bytes > 0 && SUCCEEDED(createResult) && shader;
			if (!pass)
				++failures;
			results << stage << '\t' << Hex(result) << '\t' << bytes << '\t' << (negative ? "not_attempted" : Hex(createResult))
				<< '\t' << expectedFailure << '\t' << pass << '\n';
			std::cout << "STAGE=" << stage << " COMPILE=" << Hex(result) << " BYTES=" << bytes
				<< " CREATE_COMPUTE=" << (negative ? "not_attempted" : Hex(createResult))
				<< " EXPECTED_INCLUDE_FAILURE=" << expectedFailure << " PASS=" << pass << '\n';
			if (!messages.empty())
				std::cout << messages << '\n';
		}
		results.close();
		std::cout << "MESH_SHADER_INCLUDE_CHECKS=5 FAILURES=" << failures << '\n';
		return failures ? 1 : 0;
	} catch (const std::exception& exception) {
		std::cerr << "MESH_SHADER_INCLUDE_ERROR=" << exception.what() << '\n';
		return 2;
	}
}
