#pragma once

// The two kinds of graph pass that Dynamic Cubemaps uses: compute work from a plan, and copies behind a gate.

#include "Features/DynamicCubemaps/ORGDynamicCubemapsPrograms.h"
#include "RenderGraph/PassRevision.h"
#include "RenderGraph/RunGate.h"

#include <Render/LatchBlock.h>
#include <Render/PassBuilders.h>
#include <RenderPasses/Base/TypedRenderGraphPass.h>
#include <Resources/ExternalTextureResource.h>

#include <memory>
#include <optional>
#include <vector>

namespace DynamicCubemapsGraph
{
	// The default view (UINT32_MAX) or a variant, at a mip.
	struct ViewDesc
	{
		std::uint32_t variant = UINT32_MAX;
		std::uint32_t mip = 0;
	};

	constexpr std::uint32_t kUavArray = static_cast<std::uint32_t>(org::UAVViewType::Texture2DArrayFull);
	constexpr std::uint32_t kSrvArray = static_cast<std::uint32_t>(org::SRVViewType::Texture2DArrayFull);

	struct Use
	{
		std::shared_ptr<org::Resource> resource;
		bool write = false;
		std::vector<ViewDesc> views{ ViewDesc{} };
	};

	struct Word
	{
		enum class Kind : std::uint8_t
		{
			Literal,
			View,    // value is the view's index, in declaration order
			Shared,  // four words
			Latch,   // two words, value is the byte offset in the region
		};
		Kind kind = Kind::Literal;
		std::uint32_t value = 0;
	};

	inline Word Literal(std::uint32_t a_value) { return { Word::Kind::Literal, a_value }; }
	inline Word View(std::uint32_t a_index) { return { Word::Kind::View, a_index }; }
	inline Word Shared() { return { Word::Kind::Shared, 0 }; }
	inline Word LatchAt(std::uint32_t a_offset) { return { Word::Kind::Latch, a_offset }; }

	struct Dispatch
	{
		std::shared_ptr<const ComputeProgram> program;
		std::vector<Word> block;
		std::uint32_t groups = 0;
		bool barrier = false;
	};

	/** @brief Fixed from the build on, so its recording is the same every run. */
	struct Plan
	{
		std::shared_ptr<const org::LatchBlock> latch;
		std::vector<Use> uses;
		std::vector<Dispatch> dispatches;
		/** @brief Whose shared constants the shaders read, if any. */
		std::optional<RenderGraphRuntime::Segment> shared;
	};

	struct GatedBindings
	{
		SharedConstants::Bindings shared;
		std::vector<org::DeclaredViewToken> views;
	};

	struct GatedFrame
	{
		std::shared_ptr<const Plan> plan;
		bool operator==(const GatedFrame&) const = default;
	};

	/** @brief Group counts come from the latch. The commit leaves those of other tasks zero, so the recording stays the same. */
	class GatedComputePass final : public org::TypedRenderGraphPass<GatedComputePass, GatedFrame, GatedBindings>
	{
	public:
		explicit GatedComputePass(std::shared_ptr<const Plan> a_plan) :
			plan(std::move(a_plan)) {}

		GatedBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			GatedBindings bindings;
			if (plan->shared)
				bindings.shared = SharedConstants::Declare(a_builder, *plan->shared);
			const auto declare = [&]<class DeclaredView>(const Use& a_use, auto&& a_access) {
				std::vector<DeclaredView> views;
				for (const auto& view : a_use.views)
					views.push_back({ view.variant, view.mip, 0 });
				const auto declared = a_access(std::span<const DeclaredView>(views));
				bindings.views.insert(bindings.views.end(), declared.views.begin(), declared.views.end());
			};
			for (const auto& use : plan->uses) {
				if (use.write)
					declare.template operator()<org::UavView>(use, [&](auto a_views) { return a_builder.UnorderedAccess(use.resource, a_views); });
				else
					declare.template operator()<org::SrvView>(use, [&](auto a_views) { return a_builder.ShaderResource(use.resource, a_views); });
			}
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, plan.get()); }

		GatedFrame Prepare(const GatedBindings&, const org::PassPrepareContext&) const { return { plan }; }

		static void Record(const GatedBindings& a_bindings, const GatedFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& current = *a_frame.plan;
			const org::RunRef run = a_recording.Run();
			const auto shared = current.shared ? SharedConstants::Index(a_recording, a_bindings.shared) : SharedConstants::Handles{};
			std::vector<std::uint32_t> words;
			for (const auto& dispatch : current.dispatches) {
				words.clear();
				for (const auto& word : dispatch.block) {
					switch (word.kind) {
					case Word::Kind::Literal:
						words.push_back(word.value);
						break;
					case Word::Kind::View:
						words.push_back(a_recording.Index(a_bindings.views[word.value]));
						break;
					case Word::Kind::Shared:
						words.insert(words.end(), { shared.frameBuffer, shared.sharedData, shared.featureData, shared.permutation });
						break;
					case Word::Kind::Latch:
						{
							const auto latch = ShaderBindings::LatchOf(*current.latch, run, word.value);
							words.insert(words.end(), { latch.handle, latch.offset });
							break;
						}
					}
				}
				if (dispatch.barrier)
					a_recording.UavBarrier();
				dispatch.program->DispatchIndirect(a_recording, words, *current.latch, dispatch.groups);
			}
		}

	private:
		std::shared_ptr<const Plan> plan;
	};

	struct CopyRegion
	{
		std::uint32_t source = 0;  // index in CopyPlan::sources
		std::uint32_t targetMip = 0;
		std::uint32_t face = 0;
	};

	/** @brief Copies mip 0 of its sources, face by face. */
	struct CopyPlan
	{
		std::vector<std::shared_ptr<org::Resource>> sources;
		std::shared_ptr<org::Resource> target;
		std::vector<CopyRegion> regions;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		std::uint32_t entry = 0;
	};

	// The commit opens a copy's entry in the runs that have a new source for it.
	constexpr std::uint32_t kFilteredMipZeroEntry = 0;
	constexpr std::uint32_t kBC6HEntry = 1;  // + the cubemap
	constexpr std::uint32_t kGateEntries = 3;

	struct CopyBindings
	{
		std::vector<org::ResourceBindingToken> sources;
		org::ResourceBindingToken target;
	};

	struct CopyFrame
	{
		std::shared_ptr<const CopyPlan> plan;
		bool operator==(const CopyFrame&) const = default;
	};

	/** @brief A BC6H texture has no unordered access view, so its blocks are copied. */
	class CopyPass final : public org::TypedRenderGraphPass<CopyPass, CopyFrame, CopyBindings>
	{
	public:
		explicit CopyPass(std::shared_ptr<const CopyPlan> a_plan) :
			plan(std::move(a_plan)) {}

		CopyBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			CopyBindings bindings;
			for (const auto& source : plan->sources)
				bindings.sources.push_back(a_builder.CopySource(source));
			bindings.target = a_builder.CopyDestination(plan->target);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, plan.get()); }

		CopyFrame Prepare(const CopyBindings&, const org::PassPrepareContext&) const { return { plan }; }

		static bool SkipsAtExecution(const CopyBindings&, const CopyFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.plan->gate->IsOpen(a_recording.Run(), a_frame.plan->entry);
		}

		static void Record(const CopyBindings& a_bindings, const CopyFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& current = *a_frame.plan;
			const auto target = a_recording.Resolve(a_bindings.target).GetHandle();
			for (const auto& region : current.regions)
				a_recording.Commands().CopyTextureRegion({ .texture = target, .mip = region.targetMip, .arraySlice = region.face },
					{ .texture = a_recording.Resolve(a_bindings.sources[region.source]).GetHandle(), .mip = 0, .arraySlice = region.face });
		}

	private:
		std::shared_ptr<const CopyPlan> plan;
	};
}
