<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# The KV store

The design of AccretiX's KV store (2026-12-24), the component behind the KV backup of `PLAN.md`, section 5.3. It joins two needs:

- caches of more conversations than the engine has sequences for (see [model-sessions.md](model-sessions.md)), and
- a backup of the model's KV cache for when the model's locality is lost.

## Who does what

- **The KV store** is a component on the host. It holds the parts of **every conversation from its first turn**, and like every component of AccretiX it is migratable (`named_target(where, find_root_locality())`). It is both where a cache goes when it loses its sequence, and the backup when the model's locality is lost.
- **The engine only produces parts.** After each step it exports what the step added: the copy out of the cache runs on the engine's task, and building and sending the part runs on another HPX task. The export is InferX's `export_range`, [RohanOnKeys/llama.cpp#1](https://github.com/RohanOnKeys/llama.cpp/pull/1). For each session the engine remembers how far it has exported.
- **The model component restores.** The engine is to report each eviction (not built yet). On the next request of an evicted conversation, the model component:
  1. fetches the conversation's parts from the store;
  2. imports them (`import_parts`, which checks all parts first and then loads them in one step);
  3. submits the request.
- **A restored cache is the same byte for byte** (InferX: 120 of 120 rebuilt states), so the answers are those of a kept cache. Prefilling again after an eviction would change the batch shape and, with Q4_K weights, the logits.

## Trims

Reusing the longest common prefix trims what the engine kept past `matched`, but leaves the cache of `[0, matched)` unchanged, so the store's parts of that range stay right. Each part carries `from` and a hash of the session's tokens before `from`. On an append whose hash matches, the store cuts the session back to `from` first. The engine's next part then starts at the kept prefix ([llama.cpp#9](https://github.com/TheHPXProject/llama.cpp/pull/9), [AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17)).

## Order and stale writers

- HPX doesn't order the actions sent to one component. So the engine sends a session's next part only after the previous one has arrived (a chain of futures per session, [llama.cpp#8](https://github.com/TheHPXProject/llama.cpp/pull/8)); the model's `part_sink` returns the future of `add_part`. Parts of different sessions go in parallel.
- InferX's owner epochs carry over ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)): each model instance claims the store and gets a higher epoch, and the store takes parts and erases only from the current one. A model locality that was replaced but is still running can't overwrite the new owner's parts. An erase fences the conversation until the next claim, so a part that arrives after the final answer is refused.

## After a lost hub

The model knows a conversation by its kind, its number and its question. A hub that replaces a lost one is asked the questions without an answer again; each keeps its number (its index), so the new hub's model finds their parts in the store, imports them before their first request, and erases them on their answers ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33)).

## Memory

- With Qwen3-4B a token takes 144 KiB of cache. A conversation of 750 to 1300 tokens is therefore 105 to 183 MiB, and 30 of them are 3.1 to 5.4 GiB.
- A migration of the store moves all of it through serialization. What that costs is still to be measured.

## The link between the model and the store

These numbers are computed, not measured.

- Today the model and the store are both on the host.
- With the model on a node of the card, appends go from the node to the host and restores come back. Over TCP, at 368 Mbit/s from a node to the host:
  - a turn of 12 MB takes 0.26 s, in the background;
  - a restore of 750 to 1300 tokens takes 2.4 to 4.2 s, during which the request waits.
- That restore time is the case for the parcelport between the host and the card over PCIe, without the TCP stack ([hpx-blackhole-modules#40](https://github.com/TheHPXProject/hpx-blackhole-modules/pull/40)).

## Steps

1. InferX's range export on `hpx-engine`, tested with the CPU and with the emulated Tensix backend.
2. The engine: an export after each step in two stages, how far each session is exported, and a hook for each part ([llama.cpp#7](https://github.com/TheHPXProject/llama.cpp/pull/7) to [#9](https://github.com/TheHPXProject/llama.cpp/pull/9)).
3. The parts: the cut on append when the hash matches.
4. AccretiX:
   - the KV store component ([AccretiX#17](https://github.com/TheHPXProject/AccretiX/pull/17));
   - the model using it: parts to the store, owner epochs, the import of conversations it doesn't know ([AccretiX#33](https://github.com/TheHPXProject/AccretiX/pull/33));
   - evictions from one shared cache to the store and imports back at the next turn ([llama.cpp#12](https://github.com/TheHPXProject/llama.cpp/pull/12), [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)); `heat.txt` with 8192 cells, more conversations than fit at once, 30 of 30;
   - runs of `mixed.txt` with more conversations than fit, and a migration of the store during a run.
5. Separately: the history of the first call, so that prompts continue exactly.
