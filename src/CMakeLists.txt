# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The tools on the Tensix cores (stage 4): the kernels of the rod, compiled for
# the Tensix cores and built into a library together with the choice of the side
# and the pools of the localities. It is a shared library, as the program, the
# library of the agents and the plugin library of the kinds all use the state of
# the pools and of the kernel statistics, which must exist only once. The tests
# of tests/tensix link it too.
if(ACCRETIX_WITH_TENSIX)
  add_library(
    accretix_tensix SHARED tensix/kernel_statistics.cpp tensix/setup.cpp
  )
  target_include_directories(
    accretix_tensix PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(accretix_tensix PUBLIC HPX::hpx)
  target_compile_definitions(accretix_tensix PUBLIC ACCRETIX_HAVE_TENSIX)
  target_compile_options(accretix_tensix PRIVATE -Wall -Wextra)

  # The kernels of the tools (tools/simulation.hpp) give the same bits on the
  # CPUs as on the Tensix cores: like those, they are built without fused
  # multiply-add, see simulation.hpp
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
endif()

# The library of the agents: the hub, the agent component, the localities, the
# routing, the base class of the factories of the kinds
# (agents/agent_factory.hpp) and the model. It knows no kind of agents: those
# are plugins, see below.
add_library(
  accretix_agents SHARED
  agents/agent.cpp
  agents/agent_factory.cpp
  agents/definition.cpp
  agents/hub.cpp
  agents/localities.cpp
  agents/router.cpp
  model/coordinator_script.cpp
  model/find_numbers.cpp
  model/model.cpp
  model/plate_script.cpp
  tools/tools.cpp
)

# the sources include each other as "agents/agent.hpp" and so on
target_include_directories(accretix_agents PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# the hub needs these
target_link_libraries(
  accretix_agents
  PUBLIC HPX::hpx HPX::component_storage_component HPX::process_component
         HPX::supervision_dispatch_component
)

# exports what the program and the kinds use (agents/export_definitions.hpp)
target_compile_definitions(accretix_agents PRIVATE ACCRETIX_AGENTS_EXPORTS)
target_compile_options(accretix_agents PRIVATE -Wall -Wextra)

# The scripted model computes the answers it expects with the kernels of the
# tools, see the comment on accretix_tensix
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(accretix_agents PUBLIC -ffp-contract=off)
endif()

if(ACCRETIX_WITH_TENSIX)
  target_link_libraries(accretix_agents PUBLIC accretix_tensix)
endif()

# the language model, see language_model.hpp
if(ACCRETIX_WITH_LLAMA)
  target_sources(
    accretix_agents PRIVATE model/language_model.cpp
                            model/kv_store.cpp model/session_parts_store.cpp
  )
  target_compile_definitions(accretix_agents PUBLIC ACCRETIX_HAVE_LLAMA)
  target_link_libraries(accretix_agents PRIVATE llama-hpx-engine)
endif()

# The kinds of agents for heat conduction: the rod, the plate and the
# coordinator for questions about both, as one plugin library (see
# agents/heat_agents.cpp). HPX's function sets the name the runtime loads it by
# (HPX_PLUGIN_NAME, the file is libhpx_accretix_heat.so) and puts it into
# lib/hpx, where the runtime finds it. NOEXPORT: it isn't part of HPX's exported
# targets.
add_hpx_library(
  accretix_heat PLUGIN NOEXPORT
  SOURCES agents/coordinator.cpp agents/heat_agents.cpp agents/plate.cpp
          agents/rod.cpp
  DEPENDENCIES accretix_agents
  FOLDER "Plugins"
)

target_compile_options(accretix_heat PRIVATE -Wall -Wextra)

# The program. It loads the kinds of agents at run time, so they are built with
# it, without being linked.
add_executable(accretix main.cpp)

target_link_libraries(accretix PRIVATE accretix_agents)

target_compile_options(accretix PRIVATE -Wall -Wextra)

add_dependencies(accretix accretix_heat)
