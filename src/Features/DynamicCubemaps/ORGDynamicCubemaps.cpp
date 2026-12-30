#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/DynamicCubemaps/ORGDynamicCubemaps.h"

#	include "Features/ReverseZ.h"
#	include "Globals.h"
#	include "RenderGraph/ComputeProgram.h"
#	include "RenderGraph/DxvkImageImport.h"
#	include "RenderGraph/ProgramService.h"
#	include "RenderGraph/RenderGraphRuntime.h"
#	include "RenderGraph/PassRevision.h"
#	include "RenderGraph/RunGate.h"
#	include "RenderGraph/ShaderBindings.h"
#	include "RenderGraph/SharedConstants.h"

#	include <ORGModuleServices/Passes/GenerateMipsPass.h>
#	include <OpenRenderGraph/GraphHost.h>
#	include <OpenRenderGraph/OpenRenderGraph.h>
#	include <Render/LatchBlock.h>
#	include <Render/OwnedDescriptorBinding.h>
#	include <Render/PassBuilders.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <RenderPasses/Base/TypedRenderGraphPass.h>
#	include <Resources/Buffers/Buffer.h>
#	include <Resources/ExternalTextureResource.h>
#	include <Resources/PixelBuffer.h>
#	include <Resources/TextureDescription.h>
#	include <rhi_helpers.h>

#	include <bit>
#	include <cstddef>

namespace
{
	constexpr const char* kDetectShader = "DynamicCubemaps/DetectCaptureLightingCS.hlsl";
	constexpr const char* kUpdateShader = "DynamicCubemaps/UpdateCubemapCS.hlsl";
	constexpr const char* kInferShader = "DynamicCubemaps/InferCubemapCS.hlsl";
	constexpr const char* kIrradianceShader = "DynamicCubemaps/SpecularIrradianceCS.hlsl";
	constexpr const char* kEncodeShader = "DynamicCubemaps/BC6HEncodeCS.hlsl";
	constexpr const char* kPublishShader = "DynamicCubemaps/PublishCubemapCS.hlsl";
	using Task = ORGDynamicCubemaps::Task;
	constexpr std::array kTasks{ Task::Capture, Task::Infer, Task::Irradiance, Task::Compress };

	/**
	 * @brief Each task has a graph of its own. CS has all passes in one, as it runs them in one frame. Here a frame runs one task, and the
	 * passes of the others would still cost their barriers: about 45 us a frame on the GPU.
	 */
	constexpr RenderGraphRuntime::Segment SegmentOf(Task a_task)
	{
		using enum RenderGraphRuntime::Segment;
		constexpr std::array segments{ DynamicCubemapsCapture, DynamicCubemapsInfer, DynamicCubemapsIrradiance, DynamicCubemapsCompress };
		return segments[static_cast<std::size_t>(a_task)];
	}
	std::string ClientIdOf(Task a_task) { return fmt::format("cs.dyncubemaps.{}", static_cast<std::uint32_t>(a_task)); }
	constexpr bool ReadsSharedConstants(Task a_task) { return a_task != Task::Compress; }

	// DynamicCubemaps::kMaxCubemapMipLevels: 256 x 256 down to 1 x 1.
	constexpr std::uint32_t kMaxMips = 9;
	constexpr std::uint32_t kFaces = 6;

	using ShaderBindings::Handle;
	using Groups = org::services::GenerateMipsGroups;

	// The environment's, the reflections', and the reflections' with the environment's rules.
	enum Variant : std::uint32_t
	{
		kBase,
		kReflections,
		kFake,
		kVariants,
	};

	// Push blocks in each shader's list order.
	struct CaptureBlock
	{
		SharedConstants::Handles shared;
		Handle dynamicCubemap, raw, position, lightingState, depth, color;
		ShaderBindings::Latch updateData;
	};
	struct InferBlock
	{
		SharedConstants::Handles shared;
		Handle envCapture, reflections, defaultCubemap, inferred, sampler;
	};
	struct IrradianceBlock  // the PUSH struct starts on a 16-byte boundary
	{
		SharedConstants::Handles shared;
		Handle input, output, sampler, pad;
		float roughness;
	};
	struct EncodeBlock  // the PUSH struct starts on a 16-byte boundary
	{
		Handle source, output, pad[2];
		std::uint32_t blocksX, blocksY, mip, pad2;
	};
	struct PublishBlock
	{
		Handle source, destination;
	};
	static_assert(ShaderBindings::Words<CaptureBlock>() == 12 && ShaderBindings::Words<InferBlock>() == 9 &&
				  ShaderBindings::Words<IrradianceBlock>() == 9 && ShaderBindings::Words<EncodeBlock>() == 8 && ShaderBindings::Words<PublishBlock>() == 2);

	/** @brief The capture constants, then the group counts of every indirect dispatch. The commit writes one task's and leaves the rest zero. */
	struct FrameLatch
	{
		ORGDynamicCubemaps::CaptureConstants capture;
		Groups detect[kVariants];
		Groups update[kVariants];
		Groups captureMips[2][kMaxMips - 1];
		Groups infer[kVariants];
		Groups chainTop;
		Groups chainMips[kMaxMips - 1];
		Groups inferredMips[kMaxMips - 1];  // from mip 1
		Groups irradiance[kMaxMips - 1];  // from mip 1
		Groups encode[kMaxMips];
		Groups publish[2][kMaxMips];
	};
	static_assert(sizeof(Groups) == 16 && offsetof(FrameLatch, detect) == 32);

	constexpr std::uint32_t GroupsOffset(std::size_t a_fieldOffset, std::uint32_t a_index) { return static_cast<std::uint32_t>(a_fieldOffset + a_index * sizeof(Groups)); }

	constexpr std::uint32_t MipSize(std::uint32_t a_size, std::uint32_t a_mip) { return (std::max)(a_size >> a_mip, 1u); }
	/** @brief BC6H blocks along an edge of a mip. A mip under 4x4 still takes one. */
	constexpr std::uint32_t MipBlocks(std::uint32_t a_size, std::uint32_t a_mip) { return (std::max)(MipSize(a_size, a_mip) / 4, 1u); }
	/** @brief The dispatch of 8x8 groups that covers a_texels on an edge of every face. */
	constexpr Groups FaceGroups(std::uint32_t a_texels) { return { (a_texels + 7) / 8, (a_texels + 7) / 8, kFaces, 0 }; }

	using Program = RenderGraph::Programs::Compute;

	struct Programs
	{
		// The faked reflections are detected with the environment's program.
		std::array<Program, 2> detect;
		std::array<Program, kVariants> update, infer;
		Program irradiance, encode, publish, mips;

		bool All(bool (*a_test)(const Program&)) const
		{
			return std::ranges::all_of(detect, a_test) && std::ranges::all_of(update, a_test) && std::ranges::all_of(infer, a_test) &&
			       a_test(irradiance) && a_test(encode) && a_test(publish) && a_test(mips);
		}
	};

	template <class Block>
	Program QueueProgram(const char* a_source, bool a_reverseZ, const wchar_t* a_define = nullptr)
	{
		ComputeProgram::Desc desc{ .source = a_source, .constantWords = ShaderBindings::Words<Block>(), .commonDefines = false };
		// The defines every compute shader of CSX gets.
		desc.defines.push_back({ L"VR", L"" });
		desc.defines.push_back({ L"COMPUTESHADER", L"" });
		if (a_reverseZ)
			desc.defines.push_back({ L"REVERSE_Z", L"1" });
		if (a_define)
			desc.defines.push_back({ a_define, L"" });
		return RenderGraph::Programs::Queue("Dynamic Cubemaps", std::move(desc));
	}

	/** @brief The permutations of DynamicCubemaps' GetComputeShader functions, and ORGModuleServices' mip program for arrays and cubes. */
	std::shared_ptr<const Programs> QueuePrograms(bool a_reverseZ)
	{
		auto programs = std::make_shared<Programs>();
		programs->detect[kBase] = QueueProgram<CaptureBlock>(kDetectShader, a_reverseZ);
		programs->detect[kReflections] = QueueProgram<CaptureBlock>(kDetectShader, a_reverseZ, L"REFLECTIONS");
		constexpr std::array<const wchar_t*, kVariants> kDefines{ nullptr, L"REFLECTIONS", L"FAKEREFLECTIONS" };
		for (std::uint32_t variant = 0; variant < kVariants; ++variant) {
			programs->update[variant] = QueueProgram<CaptureBlock>(kUpdateShader, a_reverseZ, kDefines[variant]);
			programs->infer[variant] = QueueProgram<InferBlock>(kInferShader, a_reverseZ, kDefines[variant]);
		}
		programs->irradiance = QueueProgram<IrradianceBlock>(kIrradianceShader, a_reverseZ);
		programs->encode = QueueProgram<EncodeBlock>(kEncodeShader, a_reverseZ);
		programs->publish = QueueProgram<PublishBlock>(kPublishShader, a_reverseZ);
		programs->mips = RenderGraph::Programs::Queue("Dynamic Cubemaps", ComputeProgram::GenerateMips(true));
		return programs;
	}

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

	Word Literal(std::uint32_t a_value) { return { Word::Kind::Literal, a_value }; }
	Word View(std::uint32_t a_index) { return { Word::Kind::View, a_index }; }
	Word Shared() { return { Word::Kind::Shared, 0 }; }
	Word LatchAt(std::uint32_t a_offset) { return { Word::Kind::Latch, a_offset }; }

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

	/** @brief The D3D11 textures the passes are made for. A change registers the passes again. */
	struct Inputs
	{
		struct Cubemap
		{
			winrt::com_ptr<ID3D11Texture2D> capture, raw, position, published, publishedBC6H;
			bool operator==(const Cubemap&) const = default;
		};
		std::array<Cubemap, 2> cubemaps;
		winrt::com_ptr<ID3D11Texture2D> inferred, filtered, engineReflections, defaultCubemap, depth, scene;
		DXGI_FORMAT engineReflectionsFormat = DXGI_FORMAT_UNKNOWN, defaultCubemapFormat = DXGI_FORMAT_UNKNOWN, sceneFormat = DXGI_FORMAT_UNKNOWN;

		bool operator==(const Inputs&) const = default;

		bool Complete() const
		{
			return std::ranges::all_of(cubemaps, [](const Cubemap& a_cubemap) {
				return a_cubemap.capture && a_cubemap.raw && a_cubemap.position && a_cubemap.published && a_cubemap.publishedBC6H;
			}) && inferred && filtered && engineReflections && defaultCubemap && depth && scene;
		}
	};

	/** @brief What the graph owns of the feature. Kept while the inputs change. */
	struct Owned
	{
		std::uint32_t size = 0, mips = 0;
		std::shared_ptr<org::Buffer> lightingState;
		/** @brief One uint4 per BC6H block, a texture per mip. */
		std::vector<std::shared_ptr<org::PixelBuffer>> blocks;
		/** @brief The inferred cubemap in half floats, for its mips. */
		std::shared_ptr<org::PixelBuffer> inferredChain;
		std::shared_ptr<org::LatchBlock> latch;
		std::shared_ptr<RenderGraph::RunGate> copyGate;
	};

	/** @brief The passes' objects. Immutable. */
	struct Spec
	{
		struct Cubemap
		{
			std::shared_ptr<org::ExternalTextureResource> capture, raw, position, published, publishedBC6H;
		};
		std::shared_ptr<const Programs> programs;
		std::shared_ptr<const Owned> owned;
		org::OwnedDescriptorBinding sampler;
		std::array<Cubemap, 2> cubemaps;
		std::shared_ptr<org::ExternalTextureResource> inferred, filtered, engineReflections, defaultCubemap, depth, scene;
		/** @brief Every resource with its name on the graph. */
		struct NamedResource
		{
			std::string name;
			std::shared_ptr<org::Resource> resource;
			/** @brief The only task that uses it. None: every graph may. */
			std::optional<Task> task;
		};
		std::vector<NamedResource> resources;

		std::shared_ptr<Plan> MakePlan(std::optional<RenderGraphRuntime::Segment> a_shared = {}) const
		{
			auto plan = std::make_shared<Plan>();
			plan->latch = owned->latch;
			plan->shared = a_shared;
			return plan;
		}

		std::shared_ptr<const Plan> CapturePlan() const
		{
			auto plan = MakePlan(SegmentOf(Task::Capture));
			for (const auto& cubemap : cubemaps)
				for (const auto& texture : { cubemap.capture, cubemap.raw, cubemap.position })
					plan->uses.push_back({ texture, true, { { kUavArray, 0 } } });
			plan->uses.push_back({ owned->lightingState, true });
			plan->uses.push_back({ depth, false });
			plan->uses.push_back({ scene, false });
			for (std::uint32_t variant = 0; variant < kVariants; ++variant) {
				const std::uint32_t first = variant == kBase ? 0u : 3u;
				const std::vector<Word> block{ Shared(), View(first), View(first + 1), View(first + 2), View(6), View(7), View(8), LatchAt(offsetof(FrameLatch, capture)) };
				// Detection writes the lighting state the capture reads, and the capture writes what the next detection reads.
				plan->dispatches.push_back({ programs->detect[variant == kReflections ? kReflections : kBase].Get(), block, GroupsOffset(offsetof(FrameLatch, detect), variant), variant != kBase });
				plan->dispatches.push_back({ programs->update[variant].Get(), block, GroupsOffset(offsetof(FrameLatch, update), variant), true });
			}
			return plan;
		}

		std::shared_ptr<const Plan> InferPlan() const
		{
			auto plan = MakePlan(SegmentOf(Task::Infer));
			// Cube views of every mip.
			for (const auto& texture : { cubemaps[0].capture, cubemaps[1].capture, engineReflections, defaultCubemap })
				plan->uses.push_back({ texture, false });
			plan->uses.push_back({ inferred, true, { { kUavArray, 0 } } });
			for (std::uint32_t variant = 0; variant < kVariants; ++variant) {
				const std::vector<Word> block{ Shared(), View(variant == kBase ? 0u : 1u), View(2), View(3), View(4), Literal(sampler.Index()) };
				plan->dispatches.push_back({ programs->infer[variant].Get(), block, GroupsOffset(offsetof(FrameLatch, infer), variant), variant != kBase });
			}
			return plan;
		}

		std::shared_ptr<const Plan> IrradiancePlan() const
		{
			auto plan = MakePlan(SegmentOf(Task::Irradiance));
			plan->uses.push_back({ inferred, false });
			Use output{ filtered, true, {} };
			for (std::uint32_t mip = 1; mip < owned->mips; ++mip)
				output.views.push_back({ kUavArray, mip });
			plan->uses.push_back(std::move(output));
			// SetupCapturePublicationResources's roughness.
			const float deltaRoughness = 1.0f / static_cast<float>(owned->mips - 1);
			for (std::uint32_t mip = 1; mip < owned->mips; ++mip) {
				const float roughness = static_cast<float>(mip) * deltaRoughness;
				const std::vector<Word> block{ Shared(), View(0), View(mip), Literal(sampler.Index()), Literal(0), Literal(std::bit_cast<std::uint32_t>(roughness)) };
				plan->dispatches.push_back({ programs->irradiance.Get(), block, GroupsOffset(offsetof(FrameLatch, irradiance), mip - 1), false });
			}
			return plan;
		}

		std::shared_ptr<const Plan> EncodePlan() const
		{
			auto plan = MakePlan();
			// The shader loads the mip itself.
			plan->uses.push_back({ filtered, false, { { kSrvArray, 0 } } });
			for (const auto& texture : owned->blocks)
				plan->uses.push_back({ texture, true, { { kUavArray, 0 } } });
			for (std::uint32_t mip = 0; mip < owned->mips; ++mip) {
				const std::uint32_t blocks = MipBlocks(owned->size, mip);
				const std::vector<Word> block{ View(0), View(1 + mip), Literal(0), Literal(0), Literal(blocks), Literal(blocks), Literal(mip), Literal(0) };
				plan->dispatches.push_back({ programs->encode.Get(), block, GroupsOffset(offsetof(FrameLatch, encode), mip), false });
			}
			return plan;
		}

		/** @brief The D3D11 path's CopyResource. */
		std::shared_ptr<const Plan> PublishPlan() const
		{
			auto plan = MakePlan();
			const auto useMips = [&](const std::shared_ptr<org::ExternalTextureResource>& a_texture, bool a_write) {
				Use use{ a_texture, a_write, {} };
				for (std::uint32_t mip = 0; mip < owned->mips; ++mip)
					use.views.push_back({ a_write ? kUavArray : kSrvArray, mip });
				plan->uses.push_back(std::move(use));
			};
			useMips(filtered, false);
			for (const auto& cubemap : cubemaps)
				useMips(cubemap.published, true);
			for (std::uint32_t cubemap = 0; cubemap < 2; ++cubemap)
				for (std::uint32_t mip = 0; mip < owned->mips; ++mip)
					plan->dispatches.push_back({ programs->publish.Get(), { View(mip), View((1 + cubemap) * owned->mips + mip) },
						GroupsOffset(offsetof(FrameLatch, publish), cubemap * kMaxMips + mip), false });
			return plan;
		}

		std::shared_ptr<const CopyPlan> FilteredMipZeroPlan() const
		{
			auto plan = std::make_shared<CopyPlan>(CopyPlan{ .sources = { inferred }, .target = filtered, .gate = owned->copyGate, .entry = kFilteredMipZeroEntry });
			for (std::uint32_t face = 0; face < kFaces; ++face)
				plan->regions.push_back({ 0, 0, face });
			return plan;
		}

		/**
		 * @brief The inferred cubemap's mips are made in half floats and stored once. CS makes them in the R11G11B10 cubemap itself, where
		 * every mip cuts off what the last one kept: the smallest come out up to 2 % darker, and 5 % in blue, than D3D11's GenerateMips
		 * on DXVK, which reduces at full precision.
		 */
		std::shared_ptr<const Plan> ChainTopPlan() const
		{
			auto plan = MakePlan();
			// Its mip 0 is the inferred cubemap's by now, and it has a view as an array.
			plan->uses.push_back({ filtered, false, { { kSrvArray, 0 } } });
			plan->uses.push_back({ owned->inferredChain, true, { { kUavArray, 0 } } });
			plan->dispatches.push_back({ programs->publish.Get(), { View(0), View(1) }, GroupsOffset(offsetof(FrameLatch, chainTop), 0), false });
			return plan;
		}

		std::shared_ptr<const Plan> InferredMipsPlan() const
		{
			auto plan = MakePlan();
			Use source{ owned->inferredChain, false, {} }, target{ inferred, true, {} };
			for (std::uint32_t mip = 1; mip < owned->mips; ++mip) {
				source.views.push_back({ kSrvArray, mip });
				target.views.push_back({ kUavArray, mip });
				plan->dispatches.push_back({ programs->publish.Get(), { View(mip - 1), View(owned->mips - 1 + mip - 1) }, GroupsOffset(offsetof(FrameLatch, inferredMips), mip - 1), false });
			}
			plan->uses.push_back(std::move(source));
			plan->uses.push_back(std::move(target));
			return plan;
		}

		/** @brief Each uint4 texel holds one BC6H block. */
		std::shared_ptr<const CopyPlan> BC6HPlan(std::uint32_t a_cubemap) const
		{
			auto plan = std::make_shared<CopyPlan>(CopyPlan{ .sources = { owned->blocks.begin(), owned->blocks.end() }, .target = cubemaps[a_cubemap].publishedBC6H,
				.gate = owned->copyGate, .entry = kBC6HEntry + a_cubemap });
			for (std::uint32_t mip = 0; mip < owned->mips; ++mip)
				for (std::uint32_t face = 0; face < kFaces; ++face)
					plan->regions.push_back({ mip, mip, face });
			return plan;
		}

		std::shared_ptr<org::RenderPass> MipsPass(const std::shared_ptr<org::Resource>& a_texture, std::uint32_t a_offset) const
		{
			return org::services::MakeGenerateMipsPass({ programs->mips.Get(), true }, a_texture, { owned->latch, a_offset });
		}
	};

	class Extension final : public org::RenderGraph::IRenderGraphExtension
	{
	public:
		Extension(std::shared_ptr<const Spec> a_spec, Task a_task) :
			spec(std::move(a_spec)), task(a_task) {}

		void PrepareForBuild(org::RenderGraph& a_graph) override
		{
			if (ReadsSharedConstants(task))
				SharedConstants::Register(a_graph, SegmentOf(task));
			for (const auto& [name, resource, owner] : spec->resources)
				if (!owner || owner == task)
					a_graph.RegisterResource(org::ResourceIdentifier(name), resource);
		}

		void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
		{
			const auto add = [&](const char* a_name, std::shared_ptr<org::RenderPass> a_pass, bool a_recordAtExecution = false) {
				auto desc = org::RenderGraph::ExternalPassDesc::Compute(a_name, std::move(a_pass));
				desc.recordAtExecution = a_recordAtExecution;
				desc.keepOrder = true;
				a_passes.push_back(std::move(desc));
			};
			const auto compute = [&](const char* a_name, std::shared_ptr<const Plan> a_plan) { add(a_name, std::make_shared<GatedComputePass>(std::move(a_plan))); };
			const auto copy = [&](const char* a_name, std::shared_ptr<const CopyPlan> a_plan) { add(a_name, std::make_shared<CopyPass>(std::move(a_plan)), true); };
			if (ReadsSharedConstants(task))
				add("cs.dyncubemaps.shared-constants", SharedConstants::MakeUploadPass(SegmentOf(task)));
			switch (task) {
			case Task::Capture:
				compute("cs.dyncubemaps.capture", spec->CapturePlan());
				break;
			case Task::Infer:
				add("cs.dyncubemaps.capture-mips", spec->MipsPass(spec->cubemaps[0].capture, offsetof(FrameLatch, captureMips[0])));
				add("cs.dyncubemaps.capture-mips-reflections", spec->MipsPass(spec->cubemaps[1].capture, offsetof(FrameLatch, captureMips[1])));
				compute("cs.dyncubemaps.infer", spec->InferPlan());
				break;
			case Task::Irradiance:
				copy("cs.dyncubemaps.filtered-mip0", spec->FilteredMipZeroPlan());
				compute("cs.dyncubemaps.inferred-chain", spec->ChainTopPlan());
				add("cs.dyncubemaps.inferred-chain-mips", spec->MipsPass(spec->owned->inferredChain, offsetof(FrameLatch, chainMips)));
				compute("cs.dyncubemaps.inferred-mips", spec->InferredMipsPlan());
				compute("cs.dyncubemaps.irradiance", spec->IrradiancePlan());
				break;
			case Task::Compress:
				compute("cs.dyncubemaps.encode", spec->EncodePlan());
				copy("cs.dyncubemaps.bc6h", spec->BC6HPlan(0));
				copy("cs.dyncubemaps.bc6h-reflections", spec->BC6HPlan(1));
				compute("cs.dyncubemaps.publish", spec->PublishPlan());
				break;
			}
		}

	private:
		std::shared_ptr<const Spec> spec;
		Task task;
	};

	winrt::com_ptr<ID3D11Texture2D> TextureOf(ID3D11ShaderResourceView* a_view, DXGI_FORMAT* a_format = nullptr)
	{
		if (!a_view)
			return nullptr;
		if (a_format) {
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			a_view->GetDesc(&desc);
			*a_format = desc.Format;
		}
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		return resource.try_as<ID3D11Texture2D>();
	}

	winrt::com_ptr<ID3D11Texture2D> Keep(ID3D11Texture2D* a_texture)
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		texture.copy_from(a_texture);
		return texture;
	}

	std::shared_ptr<const Owned> MakeOwned(std::uint32_t a_size, std::uint32_t a_mips)
	{
		auto owned = std::make_shared<Owned>();
		owned->size = a_size;
		owned->mips = a_mips;
		owned->lightingState = org::Buffer::CreateUnmaterializedStructuredBuffer(rhi::ContentLifetime::History, 1, 16, true);
		owned->lightingState->SetName("DynamicCubemaps::CaptureLightingState");
		owned->lightingState->Materialize();
		const auto makeFaces = [](std::uint32_t a_edge, std::uint32_t a_levels, rhi::Format a_format, std::string_view a_name) {
			org::TextureDescription desc{};
			desc.contentLifetime = rhi::ContentLifetime::Transient;
			// A texture the graph makes takes an entry per face and mip.
			for (std::uint32_t entry = 0; entry < kFaces * a_levels; ++entry)
				desc.imageDimensions.push_back({ MipSize(a_edge, entry % a_levels), MipSize(a_edge, entry % a_levels) });
			desc.arraySize = kFaces;
			desc.isArray = true;
			desc.channels = 4;
			desc.format = desc.srvFormat = desc.uavFormat = a_format;
			desc.hasSRV = desc.hasUAV = true;
			auto texture = org::PixelBuffer::CreateShared(desc);
			texture->SetName(std::string(a_name));
			return texture;
		};
		for (std::uint32_t mip = 0; mip < a_mips; ++mip)
			owned->blocks.push_back(makeFaces(MipBlocks(a_size, mip), 1, rhi::Format::R32G32B32A32_UInt, fmt::format("DynamicCubemaps::BC6HBlocks mip{}", mip)));
		owned->inferredChain = makeFaces(a_size, a_mips, rhi::Format::R16G16B16A16_Float, "DynamicCubemaps::EnvInferredChain");
		owned->latch = org::LatchBlock::Create("DynamicCubemaps::Latch", static_cast<std::uint32_t>(sizeof(FrameLatch)));
		owned->copyGate = RenderGraph::RunGate::Create("DynamicCubemaps::Copies", kGateEntries);
		return owned->copyGate ? owned : nullptr;
	}
}

struct ORGDynamicCubemaps::Impl
{
	std::shared_ptr<const Programs> programs;
	bool programReverseZ = false;
	bool programsReady = false;
	org::OwnedDescriptorBinding sampler;
	Inputs inputs;
	std::shared_ptr<const Owned> owned;
	// Whether the graph's lighting state has seen a capture of the cubemap. Before that its contents are undefined.
	std::array<bool, 2> lightingStateValid{};
	// Null while the inputs cannot be imported.
	std::shared_ptr<const Spec> current;

	bool ProgramsReady()
	{
		if (!programsReady)
			programsReady = programs->All([](const Program& a_program) { return a_program.Ready(); });
		return programsReady;
	}

	/** @brief Puts the passes for the inputs on the graph in place of the current ones. */
	void Register()
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (current) {
			for (const auto task : kTasks)
				runtime.Host()->RemoveExtension(ClientIdOf(task));
			runtime.ReleaseAfterGpu(std::exchange(current, nullptr));
		}
		D3D11_TEXTURE2D_DESC shape{};
		inputs.filtered->GetDesc(&shape);
		if (shape.Width != shape.Height || shape.ArraySize != kFaces || shape.MipLevels < 2 || shape.MipLevels > kMaxMips) {
			logger::warn("[ORG] Dynamic Cubemaps: no passes for {}x{} cubemaps with {} mips; the update stays on D3D11", shape.Width, shape.Height, shape.MipLevels);
			return;
		}
		if (!owned || owned->size != shape.Width || owned->mips != shape.MipLevels) {
			if (owned)
				runtime.ReleaseAfterGpu(std::exchange(owned, nullptr));
			owned = MakeOwned(shape.Width, shape.MipLevels);
			lightingStateValid = {};
			if (!owned)
				return;
		}

		auto spec = std::make_shared<Spec>();
		spec->programs = programs;
		spec->owned = owned;
		spec->sampler = sampler;
		bool complete = true;
		const auto keep = [&](std::string a_name, std::shared_ptr<org::ExternalTextureResource> a_texture) {
			if (!a_texture) {
				logger::warn("[ORG] Dynamic Cubemaps: {} could not be put on the graph; the update stays on D3D11", a_name);
				complete = false;
			}
			spec->resources.push_back({ std::move(a_name), a_texture, std::nullopt });
			return a_texture;
		};
		const auto import = [&](const auto& a_texture, rhi::Format a_format, bool a_unorderedAccess, const std::string& a_name) {
			return keep(a_name, RenderGraph::ImportD3D11Texture(a_texture.get(), a_format, 4, a_unorderedAccess, a_name.c_str()));
		};
		for (std::uint32_t i = 0; i < 2; ++i) {
			const auto& from = inputs.cubemaps[i];
			auto& to = spec->cubemaps[i];
			const std::string suffix = i ? "Reflections" : "";
			to.capture = import(from.capture, rhi::Format::R16G16B16A16_Float, true, "DynamicCubemaps::Capture" + suffix);
			to.raw = import(from.raw, rhi::Format::R16G16B16A16_Float, true, "DynamicCubemaps::CaptureRaw" + suffix);
			to.position = import(from.position, rhi::Format::R16G16B16A16_Float, true, "DynamicCubemaps::CapturePosition" + suffix);
			to.published = import(from.published, rhi::Format::R11G11B10_Float, true, "DynamicCubemaps::Env" + suffix);
			to.publishedBC6H = import(from.publishedBC6H, rhi::Format::BC6H_UF16, false, "DynamicCubemaps::EnvBC6H" + suffix);
		}
		spec->inferred = import(inputs.inferred, rhi::Format::R11G11B10_Float, true, "DynamicCubemaps::EnvInferred");
		spec->filtered = keep("DynamicCubemaps::EnvFiltered",
			RenderGraph::ImportD3D11CubeFaces(inputs.filtered.get(), rhi::Format::R11G11B10_Float, 4, true, "DynamicCubemaps::EnvFiltered"));
		spec->engineReflections = import(inputs.engineReflections, rhi::helpers::ToRHI(inputs.engineReflectionsFormat), false, "DynamicCubemaps::EngineReflections");
		spec->defaultCubemap = import(inputs.defaultCubemap, rhi::helpers::ToRHI(inputs.defaultCubemapFormat), false, "DynamicCubemaps::DefaultCubemap");
		spec->scene = import(inputs.scene, rhi::helpers::ToRHI(inputs.sceneFormat), false, "DynamicCubemaps::Scene");
		spec->depth = keep("DynamicCubemaps::Depth", RenderGraph::ImportD3D11Depth(inputs.depth.get(), "DynamicCubemaps::Depth"));
		if (!complete)
			return;
		spec->resources.push_back({ "DynamicCubemaps::CaptureLightingState", owned->lightingState, Task::Capture });
		for (std::uint32_t mip = 0; mip < owned->mips; ++mip)
			spec->resources.push_back({ fmt::format("DynamicCubemaps::BC6HBlocks mip{}", mip), owned->blocks[mip], Task::Compress });
		spec->resources.push_back({ "DynamicCubemaps::EnvInferredChain", owned->inferredChain, Task::Irradiance });

		for (const auto task : kTasks)
			runtime.Host()->AddExtension(ClientIdOf(task), [weak = std::weak_ptr<const Spec>(spec), task] { return std::make_unique<Extension>(weak.lock(), task); },
				{ static_cast<std::uint32_t>(SegmentOf(task)) });
		current = std::move(spec);
		logger::info("[ORG] Dynamic Cubemaps: the update is on the graph ({}x{}, {} mips)", owned->size, owned->size, owned->mips);
	}

	/** @brief Writes the task's group counts and capture constants, and opens the copies it needs. */
	void Commit(const Step& a_step) const
	{
		const auto& [size, mips, lightingState, blocks, inferredChain, latch, copyGate] = *owned;
		const std::uint32_t cubemap = a_step.reflections ? 1 : 0;
		const Variant variant = !a_step.reflections ? kBase : (a_step.fakeReflections ? kFake : kReflections);
		const auto run = RenderGraph::RunGate::Current();
		FrameLatch data{};
		copyGate->Close(run);
		switch (a_step.task) {
		case Task::Capture:
			data.capture = a_step.constants;
			if (!lightingStateValid[cubemap])
				data.capture.resetCapture = 1;
			data.detect[variant] = { 1, 1, 1, 0 };
			data.update[variant] = FaceGroups(size);
			break;
		case Task::Infer:
			std::ranges::copy(org::services::PlanGenerateMipsGroups(size, size, mips, kFaces), std::begin(data.captureMips[cubemap]));
			data.infer[variant] = FaceGroups(size);
			break;
		case Task::Irradiance:
			copyGate->OpenDispatch(kFilteredMipZeroEntry, 1);
			std::ranges::copy(org::services::PlanGenerateMipsGroups(size, size, mips, kFaces), std::begin(data.chainMips));
			data.chainTop = FaceGroups(size);
			for (std::uint32_t mip = 1; mip < mips; ++mip)
				data.inferredMips[mip - 1] = data.irradiance[mip - 1] = FaceGroups(MipSize(size, mip));
			break;
		case Task::Compress:
			for (std::uint32_t mip = 0; mip < mips; ++mip) {
				data.encode[mip] = FaceGroups(MipBlocks(size, mip));
				data.publish[cubemap][mip] = FaceGroups(MipSize(size, mip));
			}
			copyGate->OpenDispatch(kBC6HEntry + cubemap, 1);
			break;
		}
		latch->WriteValue(run, 0, data);
	}
};

ORGDynamicCubemaps::ORGDynamicCubemaps() = default;
ORGDynamicCubemaps::~ORGDynamicCubemaps() = default;

ORGDynamicCubemaps& ORGDynamicCubemaps::Get()
{
	// Never destroyed: its pipelines belong to DXVK's device, which may be gone at process exit.
	static auto* cubemaps = new ORGDynamicCubemaps();
	return *cubemaps;
}

void ORGDynamicCubemaps::Setup()
{
	auto& runtime = RenderGraphRuntime::Get();
	if (impl || !runtime.IsActive())
		return;
	auto state = std::make_unique<Impl>();
	state->programReverseZ = globals::features::reverseZ.IsActive();
	state->programs = QueuePrograms(state->programReverseZ);
	// DynamicCubemaps::computeSampler.
	state->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearWrap);
	const bool queued = state->programs->All([](const Program& a_program) { return static_cast<bool>(a_program); });
	if (!queued || !state->sampler) {
		logger::warn("[ORG] Dynamic Cubemaps stay on D3D11: {}", queued ? "their sampler could not be made" : "the graph has no shader compiler");
		return;
	}
	impl = std::move(state);
	runtime.ReleaseAtShutdown([this] { impl.reset(); });
}

bool ORGDynamicCubemaps::Run(const Textures& a_textures, const Step& a_step)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!impl || !runtime.IsActive() || !SharedConstants::Ready() || !impl->ProgramsReady() ||
		impl->programReverseZ != globals::features::reverseZ.IsActive())
		return false;
	Inputs inputs;
	for (std::uint32_t i = 0; i < 2; ++i) {
		const auto& from = a_textures.cubemaps[i];
		inputs.cubemaps[i] = { Keep(from.capture), Keep(from.raw), Keep(from.position), Keep(from.published), Keep(from.publishedBC6H) };
	}
	inputs.inferred = Keep(a_textures.inferred);
	inputs.filtered = Keep(a_textures.filtered);
	inputs.engineReflections = TextureOf(a_textures.engineReflections, &inputs.engineReflectionsFormat);
	inputs.defaultCubemap = TextureOf(a_textures.defaultCubemap, &inputs.defaultCubemapFormat);
	if (a_step.task == Task::Capture) {
		inputs.depth = TextureOf(a_step.depth);
		inputs.scene = TextureOf(a_step.scene, &inputs.sceneFormat);
	} else {
		// The other tasks do not read the scene, so the last capture's stays bound.
		inputs.depth = impl->inputs.depth;
		inputs.scene = impl->inputs.scene;
		inputs.sceneFormat = impl->inputs.sceneFormat;
	}
	if (!inputs.Complete())
		return false;
	try {
		if (inputs != impl->inputs) {
			impl->inputs = std::move(inputs);
			impl->Register();
		}
	} catch (const std::exception& e) {
		logger::error("[ORG] Dynamic Cubemaps: {}", e.what());
		return false;
	}
	if (!impl->current)
		return false;
	const bool ran = runtime.ExecuteEpoch(SegmentOf(a_step.task), [&](org::RenderGraph&) {
		if (ReadsSharedConstants(a_step.task))
			SharedConstants::Commit(SegmentOf(a_step.task));
		impl->Commit(a_step);
	});
	if (ran && a_step.task == Task::Capture)
		impl->lightingStateValid[a_step.reflections ? 1 : 0] = true;
	return ran;
}
#else
#	include "Features/DynamicCubemaps/ORGDynamicCubemaps.h"

struct ORGDynamicCubemaps::Impl
{
};
ORGDynamicCubemaps::ORGDynamicCubemaps() = default;
ORGDynamicCubemaps::~ORGDynamicCubemaps() = default;
ORGDynamicCubemaps& ORGDynamicCubemaps::Get()
{
	static ORGDynamicCubemaps cubemaps;
	return cubemaps;
}
void ORGDynamicCubemaps::Setup() {}
bool ORGDynamicCubemaps::Run(const Textures&, const Step&) { return false; }
#endif
