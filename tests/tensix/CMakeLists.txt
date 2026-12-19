# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The tools on Tensix cores, in Tenstorrent's simulator ttsim: no card needed.
# Each test runs on a single locality, which is all they need, so they are
# started directly.

if(NOT HPX_TENSIX_TTSIM_LIBRARY)
  message(STATUS "AccretiX: no ttsim, the Tensix tests are left out")
  return()
endif()

# rod_kernels: the kernels give the same bits on a Tensix core as on the CPU;
# choosing_executor: the choice of the side
foreach(test rod_kernels choosing_executor)
  add_executable(${test}_test ${test}_test.cpp)
  target_link_libraries(${test}_test PRIVATE accretix_tensix)
  target_compile_options(${test}_test PRIVATE -Wall -Wextra)

  add_test(NAME tensix.${test} COMMAND ${test}_test
                                       --ttsim=${HPX_TENSIX_TTSIM_LIBRARY}
  )

  # ttsim simulates every cycle, which takes its time
  set_tests_properties(tensix.${test} PROPERTIES TIMEOUT 600)
endforeach()
