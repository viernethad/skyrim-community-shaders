#pragma once

namespace RenderGraph::Testing::GraphSelfTest
{
	/**
	 * @brief With CSX_GRAPH_SELFTEST=1: every frame D3D11 clears a texture to a new colour, a render graph pass copies it, and D3D11
	 * reads the copy back a few frames later. The log counts right and wrong frames. Render thread, before Present.
	 */
	void RunFrame();
}
