# Language model

Build: -DACCRETIX_WITH_LLAMA=ON and llama.cpp branch hpx-engine of TheHPXProject/llama.cpp, as -DLLAMA_CPP_DIR=<src> or installed. Commit: README "Reproducing".

```bash
hpxrun.py build/bin/accretix -l 1 -t 4 -- --model-file=Qwen3-4B-Q8_0.gguf --places=16 --agents=16 --model-threads=<cores>
```

Use -l 1: hub and model then get localities of their own.

| option | effect |
|---|---|
| --places | requests decoded together |
| --agents | agents at a time. places = agents is fastest: no cache is evicted |
| --model-threads | compute threads. More threads in all than cores: slow |
| --model-kept | caches kept beyond --places, default agents - places |
| --model-shared-prefixes=<n> | share instructions and tools between conversations |
| --model-guess-tokens=<n> | guess up to n tokens a step, max 64 |
| --require-right=0 | small models: don't fail on wrong answers |

## KV store

--model-kv-store: caches go to the host after each step; a new model imports them instead of reading prompts again.
--state-locality: store on its own locality. --model-kv-restore=fastest|import|compute.
--model-kv-unified: one cache for all, CPU only.
Experiment: --model-kv-store --state-locality --kill-after=model:10.

## Measure

--model-times, or counters: --hpx:print-counter=/accretix/time/first-token --hpx:print-counter=/accretix/tokens/rate. List: README "Watching the model".
Compare two runs call by call: --print-steps.

## Wrong answers

Look at --print-steps first: wrong tool or argument = improve tool and parameter texts; "error:" = the model's call was refused.

Code: src/model/language_model.cpp, chat_prompt.cpp, reply_parsing.cpp, kv_*. Design: docs/kv-store.md, docs/model-sessions.md.
