cmake_minimum_required(VERSION 3.5)
project(PBCSim CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(PBMC_STATIC_BUILD "build PBCSim as a static executable" off)
if(PBMC_STATIC_BUILD)
  set(CMAKE_FIND_LIBRARY_SUFFIXES .a)
endif()

# Resolve required dependencies at configure time. An explicit local GMP prefix
# must never silently fall back to the reviewer's system GMP.
set(PBMC_GMP_ROOT "" CACHE PATH "optional local GMP installation prefix")
foreach(variable PBMC_GMP_INCLUDE_DIR PBMC_GMPXX_INCLUDE_DIR PBMC_GMP_LIBRARY PBMC_GMPXX_LIBRARY)
  unset(${variable} CACHE)
endforeach()
if(PBMC_GMP_ROOT)
  find_path(PBMC_GMP_INCLUDE_DIR gmp.h PATHS "${PBMC_GMP_ROOT}/include" NO_DEFAULT_PATH)
  find_path(PBMC_GMPXX_INCLUDE_DIR gmpxx.h PATHS "${PBMC_GMP_ROOT}/include" NO_DEFAULT_PATH)
  find_library(PBMC_GMP_LIBRARY NAMES gmp PATHS "${PBMC_GMP_ROOT}/lib" "${PBMC_GMP_ROOT}/lib64" NO_DEFAULT_PATH)
  find_library(PBMC_GMPXX_LIBRARY NAMES gmpxx PATHS "${PBMC_GMP_ROOT}/lib" "${PBMC_GMP_ROOT}/lib64" NO_DEFAULT_PATH)
else()
  find_path(PBMC_GMP_INCLUDE_DIR gmp.h)
  find_path(PBMC_GMPXX_INCLUDE_DIR gmpxx.h)
  find_library(PBMC_GMP_LIBRARY NAMES gmp)
  find_library(PBMC_GMPXX_LIBRARY NAMES gmpxx)
endif()
if(NOT PBMC_GMP_INCLUDE_DIR OR NOT PBMC_GMPXX_INCLUDE_DIR OR
   NOT PBMC_GMP_LIBRARY OR NOT PBMC_GMPXX_LIBRARY)
  message(FATAL_ERROR "GMP with C++ support is missing. Run 'make deps-gmp' and set PBMC_GMP_ROOT=.deps/local, or install libgmp-dev. An explicit PBMC_GMP_ROOT must contain GMP and GMPXX.")
endif()
add_library(gmp UNKNOWN IMPORTED GLOBAL)
set_target_properties(gmp PROPERTIES IMPORTED_LOCATION "${PBMC_GMP_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${PBMC_GMP_INCLUDE_DIR}")
add_library(gmpxx UNKNOWN IMPORTED GLOBAL)
set_target_properties(gmpxx PROPERTIES IMPORTED_LOCATION "${PBMC_GMPXX_LIBRARY}"
  INTERFACE_INCLUDE_DIRECTORIES "${PBMC_GMPXX_INCLUDE_DIR}" INTERFACE_LINK_LIBRARIES gmp)
include_directories(BEFORE "${PBMC_GMP_INCLUDE_DIR}" "${PBMC_GMPXX_INCLUDE_DIR}")
message(STATUS "PBCSim GMP: ${PBMC_GMP_LIBRARY}")
message(STATUS "PBCSim GMPXX: ${PBMC_GMPXX_LIBRARY}")

find_path(PBMC_BOOST_INCLUDE_DIR boost/multiprecision/gmp.hpp)
if(NOT PBMC_BOOST_INCLUDE_DIR)
  message(FATAL_ERROR "Boost headers are missing. On Ubuntu/Debian install libboost-dev; see README dependency setup.")
endif()
include_directories("${PBMC_BOOST_INCLUDE_DIR}")

option(RS_LOWER_PREC "Int256 instead of mpz_int in parts of roundingsat" ON)
unset(PBMC_USE_GLPK CACHE) # Migrate old caches: GLPK is now required, not a variant.
option(PBMC_USE_PATOH "enable PaToH-backed DHP, DHP-P and SHP branch heuristics" ON)
set(PBMC_PATOH_ROOT "" CACHE PATH "optional PaToH installation prefix")
if(PBMC_USE_PATOH)
  unset(PBMC_PATOH_INCLUDE_DIR CACHE)
  unset(PBMC_PATOH_LIBRARY CACHE)
  if(PBMC_PATOH_ROOT)
    find_path(PBMC_PATOH_INCLUDE_DIR patoh.h PATHS "${PBMC_PATOH_ROOT}/include" NO_DEFAULT_PATH)
    find_library(PBMC_PATOH_LIBRARY NAMES patoh
      PATHS "${PBMC_PATOH_ROOT}/lib" "${PBMC_PATOH_ROOT}/lib64" NO_DEFAULT_PATH)
  else()
    find_path(PBMC_PATOH_INCLUDE_DIR patoh.h HINTS "${CMAKE_CURRENT_SOURCE_DIR}/lib/patoh/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/AAAI_EDPLLSim-main/src" "${CMAKE_CURRENT_SOURCE_DIR}/AAAI_EDPLLSim/src")
    find_library(PBMC_PATOH_LIBRARY NAMES patoh HINTS "${CMAKE_CURRENT_SOURCE_DIR}/lib/patoh/lib"
      "${CMAKE_CURRENT_SOURCE_DIR}/AAAI_EDPLLSim-main/lib" "${CMAKE_CURRENT_SOURCE_DIR}/AAAI_EDPLLSim/lib")
  endif()
  if(NOT PBMC_PATOH_INCLUDE_DIR OR NOT PBMC_PATOH_LIBRARY)
    message(FATAL_ERROR "PBCSim defaults to DHP-P and requires patoh.h and libpatoh. Set PBMC_PATOH_ROOT or configure with -DPBMC_USE_PATOH=OFF for a VCIS-default build.")
  endif()
endif()
set(PBMC_GLPK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.deps/glpk-4.65" CACHE PATH "local GLPK installation prefix")

set(PBMC_GLPK_INCLUDE_HINTS)
set(PBMC_GLPK_LIBRARY_HINTS)
if(PBMC_GLPK_ROOT)
  list(APPEND PBMC_GLPK_INCLUDE_HINTS "${PBMC_GLPK_ROOT}/include")
  list(APPEND PBMC_GLPK_LIBRARY_HINTS
    "${PBMC_GLPK_ROOT}/lib" "${PBMC_GLPK_ROOT}/lib64")
endif()
find_path(PBMC_GLPK_INCLUDE_DIR glpk.h HINTS ${PBMC_GLPK_INCLUDE_HINTS})
find_library(PBMC_GLPK_LIBRARY NAMES glpk HINTS ${PBMC_GLPK_LIBRARY_HINTS})
if(NOT PBMC_GLPK_INCLUDE_DIR OR NOT PBMC_GLPK_LIBRARY)
  message(FATAL_ERROR
    "PBCSim requires glpk.h and libglpk; run 'make deps-glpk' or set PBMC_GLPK_ROOT")
endif()

link_directories(/usr/local/lib)
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/lib
  ${CMAKE_CURRENT_SOURCE_DIR}/lib/flow-cutter-pace17/src
  ${CMAKE_CURRENT_SOURCE_DIR}/lib/roundingsat /usr/local/include)

IF(APPLE)
  # apple machines cannot static compile because lack of system files, linking default homebrew dir
  link_directories(/opt/homebrew/lib)
  include_directories(/opt/homebrew/include)
ENDIF()


add_compile_options(
  "$<$<CONFIG:Debug>:-O0>"
  "$<$<NOT:$<CONFIG:Debug>>:-O3>"
)
add_compile_options(-Wall -Wno-parentheses -Wno-format -Wno-sign-compare -Wno-unused-variable -Wno-unused-result)
add_compile_options("$<$<CXX_COMPILER_ID:GNU>:-Wno-literal-suffix;-Wno-class-memaccess>")
add_compile_options("$<$<CXX_COMPILER_ID:Clang>:-Wno-reserved-user-defined-literal;-Wno-gnu-array-member-paren-init>")
add_compile_options("$<$<CXX_COMPILER_ID:AppleClang>:-Wno-redundant-move;-Wno-undefined-var-template;-Wno-reserved-user-defined-literal;-Wno-gnu-array-member-paren-init;-std=c++17>")

# this uses lower precision for roundingsat internally, boost::multiprecision::int256_t instead of boost::multiprecision::mpz_int, disable if needed
IF(RS_LOWER_PREC)
  add_definitions("-DLOW_PREC")
ENDIF()

add_subdirectory(lib/flow-cutter-pace17)
add_subdirectory(lib/roundingsat)

add_library(pbmc STATIC
	src/core/ComponentCache.cc src/core/ComponentManager.cc src/core/Counter.cc src/core/simplify.cc
	src/core/Config.cc src/core/Instance.cc src/core/heuristic.cc

	src/utils/Options.cc src/utils/System.cc
	src/preprocessor/TreeDecomposition.cc src/preprocessor/IFlowCutter.cc
	)
target_compile_definitions(pbmc
  PRIVATE $<$<CONFIG:Debug>:DEBUG>
           __STDC_FORMAT_MACROS __STDC_LIMIT_MACROS
)
if(PBMC_USE_PATOH)
  target_compile_definitions(pbmc PRIVATE PBMC_USE_PATOH=1)
  target_include_directories(pbmc PRIVATE ${PBMC_PATOH_INCLUDE_DIR})
  target_link_libraries(pbmc PUBLIC ${PBMC_PATOH_LIBRARY} m)
endif()
target_include_directories(pbmc PRIVATE ${PBMC_GLPK_INCLUDE_DIR})
target_link_libraries(pbmc PUBLIC roundingsat flowcutter gmpxx gmp ${PBMC_GLPK_LIBRARY})

add_executable(PBCSim src/core/Main.cc)
target_link_libraries(PBCSim pbmc $<$<BOOL:${PBMC_STATIC_BUILD}>:-static>)

add_executable(PBSim pbsim/main.cc pbsim/pbsim.cc)
target_link_libraries(PBSim pbmc $<$<BOOL:${PBMC_STATIC_BUILD}>:-static>)

include(CTest)
if(BUILD_TESTING)
  add_executable(PBCSim-stats src/core/Main.cc)
  target_compile_definitions(PBCSim-stats PRIVATE PBCSIM_DIAGNOSTICS=1)
  target_link_libraries(PBCSim-stats pbmc)

  add_executable(heuristic-test tests/inprocessing/heuristic_test.cc)
  target_link_libraries(heuristic-test pbmc)
  add_test(NAME heuristic_unit COMMAND heuristic-test)
  add_executable(equality-metadata-test tests/inprocessing/equality_metadata_test.cc)
  target_link_libraries(equality-metadata-test gmp gmpxx)
  add_test(NAME gate_0e_equality_metadata COMMAND equality-metadata-test)

  add_executable(equality-gc-test tests/inprocessing/equality_gc_test.cc)
  target_link_libraries(equality-gc-test
    pbmc
  )
  add_test(NAME gate_0e_equality_gc COMMAND equality-gc-test)

  add_executable(simplify-result-test tests/inprocessing/simplify_result_test.cc)
  add_test(NAME gate_1_simplify_result COMMAND simplify-result-test)

  add_executable(scan-test tests/inprocessing/scan_test.cc)
  target_link_libraries(scan-test pbmc)
  add_test(NAME revision_full_scan_unit COMMAND scan-test)

  add_executable(root-input-test tests/inprocessing/root_input_test.cc)
  target_link_libraries(root-input-test pbmc)
  add_test(NAME revision_root_input_unit COMMAND root-input-test)

  add_executable(root-k-test tests/inprocessing/root_k_test.cc)
  target_link_libraries(root-k-test pbmc)
  add_test(NAME revision_root_k_unit COMMAND root-k-test)

  add_executable(dirty-test tests/inprocessing/dirty_test.cc)
  target_link_libraries(dirty-test pbmc)
  add_test(NAME revision_normalize_dirty_unit COMMAND dirty-test)

  add_executable(conflict-test tests/inprocessing/conflict_test.cc)
  target_link_libraries(conflict-test pbmc)
  add_test(NAME revision_simplify_conflict_unit COMMAND conflict-test)

  add_executable(brs-audit-test tests/inprocessing/brs_audit_test.cc)
  target_link_libraries(brs-audit-test
    pbmc
  )
  add_test(NAME revision_brs_audit_unit COMMAND brs-audit-test)

  add_executable(bicp-test tests/inprocessing/bicp_test.cc)
  target_link_libraries(bicp-test
    pbmc
  )
  add_test(NAME gate_2b_bicp_unit COMMAND bicp-test)

  add_executable(reference-key-test tests/inprocessing/reference_key_test.cc)
  target_link_libraries(reference-key-test
    pbmc
  )
  add_test(NAME gate_2e1_reference_key COMMAND reference-key-test)

  add_executable(cache-audit-test tests/inprocessing/cache_audit_test.cc)
  target_link_libraries(cache-audit-test pbmc)
  add_test(NAME cache_encoding_and_pollution COMMAND cache-audit-test)

  add_executable(cs-test tests/inprocessing/cs_test.cc)
  target_link_libraries(cs-test
    pbmc
  )
  add_test(NAME gate_3a_cs_unit COMMAND cs-test)

  add_executable(gcd-test tests/inprocessing/gcd_test.cc)
  target_link_libraries(gcd-test
    pbmc
  )
  add_test(NAME gate_3b_gcd_unit COMMAND gcd-test)

  add_executable(cardinality-test tests/inprocessing/cardinality_test.cc)
  target_link_libraries(cardinality-test
    pbmc
  )
  add_test(NAME gate_3c_cardinality_unit COMMAND cardinality-test)

  add_executable(sc-test tests/inprocessing/sc_test.cc)
  target_link_libraries(sc-test
    pbmc
  )
  add_test(NAME gate_3d_sc_committed_unit COMMAND sc-test)

  add_executable(brs-test tests/inprocessing/brs_test.cc)
  target_link_libraries(brs-test
    pbmc
  )
  add_test(NAME revision_brs_scope_unit COMMAND brs-test)

  add_executable(rpr-test tests/inprocessing/rpr_test.cc)
  target_link_libraries(rpr-test
    pbmc
  )
  add_test(NAME gate_4b_rpr_unit COMMAND rpr-test)

  add_executable(rsr-test tests/inprocessing/rsr_test.cc)
  target_link_libraries(rsr-test
    pbmc
  )
  add_test(NAME gate_4c_rsr_unit COMMAND rsr-test)

  add_executable(rup-test tests/inprocessing/rup_test.cc)
  target_link_libraries(rup-test
    pbmc
  )
  add_test(NAME gate_4d_rup_unit COMMAND rup-test)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME revision_rup_memory COMMAND rup-test --memory)
    set_tests_properties(revision_rup_memory PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
  endif()

  add_executable(sblp-test tests/inprocessing/sblp_test.cc)
  target_link_libraries(sblp-test
    pbmc
  )
  add_test(NAME gate_5_lp1_sblp_unit COMMAND sblp-test)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME revision_lp_proof_memory COMMAND sblp-test --memory)
    set_tests_properties(revision_lp_proof_memory PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
  endif()

  add_executable(sclp-test tests/inprocessing/sclp_test.cc)
  target_link_libraries(sclp-test
    pbmc
  )
  add_test(NAME gate_5_lp2_sclp_unit COMMAND sclp-test)

  add_executable(rirlp-test tests/inprocessing/rirlp_test.cc)
  target_link_libraries(rirlp-test
    pbmc
  )
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_include_directories(rirlp-test PRIVATE ${PBMC_GLPK_INCLUDE_DIR})
    target_compile_definitions(rirlp-test PRIVATE PBMC_TEST_GLPK_BOUNDS=1)
    set_property(TARGET rirlp-test APPEND_STRING PROPERTY LINK_FLAGS
      " -Wl,--wrap=glp_simplex -Wl,--wrap=glp_intopt")
  endif()
  add_test(NAME gate_5_lp3_rirlp_unit COMMAND rirlp-test)

  add_executable(overlay-test tests/inprocessing/overlay_test.cc)
  target_link_libraries(overlay-test
    pbmc
  )
  add_test(NAME gate_3e_overlay_undo COMMAND overlay-test)

  find_package(PythonInterp 3 QUIET)
  if(PYTHONINTERP_FOUND)
    add_test(NAME external_preprocessor
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_preprocessor.py
        $<TARGET_FILE:PBSim> $<TARGET_FILE:PBCSim> $<TARGET_FILE:PBCSim-stats>)
    set(PBCSIM_DEFAULT_HEURISTIC vcis)
    set(PBMC_HEURISTIC_TEST_ARGS)
    if(PBMC_USE_PATOH)
      set(PBCSIM_DEFAULT_HEURISTIC dhp-p)
      list(APPEND PBMC_HEURISTIC_TEST_ARGS --patoh)
    endif()
    add_test(NAME revision_main_loop_exact_mc
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_main_loop.py
        --solver $<TARGET_FILE:PBCSim-stats>)
    add_test(NAME revision_simplify_design_exact_mc
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_simplify_design.py
        --solver $<TARGET_FILE:PBCSim-stats>)
    add_test(NAME output_contract
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_output.py
        --solver $<TARGET_FILE:PBCSim> --stats-solver $<TARGET_FILE:PBCSim-stats>
        --default-heuristic ${PBCSIM_DEFAULT_HEURISTIC})
    add_test(NAME examples_exact_mc
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_examples.py
        --solver $<TARGET_FILE:PBCSim>)
    add_test(NAME heuristic_exact_mc
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_heuristics.py
        --solver $<TARGET_FILE:PBCSim-stats> ${PBMC_HEURISTIC_TEST_ARGS})
    add_test(
      NAME gate_0b_exact_mc
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_0b.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_0e_operator_equality
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_0e.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_1_empty_simplifier
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_1.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_brs_audit
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2a.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_2b_bicp
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2b.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME cache_disabled_exact_mc
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2d.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_2e_residual_cache
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2e.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_3a_cs
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3a.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_3b_gcd
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3b.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_3c_cardinality
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3c.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_3d_sc_committed
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3d.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_brs_scope
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4a.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_4b_rpr
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4b.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_rpr_opposite
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_rpr_opposite.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_native_conflict
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_native_conflict.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_root_input
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_root_input.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_root_k
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_root_k.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_lp_time
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_lp_time.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_simplify_pipeline
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_simplify_pipeline.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME revision_ablation
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_ablation.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_4c_rsr
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4c.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_4d_rup
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4d.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_5_lp1_sblp
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_5_lp1.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_5_lp2_sclp
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_5_lp2.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
    add_test(
      NAME gate_5_lp3_rirlp
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_5_lp3.py
              --solver $<TARGET_FILE:PBCSim-stats>
    )
  endif()
endif()
