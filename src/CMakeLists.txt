# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The program: the hub, the agents, the tools, and the model
add_executable(
  hpx-agents main.cpp agents/agent.cpp agents/hub.cpp model/model.cpp
             tools/simulation.cpp tools/tools.cpp
)

# the sources include each other as "agents/agent.hpp" and so on
target_include_directories(hpx-agents PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(
  hpx-agents PRIVATE HPX::hpx HPX::component_storage_component
)

target_compile_options(hpx-agents PRIVATE -Wall -Wextra)

# the language model, see language_model.hpp
if(HPX_DEMO_WITH_LLAMA)
  target_sources(hpx-agents PRIVATE model/language_model.cpp)
  target_compile_definitions(hpx-agents PRIVATE HPX_DEMO_HAVE_LLAMA)
  target_link_libraries(hpx-agents PRIVATE llama-hpx-engine)
endif()
