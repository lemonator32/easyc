# Example applications that embed EasyC

Each example is a small C program that uses only the public API
(`include/easyc.h`; see [`docs/EMBEDDING.md`](../docs/EMBEDDING.md)). They
are built with the library (`EC_BUILD_EXAMPLES`, on by default) and run as
tests, so they stay working.

| Example | Shows |
| --- | --- |
| [`robot`](robot) | the basics: host structs and constants, native functions, calling exported script functions, a script callback kept with a reference, errors thrown both ways |
| [`scheduler`](scheduler) | running untrusted scripts side by side: one state per script with its own memory limit, turns of a fixed number of instructions (`EC_LIMIT_YIELD`, `ec_resume`), cancelling a script that never finishes, messages copied between states |
| [`warehouse`](warehouse) | business rules as scripts: handles to application records (`Item *`), a resource with a finalizer (`Report *`), hot reloading a new version of the rules, and an in-app console (`ec_Session`) |

Run them from a build directory (`cmake --preset linux-gcc && cmake --build --preset linux-gcc`):

```sh
build/linux-gcc/bin/robot_host examples/robot/robot.ec

build/linux-gcc/bin/scheduler_host examples/scheduler/agents/{producer,consumer,spinner,hog,buggy}.ec

cd examples/warehouse
../../build/linux-gcc/bin/warehouse_host rules_v1.ec rules_v2.ec < console.txt
# or type at the console yourself:
../../build/linux-gcc/bin/warehouse_host rules_v1.ec rules_v2.ec
```

## scheduler

`scheduler_host` loads each agent script into its own `ec_State`, created
with `memory_limit = 1 MiB`, `instruction_limit = 1000` and
`limit_mode = EC_LIMIT_YIELD`. It then gives the agents turns, round robin:

- An agent's first turn calls `ec_run_main`, and later turns call
  `ec_resume`. Each turn returns `EC_YIELD` when the agent's 1000
  instructions are used up, wherever the script happens to be.
- After 300 turns an agent is cancelled with `ec_cancel`. That is how
  `spinner.ec`, which loops forever, is stopped.
- `hog.ec` stops with `EC_ERR_MEMORY` when its state reaches its limit. The
  host process and the other agents are not affected.
- `buggy.ec` ends with an uncaught error, which is reported with its stack
  trace.

`producer.ec` and `consumer.ec` cooperate through three natives:
`send(to, msg)`, `inbox_size()` and `receive()`. Messages are C copies,
because the states share nothing. The consumer waits for messages with a
plain loop: the loop uses up its turn, and the producer runs in the
meantime.

## warehouse

The application owns its records, and scripts work with them through
handles:

- `Item` is a handle type. Scripts hold `Item *`, compare it with `NULL`
  and pass it back to natives such as `item_stock(it)`. They cannot forge
  one or look inside.
- `Report` is a resource. `report_close` closes it with `ec_close_handle`
  and prints it; using it after that is an error. A report a script never
  closes is caught by the finalizer when the collector frees it
  (`leaky_report` in `rules_v2.ec`).

The host first loads `rules_v1.ec` and calls its exported `quote` and
`stock_report`. It then loads `rules_v2.ec`, which adds bulk discounts and
low-stock warnings, and calls the new module from then on. That is a hot
reload: a module stays loaded until `ec_free`, so the old version is never
unloaded under a running call.

Finally, the console evaluates lines from standard input with
`ec_session_eval`:

- The rules are loaded into the session with `ec_session_load`, so the
  console can call `quote` as well as the natives.
- Values are shown with their type.
- Unfinished input continues on the next line.
