# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The compiler options of everything here. The libraries below link this target
# PUBLIC, so whatever links one of them is built with these options too.
#
# The kernels of the tools (tools/simulation.hpp) give the same bits on the CPUs
# as on the Tensix cores: like those, they are built without fused multiply-add.
# The scripted model computes the answers it expects with the same kernels.
add_library(accretix_options INTERFACE)
target_compile_options(accretix_options INTERFACE -Wall -Wextra)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(accretix_options INTERFACE -ffp-contract=off)
endif()

# The tools on the Tensix cores: the kernels of the rod and the plate, compiled
# for them and built into a library together with the choice of the side and the
# pools of the localities. It is a shared library, as the program and the
# library of the agents both use the state of the pools and of the kernel
# statistics, which must exist only once. The tests of tests/tensix link it too.
if(ACCRETIX_WITH_TENSIX)
  add_library(
    accretix_tensix SHARED tensix/kernel_statistics.cpp tensix/setup.cpp
  )
  target_include_directories(
    accretix_tensix PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}"
  )
  target_link_libraries(accretix_tensix PUBLIC accretix_options HPX::hpx)
  target_compile_definitions(accretix_tensix PUBLIC ACCRETIX_HAVE_TENSIX)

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
# stores, the routing, the base class of the factories of the kinds
# (agents/agent_factory.hpp), the model, and the reader of the question files.
# The only kind of agents that it has itself is the coordinator, which asks the
# others: those are plugins, see below.
add_library(
  accretix_agents SHARED
  agents/agent.cpp
  agents/agent_factory.cpp
  agents/clock_offset.cpp
  agents/conversation_store.cpp
  agents/coordinator.cpp
  agents/definition.cpp
  agents/hub.cpp
  agents/localities.cpp
  agents/process_end.cpp
  agents/questions.cpp
  agents/router.cpp
  agents/state_locality.cpp
  model/coordinator_script.cpp
  model/device_holder.cpp
  model/find_numbers.cpp
  model/held_device.cpp
  model/model.cpp
  model/model_counters.cpp
  model/plate_script.cpp
  model/power_reader.cpp
  model/rod_script.cpp
  model/scripts.cpp
  tools/tools.cpp
)

# the sources include each other as "agents/agent.hpp" and so on
target_include_directories(accretix_agents PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# the hub needs these
target_link_libraries(
  accretix_agents
  PUBLIC accretix_options HPX::hpx HPX::component_storage_component
         HPX::process_component HPX::supervision_dispatch_component
)

# exports what the program and the kinds use (agents/export_definitions.hpp)
target_compile_definitions(accretix_agents PRIVATE ACCRETIX_AGENTS_EXPORTS)

if(ACCRETIX_WITH_TENSIX)
  target_link_libraries(accretix_agents PUBLIC accretix_tensix)
endif()

# The language model, see language_model.hpp, and its KV store. Without
# llama.cpp, the language model can't be created (model/without_llama.cpp).
if(ACCRETIX_WITH_LLAMA)
  target_sources(
    accretix_agents
    PRIVATE model/chat_prompt.cpp
            model/device_times.cpp
            model/engine_setup.cpp
            model/kv_link.cpp
            model/kv_store.cpp
            model/language_model.cpp
            model/load_weights.cpp
            model/prompt_tokens.cpp
            model/reply_parsing.cpp
            model/session_parts_store.cpp
            model/weights_file.cpp
            model/weights_source.cpp
  )
  target_compile_definitions(accretix_agents PUBLIC ACCRETIX_HAVE_LLAMA)
  target_link_libraries(accretix_agents PRIVATE llama-hpx-engine)
else()
  target_sources(accretix_agents PRIVATE model/without_llama.cpp)
endif()

# The kinds of agents for heat conduction: the rod and the plate, as one plugin
# library (see agents/heat_agents.cpp). HPX's function sets the name the runtime
# loads it by (HPX_PLUGIN_NAME, the file is libhpx_accretix_heat.so) and puts it
# into lib/hpx, where the runtime finds it. NOEXPORT: it isn't part of HPX's
# exported targets.
add_hpx_library(
  accretix_heat PLUGIN NOEXPORT
  SOURCES agents/heat_agents.cpp agents/plate.cpp agents/rod.cpp
  DEPENDENCIES accretix_agents
  FOLDER "Plugins"
)

# The agents whose tools are written in Python (python/python_agents.cpp). The
# source of the Python module that their files import becomes a part of the
# library, as a string, so that no other file is needed at run time.
if(ACCRETIX_WITH_PYTHON)
  set_property(
    DIRECTORY
    APPEND
    PROPERTY CMAKE_CONFIGURE_DEPENDS python/accretix.py
  )
  file(READ python/accretix.py accretix_module)
  configure_file(
    python/accretix_module.hpp.in
    "${CMAKE_CURRENT_BINARY_DIR}/python/accretix_module.hpp" @ONLY
  )

  add_hpx_library(
    accretix_python PLUGIN NOEXPORT
    SOURCES python/python_agents.cpp
    DEPENDENCIES accretix_agents pybind11::embed
    FOLDER "Plugins"
  )
  target_include_directories(
    accretix_python PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
  )
endif()

# The program. It loads the kinds of agents at run time, so they are built with
# it, without being linked.
add_executable(accretix main.cpp)

target_link_libraries(accretix PRIVATE accretix_agents)

add_dependencies(accretix accretix_heat)
if(ACCRETIX_WITH_PYTHON)
  add_dependencies(accretix accretix_python)
  target_compile_definitions(accretix PRIVATE ACCRETIX_HAVE_PYTHON)
endif()

# The agents as tools over MCP: the endpoint in the program, and the MCP server,
# which starts the program and has no part of HPX
if(ACCRETIX_WITH_MCP)
  target_sources(accretix PRIVATE mcp/endpoint.cpp)
  target_compile_definitions(accretix PRIVATE ACCRETIX_HAVE_MCP)
  target_link_libraries(accretix PRIVATE mcp::sdk)

  add_executable(
    accretix_mcp mcp/child_process.cpp mcp/instance.cpp mcp/server.cpp
  )
  target_include_directories(accretix_mcp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(accretix_mcp PRIVATE accretix_options mcp::sdk)
  add_dependencies(accretix_mcp accretix)
endif()
