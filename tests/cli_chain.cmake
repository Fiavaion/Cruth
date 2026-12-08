# Runs the headless phase-0 chain: new -> sculpt (with multires) -> subdivide -> check ->
# convert -> voxel remesh -> decimate -> unwrap -> bake, checking printability along the
# way and decoding the baked PNG/EXR files independently when Python is available.
file(MAKE_DIRECTORY ${WORK})
function(run)
  execute_process(COMMAND ${ARGV} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  message(STATUS "${out}${err}")
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "command failed (${rc}): ${ARGV}")
  endif()
endfunction()
run(${CLI} new sphere ${WORK}/base.obj --levels 4)
# Polygon edges, not fan diagonals: a level-4 quad sphere has 12·4⁴ = 3072.
execute_process(COMMAND ${CLI} info ${WORK}/base.obj RESULT_VARIABLE rc OUTPUT_VARIABLE out)
if(NOT rc EQUAL 0 OR NOT out MATCHES "1536 faces, 3072 edges, 3072 triangles")
  message(FATAL_ERROR "info on the level-4 sphere (${rc}): ${out}")
endif()
run(${CLI} sculpt ${WORK}/base.obj ${SCRIPT} ${WORK}/sculpted.ply)
run(${CLI} subdivide ${WORK}/sculpted.ply ${WORK}/smooth.obj --levels 1)
run(${CLI} check ${WORK}/smooth.obj)
run(${CLI} convert ${WORK}/smooth.obj ${WORK}/smooth.stl)
run(${CLI} check ${WORK}/smooth.stl --json)
run(${CLI} remesh ${WORK}/smooth.obj ${WORK}/remeshed.obj --resolution 96)
run(${CLI} check ${WORK}/remeshed.obj)
run(${CLI} decimate ${WORK}/remeshed.obj ${WORK}/low.obj --target 5000)
run(${CLI} check ${WORK}/low.obj)
run(${CLI} sculpt ${WORK}/base.obj ${RETOPO_SCRIPT} ${WORK}/retopo.obj)
run(${CLI} check ${WORK}/retopo.obj)
# Retopology editing tools; the result is an open patch, so it is not print-checked.
run(${CLI} sculpt ${WORK}/base.obj ${RETOPO_TOOLS_SCRIPT} ${WORK}/retopo_tools.obj)
run(${CLI} quadremesh ${WORK}/smooth.obj ${WORK}/quads.obj --faces 3000)
run(${CLI} check ${WORK}/quads.obj)
run(${CLI} subdivide ${WORK}/quads.obj ${WORK}/quads_sub.obj)
run(${CLI} unwrap ${WORK}/low.obj ${WORK}/low_uv.obj --resolution 256)
run(${CLI} unwrap ${WORK}/quads.obj ${WORK}/quads_uv.obj --resolution 256)
run(${CLI} bake ${WORK}/quads_uv.obj ${WORK}/smooth.obj ${WORK}/quadhead --resolution 128 --maps normal,height)
run(${CLI} bake ${WORK}/low_uv.obj ${WORK}/smooth.obj ${WORK}/head --resolution 256 --maps normal,height,vdm,ao --ao-samples 8)
# Curvature and cavity (PRD K-01), as 16-bit and 8-bit PNGs.
file(REMOVE ${WORK}/curv_curvature.1001.png ${WORK}/curv_cavity.1001.png)
run(${CLI} bake ${WORK}/low_uv.obj ${WORK}/smooth.obj ${WORK}/curv --resolution 128 --maps curvature,cavity)
if(NOT EXISTS ${WORK}/curv_curvature.1001.png OR NOT EXISTS ${WORK}/curv_cavity.1001.png)
  message(FATAL_ERROR "the curvature and cavity bake did not write both maps")
endif()
# UV and bake stage on the document: seams on the base level, unwrap, bake the finest level.
execute_process(COMMAND ${CLI} sculpt ${WORK}/base.obj ${UV_SCRIPT} ${WORK}/uvsphere_level.obj
  WORKING_DIRECTORY ${WORK} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "${out}${err}")
if(NOT rc EQUAL 0 OR NOT out MATCHES "unwrap: 1536 base faces" OR out MATCHES "single level"
   OR NOT EXISTS ${WORK}/uvsphere.obj OR NOT EXISTS ${WORK}/uvsphere_normal.png)
  message(FATAL_ERROR "UV stage script (${rc})")
endif()
# Project files: a multires sculpt with a mask, seams, an unwrap, a guide and a cage is
# saved, reported by info, loaded and saved again, which must reproduce the file exactly.
# Level 0 is stored in full; the finer levels store only the vertices sculpting moved
# away from the subdivision (sparse).
file(REMOVE ${WORK}/session.cruth ${WORK}/resaved.cruth)
execute_process(COMMAND ${CLI} sculpt ${WORK}/base.obj ${PROJECT_SCRIPT} ${WORK}/session_level.obj
  WORKING_DIRECTORY ${WORK} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "${out}${err}")
if(NOT rc EQUAL 0 OR NOT EXISTS ${WORK}/session.cruth)
  message(FATAL_ERROR "project script (${rc})")
endif()
set(project_info "project: 3 levels, at level 1, base locked.*level 0: 1538 vertices, 1536 faces; 1538 stored\n.*\
level 1: 6146 vertices, 6144 faces; [0-9]+ stored \\(sparse\\).*level 2: 24578 vertices, 24576 faces; [0-9]+ stored \\(sparse\\).*\
mask: [1-9][0-9]* masked.*seams: 64 edges; UVs: [0-9]+ charts.*guides: 1 strokes, 3 points.*\
cage: 4 vertices, 1 quads, 0 other faces, 3 pending taps, mirror x on")
execute_process(COMMAND ${CLI} info ${WORK}/session.cruth RESULT_VARIABLE rc OUTPUT_VARIABLE saved_info)
if(NOT rc EQUAL 0 OR NOT saved_info MATCHES "${project_info}")
  message(FATAL_ERROR "info on the saved project (${rc}): ${saved_info}")
endif()
run(${CLI} sculpt ${WORK}/session.cruth ${PROJECT_RELOAD_SCRIPT} ${WORK}/resaved.cruth)
execute_process(COMMAND ${CLI} info ${WORK}/resaved.cruth OUTPUT_VARIABLE resaved_info)
if(NOT resaved_info STREQUAL saved_info)
  message(FATAL_ERROR "the reloaded project reports different counts:\n${resaved_info}")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files ${WORK}/session.cruth ${WORK}/resaved.cruth RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "loading and saving the project again did not reproduce it bit for bit")
endif()
run(${CLI} check ${WORK}/session.cruth)
if(PYTHON)
  file(GLOB maps ${WORK}/head_* ${WORK}/uvsphere_*.png ${WORK}/uvsphere_*.exr)
  run(${PYTHON} ${CHECKER} ${maps})
endif()
