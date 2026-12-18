# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

cmake_minimum_required(VERSION 3.20)
project(hpx_agents CXX)

find_package(HPX REQUIRED)    # with the distributed runtime

add_executable(
  hpx-agents
  src/agent.cpp
  src/hub.cpp
  src/main.cpp
  src/model.cpp
  src/simulation.cpp
  src/tools.cpp
)

target_link_libraries(
  hpx-agents PRIVATE HPX::hpx HPX::component_storage_component
)

target_compile_options(hpx-agents PRIVATE -Wall -Wextra)
