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
	// Resolution modes times adaptive sampling.
	constexpr std::size_t kVariants = 6;

	/** @brief In D3D11 order. Also each step's run gate entry. */
	enum Step : std::uint32_t
	{
		kPrefilterDepths,
		kPrefilterNormal,
		kGi,
		kUpsample,
		kSteps
	};

	struct StepInfo
	{
		const char* pass;
		const char* source;
		std::uint32_t views;  // after the shared constants, the latch and the samplers
	};
	constexpr std::array<StepInfo, kSteps> kStepInfo{ {
		{ "cs.ssgi.prefilter-depths", "ScreenSpaceGI/prefilterDepths.cs.hlsl", 1 + kMips },
		{ "cs.ssgi.prefilter-normal", "ScreenSpaceGI/prefilterNormal.cs.hlsl", 1 + 1 },
		{ "cs.ssgi.gi", "ScreenSpaceGI/gi.cs.hlsl", 4 + 1 },
		{ "cs.ssgi.upsample", "ScreenSpaceGI/upsample.cs.hlsl", 2 + 1 },
	} };
	constexpr std::uint32_t kMaxViews = 1 + kMips;

	// The start of every step's resource list.
	struct FixedBlock
	{
		SharedConstants::Handles shared;
		ShaderBindings::Latch constants;
		ShaderBindings::Handle pointClamp, linearClamp;
	};
	constexpr std::uint32_t kFixedWords = ShaderBindings::Words<FixedBlock>();

	/** @brief Only below full resolution does the chain filter normals and upsample. */
	bool UsesStep(int a_resolutionMode, std::uint32_t a_step)
	{
		return a_resolutionMode != 0 || (a_step != kPrefilterNormal && a_step != kUpsample);
	}

	struct Programs
	{
		ORGScreenSpaceGI::Variant variant;
		bool reverseZ = false;
		std::array<RenderGraph::Programs::Compute, kSteps> steps;

		bool Ready() const
		{
			for (std::uint32_t step = 0; step < kSteps; ++step)
				if (UsesStep(variant.resolutionMode, step) && !steps[step].Ready())
					return false;
			return true;
		}
	};

	enum Image : std::uint32_t
	{
		kDepth,
		kNormalRoughness,
		kNoise,
		kWorkingDepth,
		kNormals,
		kInternalAO,
		kOutputAO,
		kImages
	};
	constexpr std::array<const char*, kImages> kImageNames{ "ScreenSpaceGI::Depth", "ScreenSpaceGI::NormalRoughness", "ScreenSpaceGI::Noise",
		"ScreenSpaceGI::WorkingDepth", "ScreenSpaceGI::Normals", "ScreenSpaceGI::InternalAO", "ScreenSpaceGI::OutputAO" };

	bool UsesImage(int a_resolutionMode, std::uint32_t a_image)
	{
		return a_resolutionMode != 0 || (a_image != kNormals && a_image != kInternalAO);
	}

	/** @brief What the passes are made for. A change registers them again. */
	struct Shape
	{
		ORGScreenSpaceGI::Variant variant;
		bool reverseZ = false;
		std::array<winrt::com_ptr<ID3D11Texture2D>, kImages> images;
		DXGI_FORMAT depthFormat = DXGI_FORMAT_UNKNOWN;

		bool operator==(const Shape&) const = default;
	};

	struct View
	{
		Image image;
		bool write = false;
		std::uint32_t mip = 0;
	};

	/** @brief The passes' objects. Immutable. */
	struct ChainSpec
	{
		std::array<std::shared_ptr<const ComputeProgram>, kSteps> programs;
		/** @brief In each step's list order. Empty where the shader's variant never reads the entry. */
		std::array<std::vector<std::optional<View>>, kSteps> views;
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
			const auto& views = spec->views[step];
			// All mips of a written image are one use.
			std::vector<org::UavView> written;
			std::size_t firstWritten = views.size();
			for (std::size_t i = 0; i < views.size(); ++i) {
				if (!views[i])
					continue;
				if (views[i]->write) {
					firstWritten = (std::min)(firstWritten, i);
					written.push_back({ .mip = views[i]->mip });
				} else {
					bindings.views[i] = a_builder.ShaderResource(spec->images[views[i]->image]).View();
				}
			}
			const auto declared = a_builder.UnorderedAccess(spec->images[views[firstWritten]->image], std::span<const org::UavView>(written));
			std::ranges::copy(declared.views, bindings.views.begin() + firstWritten);
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, spec.get()); a_out.push_back(step); }

		StepFrame Prepare(const StepBindings&, const org::PassPrepareContext&) const { return { spec, step }; }

		static void Record(const StepBindings& a_bindings, const StepFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& spec = *a_frame.spec;
			const auto& views = spec.views[a_frame.step];
			const FixedBlock fixed{ SharedConstants::Index(a_recording, a_bindings.shared), ShaderBindings::LatchOf(*spec.latch, a_recording.Run(), 0),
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
					a_graph.RegisterResource(org::ResourceIdentifier(kImageNames[i]), spec->images[i]);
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
		const char* name = kImageNames[a_image];
		if (a_image == kDepth) {
			if (auto depth = RenderGraph::ImportD3D11Depth(texture, name))
				return depth;
			// Terrain Blending's blended depth is a colour texture.
			return RenderGraph::ImportD3D11Texture(texture, rhi::helpers::ToRHI(a_shape.depthFormat), 1, false, name);
		}
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		constexpr std::array<std::uint16_t, kImages> channels{ 1, 4, 2, 1, 2, 1, 1 };
		return RenderGraph::ImportD3D11Texture(texture, rhi::helpers::ToRHI(desc.Format), channels[a_image], a_image >= kWorkingDepth, name);
	}
}

struct ORGScreenSpaceGI::Impl
{
	// The last used comes first.
	std::list<Programs> programs;
	org::OwnedDescriptorBinding pointClamp, linearClamp;
	Shape shape;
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
		if (programs.size() > kVariants)
			programs.pop_back();
		for (std::uint32_t step = 0; step < kSteps; ++step) {
			if (!UsesStep(a_variant.resolutionMode, step))
				continue;
			ComputeProgram::Desc desc{ .source = kStepInfo[step].source, .constantWords = kFixedWords + kStepInfo[step].views, .commonDefines = false };
			// ScreenSpaceGI::CompileComputeShaders's defines for its AO-only shaders, and the ones every compute shader of CSX gets.
			desc.defines.push_back({ L"VR", L"" });
			desc.defines.push_back({ L"COMPUTESHADER", L"" });
			if (step == kPrefilterDepths)
				desc.defines.push_back({ L"LINEAR_FILTER", L"" });
			if (a_variant.resolutionMode != 0)
				desc.defines.push_back({ a_variant.resolutionMode == 1 ? L"HALF_RES" : L"QUARTER_RES", L"" });
			if (step == kGi && a_variant.adaptiveSampling)
				desc.defines.push_back({ L"ADAPTIVE_SAMPLING", L"" });
			if (reverseZ)
				desc.defines.push_back({ L"REVERSE_Z", L"1" });
			made.steps[step] = RenderGraph::Programs::Queue("Screen Space GI", std::move(desc));
		}
		return made;
	}

	/** @brief Puts the passes for the shape on the graph in place of the current ones. */
	void Register(const Programs& a_programs)
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (current) {
			runtime.Host()->RemoveExtension(kClientId);
			runtime.ReleaseAfterGpu(std::exchange(current, nullptr));
		}
		const int resolutionMode = shape.variant.resolutionMode;
		auto spec = std::make_shared<ChainSpec>();
		for (std::uint32_t step = 0; step < kSteps; ++step)
			if (UsesStep(resolutionMode, step))
				spec->programs[step] = a_programs.steps[step].Get();
		spec->latch = org::LatchBlock::Create("ScreenSpaceGI::ConstantsLatch", kConstantBytes);
		spec->gate = RenderGraph::RunGate::Create("ScreenSpaceGI::ChainGate", kSteps);
		spec->pointClamp = pointClamp;
		spec->linearClamp = linearClamp;
		if (!spec->gate)
			return;
		for (std::uint32_t i = 0; i < kImages; ++i) {
			if (!UsesImage(resolutionMode, i))
				continue;
			spec->images[i] = Import(shape, i);
			if (!spec->images[i]) {
				logger::warn("[ORG] Screen Space GI: {} could not be put on the graph; the AO stays on D3D11", kImageNames[i]);
				return;
			}
		}
		const bool full = resolutionMode == 0;
		auto& depths = spec->views[kPrefilterDepths];
		depths.push_back(View{ kDepth });
		for (std::uint32_t mip = 0; mip < kMips; ++mip)
			depths.push_back(View{ kWorkingDepth, true, mip });
		spec->views[kPrefilterNormal] = { View{ kNormalRoughness }, View{ kNormals, true } };
		// At full resolution the shader takes its normals from the G-buffer.
		spec->views[kGi] = { View{ kWorkingDepth }, View{ kNormalRoughness }, View{ kNoise }, full ? std::nullopt : std::optional(View{ kNormals }),
			View{ full ? kOutputAO : kInternalAO, true } };
		spec->views[kUpsample] = { View{ kWorkingDepth }, View{ kInternalAO }, View{ kOutputAO, true } };

		runtime.Host()->AddExtension(kClientId, [weak = std::weak_ptr<const ChainSpec>(spec)] { return std::make_unique<Extension>(weak.lock()); },
			{ static_cast<std::uint32_t>(kSegment) });
		current = std::move(spec);
		D3D11_TEXTURE2D_DESC desc{};
		shape.images[kOutputAO]->GetDesc(&desc);
		constexpr std::array<const char*, 3> modes{ "full", "half", "quarter" };
		logger::info("[ORG] Screen Space GI: the AO chain is on the graph ({}x{}, {} resolution)", desc.Width, desc.Height, modes[resolutionMode]);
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

bool ORGScreenSpaceGI::Run(const Frame& a_frame)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!impl || !runtime.IsActive() || !SharedConstants::Ready() || a_frame.constants.size() != kConstantBytes)
		return false;
	const auto& programs = impl->ProgramsFor(a_frame.variant);
	if (!programs.Ready())
		return false;
	const int resolutionMode = a_frame.variant.resolutionMode;
	Shape shape{ .variant = a_frame.variant, .reverseZ = programs.reverseZ };
	shape.images = { TextureOf(a_frame.depth), TextureOf(a_frame.normalRoughness), Keep(a_frame.noise), Keep(a_frame.workingDepth),
		Keep(a_frame.normals), Keep(a_frame.internalAO), Keep(a_frame.outputAO) };
	for (std::uint32_t i = 0; i < kImages; ++i)
		if (UsesImage(resolutionMode, i) && !shape.images[i])
			return false;
	D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	a_frame.depth->GetDesc(&view);
	shape.depthFormat = view.Format;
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
		spec.latch->Write(RenderGraph::RunGate::Current(), 0, a_frame.constants);
		const auto [width, height] = a_frame.frameSize;
		const std::uint32_t internalWidth = width >> resolutionMode, internalHeight = height >> resolutionMode;
		spec.gate->OpenDispatch(kPrefilterDepths, (width + 15) >> 4, (height + 15) >> 4);
		spec.gate->OpenDispatch(kGi, (internalWidth + 7) >> 3, (internalHeight + 7) >> 3);
		if (resolutionMode != 0) {
			spec.gate->OpenDispatch(kPrefilterNormal, (internalWidth + 15) >> 4, (internalHeight + 15) >> 4);
			spec.gate->OpenDispatch(kUpsample, (width + 7) >> 3, (height + 7) >> 3);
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
bool ORGScreenSpaceGI::Run(const Frame&) { return false; }
#endif
