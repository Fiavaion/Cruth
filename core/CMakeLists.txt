add_library(cruth_core STATIC
  src/bake.cpp
  src/bvh.cpp
  src/c_api.cpp
  src/curve.cpp
  src/decimate.cpp
  src/document.cpp
  src/gpu_occlusion.cpp
  src/half_edge.cpp
  src/image_io.cpp
  src/mesh.cpp
  src/mesh_io.cpp
  src/multires.cpp
  src/primitives.cpp
  src/print_check.cpp
  src/project.cpp
  src/quad_remesh.cpp
  src/raycast.cpp
  src/reproject.cpp
  src/retopo.cpp
  src/sculpt.cpp
  src/subdivide.cpp
  src/tangents.cpp
  src/uv.cpp
  src/uv_stage.cpp
  src/voxel_remesh.cpp
)
add_library(Cruth::core ALIAS cruth_core)

target_include_directories(cruth_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(cruth_core PUBLIC cxx_std_20)
set_target_properties(cruth_core PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
find_package(Threads REQUIRED)
target_link_libraries(cruth_core PUBLIC Threads::Threads PRIVATE cruth_warnings cruth_quadriflow cruth_mikktspace)

# GPU occlusion for the baker: Metal on Apple with Clang, otherwise the stub in
# gpu_occlusion.cpp reports it unavailable.
if(CRUTH_HAS_METAL)
  target_sources(cruth_core PRIVATE src/gpu_occlusion_metal.mm)
  set_source_files_properties(src/gpu_occlusion_metal.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_compile_definitions(cruth_core PRIVATE CRUTH_HAS_METAL=1)
  target_link_libraries(cruth_core PUBLIC "-framework Metal" "-framework Foundation")
endif()
