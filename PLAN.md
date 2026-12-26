<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# AccretiX: the plan, where it stands, and what is missing

This is a living document. Whoever changes the state it describes (a step done, a pull request merged, a decision made) updates it in the same pull request. Last updated 2026-12-26.

AccretiX has its core working: agents answer questions about two simulations on the host (the rod also on the card's four RISC-V nodes), survive localities that join, leave and are killed, and run their kernels on Tensix cores. Missing are the language model on the Tensix cores, the conversation store and the KV backup's checkpoints, the MCP server, a third simulation and more cards. This document is for people who want to contribute: what AccretiX is meant to become, what works, what is missing, and where each missing piece starts.

The machine with the Blackhole card was down from 2026-12-22 20:29 to 2026-12-23 08:18, and again from 10:14 that day until the evening; what was only on it is accounted for in section 9. The state here is rebuilt from GitHub (the pull requests of [AccretiX](https://github.com/TheHPXProject/AccretiX), [hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) and [HPX](https://github.com/TheHPXProject/hpx)). Open work is tracked as [issues](https://github.com/TheHPXProject/AccretiX/issues); designs and measurements that the plan depends on are in [docs/](docs/).

## 1. What AccretiX is

AccretiX is a team of AI agents that answer questions about physics simulations, written with HPX and run across an x86 host and a Tenstorrent Blackhole p150a card. The card carries 16 SiFive X280 RISC-V cores, grouped as four Linux nodes of four cores, next to 120 Tensix cores. Each node runs an HPX locality, and so does the host: host and card form one HPX program.

An agent works in a loop:

1. It asks the language model what to do next.
2. The model picks a tool, for instance [`run_simulation`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/rod.cpp#L114), [`read_value`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/rod.cpp#L122), [`find_step`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/rod.cpp#L129) or [`answer`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/definition.cpp#L45).
3. The agent runs the tool, adds the result to its conversation, and goes back to step 1.
4. When the model calls `answer`, the agent reports the result.

Each simulation has a specialist agent with its own instructions and tools. The model decides which specialist a question needs (the router). A coordinator splits a question that needs several of them and combines their answers.

The right answers can be computed directly. A run in which agents are moved, parked or lost, or in which localities join, leave or are killed, has to give the same answers as an undisturbed run, and the tests check exactly that. So AccretiX tests HPX's resilience and elasticity as much as it demonstrates the card.

The goals, in the order they matter:

- **Agents on the card itself.** The X280 cores run the agents, their tools and the scheduling of the Tensix cores, without a round trip to the host for every decision.
- **Resilience.** Nodes join, leave and fail while questions are answered, and no question is lost. Even the loss of the main locality is survived: an MCP server outside AccretiX starts a new instance, which continues from the saved conversations and the backup of the model's sessions.
- **The Tensix cores for the arithmetic.** First the simulations' kernels, then the language model's matrix products.
- **Open to any program.** AccretiX is offered as an MCP server, so any application that speaks the Model Context Protocol can ask it questions.

## 2. The structure

The target is one HPX program over the x86 host and the card's four RISC-V nodes, each part a component that runs where it fits best.

![One HPX program spans the x86 host and the RISC-V cluster on the card](docs/accretix-architecture.svg)

The MCP server, the card-to-card link and more cards are planned, not built. The model sends its KV cache to the KV store behind `--model-kv-store` (5.3), and the model of a hub that replaces a lost one imports the conversations from it. With `--model-kv-unified` all conversations share one cache, and with `--model-kv-store` those the engine evicts for room go to the store and come back from it at their next turn. Host and card can talk over PCIe through the blackhole parcelport since [hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40) (2026-12-25), and a real application (HPX's `1d_stencil_8`) runs over it on the host and all four nodes, twice as fast as over TCP; but AccretiX's runs still use TCP, through the card's virtual network, between host and nodes and among the nodes. The network-on-chip parcelport (5.10) takes localities that come and go since 2026-12-25, so far on files on one machine and not yet merged ([hpx#8996](https://github.com/TheHPXProject/hpx/pull/8996), [hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42)); on the card it hasn't run yet.

| part | what it does | where it runs | state |
| --- | --- | --- | --- |
| specialist agents and their coordinator | answer the questions, each with its own instructions and tools | host and RISC-V nodes; they migrate between localities (between host and card not tried yet) | rod, plate and coordinator work; a third simulation is missing |
| hub | takes questions, creates agents, places them, keeps their conversations, re-creates lost ones | its own locality, restarted elsewhere if lost | works; on a locality of its own in [AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8) |
| language model | serves all agents in one batch, in the HPX engine of llama.cpp | host today; the card later, with its matrix products on Tensix cores | works on the host; too slow on the X280 cores (0.48 tokens/s) |
| simulation kernels | the arithmetic of the tools | X280 or Tensix cores, chosen per call | rod and plate work on the host and on simulated Tensix cores; on the card the rod, the plate not yet |
| session backup (KV store) | keeps a copy of the model's KV cache, so sessions resume without recomputation | host | the store component ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)), used by the model behind `--model-kv-store` ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)), and as the target of conversations evicted from a shared cache ([AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)) |
| conversation store | keeps every conversation on another locality, so work resumes after any failure | host | missing (the hub keeps them today) |
| MCP server | takes questions from other programs, starts AccretiX instances, replaces a failed one | host, outside AccretiX | missing |

Rules that hold for every component:

- **All components are managed on locality 0 (running on the x86 host).** Every component is created with [`hpx::new_<T>`](https://docs.hpx.dev/latest/html/libs/full/runtime_components/api/new_hpx_new.html)`(`[`hpx::named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194)` (where,  `[`hpx::find_root_locality()`](https://docs.hpx.dev/latest/html/libs/full/runtime_distributed/api/find_all_localities_hpx_find_root_locality.html)`))` and derives from [`hpx::components::migration_support<...>`](https://docs.hpx.dev/latest/html/libs/full/components_base/api/migration_support.html), so its id outlives the locality it lives on. No AGAS names for the hub: a new hub takes over the old id from stored state.
- **An agent is a migratable component; a locality is a place where agents live.** The host creates agents, so the host manages their names, and migrates them.
- **Localities on the card are fully dynamic.** None has to exist when the host starts. They are launched over ssh (HPX's [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html)) and watched by HPX's supervision.
- **The card decides about the Tensix kernels, not the host.** No AI kernels are written here; Tenstorrent's kernels are reused, with as little of our own as possible.
- **Linux stays on the X280 cores.**

## 3. The repositories

AccretiX itself is one repository; most of what it stands on lives in seven others.

| repository | what is in it |
| --- | --- |
| [TheHPXProject/AccretiX](https://github.com/TheHPXProject/AccretiX) | the demonstrator: hub, agents (their kinds as plugin libraries), tools, model component, the KV store, the rod and plate kernels, tests, CI |
| [TheHPXProject/hpx](https://github.com/TheHPXProject/hpx) | HPX: supervision, component storage, migration, [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html), parcelports, the datapar algorithms |
| [TheHPXProject/hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) | external HPX modules for the card: [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) (the Tensix cores), [`tensix_execution`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/tensix_execution) and [`tensix_algorithms`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/tensix_algorithms) (datapar on the Tensix cores), [`parcelport_blackhole`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/full/parcelport_blackhole) (a parcelport over the card's network-on-chip, and between host and card over PCIe) |
| [TheHPXProject/llama.cpp](https://github.com/TheHPXProject/llama.cpp), branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) | llama.cpp with the HPX continuous-batching engine and [`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251) (llama.cpp's compute threads as HPX threads), the session parts and evictions for the KV store; branch [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix): a ggml backend for the Tensix cores, so far emulated on the host |
| [TheHPXProject/tt-metal](https://github.com/TheHPXProject/tt-metal), branch [`hpx/v0.85.0-rc1`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1) | tt-metal with the export of command lists and the replay library [`tt_metal_replay`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1/tt_metal/replay) |
| [TheHPXProject/blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup) | what the card needs: Linux on the four nodes, the host in their network, the [`bh_nodes`](https://github.com/TheHPXProject/blackhole-card-setup/blob/main/driver/bh_nodes.c) kernel module, sfpi and ttsim |
| [TheHPXProject/rvv](https://github.com/TheHPXProject/rvv) | the RVV SIMD library behind HPX's RVV datapar backend |
| [RohanOnKeys/InferX](https://github.com/RohanOnKeys/InferX) | the approach behind the KV backup's measurements and the session range export and import that the engine took over ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7), 5.3); BSL-1.0, like HPX |

## 4. Where it stands: the stages

Four of the eight stages are done and three are in progress; more cards haven't started.

|  | stage | state | what it means | sections |
| --- | --- | --- | --- | --- |
| <a id="stage-1"></a>1 | hub, agents, tools and a scripted model, on one machine | Done | 30 of 30 answers on 1, 2 and 4 localities, with agents moved, parked and lost; the same output in every run | [5.1](#51-the-agent-system-hub-agents-coordinator-router) |
| <a id="stage-2"></a>2 | the HPX engine of llama.cpp with a small model, as a component | Done | [AccretiX#1](https://github.com/TheHPXProject/AccretiX/pull/1): [Qwen3-4B](https://huggingface.co/Qwen/Qwen3-4B-GGUF) (Q8\_0) 30 of 30 in 380 s, [Qwen3-1.7B](https://huggingface.co/Qwen/Qwen3-1.7B-GGUF) 22 of 30. With [`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251) ([AccretiX#6](https://github.com/TheHPXProject/AccretiX/pull/6)) six questions take 85 to 90 s instead of 173 to 197 s | [5.5](#55-the-language-model) |
| <a id="stage-3"></a>3 | localities that start, join, leave and are killed, on the card | Done | [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3): 42 of 42 runs right on the card (host and four nodes). Of the 18 HPX problems it found, 15 have fixes merged in HPX master; for three the study names no merged fix (5.2). Open: the same with Tensix cores ([step 7f](https://github.com/TheHPXProject/AccretiX/issues/19)) | [5.2](#52-localities-that-come-and-go), [5.10](#510-communication-the-network-on-chip-parcelport-host-and-card), [5.11](#511-the-card-platform) |
| <a id="stage-4a"></a>4a | the tools' kernels on the Tensix cores | Done | [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3), [#5](https://github.com/TheHPXProject/AccretiX/pull/5): rod and plate, chosen per call, bit-exact on both sides; the rod 30 of 30 on every node of the card, the plate so far on simulated Tensix cores (ttsim), not on the card | [5.7](#57-the-tools-kernels-on-the-tensix-cores), [5.8](#58-the-datapar-backend-for-the-tensix-cores) |
| <a id="stage-4b"></a>4b | the model's matrix products on the Tensix cores | In progress | TT-NN's matrix product replayed from the nodes, bit-exact. The ggml backend has started on the branch [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix) of llama.cpp. Its only engine so far emulates the card on the host's CPU, so nothing runs on the card yet; it passes llama.cpp's operation tests and the HPX engine's smoke tests with the CPU's tokens | [5.6](#56-the-models-matrix-products-on-the-tensix-cores) |
| <a id="stage-5"></a>5 | several kinds of agents | In progress | rod, plate, router and coordinator done ([AccretiX#5](https://github.com/TheHPXProject/AccretiX/pull/5), [#7](https://github.com/TheHPXProject/AccretiX/pull/7)); the N-body agent is missing | [5.1](#51-the-agent-system-hub-agents-coordinator-router), [5.9](#59-simulations-rod-plate-and-the-missing-third-one) |
| <a id="stage-6"></a>6 | a long-running AccretiX behind an MCP server, surviving the loss of any locality | In progress | the hub on a locality of its own and steps through supervision ([AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8)); conversation store and the MCP server are missing, the KV backup is wired to the model ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17), [AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)), its checkpoints are missing | [5.2](#52-localities-that-come-and-go), [5.3](#53-keeping-state-conversation-store-component-storage-kv-backup), [5.4](#54-the-mcp-server) |
| <a id="stage-7"></a>7 | more cards in one program | Not started | waits for the second card to be installed | [5.12](#512-more-cards) |

"Step N" in the rest of this document is the number a piece of work had in the planning; each open step links to its [issue](https://github.com/TheHPXProject/AccretiX/issues), each finished one to the pull request that did it. The last column links each stage to the workstreams of section 5 that carry it, and each workstream names its stages. The "hub steps" were the rework of the hub for stage 3, all merged through [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3) and [AccretiX#11](https://github.com/TheHPXProject/AccretiX/pull/11).

## 5. The workstreams in detail

Twelve workstreams, each with what is done, what is missing, where to start, and what it depends on.

### 5.1 The agent system: hub, agents, coordinator, router

*Stages [1](#stage-1) and [5](#stage-5) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- [`src/agents/agent.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent.cpp): an agent is a migratable component. One step asks the model, runs the tool, and records where its kernel ran.
- [`src/agents/definition.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp): what makes one kind of agent different from another, its instructions and tools, with versions ([AccretiX#4](https://github.com/TheHPXProject/AccretiX/pull/4)); a base class for all agents.
- [`src/agents/router.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/router.cpp): the model decides which kind of agent gets a question (`--kind=auto`). With reworded tool descriptions, Qwen3-4B routes none of 24 reworded questions wrong (12 before: all 12 about the rod went to the plate), and none of 24 with other nouns (4 before).
- [`src/agents/hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp): the hub is a component with [`ask(question, kind, key, number)`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L251) and [`finish()`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L262). It takes questions one by one, and answers a question with a known key ([`question_key{owner, name}`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L97)) without a second agent, so a coordinator that is lost and continued doesn't ask twice ([AccretiX#7](https://github.com/TheHPXProject/AccretiX/pull/7)).
- The coordinator: tools [`ask_rod_agent(question)`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/coordinator.cpp#L52), [`ask_plate_agent(question)`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/coordinator.cpp#L63) and [`answer`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/definition.cpp#L45); tools can take texts. [`questions/both.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/both.txt) has twelve questions about a rod and a plate.
- **What an agent is made of** (agreed 2026-12-21): an [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent_base.hpp) component with `save` and `stop`, and one agent class whose kinds differ only by their definitions ([AccretiX#4](https://github.com/TheHPXProject/AccretiX/pull/4)).
- **Agents as plugins** (decided 2026-12-22): kinds of agents in plugin libraries, through `hpx::get_plugin_factory` ([hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896)). The rod, the plate and the coordinator are the plugin library `accretix_heat`, loaded from `lib/hpx` next to the program ([AccretiX#12](https://github.com/TheHPXProject/AccretiX/pull/12), 2026-12-23).
- Tests in [`tests/`](https://github.com/TheHPXProject/AccretiX/tree/main/tests): [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/agent_base_test.cpp), [`coordinator`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/coordinator_test.cpp) (with a fake hub), [`definition`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/definition_test.cpp), [`hub`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/hub_test.cpp), and the demo runs ([`demo.*`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/CMakeLists.txt), [`tensix.*`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/tensix/CMakeLists.txt)).

**Merged: [AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8)** (2026-12-23, [`cac9f4c`](https://github.com/TheHPXProject/AccretiX/commit/cac9f4c23497bb0bb372c8040e1ad2e6b0720a55))

- The model, the hub and the references to the agents are managed on locality 0.
- The hub runs on a locality of its own and is started again on another one if that locality is lost. It finds the started localities from any locality.
- The started localities hand out their epochs. Every step of an agent goes through supervision's [`dispatch_work`](https://docs.hpx.dev/latest/html/components/supervision_dispatch/docs/index.html#_CPPv4I0DpEN3hpx11supervision13dispatch_workEDcRKN3hpx7id_typeENSt8uint64_tEDpRR2Ts) with the epoch of its target, so a step to a lost or fenced locality fails with a lost-locality error instead of hanging, and the hub moves the agent on.
- Steps are awaited with a timeout, so a locality that stops answering without being reported lost doesn't stall a question.
- Needs HPX master with [hpx#8873](https://github.com/TheHPXProject/hpx/pull/8873) (merged).

**Merged: [AccretiX#9](https://github.com/TheHPXProject/AccretiX/pull/9)** (2026-12-23, [`3a9ff6f`](https://github.com/TheHPXProject/AccretiX/commit/3a9ff6f6f68515a97eca78fec94879aca0c7d588)): the hub's component storage is created with [`hpx::new_`](https://docs.hpx.dev/latest/html/libs/full/runtime_components/api/new_hpx_new.html) and [`named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194) on locality 0. It is required as soon as AccretiX runs against an HPX with [hpx#8900](https://github.com/TheHPXProject/hpx/pull/8900) (merged 2026-12-22), which makes the old constructor throw. (The engine image was rebuilt from current HPX master since; CI passes.) The two kill tests that failed locally waited for [hpx#8883](https://github.com/TheHPXProject/hpx/pull/8883), merged 2026-12-22.

**Missing**

- **The hub as an agent** ([step 21a4](https://github.com/TheHPXProject/AccretiX/issues/21)): the hub derives from [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/agent_base.hpp#L110) and can migrate.
- **Still to try with plugins:** a kind of agent with a component of its own (`ACCRETIX_REGISTER_AGENT_COMPONENT` exists, no kind uses it yet).
- **Services as classes of their own:** the model and the KV store are components of their own; the conversation store ([step 21a3](https://github.com/TheHPXProject/AccretiX/issues/20)) and an owner of the card are missing.
- A generic coordinator (today it knows rod and plate by name), and a router that chooses between implementations of the same problem.
- The hub's role name `/0/accretix/hub`.
- Stable handles for rebuilt agents (proposed: AGAS names `/0/agents/<n>`).
- With started localities, the hub places agents only on them (`next_place` in [`hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp)); localities of `-l 4` then get no agents.
- `restore_agent` (used only in tests) still creates an agent with `named_target(find_here())`, against the rule of section 2.
- A strict mode for leaving (`--strict-leave`, with an exit code of its own), so the 5 s guard on a locality's leave can't hide a hang.

**Where to start:** [`src/agents/hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp) and [`agent.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent.cpp), and the tests [`hub_test.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/hub_test.cpp) and [`coordinator_test.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/coordinator_test.cpp). The scripted model (`--think-us`) makes every run deterministic and needs no GPU or model file.

### 5.2 Localities that come and go

*Stages [3](#stage-3) and [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- [`src/agents/localities.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/localities.cpp) starts localities while the program runs (`--start-localities`, on this machine or over ssh with `--hosts`) and adds them to HPX's supervision. It notices when they are gone, lets them leave (`--leave-every`), kills them for tests (`--kill-every`) and replaces them (`--replace-gone`). Agents on a lost locality continue elsewhere from their last step.
- Stage 3 found 18 problems in HPX. Fixes for 15 of them were merged into HPX master between 2026-12-18 and 2026-12-21:
  - [#8714](https://github.com/TheHPXProject/hpx/pull/8714): the default write handler.
  - [#8715](https://github.com/TheHPXProject/hpx/pull/8715): queues with fault tolerance.
  - [#8721](https://github.com/TheHPXProject/hpx/pull/8721), [#8722](https://github.com/TheHPXProject/hpx/pull/8722): [`disconnect`](https://docs.hpx.dev/latest/html/libs/full/init_runtime/api/finalize_hpx_disconnect.html) that didn't return.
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
  - No merged fix for three of the HPX problems that stage 3 found: rows 7 (`completed` passed on to the observers) and 11 (suspicion through `losing_locality`) were done on a local branch, without a pull request; row 18 (`on_migrated` called under an AGAS lock) is to be decided. Row 15 (a failed delivery to an observer fences the sender) was fixed by [#8740](https://github.com/TheHPXProject/hpx/pull/8740).
- Also merged: [#8873](https://github.com/TheHPXProject/hpx/pull/8873) ([`dispatch_work`](https://docs.hpx.dev/latest/html/components/supervision_dispatch/docs/index.html#_CPPv4I0DpEN3hpx11supervision13dispatch_workEDcRKN3hpx7id_typeENSt8uint64_tEDpRR2Ts) to migratable targets), [#8883](https://github.com/TheHPXProject/hpx/pull/8883), [#8895](https://github.com/TheHPXProject/hpx/pull/8895) (sync launch with an early exit), [#8899](https://github.com/TheHPXProject/hpx/pull/8899) (locality ids never reused).

**Missing**

- **Hub step 7 on the card:** [`hpx::finalize`](https://docs.hpx.dev/latest/html/libs/full/init_runtime/api/finalize_hpx_finalize.html) ending the started localities ([AccretiX#11](https://github.com/TheHPXProject/AccretiX/pull/11), merged 2026-12-23; all 31 tests of then passed against HPX master `474bfc52d0` on a cluster node, the 9 with started localities in 10 of 10 rounds) is still to be run on the card, as part of [step 7f](https://github.com/TheHPXProject/AccretiX/issues/19).
- **Stage 3 with Tensix cores on the card** ([step 7f](https://github.com/TheHPXProject/AccretiX/issues/19)): kills, parks and moves of agents that hold Tensix cores, and the time to recover.
- **`discovery_lost_locality` in HPX's CI** ([`supervision_dispatch.discovery_lost_locality`](https://github.com/TheHPXProject/hpx/blob/master/components/supervision_dispatch/tests/unit/discovery_lost_locality.cpp)): the test hangs now and then until the timeout, on all platforms (Windows Release 4 times, Linux Debug 3 times, macOS Debug once, 2026-12-19 to 2026-12-23), always right after `discovery_auto_join`, without a failed check. Separately, in [`test_slow_locality`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/components/supervision_dispatch/tests/unit/discovery_lost_locality.cpp#L129) the join of a live peer took more than 5 s when a slow peer was in the same discovery pass, in the MSVC CI on 2026-12-22, on two unrelated PRs. Neither reproduced on Rostam, also not in CI's image; [#8919](https://github.com/TheHPXProject/hpx/pull/8919) (merged 2026-12-23) added progress lines to the test, so that the next hang names the step that waits.
- **Open supervision PRs in HPX** (milestone 2.2.0) that AccretiX will want: see [section 6.1](#61-open).
- **Localities that come and go over the network-on-chip parcelport**: works on files ([hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42), open), not yet on the card; see section 5.10.
- [hpx#8850](https://github.com/TheHPXProject/hpx/issues/8850): a misdirected parcel ends the process that receives it (seen once in 611 runs of `discovery_lost_locality`).
- [`hpx.enable_fault_tolerance`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/core/runtime_configuration/src/runtime_configuration.cpp#L206) has to stay off: with it, messages to an unreachable locality stay queued and supervision doesn't notice the loss. Whether that can change is open.

### 5.3 Keeping state: conversation store, component storage, KV backup

*Stage [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- HPX's component storage, rewritten for AccretiX ([hpx#8704](https://github.com/TheHPXProject/hpx/pull/8704), merged 2026-12-18): it parks agents that hold references and futures, and a storage is a host of components like a locality.
- Checkpoints of a storage ([hpx#8858](https://github.com/TheHPXProject/hpx/issues/8858), still open on GitHub although all its steps are merged, through [#8861](https://github.com/TheHPXProject/hpx/pull/8861) and [#8874](https://github.com/TheHPXProject/hpx/pull/8874), merged): save and restore, also into a new process and from another locality; the storage itself can migrate.
- The hub keeps a copy of each agent's conversation and re-creates a lost agent from it (`--lose-every` tests this).

**Missing**

- **The conversation store** ([step 21a3](https://github.com/TheHPXProject/AccretiX/issues/20)): the conversations on another locality than the hub's, so that a new hub, or a new AccretiX instance started by the MCP server, continues the open questions.
- **The KV backup** ([steps 14](https://github.com/TheHPXProject/AccretiX/issues/22) and [15](https://github.com/TheHPXProject/AccretiX/issues/22), decided 2026-12-21): the KV store, a component on the host that keeps the parts of the model's KV cache for every conversation from its first turn, as the target when a cache is evicted and as the backup when the model's locality is lost; then a test that kills the model's locality with and without it. The design is in [docs/kv-store.md](docs/kv-store.md).
  - Done, in `hpx-engine` of llama.cpp (2026-12-24):
    - [RohanOnKeys/](https://github.com/RohanOnKeys/InferX)[InferX](https://github.com/RohanOnKeys/InferX)'s range export and import of sessions ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7)), also with the Tensix backend, in its emulated engine;
    - a part after every step to `library_options::part_sink` ([llama.cpp#8](https://github.com/TheHPXProject/llama.cpp/pull/8));
    - `session_part_head`, for cutting a session back ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9)).
  - Done in AccretiX ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)): `session_parts_store` and the migratable `kv_store` component around it, with actions.
    - A part from the session's end is appended. One from inside it, whose prefix hash matches, cuts the session back first, so a trimmed history fits. One from 0 starts the session over. Anything else is refused and the engine sends the session again from 0.
    - The store is built with `ACCRETIX_WITH_LLAMA`, with no option of its own; using it is a run-time switch, off by default and refused without `--model-file` and `--model-sessions` (decided 2026-12-24).
    - Tests: [`session_parts_store`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/session_parts_store_test.cpp) (cuts, refusals, starting over, erasing, with synthetic parts), [`kv_store`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/kv_store_test.cpp), and `kv_store_moved` (the store moved to another locality and back).
  - Done in AccretiX ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)): the model uses the store behind `--model-kv-store` (merged 2026-12-25).
    - main creates one store on locality 0. Each model instance claims it and gets an owner epoch: the store refuses parts and erases of an earlier one, and an erase fences the conversation until the next claim.
    - `part_sink` sends every part to the store. Before the first request of a conversation it doesn't know, the model imports the store's parts of it. Once the outcome of a conversation stands (also without an answer), the hub ends it through the model's `end`, and the model erases it from the store; the hub waits for that no longer than a step.
    - A question keeps its conversation number on every hub (its index, `hub_options::numbered`), so the model of a hub that replaces a lost one finds the conversations in the store. With the hub killed after 10 answers, the new model imported 9 and 4 conversations in two runs, all 30 answers right, the store empty at the end.
    - A part is serialized field by field, its payload as it is: HPX sends an array above its zero-copy threshold from where it is, after serialization, and places one it receives after deserialization.
  - Done in the engine and AccretiX ([llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38), merged 2026-12-26): evictions under the cell pressure of a shared cache (`--model-kv-unified`, its size in `--model-kv-cells`).
    - The engine reserves the prompt and the reply budget of each active request; when the cells run out it evicts the conversation used least recently among those that aren't decoding, sends the tail the store doesn't have yet, and reports the eviction once the store has it. A request that can't fit even with every inactive conversation evicted is refused.
    - The model then forgets the conversation and imports it from the store at its next turn; if the import fails, it prefills it again.
    - Qwen3-4B's cache with 8192 cells is 1.1 GiB instead of 9 GiB at the default size. `heat.txt` with 8192 cells: 30 of 30 right in 199.50 s, 59 conversations imported, none failed (single run on a buran node; 176.67 s at the default size on another). With the hub killed after 10 answers: 30 of 30 in 641.20 s, 4 conversations imported, none failed.
  - Missing:
    - choosing between importing an evicted conversation and prefilling it again, whichever is faster (decided 2026-12-24); now it is always imported;
    - an engine call for the end of a conversation, so its cells are freed at once and its tail isn't sent to the store;
    - checkpoints of the store;
    - runs of `heat.txt` and `mixed.txt` with the store moved during the run (the `kv_store_moved` test moves it with one session);
    - measurements with AccretiX's workload (what the store costs per turn, restores against prefills, the zeroing of a received part's payload), then step 15;
    - why a run whose hub is killed takes 460 to 1450 s against about 200 to 260 s without, with or without the store (the step timeout explains part of it at most);
    - the hub ends a conversation (erases its parts) once it has the outcome, before locality 0 has received it: if the hub's locality is lost in between, the question is asked again and its new model prefills instead of restoring (the answers stay right);
    - stable numbers for the questions of coordinators: the hub numbers them in the order they reach it, so after a lost hub such a conversation can get another number, and its parts are neither restored nor erased ([AccretiX#37](https://github.com/TheHPXProject/AccretiX/issues/37)).
  - Measured with InferX's approach:
    - resuming takes 0.04 of the recomputation (1.4 s against 39.2 s);
    - about 144 KiB per token, so a turn of 80 tokens is 12 MB and pauses decoding for 3 to 5 ms;
    - the card's link to the host (46 MB/s) is enough for about 310 tokens/s.

    Over TCP between a node and the host, a restore of 750 to 1300 tokens would take 2.4 to 4.2 s, which makes the case for a parcelport between host and card without the TCP stack; that parcelport runs since [hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40) (the host as a peer of the card's nodes).
- [RohanOnKeys/](https://github.com/RohanOnKeys/InferX)[InferX](https://github.com/RohanOnKeys/InferX) has the same license as HPX, so its code can be reused, as llama.cpp#7 does.
- In HPX, merged: untyped re-creation of stored components ([hpx#8902](https://github.com/TheHPXProject/hpx/pull/8902), 2026-12-23) and explicit locality names in checkpoints ([hpx#8887](https://github.com/TheHPXProject/hpx/pull/8887), 2026-12-24). Open: asking the storage whether its answer was lost ([hpx#8869](https://github.com/TheHPXProject/hpx/pull/8869)). Known issues: [#8864](https://github.com/TheHPXProject/hpx/issues/8864) (a component in two places after a migration into a storage), [#8876](https://github.com/TheHPXProject/hpx/issues/8876), [#8889](https://github.com/TheHPXProject/hpx/issues/8889).

### 5.4 The MCP server

*Stage [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages).*

Nothing is built yet; the maintainer called it "very important" (2026-12-21). The chosen library was tried in a server inside an HPX program: 100 calls at once in 80 runs and 500 in 10 runs were all answered right, with nothing outside HPX threads; 2000 calls at once fail in part.

| step | what | state |
| --- | --- | --- |
| [21a](https://github.com/TheHPXProject/AccretiX/pull/7) | a long-running AccretiX that takes questions one by one | the hub does it ([AccretiX#7](https://github.com/TheHPXProject/AccretiX/pull/7), [#8](https://github.com/TheHPXProject/AccretiX/pull/8)) |
| [21b](https://github.com/TheHPXProject/AccretiX/issues/23) | an MCP server over stdio | missing. Library decided: [mcp-cpp-sdk](https://github.com/yurirocha15/mcp-cpp-sdk) 0.5.0 (Apache-2.0); MCP version 2026-07-28 |
| [21c](https://github.com/TheHPXProject/AccretiX/issues/24) | MCP over HTTP, then HTTPS with authentication | missing |
| [21d](https://github.com/TheHPXProject/AccretiX/issues/25) | the server restarts AccretiX when locality 0 is lost, and starts further instances, on further cards | missing; needs the conversation store ([AccretiX#20](https://github.com/TheHPXProject/AccretiX/issues/20)) and the KV backup ([AccretiX#22](https://github.com/TheHPXProject/AccretiX/issues/22)) |

Agreed already: the server runs outside AccretiX, so it stays reachable when AccretiX fails. The agents describe their own tools in MCP's form, so a tool written for one agent can also be offered to the outside.

**Where to start:** [step 21b](https://github.com/TheHPXProject/AccretiX/issues/23) is self-contained. It is a small program that speaks MCP over stdio and forwards each question to the hub's [`ask`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L251), and it can be developed on a laptop with the scripted model. Questions it forwards should carry their own numbers (`hub_options::numbered`, the `number` argument of `ask`), so that a hub that replaces a lost one, and its model's KV store, know them.

### 5.5 The language model

*Stage [2](#stage-2) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- [`src/model/model.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/model/model.cpp): the model as a component with a limited number of places (`--places`), either the scripted replacement or a language model.
- [`src/model/language_model.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/model/language_model.cpp): a model in the HPX engine of llama.cpp. The conversation becomes a chat with the tools, the reply a tool call; agents wait on a future without holding a core.
- llama.cpp's compute threads are HPX threads ([`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251), [llama.cpp#1](https://github.com/TheHPXProject/llama.cpp/pull/1), merged into the branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) as [`b0a8e947af`](https://github.com/TheHPXProject/llama.cpp/commit/b0a8e947af07ca1941de40d99b4228e7a76e1693)). Alone they are as fast as OpenMP (226 and 44.3 against 228 and 43.4 tokens/s); inside AccretiX they halve the time. The yield to HPX after each graph node, which the heartbeat on the nodes needs, followed in [llama.cpp#3](https://github.com/TheHPXProject/llama.cpp/pull/3) (branch `ggml-hpx-node-yield`); `hpx-engine` is now at [`7f326aad4c`](https://github.com/TheHPXProject/llama.cpp/commit/7f326aad4c) ([llama.cpp#4](https://github.com/TheHPXProject/llama.cpp/pull/4) to [#12](https://github.com/TheHPXProject/llama.cpp/pull/12) merged since, 2026-12-23 to 26).
- **Sessions:** the engine keeps the cache of each agent's conversation between its steps, and a step prefills only what is new (`--model-sessions`, on by default). The history is written so that each prompt continues the previous prompt and its reply exactly: each reply begins with the whole generation prompt, and keeps the model's own text. With 16 places for 16 agents, `heat.txt` takes 239 s instead of 503 s and `mixed.txt` 442 s instead of 593 s, all answers right; with 8 places, 480 s instead of 494 s ([docs/model-sessions.md](docs/model-sessions.md)). With fewer places than agents, the engine has a sequence beyond the places for each agent beyond them, which only keeps its cache (`--model-kept`): with 8 places for 16 agents `heat.txt` takes 256 s instead of 390 s, with 4 places 287 s ([kept sequences](docs/model-sessions.md#kept-sequences-more-conversations-than-places)); with 30 agents and 8 places, 22 kept sequences take it from 401 s to 234 s. The caches go to the host as parts of each conversation, in the KV store (5.3): the model sends each step's part there ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)).
- **One shared cache** (`--model-kv-unified`, its size in `--model-kv-cells`, [llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38), both merged 2026-12-26): all conversations share one cache sized to what they use instead of 4096 tokens each; when it is full the engine evicts the least recently used conversation that isn't decoding, and with `--model-kv-store` the model imports it from the KV store at its next turn. With 8192 cells `heat.txt` keeps 30 of 30 (199.50 s against 176.67 s at the default size, single runs on different nodes; [docs/model-sessions.md](docs/model-sessions.md)).
- On the X280 cores of one node (Qwen3-4B Q4\_K\_M): 0.48 tokens/s generating, 1.04 reading the prompt, limited by memory (about 1.2 GB/s per node). Too slow for the demonstrator, so the matrix products go to the Tensix cores (5.6).

**Missing**

- [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) stays in TheHPXProject's fork until AccretiX is done; whether it goes upstream is decided then (section 10).
- The engine on llama.cpp's new batch interface ([`llama_batch_ext`](https://github.com/TheHPXProject/llama.cpp/blob/hpx-engine/include/llama.h)).
- The model in CI: it needs a self-hosted runner with the model file.
- **Sessions with fewer places than agents:** solved for the host with kept sequences ([AccretiX#16](https://github.com/TheHPXProject/AccretiX/pull/16); [llama.cpp#5](https://github.com/TheHPXProject/llama.cpp/pull/5) adds the same limit inside the engine, for other users of it): the engine keeps the caches of more conversations than it decodes at a time, so 8 or 4 places prefill as little as 16 did (`heat.txt` 390 s to 256 s with 8 places; [docs/model-sessions.md](docs/model-sessions.md)). Open: each kept sequence reserves 576 MiB, too much for the card's 16 GB with many agents, so the default of `--model-kept` waits for measurements of the imports of evicted conversations from the KV store (5.3), which exist since [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38). Open for the shared cache: its default and size against kept sequences, what attention per token costs with it, and an engine call that drops a finished conversation, so that its cells are free and its tail isn't sent to the store; the engine's earlier experiments on residency, occupancy, prefill budgets and responsiveness, measured again with `GGML_HPX` and AccretiX's workload ([byekrang/llama.cpp](https://github.com/byekrang/llama.cpp)).
- **KV snapshots and trimming:** with exact continuations a session only grows; a trimmed prefix (after a reply with several calls, of which only the first runs) shrinks it first. Solved for the KV backup (5.3): the engine's next part then starts at the kept prefix, and the store cuts the session back there before it appends ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9), [AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)); all 24 trims seen in AccretiX's runs stay within the last part ([docs/kv-store.md](docs/kv-store.md)).
- Model quality: Qwen3-1.7B gets 22 of 30. The models write differences as arithmetic in an argument (`{"value": 64.47 - 35.52}`), which the demonstrator evaluates for one operator; with the chat template's grammar they can't, and lose those questions.
- The model on a node of the card, against 0.48 tokens/s ([step 13](https://github.com/TheHPXProject/AccretiX/issues/30)), and its locality killed ([step 15](https://github.com/TheHPXProject/AccretiX/issues/22)).

### 5.6 The model's matrix products on the Tensix cores

*Stage [4b](#stage-4b) of the [table in section 4](#4-where-it-stands-the-stages).*

The way chosen: tt-metal runs on a node of the card, and HPX there launches kernels that were compiled on the host. Concretely, tt-metal records command lists, and the library [`tt_metal_replay`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1/tt_metal/replay) in the [tt-metal fork](https://github.com/TheHPXProject/tt-metal) (branch [`hpx/v0.85.0-rc1`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1)) replays them on the card. HPX's [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) provides its device memory access over the network-on-chip ([hpx-blackhole-modules#13](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/13), merged).

**Done**

- A Tensix backend in llama.cpp, branch [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix), no pull request yet. llama.cpp hands every operation of a Qwen3 step to it, as to a GPU: 2 graph splits per step, the KV cache on the device. The only engine so far emulates the card on the host's CPU. Nothing runs on the card yet, and AccretiX hasn't been run with it. It passes llama.cpp's `test-backend-ops` against the CPU, and Qwen3-0.6B gives the CPU's tokens. The HPX engine's smoke tests give the same results with and without the backend. AccretiX's model component needs no change: llama.cpp puts every layer on the backend by default. But the branch is 37 commits behind `hpx-engine` and lacks the engine's session parts and evictions ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7) to [#12](https://github.com/TheHPXProject/llama.cpp/pull/12)), which AccretiX's model uses; `hpx-engine` has to be merged into it first. The range export of [llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7) was checked with the backend and needs nothing from it.
- TT-NN's [`MatmulMultiCoreProgramFactory`](https://github.com/TheHPXProject/tt-metal/blob/a75cf7f58848b1345a3569ca3d998478f754ca38/ttnn/cpp/ttnn/operations/matmul/device/factory/matmul_multicore_program_factory.hpp#L13) replayed from the nodes, bit-exact with tt-metal's host replay. 1x80 by 80x80 tiles on 80 cores, one layer of Qwen3-4B, take 131 µs per replay (125 µs queued; the host takes 140 to 162 µs). About 6 µs replay overhead from a node, about 209 GB/s from four DRAM channels.
- Small replays: 10.9 µs for 1 tile on 1 core, 16.7 µs for 1 tile on each of 110 cores.
- [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) kernels on the 7 cores (14,4) to (14,10) run undisturbed beside a replay on an 11x10 grid of 110 cores.

**Missing** ([steps 9](https://github.com/TheHPXProject/AccretiX/issues/26) to [15](https://github.com/TheHPXProject/AccretiX/issues/22))

| step | what |
| --- | --- |
| [9](https://github.com/TheHPXProject/AccretiX/issues/26) (drafted) | a design note on Qwen3-4B's matrix products: multicast, 32-bit accumulation (bf16 accumulation gave 4% error over 80 tiles), block formats; the model's share of cores, shapes, firmware reload |
| [10](https://github.com/TheHPXProject/AccretiX/issues/27) | recordings at build time for the share's grid |
| [11](https://github.com/TheHPXProject/AccretiX/issues/28) | the model's share in the pool of Tensix cores, reset after a death |
| [12](https://github.com/TheHPXProject/AccretiX/issues/29) (started) | the ggml backend in llama.cpp's [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine): buffers in card memory, the weight layout, whole graph splits; it has to take [`FLASH_ATTN_EXT`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/include/ggml.h#L402). Started on [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/ggml-tensix), with an engine that emulates the card on the host's CPU and takes every operation of a Qwen3 step, `FLASH_ATTN_EXT` included. Next: `hpx-engine` merged into the branch and AccretiX run on the emulated engine, then the replay engine behind the same interface |
| [13](https://github.com/TheHPXProject/AccretiX/issues/30) | the model component on a node, against 0.48 tokens/s |
| [14](https://github.com/TheHPXProject/AccretiX/issues/22), [15](https://github.com/TheHPXProject/AccretiX/issues/22) | the KV backup, and killing the model's locality (5.3). Started: the engine's parts ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7) to [#11](https://github.com/TheHPXProject/llama.cpp/pull/11)), the store component ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)), the model using it ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)), evictions from a shared cache to it and imports back from it ([llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)). Open: restoring after the model's locality is lost, and killing it |

Also open: opening the device from the card (today the host opens it and hands the queue over); checking that tt-metal on riscv64 and on x86 compute the same cache keys; a UMD transport for the L2CPU windows, as a contribution to tt-umd; tt-metal in CI with a nightly job; changing the model's grid when it moves (a KV cache made with another grid can be used, but the tokens may differ). Kernels from [tt-llama.cpp](https://github.com/tenstorrent/tt-llama.cpp) (MIT) can be taken over, but its backend drives the card from the host and doesn't fit as it is.

### 5.7 The tools' kernels on the Tensix cores

*Stage [4a](#stage-4a) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done** (steps 0 to 7e, all merged)

- A pool of Tensix cores per locality. An agent takes a core with its first call and gives it back when it moves, is parked or ends. Each core is locked with a file (`flock`), which Linux releases when a locality is killed.
- [`choosing_executor`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/tensix/choosing_executor.hpp#L119) (AccretiX): each call runs where it was faster so far, on an X280 or a Tensix core, and on the CPUs when no core is free. Usage is counted per agent and moves with it.
- The rod in `float` with one source for both sides: 900 calls over 45 rods gave identical bits.
- Kernels are listed with [`HPX_TENSIX_KERNELS`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/kernel/kernel_list.hpp#L261) and compiled into a program for the Tensix cores. The build for the nodes takes the program of an x86 build (sfpi exists only for x86\_64), checked by digest ([modules#4](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/4), [#7](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/7), [#8](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/8)).
- 30 cores per node, one window per core ([modules#11](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/11)); `--tensix-node=auto`.
- On the card (2026-12-20): 30 of 30 answers on every node, also with two programs on one node and four programs on four nodes. For the rod, a Tensix core is 1.5 to 3.4 times slower than an X280 core (it uses only its scalar processor), so a gain needs several cores per rod or their vector unit (5.8).
- The plate ([AccretiX#5](https://github.com/TheHPXProject/AccretiX/pull/5)): `for_each` over a zip iterator on a Tensix core or the CPUs ([hpx-blackhole-modules#20](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/20)), a core given back after each simulation; right in ttsim, not run on the card yet.

**Missing**

- [Step 7f](https://github.com/TheHPXProject/AccretiX/issues/19): stage 3 on the card with Tensix cores.
- The plate on the card with Tensix cores.
- An executor that learns ([steps 22a](https://github.com/TheHPXProject/AccretiX/issues/31) to [22c](https://github.com/TheHPXProject/AccretiX/issues/31)): predict sizes, limit trial calls, keep what it learned between runs.
- The rod and plate kernels on the vector unit, through the datapar backend instead of the scalar processor.

### 5.8 The datapar backend for the Tensix cores

*Stage [4a](#stage-4a) of the [table in section 4](#4-where-it-stands-the-stages).*

HPX's parallel algorithms with [`par_simd.on`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/core/executors/include/hpx/executors/datapar/execution_policy.hpp#L400)`(`[`tensix_executor`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/tensix_executor.hpp#L202)`)` and, for element functions marked `hpx::simd_safe` ([#22](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/22)), [`par.on`](https://docs.hpx.dev/latest/html/libs/core/executors/api/execution_policy_hpx_execution_par.html)`(`[`tensix_executor`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/tensix_executor.hpp#L202)`)` run their chunks on Tensix cores, on 32x32 tiles in the vector unit ([hpx-blackhole-modules#21](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/21) and the pull requests after it).

**Done:** [for\_each](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_for_each_hpx_for_each.html), [transform](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_transform_hpx_transform.html), [reduce](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_reduce_hpx_reduce.html), [transform\_reduce](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_transform_reduce_hpx_transform_reduce.html), [count](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_count_hpx_count.html), [count\_if](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_count_hpx_count_if.html), [copy](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_copy_hpx_copy.html), [fill](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_fill_hpx_fill.html) and the [replace](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_replace_hpx_replace.html) family, in ttsim and on the card with 1 to 30 cores on all four nodes (modules [#12](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/12) to [#27](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/27) and [#30](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/30); HPX [#8828](https://github.com/TheHPXProject/hpx/pull/8828), [#8884](https://github.com/TheHPXProject/hpx/pull/8884), [#8890](https://github.com/TheHPXProject/hpx/pull/8890), [#8894](https://github.com/TheHPXProject/hpx/pull/8894)). On the card: copy 169 GB/s on 8 cores, transform 84 GB/s on 16, with the data already in L1. The kernels run in CI with tt-llk's harness under ttsim.

**Merged since 2026-12-23** (in hpx-blackhole-modules)

| PR | what | merged |
| --- | --- | --- |
| [#31](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/31) | the last, partial tile of a range as one more tile, in every algorithm (reduce from 16,542 to 467 cycles) | 2026-12-24 |
| [#32](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/32) | `hpx_tune --tensix`: an area of hpx_tune for the cost of one more Tensix core | 2026-12-24 |
| [#33](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/33) | completion reports into the node's memory: the cores write their completion word there and the node reads it instead of each core's mailbox (on the card no measurable change for a copy of 1024 floats; reading the words of 30 cores with two vector loads took 124 ns in an experiment, the poll still reads one word per core) | 2026-12-24 |
| [#35](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/35) | the Tensix cores registered with HPX as a device kind (possible since [hpx#8894](https://github.com/TheHPXProject/hpx/pull/8894)) | 2026-12-23 |
| [#37](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/37) | several workers poll the cores at the same time; on the card a copy of 1024 floats on 1 core takes 7.2 instead of 7.9 µs and a transform of 131072 floats on 30 cores 127.5 instead of 135.2 µs. It replaces [#29](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/29), without [#28](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/28) (the commands for several cores with one wait, slower on the card than expected); both closed | 2026-12-24 |

**Missing**

- [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html) through `par_simd.on(tensix_executor)`: the Tensix kernels exist (`datapar/find.hpp`, `datapar/minmax.hpp`, `datapar/mismatch.hpp` in `tensix_algorithms`), and since [hpx#8886](https://github.com/TheHPXProject/hpx/pull/8886) (merged 2026-12-22) HPX hands their chunks to the executor as named function objects (`find_iteration` and the like) instead of lambdas. Missing is the executor recognizing those types, as it recognizes `count_iteration` or `transform_iteration`.
- Data outside L1 (staging from DRAM, phase 6, not started).
- Fusion of several loops, and element types besides `float`.
- Starting the cores in parallel: about 3 µs per core one after the other today, so more than 8 cores lose on small sizes.
- The X280 cores as the fallback: HPX's parallel algorithms on the nodes' own cores when all Tensix cores are busy, with both tuned by hpx_tune.
- Chunks in multiples of a tile (1,024 elements), an HPX follow-up; without it, chunks with partial tiles are right but slower.
- The element-wise algorithms spend most of the time left after [#31](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/31) copying out of the scratch tile; packing whole faces straight to the destination would cut it.
- Memory rates per executor in HPX: `get_chunking_costs` converts bytes to time at the host's rates, not those of a Tensix core's L1.

### 5.9 Simulations: rod, plate, and the missing third one

*Stage [5](#stage-5) of the [table in section 4](#4-where-it-stands-the-stages).*

- **Rod** ([`src/tools/simulation.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/tools/simulation.hpp)): 21 points, 2000 steps, 30 questions in [`questions/heat.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/heat.txt) (read, difference, when).
- **Plate** ([`src/tools/plate.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/tools/plate.hpp)): up to 128x128 points, 10000 steps, 24 questions in [`questions/plate.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/plate.txt); Qwen3-4B answers 24 of 24.
- **Mixed and both:** [`questions/mixed.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/mixed.txt) tests routing, [`questions/both.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/both.txt) the coordinator.
- **Missing: bodies under gravity** ([step 20](https://github.com/TheHPXProject/AccretiX/issues/32), "later"): an N-body agent with the fast multipole method written as a stencil. Separately, the maintainer's own N-body application plans Barnes-Hut with about 500M bodies (tree on the X280 cores, forces on the Tensix vector units); only its first step, tests of the vector unit, is done.

A new kind of agent is a well-contained contribution: a kernel, its tools, a definition, questions with computed answers, and tests.

### 5.10 Communication: the network-on-chip parcelport, host and card

*Stage [3](#stage-3) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- [`parcelport_blackhole`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/full/parcelport_blackhole) ([modules#1](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/1)) carries messages between the nodes through a reserved 16 MB block per node, written over the network-on-chip. An empty remote call takes 80 to 104 µs against 486 µs over TCP; 2.1 to 2.4 Gbit/s against 0.3; the stencil runs 4 times faster. With [hpx#8904](https://github.com/TheHPXProject/hpx/pull/8904) and [hpx#8923](https://github.com/TheHPXProject/hpx/pull/8923) a remote action between two nodes takes 79 µs instead of 99 (2026-12-23). A 50-minute run with 4.8M calls was correct.
- **A parcelport between host and card over PCIe** ([hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40), merged 2026-12-25, after [#36](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/36), [#38](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/38) and [#39](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/39), merged 2026-12-24; in HPX [hpx#8928](https://github.com/TheHPXProject/hpx/pull/8928), [hpx#8945](https://github.com/TheHPXProject/hpx/pull/8945) and [hpx#8961](https://github.com/TheHPXProject/hpx/pull/8961)): the host is a peer of the nodes in the blackhole parcelport. Between the host and node 0 at 1750 MHz: a round trip of 46 to 48 µs against 0.4 to 4 ms over TCP; host to node 4.3 to 4.5 Gbit/s for a `std::vector`, 6.5 Gbit/s with `serialize_buffer` or a `std::vector` with `default_init_allocator`, against 0.7 to 1.0 over TCP; node to host 1.25 to 1.5 Gbit/s against 0.36, at the PCIe tile's limit for writes from the card. The module `bh_nodes` sets the host's window, so programs on the nodes need no root for it ([blackhole-card-setup#2](https://github.com/TheHPXProject/blackhole-card-setup/pull/2), and [#3](https://github.com/TheHPXProject/blackhole-card-setup/pull/3), which takes the host's block away from the nodes when the program that set it ends; both on the nodes since 2026-12-25).
- **The host with all four nodes over the PCIe parcelport** (2026-12-25): the pingpong between the host and two or four nodes gives each node 46.8 to 47.5 µs round trip and 4.5 to 4.7 Gbit/s from the host; HPX's remote action tests pass with the host and the four nodes as five localities; HPX's `1d_stencil_8` on the host and the four nodes takes 0.57 s over the parcelport against 1.10 s over TCP. The stencil first hung in its shutdown whenever x86 and riscv64 localities ran it together, over TCP too: Ubuntu's linker left HPX's iostreams component out of the host's program, and the nodes then waited for the console's stream objects. Fixed in [hpx#8975](https://github.com/TheHPXProject/hpx/pull/8975) (component dependencies kept with `--as-needed` linkers, and the iostreams shutdown doesn't wait if nothing was written); checked on the card with builds of it. Everything for the nodes has to be built with `-march=rv64gcv`, or the parcelport copies with 8-byte stores and the stencil takes 1.30 s ([modules#41](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/41) and [blackhole-card-setup#4](https://github.com/TheHPXProject/blackhole-card-setup/pull/4), both open, document it and warn at configure time; AccretiX's README has it since [AccretiX#34](https://github.com/TheHPXProject/AccretiX/pull/34)).
- **Localities that come and go in the blackhole parcelport** (2026-12-25, not merged yet: [hpx#8996](https://github.com/TheHPXProject/hpx/pull/8996) for HPX's mailbox parcelports, [hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42) for the blackhole parcelport): localities join a running program over the parcelport, leave it with `hpx::disconnect`, and die. A death is noticed by the parcelport's heartbeat, or when HPX disconnects the locality. A new locality can start on the node of one that has ended. Parcels to a peer that is gone fail with `locality_was_disconnected` instead of hanging. A locality launched with [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html), as AccretiX launches them, needs no setting of the parcelport: it finds its node number itself, and the other settings come from the environment or the nodes' configuration. Checked on files on one machine (the parcelport can use files instead of the card's memory): a test of nodes that join, leave, are killed and start again passes, and so do HPX's tests of late connecting localities (`locality_name`, `locality_id_reuse`, `decref_departed_locality`, `find_symbols_lost_locality`, `launch_process_on_host`), run unchanged over the parcelport. Two problems in HPX turned up: a locality connecting late got its registration answer through the new parcelport, which it doesn't read yet (fixed in the same series), and the last worker of a stopping locality stopped doing background work, so that parcels waited for their timeout ([hpx#8993](https://github.com/TheHPXProject/hpx/pull/8993), merged 2026-12-26; without it `locality_name` takes 21 s instead of 6 s).
- Host and card are also one HPX program over TCP. The host is in the nodes' network through tt-bh-linux's virtio network and a TAP device: a call between host and card takes about 0.4 ms, 46 MB/s from node to host, 136 MB/s back.

**Missing or open**

- **AccretiX's runs over the PCIe parcelport** (they use TCP today): the parcelport takes localities that come and go now (see above). What is left: merging [hpx#8996](https://github.com/TheHPXProject/hpx/pull/8996) and [hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42) ([hpx#8993](https://github.com/TheHPXProject/hpx/pull/8993) is merged), the node number from the `bh_nodes` driver and the launch onto a node with `on_host` (both only on the card), runs on the card, then AccretiX's stage 3 runs over the parcelport, which have to give the same answers as over TCP.
- [modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34), all nodes reaching the blocks through their uncached aliases, is closed unmerged: the uncached setting froze the machine (see the caution below) and isn't used.
- **Caution:** the uncached setting of [modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34) took the card machine down twice. On 2026-12-22 it froze a few seconds into a check of remote calls between two nodes, without a log line on the host or the nodes. On 2026-12-23 one node streaming into another's block through the uncached alias was fine, but two nodes streaming into each other's blocks through it (16 MB, 16 rounds) froze the machine again. The hardware watchdog did not reboot the machine; it had to be power-cycled. The uncached setting must not be used on the card; runs through the cached windows have gone on since without a hang, one small step at a time.
- Faster remote calls: of the about 80 µs of a remote call between two nodes the network needs less than 1 µs; the rest is HPX's own work, the largest part creating and encoding the two messages (the destination is cached since [hpx#8661](https://github.com/TheHPXProject/hpx/pull/8661)).
- Why posted writes on a fixed channel can hang a node, and why HPX can hang if the parcelport fails to start.
- A host that dies: the nodes must stop writing into the host's block before the driver frees it (a cleanup write registered with the kernel driver, and a keeper process that holds the block until the nodes have stopped). Designed, not built.
- `bh_nodes` marking a node gone when its device file is closed, a third way to notice a death; later.
- Parcels still addressed to the old locality id of a node can reach a new run on the same node; on the host, parcels sent before a node joined keep the parcelport chosen then (TCP), as HPX caches the choice per locality.
- On the card, a node killed while parcels flow to it hasn't been tried; the card tests go: host alone, nodes joining one by one, a node leaving and joining in a loop, a node killed and restarted, then the host killed.

### 5.11 The card platform

*Stage [3](#stage-3) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done:** Linux (tt-bh-linux, Debian 13) on all four nodes; the host in their network; HPX cross-compiled for riscv64 (GCC 14.2 with a sysroot from a node) and built natively on Rostam's RISC-V nodes; the [`bh_nodes`](https://github.com/TheHPXProject/blackhole-card-setup/blob/main/driver/bh_nodes.c) kernel module, so programs on the nodes need no root for the parcelport; HPX's RVV datapar backend ([hpx#8652](https://github.com/TheHPXProject/hpx/pull/8652)), up to 29 times faster than scalar code. The setup is in [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup).

**Open:** proposing the tt-bh-linux patches upstream; cache sizes in the device tree; trying newer firmware; longer runs; the unit tests of the algorithms and distributed modules on the card; why the card machine froze twice, and a way to recover it from a hang of the card (the watchdog did not); migrating a component between the host and a node, for example the KV store to a node and back (supported, not tried yet, section 10); HPX releasing thread stacks on recycle costs threads deeper than one page 11 to 21 µs on the X280 cores (1.6 to 2.7 µs on x86): [hpx#8949](https://github.com/TheHPXProject/hpx/pull/8949) (merged) keeps a configurable part resident, [hpx#8957](https://github.com/TheHPXProject/hpx/pull/8957) (open) releases stacks when a worker is idle. Programs that use the Tensix cores through `/dev/mem` still run as root.

### 5.12 More cards

*Stage [7](#stage-7) of the [table in section 4](#4-where-it-stands-the-stages).*

This waits for the second card (maintainer, 2026-12-22). It goes into a different machine, connected to the first card by cable, so each card has its own host. Open: whether both hosts can bring up the link and tt-metal's fabric independently, or whether the fabric needs one host that drives both chips. Planned is a second path in the parcelport over tt-metal's Ethernet fabric between cards. Checks come first: write order across the link, whether the X280 nodes reach the Ethernet cores, whether the fabric firmware coexists with Linux and the Tensix work, and speed.

Single-card assumptions to remove: [`card_node()`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/device_memory.hpp#L141) returns 0 to 3, AccretiX's `--tensix-node`, and the card tools reset only `/dev/tenstorrent/0`. Two cards didn't boot in the one PC tried so far.

## 6. HPX pull requests that AccretiX needs or uses

### 6.1 Open

As of 2026-12-26. [#8975](https://github.com/TheHPXProject/hpx/pull/8975), [#8996](https://github.com/TheHPXProject/hpx/pull/8996), [#8982](https://github.com/TheHPXProject/hpx/pull/8982), [#8981](https://github.com/TheHPXProject/hpx/pull/8981), [#8957](https://github.com/TheHPXProject/hpx/pull/8957) and [#8970](https://github.com/TheHPXProject/hpx/pull/8970) are on 2.1.0, the others wait for 2.2.0. [#8767](https://github.com/TheHPXProject/hpx/pull/8767) was closed in favor of [#8771](https://github.com/TheHPXProject/hpx/pull/8771) (2026-12-25).

| PR | what | milestone |
| --- | --- | --- |
| [#8975](https://github.com/TheHPXProject/hpx/pull/8975) | no shutdown hang when localities differ in their components (x86 host with riscv64 nodes) | 2.1.0 |
| [#8996](https://github.com/TheHPXProject/hpx/pull/8996) | the mailbox parcelports take peers that come and go, needed for AccretiX over the PCIe parcelport (5.10) | 2.1.0 |
| [#8982](https://github.com/TheHPXProject/hpx/pull/8982), [#8981](https://github.com/TheHPXProject/hpx/pull/8981) | report a normal leave to observers and suspect silent peers; tolerate a yielding object lock in `unmark_as_migrated()` | 2.1.0 |
| [#8957](https://github.com/TheHPXProject/hpx/pull/8957), [#8970](https://github.com/TheHPXProject/hpx/pull/8970) | thread stacks released when a worker is idle; no transparent huge pages on thread stacks (both measured on the X280 cores) | 2.1.0 |
| [#8869](https://github.com/TheHPXProject/hpx/pull/8869) | component storage: ask the storage if its answer was lost | 2.2.0 |
| [#8853](https://github.com/TheHPXProject/hpx/pull/8853) | delete pending [`named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194) objects when an owner is lost | 2.2.0 |
| [#8843](https://github.com/TheHPXProject/hpx/pull/8843) | return replenished credits when an AGAS name is unbound during a split | 2.2.0 |
| [#8830](https://github.com/TheHPXProject/hpx/pull/8830), [#8791](https://github.com/TheHPXProject/hpx/pull/8791), [#8789](https://github.com/TheHPXProject/hpx/pull/8789) | supervision: the seeded started event, observers before a peer restart, peer state until its last registry leaves | 2.2.0 |
| [#8765](https://github.com/TheHPXProject/hpx/pull/8765), [#8764](https://github.com/TheHPXProject/hpx/pull/8764) | abandon only calls before a peer fence; bounded termination probes | 2.2.0 |
| [#8769](https://github.com/TheHPXProject/hpx/pull/8769), [#8771](https://github.com/TheHPXProject/hpx/pull/8771) | TCP: asynchronous connects, bounded flush at shutdown, also with a frozen peer | 2.2.0 |
| [#8786](https://github.com/TheHPXProject/hpx/pull/8786) | cancel a pending AGAS symbol namespace subscription | 2.2.0 |

Open follow-up issues from stage 3, all 2.2.0: [#8762](https://github.com/TheHPXProject/hpx/issues/8762), [#8763](https://github.com/TheHPXProject/hpx/issues/8763), [#8772](https://github.com/TheHPXProject/hpx/issues/8772), [#8775](https://github.com/TheHPXProject/hpx/issues/8775) to [#8782](https://github.com/TheHPXProject/hpx/issues/8782), [#8784](https://github.com/TheHPXProject/hpx/issues/8784) and [#8785](https://github.com/TheHPXProject/hpx/issues/8785). [#8761](https://github.com/TheHPXProject/hpx/issues/8761) is closed; [#8783](https://github.com/TheHPXProject/hpx/pull/8783) is a pull request, merged.

### 6.2 Merged

The HPX pull requests that AccretiX, its studies or its stages needed or found, merged into HPX master (75 of them, dates in US Central time). Unless marked, they are on milestone 2.1.0.

**Localities that come and go, and supervision (stage 3)**

| PR | what | merged |
| --- | --- | --- |
| [#8717](https://github.com/TheHPXProject/hpx/pull/8717) | Give the explicit await_terminal() timeout in the supervision test room for a remote round trip | 2026-12-19 |
| [#8721](https://github.com/TheHPXProject/hpx/pull/8721) | Complete the calls still waiting when a locality disconnects | 2026-12-19 |
| [#8722](https://github.com/TheHPXProject/hpx/pull/8722) | Let register_observer return without waiting for its first notification | 2026-12-20 |
| [#8723](https://github.com/TheHPXProject/hpx/pull/8723) | Let each pass of supervision's failure detection wait at most poll_timeout | 2026-12-19 |
| [#8724](https://github.com/TheHPXProject/hpx/pull/8724) | Keep the names of supervision registries on locality 0 | 2026-12-20 |
| [#8725](https://github.com/TheHPXProject/hpx/pull/8725) | Bound the waits for other localities when a locality is removed | 2026-12-20 |
| [#8726](https://github.com/TheHPXProject/hpx/pull/8726) | Let supervision react when locality 0 is lost | 2026-12-20 |
| [#8727](https://github.com/TheHPXProject/hpx/pull/8727) | Supervision: discovery policy and auto-join | 2026-12-21 |
| [#8728](https://github.com/TheHPXProject/hpx/pull/8728) | Stop the supervision loops when the application shuts down | 2026-12-21 |
| [#8729](https://github.com/TheHPXProject/hpx/pull/8729) | Size the termination detection ring by the highest locality id | 2026-12-21 |
| [#8732](https://github.com/TheHPXProject/hpx/pull/8732) | Make the handler of fatal signals async-signal-safe | 2026-12-20 |
| [#8740](https://github.com/TheHPXProject/hpx/pull/8740) | Report a lost locality the same way everywhere | 2026-12-21 |
| [#8750](https://github.com/TheHPXProject/hpx/pull/8750) | Keep a locality alive for its peers while it discovers them | 2026-12-21 |
| [#8754](https://github.com/TheHPXProject/hpx/pull/8754) | Hold the work a locality receives before its thread manager runs | 2026-12-20 |
| [#8783](https://github.com/TheHPXProject/hpx/pull/8783) | Fix a lost terminate request in the set_thread_state test | 2026-12-20 |
| [#8803](https://github.com/TheHPXProject/hpx/pull/8803) | Don't hang or crash when two localities disconnect at the same time | 2026-12-21 |
| [#8809](https://github.com/TheHPXProject/hpx/pull/8809) | Don't wait without bound in wait_or_handle_timeout with an error code | 2026-12-21 |
| [#8811](https://github.com/TheHPXProject/hpx/pull/8811) | Fix the build of force_disconnect_unreachable_peers after [#8745](https://github.com/TheHPXProject/hpx/pull/8745) | 2026-12-20 |
| [#8818](https://github.com/TheHPXProject/hpx/pull/8818) | Keep supervision agents alive while delivering a notification | 2026-12-20 |
| [#8849](https://github.com/TheHPXProject/hpx/pull/8849) | Supervision: don't let a stuck observer delay the events for others | 2026-12-21 |
| [#8856](https://github.com/TheHPXProject/hpx/pull/8856) | Don't let lost localities block the shutdown of a locality | 2026-12-21 |
| [#8875](https://github.com/TheHPXProject/hpx/pull/8875) | Make the supervision failure-detection timeout configurable | 2026-12-22 |
| [#8883](https://github.com/TheHPXProject/hpx/pull/8883) | Name the lost locality in its error, and find names while a locality is being lost | 2026-12-22 |
| [#8899](https://github.com/TheHPXProject/hpx/pull/8899) | Never give out a locality id again once its locality has left | 2026-12-22 |
| [#8919](https://github.com/TheHPXProject/hpx/pull/8919) | Print progress lines in the discovery_lost_locality test | 2026-12-23 |

**Launching localities and naming them**

| PR | what | merged |
| --- | --- | --- |
| [#8698](https://github.com/TheHPXProject/hpx/pull/8698) | Launch processes and localities on another host | 2026-12-17 |
| [#8745](https://github.com/TheHPXProject/hpx/pull/8745) | Let a launched locality report its id to the launcher | 2026-12-20 |
| [#8755](https://github.com/TheHPXProject/hpx/pull/8755) | Launch a connecting locality without waiting for it to connect | 2026-12-20 |
| [#8887](https://github.com/TheHPXProject/hpx/pull/8887) | Give localities explicit names (hpx.locality_name) | 2026-12-24 |
| [#8895](https://github.com/TheHPXProject/hpx/pull/8895) | Fail the synchronous connecting-locality launch if the process exits early (milestone 2.2.0) | 2026-12-22 |

**Components, AGAS and migration (stages 3 and 6)**

| PR | what | merged |
| --- | --- | --- |
| [#8704](https://github.com/TheHPXProject/hpx/pull/8704) | Rewrite the component storage, and let AGAS hand deletions to the host of a component | 2026-12-18 |
| [#8730](https://github.com/TheHPXProject/hpx/pull/8730) | Don't throw when freeing a component that was lost with its locality | 2026-12-19 |
| [#8731](https://github.com/TheHPXProject/hpx/pull/8731) | Make migration robust against lost localities | 2026-12-21 |
| [#8802](https://github.com/TheHPXProject/hpx/pull/8802) | Move qualified_name_of to type_support, name value arguments and entities | 2026-12-21 |
| [#8806](https://github.com/TheHPXProject/hpx/pull/8806) | Create migratable objects on a target or in a storage directly | 2026-12-21 |
| [#8808](https://github.com/TheHPXProject/hpx/pull/8808) | Don't block on a remote locality in the symbol namespace | 2026-12-21 |
| [#8816](https://github.com/TheHPXProject/hpx/pull/8816) | Don't send decref requests on the thread destroying an id | 2026-12-20 |
| [#8861](https://github.com/TheHPXProject/hpx/pull/8861) | Record the type and the ids of stored components (milestone 2.2.0) | 2026-12-21 |
| [#8873](https://github.com/TheHPXProject/hpx/pull/8873) | Leave out the caller's admission check in dispatch_work for migratable targets | 2026-12-22 |
| [#8874](https://github.com/TheHPXProject/hpx/pull/8874) | Checkpoints of a component_storage, and a migratable storage | 2026-12-22 |
| [#8896](https://github.com/TheHPXProject/hpx/pull/8896) | Add hpx::get_plugin_factory for plugins of an application's own kinds | 2026-12-23 |
| [#8900](https://github.com/TheHPXProject/hpx/pull/8900) | Refuse the id of a locality in the component_storage client constructor | 2026-12-22 |
| [#8902](https://github.com/TheHPXProject/hpx/pull/8902) | Re-create stored components without knowing their type | 2026-12-23 |

**Parcels and parcelports (5.10)**

| PR | what | merged |
| --- | --- | --- |
| [#8640](https://github.com/TheHPXProject/hpx/pull/8640) | Give char its own type code in serialized data | 2026-12-16 |
| [#8641](https://github.com/TheHPXProject/hpx/pull/8641) | Share the mailbox of the GASNet and OpenSHMEM parcelports | 2026-12-17 |
| [#8661](https://github.com/TheHPXProject/hpx/pull/8661) | Cache the destination of parcels and look up message handlers without allocating | 2026-12-18 |
| [#8693](https://github.com/TheHPXProject/hpx/pull/8693) | Keep parcelports with the same priority apart, send directly in the mailbox parcelports | 2026-12-17 |
| [#8714](https://github.com/TheHPXProject/hpx/pull/8714) | Recognize the default write handler of parcels made in other modules | 2026-12-19 |
| [#8715](https://github.com/TheHPXProject/hpx/pull/8715) | Report failed TCP connects if node faults are tolerated | 2026-12-18 |
| [#8733](https://github.com/TheHPXProject/hpx/pull/8733) | Let a TCP locality advertise several addresses | 2026-12-19 |
| [#8882](https://github.com/TheHPXProject/hpx/pull/8882) | Give up on refused connects once the runtime runs, on any thread | 2026-12-22 |
| [#8901](https://github.com/TheHPXProject/hpx/pull/8901) | Report a message lost to a killed locality to its write handlers | 2026-12-23 |
| [#8904](https://github.com/TheHPXProject/hpx/pull/8904) | Optimize parcel encoding and decoding | 2026-12-24 |
| [#8923](https://github.com/TheHPXProject/hpx/pull/8923) | Encode parcels that need no first pass in one pass | 2026-12-24 |
| [#8928](https://github.com/TheHPXProject/hpx/pull/8928) | Let a mailbox transport send from private memory | 2026-12-24 |
| [#8945](https://github.com/TheHPXProject/hpx/pull/8945) | Let a mailbox transport write pages straight from the message | 2026-12-24 |
| [#8953](https://github.com/TheHPXProject/hpx/pull/8953) | Size the buffer of the one-pass parcel encode instead of reserving it | 2026-12-24 |
| [#8961](https://github.com/TheHPXProject/hpx/pull/8961) | Check the pages of a direct_tx transport before using them | 2026-12-24 |
| [#8993](https://github.com/TheHPXProject/hpx/pull/8993) | scheduling_loop: a worker that took over goes on with the background work | 2026-12-26 |

**Datapar and tuning (5.8)**

| PR | what | merged |
| --- | --- | --- |
| [#8652](https://github.com/TheHPXProject/hpx/pull/8652) | Add a datapar backend for the RISC-V vector extension | 2026-12-16 |
| [#8828](https://github.com/TheHPXProject/hpx/pull/8828) | Datapar backends: shared trait defaults, one namespace per backend, backend tags and capabilities, policies carry a backend | 2026-12-22 |
| [#8884](https://github.com/TheHPXProject/hpx/pull/8884) | Add benchmark_datapar_algorithms, a driver that other executors can use | 2026-12-22 |
| [#8886](https://github.com/TheHPXProject/hpx/pull/8886) | Name the chunk functions of the algorithms | 2026-12-22 |
| [#8890](https://github.com/TheHPXProject/hpx/pull/8890) | hpx_tune: areas added from outside the tool | 2026-12-22 |
| [#8894](https://github.com/TheHPXProject/hpx/pull/8894) | Executor kinds outside the core library register their chunking defaults | 2026-12-22 |
| [#8918](https://github.com/TheHPXProject/hpx/pull/8918) | Make lexicographical_compare's per-element function a function object | 2026-12-23 |

**The card, building and the runtime (5.11)**

| PR | what | merged |
| --- | --- | --- |
| [#8626](https://github.com/TheHPXProject/hpx/pull/8626) | Detect the target architecture when cross-compiling | 2026-12-16 |
| [#8680](https://github.com/TheHPXProject/hpx/pull/8680) | Build modules from other repositories as a part of HPX | 2026-12-18 |
| [#8683](https://github.com/TheHPXProject/hpx/pull/8683) | Add hpx::atomic_thread_fence | 2026-12-17 |
| [#8703](https://github.com/TheHPXProject/hpx/pull/8703) | Fix the -Wcast-align warnings of GCC on RISC-V | 2026-12-19 |
| [#8707](https://github.com/TheHPXProject/hpx/pull/8707) | Don't bind worker threads with --hpx:bind=none | 2026-12-18 |
| [#8766](https://github.com/TheHPXProject/hpx/pull/8766) | List all of HPX's CMake functions in .cmake-format.py, and check it in CI | 2026-12-21 |
| [#8846](https://github.com/TheHPXProject/hpx/pull/8846) | Name the dependency's file for private dependencies in pkgconfig files | 2026-12-21 |
| [#8949](https://github.com/TheHPXProject/hpx/pull/8949) | Add hpx.stacks.keep_resident: a resident part of recycled stacks | 2026-12-24 |
| [#8971](https://github.com/TheHPXProject/hpx/pull/8971) | Let tools/gdb/hpx.py show HPX threads' stacks on riscv64 | 2026-12-26 |

## 7. Getting started

Most of AccretiX can be developed and tested without a card.

1. **Without a card or a model:** build HPX master with [`HPX_WITH_DISTRIBUTED_RUNTIME`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_DISTRIBUTED_RUNTIME-BOOL), [`HPX_WITH_NETWORKING`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_NETWORKING-BOOL), [`HPX_WITH_PARCELPORT_TCP`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_PARCELPORT_TCP-BOOL), [`HPX_WITH_SUPERVISION`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_SUPERVISION-BOOL), [`HPX_WITH_FAULT_TOLERANCE`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_FAULT_TOLERANCE-BOOL) and [`HPX_WITH_FORCE_DISCONNECT`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_FORCE_DISCONNECT-BOOL) on, and [`HPX_WITH_VERIFY_LOCKS_BACKTRACE`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_VERIFY_LOCKS_BACKTRACE-BOOL) off. Then build AccretiX with `-DHPX_DIR=...` and run `ctest`. The scripted model answers deterministically, and every test checks that all answers are right.
2. **With a model:** add `-DACCRETIX_WITH_LLAMA=ON -DLLAMA_CPP_DIR=<llama.cpp, branch hpx-engine>`, and get Qwen3-4B Q8\_0 from Hugging Face (see the [README](https://github.com/TheHPXProject/AccretiX#with-a-language-model)).
3. **With simulated Tensix cores:** build HPX with the modules of hpx-blackhole-modules (`-DHPX_WITH_EXTERNAL_MODULES=<modules> -DHPX_WITH_TENSIX=ON`), sfpi 8.6.0 and ttsim 1.19.0, and AccretiX with `-DACCRETIX_WITH_TENSIX=ON`. The CI image `ghcr.io/thehpxproject/hpx-tensix` has all of it.
4. **On the card:** see [blackhole-card-setup](https://github.com/TheHPXProject/blackhole-card-setup) and the README's sections "Localities that come and go" and "On Tensix cores". Everything built for the nodes needs `-march=rv64gcv` (the README's section on building). Runs on the shared card are agreed with the maintainer first.

Good first contributions, roughly by size:

- The hang and the delay of `discovery_lost_locality` in HPX's CI (5.2).
- The MCP server over stdio ([step 21b](https://github.com/TheHPXProject/AccretiX/issues/23), 5.4).
- The conversation store ([step 21a3](https://github.com/TheHPXProject/AccretiX/issues/20), 5.3).
- A new kind of agent: the N-body agent, or one for a simulation of your own (5.9).
- [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html) on the Tensix cores through `par_simd.on(tensix_executor)`: the executor recognizing the named chunk functions of [hpx#8886](https://github.com/TheHPXProject/hpx/pull/8886) (5.8).
- The design note on Qwen3-4B's matrix products ([step 9](https://github.com/TheHPXProject/AccretiX/issues/26), 5.6), which needs knowledge of tt-metal and TT-NN.

## 8. Rules for contributions

- Every component follows the rules of section 2: ids on locality 0, migration support.
- New files carry `Copyright (c) 2026 TheHPXProject` and an SPDX header (BSL-1.0). CI checks REUSE compliance, clang-format and cmake-format.
- Each piece of work is a branch and a pull request. Changes HPX needs go to HPX as pull requests of their own, with a test.
- Tests that use the scripted model must give the same answers in every run, also with agents moved, parked and lost.
- Measurements and decisions go into the study, with the scripts that produced them.

## 9. What is not on GitHub

The card machine was back on 2026-12-23 at 08:18, froze again at 10:14 (two nodes streaming into each other's blocks through the uncached aliases) and was power-cycled that evening; it has been in use since. What was only on it:

- The AccretiX branch `agent-plugins` (the plugin library `accretix_heat`): rebased onto `main` and merged as [AccretiX#12](https://github.com/TheHPXProject/AccretiX/pull/12) (2026-12-23), on [hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896) (merged 2026-12-23).
- The results of the card runs started on 2026-12-22: never made. The machine went down during the check before the first round (5.10), and the check left no logs. The runs were redone on the evening of 2026-12-23 without the uncached aliases (calls, pingpong and the stencil on four nodes, completion reports, timing, the tuner); the parcelport through the uncached aliases was dropped ([hpx-blackhole-modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34) closed).
- Local builds, run directories, and local branches that were backups, integration-only merges or prototypes: kept in a backup off the machine, not on GitHub; nothing in them is needed to continue. A WIP prototype of the replay in hpx-blackhole-modules (before the split of the module) is among them.
- Not lost: the hub's rework for stage 3, the hub steps. Steps 1 to 6 ([`5ce8b21`](https://github.com/TheHPXProject/AccretiX/commit/5ce8b217ac0dde673eb6abf9a58fd8dc01523fc7) to [`9a94c8a`](https://github.com/TheHPXProject/AccretiX/commit/9a94c8aae9b14206fb28639589a08eba968a076a)) and step 9 ([`bf746ef`](https://github.com/TheHPXProject/AccretiX/commit/bf746eff912ad98c613300bf5fb6bde55ee681b3), branch [`stage-3-join-leave`](https://github.com/TheHPXProject/AccretiX/tree/stage-3-join-leave), merged through [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3)) are all in AccretiX's `main`.

## 10. Open decisions

These are the maintainer's to decide:

- Why HPX keeps the AGAS cache off for migratable components (since [`51b99b31f9`](https://github.com/TheHPXProject/hpx/commit/51b99b31f9c86e566ee83555cfbf95cb3e00e302), 2016), and whether that can change; it needs an investigation first.
- The order of the next large steps: the model on the Tensix cores, the MCP server with its state stores, or the N-body agent.
- The HPX problems of stage 3 without a fix: rows 7 and 11 were done on a local branch without a pull request, row 18 (`on_migrated` called under an AGAS lock) is open (5.2).
- The design of the MCP server's instances: a number per question from the server, rising instance numbers that the stores check, at most one instance at a time; proposed, not decided (5.4).

Decided on 2026-12-24:

- [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) stays in TheHPXProject's fork of llama.cpp until AccretiX is done; whether it goes upstream is decided then.
- The parcelport doesn't move to the uncached aliases ([hpx-blackhole-modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34) closed): they froze the card machine, and booting it after a hang needs the maintainer next to it.
- If locality 0 ends, everything restarts from the last checkpoint; the other localities may end, and their components continue elsewhere.
- Migration of components between the host (x86-64) and the card's nodes (RISC-V) is supported, but hasn't been tried yet (5.11).
