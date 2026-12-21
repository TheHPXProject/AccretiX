<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# Design: the heated rod on the Tensix cores

Draft for review. It is the first step of stage 4. What it needs from the HPX module is built and tested in ttsim (see *What exists*); the parts in AccretiX are begun: `src/tensix/choosing_executor.hpp` and `src/tensix/kernel_statistics.*`, tested in ttsim. The rod itself isn't built yet.

## What and why

The tools `read_value` and `find_step` simulate the rod again for each call. In this step, an agent on a node of the card can run that simulation on a Tensix core of the card, decided for each call. HPX on the node starts the kernel through `tensix_executor`; the host isn't involved. Localities elsewhere, the host included, simulate on their own CPU as before.

The rod is too small to gain anything: on an X280 core it takes some ten microseconds, and a Tensix core won't be faster. The step is about what the later ones need, shown with a tool that can be checked exactly:

- an agent gets a Tensix core of the node it runs on, and gives it back when it moves, is parked or ends, also when its locality is killed;
- another agent, on the same or a new locality of the node, can then take the core over;
- without a Tensix core, the work runs on the CPU, with the same results;
- how much the Tensix cores are used can be measured, for each agent.

The matrix products of llama.cpp come after this, with the replay of command lists. They need the same four things.

## What exists

The HPX module `async_tensix` (TheHPXProject/hpx-blackhole-modules) has all that is needed to run a kernel:

- `tensix_core` runs a small program on one processor of a Tensix core. The program runs commands from a mailbox. The constructor clears the mailbox, holds the processors in reset, loads the program and starts it, so the constructor also resets the core.
- `card_memory` reaches a Tensix core from a node of the card through two 2 MiB windows of the L2CPU. Windows 216 to 223 are free, so four Tensix cores per node at a time. A lock file in `/run` for each window keeps two processes of a node from using the same window.
- `ttsim_memory` runs the same program in ttsim, without a card.
- `tensix_executor` runs function objects as kernels and gives a future for the result. `add_hpx_tensix_program` compiles them for the Tensix core in the build on the host.
- `tensix_core::cycles()` gives the time a core spent in kernels.

Added to the module for this step (branch `tensix-core-lock`, not yet a pull request):

- **A lock for each Tensix core.** `card_memory` and `ttsim_memory` take it with `flock` in `/run`; a core in use by another process gives `hpx::error::lock_error`.
- **Kernels written as function objects** (`call_kernel`, `call_program`): the members are the arguments, the call operator's result is the result. `tensix_executor` runs them on a Tensix core, HPX's `parallel_executor` on the CPUs, from the same source. `is_call_kernel_v<F>` says whether a type can be one.
- **`core_pool`**, the Tensix cores of a locality (`get_local_pool()`, `set_local_pool()`). `acquire(program, cores, min_cores)` hands out `leased_targets`, which go straight into `tensix_executor`; the cores go back to the pool, with their program loaded, when the executor and its copies are gone. `retire()` takes failed cores out. A `program` is the image and a number that tells programs apart; a core with the same program keeps it.
- **`add_hpx_tensix_program(<name> HEADER kernels.hpp CALL ... TARGET <target>)`** compiles the kernels of a header a second time, for the Tensix cores, and builds the program into the target: the generated `<name>.hpp` declares `<name>()`, which returns it. So the host supplies the program, and the nodes need no files.

Chapter 13 of the study runs HPX's 1D stencil this way on up to four Tensix cores of a node. It gives the same values as the CPU.

## The computation

**One kernel computes all 2000 steps and returns only the value that the tool needs.** There are two kernels:

- `value_at(rod, point, step)` gives one temperature, for `read_value`;
- `first_step(rod, point, temperature)` gives the first step at which the point reaches the temperature, for `find_step`.

All the time steps are computed in the memory of the Tensix core. They aren't read back: 2001 × 21 values would be 164 KiB through a window, for one number.

**The rod is computed in `float`, on the Tensix core and on the CPU.** The Tensix cores have no double precision. The CPU computes the same operations in the same order, built with `-ffp-contract=off`. So both give the same bits, and an agent gets the same answer wherever it runs. Chapter 13 found this for the stencil. One source, `src/tools/simulation.hpp`, has the rod and the kernels for both sides. `tests/tensix/rod_kernels_test.cpp` checks the bits in ttsim: 900 calls over 45 rods. With `-ffast-math` on the CPU side the bits differ by 1 or 2 ulp and the test fails. Fused multiply-add alone changes nothing here, as `k = 0.25` makes `k * x` exact; the flag stays for other kernels.

**`float` is accurate enough for the questions.** The largest difference from `double` is 0.00066 degrees, over all steps and points of 605 rods: ends from 0 to 100 in steps of 10, starting temperatures from 0 to 100 in steps of 25. The questions accept 0.01. All ten *when* questions give the same step in `float` as in `double`. They accept no difference.

The answers in `questions/heat.txt` stay as they are. The tools on the host change from `double` to `float` too. The scripted model then gives the same answers on every locality. With the kernels of `simulation.hpp`, all 30 questions are answered right; the answers differ from those in `double` by at most 0.00001 degrees.

## Where a kernel runs

Depending on the kernel and its arguments, it can be faster on the X280 cores of the node or on a Tensix core. So this is decided for each call, not once.

**A kernel runs on both sides.** It is a function object in plain C++, compiled for the X280 cores and for the Tensix cores from the same source, as the operators of chapter 13's stencil are. Both compute the same bits (see above). So the decision changes only the time, never the answer.

**An executor chooses for each call.** `choosing_executor` in AccretiX is made of the module's two executors: a `tensix_executor` on the cores it takes from the locality's pool, and HPX's `parallel_executor`, which runs a call as a task on any X280 core of the node. To run on one side only, the agent uses that executor itself. A hint decides for each call where it runs, called with the kernel and its arguments. This is how HPX's `guided_pool_executor` chooses a thread pool with `pool_numa_hint`. What the hint uses:

- **what the kernel says about itself:** an estimate of its work, if it gives one, as a member `std::uint64_t work() const` (the function object holds its arguments). Calls within a factor of 2 of work are measured together. For the rod: points × steps. A kernel that gives none runs where it ran faster so far;
- **what was measured:** for each kernel and side, a running mean of the time per call, including starting the kernel and waiting for it on the Tensix side. Now and then a call runs on the side that seems slower, so that the measurement stays current;
- **what is free:** whether the agent has a Tensix core, or can get one from the pool.

The agent's core stays its own while it is on the locality, also while its calls run on the X280. It takes a core only once a call is to run on the Tensix side.

**For the rod, the hint will choose the X280.** On an X280 core the rod takes some ten microseconds; on a Tensix core it takes longer, and starting the kernel adds some microseconds. That shows the decision working, but no kernel on the Tensix cores. So:

- `--tensix=card,always` (or `ttsim=...,always`) runs every call on the Tensix side, to test the cores, their reset and the counts;
- `--rod-points` and `--rod-steps` make the rod larger for a measurement of the crossover. The questions keep 21 points and 2000 steps; their answers don't change.

The counts show how often each side was chosen, and the time per call on each.

## Tensix cores belong to agents

Several agents run on a locality at the same time, and they move between localities. So a Tensix core is given to an agent, not to a locality. While the agent is on a node of the card, it has a Tensix core of that node to itself; its kernels don't wait for those of other agents.

**An agent takes a core at its first call on a locality, and keeps it while it stays there.** The agent holds the core in a member that isn't serialized. When the agent moves or is parked, HPX serializes it and destroys it on the old locality. The destructor gives the core back. On the new locality the member is empty, and the next call takes a core there. Nothing has to hook into the migration. Built as `kernel_runner` (`tools.hpp`), the member `kernels_` of the agent: it makes a `choosing_executor` with one core at the first call. Without a free core, or after its core failed, it makes a new one at the next call. Making one without a core costs nothing, but counts a refusal in the pool.

**The locality keeps the pool of its node's cores**, the module's `core_pool`, set up at the start of the locality. It hands a core to an agent that asks, and takes it back when the agent's executor is destroyed. It creates the core's `tensix_core` when it hands it out, which resets the core. It keeps the core started while no agent has it, for the next agent.

**Each node has a fixed share of the Tensix cores.** Its pool takes cores only from that share: of the 120 Tensix cores, 30 per node, by columns. Then no node takes a core of another, and nothing has to be arranged across the card.

**Only four agents of a node can have a core at the same time.** `card_memory` reaches a core through two windows, and windows 216 to 223 are free: four cores. HPX polls the mailbox of every started core, so its windows stay pointed at it. Further agents use the CPU until a core is free. More would need more windows of the L2CPU (see the open questions).

**A lock file for each Tensix core, in `/run/hpx-tensix-core-<x>-<y>`.** `card_memory` takes the lock with `flock` before it uses the core, as it does for its windows. This keeps the pools of two localities on the same node apart, for instance a killed one whose process hasn't ended yet and its replacement. Linux releases the lock when the process ends, however it ends. Within a locality, the pool alone hands out the cores. This is a change in the module: a window lock doesn't say which core it reaches.

**Taking a core resets it.** The `tensix_core` constructor does that already. The program of the last owner may still be running, or stopped in a command. The reset ends it, and the new mailbox is empty.

The cases:

| what happens | the core |
|---|---|
| an agent moves, is parked or ends | its destructor gives the core back to the pool; the next agent on this locality gets it without a reset |
| a locality leaves | its agents have moved away; it destroys the `tensix_core`s of its pool, which stop their programs and release the locks |
| a locality is killed (`agents_crash_action`), or its node restarts it | the process ends with its agents, Linux releases the locks; a new locality on the node takes the cores and resets them |
| supervision only suspects the locality of being lost, and the process still runs | it keeps its locks; a new locality on the node takes other cores of the share, or its agents use the CPU. A core never has two owners |
| a kernel doesn't end (`tensix_core` times out) or fails | the call is computed on the CPU; the pool doesn't hand out this core again, and the agent takes another one at its next call |

An agent that was waiting for a kernel of a killed locality is lost with it. The hub creates it again from its conversation, as in stage 3. On its new locality it takes a new core.

## Falling back to the CPU

An agent uses the CPU instead of a Tensix core when:

- it doesn't run on a node of the card (`card_memory` throws), or `/dev/mem` can't be opened;
- no core of the node's share is free: other agents have them, or no window is left;
- a kernel fails or times out, for this one call.

Because both compute the same bits, the answers don't depend on this.

## Measuring how much the Tensix cores are used

Each agent counts its calls computed on a Tensix core and on the CPU, the side the hint chose and why (measured, estimated, no core free), and the cycles its kernels took (`cycles()` before and after). The counts are part of the agent's state, so they move with it. The pool of each locality counts how long its cores were handed out and how long they ran kernels. At the end the hub prints both with the results, for instance (ttsim, four localities):

```
kernels: 31 calls on Tensix cores, 109 on the CPUs (measured 94, trying 31, no core free 15, failed 0, forced 0)
locality 1 (ttsim): 4 Tensix cores taken, 7 handed out, 4 loads, 9 refused, 0 retired, 0.213 s handed out in all over 0.108 s, 1340745 kernel cycles
```

Built: each step of a conversation records where its kernel ran and why (`step::kernel`, `step::why`). The hub counts them from the conversations it has, so they move with the agents and survive a lost agent, whose steps a new one continues. The pool counts come from each locality through an action; a locality that doesn't answer within a second is left out.

## Options and build

| option | default | what |
|---|---|---|
| `--tensix` | `card` on the card's nodes, `off` elsewhere | `card`, `ttsim=<libttsim_bh.so>`, or `off`; with `,always`, every call runs on the Tensix side |
| `--tensix-cores` | 4 | the most Tensix cores the pool of a locality uses; at most 4, the number of free window pairs |
| `--tensix-node` | `auto` | the node of the card whose share the pool takes, three columns, 30 cores: 0 to 3, or `auto`, the node the locality runs on (`card_node()` of the module; 0 in ttsim) |

The localities that the host starts get the same options. A larger rod for measurements (`--rod-points`, `--rod-steps`) waits for step 7: the kernels keep the rod in arrays of a fixed size.

Every locality sets up its pool in a startup function, from its command line: also those of `hpxrun.py`, in which `hpx_main` doesn't run. It releases the pool in a shutdown function, before HPX ends. `card` is the default only on the card's nodes (`__riscv`): elsewhere `card_memory` would open `/dev/mem` of a machine without a card, and the module refuses it there now.

`-DACCRETIX_WITH_TENSIX=ON` builds the library `accretix_tensix`: the counts, and the kernels with `add_hpx_tensix_program(accretix_kernels HEADER tools/simulation.hpp NAMESPACE agents TARGET accretix_tensix)`, which makes the program of the kernel list of namespace `agents` (`HPX_TENSIX_KERNELS` in `tools/simulation.hpp`) and builds it into the library. AccretiX and the tests of `tests/tensix` link it and get the program as `accretix_kernels()` from the generated `accretix_kernels.hpp`. This needs HPX with the module and Tenstorrent's compiler `sfpi` on the host. The build for the nodes uses the kernels compiled on the host (`HPX_TENSIX_PROGRAM_DIR`); nothing is compiled on the card. The HPX to build with, and what else is needed, is in *Reproducing* of the [README](../README.md#reproducing). On Rostam, `module load sfpi/8.4.0 ttsim/1.19.0` (from `/work/hkaiser/ci/modulefiles`) provides the compiler and the simulator.

## Tests

- **In ttsim, in CI:** the existing tests with `--tensix=ttsim=...`, on 1, 2 and 4 localities, with agents moved, parked and lost. Each locality simulates a card of its own. All answers have to be right, and the counts have to show calls on Tensix cores.
- **Moved agents:** the existing tests that move and park agents check that a core is given back and taken again: the pools' counts show it.
- **Choosing the side:** with a rod large enough, the hint has to move calls to the Tensix side; with the questions' rod, to the X280. Both with all answers right.
- **More agents than cores:** 16 agents on a locality with 4 cores; the counts show calls on the CPU, and all answers are right.
- **A killed locality:** a test kills a locality while its kernels run, starts a new one on the same node, and checks that it takes the same cores. In ttsim this checks the reset; the lock is checked on the card.
- **On the card:** the stage 3 run with `--tensix=card`, with kills. This needs a slot on the card, arranged with the card session.

## What changes where

| where | what |
|---|---|
| HPX module `async_tensix` | the lock of each core; kernels as function objects; `core_pool`; `add_hpx_tensix_program` with `HEADER` and `TARGET` (done, see *What exists*) |
| AccretiX `src/tensix/` | `choosing_executor`, with the fallback, and the counts (`kernel_statistics`) (done) |
| AccretiX `src/tools/simulation.*` | `float`, one function for the CPU and the kernels |
| AccretiX, new `src/tools/tensix_rod.*` | the kernels `value_at` and `first_step`, as function objects |
| AccretiX `src/agents/agent.*` | the core of the agent, not serialized, and its counts, serialized |
| AccretiX `src/tools/tools.cpp` | `read_value` and `find_step` call it |
| AccretiX hub | asks for the counts at the end and prints them |
| AccretiX CMake, tests, README | the option, the tests in ttsim, the description |

## Not in this step

- The replay of command lists and the matrix products of llama.cpp. They need more on top of the lock and reset. The handover state of the command queue stays in the replaying process. If the process is killed in the middle of a command list, the next one can't continue from the last saved handover. It has to reset the cores and the command queue, and start from a known state. That belongs in the design of the matrix products.
- Using Tensix cores of another node's share.

## Open questions

Decided:

- The pool, the program and the executors are in the HPX module: it has two executors, `tensix_executor` and HPX's `parallel_executor` for the CPUs, and the pool hands out the targets that `tensix_executor` needs. AccretiX keeps only the executor that chooses, and the counts. (First the plan was to keep everything in AccretiX until the rod works.)
- Kernels are compiled twice from one source, as CUDA's device and host code is.
- An executor runs on one side only; two behaviours make two executor types, not an option of one.
- A fixed share of cores per node, of the cores that the model leaves (was question 1).
- Four cores per node for now (question 2 stays open for later).
- The tools on the host change to `float` too (was question 3).
- The hint uses both the kernel's estimate and the measured times (was question 4).

Open:

1. Four cores per node at a time is few for 16 agents. Should `card_memory` take more windows of the L2CPU, or reach a core through one window instead of two?
