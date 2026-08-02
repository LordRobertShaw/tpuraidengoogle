# WriteRemote v2 — on the KVCacheStoreService control plane (rev2)

**Baseline**: branch `jcgu/0801-write`, tip `294ac94`. This is the branch the implementation lands on.

**Pre-work already landed on this branch** (review discussion 2026-08-02) — the plan assumes all four:

* `f410664` — `GetKVCacheStoreClient` resolves peers via the registry's `ResolveStore` again (the
  consolidation had regressed it to the orchestrator, whose answer is a server that does not
  implement the service; `LoadSuccess` had papered over it and now exercises the real chain).
* `b1f2884` — `HostOffloadBackend::store_server()` override restored (also lost in consolidation):
  adoption fires, so a node serves peers from exactly one server. Regression-pinned.
* `294ac94` — one address, one source of truth: the backend binds with `store_server_ip`
  (config property), `GetServerAddress()` reports the actually-bound `host:port`, and the store
  publishes the server's own answer. The address flows bind -> server -> registry, never recomputed.
* `4cc3fec`/`89c4ba6` — multi-worker Fetch routing tests; Torch registers data endpoints.

Consequence for this plan: the source-side step "resolve dst store via registry" (§3) and the
"exactly one published server per node" assumption (§4.4 teardown reasoning) are now verified
behaviour with tests, not aspirations.
**Design of record**: `../write_remote_plan.md` (rev4) — E1 (register synchronously before
`COMMITTED`), E2 existence (`ALL_EXIST`/`PARTIAL_EXIST`, one rule at ack and insert time), E2
residency (receipt, not retention), pull-not-push, ack+poll, DEADLINE/HOLD/retention ladder.
**Reference implementation**: branch `jcgu/0729` — same semantics on the old control plane.
**Status**: PLAN — nothing implemented.
**Construction rules**: `kv_cache_store_construction_rules.md` (agreed 2026-08-02, unimplemented)
supersedes the escape-hatch semantics this plan's baseline still has — registry ⇔ server exists,
every store has a controller, `store_server_ip` mandatory and never wildcard. Implement the rules
first or alongside step 1; they only simplify this plan (§4.4, §3).

**rev2** (2026-08-02) after two independent reviews (architecture; fault-tolerance/concurrency).
Blocking findings folded in: the destination allocator must evict (§5.1) · four backend virtuals are
new interface, not "direct calls" (§1.1) · the commit path must *claim* the op with a wall-clock
check — 0729's machine has a real free/insert race the old plan mislabelled "idempotent settle"
(§4.2) · teardown quiesce belongs in the service/server, not `~KVCacheStore` (§4.4) · the
`HOLD > granted_deadline` check must move pre-pull via a request `deadline_ms` (§4.3) · a
source-death row and the unresolvable-transfer leak (§4.5).

---

## 1. Architecture mapping

| concern | jcgu/0729 (old plane) | this plan |
| :--- | :--- | :--- |
| control RPCs | `RaidenControllerService.RequestRemoteWrite` / `PollRemoteWrite` | `KVCacheStoreService.WriteRemote` / `PollWriteRemote` |
| peer resolution | orchestrator | `ResolveStore` (global registry) — **done, `f410664`**: the consolidation had regressed `GetKVCacheStoreClient` to the orchestrator; rewired and sabotage-verified |
| dst reaches its store | 7 injected hooks | `backend_`/`controller_` direct where possible, **4 new backend virtuals** where not (§1.1) |
| src endpoints travel | in the request (`src_worker_endpoints = 4`) | in the request — same shape, unchanged |
| transfer seam | new architecture | exists: `controller_->TransferBuffers` |
| dst state machine | op map in `RaidenControllerServiceImpl` | same machine + the §4.2 claim fix, in `KVCacheStoreServiceImpl` |

Direction unchanged: **destination pulls** (`H2hRead`, node-id paired; verified end-to-end at HEAD —
src-buffer pairing branch, `H2hReadExplicit` on real manager and mock, no staging for DRAM→DRAM).

### 1.1 Honest hook mapping — what is direct, what is new interface

The service holds `KVCacheStoreBackend* const` — the **abstract interface** — so "call the backend"
compiles only for methods the interface declares. Mapping 0729's seven hooks:

| 0729 hook | at HEAD | plan |
| :--- | :--- | :--- |
| `transfer` | `controller_->TransferBuffers` | direct ✓ |
| `free_blocks` | `controller_->DeallocateBlockIds` | direct ✓ |
| `allocate_blocks` | `controller_->AllocateBlockIds` **never evicts** (locked-block reuse only → `ResourceExhausted` on any warm cache) | new virtual `AllocateHostBlocks(n)` — §5.1 |
| `already_present` | none — `Lookup` is prefix-sequential (cannot produce the PARTIAL list) *and* promotes LRU order | new virtual `AlreadyPresentHostResident(hashes)` (0729's body: `PeekIncludingCandidates` + HOST/HOST_AND_HBM filter) |
| `insert_all_or_nothing` | none | new virtual `InsertAllOrNothing` (0729 body: `PeekIncludingCandidates` not `Contains`; `available_space()` not `capacity()`; assert each `Put`; metadata entries set) |
| `rollback_insert` | none | new virtual `RollbackInsert` — erases, clears metadata, **frees via `raiden_controller_->DeallocateBlockIds`** (null-guarded); erase alone leaks |
| `register_blocks` | none — `registry_client_` is private | new virtual `RegisterBlocksSync(hashes, ids)` returning `absl::Status`. NOTE: current `Insert` calls `Register` inline but **swallows failure** — the pattern is reusable, the call site is not; E1 requires the status to propagate and gate `COMMITTED` |

All four virtuals get default no-op/unimplemented bodies on `KVCacheStoreBackend` and real bodies on
`HostOffloadBackend`.

## 2. Wire

As rev1, with three corrections from review (each restores rev4/0729):

* `block_hashes` and `existing_hashes` are **`repeated bytes`**, not `string` — the Python API is
  `list[bytes]`; proto3 `string` demands UTF-8. (`FetchRequest` shares this flaw; not fixed here.)
* `WriteRemoteRequest` regains **`int64 deadline_ms = 5`** (source's required deadline; dst grants
  ≤ it). Load-bearing for §4.3, not a nicety.
* `PollWriteRemoteResponse` regains **`committed_hashes` / `failed_hashes`**.

Unchanged: `WriteExistState`, `operation_id` fresh-draw/0-reserved/redraw,
`op_id==0 && exist_state unset` = protocol error, response `granted_deadline_ms`.

## 3. Workflow

```mermaid
sequenceDiagram
    participant App as Caller (python)
    participant SStore as KVCacheStore (SRC)
    participant SBack as HostOffloadBackend (SRC)
    participant DSvc as KVCacheStoreServiceImpl (DST)
    participant DCtrl as RaidenController (DST)
    participant DWk as DST workers
    participant SWk as SRC workers (block transport)
    participant Reg as Global Registry

    App->>SStore: pin(hashes); write_remote(hashes, dst_raiden_id)
    SStore->>SStore: validate; INTERNAL pin; writing_hashes_; arm HOLD
    SStore->>SBack: WriteRemote(dst_id, hashes, src_ids)
    SBack->>Reg: ResolveStore(dst_id) (cached client)
    SBack->>DSvc: WriteRemote(hashes, src_ids, src_endpoints, deadline_ms=HOLD-margin)

    DSvc->>DSvc: validate (non-empty, src!=self, endpoints non-empty)
    DSvc->>DSvc: AlreadyPresentHostResident(hashes)
    alt ALL present
        DSvc-->>SBack: ALL_EXIST, op_id=0 (SUCCESS)
    else SOME present
        DSvc-->>SBack: PARTIAL_EXIST + list (FAILURE)
    else none
        DSvc->>DSvc: AllocateHostBlocks(n) -- EVICTS to make room (5.1)
        Note over DSvc: ORDER (F7): insert op PENDING -> start transfer ->
        Note over DSvc: store future in op -> register OnReady -> arm DEADLINE
        DSvc->>DCtrl: TransferBuffers(src bufs carry src_endpoints -> H2hRead)
        DSvc-->>SBack: op_id + granted_deadline_ms (<= requested deadline_ms)
        DWk->>SWk: pull payloads (node-id paired)
        DWk-->>DSvc: transfer future resolves
        DSvc->>DSvc: CLAIM op: PENDING && Now()<deadline -> COMPLETING (4.2)
        DSvc->>DSvc: re-check existence; InsertAllOrNothing
        DSvc->>Reg: RegisterBlocksSync (own RPC deadline)
        alt ok
            DSvc->>DSvc: COMMITTED; settled-promise set
        else register fails
            DSvc->>DSvc: RollbackInsert (frees); FAILED; settled-promise set
        end
        loop until terminal or HOLD
            SBack->>DSvc: PollWriteRemote(op_id)
            DSvc-->>SBack: PENDING|COMMITTED|ALL_EXIST|PARTIAL|FAILED|UNKNOWN
        end
    end
    SBack-->>SStore: future settles
    SStore->>SStore: release INTERNAL pin, clear writing_hashes_, cancel HOLD
    App->>SStore: poll_write_remote_status(); release(hashes)
```

## 4. Fault tolerance

### 4.1 The fault table

| event | OUTCOME | frees dst landing blocks |
| :--- | :--- | :--- |
| transfer ok; claim succeeds; insert+register ok | `COMMITTED` | never (LRU owns them) |
| transfer ok; race lost / partial at insert | `ALL_EXIST` / `PARTIAL` | at completion |
| transfer error | `FAILED` | at completion |
| dst DEADLINE fires, transfer running | `FAILED` now | **deferred to transfer resolution** |
| transfer resolves after deadline | outcome already `FAILED` — **claim fails** (§4.2), nothing inserted | at resolution (bytes discarded) |
| registration fails | `FAILED` | rollback frees, `blocks_released` guards double free |
| src HOLD fires | src reports failed, releases pin | dst unaffected; its own ladder governs |
| **src dies/wedges after ack (NEW)** | deadline → `FAILED` promptly | **only if the transfer future resolves — §4.5** |
| poll after retention | `UNKNOWN` → treated failed | already freed |
| dst restarts | map gone → `UNKNOWN` | process death |

### 4.2 The commit claim — fixing a race 0729 actually has

Review finding (verified in `0729:controller_service.cc:683-712`): `CompleteRemoteWrite` checks
`PENDING` at entry, **unlocks**, then runs existence→insert→register, and `finish` sets state
*unconditionally*. The deadline thread can fire in that gap: `ReleaseWriteOpBlocks` defers only while
the transfer is *unready* — in this race it is ready — so the deadline **frees immediately**, and the
completion path then inserts and globally registers block ids already returned to the pool. A second
variant double-frees between `rollback_insert` and `blocks_released = true`. 0729 has no test for
deadline-during-completion; rev1 inherited the hole and mislabelled it "idempotent settle".

**Fix (mandatory):**

* `CompleteRemoteWrite` **claims** the op under the map mutex: transition
  `PENDING && Now() < deadline_time` → `COMPLETING`, else do nothing but settle the quiesce promise.
* The deadline thread treats `COMPLETING` as terminal-in-progress: sets nothing, frees nothing.
* The wall-clock term makes commit safety independent of deadline-thread scheduling (a wedged
  deadline thread can no longer allow a commit after src HOLD released the pin — §4.3's chain).
* Consequence, stated: once claimed, the deadline no longer bounds the answer, so the synchronous
  `RegisterBlocksSync` carries **its own RPC deadline**, with src HOLD as the outer backstop.

### 4.3 `HOLD > granted_deadline` must be validated **before the pull starts**

Review finding: rev1 (and 0729) validate at the source *after the ack* — but by then the destination
is already pulling. Failing "loudly" then releases the internal pin immediately and never polls,
while the destination continues, commits, and **globally registers bytes read from blocks the source
may already have reused**. Under the misconfiguration this fires on *every* write — strictly worse
than not checking.

**Fix:** the request carries `deadline_ms` (= HOLD − margin); the destination grants
`min(requested, its own cap)` and this is checked **before** allocation/transfer. The post-ack check
survives only as belt-and-braces, and on failure the source must **keep the pin until
granted_deadline elapses** (or a poll goes terminal) before settling failed.

### 4.4 Teardown quiesce lives in the service/server — not `~KVCacheStore`

Review finding: the op map, deadline threads and completion continuations live in
`KVCacheStoreServiceImpl`, which is destroyed by `KVCacheStoreServer::Shutdown()` →
`service_.reset()` at the **top** of `~KVCacheStore` — before any store-level await could run. gRPC
Shutdown drains handlers only; 0729's deadline thread is a **detached** `std::thread` capturing raw
`this` (never joined — only the lease sweeper is), and its deferred-free lambdas capture hook copies
holding the store's raw `this`. Ported unchanged, that is a straight UAF. 0729's dtor awaits only
*source-side* futures; incoming writes were its blind spot too.

**Fix (mandatory):**

1. A `Lifetime` on the service (blocking semantics of `RaidenController::Lifetime`,
   `raiden_controller.h:176-186`: teardown *waits* for a continuation holding the lock). Threads and
   continuations capture the `shared_ptr<Lifetime>` — **never raw `this`**.
2. Deadline timer: joinable, CV-cancellable (no bare `SleepFor` — it cannot be interrupted); joined
   in `~KVCacheStoreServiceImpl`.
3. Each op carries a **settled promise**, set at the end of `CompleteRemoteWrite` *and* on the
   claim-failed path. Teardown awaits settled promises, not raw transfer futures — `Await` on a
   future does not order with its `OnReady` continuation.
4. Store-member ordering already guarantees `raiden_controller_` outlives this quiesce (Shutdown
   runs in the dtor body, before member destruction).

### 4.5 The transfer future is not guaranteed to resolve — and everything above leans on it

Review finding: `block_transport.cc` has **no timeouts of any kind**. A crashed source usually gives
RST → prompt failure (covered). A wedged or blackholed source can block the pull indefinitely: the
deadline answers the source promptly, but the deferred free waits on a future that may never resolve
— **permanent leak of n landing blocks**, plus a teardown quiesce that hangs. Retention then erases
the op record while the blocks stay leaked.

**Position:** a transport/worker-level read timeout is the real fix and is **prerequisite work**
shared with ReadRemote (which documents the same unbounded wait). Until it exists: document that the
dst deadline bounds only the *answer*; log loudly when a free has been deferred past N× deadline;
teardown quiesce uses a bounded wait + error log rather than an unbounded hang.

### 4.6 Source-side protection, stated honestly

Rev1 claimed the internal pin means source blocks "cannot be reused while the destination may still
pull". **False as stated**: on dst DEADLINE the source sees FAILED and unpins while the pull may
still be running. The window is benign only because of the §4.2 claim rule — post-deadline bytes are
never inserted or registered; they land in still-held blocks and are discarded by the deferred free.
Writes have no quiesce signal back to the source (unlike ReadRemote's lease release). This is
**accept-and-document** (rev4's E2/receipt spirit); the containment invariants are: commit only
while `PENDING && within deadline`, and dst frees only at transfer resolution. Source restart inside
the deadline remains the accepted D8 hole.

### 4.7 Retention

0729 has no retention thread — age-out is **lazy, inside `PollWriteRemote`**, and the deadline
thread is one-shot. Keep that (map entries are cheap); do **not** add per-op retention threads. If a
sweeper is ever wanted, one CV-waited joined thread (the lease-sweeper template), not per-op.

## 5. Code changes

| where | what |
| :--- | :--- |
| `proto/kv_cache_store_service.proto` | §2 (bytes, `deadline_ms`, committed/failed hashes) |
| `KVCacheStoreBackend` | **4 new virtuals** (§1.1) with defaults |
| `HostOffloadBackend` | bodies for the 4 (§1.1, §5.1); source side: `WriteRemote(dst, hashes, src_ids)` — resolve client (`GetKVCacheStoreClient`, now registry-backed — `f410664`), pack own endpoint groups (`BuildLocalWorkerEndpoints` exists), send with `deadline_ms`, poll loop → `tsl::Future<>`. Poll thread captures **client `shared_ptr` + promise only, never `this`** (HEAD's `Load` continuation violates this — do not copy it) |
| `KVCacheStoreClient` | `WriteRemote` + `PollWriteRemote` stub wrappers (**missing from rev1**) |
| `KVCacheStoreServiceImpl` | handlers; op map + mutex + `Lifetime` + settled promises; claim logic (§4.2); CV-cancellable joined deadline timers (§4.4); lazy retention (§4.7) |
| `KVCacheStore` | `WriteRemote(hashes, dst_raiden_id)`: contract checks → internal pin + **new** `writing_hashes_` + HOLD → `active_remote_writes_`; poller drains; `PollRemoteWriteStatus()`; dtor awaits source-side futures (dst-side quiesce is §4.4's job) |
| bindings ×5 | `write_remote(block_hashes, dst_raiden_id)` (pass `._impl`), `poll_remote_write_status()`; torch uncompilable here — note in commit |
| test seam | port `TransferLatch` (0729 `test_util.h:55`) |

### 5.1 `AllocateHostBlocks` — the evicting allocator

Mirror `KVCacheStore::AllocateBlockIds` (`kv_cache_store.cc:1052-1075`) inside `HostOffloadBackend`:
loop { try `raiden_controller_->AllocateBlockIds(n)`; on exhausted → `GetEvictableKeys` → `Evict`
(which also globally `Unregister`s) → `DeallocateBlockIds(evicted ids)`; retry }. All-or-nothing;
bounded retries; capacity-based `RESOURCE_EXHAUSTED` only when nothing is evictable. Without this,
every write to a warm destination fails — rev4's D4, which rev1 silently dropped.

## 6. Tests

As rev1 groups 1–5, plus (from review):

* **deadline-during-completion**: latch the transfer, release it, freeze the claim between check and
  insert (test seam or narrow sleep-injection), fire the deadline → claim fails, nothing inserted,
  no double free. This is the §4.2 race; 0729 never tested it.
* **wall-clock claim**: transfer resolves after `granted_deadline` with the deadline thread
  suppressed → claim fails (no commit past the deadline even without the thread).
* **teardown quiesce**: destroy the store with an op in COMPLETING (latched register) → dtor blocks
  until settled; deadline thread joined; sabotage = remove the join → ASAN/TSAN or flaky UAF (same
  caveat as the adopted-server test: without a sanitizer this may not fail reliably — mark it).
* **pre-pull deadline validation**: request `deadline_ms` > dst cap → granted ≤ cap; source HOLD ≤
  granted → rejected **before** any allocation on the dst.
* `AllocateHostBlocks` evicts: warm LRU + unpinned entries → write succeeds, victim evicted and
  unregistered; fully pinned → `RESOURCE_EXHAUSTED`, nothing allocated.

## 7. Order of work

1. Proto + `TransferLatch` port.
2. Backend virtuals + bodies (`AlreadyPresentHostResident`, `AllocateHostBlocks`,
   `InsertAllOrNothing`, `RollbackInsert`, `RegisterBlocksSync`) with unit tests.
3. Dst state machine with §4.2 claim + §4.4 lifetime, test group 1 + new race tests.
4. Src path (client wrappers, backend send/poll, store API, HOLD, §4.3 ordering), test group 3.
5. Bindings + python tests.
6. Two-node script (TPU-capable checkout; observe the advertised-IP log line).

## 8. Deviations from rev4 / 0729, all deliberate

* §4.2 claim state + wall-clock check — **fixes a latent 0729 race**, not a port.
* §4.3 pre-pull deadline validation — moves a check 0729 did post-ack (where it was harmful).
* §4.4 quiesce in the service — 0729 had no equivalent (its blind spot).
* §4.7 keeps 0729's lazy retention (rev1 wrongly implied a sweep thread).
* Everything else is rev4 semantics unchanged.

## 9. Known-open

* Transport read timeout (§4.5) — prerequisite for a leak-free wedged-peer story; shared with
  ReadRemote; not in this plan's scope but blocks calling the feature production-ready.
* B5/B6 re-ports for ReadRemote remain open and are *adjacent* (same disciplines), not prerequisites.
* D8 source-incarnation fencing — accepted hole, unchanged from rev4.
