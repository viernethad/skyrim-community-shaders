#pragma once

#include <array>
#include <cstdint>
#include <d3d11.h>
#include <memory>

/**
 * @brief Dynamic Cubemaps' update on the render graph. Without the render graph every call does nothing and returns false, and the
 * feature uses D3D11.
 *
 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0). All of the feature's work is one recording whose dispatches are
 * indirect: an epoch's commit writes the group counts of the task that runs now and leaves the others zero. CS decides the steps of
 * a frame itself. In CSX the feature keeps its cycle of tasks and its cadence, and each task is an epoch.
 * The feature also keeps its cubemaps, as D3D11 textures that the graph imports, so a task can fall back to D3D11 with the history
 * intact. Only the BC6H blocks and the lighting state belong to the graph. Render thread.
 */
class ORGDynamicCubemaps
{
public:
	static ORGDynamicCubemaps& Get();

	/** @brief UpdateCubemapConstants in CaptureCommon.hlsli, and DynamicCubemaps::UpdateCubemapCB. */
	struct CaptureConstants
	{
		float cameraPosAdjustDelta[3]{};
		std::uint32_t captureFlags = 0;
		std::uint32_t captureIndex = 0;
		float captureDeltaTime = 0;
		std::uint32_t resetCapture = 0;
		std::uint32_t padding = 0;
	};
	static_assert(sizeof(CaptureConstants) == 32);

	/** @brief The textures of the environment's cubemap or of the reflections'. */
	struct Cubemap
	{
		ID3D11Texture2D* capture = nullptr;
		ID3D11Texture2D* raw = nullptr;
		ID3D11Texture2D* position = nullptr;
		ID3D11Texture2D* published = nullptr;
		ID3D11Texture2D* publishedBC6H = nullptr;
	};

	struct Textures
	{
		std::array<Cubemap, 2> cubemaps;  // the environment, the reflections
		ID3D11Texture2D* inferred = nullptr;
		ID3D11Texture2D* filtered = nullptr;
		/** @brief The engine's reflections cubemap. */
		ID3D11ShaderResourceView* engineReflections = nullptr;
		ID3D11ShaderResourceView* defaultCubemap = nullptr;
	};

	enum class Task
	{
		Capture,
		Infer,
		Irradiance,
		Compress
	};

	struct Step
	{
		Task task = Task::Capture;
		bool reflections = false;
		/** @brief The reflections are captured with the environment's rules. */
		bool fakeReflections = false;
		/** @brief For Capture only. */
		ID3D11ShaderResourceView* depth = nullptr;
		ID3D11ShaderResourceView* scene = nullptr;
		CaptureConstants constants;
	};

	/** @brief At SetupResources: compiles the programs. */
	void Setup();

	/** @brief Runs one task with the constants CSX has uploaded. False when the graph cannot do it; the caller then uses D3D11. */
	bool Run(const Textures& a_textures, const Step& a_step);

private:
	ORGDynamicCubemaps();
	~ORGDynamicCubemaps();

	struct Impl;
	std::unique_ptr<Impl> impl;
};
