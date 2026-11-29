// Real production EmitCS/SimulateCS on D3D11 WARP: saturation must drop new
// requests without changing live particles or leaving the free count outside [0, quota].
// The break this catches is concurrent speculative decrement/rollback at an empty
// freelist. No extracted/reimplemented allocator or game/MO2 access is involved.
#define NOMINMAX
#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

static void Require(bool condition, const char* message)
{
	if (!condition) throw std::runtime_error(message);
}

static void Check(HRESULT result)
{
	if (FAILED(result)) {
		char message[80];
		std::snprintf(message, sizeof(message), "D3D operation failed: 0x%08lX", static_cast<unsigned long>(result));
		throw std::runtime_error(message);
	}
}

struct Particle
{
	float position[3], life, velocity[3], maxLife, size, color[3];
	uint32_t emitterIndex;
	float padding[3];
};
static_assert(sizeof(Particle) == 64);

struct Structured
{
	ComPtr<ID3D11Buffer> buffer;
	ComPtr<ID3D11UnorderedAccessView> view;
};

struct Harness
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11ComputeShader> emit, simulate;
	ComPtr<ID3D11ShaderReflection> reflection;
	std::vector<unsigned char> emitter;
	ComPtr<ID3D11Buffer> emitterConstants, frameConstants;

	explicit Harness(const char* emitPath, const char* simulatePath)
	{
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));
		auto load = [&](const char* path) {
			std::ifstream stream(path, std::ios::binary);
			Require(stream.good(), "compiled shader missing");
			std::vector<char> bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
			Require(!bytes.empty(), "compiled shader is empty");
			ComPtr<ID3D11ComputeShader> shader;
			Check(device->CreateComputeShader(bytes.data(), bytes.size(), nullptr, &shader));
			return std::pair{shader, bytes};
		};
		auto emission = load(emitPath);
		emit = emission.first;
		simulate = load(simulatePath).first;
		Check(D3DReflect(emission.second.data(), emission.second.size(), __uuidof(ID3D11ShaderReflection),
			reinterpret_cast<void**>(reflection.GetAddressOf())));
		D3D11_SHADER_BUFFER_DESC descriptor{};
		Check(reflection->GetConstantBufferByName("EmitterCB")->GetDesc(&descriptor));
		emitter.resize(descriptor.Size);
		emitterConstants = Constant(emitter.data(), descriptor.Size);
		std::array<float, 76> frame{};
		frame[0] = 1.0f / 60.0f;
		frameConstants = Constant(frame.data(), static_cast<UINT>(sizeof(frame)));
	}

	ComPtr<ID3D11Buffer> Constant(const void* data, UINT bytes)
	{
		D3D11_BUFFER_DESC descriptor{};
		descriptor.ByteWidth = bytes;
		descriptor.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_SUBRESOURCE_DATA initial{};
		initial.pSysMem = data;
		ComPtr<ID3D11Buffer> result;
		Check(device->CreateBuffer(&descriptor, &initial, &result));
		return result;
	}

	template<class T> void Set(const char* name, const T& value)
	{
		auto* type = reflection->GetConstantBufferByName("EmitterCB")->GetVariableByName("emitter")->GetType();
		D3D11_SHADER_TYPE_DESC descriptor{};
		Check(type->GetMemberTypeByName(name)->GetDesc(&descriptor));
		Require(descriptor.Offset + sizeof(value) <= emitter.size(), "reflected field exceeds constant buffer");
		std::memcpy(emitter.data() + descriptor.Offset, &value, sizeof(value));
	}

	template<class T> Structured Buffer(const std::vector<T>& values)
	{
		D3D11_BUFFER_DESC descriptor{};
		descriptor.ByteWidth = static_cast<UINT>(values.size() * sizeof(T));
		descriptor.StructureByteStride = sizeof(T);
		descriptor.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		descriptor.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		D3D11_SUBRESOURCE_DATA initial{};
		initial.pSysMem = values.data();
		Structured result;
		Check(device->CreateBuffer(&descriptor, &initial, &result.buffer));
		D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
		view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		view.Buffer.NumElements = static_cast<UINT>(values.size());
		Check(device->CreateUnorderedAccessView(result.buffer.Get(), &view, &result.view));
		return result;
	}

	template<class T> std::vector<T> Read(const Structured& input)
	{
		D3D11_BUFFER_DESC descriptor{};
		input.buffer->GetDesc(&descriptor);
		descriptor.Usage = D3D11_USAGE_STAGING;
		descriptor.BindFlags = 0;
		descriptor.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> staging;
		Check(device->CreateBuffer(&descriptor, nullptr, &staging));
		context->CopyResource(staging.Get(), input.buffer.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		std::vector<T> result(descriptor.ByteWidth / sizeof(T));
		std::memcpy(result.data(), mapped.pData, descriptor.ByteWidth);
		context->Unmap(staging.Get(), 0);
		return result;
	}

	void Dispatch(ID3D11ComputeShader* shader, UINT threads, Structured& particles, Structured& list, Structured& heads)
	{
		context->UpdateSubresource(emitterConstants.Get(), 0, nullptr, emitter.data(), 0, 0);
		ID3D11Buffer* constants[]{emitterConstants.Get(), frameConstants.Get()};
		ID3D11UnorderedAccessView* views[]{particles.view.Get(), list.view.Get(), heads.view.Get()};
		context->CSSetConstantBuffers(0, 2, constants);
		context->CSSetUnorderedAccessViews(0, 3, views, nullptr);
		context->CSSetShader(shader, nullptr, 0);
		context->Dispatch((threads + 63) / 64, 1, 1);
		ID3D11UnorderedAccessView* empty[]{nullptr, nullptr, nullptr};
		context->CSSetUnorderedAccessViews(0, 3, empty, nullptr);
		context->CSSetShader(nullptr, nullptr, 0);
	}

	bool Saturation(const char* name, uint32_t base, uint32_t quota, uint32_t freeCount, uint32_t requests)
	{
		std::fill(emitter.begin(), emitter.end(), static_cast<unsigned char>(0));
		const std::array<float, 3> origin{1000, 2000, 3000};
		Set("position", origin); Set("prevPosition", origin);
		Set("direction", std::array<float, 3>{0, 0, 1});
		Set("halfExtents", std::array<float, 3>{11, 13, 17});
		Set("shapeType", 1u); Set("shapeMode", 1u);
		Set("lifeMin", 9999.0f); Set("lifeMax", 9999.0f);
		Set("maxParticles", quota); Set("slotBase", base);
		Set("emitterIndex", 1u); Set("spawnCount", requests);
		std::vector<Particle> before(base + quota + 16);
		for (size_t i = 0; i < before.size(); ++i) {
			before[i].position[0] = -10000.0f - static_cast<float>(i);
			before[i].maxLife = 9999;
			before[i].life = 100;
			before[i].size = 1;
			before[i].emitterIndex = 7;
		}
		for (uint32_t i = 0; i < freeCount; ++i) before[base + i] = {};
		std::vector<uint32_t> dead(before.size(), 0);
		for (uint32_t i = 0; i < quota; ++i) dead[base + i] = i;
		auto particles = Buffer(before);
		auto list = Buffer(dead);
		auto heads = Buffer(std::vector<uint32_t>{13u, freeCount, 11u});
		Dispatch(emit.Get(), requests, particles, list, heads);
		const auto after = Read<Particle>(particles);
		const auto counts = Read<uint32_t>(heads);
		uint32_t overwritten = 0, spawned = 0, lifetimeErrors = 0;
		for (size_t i = 0; i < before.size(); ++i) {
			if (i >= base && i < base + freeCount) {
				if (after[i].maxLife > 0) {
					++spawned;
					if (after[i].maxLife != 9999 || after[i].emitterIndex != 1) ++lifetimeErrors;
				}
			} else if (std::memcmp(&before[i], &after[i], sizeof(Particle)) != 0) {
				++overwritten;
			}
		}
		const uint32_t expectedSpawns = std::min(freeCount, requests);
		const uint32_t expectedHead = freeCount - expectedSpawns;
		const bool success = counts[1] == expectedHead && counts[0] == 13 && counts[2] == 11 &&
			overwritten == 0 && spawned == expectedSpawns && lifetimeErrors == 0;
		std::printf("%s %s: free=%u requests=%u head=%u expected=%u overwritten_live=%u spawned=%u expected=%u maxLife_errors=%u\n",
			success ? "PASS" : "FAIL", name, freeCount, requests, counts[1], expectedHead, overwritten, spawned, expectedSpawns, lifetimeErrors);
		return success;
	}

	bool RecycleAndSaturate()
	{
		constexpr uint32_t base = 16, quota = 64, retiredSlot = base + 7;
		std::fill(emitter.begin(), emitter.end(), static_cast<unsigned char>(0));
		const std::array<float, 3> origin{1000, 2000, 3000};
		Set("position", origin); Set("prevPosition", origin);
		Set("direction", std::array<float, 3>{0, 0, 1});
		Set("lifeMin", 9999.0f); Set("lifeMax", 9999.0f);
		Set("maxParticles", quota); Set("slotBase", base);
		Set("emitterIndex", 1u); Set("spawnCount", quota);
		std::vector<Particle> initial(base + quota + 16);
		for (size_t i = 0; i < initial.size(); ++i) {
			initial[i].position[0] = -20000.0f - static_cast<float>(i);
			initial[i].life = 100;
			initial[i].maxLife = 9999;
			initial[i].size = 1;
			initial[i].emitterIndex = 1;
		}
		initial[retiredSlot].life = 9999;
		auto particles = Buffer(initial);
		auto list = Buffer(std::vector<uint32_t>(initial.size(), 0));
		auto heads = Buffer(std::vector<uint32_t>{13, 0, 11});
		Dispatch(simulate.Get(), quota, particles, list, heads);
		const auto retired = Read<Particle>(particles);
		const auto freeList = Read<uint32_t>(list);
		const auto retiredHeads = Read<uint32_t>(heads);
		bool success = retiredHeads[1] == 1 && retiredHeads[0] == 13 && retiredHeads[2] == 11 &&
			retired[retiredSlot].maxLife == 0 && freeList[base] == 7;
		std::printf("%s simulation_publishes_one_dead_slot: head=%u slot=%u maxLife=%.0f\n",
			success ? "PASS" : "FAIL", retiredHeads[1], freeList[base], retired[retiredSlot].maxLife);

		Dispatch(emit.Get(), quota, particles, list, heads);
		auto previous = Read<Particle>(particles);
		const auto filledHeads = Read<uint32_t>(heads);
		uint32_t changedOtherSlots = 0;
		for (size_t i = 0; i < retired.size(); ++i) {
			if (i != retiredSlot && std::memcmp(&retired[i], &previous[i], sizeof(Particle)) != 0) ++changedOtherSlots;
		}
		const bool refilled = filledHeads[1] == 0 && filledHeads[0] == 13 && filledHeads[2] == 11 &&
			changedOtherSlots == 0 && previous[retiredSlot].maxLife == 9999 && previous[retiredSlot].emitterIndex == 1;
		std::printf("%s recycle_once_with_64_requests: head=%u overwritten_other=%u\n",
			refilled ? "PASS" : "FAIL", filledHeads[1], changedOtherSlots);
		success &= refilled;

		uint32_t overwrites = 0, invalidHeads = 0, simulationErrors = 0;
		for (unsigned frame = 0; frame < 8; ++frame) {
			Dispatch(emit.Get(), quota, particles, list, heads);
			const auto emitted = Read<Particle>(particles);
			if (std::memcmp(previous.data(), emitted.data(), previous.size() * sizeof(Particle)) != 0) ++overwrites;
			const auto counts = Read<uint32_t>(heads);
			if (counts[1] != 0 || counts[0] != 13 || counts[2] != 11) ++invalidHeads;
			Dispatch(simulate.Get(), quota, particles, list, heads);
			const auto simulated = Read<Particle>(particles);
			for (size_t i = 0; i < simulated.size(); ++i) {
				if (i >= base && i < base + quota) {
					if (simulated[i].maxLife != 9999 || simulated[i].life != emitted[i].life + 1.0f / 60.0f ||
						std::memcmp(simulated[i].position, emitted[i].position, sizeof(simulated[i].position)) != 0) ++simulationErrors;
				} else if (std::memcmp(&initial[i], &simulated[i], sizeof(Particle)) != 0) {
					++simulationErrors;
				}
			}
			previous = simulated;
		}
		const bool persistent = overwrites == 0 && invalidHeads == 0 && simulationErrors == 0;
		std::printf("%s full_pool_eight_frames: overwritten_frames=%u invalid_head_frames=%u simulation_errors=%u\n",
			persistent ? "PASS" : "FAIL", overwrites, invalidHeads, simulationErrors);
		return success && persistent;
	}
};

int main(int argc, char** argv)
{
	try {
		Require(argc == 3, "usage: emission_freelist_probe EmitCS.bin SimulateCS.bin");
		Harness harness(argv[1], argv[2]);
		unsigned failed = 0;
		failed += !harness.Saturation("available_slots_control", 16, 64, 64, 8);
		failed += !harness.Saturation("exact_fill_control", 16, 64, 64, 64);
		failed += !harness.Saturation("empty_single_request_control", 16, 64, 0, 1);
		failed += !harness.Saturation("empty_two_requests", 16, 64, 0, 2);
		failed += !harness.Saturation("box_ini_at_60fps", 16, 256, 0, 4);
		failed += !harness.Saturation("empty_full_wave", 16, 64, 0, 64);
		failed += !harness.Saturation("one_slot_64_requests", 16, 64, 1, 64);
		failed += !harness.Saturation("eight_slots_64_requests", 16, 64, 8, 64);
		failed += !harness.Saturation("empty_multiple_groups", 16, 256, 0, 256);
		failed += !harness.Saturation("multiple_groups_exact_fill", 16, 4096, 4096, 4096);
		failed += !harness.Saturation("multiple_groups_partial_pool", 16, 1024, 113, 1024);
		failed += !harness.Saturation("first_emitter_empty", 0, 64, 0, 64);
		failed += !harness.RecycleAndSaturate();
		std::printf("EMISSION_FREELIST_FAILURES=%u\n", failed);
		return failed ? 1 : 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "ERROR: %s\n", error.what());
		return 2;
	}
}
