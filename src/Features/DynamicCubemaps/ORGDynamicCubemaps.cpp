#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Features/DynamicCubemaps/ORGDynamicCubemaps.h"
#	include "Features/DynamicCubemaps/ORGDynamicCubemapsPlans.h"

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

using namespace DynamicCubemapsGraph;

namespace
{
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

	/** @brief The inputs and own textures on the graph. Null if one cannot be imported. */
	std::shared_ptr<const Spec> MakeSpec() const
	{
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
		for (std::uint32_t cubemap = 0; cubemap < 2; ++cubemap) {
			const auto& from = inputs.cubemaps[cubemap];
			auto& to = spec->cubemaps[cubemap];
			const std::string suffix = cubemap ? "Reflections" : "";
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
			return nullptr;
		spec->resources.push_back({ "DynamicCubemaps::CaptureLightingState", owned->lightingState, Task::Capture });
		for (std::uint32_t mip = 0; mip < owned->mips; ++mip)
			spec->resources.push_back({ fmt::format("DynamicCubemaps::BC6HBlocks mip{}", mip), owned->blocks[mip], Task::Compress });
		spec->resources.push_back({ "DynamicCubemaps::EnvInferredChain", owned->inferredChain, Task::Irradiance });
		return spec;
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

		auto spec = MakeSpec();
		if (!spec)
			return;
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
	for (std::uint32_t cubemap = 0; cubemap < 2; ++cubemap) {
		const auto& from = a_textures.cubemaps[cubemap];
		inputs.cubemaps[cubemap] = { Keep(from.capture), Keep(from.raw), Keep(from.position), Keep(from.published), Keep(from.publishedBC6H) };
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
	} catch (const std::exception& error) {
		logger::error("[ORG] Dynamic Cubemaps: {}", error.what());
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
