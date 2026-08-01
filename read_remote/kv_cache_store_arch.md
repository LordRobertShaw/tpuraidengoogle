# KVCacheStore: what owns what

**Baseline**: tpu-raiden `65d8a7a`. Read off the headers, not from memory — every claim below has a
file and member name you can check.

Purpose: the answer to "where does this code belong?" in this area is almost always decided by
ownership, and ownership is not obvious from the class names. `HostOffloadBackend` sounds like a
cache tier; it is also the node's entire peer-to-peer surface. `RaidenController` sounds like it owns
the world; it is borrowed by everything that uses it.

---

## 1. The ownership graph

```
KVCacheStore  ────────────────────────────── the only owner of a RaidenController
│
├─ OWNS  unique_ptr<RaidenController>  raiden_controller_
│         │
│         ├─ OWNS  shared_ptr<WorkerRegistry>        worker_registry_   <- worker data endpoints
│         ├─ OWNS  unique_ptr<LogicalBlockManager>   block_manager_     <- Allocate/DeallocateBlockIds
│         ├─ OWNS  unique_ptr<ControllerServer>      private_controller_server_
│         │        (or BORROWS the process-wide singleton -> active_server_)
│         └─ OWNS  unique_ptr<OrchestratorServiceClient>  orchestrator_client_
│
├─ OWNS  vector<shared_ptr<KVCacheStoreBackend>>  backends_
│         └─ [0] HostOffloadBackend
│              ├─ OWNS    LRUCache                                   lru_cache_
│              ├─ OWNS    shared_ptr<GlobalRegistryClient>           registry_client_
│              ├─ OWNS    unique_ptr<KVCacheStoreServer>             server_         <- INBOUND
│              ├─ OWNS    map<RaidenId, shared_ptr<KVCacheStoreClient>>
│              │                                                     store_clients_  <- OUTBOUND
│              └─ BORROWS RaidenController*                          raiden_controller_
│                          (mutex-guarded; points back at the store's controller,
│                           injected via SetRaidenController)
│
├─ OWNS  shared_ptr<GlobalRegistryClient>  registry_client_
│         (its own, used to publish/unpublish THIS store's address)
│
├─ BORROWS  KVCacheStoreServer*             store_server_
│            (normally the backend's; the store only publishes and shuts it down)
└─ OWNS     unique_ptr<KVCacheStoreServer>  owned_store_server_
             (fallback, only when no backend hosts one)
```

Inside the server:

```
KVCacheStoreServer
├─ OWNS  unique_ptr<grpc::Server>             grpc_server_
└─ OWNS  unique_ptr<KVCacheStoreServiceImpl>  service_
          ├─ BORROWS  KVCacheStoreBackend* const   backend_      <- the HostOffloadBackend
          └─ BORROWS  RaidenController*    const   controller_   <- the store's controller
                      const since 50c0069: cannot be re-seated after construction,
                      which is why nothing can "unbind" a running service.
```

---

## 2. One controller, borrowed twice

`KVCacheStore` is its sole owner. The backend holds a raw pointer to it; the service holds another,
`const`. **Neither can extend its lifetime.** Almost every piece of defensive machinery in this area
descends from that one fact:

* `raiden_controller_` is `ABSL_GUARDED_BY(mutex_)` in the backend, and `Load` copies it into a local
  `ctrl` under the lock before using it.
* `Load`'s continuations capture a shared `Lifetime` handle rather than `this`, because they run
  after the call that started them returns.
* `~KVCacheStore` shuts the store server down *first*, before member destruction frees the
  controller. Without that, `backends_` (declared before `raiden_controller_`, so destroyed after it)
  kept a server answering RPCs whose handler dereferenced a freed controller.

If you are adding anything that outlives its RPC, assume the controller can vanish underneath it and
say how you handle that.

---

## 3. Inbound and outbound both live in the backend

`HostOffloadBackend` is not just a cache tier. It owns **both** directions of the peer-to-peer plane:

| direction | member | what it is |
| :--- | :--- | :--- |
| inbound — peers call us | `server_` | hosts `KVCacheStoreServiceImpl`, which serves `Fetch` |
| outbound — we call peers | `store_clients_` | one `KVCacheStoreClient` per peer, resolved via the registry and cached |

The store only **borrows** the server, for two jobs: publish its address to the global registry, and
shut it down before teardown frees anything the service dereferences. That is what the
`store_server_` / `owned_store_server_` pair encodes — adopt the backend's server if one exists,
otherwise stand up a fallback, so a node never serves peers from two ports.

---

## 4. What this decides

**Dependencies point down and inward.** `KVCacheStoreClient` is a leaf: it holds a gRPC stub and
nothing else. It does not know about controllers, registries, or backends.

So a job that needs *both* the borrowed controller (for `worker_registry()`) and an owned client (to
send the request) belongs in `HostOffloadBackend`, because that is the only object holding both
references. Building `Fetch`'s worker endpoint groups is exactly that job.

Pushing that packer down into `KVCacheStoreClient` was tried and reverted. It made a leaf reach back
through its owner for something its owner merely borrows, which showed up as two symptoms: the
controller had to be passed per call (it could not be stored — a client is cached per peer and
outlives operations), and `kv_cache_store_client.h` grew a dependency on `raiden_controller.h` that
it never had. Both were signals that the arrow was pointing the wrong way.

**Rule of thumb**: before choosing a file, ask which object owns the things the code touches. If the
answer is "two different owners", the code belongs with whoever holds references to both — not with
either of the things being used.

---

## 5. Quick reference

| Thing | Owned by | Notes |
| :--- | :--- | :--- |
| `RaidenController` | `KVCacheStore` | borrowed by the backend and the service |
| `WorkerRegistry` | `RaidenController` | source of worker data endpoints |
| `LogicalBlockManager` | `RaidenController` | block id allocation |
| `HostOffloadBackend` | `KVCacheStore` (`backends_[0]`) | LRU + registry + both P2P directions |
| `KVCacheStoreServer` | `HostOffloadBackend` (usually) | store borrows it; owns a fallback if absent |
| `KVCacheStoreServiceImpl` | `KVCacheStoreServer` | holds `const` raw pointers to backend + controller |
| `KVCacheStoreClient` | `HostOffloadBackend` | one per peer, cached in `store_clients_` |
| `GlobalRegistryClient` | both `KVCacheStore` and `HostOffloadBackend` | two separate clients, same server |
