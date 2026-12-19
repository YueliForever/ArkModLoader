# ADR-007  Asynchronous requests and frame delivery

Accepted on 2026-12-19 for the internal runtime. [ADR-006](ADR-006-runtime-compatibility.md) still governs public interface changes.

## Decision

[MainThreadDispatcher](../../runtime/host/base/include/host/main_thread_dispatcher.hpp) owns request records and reserves a completion slot at admission. A record captures its activation, dispatcher generation and deadline. Numbers are process-wide and never reused. Looking up a number checks the caller. A service may hold an [AsyncRequest](../../runtime/host/base/include/host/async_request.hpp) directly for work already accepted. A queued task number confers no right to cancel a managed receipt.

Each domain keeps its own inputs, executor, result type and evidence of an irreversible action. It calls `commit()` immediately before that action. Cancellation before commit competes with the first effective terminal write. Cancellation after commit returns `TooLate`. Loss of confirmation after commit produces `Unconfirmed`, which never authorizes replay. Unloading detaches the observer and cancels work still in preparation. The host can finish submitted work independently. Releasing an observer alone does not undo work.

A worker can offer a candidate with `complete()`. Main/GL checks the deadline and resolves the candidate before dispatching listeners. A known synchronous decision or a polling-only response can use `finish()` to store the receipt immediately. Neither entry invokes listeners inline. A receipt contains the identifier, original generation, final phase, reason, domain result and retry flag. Large HTTP bodies have one consumer and stay with the network service. The host retains the diagnostic. A WebView close notification reserves capacity for the lifetime of the view, independently of RPC requests.

Keep user code, payload destruction and cleanup outside the queue and request locks. Acquire the request lock before the queue lock whenever both are needed. Recheck liveness before each delivery. A listener added from another listener runs on a later drain. Only progress can be replaced. Bound both the shared queue and each activation's work. Refuse admission explicitly when capacity is unavailable. Reclaim detached and expired receipts first and evict only completed records without queued deliveries or outstanding listeners.

## Events and threads

Game access and script delivery belong on Main/GL. UI operations belong to the platform. Workers take copies of input or a resource whose lifetime covers the job. The Lua execution lock protects registry selection and the selected VM. No service lock is needed to execute a script.

[TypedEventBus](../../runtime/host/base/include/host/typed_event_bus.hpp) carries dispatch metadata on the calling stack, leaving SDK payload layouts unchanged. Value-owned change notifications can be deferred across threads or on same-channel reentry. Borrowed objects and synchronous vetoes must never escape their call. A frame shares a gameplay sample until an explicit invalidation. Do not retain native objects in receipts or infer gameplay success from the return of a launcher.

## Consequences

The [request implementation](../../runtime/host/async_request.cpp) adds a bounded scan for deadlines and retention. It centralizes races and slot release. Domain-specific queues remain necessary for file, audio and network work. Existing synchronous SDK functions keep their original result contracts. New cooperative callers can use asynchronous submission. The host cannot prove an OS dialog closed, a remote server performed a write, or JavaScript consumed a reply without a corresponding signal.

[Behavior tests](../../tests/test_async_requests.cpp) exercise concurrent completion, cancellation, expiry, activation changes, deferral, pressure and reentrant cleanup. Domain tests additionally verify their own commit and confirmation evidence.
