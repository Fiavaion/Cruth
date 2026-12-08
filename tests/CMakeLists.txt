add_executable(cruth_tests
  main.cpp
  test_mesh.cpp
  test_sculpt.cpp
  test_topology.cpp
  test_texture.cpp
  test_retopo.cpp
  test_uv_stage.cpp
  test_project.cpp
  c_header_check.c
)
target_link_libraries(cruth_tests PRIVATE Cruth::core cruth_warnings)
target_compile_definitions(cruth_tests PRIVATE CRUTH_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
set_target_properties(cruth_tests PROPERTIES CXX_EXTENSIONS OFF C_STANDARD 11 C_STANDARD_REQUIRED ON)
add_test(NAME core COMMAND cruth_tests)

# End-to-end CLI chain on a generated asset: create, sculpt, subdivide, check.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(TARGET cruth-cli)
  add_test(NAME cli_chain
    COMMAND ${CMAKE_COMMAND}
      -DCLI=$<TARGET_FILE:cruth-cli>
      -DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/data/head_blockout.stroke
      -DRETOPO_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/data/retopo_capsule.stroke
      -DRETOPO_TOOLS_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/data/retopo_tools.stroke
      -DUV_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/data/uv_stage.stroke
      -DPROJECT_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/data/project.stroke
      -DPROJECT_RELOAD_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/data/project_reload.stroke
      -DWORK=${CMAKE_CURRENT_BINARY_DIR}/cli_chain
      -DPYTHON=$<$<BOOL:${Python3_FOUND}>:${Python3_EXECUTABLE}>
      -DCHECKER=${CMAKE_CURRENT_SOURCE_DIR}/tools/check_images.py
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cli_chain.cmake)
endif()

# Phase-0 exit gate at smoke scale (the full scale runs on demand in CI).
if(TARGET cruth-acceptance)
  add_test(NAME acceptance_smoke
    COMMAND ${CMAKE_COMMAND}
      -DACCEPTANCE=$<TARGET_FILE:cruth-acceptance>
      -DWORK=${CMAKE_CURRENT_BINARY_DIR}/acceptance
      -DPYTHON=$<$<BOOL:${Python3_FOUND}>:${Python3_EXECUTABLE}>
      -DCHECKER=${CMAKE_CURRENT_SOURCE_DIR}/tools/check_images.py
      -P ${CMAKE_CURRENT_SOURCE_DIR}/acceptance.cmake)
  set_tests_properties(acceptance_smoke PROPERTIES LABELS acceptance TIMEOUT 1800)
endif()
