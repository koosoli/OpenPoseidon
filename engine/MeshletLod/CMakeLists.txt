# MESHLET stage 1: offline meshlet + cluster-LOD builder and auto-LOD chain (build-time only).
# No engine dependency: std + the pinned meshoptimizer subset (cmake/MeshoptimizerClod.cmake).
include("${CMAKE_SOURCE_DIR}/cmake/MeshoptimizerClod.cmake")

add_library(OpenPoseidonMeshletLodLib STATIC MeshletLod.cpp MeshletLod.hpp)
add_library(OpenPoseidon::MeshletLod ALIAS OpenPoseidonMeshletLodLib)
target_include_directories(OpenPoseidonMeshletLodLib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(OpenPoseidonMeshletLodLib PRIVATE OpenPoseidon::MeshoptimizerClod)
target_compile_features(OpenPoseidonMeshletLodLib PUBLIC cxx_std_20)

add_executable(OpenPoseidonMeshletLod MeshletLodTool.cpp)
target_link_libraries(OpenPoseidonMeshletLod PRIVATE OpenPoseidon::MeshletLod)
if(COMMAND dist_copy)
    dist_copy(OpenPoseidonMeshletLod)
endif()
