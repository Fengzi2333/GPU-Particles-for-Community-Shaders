#pragma once
#include "GPUParticlesVolumeData.h"
#include "Utils/D3D.h"
#include <limits>
#include <map>
#include <optional>

namespace GPUParticlesVolume
{
	/// Single owner of immutable density assets; display and physical consumers share it.
	class Assets
	{
		template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
		struct Entry
		{
			Metadata metadata;
			std::array<uint32_t, 3> dimensions;
			uint32_t z;
		};
		std::map<std::string, std::optional<Entry>> entries;
		Ptr<ID3D11Texture3D> atlas;
		Ptr<ID3D11ShaderResourceView> atlasView, metadataView;
		Ptr<ID3D11Buffer> metadataBuffer;
		uint32_t capacity = 0;
		uint64_t generation = 1;
		bool assetsAttempted = false;
		static void Check(HRESULT result)
		{
			if (FAILED(result)) throw std::runtime_error("volume D3D11 resource/upload failure");
		}

	public:
		struct Request
		{
			std::string asset;
			uint32_t emitter, base, quota;
			bool occlude;
			float shadowStrength = 1.0f;
			float scatteringG = 0.45f;
			float ambientOcclusion = 1.0f;
			uint32_t maxSteps = 48;
			float multiScatter = 0.25f;
			uint32_t receiveParticleLights = 0u;
			uint32_t receiveLightMask = 0xFFu;
		};
		struct Snapshot
		{
			Ptr<ID3D11ShaderResourceView> density, metadata;
			uint64_t generation = 0;
			uint32_t count = 0;
		};
		/// Revoke identities before releasing resources, including cached failures.
		void Invalidate()
		{
			++generation;
			atlas.Reset(); atlasView.Reset(); entries.clear(); assetsAttempted = false;
			metadataBuffer.Reset(); metadataView.Reset(); capacity = 0;
		}
		/// Check a held view against the current owner; holding COM refs is not freshness.
		bool IsCurrent(const Snapshot& snapshot) const
		{
			return snapshot.generation == generation && snapshot.density && snapshot.density.Get() == atlasView.Get();
		}
		/// Strict Data-relative author path -> canonical path relative to Data/Volumes.
		static std::string AssetKey(std::string path)
		{
			for (char& c : path) {
				if (c == '\\') c = '/';
				else if (c >= 'A' && c <= 'Z') c = char(c + ('a' - 'A'));
			}
			if (path.rfind("volumes/", 0) != 0)
				throw std::runtime_error("[Volume] Asset must start with Volumes/ relative to Data");
			return GPUParticlesVolumeAsset::ValidateRelativeVdbPath(path.substr(8));
		}
		/// Create one deterministic padded atlas; preserve the 128 MiB admission policy.
		void LoadAssets(ID3D11Device* device, const std::vector<Request>& requests)
		{
			if (assetsAttempted) return;
			assetsAttempted = true;
			struct Pending { std::string key; GPUParticlesVolumeAsset::Asset asset; uint32_t z; Metadata metadata; };
			std::vector<Pending> pending;
			std::array<uint32_t, 3> dimensions{ 0, 0, 0 };
			for (const auto& request : requests) {
				try {
					const auto key = AssetKey(request.asset);
					if (entries.contains(key)) continue;
					entries.emplace(key, std::nullopt);
					auto asset = GPUParticlesVolumeAsset::Load(GPUParticlesVolumeAsset::CachePath("Data/Volumes", key));
					const auto metadata = MakeMetadata(asset);
					const auto proposed = ProposedAtlasDimensions(dimensions, asset.dimensions);
					pending.push_back({ key, std::move(asset), dimensions[2], metadata });
					dimensions = proposed;
				} catch (const std::exception& error) {
					logger::warn("[GPU Particles] Volume asset '{}': {}; affected volume emitter disabled (no billboard fallback)", request.asset, error.what());
				}
			}
			if (pending.empty()) return;
			try {
				const uint64_t bytes = GPUParticlesVolumeAsset::EstimateGpuBytes(dimensions);
				std::vector<uint16_t> pixels(static_cast<size_t>(bytes / 2), 0);
				for (const auto& item : pending) {
					const auto& asset = item.asset;
					const auto& d = asset.dimensions;
					for (uint32_t z = 0; z < d[2]; ++z)
						for (uint32_t y = 0; y < d[1]; ++y)
							std::copy_n(asset.density.data() + (size_t(z) * d[1] + y) * d[0], d[0], pixels.data() + ((size_t(z + item.z + 1) * dimensions[1] + y + 1) * dimensions[0] + 1));
					Metadata metadata = item.metadata;
					metadata.atlasOffset = { 1.f / dimensions[0], 1.f / dimensions[1], float(item.z + 1) / dimensions[2], 0 };
					metadata.atlasScale = { float(d[0]) / dimensions[0], float(d[1]) / dimensions[1], float(d[2]) / dimensions[2], 0 };
					metadata.dimensions = { float(d[0]), float(d[1]), float(d[2]), 0 };
					entries[item.key] = Entry{ metadata, d, item.z };
				}
				D3D11_TEXTURE3D_DESC description{};
				description.Width = dimensions[0]; description.Height = dimensions[1]; description.Depth = dimensions[2];
				description.MipLevels = 1; description.Format = DXGI_FORMAT_R16_FLOAT;
				description.Usage = D3D11_USAGE_IMMUTABLE; description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
				D3D11_SUBRESOURCE_DATA initial{ pixels.data(), dimensions[0] * 2, dimensions[0] * dimensions[1] * 2 };
				Check(device->CreateTexture3D(&description, &initial, atlas.GetAddressOf()));
				Check(device->CreateShaderResourceView(atlas.Get(), nullptr, atlasView.GetAddressOf()));
				Util::SetResourceName(atlas.Get(), "GPUParticles::VolumeDensityAtlas");
				Util::SetResourceName(atlasView.Get(), "GPUParticles::VolumeDensityAtlasSRV");
				logger::info("[GPU Particles] Volume density atlas {}x{}x{}, {} bytes including padding/holes, {} shared assets", dimensions[0], dimensions[1], dimensions[2], bytes, pending.size());
			} catch (const std::exception& error) {
				atlas.Reset(); atlasView.Reset();
				logger::warn("[GPU Particles] Volume atlas unavailable: {}; volume rendering disabled; sprites unaffected", error.what());
			}
		}
		/// Build per-emitter ranges from the same accepted entries used by display.
		std::vector<Metadata> Describe(const std::vector<Request>& requests) const
		{
			std::vector<Metadata> metadata;
			for (const auto& request : requests) {
				try {
					const auto found = entries.find(AssetKey(request.asset));
					if (found == entries.end() || !found->second || request.quota == 0) continue;
					auto data = found->second->metadata;
					data.slots = { request.base, request.quota, request.emitter, request.occlude ? 1u : 0u };
					metadata.push_back(data);
				} catch (const std::exception&) { continue; }
			}
			return metadata;
		}
		/// Held density view, also available when a physical metadata upload fails.
		Snapshot View() const { return { atlasView, metadataView, generation, 0 }; }
		/// Prepare independent physical metadata without any camera or lighting state.
		Snapshot Prepare(ID3D11Device* device, ID3D11DeviceContext* context, const std::vector<Request>& requests)
		{
			LoadAssets(device, requests);
			auto metadata = Describe(requests);
			if (!atlasView || metadata.empty()) return {};
			// CPU-updated storage is reused; consumers must requery frame/generation.
			if (metadata.size() > std::numeric_limits<uint32_t>::max() / sizeof(Metadata))
				throw std::runtime_error("physical volume metadata buffer size overflow");
			if (!metadataBuffer || capacity != metadata.size()) {
				D3D11_BUFFER_DESC desc{};
				desc.ByteWidth = static_cast<UINT>(metadata.size() * sizeof(Metadata));
				desc.StructureByteStride = sizeof(Metadata); desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
				desc.BindFlags = D3D11_BIND_SHADER_RESOURCE; desc.Usage = D3D11_USAGE_DYNAMIC; desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
				Ptr<ID3D11Buffer> buffer; Ptr<ID3D11ShaderResourceView> view;
				Check(device->CreateBuffer(&desc, nullptr, buffer.GetAddressOf()));
				Check(device->CreateShaderResourceView(buffer.Get(), nullptr, view.GetAddressOf()));
				Util::SetResourceName(buffer.Get(), "GPUParticles::PhysicalVolumeMetadata");
				Util::SetResourceName(view.Get(), "GPUParticles::PhysicalVolumeMetadataSRV");
				metadataBuffer = buffer; metadataView = view;
				capacity = static_cast<uint32_t>(metadata.size());
			}
			D3D11_MAPPED_SUBRESOURCE mapped{};
			Check(context->Map(metadataBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
			std::memcpy(mapped.pData, metadata.data(), metadata.size() * sizeof(Metadata));
			context->Unmap(metadataBuffer.Get(), 0);
			return { atlasView, metadataView, generation, static_cast<uint32_t>(metadata.size()) };
		}
	};
}
