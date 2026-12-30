#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/ScreenSpaceGI/ORGScreenSpaceGI.h"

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

#	include <OpenRenderGraph/GraphHost.h>
#	include <OpenRenderGraph/OpenRenderGraph.h>
#	include <Render/LatchBlock.h>
#	include <Render/OwnedDescriptorBinding.h>
#	include <Render/PassBuilders.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <RenderPasses/Base/TypedRenderGraphPass.h>
#	include <Resources/ExternalTextureResource.h>
#	include <rhi_helpers.h>

#	include <list>
#	include <optional>

namespace
{
	constexpr const char* kClientId = "cs.ssgi";
	constexpr auto kSegment = RenderGraphRuntime::Segment::ScreenSpaceGI;
	constexpr std::uint32_t kMips = 5;
	constexpr std::uint32_t kConstantBytes = 336;
	// The latch holds the frame's constants, then those of the centre rectangle of each eye.
	constexpr std::uint32_t kConstantBlocks = 3;
	constexpr std::size_t kKeptVariants = 8;

	using Variant = ORGScreenSpaceGI::Variant;
	using Stereo = ORGScreenSpaceGI::Stereo;
	using Center = ORGScreenSpaceGI::Center;

	/** @brief In D3D11 order. Also each step's run gate entry. */
	enum Step : std::uint32_t
	{
		kPrefilterDepths,
		kRadianceDisocc,
		kPrefilterRadiance,
		kPrefilterNormal,
		kGi,
		kReproject,
		kBlur,
		kStereoSync,
		kUpsample,
		kCenterGiLeft,
		kCenterGiRight,
		kCenterBlendLeft,
		kCenterBlendRight,
		kSteps
	};

	constexpr std::uint32_t kCopyGate = kSteps;

	struct StepInfo
	{
		const char* pass;
		const char* source;
	};
	constexpr std::array<StepInfo, kSteps> kStepInfo{ {
		{ "cs.ssgi.prefilter-depths", "ScreenSpaceGI/prefilterDepths.cs.hlsl" },
		{ "cs.ssgi.radiance-disocc", "ScreenSpaceGI/radianceDisocc.cs.hlsl" },
		{ "cs.ssgi.prefilter-radiance", "ScreenSpaceGI/prefilterRadiance.cs.hlsl" },
		{ "cs.ssgi.prefilter-normal", "ScreenSpaceGI/prefilterNormal.cs.hlsl" },
		{ "cs.ssgi.gi", "ScreenSpaceGI/gi.cs.hlsl" },
		{ "cs.ssgi.reproject", "ScreenSpaceGI/reproject.cs.hlsl" },
		{ "cs.ssgi.blur", "ScreenSpaceGI/blur.cs.hlsl" },
		{ "cs.ssgi.stereo-sync", "ScreenSpaceGI/stereoSync.cs.hlsl" },
		{ "cs.ssgi.upsample", "ScreenSpaceGI/upsample.cs.hlsl" },
		{ "cs.ssgi.center-gi-left", "ScreenSpaceGI/gi.cs.hlsl" },
		{ "cs.ssgi.center-gi-right", "ScreenSpaceGI/gi.cs.hlsl" },
		{ "cs.ssgi.center-blend-left", "ScreenSpaceGI/centerBlend.cs.hlsl" },
		{ "cs.ssgi.center-blend-right", "ScreenSpaceGI/centerBlend.cs.hlsl" },
	} };
	constexpr std::uint32_t kMaxViews = 16;

	constexpr bool IsCenterStep(std::uint32_t a_step) { return a_step >= kCenterGiLeft; }

	constexpr std::uint32_t ConstantBlockOf(std::uint32_t a_step)
	{
		return !IsCenterStep(a_step) ? 0 : (a_step == kCenterGiLeft || a_step == kCenterBlendLeft) ? 1 : 2;
	}

	// The start of every step's resource list.
	struct FixedBlock
	{
		SharedConstants::Handles shared;
		ShaderBindings::Latch constants;
		ShaderBindings::Handle pointClamp, linearClamp;
	};
	constexpr std::uint32_t kFixedWords = ShaderBindings::Words<FixedBlock>();
	static_assert(kFixedWords + kMaxViews <= 32, "Vulkan guarantees no more push words");

	/** @brief kAO, kIlY and the others stand for three textures: the caller's pair, then one of ours where a chain needs it. */
	enum Image : std::uint32_t
	{
		kDepth,
		kNormalRoughness,
		kSceneColor,
		kMotionVectors,
		kNoise,
		kWorkingDepth,
		kNormals,
		kUnfilteredRadiance,
		kRadiance,
		kPreviousGeometry,
		kCenterAO,
		kAO,
		kIlY = kAO + 3,
		kIlCoCg = kIlY + 3,
		kSpecular = kIlCoCg + 3,
		kAccumulatedFrames = kSpecular + 3,
		kImages = kAccumulatedFrames + 3
	};
	constexpr std::uint32_t kPairs = (kImages - kAO) / 3;

	struct ImageInfo
	{
		const char* name;
		std::uint16_t channels;
	};
	constexpr std::array<ImageInfo, kImages> kImageInfo{ {
		{ "ScreenSpaceGI::Depth", 1 },
		{ "ScreenSpaceGI::NormalRoughness", 4 },
		{ "ScreenSpaceGI::SceneColor", 4 },
		{ "ScreenSpaceGI::MotionVectors", 2 },
		{ "ScreenSpaceGI::Noise", 2 },
		{ "ScreenSpaceGI::WorkingDepth", 1 },
		{ "ScreenSpaceGI::Normals", 2 },
		{ "ScreenSpaceGI::UnfilteredRadiance", 3 },
		{ "ScreenSpaceGI::Radiance", 3 },
		{ "ScreenSpaceGI::PreviousGeometry", 3 },
		{ "ScreenSpaceGI::CenterAO", 1 },
		{ "ScreenSpaceGI::AO0", 1 },
		{ "ScreenSpaceGI::AO1", 1 },
		{ "ScreenSpaceGI::AO2", 1 },
		{ "ScreenSpaceGI::IlY0", 4 },
		{ "ScreenSpaceGI::IlY1", 4 },
		{ "ScreenSpaceGI::IlY2", 4 },
		{ "ScreenSpaceGI::IlCoCg0", 2 },
		{ "ScreenSpaceGI::IlCoCg1", 2 },
		{ "ScreenSpaceGI::IlCoCg2", 2 },
		{ "ScreenSpaceGI::Specular0", 4 },
		{ "ScreenSpaceGI::Specular1", 4 },
		{ "ScreenSpaceGI::Specular2", 4 },
		{ "ScreenSpaceGI::AccumulatedFrames0", 1 },
		{ "ScreenSpaceGI::AccumulatedFrames1", 1 },
		{ "ScreenSpaceGI::AccumulatedFrames2", 1 },
	} };

	struct View
	{
		Image image;
		bool write = false;
		std::uint32_t mip = 0;
	};

	/** @brief A step's shader resources in its list's order. Empty where the variant's shader never reads the entry. */
	using StepViews = std::vector<std::optional<View>>;

	/**
	 * @brief One kind of result on its way through the passes that rewrite it. D3D11 swaps two textures at each pass, so that their roles
	 * change from frame to frame. A recorded pass keeps its textures: the last writer always writes the history, and the ones before it
	 * alternate. Three writers after a read of the history need a third texture.
	 */
	class Chain
	{
	public:
		Chain(Image a_first, std::uint32_t a_history, bool a_readsHistory, int a_writers) :
			first(a_first), history(a_history), current(a_history), readsHistory(a_readsHistory), writers(a_writers) {}

		View Read() const { return { static_cast<Image>(first + current) }; }

		View Write()
		{
			++written;
			current = (writers - written) % 2 == 0 ? history : 1 - history;
			if (written == 1 && readsHistory && current == history)
				current = writers == 1 ? 1 - history : 2;
			return { static_cast<Image>(first + current), true };
		}

		/** @brief A lone writer that reads the history cannot write it, so its result must be copied there. */
		bool EndsOutsideHistory() const { return written != 0 && current != history; }

	private:
		Image first;
		std::uint32_t history, current;
		bool readsHistory;
		int writers, written = 0;
	};

	struct Plan
	{
		std::array<StepViews, kSteps> steps;
		bool copyAccumulatedFrames = false;

		bool Uses(std::uint32_t a_image) const
		{
			if (copyAccumulatedFrames && (a_image == kAccumulatedFrames || a_image == kAccumulatedFrames + 1))
				return true;
			return std::ranges::any_of(steps, [&](const StepViews& a_views) {
				return std::ranges::any_of(a_views, [&](const auto& a_view) { return a_view && a_view->image == a_image; });
			});
		}
	};

	/** @brief Which passes a variant has, and what each reads and writes. A step without views is not part of the variant. */
	Plan MakePlan(const Variant& a_variant)
	{
		Plan plan;
		auto& steps = plan.steps;
		const auto addMips = [](StepViews& a_views, Image a_image, std::uint32_t a_used) {
			for (std::uint32_t mip = 0; mip < kMips; ++mip)
				a_views.push_back(mip < a_used ? std::optional(View{ a_image, true, mip }) : std::nullopt);
		};
		const auto when = [](bool a_condition, View a_view) { return a_condition ? std::optional(a_view) : std::nullopt; };

		steps[kPrefilterDepths] = { View{ kDepth } };
		addMips(steps[kPrefilterDepths], kWorkingDepth, kMips);

		if (a_variant.center != Center::None) {
			const bool blended = a_variant.center == Center::Blended;
			for (const auto step : { kCenterGiLeft, kCenterGiRight }) {
				steps[step].resize(15);
				steps[step][0] = View{ kWorkingDepth };
				steps[step][1] = View{ kNormalRoughness };
				steps[step][3] = View{ kNoise };
				steps[step][10] = View{ blended ? kCenterAO : kAO, true };
			}
			if (blended)
				for (const auto step : { kCenterBlendLeft, kCenterBlendRight })
					steps[step] = { View{ static_cast<Image>(kAO + 1) }, View{ kCenterAO }, View{ kAO, true } };
			return plan;
		}

		const bool light = a_variant.indirectLight, specular = light && a_variant.specular, denoiser = a_variant.denoiser;
		const bool reduced = a_variant.resolutionMode != 0, blur = light && a_variant.blur;
		const std::uint32_t history = ORGScreenSpaceGI::HistoryIndex(a_variant.resolutionMode);
		const int common = 1 + denoiser, stereo = a_variant.stereo != Stereo::None;
		Chain ao(kAO, history, denoiser, common + stereo);
		Chain ilY(kIlY, history, denoiser, common + stereo + blur), ilCoCg(kIlCoCg, history, denoiser, common + stereo + blur);
		Chain giSpecular(kSpecular, history, denoiser, common);
		Chain accumulated(kAccumulatedFrames, 0, denoiser, 1 + blur);

		if (light || denoiser) {
			auto& views = steps[kRadianceDisocc];
			views = { when(light, { kSceneColor }), View{ kWorkingDepth }, when(denoiser, { kPreviousGeometry }), when(denoiser, { kMotionVectors }),
				when(denoiser, accumulated.Read()), when(denoiser, ao.Read()), when(denoiser && light, ilY.Read()), when(denoiser && light, ilCoCg.Read()),
				when(denoiser && specular, giSpecular.Read()), when(light, { kDepth }), when(light, { kUnfilteredRadiance, true }) };
			views.resize(16);
			if (denoiser) {
				views[11] = accumulated.Write();
				views[12] = ao.Write();
				if (light) {
					views[13] = ilY.Write();
					views[14] = ilCoCg.Write();
					// The shader writes it, as zero, without specular light too.
					views[15] = giSpecular.Write();
				}
			}
		}
		if (light) {
			steps[kPrefilterRadiance] = { View{ kUnfilteredRadiance } };
			addMips(steps[kPrefilterRadiance], kRadiance, kMips);
		}
		if (light || reduced) {
			steps[kPrefilterNormal] = { View{ kNormalRoughness } };
			addMips(steps[kPrefilterNormal], kNormals, light ? kMips : 1);
		}
		{
			auto& views = steps[kGi];
			views = { View{ kWorkingDepth }, View{ kNormalRoughness }, when(light, { kRadiance }), View{ kNoise }, when(denoiser, accumulated.Read()),
				when(denoiser, ao.Read()), when(denoiser && light, ilY.Read()), when(denoiser && light, ilCoCg.Read()), when(denoiser && specular, giSpecular.Read()),
				// At full resolution the shader without light takes its normals from the G-buffer.
				when(light || reduced, { kNormals }) };
			views.push_back(ao.Write());
			views.push_back(when(light, light ? ilY.Write() : View{}));
			views.push_back(when(light, light ? ilCoCg.Write() : View{}));
			views.push_back(when(specular, light ? giSpecular.Write() : View{}));
			views.push_back(when(denoiser, { kPreviousGeometry, true }));
		}
		const auto shareBetweenEyes = [&](Step a_step) {
			auto& views = steps[a_step];
			views = { View{ kWorkingDepth }, ao.Read(), when(light, ilY.Read()), when(light, ilCoCg.Read()) };
			views.push_back(ao.Write());
			views.push_back(when(light, light ? ilY.Write() : View{}));
			views.push_back(when(light, light ? ilCoCg.Write() : View{}));
		};
		if (a_variant.stereo == Stereo::Reproject)
			shareBetweenEyes(kReproject);
		if (blur) {
			auto& views = steps[kBlur];
			views = { View{ kWorkingDepth }, View{ kNormalRoughness }, when(denoiser, accumulated.Read()), ilY.Read(), ilCoCg.Read() };
			views.push_back(when(denoiser, denoiser ? accumulated.Write() : View{}));
			views.push_back(ilY.Write());
			views.push_back(ilCoCg.Write());
		}
		if (a_variant.stereo == Stereo::Sync)
			shareBetweenEyes(kStereoSync);
		if (reduced)
			steps[kUpsample] = { View{ kWorkingDepth }, ao.Read(), when(light, ilY.Read()), when(light, ilCoCg.Read()), when(specular, giSpecular.Read()),
				View{ kAO, true }, when(light, { kIlY, true }), when(light, { kIlCoCg, true }), when(specular, { kSpecular, true }) };
		plan.copyAccumulatedFrames = accumulated.EndsOutsideHistory();
		return plan;
	}

	using Defines = decltype(ComputeProgram::Desc::defines);

	/** @brief ScreenSpaceGI::CompileComputeShaders's defines, and the ones every compute shader of CSX gets. */
	Defines DefinesOf(const Variant& a_variant, std::uint32_t a_step, bool a_reverseZ)
	{
		Defines defines{ { L"VR", L"" }, { L"COMPUTESHADER", L"" } };
		const auto add = [&](bool a_condition, const wchar_t* a_name) {
			if (a_condition)
				defines.push_back({ a_name, L"" });
		};
		const bool gi = a_step == kGi, center = IsCenterStep(a_step), reproject = a_variant.stereo == Stereo::Reproject;
		add(a_step == kPrefilterDepths, L"LINEAR_FILTER");
		add(!center && a_variant.resolutionMode == 1, L"HALF_RES");
		add(!center && a_variant.resolutionMode == 2, L"QUARTER_RES");
		add(!center && a_variant.indirectLight, L"GI");
		add(!center && a_variant.indirectLight && a_variant.specular, L"GI_SPECULAR");
		add(a_variant.denoiser && (a_step == kRadianceDisocc || gi || a_step == kBlur), L"TEMPORAL_DENOISER");
		add(a_variant.adaptiveSampling && (gi || a_step == kCenterGiLeft || a_step == kCenterGiRight), L"ADAPTIVE_SAMPLING");
		add(a_step == kCenterGiLeft || a_step == kCenterGiRight, L"CENTER_FULL_PASS");
		add(gi && reproject, L"STEREO_EYE0_ONLY");
		add((gi && reproject) || a_step == kReproject || a_step == kStereoSync, L"FRAMEBUFFER");
		if (a_reverseZ)
			defines.push_back({ L"REVERSE_Z", L"1" });
		return defines;
	}

	struct Programs
	{
		Variant variant;
		bool reverseZ = false;
		Plan plan;
		std::array<RenderGraph::Programs::Compute, kSteps> steps;

		bool Ready() const
		{
			for (std::uint32_t step = 0; step < kSteps; ++step)
				if (!plan.steps[step].empty() && !steps[step].Ready())
					return false;
			return true;
		}
	};

	/** @brief What the passes are made for. A change registers them again. */
	struct Shape
	{
		Variant variant;
		bool reverseZ = false;
		std::array<winrt::com_ptr<ID3D11Texture2D>, kImages> images;
		std::array<DXGI_FORMAT, kImages> formats{};

		bool operator==(const Shape&) const = default;
	};

	/** @brief The passes' objects. Immutable. */
	struct ChainSpec
	{
		std::array<std::shared_ptr<const ComputeProgram>, kSteps> programs;
		Plan plan;
		std::shared_ptr<const org::LatchBlock> latch;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding pointClamp, linearClamp;
		std::array<std::shared_ptr<org::ExternalTextureResource>, kImages> images;
	};

	struct StepBindings
	{
		SharedConstants::Bindings shared;
		std::array<org::DeclaredViewToken, kMaxViews> views;
	};

	struct StepFrame
	{
		std::shared_ptr<const ChainSpec> spec;
		std::uint32_t step = 0;
		bool operator==(const StepFrame&) const = default;
	};

	class StepPass final : public org::TypedRenderGraphPass<StepPass, StepFrame, StepBindings>
	{
	public:
		StepPass(std::shared_ptr<const ChainSpec> a_spec, std::uint32_t a_step) :
			spec(std::move(a_spec)), step(a_step) {}

		StepBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			StepBindings bindings{ .shared = SharedConstants::Declare(a_builder, kSegment) };
			const auto& views = spec->plan.steps[step];
			for (std::size_t i = 0; i < views.size(); ++i) {
				if (!views[i] || views[i]->write)
					continue;
				bindings.views[i] = a_builder.ShaderResource(spec->images[views[i]->image]).View();
			}
			// All mips of a written image are one use. They follow each other in the list.
			for (std::size_t i = 0; i < views.size();) {
				if (!views[i] || !views[i]->write) {
					++i;
					continue;
				}
				std::vector<org::UavView> mips;
				std::size_t end = i;
				for (; end < views.size() && views[end] && views[end]->write && views[end]->image == views[i]->image; ++end)
					mips.push_back({ .mip = views[end]->mip });
				const auto declared = a_builder.UnorderedAccess(spec->images[views[i]->image], std::span<const org::UavView>(mips));
				std::ranges::copy(declared.views, bindings.views.begin() + i);
				i = end;
			}
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, spec.get()); a_out.push_back(step); }

		StepFrame Prepare(const StepBindings&, const org::PassPrepareContext&) const { return { spec, step }; }

		static void Record(const StepBindings& a_bindings, const StepFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& spec = *a_frame.spec;
			const auto& views = spec.plan.steps[a_frame.step];
			const FixedBlock fixed{ SharedConstants::Index(a_recording, a_bindings.shared), ShaderBindings::LatchOf(*spec.latch, a_recording.Run(), ConstantBlockOf(a_frame.step) * kConstantBytes),
				spec.pointClamp.Index(), spec.linearClamp.Index() };
			std::array<std::uint32_t, kFixedWords + kMaxViews> words{};
			std::ranges::copy(ShaderBindings::Data(fixed), words.begin());
			for (std::size_t i = 0; i < views.size(); ++i)
				if (views[i])
					words[kFixedWords + i] = a_recording.Index(a_bindings.views[i]);
			spec.gate->Dispatch(a_recording, *spec.programs[a_frame.step], std::span(words).first(kFixedWords + views.size()), a_frame.step);
		}

	private:
		std::shared_ptr<const ChainSpec> spec;
		std::uint32_t step;
	};

	struct CopyBindings
	{
		org::ResourceBindingToken source, target;
	};

	struct CopyFrame
	{
		std::shared_ptr<const ChainSpec> spec;
		bool operator==(const CopyFrame&) const = default;
	};

	/** @brief Without the blur only one pass writes the accumulated frames, and it reads their history (see Chain). */
	class AccumulatedFramesCopy final : public org::TypedRenderGraphPass<AccumulatedFramesCopy, CopyFrame, CopyBindings>
	{
	public:
		explicit AccumulatedFramesCopy(std::shared_ptr<const ChainSpec> a_spec) :
			spec(std::move(a_spec)) {}

		CopyBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			CopyBindings bindings;
			bindings.source = a_builder.CopySource(spec->images[kAccumulatedFrames + 1]);
			bindings.target = a_builder.CopyDestination(spec->images[kAccumulatedFrames]);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, spec.get()); }

		CopyFrame Prepare(const CopyBindings&, const org::PassPrepareContext&) const { return { spec }; }

		static bool SkipsAtExecution(const CopyBindings&, const CopyFrame& a_frame, const org::PassRecordContext& a_recording)
		{
			return !a_frame.spec->gate->IsOpen(a_recording.Run(), kCopyGate);
		}

		static void Record(const CopyBindings& a_bindings, const CopyFrame&, org::PassRecordContext& a_recording)
		{
			a_recording.Commands().CopyTextureRegion({ .texture = a_recording.Resolve(a_bindings.target).GetHandle(), .mip = 0, .arraySlice = 0 },
				{ .texture = a_recording.Resolve(a_bindings.source).GetHandle(), .mip = 0, .arraySlice = 0 });
		}

	private:
		std::shared_ptr<const ChainSpec> spec;
	};

	class Extension final : public org::RenderGraph::IRenderGraphExtension
	{
	public:
		explicit Extension(std::shared_ptr<const ChainSpec> a_spec) :
			spec(std::move(a_spec)) {}

		void PrepareForBuild(org::RenderGraph& a_graph) override
		{
			SharedConstants::Register(a_graph, kSegment);
			for (std::uint32_t i = 0; i < kImages; ++i)
				if (spec->images[i])
					a_graph.RegisterResource(org::ResourceIdentifier(kImageInfo[i].name), spec->images[i]);
		}

		void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
		{
			const auto add = [&](const char* a_name, std::shared_ptr<org::RenderPass> a_pass) {
				auto pass = org::RenderGraph::ExternalPassDesc::Compute(a_name, std::move(a_pass));
				pass.keepOrder = true;
				a_passes.push_back(std::move(pass));
			};
			add("cs.ssgi.shared-constants", SharedConstants::MakeUploadPass(kSegment));
			for (std::uint32_t step = 0; step < kSteps; ++step)
				if (spec->programs[step])
					add(kStepInfo[step].pass, std::make_shared<StepPass>(spec, step));
			if (spec->plan.copyAccumulatedFrames)
				add("cs.ssgi.keep-accumulated-frames", std::make_shared<AccumulatedFramesCopy>(spec));
		}

	private:
		std::shared_ptr<const ChainSpec> spec;
	};

	winrt::com_ptr<ID3D11Texture2D> TextureOf(ID3D11ShaderResourceView* a_view)
	{
		if (!a_view)
			return nullptr;
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		return resource.try_as<ID3D11Texture2D>();
	}

	winrt::com_ptr<ID3D11Texture2D> Keep(ID3D11Texture2D* a_texture)
	{
		winrt::com_ptr<ID3D11Texture2D> kept;
		kept.copy_from(a_texture);
		return kept;
	}

	std::shared_ptr<org::ExternalTextureResource> Import(const Shape& a_shape, std::uint32_t a_image)
	{
		auto* texture = a_shape.images[a_image].get();
		const auto [name, channels] = kImageInfo[a_image];
		if (a_image == kDepth)
			if (auto depth = RenderGraph::ImportD3D11Depth(texture, name))
				return depth;
		// Terrain Blending's blended depth is a colour texture.
		return RenderGraph::ImportD3D11Texture(texture, rhi::helpers::ToRHI(a_shape.formats[a_image]), channels, a_image >= kWorkingDepth, name);
	}
}

struct ORGScreenSpaceGI::Impl
{
	// The last used comes first.
	std::list<Programs> programs;
	org::OwnedDescriptorBinding pointClamp, linearClamp;
	Shape shape;
	/** @brief The third texture of a chain that needs one (see Chain), like the caller's pair. */
	std::array<winrt::com_ptr<ID3D11Texture2D>, kPairs> thirdTextures;
	// Null while the shape's textures cannot be imported.
	std::shared_ptr<const ChainSpec> current;

	const Programs& ProgramsFor(const Variant& a_variant)
	{
		const bool reverseZ = globals::features::reverseZ.IsActive();
		if (const auto found = std::ranges::find_if(programs, [&](const Programs& a_programs) { return a_programs.variant == a_variant && a_programs.reverseZ == reverseZ; });
			found != programs.end()) {
			programs.splice(programs.begin(), programs, found);
			return programs.front();
		}
		auto& made = programs.emplace_front(Programs{ .variant = a_variant, .reverseZ = reverseZ });
		made.plan = MakePlan(a_variant);
		if (programs.size() > kKeptVariants)
			programs.pop_back();
		for (std::uint32_t step = 0; step < kSteps; ++step) {
			if (made.plan.steps[step].empty())
				continue;
			ComputeProgram::Desc desc{ .source = kStepInfo[step].source, .constantWords = kFixedWords + static_cast<std::uint32_t>(made.plan.steps[step].size()),
				.commonDefines = false };
			desc.defines = DefinesOf(a_variant, step, reverseZ);
			made.steps[step] = RenderGraph::Programs::Queue("Screen Space GI", std::move(desc));
		}
		return made;
	}

	winrt::com_ptr<ID3D11Texture2D> ThirdTexture(std::uint32_t a_pair, ID3D11Texture2D* a_like)
	{
		auto& texture = thirdTextures[a_pair];
		if (!a_like)
			return nullptr;
		D3D11_TEXTURE2D_DESC wanted{}, current{};
		a_like->GetDesc(&wanted);
		if (texture)
			texture->GetDesc(&current);
		if (!texture || current.Width != wanted.Width || current.Height != wanted.Height || current.Format != wanted.Format) {
			texture = nullptr;
			if (FAILED(globals::d3d::device->CreateTexture2D(&wanted, nullptr, texture.put())))
				return nullptr;
		}
		return texture;
	}

	/** @brief Puts the passes for the shape on the graph in place of the current ones. */
	void Register(const Programs& a_programs)
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (current) {
			runtime.Host()->RemoveExtension(kClientId);
			runtime.ReleaseAfterGpu(std::exchange(current, nullptr));
		}
		auto spec = std::make_shared<ChainSpec>();
		spec->plan = a_programs.plan;
		for (std::uint32_t step = 0; step < kSteps; ++step)
			if (!spec->plan.steps[step].empty())
				spec->programs[step] = a_programs.steps[step].Get();
		spec->latch = org::LatchBlock::Create("ScreenSpaceGI::ConstantsLatch", kConstantBytes * kConstantBlocks);
		spec->gate = RenderGraph::RunGate::Create("ScreenSpaceGI::ChainGate", kSteps + 1);
		spec->pointClamp = pointClamp;
		spec->linearClamp = linearClamp;
		if (!spec->gate)
			return;
		for (std::uint32_t i = 0; i < kImages; ++i) {
			if (!shape.images[i])
				continue;
			spec->images[i] = Import(shape, i);
			if (!spec->images[i]) {
				logger::warn("[ORG] Screen Space GI: {} could not be put on the graph; the effect stays on D3D11", kImageInfo[i].name);
				return;
			}
		}
		runtime.Host()->AddExtension(kClientId, [weak = std::weak_ptr<const ChainSpec>(spec)] { return std::make_unique<Extension>(weak.lock()); },
			{ static_cast<std::uint32_t>(kSegment) });
		current = std::move(spec);
		D3D11_TEXTURE2D_DESC desc{};
		shape.images[kWorkingDepth]->GetDesc(&desc);
		constexpr std::array<const char*, 3> modes{ "full", "half", "quarter" };
		constexpr std::array<const char*, 3> stereoModes{ "", ", eyes reprojected", ", eyes synchronised" };
		constexpr std::array<const char*, 3> centers{ "", ", centre only", ", centre blended" };
		const auto& variant = shape.variant;
		logger::info("[ORG] Screen Space GI: the passes are on the graph ({}x{}, {} resolution{}{}{}{}{}{})", desc.Width, desc.Height, modes[variant.resolutionMode],
			variant.indirectLight ? ", indirect light" : "", variant.specular ? ", specular" : "", variant.denoiser ? ", denoiser" : "", variant.blur ? ", blur" : "",
			stereoModes[static_cast<std::size_t>(variant.stereo)], centers[static_cast<std::size_t>(variant.center)]);
	}
};

ORGScreenSpaceGI::ORGScreenSpaceGI() = default;
ORGScreenSpaceGI::~ORGScreenSpaceGI() = default;

ORGScreenSpaceGI& ORGScreenSpaceGI::Get()
{
	// Never destroyed: its pipelines belong to DXVK's device, which may be gone at process exit.
	static auto* screenSpaceGI = new ORGScreenSpaceGI();
	return *screenSpaceGI;
}

void ORGScreenSpaceGI::Setup(const Variant& a_variant)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!runtime.IsActive() || !runtime.ShaderCompiler())
		return;
	if (!impl) {
		auto state = std::make_unique<Impl>();
		state->pointClamp = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointClamp);
		state->linearClamp = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
		if (!state->pointClamp || !state->linearClamp) {
			logger::warn("[ORG] Screen Space GI stays on D3D11: its samplers could not be made");
			return;
		}
		impl = std::move(state);
		runtime.ReleaseAtShutdown([this] { impl.reset(); });
	}
	(void)impl->ProgramsFor(a_variant);
}

bool ORGScreenSpaceGI::Ready(const Variant& a_variant)
{
	return impl && RenderGraphRuntime::Get().IsActive() && impl->ProgramsFor(a_variant).Ready();
}

bool ORGScreenSpaceGI::Run(const Frame& a_frame)
{
	auto& runtime = RenderGraphRuntime::Get();
	const auto& variant = a_frame.variant;
	const bool center = variant.center != Center::None;
	if (!impl || !runtime.IsActive() || !SharedConstants::Ready() || a_frame.constants.size() != kConstantBytes)
		return false;
	if (center && std::ranges::any_of(a_frame.centerConstants, [](const auto& a_constants) { return a_constants.size() != kConstantBytes; }))
		return false;
	const auto& programs = impl->ProgramsFor(variant);
	if (!programs.Ready())
		return false;

	Shape shape{ .variant = variant, .reverseZ = programs.reverseZ };
	const auto add = [&](std::uint32_t a_image, const winrt::com_ptr<ID3D11Texture2D>& a_texture, DXGI_FORMAT a_format = DXGI_FORMAT_UNKNOWN) {
		if (!a_texture || !programs.plan.Uses(a_image))
			return;
		D3D11_TEXTURE2D_DESC desc{};
		a_texture->GetDesc(&desc);
		shape.images[a_image] = a_texture;
		shape.formats[a_image] = a_format != DXGI_FORMAT_UNKNOWN ? a_format : desc.Format;
	};
	const auto addView = [&](std::uint32_t a_image, ID3D11ShaderResourceView* a_view) {
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		if (a_view)
			a_view->GetDesc(&desc);
		add(a_image, TextureOf(a_view), desc.Format);
	};
	addView(kDepth, a_frame.depth);
	addView(kNormalRoughness, a_frame.normalRoughness);
	addView(kSceneColor, a_frame.sceneColor);
	addView(kMotionVectors, a_frame.motionVectors);
	add(kNoise, Keep(a_frame.noise));
	add(kWorkingDepth, Keep(a_frame.workingDepth));
	add(kNormals, Keep(a_frame.normals));
	add(kUnfilteredRadiance, Keep(a_frame.unfilteredRadiance));
	add(kRadiance, Keep(a_frame.radiance));
	add(kPreviousGeometry, Keep(a_frame.previousGeometry));
	add(kCenterAO, Keep(a_frame.centerAO));
	const std::array<Pair, kPairs> pairs{ a_frame.ao, a_frame.ilY, a_frame.ilCoCg, a_frame.specular, a_frame.accumulatedFrames };
	for (std::uint32_t pair = 0; pair < kPairs; ++pair) {
		const std::uint32_t first = kAO + pair * 3;
		add(first, Keep(pairs[pair][0]));
		add(first + 1, Keep(pairs[pair][1]));
		if (programs.plan.Uses(first + 2))
			add(first + 2, impl->ThirdTexture(pair, pairs[pair][0]));
	}
	for (std::uint32_t i = 0; i < kImages; ++i)
		if (programs.plan.Uses(i) && !shape.images[i])
			return false;
	try {
		if (shape != impl->shape) {
			impl->shape = std::move(shape);
			impl->Register(programs);
		}
	} catch (const std::exception& e) {
		logger::error("[ORG] Screen Space GI: {}", e.what());
		return false;
	}
	if (!impl->current)
		return false;
	const auto& spec = *impl->current;
	return runtime.ExecuteEpoch(kSegment, [&](org::RenderGraph&) {
		SharedConstants::Commit(kSegment);
		const auto run = RenderGraph::RunGate::Current();
		spec.latch->Write(run, 0, a_frame.constants);
		const auto open = [&](std::uint32_t a_step, std::uint32_t a_width, std::uint32_t a_height, std::uint32_t a_group) {
			if (!spec.plan.steps[a_step].empty() && a_width && a_height)
				spec.gate->OpenDispatch(a_step, (a_width + a_group - 1) / a_group, (a_height + a_group - 1) / a_group);
		};
		const auto [width, height] = a_frame.frameSize;
		const std::uint32_t internalWidth = width >> variant.resolutionMode, internalHeight = height >> variant.resolutionMode;
		// The mip chains' groups cover 16 pixels of their first mip.
		open(kPrefilterDepths, width, height, 16);
		for (const auto step : { kPrefilterRadiance, kPrefilterNormal })
			open(step, internalWidth, internalHeight, 16);
		for (const auto step : { kRadianceDisocc, kGi, kReproject, kBlur, kStereoSync })
			open(step, internalWidth, internalHeight, 8);
		open(kUpsample, width, height, 8);
		if (spec.plan.copyAccumulatedFrames)
			spec.gate->OpenDispatch(kCopyGate, 1);
		for (std::uint32_t eye = 0; center && eye < 2; ++eye) {
			spec.latch->Write(run, (eye + 1) * kConstantBytes, a_frame.centerConstants[eye]);
			const auto [centerWidth, centerHeight] = a_frame.centerSize[eye];
			open(kCenterGiLeft + eye, centerWidth, centerHeight, 8);
			open(kCenterBlendLeft + eye, centerWidth, centerHeight, 8);
		}
	});
}
#else
#	include "Features/ScreenSpaceGI/ORGScreenSpaceGI.h"

struct ORGScreenSpaceGI::Impl
{
};
ORGScreenSpaceGI::ORGScreenSpaceGI() = default;
ORGScreenSpaceGI::~ORGScreenSpaceGI() = default;
ORGScreenSpaceGI& ORGScreenSpaceGI::Get()
{
	static ORGScreenSpaceGI screenSpaceGI;
	return screenSpaceGI;
}
void ORGScreenSpaceGI::Setup(const Variant&) {}
bool ORGScreenSpaceGI::Ready(const Variant&) { return false; }
bool ORGScreenSpaceGI::Run(const Frame&) { return false; }
#endif
