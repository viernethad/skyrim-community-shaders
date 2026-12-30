#pragma once

#include <cstdint>
#include <d3d11.h>
#include <memory>

/**
 * @brief Image Based Lighting's SH projection as render graph passes: each projects a cubemap into its SH texture. Without the
 * render graph every call does nothing and returns false, and the feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). The feature still owns the SH textures, as D3D11 textures that the
 * graph imports, because the engine's draws read them. CS publishes graph textures instead, runs the passes at its Prepass anchor
 * and caches the DALC ratio in a fourth texel; here Project runs them at once with CSX's own shader. Render thread.
 */
class ORGIBL
{
public:
	static ORGIBL& Get();

	/** @brief One cubemap and the SH texture it goes to. Without a source the target becomes zero, as a null view projects. */
	struct Projection
	{
		ID3D11ShaderResourceView* source = nullptr;
		ID3D11UnorderedAccessView* target = nullptr;
	};

	/** @brief At SetupResources: compiles the projection's program. */
	void Setup(bool a_dynamicCubemaps);

	/**
	 * @brief Projects this frame's cubemaps.
	 * @param a_environment Null when the DALC mode does not read the environment; its target then keeps its values.
	 * @return False when the graph cannot do it. The caller then runs both on D3D11.
	 */
	bool Project(const Projection* a_environment, const Projection& a_sky);

private:
	ORGIBL();
	~ORGIBL();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
