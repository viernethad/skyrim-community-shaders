#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/ScreenSpaceGI/ORGScreenSpaceGI.h"
#	include "Features/ScreenSpaceGI/ORGScreenSpaceGIPlan.h"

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

using namespace ScreenSpaceGIPlan;

namespace
{
	constexpr const char* kClientId = "cs.ssgi";
	constexpr auto kSegment = RenderGraphRuntime::Segment::ScreenSpaceGI;
	constexpr std::uint32_t kConstantBytes = 336;
	// The latch holds the frame's constants, then those of the centre rectangle of each eye.
	constexpr std::uint32_t kConstantBlocks = 3;
	constexpr std::size_t kKeptVariants = 8;

	// The start of every step's resource list.
	struct FixedBlock
	{
		SharedConstants::Handles shared;
		ShaderBindings::Latch constants;
		ShaderBindings::Handle pointClamp, linearClamp;
	};
	constexpr std::uint32_t kFixedWords = ShaderBindings::Words<FixedBlock>();
	static_assert(kFixedWords + kMaxViews <= 32, "Vulkan guarantees no more push words");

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
			for (std::size_t entry = 0; entry < views.size(); ++entry) {
				if (!views[entry] || views[entry]->write)
					continue;
				bindings.views[entry] = a_builder.ShaderResource(spec->images[views[entry]->image]).View();
			}
			// All mips of a written image are one use. They follow each other in the list.
			for (std::size_t entry = 0; entry < views.size();) {
				if (!views[entry] || !views[entry]->write) {
					++entry;
					continue;
				}
				std::vector<org::UavView> mips;
				std::size_t end = entry;
				for (; end < views.size() && views[end] && views[end]->write && views[end]->image == views[entry]->image; ++end)
					mips.push_back({ .mip = views[end]->mip });
				const auto declared = a_builder.UnorderedAccess(spec->images[views[entry]->image], std::span<const org::UavView>(mips));
				std::ranges::copy(declared.views, bindings.views.begin() + entry);
				entry = end;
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
			for (std::size_t entry = 0; entry < views.size(); ++entry)
				if (views[entry])
					words[kFixedWords + entry] = a_recording.Index(a_bindings.views[entry]);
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
			for (std::uint32_t image = 0; image < kImages; ++image)
				if (spec->images[image])
					a_graph.RegisterResource(org::ResourceIdentifier(kImageInfo[image].name), spec->images[image]);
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

	/** @brief Writes the frame's constants and opens the variant's passes. */
	void Commit(const ORGScreenSpaceGI::Frame& a_frame, const ChainSpec& a_spec)
	{
		const auto run = RenderGraph::RunGate::Current();
		a_spec.latch->Write(run, 0, a_frame.constants);
		const auto open = [&](std::uint32_t a_step, std::uint32_t a_width, std::uint32_t a_height, std::uint32_t a_group) {
			if (!a_spec.plan.steps[a_step].empty() && a_width && a_height)
				a_spec.gate->OpenDispatch(a_step, (a_width + a_group - 1) / a_group, (a_height + a_group - 1) / a_group);
		};
		const auto [width, height] = a_frame.frameSize;
		const std::uint32_t internalWidth = width >> a_frame.variant.resolutionMode, internalHeight = height >> a_frame.variant.resolutionMode;
		// The mip chains' groups cover 16 pixels of their first mip.
		open(kPrefilterDepths, width, height, 16);
		for (const auto step : { kPrefilterRadiance, kPrefilterNormal })
			open(step, internalWidth, internalHeight, 16);
		for (const auto step : { kRadianceDisocc, kGi, kReproject, kBlur, kStereoSync })
			open(step, internalWidth, internalHeight, 8);
		open(kUpsample, width, height, 8);
		if (a_spec.plan.copyAccumulatedFrames)
			a_spec.gate->OpenDispatch(kCopyGate, 1);
		if (a_frame.variant.center == Center::None)
			return;
		for (std::uint32_t eye = 0; eye < 2; ++eye) {
			a_spec.latch->Write(run, (eye + 1) * kConstantBytes, a_frame.centerConstants[eye]);
			const auto [centerWidth, centerHeight] = a_frame.centerSize[eye];
			open(kCenterGiLeft + eye, centerWidth, centerHeight, 8);
			open(kCenterBlendLeft + eye, centerWidth, centerHeight, 8);
		}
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
		D3D11_TEXTURE2D_DESC wanted{}, present{};
		a_like->GetDesc(&wanted);
		if (texture)
			texture->GetDesc(&present);
		if (!texture || present.Width != wanted.Width || present.Height != wanted.Height || present.Format != wanted.Format) {
			texture = nullptr;
			if (FAILED(globals::d3d::device->CreateTexture2D(&wanted, nullptr, texture.put())))
				return nullptr;
		}
		return texture;
	}

	/** @brief The frame's textures as the passes need them. Empty if one is missing. */
	std::optional<Shape> ShapeOf(const Frame& a_frame, const Programs& a_programs)
	{
		Shape wanted{ .variant = a_programs.variant, .reverseZ = a_programs.reverseZ };
		const auto add = [&](std::uint32_t a_image, const winrt::com_ptr<ID3D11Texture2D>& a_texture, DXGI_FORMAT a_format = DXGI_FORMAT_UNKNOWN) {
			if (!a_texture || !a_programs.plan.Uses(a_image))
				return;
			D3D11_TEXTURE2D_DESC desc{};
			a_texture->GetDesc(&desc);
			wanted.images[a_image] = a_texture;
			wanted.formats[a_image] = a_format != DXGI_FORMAT_UNKNOWN ? a_format : desc.Format;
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
			if (a_programs.plan.Uses(first + 2))
				add(first + 2, ThirdTexture(pair, pairs[pair][0]));
		}
		for (std::uint32_t image = 0; image < kImages; ++image)
			if (a_programs.plan.Uses(image) && !wanted.images[image])
				return std::nullopt;
		return wanted;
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
		for (std::uint32_t image = 0; image < kImages; ++image) {
			if (!shape.images[image])
				continue;
			spec->images[image] = Import(shape, image);
			if (!spec->images[image]) {
				logger::warn("[ORG] Screen Space GI: {} could not be put on the graph; the effect stays on D3D11", kImageInfo[image].name);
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

	auto shape = impl->ShapeOf(a_frame, programs);
	if (!shape)
		return false;
	try {
		if (*shape != impl->shape) {
			impl->shape = std::move(*shape);
			impl->Register(programs);
		}
	} catch (const std::exception& error) {
		logger::error("[ORG] Screen Space GI: {}", error.what());
		return false;
	}
	if (!impl->current)
		return false;
	const auto& spec = *impl->current;
	return runtime.ExecuteEpoch(kSegment, [&](org::RenderGraph&) {
		SharedConstants::Commit(kSegment);
		Commit(a_frame, spec);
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
