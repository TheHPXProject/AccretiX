<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# AccretiX: the plan, where it stands, and what is missing

This is a living document. Whoever changes the state it describes (a step done, a pull request merged, a decision made) updates it in the same pull request. Last updated 2026-12-24.

AccretiX has its core working: agents answer questions about two simulations on the host and the card’s four RISC-V nodes, survive localities that join, leave and are killed, and run their kernels on Tensix cores. Missing are the language model on the Tensix cores, the state stores, the MCP server, a third simulation and more cards. This document is for people who want to contribute: what AccretiX is meant to become, what works, what is missing, and where each missing piece starts.

The machine with the Blackhole card was down from 2026-12-22 20:29 to 2026-12-23 08:18, and again since 2026-12-23 11:20; what was only on it is accounted for in section 9. The state here is rebuilt from GitHub (the pull requests of [AccretiX](https://github.com/TheHPXProject/AccretiX), [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) and [HPX](https://github.com/TheHPXProject/hpx)) and from the study [hpx-tenstorrent-p150a](https://github.com/TheHPXProject/hpx-tenstorrent-p150a). Since 2026-12-23, what is found, measured and decided for AccretiX is recorded in the study [AccretiX-study](https://github.com/TheHPXProject/AccretiX-study), with a chapter for each workstream of section 5 and a dated [progress log](https://github.com/TheHPXProject/AccretiX-study/blob/main/progress.md). Work that was only on that machine is listed in section 9.

## 1. What AccretiX is

AccretiX is a team of AI agents that answer questions about physics simulations, written with HPX and run across an x86 host and a Tenstorrent Blackhole p150a card. The card carries 16 SiFive X280 RISC-V cores, grouped as four Linux nodes of four cores, next to 120 Tensix cores. Each node runs an HPX locality, and so does the host: host and card form one HPX program.

An agent works in a loop:

1. It asks the language model what to do next.
2. The model picks a tool, for instance [`run_simulation`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/rod.cpp#L114), [`read_value`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/rod.cpp#L122), [`find_step`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/rod.cpp#L129) or [`answer`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/definition.cpp#L45).
3. The agent runs the tool, adds the result to its conversation, and goes back to step 1.
4. When the model calls `answer`, the agent reports the result.

Each simulation has a specialist agent with its own instructions and tools. The model decides which specialist a question needs (the router). A coordinator splits a question that needs several of them and combines their answers.

The right answers can be computed directly. A run in which agents are moved, parked or lost, or in which localities join, leave or are killed, has to give the same answers as an undisturbed run, and the tests check exactly that. So AccretiX tests HPX’s resilience and elasticity as much as it demonstrates the card.

The goals, in the order they matter:

- **Agents on the card itself.** The X280 cores run the agents, their tools and the scheduling of the Tensix cores, without a round trip to the host for every decision.
- **Resilience.** Nodes join, leave and fail while questions are answered, and no question is lost. Even the loss of the main locality is survived: an MCP server outside AccretiX starts a new instance, which continues from the saved conversations and the backup of the model’s sessions.
- **The Tensix cores for the arithmetic.** First the simulations’ kernels, then the language model’s matrix products.
- **Open to any program.** AccretiX is offered as an MCP server, so any application that speaks the Model Context Protocol can ask it questions.

## 2. The structure

The target is one HPX program over the x86 host and the card’s four RISC-V nodes, each part a component that runs where it fits best.

![One HPX program spans the x86 host and the RISC-V cluster on the card](docs/accretix-architecture.svg)

The MCP server, the card-to-card link and more cards are planned, not built. The KV store has its component (5.3), which nothing uses yet. Host and card talk over TCP today, through the card’s virtual network, and so do the nodes in AccretiX’s runs: the network-on-chip parcelport (5.10) doesn’t take localities that come and go yet.

| part | what it does | where it runs | state |
| --- | --- | --- | --- |
| specialist agents and their coordinator | answer the questions, each with its own instructions and tools | host and RISC-V nodes; they migrate | rod, plate and coordinator work; a third simulation is missing |
| hub | takes questions, creates agents, places them, keeps their conversations, re-creates lost ones | its own locality, restarted elsewhere if lost | works; on a locality of its own in [AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8) |
| language model | serves all agents in one batch, in the HPX engine of llama.cpp | host today; the card later, with its matrix products on Tensix cores | works on the host; too slow on the X280 cores (0.48 tokens/s) |
| simulation kernels | the arithmetic of the tools | X280 or Tensix cores, chosen per call | rod and plate work, also on the card |
| session backup (KV store) | keeps a copy of the model’s KV cache, so sessions resume without recomputation | host | the store component ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)), not used by the model yet |
| conversation store | keeps every conversation on another locality, so work resumes after any failure | host | missing (the hub keeps them today) |
| MCP server | takes questions from other programs, starts AccretiX instances, replaces a failed one | host, outside AccretiX | missing |

Rules that hold for every component:

- **All components are managed on locality 0 (running on the x86 host).** Every component is created with [`hpx::new_<T>`](https://docs.hpx.dev/latest/html/libs/full/runtime_components/api/new_hpx_new.html)`(`[`hpx::named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194)` (where,  `[`hpx::find_root_locality()`](https://docs.hpx.dev/latest/html/libs/full/runtime_distributed/api/find_all_localities_hpx_find_root_locality.html)`))` and derives from [`hpx::components::migration_support<...>`](https://docs.hpx.dev/latest/html/libs/full/components_base/api/migration_support.html), so its id outlives the locality it lives on. No AGAS names for the hub: a new hub takes over the old id from stored state.
- **An agent is a migratable component; a locality is a place where agents live.** The host creates agents, so the host manages their names, and migrates them.
- **Localities on the card are fully dynamic.** None has to exist when the host starts. They are launched over ssh (HPX’s [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html)) and watched by HPX’s supervision.
- **The card decides about the Tensix kernels, not the host.** No AI kernels are written here; Tenstorrent’s kernels are reused, with as little of our own as possible.
- **Linux stays on the X280 cores.**

## 3. The repositories

AccretiX itself is one repository; most of what it stands on lives in seven others.

| repository | what is in it |
| --- | --- |
| [TheHPXProject/AccretiX](https://github.com/TheHPXProject/AccretiX) | the demonstrator: hub, agents, tools, model component, the rod and plate kernels, tests, CI |
| [TheHPXProject/hpx](https://github.com/TheHPXProject/hpx) | HPX: supervision, component storage, migration, [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html), parcelports, the datapar algorithms |
| [TheHPXProject/hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) | external HPX modules for the card: [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) (the Tensix cores), [`tensix_execution`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/tensix_execution) and [`tensix_algorithms`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/tensix_algorithms) (datapar on the Tensix cores), [`parcelport_blackhole`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/full/parcelport_blackhole) (a parcelport over the card’s network-on-chip) |
| [TheHPXProject/llama.cpp](https://github.com/TheHPXProject/llama.cpp), branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) | llama.cpp with the HPX continuous-batching engine and [`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251) (llama.cpp’s compute threads as HPX threads) |
| [TheHPXProject/tt-metal](https://github.com/TheHPXProject/tt-metal), branch [`hpx/v0.85.0-rc1`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1) | tt-metal with the export of command lists and the replay library [`tt_metal_replay`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1/tt_metal/replay) |
| [TheHPXProject/blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup) | what the card needs: Linux on the four nodes, the host in their network, the [`bh_nodes`](https://github.com/TheHPXProject/blackhole-card-setup/blob/main/driver/bh_nodes.c) kernel module, sfpi and ttsim |
| [TheHPXProject/rvv](https://github.com/TheHPXProject/rvv) | the RVV SIMD library behind HPX’s RVV datapar backend |
| [TheHPXProject/AccretiX-study](https://github.com/TheHPXProject/AccretiX-study) | the study of AccretiX since 2026-12-23: what was found, measured and decided, by workstream, and a dated progress log; the work before is summarized there and linked |
| [TheHPXProject/hpx-tenstorrent-p150a](https://github.com/TheHPXProject/hpx-tenstorrent-p150a) | the study: every measurement, decision and plan, by chapter. Chapter 16 is the vision, 17 the demonstrator, 21 the Tensix cores in AccretiX, 22 the datapar backend |
| [RohanOnKeys/InferX](https://github.com/RohanOnKeys/InferX) | the approach behind the KV backup’s measurements (5.3); BSL-1.0, like HPX |

## 4. Where it stands: the stages

Four of the eight stages are done and three are in progress; more cards haven’t started.

|  | stage | state | what it means |
| --- | --- | --- | --- |
| 1 | hub, agents, tools and a scripted model, on one machine | Done | 30 of 30 answers on 1, 2 and 4 localities, with agents moved, parked and lost; the same output in every run |
| 2 | the HPX engine of llama.cpp with a small model, as a component | Done | [AccretiX#1](https://github.com/TheHPXProject/AccretiX/pull/1): [Qwen3-4B](https://huggingface.co/Qwen/Qwen3-4B-GGUF) (Q8\_0) 30 of 30 in 380 s, [Qwen3-1.7B](https://huggingface.co/Qwen/Qwen3-1.7B-GGUF) 22 of 30. With [`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251) ([AccretiX#6](https://github.com/TheHPXProject/AccretiX/pull/6)) six questions take 85 to 90 s instead of 173 to 197 s |
| 3 | localities that start, join, leave and are killed, on the card | Done | [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3): 42 of 42 runs right on the card (host and four nodes). Of the 18 HPX problems it found, 15 have fixes merged in HPX master; for three the study names no merged fix (5.2). Open: the same with Tensix cores ([step 7f](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L198)) |
| 4a | the tools’ kernels on the Tensix cores | Done | [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3), [#5](https://github.com/TheHPXProject/AccretiX/pull/5): rod and plate, chosen per call, bit-exact on both sides, 30 of 30 on every node of the card |
| 4b | the model’s matrix products on the Tensix cores | In progress | TT-NN’s matrix product replayed from the nodes, bit-exact. The ggml backend has started on the branch [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix) of llama.cpp. Its only engine so far emulates the card on the host’s CPU, so nothing runs on the card yet; it passes llama.cpp’s operation tests and the HPX engine’s smoke tests with the CPU’s tokens |
| 5 | several kinds of agents | In progress | rod, plate, router and coordinator done ([AccretiX#5](https://github.com/TheHPXProject/AccretiX/pull/5), [#7](https://github.com/TheHPXProject/AccretiX/pull/7)); the N-body agent is missing |
| 6 | a long-running AccretiX behind an MCP server, surviving the loss of any locality | In progress | the hub on a locality of its own and steps through supervision ([AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8)); conversation store and the MCP server are missing, the KV backup has its store ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)) but isn't wired to the model |
| 7 | more cards in one program | Not started | waits for the second card |

“Step N” in the rest of this document refers to the step tables of [chapter 21](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/21-tensix-cores-in-accretix) of the study; “hub step N” refers to the table of hub steps in its [HANDOVER.md](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/HANDOVER.md?plain=1#L129).

## 5. The workstreams in detail

Twelve workstreams, each with what is done, what is missing, where to start, and what it depends on.

### 5.1 The agent system: hub, agents, coordinator, router

**Done**

- [`src/agents/agent.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent.cpp): an agent is a migratable component. One step asks the model, runs the tool, and records where its kernel ran.
- [`src/agents/definition.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp): what makes one kind of agent different from another, its instructions and tools, with versions ([AccretiX#4](https://github.com/TheHPXProject/AccretiX/pull/4)); a base class for all agents.
- [`src/agents/router.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/router.cpp): the model decides which kind of agent gets a question (`--kind=auto`). With reworded tool descriptions, Qwen3-4B routes none of 12 reworded questions wrong (all 12 before).
- [`src/agents/hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp): the hub is a component with [`ask(question, kind, key)`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/hub.hpp#L149) and [`finish()`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/hub.hpp#L160). It takes questions one by one, and answers a question with a known key ([`question_key{owner, name}`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/hub.hpp#L73)) without a second agent, so a coordinator that is lost and continued doesn’t ask twice ([AccretiX#7](https://github.com/TheHPXProject/AccretiX/pull/7)).
- The coordinator: tools [`ask_rod_agent(question)`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/coordinator.cpp#L52), [`ask_plate_agent(question)`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/coordinator.cpp#L63) and [`answer`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/definition.cpp#L45); tools can take texts. [`questions/both.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/both.txt) has twelve questions about a rod and a plate.
- Tests in [`tests/`](https://github.com/TheHPXProject/AccretiX/tree/main/tests): [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/agent_base_test.cpp), [`coordinator`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/coordinator_test.cpp) (with a fake hub), [`definition`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/definition_test.cpp), [`hub`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/hub_test.cpp), and the demo runs ([`demo.*`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/CMakeLists.txt), [`tensix.*`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/tensix/CMakeLists.txt)).

**Merged: [AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8)** (2026-12-23, [`cac9f4c`](https://github.com/TheHPXProject/AccretiX/commit/cac9f4c23497bb0bb372c8040e1ad2e6b0720a55))

- The model, the hub and the references to the agents are managed on locality 0.
- The hub runs on a locality of its own and is started again on another one if that locality is lost. It finds the started localities from any locality.
- The started localities hand out their epochs. Every step of an agent goes through supervision’s [`dispatch_work`](https://docs.hpx.dev/latest/html/components/supervision_dispatch/docs/index.html#_CPPv4I0DpEN3hpx11supervision13dispatch_workEDcRKN3hpx7id_typeENSt8uint64_tEDpRR2Ts) with the epoch of its target, so a step to a lost or fenced locality fails with a lost-locality error instead of hanging, and the hub moves the agent on.
- Steps are awaited with a timeout, so a locality that stops answering without being reported lost doesn’t stall a question.
- Needs HPX master with [hpx#8873](https://github.com/TheHPXProject/hpx/pull/8873) (merged).

**Merged: [AccretiX#9](https://github.com/TheHPXProject/AccretiX/pull/9)** (2026-12-23, [`3a9ff6f`](https://github.com/TheHPXProject/AccretiX/commit/3a9ff6f6f68515a97eca78fec94879aca0c7d588)): the hub’s component storage is created with [`hpx::new_`](https://docs.hpx.dev/latest/html/libs/full/runtime_components/api/new_hpx_new.html) and [`named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194) on locality 0. It is required as soon as AccretiX runs against an HPX with [hpx#8900](https://github.com/TheHPXProject/hpx/pull/8900) (merged 2026-12-22), which makes the old constructor throw. Its CI fails at the moment because the image `ghcr.io/thehpxproject/llama-hpx-engine` has to be rebuilt from current HPX master. The two kill tests that failed locally waited for [hpx#8883](https://github.com/TheHPXProject/hpx/pull/8883), merged 2026-12-22.

**Missing**

- **The hub as an agent** ([step 21a4](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L251)): the hub derives from [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/agent_base.hpp#L110) and can migrate.
- **What an agent is made of** (agreed 2026-12-21, not built): an [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/agent_base.hpp#L110) component with `save` and `stop`; one agent class whose kinds differ only by their definitions; services as classes of their own (the model, the KV backup, the conversation store, the owner of the card).
- **Agents as plugins** (decided 2026-12-22): kinds of agents in plugin libraries, through `hpx::get_plugin_factory` ([hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896), merged 2026-12-23). Merged in [AccretiX#12](https://github.com/TheHPXProject/AccretiX/pull/12) (2026-12-23): the rod, the plate and the coordinator are the plugin library `accretix_heat`, loaded from `lib/hpx` next to the program. A kind with a component of its own (`ACCRETIX_REGISTER_AGENT_COMPONENT`) is not tried yet.
- A generic coordinator (today it knows rod and plate by name), and a router that chooses between implementations of the same problem.
- The hub’s role name `/0/accretix/hub`.
- Stable handles for rebuilt agents (proposed: AGAS names `/0/agents/<n>`).
- `is_started` in [`hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp) assumes every locality but the host was started by the program; mixing started localities with those of `-l 4` breaks it.
- A strict mode for leaving (`--strict-leave`, with an exit code of its own), so the 5 s guard on a locality’s leave can’t hide a hang.

**Where to start:** [`src/agents/hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp) and [`agent.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent.cpp), and the tests [`hub_test.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/hub_test.cpp) and [`coordinator_test.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/coordinator_test.cpp). The scripted model (`--think-us`) makes every run deterministic and needs no GPU or model file.

### 5.2 Localities that come and go

**Done**

- [`src/agents/localities.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/localities.cpp) starts localities while the program runs (`--start-localities`, on this machine or over ssh with `--hosts`) and adds them to HPX’s supervision. It notices when they are gone, lets them leave (`--leave-every`), kills them for tests (`--kill-every`) and replaces them (`--replace-gone`). Agents on a lost locality continue elsewhere from their last step.
- Stage 3 found 18 problems in HPX. Fixes for 15 of them were merged into HPX master between 2026-12-18 and 2026-12-21:
  - [#8714](https://github.com/TheHPXProject/hpx/pull/8714): the default write handler.
  - [#8715](https://github.com/TheHPXProject/hpx/pull/8715): queues with fault tolerance.
  - [#8721](https://github.com/TheHPXProject/hpx/pull/8721), [#8722](https://github.com/TheHPXProject/hpx/pull/8722): [`disconnect`](https://docs.hpx.dev/latest/html/libs/full/init_runtime/api/finalize_hpx_disconnect.html) that didn’t return.
  - [#8723](https://github.com/TheHPXProject/hpx/pull/8723): failure detection.
  - [#8724](https://github.com/TheHPXProject/hpx/pull/8724), [#8727](https://github.com/TheHPXProject/hpx/pull/8727): registry names, discovery.
  - [#8725](https://github.com/TheHPXProject/hpx/pull/8725), [#8728](https://github.com/TheHPXProject/hpx/pull/8728), [#8729](https://github.com/TheHPXProject/hpx/pull/8729): shutdown with killed or left localities.
  - [#8726](https://github.com/TheHPXProject/hpx/pull/8726): losing locality 0.
  - [#8731](https://github.com/TheHPXProject/hpx/pull/8731): migration and lost localities.
  - [#8732](https://github.com/TheHPXProject/hpx/pull/8732): a segfault on disconnect.
  - [#8733](https://github.com/TheHPXProject/hpx/pull/8733): the address to connect back to.
  - [#8745](https://github.com/TheHPXProject/hpx/pull/8745): the id of a launched locality.
  - [#8754](https://github.com/TheHPXProject/hpx/pull/8754): parcels that arrive early.
  - [#8750](https://github.com/TheHPXProject/hpx/pull/8750): the heartbeat of a locality that is still discovering its peers.
  - No merged fix for rows 7, 11 and 18 of [chapter 17’s table](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/17-demonstrator): rows 7 (`completed` passed on to the observers) and 11 (suspicion through `losing_locality`) were done on a local branch, without a pull request; row 18 (`on_migrated` called under an AGAS lock) is to be decided. Row 15 (a failed delivery to an observer fences the sender) was fixed by [#8740](https://github.com/TheHPXProject/hpx/pull/8740) ([AccretiX-study, chapter 03](https://github.com/TheHPXProject/AccretiX-study/tree/main/03-localities)).
- Also merged: [#8873](https://github.com/TheHPXProject/hpx/pull/8873) ([`dispatch_work`](https://docs.hpx.dev/latest/html/components/supervision_dispatch/docs/index.html#_CPPv4I0DpEN3hpx11supervision13dispatch_workEDcRKN3hpx7id_typeENSt8uint64_tEDpRR2Ts) to migratable targets), [#8883](https://github.com/TheHPXProject/hpx/pull/8883), [#8895](https://github.com/TheHPXProject/hpx/pull/8895) (sync launch with an early exit), [#8899](https://github.com/TheHPXProject/hpx/pull/8899) (locality ids never reused).

**Missing**

- **[Hub step 7](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/HANDOVER.md?plain=1#L137):** [`hpx::finalize`](https://docs.hpx.dev/latest/html/libs/full/init_runtime/api/finalize_hpx_finalize.html) ends the started localities: merged in [AccretiX#11](https://github.com/TheHPXProject/AccretiX/pull/11) (2026-12-23). Against HPX master `474bfc52d0` all 31 tests pass, the 9 with started localities in 10 of 10 rounds (medusa09, 2026-12-23). Still to be run on the card.
- **Stage 3 with Tensix cores on the card** ([step 7f](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L198)): kills, parks and moves of agents that hold Tensix cores, and the time to recover.
- **`discovery_lost_locality` in HPX’s CI** ([`supervision_dispatch.discovery_lost_locality`](https://github.com/TheHPXProject/hpx/blob/master/components/supervision_dispatch/tests/unit/discovery_lost_locality.cpp)): the test hangs now and then until the timeout, on all platforms (Windows Release 4 times, Linux Debug 3 times, macOS Debug once, 2026-12-19 to 2026-12-23), always right after `discovery_auto_join`, without a failed check. Separately, in [`test_slow_locality`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/components/supervision_dispatch/tests/unit/discovery_lost_locality.cpp#L129) the join of a live peer took more than 5 s when a slow peer was in the same discovery pass, in the MSVC CI on 2026-12-22, on two unrelated PRs. Neither reproduced on Rostam, also not in CI’s image; [#8919](https://github.com/TheHPXProject/hpx/pull/8919) adds progress lines to the test, so that the next hang names the step that waits ([AccretiX-study, chapter 03](https://github.com/TheHPXProject/AccretiX-study/tree/main/03-localities)).
- **Open supervision PRs in HPX** (milestone 2.2.0) that AccretiX will want: see section 6.
- [`hpx.enable_fault_tolerance`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/core/runtime_configuration/src/runtime_configuration.cpp#L206) has to stay off: with it, messages to an unreachable locality stay queued and supervision doesn’t notice the loss. Whether that can change is open.

### 5.3 Keeping state: conversation store, component storage, KV backup

**Done**

- HPX’s component storage, rewritten for AccretiX ([hpx#8704](https://github.com/TheHPXProject/hpx/pull/8704), merged 2026-12-18): it parks agents that hold references and futures, and a storage is a host of components like a locality.
- Checkpoints of a storage ([hpx#8858](https://github.com/TheHPXProject/hpx/issues/8858), through [#8861](https://github.com/TheHPXProject/hpx/pull/8861) and [#8874](https://github.com/TheHPXProject/hpx/pull/8874), merged): save and restore, also into a new process and from another locality; the storage itself can migrate.
- The hub keeps a copy of each agent’s conversation and re-creates a lost agent from it (`--lose-every` tests this).

**Missing**

- **The conversation store** ([step 21a3](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L250)): the conversations on another locality than the hub’s, so that a new hub, or a new AccretiX instance started by the MCP server, continues the open questions.
- **The KV backup** ([steps 14](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L233) and [15](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L234), decided 2026-12-21): the KV store, a component on the host that keeps the parts of the model’s KV cache for every conversation from its first turn, as the target when a cache is evicted and as the backup when the model’s locality is lost; then a test that kills the model’s locality with and without it. The design is in [AccretiX-study, chapter 04](https://github.com/TheHPXProject/AccretiX-study/tree/main/04-state#the-kv-store-design-2026-12-24).
  - Done, in `hpx-engine` of llama.cpp (2026-12-24):
    - [RohanOnKeys/](https://github.com/RohanOnKeys/InferX)[InferX](https://github.com/RohanOnKeys/InferX)’s range export and import of sessions ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7)), also with the Tensix backend;
    - a part after every step to `library_options::part_sink` ([llama.cpp#8](https://github.com/TheHPXProject/llama.cpp/pull/8));
    - `session_part_head`, for cutting a session back ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9)).
  - Done in AccretiX ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)): `session_parts_store` and the migratable `kv_store` component around it, with actions.
    - A part from the session’s end is appended. One from inside it, whose prefix hash matches, cuts the session back first, so a trimmed history fits. One from 0 starts the session over. Anything else is refused and the engine sends the session again from 0.
    - The store is built with `ACCRETIX_WITH_LLAMA`, with no option of its own; using it will be a run-time switch, off by default and refused without `--model-sessions` (decided 2026-12-24).
  - Missing:
    - the model sending to the store (the switch, `part_sink` set to `add_part`);
    - owner epochs, so the store tells a trim or restart from a stale retry, and `erase` fences the writers;
    - the restore path (`parts`, then `engine::import_parts`);
    - checkpoints of the store;
    - measurements with AccretiX’s workload, then step 15.
  - Measured with InferX’s approach:
    - resuming takes 0.04 of the recomputation (1.4 s against 39.2 s);
    - about 144 KiB per token, so a turn of 80 tokens is 12 MB and pauses decoding for 3 to 5 ms;
    - the card’s link to the host (46 MB/s) is enough for about 310 tokens/s.

    Over TCP between a node and the host, a restore of 750 to 1300 tokens would take 2.4 to 4.2 s, which makes the case for a parcelport between host and card without the TCP stack ([hpx-tenstorrent-p150a, chapter 23](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/23-host-parcelport-over-pcie#why-now-the-kv-store-2026-12-24)).
- [RohanOnKeys/](https://github.com/RohanOnKeys/InferX)[InferX](https://github.com/RohanOnKeys/InferX) has the same license as HPX, so its code can be reused, as llama.cpp#7 does.
- In HPX, open: untyped re-creation of stored components ([hpx#8902](https://github.com/TheHPXProject/hpx/pull/8902)), explicit locality names in checkpoints ([hpx#8887](https://github.com/TheHPXProject/hpx/pull/8887)), asking the storage whether its answer was lost ([hpx#8869](https://github.com/TheHPXProject/hpx/pull/8869)). Known issues: [#8864](https://github.com/TheHPXProject/hpx/issues/8864) (a component in two places after a migration into a storage), [#8876](https://github.com/TheHPXProject/hpx/issues/8876), [#8889](https://github.com/TheHPXProject/hpx/issues/8889).

### 5.4 The MCP server

Nothing is built yet; the maintainer called it “very important” (2026-12-21).

| step | what | state |
| --- | --- | --- |
| [21a](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L248) | a long-running AccretiX that takes questions one by one | the hub does it ([AccretiX#7](https://github.com/TheHPXProject/AccretiX/pull/7), [#8](https://github.com/TheHPXProject/AccretiX/pull/8)) |
| [21b](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L252) | an MCP server over stdio | missing. Library decided: [mcp-cpp-sdk](https://github.com/yurirocha15/mcp-cpp-sdk) 0.5.0 (Apache-2.0); MCP version 2026-07-28 |
| [21c](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L253) | MCP over HTTP, then HTTPS with authentication | missing |
| [21d](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L254) | the server restarts AccretiX when locality 0 is lost, and starts further instances, on further cards | missing; needs the conversation store and the KV backup |

Agreed already: the server runs outside AccretiX, so it stays reachable when AccretiX fails. The agents describe their own tools in MCP’s form, so a tool written for one agent can also be offered to the outside.

**Where to start:** [step 21b](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L252) is self-contained. It is a small program that speaks MCP over stdio and forwards each question to the hub’s [`ask`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/hub.hpp#L149), and it can be developed on a laptop with the scripted model.

### 5.5 The language model

**Done**

- [`src/model/model.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/model/model.cpp): the model as a component with a limited number of places (`--places`), either the scripted replacement or a language model.
- [`src/model/language_model.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/model/language_model.cpp): a model in the HPX engine of llama.cpp. The conversation becomes a chat with the tools, the reply a tool call; agents wait on a future without holding a core.
- llama.cpp’s compute threads are HPX threads ([`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251), [llama.cpp#1](https://github.com/TheHPXProject/llama.cpp/pull/1), merged into the branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) as [`b0a8e947af`](https://github.com/TheHPXProject/llama.cpp/commit/b0a8e947af07ca1941de40d99b4228e7a76e1693)). Alone they are as fast as OpenMP (226 and 44.3 against 228 and 43.4 tokens/s); inside AccretiX they halve the time. The yield to HPX after each graph node, which the heartbeat on the nodes needs, followed in [llama.cpp#3](https://github.com/TheHPXProject/llama.cpp/pull/3) (branch `ggml-hpx-node-yield`); `hpx-engine` is now at [`e22f268b0e`](https://github.com/TheHPXProject/llama.cpp/commit/e22f268b0edf1edcdfda3617d6a50f1db0780c5b).
- **Sessions:** the engine keeps the cache of each agent’s conversation between its steps, and a step prefills only what is new (`--model-sessions`, on by default). The history is written so that each prompt continues the previous prompt and its reply exactly: each reply begins with the whole generation prompt, and keeps the model’s own text. With 16 places for 16 agents, `heat.txt` takes 239 s instead of 503 s and `mixed.txt` 442 s instead of 593 s, all answers right; with 8 places, 480 s instead of 494 s ([AccretiX-study, chapter 06](https://github.com/TheHPXProject/AccretiX-study/tree/main/06-language-model#sessions-of-the-engine-in-accretix-2026-12-23)). With fewer places than agents, the engine has a sequence beyond the places for each agent beyond them, which only keeps its cache (`--model-kept`): with 8 places for 16 agents `heat.txt` takes 256 s instead of 390 s, with 4 places 287 s ([chapter 06](https://github.com/TheHPXProject/AccretiX-study/tree/main/06-language-model#more-conversations-than-places-kept-sequences-2026-12-23)). Next for the caches: copies to the host (`llama_state_seq_get_data`/`set_data`) when there are more conversations than memory for sequences, and the session backup.
- On the X280 cores of one node (Qwen3-4B Q4\_K\_M): 0.48 tokens/s generating, 1.04 reading the prompt, limited by memory (about 1.2 GB/s per node). Too slow for the demonstrator, so the matrix products go to the Tensix cores (5.6).

**Missing**

- A pull request of [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) to wherever the maintainer wants it, upstream llama.cpp or a fork.
- The engine on llama.cpp’s new batch interface ([`llama_batch_ext`](https://github.com/TheHPXProject/llama.cpp/blob/hpx-engine/include/llama.h)).
- The model in CI: it needs a self-hosted runner with the model file.
- **Sessions with fewer places than agents:** a kept cache holds a place until another request takes it, so with half as many places as agents the agents’ caches evict each other and little is saved. Open: an engine that keeps caches beyond its places (the host’s memory, or the KV backup of 5.3), and the engine’s earlier experiments on residency, occupancy, prefill budgets and responsiveness, measured again with `GGML_HPX` and AccretiX’s workload ([AccretiX-study, chapter 06](https://github.com/TheHPXProject/AccretiX-study/tree/main/06-language-model#earlier-experiments-of-the-engine-byekrangllamacpp-2026-04-to-2026-06)).
- **KV snapshots and trimming:** with exact continuations a session only grows; a trimmed prefix (after a reply with several calls, of which only the first runs) shrinks it first. Solved for the KV backup (5.3): the engine’s next part then starts at the kept prefix, and the store cuts the session back there before it appends ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9), [AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)); all 24 trims seen in AccretiX’s runs stay within the last part ([AccretiX-study, chapter 06](https://github.com/TheHPXProject/AccretiX-study/tree/main/06-language-model)).
- Model quality: Qwen3-1.7B gets 22 of 30. The models write differences as arithmetic in an argument (`{"value": 64.47 - 35.52}`), which the demonstrator evaluates for one operator; with the chat template’s grammar they can’t, and lose those questions.
- The model on a node of the card, against 0.48 tokens/s ([step 13](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L232)), and its locality killed ([step 15](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L234)).

### 5.6 The model’s matrix products on the Tensix cores

The way chosen: tt-metal runs on a node of the card, and HPX there launches kernels that were compiled on the host. Concretely, tt-metal records command lists, and the library [`tt_metal_replay`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1/tt_metal/replay) in the [tt-metal fork](https://github.com/TheHPXProject/tt-metal) (branch [`hpx/v0.85.0-rc1`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1)) replays them on the card. HPX’s [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) provides its device memory access over the network-on-chip ([hpx-blackhole-modules#13](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/13), merged).

**Done**

- A Tensix backend in llama.cpp, branch [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix), no pull request yet. llama.cpp hands every operation of a Qwen3 step to it, as to a GPU: 2 graph splits per step, the KV cache on the device. The only engine so far emulates the card on the host’s CPU. Nothing runs on the card yet, and AccretiX hasn’t been run with it. It passes llama.cpp’s `test-backend-ops` against the CPU, and Qwen3-0.6B gives the CPU’s tokens. The HPX engine’s smoke tests give the same results with and without the backend. AccretiX’s model component needs no change: llama.cpp puts every layer on the backend by default.
- TT-NN’s [`MatmulMultiCoreProgramFactory`](https://github.com/TheHPXProject/tt-metal/blob/a75cf7f58848b1345a3569ca3d998478f754ca38/ttnn/cpp/ttnn/operations/matmul/device/factory/matmul_multicore_program_factory.hpp#L13) replayed from the nodes, bit-exact with tt-metal’s host replay. 1x80 by 80x80 tiles on 80 cores, one layer of Qwen3-4B, take 131 µs per replay (125 µs queued; the host takes 140 to 162 µs). About 6 µs replay overhead from a node, about 209 GB/s from four DRAM channels.
- Small replays: 10.9 µs for 1 tile on 1 core, 16.7 µs for 1 tile on each of 110 cores.
- [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) kernels on the 7 cores (14,4) to (14,10) run undisturbed beside a replay on an 11x10 grid of 110 cores.

**Missing** ([steps 9](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L228) to [15](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L234))

| step | what |
| --- | --- |
| [9](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L228) (drafted) | a design note on Qwen3-4B’s matrix products: multicast, 32-bit accumulation (bf16 accumulation gave 4% error over 80 tiles), block formats; the model’s share of cores, shapes, firmware reload |
| [10](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L229) | recordings at build time for the share’s grid |
| [11](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L230) | the model’s share in the pool of Tensix cores, reset after a death |
| [12](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L231) (started) | the ggml backend in llama.cpp’s [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine): buffers in card memory, the weight layout, whole graph splits; it has to take [`FLASH_ATTN_EXT`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/include/ggml.h#L402). Started on [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix), with an engine that emulates the card on the host’s CPU and takes every operation of a Qwen3 step, `FLASH_ATTN_EXT` included. Next is the replay engine behind the same interface |
| [13](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L232) | the model component on a node, against 0.48 tokens/s |
| [14](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L233), [15](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L234) | the KV backup, and killing the model’s locality (5.3). Started: the engine’s parts (llama.cpp#7 to #9), the store component ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)) |

Also open: opening the device from the card (today the host opens it and hands the queue over); checking that tt-metal on riscv64 and on x86 compute the same cache keys; a UMD transport for the L2CPU windows, as a contribution to tt-umd; tt-metal in CI with a nightly job. Kernels from [tt-llama.cpp](https://github.com/tenstorrent/tt-llama.cpp) (MIT) can be taken over, but its backend drives the card from the host and doesn’t fit as it is.

### 5.7 The tools’ kernels on the Tensix cores

**Done** ([steps 0](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L176) to [7e](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L197), all merged)

- A pool of Tensix cores per locality. An agent takes a core with its first call and gives it back when it moves, is parked or ends. Each core is locked with a file (`flock`), which Linux releases when a locality is killed.
- [`choosing_executor`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/tensix/choosing_executor.hpp#L120) (AccretiX): each call runs where it was faster so far, on an X280 or a Tensix core, and on the CPUs when no core is free. Usage is counted per agent and moves with it.
- The rod in `float` with one source for both sides: 900 calls over 45 rods gave identical bits.
- Kernels are listed with [`HPX_TENSIX_KERNELS`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/kernel/kernel_list.hpp#L261) and compiled into a program for the Tensix cores. The build for the nodes takes the program of an x86 build (sfpi exists only for x86\_64), checked by digest ([modules#4](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/4), [#7](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/7), [#8](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/8)).
- 30 cores per node, one window per core ([modules#11](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/11)); `--tensix-node=auto`.
- On the card (2026-12-20): 30 of 30 answers on every node, also with two programs on one node and four programs on four nodes. For the rod, a Tensix core is 1.5 to 3.4 times slower than an X280 core (it uses only its scalar processor), so a gain needs several cores per rod or their vector unit (5.8).

**Missing**

- [Step 7f](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L198): stage 3 on the card with Tensix cores.
- An executor that learns ([steps 22a](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L256) to [22c](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L258)): predict sizes, limit trial calls, keep what it learned between runs.
- The rod and plate kernels on the vector unit, through the datapar backend instead of the scalar processor.

### 5.8 The datapar backend for the Tensix cores

HPX’s parallel algorithms with [`par_simd.on`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/core/executors/include/hpx/executors/datapar/execution_policy.hpp#L400)`(`[`tensix_executor`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/tensix_executor.hpp#L202)`)` and [`par.on`](https://docs.hpx.dev/latest/html/libs/core/executors/api/execution_policy_hpx_execution_par.html)`(`[`tensix_executor`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/tensix_executor.hpp#L202)`)` run their chunks on Tensix cores, on 32x32 tiles in the vector unit ([chapter 22](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/22-tensix-datapar-backend)).

**Done:** [for\_each](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_for_each_hpx_for_each.html), [transform](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_transform_hpx_transform.html), [reduce](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_reduce_hpx_reduce.html), [transform\_reduce](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_transform_reduce_hpx_transform_reduce.html), [count](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_count_hpx_count.html), [count\_if](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_count_hpx_count_if.html), [copy](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_copy_hpx_copy.html), [fill](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_fill_hpx_fill.html) and the [replace](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_replace_hpx_replace.html) family, in ttsim and on the card with 1 to 30 cores on all four nodes (modules [#12](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/12) to [#27](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/27) and [#30](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/30); HPX [#8828](https://github.com/TheHPXProject/hpx/pull/8828), [#8884](https://github.com/TheHPXProject/hpx/pull/8884), [#8890](https://github.com/TheHPXProject/hpx/pull/8890), [#8894](https://github.com/TheHPXProject/hpx/pull/8894)). On the card: copy 169 GB/s on 8 cores, transform 84 GB/s on 16, with the data already in L1. The kernels run in CI with tt-llk’s harness under ttsim.

**Open pull requests**

| PR | what | state |
| --- | --- | --- |
| [#31](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/31) | the last, partial tile of a range as one more tile, in every algorithm (reduce from 16,542 to 467 cycles) | ready for review, CI green |
| [#28](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/28) | the commands for several cores arrive with one wait | draft; slower on the card than expected |
| [#29](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/29) | several workers poll the cores at the same time (on #28) | draft; needs the card |
| [#32](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/32) | `hpx_tune --tensix`: measures the cost of one more Tensix core | draft; needs the card |
| [#33](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/33) | completion reports into the node’s memory (30 cores read in 124 ns instead of about 12 µs) | draft; needs the card |

**Missing**

- [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html): HPX hands them to the executor as lambdas; named chunk functions in HPX are the maintainer’s decision.
- Data outside L1 (staging from DRAM, phase 6, not started).
- Fusion of several loops, and element types besides `float`.
- Registering `tensix` as a device kind with HPX’s executor-kind defaults (possible since [hpx#8894](https://github.com/TheHPXProject/hpx/pull/8894)): merged in [hpx-blackhole-modules#35](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/35) (2026-12-23).
- Starting the cores in parallel: about 3 µs per core one after the other today, so more than 8 cores lose on small sizes.

### 5.9 Simulations: rod, plate, and the missing third one

- **Rod** ([`src/tools/simulation.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/tools/simulation.hpp)): 21 points, 2000 steps, 30 questions in [`questions/heat.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/heat.txt) (read, difference, when).
- **Plate** ([`src/tools/plate.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/tools/plate.hpp)): up to 128x128 points, 10000 steps, 24 questions in [`questions/plate.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/plate.txt); Qwen3-4B answers 24 of 24.
- **Mixed and both:** [`questions/mixed.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/mixed.txt) tests routing, [`questions/both.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/both.txt) the coordinator.
- **Missing: bodies under gravity** ([step 20](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L246), “later”): an N-body agent with the fast multipole method written as a stencil. Separately, the study’s [chapter 14](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/tree/main/14-n-body-plan) plans Barnes-Hut with about 500M bodies (tree on the X280 cores, forces on the Tensix vector units); only its first step, tests of the vector unit, is done.

A new kind of agent is a well-contained contribution: a kernel, its tools, a definition, questions with computed answers, and tests.

### 5.10 Communication: the network-on-chip parcelport, host and card

**Done**

- [`parcelport_blackhole`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/full/parcelport_blackhole) ([modules#1](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/1)) carries messages between the nodes through a reserved 16 MB block per node, written over the network-on-chip. An empty remote call takes 80 to 104 µs against 486 µs over TCP; 2.1 to 2.4 Gbit/s against 0.3; the stencil runs 4 times faster. A 50-minute run with 4.8M calls was correct.
- Host and card are one HPX program over TCP. The host is in the nodes’ network through tt-bh-linux’s virtio network and a TAP device: a call between host and card takes about 0.4 ms, 46 MB/s from node to host, 136 MB/s back.

**Missing or open**

- **A parcelport between host and card over PCIe** doesn’t exist; host and card talk over TCP.
- [modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34) (draft) has all nodes reach the blocks through their uncached aliases, so the blocks aren’t accessed both cached and uncached, which the L2CPU documentation advises against.
- **Caution:** the card runs started on 2026-12-22 began with #34, and the card machine went down during them. What is known: it froze a few seconds into a check of remote calls between two nodes with #34 (first with the uncached setting off, then on), and left no log line, neither on the host nor on the nodes; a node's console, which reaches the host through the card, read zeros at that moment. So the card most likely stopped answering the host over PCIe; which half of the check caused it is not known. Until it is, the uncached setting must not be used on the card. The machine now reboots itself after such a hang (a hardware watchdog), and runs on the card go one small step at a time. The step-by-step plan to find out is in coordination entries 139 and 140 of [chapter 22](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/main/22-tensix-datapar-backend/coordination.md).
- Faster remote calls: most of the 80 to 104 µs is HPX overhead (finding the destination costs 16 µs).
- Why posted writes on a fixed channel can hang a node, and why HPX can hang if the parcelport fails to start.

### 5.11 The card platform

**Done:** Linux (tt-bh-linux, Debian 13) on all four nodes; the host in their network; HPX cross-compiled for riscv64 (GCC 14.2 with a sysroot from a node) and built natively on Rostam’s RISC-V nodes; the [`bh_nodes`](https://github.com/TheHPXProject/blackhole-card-setup/blob/main/driver/bh_nodes.c) kernel module, so programs on the nodes need no root for the parcelport; HPX’s RVV datapar backend, up to 29 times faster than scalar code. The setup is in [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup).

**Open:** proposing the tt-bh-linux patches upstream; cache sizes in the device tree; trying newer firmware; longer runs; the unit tests of the algorithms and distributed modules on the card. Programs that use the Tensix cores through `/dev/mem` still run as root.

### 5.12 More cards

This waits for the second card (maintainer, 2026-12-22). Planned is a second path in the parcelport over tt-metal’s Ethernet fabric between cards. Checks come first: write order across the link, whether the X280 nodes reach the Ethernet cores, whether the fabric firmware coexists with Linux and the Tensix work, and speed.

Single-card assumptions to remove: [`card_node()`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/device_memory.hpp#L141) returns 0 to 3, AccretiX’s `--tensix-node`, and the card tools reset only `/dev/tenstorrent/0`. Two cards didn’t boot in the one PC tried so far.

## 6. Open HPX pull requests that AccretiX needs or uses

Two are on the 2.1.0 milestone; the rest wait for 2.2.0. [#8901](https://github.com/TheHPXProject/hpx/pull/8901) (a message lost to a killed locality reported to its write handlers) was merged on 2026-12-23.

| PR | what | milestone |
| --- | --- | --- |
| [#8887](https://github.com/TheHPXProject/hpx/pull/8887) | explicit locality names (`hpx.locality_name`), checkpoints that refer to localities by name | 2.1.0 |
| [#8902](https://github.com/TheHPXProject/hpx/pull/8902) | re-create stored components without knowing their type | 2.1.0 |
| [#8869](https://github.com/TheHPXProject/hpx/pull/8869) | component storage: ask the storage if its answer was lost | 2.2.0 |
| [#8853](https://github.com/TheHPXProject/hpx/pull/8853) | delete pending [`named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194) objects when an owner is lost | 2.2.0 |
| [#8843](https://github.com/TheHPXProject/hpx/pull/8843) | return replenished credits when an AGAS name is unbound during a split | 2.2.0 |
| [#8830](https://github.com/TheHPXProject/hpx/pull/8830), [#8791](https://github.com/TheHPXProject/hpx/pull/8791), [#8789](https://github.com/TheHPXProject/hpx/pull/8789) | supervision: the seeded started event, observers before a peer restart, peer state until its last registry leaves | 2.2.0 |
| [#8765](https://github.com/TheHPXProject/hpx/pull/8765), [#8764](https://github.com/TheHPXProject/hpx/pull/8764) | abandon only calls before a peer fence; bounded termination probes | 2.2.0 |
| [#8769](https://github.com/TheHPXProject/hpx/pull/8769), [#8771](https://github.com/TheHPXProject/hpx/pull/8771), [#8767](https://github.com/TheHPXProject/hpx/pull/8767) | TCP: asynchronous connects, bounded flush at shutdown and with a frozen peer | 2.2.0 |
| [#8786](https://github.com/TheHPXProject/hpx/pull/8786) | cancel a pending AGAS symbol namespace subscription | 2.2.0 |

Open follow-up issues from stage 3, all 2.2.0: [#8762](https://github.com/TheHPXProject/hpx/issues/8762), [#8763](https://github.com/TheHPXProject/hpx/issues/8763), [#8772](https://github.com/TheHPXProject/hpx/issues/8772), [#8775](https://github.com/TheHPXProject/hpx/issues/8775) to [#8782](https://github.com/TheHPXProject/hpx/issues/8782), [#8784](https://github.com/TheHPXProject/hpx/issues/8784) and [#8785](https://github.com/TheHPXProject/hpx/issues/8785). [#8761](https://github.com/TheHPXProject/hpx/issues/8761) is closed; [#8783](https://github.com/TheHPXProject/hpx/pull/8783) is a pull request, merged.

## 7. Getting started

Most of AccretiX can be developed and tested without a card.

1. **Without a card or a model:** build HPX master with [`HPX_WITH_DISTRIBUTED_RUNTIME`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_DISTRIBUTED_RUNTIME-BOOL), [`HPX_WITH_NETWORKING`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_NETWORKING-BOOL), [`HPX_WITH_PARCELPORT_TCP`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_PARCELPORT_TCP-BOOL), [`HPX_WITH_SUPERVISION`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_SUPERVISION-BOOL), [`HPX_WITH_FAULT_TOLERANCE`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_FAULT_TOLERANCE-BOOL) and [`HPX_WITH_FORCE_DISCONNECT`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_FORCE_DISCONNECT-BOOL) on, and [`HPX_WITH_VERIFY_LOCKS_BACKTRACE`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_VERIFY_LOCKS_BACKTRACE-BOOL) off. Then build AccretiX with `-DHPX_DIR=...` and run `ctest`. The scripted model answers deterministically, and every test checks that all answers are right.
2. **With a model:** add `-DACCRETIX_WITH_LLAMA=ON -DLLAMA_CPP_DIR=<llama.cpp, branch hpx-engine>`, and get Qwen3-4B Q8\_0 from Hugging Face (see the [README](https://github.com/TheHPXProject/AccretiX#with-a-language-model)).
3. **With simulated Tensix cores:** build HPX with the modules of hpx-blackhole-modules (`-DHPX_WITH_EXTERNAL_MODULES=<modules> -DHPX_WITH_TENSIX=ON`), sfpi 8.6.0 and ttsim 1.19.0, and AccretiX with `-DACCRETIX_WITH_TENSIX=ON`. The CI image `ghcr.io/thehpxproject/hpx-tensix` has all of it.
4. **On the card:** see [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup) and the README’s sections “Localities that come and go” and “On Tensix cores”. Runs on the shared card are agreed with the maintainer first.

Good first contributions, roughly by size:

- The hang and the delay of `discovery_lost_locality` in HPX’s CI (5.2).
- The MCP server over stdio ([step 21b](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L252), 5.4).
- The conversation store ([step 21a3](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L250), 5.3).
- A new kind of agent: the N-body agent, or one for a simulation of your own (5.9).
- [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html) on the Tensix cores, once the named chunk functions are decided (5.8).
- The design note on Qwen3-4B’s matrix products ([step 9](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/21-tensix-cores-in-accretix/README.md?plain=1#L228), 5.6), which needs knowledge of tt-metal and TT-NN.

## 8. Rules for contributions

- Every component follows the rules of section 2: ids on locality 0, migration support.
- New files carry `Copyright (c) 2026 TheHPXProject` and an SPDX header (BSL-1.0). CI checks REUSE compliance, clang-format and cmake-format.
- Each piece of work is a branch and a pull request. Changes HPX needs go to HPX as pull requests of their own, with a test.
- Tests that use the scripted model must give the same answers in every run, also with agents moved, parked and lost.
- Measurements and decisions go into the study, with the scripts that produced them.

## 9. What is not on GitHub

The card machine was back on 2026-12-23 at 08:18 and went down again at 11:20; it is down at this update. What was only on it:

- The AccretiX branch `agent-plugins` (the plugin library `accretix_heat`): rebased onto `main` and merged as [AccretiX#12](https://github.com/TheHPXProject/AccretiX/pull/12) (2026-12-23), on [hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896) (merged 2026-12-23).
- The results of the card runs started on 2026-12-22: lost, or rather never made. The machine went down during the check before the first round (5.10), so the runs themselves (the parcelport through the uncached aliases, completion reports, timing, the tuner) never ran and have to be redone. The check left no logs.
- Local builds, run directories, and local branches that were backups, integration-only merges or prototypes: kept in a backup off the machine, not on GitHub; nothing in them is needed to continue. A WIP prototype of the replay in hpx-blackhole-modules (before the split of the module) is among them.
- Not lost: the hub’s rework for stage 3, listed in the study’s [HANDOVER.md](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/main/HANDOVER.md#the-hub-of-the-demonstrator-on-these-changes) (section “The hub of the demonstrator on these changes”), not in chapter 17. [Steps 1](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/HANDOVER.md?plain=1#L131) to [6](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/HANDOVER.md?plain=1#L136) ([`5ce8b21`](https://github.com/TheHPXProject/AccretiX/commit/5ce8b217ac0dde673eb6abf9a58fd8dc01523fc7) to [`9a94c8a`](https://github.com/TheHPXProject/AccretiX/commit/9a94c8aae9b14206fb28639589a08eba968a076a)) and [step 9](https://github.com/TheHPXProject/hpx-tenstorrent-p150a/blob/63da798375c8c90950faef888363ef584318b4e0/HANDOVER.md?plain=1#L139) ([`bf746ef`](https://github.com/TheHPXProject/AccretiX/commit/bf746eff912ad98c613300bf5fb6bde55ee681b3), branch [`stage-3-join-leave`](https://github.com/TheHPXProject/AccretiX/tree/stage-3-join-leave), merged through [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3)) are all in AccretiX’s `main`.

## 10. Open decisions

These are the maintainer’s to decide, collected from the study:

- Where [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) goes as a pull request: upstream llama.cpp or a fork.
- Named chunk functions in HPX’s algorithms, so that [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html) can run on the Tensix cores.
- Whether the parcelport moves to the uncached aliases, after the card runs and after the cause of the crash is known.
- Who owns the model if any locality may end, and whether migration between x86-64 and RISC-V is to be supported.
- Why HPX keeps the AGAS cache off for migratable components (since [`51b99b31f9`](https://github.com/TheHPXProject/hpx/commit/51b99b31f9c86e566ee83555cfbf95cb3e00e302), 2016), and whether that can change.
- The order of the next large steps: the model on the Tensix cores, the MCP server with its state stores, or the N-body agent.
