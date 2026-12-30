#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <span>

/**
 * @brief Screen Space GI's ambient occlusion chain as render graph passes in one epoch: prefiltered depth, prefiltered normals, AO and
 * upsample. Without the render graph every call does nothing and returns false, and the feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0), whose chain also has indirect light, the denoiser and its history.
 * CSX's feature still owns the textures, as D3D11 textures that the graph imports, because its other modes stay on D3D11. Render thread.
 */
class ORGScreenSpaceGI
{
public:
	static ORGScreenSpaceGI& Get();

	/** @brief The settings that the shaders are compiled for. */
	struct Variant
	{
		int resolutionMode = 0;  // 0 full, 1 half, 2 quarter
		bool adaptiveSampling = false;

		bool operator==(const Variant&) const = default;
	};

	struct Frame
	{
		Variant variant;
		ID3D11ShaderResourceView* depth = nullptr;
		ID3D11ShaderResourceView* normalRoughness = nullptr;
		ID3D11Texture2D* noise = nullptr;
		ID3D11Texture2D* workingDepth = nullptr;
		/** @brief The filtered normals. Not used at full resolution. */
		ID3D11Texture2D* normals = nullptr;
		/** @brief The AO before the upsample. Not used at full resolution. */
		ID3D11Texture2D* internalAO = nullptr;
		ID3D11Texture2D* outputAO = nullptr;
		/** @brief ScreenSpaceGI::SSGICB. */
		std::span<const std::byte> constants;
		std::array<std::uint32_t, 2> frameSize{};
	};

	/** @brief At SetupResources: compiles the chain's programs for the current settings. */
	void Setup(const Variant& a_variant);

	/** @brief Writes the frame's AO to outputAO. False when the graph cannot do it; the caller then uses D3D11. */
	bool Run(const Frame& a_frame);

private:
	ORGScreenSpaceGI();
	~ORGScreenSpaceGI();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
