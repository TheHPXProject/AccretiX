<!-- Copyright (c) 2026 TheHPXProject

     SPDX-License-Identifier: BSL-1.0
     Distributed under the Boost Software License, Version 1.0. (See accompanying
     file LICENSE_1_0.txt or copy at http://www.boost.org/LICENSE_1_0.txt) -->

# Sessions of the model, and more conversations than places

How AccretiX keeps each agent's conversation in the engine's KV cache between its steps, and what that saves. Measured on 2026-12-23 and 2026-12-24 with Qwen3-4B (Q8_0) on the CPUs of one cluster node, 16 agents, single runs.

## Sessions

Each agent's conversation has a session id; the router has none, since it asks only once. With `--model-sessions` (on by default), a step prefills only what is new since the agent's previous step.

The history is written so that each prompt continues the previous prompt and its reply exactly:

- each earlier reply begins with the whole generation prompt, the empty think block included;
- a reply with a single call keeps the model's own text. A reply with several calls is written back from the parsed calls, and the session is trimmed back to the common prefix.

Results, merged as [AccretiX#14](https://github.com/TheHPXProject/AccretiX/pull/14):

| questions | places | without sessions | with sessions | answers |
|---|---|---|---|---|
| `heat.txt` (rod) | 16 | 503 s | **239 s** | 30/30 |
| `mixed.txt` (the router decides) | 16 | 593 s | **442 s** | 24/24 |
| `heat.txt` | 8 | 494 s | 480 s | 30/30 |

- **With as many places as agents, sessions halve the time** for `heat.txt`.
- **With half as many, little is saved:** a kept cache holds a place until another request takes it, so the agents' caches evict each other.

## Kept sequences: more conversations than places

With `--model-kept` ([AccretiX#16](https://github.com/TheHPXProject/AccretiX/pull/16)), the engine gets `places + kept` sequences. Only `places` of them take requests at a time (`model::ask` already limits that), and the others only keep caches.

- `kept` defaults to one sequence per agent beyond the places, with sessions on. Places plus kept are capped at llama.cpp's 256 sequences.
- A kept sequence reserves 576 MiB with Qwen3-4B. The host has room for that, but the card's 16 GB doesn't for many agents.

| questions | places | kept | time | answers |
|---|---|---|---|---|
| `heat.txt` | 8 | 0 | 390 s | 30/30 |
| `heat.txt` | 8 | 8 | **256 s** | 30/30 |
| `heat.txt` | 4 | 12 | 287 s | 30/30 |
| `mixed.txt` | 8 | 0 | 432 s | 24/24 |
| `mixed.txt` | 8 | 8 | 394 s | 24/24 |
| `heat.txt`, 30 agents | 8 | 0 | 401 s | 30/30 |
| `heat.txt`, 30 agents | 8 | 22 | **234 s** | 30/30 |

- With kept sequences, 8 or even 4 places prefill as little as 16 places did.
- `mixed.txt` saves less: its 24 conversations don't all fit into 16 sequences, and the router's requests have no session.

## Open

- **The default of `--model-kept` stays as it is** until restoring evicted conversations from the [KV store](kv-store.md) is measured. Then it will be compared with 0 and small values.
- **One shared cache** (`--model-kv-unified`, its size in `--model-kv-cells`, [AccretiX#38](https://github.com/TheHPXProject/AccretiX/pull/38)): all conversations share one cache sized to what they use, instead of 4096 tokens each. When it is full, the engine evicts the conversation used least recently among those that aren't decoding, and refuses a request that can't fit even with all of them evicted. With `--model-kv-store` an evicted conversation goes to the [KV store](kv-store.md) and the model imports it at its next turn, without it the conversation is prefilled again. With 8192 cells `heat.txt` keeps 30 of 30 (199.50 s against 176.67 s at the default size, single runs on different nodes). Open: its default, the size against kept sequences, and what attention per token costs with a shared cache.
- **Earlier experiments of the engine** on residency, occupancy and prefill budgets are in [byekrang/llama.cpp](https://github.com/byekrang/llama.cpp).
