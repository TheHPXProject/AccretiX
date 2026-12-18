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
  agents/hub.cpp
  agents/localities.cpp
  model/model.cpp
  tools/simulation.cpp
  tools/tools.cpp
)

# the sources include each other as "agents/agent.hpp" and so on
target_include_directories(accretix PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(
  accretix PRIVATE HPX::hpx HPX::component_storage_component
                   HPX::process_component HPX::supervision_dispatch_component
)

target_compile_options(accretix PRIVATE -Wall -Wextra)

# the language model, see language_model.hpp
if(ACCRETIX_WITH_LLAMA)
  target_sources(accretix PRIVATE model/language_model.cpp)
  target_compile_definitions(accretix PRIVATE ACCRETIX_HAVE_LLAMA)
  target_link_libraries(accretix PRIVATE llama-hpx-engine)
endif()
