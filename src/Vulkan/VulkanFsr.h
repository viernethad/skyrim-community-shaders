#pragma once

#ifdef CSX_VULKAN_ENABLED

#	include "Vulkan/DxvkInterop.h"

#	include <FidelityFX/api/include/ffx_api.h>
#	include <FidelityFX/api/include/ffx_api_loader.h>
#	include <FidelityFX/upscalers/include/ffx_upscale.h>

#	include <array>
#	include <cstdint>
#	include <optional>
#	include <span>
#	include <vector>

/**
 * AMD's FSR upscaler on DXVK's own Vulkan device, for both eyes in one submission.
 *
 * Follows Community Shaders, which records its upscaler on DXVK's device instead of sharing textures
 * with Direct3D 12 (branch codex/vulkan-clean, GPL-3.0). There Streamline sits in between; here AMD's
 * library is called directly through its published interface (FSR SDK 2.4). Nothing is copied: the
 * library reads and writes the game's textures.
 *
 * Off by default. CSX_FSR_VULKAN=1 in the environment turns it on. Any failure turns it off for the
 * session and the caller goes on with its Direct3D 12 or Direct3D 11 path.
 */
class VulkanFsr
{
public:
	struct Size
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		bool operator==(const Size&) const = default;
	};

	/** What a context is made for. Another setup makes new contexts, which start without history. */
	struct Setup
	{
		Size render;
		Size display;
		std::uint32_t flags = 0;  // FFX_UPSCALE_ENABLE_...
		bool newestVersion = true;  // FSR 4 where the card allows it; otherwise the newest FSR 3
		bool operator==(const Setup&) const = default;
	};

	struct Eye
	{
		std::uint32_t index = 0;
		ID3D11Resource* color = nullptr;
		ID3D11Resource* depth = nullptr;
		ID3D11Resource* motionVectors = nullptr;
		ID3D11Resource* reactiveMask = nullptr;
		ID3D11Resource* transparencyMask = nullptr;
		ID3D11Resource* output = nullptr;
		ffxDispatchDescUpscale parameters{};  // Everything but the textures and the command list
	};

	static VulkanFsr& Get();
	static bool IsRequested();
	/** Requested, and nothing has failed in this session. Direct3D 12 needs no upscaler of its own then. */
	static bool IsInUse();

	/**
	 * Render thread only. False: use another path, which overwrites the outputs.
	 * a_mayCreateContexts: creating them compiles shaders, which the caller may want to put off.
	 */
	bool Upscale(const Setup& a_setup, std::span<const Eye> a_eyes, bool a_mayCreateContexts, ID3D11Device* a_device, ID3D11DeviceContext* a_context);

private:
	static constexpr std::size_t kEyes = 2;

	/** Contexts of an earlier setup, kept until the card has surely finished with them. */
	struct Retired
	{
		std::array<ffxContext, kEyes> contexts{};
		std::uint64_t frame = 0;
	};

	bool LoadLibraries();
	bool CreateContexts(const Setup& a_setup);
	std::uint64_t FindNewestFsr3();
	void DestroyRetired();
	ID3D11Resource* GetWritableOutput(const Eye& a_eye, ID3D11Device* a_device);
	bool Fail(const char* a_reason, long long a_code = 0);

	ffxFunctions amd{};
	bool loaded = false;
	bool failed = false;
	std::uint64_t upscaled = 0, notServed = 0;
	std::optional<Setup> setup;
	std::array<ffxContext, kEyes> contexts{};
	std::vector<Retired> retired;
	std::array<winrt::com_ptr<ID3D11Texture2D>, kEyes> ownOutputs;
	std::uint64_t frame = 0;
};

#endif
