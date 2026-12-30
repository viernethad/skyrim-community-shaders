#include "BundledDxvk.h"

#include "RenderGraph/RenderGraphRuntime.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <filesystem>

namespace BundledDxvk
{
	namespace
	{
		bool installed = false;

		bool IsSystemD3D11Requested()
		{
			wchar_t value[2]{};
			return ::GetEnvironmentVariableW(L"CSX_SYSTEM_D3D11", value, 2) == 1 && value[0] == L'1';
		}

		std::filesystem::path GetRuntimeDirectory()
		{
			HMODULE plugin = nullptr;
			wchar_t path[MAX_PATH]{};
			if (!::GetModuleHandleExW(
					GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					reinterpret_cast<LPCWSTR>(&Install),
					&plugin))
				return {};
			const DWORD length = ::GetModuleFileNameW(plugin, path, MAX_PATH);
			if (length == 0 || length >= MAX_PATH)
				return {};
			return std::filesystem::path(path).parent_path() / L"CommunityShaders" / L"bin";
		}

		// DXVK discards a shader cache written by another version. Without a folder of its
		// own it would wipe the cache of the DXVK that Proton uses for the same game.
		void UseSeparateShaderCache()
		{
			if (::GetEnvironmentVariableW(L"DXVK_SHADER_CACHE_PATH", nullptr, 0) != 0)
				return;
			wchar_t localAppData[MAX_PATH]{};
			const DWORD length = ::GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
			if (length == 0 || length >= MAX_PATH)
				return;
			const auto directory = std::filesystem::path(localAppData) / L"CSX" / L"dxvk-cache";
			std::error_code error;
			std::filesystem::create_directories(directory, error);
			if (!error)
				::SetEnvironmentVariableW(L"DXVK_SHADER_CACHE_PATH", directory.c_str());
		}
	}

	void Install()
	{
		if (installed)
			return;

		const auto directory = GetRuntimeDirectory();
		const auto dxgiPath = directory / L"dxvk_dxgi.dll";
		const auto d3d11Path = directory / L"dxvk_d3d11.dll";
		std::error_code error;
		if (directory.empty() || !std::filesystem::exists(dxgiPath, error) || !std::filesystem::exists(d3d11Path, error))
			return;
		if (IsSystemD3D11Requested()) {
			logger::info("[DXVK] CSX_SYSTEM_D3D11=1: the bundled DXVK stays unused.");
			return;
		}

		UseSeparateShaderCache();

		// dxvk_d3d11.dll imports dxvk_dxgi.dll by name, so DXGI has to be loaded first.
		const HMODULE dxgi = ::LoadLibraryExW(dxgiPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		const HMODULE d3d11 = dxgi ? ::LoadLibraryExW(d3d11Path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) : nullptr;
		if (!d3d11) {
			logger::error("[DXVK] The bundled DXVK did not load (error {}); using the system's D3D11.", ::GetLastError());
			return;
		}

		const auto createDevice = reinterpret_cast<decltype(&D3D11CreateDeviceAndSwapChain)>(
			::GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain"));
		const auto createFactory = reinterpret_cast<decltype(&CreateDXGIFactory1)>(
			::GetProcAddress(dxgi, "CreateDXGIFactory1"));
		// Both or neither: an adapter from one runtime cannot create a device in the other.
		if (!createDevice || !createFactory ||
			!SKSE::GetIATAddr("d3d11.dll", "D3D11CreateDeviceAndSwapChain") ||
			!SKSE::GetIATAddr("dxgi.dll", "CreateDXGIFactory1")) {
			logger::error("[DXVK] The bundled DXVK or the game lacks an expected function; using the system's D3D11.");
			return;
		}

		SKSE::PatchIAT(createDevice, "d3d11.dll", "D3D11CreateDeviceAndSwapChain");
		SKSE::PatchIAT(createFactory, "dxgi.dll", "CreateDXGIFactory1");
		installed = true;
		RenderGraphRuntime::RequestDeviceFeatures();
		logger::info("[DXVK] Skyrim VR renders through the bundled DXVK.");
	}

	bool IsInstalled() noexcept
	{
		return installed;
	}
}
