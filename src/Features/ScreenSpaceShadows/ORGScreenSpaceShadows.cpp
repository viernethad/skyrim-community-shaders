#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/ScreenSpaceShadows/ORGScreenSpaceShadows.h"

#	include "Features/ReverseZ.h"
#	include "Globals.h"
#	include "RenderGraph/ComputeProgram.h"
#	include "RenderGraph/DxvkImageImport.h"
#	include "RenderGraph/ProgramService.h"
#	include "RenderGraph/RenderGraphRuntime.h"
#	include "RenderGraph/PassRevision.h"
#	include "RenderGraph/RunGate.h"
#	include "RenderGraph/ShaderBindings.h"

#	include <OpenRenderGraph/GraphHost.h>
#	include <OpenRenderGraph/OpenRenderGraph.h>
#	include <Render/LatchBlock.h>
#	include <Render/OwnedDescriptorBinding.h>
#	include <Render/PassBuilders.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <RenderPasses/Base/TypedRenderGraphPass.h>
#	include <Resources/ExternalTextureResource.h>
#	include <rhi_helpers.h>

#	include <cstddef>
#	include <list>

namespace
{
	constexpr const char* kClientId = "cs.screen-space-shadows";
	constexpr const char* kShader = "ScreenSpaceShadows/RaymarchCS.hlsl";
	constexpr const char* kDepthName = "ScreenSpaceShadows::Depth";
	constexpr const char* kShadowsName = "ScreenSpaceShadows::Shadows";
	constexpr std::uint32_t kEyes = 2;
	constexpr std::uint32_t kDispatchesPerEye = ScreenSpaceShadows::Dispatches::kMax;
	constexpr std::uint32_t kEntries = kEyes * kDispatchesPerEye;

	// RaymarchConstants in RaymarchCS.hlsl.
	struct RaymarchConstants
	{
		ScreenSpaceShadows::RaymarchCB raymarch;
		float cameraData[4];
	};
	static_assert(sizeof(ScreenSpaceShadows::RaymarchCB) == 128 && sizeof(RaymarchConstants) == 144);

	// In RAYMARCH_RESOURCES order.
	struct RaymarchBlock
	{
		ShaderBindings::Handle depthTexture, outputTexture, pointBorderSampler;
		ShaderBindings::Latch perFrame;
	};

	/** @brief What the shader is compiled for. */
	struct Variant
	{
		std::uint32_t sampleCount = 0;
		bool terrainBlendingDepth = false;
		bool reverseZ = globals::features::reverseZ.IsActive();

		bool operator==(const Variant&) const = default;
	};

	struct Programs
	{
		Variant variant;
		std::array<RenderGraph::Programs::Compute, kEyes> eyes;

		bool Ready() const { return eyes[0].Ready() && eyes[1].Ready(); }
	};

	/** @brief What the pass is made for. A change registers the pass again. */
	struct Shape
	{
		Variant variant;
		winrt::com_ptr<ID3D11Texture2D> depth, output;
		DXGI_FORMAT depthFormat = DXGI_FORMAT_UNKNOWN;

		bool operator==(const Shape&) const = default;
	};

	/** @brief The pass's objects. Immutable. */
	struct RaymarchSpec
	{
		Shape shape;
		std::array<std::shared_ptr<const ComputeProgram>, kEyes> programs;
		std::shared_ptr<const org::LatchBlock> latch;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding sampler;
		std::shared_ptr<org::ExternalTextureResource> depth, output;
	};

	struct RaymarchBindings
	{
		org::DeclaredViewToken depth, output;
	};

	struct RaymarchFrame
	{
		std::shared_ptr<const RaymarchSpec> spec;
		bool operator==(const RaymarchFrame&) const = default;
	};

	/** @brief Every dispatch both eyes may have, with constants from the latch and counts from the gate. */
	class RaymarchPass final : public org::TypedRenderGraphPass<RaymarchPass, RaymarchFrame, RaymarchBindings>
	{
	public:
		explicit RaymarchPass(std::shared_ptr<const RaymarchSpec> a_spec) :
			spec(std::move(a_spec)) {}

		RaymarchBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			return { a_builder.ShaderResource(spec->depth).View(), a_builder.UnorderedAccess(spec->output).View() };
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, spec.get()); }

		RaymarchFrame Prepare(const RaymarchBindings&, const org::PassPrepareContext&) const { return { spec }; }

		static void Record(const RaymarchBindings& a_bindings, const RaymarchFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& spec = *a_frame.spec;
			const org::RunRef run = a_recording.Run();
			RaymarchBlock block{ a_recording.Index(a_bindings.depth), a_recording.Index(a_bindings.output), spec.sampler.Index(), {} };
			// Bend's dispatches write separate pixels, and the eyes separate halves, so they need no barrier between them.
			for (std::uint32_t entry = 0; entry < kEntries; ++entry) {
				block.perFrame = ShaderBindings::LatchOf(*spec.latch, run, entry * static_cast<std::uint32_t>(sizeof(RaymarchConstants)));
				spec.gate->Dispatch(a_recording, *spec.programs[entry / kDispatchesPerEye], ShaderBindings::Data(block), entry);
			}
		}

	private:
		std::shared_ptr<const RaymarchSpec> spec;
	};

	class Extension final : public org::RenderGraph::IRenderGraphExtension
	{
	public:
		explicit Extension(std::shared_ptr<const RaymarchSpec> a_spec) :
			spec(std::move(a_spec)) {}

		void PrepareForBuild(org::RenderGraph& a_graph) override
		{
			a_graph.RegisterResource(org::ResourceIdentifier(kDepthName), spec->depth);
			a_graph.RegisterResource(org::ResourceIdentifier(kShadowsName), spec->output);
		}

		void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
		{
			auto pass = org::RenderGraph::ExternalPassDesc::Compute("cs.screen-space-shadows.raymarch", std::make_shared<RaymarchPass>(spec));
			pass.keepOrder = true;
			a_passes.push_back(std::move(pass));
		}

	private:
		std::shared_ptr<const RaymarchSpec> spec;
	};

	template <class View>
	winrt::com_ptr<ID3D11Texture2D> TextureOf(View* a_view)
	{
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		return resource.try_as<ID3D11Texture2D>();
	}
}

struct ORGScreenSpaceShadows::Impl
{
	// As many as the feature keeps for D3D11. The last used comes first.
	std::list<Programs> programs;
	org::OwnedDescriptorBinding sampler;
	Shape shape;
	// Null while the shape's textures cannot be imported.
	std::shared_ptr<const RaymarchSpec> current;

	const Programs& ProgramsFor(const Variant& a_variant)
	{
		if (const auto found = std::ranges::find(programs, a_variant, &Programs::variant); found != programs.end()) {
			programs.splice(programs.begin(), programs, found);
			return programs.front();
		}
		auto& made = programs.emplace_front(Programs{ .variant = a_variant });
		if (programs.size() > ScreenSpaceShadows::kRaymarchShaderVariantCount)
			programs.pop_back();
		for (std::uint32_t eye = 0; eye < kEyes; ++eye) {
			ComputeProgram::Desc desc{ .source = kShader, .constantWords = ShaderBindings::Words<RaymarchBlock>(), .commonDefines = false };
			// ScreenSpaceShadows::GetOrCreateRaymarchShader's defines, and the ones every shader of CSX gets.
			desc.defines.push_back({ L"VR", L"" });
			desc.defines.push_back({ L"SAMPLE_COUNT", std::to_wstring(a_variant.sampleCount) });
			if (eye == 1)
				desc.defines.push_back({ L"RIGHT", L"" });
			if (a_variant.terrainBlendingDepth)
				desc.defines.push_back({ L"TERRAIN_BLENDING", L"" });
			if (a_variant.reverseZ)
				desc.defines.push_back({ L"REVERSE_Z", L"1" });
			made.eyes[eye] = RenderGraph::Programs::Queue("Screen Space Shadows", std::move(desc));
		}
		return made;
	}

	/** @brief Puts the pass for the shape on the graph in place of the current one. */
	void Register(const Programs& a_programs)
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (current) {
			runtime.Host()->RemoveExtension(kClientId);
			runtime.ReleaseAfterGpu(std::exchange(current, nullptr));
		}
		auto spec = std::make_shared<RaymarchSpec>();
		spec->shape = shape;
		for (std::uint32_t eye = 0; eye < kEyes; ++eye)
			spec->programs[eye] = a_programs.eyes[eye].Get();
		spec->latch = org::LatchBlock::Create("ScreenSpaceShadows::RaymarchLatch", kEntries * static_cast<std::uint32_t>(sizeof(RaymarchConstants)));
		spec->gate = RenderGraph::RunGate::Create("ScreenSpaceShadows::RaymarchGate", kEntries);
		spec->sampler = sampler;
		spec->depth = RenderGraph::ImportD3D11Depth(shape.depth.get(), kDepthName);
		// Terrain Blending's blended depth is a colour texture.
		if (!spec->depth)
			spec->depth = RenderGraph::ImportD3D11Texture(shape.depth.get(), rhi::helpers::ToRHI(shape.depthFormat), 1, false, kDepthName);
		spec->output = RenderGraph::ImportD3D11Texture(shape.output.get(), rhi::Format::R8_UNorm, 1, true, kShadowsName);
		if (!spec->gate || !spec->depth || !spec->output) {
			logger::warn("[ORG] Screen Space Shadows: the {} (view format {}) could not be put on the graph and stays on D3D11",
				spec->depth ? "shadow texture" : "depth texture", static_cast<int>(shape.depthFormat));
			return;
		}
		runtime.Host()->AddExtension(kClientId, [weak = std::weak_ptr<const RaymarchSpec>(spec)] { return std::make_unique<Extension>(weak.lock()); },
			{ static_cast<std::uint32_t>(RenderGraphRuntime::Segment::ScreenSpaceShadows) });
		current = std::move(spec);
		D3D11_TEXTURE2D_DESC desc{};
		shape.output->GetDesc(&desc);
		logger::info("[ORG] Screen Space Shadows: both eyes are on the graph ({}x{}, {} samples, depth from {})", desc.Width, desc.Height,
			shape.variant.sampleCount, shape.variant.terrainBlendingDepth ? "Terrain Blending" : "the z-prepass copy");
	}
};

ORGScreenSpaceShadows::ORGScreenSpaceShadows() = default;
ORGScreenSpaceShadows::~ORGScreenSpaceShadows() = default;

ORGScreenSpaceShadows& ORGScreenSpaceShadows::Get()
{
	// Never destroyed: its pipelines belong to DXVK's device, which may be gone at process exit.
	static auto* screenSpaceShadows = new ORGScreenSpaceShadows();
	return *screenSpaceShadows;
}

void ORGScreenSpaceShadows::Setup(std::uint32_t a_sampleCount, bool a_terrainBlendingDepth)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!runtime.IsActive() || !runtime.ShaderCompiler())
		return;
	if (!impl) {
		auto state = std::make_unique<Impl>();
		// The shader takes nothing from beyond the screen, so the border's colour does not matter with reversed depth.
		state->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::PointBorderWhite);
		if (!state->sampler) {
			logger::warn("[ORG] Screen Space Shadows stays on D3D11: its sampler could not be made");
			return;
		}
		impl = std::move(state);
		runtime.ReleaseAtShutdown([this] { impl.reset(); });
	}
	(void)impl->ProgramsFor({ a_sampleCount, a_terrainBlendingDepth });
}

bool ORGScreenSpaceShadows::Raymarch(const Frame& a_frame)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!impl || !runtime.IsActive() || !a_frame.depth || !a_frame.output)
		return false;
	const Variant variant{ a_frame.sampleCount, a_frame.terrainBlendingDepth };
	const auto& programs = impl->ProgramsFor(variant);
	if (!programs.Ready())
		return false;
	D3D11_SHADER_RESOURCE_VIEW_DESC view{};
	a_frame.depth->GetDesc(&view);
	Shape shape{ variant, TextureOf(a_frame.depth), TextureOf(a_frame.output), view.Format };
	if (!shape.depth || !shape.output)
		return false;
	try {
		if (shape != impl->shape) {
			impl->shape = std::move(shape);
			impl->Register(programs);
		}
	} catch (const std::exception& error) {
		logger::error("[ORG] Screen Space Shadows: {}", error.what());
		return false;
	}
	if (!impl->current)
		return false;
	const auto& spec = *impl->current;
	return runtime.ExecuteEpoch(RenderGraphRuntime::Segment::ScreenSpaceShadows, [&](org::RenderGraph&) {
		const auto run = RenderGraph::RunGate::Current();
		for (std::uint32_t eye = 0; eye < kEyes; ++eye) {
			const auto& dispatches = a_frame.eyes[eye];
			for (std::uint32_t dispatch = 0; dispatch < dispatches.count; ++dispatch) {
				const std::uint32_t entry = eye * kDispatchesPerEye + dispatch;
				const RaymarchConstants constants{ dispatches.constants[dispatch],
					{ a_frame.cameraData.x, a_frame.cameraData.y, a_frame.cameraData.z, a_frame.cameraData.w } };
				spec.latch->Write(run, entry * static_cast<std::uint32_t>(sizeof(RaymarchConstants)), std::as_bytes(std::span(&constants, 1)));
				spec.gate->OpenDispatch(entry, dispatches.groups[dispatch][0], dispatches.groups[dispatch][1], dispatches.groups[dispatch][2]);
			}
		}
	});
}
#else
#	include "Features/ScreenSpaceShadows/ORGScreenSpaceShadows.h"

struct ORGScreenSpaceShadows::Impl
{
};
ORGScreenSpaceShadows::ORGScreenSpaceShadows() = default;
ORGScreenSpaceShadows::~ORGScreenSpaceShadows() = default;
ORGScreenSpaceShadows& ORGScreenSpaceShadows::Get()
{
	static ORGScreenSpaceShadows screenSpaceShadows;
	return screenSpaceShadows;
}
void ORGScreenSpaceShadows::Setup(std::uint32_t, bool) {}
bool ORGScreenSpaceShadows::Raymarch(const Frame&) { return false; }
#endif
