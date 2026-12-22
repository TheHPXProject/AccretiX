# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

cmake_minimum_required(VERSION 3.20)
project(accretix CXX)

# HPX with the distributed runtime, a parcelport, and the component storage
find_package(HPX REQUIRED)

option(ACCRETIX_WITH_TESTS "Run the demonstrator as tests with ctest" ON)

# A language model through the HPX engine of llama.cpp (stage 2), from the
# branch hpx-engine of TheHPXProject/llama.cpp: either built from its sources in
# LLAMA_CPP_DIR, or, if LLAMA_CPP_DIR is empty, an installed one found with
# find_package (llama-hpx-engine_DIR or CMAKE_PREFIX_PATH)
option(ACCRETIX_WITH_LLAMA "Use a language model through llama.cpp" OFF)

if(ACCRETIX_WITH_LLAMA)
  set(LLAMA_CPP_DIR
      ""
      CACHE PATH "The sources of llama.cpp with the HPX engine"
  )

  if(NOT LLAMA_CPP_DIR)
    # the installed engine brings the imported targets llama-hpx-engine,
    # llama-common and llama
    find_package(llama-hpx-engine CONFIG REQUIRED)
    message(STATUS "The HPX engine of llama.cpp: ${llama-hpx-engine_DIR}")
  else()
    if(NOT EXISTS "${LLAMA_CPP_DIR}/tools/hpx-continuous-batch-gate/engine.h")
      message(
        FATAL_ERROR
          "LLAMA_CPP_DIR (${LLAMA_CPP_DIR}) has no HPX engine, use the branch "
          "hpx-engine of https://github.com/TheHPXProject/llama.cpp"
      )
    endif()

    # only the library, the common part and the engine
    set(LLAMA_BUILD_COMMON
        ON
        CACHE BOOL "" FORCE
    )
    set(LLAMA_BUILD_TOOLS
        ON
        CACHE BOOL "" FORCE
    )
    set(LLAMA_BUILD_HPX_CONTINUOUS_BATCH_GATE
        ON
        CACHE BOOL "" FORCE
    )
    set(LLAMA_BUILD_SERVER
        OFF
        CACHE BOOL "" FORCE
    )
    set(LLAMA_BUILD_EXAMPLES
        OFF
        CACHE BOOL "" FORCE
    )
    set(LLAMA_BUILD_TESTS
        OFF
        CACHE BOOL "" FORCE
    )
    set(LLAMA_CURL
        OFF
        CACHE BOOL "" FORCE
    )
    set(LLAMA_OPENSSL
        OFF
        CACHE BOOL "" FORCE
    )
    # llama.cpp's compute threads are HPX threads: they share the cores with the
    # agents instead of competing with them
    set(GGML_OPENMP
        OFF
        CACHE BOOL "" FORCE
    )
    set(GGML_HPX
        ON
        CACHE BOOL "" FORCE
    )

    add_subdirectory("${LLAMA_CPP_DIR}" llama.cpp EXCLUDE_FROM_ALL)
  endif()
endif()

# The tools on the Tensix cores of a Tenstorrent card (stage 4): needs HPX with
# the module async_tensix (HPX_WITH_TENSIX) and the compiler for the Tensix
# cores (sfpi)
option(ACCRETIX_WITH_TENSIX "Run the tools on Tensix cores too" OFF)

if(ACCRETIX_WITH_TENSIX)
  if(NOT HPX_WITH_TENSIX OR NOT COMMAND add_hpx_tensix_program)
    message(
      FATAL_ERROR
        "ACCRETIX_WITH_TENSIX needs HPX built with HPX_WITH_TENSIX=ON and the "
        "compiler for the Tensix cores"
    )
  endif()
endif()

# The kinds of agents with their tools, and an agent with the scripted model.
# The tests are built from these sources, too. A new definition is added here.
set(accretix_definitions
    "${PROJECT_SOURCE_DIR}/src/agents/coordinator.cpp"
    "${PROJECT_SOURCE_DIR}/src/agents/definition.cpp"
    "${PROJECT_SOURCE_DIR}/src/agents/plate.cpp"
    "${PROJECT_SOURCE_DIR}/src/agents/rod.cpp"
    "${PROJECT_SOURCE_DIR}/src/agents/router.cpp"
    "${PROJECT_SOURCE_DIR}/src/tools/tools.cpp"
)
set(accretix_agent
    ${accretix_definitions}
    "${PROJECT_SOURCE_DIR}/src/agents/agent.cpp"
    "${PROJECT_SOURCE_DIR}/src/agents/hub.cpp"
    "${PROJECT_SOURCE_DIR}/src/agents/localities.cpp"
    "${PROJECT_SOURCE_DIR}/src/model/model.cpp"
    "${PROJECT_SOURCE_DIR}/src/model/coordinator_script.cpp"
    "${PROJECT_SOURCE_DIR}/src/model/find_numbers.cpp"
    "${PROJECT_SOURCE_DIR}/src/model/plate_script.cpp"
)
# what everything built from accretix_agent links: the hub needs these
set(accretix_agent_libraries
    HPX::hpx HPX::component_storage_component HPX::process_component
    HPX::supervision_dispatch_component
)

add_subdirectory(src)

if(ACCRETIX_WITH_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
