#pragma once

#include "Features/TerrainShadows.h"

#include <cstdint>
#include <d3d11.h>
#include <memory>
#include <span>

/**
 * @brief Terrain Shadows' shadow update as render graph passes. The feature decides the stripes and their constants, and this
 * class only runs them. Without the render graph every call does nothing and returns false, and the feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). The feature still owns both textures, as D3D11 textures that the
 * graph imports: the engine's draws read the shadow heights at t60. CS declares them on its frame variables instead, and runs the
 * passes at its EarlyPrepass anchor; here Submit runs them at once. Render thread.
 */
class ORGTerrainShadows
{
public:
	static ORGTerrainShadows& Get();

	/** @brief At SetupResources: compiles the update's program. */
	void Setup();

	/** @brief Takes a new heightmap and its shadow height map of the same size. False when the graph cannot run its update. */
	bool SetHeightmap(ID3D11Texture2D* a_heightMap, ID3D11Texture2D* a_shadowHeights);

	/**
	 * @brief Runs this frame's dispatches, one constants entry each. Entries beyond a full refresh are dropped.
	 * @return False when no heightmap is on the graph or the epoch failed.
	 */
	bool Submit(std::span<const TerrainShadows::ShadowUpdateCB> a_dispatches, std::uint32_t a_groups);

private:
	ORGTerrainShadows();
	~ORGTerrainShadows();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
