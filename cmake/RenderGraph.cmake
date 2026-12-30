# The render graph on DXVK's Vulkan device, ported from cmake/RenderGraph.cmake of Community Shaders (branch rtgi-vulkan, GPL-3.0).
# Off unless CS_ORG_ROOT names a folder with Panthuncia's BasicRHI, BasicTelemetry, OpenRenderGraph and ORGModuleServices side by side.
# VR renders through DXVK alone, so CS's D3D12 backend, Streamline link, FX compiler and debug windows stay out.
set(CS_ORG_ROOT "" CACHE PATH "Folder with BasicRHI, BasicTelemetry, OpenRenderGraph and ORGModuleServices")
if(NOT CS_ORG_ROOT)
    return()
endif()
foreach(_library BasicRHI BasicTelemetry OpenRenderGraph ORGModuleServices)
    if(NOT EXISTS "${CS_ORG_ROOT}/${_library}/CMakeLists.txt")
        message(FATAL_ERROR "Render graph: ${_library} not found under CS_ORG_ROOT=${CS_ORG_ROOT}")
    endif()
endforeach()

add_subdirectory("${CMAKE_SOURCE_DIR}/cmake/render-graph" "${CMAKE_BINARY_DIR}/render-graph" EXCLUDE_FROM_ALL SYSTEM)
target_link_libraries(${PROJECT_NAME} PRIVATE
    ORGModuleServices::ORGModuleServices ORGModuleServices::Host OpenRenderGraph::OpenRenderGraph BasicRHI::BasicRHI)
# Dual-target shaders include ORGModuleServices/OrgResources.hlsli at runtime (package/Shaders/Common/OrgResources.hlsli).
# GenerateMips.hlsl is the program of ORGModuleServices' mip pass, and ColorSpace.hlsli its include.
set(_shaders "${CS_ORG_ROOT}/ORGModuleServices/shaders")
file(COPY "${_shaders}/OrgResources.hlsli" "${_shaders}/GenerateMips.hlsl" "${_shaders}/ColorSpace.hlsli" DESTINATION "${CMAKE_SOURCE_DIR}/package/Shaders/ORGModuleServices")
target_compile_definitions(${PROJECT_NAME} PRIVATE CSX_RENDER_GRAPH_ENABLED)
message(STATUS "Render graph: OpenRenderGraph from ${CS_ORG_ROOT}")
