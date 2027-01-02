# Coordinator and routing

| goal | options | questions |
|---|---|---|
| one question about rod and plate | --kind=coordinator | questions/both.txt, 12 |
| model chooses the agent for each question | --kind=auto | questions/mixed.txt, 24 |

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --kind=coordinator --questions=questions/both.txt
```

Tests: `ctest --test-dir build -R 'coordinator|routing'`.

## Coordinator

Splits the question, calls ask_<kind>_agent(question) for each part, then answer, alone.
- Parts that don't need each other's answers: several calls in one reply, the agents work at the same time. A part that needs another's answer: asked after it.
- Each asked agent sees only its part: it needs all numbers.
- "A warmer than B" = A - B, "A colder than B" = B - A. May be negative.
- Exists if there are at least two kinds to ask, Python ones included. Never asks itself.
- Not counted in --agents: it mostly waits.
- After a lost hub its questions start again from the beginning.

## Routing

Model reads the description of each kind, calls ask_<kind>_agent once. Last column of the question file = right kind.
Output: `kinds of agents: <n> decided, <n> of them wrong, <n> not decided`. A wrong kind fails the run.
Wrong choices: improve `description` in the agent's definition: say how to recognize the question by more than one word.

Script: routes by the words "rod" and "plate", both = coordinator, neither = rod.
Code: src/agents/coordinator.cpp, router.cpp.
