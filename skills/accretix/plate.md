# Plate: 2D heat

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --kind=plate --questions=questions/plate.txt
```

Expect 24 of 24 right. Tests: `ctest --test-dir build -R 'demo\.plate'`.

## Model

N x N points, N 8 to 128. Steps 0 to 10000. Row 0 = upper edge, column 0 = left edge. Corners belong to the upper and lower edge.
`u += 0.25 * (north + south + west + east - 4*u)`, all points from the old step. 0.25 is the stability limit: don't raise it.
Cost: (N-2)^2 * steps. Each call simulates again from step 0.

## Tools

| call | result |
|---|---|
| run_simulation(upper, lower, left, right, initial, points) | result id, 0 first. Computes nothing yet |
| read_value(result, row, column, step) | temperature |
| find_step(result, row, column, temperature) | first step that reaches it, from below or above |
| answer(value) | ends the agent |

Errors: as for the rod, and "a plate has 8 to 128 points along each edge".

## Questions the script knows

Start: `A plate has N x N points, in rows and columns from 0 to N-1. The upper edge has U degrees, the lower edge D, the left edge L and the right edge R, and the rest starts at I.` Then one of:
- `What is the temperature at row A, column B after S steps?`
- `After S steps, how many degrees warmer is row A, column B than row C, column D?`
- `After how many steps does row A, column B reach T degrees? An error of 10 steps is fine.`

## Right answers for new questions

```python
def plate(upper, lower, left, right, initial, n, steps):
    u = [[upper]*n] + [[left] + [initial]*(n-2) + [right] for _ in range(n-2)] + [[lower]*n]
    for _ in range(steps):
        u = [u[0]] + [[left] + [u[r][c] + .25 * (u[r-1][c] + u[r+1][c] + u[r][c-1] + u[r][c+1] - 4*u[r][c])
             for c in range(1, n-1)] + [right] for r in range(1, n-1)] + [u[-1]]
    return u
```

Check: plate(10, 50, 80, 80, 20, 16, 70)[5][11] = 45.7252. Accepted error 0.01.

## Change it

Agent: src/agents/plate.cpp. Loop (hpx::for_each_n): src/tools/plate.hpp. Point: src/tools/plate_kernel.hpp. Script: src/model/plate_script.cpp.
Same kernel rules as the rod, see [rod.md](rod.md). Not run on a real card yet.
