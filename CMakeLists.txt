# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

cmake_minimum_required(VERSION 3.20)
project(hpx_blackhole_demo CXX)

# HPX with the distributed runtime, a parcelport, and the component storage
find_package(HPX REQUIRED)

option(HPX_DEMO_WITH_TESTS "Run the demonstrator as tests with ctest" ON)

# A language model through the HPX engine of llama.cpp (stage 2), built from the
# sources of the branch hpx-engine of TheHPXProject/llama.cpp
option(HPX_DEMO_WITH_LLAMA "Use a language model through llama.cpp" OFF)

if(HPX_DEMO_WITH_LLAMA)
  set(LLAMA_CPP_DIR
      ""
      CACHE PATH "The sources of llama.cpp with the HPX engine"
  )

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

  add_subdirectory("${LLAMA_CPP_DIR}" llama.cpp EXCLUDE_FROM_ALL)
endif()

add_subdirectory(src)

if(HPX_DEMO_WITH_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
