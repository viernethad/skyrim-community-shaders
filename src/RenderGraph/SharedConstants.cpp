#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "RenderGraph/PassRevision.h"
#	include "RenderGraph/RunGate.h"
#	include "RenderGraph/SharedConstants.h"

#	include "Globals.h"
#	include "State.h"

#	include <OpenRenderGraph/OpenRenderGraph.h>
#	include <Render/LatchBlock.h>
#	include <Render/PassBuilders.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <Resources/Buffers/Buffer.h>

namespace SharedConstants
{
	namespace
	{
		enum Block : std::uint32_t
		{
			kFrameBuffer,
			kSharedData,
			kFeatureData,
			kPermutation,
			kBlocks
		};

		constexpr std::array<const char*, kBlocks> kNames{ "cs.shared.frame-buffer", "cs.shared.shared-data", "cs.shared.feature-data",
			"cs.shared.permutation" };

		constexpr std::uint32_t Align256(std::uint32_t a_bytes) { return (a_bytes + 255u) & ~255u; }

		struct SegmentBuffers
		{
			std::array<std::shared_ptr<org::Buffer>, kBlocks> blocks;
			std::shared_ptr<org::LatchBlock> latch;
		};

		struct Buffers
		{
			std::array<SegmentBuffers, static_cast<std::size_t>(Segment::Count)> segments;
			std::array<std::uint32_t, kBlocks> bytes{};
			std::array<std::uint32_t, kBlocks> offsets{};  // in a latch region

			const SegmentBuffers& Of(Segment a_segment) const { return segments.at(static_cast<std::size_t>(a_segment)); }
		};

		std::shared_ptr<const Buffers>& Shared()
		{
			static std::shared_ptr<const Buffers> s_buffers;
			return s_buffers;
		}

		/** @brief The bytes D3D11 reads from each block now. Empty where CSX has not uploaded one yet. */
		std::array<std::span<const std::byte>, kBlocks> Sources()
		{
			const auto& state = *globals::state;
			std::array<std::span<const std::byte>, kBlocks> sources{};
			sources[kFrameBuffer] = std::as_bytes(std::span(&globals::game::frameBufferCached.vr, 1));
			sources[kSharedData] = std::as_bytes(std::span(&state.lastSharedData, 1));
			sources[kFeatureData] = state.lastFeatureData;
			sources[kPermutation] = std::as_bytes(std::span(&state.permutationData, 1));
			return sources;
		}

		struct UploadBindings
		{
			std::array<org::ResourceBindingToken, kBlocks> targets;
		};

		struct UploadFrame
		{
			std::shared_ptr<const Buffers> buffers;
			Segment segment{};
			bool operator==(const UploadFrame&) const = default;
		};

		class UploadPass final : public org::TypedRenderGraphPass<UploadPass, UploadFrame, UploadBindings>
		{
		public:
			explicit UploadPass(UploadFrame a_frame) :
				frame(std::move(a_frame)) {}

			UploadBindings Declare(org::PassBuilder& a_builder)
			{
				a_builder.PreferQueue(org::QueueKind::Graphics);
				UploadBindings bindings{};
				for (std::uint32_t block = 0; block < kBlocks; ++block)
					bindings.targets[block] = a_builder.CopyDestination(frame.buffers->Of(frame.segment).blocks[block]);
				return bindings;
			}

			void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, frame.buffers.get()); a_out.push_back(static_cast<std::uint64_t>(frame.segment)); }

			UploadFrame Prepare(const UploadBindings&, const org::PassPrepareContext&) const { return frame; }

			static void Record(const UploadBindings& a_bindings, const UploadFrame& a_frame, org::PassRecordContext& a_recording)
			{
				const auto& buffers = *a_frame.buffers;
				const auto region = buffers.Of(a_frame.segment).latch->At(a_recording.Run());
				const auto source = region.buffer->GetAPIResource().GetHandle();
				for (std::uint32_t block = 0; block < kBlocks; ++block)
					a_recording.Commands().CopyBufferRegion(a_recording.Resolve(a_bindings.targets[block]).GetHandle(), 0, source,
						region.offset + buffers.offsets[block], buffers.bytes[block]);
			}

		private:
			UploadFrame frame;
		};

		std::shared_ptr<const Buffers> MakeBuffers(const State& a_state)
		{
			auto buffers = std::make_shared<Buffers>();
			buffers->bytes = { static_cast<std::uint32_t>(sizeof(globals::game::frameBufferCached.vr)), static_cast<std::uint32_t>(sizeof(a_state.lastSharedData)),
				a_state.featureDataBytes, static_cast<std::uint32_t>(sizeof(a_state.permutationData)) };
			std::uint32_t regionBytes = 0;
			for (std::uint32_t block = 0; block < kBlocks; ++block) {
				buffers->offsets[block] = regionBytes;
				regionBytes += Align256(buffers->bytes[block]);
			}
			for (std::size_t segment = 0; segment < buffers->segments.size(); ++segment) {
				auto& set = buffers->segments[segment];
				for (std::uint32_t block = 0; block < kBlocks; ++block) {
					const std::uint32_t size = Align256(buffers->bytes[block]);
					auto buffer = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Transient, rhi::HeapType::DeviceLocal, size);
					org::BufferBase::DescriptorRequirements views{};
					views.createCBV = true;
					views.cbvDesc = { 0, size };
					buffer->SetDescriptorRequirements(views);
					buffer->SetName(fmt::format("{}.{}", kNames[block], segment));
					buffer->Materialize();
					set.blocks[block] = std::move(buffer);
				}
				// A run's region is made when a run asks for it, so a segment that uses none costs none.
				set.latch = org::LatchBlock::Create(fmt::format("cs.shared.latch.{}", segment), regionBytes);
			}
			return buffers;
		}
	}

	void Make()
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (Ready() || !runtime.IsActive())
			return;
		if (!globals::state || !globals::state->featureDataBytes) {
			logger::warn("[ORG] No shared constants for graph passes: FeatureData has no size yet");
			return;
		}
		try {
			Shared() = MakeBuffers(*globals::state);
		} catch (const std::exception& error) {
			logger::error("[ORG] No shared constants for graph passes: {}", error.what());
			return;
		}
		runtime.ReleaseAtShutdown([] { Shared().reset(); });
		const auto& bytes = Shared()->bytes;
		logger::info("[ORG] Shared constants for graph passes: FrameBuffer {} B, SharedData {} B, FeatureData {} B, Permutation {} B",
			bytes[kFrameBuffer], bytes[kSharedData], bytes[kFeatureData], bytes[kPermutation]);
	}

	bool Ready() { return static_cast<bool>(Shared()); }

	void Register(org::RenderGraph& a_graph, Segment a_segment)
	{
		const auto& blocks = Shared()->Of(a_segment).blocks;
		for (std::uint32_t block = 0; block < kBlocks; ++block)
			a_graph.RegisterResource(org::ResourceIdentifier(kNames[block]), blocks[block]);
	}

	std::shared_ptr<org::RenderPass> MakeUploadPass(Segment a_segment)
	{
		return std::make_shared<UploadPass>(UploadFrame{ Shared(), a_segment });
	}

	Bindings Declare(org::PassBuilder& a_builder, Segment a_segment)
	{
		const auto& blocks = Shared()->Of(a_segment).blocks;
		return { a_builder.ConstantBuffer(blocks[kFrameBuffer]).View(), a_builder.ConstantBuffer(blocks[kSharedData]).View(),
			a_builder.ConstantBuffer(blocks[kFeatureData]).View(), a_builder.ConstantBuffer(blocks[kPermutation]).View() };
	}

	Handles Index(const org::RecordingContext& a_recording, const Bindings& a_bindings)
	{
		return { a_recording.Index(a_bindings.frameBuffer), a_recording.Index(a_bindings.sharedData), a_recording.Index(a_bindings.featureData),
			a_recording.Index(a_bindings.permutation) };
	}

	void Commit(Segment a_segment)
	{
		const auto& buffers = *Shared();
		const auto run = RenderGraph::RunGate::Current();
		const auto sources = Sources();
		for (std::uint32_t block = 0; block < kBlocks; ++block) {
			// An empty block reads zero: a run's region starts zeroed. One that grew is cut to the buffer.
			const auto bytes = sources[block].first((std::min)(sources[block].size(), std::size_t{ buffers.bytes[block] }));
			if (!bytes.empty())
				buffers.Of(a_segment).latch->Write(run, buffers.offsets[block], bytes);
		}
	}
}
#endif
