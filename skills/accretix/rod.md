# Rod: 1D heat

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --kind=rod --questions=questions/heat.txt
```

Expect 30 of 30 right. Tests: `ctest --test-dir build -R '^(rod_script|demo\.one_locality)$'`.

## Model

21 points, 0 to 20, middle 10. Steps 0 to 2000. Ends keep their temperature, the rest starts at `initial`.
`u[i] += 0.25 * (u[i-1] - 2*u[i] + u[i+1])`, all points from the old step. Stable for k <= 0.5.

## Tools

| call | result |
|---|---|
| run_simulation(left, right, initial) | result id, 0 first. Computes nothing yet |
| read_value(result, point, step) | temperature |
| find_step(result, point, temperature) | first step that reaches it, from below or above |
| answer(value) | ends the agent |

Errors the model reads: "there is no such result", "... point", "... step", "the point doesn't reach this temperature".

## Questions the script knows

Start: `The left end has L degrees, the right end R, and the rest starts at I.` Then one of:
- `What is the temperature of point P after S steps?`
- `After S steps, how many degrees warmer is point P than point Q?`
- `After how many steps does the middle reach T degrees? An error of 10 steps is fine.`

## Right answers for new questions

```python
def rod(left, right, initial, steps):
    u = [left] + [initial] * 19 + [right]
    for _ in range(steps):
        u = [left] + [u[i] + .25 * (u[i-1] - 2*u[i] + u[i+1]) for i in range(1, 20)] + [right]
    return u
```

Check: rod(50, 0, 0, 200)[10] = 15.7614. Accepted error 0.01.

## Change it

Agent: src/agents/rod.cpp. Kernel: src/tools/simulation.hpp. Script: src/model/rod_script.cpp.
Kernel also runs on Tensix cores: float only, no library, no division, no fused multiply-add, same order of operations. Both sides must give the same bits.
