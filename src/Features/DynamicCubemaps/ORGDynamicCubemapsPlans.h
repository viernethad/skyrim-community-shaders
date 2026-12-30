#pragma once

// The textures of Dynamic Cubemaps on the render graph, and the plan of each of its passes.

#include "Features/DynamicCubemaps/ORGDynamicCubemapsPasses.h"

#include <Render/OwnedDescriptorBinding.h>
#include <Resources/Buffers/Buffer.h>
#include <Resources/PixelBuffer.h>

#include <bit>

namespace DynamicCubemapsGraph
{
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
}
