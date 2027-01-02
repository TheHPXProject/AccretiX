<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# AccretiX: the plan, where it stands, and what is missing

This is a living document. Whoever changes the state it describes (a step done, a pull request merged, a decision made) updates it in the same pull request, or on main right after it. Last updated 2027-01-02.

AccretiX has its core working: agents answer questions about two simulations on the host (the rod also on the card's four RISC-V nodes), survive localities that join, leave and are killed, and run their kernels on Tensix cores. With the language model on the card's Tensix cores, one node of the card has answered questions about the rod (2026-12-28), at 23 tokens/s with one conversation and 80 with eight; with one it is 33 since 2026-12-30. Started by the whole program, on a node as a locality of its own, the model was killed there and replaced, 27 s after the loss in the latest run, and all 8 questions were answered right (2026-12-30). The MCP server takes questions from other programs. Users can add agents with tools written in Python ([AccretiX#83](https://github.com/TheHPXProject/AccretiX/pull/83)). Missing are agents and the model on the card at the same time in localities of their own, going on from the checkpoints when locality 0 is lost (the server starts AccretiX again, but asks the open questions from the beginning), a third simulation and more cards. This document is for people who want to contribute: what AccretiX is meant to become, what works, what is missing, and where each missing piece starts.

Open work is tracked as [issues](https://github.com/TheHPXProject/AccretiX/issues); designs and measurements that the plan depends on are in [docs/](docs/).

## Contents

- [1. What AccretiX is](#1-what-accretix-is)
- [2. The structure](#2-the-structure)
- [3. The repositories](#3-the-repositories)
- [4. Where it stands: the stages](#4-where-it-stands-the-stages)
- [5. The workstreams in detail](#5-the-workstreams-in-detail)
  - [5.1 The agent system: hub, agents, coordinator, router](#51-the-agent-system-hub-agents-coordinator-router)
  - [5.2 Localities that come and go](#52-localities-that-come-and-go)
  - [5.3 Keeping state: conversation store, component storage, KV backup](#53-keeping-state-conversation-store-component-storage-kv-backup)
  - [5.4 The MCP server](#54-the-mcp-server)
  - [5.5 The language model](#55-the-language-model)
  - [5.6 The model's matrix products on the Tensix cores](#56-the-models-matrix-products-on-the-tensix-cores)
  - [5.7 The tools' kernels on the Tensix cores](#57-the-tools-kernels-on-the-tensix-cores)
  - [5.8 The datapar backend for the Tensix cores](#58-the-datapar-backend-for-the-tensix-cores)
  - [5.9 Simulations: rod, plate, and the missing third one](#59-simulations-rod-plate-and-the-missing-third-one)
  - [5.10 Communication: the network-on-chip parcelport, host and card](#510-communication-the-network-on-chip-parcelport-host-and-card)
  - [5.11 The card platform](#511-the-card-platform)
  - [5.12 More cards](#512-more-cards)
  - [5.13 Many agents and one model: compared with other systems](#513-many-agents-and-one-model-compared-with-other-systems)
- [6. HPX pull requests that AccretiX needs or uses](#6-hpx-pull-requests-that-accretix-needs-or-uses)
  - [6.1 Open](#61-open)
  - [6.2 Merged](#62-merged)
- [7. Getting started](#7-getting-started)
- [8. Rules for contributions](#8-rules-for-contributions)
- [9. Open decisions](#9-open-decisions)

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

![Host and card work as one machine for AI agents](docs/accretix-architecture.svg)

The same system as software: the parts, what they do for each other, and where they run.

![The agents work on the card, and the host keeps their work safe](docs/accretix-software.svg)

What the figure doesn't show: on the card, the model has run on one node only, in one program with the agents, and in a locality of its own with the agents on the host. There it was killed while idle and replaced, and it has saved its conversations in the KV store and brought them back (5.6). Agents on the other nodes at the same time, killing the model at work, and a killed model whose conversations come back from the KV store are still to do. The table below has the state of each part.

The card-to-card link and more cards are planned, not built. The MCP server is built as a first version; it starts AccretiX again if it fails, on machines without a card (5.4). The model sends its KV cache to the KV store behind `--model-kv-store` (5.3), and the model of a hub that replaces a lost one imports the conversations from it. With `--model-kv-unified` all conversations share one cache, and with `--model-kv-store` those the engine evicts for room go to the store and come back from it at their next turn. Host and card can talk over PCIe through the blackhole parcelport since [hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40) (2026-12-25), and a real application (HPX's `1d_stencil_8`) runs over it on the host and all four nodes, twice as fast as over TCP; but AccretiX's runs still use TCP, through the card's virtual network, between host and nodes and among the nodes. For now the host must not take part in the blackhole parcelport on the card, until the end of a host has been tried there step by step (5.10). The blackhole parcelport (5.10) takes localities that come and go ([hpx#8996](https://github.com/TheHPXProject/hpx/pull/8996) and [hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42), both merged 2026-12-27), tested with files in the place of the card's memory; on the card that hasn't run yet.

| part | what it does | where it runs | state |
| --- | --- | --- | --- |
| specialist agents and their coordinator | answer the questions, each with its own instructions and tools | host and RISC-V nodes; they migrate between localities (between host and card not tried yet) | rod, plate and coordinator work, and agents from Python files ([AccretiX#83](https://github.com/TheHPXProject/AccretiX/pull/83)); a third simulation is missing |
| hub | takes questions, creates agents, places them, keeps their conversations, re-creates lost ones | its own locality, restarted elsewhere if lost | works; on a locality of its own ([AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8)), by default if there is a language model ([AccretiX#62](https://github.com/TheHPXProject/AccretiX/pull/62)) |
| language model | serves all agents in one batch, in the HPX engine of llama.cpp (from [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp)) | host, or a node of the card with its matrix products on the Tensix cores, in one program with the agents or on a locality of its own | works on the host, on a locality of its own by default, and is replaced when that is lost; too slow on the X280 cores (0.48 tokens/s); on the Tensix cores, in tests on one node, about 0.04 s per token, and 0.79 s for a prompt of about 630 tokens; on a locality of its own there, replaced after a kill while idle (5.6) |
| simulation kernels | the arithmetic of the tools | X280 or Tensix cores, chosen per call | rod and plate work on the host and on simulated Tensix cores; on the card the rod, the plate not yet |
| session backup (KV store) | keeps a copy of the model's KV cache, so sessions resume without recomputation | host | the store component ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)), used by the model behind `--model-kv-store` ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)), and as the target of conversations evicted from a shared cache ([AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)); with checkpoints, from which a lost store is created again ([AccretiX#71](https://github.com/TheHPXProject/AccretiX/pull/71), [AccretiX#72](https://github.com/TheHPXProject/AccretiX/pull/72)) |
| conversation store | keeps every conversation on another locality, so work resumes after any failure | host | on the state locality, read by a hub that replaces a lost one ([AccretiX#20](https://github.com/TheHPXProject/AccretiX/issues/20)); with checkpoints as well ([AccretiX#70](https://github.com/TheHPXProject/AccretiX/pull/70), [AccretiX#72](https://github.com/TheHPXProject/AccretiX/pull/72)) |
| MCP server | takes questions from other programs, starts AccretiX instances, replaces a failed one | host, outside AccretiX | takes questions over standard input and output, over HTTP on the same machine, or over HTTPS from others, and starts one instance, again if it fails, not yet with a card (5.4) |

Rules that hold for every component:

- **All components are managed on locality 0 (running on the x86 host).** Every component is created with [`hpx::new_<T>`](https://docs.hpx.dev/latest/html/libs/full/runtime_components/api/new_hpx_new.html)`(`[`hpx::named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194)` (where,  `[`hpx::find_root_locality()`](https://docs.hpx.dev/latest/html/libs/full/runtime_distributed/api/find_all_localities_hpx_find_root_locality.html)`))` and derives from [`hpx::components::migration_support<...>`](https://docs.hpx.dev/latest/html/libs/full/components_base/api/migration_support.html), so its id outlives the locality it lives on. No AGAS names for the hub: a new hub takes over the old id from stored state.
- **An agent is a migratable component; a locality is a place where agents live.** The host creates agents, so the host manages their names, and migrates them.
- **Localities on the card are fully dynamic.** None has to exist when the host starts. They are launched over ssh (HPX's [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html)) and watched by HPX's supervision.
- **The card decides about the Tensix kernels, not the host.** No AI kernels are written here; Tenstorrent's kernels are reused, with as little of our own as possible.
- **Linux stays on the X280 cores.**

## 3. The repositories

AccretiX itself is one repository. What it is built from and runs on lives in six others, all of TheHPXProject:

| repository | what is in it |
| --- | --- |
| [TheHPXProject/AccretiX](https://github.com/TheHPXProject/AccretiX) | the demonstrator: hub, agents (their kinds as plugin libraries), tools, model component, the KV store, the rod and plate kernels, tests, CI |
| [TheHPXProject/hpx](https://github.com/TheHPXProject/hpx) | HPX: supervision, component storage, migration, [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html), parcelports, the datapar algorithms |
| [TheHPXProject/hpx-blackhole-modules](https://github.com/TheHPXProject/hpx-blackhole-modules) | external HPX modules for the card: [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) (the Tensix cores), [`tensix_execution`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/tensix_execution) and [`tensix_algorithms`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/tensix_algorithms) (datapar on the Tensix cores), [`parcelport_blackhole`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/full/parcelport_blackhole) (a parcelport over the card's network-on-chip, and between host and card over PCIe) |
| [TheHPXProject/llama.cpp](https://github.com/TheHPXProject/llama.cpp), branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) | our fork: llama.cpp with the HPX continuous-batching engine (from byekrang/llama.cpp, see below) and [`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251) (llama.cpp's compute threads as HPX threads), the session parts and evictions for the KV store, and [`ggml-tensix`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine/ggml/src/ggml-tensix): a ggml backend for the Tensix cores, emulated on the host or replaying recorded programs on the card (5.6) |
| [TheHPXProject/tt-metal](https://github.com/TheHPXProject/tt-metal), branch [`hpx/v0.85.0-rc1`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1) | tt-metal with the export of command lists and the replay library [`tt_metal_replay`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1/tt_metal/replay) |
| TheHPXProject/blackhole-card-setup (not public yet) | what the card needs: Linux on the four nodes, the host in their network, the `bh_nodes` kernel module, sfpi and ttsim |
| [TheHPXProject/rvv](https://github.com/TheHPXProject/rvv) | the RVV SIMD library behind HPX's RVV datapar backend |

Two repositories of others served as the basis for parts of these. They aren't part of AccretiX themselves: what it uses of them was taken over into our fork of llama.cpp and developed further there.

| repository | what is based on it |
| --- | --- |
| [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp), branch [`hpx-run-level-analyzer`](https://github.com/byekrang/llama.cpp/tree/hpx-run-level-analyzer) | our fork of llama.cpp: its HPX continuous-batching engine is the work of bitaY ([@byekrang](https://github.com/byekrang)) and Ashk, whose repository also has the design notes and experiments; on top of [ggml-org/llama.cpp](https://github.com/ggml-org/llama.cpp); MIT |
| [RohanOnKeys/InferX](https://github.com/RohanOnKeys/InferX) | the KV backup: the approach of its measurements, and the engine's export and import of session ranges, by rohan ([@RohanOnKeys](https://github.com/RohanOnKeys)) ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7), 5.3); BSL-1.0, like HPX |

## 4. Where it stands: the stages

Four of the eight stages are done and three are in progress; more cards haven't started.

|  | stage | state | what it means | sections |
| --- | --- | --- | --- | --- |
| <a id="stage-1"></a>1 | hub, agents, tools and a scripted model, on one machine | Done | 30 of 30 answers on 1, 2 and 4 localities, with agents moved, parked and lost; the same output in every run | [5.1](#51-the-agent-system-hub-agents-coordinator-router) |
| <a id="stage-2"></a>2 | the HPX engine of llama.cpp (from [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp)) with a small model, as a component | Done | [AccretiX#1](https://github.com/TheHPXProject/AccretiX/pull/1): [Qwen3-4B](https://huggingface.co/Qwen/Qwen3-4B-GGUF) (Q8\_0) 30 of 30 in 380 s, [Qwen3-1.7B](https://huggingface.co/Qwen/Qwen3-1.7B-GGUF) 22 of 30. With [`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251) ([AccretiX#6](https://github.com/TheHPXProject/AccretiX/pull/6)) six questions take 85 to 90 s instead of 173 to 197 s | [5.5](#55-the-language-model) |
| <a id="stage-3"></a>3 | localities that start, join, leave and are killed, on the card | Done | [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3): 42 of 42 runs right on the card (host and four nodes). The 18 HPX problems it found are fixed in HPX master, the last two with [hpx#8982](https://github.com/TheHPXProject/hpx/pull/8982) (5.2). Open: the same with Tensix cores ([step 7f](https://github.com/TheHPXProject/AccretiX/issues/19)) | [5.2](#52-localities-that-come-and-go), [5.10](#510-communication-the-network-on-chip-parcelport-host-and-card), [5.11](#511-the-card-platform) |
| <a id="stage-4a"></a>4a | the tools' kernels on the Tensix cores | Done | [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3), [#5](https://github.com/TheHPXProject/AccretiX/pull/5): rod and plate, chosen per call, bit-exact on both sides; the rod 30 of 30 on every node of the card, the plate so far on simulated Tensix cores (ttsim), not on the card | [5.7](#57-the-tools-kernels-on-the-tensix-cores), [5.8](#58-the-datapar-backend-for-the-tensix-cores) |
| <a id="stage-4b"></a>4b | the model's matrix products on the Tensix cores | In progress | TT-NN's matrix product replayed from the nodes, bit-exact. The ggml backend is in our fork of llama.cpp ([llama.cpp#43](https://github.com/TheHPXProject/llama.cpp/pull/43)). In tests on the card (2026-12-27) a node ran Qwen3-4B on the Tensix cores, all 36 layers, the output layer and picking the token: the CPU's tokens, 49 to 53 ms each. AccretiX has run with the backend on its emulated engine and in the simulator of the card, with the same answers as on the CPU, and on the card (2026-12-28), in one process on a node: 8 of 8 questions right with 1, 4 and 8 conversations. With the model in a locality of its own on a node, started from the host: 8 of 8 right in all its runs since 2026-12-29; in the latest one with a kill, the next model was there 27 s after it. Now: faster replies (5.6), and the runs on the card that are left ([AccretiX#30](https://github.com/TheHPXProject/AccretiX/issues/30)) | [5.6](#56-the-models-matrix-products-on-the-tensix-cores) |
| <a id="stage-5"></a>5 | several kinds of agents | In progress | rod, plate, router and coordinator done ([AccretiX#5](https://github.com/TheHPXProject/AccretiX/pull/5), [#7](https://github.com/TheHPXProject/AccretiX/pull/7)); agents from Python files built ([#83](https://github.com/TheHPXProject/AccretiX/pull/83)); the N-body agent is missing | [5.1](#51-the-agent-system-hub-agents-coordinator-router), [5.9](#59-simulations-rod-plate-and-the-missing-third-one) |
| <a id="stage-6"></a>6 | a long-running AccretiX behind an MCP server, surviving the loss of any locality | In progress | the hub and the model on localities of their own, replaced when they are lost ([AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8), [AccretiX#44](https://github.com/TheHPXProject/AccretiX/pull/44), [AccretiX#62](https://github.com/TheHPXProject/AccretiX/pull/62)), and steps through supervision; the conversation store on the state locality ([AccretiX#57](https://github.com/TheHPXProject/AccretiX/pull/57)); checkpoints of both stores, from which lost ones are created again ([AccretiX#70](https://github.com/TheHPXProject/AccretiX/pull/70) to [#72](https://github.com/TheHPXProject/AccretiX/pull/72)); the KV backup is wired to the model ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17), [AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)), and the MCP server takes questions over standard input and output ([AccretiX#60](https://github.com/TheHPXProject/AccretiX/pull/60)), over HTTP on the same machine, and over HTTPS from others; it starts AccretiX again if locality 0 is lost ([AccretiX#105](https://github.com/TheHPXProject/AccretiX/pull/105)). Missing is continuing from the checkpoints | [5.2](#52-localities-that-come-and-go), [5.3](#53-keeping-state-conversation-store-component-storage-kv-backup), [5.4](#54-the-mcp-server) |
| <a id="stage-7"></a>7 | more cards in one program | Not started | waits for the second card to be installed | [5.12](#512-more-cards) |

"Step N" in the rest of this document is the number a piece of work had in the planning; each open step links to its [issue](https://github.com/TheHPXProject/AccretiX/issues), each finished one to the pull request that did it. The last column links each stage to the workstreams of section 5 that carry it, and each workstream names its stages. The "hub steps" were the rework of the hub for stage 3, all merged through [AccretiX#3](https://github.com/TheHPXProject/AccretiX/pull/3) and [AccretiX#11](https://github.com/TheHPXProject/AccretiX/pull/11). Issues marked [good first issue](https://github.com/TheHPXProject/AccretiX/labels/good%20first%20issue) or [help wanted](https://github.com/TheHPXProject/AccretiX/labels/help%20wanted) are open to everybody, and nearly all of them need no card.

## 5. The workstreams in detail

Twelve workstreams, each with what is done, what is missing, where to start, and what it depends on.

### 5.1 The agent system: hub, agents, coordinator, router

*Stages [1](#stage-1) and [5](#stage-5) of the [table in section 4](#4-where-it-stands-the-stages). HPX's part: [section 6.2](#62-merged), "Components, AGAS and migration".*

**Done**

- [`src/agents/agent.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent.cpp): an agent is a migratable component. One step asks the model, runs the tool, and records where its kernel ran.
- [`src/agents/definition.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp): what makes one kind of agent different from another, its instructions and tools, with versions ([AccretiX#4](https://github.com/TheHPXProject/AccretiX/pull/4)); a base class for all agents.
- [`src/agents/router.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/router.cpp): the model decides which kind of agent gets a question (`--kind=auto`). With reworded tool descriptions, Qwen3-4B routes none of 24 reworded questions wrong (12 before: all 12 about the rod went to the plate), and none of 24 with other nouns (4 before).
- [`src/agents/hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp): the hub is a component with [`ask(question, kind, key, number)`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L251) and [`finish()`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L262). It takes questions one by one, and answers a question with a known key ([`question_key{owner, name}`](https://github.com/TheHPXProject/AccretiX/blob/c7ae60ace48b64099c32ee9365b84802d690889a/src/agents/hub.hpp#L97)) without a second agent, so a coordinator that is lost and continued doesn't ask twice ([AccretiX#7](https://github.com/TheHPXProject/AccretiX/pull/7)).
- The coordinator ([`coordinator.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/coordinator.cpp)): AccretiX makes it for the kinds of agents that are there, if there are two or more ([AccretiX#90](https://github.com/TheHPXProject/AccretiX/pull/90), merged 2026-12-30). It has a tool `ask_<kind>_agent(question)` for each kind, also for those from Python files, and `answer`. It never asks another agent that coordinates. It can ask several agents at the same time and waits for all answers ([AccretiX#154](https://github.com/TheHPXProject/AccretiX/pull/154), merged 2027-01-02, the first step of [AccretiX#153](https://github.com/TheHPXProject/AccretiX/issues/153)); going on as soon as there are enough good answers, by default one, is the second step and open. [`questions/both.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/both.txt) has twelve questions about a rod and a plate, of which Qwen3-4B answers 11 right. If the question is how much *colder* something is, the model sometimes gives the right number with the wrong sign.
- **What an agent is made of** (agreed 2026-12-21): an [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent_base.hpp) component with `save` and `stop`, and one agent class whose kinds differ only by their definitions ([AccretiX#4](https://github.com/TheHPXProject/AccretiX/pull/4)).
- **Agents as plugins** (decided 2026-12-22): kinds of agents in plugin libraries, through `hpx::get_plugin_factory` ([hpx#8896](https://github.com/TheHPXProject/hpx/pull/8896)). The rod and the plate are the plugin library `accretix_heat`, loaded from `lib/hpx` next to the program ([AccretiX#12](https://github.com/TheHPXProject/AccretiX/pull/12), 2026-12-23). The coordinator is in AccretiX itself, as it has to know all kinds.
- **Failing tools** ([AccretiX#80](https://github.com/TheHPXProject/AccretiX/pull/80), merged 2026-12-29): a tool that fails while its agent is fine gives an error in the conversation, which the model can react to. If a locality is lost while a coordinator waits for another agent, the step is done again. A step that fails three times although no locality was lost, for instance because a tool hangs, ends the question with the reason.
- **Tools written in Python,** as code that users provide: a first version is there ([AccretiX#83](https://github.com/TheHPXProject/AccretiX/pull/83), merged 2026-12-29), tested on x86. The agent's locality loads Python as a library and calls the tool as a function on an HPX thread, without a Python process of its own.
  - **What works:** `--python-tools=FILE[,FILE]` (a build with `ACCRETIX_WITH_PYTHON`) makes a kind of agent from each file. An exception in a tool becomes an error that the model reads, as for the other tools. Several agents run their tools at the same time: 20 calls that compute took 0.106 s together, one alone 0.105 s. Such an agent is also offered over MCP, like the others: Qwen3-0.6B answered 3 of 3 questions of the example `examples/cooling.py` that were asked this way. The CI gets a Python of its own for the tests, all but this last one, which needs the language model and MCP in one build.
  - **Bindings:** [pybind11](https://github.com/pybind/pybind11), which supports both running Python inside a C++ program and several interpreters in one process; [nanobind](https://github.com/wjakob/nanobind) supports neither.
  - **Python:** 3.14.1 or newer, as older ones can't be told where the stack of an HPX thread ends. For tools at the same time it has to be the [free-threaded build](https://docs.python.org/3/howto/free-threading-python.html), which is separate from the default one; with the default one they run one after the other. Importing a module that isn't marked as ready for it switches the lock on again.

  The interface is a function with type hints and a docstring, as the MCP Python SDK, LangChain and the OpenAI Agents SDK have it:

  ```python
  from accretix import tool

  @tool
  def cooling_time(length: float, material: str) -> float:
      """Time in seconds until the rod has cooled to 10 % of its start value.

      Args:
          length: length of the rod in meters
          material: copper, steel or aluminum

      Examples:
          How long does a copper rod of 1 m take to cool down?
          When has the steel bar lost most of its heat?
      """
  ```

  The function's name and docstring become the name and the descriptions that the model reads; `float`, `int` and `str` become the parameter types `number`, `integer` and `string` of [`struct tool`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp). The return value is the step's result, an exception its error. Python's own `inspect` and `typing` are enough to read this, and the function can be tested without AccretiX. Parameters are numbers and texts, the result is one number, as for the other tools today.

  A file with such tools is a kind of agent of its own, for which AccretiX makes a [definition](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp) and no new component: the description is the docstring of the file, or that of its tool; the version is a checksum of the file, so that a saved conversation only goes on with the same tools. The coordinator can ask such an agent like any other.

  Two examples:

  1. **The first test:** `sum` and `get_weather` from [`basic_tool.py`](https://github.com/modelcontextprotocol/python-sdk/blob/main/examples/snippets/servers/basic_tool.py) of the MCP Python SDK (MIT), with only the import and the decorator changed: tools written for MCP can be brought along. `sum` takes two integers and gives one, and works. `get_weather` (its weather is made up, it needs no network) has a parameter with a default value and gives a text, which is missing.
  2. **The example for users,** also for demonstrations on the card: `cooling_time`, a calculation of our own, with example questions.
- Tests in [`tests/`](https://github.com/TheHPXProject/AccretiX/tree/main/tests): [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/agent_base_test.cpp), [`coordinator`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/coordinator_test.cpp) (with a fake hub), [`definitions`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/definition_test.cpp), [`hub`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/hub_test.cpp), [`rod_script`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/rod_script_test.cpp), the demo runs ([`demo.*`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/CMakeLists.txt)) and the tests with Tensix cores ([`tensix.*`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/tensix/CMakeLists.txt)); the README's [section on tests](README.md#tests) has them all.

**Merged: [AccretiX#8](https://github.com/TheHPXProject/AccretiX/pull/8)** (2026-12-23, [`cac9f4c`](https://github.com/TheHPXProject/AccretiX/commit/cac9f4c23497bb0bb372c8040e1ad2e6b0720a55))

- The model, the hub and the references to the agents are managed on locality 0.
- The hub runs on a locality of its own and is started again on another one if that locality is lost. It finds the started localities from any locality.
- The started localities hand out their epochs. Every step of an agent goes through supervision's [`dispatch_work`](https://docs.hpx.dev/latest/html/components/supervision_dispatch/docs/index.html#_CPPv4I0DpEN3hpx11supervision13dispatch_workEDcRKN3hpx7id_typeENSt8uint64_tEDpRR2Ts) with the epoch of its target, so a step to a lost or fenced locality fails with a lost-locality error instead of hanging, and the hub moves the agent on.
- Steps are awaited with a timeout, so a locality that stops answering without being reported lost doesn't stall a question.
- Needs HPX master with [hpx#8873](https://github.com/TheHPXProject/hpx/pull/8873) (merged).

**Merged: [AccretiX#9](https://github.com/TheHPXProject/AccretiX/pull/9)** (2026-12-23, [`3a9ff6f`](https://github.com/TheHPXProject/AccretiX/commit/3a9ff6f6f68515a97eca78fec94879aca0c7d588)): the hub's component storage is created with [`hpx::new_`](https://docs.hpx.dev/latest/html/libs/full/runtime_components/api/new_hpx_new.html) and [`named_target`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/full/distribution_policies/include/hpx/distribution_policies/named_target_distribution_policy.hpp#L194) on locality 0. HPX requires it since [hpx#8900](https://github.com/TheHPXProject/hpx/pull/8900) (merged 2026-12-22), which makes the old constructor throw.

**Missing**

- **The hub as an agent** ([step 21a4](https://github.com/TheHPXProject/AccretiX/issues/21)): the hub derives from [`agent_base`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/agents/agent_base.hpp#L110) and can migrate.
- **Still to try with plugins:** a kind of agent with a component of its own (`ACCRETIX_REGISTER_AGENT_COMPONENT` exists, no kind uses it yet).
- **Time limits for tools:** a tool can have a limit (`time_limit` of [`struct tool`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp), `@tool(time_limit=30)` in Python). After that the model reads an error and the agent goes on, while the late call runs on with data of its own. Without a limit, a tool that hangs is noticed only after `--step-timeout` (600 s). Missing: ending the late call itself, which HPX can't do for code that doesn't cooperate, so each one keeps a worker thread if it computes or blocks.
- **Tools that must not run twice:** a tool can say so (`may_run_twice` of `struct tool`, `@tool(may_run_twice=False)` in Python; a step of [AccretiX#98](https://github.com/TheHPXProject/AccretiX/issues/98), added by [AccretiX#135](https://github.com/TheHPXProject/AccretiX/pull/135)). The agent then announces each call, and runs it only once the hub has saved that. If agent or hub are lost afterwards, the model reads that nobody knows whether the tool has run, and AccretiX doesn't repeat the call. Missing: the same for questions that start from the beginning, which are those of coordinators after a lost hub ([AccretiX#37](https://github.com/TheHPXProject/AccretiX/issues/37)), and all if hub and store are lost at the same time or AccretiX is started again ([AccretiX#69](https://github.com/TheHPXProject/AccretiX/issues/69)).
- **Trained models (ONNX) as tools**, and ONNX Runtime computing on HPX's threads: proposed, nothing built yet ([AccretiX#143](https://github.com/TheHPXProject/AccretiX/issues/143)).
- **More for the tools written in Python** ([AccretiX#114](https://github.com/TheHPXProject/AccretiX/issues/114)) (above):
  - **tools with data of their own** ([AccretiX#93](https://github.com/TheHPXProject/AccretiX/pull/93), merged 2026-12-30): a file can have a class with `@agent`, whose methods with `@tool` are the tools, and each agent gets an object of it. After each call, the object is pickled and saved in the agent's conversation with the result, so it goes along when the agent moves, is parked, or continues after a loss, always as it was after the last saved step. A call that fails changes nothing. The object can have 64 KB when it is saved; a larger one, or one that can't be pickled, is an error that the model reads. Unpickling can run code, so AccretiX only does it with data from its own localities and stores. A call takes about 14 µs with little data and 24 µs with 60 KB, 4 µs without data. Functions with `@tool` stay as they are, for tools without data;
  - parameters with default values, and results that are texts or structures (step 21e in 5.4 needs them as well) ([AccretiX#106](https://github.com/TheHPXProject/AccretiX/issues/106));
  - the nodes of the card, after the model runs there as part of AccretiX;
  - sending the file to the other localities: today each one reads it under the same path;
  - an interpreter for each file, isolated from the others; modules that don't support that, NumPy for instance, need the shared one;
  - Python code that asks other agents and waits for them, which has to detach from Python meanwhile.
- **Wrong results of tools** ([AccretiX#98](https://github.com/TheHPXProject/AccretiX/issues/98), lower priority): a tool that fails gives an error, but a wrong number without an error is used as it is. HPX has what is needed, in its modules [`resiliency`](https://github.com/TheHPXProject/hpx/tree/master/libs/core/resiliency) and [`resiliency_distributed`](https://github.com/TheHPXProject/hpx/tree/master/libs/full/resiliency_distributed) ([the idea and first measurements](https://arxiv.org/abs/2004.07203)):
  - **check and repeat** (`async_replay_validate`), first: a tool can bring a check of its result, for instance that no point of the rod is hotter than its hottest start or boundary value. If it fails, the call runs again, and after a few times the model gets an error instead of the number;
  - **compute twice and compare** (`async_replicate_vote`), as an option: for instance on a Tensix core and on the CPUs, where the same fault is unlikely. It needs a tolerance, as the two round differently, and with two results it shows only that one of them is wrong.

  Only for tools that may run twice: not for those with data of their own, or that change something outside. For a lost process this adds little: there the agent goes on from its saved state.
- **Agents described as in [A2A](https://github.com/a2aproject/A2A)** (Agent2Agent, Apache-2.0, version 1.0.1) ([AccretiX#113](https://github.com/TheHPXProject/AccretiX/issues/113)), the open protocol between agents. Its [agent card](https://github.com/a2aproject/A2A/blob/main/specification/a2a.proto) has a name, a description, a version and a list of skills, and each skill an id, a name, a description, tags and example questions. With tools written in Python, the file gives the card, each function a skill, and the `Examples:` of its docstring the skill's examples. The router reads them with the description. The rod, the plate and the coordinator get such cards, too. When a file is loaded, AccretiX sends its examples through the router and warns if one goes to another agent. This is about the description only: agents of other programs could ask AccretiX's through the protocol itself later, next to MCP, which connects a program to tools.
- **Services as classes of their own:** the model, the KV store and the conversation store ([step 21a3](https://github.com/TheHPXProject/AccretiX/issues/20)) are components of their own; an owner of the card is missing.
- A router that chooses between implementations of the same problem ([AccretiX#109](https://github.com/TheHPXProject/AccretiX/issues/109)).
- The hub's role name `/0/accretix/hub`.
- Parking agents whose conversation the engine has evicted ([AccretiX#50](https://github.com/TheHPXProject/AccretiX/issues/50)).
- **Overload** ([AccretiX#86](https://github.com/TheHPXProject/AccretiX/issues/86)): the hub takes any number of questions. An agent that waits for a place of the model isn't given up as long as the places change hands, and the request of one that is given up is cancelled. Missing: the size of the cache decides how many requests are admitted, and a limit for the questions that wait. See 5.13.
- Stable handles for rebuilt agents (proposed: AGAS names `/0/agents/<n>`) ([AccretiX#109](https://github.com/TheHPXProject/AccretiX/issues/109)).
- With started localities, the hub places agents only on them (`next_place` in [`hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp)); localities of `-l 4` then get no agents ([AccretiX#109](https://github.com/TheHPXProject/AccretiX/issues/109)).
- A strict mode for leaving (`--strict-leave`, with an exit code of its own), so the 5 s guard on a locality's leave can't hide a hang ([AccretiX#109](https://github.com/TheHPXProject/AccretiX/issues/109)).

**Where to start:** [`src/agents/hub.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/hub.cpp) and [`agent.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/agent.cpp), and the tests [`hub_test.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/hub_test.cpp) and [`coordinator_test.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/coordinator_test.cpp). The scripted model (`--think-us`) makes every run deterministic and needs no GPU or model file.

### 5.2 Localities that come and go

*Stages [3](#stage-3) and [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- [`src/agents/localities.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/localities.cpp) starts localities while the program runs (`--start-localities`, on this machine or over ssh with `--hosts`) and adds them to HPX's supervision. It notices when they are gone, lets them leave (`--leave-every`), kills them for tests (`--kill-every`) and replaces them (`--replace-gone`). Agents on a lost locality continue elsewhere from their last step.
- Stage 3 found 18 problems in HPX, all fixed on HPX's master since ([section 6.2](#62-merged), "Localities that come and go, and supervision" and the groups after it). HPX can now disconnect a locality while calls are waiting, shut down although others were killed or have left, and migrate components while localities are lost. It notices a loss in bounded time, that of locality 0 as well, and suspects a silent locality after half the detection time.
- Every started locality ends when locality 0 is gone ([AccretiX#81](https://github.com/TheHPXProject/AccretiX/pull/81)), and AccretiX ends in order if a locality can't be started ([AccretiX#100](https://github.com/TheHPXProject/AccretiX/pull/100)).
- **The hub and the language model on localities of their own by default** ([AccretiX#62](https://github.com/TheHPXProject/AccretiX/pull/62), 2026-12-27): locality 0 starts and watches them, and has little else that can fail. If no new model can be created after a loss, the questions end with an error instead of waiting forever ([AccretiX#63](https://github.com/TheHPXProject/AccretiX/pull/63)).

**Missing**

- **Hub step 7 on the card:** [`hpx::finalize`](https://docs.hpx.dev/latest/html/libs/full/init_runtime/api/finalize_hpx_finalize.html) ending the started localities ([AccretiX#11](https://github.com/TheHPXProject/AccretiX/pull/11), merged 2026-12-23; all 31 tests of that time passed against HPX master `474bfc52d0` on a cluster node, the 9 with started localities in 10 of 10 rounds) is still to be run on the card, as part of [step 7f](https://github.com/TheHPXProject/AccretiX/issues/19).
- **Stage 3 with Tensix cores on the card** ([step 7f](https://github.com/TheHPXProject/AccretiX/issues/19)): kills, parks and moves of agents that hold Tensix cores, and the time to recover.
- A limit for restarts: a hub or a model that crashes again and again is started again without end ([AccretiX#107](https://github.com/TheHPXProject/AccretiX/issues/107)).
- **The model's locality sometimes hung while it left** ([AccretiX#138](https://github.com/TheHPXProject/AccretiX/issues/138), closed 2027-01-01): three bugs in how HPX shuts down. All are fixed in HPX's master ([hpx#9221](https://github.com/TheHPXProject/hpx/pull/9221), [hpx#9235](https://github.com/TheHPXProject/hpx/pull/9235), [hpx#9236](https://github.com/TheHPXProject/hpx/pull/9236)). With the first version of the last fix and the other two, 10,780 starts on cluster nodes and nine runs on the card ended without a hang. With the merged versions it was 4,367 starts on cluster nodes, again without a hang.
- **Ending a lost locality for certain:** supervision takes a locality for lost when it doesn't answer, but its process may still run. Locality 0 ends that process, on another machine over a second ssh connection, and starts a new hub, a new model or new stores only where no lost one can still run. Built and tested on a cluster node ([AccretiX#78](https://github.com/TheHPXProject/AccretiX/pull/78), merged). A model on the card needs this before the next one may use the card.
- **A loss while the program starts** ([AccretiX#94](https://github.com/TheHPXProject/AccretiX/pull/94), merged 2026-12-30): a locality that is lost before it has connected is started again, and the hub's creation survives the loss of the stores, the model or its own locality. Before, such a loss ended the program without answers. Found by killing localities at random times. A locality lost during `hpx::finalize`, after all answers are printed, keeps the program from ending; fixed in [HPX#9172](https://github.com/TheHPXProject/hpx/pull/9172) (merged 2026-12-30).
- **A replacement at once** ([AccretiX#97](https://github.com/TheHPXProject/AccretiX/pull/97), merged 2026-12-30): a new locality no longer waits up to 5 s for the goodbye of a lost one whose process has certainly ended: 0.31 s instead of 5.21 s until it is there, measured on one machine. The wait stays with `--hold-card`, and if a machine involved has a card. All localities need an HPX with [hpx#9148](https://github.com/TheHPXProject/hpx/pull/9148).
- **The next model gets the same prompts** ([AccretiX#99](https://github.com/TheHPXProject/AccretiX/pull/99), merged 2026-12-30): the texts of the model's replies were known only to the model, so after a loss the next one wrote the earlier calls in another form, and the cache it had imported from the KV store no longer fitted. The texts now go with the conversation. Measured on the CPUs with a small model, one run each: the prompts after the loss are the same as without one, and take 145 and 163 ms instead of 237 and 258 ms.
- **Noticing a loss at once** ([AccretiX#87](https://github.com/TheHPXProject/AccretiX/pull/87), merged 2026-12-29): over TCP, supervision has only silence to go by, by default about two minutes of it. AccretiX has started the locality's process itself, so it now watches that (or ssh, for another machine). When it ends, AccretiX looks whether the locality's own process has ended too, and if so removes the locality with `hpx::force_disconnect`; in any other case supervision decides, as before. After a failed call, a locality is asked whether it still answers. On a cluster node, with HPX's default detection time, a whole run in which the model (a stand-in) is killed and replaced takes 6.5 s. On the card, AccretiX looked for the process 0.3 s after the kill, instead of 168 s without this (2026-12-29, one run each). `hpx::force_disconnect` waited up to 5 s for an answer of the lost locality; since [hpx#9148](https://github.com/TheHPXProject/hpx/pull/9148) (merged 2026-12-29) the caller chooses that time, which AccretiX uses ("A replacement at once", above).
- **A lost locality on a machine that doesn't answer keeps locality 0 from ending:** HPX waits for the acknowledgement of a message to it. [hpx#9189](https://github.com/TheHPXProject/hpx/pull/9189) (merged 2026-12-31, for all parcelports, with the work of [hpx#8771](https://github.com/TheHPXProject/hpx/pull/8771)) limits a part of that wait; whether it is enough hasn't been tried with AccretiX.
- **Open pull requests in HPX** on supervision and shutdown that AccretiX will want: see [section 6.1](#61-open).
- **Localities that come and go over the network-on-chip parcelport**: works on files ([hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42), merged), not yet on the card; see section 5.10.
- [hpx#8850](https://github.com/TheHPXProject/hpx/issues/8850): a misdirected parcel ends the process that receives it (seen once in 611 runs of `discovery_lost_locality`).
- [`hpx.enable_fault_tolerance`](https://github.com/TheHPXProject/hpx/blob/92da351ed24739d26e251f787887b003f34486ec/libs/core/runtime_configuration/src/runtime_configuration.cpp#L206) has to stay off: with it, messages to an unreachable locality stay queued and supervision doesn't notice the loss. Whether that can change is open.

### 5.3 Keeping state: conversation store, component storage, KV backup

*Stage [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages). HPX's part: [section 6.2](#62-merged), "Components, AGAS and migration".*

**Done**

- HPX's component storage, rewritten for AccretiX ([hpx#8704](https://github.com/TheHPXProject/hpx/pull/8704), merged 2026-12-18): it parks agents that hold references and futures, and a storage is a host of components like a locality.
- Checkpoints of a storage ([hpx#8858](https://github.com/TheHPXProject/hpx/issues/8858), still open on GitHub although all its steps are merged, through [#8861](https://github.com/TheHPXProject/hpx/pull/8861) and [#8874](https://github.com/TheHPXProject/hpx/pull/8874), merged): save and restore, also into a new process and from another locality; the storage itself can migrate.
- The hub keeps a copy of each agent's conversation and re-creates a lost agent from it (`--lose-every` tests this).
- The conversation store ([step 21a3](https://github.com/TheHPXProject/AccretiX/issues/20)): the conversations on another locality than the hub's, so that a new hub continues the open questions (see the state locality below).
- **The KV backup** ([steps 14](https://github.com/TheHPXProject/AccretiX/issues/22) and [15](https://github.com/TheHPXProject/AccretiX/issues/22), decided 2026-12-21): the KV store, a component on the host that keeps the parts of the model's KV cache for every conversation from its first turn, as the target when a cache is evicted and as the backup when the model's locality is lost; then a test that kills the model's locality with and without it. The design is in [docs/kv-store.md](docs/kv-store.md).
  - Done, in `hpx-engine` of llama.cpp (2026-12-24):
    - [RohanOnKeys/](https://github.com/RohanOnKeys/InferX)[InferX](https://github.com/RohanOnKeys/InferX)'s range export and import of sessions ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7)), also with the Tensix backend, in its emulated engine;
    - a part after every step to `library_options::part_sink` ([llama.cpp#8](https://github.com/TheHPXProject/llama.cpp/pull/8));
    - `session_part_head`, for cutting a session back ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9)).
  - Done in AccretiX ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)): `session_parts_store` and the migratable `kv_store` component around it, with actions.
    - A part from the session's end is appended. One from inside it, whose prefix hash matches, cuts the session back first, so a trimmed history fits. One from 0 starts the session over. Anything else is refused and the engine sends the session again from 0.
    - The store is built with `ACCRETIX_WITH_LLAMA`, with no option of its own; using it is a run-time switch, off by default and refused without `--model-file` (decided 2026-12-24).
    - Tests: [`session_parts_store`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/session_parts_store_test.cpp) (cuts, refusals, starting over, erasing, with synthetic parts), [`kv_store`](https://github.com/TheHPXProject/AccretiX/blob/main/tests/kv_store_test.cpp), and `kv_store_moved` (the store moved to another locality and back).
  - Done in AccretiX ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)): the model uses the store behind `--model-kv-store` (merged 2026-12-25).
    - main creates one store on locality 0. Each model instance claims it and gets an owner epoch: the store refuses parts and erases of an earlier one, and an erase fences the conversation until the next claim.
    - `part_sink` sends every part to the store. Before the first request of a conversation it doesn't know, the model imports the store's parts of it. Once the outcome of a conversation stands (also without an answer), the hub ends it through the model's `end`: the engine frees its cells at once and sends no more of it (`end_session`, [llama.cpp#13](https://github.com/TheHPXProject/llama.cpp/pull/13), merged), and the model erases it from the store; the hub waits for that no longer than a step.
    - A question keeps its conversation number on every hub (its index, `hub_options::numbered`), so the model of a hub that replaces a lost one finds the conversations in the store. With the hub killed after 10 answers, the new model imported 9 and 4 conversations in two runs, all 30 answers right, the store empty at the end.
    - A part is serialized field by field, its payload as it is: HPX sends an array above its zero-copy threshold from where it is, after serialization, and places one it receives after deserialization.
  - Done in the engine and AccretiX ([llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38), merged 2026-12-26): evictions under the cell pressure of a shared cache (`--model-kv-unified`, its size in `--model-kv-cells`).
    - The engine reserves the prompt and the reply budget of each active request; when the cells run out it evicts the conversation used least recently among those that aren't decoding, sends the tail the store doesn't have yet, and reports the eviction once the store has it. A request that can't fit even with every inactive conversation evicted is refused.
    - The model then forgets the conversation and imports it from the store at its next turn; if the import fails, it prefills it again.
    - Qwen3-4B's cache with 8192 cells is 1.1 GiB instead of 9 GiB at the default size. `heat.txt` with 8192 cells: 30 of 30 right in 199.50 s, 59 conversations imported, none failed (single run on a cluster node; 176.67 s at the default size on another). With the hub killed after 10 answers: 30 of 30 in 641.20 s, 4 conversations imported, none failed.
  - Done in AccretiX ([AccretiX#22](https://github.com/TheHPXProject/AccretiX/issues/22), 2026-12-26): the model on a locality of its own (`--model-locality`), replaced when that locality is lost.
    - Locality 0 starts the model's locality (one without agents) and watches it. Once it is gone, locality 0 creates a new model on a new locality and gives it to the hub (`hub::replace_model`). Agents that asked the lost model are lost too; the hub re-creates them from its copies of their conversations, with the new model. The new model claims the store and restores the open conversations from it at their next turns; without the store it prefills them.
    - With `--hub-locality` every new hub uses the same model, which outlives a lost hub. `--kill-after=model:<n>` kills the model's locality for tests (`model_locality_killed`, and `model_locality_hub_killed` for the hub's loss).
    - If the model's locality was only suspected of being lost and is heard from again, the same model goes on ([AccretiX#61](https://github.com/TheHPXProject/AccretiX/pull/61)).
    - `heat.txt` with Qwen3-4B, 8192 cells, the model's locality killed after 10 answers (on a cluster node, 2026-12-27, with [AccretiX#61](https://github.com/TheHPXProject/AccretiX/pull/61) and [hpx#9051](https://github.com/TheHPXProject/hpx/pull/9051)): 30 of 30 right in every run, in 497, 512 and 526 s without the store and in 288 and 313 s with it; the next model was there 5 to 6 s after the loss. Not killed, without the store: 414 s (one run).
    - This needs [hpx#9051](https://github.com/TheHPXProject/hpx/pull/9051) (merged on 2026-12-27): before it, HPX didn't give the cores of a lost locality to the next one, so the next model shared cores with locality 0, and its compute threads, which wait for each other, became so slow that a run hadn't finished after 25 minutes.
  - Done in AccretiX ([AccretiX#20](https://github.com/TheHPXProject/AccretiX/issues/20), first part): the KV store on a locality of its own on the host, the state locality (`--state-locality`), so that a failure in it can't take down locality 0.
    - Locality 0 starts the state locality (one without agents), creates the store there and watches it (`state_locality`); the watching is shared with the model's locality (`watch_started_locality`). Once it is gone, locality 0 creates a new store on a new locality, from the last checkpoint if there is one, and gives it to the model (`model::use_kv_store`), which claims it and reads the current store at each send, import and erasure. The engine sends each session from its beginning again if the store lacks a part before the next one; conversations the new store can't import are prefilled.
    - `--kill-after=state:<n>` kills the state locality for tests, with `--model-locality` or `--hub-locality`.
  - Done in AccretiX ([AccretiX#20](https://github.com/TheHPXProject/AccretiX/issues/20), second part): the conversation store on the state locality, with `--hub-locality`.
    - Per numbered question its latest conversation. The hub writes it after every step, one write after the other and without waiting, and erases it once the outcome stands; it claims the store with an owner epoch, so that a lost hub's late writes are refused. A hub that replaces a lost one reads each question before it starts, and continues from the stored step.
    - The state locality (`state_locality`) keeps both stores. Once it is lost, the hub gets a new conversation store, from the last checkpoint if there is one, and writes each open question into it with its next step.
    - Sub-questions of coordinators aren't kept, as the hub numbers them itself, differently on another hub ([AccretiX#37](https://github.com/TheHPXProject/AccretiX/issues/37)).
    - Tests: the hub's locality killed (`demo.hub_locality_killed_stored`, which fails if the new hub continues no question), the state locality killed (`demo.state_locality_killed`), both (`demo.state_and_hub_killed`), and both at the same time with checkpoints (`demo.state_with_hub_killed`, which fails if the new hub continues no question).
  - Checkpoints of both stores ([AccretiX#70](https://github.com/TheHPXProject/AccretiX/pull/70), [AccretiX#71](https://github.com/TheHPXProject/AccretiX/pull/71), [AccretiX#72](https://github.com/TheHPXProject/AccretiX/pull/72), merged 2026-12-28): the state locality writes them to files from time to time (`--checkpoint-dir`, `--checkpoint-every`, 10 s by default) and once more at the end, and locality 0 creates lost stores from them.
  - Received parts aren't zeroed before their bytes arrive ([llama.cpp#14](https://github.com/TheHPXProject/llama.cpp/pull/14), [AccretiX#49](https://github.com/TheHPXProject/AccretiX/pull/49), merged 2026-12-26): between two localities over TCP on one node, sending a part of 32 MiB takes 21.1 instead of 28.2 ms.
  - **Parts in the device's own format** (2026-12-29): a model on the Tensix cores sends its cache as the tiles that lie in the card's memory ([llama.cpp#29](https://github.com/TheHPXProject/llama.cpp/pull/29), [llama.cpp#31](https://github.com/TheHPXProject/llama.cpp/pull/31)), and the store keeps them that way ([AccretiX#75](https://github.com/TheHPXProject/AccretiX/pull/75), all merged), so that the card's node doesn't convert them. For a model with the other format the store converts them. A model tells the store which format its engine has ([AccretiX#77](https://github.com/TheHPXProject/AccretiX/pull/77), merged); restored between models of both kinds in all four combinations with emulated Tensix cores, not on the card yet.
  - Measured with InferX's approach:
    - resuming takes 0.04 of the recomputation (1.4 s against 39.2 s);
    - about 144 KiB per token, so a turn of 80 tokens is 12 MB and pauses decoding for 3 to 5 ms on the host;
    - the card's link to the host (46 MB/s) is enough for about 310 tokens/s. With the model on the Tensix cores, reading the cache from the card's memory is slower: 40 to 60 tokens/s, measured (5.6).

    Over TCP between a node and the host, a restore of 750 to 1300 tokens would take 2.4 to 4.2 s, which makes the case for a parcelport between host and card without the TCP stack; that parcelport runs since [hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40) (the host as a peer of the card's nodes).
- [RohanOnKeys/](https://github.com/RohanOnKeys/InferX)[InferX](https://github.com/RohanOnKeys/InferX) has the same license as HPX, so its code can be reused, as llama.cpp#7 does.
- In HPX, merged: untyped re-creation of stored components ([hpx#8902](https://github.com/TheHPXProject/hpx/pull/8902), 2026-12-23) and explicit locality names in checkpoints ([hpx#8887](https://github.com/TheHPXProject/hpx/pull/8887), 2026-12-24). Also merged (2026-12-26): asking the storage whether its answer was lost ([hpx#8869](https://github.com/TheHPXProject/hpx/pull/8869)), which closed [#8864](https://github.com/TheHPXProject/hpx/issues/8864) (a component in two places after a migration into a storage). Known issue: [#8876](https://github.com/TheHPXProject/hpx/issues/8876).

**Missing**

- **Continuing in a new AccretiX instance:** one that the MCP server starts after locality 0 is lost ([step 21d](https://github.com/TheHPXProject/AccretiX/issues/25)) should continue the open questions, from the checkpoints of both stores ([AccretiX#69](https://github.com/TheHPXProject/AccretiX/issues/69)).
- For the KV backup:
  - the time of a single restore against a single prefill, on the card: `--model-times` prints how long saving and restoring takes ([AccretiX#126](https://github.com/TheHPXProject/AccretiX/pull/126), merged). Whole runs on the CPU are compared (2026-12-30, Qwen3-4B, 30 questions, 16 runs of each case, all right): the loss of the model costs 49 s without the store and 15 s with it, with shared beginnings of prompts 16 and 9 s. Without a loss, the store costs 2 to 3 s of 171 and 83 s;
  - choosing between importing a conversation, after an eviction or the loss of the model, and prefilling it again, whichever is faster: done on the host ([AccretiX#128](https://github.com/TheHPXProject/AccretiX/pull/128), merged 2026-12-31; `--model-kv-restore` fixes one of the two ways for measurements), tried with the model on the card, where a single conversation is computed again faster than it is imported over TCP, but importing holds up the others less (5.6, [AccretiX#110](https://github.com/TheHPXProject/AccretiX/issues/110)). The model decides at run time, from times that it measures itself: how fast its imports and its prefills are, and how many tokens each of them would have to bring back. Instructions that it already shares between agents ([AccretiX#85](https://github.com/TheHPXProject/AccretiX/issues/85)) don't have to be prefilled again. On the host the import is much faster, unless the store is slow: with one that is slowed down on purpose, the runs with the choice take about as long as those that always prefill. On the card it depends on the link to the host (5.6);
  - with checkpoints, if the stores and the model are lost at the same time, a conversation that has ended since the last checkpoint stays in the new KV store until the program ends, some 100 MB: nobody is left who knows that it has ended;
  - runs of `heat.txt` and `mixed.txt` with the store moved during the run (the `kv_store_moved` test moves it with one session);
  - runs whose hub is killed, measured again: before 2026-12-27 they took 460 to 1450 s against about 200 to 260 s without, with or without the store. [hpx#9051](https://github.com/TheHPXProject/hpx/pull/9051) and [AccretiX#61](https://github.com/TheHPXProject/AccretiX/pull/61) have since fixed what slowed the runs whose model was killed, and may help here, too;
  - the hub ends a conversation (erases its parts) once it has the outcome, before locality 0 has received it: if the hub's locality is lost in between, the question is asked again and its new model prefills instead of restoring (the answers stay right);
  - stable numbers for the questions of coordinators: the hub numbers them in the order they reach it, so after a lost hub such a conversation can get another number, and its parts are neither restored nor erased ([AccretiX#37](https://github.com/TheHPXProject/AccretiX/issues/37)).

### 5.4 The MCP server

*Stage [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages).*

The first version is built, over standard input and output, over HTTP for programs on the same machine, and over HTTPS for programs on others (21c). The program `accretix_mcp` has no HPX in it. It starts AccretiX and passes the calls on to it over HTTP on the same machine, with MCP on both sides and a random token for each start. The README's section [Asking the agents from other programs](README.md#asking-the-agents-from-other-programs) describes its use.

The chosen library was tried before in a server inside an HPX program: 100 calls at once in 80 runs and 500 in 10 runs were all answered right, with nothing outside HPX threads; 2000 calls at once fail in part.

| step | what | state |
| --- | --- | --- |
| [21a](https://github.com/TheHPXProject/AccretiX/pull/7) | a long-running AccretiX that takes questions one by one | the hub does it ([AccretiX#7](https://github.com/TheHPXProject/AccretiX/pull/7), [#8](https://github.com/TheHPXProject/AccretiX/pull/8)) |
| [21b](https://github.com/TheHPXProject/AccretiX/issues/23) | an MCP server over stdio | done ([AccretiX#60](https://github.com/TheHPXProject/AccretiX/pull/60)), built with [mcp-cpp-sdk](https://github.com/yurirocha15/mcp-cpp-sdk) 0.5.0 (Apache-2.0). The official Python client finds the agents (MCP version 2026-07-28) and gets right answers, also while agents and their localities are lost. If AccretiX fails to start, the server ends with an error instead of waiting ([AccretiX#66](https://github.com/TheHPXProject/AccretiX/pull/66)). Missing: `--hub-locality` ([AccretiX#134](https://github.com/TheHPXProject/AccretiX/pull/134), open), progress reports, cancelling a question ([AccretiX#108](https://github.com/TheHPXProject/AccretiX/issues/108)) |
| [21c](https://github.com/TheHPXProject/AccretiX/issues/24) (done) | MCP over HTTP, then HTTPS with authentication | over HTTP on 127.0.0.1 ([AccretiX#102](https://github.com/TheHPXProject/AccretiX/pull/102), merged): several clients at the same time, and only with the token in `ACCRETIX_MCP_CLIENT_TOKEN`; the first SIGTERM or Ctrl-C lets the open calls end. Over HTTPS also on other addresses, with a certificate and its key (`--http-certificate`, `--http-key`, `--http-address`; [AccretiX#148](https://github.com/TheHPXProject/AccretiX/pull/148), merged). Later, if wanted: a renewed certificate without a restart, and certificates of the clients |
| [21d](https://github.com/TheHPXProject/AccretiX/issues/25) | the server restarts AccretiX when locality 0 is lost, and starts further instances, on further cards | the restart works on normal machines: the server ends what the lost instance has left behind, starts the next one, and repeats the calls without an answer. Missing: the same with a card, continuing from the checkpoints ([AccretiX#69](https://github.com/TheHPXProject/AccretiX/issues/69)), and further instances. Builds on the conversation store ([AccretiX#20](https://github.com/TheHPXProject/AccretiX/issues/20), done for a lost hub) and the KV backup ([AccretiX#22](https://github.com/TheHPXProject/AccretiX/issues/22), done) |
| [21e](https://github.com/TheHPXProject/AccretiX/issues/84) | agents that use the tools of other MCP servers | missing; needs results that are texts (5.1), planned after them |

Agreed already: the server runs outside AccretiX, so it stays reachable when AccretiX fails. The agents describe their own tools in MCP's form, so a tool written for one agent can also be offered to the outside.

**Tools of other MCP servers ([step 21e](https://github.com/TheHPXProject/AccretiX/issues/84)).** AccretiX is then on both sides of MCP: other programs ask its agents, and its agents use the tools of other MCP servers, for files, databases or a company's own systems.

- **A kind of agent for each use,** made by a plugin library, like the agents from Python files (5.1). A small file names the server, the tools that the agent may use, and the agent's description and instructions. AccretiX asks the server for its tools at the start, and makes a [`struct tool`](https://github.com/TheHPXProject/AccretiX/blob/main/src/agents/definition.hpp) of each allowed one, whose `run` sends the call to the server. The router, `accretix_mcp` and the coordinator find such an agent like any other.
- **The connections live on the host,** in a component of their own: the network and the passwords are there. An agent on the card reaches it with an HPX action. A server that talks over standard input and output is started with HPX's process component.
- **The library is there:** mcp-cpp-sdk has a client, which `accretix_mcp` uses towards AccretiX.
- **Needed in AccretiX first:** a `run` that can hold data ([AccretiX#83](https://github.com/TheHPXProject/AccretiX/pull/83), merged), results that are texts or structures (a tool gives one number today), optional parameters, and lists and objects. A tool can already have a time limit ([AccretiX#91](https://github.com/TheHPXProject/AccretiX/pull/91), 5.1).
- **Calls that must not run twice:** after a failure, an agent can repeat its last call. That is harmless for a simulation, but not for a tool that sends or changes something. A tool can say that its calls aren't repeated (`may_run_twice`, 5.1), but not yet for questions that start from the beginning. MCP servers can mark their tools as read-only or safe to repeat, but that is only a hint. So at first only tools that read, and only those that the file allows.
- **Larger systems are several AccretiX instances that ask each other over MCP.** Within an instance, all localities run the same program with the same agents, and differences simply fail. Whatever differs, in its agents, its model, its hardware or who runs it, is an instance of its own: `accretix_mcp` already offers its agents as tools, and to the instance that asks it is an MCP server like any other. On another machine it can be started through ssh, as MCP over standard input and output works through that; [step 21c](https://github.com/TheHPXProject/AccretiX/issues/24) adds HTTP on the same machine, and HTTPS from others. An instance that fails gives the other one an error, and doesn't take it along. Needed: a time limit for each call, as a question can take minutes, an end for questions that go in a circle (A asks B, which asks A), and a port of its own for each instance on the same machine. Two instances, one asking the other's rod agent, are the first test of this step.
- **Texts from outside** go to the model and can contain instructions. Each agent gets only the servers that it needs, and no tool that changes something next to one that reads foreign texts.

**Where to start:** progress reports and cancelling a question ([AccretiX#108](https://github.com/TheHPXProject/AccretiX/issues/108)); the server takes its clients over HTTP on the same machine and over HTTPS from others (21c). For step 21d, the questions that the server forwards should carry their own numbers (`hub_options::numbered`, the `number` argument of `ask`), so that a hub that replaces a lost one, and its model's KV store, know them.

### 5.5 The language model

*Stage [2](#stage-2) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done**

- [`src/model/model.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/model/model.cpp): the model as a component with a limited number of places (`--places`), either the scripted replacement or a language model.
- The engine is the work of bitaY ([@byekrang](https://github.com/byekrang)) and Ashk in [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp) (branch [`hpx-run-level-analyzer`](https://github.com/byekrang/llama.cpp/tree/hpx-run-level-analyzer), MIT), and AccretiX's language model is built on it: one HPX task decodes the requests of all agents together, requests join and leave while the model runs, a reply is a future, and a session keeps its context between requests. Our branch `hpx-engine` carries it onto a newer llama.cpp and adds to it.
- [`src/model/language_model.cpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/model/language_model.cpp): a model in the HPX engine of llama.cpp. The conversation becomes a chat with the tools, the reply a tool call; agents wait on a future without holding a core.
- llama.cpp's compute threads are HPX threads ([`GGML_HPX`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/CMakeLists.txt#L251), [llama.cpp#1](https://github.com/TheHPXProject/llama.cpp/pull/1), merged into the branch [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) as [`b0a8e947af`](https://github.com/TheHPXProject/llama.cpp/commit/b0a8e947af07ca1941de40d99b4228e7a76e1693)). Alone they are as fast as OpenMP (226 and 44.3 against 228 and 43.4 tokens/s); inside AccretiX they halve the time. The yield to HPX after each graph node, which the heartbeat on the nodes needs, followed in [llama.cpp#3](https://github.com/TheHPXProject/llama.cpp/pull/3) (branch `ggml-hpx-node-yield`); `hpx-engine` is at [`555ccaa48c`](https://github.com/TheHPXProject/llama.cpp/commit/555ccaa48c6b91f8bce04b0c65a6cdaa7fc87f6c) since 2026-12-30 (with [llama.cpp#42](https://github.com/TheHPXProject/llama.cpp/pull/42), [#43](https://github.com/TheHPXProject/llama.cpp/pull/43), [#45](https://github.com/TheHPXProject/llama.cpp/pull/45), [#48](https://github.com/TheHPXProject/llama.cpp/pull/48) and [#50](https://github.com/TheHPXProject/llama.cpp/pull/50); before that [llama.cpp#4](https://github.com/TheHPXProject/llama.cpp/pull/4) to [#14](https://github.com/TheHPXProject/llama.cpp/pull/14), [#21](https://github.com/TheHPXProject/llama.cpp/pull/21), [#23](https://github.com/TheHPXProject/llama.cpp/pull/23), [#27](https://github.com/TheHPXProject/llama.cpp/pull/27), [#29](https://github.com/TheHPXProject/llama.cpp/pull/29), [#31](https://github.com/TheHPXProject/llama.cpp/pull/31) and [#34](https://github.com/TheHPXProject/llama.cpp/pull/34) merged since, 2026-12-23 to 29).
- **Sessions:** the engine keeps the cache of each agent's conversation between its steps, and a step prefills only what is new. The history is written so that each prompt continues the previous prompt and its reply exactly: each reply begins with the whole generation prompt, and keeps the model's own text. With 16 places for 16 agents, `heat.txt` takes 239 s instead of 503 s and `mixed.txt` 442 s instead of 593 s, all answers right; with 8 places, 480 s instead of 494 s ([docs/model-sessions.md](docs/model-sessions.md)). With fewer places than agents, the engine has a sequence beyond the places for each agent beyond them, which only keeps its cache (`--model-kept`): with 8 places for 16 agents `heat.txt` takes 256 s instead of 390 s, with 4 places 287 s ([kept sequences](docs/model-sessions.md#kept-sequences-more-conversations-than-places)); with 30 agents and 8 places, 22 kept sequences take it from 401 s to 234 s. The caches go to the host as parts of each conversation, in the KV store (5.3): the model sends each step's part there ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)).
- **One shared cache** (`--model-kv-unified`, its size in `--model-kv-cells`, [llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38), both merged 2026-12-26): all conversations share one cache sized to what they use instead of 4096 tokens each; when it is full the engine evicts the least recently used conversation that isn't decoding, and with `--model-kv-store` the model imports it from the KV store at its next turn. With 8192 cells `heat.txt` keeps 30 of 30 (199.50 s against 176.67 s at the default size, single runs on different nodes; [docs/model-sessions.md](docs/model-sessions.md)). Only for a model on the CPU, see [5.6](#56-the-models-matrix-products-on-the-tensix-cores).
- **The device picks the tokens** ([llama.cpp#21](https://github.com/TheHPXProject/llama.cpp/pull/21), merged 2026-12-28): with `sample_on_device`, a device that computes the logits also picks the tokens of greedy requests, so that the logits aren't copied to the host. AccretiX's option for it is `--model-sample-on-device` ([AccretiX#68](https://github.com/TheHPXProject/AccretiX/pull/68), merged).
- **Shared beginnings of prompts** ([llama.cpp#42](https://github.com/TheHPXProject/llama.cpp/pull/42), [AccretiX#95](https://github.com/TheHPXProject/AccretiX/pull/95), merged 2026-12-30): with `--model-shared-prefixes N` the model keeps up to N beginnings of prompts, such as the instructions and tools of a kind of agent, and a new conversation starts with a copy. Off by default. On the CPU with Qwen3-4B that halves the time of all questions: `both.txt` 311 instead of 669 s, `mixed.txt` 172 instead of 344 s, with as many right answers.
- **Performance counters for the model** ([AccretiX#104](https://github.com/TheHPXProject/AccretiX/pull/104), merged 2026-12-30): the time to the first token, tokens per second and others under `/accretix/...`, readable while AccretiX runs. The median and the 99th percentile of the time to the first token followed with [AccretiX#131](https://github.com/TheHPXProject/AccretiX/pull/131) (merged 2026-12-31). Where the time goes if the model lives on the card, waiting for the Tensix cores, preparing, sending and copying, and what the CPU computes for them, is under `/accretix/device/...` ([AccretiX#141](https://github.com/TheHPXProject/AccretiX/pull/141), merged 2026-12-31, from sums that the backend keeps, [llama.cpp#54](https://github.com/TheHPXProject/llama.cpp/pull/54); not read on a card yet). `--hold-card-power` prints the card's power once a second while the card is open ([AccretiX#137](https://github.com/TheHPXProject/AccretiX/pull/137), merged 2027-01-01; tried on a card the same day, in two runs: a value every second, none missing, and the same power as a separate program had read the day before with the same questions). The next ones, for instance how full the cache is: [AccretiX#103](https://github.com/TheHPXProject/AccretiX/issues/103).
- **Recordings without the loading of the model** ([AccretiX#127](https://github.com/TheHPXProject/AccretiX/pull/127), merged 2026-12-31): with `--hpx:ini=hpx.tracing.enabled=0`, a Tracy recording starts only once the model is loaded. Open: the recordings of different localities don't line up in time ([AccretiX#139](https://github.com/TheHPXProject/AccretiX/issues/139)), and started localities don't get the setting that leaves HPX's polling out ([AccretiX#140](https://github.com/TheHPXProject/AccretiX/issues/140), [AccretiX#147](https://github.com/TheHPXProject/AccretiX/pull/147), open).
- **Less power on the card's host** (2027-01-01, one run each): while the model on the card answers, the host's processor needs 21.6 instead of 85.0 W, and a token takes as long as before (30.55 ms). These are settings of HPX's scheduler for the process on the host, among them those of [hpx#9243](https://github.com/TheHPXProject/hpx/pull/9243): idle workers sleep instead of looking for work. Card and processor together then need about 3.1 instead of 5.6 J for a token (calculated from the measured power). AccretiX doesn't set them by itself yet.
- **Idle cores on the card's node while the card computes** ([AccretiX#150](https://github.com/TheHPXProject/AccretiX/issues/150), [llama.cpp#60](https://github.com/TheHPXProject/llama.cpp/pull/60), merged 2027-01-01): the engine's thread keeps 3.2 of the node's 4 cores busy just by waiting. Now it can suspend, and HPX's scheduler looks whether the card is done. Works in the simulator with the same tokens, off by default. It needs a change in HPX that keeps one idle worker awake meanwhile, then it is measured on the card. The gain is mainly cores for other work, such as an agent's tools.
- **Models on the CPU are as fast as before again** ([AccretiX#116](https://github.com/TheHPXProject/AccretiX/issues/116)): with [llama.cpp#41](https://github.com/TheHPXProject/llama.cpp/pull/41) they had become about a third slower, as the threads of a graph wait for each other and two of them could end up on one core. Fixed with [hpx#9187](https://github.com/TheHPXProject/hpx/pull/9187) and [llama.cpp#50](https://github.com/TheHPXProject/llama.cpp/pull/50) (merged 2026-12-30): 30 questions with 32 threads take 169 to 175 s in eight runs, 170 to 178 s before that change and 215 to 231 s with it alone.
- **Guessed tokens** ([llama.cpp#23](https://github.com/TheHPXProject/llama.cpp/pull/23), merged 2026-12-28): the engine guesses the next tokens by looking them up in the conversation and in finished replies, and checks several in one step (`max_guessed_tokens`, off by default). AccretiX's 66 questions about the rod, the plate and both are all right with it, in about a third of the steps (rod 300 instead of 895). On the CPU that saves almost no time, as larger steps take longer there; it is meant for the card (5.6). AccretiX's option for it is `--model-guess-tokens` ([AccretiX#129](https://github.com/TheHPXProject/AccretiX/pull/129), merged 2026-12-31). llama.cpp computes a step in passes with equally many tokens of each conversation, so different numbers of guesses take more passes, which costs what the guesses save: four conversations on the emulated Tensix cores took 153 to 165 passes with 3 guesses and 154 without. So AccretiX lets the engine fill up the shorter ones there ([llama.cpp#53](https://github.com/TheHPXProject/llama.cpp/pull/53), merged): 131 passes, with the same tokens in total.
- **Weights from locality 0** ([AccretiX#76](https://github.com/TheHPXProject/AccretiX/pull/76), merged): locality 0 reads the model's file and sends the weights to the model, also to one that replaces a lost one (`--model-send-weights`). For a model on the Tensix cores they are converted once, on the host ([llama.cpp#32](https://github.com/TheHPXProject/llama.cpp/pull/32), [llama.cpp#33](https://github.com/TheHPXProject/llama.cpp/pull/33), [llama.cpp#34](https://github.com/TheHPXProject/llama.cpp/pull/34), merged; `--model-converted-weights`), so the card's node needs neither the file nor the conversion. In the simulator the tiles on the card are the same byte for byte as those the engine converts itself. Not measured on the card yet. Weights that are still on the card needn't be sent again (5.6).
- **The model on a GPU:** the engine brings llama.cpp's CUDA and HIP backends, so AccretiX runs on NVIDIA and AMD GPUs without changes to its sources (A100, GB10 and MI100, 2027-01-01). A description of the builds is missing, as are larger stacks with HIP and a way to run one instance for each GPU: [AccretiX#149](https://github.com/TheHPXProject/AccretiX/issues/149).
- **HPX's options for all localities** ([AccretiX#151](https://github.com/TheHPXProject/AccretiX/issues/151), [AccretiX#152](https://github.com/TheHPXProject/AccretiX/pull/152), merged 2027-01-02): the localities that AccretiX starts get locality 0's `--hpx:ini` and `--hpx:queuing`, except what belongs to one process, and for the model's locality the settings of the scheduler.
- On the X280 cores of one node (Qwen3-4B Q4\_K\_M): 0.48 tokens/s generating, 1.04 reading the prompt, limited by memory (about 1.2 GB/s per node). Too slow for the demonstrator, so the matrix products go to the Tensix cores (5.6).
- **KV snapshots and trimming:** with exact continuations a session only grows; a trimmed prefix (after a reply with several calls, of which not all run) shrinks it first. Solved for the KV backup (5.3): the engine's next part then starts at the kept prefix, and the store cuts the session back there before it appends ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9), [AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)); all 24 trims seen in AccretiX's runs stay within the last part ([docs/kv-store.md](docs/kv-store.md)).

**Missing**

- **A conversation that is too long** ([AccretiX#146](https://github.com/TheHPXProject/AccretiX/issues/146)): with a section of the cache for each conversation, nothing checks whether a request fits into it, and one that doesn't probably ends the engine for all. The engine should refuse it. Found by reading the code, not reproduced yet.
- **An engine that fails** ([AccretiX#145](https://github.com/TheHPXProject/AccretiX/issues/145)): after an error in a step it has ended, but requests sent later are never answered, and nothing reports it. Decided (2026-12-31): the model's locality ends then, and the recovery after a loss does the rest; the hub gives up on a question that fails again and again. Found the same way.
- **Instructions shared between agents, on the card** ([AccretiX#85](https://github.com/TheHPXProject/AccretiX/issues/85)): works on the CPU (above); not tried yet on the Tensix cores, where each new question still reads the instructions and tools of its kind again, 580 tokens for the rod. See 5.13.
- The engine on llama.cpp's new batch interface ([`llama_batch_ext`](https://github.com/TheHPXProject/llama.cpp/blob/hpx-engine/include/llama.h)) ([AccretiX#122](https://github.com/TheHPXProject/AccretiX/issues/122)).
- A larger model in CI ([AccretiX#122](https://github.com/TheHPXProject/AccretiX/issues/122)): it runs Qwen3-0.6B ([AccretiX#52](https://github.com/TheHPXProject/AccretiX/pull/52)), which checks what happens around the model, not its answers. Qwen3-4B needs a self-hosted runner with the model file.
- **Sessions with fewer places than agents:** solved for the host with kept sequences ([AccretiX#16](https://github.com/TheHPXProject/AccretiX/pull/16); [llama.cpp#5](https://github.com/TheHPXProject/llama.cpp/pull/5) adds the same limit inside the engine, for other users of it): the engine keeps the caches of more conversations than it decodes at a time, so 8 or 4 places prefill as little as 16 did (`heat.txt` 390 s to 256 s with 8 places; [docs/model-sessions.md](docs/model-sessions.md)). Open: each kept sequence reserves 576 MiB, too much for the card's 16 GB with many agents, so the default of `--model-kept` waits for measurements of the imports of evicted conversations from the KV store (5.3), which exist since [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38). Open for the shared cache: its default and size against kept sequences and what attention per token costs with it; the engine's earlier experiments on residency, occupancy, prefill budgets and responsiveness, measured again with `GGML_HPX` and AccretiX's workload ([byekrang/llama.cpp](https://github.com/byekrang/llama.cpp)).
- Model quality: Qwen3-1.7B gets 22 of 30. The models write differences as arithmetic in an argument (`{"value": 64.47 - 35.52}`), which the demonstrator evaluates for one operator; with the chat template's grammar they can't, and lose those questions.
- The model on a locality of its own on a node of the card, with agents on the other nodes at the same time ([step 13](https://github.com/TheHPXProject/AccretiX/issues/30)), killed at work, and killed with the KV store. With the agents on the host it runs there, also with the KV store, and was replaced after a kill while idle (5.6).

### 5.6 The model's matrix products on the Tensix cores

*Stage [4b](#stage-4b) of the [table in section 4](#4-where-it-stands-the-stages).*

The way chosen: tt-metal runs on a node of the card, and HPX there launches kernels that were compiled on the host. Concretely, tt-metal records command lists, and the library [`tt_metal_replay`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1/tt_metal/replay) in the [tt-metal fork](https://github.com/TheHPXProject/tt-metal) (branch [`hpx/v0.85.0-rc1`](https://github.com/TheHPXProject/tt-metal/tree/hpx/v0.85.0-rc1)) replays them on the card. HPX's [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) provides its device memory access over the network-on-chip ([hpx-blackhole-modules#13](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/13), merged).

**Done**

- A Tensix backend in our fork of llama.cpp, since 2026-12-30 in its branch `hpx-engine` ([llama.cpp#43](https://github.com/TheHPXProject/llama.cpp/pull/43)). llama.cpp hands every operation of a Qwen3 step to it, as to a GPU, and the KV cache is on the device. It has two engines:
  - The emulated engine computes on the host's CPU. It passes llama.cpp's `test-backend-ops` against the CPU. AccretiX has run with it (2026-12-26, Qwen3-0.6B and Qwen3-1.7B): the same answers and tool calls as without the backend, and no change to AccretiX.
  - The replay engine replays recorded command lists on the Tensix cores, from a program on a node of the card ([llama.cpp#15](https://github.com/TheHPXProject/llama.cpp/pull/15) to [#20](https://github.com/TheHPXProject/llama.cpp/pull/20), [#22](https://github.com/TheHPXProject/llama.cpp/pull/22), [#24](https://github.com/TheHPXProject/llama.cpp/pull/24) to [#26](https://github.com/TheHPXProject/llama.cpp/pull/26), [#28](https://github.com/TheHPXProject/llama.cpp/pull/28), [#30](https://github.com/TheHPXProject/llama.cpp/pull/30), [#32](https://github.com/TheHPXProject/llama.cpp/pull/32) and [#33](https://github.com/TheHPXProject/llama.cpp/pull/33), all merged). The host opens the card and hands its command queue over.
- **The whole model on the card** (2026-12-27, with llama.cpp's `test-tensix-replay`, not AccretiX): node 0 ran Qwen3-4B on the Tensix cores, a prompt of 5 tokens and three more. One run each:

  | output layer | a token | of it on the Tensix cores |
  | --- | --- | --- |
  | on the node's X280 cores | 382 to 389 ms (2.6 tokens/s) | 32 ms, the 36 layers |
  | on the Tensix cores | 71 to 75 ms (about 14 tokens/s) | 34 ms, the layers and the output layer |
  | on the Tensix cores, which also pick the token | 49 to 53 ms (about 20 tokens/s) | 39 ms, the layers, the output layer and picking the token |

  - The tokens are the CPU's in all runs; the logits, where they were read, differ from the CPU's by 3 to 9%. The X280 cores of a node alone generate 0.48 tokens/s (Q4\_K\_M).
  - The rest of a token is the time before the graph (10 to 14 ms) and, unless the Tensix cores pick the token, reading the logits from the card (27 ms). They can pick it only if the model takes the most likely token and no grammar is set. AccretiX's engine can ask for that ([llama.cpp#21](https://github.com/TheHPXProject/llama.cpp/pull/21), merged); AccretiX sets it ([AccretiX#68](https://github.com/TheHPXProject/AccretiX/pull/68), merged).
  - With its attention on the Tensix cores too, the prompt of 5 tokens takes 86 ms instead of 8.4 s, and 97 ms if the Tensix cores also pick the token. Still slow: loading the model takes 168 s.
  - Longer prompts, read in steps of 32 tokens, with the Tensix cores picking the token (one run each): 32 tokens take 206 ms, 1024 tokens 4.25 s (241 tokens/s, 2026-12-28, [llama.cpp#22](https://github.com/TheHPXProject/llama.cpp/pull/22)). With 1024 tokens in the cache a further token takes 51 to 56 ms. Eight threads of a cluster node's CPU take 23.2 s for the same 1024 tokens, and 84 to 85 ms for a further one.
  - tt-metal has to open the card with `TT_METAL_DISABLE_DMA_OPS=1`: without it one of its DMA transfers hung once, and the card had to be reset. The cause isn't known.
- TT-NN's [`MatmulMultiCoreProgramFactory`](https://github.com/TheHPXProject/tt-metal/blob/a75cf7f58848b1345a3569ca3d998478f754ca38/ttnn/cpp/ttnn/operations/matmul/device/factory/matmul_multicore_program_factory.hpp#L13) replayed from the nodes, bit-exact with tt-metal's host replay. 1x80 by 80x80 tiles on 80 cores, one layer of Qwen3-4B, take 131 µs per replay (125 µs queued; the host takes 140 to 162 µs). About 6 µs replay overhead from a node, about 209 GB/s from four DRAM channels.
- Small replays: 10.9 µs for 1 tile on 1 core, 16.7 µs for 1 tile on each of 110 cores.
- [`async_tensix`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/core/async_tensix) kernels on the 7 cores (14,4) to (14,10) run undisturbed beside a replay on an 11x10 grid of 110 cores.

**The steps** [9](https://github.com/TheHPXProject/AccretiX/issues/26) to [15](https://github.com/TheHPXProject/AccretiX/issues/22); all are done but 13, and 14 and 15 are done on the host only

| step | what |
| --- | --- |
| [9](https://github.com/TheHPXProject/AccretiX/issues/26) (done) | a design note on Qwen3-4B's matrix products: multicast, 32-bit accumulation (bf16 accumulation gave 4% error over 80 tiles), block formats; the model's share of cores, shapes, firmware reload |
| [10](https://github.com/TheHPXProject/AccretiX/issues/27) (done) | recordings at build time for the share's grid |
| [11](https://github.com/TheHPXProject/AccretiX/issues/28) (done) | the model's share in the pool of Tensix cores, reset after a death |
| [12](https://github.com/TheHPXProject/AccretiX/issues/29) (done) | the ggml backend in llama.cpp's [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine): buffers in card memory, the weight layout, whole graph splits; it has to take [`FLASH_ATTN_EXT`](https://github.com/TheHPXProject/llama.cpp/blob/e22f268b0edf1edcdfda3617d6a50f1db0780c5b/ggml/include/ggml.h#L402). The emulated and the replay engine work, `FLASH_ATTN_EXT` included, also with several conversations at once (below). Merged into `hpx-engine` with [llama.cpp#43](https://github.com/TheHPXProject/llama.cpp/pull/43) |
| [13](https://github.com/TheHPXProject/AccretiX/issues/30) | AccretiX's model component on a node, with the replay engine; AccretiX in one process on a node reached 23 tokens/s with one conversation, against 0.48 on the X280 cores. As a locality of its own there, with the agents on the host, it has run since 2026-12-29 (5.6). Open: the same with agents on the other nodes, a model killed at work, a kill with the KV store, and opening the card without preparing it by hand |
| [14](https://github.com/TheHPXProject/AccretiX/issues/22), [15](https://github.com/TheHPXProject/AccretiX/issues/22) (done on the host) | the KV backup, and killing the model's locality (5.3): with a killed model all answers are right with and without the store ([AccretiX#22](https://github.com/TheHPXProject/AccretiX/issues/22), closed 2026-12-28). The model chooses between restoring and prefilling again ([AccretiX#128](https://github.com/TheHPXProject/AccretiX/pull/128), merged). Open: the time of a single restore against a single prefill on the host, for several lengths; for the model on the card see below |

**Several conversations at once: done** (2026-12-28, [AccretiX#67](https://github.com/TheHPXProject/AccretiX/issues/67))

AccretiX's engine decodes several conversations in one step. That needed, in this order:

| what | state |
| --- | --- |
| the Tensix backend takes a KV cache with a section for each conversation, AccretiX's default; before, it knew only one section, and llama.cpp put all attention on the CPU | [llama.cpp#24](https://github.com/TheHPXProject/llama.cpp/pull/24), merged; tested in the simulator |
| the engine lets the device pick the tokens | [llama.cpp#21](https://github.com/TheHPXProject/llama.cpp/pull/21), merged; its test passes with the Tensix backend in the simulator |
| the tokens of all conversations picked on the Tensix cores, not only the first one of a step | [llama.cpp#25](https://github.com/TheHPXProject/llama.cpp/pull/25), merged; passes the layer tests and the engine's test with several conversations in the simulator, and works on the card (below) |
| AccretiX sets the engine's `sample_on_device`, and llama.cpp's `n_outputs_max_per_seq = 1` and `n_ubatch = 32` | [AccretiX#68](https://github.com/TheHPXProject/AccretiX/pull/68), merged; all tests pass on the CPU, and in the simulator the Tensix cores pick the tokens of two agents (a model cut to one layer), the same ones as on the CPU |
| a run on the card with several conversations | done 2026-12-28, with llama.cpp's test program ([llama.cpp#26](https://github.com/TheHPXProject/llama.cpp/pull/26), merged) and with AccretiX |

On the card, one run each, every conversation with the same tokens as alone, all tokens picked on the Tensix cores:

| conversations | llama.cpp's test: a step | tokens/s, all together | AccretiX, 8 questions: right | from the first question to the last reply |
| --- | --- | --- | --- | --- |
| 1 | 49.7 ms | 20 | 8 | 53.0 s |
| 2 | 58.7 ms | 34 | | |
| 4 | 69.7 ms | 57 | 8 | 35.7 s |
| 8 | 93.9 ms | 85 | 8 | 32.5 s |
| 16 | 148.5 ms | 108 | | |

- **Against a CPU:** the same program, on 16 threads of a cluster node (AMD EPYC 7352), takes 89.8, 65.7 and 62.1 s with 1, 4 and 8 conversations. In the steps that only generate replies it makes 17, 46 and 60 tokens/s, on the card 23, 57 and 80.
- **The tokens aren't always the CPU's:** with one conversation, 12 of AccretiX's 24 replies differ. The first difference is always a space before a number in a tool call, and no answer changes.
- **Prompts were the limit** in these runs, before steps 2 and 3 below: with 8 conversations they take three quarters of AccretiX's time. A pass takes at most 32 tokens, from however many conversations, so they gain nothing from being read together (P2 below).
- **Loading** takes about 5 minutes until the first question. Weights that locality 0 sends already converted (5.5) are meant to shorten that; not measured yet.

- **Why all tokens:** otherwise the node reads all logits of each conversation after the first, about 27 ms each. With 8 conversations that would be about 190 ms for each step (estimated). Guessed tokens (P3 below) need it as well.
- **Memory:** a section has room for 4096 tokens and takes 576 MiB, so about 20 fit beside the weights (computed; 16 tried). With room for 2048 tokens it takes 288 MiB; the runs of 2026-12-30 with steps 2 and 3 (below) had that. AccretiX reserves one for each agent by default (`--model-kept`), so this limits the agents, too. A cache shared by all conversations (`--model-kv-unified`) would have its attention on the node's CPU: a step took 7.1 s instead of 0.03 s (2026-12-31). So AccretiX refuses it on Tensix cores, unless there is only one conversation ([AccretiX#144](https://github.com/TheHPXProject/AccretiX/pull/144), merged 2026-12-31).
- **The KV backup** (5.3) ([AccretiX#119](https://github.com/TheHPXProject/AccretiX/issues/119)) works on the card. Over TCP, importing a conversation there is faster than computing it again since 2027-01-01, if the cache has room for several conversations; but a cache with room for all of them is still much faster than using the store for evictions. AccretiX's store has run with it in the simulator (2026-12-30, a model cut to three layers): after a kill, the next model imported the conversation of 630 tokens and gave the same tokens as without the store; a damaged cache was refused and computed again. With four conversations that take turns in the cache, imports and computing again gave the CPU's tokens in the simulator, too.

  **On the card** (2026-12-31, seven runs, 8 questions, four agents, a cache with room for one conversation): all answers right, with the same tokens as without the store. **With room for one conversation it didn't pay off over TCP at this length:**

  | 660 to 720 tokens, medians | |
  | --- | ---: |
  | importing them: 1.25 s network, 0.77 s into the cache | 2.05 s |
  | computing them again | 0.73 s |
  | saving a whole conversation, 94.5 MiB: 0.40 s in the engine, 1.65 s network | 2.1 s |
  | saving what a step adds | 0.27 s |

  - AccretiX chose well between the two ways: one import, then computing 15 times. But it doesn't count that a conversation computed again is saved again as a whole. So always importing took 94.7 s for all questions, the choice 99.5 s, always computing 100.5 s. Without a store it would be about 48 s (calculated).
  - Writing into the cache takes as long as computing, and the model stands still meanwhile, as the engine does it between two steps. So a faster link alone isn't enough.
  - **Done: write into the cache while the model answers other questions** ([AccretiX#110](https://github.com/TheHPXProject/AccretiX/issues/110), [llama.cpp#57](https://github.com/TheHPXProject/llama.cpp/pull/57), [llama.cpp#58](https://github.com/TheHPXProject/llama.cpp/pull/58), both merged 2027-01-01). The engine only sets a section of the cache aside, which no step uses. Other HPX tasks check the saved conversation and write its tiles there, and between two steps the engine takes it over.

    **On the card** (2027-01-01, one run each, 8 questions, four agents, two answered at a time; the cache had room for three conversations, without the store for all four). All answers are right, with the same 700 tokens in each run:

    | 24 requests | |
    | --- | ---: |
    | without the store, room for all | 20.0 s |
    | importing evicted conversations (6 imports) | 34.3 s |
    | computing them again (14 times) | 41.0 s |

    An import takes 1.72 s from the store and 0.56 s into the cache. Mostly the engine is busy with it for a few ms only, but in 3 of 11 imports it stood still for 0.8 to 1.8 s.
  - **Done: the engine no longer waits while it saves and evicts** ([llama.cpp#59](https://github.com/TheHPXProject/llama.cpp/pull/59), merged 2027-01-01). Those 3 imports had to evict a conversation whose last part was still on its way to the store, and the engine waited for that. It also copied each part out of the cache itself, 0.42 s for a whole conversation. Now other HPX tasks do both, and only the conversation itself waits. Measured on the card the same day, three runs each (median and range; the runs before were single ones), all with the same tokens as before:

    | | before | with #59 |
    |---|---:|---:|
    | room for all four conversations, no store | 20.0 s | 19.2 s (19.2 to 19.8) |
    | importing evicted conversations | 34.3 s | 30.7 s (30.1 to 32.2) |
    | computing them again | 41.0 s | 35.8 s (35.4 to 36.1) |
    | longest time an import held up the engine (runs recorded with Tracy included) | 1.8 s | 3.4 ms |
    | the engine's time for saving a whole conversation | 419 ms | 0.1 ms |

    What is left is the network: a conversation of about 700 tokens (95 MiB) takes 1 to 4 s from the store, writing it into the cache 0.5 to 0.7 s beside the other conversations' steps.
  - **Done, in the same change as the import: save only what the store doesn't have** after computing a conversation again. The engine compares the tokens with those that it has sent, and sends from the first one that differs. In a run on the CPU with a model cut to three layers, 0.4 MiB were saved after that instead of a whole conversation of about 7.8 MiB. In the simulator it was 0.8 MiB, and the tokens were the same.
  - **Shorter imports** ([AccretiX#110](https://github.com/TheHPXProject/AccretiX/issues/110)). The network is now the longest part of an import, 1.72 of 2.3 s, and all three ideas are about it. The first is being built, the others aren't:
    - **Straight into the card's memory:** the store lies on the host, and the host can write into the card's memory over PCIe itself, as it does for the model's weights (5.6). The engine reserves the conversation's place, the store sends the data there, and the node gets only a short message. That leaves out the network and the node's own writing. Writing 95 MiB would take about 0.03 s at the speed measured for the weights (calculated). The most use is after the loss of a model, when all conversations come back at once. It is a device conduit for HPX: HPX moves the large data of a message through it, past the parcelport. It works in tests with files in place of the card's memory (2027-01-02), and isn't merged. Next are HPX's part ([hpx#9330](https://github.com/TheHPXProject/hpx/pull/9330), open), the access to the real card, the engine's and the store's side, a run in the simulator, and then the card.
    - **Write each part as it arrives,** instead of waiting for all of them. Then the network and the writing overlap, which saves at most about 0.5 s of each import (calculated).
    - **Fetch early:** if a conversation has to wait for its turn, its cache comes from the store meanwhile. Most of the time on the network can then pass while it waits anyway, which shortens its time to the first token. Each conversation fetched early needs memory on the model's locality, about 95 MiB for 700 tokens, so there has to be a limit. The choice between importing and computing again has to count what is already there.
  - **Open:** counting the saving in the choice, and a model that is killed on the card with the store. The store stays off by default.
  - `--model-kv-unified` is no way out: with a cache shared by all conversations the node's CPU computes the attention, and a step takes 7.1 s. AccretiX refuses it on Tensix cores now.

  Before the wider reads below (2026-12-28, llama.cpp's test program):

  - The node takes 2.0 s to read an answer of 80 tokens from the card's memory, one 32-bit word at a time, and 17 s for a conversation of 1037 tokens. Sending 80 tokens to the host over TCP takes 0.29 s.
  - Restoring the 1037 tokens takes 21.3 s, computing them again 4.4 s. Without a needless read ([llama.cpp#26](https://github.com/TheHPXProject/llama.cpp/pull/26), merged), and with the card's tiles kept as they are ([llama.cpp#29](https://github.com/TheHPXProject/llama.cpp/pull/29) to [#31](https://github.com/TheHPXProject/llama.cpp/pull/31), [AccretiX#75](https://github.com/TheHPXProject/AccretiX/pull/75), [AccretiX#77](https://github.com/TheHPXProject/AccretiX/pull/77), all merged), about 2.8 s were expected (calculated).
  - Most of it was the reading: about 14 of the 16 ms for each token that is saved.
  - **Done: wider reads of the card's memory** in [`chip_memory`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/main/libs/core/async_tensix/src/chip_memory.cpp) of hpx-blackhole-modules, with vector loads instead of single 32-bit words. Measured on the card with a test that only reads (2026-12-29): 548 MB/s instead of 8.3, with the same data. Reading an answer of 80 tokens would then take about 26 ms and a conversation of 1037 tokens 0.3 s (calculated), so sending over TCP becomes the largest part. `chip_memory` reads that way with [hpx-blackhole-modules#52](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/52) (merged).
  - **Import or compute again?** Prompts have become so fast on the card (2026-12-30) that the answer depends on the link. For a conversation of 630 tokens (93 MB):

    | | Time |
    |---|---:|
    | computing it again on the card | 0.78 s (measured) |
    | importing it over TCP | 0.8 to 1.5 s (calculated); 2.05 s (measured, see above) |
    | importing it over the PCIe parcelport ([AccretiX#118](https://github.com/TheHPXProject/AccretiX/issues/118)) | about 0.3 s (calculated), and 0.77 s for writing into the cache, during which the other conversations go on (see above) |

    So the model chooses the faster way for each conversation ([AccretiX#110](https://github.com/TheHPXProject/AccretiX/issues/110), 5.3). Computing again also keeps the Tensix cores from the other conversations, which an import mostly doesn't. With four conversations, importing was the faster way for that reason (see above); with 8 it isn't measured yet.

**A model that takes over the card from a lost one** (on the card since 2026-12-29)

A new model can go on with the weights and the queue of commands that a lost one left on the card, instead of loading everything again. Then the card may never be closed in between, and never be used by two models:

- A process of its own on the card's host (`hold_card`) keeps the card open, while the models come and go. It is in our fork of tt-metal ([tt-metal#1](https://github.com/TheHPXProject/tt-metal/pull/1), merged), the engine's side in [llama.cpp#35](https://github.com/TheHPXProject/llama.cpp/pull/35) (merged). On the card, without AccretiX: two programs used the card one after the other with one opening, and programs died ten times, also while they handed over a command, and each time the next one went on with the queue and gave the right results. These ran a model of one layer. Qwen3-4B was killed three times while it generated as well, and each time the next program loaded its weights again and gave the same 20 tokens as without interruption.
- Locality 0 starts it, asks it before each model is started, and tells it when a model's process has ended. AccretiX's side is [AccretiX#79](https://github.com/TheHPXProject/AccretiX/pull/79) (merged), tested with a stand-in for `hold_card`, and with its real code in the simulator, where a killed model was replaced in each run that killed one.
- **On the card, with AccretiX and all of Qwen3-4B** (2026-12-29 and 2026-12-30, four runs): 8 of 8 questions right in each. The model ran on a node, the agents on the host. In the first three runs it was killed after four answers, while idle, and the next one took over its queue without the card being opened again. In the first run, 168 s passed until HPX had noticed the loss, and 49.6 s more until the next model was there. In the second run, with [AccretiX#87](https://github.com/TheHPXProject/AccretiX/pull/87) (merged, see [5.2](#52-localities-that-come-and-go)), it was there 43 s after the kill, and in the third one **27 s after it**. The third run had the overlapping waits of [AccretiX#89](https://github.com/TheHPXProject/AccretiX/pull/89) and the faster writes to the card's memory (below). The fourth run had no kill and gave the same tokens for all eight conversations, so a model that takes over answers like one that was never lost. The 43 s of the second run:

  | | |
  | --- | --- |
  | loading the model, whose weights were still on the card | 24.9 s |
  | HPX waits for an answer of the lost locality; can go with [hpx#9148](https://github.com/TheHPXProject/hpx/pull/9148) (merged) | 5 s |
  | waiting for writes of the lost model that may still be on their way; since [AccretiX#89](https://github.com/TheHPXProject/AccretiX/pull/89) (merged, after this run) it begins with the known end of the old process instead of after the start of the new one, and overlaps with the wait above | 5 s |
  | from the loaded weights to the first request, probably filling the empty cache with zeros, which took 6.3 s in a test of the engine | about 6 s |
  | the rest: looking for the old process, starting the new one | about 2 s |

  The parts come from the times in the logs, only the loading is measured by the program itself. In the third run, loading took 17.8 s of the 27 s. The answers took 59 s in the first run, against 53 s for the same questions with everything in one program on the node. The kill between two questions is only in the program for these tests. Not tried: killing a model at work.
- **The weights stay on the card, too** ([AccretiX#82](https://github.com/TheHPXProject/AccretiX/pull/82), merged). The next model gets the same places for its tensors. It reads the tiles of each tensor back, compares their checksum with that of the converted file (`--model-converted-weights`), and loads only from the first tensor on that differs. It trusts nothing that the lost model has left behind. In the simulator, with one layer of Qwen3-4B, the next model found all 521 MB of tiles; with one byte damaged it kept 442 MB and loaded the rest. Both runs ended normally, with the same tokens as one without a kill. The embedding is also needed in the model's own memory, and that copy is sent each time. On the card, the models of the first run found all 4.3 GB of tiles and were loaded in 31.9 and 31.5 s, instead of the 110 to 118 s that a node needs to read and convert the weights itself. 26.5 s of that were reading the tiles back and computing the checksums on one core. With the checksums on a second core ([AccretiX#88](https://github.com/TheHPXProject/AccretiX/pull/88), merged) it is 20.3 s, and 24.9 s for loading (second run); in the third and fourth run, loading took 17.8 and 17.4 s. About 12 s should be possible (calculated from the 10 s for reading and the 11 s for the checksums, side by side): in one of six steps the next piece came 5 to 16 ms late, about 6 s in all. The cause isn't known yet. It helps at nearly every start, not only after a loss. The tiles also outlast closing and opening the card: since 2026-12-30 the first model of nearly every run on the card found those of the run before. **Sending all converted weights** from locality 0 took 98.5 s in the second run, only a little less than reading and converting them on the node. 45 s of it are the engine's writes to the card; the rest is the way over TCP and the checksums. The writes go word by word, 32 bits at a time. In a test on the card (2026-12-29), vector stores wrote 609 MB/s instead of 77. hpx-blackhole-modules has them since [#53](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/53) (merged 2026-12-30). With them, sending all weights took **68.1 s** (third run).
- **The host writes the weights into the card's memory itself**, if they aren't there when the first model loads: after a reset or a loss of power, for another model, or when the engine places them elsewhere. They then no longer go over TCP to the node. In all other cases they are still on the card, also after it was closed and opened again. `hold_card` writes them from a list ([tt-metal#5](https://github.com/TheHPXProject/tt-metal/pull/5), merged 2027-01-01), and the engine tells where each weight belongs ([llama.cpp#61](https://github.com/TheHPXProject/llama.cpp/pull/61), merged 2027-01-01). AccretiX makes the list and asks `hold_card` for it ([AccretiX#159](https://github.com/TheHPXProject/AccretiX/pull/159), merged 2027-01-02). The model then loads as above: it compares checksums, and gets over the network only what is wrong. All three parts together passed in the simulator. Measured on the card on 2027-01-02, without a model: `hold_card` writes the 4.29 GB of Qwen3-4B's weights in 1.3 to 1.5 s; over TCP they take about 64 s. A whole start of AccretiX on the card this way (2027-01-02, none of the weights there before): loading the model took **19.7 s** instead of 68.1 s, close to the 17.3 s with all weights already there. `hold_card` needed 2.7 s of it, and all 8 questions were answered right. What remains is mostly reading the tiles back for the checksums, and the 413 MB that the node itself needs, over the network.
- **Times of the requests** (`--model-times`, [AccretiX#87](https://github.com/TheHPXProject/AccretiX/pull/87), merged), second run, one conversation at a time: the first prompt of a question, about 629 tokens, takes 3.5 s, the later ones with about 60 new tokens 0.17 to 0.20 s, and a token of a reply 45 ms. The prompts are half of the time for the answers (30.8 of 62.3 s). In the third and fourth run, without the backend's own log of its times (`GGML_TENSIX_TIMES`) and with the faster writes, the first prompt takes 2.6 s and a token 41 ms; how much comes from which of the two isn't known.
- It needs the certain end of a lost locality (5.2, [AccretiX#78](https://github.com/TheHPXProject/AccretiX/pull/78), merged). Without that the card is opened anew. A program on a node also waits for earlier writes to the card before it moves a window ([hpx-blackhole-modules#50](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/50), merged).

**Where the time goes on the node** (recorded with Tracy, 2026-12-30, [AccretiX#96](https://github.com/TheHPXProject/AccretiX/issues/96))

30 s of AccretiX with the model on a node of the card and one conversation at a time. Recording makes prompts about 20% slower and tokens 3%, so the shares are more reliable than the times.

| mean | first prompt, about 630 tokens | token |
| --- | --- | --- |
| in all | 3269 ms | 41.9 ms |
| writing arguments and commands to the queue | 74% | 55% |
| waiting for the Tensix cores | 0.3% | 16% |
| replays of recorded command lists | 82,203 | 834 |
| `SET_ROWS`, writing the KV cache | 56% | 8% |
| `FLASH_ATTN_EXT`, the attention | 24% | 8% |
| `MUL_MAT` | 6% | 25% |

In a first prompt, the X280 cores can't write commands fast enough to keep the Tensix cores busy. The number of replays decides: on average, each costs 11 to 16 µs, and 14 to 24 µs more with new arguments. The KV cache is written with one replay for each token, layer, and K or V, 45,288 in a first prompt. The recording doesn't show the Tensix cores themselves.

Each step is judged by two numbers, for one conversation and for several at once:

- **The time to the first token:** 0.67 s for a new question and about 0.05 s for later prompts (2026-12-31), 2.7 and 0.14 s before steps 2 and 3 below. Step 1 can shorten it further, and sharing the instructions ([AccretiX#85](https://github.com/TheHPXProject/AccretiX/issues/85)), about 580 of the 630 tokens of a first prompt.
- **Tokens/s from there on:** 33 with one conversation (30.5 to 30.7 ms for a token, 2026-12-31), 24 before steps 4 and 5 below. More needs P3 to P5 below.

What has to follow, with the most that each step can gain:

| | what | at most |
| --- | --- | --- |
| 1 | zones inside a single write, to see what takes its 11 to 24 µs | helps every replay |
| 2 | **done:** the KV cache written in blocks instead of single rows ([llama.cpp#44](https://github.com/TheHPXProject/llama.cpp/pull/44)), on the card since 2026-12-30 together with step 3. TT-NN's `fill_cache` writes 32 cells at once, from a multiple of 32 on. Later prompts start anywhere: the engine cuts them so that only the rows before the first and after the last full block are written one by one. AccretiX switches this on with `ubatch_aligned` ([AccretiX#101](https://github.com/TheHPXProject/AccretiX/pull/101)) | 1.8 s of a first prompt |
| 3 | **done:** one attention for all tokens of a pass (P2 below), for blocks of 32 tokens ([llama.cpp#47](https://github.com/TheHPXProject/llama.cpp/pull/47)). The results are no longer the same bits as token by token, but the eight conversations on the card got the same tokens as before | 0.8 s of a first prompt |
| 4 | **done:** fewer new arguments and fewer replays for a token (P1 below, [llama.cpp#49](https://github.com/TheHPXProject/llama.cpp/pull/49), with a change in the tt-metal fork, [tt-metal#2](https://github.com/TheHPXProject/tt-metal/pull/2)). The operations of a layer are one command list, so a token of Qwen3-4B needs about 63 replays instead of 832, with the same tokens. On the card since 2026-12-30 | measured: 5.8 of 40.8 ms of a token |
| 5 | **done:** picking the token on up to 110 Tensix cores instead of one, on the card since 2026-12-30, with the same tokens. It takes 0.08 ms, on one core 5.0 ms | measured: 5.0 of 35.0 ms of a token |
| 6 | **done:** one command list for every step, with 1 to 32 tokens of any conversations ([llama.cpp#52](https://github.com/TheHPXProject/llama.cpp/pull/52)), on the card since 2026-12-31. Prompts that don't fill 32 tokens, several conversations and guessed tokens need no lists of their own any more | measured: 63 of 112 ms of a later prompt |
| 7 | record again after each step; recorded after steps 2 and 3, after step 4, after step 5 and after step 6 | |

**Steps 2 to 5 on the card** (2026-12-30): 8 of 8 questions right in each run, with the same tokens as before. One conversation at a time, Tracy built in, nobody recording:

| | before | with steps 2 and 3 | with step 4, too | with step 5, too |
| --- | --- | --- | --- | --- |
| the first prompt of a question, about 630 tokens | 2.70 s | 0.79 s | 0.78 s | **0.77 s** |
| the later prompts, about 60 new tokens | 141 ms | 128 ms | 117 ms | **111 ms** |
| a token of a reply | 40.9 ms | 40.8 ms | 35.0 ms | **30.0 ms** |
| all 24 requests to the model | | 37.2 s | 32.8 s | **29.2 s** |

**Step 6 on the card** (2026-12-31, one run with each, Tracy compiled out, 8 of 8 right): a first prompt takes 0.67 instead of 0.77 s, a later one **49 instead of 112 ms**, and all 24 requests 27.7 instead of 29.2 s. A single token takes 30.7 instead of 30.0 ms, all of it in the attention, which probably has too few cores now; a repair could save at most 0.8 ms. In two of the eight conversations some numbers of a tool call are written differently (`0` or `0.0`, with or without a space), with the same values. While it answers, the card takes 55 W, which is 2.2 J for each generated token, without the host.

How much of it steps 2 and 3 bring each can't be told from these runs.

**What limited a reply before step 4** (from the recording of the runs with steps 2 and 3, 494 tokens of 40.6 ms): the queue has room for 64 commands, about one and a half layers. It is full for the first time after 15.6 ms. From then on the X280 core waits for room in nearly every layer: a layer takes 0.88 ms instead of the 0.82 ms that writing alone takes. So fewer commands make a reply faster only as far as they save time on the card's side, too. After the last command, the core waits 8.5 ms for the card. 5.0 ms of that are the choice of the token, which runs on a single Tensix core; on several cores it could be shorter. Since step 5 it takes 0.08 ms.

**Now** (recording of the runs with step 5, medians): a token's commands are written after 18.9 ms, and 8.2 ms of that are waits for space in the queue. Then the core waits 10.9 ms for the card. So the Tensix cores set the pace of a reply now.

**Which programs take that time** (2026-12-30, the start and end of each program noted by the card's dispatcher, [tt-metal#3](https://github.com/TheHPXProject/tt-metal/pull/3); medians of the 22 tokens of one reply): of 29.4 ms from token to token, the matrix products take 21.1. They read 4.27 GB of weights at 203 GB/s, close to the 209 GB/s measured as the limit of the four DRAM channels that the nodes' Linux leaves us. Norms take 2.2 ms, the attention 1.4, all other programs 3.2, and for 1.5 ms nothing runs. **So reading the weights is the limit now,** and P3 below, which gets several tokens from reading them once, comes next. Tracy can show these programs live, with their names, next to what the node does ([llama.cpp#55](https://github.com/TheHPXProject/llama.cpp/pull/55) and [#56](https://github.com/TheHPXProject/llama.cpp/pull/56), merged 2026-12-31); tried in the simulator, not on the card yet. One recording with the host and the nodes: [AccretiX#117](https://github.com/TheHPXProject/AccretiX/issues/117).

**Planned: faster tokens and prompts** (2026-12-28, [AccretiX#65](https://github.com/TheHPXProject/AccretiX/issues/65))

Tenstorrent [publishes](https://github.com/tenstorrent/tt-metal/blob/main/models/README.md) 33.1 tokens/s for each of 32 users with Llama 3.1 8B on one P150, and [42](https://github.com/tenstorrent/tt-metal/pull/55080) after a later change; with Qwen3-4B we are at 33 tokens/s for one conversation (2026-12-30) and 7 for each of 16 (measured before the steps above). For prompts the distance is larger: [2048 tokens in 243 ms](https://github.com/tenstorrent/tt-transformers/pull/96), against about 630 in 0.67 s here (1024 took 4.25 s before the KV cache was written in blocks). Their runs use all 8 DRAM channels of the card and 128-token prompts for the table; the nodes' Linux leaves us 4 channels. Reading the weights takes 21 of our 30 ms per token (see above), so the memory is the limit now. Done are P1 and P2 for the most part; P3 comes next:

| | what | first, or where it stands |
| --- | --- | --- |
| P1 | one command list for each layer, instead of one for each operation ([llama.cpp#49](https://github.com/TheHPXProject/llama.cpp/pull/49), merged): about 30 of the 49 ms were writing commands or waiting for space in the queue | done, a token takes 35.0 instead of 40.8 ms (step 4 above), and 30.0 with step 5. Lists for prompts and for several conversations came with step 6. Left: one for the last layer |
| P2 | prompts in blocks, with one attention for the whole block instead of one for each token (70 of the 115 ms in the graphs of a step of 32) | done for blocks of 32 tokens (steps 2 and 3 above). Left: larger blocks |
| P3 | guessing tokens by looking them up in the prompt, several checked in one step: agents repeat names of tools, JSON and numbers | in the engine ([llama.cpp#23](https://github.com/TheHPXProject/llama.cpp/pull/23), merged): a third of the steps, all 66 answers right (5.5). [llama.cpp#25](https://github.com/TheHPXProject/llama.cpp/pull/25), which it needs on the card, is merged. The Tensix cores already pick the tokens of all rows of a step. AccretiX has an option for it ([AccretiX#129](https://github.com/TheHPXProject/AccretiX/pull/129), merged). Command lists for steps with several tokens are in the engine as well ([llama.cpp#52](https://github.com/TheHPXProject/llama.cpp/pull/52), merged), and shorter guesses are filled up, so that conversations share a pass ([AccretiX#142](https://github.com/TheHPXProject/AccretiX/pull/142), merged 2026-12-31). Left: a run with guesses on the card |
| P4 | the weights sharded by DRAM bank, with two readers per bank ([28% for Tenstorrent](https://github.com/tenstorrent/tt-metal/pull/55080)) | the products read at 203 GB/s with one reader for each bank; whether a second one gets more from the four channels isn't tried |
| P5 | 4 bits instead of 8 for two of the three feed-forward matrices, 21% less to read | tried on the CPU with weights rounded that way: 65 of 66 answers right, so it isn't used for both matrices. Not tried: only one of the two |

Also open: opening the device from the card (today the host opens it and hands the queue over); checking that tt-metal on riscv64 and on x86 compute the same cache keys; a UMD transport for the L2CPU windows, as a contribution to tt-umd; tt-metal in CI with a nightly job ([AccretiX#122](https://github.com/TheHPXProject/AccretiX/issues/122)); changing the model's grid when it moves (a KV cache made with another grid can be used, but the tokens may differ). Kernels from [tt-llama.cpp](https://github.com/tenstorrent/tt-llama.cpp) (MIT) can be taken over, but its backend drives the card from the host and doesn't fit as it is.

### 5.7 The tools' kernels on the Tensix cores

*Stage [4a](#stage-4a) of the [table in section 4](#4-where-it-stands-the-stages).*

**Done** (steps 0 to 7e, all merged)

- A pool of Tensix cores per locality. An agent takes a core with its first call and gives it back when it moves, is parked or ends. Each core is locked with a file (`flock`), which Linux releases when a locality is killed.
- [`choosing_executor`](https://github.com/TheHPXProject/AccretiX/blob/6c89d27c0c1a94778d463fafc44aba87b5b7ba5d/src/tensix/choosing_executor.hpp#L119) (AccretiX): each call runs where it was faster so far, on an X280 or a Tensix core, and on the CPUs when no core is free. Each step records where its kernel ran, and the record moves with the agent's conversation.
- The rod in `float` with one source for both sides: identical bits for 45 rods with several points and steps each (`tests/tensix/rod_kernels_test.cpp`).
- Kernels are listed with [`HPX_TENSIX_KERNELS`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/kernel/kernel_list.hpp#L261) and compiled into a program for the Tensix cores. The build for the nodes takes the program of an x86 build (sfpi exists only for x86\_64), checked by digest ([modules#4](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/4), [#7](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/7), [#8](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/8)).
- 30 cores per node, one window per core ([modules#11](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/11)); `--tensix-node=auto`.
- On the card (2026-12-20): 30 of 30 answers on every node, also with two programs on one node and four programs on four nodes. For the rod, a Tensix core is 1.5 to 3.4 times slower than an X280 core (it uses only its scalar processor), so a gain needs several cores per rod or their vector unit (5.8).
- The plate ([AccretiX#5](https://github.com/TheHPXProject/AccretiX/pull/5)): `for_each` over a zip iterator on a Tensix core or the CPUs ([hpx-blackhole-modules#20](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/20)), a core given back after each simulation; right in ttsim, not run on the card yet.

**Missing**

- [Step 7f](https://github.com/TheHPXProject/AccretiX/issues/19): stage 3 on the card with Tensix cores.
- The plate on the card with Tensix cores ([AccretiX#120](https://github.com/TheHPXProject/AccretiX/issues/120)).
- An executor that learns ([steps 22a](https://github.com/TheHPXProject/AccretiX/issues/31) to [22c](https://github.com/TheHPXProject/AccretiX/issues/31)): predict sizes, limit trial calls, keep what it learned between runs.
- The rod and plate kernels on the vector unit, through the datapar backend instead of the scalar processor ([AccretiX#120](https://github.com/TheHPXProject/AccretiX/issues/120)).

### 5.8 The datapar backend for the Tensix cores

*Stage [4a](#stage-4a) of the [table in section 4](#4-where-it-stands-the-stages). HPX's part: [section 6.2](#62-merged), "Datapar and tuning".*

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
| [#43](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/43), [#45](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/45) | the chunk functions that HPX's algorithms give together with their task size, as `for_each` does since [hpx#8879](https://github.com/TheHPXProject/hpx/pull/8879) | 2026-12-27 |

**Missing**

- [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html) through `par_simd.on(tensix_executor)`: the Tensix kernels exist (`datapar/find.hpp`, `datapar/minmax.hpp`, `datapar/mismatch.hpp` in `tensix_algorithms`), and since [hpx#8886](https://github.com/TheHPXProject/hpx/pull/8886) (merged 2026-12-22) HPX hands their chunks to the executor as named function objects (`find_iteration` and the like) instead of lambdas. Missing is the executor recognizing those types, as it recognizes `count_iteration` or `transform_iteration`.
- Data outside L1 (staging from DRAM, not started) ([AccretiX#121](https://github.com/TheHPXProject/AccretiX/issues/121)).
- Fusion of several loops, and element types besides `float`.
- Starting the cores in parallel: about 3 µs per core one after the other today, so more than 8 cores lose on small sizes.
- The X280 cores as the fallback: HPX's parallel algorithms on the nodes' own cores when all Tensix cores are busy, with both tuned by hpx_tune.
- Chunks in multiples of a tile (1,024 elements), an HPX follow-up; without it, chunks with partial tiles are right but slower.
- The element-wise algorithms spend most of the time left after [#31](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/31) copying out of the scratch tile; packing whole faces straight to the destination would cut it.
- Memory rates per executor in HPX: `get_chunking_costs` converts bytes to time at the host's rates, not those of a Tensix core's L1. [hpx#9061](https://github.com/TheHPXProject/hpx/pull/9061) (merged 2026-12-28) lets a backend outside HPX give the costs of its own loops; the measured values for the Tensix cores are still to come.

### 5.9 Simulations: rod, plate, and the missing third one

*Stage [5](#stage-5) of the [table in section 4](#4-where-it-stands-the-stages).*

- **Rod** ([`src/tools/simulation.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/tools/simulation.hpp)): 21 points, 2000 steps, 30 questions in [`questions/heat.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/heat.txt) (read, difference, when).
- **Plate** ([`src/tools/plate.hpp`](https://github.com/TheHPXProject/AccretiX/blob/main/src/tools/plate.hpp)): up to 128x128 points, 10000 steps, 24 questions in [`questions/plate.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/plate.txt); Qwen3-4B answers 24 of 24.
- **Mixed and both:** [`questions/mixed.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/mixed.txt) tests routing, [`questions/both.txt`](https://github.com/TheHPXProject/AccretiX/blob/main/questions/both.txt) the coordinator.
- **Missing: bodies under gravity** ([step 20](https://github.com/TheHPXProject/AccretiX/issues/32), "later"): an N-body agent with the fast multipole method written as a stencil.

A new kind of agent is a well-contained contribution: a kernel, its tools, a definition, questions with computed answers, and tests.

### 5.10 Communication: the network-on-chip parcelport, host and card

*Stage [3](#stage-3) of the [table in section 4](#4-where-it-stands-the-stages). HPX's part: [section 6.2](#62-merged), "Parcels and parcelports".*

**Done**

- [`parcelport_blackhole`](https://github.com/TheHPXProject/hpx-blackhole-modules/tree/main/libs/full/parcelport_blackhole) ([modules#1](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/1)) carries messages between the nodes through a reserved 16 MB block per node, written over the network-on-chip. An empty remote call takes 80 to 104 µs against 486 µs over TCP; 2.1 to 2.4 Gbit/s against 0.3; the stencil runs 4 times faster. With [hpx#8904](https://github.com/TheHPXProject/hpx/pull/8904) and [hpx#8923](https://github.com/TheHPXProject/hpx/pull/8923) a remote action between two nodes takes 79 µs instead of 99 (2026-12-23). With HPX's master of 2026-12-27 and `-march=rv64gcv` it takes 73 µs, a round trip of the pingpong 74 µs against 534 µs over TCP, at 2.7 Gbit/s sending and 3.1 Gbit/s receiving against 0.31 each. A 50-minute run with 4.8M calls was correct.
- **A parcelport between host and card over PCIe** ([hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40), merged 2026-12-25, after [#36](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/36), [#38](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/38) and [#39](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/39), merged 2026-12-24; in HPX [hpx#8928](https://github.com/TheHPXProject/hpx/pull/8928), [hpx#8945](https://github.com/TheHPXProject/hpx/pull/8945) and [hpx#8961](https://github.com/TheHPXProject/hpx/pull/8961)): the host is a peer of the nodes in the blackhole parcelport. Between the host and node 0 at 1750 MHz: a round trip of 46 to 48 µs, and of 42 µs against 347 µs over TCP with HPX's master of 2026-12-27; host to node 4.3 to 4.5 Gbit/s for a `std::vector`, 6.5 Gbit/s with `serialize_buffer` or a `std::vector` with `default_init_allocator`, against 0.7 to 1.0 over TCP; node to host 1.25 to 1.5 Gbit/s against 0.36, at the PCIe tile's limit for writes from the card. The module `bh_nodes` sets the host's window, so programs on the nodes need no root for it (blackhole-card-setup#2, and #3, which takes the host's block away from the nodes when the program that set it ends; both on the nodes since 2026-12-25).
- **The host with all four nodes over the PCIe parcelport** (2026-12-25): the pingpong between the host and two or four nodes gives each node 46.8 to 47.5 µs round trip and 4.5 to 4.7 Gbit/s from the host; HPX's remote action tests pass with the host and the four nodes as five localities; HPX's `1d_stencil_8` on the host and the four nodes takes 0.57 s over the parcelport against 1.10 s over TCP. The stencil first hung in its shutdown whenever x86 and riscv64 localities ran it together, over TCP too: Ubuntu's linker left HPX's iostreams component out of the host's program, and the nodes then waited for the console's stream objects. Fixed in [hpx#8975](https://github.com/TheHPXProject/hpx/pull/8975) (component dependencies kept with `--as-needed` linkers, and the iostreams shutdown doesn't wait if nothing was written); checked on the card with builds of it. Everything for the nodes has to be built with `-march=rv64gcv`, or the parcelport copies with 8-byte stores and the stencil takes 1.30 s ([modules#41](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/41), merged, documents it and warns at configure time; the toolchain file sets it since 2026-12-29; AccretiX's README has it since [AccretiX#34](https://github.com/TheHPXProject/AccretiX/pull/34)).
- **Localities that come and go in the blackhole parcelport** ([hpx#8996](https://github.com/TheHPXProject/hpx/pull/8996) for HPX's mailbox parcelports and [hpx-blackhole-modules#42](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/42) for the blackhole parcelport, both merged 2026-12-27): localities join a running program over the parcelport, leave it with `hpx::disconnect`, and die. A death is noticed by the parcelport's heartbeat, or when HPX disconnects the locality. A new locality can start on the node of one that has ended. Parcels to a peer that is gone fail with `locality_was_disconnected` instead of hanging. A locality launched with [`launch_connecting_locality`](https://docs.hpx.dev/latest/html/components/process/api/process.html), as AccretiX launches them, needs no setting of the parcelport: it finds its node number itself, and the other settings come from the environment or the nodes' configuration. Checked on files on one machine (the parcelport can use files instead of the card's memory): a test of nodes that join, leave, are killed and start again passes, and so do HPX's tests of late connecting localities (`locality_name`, `locality_id_reuse`, `decref_departed_locality`, `find_symbols_lost_locality`, `launch_process_on_host`), run unchanged over the parcelport. Two problems in HPX turned up: a locality connecting late got its registration answer through the new parcelport, which it doesn't read yet (fixed in the same series), and the last worker of a stopping locality stopped doing background work, so that parcels waited for their timeout ([hpx#8993](https://github.com/TheHPXProject/hpx/pull/8993), merged 2026-12-26; without it `locality_name` takes 21 s instead of 6 s).
- **Shared memory between the localities on one machine** ([hpx#9283](https://github.com/TheHPXProject/hpx/pull/9283), merged 2027-01-02): AccretiX's hub, model, stores and agents often are processes on the same host, which have talked over TCP so far. HPX can now be built with `HPX_WITH_PARCELPORT_SHM=ON` (Linux, off by default). Localities on the same machine then use shared memory by themselves, all others TCP. Localities may come, leave and be killed. It needs no OpenSHMEM or MPI, and goes on over TCP if there isn't enough room in `/dev/shm`.
- **When a link is lost** (merged 2026-12-27 and 28, all tested on files, not on the card):
  - HPX chooses the parcelport for a locality again when a parcelport's reach changes ([hpx#9013](https://github.com/TheHPXProject/hpx/pull/9013)), and parcels still queued go through another one, for instance TCP ([hpx#9060](https://github.com/TheHPXProject/hpx/pull/9060), [hpx-blackhole-modules#47](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/47)).
  - The parcelport tells supervision about a peer it has lost, which is then checked at once ([hpx#9019](https://github.com/TheHPXProject/hpx/pull/9019)). Supervision tells the parcelport about a locality it has fenced, which drops it after one second of silence instead of 30 ([hpx#9018](https://github.com/TheHPXProject/hpx/pull/9018), [hpx-blackhole-modules#46](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/46)).
- **A host that dies** ([hpx-blackhole-modules#48](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/48), merged 2026-12-28; tested on files, not on the card): the nodes write into the memory of the host's process, which the driver would free at once. A second process now holds that memory until the nodes have stopped writing, about 0.2 s if they run. A message of more than 512 KB on its way to the host could delay this by up to a minute, until [hpx#9102](https://github.com/TheHPXProject/hpx/pull/9102) (merged 2026-12-29). Hosts and nodes built before and after modules#48 don't work together.
- Host and card are also one HPX program over TCP. The host is in the nodes' network through tt-bh-linux's virtio network and a TAP device: a call between host and card takes about 0.4 ms, 46 MB/s from node to host, 136 MB/s back.

**Missing or open**

- **AccretiX's runs over the PCIe parcelport** ([AccretiX#118](https://github.com/TheHPXProject/AccretiX/issues/118)): on the card they use TCP today. With files in place of the card's memory, AccretiX runs over the parcelport without a change to its code, with the same answers (2026-12-30). Its tests pass there as well, once five of them don't count the second process that holds the host's memory as a locality; that correction isn't merged yet. After a program in which a node was killed, the next start waits until that node has been silent for `HPX_PARCELPORT_BLACKHOLE_PEER_TIMEOUT` (30 s by default); a shorter time for AccretiX is still to be chosen. What is left is the card, one small step after the other: the driver's cleanup write alone (below), host and nodes in order, the host killed, then AccretiX's questions, which have to give the same answers as over TCP. The node number from the `bh_nodes` driver and the launch onto a node with `on_host` can only be tried there.
- **AccretiX with the shared-memory parcelport:** prepared for its images, its CI, its tests and the [README](README.md), but not turned on yet, because a test found a hang (2027-01-02). If the agents' locality is killed while the hub's is still starting, the program often stops answering over shared memory: the test got stuck in six of six series, each after at most 7 good runs, while it passed 182 of 182 times over TCP. The cause isn't known yet. Apart from that, AccretiX's tests passed over shared memory in both images of the CI, 149 of 149 and 176 of 176. In the CI, one of the three builds will go on testing with TCP alone, which the card's nodes and the host use between them. A known limit: with settings that let idle workers sleep long, a message waits until a worker wakes up, as nothing wakes them as the operating system does for TCP. A wake-up in HPX is being built.
- **Large data straight from the host into the card's memory,** with a device conduit beside the parcelport: being built, for the import of conversations first (5.6). It works over TCP as well, and doesn't need the host in the blackhole parcelport, as the card never writes into the host's memory for it.
- [modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34), all nodes reaching the blocks through their uncached aliases, is closed unmerged: the uncached setting froze the machine (see the caution below) and isn't used.
- **Caution:** the uncached setting of [modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34) took the card machine down twice. On 2026-12-22 it froze a few seconds into a check of remote calls between two nodes, without a log line on the host or the nodes. On 2026-12-23 one node streaming into another's block through the uncached alias was fine, but two nodes streaming into each other's blocks through it (16 MB, 16 rounds) froze the machine again. The hardware watchdog did not reboot the machine; it had to be power-cycled. The uncached setting must not be used on the card; runs through the cached windows have gone on since without a hang, one small step at a time.
- Faster remote calls: of the about 73 µs of a remote call between two nodes the network needs less than 1 µs; the rest is HPX's own work, the largest part creating and encoding the two messages (the destination is cached since [hpx#8661](https://github.com/TheHPXProject/hpx/pull/8661)).
- Why posted writes on a fixed channel can hang a node, and why HPX can hang if the parcelport fails to start.
- **Localities on the nodes end by themselves once locality 0 is lost,** also if they are still starting ([hpx#9136](https://github.com/TheHPXProject/hpx/pull/9136)). AccretiX's do so through supervision (exit code 69, [README](README.md#localities-that-come-and-go)). Over the parcelport this is tested on files: locality 0 was killed at 23 moments, and all localities ended, those at work after about 2 s, those still starting at their limit of 15 s. Not tried on the card.
- **For now the host must not take part in the blackhole parcelport on the card:** late writes of the nodes could reach memory of the host that belongs to another program by then. The second process (above) prevents that. If it is killed together with the host, only tt-kmd's cleanup write is left, with which the driver tells the nodes that the host is gone. It is written and tested on files ([hpx-blackhole-modules#51](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/51)); the driver's real write hasn't been tried and is the next step. Host and card talk over TCP meanwhile.
- `bh_nodes` marking a node gone when its device file is closed, a third way to notice a death; later.
- Parcels still addressed to the old locality id of a node can reach a new run on the same node.
- On the card, a node killed while parcels flow to it hasn't been tried; once the host may take part again, the card tests go: host alone, nodes joining one by one, a node leaving and joining in a loop, a node killed and restarted, then the host killed.

### 5.11 The card platform

*Stage [3](#stage-3) of the [table in section 4](#4-where-it-stands-the-stages). HPX's part: [section 6.2](#62-merged), "The card, building and the runtime".*

**Done:** Linux (tt-bh-linux, Debian 13) on all four nodes; the host in their network; HPX cross-compiled for riscv64 (GCC 14.2 with a sysroot from a node) and built natively on a cluster's RISC-V nodes; the `bh_nodes` kernel module, so programs on the nodes need no root for the parcelport; HPX's RVV datapar backend ([hpx#8652](https://github.com/TheHPXProject/hpx/pull/8652)), up to 29 times faster than scalar code. The setup is in blackhole-card-setup (not public yet).

**Open:** ([AccretiX#123](https://github.com/TheHPXProject/AccretiX/issues/123)) proposing the tt-bh-linux patches upstream; cache sizes in the device tree; trying newer firmware; longer runs; the unit tests of the algorithms and distributed modules on the card; why the card machine froze twice, and a way to recover it from a hang of the card (the watchdog did not); migrating a component between the host and a node ([AccretiX#112](https://github.com/TheHPXProject/AccretiX/issues/112)), for example the KV store to a node and back (not tried yet; between cluster nodes with x86-64, arm64 and RISC-V, agents move since 2026-12-30); HPX releasing thread stacks on recycle costs threads deeper than one page 11 to 21 µs on the X280 cores (1.6 to 2.7 µs on x86): [hpx#8949](https://github.com/TheHPXProject/hpx/pull/8949) (merged) keeps a configurable part resident, [hpx#8957](https://github.com/TheHPXProject/hpx/pull/8957) (merged) releases stacks when a worker is idle, which is the default since [hpx#8974](https://github.com/TheHPXProject/hpx/pull/8974) (merged), and [hpx#8970](https://github.com/TheHPXProject/hpx/pull/8970) (merged) keeps transparent huge pages off thread stacks. Programs that use the Tensix cores through `/dev/mem` still run as root.

### 5.12 More cards

*Stage [7](#stage-7) of the [table in section 4](#4-where-it-stands-the-stages).*

This waits for the second card ([AccretiX#124](https://github.com/TheHPXProject/AccretiX/issues/124)). It goes into a different machine, connected to the first card by cable, so each card has its own host. Open: whether both hosts can bring up the link and tt-metal's fabric independently, or whether the fabric needs one host that drives both chips. Planned is a second path in the parcelport over tt-metal's Ethernet fabric between cards. Checks come first: write order across the link, whether the X280 nodes reach the Ethernet cores, whether the fabric firmware coexists with Linux and the Tensix work, and speed.

Single-card assumptions to remove: [`card_node()`](https://github.com/TheHPXProject/hpx-blackhole-modules/blob/e4c0740ce2db2d5f27e88f7aeb37579c68693552/libs/core/async_tensix/include/hpx/async_tensix/device_memory.hpp#L141) returns 0 to 3, AccretiX's `--tensix-node`, and the card tools reset only `/dev/tenstorrent/0`. Two cards didn't boot in the one PC tried so far.

### 5.13 Many agents and one model: compared with other systems

*Stages [2](#stage-2) and [6](#stage-6) of the [table in section 4](#4-where-it-stands-the-stages).*

How other systems divide a language model among many agents, and what of it AccretiX has (compared 2026-12-29). Most of them serve large clusters of GPUs, and their figures are their authors' own. They show the direction, not what AccretiX would gain.

| what others do | AccretiX | when |
| --- | --- | --- |
| keep an agent's KV cache between its steps | done ([sessions](docs/model-sessions.md)) | |
| move caches to a store and back | done on the host (5.3); on the card to be measured again with the faster reads | in progress |
| continue after a failure | done for agents, hub, model and stores; missing after the loss of locality 0 ([step 21d](https://github.com/TheHPXProject/AccretiX/issues/25)) | planned |
| share the instructions between agents ([NVIDIA Dynamo](https://developer.nvidia.com/blog/full-stack-optimizations-for-agentic-inference-with-nvidia-dynamo/) ranks them as the most valuable part of the cache) | done on the CPU, off by default ([AccretiX#95](https://github.com/TheHPXProject/AccretiX/pull/95)); not tried on the card yet ([AccretiX#85](https://github.com/TheHPXProject/AccretiX/issues/85)) | first |
| admit by the size of the cache, limit what waits ([a study of overload](https://arxiv.org/abs/2611.02543)) | missing: a fixed number of agents, any number of questions ([AccretiX#86](https://github.com/TheHPXProject/AccretiX/issues/86)) | first |
| cancel requests that nobody waits for | done ([AccretiX#86](https://github.com/TheHPXProject/AccretiX/issues/86)) | |
| keep a cache for as long as a tool is expected to take ([Continuum](https://arxiv.org/abs/2511.02230), [SAGA](https://arxiv.org/abs/2605.00528)), and load it back ahead of time ([TokenCake](https://arxiv.org/abs/2510.18586)) | missing: evicts the least recently used, imports when the agent asks. Today's tools take so little time that this gains little | with slow tools of other MCP servers (5.4) |
| shorten long conversations ([CARTA](https://arxiv.org/abs/2612.14381)) | missing; a conversation has room for 4096 tokens by default | with results that are texts |
| an order that is fair to each user or agent ([Autellix](https://arxiv.org/abs/2502.13965)) | order of arrival | with several users |
| several tool calls at once | one for each step | later; in [one large trace](https://arxiv.org/abs/2612.11778) 84.5% of the requests make only one |
| choose the model by cache and load, and let idle ones take work | one model | with the second card (5.12). In [Microsoft's traces](https://arxiv.org/abs/2610.22863) the reuse of the cache falls from 89% to 29% if an agent's next request goes to another deployment |
| place agents by load | one locality after the other (`next_place`) | with tools that compute for long |

What is later in this table is collected in [AccretiX#125](https://github.com/TheHPXProject/AccretiX/issues/125).

**Proposed order**

1. **Measure** the common part of the prompts, and how long requests wait at the model.
2. **Share the instructions** ([AccretiX#85](https://github.com/TheHPXProject/AccretiX/issues/85)): computed once for each kind of agent, and copied into each new conversation. Works on the CPU, where it halves the time of all questions (5.5); on the card it is still to be tried. The rod's are 580 tokens, about 19.5 of the 22 to 24 s that prompts take in the runs with 8 questions on the card (5.6; calculated). With the model in a locality of its own, the first prompts of 8 questions took 27.8 s of 62.3 s for all answers (measured, 2026-12-29).
3. **Overload** ([AccretiX#86](https://github.com/TheHPXProject/AccretiX/issues/86)): requests that nobody waits for are cancelled, and waiting doesn't count as work ([AccretiX#136](https://github.com/TheHPXProject/AccretiX/pull/136), merged 2026-12-31). Still to do: admit by the size of the cache, and refuse questions with a clear error when too many wait. Parking agents ([AccretiX#50](https://github.com/TheHPXProject/AccretiX/issues/50)) is then for conversations that grow beyond what was expected.
4. **With the tools of other MCP servers** ([step 21e](https://github.com/TheHPXProject/AccretiX/issues/84)): a time limit for each tool, keeping caches by the time a tool is expected to take, and shortening conversations.
5. **With the second card:** choose the model by cache and load.

## 6. HPX pull requests that AccretiX needs or uses

### 6.1 Open

As of 2027-01-02. [#8767](https://github.com/TheHPXProject/hpx/pull/8767) was closed in favor of [#8771](https://github.com/TheHPXProject/hpx/pull/8771) (2026-12-25), and that one is closed since [#9189](https://github.com/TheHPXProject/hpx/pull/9189), which contains it, was merged.

| PR | what | milestone |
| --- | --- | --- |
| [#8830](https://github.com/TheHPXProject/hpx/pull/8830), [#8791](https://github.com/TheHPXProject/hpx/pull/8791), [#8789](https://github.com/TheHPXProject/hpx/pull/8789) | supervision: the seeded started event, observers before a peer restart, peer state until its last registry leaves | 2.2.0 |
| [#8765](https://github.com/TheHPXProject/hpx/pull/8765), [#8764](https://github.com/TheHPXProject/hpx/pull/8764) | abandon only calls before a peer fence; bounded termination probes | 2.2.0 |
| [#8769](https://github.com/TheHPXProject/hpx/pull/8769) | TCP: asynchronous connects | 2.2.0 |
| [#8786](https://github.com/TheHPXProject/hpx/pull/8786) | cancel a pending AGAS symbol namespace subscription | 2.2.0 |
| [#9065](https://github.com/TheHPXProject/hpx/pull/9065) | supervision: events to each observer independently | 2.2.0 |
| [#9064](https://github.com/TheHPXProject/hpx/pull/9064) | answer a repeated late registration again if the first answer was lost | 2.2.0 |
| [#9127](https://github.com/TheHPXProject/hpx/pull/9127) | shutdown after a disconnect that failed, and an error of its own for a locality that is already gone | none yet |
| [#9330](https://github.com/TheHPXProject/hpx/pull/9330) | several device conduits at the same time, for instance UCX to other machines and one to the card (5.10) | 2.1.0 |
| [#9332](https://github.com/TheHPXProject/hpx/pull/9332) | a locality that connects late could wait forever for the answer to its registration, if it got the port of one that had been refused (5.2) | 2.1.0 |
| [#8635](https://github.com/TheHPXProject/hpx/pull/8635) | an observer that unregisters itself in its own callback | 2.1.0 |
| [#9081](https://github.com/TheHPXProject/hpx/pull/9081) | a parcel that can't be encoded or sent: the caller gets the original exception | 2.2.0 |
| [#8794](https://github.com/TheHPXProject/hpx/pull/8794), [#8796](https://github.com/TheHPXProject/hpx/pull/8796) | calls to a component that moves while its locality is lost; commits and cleanup of a migration matched to their attempt | 2.2.0 |

Open follow-up issues from stage 3, all 2.2.0: [#8762](https://github.com/TheHPXProject/hpx/issues/8762), [#8763](https://github.com/TheHPXProject/hpx/issues/8763), [#8772](https://github.com/TheHPXProject/hpx/issues/8772), [#8776](https://github.com/TheHPXProject/hpx/issues/8776), [#8777](https://github.com/TheHPXProject/hpx/issues/8777), [#8779](https://github.com/TheHPXProject/hpx/issues/8779), [#8780](https://github.com/TheHPXProject/hpx/issues/8780), [#8782](https://github.com/TheHPXProject/hpx/issues/8782), [#8784](https://github.com/TheHPXProject/hpx/issues/8784) and [#8785](https://github.com/TheHPXProject/hpx/issues/8785). [#8761](https://github.com/TheHPXProject/hpx/issues/8761), [#8775](https://github.com/TheHPXProject/hpx/issues/8775), [#8778](https://github.com/TheHPXProject/hpx/issues/8778) and [#8781](https://github.com/TheHPXProject/hpx/issues/8781) are closed; [#8783](https://github.com/TheHPXProject/hpx/pull/8783) is a pull request, merged.

### 6.2 Merged

The HPX pull requests that AccretiX or its stages needed or found, or that fix or improve what it uses, merged into HPX master (149 of them until 2027-01-02, dates in US Central time), and 45 optimizations of HPX that this work triggered, at the end. Unless marked, they are on milestone 2.1.0.

**Localities that come and go, and supervision (stage 3)**

| PR | what | merged |
| --- | --- | --- |
| [#8614](https://github.com/TheHPXProject/hpx/pull/8614) | Complete outstanding calls to a locality that is gone | 2026-12-15 |
| [#8663](https://github.com/TheHPXProject/hpx/pull/8663) | Don't register localities while locality 0 is shutting down | 2026-12-17 |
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
| [#8795](https://github.com/TheHPXProject/hpx/pull/8795) | Preserve worker activity across abandoned termination probes | 2026-12-27 |
| [#8803](https://github.com/TheHPXProject/hpx/pull/8803) | Don't hang or crash when two localities disconnect at the same time | 2026-12-21 |
| [#8809](https://github.com/TheHPXProject/hpx/pull/8809) | Don't wait without bound in wait_or_handle_timeout with an error code | 2026-12-21 |
| [#8811](https://github.com/TheHPXProject/hpx/pull/8811) | Fix the build of force_disconnect_unreachable_peers after [#8745](https://github.com/TheHPXProject/hpx/pull/8745) | 2026-12-20 |
| [#8818](https://github.com/TheHPXProject/hpx/pull/8818) | Keep supervision agents alive while delivering a notification | 2026-12-20 |
| [#8842](https://github.com/TheHPXProject/hpx/pull/8842) | Wake the runtime stop waiter when a shutdown step throws | 2026-12-26 |
| [#8849](https://github.com/TheHPXProject/hpx/pull/8849) | Supervision: don't let a stuck observer delay the events for others | 2026-12-21 |
| [#8856](https://github.com/TheHPXProject/hpx/pull/8856) | Don't let lost localities block the shutdown of a locality | 2026-12-21 |
| [#8875](https://github.com/TheHPXProject/hpx/pull/8875) | Make the supervision failure-detection timeout configurable | 2026-12-22 |
| [#8883](https://github.com/TheHPXProject/hpx/pull/8883) | Name the lost locality in its error, and find names while a locality is being lost | 2026-12-22 |
| [#8899](https://github.com/TheHPXProject/hpx/pull/8899) | Never give out a locality id again once its locality has left | 2026-12-22 |
| [#8919](https://github.com/TheHPXProject/hpx/pull/8919) | Print progress lines in the discovery_lost_locality test | 2026-12-23 |
| [#8924](https://github.com/TheHPXProject/hpx/pull/8924) | Take over a cached entry when a locality registers | 2026-12-24 |
| [#8951](https://github.com/TheHPXProject/hpx/pull/8951) | Start the target in supervision_observer_killed after registering | 2026-12-24 |
| [#8954](https://github.com/TheHPXProject/hpx/pull/8954) | Drop a remote observer whose locality dies before it answers its initial notification | 2026-12-25 |
| [#8966](https://github.com/TheHPXProject/hpx/pull/8966) | Wait for the mirrored peer state in the registry_mirroring test | 2026-12-25 |
| [#8973](https://github.com/TheHPXProject/hpx/pull/8973) | Let the discovery tests survive a stalled root and never hang | 2026-12-26 |
| [#8976](https://github.com/TheHPXProject/hpx/pull/8976) | Seed the local state of a remote peer in registry::join | 2026-12-26 |
| [#8982](https://github.com/TheHPXProject/hpx/pull/8982) | Report a normal leave to observers, suspect silent peers | 2026-12-27 |
| [#9002](https://github.com/TheHPXProject/hpx/pull/9002) | End all localities when hpx_main throws instead of hanging | 2026-12-27 |
| [#9019](https://github.com/TheHPXProject/hpx/pull/9019) | supervision: probe a locality at once that a parcelport has lost | 2026-12-27 |
| [#9025](https://github.com/TheHPXProject/hpx/pull/9025) | Streamline the recent supervision and supervision_dispatch additions | 2026-12-27 |
| [#9051](https://github.com/TheHPXProject/hpx/pull/9051) | Give the cores of a locality that is gone to the next one | 2026-12-27 |
| [#9054](https://github.com/TheHPXProject/hpx/pull/9054) | Ignore the sweep timer's lock while checking for held locks | 2026-12-27 |
| [#9089](https://github.com/TheHPXProject/hpx/pull/9089) | Keep the state of a peer while another registry uses it | 2026-12-30 |
| [#9172](https://github.com/TheHPXProject/hpx/pull/9172) | Remove localities that are lost while the application shuts down | 2026-12-30 |

**Launching localities and naming them**

| PR | what | merged |
| --- | --- | --- |
| [#8698](https://github.com/TheHPXProject/hpx/pull/8698) | Launch processes and localities on another host | 2026-12-17 |
| [#8745](https://github.com/TheHPXProject/hpx/pull/8745) | Let a launched locality report its id to the launcher | 2026-12-20 |
| [#8755](https://github.com/TheHPXProject/hpx/pull/8755) | Launch a connecting locality without waiting for it to connect | 2026-12-20 |
| [#8887](https://github.com/TheHPXProject/hpx/pull/8887) | Give localities explicit names (hpx.locality_name) | 2026-12-24 |
| [#8895](https://github.com/TheHPXProject/hpx/pull/8895) | Fail the synchronous connecting-locality launch if the process exits early (milestone 2.2.0) | 2026-12-22 |
| [#8991](https://github.com/TheHPXProject/hpx/pull/8991) | Guard the registries of action and type ids against concurrent changes | 2026-12-26 |
| [#9136](https://github.com/TheHPXProject/hpx/pull/9136) | Launched localities don't inherit the TCP parcelport's sockets, and can limit how long they start | 2026-12-29 |
| [#9148](https://github.com/TheHPXProject/hpx/pull/9148) | Let force_disconnect limit how long it waits for the removed locality; changes two actions, so all localities need the same HPX | 2026-12-29 |
| [#9189](https://github.com/TheHPXProject/hpx/pull/9189) | Bound the shutdown of all parcelports when a peer is frozen | 2026-12-31 |
| [#9221](https://github.com/TheHPXProject/hpx/pull/9221) | Keep a message handler alive while a parcel is handed to it | 2026-12-31 |
| [#9222](https://github.com/TheHPXProject/hpx/pull/9222) | Coalescing: don't call back into removed message handlers | 2026-12-31 |
| [#9235](https://github.com/TheHPXProject/hpx/pull/9235) | Let a locality leave only once all calls to it are answered | 2026-12-31 |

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
| [#8843](https://github.com/TheHPXProject/hpx/pull/8843) | Return replenished credits when an AGAS name is unbound during a split | 2026-12-26 |
| [#8853](https://github.com/TheHPXProject/hpx/pull/8853) | Delete pending named-target objects when an owner is lost | 2026-12-28 |
| [#8861](https://github.com/TheHPXProject/hpx/pull/8861) | Record the type and the ids of stored components (milestone 2.2.0) | 2026-12-21 |
| [#8862](https://github.com/TheHPXProject/hpx/pull/8862) | Serialize structs with a single member automatically | 2026-12-21 |
| [#8863](https://github.com/TheHPXProject/hpx/pull/8863) | Allow actions of components derived from a migratable abstract base | 2026-12-22 |
| [#8866](https://github.com/TheHPXProject/hpx/pull/8866) | Don't pin a component while its migration waits for another one | 2026-12-21 |
| [#8869](https://github.com/TheHPXProject/hpx/pull/8869) | component_storage: ask the storage if its answer was lost | 2026-12-26 |
| [#8873](https://github.com/TheHPXProject/hpx/pull/8873) | Leave out the caller's admission check in dispatch_work for migratable targets | 2026-12-22 |
| [#8874](https://github.com/TheHPXProject/hpx/pull/8874) | Checkpoints of a component_storage, and a migratable storage | 2026-12-22 |
| [#8896](https://github.com/TheHPXProject/hpx/pull/8896) | Add hpx::get_plugin_factory for plugins of an application's own kinds | 2026-12-23 |
| [#8900](https://github.com/TheHPXProject/hpx/pull/8900) | Refuse the id of a locality in the component_storage client constructor | 2026-12-22 |
| [#8902](https://github.com/TheHPXProject/hpx/pull/8902) | Re-create stored components without knowing their type | 2026-12-23 |
| [#8960](https://github.com/TheHPXProject/hpx/pull/8960) | Don't discard an instance created at the same address by a later migration | 2026-12-24 |
| [#8981](https://github.com/TheHPXProject/hpx/pull/8981) | Tolerate a yielding object lock in unmark_as_migrated() | 2026-12-26 |
| [#9097](https://github.com/TheHPXProject/hpx/pull/9097) | Keep the migratable bit in hpx::unmanaged() | 2026-12-29 |
| [#9107](https://github.com/TheHPXProject/hpx/pull/9107) | Don't let senders wait for a migrating object | 2026-12-29 |
| [#9328](https://github.com/TheHPXProject/hpx/pull/9328) | Tie the call of migrate to the locality the object is migrated from | 2027-01-02 |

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
| [#8959](https://github.com/TheHPXProject/hpx/pull/8959) | Keep a refused connect's cache slot until its parcels are completed | 2026-12-24 |
| [#8961](https://github.com/TheHPXProject/hpx/pull/8961) | Check the pages of a direct_tx transport before using them | 2026-12-24 |
| [#8964](https://github.com/TheHPXProject/hpx/pull/8964) | Don't start a pool_timer too late during shutdown, flush coalesced parcels then | 2026-12-25 |
| [#8992](https://github.com/TheHPXProject/hpx/pull/8992) | Specialize needs_preprocessing for HPX's internal argument types | 2026-12-26 |
| [#8993](https://github.com/TheHPXProject/hpx/pull/8993) | scheduling_loop: a worker that took over goes on with the background work | 2026-12-26 |
| [#8995](https://github.com/TheHPXProject/hpx/pull/8995) | Answer needs_preprocessing for the values of an action's arguments | 2026-12-26 |
| [#8996](https://github.com/TheHPXProject/hpx/pull/8996) | parcelport_mailbox: peers that come and go | 2026-12-27 |
| [#9013](https://github.com/TheHPXProject/hpx/pull/9013) | parcelset: choose the parcelport again when a parcelport's reach changes | 2026-12-27 |
| [#9018](https://github.com/TheHPXProject/hpx/pull/9018) | parcelset: tell the parcelports about a locality that supervision fences | 2026-12-27 |
| [#9030](https://github.com/TheHPXProject/hpx/pull/9030) | Report every failed parcel send through its write handler | 2026-12-27 |
| [#9060](https://github.com/TheHPXProject/hpx/pull/9060) | parcelset: resend queued parcels if a parcelport loses its link | 2026-12-28 |
| [#9083](https://github.com/TheHPXProject/hpx/pull/9083) | Fix sending errors and events to LCOs that are not managed components | 2026-12-28 |
| [#9102](https://github.com/TheHPXProject/hpx/pull/9102) | parcelport_mailbox: run a message's handlers without its destination reserved | 2026-12-29 |
| [#9111](https://github.com/TheHPXProject/hpx/pull/9111) | resend_queued_parcels: don't send over a link that was cut meanwhile | 2026-12-29 |
| [#8494](https://github.com/TheHPXProject/hpx/pull/8494) | Return credits and defer device sends when parcel encoding fails | 2026-12-30 |
| [#9283](https://github.com/TheHPXProject/hpx/pull/9283) | Add a shared-memory parcelport for the localities on one node | 2027-01-02 |

**Datapar and tuning (5.8)**

| PR | what | merged |
| --- | --- | --- |
| [#8652](https://github.com/TheHPXProject/hpx/pull/8652) | Add a datapar backend for the RISC-V vector extension | 2026-12-16 |
| [#8828](https://github.com/TheHPXProject/hpx/pull/8828) | Datapar backends: shared trait defaults, one namespace per backend, backend tags and capabilities, policies carry a backend | 2026-12-22 |
| [#8879](https://github.com/TheHPXProject/hpx/pull/8879) | Look up the timing of a function for the types of its arguments | 2026-12-27 |
| [#8884](https://github.com/TheHPXProject/hpx/pull/8884) | Add benchmark_datapar_algorithms, a driver that other executors can use | 2026-12-22 |
| [#8886](https://github.com/TheHPXProject/hpx/pull/8886) | Name the chunk functions of the algorithms | 2026-12-22 |
| [#8890](https://github.com/TheHPXProject/hpx/pull/8890) | hpx_tune: areas added from outside the tool | 2026-12-22 |
| [#8894](https://github.com/TheHPXProject/hpx/pull/8894) | Executor kinds outside the core library register their chunking defaults | 2026-12-22 |
| [#8918](https://github.com/TheHPXProject/hpx/pull/8918) | Make lexicographical_compare's per-element function a function object | 2026-12-23 |
| [#9040](https://github.com/TheHPXProject/hpx/pull/9040) | One trait for the timing of a function | 2026-12-27 |
| [#9061](https://github.com/TheHPXProject/hpx/pull/9061) | Give the costs of the algorithms' iterations as values | 2026-12-28 |
| [#9108](https://github.com/TheHPXProject/hpx/pull/9108) | Ask the policy's datapar backend for the value types of scans | 2026-12-29 |
| [#9142](https://github.com/TheHPXProject/hpx/pull/9142) | Datapar loops: load whole packs only from contiguous iterators | 2026-12-29 |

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
| [#8970](https://github.com/TheHPXProject/hpx/pull/8970) | Keep transparent huge pages off thread stacks | 2026-12-26 |
| [#8975](https://github.com/TheHPXProject/hpx/pull/8975) | Fix shutdown hang when localities differ in their components | 2026-12-26 |
| [#8971](https://github.com/TheHPXProject/hpx/pull/8971) | Let tools/gdb/hpx.py show HPX threads' stacks on riscv64 | 2026-12-26 |
| [#8957](https://github.com/TheHPXProject/hpx/pull/8957) | Add hpx.stacks.unbind_on_reset=3: release thread stacks when a worker is idle | 2026-12-27 |
| [#8974](https://github.com/TheHPXProject/hpx/pull/8974) | Release idle thread stacks by default | 2026-12-26 |
| [#9041](https://github.com/TheHPXProject/hpx/pull/9041) | Fix numbers and booleans in JSON options files | 2026-12-27 |
| [#9090](https://github.com/TheHPXProject/hpx/pull/9090) | Refuse unknown command line options again | 2026-12-28 |
| [#9096](https://github.com/TheHPXProject/hpx/pull/9096) | supervision's tests: don't miss the peer in the only discovery pass | 2026-12-29 |
| [#9146](https://github.com/TheHPXProject/hpx/pull/9146) | Access thread_local variables safely across suspensions | 2026-12-29 |
| [#9147](https://github.com/TheHPXProject/hpx/pull/9147) | Record the Tracy zones of a task on its fiber only | 2026-12-29 |
| [#9151](https://github.com/TheHPXProject/hpx/pull/9151) | to_hierarchical_spawning: keep the annotation, and change wrapped executors | 2026-12-30 |
| [#9161](https://github.com/TheHPXProject/hpx/pull/9161) | Tracy: setting to leave the polling rounds out of a recording | 2026-12-30 |
| [#9174](https://github.com/TheHPXProject/hpx/pull/9174) | Fix when_any and when_some missing a future that becomes ready early | 2026-12-30 |
| [#9175](https://github.com/TheHPXProject/hpx/pull/9175) | Let all workers of a thread pool start running at once | 2026-12-30 |
| [#9187](https://github.com/TheHPXProject/hpx/pull/9187) | Hierarchical spawning: run each part on its own core | 2026-12-30 |
| [#9184](https://github.com/TheHPXProject/hpx/pull/9184) | Tracy: flag to disable recording, unused zones cost less | 2026-12-30 |
| [#9181](https://github.com/TheHPXProject/hpx/pull/9181) | Add performance counters for the power a device uses and for percentiles | 2026-12-30 |
| [#9240](https://github.com/TheHPXProject/hpx/pull/9240) | Add a performance counter for the energy of the processors, remove the old power component | 2026-12-31 |
| [#9236](https://github.com/TheHPXProject/hpx/pull/9236) | Let the workers of a stopping pool leave together | 2027-01-01 |
| [#9303](https://github.com/TheHPXProject/hpx/pull/9303) | Let waiting workers of a stopping pool keep their background thread | 2027-01-02 |

**Optimizations that this work triggered**

These 45 optimize HPX itself. AccretiX doesn't need them, but the work on it and on its backends led to them, and all users of HPX get them.

| what | PRs | merged |
| --- | --- | --- |
| vectorized kernels, also for `seq` and `par`: reduce, transform, comparisons, count, find, the scans, partition_copy, remove, iota, swap_ranges, reverse, is_partitioned | [#8656](https://github.com/TheHPXProject/hpx/pull/8656), [#8665](https://github.com/TheHPXProject/hpx/pull/8665), [#8705](https://github.com/TheHPXProject/hpx/pull/8705), [#8713](https://github.com/TheHPXProject/hpx/pull/8713), [#8871](https://github.com/TheHPXProject/hpx/pull/8871), [#8877](https://github.com/TheHPXProject/hpx/pull/8877), [#8903](https://github.com/TheHPXProject/hpx/pull/8903), [#8912](https://github.com/TheHPXProject/hpx/pull/8912), [#8921](https://github.com/TheHPXProject/hpx/pull/8921), [#8927](https://github.com/TheHPXProject/hpx/pull/8927), [#8952](https://github.com/TheHPXProject/hpx/pull/8952), [#8955](https://github.com/TheHPXProject/hpx/pull/8955), [#9038](https://github.com/TheHPXProject/hpx/pull/9038), [#9049](https://github.com/TheHPXProject/hpx/pull/9049) | 2026-12-16 to 2026-12-28 |
| faster code for the kernels: contiguous iterators, conversions of narrow integers, shuffles and masks of the packs, inlining | [#8706](https://github.com/TheHPXProject/hpx/pull/8706), [#8860](https://github.com/TheHPXProject/hpx/pull/8860), [#8898](https://github.com/TheHPXProject/hpx/pull/8898), [#8920](https://github.com/TheHPXProject/hpx/pull/8920), [#9039](https://github.com/TheHPXProject/hpx/pull/9039), [#9088](https://github.com/TheHPXProject/hpx/pull/9088), [#9095](https://github.com/TheHPXProject/hpx/pull/9095) | 2026-12-18 to 2026-12-29 |
| parallel remove and the last step of reduce | [#8980](https://github.com/TheHPXProject/hpx/pull/8980), [#9050](https://github.com/TheHPXProject/hpx/pull/9050), [#9110](https://github.com/TheHPXProject/hpx/pull/9110) | 2026-12-26 to 2026-12-29 |
| how many cores an algorithm gets: the cost of its iterations, and a tool that measures it | [#8654](https://github.com/TheHPXProject/hpx/pull/8654), [#8660](https://github.com/TheHPXProject/hpx/pull/8660), [#9042](https://github.com/TheHPXProject/hpx/pull/9042), [#9086](https://github.com/TheHPXProject/hpx/pull/9086), [#9087](https://github.com/TheHPXProject/hpx/pull/9087), [#9126](https://github.com/TheHPXProject/hpx/pull/9126), [#9149](https://github.com/TheHPXProject/hpx/pull/9149) | 2026-12-17 to 2026-12-30 |
| the suspending fork-join executor and dependency graphs | [#8972](https://github.com/TheHPXProject/hpx/pull/8972), [#8998](https://github.com/TheHPXProject/hpx/pull/8998), [#9005](https://github.com/TheHPXProject/hpx/pull/9005), [#9007](https://github.com/TheHPXProject/hpx/pull/9007), [#9011](https://github.com/TheHPXProject/hpx/pull/9011), [#9024](https://github.com/TheHPXProject/hpx/pull/9024), [#9058](https://github.com/TheHPXProject/hpx/pull/9058), [#9106](https://github.com/TheHPXProject/hpx/pull/9106) | 2026-12-26 to 2026-12-29 |
| the MPI parcelport: connections used again, fewer allocations and copies | [#8932](https://github.com/TheHPXProject/hpx/pull/8932), [#8950](https://github.com/TheHPXProject/hpx/pull/8950), [#8969](https://github.com/TheHPXProject/hpx/pull/8969) | 2026-12-24 to 2026-12-26 |
| less overhead in the runtime: descriptions of threads, checks for held locks, tracing with ITT | [#8997](https://github.com/TheHPXProject/hpx/pull/8997), [#9006](https://github.com/TheHPXProject/hpx/pull/9006), [#9023](https://github.com/TheHPXProject/hpx/pull/9023) | 2026-12-26 to 2026-12-27 |

## 7. Getting started

Most of AccretiX can be developed and tested without a card.

1. **Without a card or a model:** build HPX master with [`HPX_WITH_DISTRIBUTED_RUNTIME`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_DISTRIBUTED_RUNTIME-BOOL), [`HPX_WITH_NETWORKING`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_NETWORKING-BOOL), [`HPX_WITH_PARCELPORT_TCP`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_PARCELPORT_TCP-BOOL), [`HPX_WITH_SUPERVISION`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_SUPERVISION-BOOL), [`HPX_WITH_FAULT_TOLERANCE`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_FAULT_TOLERANCE-BOOL) and [`HPX_WITH_FORCE_DISCONNECT`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_FORCE_DISCONNECT-BOOL) on, and [`HPX_WITH_VERIFY_LOCKS_BACKTRACE`](https://docs.hpx.dev/latest/html/manual/cmake_variables.html#cmdoption-arg-HPX_WITH_VERIFY_LOCKS_BACKTRACE-BOOL) off. Then build AccretiX with `-DHPX_DIR=...` and run `ctest`. The scripted model answers deterministically, and every test checks that all answers are right.
2. **With a model:** add `-DACCRETIX_WITH_LLAMA=ON -DLLAMA_CPP_DIR=<llama.cpp, branch hpx-engine>`, and get Qwen3-4B Q8\_0 from Hugging Face (see the [README](https://github.com/TheHPXProject/AccretiX#with-a-language-model)).
3. **With simulated Tensix cores:** build HPX with the modules of hpx-blackhole-modules (`-DHPX_WITH_EXTERNAL_MODULES=<modules> -DHPX_WITH_TENSIX=ON`), sfpi 8.6.0 and ttsim 1.19.0, and AccretiX with `-DACCRETIX_WITH_TENSIX=ON`. The CI image `ghcr.io/thehpxproject/hpx-tensix` has all of it.
4. **On the card:** see blackhole-card-setup (not public yet) and the README's sections "Localities that come and go" and "On Tensix cores". Everything built for the nodes needs `-march=rv64gcv` (the README's section on building). Runs on the shared card are agreed with the maintainer first.

Good first contributions, roughly by size:

- Print the start of the hub's locality separately from the time for the questions ([AccretiX#115](https://github.com/TheHPXProject/AccretiX/issues/115)).
- A CI job on arm64, where all tests pass already ([AccretiX#111](https://github.com/TheHPXProject/AccretiX/issues/111)).
- Progress reports and cancelling a question in the MCP server (5.4, [AccretiX#108](https://github.com/TheHPXProject/AccretiX/issues/108)).
- A new kind of agent: the N-body agent, or one for a simulation of your own (5.9).
- [find](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_find_hpx_find.html), [minmax](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_minmax_hpx_minmax_element.html) and [mismatch](https://docs.hpx.dev/latest/html/libs/core/algorithms/api/algorithms_mismatch_hpx_mismatch.html) on the Tensix cores through `par_simd.on(tensix_executor)`: the executor recognizing the named chunk functions of [hpx#8886](https://github.com/TheHPXProject/hpx/pull/8886) (5.8).
- The rod's kernel on the vector unit of the Tensix cores ([AccretiX#120](https://github.com/TheHPXProject/AccretiX/issues/120), 5.7), in Tenstorrent's simulator.

## 8. Rules for contributions

- Every component follows the rules of section 2: ids on locality 0, migration support.
- New files carry `Copyright (c) 2026 TheHPXProject` and an SPDX header (BSL-1.0). CI checks REUSE compliance, clang-format and cmake-format.
- Each piece of work is a branch and a pull request. Changes HPX needs go to HPX as pull requests of their own, with a test.
- Tests that use the scripted model must give the same answers in every run, also with agents moved, parked and lost.
- Measurements and decisions go into docs/ or the pull request, with the scripts that produced them.

## 9. Open decisions

These are the maintainer's to decide:

- Why HPX keeps the AGAS cache off for migratable components (since [`51b99b31f9`](https://github.com/TheHPXProject/hpx/commit/51b99b31f9c86e566ee83555cfbf95cb3e00e302), 2016), and whether that can change; it needs an investigation first.
- The order of the next large steps: the model on the Tensix cores, the MCP server's next steps (continuing from the checkpoints), or the N-body agent.
- The design of the MCP server's instances: a number per question from the server, rising instance numbers that the stores check, at most one instance at a time; proposed, not decided (5.4).

Decided on 2026-12-24:

- [`hpx-engine`](https://github.com/TheHPXProject/llama.cpp/tree/hpx-engine) stays in TheHPXProject's fork of llama.cpp until AccretiX is done; whether it goes upstream is decided then.
- The parcelport doesn't move to the uncached aliases ([hpx-blackhole-modules#34](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/34) closed): they froze the card machine, and booting it after a hang needs the maintainer next to it.
- If locality 0 ends, everything restarts from the last checkpoint; the other localities may end, and their components continue elsewhere.
- Migration of components between the host (x86-64) and the card's nodes (RISC-V) is supported, but hasn't been tried yet (5.11). Between cluster nodes with x86-64, arm64 and RISC-V it works: agents moved and were parked after every step, with the same steps to the last digit ([AccretiX#112](https://github.com/TheHPXProject/AccretiX/issues/112), 2026-12-30).
