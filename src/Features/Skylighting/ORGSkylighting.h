#pragma once

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <memory>

/**
 * @brief Skylighting's probe update as a render graph pass. Without the render graph every call does nothing and returns false, and
 * the feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). The feature still owns the occlusion maps and the probe volumes, as
 * D3D11 textures that the graph imports: the engine draws the maps, its draws read the volumes, and the feature clears both. CS
 * makes graph textures of them, with a reset as a new version of each volume and a pass for each clear. CSX's update covers a range
 * of slices and keeps the roof coverage in the accumulation volume. Render thread.
 */
class ORGSkylighting
{
public:
	static ORGSkylighting& Get();

	/** @brief UpdateProbesShadows in UpdateProbesCS.hlsl. */
	struct Shadows
	{
		float shadowProj[32]{};     // two column-major matrices, as stored
		float splitDistances[4]{};  // end xy, start zw
	};
	static_assert(sizeof(Shadows) == 9 * 16);

	struct Frame
	{
		ID3D11ShaderResourceView* occlusion = nullptr;
		ID3D11ShaderResourceView* zenith = nullptr;
		/** @brief The sun's shadow cascades. Null while the frame has none; the feature's constants must then say so. */
		ID3D11ShaderResourceView* cascades = nullptr;
		Shadows shadows;
		/** @brief Probes, accumulation, shadow bitmask and shadow visibility. */
		std::array<ID3D11UnorderedAccessView*, 4> volumes{};
		std::array<std::uint32_t, 3> groups{};
	};

	/** @brief At SetupResources: compiles the update's program. */
	void Setup();

	/** @brief Updates the probes with the constants the feature has uploaded. False when the graph cannot do it; the caller then uses D3D11. */
	bool Update(const Frame& a_frame);

private:
	ORGSkylighting();
	~ORGSkylighting();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
