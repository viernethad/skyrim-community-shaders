#pragma once

/**
 * Proves in the running game that D3D11 and Vulkan work on the same textures in the right order.
 *
 * Switched on with CSX_VULKAN_SELFTEST=1 in the environment. Every frame D3D11 clears a texture of
 * both eyes' size to a new colour, Vulkan copies it to a second one, and D3D11 reads the copy back.
 * The log gets the number of right and wrong colours and the CPU time of the Vulkan part.
 */
namespace DxvkInteropSelfTest
{
	/** Call once per frame on the render thread before Present. */
	void RunFrame();
}
