#  Copyright (c) 2026 TheHPXProject
#
#  SPDX-License-Identifier: BSL-1.0
#  Distributed under the Boost Software License, Version 1.0. (See accompanying
#  file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# A project of its own, as it needs Tracy's server library, which AccretiX
# doesn't: cmake -S tools/tracy_merge -B <dir> -DTRACY_SOURCE_DIR=<tracy>, with
# Tracy at the version that HPX records with.

cmake_minimum_required(VERSION 3.20)
project(accretix_tracy_merge LANGUAGES C CXX)

set(TRACY_SOURCE_DIR
    ""
    CACHE PATH "Tracy's sources, at the version that HPX records with"
)
if(NOT EXISTS "${TRACY_SOURCE_DIR}/cmake/server.cmake")
  message(FATAL_ERROR "TRACY_SOURCE_DIR has to point to Tracy's sources")
endif()

set(CMAKE_CXX_STANDARD 20)
# the statistics give the zones of each source location
set(NO_STATISTICS OFF)

include(${TRACY_SOURCE_DIR}/cmake/version.cmake)
include(${TRACY_SOURCE_DIR}/cmake/config.cmake)
include(${TRACY_SOURCE_DIR}/cmake/vendor.cmake)
include(${TRACY_SOURCE_DIR}/cmake/server.cmake)

add_executable(accretix-tracy-merge tracy_merge.cpp)
target_link_libraries(accretix-tracy-merge PRIVATE TracyServer)
