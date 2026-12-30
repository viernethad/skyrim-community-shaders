#pragma once

#include "Features/ScreenSpaceShadows.h"

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <memory>

/**
 * @brief Screen Space Shadows' raymarch as a render graph pass, for both eyes at once. Without the render graph every call does
 * nothing and returns false, and the feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0), whose pass marches one eye. The feature still owns the shadow
 * texture, as a D3D11 texture that the graph imports, clears it, and works out Bend's dispatches for each eye; CSX's shader has a
 * program per eye. CS publishes a graph texture instead, clears it in a pass of its own and runs at its Prepass anchor. Render thread.
 */
class ORGScreenSpaceShadows
{
public:
	static ORGScreenSpaceShadows& Get();

	struct Frame
	{
		ID3D11ShaderResourceView* depth = nullptr;
		ID3D11UnorderedAccessView* output = nullptr;
		std::uint32_t sampleCount = 0;
		bool terrainBlendingDepth = false;
		float4 cameraData;
		const std::array<ScreenSpaceShadows::Dispatches, 2>& eyes;
	};

	/** @brief At SetupResources: queues the programs that the first frames will most likely use. */
	void Setup(std::uint32_t a_sampleCount, bool a_terrainBlendingDepth);

	/** @brief Marches both eyes. False when the graph cannot do it, also while programs for a new sample count are built. */
	bool Raymarch(const Frame& a_frame);

private:
	ORGScreenSpaceShadows();
	~ORGScreenSpaceShadows();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
