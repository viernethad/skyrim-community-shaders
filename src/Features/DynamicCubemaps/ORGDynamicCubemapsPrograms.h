#pragma once

// The compute programs of Dynamic Cubemaps on the render graph, their push blocks, and the values a frame writes for them.

#include "Features/DynamicCubemaps/ORGDynamicCubemaps.h"
#include "RenderGraph/ComputeProgram.h"
#include "RenderGraph/ProgramService.h"
#include "RenderGraph/RenderGraphRuntime.h"
#include "RenderGraph/ShaderBindings.h"
#include "RenderGraph/SharedConstants.h"

#include <ORGModuleServices/Passes/GenerateMipsPass.h>

#include <array>
#include <cstddef>

namespace DynamicCubemapsGraph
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
	inline std::string ClientIdOf(Task a_task) { return fmt::format("cs.dyncubemaps.{}", static_cast<std::uint32_t>(a_task)); }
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
	inline Program QueueProgram(const char* a_source, bool a_reverseZ, const wchar_t* a_define = nullptr)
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
	inline std::shared_ptr<const Programs> QueuePrograms(bool a_reverseZ)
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
}
