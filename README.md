<!-- Copyright (c) 2026-2027 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# AccretiX: agents that explore a simulation, with HPX on Blackhole cards

Agents answer questions about a heated rod and a heated plate. Each agent asks a language model what to do next, calls a tool, looks at the result, and goes on until it can answer. HPX runs the agents as components that can migrate, on localities that can come and go, on the host and on the RISC-V cores of a Tenstorrent Blackhole card.

The task is small, but complete: running a tool, judging its result and trying again is what agents do, and steering simulations is close to what HPX is used for. It needs no internet and no other service; only the weights of the model are downloaded once. The right answers can be calculated directly, so a run with a failed locality has to give the same answers as one without. The model runs in [llama.cpp with an HPX engine](https://github.com/TheHPXProject/llama.cpp), developed in [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp), which lets many agents share one model, and a scripted replacement for the model tests the rest without it, with the same result each time.

**Skill for coding agents:** [`skills/accretix`](skills/accretix/SKILL.md) tells them how to build, run and extend AccretiX, with a short file for each experiment. Claude Code finds it by itself through the link [`.claude/skills/accretix`](.claude/skills/accretix); for other agents, or on Windows if Git makes no symbolic links, copy the folder `skills/accretix` to where the agent looks for skills, such as `~/.claude/skills/`.

## Stages

| | what | state | sections of [PLAN.md](PLAN.md) |
|---|---|---|---|
| [1](PLAN.md#stage-1) | hub, agents, tools, and a scripted replacement for the model, on one machine | works | [5.1](PLAN.md#51-the-agent-system-hub-agents-coordinator-router) |
| [2](PLAN.md#stage-2) | the HPX engine of llama.cpp (from [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp)) with a small model, as a component | works: Qwen3-4B answers 30 of 30 right, Qwen3-1.7B 22 | [5.5](PLAN.md#55-the-language-model) |
| [3](PLAN.md#stage-3) | localities on the card that start, join, leave and are killed | works: 42 of 42 runs right on the card (host and four nodes) | [5.2](PLAN.md#52-localities-that-come-and-go), [5.10](PLAN.md#510-communication-the-network-on-chip-parcelport-host-and-card), [5.11](PLAN.md#511-the-card-platform) |
| [4a](PLAN.md#stage-4a) | the tools' kernels on the Tensix cores | works: the rod on every node of the card, the plate on simulated Tensix cores | [5.7](PLAN.md#57-the-tools-kernels-on-the-tensix-cores), [5.8](PLAN.md#58-the-datapar-backend-for-the-tensix-cores) |
| [4b](PLAN.md#stage-4b) | the model's matrix products on the Tensix cores | in progress: AccretiX runs on a node of the card with Qwen3-4B on the Tensix cores, 8 of 8 questions right, 33 tokens/s with one conversation, 80 with 8 (measured before the last steps); also with the model in a locality of its own that is killed and replaced; a first prompt of about 630 tokens takes 0.67 s; still faster tokens are missing | [5.6](PLAN.md#56-the-models-matrix-products-on-the-tensix-cores) |
| [5](PLAN.md#stage-5) | several kinds of agents | in progress: rod, plate, router and coordinator; an N-body agent is missing | [5.1](PLAN.md#51-the-agent-system-hub-agents-coordinator-router), [5.9](PLAN.md#59-simulations-rod-plate-and-the-missing-third-one) |
| [6](PLAN.md#stage-6) | a long-running AccretiX behind an MCP server, surviving the loss of any locality | in progress: the hub, the model and the stores on localities of their own, an MCP server over standard input and output, over HTTP on the same machine, and over HTTPS from other machines; the server starts the demonstrator again if it fails, but not yet with a card; continuing from the checkpoints is missing | [5.2](PLAN.md#52-localities-that-come-and-go), [5.3](PLAN.md#53-keeping-state-conversation-store-component-storage-kv-backup), [5.4](PLAN.md#54-the-mcp-server) |
| [7](PLAN.md#stage-7) | more cards in one program | not started | [5.12](PLAN.md#512-more-cards) |

What each stage needs, and where to start, is in [PLAN.md](PLAN.md): a stage number leads to its row in PLAN.md's table, a section to the workstream.

## How it works

The **hub** runs on a locality of its own if there is a language model (`--hub-locality`), so that the first locality, the host, starts and watches the others and has little else that can fail; with the scripted model or `--serve-mcp` it runs on the host. It reads the questions, creates an agent for each (at most `--agents` at a time), and places the agents on the other localities in turn. It keeps a copy of each agent's conversation, so that it can create a lost agent again. On a locality of its own and with `--state-locality`, it also writes each conversation after every step to the conversation store on the state locality, a locality of its own on the host; a hub that replaces a lost one continues the open questions from there.

An **agent** is an HPX component that can migrate. Its whole state is its conversation: the question and the steps so far. One step asks the model for the next call of a tool, runs the tool, and adds the result. An agent ends when it calls `answer`.

The **model** is a component that all agents share. It is a scripted replacement, which lives next to the hub, or a language model, which lives on a locality of its own (`--model-locality`), in the HPX engine of llama.cpp: one HPX task that decodes the requests of all agents together, `--places` at a time. An agent waits for its reply on a future, without using a core.

The **tools** simulate the rod again whenever they need its temperatures, so that an agent can continue on any locality:

| tool | what it gives |
|---|---|
| `run_simulation(left, right, initial)` | the number of a result: a rod whose ends keep their temperature |
| `read_value(result, point, step)` | the temperature of a point at a time step |
| `find_step(result, point, temperature)` | the first time step at which a point reaches a temperature |
| `answer(value)` | the answer, and ends the agent |

The 30 **questions** in [`questions/heat.txt`](questions/heat.txt) are of three kinds, ten each: the temperature of a point after some steps (*read*), how much warmer one point is than another (*difference*), and after how many steps the middle reaches a temperature (*when*).

## Results

On a node with 48 cores (Rostam at LSU), one locality, 16 agents, one run each (2026-12-18, before `GGML_HPX` and sessions; for later times see [docs/model-sessions.md](docs/model-sessions.md)):

| model | read | difference | when | all | time |
|---|---|---|---|---|---|
| the scripted replacement, also with agents moved, parked and lost on 1, 2 and 4 localities | 10 | 10 | 10 | 30/30 | under 1 s |
| [Qwen3-4B](https://huggingface.co/Qwen/Qwen3-4B-GGUF) (Q8_0), 8 places | 10 | 10 | 10 | **30/30** | 380 s |
| [Qwen3-1.7B](https://huggingface.co/Qwen/Qwen3-1.7B-GGUF) (Q8_0), 8 places | 10 | 2 | 10 | 22/30 | 456 s |
| Qwen3-4B, its replies held to the grammar of the chat template | 10 | 0 | 10 | 20/30 | 441 s |

- **`find_step` makes the *when* questions possible.** Without it, a small model has to search for the step by reading values, and got none of them right.
- **The models write a difference as arithmetic in an argument**, `{"value": 64.47 - 35.52}`, which isn't JSON. The demonstrator evaluates a number with one operator. With the grammar of the chat template the models can't write that, and their first number becomes the answer; so the demonstrator doesn't use the grammar.
- Qwen3-1.7B mostly subtracts the wrong values.
- **Small models often leave out the `<tool_call>` tags** of their template, `{"name": "answer", "arguments": {"value": 10}}`, or write only the arguments, `{"value": 152}`, or `{"answer": 77.15}`. The demonstrator takes these as calls ([`src/model/reply_parsing.hpp`](src/model/reply_parsing.hpp)); otherwise the models repeat them until the agent's steps run out. With sessions, which keep the replies as the model wrote them, this took Qwen3-1.7B (Q8_0) from 13 to 22 of 30, and Qwen3-0.6B (F16) from 0 to 10 (2026-12-26).
- With the agents on a second locality, parked after each step, the language model on the host answered 6 of 6 sampled questions right.

With the plate's tools (on a node with 40 threads for the model, 16 agents, 8 places, one run each, 2026-12-21), Qwen3-4B answers the 24 questions of [`questions/plate.txt`](questions/plate.txt) right in 394 s, Qwen3-1.7B 21 of 24. With `--kind=auto`, Qwen3-4B sends none of the 24 questions of [`questions/mixed.txt`](questions/mixed.txt) to the wrong kind of agent.

The answers of the scripted replacement are the same in every run, also with agents that are moved, parked and lost: the tests check this.

## What it found in HPX

Running agents on localities that come and go, parking and moving them, and putting llama.cpp and the card's nodes under HPX found problems in HPX, from the component storage to supervision, the parcelports and the scheduler. The fixes went to HPX as pull requests of their own, with tests. [PLAN.md, section 6](PLAN.md#6-hpx-pull-requests-that-accretix-needs-or-uses) lists all of them: the [open ones](PLAN.md#61-open) with the follow-up issues, and the [merged ones](PLAN.md#62-merged), grouped by area.

One of them, [HPX#8707](https://github.com/TheHPXProject/hpx/pull/8707): `--hpx:bind=none` still bound the worker threads, and threads started from them, like llama.cpp's, inherited that and shared one core. llama.cpp's compute threads are HPX threads (`GGML_HPX`, [llama.cpp#1](https://github.com/TheHPXProject/llama.cpp/pull/1)), which share the cores with the agents: six questions with Qwen3-4B take 85 to 90 s, with threads of llama.cpp's own on other cores 173 to 197 s. Alone, they are as fast as OpenMP's threads, and faster than ggml's own pool: 226 and 44.3 tokens/s against OpenMP's 228 and 43.4 (Qwen3-4B on 40 cores).

## The parts

| file | what it is |
|---|---|
| [`src/agents/conversation.hpp`](src/agents/conversation.hpp) | the question and the steps so far |
| [`src/tools/simulation.hpp`](src/tools/simulation.hpp) | the heated rod: 21 points, 2000 time steps |
| [`src/tools/plate.hpp`](src/tools/plate.hpp) | the heated plate: up to 128 x 128 points, 10000 time steps |
| [`src/agents/agent_factory.hpp`](src/agents/agent_factory.hpp) | how a kind of agent becomes an HPX plugin (`ACCRETIX_REGISTER_AGENT`), for adding a kind |
| [`src/agents/definition.hpp`](src/agents/definition.hpp) | what makes one kind of agent different from another: its instructions and its tools |
| [`src/agents/router.cpp`](src/agents/router.cpp) | the model decides which kind of agent gets a question |
| [`src/agents/rod.cpp`](src/agents/rod.cpp), [`src/agents/plate.cpp`](src/agents/plate.cpp) | the two kinds of agents, for the rod and the plate, each with `run_simulation`, `read_value`, `find_step` and `answer` |
| [`src/agents/coordinator.cpp`](src/agents/coordinator.cpp) | a coordinator that splits a question, and asks an agent of the right kind for each part: any of the others, also those from Python files. It asks for all parts in one step if none needs the answer to another, and the agents work at the same time |
| [`src/agents/heat_agents.cpp`](src/agents/heat_agents.cpp) | the plugin library `accretix_heat` with the rod and the plate |
| [`src/tools/tools.cpp`](src/tools/tools.cpp) | runs the kernels of the rod's tools and the simulations of the plate's |
| [`src/tensix/choosing_executor.hpp`](src/tensix/choosing_executor.hpp), [`src/tensix/setup.cpp`](src/tensix/setup.cpp) | the choice of the side for each call, and the pools of Tensix cores with their options |
| [`src/tensix/run_simulation.hpp`](src/tensix/run_simulation.hpp) | runs a whole simulation of the plate on a Tensix core or on the CPUs, whichever is faster |
| [`src/model/model.cpp`](src/model/model.cpp) | the model as a component with a limited number of places: a scripted replacement, or a language model |
| [`src/model/language_model.cpp`](src/model/language_model.cpp) | a language model in the HPX engine of llama.cpp: the conversation as a chat with the tools ([`chat_prompt.cpp`](src/model/chat_prompt.cpp)), and the reply as a call of a tool ([`reply_parsing.cpp`](src/model/reply_parsing.cpp)) |
| [`src/model/kv_store.cpp`](src/model/kv_store.cpp), [`src/model/session_parts_store.cpp`](src/model/session_parts_store.cpp) | the KV store: a migratable component on the host that keeps the parts of the model's cache of every conversation (see [docs/kv-store.md](docs/kv-store.md)) |
| [`src/agents/agent.cpp`](src/agents/agent.cpp) | an agent: a component that can migrate. One step asks the model, runs the tool, and remembers where it ran |
| [`src/agents/hub.cpp`](src/agents/hub.cpp) | creates the agents, places them on the other localities, and can move, park or lose them for tests |
| [`src/agents/localities.cpp`](src/agents/localities.cpp) | starts localities while the program runs, adds them to HPX's supervision, notices when they are gone, lets them leave, and can kill them for tests |
| [`src/agents/state_locality.cpp`](src/agents/state_locality.cpp), [`src/agents/conversation_store.cpp`](src/agents/conversation_store.cpp) | the state locality, which keeps the stores away from locality 0, and the store of the conversations there, from which a new hub continues, with their checkpoints and the stores that are created from them |
| [`src/agents/questions.cpp`](src/agents/questions.cpp) | reads a file with questions and their right answers |
| [`src/mcp/endpoint.cpp`](src/mcp/endpoint.cpp) | offers the agents as tools over MCP, to programs on the same machine |
| [`src/mcp/server.cpp`](src/mcp/server.cpp) | the MCP server `accretix_mcp`, a program of its own without HPX, which starts the demonstrator, again if it fails, and passes the calls on ([`instance.cpp`](src/mcp/instance.cpp), [`child_process.cpp`](src/mcp/child_process.cpp)) |
| [`src/main.cpp`](src/main.cpp) | reads the questions, prints the answers, and returns 0 only if all are right (unless `--require-right=0`), every kind the model chose is right, no agent is left over, and what the tests ask for happened (`--expect-tensix`, a killed hub, model or state locality replaced, questions continued from the conversation store) |
| [`questions/heat.txt`](questions/heat.txt) | 30 questions with their right answers |
| [`questions/plate.txt`](questions/plate.txt) | 24 questions about the plate |
| [`questions/mixed.txt`](questions/mixed.txt) | 24 questions about both, each with the right kind of agent |
| [`questions/both.txt`](questions/both.txt) | 12 questions for the coordinator |
| [`tests/CMakeLists.txt`](tests/CMakeLists.txt) | the tests: the runs of the demonstrator, and the parts alone |
| [`docs/`](docs) | designs and measurements: [the KV store](docs/kv-store.md), [the model's sessions](docs/model-sessions.md), [the rod on Tensix cores](docs/tensix-rod.md) |

## Building

It needs CMake 3.20 or later, and for the tests Python 3 and the `hpxrun.py` of HPX; the tests of the MCP server over HTTPS make their certificates with the `openssl` command. It needs HPX with the distributed runtime, a parcelport (TCP), supervision (`HPX_WITH_SUPERVISION=ON`), and the component storage of [HPX#8704](https://github.com/TheHPXProject/hpx/pull/8704), at the version given in [Reproducing](#reproducing). For the Tensix cores, HPX has to be built with the external modules of [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) (`async_tensix` for the Tensix cores; it also has `parcelport_blackhole`, a parcelport over the network of the card's chip): clone it, and configure HPX with `-DHPX_WITH_EXTERNAL_MODULES=<hpx-blackhole-modules> -DHPX_WITH_TENSIX=ON` (see [With Tensix cores](#with-tensix-cores)). Killing localities needs [HPX#8714](https://github.com/TheHPXProject/hpx/pull/8714) and [HPX#8901](https://github.com/TheHPXProject/hpx/pull/8901) (a message to a killed locality reported to its write handlers instead of ending the program), both in HPX master and in the version given in [Reproducing](#reproducing).

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<HPX build or install>/lib/cmake/HPX
ninja -C build
ctest --test-dir build --output-on-failure
```

The kinds of agents are plugins of HPX, loaded when the program starts: the rod and the plate are in the plugin library `accretix_heat`. The coordinator is made for all kinds that are there, if there are at least two that it can ask. The build puts the program into `build/bin`, the libraries into `build/lib` and the plugins into `build/lib/hpx`, where HPX looks for plugins next to the program (`../lib/hpx` from its directory). A copy of the program has to keep this layout: `bin/accretix`, `lib/libaccretix_*.so` and `lib/hpx/libhpx_accretix_*.so`.

For the card's nodes, build everything with the vector extension of their X280 cores, `-march=rv64gcv`: HPX with the modules of hpx-blackhole-modules, and AccretiX, in every build type. Put it into the toolchain file for the nodes (`CMAKE_C_FLAGS_INIT`, `CMAKE_CXX_FLAGS_INIT`) or into `CMAKE_C_FLAGS` and `CMAKE_CXX_FLAGS` of each build. `parcelport_blackhole` copies with vector instructions when the compiler uses the extension, and with 8-byte stores otherwise, which makes it much slower (a warning at configure time comes with [hpx-blackhole-modules#41](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/41), still open). AccretiX's own runs use TCP between host and nodes so far (see [PLAN.md, 5.10](PLAN.md#510-communication-the-network-on-chip-parcelport-host-and-card)). Code built with `-march=rv64gcv` doesn't run on riscv64 cores without the vector extension (RVV 1.0); QEMU's user mode (8.2 and later) runs it.

### With a language model

The language model runs in the HPX engine of llama.cpp, which comes from [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp), in the branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) of TheHPXProject/llama.cpp ([`4d1f1dfb8`](https://github.com/TheHPXProject/llama.cpp/commit/4d1f1dfb8) or later, see [Reproducing](#reproducing)). llama.cpp is then built as a part of the demonstrator:

```bash
git clone -b hpx-engine https://github.com/TheHPXProject/llama.cpp
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<...>/lib/cmake/HPX \
    -DACCRETIX_WITH_LLAMA=ON -DLLAMA_CPP_DIR=$PWD/llama.cpp
ninja -C build
curl -LO https://huggingface.co/Qwen/Qwen3-4B-GGUF/resolve/main/Qwen3-4B-Q8_0.gguf
hpxrun.py build/bin/accretix -l 1 -t 4 -- --model-file Qwen3-4B-Q8_0.gguf --places 16 --agents 16 --model-threads 36
```

Instead of the sources, an installed llama.cpp with the engine can be used: without `LLAMA_CPP_DIR`, the build finds it with `find_package(llama-hpx-engine)`, for instance with `-DCMAKE_PREFIX_PATH=<llama.cpp install>`. llama.cpp installs the engine when it's built as in the CI image: `-DHPX_DIR=<...> -DBUILD_SHARED_LIBS=ON -DLLAMA_BUILD_COMMON=ON -DLLAMA_BUILD_TOOLS=ON -DLLAMA_BUILD_HPX_CONTINUOUS_BATCH_GATE=ON -DLLAMA_TOOLS_INSTALL=ON -DGGML_HPX=ON -DGGML_OPENMP=OFF`.

One engine decodes the requests of all agents together, `--places` at a time. llama.cpp's compute threads are HPX threads, so the model gets a locality of its own with `--model-threads` worker threads. The hub has a locality of its own as well (`--locality-threads`), where the agents also live without `--start-localities`. Locality 0 (`-t` of hpxrun.py) needs only a few threads: it starts and watches the others, and shares the machine with them. Together they shouldn't have more threads than the machine has cores. Started without `hpxrun.py`, locality 0 has 4 worker threads by default, or in a batch job as many as the job has cores; `--hpx:threads` changes that. The build sets `GGML_HPX=ON` and `GGML_OPENMP=OFF` for llama.cpp; an installed llama.cpp should be built the same way.

The engine keeps the cache of each agent's conversation between its steps, so that a step prefills only what is new. A kept cache holds a sequence of the engine until it is taken for another request: with 16 places for 16 agents, [`questions/heat.txt`](questions/heat.txt) takes 239 s instead of 503 s, and [`questions/mixed.txt`](questions/mixed.txt) 442 s instead of 593 s ([measurements](docs/model-sessions.md#sessions)). With fewer places than agents, the engine gets a sequence beyond the places for each agent beyond them (`--model-kept`, -1 by default), which only keeps that conversation's cache; each costs the memory of a place's cache, but no compute. With 8 places for 16 agents, [`heat.txt`](questions/heat.txt) then takes 256 s instead of 390 s, and with 4 places 287 s ([measurements](docs/model-sessions.md#kept-sequences-more-conversations-than-places)).

With `--model-kv-store`, the model sends a part of each conversation's cache to the [KV store](docs/kv-store.md), a component on the host, after each step; a model created again, for instance for a hub that replaces a lost one, imports the open conversations from it instead of prefilling them. With `--state-locality`, the store lives on a locality of its own, the state locality, so that a failure in it can't take down the host; if that locality is lost, the host creates a new store on a new one, from the last checkpoint with `--checkpoint-dir`, otherwise empty, and the model sends its conversations there from their beginnings if the store lacks anything of them ([details](docs/kv-store.md#on-the-state-locality)). With `--model-kv-unified`, for a model on the CPU, all conversations share one cache of `--model-kv-cells` cells instead of a stream of 4096 cells each, and each grows as long as there are free cells, up to 4096 tokens. When the cache is full, the engine evicts the conversation used least recently among those that aren't decoding; with `--model-kv-store` it goes to the store and is imported at its next turn, without it it is prefilled again. With 8192 cells (1.1 GiB for Qwen3-4B instead of 9 GiB), with `--model-kv-store` and 8 places for 16 agents, [`heat.txt`](questions/heat.txt) answers 30 of 30 in 199.50 s against 176.67 s at the default size, single runs ([measurements](docs/model-sessions.md#open); how the store works: [docs/kv-store.md](docs/kv-store.md)).

### With Tensix cores

With `-DACCRETIX_WITH_TENSIX=ON`, the tools' kernels, which simulate the rod, can also run on the Tensix cores of a Blackhole card, decided for each call (see [docs/tensix-rod.md](docs/tensix-rod.md)). This needs:

- HPX built with the modules of [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) (`-DHPX_WITH_EXTERNAL_MODULES=<hpx-blackhole-modules> -DHPX_WITH_TENSIX=ON`), at a commit that has the kernel lists (`HPX_TENSIX_KERNELS`), a window for each Tensix core, and `hpx::for_each` over a zip iterator, from `33b6242` on;
- on an x86_64 machine, Tenstorrent's compiler [sfpi](https://github.com/tenstorrent/sfpi) (8.6.0) for the programs of the Tensix cores, found in `/opt/tenstorrent/sfpi` or through `SFPI_ROOT`;
- for the tests and runs without a card, Tenstorrent's simulator [ttsim](https://github.com/tenstorrent/ttsim) (1.19.0, `libttsim_bh.so`), found through `TTSIM_ROOT` when HPX is configured.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<...>/lib/cmake/HPX \
    -DACCRETIX_WITH_TENSIX=ON
ninja -C build
ctest --test-dir build --output-on-failure
```

The kernels are listed in [`src/tools/simulation.hpp`](src/tools/simulation.hpp) (`HPX_TENSIX_KERNELS`), and the build compiles them into the program `accretix_kernels` of the shared library `accretix_tensix`, which the demonstrator links. With ttsim, the tests run the demonstrator's rod tests again with simulated Tensix cores (`demo.tensix.*`, each with `--expect-tensix`), and add runs with every call on the Tensix side, with the share of another node, with more agents than cores, with the 16 x 16 plates and with routing; the kernels, the plate's tools and the return of a core are tested alone in [`tests/tensix`](tests/tensix) (`tensix.*`). Without ttsim (`HPX_TENSIX_TTSIM_LIBRARY` of HPX's configuration) only `rod_crossover` is built.

sfpi exists only for x86_64, so a build for the card's nodes takes the programs of a build on an x86_64 machine, of the same sources, from its directory `tensix_programs`:

```bash
cmake -S . -B build-nodes -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<HPX for riscv64>/lib/cmake/HPX \
    -DCMAKE_CXX_FLAGS=-march=rv64gcv \
    -DACCRETIX_WITH_TENSIX=ON -DHPX_TENSIX_PROGRAM_DIR=<x86_64 build>/tensix_programs
```

The build fails if the program wasn't compiled from the same sources (its digest differs). HPX for the nodes is built in the same way, with the module and `HPX_TENSIX_PROGRAM_DIR` pointing to the `tensix_programs` of the x86_64 build of HPX.

### With MCP

With `-DACCRETIX_WITH_MCP=ON`, other programs can ask the agents over [MCP](https://modelcontextprotocol.io), the Model Context Protocol, see [Asking the agents from other programs](#asking-the-agents-from-other-programs). This needs CMake 3.28, the development files of OpenSSL 3, and the headers of Boost 1.74 or later (Asio and Beast; the Asio that comes with HPX is the one without Boost). The build downloads [mcp-cpp-sdk](https://github.com/yurirocha15/mcp-cpp-sdk) 0.5.0 (Apache-2.0), and [nlohmann/json](https://github.com/nlohmann/json) 3.12.0 (MIT) if it isn't installed.

### With tools written in Python

With `-DACCRETIX_WITH_PYTHON=ON`, agents can use tools that are written in Python, see [Tools written in Python](#tools-written-in-python). This needs Python 3.14.1 or newer with its headers and its library; `-DPython_ROOT_DIR=<directory>` selects one. CMake downloads [pybind11](https://github.com/pybind/pybind11). With a free-threaded Python (`-DPython_FIND_ABI="ANY;ANY;ANY;ON"`), the tools of several agents run at the same time, otherwise one after the other.

### Tests

The tests are in [`tests/`](tests); `-DACCRETIX_WITH_TESTS=OFF` leaves them out, and `-DACCRETIX_TEST_THREADS=<n>` sets the number of worker threads of each locality (2 by default).

- **Runs of the demonstrator** (`demo.*`), with `hpxrun.py` of the HPX it was built with. Each passes only if all answers are right, and if a hub, model or state locality that it kills was replaced; `demo.print_steps` checks the printed steps instead, and `demo.model.*` below needs no right answers. They run one at a time, as their localities use fixed TCP ports.
  - 1, 2 and 4 localities, with agents that are moved, parked and lost;
  - localities that the program starts itself, which leave, are killed and are replaced;
  - the hub, the model and the stores each on a locality of its own that is killed and replaced (`demo.hub_locality*`, `demo.model_locality*`, `demo.state_*`);
  - the plate (`demo.plate*`), the routing of [`questions/mixed.txt`](questions/mixed.txt) (`demo.routing*`) and the coordinator (`demo.coordinator*`).
- **The parts alone:** `definitions`, `one_kind`, `rod_script`, `agent_base`, `hub` and `coordinator` (with a fake hub, on [`questions/both.txt`](questions/both.txt)); `agent_base_moved` moves an agent to another locality, and `hub_moved` runs agents of the hub on another locality and asks the hub from there.
- **With `ACCRETIX_WITH_LLAMA`:** `untagged_call` and `reply_scanner` for reading the model's replies, and `session_parts_store`, `kv_store` and `kv_store_moved` for the KV store, with synthetic parts.
- **With `-DACCRETIX_TEST_MODEL=<a GGUF file>` as well:** `demo.model.*` runs the program with that language model, three questions one after the other: with the KV store on locality 0 and on a state locality that is killed, with the hub and the model each on a locality of its own, also when one of them is killed, with the beginning of the prompts shared between the questions, and with too few threads, which the program refuses. A small model answers wrongly at times, so these tests don't require right answers.
- **With `ACCRETIX_WITH_MCP`:** `mcp.*` asks all questions of a file at the same time through the MCP server, also while agents and their localities are lost, and after the demonstrator itself is killed; `mcp.end` ends the server and the demonstrator while a call is open and during the start, and `mcp.token` checks that the demonstrator refuses requests without its token. `mcp.http` and `mcp.http_lose` ask from three clients over HTTP at the same time, also while agents are lost, and check that the server refuses requests without the right token; `mcp.https` asks as `mcp.http` does, over HTTPS with a certificate from a throwaway authority, and checks that plain HTTP and a client that doesn't trust the authority get no answer; `mcp.http_end` ends the server over HTTP, with one and two SIGTERMs and as Ctrl-C does, and the demonstrator while a call is open, and the server during the start, and checks the start with a port in use, with the URL file of an earlier run and with a demonstrator that fails, and that the demonstrator doesn't hold the server's sockets; over HTTPS, it checks a server on all addresses, a restart, certificates and keys that can't be used, and another address without HTTPS. Both `mcp.end` and `mcp.http_end` kill the demonstrator during a call, which the next one has to answer. With `ACCRETIX_WITH_PYTHON`, `mcp.python_listed` checks that an agent from a Python file is offered, and `mcp.python_asked` asks it, with a small language model.
- **With `ACCRETIX_WITH_PYTHON`:** `python_agents*` calls tools written in Python, right ones, failing ones, some that keep data and many at the same time, and gives the program files that it can't use. `demo.python_data_*` runs the demonstrator with an agent whose tools keep data, while the agents move and are lost. `not_twice` counts how often a tool runs that must not run twice, when its agent or hub is lost or the call can't be saved, and `demo.python_once_*` runs the demonstrator with such a tool, also while the model is lost during its call.
- **With `ACCRETIX_WITH_TENSIX` and ttsim:** `demo.tensix.*` and `tensix.*`, see [With Tensix cores](#with-tensix-cores).

The CI ([`.github/workflows/build.yml`](.github/workflows/build.yml)) has two jobs, and each build fails if it has fewer tests than expected:

- In the image `ghcr.io/thehpxproject/llama-hpx-engine`, with HPX and the installed engine, it builds the demonstrator without and with the language model and runs the tests of both, with Qwen3-0.6B (Q8_0, 610 MiB) from Hugging Face as the test model. That image is a package private to the organization. The workflow "HPX engine image" of TheHPXProject/llama.cpp (branch `hpx-engine`) builds it on demand, and every night when HPX's master or the branch has changed.
- In `ghcr.io/thehpxproject/hpx-tensix`, it builds with `ACCRETIX_WITH_TENSIX=ON` and `ACCRETIX_WITH_MCP=ON` and runs all tests.

The builds with the language model and with Tensix cores also have `ACCRETIX_WITH_PYTHON=ON`, with a free-threaded Python 3.14 that the CI downloads ([`.github/actions/get-python`](.github/actions/get-python/action.yml)). `mcp.python_asked` needs both the language model and MCP, which no job has yet.

[`check-formatting.yml`](.github/workflows/check-formatting.yml) checks `src/` and `tests/` with clang-format and every CMakeLists.txt with cmake-format; [`reuse.yml`](.github/workflows/reuse.yml) checks the license headers. [`cancel-workflows.yml`](.github/workflows/cancel-workflows.yml) cancels the runs of a pull request once it is merged or closed, or on the label `cancel-ci` or the comment `/cancel-ci`.

## Running

Start it with HPX's `hpxrun.py`, for instance on four localities:

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --park-every=2 --move-every=3
```

`--help` lists the options, `--hpx:help` those of HPX as well. An option that is on or off is given as `--name`, `--name=1` or `--name=0`. The program refuses arguments it doesn't know. If an option is given without another one of these that it needs, the program says so and ends before it starts anything.

| option | default | meaning |
|---|---|---|
| `--questions` | [`questions/heat.txt`](questions/heat.txt) | the file with the questions |
| `--kind` | `rod` | the kind of all agents, `rod`, `plate` or `coordinator`; the questions for `plate` are in [`questions/plate.txt`](questions/plate.txt). With `auto`, the model decides for each question which kind of agent gets it, for instance those of [`questions/mixed.txt`](questions/mixed.txt) and [`questions/both.txt`](questions/both.txt) |
| `--python-tools` | | files with [tools written in Python](#tools-written-in-python), separated by commas; each is one more kind of agent, needs `ACCRETIX_WITH_PYTHON` |
| `--agents` | 16 | agents at a time |
| `--places` | 4 | requests the model works on at a time |
| `--think-us` | 1000 | how long the scripted model thinks per request |
| `--model-file` | | a language model (GGUF) instead of the scripted one, needs `ACCRETIX_WITH_LLAMA` |
| `--model-send-weights` | off | locality 0 reads the model file and sends the weights to the language model, also to one that replaces a lost one; the model's locality needs no file then |
| `--model-converted-weights` | | with `--model-send-weights`: the file that llama.cpp's `llama-tensix-weights` has made from the model file, so that a model on Tensix cores doesn't convert the weights itself. Weights that are still on the card from the model before, with the right checksums, aren't sent again. It has to be made again when the model file changes: AccretiX can't tell a model whose weights have only got other values |
| `--model-threads` | 8 | llama.cpp's compute threads, which are HPX threads; the model's locality gets at least as many worker threads |
| `--model-sample-on-device` | on | a device that computes the model's logits also picks the tokens, so that the logits aren't copied to the host; without effect on the CPU |
| `--model-kept` | -1 | the conversations whose caches are kept beyond `--places`, each in a sequence of the engine that doesn't decode; -1: `--agents` minus `--places` |
| `--model-kv-store` | off | send a part of each conversation's cache to the KV store after each step; a model created again imports the conversations from it; needs `--model-file` |
| `--model-kv-restore` | fastest | how the cache of a conversation comes back that the model doesn't have any more, after an eviction or from a lost model: `import`, from the KV store; `compute`, by computing it again; or `fastest`, the one that is probably faster, from the times measured in this run ([how](docs/kv-store.md#import-or-compute-again)); needs `--model-kv-store` |
| `--model-kv-unified` | off | one cache for all conversations, in which each grows as long as there are free cells, up to 4096 tokens; a request that doesn't fit evicts conversations that don't decode, which with `--model-kv-store` are imported from the store at their next request. For a model on the CPU; on Tensix cores it is refused unless the cache holds only one conversation at a time (`--places=1 --model-kept=0`), as they can't compute the attention for several in one cache |
| `--model-kv-cells` | 0 | the cells of the model's cache for all conversations together; 0: 4096 for each place and each kept conversation. A conversation has at most 4096 tokens, also with more cells: the next step of a longer one ends its question |
| `--model-shared-prefixes` | 0 | how many beginnings of prompts the language model keeps for all conversations, like the instructions and tools of each kind of agent: a new conversation starts with a copy instead of computing them again; 0: none. Each takes as much memory on the model's locality as its cells in the cache. The replies can differ from those without this option, as the model computes the prompts in other pieces; it has no effect with a model whose cache isn't a single plain one |
| `--model-guess-tokens` | 0 | how many tokens of a reply the language model may guess in each step, at most 64; 0: none. It looks up what followed the last tokens before, in the conversation and in recent replies to others. The model checks the guesses in the same step, so each right one saves a step, and prints at the end how many there were. On the Tensix cores, conversations with fewer guesses than others get fillers where that saves a pass. The replies can differ from those without guesses only as llama.cpp computes slightly different logits in steps of another size |
| `--model-times` | off | the language model prints how long each request has waited, read its prompt and written its reply, and with `--model-kv-store` how long it takes to save and restore each cache. For a restored one, it also prints the parts of that time: waiting for the engine, checking, the work that keeps the engine from its steps, writing into the cache, and until the engine goes on with it. On the Tensix cores, the checking can run while the import waits for the engine, so the parts can add up to more than the whole time. With `GGML_TENSIX_TIMES=1` in the environment of the model's locality, its backend for the Tensix cores tells its times as well, several lines for each step |
| `--print-steps` | off | print every call of a tool of each conversation after its answer, with its arguments and result (or error) in full precision, to compare two runs call by call |
| `--move-every` | 0 | migrate an agent to the next locality after this many steps |
| `--park-every` | 0 | park an agent in a component storage after this many steps, and re-create it on the next locality |
| `--lose-every` | 0 | throw an agent away after this many steps; the hub re-creates it from its conversation |

### Localities that come and go

With `--start-localities`, the program starts localities itself, after HPX has started, and places agents only on those. They connect to the running program (`--hpx:connect`), and HPX's supervision watches them. Agents on a locality that is gone, or killed with `--kill-every`, go on elsewhere from their last step:

```bash
hpxrun.py build/bin/accretix -l 1 -t 4 -p tcp -- \
    --start-localities=3 --kill-every=10 --detect-ms=2000
```

The program sets HPX's `--hpx:expect-connecting-localities` itself, so it doesn't have to be given.

The localities that the program starts, also those of the hub, the model and the stores, get HPX's settings from its command line: every `--hpx:ini`, and `--hpx:queuing`. They don't get what belongs to one process: threads, binding, the number and addresses of the localities, the choice of the parcelports and the settings of the Blackhole parcelport, printed counters, and the files of the logs. The model's locality doesn't get settings of the scheduler either, as its compute threads wait for each other. A setting for locality 0 only (`--hpx:0:ini`) goes to them as well. If HPX's scheduler tuner records (`hpx.scheduler_tuner.record`), each started locality gets a file name with the number of its process. Files aren't passed on, neither one given with `--hpx:config` nor one with options (`--hpx:options-file`, `accretix.cfg`); a started locality reads an `accretix.cfg` that it finds from the program's directory upwards itself.

A new locality can follow a lost one at once if the lost one's process has certainly ended. With `--hold-card`, or if this machine or one of the `--hosts` has a card, it follows only after HPX has waited up to 5 s for the goodbye of the lost one.

| option | default | meaning |
|---|---|---|
| `--start-localities` | 0 | localities started before the agents begin |
| `--hosts` | empty | where they run, in turn, separated by commas, started with ssh; empty: on this machine |
| `--ssh-options` | none | further options of ssh for `--hosts`, for instance `"-F card.conf"` |
| `--remote-program` | this program | the path of the program on those hosts; localities on this machine run this program |
| `--locality-threads` | 4 | threads of each started locality; the model's gets `--model-threads` if that is more |
| `--start-timeout` | 60 | seconds a locality may take to connect and join; it ends itself if it needs more, as the host may be gone (after up to twice that time). The host waits 15 s more for that |
| `--processes-file` | | adds the processes of the started localities to this file |
| `--list-early` | off | with `--processes-file`: localities on this machine list themselves as soon as they start, not only once they have connected. Rename the file before using it with `--end-processes`: a locality that is just starting finds none then, and ends itself. Not with a card, as a locality may be opening it. The MCP server sets this option itself, if it may start the demonstrator again |
| `--end-processes` | | does nothing but end the processes in such a file that still run, also on other hosts, after the program that has started them failed |
| `--detect-ms` | 0 | supervision's failure-detection timeout: a locality without a sign of life for half of it is suspected of being lost, and fenced about two timeouts after its last heartbeat, or at once if its process has ended; 0: HPX's (`hpx.supervision.failure_detection_timeout`, 60 s by default) |
| `--kill-every` | 0 | kill a started locality after this many steps of all agents together; needs `--start-localities` |
| `--leave-every` | 0 | let a started locality leave after this many steps of all agents together; needs `--start-localities` |
| `--replace-gone` | off | start a new locality for each started one that is gone; needs `--start-localities` |
| `--step-timeout` | 600 | seconds the model may work on the answer for one step of an agent, and the agent's tool on its call, before the hub gives the agent up, cancels its request, and a new one does the step again. Waiting for one of the model's `--places` doesn't count, unless no request has got or left a place for more than twice this time: then the model hangs, and the hub gives the agent up as well. A coordinator may wait for the answers of its agents for as long as they take. The hub looks only after this time, so any other tool that hangs is noticed after up to twice as long; if the same step fails three times although no locality was lost, the question ends without an answer |
| `--max-steps` | 30 | steps of an agent before it gives up its question. Each question of a coordinator is a step, also if it asks several agents at once |
| `--require-right` | on | off: the exit code doesn't depend on the answers, for the tests with a small language model, which check the rest |
| `--hub-locality` | `here` with `--model-file`, unless `hpxrun.py` starts several localities or with `--serve-mcp` | the hub, and the model unless it has a locality of its own (`--model-locality`), live on a locality of their own, which the host starts, and starts again if it is lost: `here`, on this machine (also `--hub-locality` alone), or `hosts`, on one of the `--hosts`. `off`: on the first locality |
| `--model-locality` | `here` with `--model-file`, unless `hpxrun.py` starts several localities | the model lives on a locality of its own, which the host starts, and replaces with a new model on a new locality if it is lost; with `--hub-locality` every hub uses it. `here`, on this machine (also `--model-locality` alone), or `hosts`, on one of the `--hosts`, where a relative `--model-file` starts at the directory of `--remote-program`. `off` keeps a language model next to the hub; on the host (`--hub-locality=off` as well) that needs at least `--model-threads` worker threads |
| `--hold-card` | | path of `hold_card` on this machine, which has to be the card's: the models get the card's command queue from it, see [Keeping the card open](#keeping-the-card-open). Needs `--model-locality`; with `--model-locality=hosts`, all models run on the first of the `--hosts` |
| `--hold-card-dir` | `/tmp` | an existing directory, on this machine and on the model's host, for the files of `--hold-card` |
| `--hold-card-power` | | print the card's power once a second while `--hold-card` keeps it open: the card's name in `/sys/class/hwmon`, for instance `blackhole` |
| `--kill-after` | | for tests, for instance `hub:10,state:20`: kill the locality of the hub, of the model or of the stores (`state`) once so many questions have an answer, each once. A new hub, a new model or new stores have to go on with the other questions. Each needs its locality: `--hub-locality`, `--model-locality`, or `--state-locality` with one of the other two |
| `--fail-next-model` | off | with `--kill-after=model:<n>`: the new model can't be created, to test that the other questions end with an error |
| `--state-locality` | off | the stores live on a locality of their own on the host, the state locality, which the host starts, and replaces with new stores on a new locality if it is lost, from the last checkpoint with `--checkpoint-dir`, otherwise empty: the KV store, and with `--hub-locality` the conversation store, from which a new hub continues the questions of a lost one; needs `--model-kv-store` or `--hub-locality` |
| `--checkpoint-dir` | | the state locality writes its stores to this directory from time to time, and once more at the end: with `--hub-locality` the open conversations (the file `conversations`), and with `--model-kv-store` their caches (`kv-store`, and a file for each part in `kv-parts`, see [docs/kv-store.md](docs/kv-store.md#checkpoints)). If a locality is lost meanwhile, each file is still complete, the last or the one before. They aren't forced to disk, so the crash of the whole machine can lose them. If the state locality is lost, its next stores are created from them. A new run doesn't start from them yet ([#69](https://github.com/TheHPXProject/AccretiX/issues/69)). Needs `--state-locality`, and a directory of its own for each run |
| `--checkpoint-every` | 10000 | milliseconds between two checkpoints, at most a day (86400000); without a change in between, none is written |

Every agent is created on the locality it is placed on, with its name managed on the host (locality 0), which holds the only reference to it; it migrates between localities from there, also to and from started localities. If the destination of a migration is lost, the agent stays where it was; if the locality an agent lives on is lost, the hub's call fails, and a new agent continues from the agent's last step. A locality that supervision suspects of being lost takes no new agents. A locality that leaves takes no new agents. Its agents move to another locality after their current step; once none is left, the locality is asked to leave. A started locality ends by itself with exit code 69 once its supervision finds the program on the host gone, and with exit code 1 if it hasn't managed to leave 5 s after the hub asked it to (60 s with `--hold-card`): now and then, HPX's `disconnect` doesn't return. One that is still starting when the host is lost ends after `--start-timeout`: with exit code 70, by HPX's setting `hpx.startup_timeout`, or, if it was about to join the supervision, with 1 or by a signal, as HPX aborts if the connection is lost just then. One that is shutting down ends a little after supervision would have noticed the loss. If supervision takes a locality for lost, the program on the host ends its process, in case that only didn't answer: on one of the `--hosts` with a second ssh connection. It prints whether the process has ended, still runs, or may still run, if the machine doesn't answer within 10 s. A new hub, a new model and new stores start only on a machine where no lost locality can run any more, so each machine should be in `--hosts` only once: they take the next host instead, and fail after `--start-timeout` if there is none. While the process of a lost locality hangs on a machine that doesn't answer, the program can't end: HPX waits for that connection. HPX's option `hpx.enable_fault_tolerance` must stay off: with it, messages to a locality that can't be reached stay queued for good, and supervision doesn't notice that it is gone.

On the card, the program runs on the host, and starts the localities on the nodes. blackhole-card-setup (not public yet) has what the card needs for this: Linux on its four nodes, the host in their network, and HPX built for the nodes. This needs two builds of the same sources against the same version of HPX, one for the host and one for the nodes, and the program for the nodes copied to them, with its libraries and plugins in the same layout as in the build (`bin`, `lib` and `lib/hpx` of the node build, see [Building](#building)). The nodes are reached with ssh through ports of the host, so ssh needs a configuration that names them, for instance for each node:

```
Host tt-bh0
    HostName 127.0.0.1
    Port 2222
    User debian
    IdentityFile <the key of the nodes>
```

The localities on the nodes connect to the host through the network of the card, so the program listens there:

```bash
hpxrun.py build-host/bin/accretix -l 1 -t 4 -p tcp -- \
    --hpx:hpx=tt-host:7910 --hpx:agas=tt-host:7910 \
    --start-localities=3 --detect-ms=2000 \
    --hosts=tt-bh0,tt-bh1,tt-bh2,tt-bh3 --ssh-options="-F card.conf" \
    --remote-program=<path of the program for the nodes, on the nodes> \
    --leave-every=10 --kill-every=7 --replace-gone
```

### Watching the model

HPX prints performance counters while a program runs. AccretiX adds these for the model:

| counter | meaning |
|---|---|
| `/accretix/time/first-token` | average time from an agent's request to the first token of the reply; the sum of `time/waiting` and `time/prompt` |
| `/accretix/time/first-token-median`, `/accretix/time/first-token-99` | the time to the first token that 50 % and 99 % of the requests don't exceed |
| `/accretix/time/waiting` | the part of that average until the model starts with the request |
| `/accretix/time/prompt` | the rest: the model reads the prompt |
| `/accretix/time/next-token` | average time between two tokens of a reply |
| `/accretix/tokens/rate` | tokens of replies in a second, of all conversations together, also counting the time without requests |
| `/accretix/tokens/generated` | tokens of replies |
| `/accretix/tokens/prompt` | tokens of prompts that were computed, without those in the model's cache |
| `/accretix/requests/completed` | answered requests |
| `/accretix/requests/active` | requests that the model works on now |
| `/accretix/time/steps` | the time that the model has worked |
| `/accretix/time/prompt-steps` | the part of it in which it has read at least one prompt |

With the model on the Tensix cores of a card, these say where the time goes. Each moment is in one of the times only. What is missing to `/accretix/time/steps` is llama.cpp itself, and operations that it computes on the CPU because the card declines them.

| counter | meaning |
|---|---|
| `/accretix/device/waiting` | the model has waited for the Tensix cores |
| `/accretix/device/preparing` | it has found out what they have to do; they may compute meanwhile |
| `/accretix/device/sending` | it has written commands into the card's queue, or waited for space in it |
| `/accretix/device/reading` | it has read positions, masks and tokens from the card's memory within a step |
| `/accretix/device/copying` | it has copied other tensors, also those for the KV store between two steps |
| `/accretix/device/on-cpu`, `/accretix/device/operations/on-cpu` | time and number of the operations that the CPU has computed for the Tensix cores, as they have no program that fits: normally 0 |
| `/accretix/device/operations/lists`, `/accretix/device/operations/single` | how often a list of several operations was sent, and a single operation. Many single ones in the steps of a reply mean that the model is slower than it could be |

Times are in nanoseconds, as in HPX's own counters. For instance, every 5 seconds, each time for these 5 seconds only:

    accretix --model-file=model.gguf ... \
        --hpx:print-counter=/accretix/time/first-token \
        --hpx:print-counter=/accretix/tokens/rate \
        --hpx:print-counter-interval=5000 --hpx:reset-counters

Without the last two options, HPX prints them once, at the end, for the whole run. The counters are on locality 0, wherever the model lives, and go on if it is replaced; what a lost model has done since they were last read is missing. A request counts in the averages and percentiles once it is complete. If the model doesn't answer within 0.2 s, for instance because it is lost, the counters show its last known numbers. The scripted model only has `/accretix/requests/completed`, where a request counts as soon as the model starts with it.

### Recording with Tracy

If HPX was built with `HPX_WITH_TRACY=ON`, [Tracy](https://github.com/wolfpld/tracy) shows what each locality does over time ([HPX's manual](https://hpx-docs.stellar-group.org/latest/html/manual/profiling_and_tracing.html)). With `--hpx:ini=hpx.tracing.enabled=0`, locality 0 and the locality that the model lives on record only once the model is loaded, also if the recorder is connected before. The other localities that the program starts record from the start; those that `hpxrun.py` starts get the setting too, and don't record with it.

### Keeping the card open

Opening the card resets all of its Tensix cores, and a model that is lost can't close it. With `--hold-card`, a program of its own opens the card once and keeps it open while models come and go: `hold_card`, a tool of TheHPXProject's [fork of tt-metal](https://github.com/TheHPXProject/tt-metal) ([tt-metal#1](https://github.com/TheHPXProject/tt-metal/pull/1)). Locality 0 starts it and asks it for the card's command queue for each new model.

- **A model that ends** gives the queue back when its process exits. Locality 0 lets the model's locality leave at the end of the program, waits for that process, and then has the card closed.
- **A model that is lost** can't do that. The next one takes the queue over where the lost one left it, on the same node, as it needs the files there. It gets the queue 5 s after the lost model's process has ended for certain, as single writes to the card may still be on their way; if its host doesn't answer, there is no next model.
- **The weights** come from `hold_card` too, with `--model-send-weights` and `--model-converted-weights`: it writes them from the file into the card's memory, instead of sending them over the network to the card's node. The model checks them afterwards. That works only before the first model has computed anything; later models find the weights on the card. If `hold_card` refuses, the model gets the weights over the network. If it doesn't answer within 60 s, the model's locality is ended like a lost one. If `hold_card` can't tell whether its writes have arrived, no further model gets the card, and the card stays open until someone has looked at it. This needs [tt-metal#5](https://github.com/TheHPXProject/tt-metal/pull/5) and [llama.cpp#61](https://github.com/TheHPXProject/llama.cpp/pull/61), and hasn't run on a card yet.
- **If the last model was lost**, or didn't give the queue back, the card stays open, and `hold_card` goes on running after the program has ended. The program says so, names the file that makes `hold_card` end, and exits with 3 if all else is right. Don't kill it: that can hang the card.
- **If the program itself fails or is killed** while a model uses the card, the card stays open as well, without that message. SIGTERM to [`accretix_mcp`](#asking-the-agents-from-other-programs) over standard input and output does the same: close its standard input instead, and wait until it has ended. Over HTTP, wait until it says that it listens, then send it a single SIGTERM or press Ctrl-C once, and wait until it has ended. During the start, both end the demonstrator at once, as over standard input and output.

**The card's power:** with `--hold-card-power=blackhole`, the program prints the card's power once a second, in microwatts and in the format of HPX's counters: `/sensors{locality#0/total}/power@blackhole`, which needs an HPX with [hpx#9240](https://github.com/TheHPXProject/hpx/pull/9240). With Tracy, it is a curve in the recording. Don't use `--hpx:print-counter` for this counter with a card: that reads from the start of the program to its end, also while the card is opened and closed. `--hold-card-power` starts once `hold_card` has opened the card, and doesn't read while `hold_card` hands the queue to the next model or closes the card.

- **The reading ends for good** at the first value that is above 600 W, can't be read, or takes longer than 0.1 s, as the card may have failed. The program says so and goes on without it, and has the card closed at the end as always. `--hpx:ini=hpx.sensors.max_power.blackhole!=...` sets another limit; with 0, for none, the program refuses to open the card. The setting ends with the name that `--hold-card-power` is given.
- **A read that takes longer** may still go on when the card is closed. If it never comes back, the driver hangs in the kernel. The program still finishes its questions and has the card closed, but its process may not be able to end, not even with SIGKILL, until the machine is started again.

The model's engine needs the replay engine of [llama.cpp#35](https://github.com/TheHPXProject/llama.cpp/pull/35). On a card it has run once with Qwen3-4B, and one lost model was replaced ([PLAN.md, 5.6](PLAN.md#56-the-models-matrix-products-on-the-tensix-cores)); the tests use a stand-in for `hold_card`.

### Asking the agents from other programs

The program `accretix_mcp`, built with [`ACCRETIX_WITH_MCP`](#with-mcp), is an MCP server. A program that speaks MCP starts it and talks to it over its standard input and output. Many such programs take a configuration like this one, with the options of `accretix` as the arguments:

```json
{
  "mcpServers": {
    "accretix": {
      "command": "<build>/bin/accretix_mcp",
      "args": ["--hpx:threads=4", "--start-localities=2", "--replace-gone"]
    }
  }
}
```

It offers a tool for each kind of agent (`ask_rod_agent`, `ask_plate_agent`, `ask_coordinator_agent`), and `ask`, for which the model chooses the kind. Each takes a `question` as a text, and gives the answer as a text and as `structuredContent`:

```json
{"answer": 46.96, "agent": "rod", "steps": 3, "lost_agents": 0}
```

`lost_agents` tells how often an agent was lost and another one continued. A question without an answer gives a result with `isError`.

The server starts `accretix` next to it, with `--serve-mcp`, and passes the calls on over HTTP. The demonstrator listens on 127.0.0.1 only, and answers only requests with the random token that the server gave it. Its output goes to the standard error.

**If the demonstrator fails**, i.e. it is killed or ends with an error, the server ends the localities that it has left behind (`--processes-file`, `--end-processes`), starts it again, and repeats the calls that have no answer yet. The clients only wait longer.

- A call is repeated once. If the demonstrator fails again meanwhile, the call gets an error, so that a question that makes it fail each time doesn't use up all restarts. Questions that are open together with it both times get an error as well; later ones are answered.
- After three restarts without an answered call in between, the server gives up, and the open and all later calls get an error. `--restarts=<n>` changes that number, 0 means never. It is an option of the server, not of `accretix`.
- The repeated questions start from the beginning; the checkpoints aren't used yet ([#69](https://github.com/TheHPXProject/AccretiX/issues/69)).
- After an orderly end, or if the demonstrator can't be started again or some of its localities can't be ended, the open and all later calls get an error as well.
- A locality that was just being started when the demonstrator failed isn't known yet if it is on another host (`--hosts`), or if the server never restarts the demonstrator (with a card or `--restarts=0`). It ends itself (`--start-timeout`). One that couldn't be listed, for instance as the disk was full, isn't known either; the demonstrator reports that.
- The exit code of the server is that of the last demonstrator: if the clients leave during a restart, it isn't 0.
- **Not with a card:** after a failure the card can still be open, and its nodes may write into the memory of the lost process. With `--hold-card`, `--tensix=card` or the Blackhole parcelport on the command line or in the environment, with files that contain options (`@<file>`, `--hpx:options-file`, `--hpx:config`, `--hpx:app-config`), and on the card's own nodes, the server never starts it again, says so at the start, and refuses `--restarts`. It doesn't look into the configuration files that HPX finds by itself (such as `accretix.cfg`): if one of them turns the card on, use `--restarts=0`.

The server answers its client once the demonstrator is ready, with a large language model after the model is loaded; a client may need a longer time limit for the start. When the client closes the standard input, the open questions are still answered. SIGTERM ends both programs at once, and then the localities that the demonstrator has started, such as a language model's. If the server is killed, the demonstrator ends once its open questions are answered. Up to 1024 calls can be open at a time, more are refused.

The server can also run on its own, and take clients over HTTP ([Streamable HTTP](https://modelcontextprotocol.io/specification/2025-11-25/basic/transports#streamable-http)), several at the same time; those of MCP version 2025-11-25 get a session each:

```bash
export ACCRETIX_MCP_CLIENT_TOKEN=$(openssl rand -hex 32)
build/bin/accretix_mcp --http=8080 --hpx:threads=4 --start-localities=2 --replace-gone
```

Without a certificate (see below), it listens at `http://127.0.0.1:8080/mcp`, on a loopback address only (`--http-address` can name another one), and answers only requests with the header `Authorization: Bearer <token>`, with the token from `ACCRETIX_MCP_CLIENT_TOKEN`; without the variable it doesn't start. `--http=0` takes a free port, and `--http-url-file=<file>` writes the URL to the file once the server listens; it removes the file of an earlier run at the start. These options are the server's own; it passes the others on to `accretix`. The first SIGTERM or Ctrl-C lets the server take no more calls, and it ends once the open ones are answered; a second one ends it at once. Ctrl-C reaches only the server, as the demonstrator runs in a process group of its own. During the start, until the server says that it listens, a signal ends both at once. If the demonstrator fails, it is started again as above, and the clients keep their sessions; once it isn't started again, the open calls get an error, and the server ends as well. The server takes its port before it starts the demonstrator, so a port that is in use ends it at once. It answers once the demonstrator is ready; a client that connects before waits until then, and may need a longer time limit. The clients share the 1024 calls that can be open at a time.

With a certificate, the server talks HTTPS, and can then also listen on addresses other than 127.0.0.1, for clients on other machines:

```bash
export ACCRETIX_MCP_CLIENT_TOKEN=$(openssl rand -hex 32)
build/bin/accretix_mcp --http=8443 --http-certificate=server.pem --http-key=server.key \
    --http-address=0.0.0.0 --hpx:threads=4 --start-localities=2 --replace-gone
```

`--http-certificate=<file>` is the server's certificate in PEM, followed by those that it was issued by, and `--http-key=<file>` its private key, without a passphrase; a key with one is refused. Both are read before the demonstrator starts, so a file that can't be used ends the server at once, like a port in use. `--http-address=<address>` is an IP address of this machine, or 0.0.0.0 or :: for all of them; one that isn't a loopback address needs HTTPS, as the token would otherwise cross the network as it is. The clients have to trust the authority that issued the certificate, and the certificate has to name the address or host name that they connect to. For a server on all addresses, the URL file names the loopback address, 127.0.0.1, or [::1] for ::, as it is read on this machine; a client that uses it needs a certificate that names that address as well. The oldest version of TLS that the server accepts is 1.2.

`--serve-mcp` doesn't work with `--hub-locality` yet. The progress of a call isn't reported, and a client can't cancel a question that an agent works on. Over HTTPS, a renewed certificate needs a restart of the server, and the clients show no certificates of their own.

### Tools written in Python

A file with Python functions becomes a kind of agent, without building anything:

```python
from accretix import tool

@tool
def cooling_time(length: float, material: str) -> float:
    """Time in seconds until the middle of a hot rod has cooled down.

    Args:
        length: length of the rod in meters
        material: copper, steel or aluminum

    Examples:
        How long does a copper rod of 1 m take to cool down?
    """
    ...
```

[`examples/cooling.py`](examples/cooling.py) is the whole file. `--python-tools=examples/cooling.py --kind=cooling` gives all questions to such agents, `--kind=auto` lets the model decide. This needs a language model.

- **The agent** has the name of the file. The model chooses it by the docstring of the file, or by those of its tools if the file has none, and by the example questions.
- **Its tools** are the functions with `@tool`, or the methods of a class (see below). The model reads their docstrings and the types of their parameters, which are `float`, `int` or `str`. The result is a `float` or an `int`.
- **The coordinator** can ask these agents as well, if a question needs several, also more than one of them at the same time: then their tools run at the same time, too. Its model reads what the file is for, and the descriptions of the parameters under `Args:`.
- **Names:** a file can't be called `coordinator.py` or `router.py`, AccretiX has these itself.
- **An exception** doesn't end the agent: the model reads its type and its text, and can call the tool again.
- **A time limit** is set with `@tool(time_limit=30)`, in seconds. After that the model reads that the tool took too long, and the agent goes on. The function can't be ended: it runs on, keeps a worker thread busy unless it waits in HPX, and its result is dropped. The model may call it again meanwhile, so a tool with a limit must allow several calls at once. Without a limit, only `--step-timeout` (600 s by default) ends the wait. A limit of more than twice that has no effect, as the hub gives the agent up first; with one in between, either may come first.
- **A tool can run twice** for the same call, if its agent is lost before the result is saved. So a tool has to give the same result again, and must not change anything that a second run would spoil, unless it says that it must not run twice:
- **A tool that must not run twice** says so with `@tool(may_run_twice=False)`. The hub then hears of each call before the tool runs. If the agent is lost after that, the call isn't repeated: the model reads that nobody knows whether the tool has run, and decides itself whether to call it again. The same holds if the hub is lost, for questions that are kept in the conversation store (`--hub-locality` with `--state-locality`). A question that starts from the beginning calls its tools again, though: without that store, for the questions of a coordinator ([#37](https://github.com/TheHPXProject/AccretiX/issues/37)), if hub and store are lost at the same time, and if the MCP server starts AccretiX again (`--restarts=0` turns that off).
- **The agents move, are parked and continue after a loss** like all others. Only the conversation goes along, with the results of the tools and the [data of a class](#tools-that-keep-data). What a file keeps in other variables stays on the locality, so a tool must not rely on it.
- **Other modules** can be next to a file, which imports them by their names (`import helper`; with importlib: `importlib.import_module(".helper", __package__)`). Each file gets those of its own directory, also if two files have modules with the same name.
- **The version** of the agent is a checksum of its file, and a saved conversation only goes on with the same version. Changes in the modules next to the file aren't noticed.
- **The files** have to be at the same path for all localities, and their Python runs inside AccretiX, with all of its rights: use only files that you trust.

#### Tools that keep data

If the tools need to remember something from one call to the next, a file has a class with `@agent` instead of functions. Its methods with `@tool` are the tools:

```python
from accretix import agent, tool

@agent
class Rod:
    """Answers questions about a rod that is heated step by step."""

    def __init__(self):
        self.temperature = 20.0

    @tool
    def heat(self, energy: float) -> float:
        """Heats the rod, and gives its new temperature.

        Args:
            energy: the energy in joules
        """
        self.temperature += energy / 450
        return self.temperature
```

- **Each agent has an object of its own,** made without arguments at its first call; the calls work with copies of it, so objects that it shares with a variable of the file stay as they are. What the methods keep in `self` is there in the next call, on whatever locality that is.
- **The object is saved with every step,** with Python's `pickle`, as a part of the conversation. So an agent that has moved, was parked or continues after a loss goes on with exactly the data of its last saved step.
- **A call that fails changes nothing:** the next one starts from the data before it. A call that runs twice, as its agent was lost, starts from the same data both times.
- **The limit is 64 KB** for the saved object, as it is sent and stored with each step. An object that is larger, or that `pickle` can't save and read again (an open file, a lock), is an error that the model reads. AccretiX also makes and saves one object when it loads the file, so that a class that can't work is refused at the start.
- **A class can derive from others,** whose tools it has as well. A file has one such agent, and no functions with `@tool` next to it.
- **Only `self` goes along:** variables of the class or of the file stay on the locality.
- **Checkpoints:** reading a saved object can run code. AccretiX only reads those from its own localities and from the files in `--checkpoint-dir`, so nobody else should be able to write there.

### On Tensix cores

Built with `ACCRETIX_WITH_TENSIX`, every locality sets up a pool of Tensix cores from its command line. An agent takes a core with its first call, gives it back when it moves, is parked or ends, and its calls run where they were faster so far (or on the Tensix side always, with `,always`); without a core, they run on the CPUs. At the end, the program prints how many kernel calls ran on Tensix cores and how many on the CPUs, and why, and for each locality how many cores its pool took and how often it handed them out.

| option | default | meaning |
|---|---|---|
| `--tensix` | `card` on the card's nodes, `off` elsewhere | `card`, `ttsim=<libttsim_bh.so>` (a simulated card for each locality), or `off`; with `,always`, every call runs on the Tensix side |
| `--tensix-cores` | 4 | the most Tensix cores the pool of a locality takes at a time; on the card at most the 30 of the node's share |
| `--tensix-node` | `auto` | the node of the card whose share of the Tensix cores the pool takes (three columns, 30 cores each): 0 to 3, or `auto`, the node the locality runs on |
| `--expect-tensix` | | for the tests: fail unless some calls (`calls`), all calls (`all`), or some calls and some without a free core (`no-core`) ran on Tensix cores |

In the simulator, on any x86_64 machine:

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- \
    --tensix=ttsim=<directory of ttsim>/libttsim_bh.so --move-every=3 --park-every=2
hpxrun.py build/bin/accretix -l 1 -t 4 -p tcp -- \
    --start-localities=3 --kill-every=10 --detect-ms=2000 \
    --tensix=ttsim=<directory of ttsim>/libttsim_bh.so
```

The localities that the program starts get the same Tensix options. ttsim is much slower than the cores of a card, so with `,always` the runs take longer.

On the card, the program runs on the host and starts the localities on the nodes, as above, with the node build. The host passes its `--tensix` to them, so it has to be given as `--tensix=card` (the pool of the host can't reach a card, so the calls of agents on the host run on its CPUs). This hasn't been run on the card yet ([step 7f](https://github.com/TheHPXProject/AccretiX/issues/19)); the localities on the nodes need root for `/dev/mem`, which the ssh login as `debian` above doesn't give:

```bash
hpxrun.py build-host/bin/accretix -l 1 -t 4 -p tcp -- \
    --hpx:hpx=tt-host:7910 --hpx:agas=tt-host:7910 \
    --start-localities=1 --detect-ms=2000 \
    --hosts=tt-bh0 --ssh-options="-F card.conf" \
    --remote-program=<path of the program for the nodes, on the nodes> \
    --tensix=card
```

The program on the nodes reaches the Tensix cores through `/dev/mem` and the 2 MB windows 16 to 136 of the node's L2CPU, so it has to run as root on the nodes. blackhole-card-setup (not public yet) sets up the card and lists which windows are taken. Each core is locked with a file (`flock`) while a program uses it, so that localities on the same node don't use it at the same time.

On the card's nodes (2026-12-20, the riscv64 build, as root): the localities ran on the nodes alone, not yet started from the host. All 30 answers were right in every run, as on the CPUs:

- One program with one locality on a node, 30 agents, `--tensix=card,always`:

  | `--tensix-cores` | kernel calls on Tensix cores | on the CPUs, as no core was free | time |
  |---|---|---|---|
  | 4 | 47 | 93 | 0.16 s |
  | 8 | 92 | 48 | 0.18 s |
  | 30 | 140 | 0 | 0.19 s |

  More cores don't make the run faster, as each call takes longer on a Tensix core than on an X280 core (see below).
- Two such programs on the same node at the same time, which share its 30 cores.
- Four programs at the same time, one on each node with the cores of its own share.

Without Tensix cores, `--tensix=off` has to be given on the nodes, as `card` is the default there.

One Tensix core against one X280 core of the same node, for the rod (`tests/tensix/rod_crossover --card`, 2000 steps; measured on 2026-12-20, when the kernel still copied all points at each step):

| points | Tensix core | cycles a point and step | X280 core | Tensix / X280 |
|---|---|---|---|---|
| 21 | 0.78 ms | 15.8 | 0.23 ms | 3.4 |
| 64 | 2.06 ms | 13.2 | 1.29 ms | 1.6 |
| 256 | 7.76 ms | 12.2 | 5.05 ms | 1.5 |
| 512 | 15.36 ms | 12.0 | 10.06 ms | 1.5 |

So one scalar Tensix core doesn't pay off for the rod: a gain needs several cores for one rod, or their vector unit.

Localities on several nodes each find their own share (`--tensix-node=auto`). A number overrides that, and the host passes it on, so all the localities it starts would then use the same cores.

## Reproducing

What is needed besides this repository, with the versions this branch is built and tested with:

| what | version | for |
|---|---|---|
| HPX | master at [`085ccb11d0`](https://github.com/TheHPXProject/hpx/commit/085ccb11d0) or later ([hpx#9187](https://github.com/TheHPXProject/hpx/pull/9187), one part of a parallel region for each worker, so that a graph of the language model doesn't wait for a worker with two; [hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896), `hpx::get_plugin_factory`; [hpx#8904](https://github.com/TheHPXProject/hpx/pull/8904), `hpx::util::default_init_allocator` for `agents::buffer`; [hpx#8982](https://github.com/TheHPXProject/hpx/pull/8982), supervision suspects a silent locality after half the detection time; [hpx#9136](https://github.com/TheHPXProject/hpx/pull/9136), `hpx.startup_timeout`, and started programs don't inherit the sockets of the TCP parcelport; [hpx#9148](https://github.com/TheHPXProject/hpx/pull/9148), `hpx::force_disconnect` with a limit for its wait; [hpx#9184](https://github.com/TheHPXProject/hpx/pull/9184), `hpx::tracing::enable_tracing`) | everything |
| HPX options | `HPX_WITH_DISTRIBUTED_RUNTIME`, `HPX_WITH_NETWORKING`, `HPX_WITH_PARCELPORT_TCP`, `HPX_WITH_SUPERVISION`, `HPX_WITH_FAULT_TOLERANCE`, `HPX_WITH_FORCE_DISCONNECT` on (the last two are on by default with `HPX_WITH_SUPERVISION`; the run-time option `hpx.enable_fault_tolerance` is a different thing and must stay off, see [Localities that come and go](#localities-that-come-and-go)); `HPX_WITH_VERIFY_LOCKS_BACKTRACE` off (it makes connecting localities very slow) | localities that come and go |
| GCC | 14.2, on the host and for the nodes (the compiler of the card's Debian 13) | |
| Boost, hwloc | 1.87.0, 2.12.0 | HPX |
| [llama.cpp](https://github.com/TheHPXProject/llama.cpp) with the HPX engine, and a model (Qwen3-4B Q8_0) | branch `hpx-engine` at [`4d1f1dfb8`](https://github.com/TheHPXProject/llama.cpp/commit/4d1f1dfb8) or later ([llama.cpp#61](https://github.com/TheHPXProject/llama.cpp/pull/61), where the weights belong in the card's memory, without which AccretiX doesn't compile; [llama.cpp#57](https://github.com/TheHPXProject/llama.cpp/pull/57), the times of an import for `--model-times`; [llama.cpp#53](https://github.com/TheHPXProject/llama.cpp/pull/53), `pad_guesses`, the fillers for `--model-guess-tokens`; [llama.cpp#50](https://github.com/TheHPXProject/llama.cpp/pull/50), the threads of a graph stay on their workers if there is one for each; then, and with hpx#9187, the model on the CPU needs about a quarter less time; [llama.cpp#42](https://github.com/TheHPXProject/llama.cpp/pull/42), `max_shared_prefixes` for `--model-shared-prefixes`; [llama.cpp#31](https://github.com/TheHPXProject/llama.cpp/pull/31), the layout of the cache's parts for the KV store; [llama.cpp#21](https://github.com/TheHPXProject/llama.cpp/pull/21), `sample_on_device`; [llama.cpp#13](https://github.com/TheHPXProject/llama.cpp/pull/13), `end_session` for the model's `end`; [llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), the evictions of `--model-kv-unified`): llama.cpp [`3ea58b123c`](https://github.com/ggml-org/llama.cpp/commit/3ea58b123c) (2026-12-18) with the engine on top | the language model |
| [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) | `33b6242` or later, as external modules of HPX | the Tensix cores |
| [sfpi](https://github.com/tenstorrent/sfpi/releases/tag/8.6.0) | 8.6.0, x86_64 only | the programs of the Tensix cores |
| [ttsim](https://github.com/tenstorrent/ttsim/releases/tag/v1.19.0) | 1.19.0 | Tensix cores without a card |
| a Tenstorrent Blackhole p150a card, set up with blackhole-card-setup (not public yet): Tenstorrent's kernel driver on the host, Linux on the four RISC-V nodes (tt-bh-linux with its patches), the host in the nodes' network, HPX for the nodes, sfpi and ttsim (its `setup-tensix.sh` installs sfpi 8.4.0; hpx-blackhole-modules' CI uses 8.6.0), and optionally the kernel module `bh_nodes` on the nodes | tt-kmd 2.12.0, tt-bh-linux `9f9597d` (release v0.11) | runs on the card |

The tests run without a card. The CI image `ghcr.io/thehpxproject/hpx-tensix` has HPX with the modules, sfpi and ttsim; it is built from hpx-blackhole-modules and HPX master.

## Acknowledgements

The language model runs on [llama.cpp](https://github.com/ggml-org/llama.cpp), by Georgi Gerganov and its many contributors. The HPX continuous-batching engine in it was developed by bitaY ([@byekrang](https://github.com/byekrang)) and Ashk in [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp); the branch `hpx-engine` carries it onto llama.cpp of 2026-12-18. The language model's sessions survive the loss of their locality with the session range export and import of [InferX](https://github.com/RohanOnKeys/InferX) by rohan ([@RohanOnKeys](https://github.com/RohanOnKeys)), taken over into the engine ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7)); InferX keeps the KV caches of llama.cpp sessions alive across HPX localities under HPX's supervision, with session export and import in [a branch of llama.cpp](https://github.com/RohanOnKeys/llama.cpp/tree/inferx-session-ranges); it follows [langX](https://github.com/RohanOnKeys/langX) and [RayX](https://github.com/byekrang/RayX). Thank you!

## License

Distributed under the Boost Software License, Version 1.0. See [LICENSE_1_0.txt](LICENSE_1_0.txt).
