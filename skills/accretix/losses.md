# Losses

Agents, hub, model or stores are lost; all answers must still be right.

| experiment | options after `-l 1 -t 4 -p tcp --` |
|---|---|
| agents thrown away | --lose-every=5 |
| agents move, are parked | --move-every=3 --park-every=2 |
| localities killed, replaced | --start-localities=3 --kill-every=10 --replace-gone --detect-ms=2000 |
| localities leave | --start-localities=3 --leave-every=10 --replace-gone |
| hub killed, questions go on | --start-localities=3 --hub-locality --state-locality --kill-after=hub:10 --detect-ms=2000 |
| model killed | --start-localities=3 --model-locality --kill-after=model:10 --detect-ms=2000 |
| stores killed | --start-localities=3 --hub-locality --state-locality --kill-after=state:10 --detect-ms=2000 |

For lose, move and park alone use -l 4. With --start-localities use -l 1: agents only go to started localities.
Tests: `ctest --test-dir build -R 'demo\.(lose|kill|hub_locality|model_locality|state)'`.

## Check

- All right, restored > 0, `lost <n> times: <reason>`.
- hub: `hubs started` > 1, `questions continued from the conversation store` > 0. model: `models created` > 1.
- Exit not 0 if the kill didn't happen: proves the run tested it.

## Know

- A new agent continues after the last saved step. The step after it may run twice, except for a call of a tool with may_run_twice=False: [python-tools.md](python-tools.md).
- --detect-ms: silence until a locality counts as lost, default 60 s. Too low: false alarms on a busy machine.
- --step-timeout: seconds for model or tool in one step, default 600. Waiting for a place at the model doesn't count.
- --checkpoint-dir=<dir> keeps the stores on disk; needs --state-locality. Lost together without it: questions start again.
- Three failures of the same step without a lost locality end the question.

Code: src/agents/hub.cpp, localities.cpp, state_locality.cpp, conversation_store.cpp.
