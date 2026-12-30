#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/Skylighting/ORGSkylighting.h"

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

namespace
{
	constexpr const char* kClientId = "cs.skylighting";
	constexpr const char* kShader = "Skylighting/UpdateProbesCS.hlsl";
	constexpr auto kSegment = RenderGraphRuntime::Segment::Skylighting;

	enum Map : std::uint32_t
	{
		kOcclusion,
		kCascades,
		kZenith,
		kMaps
	};
	constexpr std::array<const char*, kMaps> kMapNames{ "Skylighting::Occlusion", "Skylighting::ShadowCascades", "Skylighting::ZenithOcclusion" };

	struct Volume
	{
		const char* name;
		rhi::Format format;
		std::uint16_t channels;
	};
	constexpr std::array<Volume, 4> kVolumes{ {
		{ "Skylighting::ProbeArray", rhi::Format::R16G16B16A16_Float, 4 },
		{ "Skylighting::AccumFramesArray", rhi::Format::R16_UInt, 1 },
		{ "Skylighting::ShadowBitmask", rhi::Format::R32_UInt, 1 },
		{ "Skylighting::ShadowVisibility", rhi::Format::R8_UNorm, 1 },
	} };

	// In UPDATE_PROBES_RESOURCES order.
	struct UpdateProbesBlock
	{
		SharedConstants::Handles shared;
		ShaderBindings::Handle maps[kMaps];
		ShaderBindings::Handle volumes[kVolumes.size()];
		ShaderBindings::Handle comparisonSampler;
		ShaderBindings::Latch shadows;
	};

	/** @brief The pass's D3D11 textures. A change registers the pass again. */
	struct Textures
	{
		std::array<winrt::com_ptr<ID3D11Texture2D>, kMaps> maps;
		std::array<winrt::com_ptr<ID3D11Texture3D>, kVolumes.size()> volumes;

		bool operator==(const Textures&) const = default;
	};

	/** @brief The pass's objects. Immutable. */
	struct UpdateSpec
	{
		std::shared_ptr<const ComputeProgram> program;
		std::shared_ptr<const org::LatchBlock> latch;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding sampler;
		std::array<std::shared_ptr<org::ExternalTextureResource>, kMaps> maps;
		std::array<std::shared_ptr<org::ExternalTextureResource>, kVolumes.size()> volumes;
	};

	struct UpdateBindings
	{
		SharedConstants::Bindings shared;
		std::array<org::DeclaredViewToken, kMaps> maps;
		std::array<org::DeclaredViewToken, kVolumes.size()> volumes;
	};

	struct UpdateFrame
	{
		std::shared_ptr<const UpdateSpec> spec;
		bool operator==(const UpdateFrame&) const = default;
	};

	class UpdateProbesPass final : public org::TypedRenderGraphPass<UpdateProbesPass, UpdateFrame, UpdateBindings>
	{
	public:
		explicit UpdateProbesPass(std::shared_ptr<const UpdateSpec> a_spec) :
			spec(std::move(a_spec)) {}

		UpdateBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			UpdateBindings bindings{ .shared = SharedConstants::Declare(a_builder, kSegment) };
			for (std::uint32_t map = 0; map < kMaps; ++map) {
				// The shader reads the cascades as one array.
				const org::SrvView view = map == kCascades ? org::SrvView{ .variant = static_cast<std::uint32_t>(org::SRVViewType::Texture2DArrayFull) } : org::SrvView{};
				bindings.maps[map] = a_builder.ShaderResource(spec->maps[map], view).View();
			}
			for (std::size_t volume = 0; volume < kVolumes.size(); ++volume)
				bindings.volumes[volume] = a_builder.UnorderedAccess(spec->volumes[volume]).View();
			return bindings;
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, spec.get()); }

		UpdateFrame Prepare(const UpdateBindings&, const org::PassPrepareContext&) const { return { spec }; }

		static void Record(const UpdateBindings& a_bindings, const UpdateFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& spec = *a_frame.spec;
			UpdateProbesBlock block{ .shared = SharedConstants::Index(a_recording, a_bindings.shared) };
			for (std::uint32_t map = 0; map < kMaps; ++map)
				block.maps[map] = a_recording.Index(a_bindings.maps[map]);
			for (std::size_t volume = 0; volume < kVolumes.size(); ++volume)
				block.volumes[volume] = a_recording.Index(a_bindings.volumes[volume]);
			block.comparisonSampler = spec.sampler.Index();
			block.shadows = ShaderBindings::LatchOf(*spec.latch, a_recording.Run(), 0);
			spec.gate->Dispatch(a_recording, *spec.program, ShaderBindings::Data(block), 0);
		}

	private:
		std::shared_ptr<const UpdateSpec> spec;
	};

	class Extension final : public org::RenderGraph::IRenderGraphExtension
	{
	public:
		explicit Extension(std::shared_ptr<const UpdateSpec> a_spec) :
			spec(std::move(a_spec)) {}

		void PrepareForBuild(org::RenderGraph& a_graph) override
		{
			SharedConstants::Register(a_graph, kSegment);
			for (std::uint32_t map = 0; map < kMaps; ++map)
				a_graph.RegisterResource(org::ResourceIdentifier(kMapNames[map]), spec->maps[map]);
			for (std::size_t volume = 0; volume < kVolumes.size(); ++volume)
				a_graph.RegisterResource(org::ResourceIdentifier(kVolumes[volume].name), spec->volumes[volume]);
		}

		void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
		{
			auto upload = org::RenderGraph::ExternalPassDesc::Compute("cs.skylighting.shared-constants", SharedConstants::MakeUploadPass(kSegment));
			auto update = org::RenderGraph::ExternalPassDesc::Compute("cs.skylighting.update-probes", std::make_shared<UpdateProbesPass>(spec));
			upload.keepOrder = update.keepOrder = true;
			a_passes.push_back(std::move(upload));
			a_passes.push_back(std::move(update));
		}

	private:
		std::shared_ptr<const UpdateSpec> spec;
	};

	template <class Texture, class View>
	winrt::com_ptr<Texture> TextureOf(View* a_view)
	{
		if (!a_view)
			return nullptr;
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		return resource.try_as<Texture>();
	}
}

struct ORGSkylighting::Impl
{
	RenderGraph::Programs::Compute program;
	bool programReverseZ = false;
	org::OwnedDescriptorBinding sampler;
	Textures textures;
	// Null while the textures cannot be imported.
	std::shared_ptr<const UpdateSpec> current;

	/** @brief Puts the pass for the textures on the graph in place of the current one. */
	void Register()
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (current) {
			runtime.Host()->RemoveExtension(kClientId);
			runtime.ReleaseAfterGpu(std::exchange(current, nullptr));
		}
		auto spec = std::make_shared<UpdateSpec>();
		spec->program = program.Get();
		spec->sampler = sampler;
		spec->latch = org::LatchBlock::Create("Skylighting::ShadowsLatch", static_cast<std::uint32_t>(sizeof(Shadows)));
		spec->gate = RenderGraph::RunGate::Create("Skylighting::UpdateGate");
		if (!spec->gate)
			return;
		for (std::uint32_t map = 0; map < kMaps; ++map) {
			spec->maps[map] = RenderGraph::ImportD3D11Depth(textures.maps[map].get(), kMapNames[map]);
			if (!spec->maps[map]) {
				logger::warn("[ORG] Skylighting: {} could not be put on the graph; the probe update stays on D3D11", kMapNames[map]);
				return;
			}
		}
		for (std::size_t volume = 0; volume < kVolumes.size(); ++volume) {
			const auto& [name, format, channels] = kVolumes[volume];
			spec->volumes[volume] = RenderGraph::ImportD3D11Volume(textures.volumes[volume].get(), format, channels, true, name);
			if (!spec->volumes[volume]) {
				logger::warn("[ORG] Skylighting: {} could not be put on the graph; the probe update stays on D3D11", name);
				return;
			}
		}
		runtime.Host()->AddExtension(kClientId, [weak = std::weak_ptr<const UpdateSpec>(spec)] { return std::make_unique<Extension>(weak.lock()); },
			{ static_cast<std::uint32_t>(kSegment) });
		current = std::move(spec);
		D3D11_TEXTURE3D_DESC desc{};
		textures.volumes[0]->GetDesc(&desc);
		logger::info("[ORG] Skylighting: the probe update is on the graph ({}x{}x{} probes)", desc.Width, desc.Height, desc.Depth);
	}
};

ORGSkylighting::ORGSkylighting() = default;
ORGSkylighting::~ORGSkylighting() = default;

ORGSkylighting& ORGSkylighting::Get()
{
	// Never destroyed: its pipeline belongs to DXVK's device, which may be gone at process exit.
	static auto* skylighting = new ORGSkylighting();
	return *skylighting;
}

void ORGSkylighting::Setup()
{
	auto& runtime = RenderGraphRuntime::Get();
	if (impl || !runtime.IsActive())
		return;
	auto state = std::make_unique<Impl>();
	state->programReverseZ = globals::features::reverseZ.IsActive();
	ComputeProgram::Desc desc{ .source = kShader, .constantWords = ShaderBindings::Words<UpdateProbesBlock>(), .commonDefines = false };
	// Skylighting::CompileComputeShaders's defines, and the ones every compute shader of CSX gets.
	desc.defines.push_back({ L"VR", L"" });
	desc.defines.push_back({ L"COMPUTESHADER", L"" });
	if (state->programReverseZ)
		desc.defines.push_back({ L"REVERSE_Z", L"1" });
	state->program = RenderGraph::Programs::Queue("Skylighting", std::move(desc));
	// Skylighting::comparisonSampler.
	state->sampler = ShaderBindings::CreateSampler({ .compareEnable = true, .compareOp = rhi::CompareOp::LessEqual, .reduction = rhi::ReductionMode::Comparison });
	if (!state->program || !state->sampler) {
		logger::warn("[ORG] Skylighting stays on D3D11: {}", state->program ? "its sampler could not be made" : "the graph has no shader compiler");
		return;
	}
	impl = std::move(state);
	runtime.ReleaseAtShutdown([this] { impl.reset(); });
}

bool ORGSkylighting::Update(const Frame& a_frame)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!impl || !runtime.IsActive() || !SharedConstants::Ready() || !impl->program.Ready() ||
		impl->programReverseZ != globals::features::reverseZ.IsActive())
		return false;
	Textures textures;
	textures.maps[kOcclusion] = TextureOf<ID3D11Texture2D>(a_frame.occlusion);
	textures.maps[kZenith] = TextureOf<ID3D11Texture2D>(a_frame.zenith);
	// Frames without cascades keep the last ones bound, unread.
	textures.maps[kCascades] = a_frame.cascades ? TextureOf<ID3D11Texture2D>(a_frame.cascades) : impl->textures.maps[kCascades];
	for (std::size_t volume = 0; volume < kVolumes.size(); ++volume)
		textures.volumes[volume] = TextureOf<ID3D11Texture3D>(a_frame.volumes[volume]);
	if (!std::ranges::all_of(textures.maps, [](const auto& a_map) { return static_cast<bool>(a_map); }) ||
		!std::ranges::all_of(textures.volumes, [](const auto& a_volume) { return static_cast<bool>(a_volume); }))
		return false;
	try {
		if (textures != impl->textures) {
			impl->textures = std::move(textures);
			impl->Register();
		}
	} catch (const std::exception& error) {
		logger::error("[ORG] Skylighting: {}", error.what());
		return false;
	}
	if (!impl->current)
		return false;
	const auto& spec = *impl->current;
	return runtime.ExecuteEpoch(kSegment, [&](org::RenderGraph&) {
		SharedConstants::Commit(kSegment);
		spec.latch->WriteValue(RenderGraph::RunGate::Current(), 0, a_frame.shadows);
		spec.gate->OpenDispatch(0, a_frame.groups[0], a_frame.groups[1], a_frame.groups[2]);
	});
}
#else
#	include "Features/Skylighting/ORGSkylighting.h"

struct ORGSkylighting::Impl
{
};
ORGSkylighting::ORGSkylighting() = default;
ORGSkylighting::~ORGSkylighting() = default;
ORGSkylighting& ORGSkylighting::Get()
{
	static ORGSkylighting skylighting;
	return skylighting;
}
void ORGSkylighting::Setup() {}
bool ORGSkylighting::Update(const Frame&) { return false; }
#endif
