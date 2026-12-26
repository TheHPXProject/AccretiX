<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# AccretiX: agents that explore a simulation, with HPX on Blackhole cards

Agents answer questions about a heated rod. Each agent asks a language model what to do next, calls a tool, looks at the result, and goes on until it can answer. HPX runs the agents as components that can migrate, on localities that can come and go, on the host and on the RISC-V cores of a Tenstorrent Blackhole card.

The task is small, but complete: running a tool, judging its result and trying again is what agents do, and steering simulations is close to what HPX is used for. It needs no internet and no other service; only the weights of the model are downloaded once. The right answers can be calculated directly, so a run with a failed locality has to give the same answers as one without. The model runs in [llama.cpp with an HPX engine](https://github.com/TheHPXProject/llama.cpp), which lets many agents share one model, and a scripted replacement for the model tests the rest without it, with the same result each time.

## Stages

| | what | state |
|---|---|---|
| 1 | hub, agents, tools, and a scripted replacement for the model, on one machine | works |
| 2 | the HPX engine of llama.cpp with a small model, as a component | works: Qwen3-4B answers 30 of 30 right, Qwen3-1.7B 22 |
| 3 | localities on the card that start, join, leave and are killed | in progress: works on one machine and on the card; HPX crashes now and then when localities disconnect |
| 4 | a backend of llama.cpp for the Tensix cores | planned |

## How it works

The **hub** runs on the first locality, the host. It reads the questions, creates an agent for each (at most `--agents` at a time), and places the agents on the other localities in turn. It keeps a copy of each agent's conversation, so that it can create a lost agent again.

An **agent** is an HPX component that can migrate. Its whole state is its conversation: the question and the steps so far. One step asks the model for the next call of a tool, runs the tool, and adds the result. An agent ends when it calls `answer`.

The **model** is a component on the host that all agents share. It is a scripted replacement, or a language model in the HPX engine of llama.cpp: one HPX task that decodes the requests of all agents together, `--places` at a time. An agent waits for its reply on a future, without using a core.

The **tools** simulate the rod again whenever they need its temperatures, so that an agent can continue on any locality:

| tool | what it gives |
|---|---|
| `run_simulation(left, right, initial)` | the number of a result: a rod whose ends keep their temperature |
| `read_value(result, point, step)` | the temperature of a point at a time step |
| `find_step(result, point, temperature)` | the first time step at which a point reaches a temperature |
| `answer(value)` | the answer, and ends the agent |

The 30 **questions** in `questions/heat.txt` are of three kinds, ten each: the temperature of a point after some steps (*read*), how much warmer one point is than another (*difference*), and after how many steps the middle reaches a temperature (*when*).

## Results

On a node with 48 cores (Rostam at LSU), one locality, 16 agents:

| model | read | difference | when | all | time |
|---|---|---|---|---|---|
| the scripted replacement, also with agents moved, parked and lost on 1, 2 and 4 localities | 10 | 10 | 10 | 30/30 | under 1 s |
| [Qwen3-4B](https://huggingface.co/Qwen/Qwen3-4B-GGUF) (Q8_0), 8 places | 10 | 10 | 10 | **30/30** | 380 s |
| [Qwen3-1.7B](https://huggingface.co/Qwen/Qwen3-1.7B-GGUF) (Q8_0), 8 places | 10 | 2 | 10 | 22/30 | 456 s |
| Qwen3-4B with `--model-grammar=1` | 10 | 0 | 10 | 20/30 | 441 s |

- **`find_step` makes the *when* questions possible.** Without it, a small model has to search for the step by reading values, and got none of them right.
- **The models write a difference as arithmetic in an argument**, `{"value": 64.47 - 35.52}`, which isn't JSON. The demonstrator evaluates a number with one operator. With the grammar of the chat template the models can't write that, and their first number becomes the answer; so the grammar is off by default.
- Qwen3-1.7B mostly subtracts the wrong values.
- With the agents on a second locality, parked after each step, the language model on the host answered 6 of 6 sampled questions right.

The answers of the scripted replacement are the same in every run, also with agents that are moved, parked and lost: the tests check this.

## What it found in HPX

| | |
|---|---|
| [HPX#8704](https://github.com/TheHPXProject/hpx/pull/8704) | the component storage failed for components that hold references and futures; rewritten, and a storage became a host of components like a locality, which AGAS hands their deletion to |
| [HPX#8707](https://github.com/TheHPXProject/hpx/pull/8707) | `--hpx:bind=none` still bound the worker threads; threads started from them, like llama.cpp's, inherited that and shared one core |

The engine therefore gave llama.cpp's compute threads a CPU mask of their own: the processing units that HPX's worker threads aren't bound to. Now they are HPX threads instead (`GGML_HPX`, [llama.cpp#1](https://github.com/TheHPXProject/llama.cpp/pull/1)), which share the cores with the agents. Six questions with Qwen3-4B take 85 to 90 s instead of 173 to 197 s. Alone, they are as fast as OpenMP's threads, and faster than ggml's own pool (Qwen3-4B on 40 cores, [measurements](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/21-tensix-cores-in-accretix#llamacpps-threads-openmp-its-own-pool-or-hpx-2026-12-21)).

## The parts

| file | what it is |
|---|---|
| `src/agents/conversation.hpp` | the question and the steps so far |
| `src/tools/simulation.cpp` | the heated rod: 21 points, 2000 time steps |
| `src/tools/plate.hpp` | the heated plate: up to 128 x 128 points, 10000 time steps |
| `src/agents/definition.hpp` | what makes one kind of agent different from another: its instructions and its tools |
| `src/agents/router.cpp` | the model decides which kind of agent gets a question |
| `src/agents/rod.cpp`, `src/agents/plate.cpp` | the two kinds of agents, for the rod and the plate, each with `run_simulation`, `read_value`, `find_step` and `answer` |
| `src/tools/tools.cpp` | runs the kernels of the rod's tools |
| `src/tensix/run_simulation.hpp` | runs a whole simulation of the plate on a Tensix core or on the CPUs, whichever is faster |
| `src/model/model.cpp` | the model as a component with a limited number of places: a scripted replacement, or a language model |
| `src/model/language_model.cpp` | a language model in the HPX engine of llama.cpp: the conversation as a chat with the tools, and the reply as a call of a tool |
| `src/agents/agent.cpp` | an agent: a component that can migrate. One step asks the model, runs the tool, and remembers where it ran |
| `src/agents/hub.cpp` | creates the agents, places them on the other localities, and can move, park or lose them for tests |
| `src/agents/localities.cpp` | starts localities while the program runs, adds them to HPX's supervision, notices when they are gone, lets them leave, and can kill them for tests |
| `src/main.cpp` | reads the questions, prints the answers, and returns 0 only if all are right |
| `questions/heat.txt` | 30 questions with their right answers |
| `questions/plate.txt` | 24 questions about the plate |
| `questions/mixed.txt` | 24 questions about both, each with the right kind of agent |
| `tests/CMakeLists.txt` | the runs of the demonstrator as tests |

## Building

It needs HPX with the distributed runtime, a parcelport (TCP), supervision (`HPX_WITH_SUPERVISION=ON`), and the component storage of [HPX#8704](https://github.com/TheHPXProject/hpx/pull/8704), at the version given in [Reproducing](#reproducing). For the Tensix cores, HPX has to be built with the external modules of [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) (`async_tensix` for the Tensix cores; it also has `parcelport_blackhole`, a parcelport over the network of the card's chip): clone it, and configure HPX with `-DHPX_WITH_EXTERNAL_MODULES=<hpx-blackhole-modules> -DHPX_WITH_TENSIX=ON` (see [With Tensix cores](#with-tensix-cores)). Killing localities also needs a fix of HPX's default write handler, which isn't in HPX yet: without it, a message to a killed locality can end the program.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<HPX build or install>/lib/cmake/HPX
ninja -C build
ctest --test-dir build --output-on-failure
```

The kinds of agents are plugins of HPX, loaded when the program starts: the rod, the plate and their coordinator are in the plugin library `accretix_heat`. The build puts the program into `build/bin`, the libraries into `build/lib` and the plugins into `build/lib/hpx`, where HPX looks for plugins next to the program (`../lib/hpx` from its directory). A copy of the program has to keep this layout: `bin/accretix`, `lib/libaccretix_*.so` and `lib/hpx/libhpx_accretix_*.so`.

For the card's nodes, build everything with the vector extension of their X280 cores, `-march=rv64gcv`: HPX with the modules of hpx-blackhole-modules, and AccretiX, in every build type. Put it into the toolchain file for the nodes (`CMAKE_C_FLAGS_INIT`, `CMAKE_CXX_FLAGS_INIT`) or into `CMAKE_C_FLAGS` and `CMAKE_CXX_FLAGS` of each build. `parcelport_blackhole` copies with vector instructions when the compiler uses the extension, and with 8-byte stores otherwise, which makes it much slower (its configuration warns then). Code built with `-march=rv64gcv` doesn't run on riscv64 cores without the vector extension (RVV 1.0); QEMU's user mode (8.2 and later) runs it.

### With a language model

The language model runs in the HPX engine of llama.cpp, in the branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) of TheHPXProject/llama.cpp (tested at `b0a8e947af`, see [Reproducing](#reproducing)). llama.cpp is then built as a part of the demonstrator:

```bash
git clone -b hpx-engine https://github.com/TheHPXProject/llama.cpp
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<...>/lib/cmake/HPX \
    -DACCRETIX_WITH_LLAMA=ON -DLLAMA_CPP_DIR=$PWD/llama.cpp
ninja -C build
curl -LO https://huggingface.co/Qwen/Qwen3-4B-GGUF/resolve/main/Qwen3-4B-Q8_0.gguf
hpxrun.py build/bin/accretix -l 1 -t 40 -- --model-file Qwen3-4B-Q8_0.gguf --places 16 --agents 16 --model-threads 36
```

Instead of the sources, an installed llama.cpp with the engine can be used: without `LLAMA_CPP_DIR`, the build finds it with `find_package(llama-hpx-engine)`, for instance with `-DCMAKE_PREFIX_PATH=<llama.cpp install>`. llama.cpp installs the engine when it's built with `-DLLAMA_BUILD_HPX_CONTINUOUS_BATCH_GATE=ON -DLLAMA_TOOLS_INSTALL=ON`.

One engine decodes the requests of all agents together, `--places` at a time. llama.cpp's compute threads are HPX threads, so HPX needs as many worker threads as the model has compute threads (`-t` of hpxrun.py at least `--model-threads`), and a few more for the agents. The build sets `GGML_HPX=ON` and `GGML_OPENMP=OFF` for llama.cpp; an installed llama.cpp should be built the same way.

The engine keeps the cache of each agent's conversation between its steps (`--model-sessions`, on by default), so that a step prefills only what is new. A kept cache holds a sequence of the engine until it is taken for another request: with 16 places for 16 agents, `questions/heat.txt` takes 239 s instead of 503 s, and `questions/mixed.txt` 442 s instead of 593 s ([measurements](https://github.com/TheHPXProject/AccretiX-study/tree/main/06-language-model#sessions-of-the-engine-in-accretix-2026-12-23)). With fewer places than agents, the engine gets a sequence beyond the places for each agent beyond them (`--model-kept`, -1 by default), which only keeps that conversation's cache; each costs the memory of a place's cache, but no compute. With 8 places for 16 agents, `heat.txt` then takes 256 s instead of 390 s, and with 4 places 287 s ([measurements](https://github.com/TheHPXProject/AccretiX-study/tree/main/06-language-model#more-conversations-than-places-kept-sequences-2026-12-23)). `--model-prefix-stats=<file>` writes a line for each request with what it shares with the request before it and how the engine admitted it.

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

The kernels are listed in `src/tools/simulation.hpp` (`HPX_TENSIX_KERNELS`), and the build compiles them into the program `accretix_kernels`, which is built into the demonstrator. With ttsim, the tests run every test of the demonstrator again with simulated Tensix cores (`tensix.*`), and the kernels alone in `tests/tensix`.

sfpi exists only for x86_64, so a build for the card's nodes takes the programs of a build on an x86_64 machine, of the same sources, from its directory `tensix_programs`:

```bash
cmake -S . -B build-nodes -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<HPX for riscv64>/lib/cmake/HPX \
    -DCMAKE_CXX_FLAGS=-march=rv64gcv \
    -DACCRETIX_WITH_TENSIX=ON -DHPX_TENSIX_PROGRAM_DIR=<x86_64 build>/tensix_programs
```

The build fails if the program wasn't compiled from the same sources (its digest differs). HPX for the nodes is built in the same way, with the module and `HPX_TENSIX_PROGRAM_DIR` pointing to the `tensix_programs` of the x86_64 build of HPX.

### Tests

The tests run the demonstrator with `hpxrun.py` of the HPX it was built with, on 1, 2 and 4 localities, with agents that are moved, parked and lost, and on localities that the program starts itself, which leave, are killed, and are replaced. Each passes only if all answers are right. `-DACCRETIX_WITH_TESTS=OFF` leaves them out, and `-DACCRETIX_TEST_THREADS=<n>` sets the number of worker threads of each locality (2 by default).

The CI (`.github/workflows/build.yml`) builds the demonstrator without and with the language model and runs the tests, in the image `ghcr.io/thehpxproject/llama-hpx-engine` with HPX and the installed engine. The workflow "HPX engine image" of TheHPXProject/llama.cpp builds that image on demand, and every night when HPX or llama.cpp has changed.

## Running

Start it with HPX's `hpxrun.py`, for instance on four localities:

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --park-every=2 --move-every=3
```

| option | default | meaning |
|---|---|---|
| `--questions` | `questions/heat.txt` | the file with the questions |
| `--kind` | `rod` | the kind of all agents, `rod` or `plate`; the questions for `plate` are in `questions/plate.txt`. With `auto`, the model decides for each question which kind of agent gets it, for instance those of `questions/mixed.txt` |
| `--agents` | 16 | agents at a time |
| `--places` | 4 | requests the model works on at a time |
| `--think-us` | 1000 | how long the scripted model thinks per request |
| `--model-file` | | a language model (GGUF) instead of the scripted one, needs `ACCRETIX_WITH_LLAMA` |
| `--model-threads` | 8 | llama.cpp's compute threads, which are HPX threads |
| `--model-grammar` | 0 | let the replies follow the grammar of the chat template, which allows only valid calls; the models then can't write arithmetic into an argument, which they prefer for differences |
| `--model-sessions` | 1 | keep the cache of each agent's conversation in the engine between its steps |
| `--model-kept` | -1 | with sessions, the conversations whose caches are kept beyond `--places`, each in a sequence of the engine that doesn't decode; -1: `--agents` minus `--places` |
| `--model-prefix-stats` | | a file for a line per request of the language model: what it shares with the request before it, and how the engine admitted it |
| `--move-every` | 0 | migrate an agent to the next locality after this many steps |
| `--park-every` | 0 | park an agent in a component storage after this many steps, and re-create it on the next locality |
| `--lose-every` | 0 | throw an agent away after this many steps; the hub re-creates it from its conversation |

### Localities that come and go

With `--start-localities`, the program starts localities itself, after HPX has started, and places agents only on those. They connect to the running program (`--hpx:connect`), and HPX's supervision watches them. Agents on a locality that is gone, or killed with `--kill-every`, go on elsewhere from their last step:

```bash
hpxrun.py build/bin/accretix -l 1 -t 4 -p tcp -- --hpx:expect-connecting-localities \
    --start-localities=3 --kill-every=10 --detect-ms=2000
```

| option | default | meaning |
|---|---|---|
| `--start-localities` | 0 | localities started before the agents begin; needs `--hpx:expect-connecting-localities` |
| `--hosts` | empty | where they run, in turn, separated by commas, started with ssh; empty: on this machine |
| `--ssh-options` | none | further options of ssh for `--hosts`, for instance `"-F card.conf"` |
| `--remote-program` | this program | the path of the program on those hosts |
| `--locality-threads` | 4 | threads of each started locality |
| `--start-timeout` | 60 | seconds a locality may take to connect and join |
| `--detect-ms` | 0 | how long supervision waits for an answer before it takes a locality for gone; 0: HPX's default, 60 s |
| `--kill-every` | 0 | kill a started locality after this many steps of all agents together |
| `--leave-every` | 0 | let a started locality leave after this many steps of all agents together |
| `--replace-gone` | off | start a new locality for each started one that is gone |

Every agent is created on the host, which manages its name, and migrates to its locality, also to and from started localities. If the destination of a migration is lost, the agent stays where it was; if the locality an agent lives on is lost, the hub's call fails, and a new agent continues from the agent's last step. A locality that supervision suspects of being lost takes no new agents. A locality that leaves takes no new agents. Its agents are parked in a component storage on the host after their current step, and come back on another locality; once none is left, the locality is asked to leave. A started locality ends by itself, with exit code 69, once its supervision finds the program on the host gone, and if it hasn't managed to leave after 5 s: now and then, HPX's `disconnect` doesn't return. HPX's option `hpx.enable_fault_tolerance` must stay off: with it, messages to a locality that can't be reached stay queued for good, and supervision doesn't notice that it is gone.

On the card, the program runs on the host, and starts the localities on the nodes. [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup) has what the card needs for this: Linux on its four nodes, the host in their network, and HPX built for the nodes. This needs two builds of the same sources against the same version of HPX, one for the host and one for the nodes, and the program for the nodes copied to them, with its libraries and plugins in the same layout as in the build (`bin`, `lib` and `lib/hpx` of the node build, see [Building](#building)). The nodes are reached with ssh through ports of the host, so ssh needs a configuration that names them, for instance for each node:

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
    --hpx:expect-connecting-localities --start-localities=3 --detect-ms=2000 \
    --hosts=tt-bh0,tt-bh1,tt-bh2,tt-bh3 --ssh-options="-F card.conf" \
    --remote-program=<path of the program for the nodes, on the nodes> \
    --leave-every=10 --kill-every=7 --replace-gone
```

### On Tensix cores

Built with `ACCRETIX_WITH_TENSIX`, every locality sets up a pool of Tensix cores from its command line. An agent takes a core with its first call, gives it back when it moves, is parked or ends, and its calls run where they were faster so far (or on the Tensix side always, with `,always`); without a core, they run on the CPUs. At the end, the program prints for each locality how many cores it took, how often, and how many calls ran on each side.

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
hpxrun.py build/bin/accretix -l 1 -t 4 -p tcp -- --hpx:expect-connecting-localities \
    --start-localities=3 --kill-every=10 --detect-ms=2000 \
    --tensix=ttsim=<directory of ttsim>/libttsim_bh.so
```

The localities that the program starts get the same Tensix options. ttsim is much slower than the cores of a card, so with `,always` the runs take longer.

On the card, the program runs on the host and starts the localities on the nodes, as above, with the node build. The host passes its `--tensix` to them, so it has to be given as `--tensix=card` (the pool of the host can't reach a card, so the calls of agents on the host run on its CPUs):

```bash
hpxrun.py build-host/bin/accretix -l 1 -t 4 -p tcp -- \
    --hpx:hpx=tt-host:7910 --hpx:agas=tt-host:7910 \
    --hpx:expect-connecting-localities --start-localities=1 --detect-ms=2000 \
    --hosts=tt-bh0 --ssh-options="-F card.conf" \
    --remote-program=<path of the program for the nodes, on the nodes> \
    --tensix=card
```

The program on the nodes reaches the Tensix cores through `/dev/mem` and the 2 MB windows 16 to 136 of the node's L2CPU, so it has to run as root on the nodes. [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup) sets up the card and lists which windows are taken. Each core is locked with a file (`flock`) while a program uses it, so that localities on the same node don't use it at the same time.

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

One Tensix core against one X280 core of the same node, for the rod (`tests/tensix/rod_crossover --card`, 2000 steps):

| points | Tensix core | cycles a point and step | X280 core | Tensix / X280 |
|---|---|---|---|---|
| 21 | 0.78 ms | 15.8 | 0.23 ms | 3.4 |
| 64 | 2.06 ms | 13.2 | 1.29 ms | 1.6 |
| 256 | 7.76 ms | 12.2 | 5.05 ms | 1.5 |
| 512 | 15.36 ms | 12.0 | 10.06 ms | 1.5 |

So one scalar Tensix core doesn't pay off for the rod: a gain needs several cores for one rod, or their vector unit.

Localities on several nodes each find their own share (`--tensix-node=auto`). A number overrides that, and the host passes it on, so all the localities it starts would then use the same cores.

In Debug builds with one locality, add `--hpx:expect-connecting-localities` if agents are moved or parked: HPX asserts that networking is on when a migrated object is called.

## Reproducing

What is needed besides this repository, with the versions this branch is built and tested with:

| what | version | for |
|---|---|---|
| HPX | master at [`aed2b43571`](https://github.com/TheHPXProject/hpx/commit/aed2b43571) or later ([hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896), `hpx::get_plugin_factory`; [hpx#8904](https://github.com/TheHPXProject/hpx/pull/8904), `hpx::util::default_init_allocator` for `agents::buffer`) | everything |
| HPX options | `HPX_WITH_DISTRIBUTED_RUNTIME`, `HPX_WITH_NETWORKING`, `HPX_WITH_PARCELPORT_TCP`, `HPX_WITH_SUPERVISION`, `HPX_WITH_FAULT_TOLERANCE`, `HPX_WITH_FORCE_DISCONNECT` on; `HPX_WITH_VERIFY_LOCKS_BACKTRACE` off (it makes connecting localities very slow) | localities that come and go |
| GCC | 14.2, on the host and for the nodes (the compiler of the card's Debian 13) | |
| Boost, hwloc | 1.87.0, 2.12.0 | HPX |
| [llama.cpp](https://github.com/TheHPXProject/llama.cpp) with the HPX engine, and a model (Qwen3-4B Q8_0) | branch `hpx-engine` at [`b0a8e947af`](https://github.com/TheHPXProject/llama.cpp/commit/b0a8e947af): llama.cpp [`3ea58b123c`](https://github.com/ggml-org/llama.cpp/commit/3ea58b123c) (2026-12-18) with the engine on top | the language model |
| [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) | `33b6242` or later, as external modules of HPX | the Tensix cores |
| [sfpi](https://github.com/tenstorrent/sfpi/releases/tag/8.6.0) | 8.6.0, x86_64 only | the programs of the Tensix cores |
| [ttsim](https://github.com/tenstorrent/ttsim/releases/tag/v1.19.0) | 1.19.0 | Tensix cores without a card |
| a Tenstorrent Blackhole p150a card, set up with [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup): Tenstorrent's kernel driver on the host, Linux on the four RISC-V nodes (tt-bh-linux with its patches), the host in the nodes' network, HPX for the nodes, sfpi and ttsim, and optionally the kernel module `bh_nodes` on the nodes | tt-kmd 2.12.0, tt-bh-linux `9f9597d` (release v0.11) | runs on the card |

The tests run without a card. The CI image `ghcr.io/thehpxproject/hpx-tensix` has HPX with the modules, sfpi and ttsim; it is built from hpx-blackhole-modules and HPX master.

## Acknowledgements

The language model runs on [llama.cpp](https://github.com/ggml-org/llama.cpp), by Georgi Gerganov and its many contributors. The HPX continuous-batching engine in it was developed by bitaY ([@byekrang](https://github.com/byekrang)) and Ashk in [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp); the branch `hpx-engine` carries it onto the current llama.cpp. The language model's sessions are to survive the loss of their locality with [InferX](https://github.com/RohanOnKeys/InferX) by rohan ([@RohanOnKeys](https://github.com/RohanOnKeys)), which keeps the KV caches of llama.cpp sessions alive across HPX localities under HPX's supervision, with session export and import in [a branch of llama.cpp](https://github.com/RohanOnKeys/llama.cpp/tree/inferx-session-ranges); it follows [langX](https://github.com/RohanOnKeys/langX) and [RayX](https://github.com/byekrang/RayX). Thank you!

## License

Distributed under the Boost Software License, Version 1.0. See [LICENSE_1_0.txt](LICENSE_1_0.txt).
