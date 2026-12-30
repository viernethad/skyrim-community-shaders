#pragma once

// Which passes Screen Space GI has on the render graph for a set of options, and which textures each reads and writes.
// No graph object is made here; that is ORGScreenSpaceGI.cpp's job.

#include "Features/ScreenSpaceGI/ORGScreenSpaceGI.h"
#include "RenderGraph/ComputeProgram.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace ScreenSpaceGIPlan
{
	constexpr std::uint32_t kMips = 5;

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

	/** @brief A rectangle in the middle of each eye at full resolution, alone or blended over the picture of the main passes. */
	inline void AddCenterSteps(Plan& a_plan, bool a_blended)
	{
		for (const auto step : { kCenterGiLeft, kCenterGiRight }) {
			auto& views = a_plan.steps[step];
			views.resize(15);
			views[0] = View{ kWorkingDepth };
			views[1] = View{ kNormalRoughness };
			views[3] = View{ kNoise };
			views[10] = View{ a_blended ? kCenterAO : kAO, true };
		}
		if (a_blended)
			for (const auto step : { kCenterBlendLeft, kCenterBlendRight })
				a_plan.steps[step] = { View{ static_cast<Image>(kAO + 1) }, View{ kCenterAO }, View{ kAO, true } };
	}

	inline void AddWrittenMips(StepViews& a_views, Image a_image, std::uint32_t a_used)
	{
		for (std::uint32_t mip = 0; mip < kMips; ++mip)
			a_views.push_back(mip < a_used ? std::optional(View{ a_image, true, mip }) : std::nullopt);
	}

	inline std::optional<View> When(bool a_condition, View a_view) { return a_condition ? std::optional(a_view) : std::nullopt; }

	/** @brief The results on their way through a variant's passes. The passes must be added in the order they run in. */
	struct Chains
	{
		Chain ao, ilY, ilCoCg, specular, accumulatedFrames;

		explicit Chains(const Variant& a_variant) :
			Chains(ORGScreenSpaceGI::HistoryIndex(a_variant.resolutionMode), a_variant.denoiser, a_variant.stereo != Stereo::None, a_variant.indirectLight && a_variant.blur) {}

	private:
		Chains(std::uint32_t a_history, bool a_denoiser, bool a_stereo, bool a_blur) :
			ao(kAO, a_history, a_denoiser, 1 + a_denoiser + a_stereo),
			ilY(kIlY, a_history, a_denoiser, 1 + a_denoiser + a_stereo + a_blur),
			ilCoCg(kIlCoCg, a_history, a_denoiser, 1 + a_denoiser + a_stereo + a_blur),
			specular(kSpecular, a_history, a_denoiser, 1 + a_denoiser),
			accumulatedFrames(kAccumulatedFrames, 0, a_denoiser, 1 + a_blur) {}
	};

	/** @brief Brings last frame's results to this frame's view, and gathers the light the rays will find. */
	inline void AddRadianceDisocclusion(Plan& a_plan, Chains& a_chains, const Variant& a_variant)
	{
		const bool light = a_variant.indirectLight, denoiser = a_variant.denoiser, specular = a_variant.indirectLight && a_variant.specular;
		auto& views = a_plan.steps[kRadianceDisocc];
		views = { When(light, { kSceneColor }), View{ kWorkingDepth }, When(denoiser, { kPreviousGeometry }), When(denoiser, { kMotionVectors }),
			When(denoiser, a_chains.accumulatedFrames.Read()), When(denoiser, a_chains.ao.Read()), When(denoiser && light, a_chains.ilY.Read()), When(denoiser && light, a_chains.ilCoCg.Read()),
			When(denoiser && specular, a_chains.specular.Read()), When(light, { kDepth }), When(light, { kUnfilteredRadiance, true }) };
		views.resize(16);
		if (denoiser) {
			views[11] = a_chains.accumulatedFrames.Write();
			views[12] = a_chains.ao.Write();
			if (light) {
				views[13] = a_chains.ilY.Write();
				views[14] = a_chains.ilCoCg.Write();
				// The shader writes it, as zero, without specular light too.
				views[15] = a_chains.specular.Write();
			}
		}
	}

	/** @brief The ray march. Its shader has a fixed list, so unused entries stay empty. */
	inline void AddRayMarch(Plan& a_plan, Chains& a_chains, const Variant& a_variant)
	{
		const bool light = a_variant.indirectLight, denoiser = a_variant.denoiser, specular = a_variant.indirectLight && a_variant.specular, reduced = a_variant.resolutionMode != 0;
		auto& views = a_plan.steps[kGi];
		views = { View{ kWorkingDepth }, View{ kNormalRoughness }, When(light, { kRadiance }), View{ kNoise }, When(denoiser, a_chains.accumulatedFrames.Read()),
			When(denoiser, a_chains.ao.Read()), When(denoiser && light, a_chains.ilY.Read()), When(denoiser && light, a_chains.ilCoCg.Read()), When(denoiser && specular, a_chains.specular.Read()),
			// At full resolution the shader without light takes its normals from the G-buffer.
			When(light || reduced, { kNormals }) };
		views.push_back(a_chains.ao.Write());
		views.push_back(When(light, light ? a_chains.ilY.Write() : View{}));
		views.push_back(When(light, light ? a_chains.ilCoCg.Write() : View{}));
		views.push_back(When(specular, light ? a_chains.specular.Write() : View{}));
		views.push_back(When(denoiser, { kPreviousGeometry, true }));
	}

	/** @brief Lets each eye use what the other one saw. */
	inline void AddEyeSharing(Plan& a_plan, Chains& a_chains, const Variant& a_variant, Step a_step)
	{
		const bool light = a_variant.indirectLight;
		auto& views = a_plan.steps[a_step];
		views = { View{ kWorkingDepth }, a_chains.ao.Read(), When(light, a_chains.ilY.Read()), When(light, a_chains.ilCoCg.Read()) };
		views.push_back(a_chains.ao.Write());
		views.push_back(When(light, light ? a_chains.ilY.Write() : View{}));
		views.push_back(When(light, light ? a_chains.ilCoCg.Write() : View{}));
	}

	/** @brief Blurs the indirect light. */
	inline void AddBlur(Plan& a_plan, Chains& a_chains, const Variant& a_variant)
	{
		const bool denoiser = a_variant.denoiser;
		auto& views = a_plan.steps[kBlur];
		views = { View{ kWorkingDepth }, View{ kNormalRoughness }, When(denoiser, a_chains.accumulatedFrames.Read()), a_chains.ilY.Read(), a_chains.ilCoCg.Read() };
		views.push_back(When(denoiser, denoiser ? a_chains.accumulatedFrames.Write() : View{}));
		views.push_back(a_chains.ilY.Write());
		views.push_back(a_chains.ilCoCg.Write());
	}

	/** @brief Brings the reduced results to full resolution. */
	inline void AddUpsampling(Plan& a_plan, Chains& a_chains, const Variant& a_variant)
	{
		const bool light = a_variant.indirectLight, specular = a_variant.indirectLight && a_variant.specular;
		a_plan.steps[kUpsample] = { View{ kWorkingDepth }, a_chains.ao.Read(), When(light, a_chains.ilY.Read()), When(light, a_chains.ilCoCg.Read()), When(specular, a_chains.specular.Read()),
			View{ kAO, true }, When(light, { kIlY, true }), When(light, { kIlCoCg, true }), When(specular, { kSpecular, true }) };
	}

	/** @brief Which passes a variant has, and what each reads and writes. A step without views is not part of the variant. */
	inline Plan MakePlan(const Variant& a_variant)
	{
		Plan plan;
		plan.steps[kPrefilterDepths] = { View{ kDepth } };
		AddWrittenMips(plan.steps[kPrefilterDepths], kWorkingDepth, kMips);
		if (a_variant.center != Center::None) {
			AddCenterSteps(plan, a_variant.center == Center::Blended);
			return plan;
		}

		const bool light = a_variant.indirectLight, reduced = a_variant.resolutionMode != 0;
		Chains chains(a_variant);
		if (light || a_variant.denoiser)
			AddRadianceDisocclusion(plan, chains, a_variant);
		if (light) {
			plan.steps[kPrefilterRadiance] = { View{ kUnfilteredRadiance } };
			AddWrittenMips(plan.steps[kPrefilterRadiance], kRadiance, kMips);
		}
		if (light || reduced) {
			plan.steps[kPrefilterNormal] = { View{ kNormalRoughness } };
			AddWrittenMips(plan.steps[kPrefilterNormal], kNormals, light ? kMips : 1);
		}
		AddRayMarch(plan, chains, a_variant);
		if (a_variant.stereo == Stereo::Reproject)
			AddEyeSharing(plan, chains, a_variant, kReproject);
		if (light && a_variant.blur)
			AddBlur(plan, chains, a_variant);
		if (a_variant.stereo == Stereo::Sync)
			AddEyeSharing(plan, chains, a_variant, kStereoSync);
		if (reduced)
			AddUpsampling(plan, chains, a_variant);
		plan.copyAccumulatedFrames = chains.accumulatedFrames.EndsOutsideHistory();
		return plan;
	}

	using Defines = decltype(ComputeProgram::Desc::defines);

	/** @brief ScreenSpaceGI::CompileComputeShaders's defines, and the ones every compute shader of CSX gets. */
	inline Defines DefinesOf(const Variant& a_variant, std::uint32_t a_step, bool a_reverseZ)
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
}
