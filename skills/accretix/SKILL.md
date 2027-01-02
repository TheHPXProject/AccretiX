---
name: accretix
description: Build, run, test, debug or extend AccretiX, the HPX program whose agents answer questions about simulations with a model and tools. Use for its experiments (1D heated rod, 2D heated plate, coordinator, routing, lost localities, language model, KV store, Tensix cores), its Python tools, its MCP server, or its source.
---

# AccretiX

Question -> hub creates an agent -> each step: model picks a tool call, tool runs, result joins the conversation -> tool `answer` ends it.
Locality = HPX process. Agents move between localities; the hub re-creates lost ones from their conversation.

## Pick one file

| task | file |
|---|---|
| 1D heated rod | [rod.md](rod.md) |
| 2D heated plate | [plate.md](plate.md) |
| one question about several things; model chooses the agent | [coordinator.md](coordinator.md) |
| localities, hub, model or stores are lost | [losses.md](losses.md) |
| real language model, KV store, speed | [language-model.md](language-model.md) |
| Tensix cores, ttsim, Blackhole card | [tensix.md](tensix.md) |
| own agent from a Python file | [python-tools.md](python-tools.md) |
| ask the agents from another program | [mcp.md](mcp.md) |
| change the source, add an experiment | [develop.md](develop.md) |

More: README.md. State and plans: PLAN.md.

## Build

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DHPX_DIR=<hpx>/lib/cmake/HPX
ninja -C build
ctest --test-dir build --output-on-failure
```

HPX: required commit and options in README "Reproducing".
Add -DACCRETIX_WITH_LLAMA, _PYTHON, _MCP or _TENSIX=ON as the file for the task says.
Never run two ctest at once: fixed ports.

## Run

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --kind=rod --questions=questions/heat.txt
```

hpxrun.py comes with HPX. -l localities, -t threads each, program options after `--`. All options: `build/bin/accretix --help`.
Without --model-file a script plays the model: no download, same answers every run, only knows questions worded like those in questions/.
Question file: `question | right answer | accepted error | kind`, kind optional, `#` starts a comment.

## Read the result

- Last lines: `<n> of <n> right, ... moves, parked, restored`. restored = agents re-created after a loss.
- Exit 0: all right, and every loss asked for has happened. Exit 3: right, but the card is still open.
- --print-steps shows every tool call with its result or error.
- "the same step has failed 3 times": model or tool hangs or fails.

## Never

- Kill `hold_card`: can hang the card.
- Use a card or --hosts without the user's consent.
- Load Python files or checkpoints from others: they run code with all rights.
- Write the MCP token to files or logs.
