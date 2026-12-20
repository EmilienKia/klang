# K Standard Library Reference

This section documents the **K Standard Library** — the set of types and
functions shipped with the K compiler and available to all K programs.

> **Status:** Working Draft — 2026

---

## Organisation

The K standard library is contained in a single module — `k` — compiled into
`libk.so` / `libk.a`.  It is automatically linked with every K program; no
explicit `import` is ever needed to use its types and namespaces.

### Base standard library (module `k`)

The base library provides the complete common infrastructure that every K
program can rely on.  The compiler injects `import k;` automatically (unless
the module being compiled *is* `k`), and `-lk` is added to the link command.

Contents:

| Type / Namespace | Description | Source |
|------------------|-------------|--------|
| [`Object`](object.md) | Root base class for all K classes. | `src/object.k` |
| [`BigInteger`](big-integer.md) | Exact arbitrary-precision signed integers, strict text parsing in bases 2–62, checked bounded casts, and unchecked arithmetic errors. | `src/big_integer.k`, `src/exception.k` |
| [`Application`, `EnvironmentMap`](application.md) | Abstract program entry-point object and read-only `env()` accessor; normal/unwind exit drains I/O before field destruction. | `src/application.k` |
| [`Module`, `LoadModuleError`](module.md) | Dynamic libraries loaded at run time through `Application::loadModule()`. | `src/module.k`, `src/application.k` |
| [`k::ffi`](ffi.md) | Owner-retaining native symbol lookup and runtime, fixed-signature C foreign calls backed by libffi. | `src/ffi_symbol.k`, `src/ffi_runtime.k` |
| [`CharHelpers`](string.md#charhelpers) | Static utility methods for `char[]` buffer operations. | `src/string.k` |
| [`String`](string.md#string) | Immutable, final string class wrapping a null-terminated `char[]!` buffer. | `src/string.k` |
| [`StringBuilder`](string.md#stringbuilder) | Mutable, growable string builder backed by a single contiguous buffer. | `src/string.k` |
| [`UniSlot<T>`, `MultiSlot<T>`](memory.md) | Low-level memory primitives for explicit lifetime management of objects. | `src/memory.k` |
| [`Shared<T>`, `Weak<T>`](shared.md) | Atomic shared ownership and non-owning weak observation, with copy/drain semantics and atomic weak promotion. | `src/shared.k` |
| [Array comparison operators](collections.md#array-comparison-operators) | Content equality and lexicographic ordering for arrays of the same element type. | `src/collections.k` |
| [Sequence comparison operators](collections.md#ordering-operators) | Lexicographic ordering for sequences and mixed array/sequence operands of the same element type. | `src/collections.k` |
| [`Collection<T>`, `Vector<T>`, `LinkedList<T>`, `DoubleLinkedList<T>`](collections.md) | Generic collection framework: interface + three concrete implementations (dynamic array, singly-linked list, doubly-linked list). | `src/collections.k` |
| [`Set<T>`, `MutableSet<T>`, `OrderedSet<T>`, `MutableOrderedSet<T>`, `SortedSet<T>`, `MutableSortedSet<T>`, `ListSet<T>`, `TreeSet<T>`, `HashSet<T>`](collections-set.md) | Generic set framework: interfaces + three concrete implementations (list-backed insertion-ordered set, AVL-tree-backed sorted set, hash-table-backed set). | `src/set.k` |
| [`Entry<K,V>`, `MutableEntry<K,V>`, `Map<K,V>`, `MutableMap<K,V>`, `OrderedMap<K,V>`, `MutableOrderedMap<K,V>`, `SortedMap<K,V>`, `MutableSortedMap<K,V>`, `ListMap<K,V>`, `TreeMap<K,V>`, `HashMap<K,V>`](collections-map.md) | Generic map (dictionary) framework: interfaces + three concrete implementations (list-backed insertion-ordered map, AVL-tree-backed sorted map, hash-table-backed map). | `src/map.k` |
| [`Expected<R,E>`](expected.md) | Discriminated-union wrapper holding either a successful result of type `R` or an error of type `E`. Static factories: `Expected<R,E>::expected()`, `::unexpected()`, `::error()`. | `src/expected.k` |
| [`RTTI Types`](rtti.md) | Runtime type information: `Visibility`, `TypeInfo`, `AggregateType`, `Class`, `Interface`, `AnnotationType`, `Annotation`, `Function`, `Unit`. | `src/rtti.k` |
| [`Exception Types`](exceptions.md) | Checked `Exception` and unchecked `FatalError` hierarchies, including memory, pointer, bounds, and arithmetic errors (`ArithmeticError`, `DivisionByZeroError`, `NumericOverflowError`, `InvalidSignedToUnsignedError`, `NumberFormatError`). | `src/exception.k` |
| [`Meta-Annotations`](rtti.md#11-meta-annotation-types) | Meta-annotation types: `Retention` (with `Policy` enum), `Inherited`, `Target` (with `ElementType` enum). Control annotation retention, inheritance, and applicability. | `src/annotations.k` |
| [`I/O Streams`](io.md) | Byte-oriented I/O stream abstractions: `InputStream`, `OutputStream`, `Array*Stream`, `Filter*Stream`, `Buffered*Stream`, `DataInput`/`DataOutput`, `Data*Stream`, `PrintStream`, `File*Stream`, and standard I/O handles. | `src/io/` |
| [`Threading and Time`](threading.md) | Portable runtime threading layer: `Duration`, `Instant`, `Runnable`, `Thread`, and the `ThreadInterruptionException` / `TimeoutException` / `CancellationException` / `ExecutionException` hierarchy. | `src/time.k`, `src/thread.k`, `src/thread_exceptions.k` |
| [`k::time Time API`](time.md) | Immutable temporal model: `Duration`, `Instant`, `EpochDay`, `LocalDate`, `LocalTime`, `Period`, `LocalDateTime`, `ZoneOffset`, `Iso`, and checked temporal exceptions. | `src/time/` |
| [`Futures and Promises`](futures.md) | One-shot asynchronous results: `Future<T>` (read side, interruptible and timed `get()`, cancellation) and `Promise<T>` (write-once producer side). | `src/future.k` |
| [`Synchronisation Primitives`](synchronization.md) | Mutual exclusion and coordination: `Lock`, `Mutex`, `ReentrantLock`, `Condition`, `Semaphore`, `CountDownLatch`, `CyclicBarrier`, `ReadWriteLock`, plus `IllegalMonitorStateException` / `BrokenBarrierException`. | `src/sync/` |
| [`Executors and Thread Pools`](executors.md) | `Executor`, strong `ExecutorLease`, Direct/system/pool delivery, serial `EventLoop` timers and explicit rejection/cleanup. | `src/executor.k`, `src/io/event_loop.k` |
| [`Asynchronous I/O`](io-async.md) | Linux io_uring proactor: `ByteBuffer`/`MappedByteBuffer`, observable registration fallback, copyable file channels, callback/Future/Sync and native fully composites, completed runtime shutdown. | `src/io/` |
| [`Filesystem Infrastructure`](io-file.md) | Structured filesystem support in `k::io::file`: immutable `Path`, `FileSystem`/`FileSystemProvider`, local UNIX and sandboxed directory providers, and typed entries (`File`, `Directory`, `Symlink`, `AnyFileSystemEntry`). | `src/io/file/` |
| [`Proactive Network I/O`](io-network.md) | TCP/UDP IPv4 and Unix stream/datagram channels: callback/Future/Sync, packet source/truncation, stream fully operations, draining close, bounded hostname resolution and shared direction gates. | `src/io/socket_channel.k`, `src/io/server_socket.k`, `src/io/datagram_socket.k`, `src/io/network_address.k` |
| [`k::math::Math`](math.md) | Static utility class for integer and long mathematical operations (`abs`, `min`, `max`, `clamp`, …). | `src/math/math.k` |
| [`k::random`](random.md) | OS entropy, deterministic PCG sources, `StandardRandomSource`, and source-bound statistical distributions. | `src/random/` |

*(More types and namespaces will be added as the language evolves.)*

Runtime foreign calls use the required native `libffi` dependency. This API
does not replace compile-time `@ffi::Extern("C")` declarations.
Exact integers use the required GMP C library (`libgmp`, not `libgmpxx`).
Native consumers of `libk.a` must also link its transitive dependencies, available
through the generated build-tree `libk.pc` with `pkg-config --libs --static
libk`, and use a C++ linker driver for K exception support. See
[CMake integration](../../howtos/cmake-integration-k-projects.md#12-build-tree-package-metadata-and-static-consumers)
for package paths and explicit archive selection.

### Optional library: `k::crypto`

The separately built `libk-crypto` library provides cryptographic APIs,
including [`MessageDigest`](crypto.md) and
[X.509 certificate inspection, creation, certification requests and direct issuer checks](crypto-x509.md) and
[X.509 issuance callbacks](crypto-x509-issuance.md) and
[X.509 information access extensions](crypto-x509-info-access.md) and
[X.509 CRL distribution point extensions](crypto-x509-crl-distribution-points.md) and
[X.509 certificate policy extensions](crypto-x509-certificate-policies.md) and
[X.509 name constraints](crypto-x509-name-constraints.md) and
[direct complete CRLs](crypto-x509-crl.md) and
[offline OCSP request and response checks](crypto-x509-ocsp.md). It is not part of the automatically
linked base module `k`.

---

## Conventions

### Naming

All standard library types follow the Java naming conventions mandated by the
K language:

- **Types**: `PascalCase` (e.g. `String`, `StringBuilder`, `Object`)
- **Methods / functions**: `camelCase` (e.g. `size()`, `append()`, `hash()`)
- **Constants**: `ALL_CAPS`
- **Private fields**: prefixed with `_` (e.g. `_buf`, `_size`)

### Parameter passing

- Array parameters that are **read-only** use `const char[]`; those that are
  mutated in-place (without reallocation) use `char[]`.
- Owners (`char[]!`), pointers (`char[]*`), links (`char[]+`), and views
  (`char[]?`) widen implicitly to `char[]` or `const char[]` without
  ownership transfer.
- **String literals** have type `const char[N]&` and widen automatically to
  `const char[]` — they can therefore be passed directly to any `const char[]`
  parameter and used to construct `String` or `StringBuilder` objects.
- **Constness** is applied whenever the parameter is not modified.

### Ownership

- Heap-allocated buffers are held as owners (`T!`).
- Public accessors that expose internal data without transferring ownership
  return a view (`T?`) or pointer (`T*`), never an owner.
- Owning buffer types allocate fresh buffers when copied. `Shared<T>` copies
  instead retain the same object; `Weak<T>` copies retain only its ownership
  metadata.

---

## See Also

- [Module System](../language/basic/modules.md)
- [Libraries — Export and Import](../language/basic/libraries.md)
- [Types — Indirection Types](../language/basic/types.md)
- [Practical guides](../../guides/README.md) — memory and ownership, file
  systems, and date/time workflows.
