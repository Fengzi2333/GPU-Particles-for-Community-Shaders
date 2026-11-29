#ifdef NIF_RUNTIME_SYNTAX
#include "../../CommunityShaders/src/Features/GPUParticlesMeshNifRuntime.h"
#else
#include "../../CommunityShaders/src/Features/GPUParticlesMeshNifD3D.h"
#include <iostream>
#include <stdexcept>
using namespace GPUParticlesMesh;
using namespace GPUParticlesMesh::Nif;
static_assert(HasNifExtension("mesh.nif") && HasNifExtension("mesh.NIF") &&
	HasNifExtension("mesh.Nif") && HasNifExtension("mesh.nIF") &&
	HasNifExtension("mesh.nIf") && HasNifExtension("mesh.NiF") &&
	HasNifExtension("mesh.NIf") && HasNifExtension("mesh.niF"));
static_assert(!HasNifExtension("") && !HasNifExtension("nif") && !HasNifExtension("mesh.obj") &&
	!HasNifExtension("mesh.nif.bak") && !HasNifExtension("mesh.NIF/") && !HasNifExtension("mesh.nif "));
static int checks = 0;
void Check(bool value, const char* name) { std::cout << name << "=" << (value ? "PASS" : "FAIL") << '\n'; ++checks; if (!value) throw std::runtime_error(name); }
template<class T> void Put(std::vector<std::byte>& data, std::size_t offset, T value) { std::memcpy(data.data() + offset, &value, sizeof value); }
std::uint64_t Descriptor(bool full, bool color = false)
{
	const unsigned position = full ? 16 : 8;
	return (std::uint64_t(1 | 2 | 8 | 16 | (full ? 1024 : 0) | (color ? 32 : 0)) << 44) | ((position + 12 + (color ? 4 : 0)) / 4) | (std::uint64_t(position) << 6) | (std::uint64_t(position + 4) << 14) | (std::uint64_t(position + 8) << 18) | (color ? std::uint64_t(position + 12) << 22 : 0);
}
std::vector<std::byte> Vertices(bool full, bool color = false)
{
	const auto l = *Describe(Descriptor(full, color)); std::vector<std::byte> bytes(l.stride * 3);
	const std::array<Asset::Float3, 3> points{ Asset::Float3{0,0,0}, Asset::Float3{1,0,0}, Asset::Float3{0,1,0} };
	for (unsigned i = 0; i < 3; ++i) {
		const auto begin = i * l.stride;
		for (unsigned j = 0; j < 4; ++j) { const float value = j == 3 ? 1 : points[i][j]; if (full) Put(bytes, begin + j * 4, value); else Put(bytes, begin + j * 2, std::uint16_t(value == 1 ? 0x3C00 : 0)); }
		Put(bytes, begin + l.uv, std::uint16_t(i == 1 ? 0x3C00 : 0)); Put(bytes, begin + l.uv + 2, std::uint16_t(i == 2 ? 0x3C00 : 0));
		for (unsigned j = 0; j < 4; ++j) { Put(bytes, begin + l.normal + j, std::uint8_t(j == 2 ? 255 : 128)); Put(bytes, begin + l.bitangent + j, std::uint8_t(j == 1 ? 255 : 128)); if (color) Put(bytes, begin + l.color + j, std::uint8_t(j == 0 ? 64 : 255)); }
	}
	return bytes;
}
HRESULT FailMap(ID3D11DeviceContext*, ID3D11Buffer*, D3D11_MAPPED_SUBRESOURCE*) { return E_FAIL; }
int main()
{
	try {
		ComPtr<ID3D11Device> device; ComPtr<ID3D11DeviceContext> context; D3D_FEATURE_LEVEL feature;
		const auto hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &feature, &context);
		Check(SUCCEEDED(hr), "warp_device");
		auto vertexBytes = Vertices(true, true); std::vector<std::byte> indexBytes(6); Put(indexBytes, 0, std::uint16_t(0)); Put(indexBytes, 2, std::uint16_t(1)); Put(indexBytes, 4, std::uint16_t(2));
		auto buffer = [&](const std::vector<std::byte>& bytes, UINT flags) { D3D11_BUFFER_DESC desc{}; desc.ByteWidth = static_cast<UINT>(bytes.size()); desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = flags; D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = bytes.data(); ComPtr<ID3D11Buffer> result; Check(SUCCEEDED(device->CreateBuffer(&desc, &data, &result)), "create_no_srv_buffer"); return result; };
		auto vb = buffer(vertexBytes, D3D11_BIND_VERTEX_BUFFER), ib = buffer(indexBytes, D3D11_BIND_INDEX_BUFFER);
		D3D11_BUFFER_DESC desc{}; vb->GetDesc(&desc); Check((desc.BindFlags & D3D11_BIND_SHADER_RESOURCE) == 0, "engine_style_vb_has_no_srv");
		auto vr = ReadBuffer(device.Get(), context.Get(), vb.Get(), 1024), ir = ReadBuffer(device.Get(), context.Get(), ib.Get(), 1024);
		Check(vr && ir && *vr == vertexBytes && *ir == indexBytes, "real_staging_byte_exact");
		Check(!ReadBuffer(device.Get(), context.Get(), vb.Get(), 4), "readback_limit_reject");
		Check(!ReadBuffer(device.Get(), context.Get(), vb.Get(), 1024, FailMap), "injected_map_failure_reject");
		Check(bool(ReadBuffer(device.Get(), context.Get(), vb.Get(), 1024)), "readback_after_failed_map");
		PackedShape shape{ *vr, *ir, Descriptor(true, true), 3, 1, 0, 0, false, {}, "full", {} }; shape.material.name = "explicit";
		Asset::Data data; Check(bool(Append(data, shape)), "full_position_scattered_tbn_decode");
		Check(data.vertices[1].position[0] == 1 && data.vertices[1].uv[0] == 1 && data.vertices[0].tangent[0] > .99f && data.vertices[0].tangent[3] == 1 && data.hasVertexColors && data.vertices[0].color[0] > .25f, "decoded_values");
		auto halfSource = Vertices(false); auto halfBuffer = buffer(halfSource, D3D11_BIND_VERTEX_BUFFER); auto halfReadback = ReadBuffer(device.Get(), context.Get(), halfBuffer.Get(), 1024); Check(halfReadback && *halfReadback == halfSource, "half_position_real_staging");
		auto halfBytes = *halfReadback; shape.vertices = halfBytes; shape.descriptor = Descriptor(false); shape.name = "half";
		Transform root; root.translation = {10,20,30}; root.scale = 2; Transform child; child.translation = {1,2,3}; child.scale = -1; shape.transform = Compose(root, child);
		Check(bool(Append(data, shape)), "second_submesh_half_transform");
		Check(data.vertices[3].position == Asset::Float3{12,24,36} && data.vertices[4].position[0] == 10 && data.indices[4] == 5 && data.indices[5] == 4 && data.vertices[3].tangent[3] == -1 && data.submeshes.size() == 2 && data.triangleMaterials == std::vector<std::uint32_t>{0,1}, "root_child_once_mirror_winding");
		auto normalized = Asset::Normalize(data); if (!normalized) std::cout << "CORE_ERROR=" << normalized.error().message << '\n'; Check(bool(normalized) && bool(Asset::Validate(*normalized)), "real_core_normalize_validate");
		Check(normalized->vertices[0].tangent == data.vertices[0].tangent && normalized->vertices[3].tangent == data.vertices[3].tangent, "core_preserves_authored_tangent");
		std::cout << "NORMALIZED_VERTICES=" << normalized->vertices.size() << "\nNORMALIZED_TRIANGLES=" << normalized->indices.size() / 3 << "\nSECOND_ORIGIN=" << normalized->vertices[3].position[0] << ',' << normalized->vertices[3].position[1] << ',' << normalized->vertices[3].position[2] << '\n';
		auto reject = [&](PackedShape bad, const char* name, Asset::Limits limits = {}) { Asset::Data out; Check(!Append(out, bad, limits), name); };
		auto bad = shape; bad.descriptor |= 0x10; reject(bad, "dynamic_stride_reject");
		bad = shape; bad.descriptor |= std::uint64_t(64) << 44; reject(bad, "skinned_flags_reject");
		bad = shape; bad.descriptor &= ~std::uint64_t(15); reject(bad, "zero_stride_reject");
		bad = shape; bad.descriptor &= ~(std::uint64_t(15) << 16); reject(bad, "overlapping_attribute_reject");
		bad = shape; bad.vertexByteOffset = UINT32_MAX; reject(bad, "vertex_offset_overflow_reject");
		bad = shape; bad.indexByteOffset = 2; reject(bad, "index_offset_length_reject");
		bad = shape; bad.vertices = bad.vertices.first(bad.vertices.size() - 1); reject(bad, "truncated_vertex_reject");
		auto invalidIndices = indexBytes; Put(invalidIndices, 4, std::uint16_t(3)); bad = shape; bad.indices = invalidIndices; reject(bad, "out_of_range_index_reject");
		bad = shape; bad.transform.scale = 0; reject(bad, "zero_scale_reject");
		bad = shape; bad.transform.rotation[0][0] = 2; reject(bad, "nonuniform_node_rotation_reject");
		auto invalidVertices = halfBytes; Put(invalidVertices, 0, std::uint16_t(0x7C00)); bad = shape; bad.vertices = invalidVertices; reject(bad, "nonfinite_half_reject");
		Asset::Limits limits; limits.vertices = 2; reject(shape, "vertex_limit_reject", limits); limits = {}; limits.cpuBytes = 1; reject(shape, "cpu_limit_reject", limits);
		std::vector<std::byte> index32(12); Put(index32, 0, std::uint32_t(0)); Put(index32, 4, std::uint32_t(1)); Put(index32, 8, std::uint32_t(2)); shape.indices = index32; shape.index32 = true; Asset::Data wide; Check(bool(Append(wide, shape)), "explicit_uint32_index_decode");
		auto framed = halfBytes; const auto halfLayout = *Describe(Descriptor(false)); for (unsigned i = 0; i < 3; ++i) Put(framed, i * halfLayout.stride + halfLayout.bitangent + 1, std::uint8_t(0));
		shape.index32 = false; shape.indices = indexBytes; shape.vertices = framed; shape.transform = {}; Asset::Data negativeFrame;
		Check(bool(Append(negativeFrame, shape)) && negativeFrame.vertices[0].tangent[3] == -1, "packed_negative_handedness");
		auto vertexPrefix = halfBytes; vertexPrefix.insert(vertexPrefix.begin(), 4, std::byte{}); auto indexPrefix = indexBytes; indexPrefix.insert(indexPrefix.begin(), 2, std::byte{});
		shape.vertices = vertexPrefix; shape.indices = indexPrefix; shape.vertexByteOffset = 4; shape.indexByteOffset = 2; Asset::Data offsetData;
		Check(bool(Append(offsetData, shape)) && offsetData.vertices[1].position[0] == 1, "explicit_nonzero_buffer_offsets");
		Transform rotated; rotated.rotation = { Asset::Float3{0,-1,0}, Asset::Float3{1,0,0}, Asset::Float3{0,0,1} }; auto combined = Compose(rotated, child);
		Check(combined.translation == Asset::Float3{-2,1,3} && Direction(combined, Asset::Float3{1,0,0}) == Asset::Float3{0,1,0}, "rotated_parent_basis_numeric");
		Check(Half(1) > 0 && Half(0x8000) == 0 && std::signbit(Half(0x8000)) && std::isnan(Half(0x7E00)), "half_subnormal_signedzero_nan");
		std::cout << "CHECKS=" << checks << "\nNIF_GAME_DEMAND_EXECUTED=0\nNIF_G0_GAME_VALIDATED=0\n"; return 0;
	} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
#endif
