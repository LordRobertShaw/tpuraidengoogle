# KVCacheStore construction rules (decided 2026-08-02, implemented same day)

Two rules that replace today's escape-hatch semantics. Decided in discussion; recorded here as the
target state. **Status: IMPLEMENTED** — branch `jcgu/0801-write`, commits `c77cca4` (Step 1:
validation + FATALs + C++ test sweep), `9652745` (Steps 2-4: R1 server gating,
`GetServerAddress` wildcard removal, bindings routed through `Create()`), `5ae0eb7` (Step 5:
Python test sweep + a real `Create()`-never-recoverable bug the sweep caught and fixed). Steps
6 (out-of-tree `raiden_offload_connector.py`) and 7 (this doc pass) followed the same day.
Full implementation record: `construction_rules_sweep_inventory.md` (site inventory) and the
agent memory file `construction-rules-sweep-status.md`.

## The rules

**R1 — the global registry decides whether the P2P plane exists.**
`global_registry_address` empty ⇒ this node has no global KV pool ⇒ **no `KVCacheStoreServer` is
created anywhere** — not by `HostOffloadBackend` (today its constructor creates one unconditionally),
not by `KVCacheStore`. `global_registry_address` set ⇒ the server exists, binds `store_server_ip`,
and is **always published** via `RegisterStore`. The "running but unpublished" state is abolished.

**R2 — every store has a controller, and `store_server_ip` is always mandatory.**
There is no controller-less `KVCacheStore` (the `num_shards == 0` pure-LRU configuration is no
longer supported). `store_server_ip` must always be provided and may not be a wildcard
(`[::]`/`0.0.0.0`) — it is the host of the **controller** address registered with the orchestrator,
which exists independently of the global registry, so it is required even when
`global_registry_address` is empty. Same-host tests pass `127.0.0.1` explicitly.

## The resulting matrix — two states, down from five-ish

| `global_registry_address` | controller | store server |
| :--- | :--- | :--- |
| empty | exists, bound+advertised on `store_server_ip` (orchestrator) | **does not exist** |
| set | same | exists, bound on `store_server_ip`, **published** (`RegisterStore`) |

Invariant restored to unconditional form: *every store server that exists is in the registry, and
every resolution goes through the registry.* No deployment obligation, no log-and-continue.

## What this deletes

* The empty-`store_server_ip` escape hatch in `EnsureStoreServerAndRegister` (both branches).
* `HostOffloadBackend`'s unconditional `server_` construction and the controller-derived bind host.
* The `localhost:` fallback in `KVCacheStoreServer::GetServerAddress()` (no wildcard binds remain).
* The "phone plugged in, not in the book" state, and the §4.1(a2) caveats in the discovery doc.

## Costs, named

* **Every caller updates.** All C++/Python tests constructing stores with defaults now pass
  `store_server_ip="127.0.0.1"` and `num_shards >= 1`; the pure-LRU unit tests
  (`KVCacheStore(capacity=N)`) must construct a real (single-shard) controller. Out-of-tree:
  `tpu-inference/raiden_offload_connector.py` gained both arguments (env-overridable,
  `RAIDEN_OFFLOAD_NUM_SHARDS`/`RAIDEN_OFFLOAD_STORE_SERVER_IP`), done as an uncommitted edit
  in that sibling checkout since it carries an unrelated in-progress uncommitted change.
* Store construction gets heavier in tests (controller = gRPC server + block manager per store).

## How violation fails (DECIDED 2026-08-02)

**`Create()` is the supported construction path** and returns `absl::Status`
(`InvalidArgument`: empty `store_server_ip`, wildcard, `num_shards < 1`, before any resource is
created). **Raw constructors fail loudly** (`LOG(FATAL)`) on the same violations — they exist for
in-tree callers being migrated, not as a validated API. Python bindings route through `Create()`
so a misconfigured caller gets a raised exception, not a process abort.

## Interaction with WriteRemote v2

Strictly simplifying: the plan's §4.4 teardown reasoning and §3 resolution step assume a published
server — under R1/R2 that is the *only* kind that exists. The service handlers (`Fetch`,
`WriteRemote`) become unreachable in registry-less deployments by construction, which matches their
semantics (both are meaningless without a global pool).

## Step-0 decisions (2026-08-02, user-confirmed where noted) — implementation unblocked

* **B1 publish failure (USER)**: `Create()` **fails** when `RegisterStore` fails — a constructed
  store IS discoverable, unconditionally. `RegisterStore` gains an RPC deadline (no indefinite
  construction hang). The two dead-registry resilience tests are rewritten against a live mock
  registry whose `Lookup` errors.
* **S2 hostnames (USER)**: **allowed**. Validation rejects only empty and wildcard
  (`[::]`, `0.0.0.0`, `::`). `"localhost"` in tests stays.
* **B2 injected-controller ctor**: validate ip (non-empty, non-wildcard) + controller non-null
  (`LOG(FATAL)`); ip/controller-host consistency is the caller's promise, unverifiable. The 4
  nullptr-controller test sites get real controllers; the no-controller precondition sub-case is
  deleted (unrepresentable under R2).
* **B3 factory server start**: **deleted** from `HostOffloadBackend::Create(config, controller)`.
  Server start + publish is exclusively `KVCacheStore::EnsureStoreServerAndRegister`. The backend
  ctor stops pre-creating `server_`; `store_server()` returns null until started.

Implementation plan of record: the review agent's 7-step plan (inventory: ~78 C++ sites / 7 test
files, 52 Python sites / 7 files, wrapper+bindings+pyi, out-of-tree connector last, in lockstep).
Key risks tracked: ControllerServer singleton crosstalk (set RAIDEN_DISABLE_SINGLETON_WORKER=1 in
fixtures gaining controllers); wildcard-bind test casualties move to 127.0.0.1; RegisterStore
deadline prevents construction hangs.

## Implementation notes (2026-08-02, post-hoc)

All 7 steps landed the same day (see doc header). One thing the plan did not anticipate: Step 5's
Python sweep, by actually running the compiled JAX extension for the first time since Step 2 (the
C++ suites never exercise the real `.so`), caught a real bug in `Create()` itself -- its internal
constructor call already wired the controller and `LOG(FATAL)`'d on failure before `Create()` got
a chance to return a recoverable `Status`, making the B1 decision above non-functional for the one
failure it exists to catch. Fixed with a private `CreateTag` constructor overload (commit
`5ae0eb7`); see that commit message and `construction-rules-sweep-status.md` for the full story.
Lesson: a C++-only test suite is not sufficient evidence that a Python-facing construction path
behaves as designed -- the real extension has to actually run.
