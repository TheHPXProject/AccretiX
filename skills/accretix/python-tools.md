# Agent from a Python file

Build: -DACCRETIX_WITH_PYTHON=ON, Python >= 3.14.1 with headers (-DPython_ROOT_DIR=<dir>). Needs a language model to answer: [language-model.md](language-model.md).

One file = one kind of agent, named after the file. Nothing to compile.

```python
"""What questions this agent answers."""
from accretix import tool

@tool(time_limit=30)
def cooling_time(length: float, material: str) -> float:
    """What it returns, with the unit.

    Args:
        length: meters
        material: copper, steel or aluminum

    Examples:
        How long does a copper rod of 1 m take to cool down?
    """
```

Run: --python-tools=<file>[,<file>] --kind=<file name without .py>. Full example: examples/cooling.py, questions examples/cooling.txt.

- Parameters float, int, str. Result float or int. Type hints and docstring required.
- The model reads only the docstrings: units, ranges, allowed values.
- Wrong input: raise with a helpful text. The model reads it and can retry.
- A call can run twice after a loss: same input, same result, no side effects.
- Side effects: @tool(may_run_twice=False). After a loss during the call it isn't repeated: the model reads that nobody knows whether it has run, and may call it again. A question that starts from the beginning still calls it again: README "Tools written in Python".
- time_limit in seconds: the agent goes on, the function keeps running.
- Same file path on all localities.
- Reserved: coordinator.py, router.py, tool `answer`.

## Keep data between calls

```python
from accretix import agent, tool

@agent
class Rod:
    """What questions this agent answers."""
    def __init__(self):
        self.temperature = 20.0

    @tool
    def heat(self, energy: float) -> float:
        """Heats the rod by energy in joules, returns its temperature."""
        self.temperature += energy / 450
        return self.temperature
```

- Only self goes along when the agent moves, not globals. Must pickle, max 64 KB.
- One class per file, no @tool functions next to it. __init__ without arguments.
- A failed call changes nothing.

Tests: `ctest --test-dir build -R python`. Code: src/python/.
