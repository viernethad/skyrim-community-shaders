#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/IBL/ORGIBL.h"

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
#	include <Render/OwnedDescriptorBinding.h>
#	include <Render/PassBuilders.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <RenderPasses/Base/TypedRenderGraphPass.h>
#	include <Resources/ExternalTextureResource.h>
#	include <rhi_helpers.h>

namespace
{
	constexpr const char* kClientId = "cs.ibl";
	constexpr const char* kShader = "IBL/DiffuseIBLCS.hlsl";

	// The gate's entries and the order of the projections.
	constexpr std::uint32_t kEnvEntry = 0;
	constexpr std::uint32_t kSkyEntry = 1;
	constexpr std::uint32_t kEntries = 2;
	constexpr const char* kPassNames[kEntries]{ "cs.ibl.env-sh", "cs.ibl.sky-sh" };
	constexpr const char* kSourceNames[kEntries]{ "IBL::EnvCubemap", "IBL::SkyCubemap" };
	constexpr const char* kTargetNames[kEntries]{ "IBL::EnvIBL", "IBL::SkyIBL" };

	// In DIFFUSE_IBL_RESOURCES order.
	struct DiffuseIBLBlock
	{
		ShaderBindings::Handle envTexture, iblTexture, linearSampler;
	};

	/** @brief A projection's D3D11 textures. The source is null until the feature has had one. */
	struct Textures
	{
		winrt::com_ptr<ID3D11Texture2D> source, target;
		DXGI_FORMAT sourceFormat = DXGI_FORMAT_UNKNOWN;

		bool operator==(const Textures&) const = default;
	};

	/** @brief The passes' textures. A change registers the passes again. Immutable. */
	struct ProjectionSpec
	{
		struct Images
		{
			std::shared_ptr<org::ExternalTextureResource> source, target;
		};

		std::shared_ptr<const ComputeProgram> program;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		org::OwnedDescriptorBinding sampler;
		std::array<Textures, kEntries> textures;
		std::array<Images, kEntries> images;
	};

	struct ProjectionBindings
	{
		org::DeclaredViewToken source, target;
	};

	struct ProjectionFrame
	{
		std::shared_ptr<const ProjectionSpec> spec;
		std::uint32_t entry = 0;
		bool operator==(const ProjectionFrame&) const = default;
	};

	/** @brief One 16x16 group through its gate entry. */
	class ProjectionPass final : public org::TypedRenderGraphPass<ProjectionPass, ProjectionFrame, ProjectionBindings>
	{
	public:
		ProjectionPass(std::shared_ptr<const ProjectionSpec> a_spec, std::uint32_t a_entry) :
			spec(std::move(a_spec)), entry(a_entry) {}

		ProjectionBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			// A cube view of mip 0, as the D3D11 path samples it.
			return { a_builder.ShaderResource(spec->images[entry].source, { .variant = static_cast<std::uint32_t>(org::SRVViewType::TextureCube) }).View(),
				a_builder.UnorderedAccess(spec->images[entry].target).View() };
		}

		void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, spec.get()); a_out.push_back(entry); }

		ProjectionFrame Prepare(const ProjectionBindings&, const org::PassPrepareContext&) const { return { spec, entry }; }

		static void Record(const ProjectionBindings& a_bindings, const ProjectionFrame& a_frame, org::PassRecordContext& a_recording)
		{
			const auto& spec = *a_frame.spec;
			const DiffuseIBLBlock block{ a_recording.Index(a_bindings.source), a_recording.Index(a_bindings.target), spec.sampler.Index() };
			spec.gate->Dispatch(a_recording, *spec.program, ShaderBindings::Data(block), a_frame.entry);
		}

	private:
		std::shared_ptr<const ProjectionSpec> spec;
		std::uint32_t entry;
	};

	class Extension final : public org::RenderGraph::IRenderGraphExtension
	{
	public:
		explicit Extension(std::shared_ptr<const ProjectionSpec> a_spec) :
			spec(std::move(a_spec)) {}

		void PrepareForBuild(org::RenderGraph& a_graph) override
		{
			for (std::uint32_t entry = 0; entry < kEntries; ++entry) {
				if (!spec->images[entry].source)
					continue;
				a_graph.RegisterResource(org::ResourceIdentifier(kSourceNames[entry]), spec->images[entry].source);
				a_graph.RegisterResource(org::ResourceIdentifier(kTargetNames[entry]), spec->images[entry].target);
			}
		}

		void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
		{
			for (std::uint32_t entry = 0; entry < kEntries; ++entry) {
				if (!spec->images[entry].source)
					continue;
				auto pass = org::RenderGraph::ExternalPassDesc::Compute(kPassNames[entry], std::make_shared<ProjectionPass>(spec, entry));
				pass.keepOrder = true;
				a_passes.push_back(std::move(pass));
			}
		}

	private:
		std::shared_ptr<const ProjectionSpec> spec;
	};

	/** @brief The texture behind a view, or null when the view does not show a whole cube from mip 0. */
	winrt::com_ptr<ID3D11Texture2D> CubeOf(ID3D11ShaderResourceView* a_view, DXGI_FORMAT& a_format)
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
		a_view->GetDesc(&desc);
		if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURECUBE || desc.TextureCube.MostDetailedMip != 0)
			return nullptr;
		a_format = desc.Format;
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		return resource.try_as<ID3D11Texture2D>();
	}

	winrt::com_ptr<ID3D11Texture2D> TextureOf(ID3D11UnorderedAccessView* a_view)
	{
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		return resource.try_as<ID3D11Texture2D>();
	}
}

struct ORGIBL::Impl
{
	RenderGraph::Programs::Compute program;
	org::OwnedDescriptorBinding sampler;
	std::array<Textures, kEntries> wanted;
	// Null while the wanted textures cannot be imported.
	std::shared_ptr<const ProjectionSpec> current;
	bool reportedView = false;

	/** @brief Puts passes for the wanted textures on the graph in place of the current ones. */
	void Register()
	{
		auto& runtime = RenderGraphRuntime::Get();
		if (current) {
			runtime.Host()->RemoveExtension(kClientId);
			runtime.ReleaseAfterGpu(std::exchange(current, nullptr));
		}
		auto spec = std::make_shared<ProjectionSpec>();
		spec->program = program.Get();
		spec->sampler = sampler;
		spec->textures = wanted;
		spec->gate = RenderGraph::RunGate::Create("IBL::ProjectionGate", kEntries);
		if (!spec->gate)
			return;
		for (std::uint32_t entry = 0; entry < kEntries; ++entry) {
			const auto& [source, target, format] = wanted[entry];
			if (!source)
				continue;
			auto& images = spec->images[entry];
			images.source = RenderGraph::ImportD3D11Texture(source.get(), rhi::helpers::ToRHI(format), 4, false, kSourceNames[entry]);
			images.target = RenderGraph::ImportD3D11Texture(target.get(), rhi::Format::R16G16B16A16_Float, 4, true, kTargetNames[entry]);
			if (!images.source || !images.target) {
				logger::warn("[ORG] IBL: {} (format {}) could not be put on the graph; IBL stays on D3D11", kSourceNames[entry], static_cast<int>(format));
				return;
			}
		}
		runtime.Host()->AddExtension(kClientId, [weak = std::weak_ptr<const ProjectionSpec>(spec)] { return std::make_unique<Extension>(weak.lock()); },
			{ static_cast<std::uint32_t>(RenderGraphRuntime::Segment::ImageBasedLighting) });
		current = std::move(spec);
		logger::info("[ORG] IBL: SH projection is on the graph (environment: {}, sky: {})", wanted[kEnvEntry].source ? "yes" : "no source yet",
			wanted[kSkyEntry].source ? "yes" : "no source yet");
	}
};

ORGIBL::ORGIBL() = default;
ORGIBL::~ORGIBL() = default;

ORGIBL& ORGIBL::Get()
{
	// Never destroyed: its pipeline belongs to DXVK's device, which may be gone at process exit.
	static auto* ibl = new ORGIBL();
	return *ibl;
}

void ORGIBL::Setup(bool a_dynamicCubemaps)
{
	if (impl || !RenderGraphRuntime::Get().IsActive())
		return;
	ComputeProgram::Desc desc{ .source = kShader, .constantWords = ShaderBindings::Words<DiffuseIBLBlock>(), .commonDefines = false };
	// IBL::GetDiffuseIBLCS's defines, and the ones every shader of CSX gets.
	desc.defines.push_back({ L"VR", L"" });
	if (a_dynamicCubemaps)
		desc.defines.push_back({ L"DYNAMIC_CUBEMAPS", L"" });
	auto state = std::make_unique<Impl>();
	state->program = RenderGraph::Programs::Queue("IBL", std::move(desc));
	// Deferred::linearSampler.
	state->sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);
	if (!state->program || !state->sampler) {
		logger::warn("[ORG] IBL stays on D3D11: {}", state->program ? "its sampler could not be made" : "the graph has no shader compiler");
		return;
	}
	impl = std::move(state);
	RenderGraphRuntime::Get().ReleaseAtShutdown([this] { impl.reset(); });
}

bool ORGIBL::Project(const Projection* a_environment, const Projection& a_sky)
{
	if (!impl || !RenderGraphRuntime::Get().IsActive() || !impl->program.Ready())
		return false;
	const std::array<const Projection*, kEntries> projections{ a_environment, &a_sky };
	auto wanted = impl->wanted;
	for (std::uint32_t entry = 0; entry < kEntries; ++entry) {
		const auto* projection = projections[entry];
		// A source that is missing for some frames keeps its pass, whose gate stays shut.
		if (!projection || !projection->source)
			continue;
		wanted[entry].source = CubeOf(projection->source, wanted[entry].sourceFormat);
		wanted[entry].target = TextureOf(projection->target);
		if (!wanted[entry].source || !wanted[entry].target) {
			if (!std::exchange(impl->reportedView, true))
				logger::warn("[ORG] IBL: {} is no view of a whole cube; IBL stays on D3D11", kSourceNames[entry]);
			return false;
		}
	}
	try {
		if (wanted != impl->wanted) {
			impl->wanted = std::move(wanted);
			impl->Register();
		}
	} catch (const std::exception& error) {
		logger::error("[ORG] IBL: {}", error.what());
		return false;
	}
	if (!impl->current)
		return false;
	for (const auto* projection : projections) {
		if (projection && !projection->source) {
			constexpr float zero[4]{};
			globals::d3d::context->ClearUnorderedAccessViewFloat(projection->target, zero);
		}
	}
	return RenderGraphRuntime::Get().ExecuteEpoch(RenderGraphRuntime::Segment::ImageBasedLighting, [&](org::RenderGraph&) {
		for (std::uint32_t entry = 0; entry < kEntries; ++entry)
			if (projections[entry] && projections[entry]->source)
				impl->current->gate->OpenDispatch(entry, 1);
	});
}
#else
#	include "Features/IBL/ORGIBL.h"

struct ORGIBL::Impl
{
};
ORGIBL::ORGIBL() = default;
ORGIBL::~ORGIBL() = default;
ORGIBL& ORGIBL::Get()
{
	static ORGIBL ibl;
	return ibl;
}
void ORGIBL::Setup(bool) {}
bool ORGIBL::Project(const Projection*, const Projection&) { return false; }
#endif
