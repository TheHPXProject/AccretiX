# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The program: the hub, the agents, the tools, and the model
add_executable(
  accretix
  main.cpp
  agents/agent.cpp
  agents/definition.cpp
  agents/hub.cpp
  agents/localities.cpp
  agents/rod.cpp
  model/model.cpp
  tools/tools.cpp
)

# the sources include each other as "agents/agent.hpp" and so on
target_include_directories(accretix PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(
  accretix PRIVATE HPX::hpx HPX::component_storage_component
                   HPX::process_component HPX::supervision_dispatch_component
)

target_compile_options(accretix PRIVATE -Wall -Wextra)

# The kernels of the tools (tools/simulation.hpp) give the same bits on the CPUs
# as on the Tensix cores: like those, they are built without fused multiply-add,
# see simulation.hpp
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(accretix PRIVATE -ffp-contract=off)
endif()

# The tools on the Tensix cores (stage 4): the kernels of the rod, compiled for
# the Tensix cores and built into a library together with the choice of the
# side. The tests of tests/tensix link it too.
if(ACCRETIX_WITH_TENSIX)
  add_library(accretix_tensix STATIC tensix/kernel_statistics.cpp)
  target_include_directories(
    accretix_tensix PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(accretix_tensix PUBLIC HPX::hpx)
  target_compile_definitions(accretix_tensix PUBLIC ACCRETIX_HAVE_TENSIX)
  target_compile_options(accretix_tensix PRIVATE -Wall -Wextra)

  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(accretix_tensix PUBLIC -ffp-contract=off)
  endif()

  # the program accretix_kernels() of accretix_kernels.hpp, made of the kernel
  # list of namespace agents in the header (HPX_TENSIX_KERNELS)
  add_hpx_tensix_program(
    accretix_kernels
    HEADER tools/simulation.hpp
    NAMESPACE agents
    TARGET accretix_tensix
  )

  # the pools of the localities, their options and counts
  target_sources(accretix PRIVATE tensix/setup.cpp)
  target_link_libraries(accretix PRIVATE accretix_tensix)
endif()

# the language model, see language_model.hpp
if(ACCRETIX_WITH_LLAMA)
  target_sources(accretix PRIVATE model/language_model.cpp)
  target_compile_definitions(accretix PRIVATE ACCRETIX_HAVE_LLAMA)
  target_link_libraries(accretix PRIVATE llama-hpx-engine)
endif()
