#pragma once

/**
 * Lets Skyrim VR render through the DXVK build that ships next to this plugin, so that
 * CSX can later reach the same Vulkan device as the game.
 *
 * The idea and the DLL names come from DxvkLoader in Community Shaders by the Community
 * Shaders team (branch codex/vulkan-clean, GPL-3.0). This version replaces the game's
 * imports instead of each hook's target and stays optional.
 */
namespace BundledDxvk
{
	/**
	 * Points the game's D3D11 and DXGI imports at the bundled DXVK.
	 *
	 * Must run before any other hook on these imports: later hooks then continue into DXVK
	 * without knowing about it. Without the DLLs, with CSX_SYSTEM_D3D11=1 in the environment
	 * or after any failure the game keeps the system's D3D11.
	 */
	void Install();

	/** True once the game's imports point at the bundled DXVK. */
	bool IsInstalled() noexcept;
}
