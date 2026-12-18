# Copyright (c) 2026 TheHPXProject
#
# SPDX-License-Identifier: BSL-1.0
# Distributed under the Boost Software License, Version 1.0. (See accompanying
# file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt)

# The demonstrator answers all questions right, or it fails. The tests run it
# with hpxrun.py, which comes with HPX, on several localities, with agents that
# are moved, parked or lost on the way.

find_package(Python3 REQUIRED COMPONENTS Interpreter)

find_program(HPXRUN hpxrun.py HINTS "${HPX_PREFIX}/bin" REQUIRED)

# HPX refuses to start a locality with more threads than the machine has
# processing units. The runners of GitHub for private repositories have only 2,
# so 2 is the default; all localities of a test share the same cores, which the
# tests don't mind.
set(HPX_DEMO_TEST_THREADS
    2
    CACHE STRING "Number of HPX worker threads of each locality in the tests"
)

# Adds a test that runs the demonstrator on the given number of localities, with
# the given options of the demonstrator
function(add_demo_test name localities)
  add_test(
    NAME demo.${name}
    COMMAND
      "${Python3_EXECUTABLE}" "${HPXRUN}" $<TARGET_FILE:hpx-agents> -l
      ${localities} -t ${HPX_DEMO_TEST_THREADS} -p tcp -- --questions
      "${PROJECT_SOURCE_DIR}/questions/heat.txt" ${ARGN}
  )

  # the localities of one run use fixed TCP ports on this machine
  set_tests_properties(demo.${name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endfunction()

add_demo_test(one_locality 1)
add_demo_test(two_localities 2)
add_demo_test(four_localities 4)
add_demo_test(one_agent 4 --agents=1)
add_demo_test(move 4 --move-every=1)
add_demo_test(park_one_locality 1 --park-every=1)
add_demo_test(park 4 --park-every=1)
add_demo_test(lose 4 --lose-every=2)
add_demo_test(all 4 --park-every=2 --move-every=3 --lose-every=5 --agents=30)
