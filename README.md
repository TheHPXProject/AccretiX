<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# A demonstrator for HPX on Blackhole cards: agents that explore a simulation

Agents answer questions about a heated rod. Each agent asks a language model what to do next, calls a tool, looks at the result, and goes on until it can answer. HPX runs the agents as components that can migrate, on localities that can come and go, on the host and on the RISC-V cores of a Tenstorrent Blackhole card.

The plan, the decisions behind it and the results are in [chapter 17 of the study](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/17-demonstrator) about HPX on the p150a.

## Stages

| | what | state |
|---|---|---|
| 1 | hub, agents, tools, and a scripted replacement for the model, on one machine | works |
| 2 | the HPX engine of llama.cpp with a small model, as a component | works: Qwen3-4B answers 30 of 30 right, Qwen3-1.7B 22 |
| 3 | localities on the card that start, join, leave and are killed | planned |
| 4 | a backend of llama.cpp for the Tensix cores | planned |

## The parts

| file | what it is |
|---|---|
| `src/agents/conversation.hpp` | the question and the steps so far |
| `src/tools/simulation.cpp` | the heated rod: 21 points, 2000 time steps |
| `src/tools/tools.cpp` | `run_simulation`, `read_value`, `find_step` and `answer` |
| `src/model/model.cpp` | the model as a component with a limited number of places: a scripted replacement, or a language model |
| `src/model/language_model.cpp` | a language model in the HPX engine of llama.cpp: the conversation as a chat with the tools, and the reply as a call of a tool |
| `src/agents/agent.cpp` | an agent: a component that can migrate. One step asks the model, runs the tool, and remembers where it ran |
| `src/agents/hub.cpp` | creates the agents, places them on the other localities, and can move, park or lose them for tests |
| `src/main.cpp` | reads the questions, prints the answers, and returns 0 only if all are right |
| `questions/heat.txt` | 30 questions with their right answers |
| `tests/CMakeLists.txt` | the runs of the demonstrator as tests |

## Building

It needs HPX with the distributed runtime, a parcelport (TCP), and the component storage of [HPX#8704](https://github.com/TheHPXProject/hpx/pull/8704):

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<HPX build or install>/lib/cmake/HPX
ninja -C build
ctest --test-dir build --output-on-failure
```

### With a language model

The language model runs in the HPX engine of llama.cpp, in the branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) of TheHPXProject/llama.cpp. llama.cpp is then built as a part of the demonstrator:

```bash
git clone -b hpx-engine https://github.com/TheHPXProject/llama.cpp
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<...>/lib/cmake/HPX \
    -DHPX_DEMO_WITH_LLAMA=ON -DLLAMA_CPP_DIR=$PWD/llama.cpp
ninja -C build
hpxrun.py build/src/hpx-agents -l 1 -t 4 -- --model-file Qwen3-4B-Q8_0.gguf --places 8 --agents 16
```

One engine decodes the requests of all agents together, `--places` at a time. llama.cpp's compute threads get the processing units that HPX's worker threads aren't bound to.

### Tests

The tests run the demonstrator with `hpxrun.py` of the HPX it was built with, on 1, 2 and 4 localities, with agents that are moved, parked and lost. Each passes only if all answers are right. `-DHPX_DEMO_WITH_TESTS=OFF` leaves them out.

## Running

Start it with HPX's `hpxrun.py`, for instance on four localities:

```bash
hpxrun.py build/src/hpx-agents -l 4 -t 4 -p tcp -- --park-every=2 --move-every=3
```

| option | default | meaning |
|---|---|---|
| `--questions` | `questions/heat.txt` | the file with the questions |
| `--agents` | 16 | agents at a time |
| `--places` | 4 | requests the model works on at a time |
| `--think-us` | 1000 | how long the scripted model thinks per request |
| `--model-file` | | a language model (GGUF) instead of the scripted one, needs `HPX_DEMO_WITH_LLAMA` |
| `--model-threads` | 8 | llama.cpp's compute threads |
| `--model-grammar` | 0 | let the replies follow the grammar of the chat template, which allows only valid calls; the models then can't write arithmetic into an argument, which they prefer for differences |
| `--move-every` | 0 | migrate an agent to the next locality after this many steps |
| `--park-every` | 0 | park an agent in a component storage after this many steps, and re-create it on the next locality |
| `--lose-every` | 0 | throw an agent away after this many steps; the hub re-creates it from its conversation |

In Debug builds with one locality, add `--hpx:expect-connecting-localities` if agents are moved or parked: HPX asserts that networking is on when a migrated object is called.

## License

Distributed under the Boost Software License, Version 1.0. See [LICENSE_1_0.txt](LICENSE_1_0.txt).
