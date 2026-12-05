add_executable(MeshletLodTests test_meshlet_lod.cpp)
target_link_libraries(MeshletLodTests PRIVATE OpenPoseidon::MeshletLod Catch2::Catch2WithMain)
include(${CMAKE_SOURCE_DIR}/cmake/CatchWindowsSafe.cmake)
ofpr_catch_discover_tests(MeshletLodTests ${OFPR_CATCH_TEST_SPEC_ARGS} WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
