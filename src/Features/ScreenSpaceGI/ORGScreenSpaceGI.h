#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <span>

/**
 * @brief Screen Space GI as render graph passes in one epoch: ambient occlusion, indirect light, the denoiser with its history, the
 * passes that share results between the eyes, and the masked centre pass. Without the render graph every call does nothing and
 * returns false, and the feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0); the stereo and centre passes are CSX's own. CSX's feature still owns the
 * textures, as D3D11 textures that the graph imports, because sampling with OpenComposite's profile stays on D3D11. Render thread.
 */
class ORGScreenSpaceGI
{
public:
	static ORGScreenSpaceGI& Get();

	enum class Stereo
	{
		None,
		Reproject,  // the right eye takes over what the left eye computed
		Sync        // each eye blends in the other
	};

	enum class Center
	{
		None,
		Only,    // occlusion in the mask's rectangle of each eye, and nothing outside
		Blended  // the same, faded out towards the rectangle's edge
	};

	/** @brief What the passes and their shaders are made for. */
	struct Variant
	{
		int resolutionMode = 0;  // 0 full, 1 half, 2 quarter
		bool adaptiveSampling = false;
		bool indirectLight = false;
		bool specular = false;
		bool denoiser = false;
		bool blur = false;
		Stereo stereo = Stereo::None;
		Center center = Center::None;

		bool operator==(const Variant&) const = default;
	};

	/** @brief Textures the passes alternate between. Index 0 gets the result; HistoryIndex is what the next frame reads. */
	using Pair = std::array<ID3D11Texture2D*, 2>;

	/** @brief What a variant does not use may be null. */
	struct Frame
	{
		Variant variant;
		ID3D11ShaderResourceView* depth = nullptr;
		ID3D11ShaderResourceView* normalRoughness = nullptr;
		ID3D11ShaderResourceView* sceneColor = nullptr;
		ID3D11ShaderResourceView* motionVectors = nullptr;
		ID3D11Texture2D* noise = nullptr;
		ID3D11Texture2D* workingDepth = nullptr;
		ID3D11Texture2D* normals = nullptr;
		ID3D11Texture2D* unfilteredRadiance = nullptr;
		ID3D11Texture2D* radiance = nullptr;
		ID3D11Texture2D* previousGeometry = nullptr;
		ID3D11Texture2D* centerAO = nullptr;
		Pair ao{}, ilY{}, ilCoCg{}, specular{}, accumulatedFrames{};
		/** @brief ScreenSpaceGI::SSGICB, and for the centre passes once more with each eye's rectangle. */
		std::span<const std::byte> constants;
		std::array<std::span<const std::byte>, 2> centerConstants;
		std::array<std::uint32_t, 2> frameSize{};
		std::array<std::array<std::uint32_t, 2>, 2> centerSize{};
	};

	/** @brief Where the occlusion, light and specular histories are after a frame. The accumulated frames are always in index 0. */
	static constexpr std::uint32_t HistoryIndex(int a_resolutionMode) { return a_resolutionMode != 0 ? 1 : 0; }

	/** @brief At SetupResources: compiles the chain's programs for the current settings. */
	void Setup(const Variant& a_variant);

	/** @brief Whether Run would find its programs. Asking for a new variant starts compiling it. */
	bool Ready(const Variant& a_variant);

	/** @brief Writes the frame's results. False when the graph cannot do it; the caller then uses D3D11. */
	bool Run(const Frame& a_frame);

private:
	ORGScreenSpaceGI();
	~ORGScreenSpaceGI();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
