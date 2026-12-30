#pragma once

#include "RenderGraph/ComputeProgram.h"

#include <Render/RunGate.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace org
{
	class RecordingContext;
}

namespace RenderGraph
{
	/**
	 * @brief CS's run gate: org::RunGate with the host's current run and ComputeProgram dispatches. Work only happens through
	 * entries that the epoch's commit opened, so a recording stays the same while the amount of work changes.
	 * Ported from Community Shaders (branch rtgi-vulkan, GPL-3.0).
	 */
	class RunGate : public org::RunGate
	{
	public:
		using org::RunGate::RunGate;

		/** @brief A closed gate, or null, logged. Render thread, with the runtime active. */
		static std::shared_ptr<RunGate> Create(std::string_view a_name, std::uint32_t a_entries = 1);

		using org::RunGate::OpenDispatch;

		/** @brief a_entry dispatches a_x x a_y x a_z groups in the current run. */
		void OpenDispatch(std::uint32_t a_entry, std::uint32_t a_x, std::uint32_t a_y = 1, std::uint32_t a_z = 1) const
		{
			OpenDispatch(Current(), a_entry, a_x, a_y, a_z);
		}

		/** @brief The host's current run, which is a commit's own. */
		static org::RunRef Current();

		/** @brief Records a_program's dispatch through a_entry. */
		void Dispatch(org::RecordingContext& a_recording, const ComputeProgram& a_program, std::span<const std::uint32_t> a_constants, std::uint32_t a_entry) const;
	};
}
