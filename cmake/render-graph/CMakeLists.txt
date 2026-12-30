# Panthuncia's libraries, built unmodified. A directory of its own keeps CSX's warnings-as-errors away from their code.
string(REGEX REPLACE "/W[X0-4]" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(REGEX REPLACE "/W[X0-4]" "" CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")
# Whole-program optimization keeps calls that the libraries leave out by a constant, so an optional function would be missing at link time.
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF)
add_compile_options(/utf-8 /bigobj /Zc:preprocessor /permissive- "$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)

# CSX links the packages that the libraries find (flecs, oneTBB, zstd).
set(CMAKE_FIND_PACKAGE_TARGETS_GLOBAL ON)
# A static flecs has only flecs::flecs_static (as in OpenRenderGraphConfig.cmake.in).
find_package(flecs CONFIG REQUIRED)
if(NOT TARGET flecs::flecs)
    add_library(flecs::flecs INTERFACE IMPORTED GLOBAL)
    target_link_libraries(flecs::flecs INTERFACE flecs::flecs_static)
endif()

foreach(_off BASICRHI_ENABLE_D3D12 BASICRHI_ENABLE_STREAMLINE BASICRHI_ENABLE_PIX BASICRHI_ENABLE_RESHAPE BASICRHI_ENABLE_IMGUI
        BASICRHI_ENABLE_TRACY_GPU_PROFILING BASICRHI_BUILD_TESTS BASICTELEMETRY_BUILD_TESTS BASICTELEMETRY_BUILD_TOOLS
        BASICTELEMETRY_BUILD_ARTIFACTS OPENRENDERGRAPH_BUILD_TESTS OPENRENDERGRAPH_FORWARD_BASICRHI_DEP_OPTIONS
        ORG_MODULE_SERVICES_BUILD_TESTS ORG_MODULE_SERVICES_SHADER_SLOTS ORG_MODULE_SERVICES_FX)
    set(${_off} OFF CACHE BOOL "" FORCE)
endforeach()
foreach(_on BASICRHI_ENABLE_VULKAN OPENRENDERGRAPH_ENABLE_SUBMODULE_FALLBACK ORG_MODULE_SERVICES_ENABLE_DXC ORG_MODULE_SERVICES_ENABLE_VULKAN)
    set(${_on} ON CACHE BOOL "" FORCE)
endforeach()
set(BASICRHI_SPDLOG_TARGET spdlog::spdlog CACHE STRING "" FORCE)
set(OPENRENDERGRAPH_SPDLOG_TARGET spdlog::spdlog CACHE STRING "" FORCE)

add_subdirectory("${CS_ORG_ROOT}/OpenRenderGraph" OpenRenderGraph)
add_subdirectory("${CS_ORG_ROOT}/ORGModuleServices" ORGModuleServices)
