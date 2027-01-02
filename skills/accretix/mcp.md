# MCP server

Build: -DACCRETIX_WITH_MCP=ON. Needs CMake 3.28, OpenSSL 3, Boost >= 1.74 headers.

Client configuration, standard input and output:

```json
{"mcpServers": {"accretix": {"command": "<build>/bin/accretix_mcp",
  "args": ["--hpx:threads=4", "--start-localities=2", "--replace-gone"]}}}
```

Arguments: those of accretix. Without --model-file only questions worded like those in questions/ work.

| tool | agent |
|---|---|
| ask | model chooses |
| ask_rod_agent, ask_plate_agent, ask_coordinator_agent, ask_<python file>_agent | this one |

Input `{"question": "..."}`. Output `{"answer": 46.96, "agent": "rod", "steps": 3, "lost_agents": 0}`, or isError.

## HTTP

```bash
export ACCRETIX_MCP_CLIENT_TOKEN=$(openssl rand -hex 32)
build/bin/accretix_mcp --http=8080 --hpx:threads=4 --start-localities=2 --replace-gone
```

http://127.0.0.1:8080/mcp, header `Authorization: Bearer <token>`. Other machines: --http-certificate=<pem> --http-key=<pem> --http-address=0.0.0.0, then https.

## Know

- Starts accretix itself and restarts it after a failure: open calls repeat once, from the beginning. --restarts=<n>, 0 = never. Never restarts with a card.
- Answers once the model is loaded: raise the client's start timeout.
- End: close its input. HTTP: one SIGTERM, finishes open calls.
- No --hub-locality. No progress, no cancel.

Tests: `ctest --test-dir build -R '^mcp'`. Code: src/mcp/.
