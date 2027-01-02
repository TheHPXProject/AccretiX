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
# processing units. 2 is the default, so that the tests run on small machines
# too; all localities of a test share the same cores, which the tests don't
# mind.
set(ACCRETIX_TEST_THREADS
    2
    CACHE STRING "Number of HPX worker threads of each locality in the tests"
)

# Adds the test <name>, which runs the program of <target> with hpxrun.py on the
# given number of localities, with the arguments that follow
function(add_hpxrun_test name target localities)
  add_test(
    NAME ${name}
    COMMAND "${Python3_EXECUTABLE}" "${HPXRUN}" $<TARGET_FILE:${target}> -l
            ${localities} -t ${ACCRETIX_TEST_THREADS} -p tcp -- ${ARGN}
  )

  # the localities of one run use fixed TCP ports on this machine
  set_tests_properties(${name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endfunction()

# Adds the test demo.<name>, which runs the demonstrator on the given number of
# localities, with the options of the demonstrator that follow. The agents are
# those of KIND, rod by default, and get the questions of the file QUESTIONS,
# heat.txt by default, in the directory questions unless it has a path.
function(add_demo_test name localities)
  cmake_parse_arguments(PARSE_ARGV 2 demo "" "KIND;QUESTIONS" "")
  if(NOT demo_KIND)
    set(demo_KIND rod)
  endif()
  if(NOT demo_QUESTIONS)
    set(demo_QUESTIONS heat.txt)
  endif()
  get_filename_component(
    questions "${demo_QUESTIONS}" ABSOLUTE BASE_DIR
    "${PROJECT_SOURCE_DIR}/questions"
  )

  add_hpxrun_test(
    demo.${name}
    accretix
    ${localities}
    --kind=${demo_KIND}
    --questions
    "${questions}"
    ${demo_UNPARSED_ARGUMENTS}
  )
endfunction()

# The tests below link the library of the agents, and the plugin library of the
# kinds where they call its functions directly. They are in bin, like the
# program, so the runtime finds the plugins in lib/hpx as it does for the
# program.

# Adds the test program <program>_test, built from <program>_test.cpp and linked
# with the LIBRARIES, and the test <name> that runs it with the ARGUMENTS on one
# locality, for TIMEOUT seconds at most. With MOVED, also the test <name>_moved,
# which runs it on two localities with hpxrun.py, for what it does with another
# locality. Also used by tests/tensix.
function(add_unit_test name program)
  cmake_parse_arguments(
    PARSE_ARGV 2 unit "MOVED" "TIMEOUT" "LIBRARIES;ARGUMENTS"
  )

  add_executable(${program}_test ${program}_test.cpp)
  target_link_libraries(${program}_test PRIVATE ${unit_LIBRARIES})

  # test_helpers.hpp
  target_include_directories(
    ${program}_test PRIVATE "${PROJECT_SOURCE_DIR}/tests"
  )

  add_test(NAME ${name} COMMAND ${program}_test ${unit_ARGUMENTS})
  if(unit_TIMEOUT)
    set_tests_properties(${name} PROPERTIES TIMEOUT ${unit_TIMEOUT})
  endif()

  if(unit_MOVED)
    add_hpxrun_test(${name}_moved ${program}_test 2)
  endif()
endfunction()

# The definitions of the agents, and their versions. With the kernels on the
# CPUs: tests/tensix has the tests of the Tensix cores.
add_unit_test(
  definitions definition
  LIBRARIES accretix_agents accretix_heat HPX::wrap_main
  ARGUMENTS --hpx:threads=1
)

# With one kind of agents only, there is no coordinator
add_unit_test(
  one_kind one_kind
  LIBRARIES accretix_agents HPX::wrap_main
  ARGUMENTS --hpx:threads=1
            --hpx:ini=hpx.plugins.accretix_agent_plate.enabled!=0
)

# The agents whose tools are written in Python: their tools, and files that
# can't be used, with the errors that their users get
if(ACCRETIX_WITH_PYTHON)
  set(python_files "${CMAKE_CURRENT_SOURCE_DIR}/python")
  add_unit_test(
    python_agents python_agents
    LIBRARIES accretix_agents
    ARGUMENTS
      --hpx:threads=${ACCRETIX_TEST_THREADS}
      --hpx:ini=accretix.python_tools!=${python_files}/basic_tool.py,${python_files}/checks.py,${python_files}/uses_helper.py,${python_files}/other/uses_other_helper.py,${python_files}/keeps_data.py
  )
  foreach(
    refused
    "no_tools:no function with @tool"
    "bad_type:the parameter a"
    "no_result:has to return"
    "broken:SyntaxError"
    "missing:FileNotFoundError"
    "same_name:two tools have the name multiply"
    "two_agents:more than one class with @agent"
    "agent_and_function:but two is a function"
    "agent_not_marked:First has methods with @tool, but isn't"
    "agent_no_tools:First has no method with @tool"
    "agent_static:the tool one has to be a method"
    "agent_not_made:missing 1 required positional argument"
    "agent_not_saved:data can't be saved"
    "bad_limit:the time limit 0"
  )
    string(REGEX MATCH "^([a-z_]+):(.*)$" _ "${refused}")
    add_test(
      NAME python_agents_${CMAKE_MATCH_1}
      COMMAND
        python_agents_test --hpx:threads=1
        --hpx:ini=accretix.python_tools!=${python_files}/${CMAKE_MATCH_1}.py
        "--refused=${CMAKE_MATCH_2}"
    )
  endforeach()

  # The name of AccretiX's own agent
  add_test(
    NAME python_agents_coordinator
    COMMAND
      python_agents_test --hpx:threads=1
      --hpx:ini=accretix.python_tools!=${python_files}/coordinator.py
      "--refused=the name of AccretiX's own agent"
  )

  # A tool that must not run twice, with agents, hubs and stores that are lost
  add_unit_test(
    not_twice not_twice
    TIMEOUT 120
    LIBRARIES accretix_agents accretix_heat HPX::wrap_main
    ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
              --hpx:ini=accretix.python_tools!=${python_files}/not_twice.py
  )
endif()

# The script of the rod with the wordings of the questions it accepts
add_unit_test(rod_script rod_script LIBRARIES accretix_agents)

# The agent that asks others, without a hub
add_unit_test(
  coordinator coordinator
  LIBRARIES accretix_agents accretix_heat
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
            --questions=${PROJECT_SOURCE_DIR}/questions/both.txt
)

# The performance counters of the model, with scripted models
add_unit_test(
  model_counters model_counters
  LIBRARIES accretix_agents accretix_heat
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# The queue of the requests to a model, by itself and with the scripted model
add_unit_test(
  request_queue request_queue
  LIBRARIES accretix_agents accretix_heat
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# Recording starts with the model, here and on the other locality. Only an HPX
# with Tracy can leave out what comes before.
add_unit_test(
  trace_from_creation trace_from_creation MOVED
  LIBRARIES accretix_agents HPX::wrap_main
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# What all agents have in common, with an agent and the scripted model, and with
# agents that move to the other locality
add_unit_test(
  agent_base agent_base MOVED
  LIBRARIES accretix_agents accretix_heat HPX::wrap_main
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# Ending a process on another host, which this machine stands in for
add_unit_test(
  process_end process_end
  LIBRARIES accretix_agents
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# A started locality that finds no list of processes ends at once: whoever ends
# those in the list has begun already (--list-early)
add_test(
  NAME list_gone
  COMMAND
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/list_gone_test.py"
    $<TARGET_FILE:accretix>
)
set_tests_properties(list_gone PROPERTIES TIMEOUT 60)

# The client of the program that keeps the card open, with a stand-in for that
add_unit_test(
  device_holder device_holder
  LIBRARIES accretix_agents
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
            --holder=${CMAKE_CURRENT_SOURCE_DIR}/hold_card_stand_in.py
)

# What a model does with the queue that it gets from there
add_unit_test(device_queue device_queue LIBRARIES accretix_agents)
add_test(NAME device_queue_take_over COMMAND device_queue_test take-over)

# The conversation store with its checkpoints, on one locality and on both
add_unit_test(
  conversation_store conversation_store MOVED
  LIBRARIES accretix_agents HPX::wrap_main
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# The stores that replace lost ones, from their checkpoints. The test starts the
# localities it kills.
add_unit_test(
  state_locality state_locality
  TIMEOUT 120
  LIBRARIES accretix_agents $<$<BOOL:${ACCRETIX_WITH_LLAMA}>:llama-hpx-engine>
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# How soon a new locality follows a lost one, with and without a card. The test
# starts the localities it kills.
add_unit_test(
  replace_lost replace_lost
  TIMEOUT 120
  LIBRARIES accretix_agents
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# A started locality ends by itself if locality 0 is lost while no supervision
# runs that would notice it
add_executable(lost_root lost_root.cpp)
target_link_libraries(lost_root PRIVATE accretix_agents)
foreach(when joining leaving)
  add_test(
    NAME lost_root.${when}
    COMMAND
      "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/lost_root_test.py"
      ${when} $<TARGET_FILE:lost_root> --hpx:threads=2
  )
  set_tests_properties(lost_root.${when} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
endforeach()

# Locality 0 gives up a started locality that has registered, but never runs
add_test(NAME lost_root.connecting COMMAND lost_root --when=connecting
                                           --hpx:threads=2
)
set_tests_properties(lost_root.connecting PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

# The KV store's parts of each conversation (model/session_parts_store.hpp),
# with synthetic parts in llama.cpp's format
if(ACCRETIX_WITH_LLAMA)
  add_unit_test(
    session_parts_store session_parts_store LIBRARIES accretix_agents
                                                      llama-hpx-engine
  )

  # Whether importing a conversation or computing it again is faster
  add_unit_test(kv_costs kv_costs LIBRARIES accretix_agents)

  # and the component around it (model/kv_store.hpp), on one locality and moving
  # between two
  add_unit_test(
    kv_store kv_store MOVED
    LIBRARIES accretix_agents llama-hpx-engine HPX::wrap_main
    ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
  )

  # The weights of a model from another locality (model/weights_source.hpp,
  # model/load_weights.hpp), with small files
  add_unit_test(
    weights_source weights_source MOVED
    LIBRARIES accretix_agents llama-hpx-engine HPX::wrap_main
    ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
  )

  # The calls of tools that models write without the tags of their chat template
  # (model/reply_parsing.hpp)
  add_unit_test(
    untagged_call untagged_call LIBRARIES accretix_agents accretix_heat
                                          llama-hpx-engine
  )

  # The replies of the model in the prompts that follow them
  add_unit_test(
    chat_prompt chat_prompt
    LIBRARIES accretix_agents accretix_heat llama-hpx-engine HPX::wrap_main
    ARGUMENTS --hpx:threads=1
  )

  # The reading of a reply that isn't valid JSON, against the regular
  # expressions of what it accepts
  add_unit_test(
    reply_scanner reply_scanner LIBRARIES accretix_agents llama-hpx-engine
  )
endif()

# The hub, with questions of several clients at the same time, and with agents
# on the other locality
add_unit_test(
  hub hub MOVED
  TIMEOUT 120
  LIBRARIES accretix_agents accretix_heat HPX::wrap_main
  ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
)

# Localities that the program starts itself while it runs, and that leave or are
# killed. The program itself runs on one locality. Supervision takes a locality
# for gone after 2 s without an answer, instead of HPX's 60 s. The started
# localities get as many threads as the others, as HPX refuses more than the
# machine has processing units.
set(started_localities --start-localities=3 --detect-ms=2000
                       --locality-threads=${ACCRETIX_TEST_THREADS}
)

# The tests of the demonstrator: on localities of hpxrun.py, with agents that
# are moved, parked or lost, and on localities that the program starts, which
# leave or are killed. Once as they are, and once with the kernels of the tools
# on simulated Tensix cores: the names of the tests get the prefix, and each run
# gets the options that follow it.
function(add_demo_tests prefix)
  add_demo_test(${prefix}one_locality 1 ${ARGN})
  add_demo_test(${prefix}two_localities 2 ${ARGN})
  add_demo_test(${prefix}four_localities 4 ${ARGN})
  add_demo_test(${prefix}one_agent 4 --agents=1 ${ARGN})
  add_demo_test(${prefix}move 4 --move-every=1 ${ARGN})
  add_demo_test(${prefix}park_one_locality 1 --park-every=1 ${ARGN})
  add_demo_test(${prefix}park 4 --park-every=1 ${ARGN})
  add_demo_test(${prefix}lose 4 --lose-every=2 ${ARGN})
  add_demo_test(
    ${prefix}all
    4
    --park-every=2
    --move-every=3
    --lose-every=5
    --agents=30
    ${ARGN}
  )
  add_demo_test(${prefix}started 1 ${started_localities} ${ARGN})
  add_demo_test(
    ${prefix}started_move_park_lose
    1
    ${started_localities}
    --move-every=2
    --park-every=3
    --lose-every=5
    ${ARGN}
  )
  add_demo_test(${prefix}kill 1 ${started_localities} --kill-every=10 ${ARGN})
  add_demo_test(${prefix}leave 1 ${started_localities} --leave-every=10 ${ARGN})
  add_demo_test(
    ${prefix}leave_replace 1 ${started_localities} --leave-every=10
    --replace-gone ${ARGN}
  )
  add_demo_test(
    ${prefix}kill_replace 1 ${started_localities} --kill-every=15
    --replace-gone ${ARGN}
  )
  add_demo_test(
    ${prefix}come_and_go
    1
    ${started_localities}
    --leave-every=10
    --kill-every=7
    --replace-gone
    --move-every=2
    --park-every=3
    --lose-every=5
    ${ARGN}
  )

  # The model and the hub on a locality of their own, which is killed in the
  # second test: a new one answers the questions that have no answer yet
  add_demo_test(
    ${prefix}hub_locality 1 ${started_localities} --hub-locality ${ARGN}
  )
  add_demo_test(
    ${prefix}hub_locality_killed 1 ${started_localities} --hub-locality
    --kill-after=hub:10 ${ARGN}
  )

  # The model on a locality of its own, which is killed in the second test:
  # locality 0 creates a new model on a new locality, which answers the rest. In
  # the third, the hub's locality is killed instead, and the model outlives it.
  add_demo_test(
    ${prefix}model_locality 1 ${started_localities} --model-locality ${ARGN}
  )
  add_demo_test(
    ${prefix}model_locality_killed 1 ${started_localities} --model-locality
    --kill-after=model:10 ${ARGN}
  )
  # The same with HPX's time until it takes a silent locality for lost, which is
  # longer than this test may run: AccretiX sees that the process has ended
  add_demo_test(
    ${prefix}model_locality_killed_default_time
    1
    --start-localities=3
    --locality-threads=${ACCRETIX_TEST_THREADS}
    --model-locality
    --kill-after=model:10
    ${ARGN}
  )
  set_tests_properties(
    demo.${prefix}model_locality_killed_default_time PROPERTIES TIMEOUT 60
  )
  add_demo_test(
    ${prefix}model_locality_hub_killed
    1
    ${started_localities}
    --model-locality
    --hub-locality
    --kill-after=hub:10
    ${ARGN}
  )

  # The model's locality is killed, and no new model can be created: the program
  # has to end by itself with that error, and not wait for a model forever. In
  # the second test, the hub is on a locality of its own as well.
  add_demo_test(
    ${prefix}model_locality_no_next
    1
    ${started_localities}
    --model-locality
    --kill-after=model:10
    --fail-next-model
    ${ARGN}
  )
  add_demo_test(
    ${prefix}model_locality_no_next_hub
    1
    ${started_localities}
    --model-locality
    --hub-locality
    --kill-after=model:10
    --fail-next-model
    ${ARGN}
  )

  # The first two texts are the program's, the third is hpxrun.py's: the exit
  # code of a program that has crashed is another one. No agent may be left
  # either.
  set_tests_properties(
    demo.${prefix}model_locality_no_next
    demo.${prefix}model_locality_no_next_hub
    PROPERTIES
      PASS_REGULAR_EXPRESSION
      "can't be created: --fail-next-model.*weren't answered: .*no next one.*unexpected error code of 1 "
      FAIL_REGULAR_EXPRESSION
      "names of agents left"
  )

  # The conversation store on the state locality (#20). The hub's locality is
  # killed: the new hub continues questions from their stored steps, and the
  # program fails if it continues none. The state locality is killed: the hub
  # writes its open questions into the new store. Both: first the hub's
  # locality, then the state locality, whose next store the new hub writes to.
  # The first and the last also write checkpoints.
  add_demo_test(
    ${prefix}hub_locality_killed_stored
    1
    ${started_localities}
    --hub-locality
    --state-locality
    --kill-after=hub:10
    --checkpoint-dir=${PROJECT_BINARY_DIR}/checkpoints/${prefix}hub
    --checkpoint-every=50
    ${ARGN}
  )
  add_demo_test(
    ${prefix}state_locality_killed
    1
    ${started_localities}
    --hub-locality
    --state-locality
    --kill-after=state:10
    ${ARGN}
  )
  add_demo_test(
    ${prefix}state_and_hub_killed
    1
    ${started_localities}
    --hub-locality
    --state-locality
    --kill-after=hub:10,state:20
    --checkpoint-dir=${PROJECT_BINARY_DIR}/checkpoints/${prefix}state_and_hub
    --checkpoint-every=50
    ${ARGN}
  )
  set_tests_properties(
    demo.${prefix}hub_locality_killed_stored demo.${prefix}state_and_hub_killed
    PROPERTIES FAIL_REGULAR_EXPRESSION " 0 checkpoints of the conversations"
  )

  # Both at the same time: the new hub goes on from the last checkpoint
  add_demo_test(
    ${prefix}state_with_hub_killed
    1
    ${started_localities}
    --hub-locality
    --state-locality
    --kill-after=hub:10,state:10
    --checkpoint-dir=${PROJECT_BINARY_DIR}/checkpoints/${prefix}state_with_hub
    --checkpoint-every=20
    --think-us=20000
    ${ARGN}
  )
  set_tests_properties(
    demo.${prefix}state_with_hub_killed
    PROPERTIES FAIL_REGULAR_EXPRESSION "next conversation store is empty"
  )
endfunction()

add_demo_tests("")

# --print-steps prints every call of a tool after each answer; with the scripted
# model each conversation about the rod starts with run_simulation. The regular
# expression replaces the check of the exit code, which demo.one_locality makes
# for the same run.
add_demo_test(print_steps 1 --print-steps)
set_tests_properties(
  demo.print_steps PROPERTIES PASS_REGULAR_EXPRESSION
                              "    step run_simulation\\([0-9]"
)

# --help prints the options without starting HPX. An argument that belongs to no
# option and a value that is none are refused with exit code 1, which hpxrun.py
# reports. A misspelled option is refused by HPX itself, with exit code 255.
add_test(NAME demo.help COMMAND accretix --help)
set_tests_properties(
  demo.help PROPERTIES PASS_REGULAR_EXPRESSION "--questions.*--kill-after"
                       FAIL_REGULAR_EXPRESSION "hpx:threads"
)

function(add_refused_test name argument why)
  set(exit_code 1)
  if(ARGC GREATER 3)
    set(exit_code ${ARGV3})
  endif()

  add_demo_test(refused.${name} 1 ${argument})
  set_tests_properties(
    demo.refused.${name}
    PROPERTIES PASS_REGULAR_EXPRESSION
               "${why}.*unexpected error code of ${exit_code} "
               FAIL_REGULAR_EXPRESSION " right, "
  )
endfunction()

add_refused_test(option --agnets=3 "unrecognized option '--agnets=3'" 255)
add_refused_test(argument agnets "unknown arguments: agnets ")
add_refused_test(kill --kill-after=hub "--kill-after takes .*not 'hub'")
add_refused_test(kill_empty --kill-after=hub:10, "--kill-after takes .*not ''")
add_refused_test(place --hub-locality=1 "--hub-locality is off, here or hosts")
add_refused_test(hosts --model-locality=hosts "need --hosts")
add_refused_test(list_early --list-early "needs --processes-file")
add_refused_test(
  list_early_card
  "--list-early;--processes-file=list;--model-locality=here;--hold-card=none"
  "--list-early doesn't work with a card"
)
add_refused_test(
  kv_unified_card "--model-kv-unified=1;--places=2;--hold-card=none"
  "--model-kv-unified works only for a single conversation"
)

# A locality that can't be started: the program says so and ends in order. There
# is no host of this name, .invalid is reserved for that.
add_demo_test(refused.start 1 --start-localities=1 --hosts=nohost.invalid)
set_tests_properties(
  demo.refused.start
  PROPERTIES PASS_REGULAR_EXPRESSION
             "the localities can't be started: .*unexpected error code of 1 "
             FAIL_REGULAR_EXPRESSION "terminate called| right, "
)
if(ACCRETIX_WITH_PYTHON)
  # An agent from a Python file that keeps data between the calls of its tools,
  # which the scripted model asks like the rod. The answers are only right if
  # the data goes along: when agents move, are parked and lost, when their
  # localities are killed, and when their conversations come from a checkpoint.
  function(add_python_data_test name localities)
    add_demo_test(
      python_data_${name} ${localities}
      --python-tools=${python_files}/heated_rod.py KIND heated_rod ${ARGN}
    )
  endfunction()
  add_python_data_test(all 4 --park-every=2 --move-every=3 --lose-every=5)
  add_python_data_test(
    kill_replace 1 ${started_localities} --kill-every=15 --replace-gone
  )
  add_python_data_test(
    checkpoint
    1
    ${started_localities}
    --hub-locality
    --state-locality
    --kill-after=hub:10,state:10
    --checkpoint-dir=${PROJECT_BINARY_DIR}/checkpoints/python_data
    --checkpoint-every=20
    --think-us=20000
  )
  set_tests_properties(
    demo.python_data_checkpoint PROPERTIES FAIL_REGULAR_EXPRESSION
                                           "next conversation store is empty"
  )

  # The same rod, whose values must not be read twice for the same call: all
  # answers are right, also if it isn't known whether a tool has run
  add_demo_test(
    python_once_all 4 --python-tools=${python_files}/heated_rod_once.py
    KIND heated_rod_once --park-every=2 --move-every=3 --lose-every=5
  )
  add_demo_test(
    python_once_kill_replace 1 --python-tools=${python_files}/heated_rod_once.py
    KIND heated_rod_once ${started_localities} --kill-every=15 --replace-gone
  )

  # The model is lost while such a tool runs: its result still counts
  add_test(
    NAME demo.python_once_model_lost
    COMMAND
      "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/model_lost_in_tool_test.py"
      $<TARGET_FILE:accretix> --hpx:threads=${ACCRETIX_TEST_THREADS}
      --python-tools=${python_files}/heated_rod_slow.py --kind=heated_rod_slow
  )
  set_tests_properties(
    demo.python_once_model_lost PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE
  )

  # the name of the file is in the error, also on the command line
  add_refused_test(
    python_tools --python-tools=missing.py "the tools in missing.py can't be"
  )
  # the full path has a comma, which separates files
  set(comma_directory "${CMAKE_CURRENT_BINARY_DIR}/with,comma")
  file(MAKE_DIRECTORY "${comma_directory}")
  add_refused_test(
    python_tools_comma --python-tools=missing.py "a directory with a comma"
  )
  set_tests_properties(
    demo.refused.python_tools_comma PROPERTIES WORKING_DIRECTORY
                                               "${comma_directory}"
  )
else()
  add_refused_test(
    python_tools --python-tools=missing.py "needs a build with .*PYTHON"
  )
endif()

# Tests with a real language model, a small one (ACCRETIX_TEST_MODEL, the CI
# takes Qwen3-0.6B). Such a model often answers wrongly, so they check what
# happens around it (--require-right=0): the exit code still says whether the
# program ended normally and a killed locality was replaced, and a store that
# got no part fails the test. Three questions one after the other, so that two
# come after a kill, few steps.
set(ACCRETIX_TEST_MODEL
    ""
    CACHE FILEPATH "A small GGUF model for the tests that need a real one"
)

if(ACCRETIX_WITH_LLAMA AND ACCRETIX_TEST_MODEL)
  # The path of the model is relative to the directory the tests run in, which
  # isn't the one of the program: HPX starts further localities in that one.
  file(RELATIVE_PATH model_file "${PROJECT_BINARY_DIR}"
       "${ACCRETIX_TEST_MODEL}"
  )

  function(add_model_test name)
    cmake_parse_arguments(PARSE_ARGV 1 model "" "AGENTS" "")
    if(NOT model_AGENTS)
      set(model_AGENTS 1)
    endif()
    add_demo_test(
      model.${name}
      1
      --model-file=${model_file}
      --places=1
      --agents=${model_AGENTS}
      --max-steps=6
      --require-right=0
      QUESTIONS three.txt ${model_UNPARSED_ARGUMENTS}
    )
    set_tests_properties(
      demo.model.${name}
      PROPERTIES TIMEOUT 900 WORKING_DIRECTORY "${PROJECT_BINARY_DIR}"
                 FAIL_REGULAR_EXPRESSION ", 0 parts added"
    )
  endfunction()

  # Requests that are cancelled while the model works on them
  add_unit_test(
    model.cancel_request cancel_request
    LIBRARIES accretix_agents accretix_heat
    ARGUMENTS --hpx:threads=${ACCRETIX_TEST_THREADS}
              --model-file=${ACCRETIX_TEST_MODEL}
  )
  set_tests_properties(
    model.cancel_request PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE
  )

  # The performance counters of the model, which lives on a locality of its own,
  # against what the program prints for each request. If llama.cpp was built
  # with its backend for the Tensix cores, the model is on emulated ones.
  set(emulated_tensix)
  if(GGML_TENSIX)
    set(emulated_tensix --emulated-tensix)
  endif()
  add_test(
    NAME model.counters
    COMMAND
      "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/model_counters_test.py" ${emulated_tensix}
      $<TARGET_FILE:accretix> --hpx:threads=${ACCRETIX_TEST_THREADS}
      --questions=${PROJECT_SOURCE_DIR}/questions/three.txt --kind=rod
      --model-file=${model_file} --model-threads=1 --places=2 --agents=2
      --max-steps=4 --require-right=0
  )
  set_tests_properties(
    model.counters PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE WORKING_DIRECTORY
                              "${PROJECT_BINARY_DIR}"
  )

  # A model whose weights come from the source, against one loaded from the file
  add_test(NAME model.weights_source
           COMMAND weights_source_test "${ACCRETIX_TEST_MODEL}"
                   --hpx:threads=${ACCRETIX_TEST_THREADS}
  )
  set_tests_properties(model.weights_source PROPERTIES TIMEOUT 300)

  # Agents whose tools are written in Python. They move after each step, between
  # the two started localities: each of them has to load the file, and to run
  # some of the steps. The path of the file is a relative one, like that of the
  # model.
  if(ACCRETIX_WITH_PYTHON)
    file(RELATIVE_PATH python_file "${PROJECT_BINARY_DIR}"
         "${PROJECT_SOURCE_DIR}/examples/cooling.py"
    )
    add_model_test(
      python_tools
      --python-tools=${python_file}
      --start-localities=2
      --move-every=1
      --model-threads=1
      KIND
      cooling
      QUESTIONS
      ${PROJECT_SOURCE_DIR}/examples/cooling.txt
    )
    set_tests_properties(
      demo.model.python_tools
      PROPERTIES FAIL_REGULAR_EXPRESSION
                 ", 0 parts added;steps on each locality: [0-9]+: [0-9]+[\r\n]"
    )
  endif()

  # A file that isn't there: the program says so and ends
  add_model_test(
    weights_missing --model-send-weights --model-converted-weights=missing
    --start-localities=1 --model-threads=1
  )
  set_tests_properties(
    demo.model.weights_missing
    PROPERTIES TIMEOUT 60 PASS_REGULAR_EXPRESSION "can't open missing"
               FAIL_REGULAR_EXPRESSION "terminate called"
  )

  # The KV store on locality 0, and the hub and the model next to it. This needs
  # as many worker threads as the model has compute threads.
  add_model_test(
    kv_store --hub-locality=off --model-locality=off --model-threads=1
    --model-kv-store=1 --model-times
  )
  # The regular expressions replace the check of the exit code
  set_tests_properties(
    demo.model.kv_store
    PROPERTIES
      PASS_REGULAR_EXPRESSION
      "KV store: saved tokens 0 to [0-9]+ of .*[1-9][0-9]* parts added, 0 refused"
      FAIL_REGULAR_EXPRESSION
      "names of agents left;questions weren't answered"
  )

  # Guessed tokens, with a part of the cache sent to the KV store after each
  # step: wrong guesses are taken from the cache again
  add_model_test(
    guess_tokens --hub-locality=off --model-locality=off --model-threads=1
    --model-guess-tokens=7 --model-kv-store=1
  )
  set_tests_properties(
    demo.model.guess_tokens
    PROPERTIES
      PASS_REGULAR_EXPRESSION
      "guessed [1-9][0-9]* tokens of the replies, [1-9].*parts added, 0 refused"
      FAIL_REGULAR_EXPRESSION
      ", 0 parts added;names of agents left;questions weren't answered"
  )

  # Several conversations with different numbers of guesses: on Tensix cores,
  # here emulated ones, the engine fills up the shorter ones
  if(GGML_TENSIX)
    add_demo_test(
      model.guess_fillers
      1
      --hub-locality=off
      --model-locality=off
      --model-file=${model_file}
      --model-threads=1
      --model-guess-tokens=3
      --places=4
      --agents=4
      --max-steps=1
      --require-right=0
      QUESTIONS three.txt
    )
    set_tests_properties(
      demo.model.guess_fillers PROPERTIES TIMEOUT 900 WORKING_DIRECTORY
                                          "${PROJECT_BINARY_DIR}"
    )
    set_tests_properties(
      demo.model.guess_fillers
      PROPERTIES PASS_REGULAR_EXPRESSION
                 "filled up steps with [1-9][0-9]* more"
                 FAIL_REGULAR_EXPRESSION
                 "names of agents left;questions weren't answered"
    )
  endif()

  # A cache for one conversation (one place, none kept) and two agents: each
  # step of the other one evicts it, and it comes back from the KV store or is
  # computed again
  foreach(how import compute)
    add_model_test(
      kv_restore_${how}
      AGENTS
      2
      --hub-locality=off
      --model-locality=off
      --model-threads=1
      --model-kv-store=1
      --model-kept=0
      --model-kv-cells=2048
      --model-kv-restore=${how}
    )
  endforeach()
  set_tests_properties(
    demo.model.kv_restore_import
    PROPERTIES
      PASS_REGULAR_EXPRESSION
      "[1-9][0-9]* conversations imported.*, 0 imports failed.*, 0 computed again"
      FAIL_REGULAR_EXPRESSION
      ", 0 parts added;names of agents left;questions weren't answered"
  )
  set_tests_properties(
    demo.model.kv_restore_compute
    PROPERTIES
      PASS_REGULAR_EXPRESSION
      " 0 conversations imported.*[1-9][0-9]* conversations evicted to it, [1-9]"
      FAIL_REGULAR_EXPRESSION
      ", 0 parts added;names of agents left;questions weren't answered"
  )

  # One cache for all conversations, with room for one: the same evictions. On
  # Tensix cores, here emulated ones, the model refuses such a cache.
  add_model_test(
    kv_unified
    AGENTS
    2
    --hub-locality=off
    --model-locality=off
    --model-threads=1
    --model-kv-store=1
    --model-kv-unified=1
    --model-kv-cells=1024
    --model-kv-restore=import
  )
  if(GGML_TENSIX)
    set_tests_properties(
      demo.model.kv_unified
      PROPERTIES
        PASS_REGULAR_EXPRESSION
        "one cache for several conversations on Tensix cores.*error code of 1 "
        FAIL_REGULAR_EXPRESSION "terminate called| right, "
    )
  else()
    set_tests_properties(
      demo.model.kv_unified
      PROPERTIES
        PASS_REGULAR_EXPRESSION
        "[1-9][0-9]* conversations imported.*, 0 imports failed.*, 0 computed again"
        FAIL_REGULAR_EXPRESSION
        ", 0 parts added;names of agents left;questions weren't answered"
    )
  endif()

  # With more compute threads than that, the program says so instead of waiting
  # forever
  math(EXPR more_threads "${ACCRETIX_TEST_THREADS} + 1")
  add_model_test(
    too_few_threads --hub-locality=off --model-locality=off
    --model-threads=${more_threads}
  )
  set_tests_properties(
    demo.model.too_few_threads PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION
                                          "needs at least as many HPX threads"
  )

  # The hub and the model get localities of their own by default, the model's
  # with as many worker threads as it has compute threads, also if the others
  # have fewer. The regular expression replaces the check of the exit code,
  # which demo.model.state_locality_killed makes with such a model. So an agent
  # that is left at the end has to fail the test by its message. HPX refuses
  # more threads than the machine has processing units.
  include(ProcessorCount)
  processorcount(processing_units)
  if(processing_units GREATER_EQUAL more_threads)
    add_model_test(
      own_locality --locality-threads=${ACCRETIX_TEST_THREADS}
      --model-threads=${more_threads}
    )
    set_tests_properties(
      demo.model.own_locality
      PROPERTIES
        PASS_REGULAR_EXPRESSION
        "with ${more_threads} threads.*models created: 1.*hubs started: 1"
        FAIL_REGULAR_EXPRESSION
        ", 0 parts added;names of agents left;questions weren't answered"
    )
  endif()

  # The settings of the model reach the locality it lives on, whose last line
  # shows them. The regular expressions replace the check of the exit code here
  # as well.
  add_model_test(
    sample_on_host --model-threads=1 --model-sample-on-device=0 --model-times
  )
  set_tests_properties(
    demo.model.sample_on_host
    PROPERTIES PASS_REGULAR_EXPRESSION
               "request: question 1, step 0: waited .*picked on the device: off"
               FAIL_REGULAR_EXPRESSION
               ", 0 parts added;names of agents left;questions weren't answered"
  )

  # The questions share their instructions and tools: the model keeps them, and
  # at least one conversation has to start with the copy. Its last lines come
  # before the end of the program, whose exit code the regular expression
  # replaces.
  add_model_test(shared_prefixes --model-threads=1 --model-shared-prefixes=2)
  set_tests_properties(
    demo.model.shared_prefixes
    PROPERTIES PASS_REGULAR_EXPRESSION
               "[1-9][0-9]* stored, [1-9][0-9]* requests started with one"
               FAIL_REGULAR_EXPRESSION
               ", 0 parts added;names of agents left;questions weren't answered"
  )

  # The model's locality killed after the first answer, with the agents next to
  # the hub: they go on with the next model
  add_model_test(
    model_locality_killed --locality-threads=${ACCRETIX_TEST_THREADS}
    --detect-ms=2000 --model-threads=1 --kill-after=model:1
  )

  # The same with the weights from locality 0. Both models have to say so.
  add_model_test(
    weights_sent --locality-threads=${ACCRETIX_TEST_THREADS} --detect-ms=2000
    --model-threads=1 --kill-after=model:1 --model-send-weights
  )
  set_tests_properties(
    demo.model.weights_sent
    PROPERTIES PASS_REGULAR_EXPRESSION
               "bytes of weights sent.*bytes of weights sent.*models created: 2"
               FAIL_REGULAR_EXPRESSION
               ", 0 parts added;names of agents left;questions weren't answered"
  )

  # The hub's locality killed instead. It never returns its reference to the
  # model, which has to end nevertheless, or the program doesn't.
  add_model_test(
    hub_locality_killed --locality-threads=${ACCRETIX_TEST_THREADS}
    --detect-ms=2000 --model-threads=1 --kill-after=hub:1
  )

  # The KV store on the state locality, killed after the first answer: locality
  # 0 creates a new store on a new locality, and the model sends its parts
  # there. Both stores write checkpoints.
  add_model_test(
    state_locality_killed
    ${started_localities}
    --model-threads=1
    --model-kv-store=1
    --state-locality
    --kill-after=state:1
    --checkpoint-dir=${PROJECT_BINARY_DIR}/checkpoints/model
    --checkpoint-every=200
  )
  set_property(
    TEST demo.model.state_locality_killed
    APPEND
    PROPERTY FAIL_REGULAR_EXPRESSION " and 0 of the KV store"
  )
endif()

# The agents for the plate
add_demo_test(
  plate 1
  KIND plate
  QUESTIONS plate.txt
)
add_demo_test(
  plate_move_park_lose 4 --move-every=2 --park-every=3 --lose-every=5
  KIND plate
  QUESTIONS plate.txt
)

# Both kinds of agents at the same time: the model decides for each question. An
# agent that is lost comes back as the same kind.
add_demo_test(
  routing 1
  KIND auto
  QUESTIONS mixed.txt
)
add_demo_test(
  routing_move_park_lose 4 --move-every=2 --park-every=3 --lose-every=2
  KIND auto
  QUESTIONS mixed.txt
)

# Questions about a rod and a plate: the coordinator asks agents of both kinds
# through the hub. With --agents=1 it works only if the hub doesn't count
# coordinators. A coordinator that is lost asks its questions again, and gets
# the same answers.
add_demo_test(
  coordinator 1
  KIND auto
  QUESTIONS both.txt
)
add_demo_test(
  coordinator_one_place 1 --agents=1
  KIND auto
  QUESTIONS both.txt
)
add_demo_test(
  coordinator_move_park_lose 4 --move-every=2 --park-every=3 --lose-every=2
  KIND auto
  QUESTIONS both.txt
)

# The tools on Tensix cores
if(ACCRETIX_WITH_TENSIX)
  add_subdirectory(tensix)
endif()

# Writes the lines of the question file <file> that match the regular expression
# to a file of the build, whose path it returns in the variable <result>
function(filter_questions file regex result)
  set(filtered "${CMAKE_CURRENT_BINARY_DIR}/small_${file}")
  file(STRINGS "${PROJECT_SOURCE_DIR}/questions/${file}" lines REGEX "${regex}")
  list(JOIN lines "\n" lines)
  file(WRITE "${filtered}" "${lines}\n")
  set(${result}
      "${filtered}"
      PARENT_SCOPE
  )
endfunction()

# The demonstrator with the kernels of the tools on simulated Tensix cores: each
# locality simulates a card of its own. The answers have to be right wherever
# the kernels run, and some of the calls have to run on Tensix cores
# (--expect-tensix). An agent that moves, is parked or is lost gives its core
# back; a killed locality takes its cores with it, and its replacement takes
# cores of its own.
if(ACCRETIX_WITH_TENSIX AND HPX_TENSIX_TTSIM_LIBRARY)
  set(ttsim --tensix=ttsim=${HPX_TENSIX_TTSIM_LIBRARY})

  add_demo_tests(tensix. ${ttsim} --expect-tensix=calls)

  # every call on the Tensix side, except those that find no core free
  set(always ${ttsim},always --expect-tensix=all)
  add_demo_test(tensix.always 4 ${always})
  add_demo_test(
    tensix.always_move_park_lose 4 ${always} --move-every=2 --park-every=3
    --lose-every=5
  )

  # the share of another node than the first
  add_demo_test(
    tensix.share_of_node 1 ${ttsim} --tensix-node=3 --expect-tensix=calls
  )

  # more agents than cores: 16 agents share 2 cores, the others use the CPUs
  add_demo_test(
    tensix.more_agents_than_cores 1 ${ttsim},always --tensix-cores=2
    --expect-tensix=no-core
  )

  # The agents for the plate, each simulation on the Tensix side. Only the small
  # plates, as ttsim takes too long for the others.
  set(small_plate "has 16 x 16 points")
  filter_questions(plate.txt "${small_plate}" plates)
  add_demo_test(
    tensix.plate 1 ${always}
    KIND plate
    QUESTIONS "${plates}"
  )
  add_demo_test(
    tensix.plate_move_park_lose 4 ${always} --move-every=2 --park-every=3
    --lose-every=5
    KIND plate
    QUESTIONS "${plates}"
  )

  # both kinds of agents share the Tensix cores
  filter_questions(mixed.txt "${small_plate}|[|] rod$" mixed)
  add_demo_test(
    tensix.routing 4 ${ttsim},always --expect-tensix=calls
    KIND auto
    QUESTIONS "${mixed}"
  )
endif()

# Supervision suspects the model's locality of being lost, but it goes on: the
# questions go on with the same model
add_test(
  NAME demo.model_paused
  COMMAND
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/model_paused_test.py"
    $<TARGET_FILE:accretix> --hpx:threads=${ACCRETIX_TEST_THREADS} --kind=rod
    --questions=${PROJECT_SOURCE_DIR}/questions/heat.txt
)
set_tests_properties(demo.model_paused PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

# A locality is lost while it starts, or while the hub's starts, which needs the
# others
foreach(
  lost_case
  agents:agents
  stores:stores
  model:model
  hub:hub
  agents:hub
  stores:hub
  model:hub
)
  string(REPLACE ":" ";" lost_case ${lost_case})
  list(GET lost_case 0 lost)
  list(GET lost_case 1 starting)
  add_test(
    NAME demo.lost_while_starting.${lost}.${starting}
    COMMAND
      "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/lost_while_starting_test.py" ${lost}
      ${starting} $<TARGET_FILE:accretix>
      --hpx:threads=${ACCRETIX_TEST_THREADS} --kind=rod
      --questions=${PROJECT_SOURCE_DIR}/questions/heat.txt --think-us=20000
  )
  set_tests_properties(
    demo.lost_while_starting.${lost}.${starting} PROPERTIES TIMEOUT 120
                                                            RUN_SERIAL TRUE
  )
endforeach()

# A locality can't be started while another one runs already: that one ends as
# well
add_test(
  NAME demo.start_fails
  COMMAND
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/start_fails_test.py"
    $<TARGET_FILE:accretix> --hpx:threads=${ACCRETIX_TEST_THREADS} --kind=rod
    --questions=${PROJECT_SOURCE_DIR}/questions/heat.txt
)
set_tests_properties(demo.start_fails PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

# The model's locality on another host is lost while its process still runs:
# locality 0 ends it, or tells that the host doesn't answer
foreach(host answers silent)
  add_test(
    NAME demo.remote_model_lost.${host}
    COMMAND
      "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/remote_model_lost_test.py" ${host}
      $<TARGET_FILE:accretix> --hpx:threads=${ACCRETIX_TEST_THREADS} --kind=rod
      --questions=${PROJECT_SOURCE_DIR}/questions/heat.txt
  )
  set_tests_properties(
    demo.remote_model_lost.${host} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
  )
endforeach()

# The card stays open while models come and go, with a stand-in for the program
# that holds it: the model gives the card's queue back, or the next one takes it
# over
#
# The cases with the card's power need HPX's counter for it, which HPX has on
# Linux only
set(power_cases)
if(TARGET HPX::sensors_component)
  set(power_cases "power here" "bad-power here" "lost-power here"
                  "no-limit here" "no-sensor here"
  )
endif()

foreach(
  held_case
  "given-back here"
  "given-back hosts"
  "lost here"
  "lost hosts"
  "no-device here"
  "no-directory hosts"
  "given-back here --hub-locality=here"
  ${power_cases}
)
  separate_arguments(held_options UNIX_COMMAND "${held_case}")
  list(POP_FRONT held_options what where)
  set(name ${what}.${where})
  if(held_options)
    string(APPEND name .hub)
  endif()
  add_test(
    NAME demo.held_device.${name}
    COMMAND
      "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/held_device_test.py"
      ${what} ${where} $<TARGET_FILE:accretix>
      --hpx:threads=${ACCRETIX_TEST_THREADS} --kind=rod
      --questions=${PROJECT_SOURCE_DIR}/questions/heat.txt
      --hold-card=${CMAKE_CURRENT_SOURCE_DIR}/hold_card_stand_in.py
      ${held_options}
  )
  set_tests_properties(
    demo.held_device.${name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE
  )
  # HPX looks for the counter where it is installed. In its build folder, it has
  # to be told. These cases may take up to three tries.
  if("${held_case}" IN_LIST power_cases)
    set_tests_properties(demo.held_device.${name} PROPERTIES TIMEOUT 360)

    set_property(
      TEST demo.held_device.${name}
      PROPERTY ENVIRONMENT
               "HPX_COMPONENT_PATHS=$<TARGET_FILE_DIR:HPX::sensors_component>"
    )
  endif()
endforeach()

# The agents over MCP: a client that shares no code with the server asks all
# questions of a file at the same time
if(ACCRETIX_WITH_MCP)
  # Adds the test mcp.<name>, which asks the TOOL the QUESTIONS, with the
  # options of mcp_test.py after CHECKS and those of the demonstrator after
  # OPTIONS. With HTTP, several clients ask over HTTP (mcp_http_test.py).
  function(add_mcp_test name)
    cmake_parse_arguments(
      PARSE_ARGV 1 mcp "HTTP" "TOOL;QUESTIONS" "CHECKS;OPTIONS"
    )
    set(client mcp_test.py)
    if(mcp_HTTP)
      set(client mcp_http_test.py)
    endif()
    add_test(
      NAME mcp.${name}
      COMMAND
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/${client}"
        --tool=${mcp_TOOL}
        --questions=${PROJECT_SOURCE_DIR}/questions/${mcp_QUESTIONS}
        ${mcp_CHECKS} -- $<TARGET_FILE:accretix_mcp>
        --hpx:threads=${ACCRETIX_TEST_THREADS} ${mcp_OPTIONS}
    )
    set_tests_properties(mcp.${name} PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
  endfunction()

  add_mcp_test(rod TOOL ask_rod_agent QUESTIONS heat.txt)

  add_test(
    NAME mcp.hub_locality
    COMMAND
      "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/mcp_hub_locality_test.py"
      $<TARGET_FILE:accretix_mcp> --hpx:threads=${ACCRETIX_TEST_THREADS}
  )
  set_tests_properties(mcp.hub_locality PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

  # the model decides which agent a question is for
  add_mcp_test(any TOOL ask QUESTIONS mixed.txt)

  # agents and their localities are lost during the calls
  add_mcp_test(
    lose
    TOOL
    ask_rod_agent
    QUESTIONS
    heat.txt
    CHECKS
    --expect-lost
    OPTIONS
    --lose-every=5
  )
  add_mcp_test(
    kill
    TOOL
    ask_rod_agent
    QUESTIONS
    heat.txt
    CHECKS
    --expect-lost
    OPTIONS
    ${started_localities}
    --kill-every=15
    --replace-gone
  )

  # the card is closed at the end; without a model that used it
  add_mcp_test(
    held_device
    TOOL
    ask_rod_agent
    QUESTIONS
    heat.txt
    OPTIONS
    --model-locality=here
    --hold-card=${CMAKE_CURRENT_SOURCE_DIR}/hold_card_stand_in.py
    --hold-card-dir=${CMAKE_CURRENT_BINARY_DIR}
  )
  set_tests_properties(
    mcp.held_device PROPERTIES PASS_REGULAR_EXPRESSION "the device is closed"
                               FAIL_REGULAR_EXPRESSION "FAILED"
  )

  # AccretiX as a whole is lost, and isn't started again: the client gets an
  # error instead of no answer. mcp.end and mcp.http_end test the restart.
  add_mcp_test(
    instance_lost
    TOOL
    ask_rod_agent
    QUESTIONS
    heat.txt
    CHECKS
    --kill
    OPTIONS
    --restarts=0
  )

  # An agent from a Python file is offered like the others, with the description
  # from the file. The scripted model doesn't know its questions, a small
  # language model answers some of them.
  if(ACCRETIX_WITH_PYTHON)
    set(cooling "--expect-tool=ask_cooling_agent:Answers how long a hot rod")
    add_mcp_test(
      python_listed
      TOOL
      ask_rod_agent
      QUESTIONS
      heat.txt
      CHECKS
      "${cooling}"
      OPTIONS
      --python-tools=${PROJECT_SOURCE_DIR}/examples/cooling.py
    )
    if(ACCRETIX_WITH_LLAMA AND ACCRETIX_TEST_MODEL)
      add_mcp_test(
        python_asked
        TOOL
        ask_cooling_agent
        QUESTIONS
        ../examples/cooling.txt
        CHECKS
        "${cooling}"
        --require-right=1
        OPTIONS
        --python-tools=${PROJECT_SOURCE_DIR}/examples/cooling.py
        --model-file=${model_file}
        --model-threads=1
        --places=1
        --agents=1
        --max-steps=6
      )
      set_tests_properties(
        mcp.python_asked PROPERTIES TIMEOUT 900 WORKING_DIRECTORY
                                    "${PROJECT_BINARY_DIR}"
      )
    endif()
  endif()

  # Over HTTP: several clients, each with a session of its own, ask at the same
  # time, also while agents are lost; requests without the token are refused
  add_mcp_test(http HTTP TOOL ask_rod_agent QUESTIONS heat.txt)
  add_mcp_test(
    http_lose
    HTTP
    TOOL
    ask_rod_agent
    QUESTIONS
    heat.txt
    CHECKS
    --expect-lost
    OPTIONS
    --lose-every=5
  )

  # As mcp.http, over HTTPS with a certificate from a throwaway authority; plain
  # HTTP and a client that doesn't trust the authority get no answer
  add_mcp_test(
    https
    HTTP
    TOOL
    ask_rod_agent
    QUESTIONS
    heat.txt
    CHECKS
    --tls
  )

  # The server and AccretiX end while a call is open or during the start
  add_test(
    NAME mcp.end
    COMMAND
      "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/mcp_end_test.py"
      $<TARGET_FILE:accretix_mcp> --hpx:threads=${ACCRETIX_TEST_THREADS}
  )
  set_tests_properties(mcp.end PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)

  # The same over HTTP, where the first SIGTERM lets the open calls end, and the
  # start and a restart over HTTPS
  add_test(
    NAME mcp.http_end
    COMMAND
      "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/mcp_http_end_test.py"
      $<TARGET_FILE:accretix_mcp> --hpx:threads=${ACCRETIX_TEST_THREADS}
  )
  set_tests_properties(mcp.http_end PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)

  # The endpoint of the demonstrator itself refuses who doesn't know the token
  add_test(
    NAME mcp.token
    COMMAND
      "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/mcp_token_test.py"
      $<TARGET_FILE:accretix> --hpx:threads=${ACCRETIX_TEST_THREADS}
  )
  set_tests_properties(mcp.token PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()
