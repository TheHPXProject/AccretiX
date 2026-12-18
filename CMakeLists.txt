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

add_subdirectory(src)

if(HPX_DEMO_WITH_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
