#pragma once

#include <array>
#include <cstddef>
#include <d3d11.h>
#include <span>
#include <utility>
#include <wrl/client.h>

namespace Util::D3D11Bindings
{
	enum class ShaderStage : UINT
	{
		Vertex, Hull, Domain, Geometry, Pixel, Compute, Count
	};

	inline constexpr UINT shaderStageCount = static_cast<UINT>(ShaderStage::Count);
	inline constexpr UINT shaderResourceSlotCount = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
	inline constexpr auto keepUnorderedAccessCounters = [] {
		std::array<UINT, D3D11_1_UAV_SLOT_COUNT> counts;
		counts.fill(UINT(-1));
		return counts;
	}();

	/** @brief Matches the underlying resource, deliberately ignoring view identity and subresource range. */
	inline bool AliasesResource(ID3D11View* view, std::span<ID3D11Resource* const> resources) noexcept
	{
		if (!view)
			return false;
		Microsoft::WRL::ComPtr<ID3D11Resource> resource;
		view->GetResource(resource.GetAddressOf());
		for (auto* candidate : resources)
			if (candidate && candidate == resource.Get())
				return true;
		return false;
	}

	namespace Detail
	{
		struct ShaderResourceAccess
		{
			void (STDMETHODCALLTYPE ID3D11DeviceContext::*get)(UINT, UINT, ID3D11ShaderResourceView**);
			void (STDMETHODCALLTYPE ID3D11DeviceContext::*set)(UINT, UINT, ID3D11ShaderResourceView* const*);
		};

		inline constexpr std::array<ShaderResourceAccess, shaderStageCount> shaderResourceAccess{ {
			{ &ID3D11DeviceContext::VSGetShaderResources, &ID3D11DeviceContext::VSSetShaderResources },
			{ &ID3D11DeviceContext::HSGetShaderResources, &ID3D11DeviceContext::HSSetShaderResources },
			{ &ID3D11DeviceContext::DSGetShaderResources, &ID3D11DeviceContext::DSSetShaderResources },
			{ &ID3D11DeviceContext::GSGetShaderResources, &ID3D11DeviceContext::GSSetShaderResources },
			{ &ID3D11DeviceContext::PSGetShaderResources, &ID3D11DeviceContext::PSSetShaderResources },
			{ &ID3D11DeviceContext::CSGetShaderResources, &ID3D11DeviceContext::CSSetShaderResources }
		} };

		inline void SetShaderResourceSlot(ID3D11DeviceContext* context, ShaderStage stage, UINT slot, ID3D11ShaderResourceView* view) noexcept
		{
			(context->*shaderResourceAccess[static_cast<UINT>(stage)].set)(slot, 1, &view);
		}

		template <class Visitor>
		void VisitShaderResourceSlots(ID3D11DeviceContext* context, const Visitor& visit) noexcept
		{
			for (UINT stage = 0; stage < shaderStageCount; ++stage) {
				std::array<ID3D11ShaderResourceView*, shaderResourceSlotCount> raw{};
				(context->*shaderResourceAccess[stage].get)(0, shaderResourceSlotCount, raw.data());
				for (UINT slot = 0; slot < shaderResourceSlotCount; ++slot) {
					Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
					view.Attach(raw[slot]);
					visit(static_cast<ShaderStage>(stage), slot, view);
				}
			}
		}

		template <class T, std::size_t N>
		void ReleaseReferences(const std::array<T*, N>& values) noexcept
		{
			for (auto* value : values)
				if (value)
					value->Release();
		}
	}

	/** @brief How a guard handles captured SRVs before its pass starts. */
	enum class ShaderResourceCapture
	{
		LeaveBound,
		Unbind
	};

	/** @brief Owns a sparse, allocation-free snapshot of all-stage SRV aliases and any directly touched slots. */
	class SavedShaderResourceSlots
	{
		struct Slot
		{
			ShaderStage stage;
			UINT slot;
			ID3D11ShaderResourceView* view;
		};

		// Only [0, count) are initialized and own references from GetShaderResources.
		std::array<Slot, shaderStageCount * shaderResourceSlotCount> slots;
		UINT count = 0;

	public:
		SavedShaderResourceSlots() = default;
		SavedShaderResourceSlots(const SavedShaderResourceSlots&) = delete;
		SavedShaderResourceSlots& operator=(const SavedShaderResourceSlots&) = delete;

		~SavedShaderResourceSlots()
		{
			for (UINT i = 0; i < count; ++i)
				if (auto* view = slots[i].view)
					view->Release();
		}

		/** @brief Capture once; directly touched slots are saved even when their original binding is null. */
		void Capture(ID3D11DeviceContext* context, std::span<ID3D11Resource* const> outputs,
			ShaderResourceCapture action = ShaderResourceCapture::LeaveBound, bool (*touches)(ShaderStage, UINT) noexcept = nullptr) noexcept
		{
			Detail::VisitShaderResourceSlots(context, [&](ShaderStage stage, UINT slot, auto& view) noexcept {
				if (!AliasesResource(view.Get(), outputs) && !(touches && touches(stage, slot)))
					return;
				slots[count++] = { stage, slot, view.Detach() };
				if (action == ShaderResourceCapture::Unbind)
					Detail::SetShaderResourceSlot(context, stage, slot, nullptr);
			});
		}

		/** @brief Explicitly unbind all captured slots without discarding their original bindings. */
		void Unbind(ID3D11DeviceContext* context) const noexcept
		{
			for (UINT i = 0; i < count; ++i)
				Detail::SetShaderResourceSlot(context, slots[i].stage, slots[i].slot, nullptr);
		}

		/** @brief Rebind after the pass has removed conflicting outputs. */
		void Restore(ID3D11DeviceContext* context) const noexcept
		{
			for (UINT i = 0; i < count; ++i)
				Detail::SetShaderResourceSlot(context, slots[i].stage, slots[i].slot, slots[i].view);
		}

		/** @brief Unbind aliases of retiring resources without retaining them for restoration. */
		static void DetachAliases(ID3D11DeviceContext* context, std::span<ID3D11Resource* const> resources) noexcept
		{
			Detail::VisitShaderResourceSlots(context, [&](ShaderStage stage, UINT slot, const auto& view) noexcept {
				if (AliasesResource(view.Get(), resources))
					Detail::SetShaderResourceSlot(context, stage, slot, nullptr);
			});
		}
	};

	/** @brief Bulk SRV snapshot for a window that temporarily owns the entire six-stage SRV table. */
	class SavedShaderResourceTable
	{
		std::array<std::array<ID3D11ShaderResourceView*, shaderResourceSlotCount>, shaderStageCount> views{};

	public:
		SavedShaderResourceTable() = default;
		SavedShaderResourceTable(const SavedShaderResourceTable&) = delete;
		SavedShaderResourceTable& operator=(const SavedShaderResourceTable&) = delete;

		~SavedShaderResourceTable()
		{
			for (const auto& stage : views)
				Detail::ReleaseReferences(stage);
		}

		/** @brief Capture once, skipping per-stage prefixes already owned by another backup. */
		void Capture(ID3D11DeviceContext* context, const std::array<UINT, shaderStageCount>& firstSlots) noexcept
		{
			for (UINT stage = 0; stage < shaderStageCount; ++stage) {
				const UINT first = firstSlots[stage];
				(context->*Detail::shaderResourceAccess[stage].get)(first, shaderResourceSlotCount - first, views[stage].data() + first);
			}
		}

		/** @brief Trade ownership of a stage prefix with the other backup, with no new Get or AddRef. */
		void SwapPrefix(ShaderStage stage, std::span<ID3D11ShaderResourceView*> prefix) noexcept
		{
			auto& row = views[static_cast<UINT>(stage)];
			for (std::size_t slot = 0; slot < prefix.size(); ++slot)
				std::swap(row[slot], prefix[slot]);
		}

		/** @brief Remove every SRV before changing writable targets. */
		static void UnbindAll(ID3D11DeviceContext* context) noexcept
		{
			std::array<ID3D11ShaderResourceView*, shaderResourceSlotCount> empty{};
			for (const auto& stage : Detail::shaderResourceAccess)
				(context->*stage.set)(0, shaderResourceSlotCount, empty.data());
		}

		/** @brief Restore the table in six bulk calls after every output and borrowed prefix is ready. */
		void Restore(ID3D11DeviceContext* context) const noexcept
		{
			for (UINT stage = 0; stage < shaderStageCount; ++stage)
				(context->*Detail::shaderResourceAccess[stage].set)(0, shaderResourceSlotCount, views[stage].data());
		}
	};

	/** @brief Fixed zero-based CS slot windows and the shader's actual dynamic-linkage instances. */
	template <UINT ConstantCount, UINT InputCount, UINT OutputCount>
	class SavedComputeBindings
	{
		Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
		std::array<ID3D11ClassInstance*, D3D11_SHADER_MAX_INTERFACES> instances{};
		UINT instanceCount = D3D11_SHADER_MAX_INTERFACES;
		std::array<ID3D11Buffer*, ConstantCount> constants{};
		std::array<ID3D11ShaderResourceView*, InputCount> inputs{};
		std::array<ID3D11UnorderedAccessView*, OutputCount> outputs{};

	public:
		/** @brief Owns the AddRef'd shader, instances and touched CS slots for the calling scope. */
		explicit SavedComputeBindings(ID3D11DeviceContext* context) noexcept
		{
			context->CSGetShader(shader.GetAddressOf(), instances.data(), &instanceCount);
			context->CSGetConstantBuffers(0, ConstantCount, constants.data());
			context->CSGetShaderResources(0, InputCount, inputs.data());
			context->CSGetUnorderedAccessViews(0, OutputCount, outputs.data());
		}

		SavedComputeBindings(const SavedComputeBindings&) = delete;
		SavedComputeBindings& operator=(const SavedComputeBindings&) = delete;

		~SavedComputeBindings()
		{
			Detail::ReleaseReferences(constants);
			Detail::ReleaseReferences(inputs);
			Detail::ReleaseReferences(outputs);
			for (UINT i = 0; i < instanceCount; ++i)
				if (instances[i])
					instances[i]->Release();
		}

		/** @brief Clear the pass's CS reads, at the point selected by the enclosing guard. */
		static void UnbindInputs(ID3D11DeviceContext* context) noexcept
		{
			std::array<ID3D11ShaderResourceView*, InputCount> empty{};
			context->CSSetShaderResources(0, InputCount, empty.data());
		}

		/** @brief Clear the pass's CS writes without setting any hidden counters. */
		static void UnbindOutputs(ID3D11DeviceContext* context) noexcept
		{
			std::array<ID3D11UnorderedAccessView*, OutputCount> empty{};
			context->CSSetUnorderedAccessViews(0, OutputCount, empty.data(), nullptr);
		}

		/** @brief Restore writes before reads and never reinitialize an existing UAV counter. */
		void Restore(ID3D11DeviceContext* context) const noexcept
		{
			context->CSSetUnorderedAccessViews(0, OutputCount, outputs.data(), keepUnorderedAccessCounters.data());
			context->CSSetConstantBuffers(0, ConstantCount, constants.data());
			context->CSSetShaderResources(0, InputCount, inputs.data());
			context->CSSetShader(shader.Get(), instances.data(), instanceCount);
		}
	};
}
