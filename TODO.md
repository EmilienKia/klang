## TODO and wish list
### K Language

#### Features to add

- [ ] **Switch to C++23 to benefit from `std::expected`.** The project currently
  uses C++20. Upgrading to C++23 would enable `std::expected<void, std::string>`
  which provides better semantics than `std::optional<std::string>` for
  error-returning functions. Affected functions include
  `check_union_copyable` and `check_union_alternative_copyable` in
  `gen_union_copyability.cpp`, which currently use `std::optional<std::string>`
  with a comment noting the future migration.

- [ ] **Fix drain expression detection in union copyability checks.** The
  compile-time union copyability check (`check_union_copyable` in
  `gen_union_copyability.cpp`) currently rejects drain operations (`#source`)
  because drain expression types are adapted to reference types during
  assignment resolution, making them indistinguishable from lvalue copies via
  `type::is_reference()`. Affected call sites: `gen_operators_assign.cpp`
  (direct union assignment, union inheritance assignment) and
  `gen_variable_definition.cpp` (variable initialization). The AST-based
  approach (`std::dynamic_pointer_cast<drain_expression>`) was attempted but
  the right operand is replaced/wrapped before the check runs. Needs further
  investigation into the `target_scope` adaptation mechanism.

- [ ] **Extend union copyability checks to by-value parameter passing.** When
  a union with non-copyable alternatives is passed by value to a function
  (e.g., `consume(u);`), the copy should be rejected at compile time with a
  clear diagnostic. Currently only assignment and variable initialization
  paths are covered. Needs to be added to function call resolution
  (`gen_expr_invocation.cpp` or `gen_callable.cpp`).

- [ ] **Extend union copyability checks to by-value return statements.** When
  a union with non-copyable alternatives is returned by value from a function
  (e.g., `return u;`), the copy should be rejected at compile time. Currently
  only assignment and variable initialization paths are covered. Needs to be
  added to return statement resolution (`gen_statements.cpp`).

- [ ] **Extend union copyability checks to constructor initialization of
  aggregates containing unions.** When a struct/class containing a union field
  is initialized or copied (e.g., `Wrapper w(u);` or `Wrapper b = a;`), the
  union field copy should be checked at compile time. Currently only direct
  union operations are covered. Needs to be added to struct copy resolution
  (`gen_variable_definition.cpp`, `gen_struct.cpp`).

- [ ] **Extend union copyability checks to array element assignment.** When
  assigning to an array element that is a union (e.g., `arr[i] = u;`), the
  element copy should be checked at compile time. Currently only whole-array
  assignment (`M[2] = M[2];`) is covered. Needs to be added to subscript
  assignment resolution (`gen_operators_assign.cpp`).

- [ ] **Polymorphic ownership for structures.** Explore an owner representation
  carrying both the object address and an address of metadata for the actual
  owned type, without adding implicit metadata to structure objects. At minimum,
  this could permit derived-to-base structure owner conversions while retaining
  the complete allocation and most-derived destructor. Define the semantics,
  representation and compatibility impact, including owner moves, null,
  exceptions, base-subobject adjustment and cross-module/ABI interoperability.
  Until such a feature is designed and implemented, structure owner upcasts
  remain forbidden.

- **Template-qualified type references in non-expression contexts**
  - Ensure support (with the same diagnostics quality) in every context that accepts
    type names and deferred symbol references.

- Add templates advanced features (partial specialization, variadic templates, template template parameters, etc.)
  - [ ] Partial and full template specialization
  - [ ] Template template parameters (`template<template<typename> class C>`)
  - [ ] Variadic template parameters (parameter packs, fold expressions)
  - [ ] `extern template` (explicit instantiation declarations)
  - [ ] Value template parameters in parameterised aliases (`template<int N> alias Buf : byte[N];`)
  - [ ] Concepts / type traits / static_if on template parameters
  - [ ] Standalone template enum declarations
  - [ ] Template constructors (independent of aggregate template)
  - [ ] SFINAE-like overload filtering based on template constraints
  - [ ] Variable templates (`template<typename T> const size : int = ...`)
  - [x] Non-primitive value template arguments (enums, expressions, aggregates, propagation, mangling, KDI roundtrip)
  - export templates (Phase 3+ — separate compilation of template definitions and instantiations)
- Add unions, typed unions (discriminated/tagged unions à la std::variant)
    - [ ] Pattern matching / `match` expression on union alternatives
    - [ ] RTTI-only discriminant optimization (all-class alternatives)
- Add state classes
- Better private visibility support
- Improve log and debug messages
- Add constant values expression computation at compile time, enhance compile-time evaluation capabilities
  - [x] Compile time evaluation of in-line structure initialization
  - [x] Compile time evaluation of in-line array initialization
  - [x] Compile time evaluation of in-line union and enum initialization
  - [ ] Compile time evaluation of in-line complex object initialization
  - [ ] Compile time evaluation of in-line function calls, including constructors
- Add static conditional statements and static compiler value definitions
- Add traits and compile-time type introspection capabilities
- Add support for separate compilation and module interfaces (e.g. `export` keyword, module partitions)
- Add concepts (and template constraints) for more expressive template programming and better error messages
- Add traits (Rust like)
- Exceptions: core support already implemented (`throw`/`try`/`catch`/`finally`/`rethrow`, `throws` clauses with
  checked-exception enforcement, KDI import/export of `throws` clauses, stdlib exception hierarchy, cause
  chaining). Remaining gaps:
    - [ ] `noexcept` conditional expression (`noexcept(expr)`)
    - [ ] Exception handling in static constructors/destructors
    - [ ] Unhandled FatalError diagnostic: when an uncaught FatalError propagates past `main()`, the runtime should print a diagnostic message (exception type, code, optional stack trace) before terminating the process
      Status: the generated C entry point now intercepts every exception reaching it (catch-all landing
      pad, K `Throwable` or foreign) and calls `abort()`, so the process dies with SIGABRT
      (`klang/tests/test-klangc-main-abort.cpp`). Still missing: the diagnostic message itself.
      Tests that assert "the program traps" through `exit_code != 0` (e.g. `test-gen-callable-variance.cpp`,
      null-callable cases) should now be tightened to check for SIGABRT.
    - [x] Abort on uncaught exception inside the JIT: the generated `main` guard calls the handler stored in
      the internal global `__k_main_uncaught_handler` (defaults to `abort()`); `jit::add_module()` replaces it
      with a host callback, so `jit::run_main()` returns `{status, uncaught_exception}` instead of killing the
      host. `klangc --jit-exec` reports the error and re-raises SIGABRT. Remaining: after an uncaught exception
      the JIT finalisation still runs global destructors on a possibly inconsistent state; the host callback
      does not receive any information about the thrown type/code yet (see the diagnostic item above).
    - [ ] Stack not available for debugging after an uncaught-exception abort
      The abort guard uses a catch-all landing pad in the entry point: the unwinder's search phase finds a
      handler there, so phase 2 unwinds (and runs cleanups of) every frame between the `throw` and `main`
      *before* `abort()` is called. The core dump / debugger backtrace then only shows the entry-point
      frame, not the frames that were active at the `throw`. Options to investigate:
        - no handler at all, letting the unwinder fail the search phase so the stack is left intact
          (needs a runtime that calls `abort()` / `std::terminate` itself, see `__cxa_throw`), or install a
          terminate handler that calls `abort()`;
        - keep the catch-all but capture a backtrace (e.g. `backtrace()`/`libunwind`) at `__cxa_throw` time
          and print it from the guard, in line with the "optional stack trace" of the diagnostic above;
        - a `--debug`-only mode that omits the guard.
    - [ ] `catch(...)` catch-all clause (catch any `Throwable`)
- [ ] **Design object validity after a failed constructor or replacement.**
  - [ ] Define and implement compile-time detection of uses of an object whose
        construction or in-place replacement may have failed and whose exception
        was caught. Reject uses of the object and its members until full
        reinitialization, including uses through aliases, references, pointers,
        bases and array elements. Specify control-flow joins, exception paths,
        alias escape and interprocedural behavior without incorrectly treating
        failures before construction begins as a failed replacement.
  - [ ] Design explicit syntax and semantics for fully reinitializing such an
        object, including in a `catch` block. Define when its validity is
        restored, how aliases and subobjects are handled, and cleanup when
        reinitialization itself throws.
- Switch/case expression
- With-block - temporary change 'this' scope for a block of code (e.g. `with (obj) { ... }` to access members directly)
- Add static code decoration and constraint (usage example : units of measurement)
- member reordering optimization
- boolean member bitfield optimization
- [x] Lambda expressions and closures, variable capture, and functional interfaces — **Phase B.1-B.11 done**: 
  Core callable type system, binding (free/static/member/functor/interface), variance checking, KDI 
  round-trip, lambda parsing, capture-free lowering, return-type deduction. **Phases B.12-B.13 done**: 
  Template instantiation support, k::functional stdlib aliases. **Remaining future items** (Phase C+):
  - [x] Déduction du type de retour des fonctions — in the short term this only needs to
        propagate the destination callable context into capture-free lambdas; a broader
        function/lambda return inference pass would collect `return` expressions first and
        resolve the final type afterwards.
  - [x] Lambda return-type inference from callable destination context (capture-free lambdas still need an explicit return type in some paths)
  - [ ] Full capture semantics: reference vs value capture, capture-by-binding-time, mutable/const inference
  - [ ] Dynamic closure allocation and environment storage
  - [ ] Capture-with-escaping warnings/errors (scope lifetime analysis)
  - [ ] Bracket-less lambda syntax (`[]` omission when no captures)
  - [ ] Higher-order composition helpers (`compose`, `andThen`) on callables
  - [ ] Callables in generic bodies (currently unsupported due to fat-pointer size)
  - [ ] Callables as non-type template parameters (value-template instantiation)
  - [ ] Thread-local callable state (for thread factories, event handlers)

#### Current bugs and gaps to fix

Single global list for language, compiler and library bugs. Priority combines
impact and likelihood: P1 is the highest, P0 is nice-to-have.

Related clusters (navigation only; priorities are set by the sections below):

- **Assignment, copy and ownership:** [memberwise double destroy](#bug-memberwise-double-destroy),
  [shallow generated assignment](#bug-assign-shallow-copy), [implicit struct assignment](#bug-implicit-struct-assign),
  [struct/class assignment](#bug-struct-class-assign), [deleted copy](#bug-deleted-copy),
  [union copy/drain](#bug-union-ownership), [union-array copy](#bug-union-array-copy),
  [union-array constness](#bug-union-array-const), [sized-array assignment](#bug-sized-array-assign),
  [prvalue extra copy](#bug-prvalue-copy), [owner fields](#bug-owner-fields),
  [default owner initializers](#bug-default-owner-init), [interior owner address](#bug-interior-owner-free).
- **Array initialization and cleanup:** [heap array prefix](#bug-heap-array-prefix),
  [heap struct-array owners](#bug-heap-array-owner-init), [class temporary arrays](#bug-temp-class-array),
  [uniform pointer-like arrays](#bug-uniform-array-pointers),
  [designated pointer-like members](#bug-designated-pointers), [exceptional cleanup](#bug-exceptional-cleanup).
- **Generic/template constraints and imports:** [erased forwarding](#bug-generic-forwarding),
  [unresolved base bounds](#bug-template-bounds), [generics group](#bug-generics),
  [call-site limitations](#bug-generic-call-sites), [validator scope](#bug-validator-scope),
  [statement walkers](#bug-statement-walkers), [redirect names](#bug-redirect-names),
  [dependent constructors](#bug-dependent-ctor), [`Expected` factories](#bug-expected-factories),
  [nested descriptors](#bug-nested-descriptors), [private helper templates](#bug-kdi-private-helpers),
  [imported RTTI base](#bug-imported-rtti-base), [imported interface upcast](#bug-imported-owner-upcast),
  [private FFI dependencies](#bug-private-ffi-deps), [imported friends](#bug-imported-friend).
- **Exception contracts and cleanup:** [implicit destruction](#bug-implicit-dtor-throws),
  [constructor contracts](#bug-ctor-contracts), [typedef in `throws`](#bug-typedef-throws),
  [displaced exceptions](#bug-displaced-exceptions), [catch metadata](#bug-catch-metadata),
  [foreach unwinding](#bug-foreach-unwind), [throwing destructors](#bug-throwing-dtors),
  [exceptional cleanup](#bug-exceptional-cleanup), [heap array prefix](#bug-heap-array-prefix).
- **Constructor and destructor behavior/order:** [cleared base vptr](#bug-abstract-base-vptr),
  [member initializer order](#bug-ctor-init-order), [member destructor order](#bug-dtor-order),
  [default owner initializers](#bug-default-owner-init).
- **Construction, casts and ABI:** [constructor dispatch](#bug-abstract-base-vptr),
  [layout-aware casts/upcasts](#bug-layout-aware-casts),
  [C2 construction-context ABI](#bug-c2-context-abi).
- **Vector:** [membership](#bug-vector-contains), [self-assignment](#bug-vector-self-assign).

##### P1

- [x] **Investigate mixed-width arithmetic narrowing a wider right operand.**
      Fixed: arithmetic and integer bitwise operators now promote to the wider
      operand type, so `1u + 0x100000001ul` retains the upper bits.

- [x] **Investigate constant comparisons involving high-bit unsigned values.**
      Fixed: constant folding now reads enum values with the signedness of their
      underlying type, wraps constant enum casts like the runtime, converts
      integers to floating point without sign loss or double rounding, and applies
      runtime operand conversions to comparisons in template value arguments.
      `<=>` also widens a narrower unsigned left operand like the other
      comparisons.

- [ ] <a id="bug-memberwise-double-destroy"></a>**Confirmed: failed generated memberwise assignment destroys its target twice.**
      Deferred separately from the RTTI invocation prerequisites. The generated
      `__operator_aS_` body in `gen_function.cpp` destroys its target, zeroes it,
      then invokes its generated memberwise copy constructor. If that copy
      throws, it unwinds its completed prefix, but the caller still considers
      the whole target live and destroys it again at scope exit.
      Reproducer: a `Holder : Stem` with `Stem.root : Part` and three `Part`
      members. Default construction increments `live`; `Part(const Part&)`
      increments `attempts`, throws code 931 for source id 3 before incrementing
      `live`, and otherwise completes. Destruction decrements `live` and
      increments `drops`. Construct source ids 1..4 and target ids 5..8, catch
      `target = source`, then leave their scope. Observed at the catch:
      code 931, attempts 3, drops 6, live 4. Observed after scope exit:
      attempts 3, drops 14, live -4, demonstrating four extra destructions.
      A scalar-only `Part` assignment control invokes no copy constructor
      (attempts 0, drops 2, live 0); it does not reproduce this failure.
      Ordinary structs have no persistent per-object liveness state. The
      named-result constructed-flag guard in `emit_value_copy_or_move` does
      not protect arbitrary assignment destinations. A locals-only fix is
      insufficient for fields, array elements, reference aliases and globals.
      A complete repair needs an explicit choice between staged replacement
      and persistent liveness tracking. Preserve the current documented
      destroy-then-copy order until that separate change is approved.
      The opt-in `Failed generated memberwise assignment destroys every part
      exactly once` regression in `klang/tests/test-gen-exceptions.cpp`
      covers every copy-failure position for locals, fields, array elements,
      references and owner-held targets, with and without optimization. The
      opt-in `Throwing destination destruction does not repeat generated
      assignment cleanup` regression covers a throwing old-value destructor.
      In-object tracking changes aggregate ABI;
      staging changes destruction order and may invalidate self-references.
      A possible order-preserving design is persistent per-object lifetime state:
      distinguish live, destruction-in-progress and dead states; on a failed
      replacement, later cleanup must not destroy the dead target again. Define
      and enforce which operations are permitted on a dead object and how it can
      be reinitialized. Cover exceptions from both old-value destruction and copy
      construction, including cleanup of any successfully constructed prefix.
      An embedded-state implementation must decide which aggregates need state
      before LLVM layout is fixed: destructors can be synthesized later for
      instantiated types. Imported layouts must carry compatible metadata even
      when their destructors are private.
      State and destruction dispatch must work through aliases, fields, arrays,
      globals, owners, base subobjects and virtual inheritance, including imported
      types. An in-object state changes layout and ABI: synchronize KDI metadata
      and rebuild producers and consumers. A side table avoids an embedded field
      but needs safe handling of address reuse, relocation, nested subobjects and
      shared-library boundaries. Staging a copy before destroying the old value
      instead changes observable order and needs a safe relocation mechanism for
      self-referential objects. Test successful and failing assignment, repeated
      cleanup and reinitialization across these storage and inheritance cases.

- [x] <a id="bug-assign-shallow-copy"></a>**Fixed: generated assignment shallow-copies user-copy types.**
      `emit_copy_assignment_operator` in `gen_function.cpp` reconstructs
      generated memberwise-copy types, but its other branch uses `memcpy`,
      including aggregates with a user-written copy constructor. The scalar
      `Part` control above confirms that assignment skips that constructor.
      Reproduce ownership consequences separately with a user-copy type
      containing an owner: check whether assignment aliases its resource and
      later releases it twice. That ownership failure is not runtime-confirmed.

- [x] **Fixed: Reject unparsed top-level input.** `parser::parse_declarations()` stops
      when no declaration matches and `parser::parse_unit()` returns without
      requiring end-of-file. For example, an annotated function named with the
      reserved keyword `alias` followed by a valid `struct` can compile while
      silently omitting that function and every following declaration. See
      `klang/src/parse/parser_declarations.cpp` and the full-parse loop in
      `klang/src/compiler.cpp`; diagnose the first unconsumed token.

- [x] <a id="bug-default-owner-init"></a>**Preserve default owner member initializers.** A member declaration
      such as `owned: Resource! = new Resource();` in a class with a user
      constructor now assigns the cloned initializer to `this.owned` instead of
      emitting it as a discarded expression. Explicit constructor member
      initializers continue to override the declaration default.
      Fixed in `klang/src/gen/gen_constructor.cpp`, with JIT regression coverage
      in `klang/tests/test-gen-owner.cpp`.

- [x] <a id="bug-deleted-copy"></a>**Deleted aggregate copy operations lose diagnostics or enforcement.**
      While checking the FFI wrapping how-to, a wrapper declared as
      `public final class Counter` with a module-level opaque handle and
      `Counter(other : const Counter&) -> delete;`
      plus `operator =(const other : Counter&) -> delete;` did not reject
      assignment in an imported consumer. Build the tutorial's wrapper
      with `Counter` changed from a struct to that class, then compile
      `module copyprobe; import toy; main() : int { a : toy::Counter;
      b : toy::Counter; b = a; return 0; }` against its KDI and binary.
      Compilation succeeds despite the deleted assignment; do not run this
      owning-handle probe because copying the pointer could double-free it.
      With the tutorial's actual `public struct Counter`, local assignment
      correctly reports `00C1F` (deleted operator), but the imported assignment
      instead fails to link an undefined
      `_KFMN3toy7CounteraSEKR_KN3toy7CounterE`.
      The construction variant `b : toy::Counter(a);` is rejected for both
      classes and structs, locally and after import, with
      internal diagnostic `0F031`, "LLVM declaration not found for copy
      constructor ... the declaration pass must register every emitted
      constructor", rather than a deleted-constructor diagnostic.
      Copy-initialization `b : toy::Counter = a;` has the same diagnostic.
      Add class/struct deleted-operation and import regressions before fixing
      this; the existing class copy tests are in
      `klang/tests/test-gen-class-basic.cpp` and struct deleted-assignment
      tests in `klang/tests/test-gen-assign-operator.cpp`.
      Fixed by commit `66cb9afc Enforce selected deleted copy and assignment operations`,
      with local and imported class/struct regressions in
      `klang/tests/test-gen-resolution.cpp`,
      `klang/tests/test-gen-assign-operator.cpp`,
      `klang/tests/test-import-core.cpp`, and
      `klang/tests/test-import-templates.cpp`.
      The FFI how-to's struct wrapper rejects the copy probes, and its normal
      shared/object/archive consumers and cleanup/error cases pass. It notes
      the diagnostic limitation, so these pre-existing compiler issues do
      not block the documentation.

- [x] <a id="bug-union-ownership"></a>**Preserve ownership when copying unions and draining values.**
      Direct deleted-copy checks, drain-to-value conversion, and selected
      union and scalar-wrapper lifecycle paths have fixes and focused passing
      regressions. Complete discriminant-aware construction, copy, assignment
      and destruction without rejecting copies of active copyable alternatives.
      Preserve exactly-once cleanup, self-assignment, checked exceptions, and
      inactive state after a failed transition.

      Focused regressions pass for recursive first-nested-union dispatch and
      owner extraction through value casts and argument adaptation.

      - [x] Cross-alternative assignment stages same-union sources before
        destructive replacement, and mutable direct writes activate the selected
        struct/class alternative without changing read or soft-fail access.
        Regressions: `klang/tests/test-gen-union.cpp`
        (`Cross-alternative union assignment stages the source before replacement
        cleanup`).

      Step 1 done (default state of a resource-bearing first alternative):
      - [x] A third live state, "default, escaped" (live flag 2), is set by any
        mutable access to alternative 0 when it is a struct, class or sized array
        with owner leaves (`union_first_alternative_tracks_default`,
        `activate_default_union_alternative`).
      - [x] Cleanup releases the leaf owners field by field without running the
        never-executed constructor or destructor (null vptr safe); copy of a
        dtor-less/ctor-less escaped aggregate is by value only when every leaf
        is empty, otherwise UCOP; user copy constructors go through the live
        path; assignment of the first alternative releases then copy-constructs.
      - [x] Permanent regressions in `klang/tests/test-gen-union.cpp`
        (reference escape, direct access, class first alternative, nested
        owner structs, wrapper copy, trivial first alternative, owner array).
      - [x] Cross-alternative sized-array assignment stages a union-aliased
        source before destination cleanup, preventing replacement from destroying
        the source array. Regression:
        `klang/tests/test-gen-union.cpp`
        (`Cross-alternative union array assignment stages the source array`).
      - [x] Step 2: imported and private layout-only unions. The importer
        (`kdi_importer.cpp` `parse_union_layout`, `validate_union_layout`,
        `materialise_union`) fails closed on missing, malformed, legacy or
        undersized layouts. Layout-only private unions need no metadata: the
        exported compiler-generated destructor of the owning aggregate cleans
        them up, and copies of imported aggregates with a compiler-generated
        destructor are rejected (`aggregate_type_has_resource_field`).
        Regressions: `test-import-core.cpp` (layout guard) and
        `test-gen-union.cpp` (imported private-union holder).
      - [x] Imported aggregate as the FIRST alternative of a consumer union.
        Opaque imported layouts are not guessed or bytewise copied. Untouched
        default storage remains copyable, while mutable/occupied opaque storage
        fails closed with UCOP instead of running an unsafe destructor or
        copying hidden resources. Legacy layouts and opaque private blocks are
        conservatively diagnosed. Regression:
        `klang/tests/test-gen-union.cpp`
        (`Union copy fails closed for a modified opaque imported default
        alternative`).
      - [x] An imported aggregate whose hidden resources are not covered by a
        compiler-generated destructor (user-written destructor, private owner,
        no exported copy constructor) is no longer bytewise copied: KDI carries
        optional lifecycle metadata (`has_resource_ownership`, `copy_policy`,
        `zero_state_kind`), and legacy descriptors with opaque private storage
        are treated as unknown. Regressions: `test-import-member-constructor.cpp`
        (`imported aggregate lifecycle metadata forbids bytewise copies of hidden
        resources`) and the libkdi `[lifecycle]` codec tests.
        `zero_state_kind` is not yet consumed by union codegen.

      - [x] Arrays nested in a default first alternative are resource leaves
        walked over their declared extent (release and by-value copy check);
        drains clear the transferred payload's owned slots recursively; a
        modified opaque imported first alternative fails closed with `UCOP`.
        Regressions: `test-gen-union.cpp` (`Nested sized arrays in a default
        first alternative ...`, `Union drain recursively clears ...`,
        `Union copy fails closed for a modified opaque imported default
        alternative`).

      - [x] Nested, inherited and virtual/imported layouts are handled without
        unsafe guesses. Nested arrays and owning callable fields are profiled and
        recursively released or rejected on copy as appropriate; virtual bases,
        inner aggregates and opaque imported aggregates fail closed rather than
        being traversed through speculative offsets. Escaped owner-element arrays
        stage and clear their slots before cleanup, and array cleanup protects
        remaining elements under unwind.
      - [x] Destination reentrancy and reactivation use staged resources:
        cleanup disarms the union, clears every staged slot, cleans remaining
        elements, and redispatches until no alternative remains active.
        Reactivated alternatives are not overwritten without cleanup, and
        throwing transitions leave the union inactive. Stale source aliases are
        recursively disarmed after transfer.
        Regression: `klang/tests/test-gen-union.cpp`
        (`Escaped default union cleanup clears staged slots and reactivated
        alternatives`).

      Private/imported opaque layouts, inherited fields, nested resource-bearing
      aggregates, arrays, callable owners, alternatives without a parent
      destructor and stale aliases have dedicated proven handling or fail closed
      when their layout cannot be inspected safely. Nested and multiple-union
      wrappers, inherited alternatives, const-qualified fields, arrays,
      temporaries and imported wrappers with private layouts are covered without
      raw-copying an unconstructed aggregate that may contain indirectly
      initialized owned state.

- [ ] <a id="bug-vector-contains"></a>**Vector membership always returns false.**
      `Vector<T>::contains` in `libk/libk/src/vector.k` unconditionally returns
      `false`. For example, `a: int[1] = {7}; values: Vector<int> =
      Vector<int>(a); values.contains(7)` should be true but is false. This was
      found during crypto capability discovery, which explicitly checks values
      instead.

      A straightforward indexed scan using `_slot.get(i) == value` is not yet a
      safe fix: template aggregate members are instantiated with the aggregate,
      and existing vectors include element types without equality. An isolated
      `libk_stdlib` compilation with that scan failed with error `00914` for
      `Vector<CValue>`, even though membership was not requested. K currently
      has neither comparison-capability traits nor template specialization.

      The fix must compare live elements in index order using their `==`
      semantics and short-circuit on a match, including through
      `Collection<T>&`, without breaking vectors of non-comparable elements.
      Design and implement a way to select the comparison only when available;
      an explicit unsupported-operation error for membership on non-comparable
      elements is a possible fallback, not an implemented behavior. Specify
      and document that behavior, including interface calls and imported
      template instantiations.

      Add sequential-collection regressions for empty, present, absent,
      duplicate and removed values, custom equality and short-circuiting,
      interface dispatch, and continued use of vectors with non-comparable
      elements. Cover the selected unsupported-membership behavior and
      cross-module instantiation as well.

- [x] <a id="bug-interior-owner-free"></a>**Native non-vtable struct-base owners release an interior allocation address.**
      A derived-struct owner could previously be converted to a base-struct owner,
      causing an invalid free for a secondary base and skipping the derived
      destructor even for a zero-offset base. The language and compiler now reject
      these ownership conversions, including explicit casts, while preserving
      non-owning base borrows and class/interface owner conversions. No implicit
      structure lifecycle metadata is introduced.
      Regressions: `klang/tests/test-gen-owner.cpp` and
      `klang/tests/test-import-core.cpp`.

- [x] <a id="bug-abstract-base-vptr"></a>**Constructor dispatch in mismatched shared diamonds.**
      Fixed on branch `bugfix/constructor-dispatch-mismatched-diamonds`. C2 constructors
      receive a trailing construction-context pointer. The declaration pass builds a
      per-containing-layout context graph with primary and secondary tables; the
      implementation pass fills those tables with final-DataLayout thunks. C1, nested
      base initializers and generated copy paths propagate the appropriate child context.
      Imported layouts are described from KDI metadata, and null or partial contexts are
      guarded before any array access. Required physical adjustments with unknown offsets
      are compilation diagnostics rather than silent zero/ancestor offsets.
      Regressions cover local, nested, abstract/secondary-base and cross-module dispatch.
      The remaining cast/upcast and cross-artifact ABI gaps are tracked separately in
      [layout-aware casts/upcasts](#bug-layout-aware-casts) and
      [C2 construction-context ABI](#bug-c2-context-abi).

- [ ] <a id="bug-layout-aware-casts"></a>**Runtime casts/upcasts to a shared virtual base use complete-object offsets in mismatched containing layouts.**
      This is separate from the constructor-dispatch fix above. In a mismatched shared
      diamond, a class `B` can be a base subobject of another class/layout while the
      shared virtual base is at a different address from the one in a complete `B`
      object. A runtime cast from `B`'s primary or interface view to that shared base
      can therefore use the complete-`B` cast-map/upcast offset and return a wrong
      address even though C2 constructor dispatch now installs the right vtables.

      `klang/src/gen/gen_class.cpp` emits each class/interface cast map as constant
      `{type_info, offset, vtable}` entries. Its non-virtual and virtual-base offsets
      are computed from the class's own LLVM layout. `libk/libk/src/rtti.c`
      (`__k_dynamic_cast_adjust`) returns `object - source.offset + target.offset`;
      those offsets are only valid for the layout that produced the map. The static
      upcast paths in `klang/src/gen/gen_expr_cast.cpp` also walk `__base_...`,
      `__vbptr_...` and `__vbase_...` fields and have a final "return as-is" fallback.
      These paths must be audited for the actual containing layout, not just the
      static class layout. Direct synthetic-field lookups in
      `klang/src/gen/gen_expressions.cpp`, `klang/src/gen/gen_callable_compat.cpp`,
      `klang/src/model/tools/kdi_exporter.cpp`, and `klang/src/model/context.cpp`
      are related audit points; the cast-map/upcast symptom is the confirmed gap,
      not a claim that every one of those lookups is broken.

      A single map keyed only by `B` cannot describe every containing layout. The
      design must either key maps by containing layout/source vtable or derive the
      adjustment from live links and path metadata at runtime. Required future
      behavior: use the live virtual-base link (`__vbptr_...`) when present, compute
      embedded offsets with the final `DataLayout` of the actual containing layout,
      and handle nested/transitive paths without using a dead embedded
      `__vbase_...` copy. Imported bases must use their authoritative KDI layout.
      An unknown static adjustment must be a compilation diagnostic; an ambiguous
      runtime cast must produce the established failure result rather than guessing
      zero or returning the source pointer. Preserve RTTI identity plus source-vtable
      matching, duplicate-subobject handling, null propagation, and non-null cast
      failure semantics.

      Regressions: add local and imported mismatched-diamond cases that cast from a
      `B` primary view and from a secondary/interface view to the shared virtual
      base, then use the result and, where the subobject is unambiguous, cast back or
      downcast. Cover nested containing layouts and imported/template bases as well
      as null and failed casts. Existing constructor regressions in
      `klang/tests/test-gen-virtual-inheritance.cpp` and
      `klang/tests/test-import-templates.cpp` do not by themselves prove cast addresses.

- [ ] <a id="bug-c2-context-abi"></a>**C2 prototypes and construction-context records have no enforceable cross-artifact ABI compatibility check.**
      C2 constructors are the base-object variant and, unlike D2, receive a trailing
      `ptr` construction-context argument. The C2 mangled name includes that pointer
      (`klang/src/model/mangler.cpp`), but ELF linking does not validate function
      signatures. KDI currently stores `mangled_name_c2` while `llvm_def` describes
      only C1 (`libkdi/src/kdi_aggregates.hpp` and
      `klang/src/model/tools/kdi_exporter.cpp`). Consequently a consumer has no
      exported C2 prototype to compare with the provider's actual function. The
      specifications' instruction to derive C2 from `llvm_def` plus a trailing
      pointer is only a local convention; it does not prove that the provider
      exported that prototype.

      `ensure_base_object_function` in `klang/src/gen/gen_helpers.hpp` constructs the
      expected C2 type locally as the C1 parameter list plus a trailing `ptr`. It
      type-checks an already-existing module symbol, but when it creates a new external
      declaration there is no independent provider-prototype validation. A stale or
      incompatible provider can therefore link under the same C2 symbol and be called
      with an incompatible argument list.

      The current `__k.construction_vtable_set` record in
      `klang/src/gen/gen_construction_vtables.cpp` has four pointer fields (primary
      table, secondary-table array, direct-base child array, virtual-base child array)
      followed by three `i64` counts for the three arrays. It has no version, magic,
      or layout identifier. Null/array/index guards in `load_context_entry` and the
      checked vptr stores are memory-safety/fallback guards, not ABI version checks;
      an older or differently laid-out non-null record can be interpreted as the
      current record. The KDI specifications (`doc/spec/kdi/kdi-cbor-schema.md` and
      `doc/spec/kdi/kdi-schema-abstract.md`) only document that artifacts exchanging
      non-null contexts must be rebuilt with a matching compiler ABI; schema version
      `0.1` does not enforce that requirement.

      Required future behavior: define and enforce an explicit C2/context ABI
      contract. Export the C2 prototype (or equivalent structured signature metadata)
      and a context ABI version/magic (and any needed layout identifier) through KDI
      and the generated artifacts; validate the provider symbol, prototype, and context
      version before a non-null context is used. Missing or incompatible metadata must
      produce a clear compilation diagnostic rather than silently selecting the legacy
      fallback. Empty C2 entries already have meanings such as deleted or unavailable;
      new compatibility metadata must distinguish those cases from an old producer
      that simply lacks the metadata. If metadata is added, update the libkdi DTO and
      both JSON/CBOR codecs with parity tests, including the importer/converter path,
      and update both KDI specifications. Keep schema version `0.1` until the
      project's stabilization policy changes.

      Preserve the existing compatibility contract while designing this: complete
      objects of imported classes do not require C2/D2, null contexts retain the
      documented legacy fallback for legacy callers, and base-role construction with
      missing C2 entries must still produce the expected rebuilt-provider diagnostic
      unless that contract is deliberately changed.

      Regressions: cover matching producer/consumer artifacts, an old KDI without C2
      prototype/context metadata, an incompatible C2 signature, and a stale non-null
      context record. Verify explicit diagnostics for invalid mixed artifacts, while
      complete-object-only imports and documented null-context cases retain their
      behavior. Include JSON/CBOR round trips and cross-module/template construction
      tests; the current constructor tests do not establish mixed-artifact safety.

- [ ] <a id="bug-implicit-struct-assign"></a>**Implicit struct assignment bypasses resource lifetime operations.**
      `klang/src/gen/gen_struct.cpp` generates implicit assignment.
      `implementation_generator::emit_copy_assignment_operator()` in
      `klang/src/gen/gen_function.cpp` now destroys and copy-constructs when the
      copy constructor is a generated memberwise copy, but types with a
      user-written copy constructor (scalar union wrappers aside) are still
      copied with bare memcpy, without releasing the destination's previous
      contents or invoking that constructor. Source-inspection finding; this
      repro has not been run.
      Expected result: `0`; inferred result: `9` (`a.strong == 1`,
      `b.strong == -1`). Explicit user-defined assignment is unaffected.
      ```k
      module ordinary_assignment_repro;
      struct Resource { strong : int = 0; }
      struct Handle {
          r : Resource*;
          Handle(x : Resource&) : r(&x) { ++r->strong; }
          Handle(x : Handle&) : r(x.r) { ++r->strong; }
          ~Handle() { --r->strong; }
      }
      test() : int {
          a : Resource;
          b : Resource;
          { x : Handle(a); y : Handle(b); x = y; }
          return a.strong * 10 + b.strong;
      }
      ```

- [ ] **HashMap<String,String> heap corruption — pre-existing EnvironmentMap workaround.**
  `libk/libk/src/application.k` documents corruption while constructing or
  populating `HashMapNode<K,V>` / `MapEntry<K,V>` when both template arguments
  are the same class type, such as `String`. Its EnvironmentMap instead uses
  two parallel `Vector<String>` buffers and linear lookup. Bounded reproduction:
  construct and populate `HashMap<String,String>` with several distinct keys,
  retaining allocator stderr and the first failure stack. The source records
  glibc invalid-allocation/free diagnostics, but this docs task neither
  reproduced nor repaired the map. Application lifecycle acceptance does not
  establish a HashMap fix.

##### P2

- [x] **Fixed: Ungetting after end of input rewinds a real token.** `lexer::get()`
      (`klang/src/lex/lexer.cpp`) did not advance at EOF, but the parser's usual
      `get()` then `unget()` pattern still stepped back one token. Fixed by tracking
      whether the last `get()` consumed a real token (`_last_get_consumed` flag):
      `get()` sets it `true` when returning a token and `false` at EOF; `unget()`
      is a no-op when the flag is `false`. `seek()` intentionally does not reset
      the flag, preserving the `lex_holder::rollback()` + `unget()` pattern used
      by the parser (e.g. `const` lambda parsing).

- [x] **Template value argument arithmetic is untyped.**
      Fixed: template value argument arithmetic now applies runtime promotion
      and preserves the resulting type.

- [x] **Investigate high-bit unsigned constant remainder evaluation.**
      Fixed: unsigned remainder folding preserves unsigned 64-bit values.
      Both constant and runtime `0xa5a5a5a5a5a5a5a5ul % 1000ul` yield `45ul`.

- [ ] <a id="bug-statement-walkers"></a>**Template instantiator statement walkers skip some statement kinds.**
      `template_instantiator::clone_statement` has no `foreach_statement` case and
      silently returns `nullptr` for any statement kind it does not know, and
      `expand_pack_in_statement` does not descend into `try`/`foreach` bodies.
      Found while adding `switch` support; a template body with a `foreach` loop
      should be used to reproduce.

- [x] <a id="bug-union-array-copy"></a>**FIXED: Union copyability now enforced at compile time across all copy paths.**
      An array assignment copies a pointer-bearing struct payload bytewise when
      its union has only primitive/struct alternatives, but throws
      `k::FatalError(0x55434f50)` (UCOP) at runtime if an unused sized-array
      alternative is added. Both behaviors were wrong: copying a union that has
      any non-copyable alternative must be rejected at **compile time** with a
      clear diagnostic, regardless of whether the offending alternative is
      actually used at runtime.

      **Copyability rules for union alternatives** (now enforced consistently
      across all copy paths — bytewise, per-payload, array element-wise):

      | Alternative type | Copyable? | Mechanism |
      |---|---|---|
      | Primitives (`int`, `long`, `bool`, …) | ✅ | Value copy |
      | Trivially copyable structs | ✅ | Bytewise `memcpy` |
      | Aggregates (struct/class) with explicit or annotation-generated copy ctor (`T(const T&)`, `-> default`, `@CopyConstructor`) and accessible | ✅ | Call copy ctor |
      | Addressors (`T*`, `T+`, `T?`) | ✅ | Copy address value |
      | Owners (`T!`) | ✅ | Ownership transfer (move) |
      | Aggregates without copy ctor (not trivially copyable) | ❌ | — |
      | Aggregates with deleted copy ctor (`-> delete`) | ❌ | — |
      | Aggregates with inaccessible copy ctor | ❌ | — |

      **Fixed reproduction:**
      ```k
      g : int = 0;
      struct Pt {
          public x : int;
          public y : long;
          public r : int*;
          Pt() : x(0), y(0L), r(&g) {}
          Pt(a : int, b : long) : x(a), y(b), r(&g) {}
          // No copy constructor, not trivially copyable → NOT copyable
      }
      union M { n : int; p : Pt; a : int[2]; }
      make() : M[2] {
          result : M[2];
          result[0].n = 7;
          result[1].p = Pt(6, 60L);
          return result;
      }
      main() : int { result : M[2]; result = make(); return 0; }
      ```
      Now produces: **compile-time error** at `result = make()` because alternative
      `p : Pt` is not copyable. Adding `Pt(other : const Pt&)` makes it pass.

      **Implementation:** Added `union_copyability_issue()` and
      `union_alternative_copyability_issue()` in `gen_helpers.hpp`. Applied
      checks to:
      - Array assignments (`gen_operators_assign.cpp`)
      - Direct union assignments (`gen_operators_assign.cpp`)
      - Union inheritance assignments (`gen_operators_assign.cpp`)
      - Variable initialization from union lvalues (`gen_variable_definition.cpp`)

      **Key design decisions:**
      - Alternative 0 (default state) is excluded from the static check,
        matching the existing spec — it is checked at runtime instead.
      - All copy constructors are checked for deletion (not just the first
        one returned by `get_copy_constructor()`).
      - `aggregate_type_has_resource_field` takes precedence over trivial
        copyability for structs, matching existing variable init behavior.

- [ ] <a id="bug-foreach-unwind"></a>**Investigate foreach cleanup during exception unwinding.** Static review
      found that `visit_foreach_statement` in `klang/src/gen/gen_statements.cpp`
      registers the iterator and loop variable on `_cleanup_vars_stack`, but
      not on `_cleanup_lpad_stack`. Check a foreach with destructible values
      when an inner `try/finally` throws to an outer catch: the unwind route may
      skip their destructors. Cover iterator construction, `next()`, and
      normal, break, continue, and exceptional exits.

- [ ] <a id="bug-throwing-dtors"></a>**Investigate throwing destructors during cleanup.** `visit_block` in
      `klang/src/gen/gen_statements.cpp` removes its cleanup landing context
      before emitting local destructors. If the last of two local destructors
      throws during an unwind, earlier locals may be skipped. Define whether
      the new exception replaces the pending exception or terminates, then
      test and preserve exactly-once cleanup for locals, members, and arrays.

- [ ] **Verify constructor throw inside top-level try/finally.**
      The fixture below hung until the 120-second timeout for `test(2)`.
      Commit `0e4d69ad` changed the try/finally landing pad, and a struct
      regression covers constructor member cleanup, but this exact class and
      virtual-dispatch reproducer has not been rerun. Verify propagation,
      local and member destruction, and whole-object destructor behavior before
      considering the issue fully fixed.
      ```k
      module constructor_return_cleanup;
      order : int = 0;
      wholeDrops : int = 0;
      struct Guard {
          id : int;
          Guard(value : int) : id(value) {}
          ~Guard() { order = order * 10 + id; }
      }
      class Base { value() : int { return 0; } }
      class Derived : public Base {
          member : Guard;
          Derived(mode : int) : member(1) {
              local : Guard(2);
              try {
                  if (mode == 0) return;
                  if (mode == 2) throw Exception(923);
              } finally { order = order * 10 + 3; }
          }
          override value() : int { return 42; }
          ~Derived() { ++wholeDrops; }
      }
      test(mode : int) : int {
          order = 0; wholeDrops = 0;
          result : int = 0;
          try {
              value : Derived(mode);
              base : Base& = value;
              result = base.value();
          } catch (e : Throwable&) { result = e.getCode(); }
          if (mode == 2)
              return result == 923 && order == 321 && wholeDrops == 0 ? 1 : 0;
          return result == 42 && order == 321 && wholeDrops == 1 ? 1 : 0;
      }
      ```

- [ ] **Observer upcasts can remove pointee const on existing unwrapped conversion paths.**
      Source inspection of `compute_cast_weight()` in
      `klang/src/gen/resolvers_type_ref.cpp` and `adapt_from_pointer()` in
      `klang/src/gen/gen_adapt_type.cpp` shows that the same-pointee branch
      rejects const removal, but the subsequent Derived-to-Base upcast branch
      strips pointee qualifiers before checking inheritance and does not repeat
      that rejection. A future focused regression should reject:
      ```k
      module k;
      struct Base {}
      struct Derived : public Base {}
      write(value: Base*) {}
      inspect(value: const Derived*) {
          write(value);
      }
      ```
      Runtime reproduction of this separate source-inspected issue is pending.
      Audit the matching link/view upcast paths and preserve valid const-adding
      upcasts and null/base-subobject adjustment. The const stored-observer fix
      explicitly rejects const removal on its newly supported frozen-slot
      paths; correcting existing unwrapped conversions is separate work.

- [ ] <a id="bug-owner-fields"></a>**Struct with owner fields and no destructor never releases them.**
      A `struct Pair { a: Resource!; b: Resource!; }` without a user destructor
      leaks its owner fields when a local goes out of scope, outside unions
      (inside a union alternative the field-wise release now applies). Repro:
      declare such a struct, assign `new Resource()` to a field in a block and
      count `Resource` destructor calls at the end of the block: 0 drops.
      Needs an owner decision on generating an implicit field-wise release.

- [ ] <a id="bug-imported-rtti-base"></a>**Imported container instantiations can retain an unresolved RTTI receiver base.**
      Reproduced on unchanged `859fb06`, independently of intrinsic-template
      recipe reconstruction, by the existing regression in
      `klang/tests/test-import-templates.cpp`:
      ```bash
      ./cmake-build-debug/klang/klang-tests-import-templates \
          'cross-module template*empty ListMap*nested returns*' \
          --reporter console --success
      ```
      Compiling `listmap_lexical_consumer.k` fails with fatal `0F001`:
      `Unresolved RTTI receiver base [aggregate=::k::Map__int__int,
      base=Sequence<Entry<int,int>>]`. Investigate receiver-base completion
      for imported concrete templates before emitting native RTTI metadata.
      This is distinct from the already repaired nested return-identity issue.
      Keep this regression enabled; do not hide the unresolved base with
      incomplete metadata. Revisit during imported-template RTTI integration.

- [ ] <a id="bug-vector-self-assign"></a>**Vector copy self-assignment clears the source before copying.**
      Source review of `libk/libk/src/vector.k`, `operator=(const Vector<T>&)`,
      shows that it calls `clear()` before reading `other.size()` without
      checking whether `other` is the same vector. Reproduce with
      `a : int[1] = {7}; values : Vector<int> = Vector<int>(a); values = values;`:
      the expected size is one, but the implementation leaves the vector empty.
      Runtime reproduction is deferred. The new FFI signature and call-builder
      assignment operators guard self-assignment, so this existing defect does
      not block runtime FFI. Add a sequential-collection regression before
      fixing the general Vector assignment operator.

- [ ] <a id="bug-heap-array-prefix"></a>**Heap array construction does not unwind a partially constructed prefix.**
      The static/dynamic `new` array constructor loops in
      `implementation_generator::visit_new_expression()`
      (`klang/src/gen/gen_expr_memory.cpp`) do not record and clean a
      successfully constructed prefix or free the allocation when an element
      constructor throws. Add isolated constructor/destructor-count regressions.
      Source finding, not runtime-validated. Default construction of omitted and
      trailing slots in non-`new` array initializers is already fixed.

- [ ] <a id="bug-heap-array-owner-init"></a>**Owner initialization rejects constructor-initialized heap struct arrays.**
      Eight existing positive cases in `klang/tests/test-gen-uniform-array-init.cpp`
      and `klang/tests/test-gen-new-array.cpp` fail with `00D17` during Pass D,
      before code generation. Examples are `pts : Point[2]! = new Point(5,6)[2];`
      and `arr : Item[3]! = new Item[3]{Item(10),Item(20),Item(30)};`.
      Reproduce with `cmake-build-debug/klang/klang-tests-gen-arrays
      "*Uniform array heap static*" --success`, or the existing `new struct array`
      cases covering constructors, inferred sizes, empty slots, reverse
      destruction and scope cleanup. The rejection was traced to the owned-type
      check in `type_reference_resolver::validate_owner_variable()`,
      `klang/src/gen/gen_variable_definition.cpp`, after a change adjusting base
      subobjects in owner initializers (current history: `f7a8ec74`; the
      originally cited hashes `05252c1` and `ac7a81c` do not resolve).
      All eight failures reproduced after a coherent clean-HEAD compiler/stdlib
      rebuild when recorded; they are independent of RTTI struct-result handling
      and full-expression temporary-unwind cleanup. Not re-run since. Preserve
      the intended base-subobject adjustment when repairing array adaptation.
      This differs from the [heap array construction-prefix issue](#bug-heap-array-prefix).

- [ ] **JIT execution fails for namespace owner allocations initialized at declaration.**
      Reproduced at `2451b23` with `cmake-build-debug/klang/klangc --jit-exec`
      on a module declaring `source : int[]! = new int[]{11,22,33};`.
      Its `main` passes `source` by value to `consume(array : int[]!)`,
      which reads `.size` and the three elements and returns their sum.
      The JIT process exits 139. A separate `source : Boom! = new Boom(5);`
      fixture, with a throwing destructor and a typed catch around the consuming
      call in `main`, warns `00E05` that the initializer is immediately discarded,
      then reports `Cannot finalize JIT module before initialization` (exit 255).
      Declaring either owner without an initializer and assigning the allocation
      in `main` makes the corresponding ownership/cleanup checks pass, including
      source clearing at callee entry and exactly-once throwing destruction.
      The failing phase and root cause have not been established. This is separate
      from array-owner type adaptation and does not block runtime-built RTTI inputs.

- [ ] <a id="bug-ctor-init-order"></a>**Constructor member initializers run in name order, not declaration order.**
  `gen_constructor.cpp::symbol_resolver::visit_constructor()` and fallback
  initializer injection iterate `st->variables()`, the same name-sorted map.
  Reproducer: declare `z : int` before `a : int`, initialize them with
  `z(mark(1)), a(mark(2))`, and let `mark()` append its argument to a global
  decimal trace. Declaration order requires `12`; the compiled oracle returns
  `21`, confirming that `a` runs first. This finding is separate
  from RTTI owner-result lifetime: a throwing field named `failure` ran before
  `id`, so no owner result had been produced. The lifetime fixture now uses
  `id` and `later`, agreeing in declaration and name order without changing
  compiler behavior. An ordering repair must use declaration-order members.

- [ ] <a id="bug-sized-array-assign"></a>**Whole sized-array assignments still bit-copy some elements needing no cleanup.**
  Elements that need cleanup are no longer raw-copied from an lvalue source: the
  cleanup-needing, non-move-only union case is handled by `emit_union_copy()`, and
  since `ede8802e` the other cleanup-needing elements are staged through
  `emit_value_copy_or_move()` (move-only sources are rejected unless drained). Elements
  for which `value_type_needs_cleanup()` is false still take the plain
  `CreateStore(CreateLoad(...))` loop in the "Array assignment: element-wise copy" branch
  of `klang/src/gen/gen_operators_assign.cpp`. Remaining STATIC candidates, not yet
  reproduced at runtime: struct elements with a user-written or deleted copy constructor
  but no destructor or owning field; unions needing no cleanup but containing a struct
  with a nontrivial copy constructor. Verify that the constructor is invoked and that
  deleted/private copy constructors are rejected. The pinned stash `eec5ff0c` contains
  earlier array-assignment/union-drain work (`union_array_assign` blocks); reconcile it
  semantically rather than restoring it blindly.
  Existing confirmed limitation, unchanged here: assignment from an array of const elements
  `copyReadonly(dest: Storage[2]&, source: const Storage[2]&) { dest = source; }`
  is rejected with `00C0E` "element type mismatch" (`const Storage[2]&` to
  `Storage[2]`). Readonly-array compatibility remains outside this fix.

- [ ] <a id="bug-temp-class-array"></a>**Temporary array of a class type rejects direct (implicit-constructor) element values.**
  `Marked[]{1, , 3}` where `Marked` is a `class` (not a `struct`) with
  `Marked(x : int)` compiles but leaves the explicit slots zero-initialised
  (`pick(Marked[]{1, , 3}, 0)` yields 0); the same program with `struct Marked`
  works, and `Marked[]{Marked(1), , Marked(3)}` works for both. Long-standing
  (old and new compiler). Omitted-slot default construction itself is fixed.

- [ ] <a id="bug-kdi-private-helpers"></a>KDI export omits module-private helper templates referenced by public templates.
      Observed while extending `Shared<T>`/`Weak<T>`: declaring their helper as
      `template<class T> private final struct SharedBlock` allows libk to build,
      but importing its KDI and instantiating `Shared<Payload>` fails with
      `0F003: Internal error: variable '<generated Weak<T>::doRelease::block>'
      has an unresolvable type that is not an unresolved_type instance`.
      `Weak<T>::doRelease()` declares `block : SharedBlock<T>* = _block`.
      The exporter (`klang/src/model/tools/kdi_exporter.cpp`) skips private
      template definitions, and KDI currently permits only public/protected
      template visibility. Preserve referenced implementation templates or
      diagnose this unsupported dependency instead of reporting an internal
      compiler error. Current workaround: export the helper type but keep all
      its operations private, accessible only to the public templates as friends.

- [ ] <a id="bug-generic-forwarding"></a>**Preserve constraints through erased generic forwarding.**
  The compiler currently accepts this invalid program without a diagnostic,
  even though `Wrong` does not derive from `Bound`:
  ```k
  class Bound {}
  class Good : Bound {}
  class Wrong {}
  generic<class T : Bound> sink(value : T*) : int { return 1; }
  generic<class U> forward(value : U*) : int { return sink(value); }
  test() : int {
      good : Good;
      wrong : Wrong;
      sink<Good>(&good);
      return forward<Wrong>(&wrong);
  }
  ```
  The equivalent `forward<Good>(&good)` compiles. Deduction inside the
  erased body loses `U`'s concrete source identity, and
  `validate_template_arg_constraints` skips erased arguments. A sound fix
  needs declaration-scoped binder identities, deferred obligation replay
  for every concrete call and cached synthesis, overload selection and
  recursion handling. Signature-only imported generics also need retained
  obligations and provenance in KDI; unknown metadata must not be treated
  as proof that no constraints apply. A single erased body cannot directly
  select different inner overloads for different concrete arguments; define
  uniform selection semantics or provide suitable dispatch. Recursive calls
  may encounter an in-progress synthesis before its obligations are known.

##### P3

- [ ] **Member operator of an aggregate declared in a later namespace is not found.**
      A binary operator call whose left operand type is declared in a namespace that
      appears after the use site fails with `00809` "No matching operator overload
      found for non-primitive type" (raised from `gen_operators_arithmetic.cpp`).
      Minimal repro (the `P` alias, `Point` and `int` return-type variants all fail
      the same way, so it is unrelated to soft-alias return types):
      ```k
      module ctl_op_before_int;
      struct Point { x : int; }
      f() : int { h : decl::Holder; q : Point; q.x = 0; c : int = h + q; return c; }
      namespace decl {
          public struct Holder { operator +(o: Point&) : int { return 3; } }
      }
      ```
      Moving `namespace decl` before `f()` compiles. Scratch controls:
      `cmake-build-debug/scratch-alias/ctl/op_before_{alias,direct,int}.k`
      (`klangc -I libk/libk -c`). Start with the candidate collection and scoring in
      `gen_operators_overload.cpp` (`collect_member_operators_from_hierarchy`,
      `compute_cast_weight`) and check whether the signature pre-pass has completed
      the member operator before the call is resolved. Plain member and static calls
      to a later namespace work (see `test-gen-alias-soft.cpp`).

- [ ] **Designated enum object-init integers are not checked against the field type.**
      `klang/src/gen/gen_struct.cpp` truncates/extends a validated literal to the
      target field width without a narrowing diagnostic (e.g. `500` into a `byte`
      field).

- [ ] **Local static initialization is eager despite the language reference.**
      `doc/spec/language/statements/statements.md` says initialization occurs
      when the declaration is first reached, but local statics are registered
      in the unit's global constructor (`klang/src/gen/gen_unit.cpp`); see
      `klang/tests/test-gen-static-local.cpp` for the asserted global-init
      behavior. A side-effecting initializer runs even if its function is never
      called. Reconcile implementation and specification.

- [ ] <a id="bug-implicit-dtor-throws"></a>**Confirmed: implicit destruction does not enforce checked exception contracts.**
      The inferred contract of a generated memberwise copy covers only the copy
      constructors it calls. A destructor declared `throws(E)` is not checked at
      scope exit, in generated assignment (old target destruction) or in the
      cleanup of a failed memberwise copy: with `struct D { ~D() throws(E) {} }`,
      a caller without a `throws` clause that declares a local `D`, assigns a
      holder of `D` or copies a holder of `D` compiles although the destructor
      may throw. The destructor specification states no intended exemption;
      decide the rule (check it, forbid `throws` on destructors, or document the
      exemption) before changing it. This is a separate enforcement gap, not an
      intended exception to checked-call rules.

- [ ] <a id="bug-displaced-exceptions"></a>**STATIC candidate: release displaced exceptions in cleanup landing pads.**
      A destructor throwing during an existing unwind can abandon the first
      exception without a balanced `__cxa_begin_catch` / `__cxa_end_catch`.
      `emit_abandoned_exception_cleanup` in `gen_statements.cpp` already performs
      that release for `finally` replacement, preserving thrown-state metadata,
      but plain argument, array, block and constructor/destructor cleanup paths
      do not consistently use it. Possible consequences are a retained exception
      object/cause and an inflated ABI uncaught-exception count; these effects
      have not been runtime-confirmed for those cleanup paths.
      Adapt the existing "displaced pending exceptions release their objects"
      test in `test-gen-exceptions.cpp`: throw from a destructor during plain
      unwind, count both generated `__k_exc_dtor_*` callbacks, and compare
      `std::uncaught_exceptions()` before and after the caught replacement.
      Check same-object rethrows and preserve replacement metadata when releasing
      an abandoned exception. The argument cleanup retry fix does not establish
      ownership correctness for all these paths.

- [ ] <a id="bug-template-bounds"></a>**Do not treat unresolved template base constraints as satisfied.**
      Stage A is done: `evaluate_template_arg_constraints` in
      `klang/src/model/template.cpp` returns a verified/invalid/deferred verdict;
      the legacy bool validators are fail-closed wrappers (an unresolved or
      non-aggregate bound is not satisfied), aggregate, CTAD, deduction and
      function-template call sites use the tri-state result, and
      `type_reference_resolver::validate_function_template_constraints` resolves
      independent written bounds (including imported ones) and rejects proven
      violations during overload selection. Regressions:
      `[fail-closed-bound-constraints]`, `[import-function-bound]`,
      the imported-bound overload tests and the model-level unresolved-bound test.
      Stage B: the KDI aggregate record now carries `bases_complete` (true only
      when every declared base was resolved at export; absent in older files means
      false). The importer sets `aggregate::imported_bases_complete()` only when the
      flag is true and every base was materialised, and `analyze_hierarchy` walks an
      imported aggregate as a closed world only in that case; otherwise its
      hierarchy is unknown (deferred). The legacy final-instantiation check still
      rejects an argument it cannot prove derived (fail-closed), so an imported
      class from an older KDI whose exported base list was partial is still
      over-rejected; re-export it to fix. Function-template overload selection
      still only proves violations for local concrete arguments; an imported
      argument unrelated to the bound is rejected at instantiation (diagnostic
      `01004` plus `00910`). A CTAD call with an unrelated class (`C(w)`) still
      reports the generic `01009` instead of the constraint diagnostic.
      Same-list dependent bounds (`template<class B, class T : B>`)
      are now bound to the concrete earlier argument and decided at every
      instantiation (`bind_same_list_dependent_bounds`); dependent bounds on other
      template parameters of an enclosing template and deferred CTAD cases are still
      accepted without an obligation replay (an unproven obligation inside a template
      body is checked when that body is instantiated with concrete arguments).

- [ ] <a id="bug-catch-metadata"></a>**Exception metadata and catch cleanup outside bare rethrow remain incomplete.**
      The bare-rethrow repair snapshots the caught chain and restores it only
      when its type matches `__cxa_current_exception_type()`. It does not repair
      normal catch exit or exception unwinding: a destructor or finally block
      can throw and catch a different exception while a primary exception is
      already unwinding, overwriting the thread-local chain before the primary
      reaches its next typed handler. Preserve the in-flight chain and type
      through each cleanup continuation without overwriting a genuinely new
      exception. Also, `visit_try_catch_statement` currently pushes a catch
      finalization context only when there is a `finally` block, so
      `return`/`break`/`continue` from a catch without `finally` can bypass
      `__cxa_end_catch()`. Fix all catch exits and their cleanup ordering with
      focused regressions.

- [ ] <a id="bug-imported-owner-upcast"></a>**An owner binding cannot upcast to an imported virtual interface link.**
      Reproduced on unchanged `859fb06` and with the recipe fix present:
      ```bash
      ./cmake-build-debug/klang/klang-tests-import-templates \
          'import virtual*void-returning imported virtual' \
          --reporter console --success
      ```
      The existing local-override regression in `test-import-templates.cpp`
      expects `e.emit(c, 7)` in `exec_voidvirt.k` to compile. Instead, `00510`
      rejects `Collector!&` for `Emitter::emit(s : Sink+, v : int)` because
      the owner binding cannot convert to the imported `Sink+` parameter.
      Investigate owner-binding normalization and inheritance conversion at
      the import boundary. Keep the regression enabled; no conversion rule
      was weakened to accept the unrelated intrinsic-recipe prerequisite.

- [ ] <a id="bug-redirect-names"></a>**Template instantiation drops redirect target names.**
      The aggregate/member clone paths in
      `klang/src/model/template_instantiator.cpp` (around lines 1631, 1681,
      2520 and 2580) copy function alias flags without copying the redirect
      target name. Statically traced example, not yet executed:
      ```k
      module k;
      template<typename T>
      struct Box {
          impl() : int { return 42; }
          read() : int -> impl;
      }
      main() : int {
          object : Box<int>;
          return object.read();
      }
      ```
      The concrete `read` should call `impl` and return 42. Its missing target
      name instead reaches `ERR_REDIRECT_TARGET_NOT_FOUND` (`0x0509`) with
      `Function redirector 'read' targets '', which could not be resolved to a
      function`. Preserve targets through each clone path and add local,
      imported and reexported template regressions.

- [ ] **KDI export does not exclude private namespace enums.**
      The imported-enum identity regression initially used
      `module enumidentity; namespace api { public enum CType { CHAR = 12; }
      public enum Other { CHAR = 12; } private enum Hidden { SECRET = 99; } }`.
      Its generated KDI contains three `api.enums` instead of the two public
      declarations. `model_builder::visit_enum_decl` in
      `klang/src/model/model_builder.cpp` applies enclosing visibility sections
      but does not apply declaration visibility specifiers; the exporter
      therefore receives a public enum despite `private enum`. This is independent of canonical enum
      lookup; the permanent identity test controls privacy with a private
      aggregate and function instead. Add a private-enum producer/consumer
      regression before correcting export/import visibility.

- [ ] <a id="bug-expected-factories"></a>**Specialized `Expected` static factories reject matching values.**
      In `libk/libk/src/application.k`, calling
      `Expected<Shared<Module>, LoadModuleError>::unexpected(failure)` where
      `failure : LoadModuleError` reports that `LoadModuleError&` cannot be
      converted to the candidate parameter `E&`, even though the receiver
      specializes `E` as `LoadModuleError` and `Expected::unexpected(value : E&)`
      declares that signature. The corresponding `expected(found)` call should
      also be checked. Constructing an `Expected` and calling `setError()` or
      `setResult()` directly is a workaround. Investigate generic static member
      overload resolution/substitution.

- [ ] <a id="bug-dependent-ctor"></a>**Dependent constructor-call expressions in template functions.**
      Calling a bound type parameter as `T(args)` is unresolved in instantiated
      function bodies: the NR-21 named-return regression's `return T(second);`
      produced `00910: No function named 'T' found` for both struct and class
      arguments, with and without optimisation. A concrete
      `return Handle(second);` works in the same fixture. Investigate
      constructor-name lookup through template type bindings separately from
      named-result replacement. `klang/src/model/template_instantiator.cpp`
      substitutes expression types but leaves the callee name unchanged;
      `klang/src/gen/gen_expr_invocation.cpp` subsequently looks up `T`.
      Minimal analogous repro (not independently executed):
      ```k
      module dependent_constructor_repro;
      struct Value {
          number : int;
          Value(n : int) : number(n) {}
      }
      template<typename T>
      make() : T { return T(42); }
      test() : int {
          value : Value = make<Value>();
          return value.number;
      }
      ```

- [ ] <a id="bug-dtor-order"></a>**Member destructor order — separate nonblocking static finding.**
  `gen_function.cpp::emit_destructor_cleanup()` collects members from
  `st->variables()`, a name-sorted `std::map` (`model_element.hpp`), then reverses
  that list instead of declaration order. Repro: declare destructible member
  `z` before `a`; cleanup emits z then a instead of a then z. Single-member
  aggregates are unaffected. Not executed.

- [ ] <a id="bug-designated-pointers"></a>**Designated constructor-form initialization ignores pointer-like members.**
  Source-backed finding, not yet executed: the resolver in
  `gen_expr_memory.cpp::visit_designated_struct_init_expression()` accepts
  indirection members, but the code generator's `m.is_call_form` fallback
  handles only primitive members. For example, `struct Holder { public p : int*; }`
  with `x : int = 1; h : Holder { .p(&x) };` leaves `h.p` null and never
  evaluates the argument. Assignment form `.p = &x` uses a different path.
  An isolated repair needs ordinary pointer, link/view and owner-member cases,
  including source-slot transfer and non-null checks; it must not merely
  widen a predicate and introduce incorrect resource copies. This does not
  leak a new RTTI result because the ignored expression is never evaluated.

- [ ] <a id="bug-uniform-array-pointers"></a>**Uniform array initialization ignores pointer-like elements.**
  Source-backed finding, not yet executed: the uniform branches of
  `gen_expr_memory.cpp::visit_array_init_expression()` and array `new` handle
  struct constructors and primitive values but omit pointer, link/view and
  owner element types. A uniform declaration `values : T(args)[N]` with such
  an element type leaves the elements empty and never evaluates `args`.
  Reproduce with a pointer-producing argument that increments a counter, then
  check the counter and array entries. An isolated repair must preserve
  per-element evaluation, owner transfer and partial-construction cleanup.

- <a id="bug-generic-call-sites"></a>Known generic call-site limitations (found by Phase 12, tracked for future fix):
    - [ ] `ConcreteType! → byte*` implicit cast at generic setter sites (runtime returns 0
      instead of value). Owner type arguments are rejected by design (see the generics
      [entry](#bug-generics)); this concerns passing an owner to an erased observer parameter.
      Not re-verified.
    - [ ] **Homonymous imported templates from different modules** (origin-aware homing
      of imported template definitions). Symptom: a consumer module imports two libraries
      that each export a top-level template with the same short name (e.g. both `boxa` and
      `boxb` export a template `Box<T>`); instantiating both as `boxa::Box<int>` and
      `boxb::Box<int>` should behave as two distinct types with independent layouts, but
      the two colliding template *definitions* are merged and the second import silently
      wins, giving wrong behaviour instead of a compile error. Root cause: re-injected
      imported templates are flattened into the consumer module's **root** namespace (via
      the `module <ns>;`-rename trick in `kdi_importer::materialise_template_def`), so two
      *imported* templates with the same short name from different modules (`a::Box`,
      `b::Box`) clash at the model/symbol level (the flatten dedups by short name in root).
      The instantiation `struct_type` registry is already collision-safe (keyed by an
      origin-qualified name via `unit::make_instantiation_registry_key`; see test
      `[template][instantiation][ns-collision]`), but the *model-level* symbol clash
      remains. **Why the naive fix is blocked**: simply homing the re-parsed template under
      `root::<origin>` (nested-`namespace` wrapping instead of the module-rename trick)
      breaks **unqualified access** to imported top-level symbols — `import mylib;`
      currently behaves like `using namespace mylib;`, so imported function templates must
      be reachable as bare `sum_pair<int>(...)`. Homing them under
      `::consumer::mylib::sum_pair` makes unqualified lookup fail (proven: it regresses the
      4 `[cross-tpl][consumer-inst]` function-template tests, now in
      `test-import-templates.cpp`). The real
      fix is therefore **deeper than homing**: scope lookup (`resolvers_scope_lookup.cpp`)
      must resolve unqualified imported symbols from their origin namespaces (an
      `import`-as-`using-namespace` mechanism) so the flatten can be dropped; homonymous
      imports then naturally require qualification once that mechanism exists. This is a
      structural change to the import/scope-resolution model (affects every unqualified
      symbol lookup path), not a local fix — recommend scoping as a dedicated phase.
      Repro/target-behaviour test: `test-import-templates.cpp`, "Known-limitation: homonymous imported
      templates from different modules" (`[.][import][template][homonym-imports]`).
      **Implementation pending validation:** `kdi_importer` now builds declarations
      in origin-named namespaces without replacing the consumer AST/module.
      Lookup-only references and import-as-using exposure preserve canonical names
      and bare imported calls; both aggregate and full type-resolution phases stop
      at foreign lexical boundaries. Scoped unresolved types carry provenance so
      short-name caches cannot choose consumer shadows. Alias source/origin metadata
      is preserved by DTO, JSON, CBOR, and re-export (schema remains `0.1`).
      Existing hidden homonym coverage and the unhidden alias homonym regression
      must both be exercised before declaring this structural gap fixed.

- [ ] **Investigate namespace collisions in template LLVM struct names.**
  `struct_type::llvm_name()` qualifies only non-template aggregates. Two modules
  declaring `generic<typename T> class Box` in different namespaces and
  instantiating `Box<int>` in both can still export the same `%Box...` LLVM name and
  hit Error00F05 on import. Candidate repro: two `TmpKdi` modules (as in the
  "same simple-name classes" test in `klang/tests/test-import-core.cpp`) using
  generic `Box<int>`. This template-specific case has not been executed.

- [ ] <a id="bug-prvalue-copy"></a>**Ordinary struct prvalues without a destructor still incur an extra copy.**
  Outside the union/scalar-wrapper transfer paths, a constructed prvalue can still
  be classified as a copy when it has no registered destructor cleanup.
  `emit_value_copy_or_move()` in `klang/src/gen/gen_operators_assign.cpp`
  recognizes semantic `source_prvalue` for scalar union wrappers, but not for an
  ordinary struct with its own copy constructor. Both repro variants below compile
  successfully and deterministically return **1**, meaning one extra copy;
  prvalue transfer/elision should return **0**:
  ```k
  module ordinary_prvalue_copy;
  copies: int = 0;
  struct Value {
      n: int;
      Value() { n = 0; }
      Value(other: const Value&) { ++copies; n = other.n; }
  }
  make(): Value { return Value(); }
  main(): int {
      copies = 0;
      value: Value = Value(); // Also reproduces with: value: Value = make();
      return copies;
  }
  ```
  Compile with `cmake-build-debug/klang/klangc -o /tmp/ordinary_prvalue_copy
  ordinary_prvalue_copy.k`, then run `/tmp/ordinary_prvalue_copy` and inspect its
  exit status. Preserve lvalue copy/access/effect checks and caller-owned sret
  cleanup when fixing this separately; the existing `[return-prvalue]` owner
  regressions must remain green.

- [ ] <a id="bug-struct-class-assign"></a>**Some struct/class assignments mishandle the destination or skip the copy constructor.**
  STATIC findings from source inspection, not run:
  - The generated struct `operator=` (`emit_copy_assignment_operator()` in
    `klang/src/gen/gen_function.cpp`) destroys and copy-constructs only when the selected
    copy constructor is a synthesized memberwise one. With a user-written copy
    constructor it uses `memcpy` (scalar union wrappers excluded), so the old destination
    is not released and the source's resources may be shallow-copied. See also the
    ["generated assignment shallow-copies user-copy types" entry](#bug-assign-shallow-copy).
  - A class has no generated `operator=`; assignment from an lvalue goes to
    `emit_value_copy_or_move(..., destroy_dest_first=true)`, which destroys the
    destination before copying and has no `dest == src` guard for plain aggregates.
    `g = g` with a user-written copy constructor may therefore copy from a destroyed
    object.

  A class without a declared copy constructor can no longer be copy-assigned from an
  lvalue (`00F06`, `doc/spec/language/structs/constructors.md`), so the earlier
  `class H { public: n : k::String; }` leak repro no longer applies. Regressions should
  count copies and destructions for struct `x = y` and class `g = g`.

- [ ] **Implicit return upcast from a const aggregate's pointer field loses value-level const normalization.**
  Fresh `ffi-final-gen-casts-rerun.log` records `00E01` for
  `const Derived*& -> Base*` in a const member function. The stored pointer is
  immutable, but its pointee is mutable; a public base upcast should not add
  pointee constness. `gen_statements.cpp::visit_return_statement()` rejects the
  expression through `adapt_type()`, before cast lowering. Minimal reproduction:
  ```k
  module const_pointer_field_return;
  struct Base {}
  struct Derived : public Base {}
  struct Holder {
      pointer : Derived*;
      const asBase() : Base* { return this.pointer; }
  }
  ```
  An explicit `(Base*) this.pointer` exercises the supported cast-lowering path.
  Keep this separate from the value-level const lowering fix; any
  future return-adaptation fix must still reject `const Derived* -> Base*`.

- [ ] Binding a drain to a reference variable contradicts the documented
      drain-to-observer conversions. For example, in a template drain assigner,
      `source : Weak<T>& = other` with `other : Weak<T>#` is rejected with
      `00D06: the initializer ... has type Weak<T>#`, although drains are
      specified as implicitly convertible to references. A pointer observer
      is sufficient for the address-only self-drain guard in `Shared`/`Weak`;
      reference initialisation should consistently accept a drain without
      transferring resources or copying the referred object.

##### P4

- [ ] <a id="bug-validator-scope"></a>**Generic constraint validator leaks `if` condition variables into the enclosing scope.**
      In `klang/src/gen/resolvers_generic.cpp` (`generic_constraint_validator::validate_statement_tree`,
      the `if_else_statement` branch, ~line 455), condition variables are passed to
      `declare_local` without `push_scope()`/`pop_scope()`, so they land in the enclosing
      scope and shadow same-named outer locals after the `if`. Repro reasoning: in
      `generic<class T> f(v : T*) : int { p : Counter; if(p : T* = v; p != null) {} return p.n; }`
      the trailing `p.n` resolves to the erased `T*` slot and should raise a false
      `ERR_GENERIC_MEMBER_ACCESS_ON_ERASED_PARAM`. Confirmed by code reading only; not run.
      Add a nested validator scope around the `if` branch.

- [ ] **Mixed floating-point and wide integer constants may not fold.**
      `constant_value::as_numeric` cannot represent a 128-bit integer outside
      the 64-bit range, so constant evaluation of a floating-point operation
      involving such a value can defer rather than fold. Reproduce with a
      floating-point conversion or operation on `1LL << 100` and extend the
      evaluator without losing precision silently.

- [ ] **Big-integer literal suffixes have no model type.** The lexer recognizes
      `bi` and `ubi` as `BIGINT`, but `context::from_literal` has no corresponding
      type (`klang/src/model/context.cpp`). The literal reference mentions `bi`;
      reconcile the documented behavior with the model and add semantic tests.

- [ ] **Numeric prefixes without digits swallow the following character.**
      In `klang/src/lex/lexer.cpp`, the `BIN_PREFIX`, `OCTAL_PREFIX` and `HEXA_PREFIX`
      states warn on a non-digit but neither emit a literal nor switch state, so the
      character is consumed. For example, `0b;` drops the `;`, and `0xl` or `0xi` drops
      the suffix letter. Found by source reading; not reproduced at runtime.

- [ ] <a id="bug-union-array-const"></a>**STATIC candidate: constness of union array-alternative assignment.**
      In `gen_operators_assign.cpp`, the `union_moe` array-alternative branch
      calls `emit_value_copy_or_move` without the source-const flag, although
      resolution checks the copy contract using the source qualification.
      A possible reproducer assigns a const source array of inner unions into
      an outer union's array alternative, with distinct mutable/const payload
      copy constructors. First establish that the source shape is accepted:
      `const Cell[2]&` denotes const elements and may encounter existing array
      compatibility restrictions. Do not broaden those rules merely to make
      the fixture compile. The ordinary partial union-array assignment loop
      already has separate source-const handling; forwarding through generic
      array recursion alone does not establish correctness of this caller.

- [ ] <a id="bug-nested-descriptors"></a>**Remaining emitter and private-`using` gaps in nested template aggregate descriptors.**
      Fixed for KDI: `clone_nested_aggregate` clones the nested `tpl_info`, and
      the exporter no longer rebuilds classic template bodies with the lossy
      `k_source_emitter` when raw source exists (it was dropping nested templates,
      defaults and friends whenever a `using` alias was in scope). The verbatim
      source is exported with a `::`-rooted `using` prelude (only for names the
      source mentions), and templates nested in non-template aggregates are exported
      through `host_fq_name` and specialised in the definition namespace under a
      host-qualified name. Regressions: the two `[using-alias]`/nested-host cases in
      `test-import-templates.cpp` and the previously failing import-interop cases.
      Remaining: `k_source_emitter` is still used for generic function templates and
      when no source text exists; it still drops nested children there.
      Not covered: private-only `using namespace X` targets that the consumer does
      not import.

- [ ] **Arrow access rejects a readonly owner slot.** Reading
      `other.payload->n` in a constructor taking `other : const Base&`,
      where `Base::payload` has type `Token!` and `Token::n` is an integer,
      fails with `00C12`: the arrow operand is `const (Token!)`.
      `type_reference_resolver::visit_member_of_pointer_expression` in
      `klang/src/gen/gen_expr_member.cpp` unwraps the reference but does not
      remove slot-level const before identifying its owner addresser.
      The existing dot form `other.payload.n` is the workaround used by the
      virtual-base resource-copy regression. Preserve readonly slot semantics
      and referent constness separately; never cast a const referent to mutable.
      Reproduced while validating the virtual-base lifecycle repair.

- [ ] **Unrecoverable legacy `void` value placeholders in imported KDI generic-reference arguments.**
      The converter retains nested arguments through substitution, resolution
      and re-export, including signature components and template-parameter
      metadata referring to aliases materialised later. Invalid nested types
      receive an explicit diagnostic; legacy `void` value placeholders remain
      unrecoverable.

- [ ] <a id="bug-ctor-contracts"></a>**Complete constructor exception-contract coverage.** Imported generic
      constructors now use per-site type bindings and their facade contracts
      for the tested variable, member, temporary, allocation and array paths.
      Unknown contracts and unresolvable or ambiguous signatures are diagnosed.
      The standalone virtual-base path is covered by the regression `Virtual
      lifecycle: standalone base initializer checks its declared exception
      contract` in `test-gen-virtual-inheritance.cpp`.
      Constructor selection in slot intrinsics and its interaction with
      imported generics remain unverified.

- [ ] **Resolve two-operand static member operators with a primitive left operand.**
      The planned `k::BigInteger` API declares primitive-left operations on
      the class itself, for example
      `static operator +(lhs: int, rhs: const BigInteger&) : BigInteger`
      and `static operator <=>(lhs: int, rhs: const BigInteger&) : int`.
      Automatic resolution must discover these declarations for expressions
      such as `3 + big`, `3 - big`, `3 / big`, `3 % big`, `3 <=> big`,
      `3 < big`, and `3 == big`, where `big` is a `k::BigInteger`.
      Currently, `klang/src/gen/gen_operators_arithmetic.cpp` gates operator
      overload resolution on the left operand being an aggregate; free
      operator lookup in `klang/src/gen/gen_operators_overload.cpp` does not
      replace the required static-member lookup on the right operand.
      Verify declaration validation and candidate discovery for static
      operators with two explicit operands, bind both operands without an
      implicit receiver, preserve operand order for noncommutative operations,
      and cover comparison synthesis from the static spaceship operator.
      Add regressions for signed/unsigned primitive-left expressions and
      unchanged aggregate-left and primitive-only behavior. This compiler work
      is deferred; do not replace the BigInteger API with free operators or
      change compiler resolution as part of the initial library implementation.

- [ ] **Language FFI reference still confuses UTF-32 characters with C byte strings.**
      `doc/spec/language/functions/ffi.md`, sections 2-5, describes K
      `const char*` as a direct C byte-string mapping and uses ordinary
      UTF-32 literals in its `strlen`/`puts` examples. K `char` is 32-bit
      (`klang/src/model/context.cpp`); `@CString` only validates/marks
      parameters and does not transcode their storage
      (`klang/src/gen/gen_function.cpp`, CString validation).
      Passing `&text[0]` for `text : const char[] = "hello"` to C `strlen`
      therefore does not measure the UTF-8 bytes of "hello"; on a typical
      little-endian target it encounters a zero byte after the first letter.
      The same page incorrectly calls signed K `byte` unsigned char and
      assigns its warning to `0x0807`; the validator accepts
      `UNSIGNED_BYTE` without a warning and warns for `BYTE` with
      `WARN_PARAM_DEFAULT_NARROWING` (`0x0808`).
      Correct the reference examples, compatibility table, and diagnostics
      against `klang/tests/test-gen-extern.cpp`, especially the runtime
      CString case using `const unsigned byte*` with `u8"hello"`.
      The new FFI guide/how-to use that byte-oriented pattern; this older
      reference discrepancy does not block them.

- [ ] **KDI concrete aggregate template values lack structural origin encoding.**
      `kdi_builder::build_template_origin()` in
      `klang/src/model/tools/kdi_exporter.cpp` writes `aggregate_value::dump()`
      into `value_arg` and falls back to an integer `value_type`; its comment
      explicitly calls the dump a placeholder. Add a producer/consumer roundtrip
      for a concrete aggregate-valued template argument, preserving exact type
      and fields, rather than parsing debug text. Audit template packs there
      too: the exporter handles type/value branches but not `is_pack()`.

- <a id="bug-generics"></a>Generics (type-erased, single synthesis). Feature overview:
  `doc/spec/language/templates/generic.md`. Model recap: a generic is a template with
  restrictions; its body is synthesised once with every type parameter erased to an opaque
  pointer (today `byte*`), only non-owning addressers (`& * ? +`) may be applied to a
  parameter, and users of the generic keep the concrete types and perform the checks/casts.
    - [ ] **Erased-pointee operations are unchecked for imported generics.** Uses of a
      generic reading or writing `T` through an addresser (`*p`, `p[i]`) reject
      non-pointer-like bindings with `0x110A`, but signature-only imported generics do
      not carry that record in KDI, so they are not checked.
    - [ ] **Generic-host static signatures can stay erased.** When the type arguments of
      `Host<char>::text` cannot be fully substituted
      (`type_reference_resolver::concrete_generic_signature`), overload selection and
      checks keep the erased signature.
    - [ ] **CString obligations through nested/imported generic forwarding.** Direct and
      one-level forwarding (`forward<U>(U*)` calling an extern with `@ffi::CString`)
      are replayed per instantiation from `function::get_cstring_obligations()`.
      Still unsupported (fail closed with an unresolved-parameter-type error): forwarding
      through another generic whose substituted type is still erased, calls through a
      qualified member call inside a generic body, generic aggregate methods, and
      signature-only imported generics (obligations are not exported in KDI).
    - [x] **Owners and drains as generic parameters/arguments**: not supported, by design
      (`T!`, `T#`, `Box<Dog!>` are rejected with `0x1102` / `0x1106` / `0x1107`). Possible
      future support through an owned destruction callable passed to the generic (under study).
      Rejected options: a virtual-destructor branch for opaque owners (needs a marker type to
      tell it from a user `byte*!`, and `k::Object`), erasing `class T` to `::k::Object*`, or
      a per-instantiation drop glue (changes layout/ABI).
    - [x] **Member access through an erased parameter** (`v->field`, `v.method()` with
      `v : T*`) is a compile error by design (`0x1108`), in generic aggregates, functions and
      methods. Rejected options: erasing `T` to its `: Base` bound (Java-like), monomorphizing
      generic aggregates (breaks the single-synthesis/KDI signature-only model), structural
      constraints with accessor thunks (needs concepts).
    - [ ] **Explicit generic arguments naming an enclosing parameter.** An explicit
      `f<T>(...)` naming a parameter of the enclosing generic is rejected as a bare `T`
      (`0x1101`, validator).
    - [ ] **Generic methods of generic classes are not single-synthesis.** A generic method
      declared inside a generic class still instantiates its own parameters like a
      template.
    - [ ] **Non-generic member templates are not exported through KDI.** `template<...>`
      methods of a non-template class are not exported (`h.method<T>()` on an imported
      class finds no function).

- [ ] **Intermittent I/O test allocator diagnostic — UNCONFIRMED, NOT FIXED.**
  A detailed run of the former 141-case `libk-tests-io` executable emitted
  glibc's `sysmalloc` assertion after `"Uri: percent decoding accessors"`
  (`libk/libk/tests/test-io-uri.cpp:83`), before the QueryParams case at line 104.
  The process also exceeded its 120-second test budget. A whole-group debugger
  replay passed all 141 cases / 455 assertions, three independent `[uri]`
  runs passed all eight cases / 24 assertions, and an uninstrumented whole-group
  replay passed 141 cases / 455 assertions in 123.77 seconds. The same whole
  group passed with `MALLOC_PERTURB_=165` in 124.84 seconds; both runs had zero
  stderr. The current byte/text split passes 69/223 in 58.18 seconds and 72/232
  in 59.22 seconds, preserving 141/455 under each 120-second budget.
  No responsible allocation or source change is established; do not treat
  timeout budgeting as a memory
  fix. Reproduce with declaration ordering and seed 318440856, retaining
  stdout/stderr separately; use `MALLOC_PERTURB_=165` only as a diagnostic and
  capture the first allocator-failure stack if it recurs.

- [ ] <a id="bug-exceptional-cleanup"></a>**Exceptional cleanup is incomplete for closure captures and arrays.**
  Virtual base owners (including secondary bases) and non-virtual struct owners
  now release their allocation when the destructor throws. Arrays whose element
  destructor throws are not covered by that guarantee (not reproduced).
  The shared exceptional exit in `get_or_create_closure_drop_function()` also
  frees the environment without walking remaining captures. Follow-up repro:
  capture two owners with counted destructors, make the first capture destroyed
  in reverse field order throw, and verify whether the other capture is
  destroyed. The single-owner carrier regression does not establish complete
  multi-capture exceptional cleanup.

- [ ] <a id="bug-typedef-throws"></a>**A strong typedef declared in a caller's `throws` may not cover calls
  (static finding, not run).** `is_exception_type_covered()` in
  `klang/src/gen/gen_statements.cpp` passes declared types to
  `get_exception_aggregate()` without `type::canonical()`, unlike the callee's
  exception types. Verify that `throws(FailureTypedef)` covers a callee throwing
  the underlying exception.

- [ ] **Visibility of ordinary function addresses (static finding, not run).**
  `type_reference_resolver::visit_symbol_expression` in
  `klang/src/gen/gen_expressions.cpp` builds callable types for resolved functions
  without checking ordinary namespace/member visibility. Candidate repro in one
  module: `namespace detail { private hidden(x: int): int { return x; } }`
  followed outside that namespace by `test(): int { fn: *(int):int =
  detail::hidden; return fn(42); }`. Direct calls already use
  `check_function_visibility`, but taking an address can bypass that path.
  The current KDI fix closes addresses/binds/redirectors for generated private
  dependency namespaces only; extending the ordinary address check needs its
  own overload/member visibility regression coverage.

- [ ] **Explicit `this` captures look only at the top model-builder context.**
  Statically identified in `klang/src/model/model_builder.cpp`,
  `visit_lambda_expression()`: the `cap.is_this` branch calls
  `current_context_content<aggregate>()`, although a lambda in a member body
  normally has a block at the top of `_contexts`. Repro:
  `struct Holder { value: int; make(): !():int {`
  `return [this]():int { return value; }; } }`.
  The builder reports `Cannot capture 'this' outside of a member function`
  instead of finding the lexical owning aggregate. Executable reproduction
  has not been run.

- [ ] <a id="bug-private-ffi-deps"></a>**Private FFI source dependencies from a different lexical namespace.**
  Awaiting executable sibling-scope coverage. `kdi_exporter.cpp`,
  `build_template_def()` now emits fully qualified, grammar-valid namespace
  fragments for `collect_private_types`; `kdi_importer.cpp` rebuilds those
  private-only fragments at the unit root instead of the template's namespace.
  Repro shape: `namespace native { private struct Handle {} }`,
  `namespace io { @k::ffi::Extern("C", null, "__handle") private nativeCall(
  h: native::Handle*): native::Handle*; template<typename T> call(): int {
  nativeCall(null); return 0; } }`. The emitted signature names
  `producer::native::Handle*`; verify that its prelude declares the handle
  under `producer::native`, not `producer::io`. No executable sibling-scope
  reproduction has been run.
  This does not block the same-namespace `k::io` handle foundation regressions;
  do not claim sibling-namespace private dependencies supported.

- [ ] **A variable declared `const` with a drain type is typed as a reference.**
  In `type_reference_resolver::visit_symbol_expression`
  (`klang/src/gen/gen_expressions.cpp`, declaration-const propagation, ~lines 397-421),
  `type::is_any_indirection` includes drain types, but the kind reconstruction only
  handles link, pointer, view and owner; a drain falls into the final `else` branch
  and is rebuilt as `const_sub->get_reference()`. The symbol of a `const` drain
  variable therefore loses its drain kind (the unflagged form keeps it, see the
  `is_reference || is_drain` branch just below). Found while auditing rebase step 25;
  the behaviour predates it. Not executed: no runtime repro has been run. Expected
  semantics: the `const` flag applies to the drained referent and the symbol keeps its
  drain type (`const_sub->get_drain()`), like `x : const T&&`. A regression should
  check that a `const` drain variable and its `const T&&` spelling are identical for
  overload resolution and Argument capture metadata.

- [ ] **Capability discovery is not cancellation-safe inside OpenSSL async jobs.**
  The existing inline discovery path in `libk/crypto/src/openssl_ffi.c` can
  run provider callbacks on an active OpenSSL async job. Cancellation during
  that work may interrupt it or leak native resources. Preserve async provider
  behavior while making cleanup safe; add a pausing-provider cancellation
  regression. This edge case was identified by source inspection.

- [ ] Explicit template type arguments on intrinsic variadic methods (`_slot.construct<T>(value)`) fail in nested template contexts.
      Workaround: omit explicit type args, rely on argument deduction (`_slot.construct(value)`)

##### P5

- [ ] **Investigate symbol checks for native dependencies.** KDI symbol
      checking collects every function's mangled name in
      `libkdi/src/kdi_symbols.cpp` and compares it with `nm --defined-only`
      output. A public `@ffi::Extern("C")` declaration whose symbol is
      supplied by a native dependency may therefore be reported missing from
      the exporting binary even when linking is correct. Reproduce with such a
      declaration and `check-symbols`; distinguish imported native dependencies
      from definitions after the KDI callable ABI metadata is available.

- [ ] **Imported union layout validation: alignment and version gap remains.**
      The importer now rejects unions whose `llvm_def` is missing, malformed,
      uses a non-`i64` header, or whose payload cannot hold a resolvable
      alternative (no fallback layout). Remaining: old 64-bit lifecycle
      semantics cannot be distinguished from the current ones; rebuild
      affected libraries, KDI descriptors and consumers together rather than
      mixing artifacts. The alignment of the payload is not validated.

- [ ] **External pkgconf 1.8.1 relocation escaping limitation.**
      The FFI distribution tests exposed tool-side handling of package paths
      containing spaces and apostrophes. Reproduce with the generated package
      and its real native dependencies:
      ```bash
      probe="$PWD/cmake-build-debug/ffi-pkg-config-probe/relocated runtime's files"
      mkdir -p "$probe"
      cp cmake-build-debug/libk/libk/libk.pc "$probe/libk.pc"
      pkg-config --with-path="$probe" --variable=libdir libk
      pkg-config --with-path="$probe" --libs libk
      ```
      On pkgconf 1.8.1, the variable query inserts backslashes before spaces
      rather than returning the raw directory, and unquoted `Libs:
      -L${libdir} -lk` can emit no flags because of the apostrophe. Changing
      only the probe's field to `Libs: -L"${libdir}" -lk` instead emits
      triple-backslash space escapes; ordinary shell-flag decoding leaves
      literal backslashes in the compiler's `-L` argument.
      `--dont-define-prefix` did not change the reproduced behavior.
      Passing an absolute `.pc` filename also encounters pkgconf's package
      query tokenization; directory lookup via `--with-path` plus `libk`
      addresses that separate issue, but not variable/flag escaping.
      Metadata relocation acceptance therefore uses ordinary directory names
      and retains real shared/static dependency flags without repairing tool
      output. Actual native shared/archive relocation still covers spaces and
      apostrophes through direct compiler argv; archive-only K consumers cover
      quoted source/object/output paths separately. Revisit metadata-path
      coverage after upstream behavior is resolved. Related upstream reports
      [pkgconf/pkgconf#287](https://github.com/pkgconf/pkgconf/issues/287) and
      [pkgconf/pkgconf#575](https://github.com/pkgconf/pkgconf/issues/575) concern
      apostrophes and triple escaping respectively, but do not establish an
      identical version-specific defect.

- [ ] **Private imported type pointers report an internal diagnostic.**
      In `klang/tests/test-import-private-concrete.cpp`, the producer keeps
      `privateconcrete::Hidden` private. The rejected consumer
      `module privateconcretedenied; import privateconcrete; run(): int {
      hidden: privateconcrete::Hidden* = null; return 0; }`
      emits `0F003` ("unresolvable type that is not an unresolved_type
      instance") instead of an ordinary unknown/inaccessible-type diagnostic.
      Reproduce with `klang-tests-import-core
      "[import][private-dependency][shared][regression]"`. Privacy remains
      enforced and the positive ABI/layout checks pass; this diagnostic-only
      gap does not block runtime FFI.

- [ ] **Prepared native operation wrapper allocation cleanup gap - source finding, not verified.**
  `libk/libk/src/io/io_operation.k::prepareOperation<T>()` obtains a retained
  native request from `__k_io_prepare_request()`, then returns
  `new IoOperation(native)` without a cleanup guard for wrapper allocation
  failure. If that allocation throws, the raw pointer has no K owner and its
  native observer reference, buffer lease, handle and callback carrier can be
  stranded. `IoOperation::current()` and `unsupportedOperation<T>()` have the
  same retain/create-then-wrap shape. This is nonblocking for the normal
  preparation/error paths.
  Bounded reproduction: inject failure into the K allocation backing
  `new IoOperation` immediately after native preparation succeeds, catch
  OutOfMemory, then inspect the buffer lease and native callback drop counter.
  Expected cleanup is no remaining lease and exactly one carrier drop.
  No allocation-failure injection, build or test was run.
  Preparation also allocates a callback carrier before calling the native
  factory, then throws OutOfMemory on a null native result. Carrier ownership
  on that native-null path needs the same failure-injection audit; neither
  path is claimed repaired by ordinary successful-operation gates.

- [ ] **KDI validator/exporter contract mismatch — OPEN, nonblocking, not repaired.**
  Reproduce with
  `cmake-build-debug/libkdi/kditool validate cmake-build-debug/libk/libk/libk.kdi`.
  Current final J original and round-tripped descriptors both validate with
  **exit 1** and identical **1,034 errors: 247 empty `llvm_def` fields + 787
  unresolved aggregate references**. Canonical JSON is byte-identical and the
  original descriptor is unchanged. The increase of **62** stays within the
  same known validator categories; it is not a fix or schema-validation success.
  Codecs/tooling and consumer acceptance do not close this nonblocking backlog.
  Historical `compiler-import-kdi-kditool-validate.log` reports **972** issues:
  247 empty `llvm_def` fields and 725 type-table reference misses; the saved
  historical roundtrip validation reports the same count and JSON dumps are
  byte-identical. These earlier counts are retained as historical evidence.
  Example: `unit.root_ns.aggregates[1]` is abstract interface `::k::TypeInfo`;
  abstract `getName` and its non-emitted abstract vtable have empty `llvm_def`,
  which `libkdi/src/kdi_validate.cpp::validate_aggregate()` rejects unconditionally.
  `kdi_exporter.cpp::register_aggregate_type()` retains `::k::String` in
  `types.aggregates`, while `to_kdi_type()` emits references as `k::String`.
  `validate_type()` compares these strings exactly and reports a missing entry.
  Git blame identifies the type-table registration and exact validator comparison
  as unchanged code from `fe5b1bc5`, and rooted-reference stripping from
  `e787c894` (both March 8, 2026): this normalization mismatch is long-standing.
  This routes to existing producer/validator normalization and abstract-metadata
  rules, not JSON/CBOR loss or callback-private-dependency serialization. Do not
  normalize the entire format in this callback fix. Consumers use
  `kdi_type_converter.cpp::convert_aggregate_ref()`'s context/namespace lookup,
  not the validator's exact type-table comparison, and the LLVM importer skips
  empty definition fragments while reconstructing method signatures from DTOs.
  Thus successful consumers do not prove that validator/exporter contracts agree.
  A baseline artifact comparison remains necessary before attributing every issue
  to pre-existing behavior; this triage does not claim such a comparison was run.

- [ ] **Class/interface inheritance cycles can recurse before cycle diagnostics.**
  Statically identified in `klang/src/model/model.cpp`:
  `count_diamond_bases()` recursively visits class/interface bases without an
  active-path guard. `symbol_resolver::visit_unit()` calls
  `klass::compute_virtual_bases()` after resolving base names but before
  `visit_aggregate()` checks inheritance cycles. Repro input:
  `module inheritance_cycle; class A : public B {} class B : public A {}`.
  The diamond pre-pass can therefore exhaust the stack instead of reporting
  `ERR_STRUCT_SELF_INHERIT`. Apply equivalent cycle protection to interface
  graphs and retain diamond path counts for acyclic graphs. Executable
  reproduction has not been run.

##### P0

- [ ] <a id="bug-imported-friend"></a>**Imported-template sibling friend lookup — independent coverage still unconfirmed.**
  Historically `scope_lookup::is_friend_of()` in
  `klang/src/gen/resolvers_scope_lookup.cpp` started friend lookup at the
  consumer root; `friend OptionalConstRef<T>;` in an origin-scoped
  `k::OptionalRef<T>` could not find its sibling declaration there. The current
  lexical friend repair is accepted for local/later-source constructors,
  static helpers and negative checks (**35 / 92**), but that focused selector
  does not establish imported sibling-template coverage. Reproduce
  with a producer template granting a relative sibling-template friend access
  to a private field, then instantiate both templates from a consumer module.
  `OptionalConstRef` conversion now uses `hasValue()` and `get()` instead, so
  its nullable reference semantics do not depend on this unconfirmed extension.
  Preserve private visibility; do not describe the already accepted local
  lexical friend repair as pending.

### K Compiler

#### Features to add

- Add support for generating language bindings (e.g. C header generation) from K code
- Add iterative compilation mode for faster edit-compile-test cycles (e.g. via an interactive REPL or watch mode)
- Add support for incremental compilation and caching of intermediate results to speed up subsequent builds
- [ ] Migrate `klang/src/common/process.cpp` from Boost.Process v1 to the common
  v2 API, removing the Boost-version `#if` compatibility code. Preserve Ubuntu
  24.04/Boost 1.83 and Ubuntu 26.04/Boost 1.90 support, account for their
  different v2 build/link packaging, and test PATH lookup, process I/O, exit
  codes, and timeouts on both versions.
- Add support for cross-compilation to different target architectures and platforms. Partial: `klangc
  --target <triple>` already selects the LLVM codegen target triple (see `klang/src/klang.cpp`); still
  missing is end-to-end cross-toolchain support (cross-linker/sysroot selection in
  `compiler_linker.cpp`, which currently always shells out to the host `clang`/`ar`).

### Auxiliary Tools (libkdi / kditool)

#### Features to add

- Add support for generating language bindings (e.g. C header generation) from K code

### libk (Standard Library)

#### Features to add

- [ ] Automated toolchain/runtime installation and packaging.
  The repository had no CMake `install()` rules before the proactor migration.
  Adding an installation framework is a future packaging feature, not a
  migration bug or current I/O acceptance prerequisite. Current acceptance
  covers generated shared/static/KDI artifacts and manually copied toolchain
  staging under `cmake-build-debug/`; an empty `cmake --install` success is
  not evidence of installed artifacts.
- Refactor libk C functions wrapping to reduce intermediate method counts
- Add following to base libk:
  - containers 
  - maths (to be completed)
  - time/date
  - log facade
  - filesystem
  - process
  - [ ] threading and synchronisation (`Thread`, `Mutex`, `Semaphore`, `Future<T>`, …)
  - [x] asynchronous file I/O (`FileChannel`, native fully parents, io_uring backend)
    - **F1/F2 ACCEPTED:** callback/Future/Sync fully forms use a
      native parent, continuous buffer lease, cumulative partial errors,
      atomic child replacement/cancel, one absolute deadline, and a
      whole-operation implicit FIFO reservation. Futures defer cancellation
      publication until child drain to preserve the final partial count.
      EOF is EndOfStream/ENODATA; nonempty zero-progress writes fail System/EIO.
      Ambiguous legacy blocking fully signatures are removed; primitive Sync
      aliases still serve existing file-entry/channel migration users.
    - Historical `[file-fully]` acceptance: **15 cases / 34,700 assertions**;
      current combined proactor **66 / 37,904**. Real-file API target:
      **3 / 24**, including direct/default executors. Five obsolete async
      stream tests are removed; the two channel lifecycle tests in
      `test-io-file-stream.cpp` and synchronous FileInput/OutputStream coverage remain.
    - Removed the obsolete async stream source and unused
      `async_io.[ch]`/`async_ffi.c` backend/build inputs after source dependency
      checks. G/H also removed `socket.k` and `network_ffi.c`; shared address
      values remain in `network_address.k`. No blocking transport fallback remains.
  - [x] proactive TCP/Unix stream and UDP/Unix datagram channels
    - G/H accepted; latest stream API **5 / 34**, datagram API **7 / 35**.
      Callback/Future/Sync, DNS deadlines, whole-direction gates, packet
      metadata and successful-bind-only Unix pathname ownership are covered.
  - [x] Application normal/unwind I/O shutdown before concrete field destruction
    - Lifecycle driver **2 / 78** plus **12 isolated child cases / 402**;
      stream shutdown adds **1 / 64** child case.
  - [x] final proactor packaging/regression/documentation closure — accepted, 2026-10-04
    - Fresh selected libk gate: **11/11 CTests in 243.720 s**,
      **349 cases / 39,139 assertions**,
      plus **13 child cases / 466 assertions**. Byte/file **69 / 223** and
      text/codec **72 / 232** preserve all **141 / 455** original I/O coverage.
    - Compiler model **141 / 1,137**, scoping **81 / 204**, and main/Phase4/friend
      focus are green; friend **35 / 92** retains private and negative checks,
      with unchanged grammar. The older **8/8 F2 compiler CTests, 752 / 3,050**
      precede the latest entry-point/friend changes. Final compiler coverage is
      the original **33** passing entries plus **2** category replacements:
      **35 current entries, 2,952 / 14,488**, **not a single 35-entry run**.
    - Docs/routing, full regeneration, shared/static/KDI artifacts and linkage,
      copied toolchain staging, fresh samples and compiler/KDI replay are
      accepted. Archive/fatal-fixture regressions and staged/static linkage
      were also accepted.
      Thread I/O file/socket/server/EventLoop/Future replay passed
      **58 cases / 245 assertions in 49.005 s**, including **6 UDP + 2 Unix**
      cases.
      Automated installation remains unchanged and out of scope; no new
      `install()` rules are required. Staging includes copied `klangc`,
      `kditool`, `libk.so`, `libk.a`, `libk.kdi` and `k.kdi`; all staged and
      generated outputs remain under `cmake-build-debug/`.
    - Current file fully, stream loopback, datagram loopback and fibo samples
      all compiled. Current/staged bounded stream/datagram loopbacks passed.
      The fixed-`/tmp` file sample was **not executed**.
    - KDI migration checklist: DTO updated **yes**; JSON updated **yes**, last
      validated **33 / 162**; CBOR updated **yes**, last validated **21 / 183**;
      converter changed **no**, alignment review **yes**; tooling dump/to-json/
      to-cbor byte-identical **yes**; tests added **yes**; spec updated **yes**.
      KDI CTest **1/1** passed. Schema remains **0.1**; H/J add no format fields.
      Fresh original/roundtrip canonical JSON is byte-identical; original
      descriptor unchanged. Both validator runs still fail with **exit 1,
      1,034 errors (247 empty llvm_def + 787 unresolved aggregate references)**.
      Historical **972 (247 + 725)** remains prior evidence; the additional
      **62** are in the same known categories, not schema-validation success.
    - Remaining nonblocking backlog stays OPEN: validator/exporter mismatch,
      unconfirmed allocator diagnostic, raw-native wrapper/carrier OOM cleanup
      source finding, and pre-existing `HashMap<String,String>` corruption.
      Successful final gates do not establish fixes for these entries.
- Add sub libraries for:
  - security (crypto, authn, authz)
  - net (http)
  - serialization
  - database client
  - message-bus client

#### Random number generation

- [x] Two-layer byte sources and source-bound distributions, including OS entropy,
  PCG32, the `StandardRandomSource` alias, and OpenSSL-backed `SecureRandom`.
- [x] Additional distributions: binomial, geometric, log-normal, Weibull, gamma,
  beta, chi-squared, and Student's t, with numerical-error handling and regressions.

Provisional future additions below are candidates, not an approved implementation
order. Preserve the shared source API and distinguish simulation from crypto use.

- [ ] More distributions: Cauchy, Laplace, logistic, negative binomial,
  hypergeometric, and multinomial; evaluate algorithms and numerical domains.
- [ ] Weighted discrete sampling and piecewise-constant/piecewise-linear
  distributions, with validated weights and unbiased discrete selection.
- [ ] Shuffle, sampling without replacement, and permutation helpers using the
  existing unbiased bounded-integer samplers.
- [ ] Additional noncryptographic engines where justified by reproducibility,
  statistical quality, state size, or throughput requirements.
- [ ] Explicit jump-ahead and independent-stream controls for suitable engines;
  document guarantees and avoid accidental stream duplication.
- [ ] Versioned engine-state serialization and restoration, including buffered
  bytes; never expose serialization or deterministic seeding for `SecureRandom`.
- [ ] Performance benchmarks and optimization of large-parameter distributions,
  particularly binomial sampling near `p = 0.5`, without changing the target law.
- [ ] Broader architecture, operating-system, and OpenSSL-provider coverage;
  strengthen reproducibility, concurrency, fork, and entropy-failure checks.
- [ ] Secure-source integration with future crypto key-generation APIs, preserving
  secure key ownership and keeping OpenSSL implementation details private.

#### Crypto

- [x] Secure random bytes for salts, tokens, and application-managed nonces.
  - Two-layer sources and distributions are implemented under `k::random`,
    including OS entropy, PCG32 and its `StandardRandomSource` alias.
    `k::crypto::SecureRandom` adds public/private random byte generation and
    bounded integers; cipher nonces share its backend. UUID entropy uses the
    shared OS runtime without a weak fallback.
  - Acceptance passed: all five focused random source, native, distribution,
    secure-random and UUID targets, followed by the affected libk and crypto
    replay (42/42 CTest entries). Reference and guide examples are covered by
    permanent executable tests.
- [x] HMAC generation and constant-time verification, including stream adapters.
- [x] Complete HKDF for deriving purpose-specific symmetric keys.
  - Provider-backed extract, expand, combined derivation, key integration,
    capability discovery and documentation are implemented. The full
    incremental build, the HKDF suite (RFC 5869 A.1-A.7, SHA-224/384/512,
    255-block limit, concurrency, guide example), the crypto suites,
    focused compiler/KDI regressions and the guide example have passed.
    `HkdfPrk` drain-by-value stays rejected by design (like `HmacKey` and
    `SymmetricKey`); `HkdfPrk!` transfers ownership.
  - [x] Union ownership and imported-layout handling needed by the PRK: copies
    through unions are rejected, drains by value are rejected, and private
    owner unions of imported aggregates are cleaned exactly once. Remaining
    union gaps are tracked in the language bugs above and do not affect HKDF.
  - [x] Rebuilt affected artifacts and validated the compiler, KDI, HKDF and
    guide changes, including the union owner-array regression.
  - [x] Synchronized the language and crypto documentation and removed the PRK
    ownership warning.
- [x] Password-based key derivation: Argon2id, scrypt, and PBKDF2 compatibility.
  - Provider-backed, bounded password derivation, symmetric-key integration,
    capability discovery and documentation. Argon2id requires an available
    OpenSSL 3.2+ provider; OpenSSL 3.0 retains scrypt and PBKDF2 support.
- [ ] Password-based KDF follow-ups:
  - [ ] Password verification with encoded records, constant-time comparison,
    and rehashing when parameters change.
  - [ ] Safer storage for passwords and derived bytes, with optional pepper
    management.
  - [ ] Parameter calibration, concurrency controls, and cancellation.
  - [ ] Test additional providers, including FIPS; retain explicit availability
    handling for Argon2id.
- [x] Asymmetric key pairs: generation, public/private keys, and metadata.
  - Provider-backed key-pair generation, public/private key handling, metadata,
    and generic provider-aware key-type, parameter and curve discovery. RSA
    keys are generated with 2048 to 16384 bits in multiples of 8. Supported
    curves: P-256, P-384, P-521, secp256k1, brainpoolP256r1 and
    brainpoolP384r1 (as reported by the provider).
- [ ] Provide key-type-agnostic APIs for all applicable crypto operations, including
  key generation, import/export, signing and verification, encryption and decryption,
  key agreement and certificate/CSR/CRL signing. Accept explicit algorithm parameters,
  expose unsupported combinations, and retain the existing type-specific APIs.
- [x] Digital signatures and verification: Ed25519, Ed448, ECDSA, and RSA-PSS.
- [x] Key agreement: X25519, X448 and ECDH, with HKDF integration.
- [x] RSA-OAEP encryption and decryption.
- [x] Key serialization: PEM/DER, SubjectPublicKeyInfo, PKCS#1, and SEC1.
  - Raw keys, JWK/JWE and OpenSSH formats are also supported where applicable.
- [x] PKCS#8 private-key import/export, including PBES2-encrypted keys.
- [x] PKCS#12 import/export for private-key archives, with encryption and MAC.
- [x] X.509 certificate parsing and inspection (`X509Certificate`): strict PEM/DER
  loading, lossless names and extensions, typed common extensions; no
  verification, chains or trust (see `doc/spec/stdlib/crypto-x509.md`).
- [x] X.509 certificate creation, extensions, and self-signing (`X509CertificateBuilder`,
  name and general-name builders; see `doc/spec/stdlib/crypto-x509.md`).
- [x] Certificate signing requests: creation, signing, parsing, and verification.
- [x] CA signing and issuance of certificates from signing requests.
- [x] Synchronous issuance callbacks for serial allocation and request approval;
  encrypted signing keys use the existing password input callback.
- [x] Typed authority and subject information access extensions, with raw
  unknown methods preserved and no network access.
- [x] Typed CRL distribution points and freshest-CRL metadata, without
  fetching or validating indirect, partitioned or delta CRLs.
- [x] Typed certificate policies, mappings, constraints and inhibit-any-policy
  metadata; policy-chain evaluation remains outside these APIs.
- [x] Typed name-constraints metadata, without chain or name-constraint validation.
- [x] X.509 signature-only verification and direct-issuer checks with explicit time,
  DNS/IP identity and purpose (`X509DirectCheckResult`); not chain validation.
- [x] Direct complete X.509 CRLs: build, load, verify against an explicit issuer and look up a
  certificate at an explicit instant; delta/indirect/IDP fail closed (`crypto-x509-crl.md`).
- [x] Offline OCSP request creation and response verification with explicit issuer and time
  (local checks only; see `crypto-x509-ocsp.md`).
- [ ] X.509 interoperability:
  - [x] Support RSA PKCS#1 v1.5 certificate signature verification and issuance with
    SHA-2, including direct-check policies. SHA-1 signature support is a separate
    decision; offline OCSP already supports PKCS#1 v1.5 with SHA-2.
    - [x] Provider-backed `RsaPkcs1::sign`/`verify` primitive (SHA-224..512 only).
    - [x] Certificate self-signing and CA issuance with PKCS#1 v1.5 SHA-2
      (`selfSignRsaPkcs1`/`signRsaPkcs1`, including serial allocator overloads).
    - [x] Certification request signing with PKCS#1 v1.5 SHA-2 (`signRsaPkcs1`).
    - [x] CRL signing with PKCS#1 v1.5 SHA-2 (`X509CrlBuilder::signRsaPkcs1`).
    - [x] Direct-check policy coverage for PKCS#1 v1.5 certificates.
  - [x] Add a bounded PEM certificate-bundle API preserving certificate order.
    Loading a bundle must not imply a valid or trusted chain
    (`X509CertificateBundle`, see `crypto-x509.md`).
  - [x] Standards-based distinguished-name comparison (`X509Name::compare`/`matches`,
    RFC 5280 section 7.1 with RFC 4518 via ICU `USPREP_RFC4518_LDAP_CI`) used by the
    direct issuer-name and self-issued checks; DER and `sameEncodingAs` are retained.
    Optional ICU: without it only byte-identical Names match and others are Unsupported.
    - [ ] Matching rules beyond caseIgnoreMatch/caseIgnoreIA5Match (numericString,
      telephoneNumber, caseExact, other attribute types, TeletexString transcoding) report
      Unsupported when the encodings differ.
    - [x] Use the comparison in the direct CRL issuer and lookup, local OCSP issuer and
      certificate-builder self-issued checks (undecidable fails closed; DER hashing and
      byte-identity APIs unchanged). Tests: `[x509-name]` cases of the CRL, OCSP and builder
      suites passed with and without ICU.
    - [x] Run the `[x509-name]` cases, with and without ICU (passed).
    - [ ] Verify that the ICU Unicode data version and the `USPREP_RFC4518_LDAP_CI`
      profile are compatible with RFC 4518. Reviewed against ICU 74.2 sources: NFKC uses
      a Unicode 3.2 age filter, and the Table A.1/C.3/C.4/C.5/C.8 data and section 2.2 mappings are present;
      U+FFFD is not prohibited by ICU and is now rejected by libk (`nameCompareTest` bit 1024).
      ICU normalizes with current data inside a Unicode 3.2 age filter, which differs from
      Unicode 3.2 for U+2F868, U+2F874, U+2F91F, U+2F95F and U+2F9BF (Corrigendum 4); libk now
      applies their Unicode 3.2 decompositions first (bits 4096-65536, control bit 1048576).
      Observed with ICU 74.2: U+200E is mapped to nothing (bit 2048). The 13 code points that
      `rfc4518ci.txt` lists as both MAP and PROHIBITED are covered by bits 131072-524288.
      The new cases passed with ICU 74.2 and without ICU. Still open: other ICU versions and
      data builds; full proof that the ICU data conforms.
  - [x] Define and implement an explicit internationalized DNS name policy, including
    IDNA conversion and validation before matching; this is separate from
    distinguished-name comparison (`X509DnsName`, opt-in
    `expectInternationalizedDnsName`; ICU UTS #46 non-transitional, unsupported
    without ICU).
  - [x] Extend provider-aware capability discovery to certificate operations. Report
    available signing and verification configurations without promising that later
    operations will succeed if provider availability changes.
    Opt-in `X509SignatureCapabilities::snapshot()` (separate from
    `CryptoCapabilities::snapshot()` because of RSA key generation cost) with independent
    Supported/Unavailable/NotProbed states. Signing is witnessed by the generic signing
    bridge; verification by the DER round trip (`d2i_X509`, `d2i_PUBKEY`, `X509_verify`,
    shared with `__k_x509_verify`) of a native-built (`X509_sign_ctx`) minimal certificate.
    The `[x509-signature]` cases and affected asymmetric, native serialization and
    X.509 test entries passed.
    - [ ] Limits: one key per family (curves, RSA sizes, per-key refusals not probed); the
      K certificate builder (DER assembly, algorithm identifier/PSS parameter encoding) and the K
      `verifySignature` wrappers are not run by the probe; no
      mock signature provider test exercising Supported/Unavailable splits (only the
      error classifier, queue drain, null-provider and property-selection fork cases).
- [ ] X.509 revocation:
  - [ ] Support offline verification of delegated OCSP responders, including responder
    identity, authorization, certificate and signature checks under an explicit
    policy and evaluation time. Do not require network access or imply trust.
  - [ ] Support local OCSP response issuance with status, freshness and signing by an
    authorized key; network serving is separate.
  - [ ] Support delta CRLs by checking compatibility with a base CRL and combining
    their entries, including `removeFromCRL`.
  - [ ] Support indirect CRLs, including authorized CRL signers and the certificate
    issuer associated with each entry.
  - [ ] Support partitioned CRLs and distribution-point matching, including scope by
    certificate category and revocation reason. Absence from a partial or unrelated
    list must not be treated as proof of non-revocation.
  - [ ] Consider OCSP and CRL network transport, caching and failure policies in a
    higher-level PKI/TLS component, not the offline crypto primitives.
  Unsupported CRL forms currently fail closed; offline OCSP accepts issuer-signed
  responses only.
- [ ] Certificate chain validation and trust stores: chain building, full path
  validation, name-constraint and certificate-policy evaluation, and system trust
  integration. These remain outside the current basic crypto scope; direct checks
  neither establish trust nor automatically check revocation.
- [ ] Related formats:
  - [ ] PKCS#12 certificate-chain import/export; certificate bags are currently
    rejected rather than discarded.
  - [ ] PKCS#7/CMS signed and encrypted message support, including provider-aware
    capability discovery.
