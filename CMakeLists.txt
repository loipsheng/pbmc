cmake_minimum_required(VERSION 3.5)
project(pbmc CXX)
set(CMAKE_CXX_STANDARD 17)

option(PBMC_STATIC_BUILD "build pbmc as a static execution file" off)
option(RS_LOWER_PREC "Int256 instead of mpz_int in parts of roundingsat" ON)
option(PBMC_USE_GLPK "enable GLPK-backed LP simplification candidates" OFF)
option(PBMC_USE_PATOH "enable PaToH-backed DHP, DHP-P and SHP branch heuristics" OFF)
set(PBMC_PATOH_ROOT "" CACHE PATH "optional PaToH installation prefix")
if(PBMC_USE_PATOH)
  find_path(PBMC_PATOH_INCLUDE_DIR patoh.h HINTS
    "${PBMC_PATOH_ROOT}/include" "${CMAKE_CURRENT_SOURCE_DIR}/AAAI_EDPLLSim/src")
  find_library(PBMC_PATOH_LIBRARY NAMES patoh HINTS
    "${PBMC_PATOH_ROOT}/lib" "${CMAKE_CURRENT_SOURCE_DIR}/AAAI_EDPLLSim/lib")
  if(NOT PBMC_PATOH_INCLUDE_DIR OR NOT PBMC_PATOH_LIBRARY)
    message(FATAL_ERROR "PBMC_USE_PATOH requires patoh.h and libpatoh; set PBMC_PATOH_ROOT or disable it")
  endif()
endif()
set(PBMC_GLPK_ROOT "" CACHE PATH "optional local GLPK installation prefix")

if(PBMC_USE_GLPK)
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
      "PBMC_USE_GLPK=ON requires glpk.h and libglpk; run 'make deps-glpk', set PBMC_GLPK_ROOT, install GLPK, or disable the option")
  endif()
endif()

link_directories(/usr/local/lib)
include_directories(${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/flow-cutter-pace17/src ${CMAKE_CURRENT_SOURCE_DIR}/roundingsat /usr/local/include)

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

add_subdirectory(flow-cutter-pace17)
add_subdirectory(roundingsat)

add_library(pbmc STATIC 
	core/ComponentCache.cc core/ComponentManager.cc core/Counter.cc core/simplify.cc
	core/Config.cc core/Instance.cc core/heuristic.cc ddnnf/DecisionTree.cc
	core/Solver.cc 
	utils/Options.cc utils/System.cc
	preprocessor/Preprocessor.cc preprocessor/TestSolver.cc 
	preprocessor/lib_sharpsat_td/subsumer.cpp
	preprocessor/TreeDecomposition.cc preprocessor/IFlowCutter.cc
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
if(PBMC_USE_GLPK)
  target_compile_definitions(pbmc PRIVATE PBMC_USE_GLPK=1)
  target_include_directories(pbmc PRIVATE ${PBMC_GLPK_INCLUDE_DIR})
  target_link_libraries(pbmc PUBLIC ${PBMC_GLPK_LIBRARY})
endif()

add_executable(pbmc-bin core/Main.cc)
set_target_properties(pbmc-bin PROPERTIES OUTPUT_NAME pbmc)

target_link_libraries(pbmc-bin pbmc roundingsat flowcutter z mpfr gmp gmpxx $<$<BOOL:${PBMC_STATIC_BUILD}>:-static>)

include(CTest)
if(BUILD_TESTING)
  add_executable(heuristic-test tests/inprocessing/heuristic_test.cc)
  target_link_libraries(heuristic-test pbmc roundingsat flowcutter z mpfr gmp gmpxx)
  add_test(NAME heuristic_unit COMMAND heuristic-test)
  add_executable(equality-metadata-test tests/inprocessing/equality_metadata_test.cc)
  target_link_libraries(equality-metadata-test gmp gmpxx)
  add_test(NAME gate_0e_equality_metadata COMMAND equality-metadata-test)

  add_executable(equality-gc-test tests/inprocessing/equality_gc_test.cc)
  target_link_libraries(equality-gc-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_0e_equality_gc COMMAND equality-gc-test)

  add_executable(simplify-result-test tests/inprocessing/simplify_result_test.cc)
  add_test(NAME gate_1_simplify_result COMMAND simplify-result-test)

  add_executable(budget-test tests/inprocessing/budget_test.cc)
  target_link_libraries(budget-test pbmc roundingsat flowcutter z mpfr gmp gmpxx)
  add_test(NAME revision_node_budget_unit COMMAND budget-test)

  add_executable(root-input-test tests/inprocessing/root_input_test.cc)
  target_link_libraries(root-input-test pbmc roundingsat flowcutter z mpfr gmp gmpxx)
  add_test(NAME revision_root_input_unit COMMAND root-input-test)

  add_executable(root-k-test tests/inprocessing/root_k_test.cc)
  target_link_libraries(root-k-test pbmc roundingsat flowcutter z mpfr gmp gmpxx)
  add_test(NAME revision_root_k_unit COMMAND root-k-test)

  add_executable(dirty-test tests/inprocessing/dirty_test.cc)
  target_link_libraries(dirty-test pbmc roundingsat flowcutter z mpfr gmp gmpxx)
  add_test(NAME revision_normalize_dirty_unit COMMAND dirty-test)

  add_executable(conflict-test tests/inprocessing/conflict_test.cc)
  target_link_libraries(conflict-test pbmc roundingsat flowcutter z mpfr gmp gmpxx)
  add_test(NAME revision_simplify_conflict_unit COMMAND conflict-test)

  add_executable(brs-audit-test tests/inprocessing/brs_audit_test.cc)
  target_link_libraries(brs-audit-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME revision_brs_audit_unit COMMAND brs-audit-test)

  add_executable(bicp-test tests/inprocessing/bicp_test.cc)
  target_link_libraries(bicp-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_2b_bicp_unit COMMAND bicp-test)

  add_executable(reference-key-test tests/inprocessing/reference_key_test.cc)
  target_link_libraries(reference-key-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_2e1_reference_key COMMAND reference-key-test)

  add_executable(cs-test tests/inprocessing/cs_test.cc)
  target_link_libraries(cs-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_3a_cs_unit COMMAND cs-test)

  add_executable(gcd-test tests/inprocessing/gcd_test.cc)
  target_link_libraries(gcd-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_3b_gcd_unit COMMAND gcd-test)

  add_executable(cardinality-test tests/inprocessing/cardinality_test.cc)
  target_link_libraries(cardinality-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_3c_cardinality_unit COMMAND cardinality-test)

  add_executable(sc-test tests/inprocessing/sc_test.cc)
  target_link_libraries(sc-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_3d_sc_committed_unit COMMAND sc-test)

  add_executable(brs-test tests/inprocessing/brs_test.cc)
  target_link_libraries(brs-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME revision_brs_scope_unit COMMAND brs-test)

  add_executable(rpr-test tests/inprocessing/rpr_test.cc)
  target_link_libraries(rpr-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_4b_rpr_unit COMMAND rpr-test)

  add_executable(rsr-test tests/inprocessing/rsr_test.cc)
  target_link_libraries(rsr-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_4c_rsr_unit COMMAND rsr-test)

  add_executable(rup-test tests/inprocessing/rup_test.cc)
  target_link_libraries(rup-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_4d_rup_unit COMMAND rup-test)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME revision_rup_memory COMMAND rup-test --memory)
    set_tests_properties(revision_rup_memory PROPERTIES TIMEOUT 30)
  endif()

  if(PBMC_USE_GLPK)
    add_executable(sblp-test tests/inprocessing/sblp_test.cc)
    target_link_libraries(sblp-test
      pbmc roundingsat flowcutter z mpfr gmp gmpxx
    )
    add_test(NAME gate_5_lp1_sblp_unit COMMAND sblp-test)

    add_executable(sclp-test tests/inprocessing/sclp_test.cc)
    target_link_libraries(sclp-test
      pbmc roundingsat flowcutter z mpfr gmp gmpxx
    )
    add_test(NAME gate_5_lp2_sclp_unit COMMAND sclp-test)

    add_executable(rirlp-test tests/inprocessing/rirlp_test.cc)
    target_link_libraries(rirlp-test
      pbmc roundingsat flowcutter z mpfr gmp gmpxx
    )
    add_test(NAME gate_5_lp3_rirlp_unit COMMAND rirlp-test)
  endif()

  add_executable(overlay-test tests/inprocessing/overlay_test.cc)
  target_link_libraries(overlay-test
    pbmc roundingsat flowcutter z mpfr gmp gmpxx
  )
  add_test(NAME gate_3e_overlay_undo COMMAND overlay-test)

  find_package(PythonInterp 3 QUIET)
  if(PYTHONINTERP_FOUND)
    set(PBMC_HEURISTIC_TEST_ARGS)
    if(PBMC_USE_PATOH)
      list(APPEND PBMC_HEURISTIC_TEST_ARGS --patoh)
    endif()
    add_test(NAME heuristic_exact_mc
      COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_heuristics.py
        --solver $<TARGET_FILE:pbmc-bin> ${PBMC_HEURISTIC_TEST_ARGS})
    add_test(
      NAME gate_0b_exact_mc
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_0b.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_0e_operator_equality
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_0e.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_1_empty_simplifier
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_1.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_brs_audit
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2a.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_2b_bicp
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2b.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_2d_cache_bypass
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2d.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_2e_residual_cache
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_2e.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_3a_cs
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3a.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_3b_gcd
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3b.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_3c_cardinality
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3c.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_3d_sc_committed
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_3d.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_brs_scope
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4a.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_4b_rpr
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4b.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_rpr_opposite
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_rpr_opposite.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_native_conflict
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_native_conflict.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_root_input
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_root_input.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_root_k
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_root_k.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_lp_time
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_lp_time.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME revision_lp_full
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_lp_full.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_4c_rsr
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4c.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    add_test(
      NAME gate_4d_rup
      COMMAND ${PYTHON_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_4d.py
              --solver $<TARGET_FILE:pbmc-bin>
    )
    if(PBMC_USE_GLPK)
      add_test(
        NAME gate_5_lp1_sblp
        COMMAND ${PYTHON_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_5_lp1.py
                --solver $<TARGET_FILE:pbmc-bin>
      )
      add_test(
        NAME gate_5_lp2_sclp
        COMMAND ${PYTHON_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_5_lp2.py
                --solver $<TARGET_FILE:pbmc-bin>
      )
      add_test(
        NAME gate_5_lp3_rirlp
        COMMAND ${PYTHON_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/inprocessing/run_gate_5_lp3.py
                --solver $<TARGET_FILE:pbmc-bin>
      )
    endif()
  endif()
endif()
