# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The tools on Tensix cores, in Tenstorrent's simulator ttsim: no card needed.
# Each test runs on a single locality, which is all they need, so they are
# started directly.

# rod_crossover: from which size of the rod on a Tensix core is faster than the
# CPU, with the kernels on larger rods, which are in AccretiX's program (the
# kernel list of simulation.hpp). Built also without ttsim: on the nodes of a
# card it measures with --card.
add_executable(rod_crossover rod_crossover.cpp)
target_link_libraries(rod_crossover PRIVATE accretix_tensix)
target_compile_options(rod_crossover PRIVATE -Wall -Wextra)

if(NOT HPX_TENSIX_TTSIM_LIBRARY)
  message(STATUS "AccretiX: no ttsim, the Tensix tests are left out")
  return()
endif()

# rod_kernels: the kernels give the same bits on a Tensix core as on the CPU;
# choosing_executor: the choice of the side; plate: both for the plate
foreach(test rod_kernels choosing_executor plate)
  add_executable(${test}_test ${test}_test.cpp)
  target_link_libraries(${test}_test PRIVATE accretix_tensix)
  target_compile_options(${test}_test PRIVATE -Wall -Wextra)

  add_test(NAME tensix.${test} COMMAND ${test}_test
                                       --ttsim=${HPX_TENSIX_TTSIM_LIBRARY}
  )

  # ttsim simulates every cycle, which takes its time
  set_tests_properties(tensix.${test} PROPERTIES TIMEOUT 600)
endforeach()

# the plate's tools answer the questions about it
add_executable(
  plate_tools_test
  plate_tools_test.cpp "${PROJECT_SOURCE_DIR}/src/model/find_numbers.cpp"
  "${PROJECT_SOURCE_DIR}/src/model/plate_script.cpp" ${accretix_definitions}
)
target_link_libraries(plate_tools_test PRIVATE accretix_tensix)
target_compile_options(plate_tools_test PRIVATE -Wall -Wextra)
add_test(NAME tensix.plate_tools
         COMMAND plate_tools_test --ttsim=${HPX_TENSIX_TTSIM_LIBRARY}
                 --questions=${PROJECT_SOURCE_DIR}/questions/plate.txt
)
set_tests_properties(tensix.plate_tools PROPERTIES TIMEOUT 600)

# the larger rods give the same bits on a Tensix core as on the CPU: one call of
# each size
add_test(NAME tensix.rod_sizes COMMAND rod_crossover
                                       --ttsim=${HPX_TENSIX_TTSIM_LIBRARY}
)
set_tests_properties(tensix.rod_sizes PROPERTIES TIMEOUT 600)

# a stopped agent gives back its Tensix core
add_executable(agent_stop_test agent_stop_test.cpp ${accretix_agent})
target_link_libraries(
  agent_stop_test PRIVATE accretix_tensix ${accretix_agent_libraries}
)
target_compile_options(agent_stop_test PRIVATE -Wall -Wextra)

add_test(NAME tensix.agent_stop COMMAND agent_stop_test
                                        --ttsim=${HPX_TENSIX_TTSIM_LIBRARY}
)
set_tests_properties(tensix.agent_stop PROPERTIES TIMEOUT 600)
