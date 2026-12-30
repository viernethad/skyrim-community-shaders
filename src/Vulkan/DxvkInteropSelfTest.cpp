#include "Vulkan/DxvkInteropSelfTest.h"

#include "Globals.h"
#include "Vulkan/DxvkInterop.h"

#include <array>
#include <chrono>

namespace DxvkInteropSelfTest
{
#ifdef CSX_VULKAN_ENABLED
	namespace
	{
		constexpr std::uint32_t kReadbackDelay = 6;
		constexpr std::uint32_t kReportInterval = 1000;

		struct Readback
		{
			winrt::com_ptr<ID3D11Texture2D> pixel;
			std::uint8_t expected = 0;
			bool pending = false;
		};

		struct Test
		{
			winrt::com_ptr<ID3D11Texture2D> source, copy;
			winrt::com_ptr<ID3D11RenderTargetView> sourceView, copyView;
			std::array<Readback, kReadbackDelay> readbacks;
			std::uint32_t frame = 0, right = 0, wrong = 0, skipped = 0, submitted = 0;
			double microseconds = 0, longestMicroseconds = 0;
			bool ready = false;
		};

		bool IsRequested()
		{
			static const bool requested = [] {
				char value[4]{};
				return ::GetEnvironmentVariableA("CSX_VULKAN_SELFTEST", value, sizeof(value)) == 1 && value[0] == '1';
			}();
			return requested;
		}

		bool CreateTextures(Test& a_test, ID3D11Device* a_device, ID3D11Texture2D* a_main)
		{
			D3D11_TEXTURE2D_DESC desc{};
			a_main->GetDesc(&desc);
			desc = { desc.Width, desc.Height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
				D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0 };
			if (FAILED(a_device->CreateTexture2D(&desc, nullptr, a_test.source.put())) ||
				FAILED(a_device->CreateTexture2D(&desc, nullptr, a_test.copy.put())) ||
				FAILED(a_device->CreateRenderTargetView(a_test.source.get(), nullptr, a_test.sourceView.put())) ||
				FAILED(a_device->CreateRenderTargetView(a_test.copy.get(), nullptr, a_test.copyView.put())))
				return false;
			desc.Width = desc.Height = 1;
			desc.Usage = D3D11_USAGE_STAGING;
			desc.BindFlags = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			for (auto& readback : a_test.readbacks)
				if (FAILED(a_device->CreateTexture2D(&desc, nullptr, readback.pixel.put())))
					return false;
			return true;
		}

		void CopyImage(VkCommandBuffer a_commands, const VulkanDeviceFunctions& a_vk, const DxvkInterop::Image& a_source, const DxvkInterop::Image& a_target)
		{
			const auto changeLayouts = [&](VkImageLayout a_sourceFrom, VkImageLayout a_sourceTo, VkImageLayout a_targetFrom, VkImageLayout a_targetTo) {
				std::array<VkImageMemoryBarrier, 2> barriers{};
				for (auto& barrier : barriers) {
					barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
					barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
					barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
					barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
				}
				barriers[0].image = a_source.handle;
				barriers[0].oldLayout = a_sourceFrom;
				barriers[0].newLayout = a_sourceTo;
				barriers[1].image = a_target.handle;
				barriers[1].oldLayout = a_targetFrom;
				barriers[1].newLayout = a_targetTo;
				a_vk.vkCmdPipelineBarrier(a_commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
					0, nullptr, 0, nullptr, static_cast<std::uint32_t>(barriers.size()), barriers.data());
			};
			changeLayouts(a_source.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, a_target.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
			VkImageCopy region{};
			region.srcSubresource = region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			region.extent = a_source.info.extent;
			a_vk.vkCmdCopyImage(a_commands, a_source.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
				a_target.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
			changeLayouts(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, a_source.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, a_target.layout);
		}

		void CheckReadback(Test& a_test, Readback& a_readback, ID3D11DeviceContext* a_context)
		{
			if (!a_readback.pending)
				return;
			a_readback.pending = false;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(a_context->Map(a_readback.pixel.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
				++a_test.skipped;
				return;
			}
			const auto value = *static_cast<const std::uint8_t*>(mapped.pData);
			a_context->Unmap(a_readback.pixel.get(), 0);
			++(value == a_readback.expected ? a_test.right : a_test.wrong);
		}

		void Start(Test& a_test, ID3D11Device* a_device, ID3D11Texture2D* a_mainTarget)
		{
			auto& interop = DxvkInterop::Get();
			if (!interop.Initialize(a_device))
				return;
			if (const auto image = interop.GetImage(a_mainTarget))
				logger::info("[Vulkan] The game's main target is a Vulkan image: {}x{}, format {}, layout {}.",
					image->info.extent.width, image->info.extent.height, static_cast<int>(image->info.format), static_cast<int>(image->layout));
			else
				logger::error("[Vulkan] The game's main target has no Vulkan image.");
			a_test.ready = CreateTextures(a_test, a_device, a_mainTarget);
			if (!a_test.ready)
				logger::error("[Vulkan] The self-test could not create its textures.");
		}

		void Report(Test& a_test)
		{
			logger::info("[Vulkan] Self-test after {} frames: {} right, {} wrong, {} skipped; CPU time per submit {:.0f} us, longest {:.0f} us.",
				a_test.frame, a_test.right, a_test.wrong, a_test.skipped, a_test.submitted ? a_test.microseconds / a_test.submitted : 0.0, a_test.longestMicroseconds);
			a_test.microseconds = a_test.longestMicroseconds = 0;
			a_test.submitted = 0;
		}
	}
#endif

	void RunFrame()
	{
#ifdef CSX_VULKAN_ENABLED
		if (!IsRequested())
			return;
		auto* device = globals::d3d::device;
		auto* context = globals::d3d::context;
		auto* renderer = globals::game::renderer;
		auto* main = renderer ? reinterpret_cast<ID3D11Texture2D*>(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture) : nullptr;
		if (!device || !context || !main)
			return;
		static Test test;
		static bool started = false;
		auto& interop = DxvkInterop::Get();
		if (!started) {
			started = true;
			Start(test, device, main);
		}
		if (!test.ready || !interop.IsAvailable())
			return;

		auto& readback = test.readbacks[test.frame % kReadbackDelay];
		CheckReadback(test, readback, context);

		readback.expected = static_cast<std::uint8_t>(1 + test.frame % 250);
		const float value = readback.expected / 255.0f;
		const float newColour[]{ value, value, value, 1.0f };
		const float black[4]{};
		context->ClearRenderTargetView(test.sourceView.get(), newColour);
		context->ClearRenderTargetView(test.copyView.get(), black);

		const auto source = interop.GetImage(test.source.get());
		const auto copy = interop.GetImage(test.copy.get());
		if (!source || !copy) {
			test.ready = false;
			logger::error("[Vulkan] The self-test's textures have no Vulkan image.");
			return;
		}
		ID3D11Resource* const used[]{ test.source.get(), test.copy.get() };
		const auto begin = std::chrono::steady_clock::now();
		const bool submitted = interop.Submit([&](VkCommandBuffer a_commands, const VulkanDeviceFunctions& a_vk) { CopyImage(a_commands, a_vk, *source, *copy); }, used);
		const double microseconds = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
		if (submitted) {
			++test.submitted;
			test.microseconds += microseconds;
			test.longestMicroseconds = std::max(test.longestMicroseconds, microseconds);
			const D3D11_BOX middle{ source->info.extent.width / 2, source->info.extent.height / 2, 0, source->info.extent.width / 2 + 1, source->info.extent.height / 2 + 1, 1 };
			context->CopySubresourceRegion(readback.pixel.get(), 0, 0, 0, 0, test.copy.get(), 0, &middle);
			readback.pending = true;
		} else {
			++test.skipped;
		}

		if (++test.frame % kReportInterval == 0)
			Report(test);
#endif
	}
}
