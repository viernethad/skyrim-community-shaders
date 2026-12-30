#ifdef CSX_RENDER_GRAPH_ENABLED
// volk must precede every Vulkan header in this translation unit.
#	include <rhi_interop_vulkan.h>

#	include "Globals.h"
#	include "RenderGraph/DxvkImageImport.h"
#	include "RenderGraph/PassRevision.h"
#	include "RenderGraph/RenderGraphRuntime.h"
#	include "RenderGraph/Testing/GraphSelfTest.h"

#	include <OpenRenderGraph/GraphHost.h>
#	include <OpenRenderGraph/OpenRenderGraph.h>
#	include <Render/RenderGraph/RenderGraph.h>
#	include <RenderPasses/Base/TypedRenderGraphPass.h>
#	include <Resources/ExternalTextureResource.h>

namespace RenderGraph::Testing::GraphSelfTest
{
	namespace
	{
		constexpr std::uint32_t kReadbackDelay = 6;
		constexpr std::uint32_t kReportInterval = 1000;
		constexpr std::uint32_t kWidth = 512, kHeight = 256;
		constexpr auto kExtensionName = "csx.selftest";

		using GraphTexture = std::shared_ptr<org::ExternalTextureResource>;

		struct CopyBindings
		{
			org::ResourceBindingToken source, destination;
		};

		class CopyPass final : public org::TypedRenderGraphPass<CopyPass, org::EmptyPassFrameData, CopyBindings>
		{
		public:
			CopyPass(GraphTexture a_source, GraphTexture a_destination) :
				source(std::move(a_source)), destination(std::move(a_destination)) {}

			CopyBindings Declare(org::PassBuilder& a_builder) { return { a_builder.CopySource(source), a_builder.CopyDestination(destination) }; }

			void Revision(std::vector<std::uint64_t>& a_out) const { RenderGraph::RevisionOf(a_out, source.get(), destination.get()); }

			static void Record(const CopyBindings& a_bindings, org::PassRecordContext& a_recording)
			{
				a_recording.Commands().CopyTextureRegion({ .texture = a_recording.Resolve(a_bindings.destination).GetHandle(), .width = kWidth, .height = kHeight },
					{ .texture = a_recording.Resolve(a_bindings.source).GetHandle(), .width = kWidth, .height = kHeight });
			}

		private:
			GraphTexture source, destination;
		};

		class CopyExtension final : public org::RenderGraph::IRenderGraphExtension
		{
		public:
			CopyExtension(GraphTexture a_source, GraphTexture a_destination) :
				source(std::move(a_source)), destination(std::move(a_destination)) {}

			void PrepareForBuild(org::RenderGraph& a_graph) override
			{
				a_graph.RegisterResource(org::ResourceIdentifier("csx.selftest.source"), source);
				a_graph.RegisterResource(org::ResourceIdentifier("csx.selftest.destination"), destination);
			}

			void GatherStructuralPasses(org::RenderGraph&, std::vector<org::RenderGraph::ExternalPassDesc>& a_passes) override
			{
				a_passes.push_back(org::RenderGraph::ExternalPassDesc::Render("csx.selftest.copy",
					std::static_pointer_cast<org::RenderPass>(std::make_shared<CopyPass>(source, destination))));
			}

		private:
			GraphTexture source, destination;
		};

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
			std::uint32_t frame = 0, right = 0, wrong = 0, skipped = 0;
			double microseconds = 0, longestMicroseconds = 0;
			bool ready = false;
		};

		bool IsRequested()
		{
			static const bool requested = [] {
				wchar_t value[2]{};
				return ::GetEnvironmentVariableW(L"CSX_GRAPH_SELFTEST", value, 2) == 1 && value[0] == L'1';
			}();
			return requested;
		}

		GraphTexture Import(ID3D11Texture2D* a_texture, const char* a_name)
		{
			auto& runtime = RenderGraphRuntime::Get();
			DxvkOrgInteropResourceInfo info{};
			if (!runtime.DescribeResource(a_texture, info))
				return nullptr;
			org::TextureDescription desc{};
			desc.imageDimensions = { { kWidth, kHeight } };
			desc.channels = 4;
			desc.format = rhi::Format::R8G8B8A8_UNorm;
			return ImportDxvkTexture(runtime.Device(), info.image, desc, a_name);
		}

		bool Create(Test& a_test, ID3D11Device* a_device)
		{
			D3D11_TEXTURE2D_DESC desc{ kWidth, kHeight, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT,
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

			const auto source = Import(a_test.source.get(), "CSX self-test source");
			const auto copy = Import(a_test.copy.get(), "CSX self-test copy");
			if (!source || !copy)
				return false;
			RenderGraphRuntime::Get().Host()->AddExtension(kExtensionName, [source, copy] { return std::make_unique<CopyExtension>(source, copy); },
				{ static_cast<std::uint32_t>(RenderGraphRuntime::Segment::SelfTest) });
			return true;
		}

		void CheckReadback(Test& a_test, Readback& a_readback, ID3D11DeviceContext* a_context)
		{
			if (!std::exchange(a_readback.pending, false))
				return;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(a_context->Map(a_readback.pixel.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
				++a_test.skipped;
				return;
			}
			const auto value = *static_cast<const std::uint8_t*>(mapped.pData);
			a_context->Unmap(a_readback.pixel.get(), 0);
			++(value == a_readback.expected ? a_test.right : a_test.wrong);
		}
	}

	void RunFrame()
	{
		if (!IsRequested() || !RenderGraphRuntime::Get().IsActive())
			return;
		auto* context = globals::d3d::context;
		static Test test;
		static std::once_flag once;
		std::call_once(once, [] {
			try {
				test.ready = Create(test, globals::d3d::device);
			} catch (const std::exception& error) {
				logger::error("[ORG] {}", error.what());
			}
			if (!test.ready)
				logger::error("[ORG] The self-test could not create its textures.");
		});
		if (!test.ready)
			return;

		auto& readback = test.readbacks[test.frame % kReadbackDelay];
		CheckReadback(test, readback, context);

		readback.expected = static_cast<std::uint8_t>(1 + test.frame % 250);
		const float value = readback.expected / 255.0f;
		const float newColour[]{ value, value, value, 1.0f };
		const float black[4]{};
		context->ClearRenderTargetView(test.sourceView.get(), newColour);
		context->ClearRenderTargetView(test.copyView.get(), black);

		const auto begin = std::chrono::steady_clock::now();
		if (!RenderGraphRuntime::Get().ExecuteEpoch(RenderGraphRuntime::Segment::SelfTest)) {
			test.ready = false;
			return;
		}
		const double microseconds = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
		test.microseconds += microseconds;
		test.longestMicroseconds = std::max(test.longestMicroseconds, microseconds);

		const D3D11_BOX middle{ kWidth / 2, kHeight / 2, 0, kWidth / 2 + 1, kHeight / 2 + 1, 1 };
		context->CopySubresourceRegion(readback.pixel.get(), 0, 0, 0, 0, test.copy.get(), 0, &middle);
		readback.pending = true;

		if (++test.frame % kReportInterval == 0) {
			logger::info("[ORG] Self-test after {} frames: {} right, {} wrong, {} skipped; CPU time per epoch {:.0f} us, longest {:.0f} us.",
				test.frame, test.right, test.wrong, test.skipped, test.microseconds / kReportInterval, test.longestMicroseconds);
			test.microseconds = test.longestMicroseconds = 0;
		}
	}
}
#else
#	include "RenderGraph/Testing/GraphSelfTest.h"

void RenderGraph::Testing::GraphSelfTest::RunFrame() {}
#endif
