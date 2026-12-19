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
set(ACCRETIX_TEST_THREADS
    2
    CACHE STRING "Number of HPX worker threads of each locality in the tests"
)

# Adds a test that runs the demonstrator on the given number of localities, with
# the given options of the demonstrator
function(add_demo_test name localities)
  add_test(
    NAME demo.${name}
    COMMAND
      "${Python3_EXECUTABLE}" "${HPXRUN}" $<TARGET_FILE:accretix> -l
      ${localities} -t ${ACCRETIX_TEST_THREADS} -p tcp -- --questions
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

# Localities that the program starts itself while it runs, and that leave or are
# killed. The program runs on one locality, which accepts the others.
# Supervision takes a locality for gone after 2 s without an answer, instead of
# HPX's 60 s. The started localities get as many threads as the others, as HPX
# refuses more than the machine has processing units.
set(started_localities
    --hpx:expect-connecting-localities --start-localities=3 --detect-ms=2000
    --locality-threads=${ACCRETIX_TEST_THREADS}
)

add_demo_test(started 1 ${started_localities})
add_demo_test(
  started_move_park_lose 1 ${started_localities} --move-every=2 --park-every=3
  --lose-every=5
)
add_demo_test(kill 1 ${started_localities} --kill-every=10)
add_demo_test(leave 1 ${started_localities} --leave-every=10)
add_demo_test(
  leave_replace 1 ${started_localities} --leave-every=10 --replace-gone
)
add_demo_test(
  kill_replace 1 ${started_localities} --kill-every=15 --replace-gone
)
add_demo_test(
  come_and_go
  1
  ${started_localities}
  --leave-every=10
  --kill-every=7
  --replace-gone
  --move-every=2
  --park-every=3
  --lose-every=5
)

# The tools on Tensix cores (stage 4)
if(ACCRETIX_WITH_TENSIX)
  add_subdirectory(tensix)
endif()

# The demonstrator with the kernels of the tools on simulated Tensix cores: each
# locality simulates a card of its own. The answers have to be right wherever
# the kernels run.
if(ACCRETIX_WITH_TENSIX AND HPX_TENSIX_TTSIM_LIBRARY)
  set(ttsim --tensix=ttsim=${HPX_TENSIX_TTSIM_LIBRARY})

  add_demo_test(tensix_one_locality 1 ${ttsim})
  add_demo_test(tensix_four_localities 4 ${ttsim})
  add_demo_test(tensix_move 4 ${ttsim} --move-every=1)
  add_demo_test(tensix_always 4 ${ttsim},always)
  add_demo_test(
    tensix_kill_replace 1 ${started_localities} ${ttsim} --kill-every=15
    --replace-gone
  )
endif()
