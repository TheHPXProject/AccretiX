# Tensix cores

Build: -DACCRETIX_WITH_TENSIX=ON. Needs HPX with hpx-blackhole-modules and HPX_WITH_TENSIX=ON, sfpi (x86_64, SFPI_ROOT), and ttsim to run without a card (TTSIM_ROOT when HPX is configured).

Simulated, no card:

```bash
hpxrun.py build/bin/accretix -l 4 -t 4 -p tcp -- --tensix=ttsim=<dir>/libttsim_bh.so --expect-tensix=calls
```

Tests: `ctest --test-dir build -R tensix`.

| option | meaning |
|---|---|
| --tensix=off, card, ttsim=<lib> | default: card on the card's nodes, else off |
| ...,always | every call on a Tensix core, not only where faster |
| --tensix-cores=<n> | cores per locality, default 4, card max 30 |
| --tensix-node=auto, 0 to 3 | whose share of the cores |
| --expect-tensix=calls, all, no-core | fail unless some, all, or some and some without a free core ran there |

Output: `kernels: <n> calls on Tensix cores, <n> on the CPUs (...)`.

## Know

- CPU and Tensix give the same bits. A difference is a bug.
- An agent holds a core from its first call until it moves, is parked or ends. No core free: CPU.
- The rod is slower on a Tensix core than on an X280 core: too small. The point is correctness, not speed.
- ttsim is slow: small plates only (16 x 16).
- Kernels must be in HPX_TENSIX_KERNELS in src/tools/simulation.hpp. Rules: [rod.md](rod.md) "Change it".

## Card

Ask the user first. Runs as root on the nodes. Setup (blackhole-card-setup) isn't public. Opening the card resets its cores. Never kill `hold_card`; end programs in order, see README "Keeping the card open".

Code: src/tensix/. Design: docs/tensix-rod.md.
