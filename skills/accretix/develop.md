# Change the source

| path | what |
|---|---|
| src/main.cpp | options, checks, output, exit code |
| src/agents/hub.cpp | question loop, placing, losses, timeouts |
| src/agents/agent.cpp | one step: ask model, run tool |
| src/agents/conversation.hpp | whole state of an agent |
| src/agents/definition.hpp | kind of agent: instructions, tools; run_tool |
| src/model/ | model component, *_script.cpp scripted model, llama.cpp, KV store |
| tests/ | CMakeLists.txt lists all tests; test_helpers.hpp |

Other parts: last line of each experiment's file.

## Rules

- Components: create with hpx::new_ and hpx::named_target(where, hpx::find_root_locality()), support migration.
- An agent's state is its conversation only. Types in conversation.hpp stay aggregates: HPX serializes them without code.
- The last step can run again after a loss: tools give the same result, no side effects. Otherwise set tool::may_run_twice = false; ignored for agents that ask others.
- Wrong call: set step.error. Throw only if the tool itself failed.
- Changed tool parameters or meaning of a result: increase definition.version.
- Never wait without a limit for a call to another locality: it may never complete.
- Wait with hpx::mutex, hpx::future, hpx::this_thread. Their std counterparts block a worker thread.
- Hold no hpx::spinlock while waiting.

## New experiment

Try it as a Python file first: [python-tools.md](python-tools.md). In C++, copy the rod:
1. src/tools/<kind>.hpp: the simulation, same result for the same input.
2. src/agents/<kind>.cpp: a function that returns a static definition, tools end with answer_tool().
3. heat_agents.hpp: declare it. heat_agents.cpp: ACCRETIX_REGISTER_AGENT(agents::<kind>_definition, <kind>). src/CMakeLists.txt: source in accretix_heat.
4. src/model/<kind>_script.cpp, called in scripts.cpp. Without it the rod's script is used.
5. questions/<kind>.txt: answers computed independently of the C++ code.
6. tests/CMakeLists.txt: add_demo_tests. Here: <kind>.md, linked in SKILL.md.

## Before a pull request

- A test that fails without the change. Parts: tests/<name>_test.cpp with add_unit_test. Whole runs: add_demo_test.
- New tests: raise the minimum counts in .github/workflows/build.yml.
- clang-format 20.1.8 on src and tests, cmake-format 0.6.13 on CMakeLists.txt.
- New files: header "Copyright (c) 2026 TheHPXProject", SPDX BSL-1.0. No comments possible: REUSE.toml.
- Changed behavior or options: README.md, this skill, and PLAN.md if it lists the work.
- One branch and pull request per topic. Changes to HPX go to HPX.
