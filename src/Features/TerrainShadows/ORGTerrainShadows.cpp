#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/TerrainShadows/ORGTerrainShadows.h"

#	include "RenderGraph/ComputeProgram.h"
#	include "RenderGraph/DxvkImageImport.h"
#	include "RenderGraph/ProgramService.h"
#	include "RenderGraph/RenderGraphRuntime.h"
#	include "RenderGraph/RunGate.h"
#	include "RenderGraph/ShaderBindings.h"

#	include <OpenRenderGraph/GraphHost.h>
#	include <OpenRenderGraph/OpenRenderGraph.h>
#	include <Render/LatchBlock.h>
#	include <Render/PassBuilders.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <RenderPasses/Base/TypedRenderGraphPass.h>
#	include <Resources/ExternalTextureResource.h>

namespace
{
	constexpr const char* kClientId = "cs.terrain-shadows";
	constexpr const char* kShader = "TerrainShadows/ShadowUpdate.cs.hlsl";
	// ShadowUpdate.cs.hlsl's NTHREADS, the pixels of one stripe along the light.
	constexpr std::uint32_t kStripeLength = 128;

	using Constants = TerrainShadows::ShadowUpdateCB;
	static_assert(sizeof(Constants) == 48, "ShadowUpdateConstants in ShadowUpdate.cs.hlsl is 48 bytes");

	// In SHADOW_UPDATE_RESOURCES order.
	struct ShadowUpdateBlock
	{
		ShaderBindings::Handle heightMap;
		ShaderBindings::Handle shadowHeights;
		ShaderBindings::Latch constants;
	};

	/** @brief One heightmap. Immutable, but for refreshing. */
	struct UpdateSpec
	{
		std::shared_ptr<const ComputeProgram> program;
		std::shared_ptr<const org::LatchBlock> latch;
		std::shared_ptr<const RenderGraph::RunGate> gate;
		std::shared_ptr<org::ExternalTextureResource> heightMap, shadowHeights;
		// The images belong to these.
		winrt::com_ptr<ID3D11Texture2D> d3d11HeightMap, d3d11ShadowHeights;
		std::uint32_t maxDispatches = 0;
		// Render thread. Whether the current run has more than one stripe.
		mutable bool refreshing = false;
	};

	struct UpdateBindings
	{
		org::DeclaredViewToken heightMap, shadowHeights;
	};

	struct UpdateFrame
	{
		std::shared_ptr<const UpdateSpec> spec;
		bool runs = true;
		bool operator==(const UpdateFrame&) const = default;
	};

	/** @brief One gated dispatch per stripe. Stripe 0 is the steady update; the refresh (stripes 1 and up) records nothing in other runs. */
	template <bool Refresh>
	class ShadowUpdatePass final : public org::TypedRenderGraphPass<ShadowUpdatePass<Refresh>, UpdateFrame, UpdateBindings>
	{
	public:
		explicit ShadowUpdatePass(std::shared_ptr<const UpdateSpec> a_spec) :
			spec(std::move(a_spec)) {}

		UpdateBindings Declare(org::PassBuilder& a_builder)
		{
			a_builder.PreferQueue(org::QueueKind::Graphics);
			return { a_builder.ShaderResource(spec->heightMap).View(), a_builder.UnorderedAccess(spec->shadowHeights).View() };
		}

		UpdateFrame Prepare(const UpdateBindings&, const org::PassPrepareContext&) const { return { spec, !Refresh || spec->refreshing }; }

		static void Record(const UpdateBindings& a_bindings, const UpdateFrame& a_frame, org::PassRecordContext& a_recording)
		{
			if (!a_frame.runs)
				return;
			const auto& spec = *a_frame.spec;
			const org::RunRef run = a_recording.Run();
			const std::uint32_t first = Refresh ? 1 : 0;
			const std::uint32_t end = Refresh ? spec.maxDispatches : (std::min)(1u, spec.maxDispatches);
			for (std::uint32_t i = first; i < end; ++i) {
				// Each stripe reads the one before it.
				if (i > first) {
					const rhi::GlobalBarrier global = rhi::FullMemoryBarrier();
					a_recording.Commands().Barriers(rhi::BarrierBatch{ {}, {}, { &global, 1 } });
				}
				const ShadowUpdateBlock block{ a_recording.Index(a_bindings.heightMap), a_recording.Index(a_bindings.shadowHeights),
					ShaderBindings::LatchOf(*spec.latch, run, i * static_cast<std::uint32_t>(sizeof(Constants))) };
				spec.gate->Dispatch(a_recording, *spec.program, ShaderBindings::Data(block), i);
			}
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
			a_graph.RegisterResource(org::ResourceIdentifier("TerrainShadows::HeightMap"), spec->heightMap);
			a_graph.RegisterResource(org::ResourceIdentifier("TerrainShadows::ShadowHeight"), spec->shadowHeights);
		}

		void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
		{
			const auto add = [&](const char* a_name, std::shared_ptr<org::RenderPass> a_pass) {
				auto pass = org::RenderGraph::ExternalPassDesc::Compute(a_name, std::move(a_pass));
				pass.keepOrder = true;
				a_passes.push_back(std::move(pass));
			};
			add("cs.terrain-shadows.update", std::make_shared<ShadowUpdatePass<false>>(spec));
			if (spec->maxDispatches > 1)
				add("cs.terrain-shadows.refresh", std::make_shared<ShadowUpdatePass<true>>(spec));
		}

	private:
		std::shared_ptr<const UpdateSpec> spec;
	};

	std::shared_ptr<org::ExternalTextureResource> Import(ID3D11Texture2D* a_texture, rhi::Format a_format, std::uint16_t a_channels, bool a_unorderedAccess, const char* a_name)
	{
		auto& runtime = RenderGraphRuntime::Get();
		DxvkOrgInteropResourceInfo info{};
		if (!a_texture || !runtime.DescribeResource(a_texture, info))
			return nullptr;
		org::TextureDescription desc{};
		desc.imageDimensions = { { info.image.extent.width, info.image.extent.height } };
		desc.channels = a_channels;
		desc.format = a_format;
		desc.hasSRV = true;
		desc.hasUAV = a_unorderedAccess;
		return RenderGraph::ImportDxvkTexture(runtime.Device(), info.image, desc, a_name);
	}

	/** @brief The graph's formats of the heightmaps in use. Undefined formats stay with the D3D11 path. */
	rhi::Format HeightFormat(DXGI_FORMAT a_format)
	{
		switch (a_format) {
		case DXGI_FORMAT_R16_UNORM:
			return rhi::Format::R16_UNorm;
		case DXGI_FORMAT_BC4_UNORM:
			return rhi::Format::BC4_UNorm;
		case DXGI_FORMAT_R32_FLOAT:
			return rhi::Format::R32_Float;
		default:
			return rhi::Format::Unknown;
		}
	}
}

struct ORGTerrainShadows::Impl
{
	std::shared_ptr<const ComputeProgram> program;
	std::shared_ptr<const UpdateSpec> current;
};

ORGTerrainShadows::ORGTerrainShadows() = default;
ORGTerrainShadows::~ORGTerrainShadows() = default;

ORGTerrainShadows& ORGTerrainShadows::Get()
{
	// Never destroyed: its pipeline belongs to DXVK's device, which may be gone at process exit.
	static auto* terrainShadows = new ORGTerrainShadows();
	return *terrainShadows;
}

void ORGTerrainShadows::Setup()
{
	if (impl || !RenderGraphRuntime::Get().IsActive())
		return;
	auto program = RenderGraph::Programs::Load({ .source = kShader, .constantWords = ShaderBindings::Words<ShadowUpdateBlock>(), .commonDefines = false });
	if (!program) {
		logger::warn("[ORG] Terrain Shadows stays on D3D11: its program could not be built");
		return;
	}
	impl = std::make_unique<Impl>();
	impl->program = std::move(program);
	RenderGraphRuntime::Get().ReleaseAtShutdown([this] { impl.reset(); });
}

bool ORGTerrainShadows::SetHeightmap(ID3D11Texture2D* a_heightMap, ID3D11Texture2D* a_shadowHeights)
{
	auto& runtime = RenderGraphRuntime::Get();
	if (!impl || !runtime.IsActive() || !a_heightMap || !a_shadowHeights)
		return false;
	if (impl->current) {
		runtime.Host()->RemoveExtension(kClientId);
		runtime.ReleaseAfterGpu(std::exchange(impl->current, nullptr));
	}
	D3D11_TEXTURE2D_DESC desc{};
	a_heightMap->GetDesc(&desc);
	const auto format = HeightFormat(desc.Format);
	if (format == rhi::Format::Unknown) {
		logger::info("[ORG] Terrain Shadows: a heightmap of format {} stays on D3D11", static_cast<int>(desc.Format));
		return false;
	}
	try {
		auto spec = std::make_shared<UpdateSpec>();
		spec->program = impl->program;
		spec->maxDispatches = ((std::max)(desc.Width, desc.Height) + kStripeLength - 1) / kStripeLength;
		spec->latch = org::LatchBlock::Create("TerrainShadows::UpdateLatch", spec->maxDispatches * static_cast<std::uint32_t>(sizeof(Constants)));
		// One entry per stripe.
		spec->gate = RenderGraph::RunGate::Create("TerrainShadows::UpdateGate", spec->maxDispatches);
		spec->heightMap = Import(a_heightMap, format, 1, false, "TerrainShadows::HeightMap");
		spec->shadowHeights = Import(a_shadowHeights, rhi::Format::R16G16_Float, 2, true, "TerrainShadows::ShadowHeight");
		if (!spec->gate || !spec->heightMap || !spec->shadowHeights) {
			logger::warn("[ORG] Terrain Shadows: the {}x{} heightmap could not be put on the graph and stays on D3D11", desc.Width, desc.Height);
			return false;
		}
		spec->d3d11HeightMap.copy_from(a_heightMap);
		spec->d3d11ShadowHeights.copy_from(a_shadowHeights);
		runtime.Host()->AddExtension(kClientId, [weak = std::weak_ptr<const UpdateSpec>(spec)] { return std::make_unique<Extension>(weak.lock()); },
			{ static_cast<std::uint32_t>(RenderGraphRuntime::Segment::TerrainShadows) });
		impl->current = std::move(spec);
	} catch (const std::exception& e) {
		logger::error("[ORG] Terrain Shadows: {}", e.what());
		return false;
	}
	logger::info("[ORG] Terrain Shadows: a {}x{} heightmap (format {}) is on the graph, up to {} stripes a refresh", desc.Width, desc.Height,
		static_cast<int>(desc.Format), impl->current->maxDispatches);
	return true;
}

bool ORGTerrainShadows::Submit(std::span<const Constants> a_dispatches, std::uint32_t a_groups)
{
	if (!impl || !impl->current || a_dispatches.empty() || !a_groups)
		return false;
	const auto& spec = *impl->current;
	const auto dispatches = a_dispatches.first((std::min)(a_dispatches.size(), std::size_t{ spec.maxDispatches }));
	return RenderGraphRuntime::Get().ExecuteEpoch(RenderGraphRuntime::Segment::TerrainShadows, [&](org::RenderGraph&) {
		spec.latch->Write(RenderGraph::RunGate::Current(), 0, std::as_bytes(dispatches));
		for (std::uint32_t i = 0; i < dispatches.size(); ++i)
			spec.gate->OpenDispatch(i, a_groups);
		spec.refreshing = dispatches.size() > 1;
	});
}
#else
#	include "Features/TerrainShadows/ORGTerrainShadows.h"

struct ORGTerrainShadows::Impl
{
};
ORGTerrainShadows::ORGTerrainShadows() = default;
ORGTerrainShadows::~ORGTerrainShadows() = default;
ORGTerrainShadows& ORGTerrainShadows::Get()
{
	static ORGTerrainShadows terrainShadows;
	return terrainShadows;
}
void ORGTerrainShadows::Setup() {}
bool ORGTerrainShadows::SetHeightmap(ID3D11Texture2D*, ID3D11Texture2D*) { return false; }
bool ORGTerrainShadows::Submit(std::span<const TerrainShadows::ShadowUpdateCB>, std::uint32_t) { return false; }
#endif
