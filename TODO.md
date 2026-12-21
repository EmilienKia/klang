## TODO and wish list
### K Language

#### Features to add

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

- [ ] **Investigate mixed-width unsigned comparisons narrowing a wide size.**
      Random-source regression validation rejected a valid range with
      `size: unsigned long = 0x100000001uL`, `offset: unsigned int = 0xffffffffu`
      and `length: unsigned int = 2u` when using `offset > size` and
      `length > size - offset`. Explicitly converting offset and length to
      `unsigned long` before both expressions made the regression pass.
      Reproduce with these expressions in a standalone K function and check
      binary/comparison operand adaptation against the documented wider-type
      promotion rule. The random facility now uses explicit 64-bit operands;
      the compiler root cause is not yet confirmed.

- [ ] **Investigate high-bit unsigned constant remainder evaluation.**
      In the secure-random regression fixture, comparing a mocked
      `0xa5a5a5a5a5a5a5a5uL` draw reduced modulo 1000 against the expression
      `0xa5a5a5a5a5a5a5a5uL % 1000uL` failed. The independent reference value
      `45uL` matched the runtime sampler. Reproduce by returning the constant
      expression from a K function and comparing it with a runtime unsigned
      remainder; inspect signedness in constant evaluation. The exact folded
      value and root cause have not yet been isolated. The random tests use an
      independent numeric reference rather than this compiler expression.

- [ ] **Generic constraint validator leaks `if` condition variables into the enclosing scope.**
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

- [ ] **Template instantiator statement walkers skip some statement kinds.**
      `template_instantiator::clone_statement` has no `foreach_statement` case and
      silently returns `nullptr` for any statement kind it does not know, and
      `expand_pack_in_statement` does not descend into `try`/`foreach` bodies.
      Found while adding `switch` support; a template body with a `foreach` loop
      should be used to reproduce.

- [ ] **Confirmed gap: union-array copy behavior depends on inactive alternatives.**
      An array assignment copies a pointer-bearing struct payload bytewise when
      its union has only primitive/struct alternatives, but throws
      `k::FatalError(0x55434f50)` (UCOP) if an unused sized-array alternative is
      added. Ordinary standalone executions confirmed success without `a` and
      abort with `a`; gdb confirmed the UCOP code. Minimal reproduction:
      ```k
      g : int = 0;
      struct Pt {
          public x : int;
          public y : long;
          public r : int*;
          Pt() : x(0), y(0L), r(&g) {}
          Pt(a : int, b : long) : x(a), y(b), r(&g) {}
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
      `array_assignment_union_element` in `gen_operators_assign.cpp` selects
      per-payload copying only when the union needs cleanup.
      `has_nontrivial_destructor_alternative` in `model_union.hpp` treats every
      sized-array alternative as needing cleanup; the per-payload path rejects
      a pointer-bearing struct without a copy constructor, while the other path
      bypasses that check. The existing explicit-copy requirement is intentional
      (`doc/spec/language/structs/constructors.md`); reconcile both assignment
      paths without silently changing it. An explicit `Pt(other : const Pt&)`
      constructor makes the three-alternative reproduction pass. This gap does
      not block RTTI tests that follow the documented copy contract.

- [ ] **Confirmed: implicit destruction does not enforce checked exception contracts.**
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

- [ ] **Confirmed: failed generated memberwise assignment destroys its target twice.**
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

- [ ] **STATIC candidate: generated assignment shallow-copies user-copy types.**
      `emit_copy_assignment_operator` in `gen_function.cpp` reconstructs
      generated memberwise-copy types, but its other branch uses `memcpy`,
      including aggregates with a user-written copy constructor. The scalar
      `Part` control above confirms that assignment skips that constructor.
      Reproduce ownership consequences separately with a user-copy type
      containing an owner: check whether assignment aliases its resource and
      later releases it twice. That ownership failure is not runtime-confirmed.

- [x] **Nested aggregate copy recognition and enclosing-instance binding.**
      Hidden parent parameters no longer count as explicit copy arguments.
      Native copy calls retain their parent parameter and obtain it from the
      already-evaluated source, including manual, by-value, heap and imported
      copies. Ordinary parent injection is independent of constructor order.
      The earlier no-copy module's 0F055 was caused by its emitted generated
      assignment body, not by the default-construction call itself. The
      separate failed-assignment lifetime bug above remains deferred.

- [x] **Nested-base initialization can type-check a spurious default base call.**
      Fixed: `symbol_resolver::visit_constructor` in `gen_constructor.cpp` no
      longer injects the ordinary initializer block (including zero-argument base
      calls) into compiler-generated copy constructors, mirroring the type pass.
      Their bodies are emitted directly by copy codegen, so the synthesized call
      only produced 00503/00912 when a non-static `Host::Derived : public Inner`
      had `Derived(parent : Host&) : Inner(parent) {}` and no explicit copy.
      Regression: `Non-static inner base: generated derived copy does not
      default-initialize its base` (`[gen][nested][inner][copy][base]`) in
      `test-gen-nested-structs.cpp`, covering same-host and cross-host generated
      copies with exactly one base copy and retained source parent. The explicit
      derived-copy case remains covered separately.

- [x] **KDI advertised C2/D2 constructor and destructor symbols absent from plain
      struct libraries.** Fixed: `kdi_builder::visit_constructor` and
      `visit_destructor` in `kdi_exporter.cpp` always recorded
      `mangled_name_c2` / `mangled_name_d2`. A library exporting
      `struct Host { Host(t : int) {} ~Host() {} }` emitted only its C1/D1 entries,
      so `klangc --dyn-lib` followed by `kditool check-symbols file.kdi file.so`
      reported every C2 and D2 as missing (four C2 entries in the nested-copy
      tooling fixture). The exporter now records a variant only when the module
      defines it, and keeps a provider's entries for imported records; an empty
      field means the variant is unavailable. Regression: `check-symbols:
      advertised constructor and destructor variants exist in the .so`
      (`[ctor-variants]`, `test-prod-lib.cpp`). Classes with virtual bases now
      emit C1/D1 complete-object wrappers and canonical C2/D2 base-object bodies;
      the virtual-closure symbol regression verifies their actual definitions.

- [ ] **STATIC candidate: constness of union array-alternative assignment.**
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

- [ ] **STATIC candidate: release displaced exceptions in cleanup landing pads.**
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

- [x] **Root-qualified imported base classes are not found.** Fixed:
      `scope_lookup::lookup_structure_or_import` now treats a leading `::` as a
      root marker (the scope chain is not searched, and a repeated module name
      prefix is accepted). Regressions: `[rooted-base]` in
      `test-gen-inheritance.cpp` and the rooted `::k::Exception` base/bound test
      in `test-gen-template-constraints.cpp`. This entry can be removed once
      the fix is committed.

- [x] **Preserve nested template aggregate descriptors during outer specialization.**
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
      not import. This entry can be removed once the fix is committed.

- [ ] **Do not treat unresolved template base constraints as satisfied.**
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

- [ ] **Reject unparsed top-level input.** `parser::parse_declarations()` stops
      when no declaration matches and `parser::parse_unit()` returns without
      requiring end-of-file. For example, an annotated function named with the
      reserved keyword `alias` followed by a valid `struct` can compile while
      silently omitting that function and every following declaration. See
      `klang/src/parse/parser_declarations.cpp` and the full-parse loop in
      `klang/src/compiler.cpp`; diagnose the first unconsumed token.

- [ ] **Investigate symbol checks for native dependencies.** KDI symbol
      checking collects every function's mangled name in
      `libkdi/src/kdi_symbols.cpp` and compares it with `nm --defined-only`
      output. A public `@ffi::Extern("C")` declaration whose symbol is
      supplied by a native dependency may therefore be reported missing from
      the exporting binary even when linking is correct. Reproduce with such a
      declaration and `check-symbols`; distinguish imported native dependencies
      from definitions after the KDI callable ABI metadata is available.

- [ ] **Preserve default owner member initializers.** A member declaration
      such as `owned: Resource! = new Resource();` in a class with a user
      constructor currently emits the initializer as a discarded expression;
      the compiler warns that the owner is immediately destroyed. This was
      observed while running the const-union ownership regression. Cover
      default initialization and explicit constructor initializer overrides
      before repairing the injection in
      `klang/src/gen/gen_constructor.cpp`.

- [x] **Guard incoming owners during reassignment.** If the old owner's
      destructor throws, the moved or newly allocated incoming owner is
      cleaned up during unwinding. Regression tests cover the source and
      destination states, normal and self-assignment, a throwing RHS, and an
      upcast incoming owner.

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

- [x] **Check standalone virtual-base constructor contracts.** Persistent
      virtual-base storage now routes standalone initialization through the
      ordinary semantically selected constructor invocation, including contract
      checking and unwind cleanup; no constructor-frame fallback remains.
      Regression `Virtual lifecycle: standalone base initializer checks its
      declared exception contract` in `test-gen-virtual-inheritance.cpp`
      rejects `Leaf() throws(Other)` when `Root() throws(Failure)` is injected,
      and accepts `Leaf() throws(Failure)` with runtime propagation to its catch.
      An absent `throws` clause is intentionally unchecked, not an empty
      contract; the old unconstrained `Left()` sketch was not a valid negative.

- [x] **Preserve imported KDI generic-reference arguments.**
      The converter retains nested arguments through substitution, resolution
      and re-export, including signature components and template-parameter
      metadata referring to aliases materialised later. Invalid nested types
      receive an explicit diagnostic; legacy `void` value placeholders remain
      unrecoverable.
- [ ] **Complete constructor exception-contract coverage.** Imported generic
      constructors now use per-site type bindings and their facade contracts
      for the tested variable, member, temporary, allocation and array paths.
      Unknown contracts and unresolvable or ambiguous signatures are diagnosed.
      The standalone virtual-base path is now covered separately above.
      Constructor selection in slot intrinsics and its interaction with
      imported generics remain unverified.
- [x] **Validate imported union layouts.**
      The importer now rejects unions whose `llvm_def` is missing, malformed,
      uses a non-`i64` header, or whose payload cannot hold a resolvable
      alternative (no fallback layout). Remaining: old 64-bit lifecycle
      semantics cannot be distinguished from the current ones; rebuild
      affected libraries, KDI descriptors and consumers together rather than
      mixing artifacts. The alignment of the payload is not validated.
- [ ] **Investigate foreach cleanup during exception unwinding.** Static review
      found that `visit_foreach_statement` in `klang/src/gen/gen_statements.cpp`
      registers the iterator and loop variable on `_cleanup_vars_stack`, but
      not on `_cleanup_lpad_stack`. Check a foreach with destructible values
      when an inner `try/finally` throws to an outer catch: the unwind route may
      skip their destructors. Cover iterator construction, `next()`, and
      normal, break, continue, and exceptional exits.
- [ ] **Investigate throwing destructors during cleanup.** `visit_block` in
      `klang/src/gen/gen_statements.cpp` removes its cleanup landing context
      before emitting local destructors. If the last of two local destructors
      throws during an unwind, earlier locals may be skipped. Define whether
      the new exception replaces the pending exception or terminates, then
      test and preserve exactly-once cleanup for locals, members, and arrays.
- [ ] **Investigate unmatched typed catches across function boundaries.**
      `visit_try_catch_statement` in `klang/src/gen/gen_statements.cpp` uses a
      catch-all landing-pad clause for typed catches, then resumes if none
      matches. Existing unmatched-catch tests use an enclosing catch in the same
      function; check a callee with only a nonmatching catch and a matching
      caller catch for correct propagation and cleanup.

- [ ] **Exception metadata and catch cleanup outside bare rethrow remain incomplete.**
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
      focused regressions; see also the constructor try/finally issue below.

- [x] **Implicit member access through a virtual diamond fails codegen.**
      Fixed by following live virtual-base links when lowering an implicit
      member symbol in `klang/src/gen/gen_expressions.cpp`. The following source
      previously raised internal diagnostic `0F01E`: unable to reach owning
      struct `Root` for member `x` from `Diamond`. Regression `Constructor
      returns restore virtual diamond links` in `test-gen-virtual-inheritance.cpp`
      covers the inherited `x + 5` expression and both early and normal returns.
      ```k
      module constructor_return_diamond;
      class Root {
          public x : int;
          Root() : x(0) {}
          value() : int { return x; }
      }
      class Left : public Root { Left() {} }
      class Right : public Root { Right() {} }
      class Diamond : public Left, public Right {
          Diamond(early : bool) { if (early) return; }
          override value() : int { return x + 5; }
      }
      setLeft(left : Left&) { left.x = 37; }
      getRight(right : Right&) : int { return right.x; }
      dispatch(root : Root&) : int { return root.value(); }
      test(early : bool) : int {
          diamond : Diamond(early);
          setLeft(diamond);
          return getRight(diamond) * 100 + dispatch(diamond);
      }
      ```

- [ ] **Constructor throw inside top-level try/finally hangs during propagation.**
      In `klang-tests-gen-exceptions`, the following fixture returned 1 for
      `test(0)` and `test(1)`, but `test(2)` consumed CPU until the 120-second
      timeout. The constructor-return vptr fix emits stores only on `return`,
      not on this throw path; an unmodified-compiler rerun and runtime
      backtrace are still needed to confirm the hang's precise cause.
      Source inspection: `visit_try_catch_statement` emits a catch-all landing
      pad for a try/finally and, with no enclosing try in that function, resumes
      after local and parameter cleanup without chaining to the function-level
      constructor-member cleanup. Investigate both propagation and member
      destruction; the source observation alone does not establish the loop.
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

- [ ] **Unsigned conversion-operator lookup omits short/int/long targets (blocks BigInteger casts).**
      The BigInteger standard library now builds after the frozen-observer
      fix, but its public cast cases fail with diagnostic `00945`:
      "Casting between non-primitive types is not yet supported: cannot cast
      from 'struct:k::BigInteger' to 'unsigned short'".
      `BigInteger` already declares `const operator() : unsigned short`, and
      its checked native conversion is implemented; the failure occurs before
      calling either function.
      `klang/src/parse/parser_declarations.cpp:2382` declares the conversion
      name `__operator_cv_ushort`, but the primitive-name helper in
      `klang/src/gen/gen_operators_helpers.hpp:49-62` omits the unsigned
      short/int/long primitive-kind cases and returns `"unknown"`.
      Consequently, the exact-name lookup in
      `klang/src/gen/gen_operators_overload.cpp:789-796` cannot find the
      declared operator, and `klang/src/gen/gen_expr_cast.cpp:1587` reports
      the generic unsupported-cast diagnostic. Independent per-type cases
      also reproduce `00945` for `unsigned int` and `unsigned long`, whose
      declared names are `__operator_cv_uint` and `__operator_cv_ulong`.
      Minimal independent source for a future compiler regression:
      ```k
      module k;
      struct Value {
          const operator() : unsigned short {
              return (unsigned short) 7;
          }
      }
      read() : unsigned short {
          value: Value;
          return (unsigned short) value;
      }
      ```
      Expected result: the cast selects the declared conversion and returns 7.
      Cover all unsigned conversion targets, including imported operators,
      when correcting the lookup-name mapping. BigInteger cases keep these
      conversions enabled and failing rather than skipping them or replacing
      them with casts through another primitive. No compiler fix is included
      in the library implementation.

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

- [x] **Const pointer lvalue conversion to compatible const-pointer parameters is fixed.**
      Building `libk_stdlib` with the new `k::BigInteger` previously stopped at
      `libk/libk/src/big_integer.k:50`, in the call
      `__k_big_integer_binary(result._native, _native, other._native, operation)`.
      Diagnostic `00510` says argument 3, `const NativeBigInteger*&`, cannot
      convert to the declared `const NativeBigInteger*` parameter.
      `other` is a `const BigInteger&` and its stored handle is a
      `NativeBigInteger*`. Reading that frozen pointer binding and adding
      pointee const must be permitted; it does not mutate the pointer or remove
      const. `doc/spec/language/summary.md:241` explicitly distinguishes
      const aggregate pointer bindings from their pointees.
      Minimal independent source for a future compiler regression:
      ```k
      module k;
      struct Native {}
      read(value: const Native*) {}
      struct Box {
          native: Native* = null;
          const inspect(other: const Box&) {
              read(other.native);
          }
      }
      ```
      `klang/src/gen/gen_expr_member.cpp:414-418` constructs a reference to a
      const-qualified pointer binding. In
      `klang/src/gen/resolvers_type_ref.cpp:3114-3127`, pointer conversion checks
      inspect the wrapped subtype without stripping that binding qualifier,
      missing the pointer case; the later identity-only reference load cannot
      also add pointee const.
      The resolver now loads frozen observer bindings while preserving pointee
      const, with focused positive and negative conversion regressions.
      Const, cast, and alias suites pass, and `libk_stdlib` builds successfully.
      The compiler fix is committed independently of the pending BigInteger
      implementation; no const-removal workaround was applied.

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

- [ ] **Deleted aggregate copy operations lose diagnostics or enforcement.**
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
      The FFI how-to's struct wrapper rejects the copy probes, and its normal
      shared/object/archive consumers and cleanup/error cases pass. It notes
      the diagnostic limitation, so these pre-existing compiler issues do
      not block the documentation.

- [ ] **Preserve ownership when copying unions and draining values.**
      Direct deleted-copy checks, drain-to-value conversion, and selected
      union and scalar-wrapper lifecycle paths have fixes and focused passing
      regressions. Complete discriminant-aware construction, copy, assignment
      and destruction without rejecting copies of active copyable alternatives.
      Preserve exactly-once cleanup, self-assignment, checked exceptions, and
      inactive state after a failed transition.

      Focused regressions pass for recursive first-nested-union dispatch and
      owner extraction through value casts and argument adaptation.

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
      - [x] Step 2: imported and private layout-only unions. The importer
        (`kdi_importer.cpp` `parse_union_layout`, `validate_union_layout`,
        `materialise_union`) fails closed on missing, malformed, legacy or
        undersized layouts. Layout-only private unions need no metadata: the
        exported compiler-generated destructor of the owning aggregate cleans
        them up, and copies of imported aggregates with a compiler-generated
        destructor are rejected (`aggregate_type_has_resource_field`).
        Regressions: `test-import-core.cpp` (layout guard) and
        `test-gen-union.cpp` (imported private-union holder).
      - [ ] Imported aggregate as the FIRST alternative of a consumer union.
        Its layout is opaque, so a never-constructed instance mutated through
        a reference or member call (`u.holder.setKey()`) is not tracked and its
        owner leaks at scope exit (no double free). Running the exported
        destructor on zero-filled storage is unsafe (user destructors,
        vptrs). Owner decision needed between: (1) export zero-state leaf
        descriptors in KDI (format change); (2) construct on first mutable
        access when a default constructor exists (behaviour change); (3) keep
        the gap documented.
      - [ ] An imported aggregate whose hidden resources are not covered by a
        compiler-generated destructor (user-written destructor, private owner,
        no exported copy constructor) is still bytewise copied. KDI has no
        "has resource field" bit; adding one is a format change.

      Remaining gaps in step 1: arrays nested inside tracked aggregates,
      imported / virtual-base / inner aggregates and owning callable fields of
      tracked classes are not tracked; an escaped owner-element array first
      alternative is rejected on copy and its cleanup does not unwind-protect
      remaining elements; any non-const access (even a read) escapes the
      alternative; stale aliases after reset are not handled.

      A naive direct-field cleanup is unsafe under destination reentrancy.
      Suppose a default first struct has two owners, and the second owner's
      destructor writes another alternative through a pointer to the same
      union. That write can overwrite the first owner's slot before its cleanup;
      reading the slot afterward can free a corrupted pointer. Staging and
      clearing both slots avoids that read, but the destructor can activate a
      new owned alternative that the original replacement would overwrite
      without cleaning; throwing during this transition also requires coordinated
      unwind cleanup. A repair needs a proven transition protocol covering
      reactivation, staged resources, and exceptions. No such repair has been
      installed.

      Private/imported opaque layouts, inherited fields, nested resource-bearing
      aggregates, arrays, callable owners, alternatives without a parent
      destructor and stale aliases need separate proven handling. Independently,
      exceptional virtual-owner deallocation is a pre-existing, source-level
      suspicion shared with ordinary owner cleanup; see the separate
      polymorphic-owner entry below. It is not reproduced or fixed here.
      Cover nested and multiple-union wrappers, inherited alternatives,
      const-qualified fields, arrays, temporaries, and imported wrappers with
      private layouts. In particular, do not raw-copy an unconstructed
      aggregate that may contain indirectly initialized owned state.
      Throwing owner replacement still requires coverage for these distinct
      union ownership paths.

- [ ] **Struct with owner fields and no destructor never releases them.**
      A `struct Pair { a: Resource!; b: Resource!; }` without a user destructor
      leaks its owner fields when a local goes out of scope, outside unions
      (inside a union alternative the field-wise release now applies). Repro:
      declare such a struct, assign `new Resource()` to a field in a block and
      count `Resource` destructor calls at the end of the block: 0 drops.
      Needs an owner decision on generating an implicit field-wise release.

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

- [x] **Owner assignment rejects a strong-alias owner on the right-hand side.**
      Fixed by canonicalizing the source owner representation after nominal
      validation and using the canonical target in owner replacement codegen.
      The `[alias-owner-assignment]` regressions cover fresh/live destinations,
      source clearing, const parameters and destruction order with optimization
      enabled and disabled; incompatible nominal destinations remain rejected.
      The following records the original defect and its earlier workaround.
      Observed in the prior S2 fixture with diagnostic `00C1D` when assigning a
      value explicitly cast to `Handle` into an ordinary owner. Independent
      minimal reproducer derived from that fixture (not yet executed alone):
      ```k
      module owner_alias_assignment;
      typedef Handle : int!;
      test() {
          ordinary : int! = new int(1);
          ordinary = (Handle)new int(2);
      }
      ```
      The observed diagnostic is the owner-assignment rejection, not a
      template-identity or exact-reference mismatch. Static cause:
      `type_reference_resolver::visit_assignation_expression()` in
      `klang/src/gen/gen_operators_assign.cpp` canonicalizes `target_type`
      after `check_strong_alias_conversion()`, but its owner branch checks
      `source_type` (and a reference's inner type) without canonicalizing
      aliases. A `Handle` RHS therefore fails both the direct owner and
      referenced-owner tests and reaches `ERR_SUBSCRIPT_OVERLOAD_NOT_FOUND`
      (`0x0C1D`): `Owner assignment: right-hand side must be an owner value,
      another owner variable (move), or null; got type '{}'`.
      Ordinary alias-to-underlying conversion should remain supported; keep
      the strong destination conversion guard and source move/null semantics.
      S2 avoids this unrelated limitation by resetting the original alias
      slot through `resetOwner(slot : int!&) { slot = new int(2); }`.
      That uses existing alias-to-underlying reference adaptation, with no
      replacement owner holder or loss of the source slot's nominal identity.
      Add direct-value and referenced-alias RHS regressions with counted
      destruction/source clearing when fixing assignment; no production
      assignment change is included in the template qualifier-identity fix.

- [ ] **Imported container instantiations can retain an unresolved RTTI receiver base.**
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
      This is distinct from the repaired nested return-identity issue below.
      Keep this regression enabled; do not hide the unresolved base with
      incomplete metadata. Revisit during imported-template RTTI integration.

- [ ] **An owner binding cannot upcast to an imported virtual interface link.**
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

- [ ] **Defaulted/deleted declarations discard explicit exception clauses.**
      In `klang/src/parse/parser_declarations.cpp`, the `-> default` /
      `-> delete` branch of function parsing records the `throws` keyword
      location but does not copy `has_throws_clause` or `throws_spec` into
      the AST declaration. Statically traced, not yet executed:
      `module k; struct Item { Item() throws(MissingException) -> default; }`.
      The unknown exception name is silently absent from the model, instead
      of producing `ERR_THROWS_TYPE_NOT_FOUND` as the corresponding constructor
      with a body does. Preserve the clause and add constructor/assignment
      regressions when fixing this separate default/delete path.

- [ ] **Template instantiation drops redirect target names.**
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

- [ ] **KDI concrete aggregate template values lack structural origin encoding.**
      `kdi_builder::build_template_origin()` in
      `klang/src/model/tools/kdi_exporter.cpp` writes `aggregate_value::dump()`
      into `value_arg` and falls back to an integer `value_type`; its comment
      explicitly calls the dump a placeholder. Add a producer/consumer roundtrip
      for a concrete aggregate-valued template argument, preserving exact type
      and fields, rather than parsing debug text. Audit template packs there
      too: the exporter handles type/value branches but not `is_pack()`.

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

- [ ] **Vector copy self-assignment clears the source before copying.**
      Source review of `libk/libk/src/vector.k`, `operator=(const Vector<T>&)`,
      shows that it calls `clear()` before reading `other.size()` without
      checking whether `other` is the same vector. Reproduce with
      `a : int[1] = {7}; values : Vector<int> = Vector<int>(a); values = values;`:
      the expected size is one, but the implementation leaves the vector empty.
      Runtime reproduction is deferred. The new FFI signature and call-builder
      assignment operators guard self-assignment, so this existing defect does
      not block runtime FFI. Add a sequential-collection regression before
      fixing the general Vector assignment operator.

- [ ] **Vector membership always returns false.**
      `Vector<T>::contains` in `libk/libk/src/vector.k` unconditionally returns
      `false`. For example, `a: int[1] = {7}; values: Vector<int> =
      Vector<int>(a); values.contains(7)` should be true but is false. This was
      found during crypto capability discovery, which explicitly checks values
      instead. Add a sequential-collection regression when fixing membership.

- [x] **Application singleton test now handles the checked `Thread.join()` interruption.**
      Direct reproduction: run `libk-tests-types --reporter compact [singleton]`.
      The test case `Application singleton — activation, inheritance casts,
      duplicate rejection and teardown` fails its `REQUIRE(jit)` with
      `01207`: `Thread.join()` may throw `ThreadInterruptionException`, which
      is neither caught nor declared by the generated `main`; diagnostic
      location is `__app_singleton_lifecycle__.k:94:16` (the existing
      `thread.join()` in `libk/libk/tests/test-application.cpp`). The other
      `[singleton]` test passes. This is exposed by the current KDI importer
      change that preserves imported method `throws_spec`; `k::Thread.join()`
      correctly declares `throws(ThreadInterruptionException)` in
      `libk/libk/src/thread.k:174`. The fixture now catches that exception and
      explicitly asserts no interruption occurred, preserving its former
      success expectation. Retest with `./libk-tests-types --reporter compact
      [singleton]` and the full direct types executable.

- [x] **ListMap/TreeMap imported return specializations retain their lexical origin.**
      Direct reproduction: from `cmake-build-debug/libk/libk`, run
      `./libk-tests-collections-associative --reporter compact`. The executable
      reports 43 cases, 99 assertions, with 15 failed `REQUIRE(j)` assertions.
      Failures are the nine `ListMap<int,int>` tests and six `TreeMap<int,int>`
      tests in `libk/libk/tests/test-map.cpp` (lines 50, 76, 99, 116, 138, 165,
      188, 214, 237, 255, 278, 313, 336, 374, and 403); each generated module reports
      `00E01: Return expression type must be compatible to the expected
      function return type`. HashMap cases pass. Test sources and expectations
      are unchanged. GDB at the return checker confirms incompatible specialized
      return types: the declaration is
      `::k::OptionalConstRef___u_ulmap_uempty_u_u_NEntry_u_uint_u_uint`, while
      the expression is `::k::OptionalConstRef__k_NEntry_u_uint_u_uint&`.
      Both contain `::k::Entry__int__int` as the template argument, but the
      `OptionalConstRef` specializations have different names. This
      was coupled to canonical imported-template/return-type resolution.
      Specializations now retain their defining template, both resolution
      phases use that lexical origin, and canonical identity is assigned before
      resolving children rather than renaming a cached specialization later.
      Producer/consumer and ListMap regressions cover nested return identities.
      The full associative suite passes: 43 cases and 129 assertions.

- [x] **Imported `Shared` member templates were re-exported from concrete hosts.**
      The initial full module run reproduced four `00502: Undefined symbol
      '_block'` failures at `test-module.cpp:167`, `:428`, `:785`, and `:898`.
      The generated KDI separately emitted member-template recipes hosted by
      concrete instantiations such as `k::Shared__k_NModule`; re-materializing
      those methods against an imported aggregate stub lost the host's private
      layout and friend context. `kdi_exporter` now leaves member templates in
      their template aggregate's source/signature and emits standalone hosted
      method recipes only for non-template, non-instantiated aggregates. This
      preserves private access without adding private fields to public KDI
      layout. The focused imported-template regression and the original
      `Application::applicationModule` reproducer pass. The full module
      executable now has 19/20 passing cases; its remaining, unrelated
      `Thread.join()` checked-exception failure is tracked below.

- [x] **Concurrent module-load JIT fixture handles checked interruption.**
      Direct reproduction:
      `cmake-build-debug/libk/libk/libk-tests-module --reporter console
      --success "Application::loadModule — concurrent loads of one file share one Module"`.
      The full module executable now reports 20 cases / 90 assertions, with
      only this case failing at `test-module.cpp:898` (`REQUIRE(jit)`). The
      generated module reports `01207` at line 37 on `th0.join()`: the call may
      throw `ThreadInterruptionException`, but generated `main` neither catches
      it nor declares it. This is independent of the imported `Shared` KDI
      regression. The fixture now catches interruption explicitly and treats
      it as a failure rather than skipping the concurrent-load checks.
      The full module suite passes with the intended identity assertions.

- [ ] **Several full CTest executables exceed the 120-second test budget.**
      The CTest registrations for `klang-tests-gen-virtuality` and
      `klang-tests-gen-functions` timed out at 120.37s and 120.41s respectively;
      direct serial runs completed successfully (660 assertions/144 cases and
      379 assertions/166 cases). The earlier broad CTest run also timed out
      `libk-tests-rtti-exceptions` and `libk-tests-collections-sequential`;
      direct serial reruns completed (537 assertions/141 cases and 337
      assertions/115 cases). Rebalance/shard these registrations so CTest's
      timeout remains meaningful.

- [ ] **Aggregate array brace defaults and heap-construction unwind need lifecycle coverage.**
      Source-only gaps found while fixing default-sized-array receivers:
      `type_reference_resolver::visit_array_init_expression()` in
      `klang/src/gen/gen_expr_memory.cpp` skips null brace slots, and its
      implementation skips them after zero-fill instead of constructing
      aggregate elements. Reproducer: a class with a non-zero default member
      and non-final method, then `values : Value[2] {}; values[0].get();`.
      Omitted trailing slots have the same gap. Separately, the static/dynamic
      `new` array constructor loops in that file do not record and clean a
      successfully constructed prefix or free the allocation when an element
      constructor throws. Add isolated constructor/destructor-count regressions
      for both before extending the plain stack/member/global default-array fix.
      These paths were not runtime-validated during the fluent FFI investigation.

- [ ] **Owner initialization rejects constructor-initialized heap struct arrays.**
      Eight existing positive cases in `klang/tests/test-gen-uniform-array-init.cpp`
      and `klang/tests/test-gen-new-array.cpp` fail with `00D17` during Pass D,
      before code generation. Examples are `pts : Point[2]! = new Point(5,6)[2];`
      and `arr : Item[3]! = new Item[3]{Item(10),Item(20),Item(30)};`.
      Reproduce with `cmake-build-debug/klang/klang-tests-gen-arrays
      "*Uniform array heap static*" --success`, or the existing `new struct array`
      cases covering constructors, inferred sizes, empty slots, reverse
      destruction and scope cleanup. The rejection is the `adapt_type` check in
      `type_reference_resolver::validate_owner_variable()`,
      `klang/src/gen/gen_variable_definition.cpp`, added by commit `05252c1`
      ("fix: adjust base subobjects in owner initializers").
      All eight failures reproduce after a coherent clean-HEAD compiler/stdlib
      rebuild at `ac7a81c`; they are independent of RTTI struct-result handling
      and full-expression temporary-unwind cleanup. Preserve the intended
      base-subobject adjustment when repairing array adaptation. This differs
      from the array default-initialization/construction-prefix issue above.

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

- [ ] **Native non-vtable struct-base owners release an interior allocation address.**
      At `ce28f3a`, an accepted local initializer
      `target : PlainBase! = new PlainMulti();`, where `PlainMulti` derives from
      a prefix struct and `PlainBase`, stores the second base at allocation + 4.
      Passing `target` to an ordinary `consume(value : PlainBase!)` aborts with
      `free(): invalid pointer` (exit 134). GDB identifies `__libc_free` on the
      interior address; emitted IR stores the base GEP and releases through
      `PlainBaseD1Ev_destroy_and_free`. `emit_owner_object_destroy()` in
      `klang/src/gen/gen_helpers.hpp` recovers a complete pointer only through
      virtual destruction. Plain struct allocation in
      `klang/src/gen/gen_expr_memory.cpp` is raw `malloc(sizeof(T))` with no
      complete-object allocation/lifecycle record. The equivalent class-secondary
      base initializer passes, including complete derived destruction.
      Direct call-site owner upcasts separately report `00510` for both shapes;
      the reproducer uses the accepted local initialization, not that call form.
      RTTI-only owner-view metadata does not repair native-created interior owners.
      Preserve native owner/struct layouts and track this ordinary conversion
      defect separately from the dynamic invocation implementation.

- [ ] **Abstract base constructors clear the inherited vptr during derived construction.**
      `implementation_generator::emit_constructor_pre_block()` in
      `klang/src/gen/gen_function.cpp` zero-initializes the entire base subobject.
      Abstract classes have no vtable global (`klang/src/gen/gen_class.cpp`,
      `declaration_generator::visit_class` returns before creating one), so
      `emit_vptr_store()` returns without replacing the cleared vptr.
      A concrete derived constructor installs secondary vptrs before calling
      its base constructor, but restores them only after its entire body.
      Consequently, an inherited virtual call from that body can dispatch
      through null even when the base fields are fully initialized.
      Reproduction: an abstract base with a concrete non-final method and a
      concrete derived constructor calling that inherited method.
      Confirmed by the Application decorator construction IR and debugger:
      the Application base constructor runs before slot 13 dispatch, whose
      receiver vptr is null (`call *0x68(%rax)`, `rax == 0`).
      Stream accessors and installation hooks are intentionally non-virtual;
      fixing their API does not fix this general constructor-dispatch defect.
      Add a compiler virtuality regression before changing constructor vptr
      restoration or abstract construction vtable emission.

- [ ] **Specialized `Expected` static factories reject matching values.**
      In `libk/libk/src/application.k`, calling
      `Expected<Shared<Module>, LoadModuleError>::unexpected(failure)` where
      `failure : LoadModuleError` reports that `LoadModuleError&` cannot be
      converted to the candidate parameter `E&`, even though the receiver
      specializes `E` as `LoadModuleError` and `Expected::unexpected(value : E&)`
      declares that signature. The corresponding `expected(found)` call should
      also be checked. Constructing an `Expected` and calling `setError()` or
      `setResult()` directly is a workaround. Investigate generic static member
      overload resolution/substitution.

- [x] **The aggregate weak-ownership selector exits without a Catch2 report.**
      The native fixture now calls `ensure_libk_loaded()` before its scoped
      `dlopen`/`dlclose` of `libk.so`. Without that pin, the fixture could unload
      libk before the JIT helpers and process teardown finished; preloading
      `libk.so` reproduces the fix. The `[weak]` selector passes with the
      fixture change.

- [ ] **Dependent constructor-call expressions in template functions.**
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

- [ ] **Implicit struct assignment bypasses resource lifetime operations.**
      `klang/src/gen/gen_struct.cpp` generates implicit assignment, but
      `implementation_generator::emit_copy_assignment_operator()` in
      `klang/src/gen/gen_function.cpp` implements it with bare memcpy, without
      releasing the destination's previous contents or invoking the copy
      constructor. Source-inspection finding; this repro has not been run.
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

- Generics (type-erased, single synthesis). Feature overview:
  `doc/spec/language/templates/generic.md`. Model recap: a generic is a template with
  restrictions; its body is synthesised once with every type parameter erased to an opaque
  pointer (today `byte*`), only non-owning addressers (`& * ? +`) may be applied to a
  parameter, and users of the generic keep the concrete types and perform the checks/casts.
    - [ ] **Preserve constraints through erased generic forwarding.**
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
    - [x] **Generic erased-pointee operations.** `generic<typename T> struct Host {
      static clear(value : T*) { *value = null; } }` moves a pointer-sized value through
      `value`, which is only correct for a pointer-like `T`. The generic constraint validator
      now records, per function, the type parameters whose value is read or written through
      an addresser (`*p`, `p[i]`; `&*p` excluded), and every use (instance call, static
      qualified call, callable binding) of a binding that is not pointer/link/view/reference
      is rejected with `0x110A`. Limitation: signature-only imported generics do not carry the
      record in KDI (no format change), so they are not checked.
    - [x] **Generic-host static callables and direct calls (D8).**
      Overload selection, argument checks, return types, callable compatibility and
      `@ffi::CString` validation of `Host<char>::text(&c)` and
      `callable : &(char*):int = Host<char>::text` now use the signature with the type
      arguments substituted (`type_reference_resolver::concrete_generic_signature`); the
      erased symbol is still the call target. When the substitution cannot be fully
      resolved the erased signature is kept.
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
      History: the call `Holder<Dog>(d)` with `d : Dog!` and `Holder(v : T!)` already
      compiled (owner erasure adaptation rules exist in `gen_adapt_type.cpp` and
      `resolvers_type_ref.cpp`); the real defect was that the erased `byte*!` was released with
      a bare `free` (`emit_owner_object_destroy` in `gen_helpers.hpp` only handles struct,
      array and primitive pointees), so the destructor of the owned object never ran.
      Rejected options: a virtual-destructor branch for opaque owners (needs a marker type to
      tell it from a user `byte*!`, and `k::Object`), erasing `class T` to `::k::Object*`, or
      a per-instantiation drop glue (changes layout/ABI).
    - [x] **Member access through an erased parameter** (`v->field`, `v.method()` with
      `v : T*`) is a compile error by design (`0x1108`), in generic aggregates, functions and
      methods. Rejected options: erasing `T` to its `: Base` bound (Java-like), monomorphizing
      generic aggregates (breaks the single-synthesis/KDI signature-only model), structural
      constraints with accessor thunks (needs concepts). The early check in
      `generic_constraint_validator` (`resolvers_generic.cpp`) is based on declared types; the
      remaining cases (e.g. the result of a call, `ident(v)->n`) are rejected by the resolver
      in `gen_expr_member.cpp` with the same diagnostic.
    - [x] **Single synthesis for generic functions and methods** (free functions and methods of
      non-generic classes). Done: `template_instantiator::synthesize_generic_function` builds the
      single erased body (cached under `"<generic_synthesis>"`, named `f<generic>`, weak linkage);
      each use site with concrete arguments gets a body-less *facade* (`signature_only` clone,
      `function::set_erased_target`) that carries the concrete signature for overload resolution
      and type checking, wired by `type_reference_resolver::link_generic_facade` at the four
      instantiation sites of `gen_expr_invocation.cpp`. Invocation codegen redirects a facade to
      its target (same LLVM signature); the facade is skipped by the declaration and
      implementation generators, the KDI exporter and `compiler::verify_mangled_names`. A generic
      body calling a generic with an erased argument works through deduction; the kind/bound
      validation skips erased arguments. Also fixed: deducing `T*` from a pointer *variable*
      (`ident(p)` with `p : Dog*`) used to deduce `T = Dog*` (implicit reference not stripped in
      `deduce_from_types`). Tests: `test-gen-generic.cpp`, `[generic][synthesis]`.
      Still open: an explicit `f<T>(...)` naming a parameter of the enclosing generic is rejected
      as a bare `T` (`0x1101`, validator); a generic method declared inside a generic class still
      instantiates its own parameters like a template.
    - [x] Erased-parameter marker type: `erased_param_type` (a `pointer_type` subclass built by
      `type::get_erased_param()`, tested with `type::is_erased_param`) replaces `pointer<byte>`;
      the 5 copies of `is_generic_opaque_ptr` now use it. It mangles and compares exactly like
      `byte*`, so symbols are unchanged. Dedicated resolver diagnostic for member access on an
      erased type (`gen_expr_member.cpp`, `0x1108`) done.
    - [x] **Cross-module use of generic aggregates.** Done: every generic aggregate is synthesised
      once in its defining module (`type_reference_resolver::visit_namespace`, step 1c, through
      `instantiate_template_aggregate` with erased arguments), so the erased class, its symbols
      and its layout always exist and are exported as a regular KDI aggregate; a new KDI type
      `erased_param` (`kdi_erased_param_type`) carries the erased parameter through the
      signatures (KDI DTO, JSON/CBOR codecs, dump/query/docgen, converter, exporter, specs);
      `instantiate_template_aggregate` resolves an imported signature-only generic to that
      exported synthesis (`get_or_create_imported_aggregate`) and only records the concrete
      arguments. Also added the missing erasure rules for link/view sources (`&d` passed to a
      `T*` parameter) in `compute_cast_weight` and `adapt_from_link/view`. Tests: `test-import-
      templates.cpp` (`[generic]`), `libkdi` JSON/CBOR round trips.
      Also done afterwards: (1) the arguments of a call on a generic aggregate are type-checked
      against the concrete type arguments (`check_generic_call_arguments`; `Box<Dog>::set(&cat)`
      is rejected); (2) no backward compatibility: an imported generic aggregate or method whose
      library exports no synthesis is an error (`0x1109`), the old re-instantiation path is gone;
      (3) generic methods of non-generic classes are exported as signature-only member templates
      (`kdi_template_def.host_fq_name`) plus the erased synthesis `<name><generic>` (regular
      method), synthesised at definition time; the importer attaches the template to the imported
      host and `link_generic_facade` targets the exported synthesis.
      Still open: non-generic member templates (`template<...>` methods of a non-template class)
      are not exported through KDI (`h.method<T>()` on an imported class finds no function).
    - [x] Rebinding a non-null callable from a nullable one (`lnk = fp` with `lnk : +(...)`,
      `fp : *(...)` null) did not trap: the null-check in `operator=` codegen was dead code for
      callables (the callable branch returned before reaching it, and the adapted right-hand side
      hid the source nullability). Fixed in `gen_operators_assign.cpp`; this was the cause of the
      intermittent `klang-tests-gen-functions` failure (`[callable][variance][null]`, test 19).
    - [x] Test time budget: `libk-tests-io`, `libk-thread-io-tests` and `libk-tests-time` were close to
      the 120 s CTest timeout and timed out under VM load; each is now two Catch2 shards
      (`libk_add_test_sharded`), like `klang-tests-import-templates`.
    - [x] Owned members of an aggregate are destroyed automatically in reverse member
      declaration order; null members are skipped after explicit deletion. Regression:
      `klang/tests/test-gen-owner.cpp`, `template owner members are destroyed once in reverse
      declaration order`.
    - [x] **Explicit generic type args in a member method call on a non-generic host
      class** (`obj.method<zoo::Dog>(arg)`). Fixed: the member-call path only used
      `context::resolve_type`, so namespace-qualified types, aliases and enclosing template
      parameters (`pass<U>`) were not resolved. It now shares
      `type_reference_resolver::resolve_explicit_template_arg_type` with the free-function
      path. Tests: `test-gen-generic.cpp`, `[generic][explicit-args]`. Generic
      methods of a non-template host are exported/imported through KDI; non-generic member
      templates (`template<...>` methods) are still not.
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

- [x] **Legacy Unix datagram pathname hazard — resolved and accepted in Lot H.**
  The retired version of `libk/libk/tests/test-io-unix-socket-native.cpp`, case
  `"Unix socket backend: datagram sendTo/connect"`, removed the fixed names
  `/tmp/klang_unix_dgram_recv.sock` and `/tmp/klang_unix_dgram_send.sock`.
  The removed `runtime/network_ffi.c::__k_net_unix_dgram_bind()` also
  unconditionally unlinked its input pathname. A pre-existing file/socket at
  either fixture name was therefore removed before the test owned it. This was
  a source finding, not an executed destructive reproduction. It motivated
  unique fixture directories, removal of only owned paths and safe bind
  semantics. Stream LOT G did not use these paths or auto-unlink.
  Lot H removes the blocking bridge and fixed-path fixture, uses unique
  directories, and assigns pathname ownership only after successful native
  bind. Close/final release checks the created socket identity before unlink.
  `[datagram-channel][ownership]` native/API fixtures preserve existing files
  and verify remote-address release never unlinks a socket. The parent-supplied
  H gate passed 15 native datagram cases and 7 API cases; the latest API replay
  is 7 cases / 35 assertions. This supersedes the historical source-only
  handoff, without claiming a destructive reproduction of the retired code.

- [x] **F2 adopting return prvalue leaks a native handle — resolved with regression acceptance.**
  The supplied Luna trace `f2-count-limit-ref-trace.log` records native creation
  at reference count **1**, the first retain in `FileChannel::decodeOpen()`
  (**1 -> 2**), then publication retains through `IoPromiseCarrier::invoke()`
  and `trySuccess()` (**2 -> 3 -> 4**). Only two FileChannel drops follow
  publication; final wrapper destruction leaves reference **1**, so the fd
  stays open. The native operation ownership accounting is balanced.
  The exact compiler path is
  `visit_return_statement()` setting `_sret_destination`, followed by
  `visit_temporary_construction_expression()` constructing directly in that
  slot and intentionally omitting expression-temporary registration.
  `visit_load_value_expression()` previously recognised a constructor prvalue
  only when `is_expression_temporary(src_ptr)` was true. The untracked sret
  object was consequently treated as an lvalue: its copy constructor retained
  into `lval_copy`, and return lowering overwrote the original sret object
  with the copied aggregate, stranding the adoption reference.
  The source fix recognises a direct constructor expression that actually
  wrote to the saved construction destination, preserving existing copy
  elision rather than registering/destroying the caller's result. Constructor
  calls still use `create_call_or_invoke()`; existing successful-construction
  and argument guards remain responsible for exceptions, with no destructor
  of an incomplete whole object. Aggregate classification is canonicalised
  for by-value loads, copy/move dispatch, constructor temporaries and sret
  result cleanup, including resolved name wrappers in imported template bodies.
  No FileChannel implementation, count assertion, explicit close or native
  reference-count workaround was changed.
  Permanent `[return-prvalue]` regressions cover free/static factories,
  class/struct and template variants, normal lvalue retains, later carrier
  getters, intermediate receiver cleanup, optimised/unoptimised IR, failed
  constructors/copies and cleanup of earlier arguments. The import regression
  exports KDI and instantiates its templates in a separate consumer, using
  project-local artifacts only. Expected final native-style reference count
  is **0**, with no excessive releases; direct factories require **0** copies.
  The source-only implementation task did not run agents/builds/tests/debuggers
  or commits; subsequent Luna validation is separate. The native `[count-limit]`
  fd-closure regression passed **1 case / 28 assertions**, local prvalue coverage
  **1 / 128**, import coverage **1 / 68**, and exceptional/copy-argument coverage
  **3 / 48**. The final serialized F2 gate passed **8/8 compiler CTests,
  752 / 3,050**, and **7/7 libk CTests, 307 / 36,778**; FileFully passed **3 / 24**.
  The original fd-closed assertion is unchanged. Fresh full compiler replay after
  the later Application/friend changes is accepted by the final J coverage
  recorded below; it is separate from these historical F2 measurements.
  Historical focused validation selection (now executed):
  ```
  ninja -C cmake-build-debug -j3 klang-tests-gen-oop-temporary klang-tests-gen-exceptions klang-tests-import-templates
  cmake-build-debug/klang/klang-tests-gen-oop-temporary "[return-prvalue]"
  cmake-build-debug/klang/klang-tests-gen-exceptions "[return-prvalue],[copy-arguments]"
  cmake-build-debug/klang/klang-tests-import-templates "[return-prvalue]"
  ```
  Related compiler gates include all three function shards and the existing
  exception, union, virtuality, template-core and memory-ownership suites
  (**8 CTests**), plus the newly affected OOP temporary/lifecycle suites and
  all three import-template shards:
  ```
  ninja -C cmake-build-debug -j3 klang-tests-gen-functions klang-tests-gen-exceptions klang-tests-gen-types-enums-unions klang-tests-gen-virtuality klang-tests-gen-templates-core klang-tests-gen-memory-ownership klang-tests-gen-oop-temporary klang-tests-gen-oop-lifecycle klang-tests-import-templates
  ctest --test-dir cmake-build-debug -j1 -R '^klang-tests-(gen-functions-shard-[0-2]|gen-exceptions|gen-types-enums-unions|gen-virtuality|gen-templates-core-shard-[0-1]|gen-memory-ownership|gen-oop-temporary|gen-oop-lifecycle|import-templates-shard-[0-2])$' --output-on-failure
  ninja -C cmake-build-debug -j3 libk-tests-io-proactor libk-tests-file-channel-fully
  cmake-build-debug/libk/libk/libk-tests-io-proactor "[count-limit]"
  cmake-build-debug/libk/libk/libk-tests-io-proactor "[file-fully]"
  ctest --test-dir cmake-build-debug -j1 -R '^libk-tests-file-channel-fully$' --output-on-failure
  ```
  Re-run any failing focused selector with `-s` before reporting detailed
  errors. The original `[count-limit]` fd-closed assertion is the integration
  acceptance criterion and must remain unchanged.

- [ ] **Prepared native operation wrapper allocation cleanup gap - source finding, not verified.**
  `libk/libk/src/io/io_operation.k::prepareOperation<T>()` obtains a retained
  native request from `__k_io_prepare_request()`, then returns
  `new IoOperation(native)` without a cleanup guard for wrapper allocation
  failure. If that allocation throws, the raw pointer has no K owner and its
  native observer reference, buffer lease, handle and callback carrier can be
  stranded. `IoOperation::current()` and `unsupportedOperation<T>()` have the
  same retain/create-then-wrap shape. This predates F2 and is nonblocking for
  its normal preparation/error paths; it was not changed in the source-only lot.
  Bounded reproduction: inject failure into the K allocation backing
  `new IoOperation` immediately after native preparation succeeds, catch
  OutOfMemory, then inspect the buffer lease and native callback drop counter.
  Expected cleanup is no remaining lease and exactly one carrier drop.
  No allocation-failure injection, build or test was run.
  Preparation also allocates a callback carrier before calling the native
  factory, then throws OutOfMemory on a null native result. Carrier ownership
  on that native-null path needs the same failure-injection audit; neither
  path is claimed repaired by ordinary successful-operation gates.

- [x] **LOT F1 acceptance green - superseded by the parent gate supplied on 2026-10-04.**
  The parent reports **8 compiler CTests + 5 libk CTests** green, plus the
  original callback **10**, EventLoop/Future **27**, resource adoption **47**
  and Expected class lifecycle **14** assertions. F2 may proceed. The notes
  and former pending commands below are historical, not current blockers.
  F2 is also accepted; see its stdlib tracking entry. Current resource/callback
  gates retain **47** adoption, **14** Expected lifecycle, **10** callback and
  **27** EventLoop/Future assertions. The real-carrier replay passes **38**
  assertions, and owner-delete/capture-free/union/ABI regressions are green.
  The following source diagnoses and failed counters are historical, not
  unresolved F1 blockers. The saved
  `f1-nested-lambda-gate-*` Luna logs validate the declaration-owner ABI repair:
  the original EventLoop Future/FileChannel case now passes **27/27** assertions.
  Both real-carrier callback modes report state **1**, stage **4**, native
  claim **1**, and no exception. The captured carrier mode passes; only the
  capture-free mode returns **-3** at its strict final lifecycle gate
  (`13/14` assertions overall). Resource adoption remains **47**, Expected
  class lifecycle **14**, copy arguments **28**, polymorphic union destruction
  **11**, and the original callbacks **10**, all passing. These results
  supersede the earlier `25/26` EventLoop failure and pending ABI validation.
  Two newly added fixture blockers received bounded source-only corrections:
  - The global `[capture-free-owner]` initializer failed with diagnostic
    **00312** on `const[]`. It now uses the already accepted fresh capture-free
    `[](value : int):int` function pointer. Namespace/free-function, static
    member, constructor, and nested member-block coverage is unchanged.
    The separate deferred aggregate-argument regression already passed.
  - The carrier's false-mode lifecycle failure has a concrete saved IR cause:
    `f1-iodone-investigation-carrier-rerun.log:24410-24418` clears `probe`,
    calls only `free`, and skips `~Probe`; captured-field cleanup instead calls
    `ProbeD1Ev_destroy_and_free`. `emit_owner_object_destroy()` classified raw
    allocation types, so a resolved name wrapper could miss the struct branch.
    It now canonicalizes the allocation type before destructor dispatch,
    reusing the existing destroy-and-free/unwind path. `[nested-owner-delete]`
    isolates a local struct owner inside an owned lambda, immediate destructor
    count **1**, source clearing, null re-delete, and no second drop at scope
    exit. Carrier getters and INFO now expose pre-delivery/final closure drops,
    live/drop/invalid payload counts, callback count, the saved validity flag,
    and the actual K boolean mode. Both modes still require exactly one Probe
    drop, zero live payloads, two payload drops, and zero invalid payloads.
  No agent, build, test, debugger, or commit was run for these corrections.
  Their later acceptance is green; these failed counters are retained as
  historical evidence only. Earlier `f1-layout-gate-*`,
  `f1-void-union-gate-*`, and investigation logs document the historical causes
  and passing fixes below, not validation of this new cleanup correction.
  - `gen_class.cpp::fill_secondary_vtables()` now resolves virtual/transitive
    collector offsets from the final LLVM DataLayout instead of retaining the
    materializer's field-size estimates. The saved lifecycle GDB trace reaches
    `FileChannel::close(..., ExecutorLease&)` through `_thunk_adj64`; this path
    previously corrected only `__base_X__`, not `__vbase_Channel__`. The final
    offsets also replace the existing exported secondary-vtable metadata.
    Static decoding of the existing `libk.kdi` confirms the mismatch:
    `Object={ptr}` is 8 bytes, `Channel={ptr,Object}` is 16, and
    `ReadableChannel`/`WritableChannel={ptr,ptr,Channel}` are 32 each.
    `FileChannel={ptr,ReadableChannel,WritableChannel,ptr,Channel}` therefore
    places the live Channel at **80**, while its metadata and crashing thunk
    use **64** (each intermediate was estimated as three pointers / 24 bytes).
    `[interface-owner-dispatch]` checks both overloads, owned callbacks/results,
    a copied class value, and shared state through all three diamond interfaces.
    The real `Channel&.close(completion, lease)` fixture remains unchanged.
  - Union assignment now uses the existing null-vptr lifetime guard before
    treating a tagged, zero-filled class alternative as constructed. The extra
    `ResA` destructor came from destroying default zero storage on the first
    assignment. The polymorphic union regression still requires **11**, not 12.
  - Constructor unwinding tracks successful base/member initialization and
    destroys only completed subobjects in reverse initialization order, without
    invoking the incomplete enclosing destructor. `[constructor-members]`
    requires catch codes 922/923, zero live tokens, five token drops, final
    destruction order 1, and only one complete Payload destructor.
  - The original `[copy-arguments]` fixture now explicitly deletes its owned
    token in `~Payload`; normal owner-member deletion is not implicit. All
    original intermediate/final counts remain unchanged. Getter diagnostics
    expose catch-time and final counters if either function still returns 0.
    Expected's class-resource fixture reads `other.state` into a mutable local
    pointer; neither const-pointer semantics nor access visibility was relaxed.
  - The EventLoop Future fixture now reports stages 1-13, caught/cause codes,
    and task publication result. Stage 3 is open/get, 5 force/quiescence,
    7 write/get, 9 read/get, 11 EOF/get, 12 closeSync, and 13 publication.
    Stage 0 distinguishes failure before task entry. Its existing return/file/
    callback assertions are unchanged; native snapshots establish success
    before delivery, and the later Luna evidence identifies the callback ABI
    mismatch below.
  Historical source diagnoses (latest acceptance status is recorded above):
  - **Diamond owner dispatch — valid void callable signature, not another offset fix.**
    `!(int)` means an owned callback taking an int and returning nothing
    (`doc/spec/language/functions/callables.md`, section 3). The saved
    `f1-final-probe-diamond.log` pre/post-optimization IR emits both void lambdas
    as `define ptr ... ret ptr undef`. In the permit overload, `callable.join`
    frees that undefined pointer before allocating the real four-byte Result.
    The newer GDB memory trace stops at free `0x7c04bca2f3a0`, after the callback
    observed 176; the copied Middle is stack allocated and its Channel adjustment
    is 88. `gen_expr_invocation.cpp` was borrowing the enclosing function's
    `Result!` return whenever an indirect callable's return was null, then
    mutating the interned signature. Both ordinary and pointer-to-member
    invocation now consume the declared return unchanged. This keeps the
    diamond fixture, owners, cleanup, and prior secondary-vtable fix intact.
    `[void-callable-return]` adds a minimal owned callback and a void member
    function pointer called from owner-returning functions; both returned
    objects must still be destroyed exactly once.
  - **Expected class lifecycle — embedded union members were omitted from cleanup.**
    `f1-final-probe-expected-rerun.log` reports first stage 11, mask 7168
    (stages 11–13), refs(result/error)=3/1, releases=5/2, copies=7,
    assignments=2, drops=5 and invalid=0. Stages 7–10 passed: getters each
    increment refs once and the first getter's local is cleaned up. Expected's
    copy constructor makes two copies (getter local `r` and stored result);
    destroying `r` removes one reference, leaving exactly its stored reference
    legitimately live until scope exit.
    Storage is a union `struct_type` with no aggregate owner. Previously,
    `finalize_aggregate_destructor()` only inspected aggregate-owned fields,
    and `emit_destructor_cleanup()` likewise skipped union members. Thus
    neither default nor copy construction made Expected clean up its Storage.
    The finalizer now detects non-trivial union alternatives, and enclosing
    member cleanup calls the existing discriminant/null-vptr guarded union
    cleanup. `Expected.k`, all 13 invariant stages, and their counts are unchanged.
    `[union-member-cleanup]` isolates empty/copy-empty, an active copied template
    holder, a by-value getter, and final zero references / four drops.
  - **Future publication inside an EventLoop task — capture-free callback has a phantom `this`.**
    `f1-final-probe-eventloop-rerun.log` records task stage 13, publication=1,
    caught=0, transfer=1, host stage 5 and runOnce=1. Return -1 comes from
    the force callback's false `IoResult<IoDone>.hasResult()`, not the outer
    progress gate or an exception. No native error kind/errno was saved.
    Static ordering in `io_operation.c::k_io_operation_on_kernel_completion()`
    unlinks a handle operation before publishing QUIESCENT; therefore, after
    successful waitQuiescent, the later close cannot find that force operation
    in its inflight cancellation list. Its observer destructor does not cancel.
    Do not reorder close or assume a broken Expected discriminant without data.
    The fixture now snapshots fd/isOpen before force; operation stage/error kind/
    errno/bytes after quiescence; callback hasResult/hasError, error kind/errno/
    bytes; and `IoOperation::current()`'s native stage/error/bytes at delivery.
    Callback state 1 is success, 0 is an error, -1 is neither, -2 is not invoked.
    `f1-resumed-completion-20261004-filechannel-future-eventloop-focused.log`
    and `...-rerun-detailed.log` now record task stage 13, publication=1,
    caught=0, host stage 5, transferred=1, and runOnce=1. Force fd/open is 4/1;
    quiescent stage/kind/errno/bytes is 2/0/0/0; callback native snapshot is
    3/0/0/0. Callback state/kind/errno/bytes is -1/-1/-1/-1: neither result nor
    error, not a filesystem failure or cancellation.
    Source inspection does **not** prove missing empty-payload activation:
    `gen_operators_assign.cpp::visit_simple_assignation_expression()` stores
    the new discriminant after constructing a struct alternative independently
    of its byte size. Its null-vptr guard applies only to vtable-bearing types;
    `IoDone` is an empty struct without one. Scalar/overload fallback paths
    likewise update the discriminant. `IoCallbackCarrier<T>::invoke()` calls
    `setResult(value)` before claim and completion; a contained decode exception
    instead calls `setError(error)`. Do not change these paths on speculation.
    `[io-done-result]` in `test-expected.cpp` isolates default/copy-empty,
    setResult, explicit copy, getter round-trip, owned by-value completion,
    error copy/switch, repeated activation, and two empty alternatives.
    `[io-done-carrier]` in `test-io-foundations-api.cpp` invokes the real carrier
    after an enclosing owned EventLoop task, native Future operation, and
    guarded class-union subobjects have been destroyed. It checks both free
    and captured completions, native resource claim, strict hasResult, copied
    result/getter, and once-only closure/payload destruction. Native claim
    separates producer progress from the callback's by-value copy.
    Luna's `f1-iodone-investigation-carrier-rerun.log` reproduces the failure
    through the real carrier: the capture-free branch fails, the captured
    branch passes, and 13 of 14 assertions pass overall. The saved model/IR
    declares the inner capture-free `__lambda_3` as an instance member of the
    outer owned Task closure. Its target accepts `(ptr this, Expected value)`,
    but its callable is `{lambda_fn, null}` and the free dispatch branch calls
    it with only `(Expected value)`.
    `f1-iodone-investigation-filechannel-args.log` confirms this on the original
    native path through `libk.so::IoCallbackCarrier<IoDone>::invoke`: the carrier
    contains a non-null function and null context; callback entry has `rdi=1`,
    `rsi=0`. The success tag is consumed as the unintended `this`, so the
    callback reads an empty Expected. The original fixture still passes
    25 of 26 assertions, reaches task stage 13 without an exception, and records
    native force SUCCESS. Captured callbacks correctly bind and pass a
    non-null context; no Expected activation or carrier workaround is needed.
    The exact source error is in
    `model_builder.cpp::visit_lambda_expression()`: static classification used
    `current_context_content<aggregate>()`, whose definition in
    `model_builder.hpp` examines only the top lexical context (a function or
    block here). The existing `decl_owner` search already finds the aggregate
    through arbitrary intervening contexts. The repair tests that actual
    declaration owner when adding `static`, leaving namespace targets free,
    all capture-free bindings context-null, and capturing targets bound.
    Neither the context helper's semantics nor `gen_callable`'s ABI changed.
    `[capture-free-owner]` in `klang/tests/test-gen-lambda.cpp` adds permanent
    model/runtime coverage for namespace/static-member initializers, free
    functions, constructors, deeply nested member blocks, and an owned Task
    that creates a deferred owned callback. The latter checks by-value
    `Expected<Done,int>` and two-int aggregate arguments after the outer closure
    has dropped, with genuinely captured and capture-free callbacks, non-void
    returns, source-slot clearing, once-only drops, and exception cleanup.
    The latest nested-lambda gate validates the deferred callback case and the
    declaration-owner repair on the original FileChannel path.     The global initializer correction and `[nested-owner-delete]` case
    subsequently passed their regression gate.
    Both existing fixtures opt into `KLANG_F1_DUMP_IR=1`, as does the unchanged
    original FileChannel fixture.
    Original publication, deferred callback, file content, and result assertions
    remain strict. No empty Expected may be treated as fabricated success.
  Historical focused Luna validation selection (subsequently accepted):
  ```bash
  ninja -C cmake-build-debug -j3 klang-tests-gen-functions libk-tests-io-foundations-api libk-thread-io-tests
  cmake-build-debug/klang/klang-tests-gen-functions "[capture-free-owner],[nested-owner-delete]"
  cmake-build-debug/libk/libk/libk-tests-io-foundations-api "[io-done-carrier]"
  cmake-build-debug/libk/libk/libk-thread-io-tests "FileChannel primitives: Future publication progresses while EventLoop waits inside a task"
  ```
  Every failing selector must be rerun by exact test name with `-s`.
  The prior passing union activation/destruction, diamond, Expected class,
  void-callable, copy-argument, resource-adoption and callback fixes are unchanged.
  Preserve all carrier and FileChannel assertions; do not add phantom captures
  or treat an empty Expected as success.
  KDI impact checklist for this F1 cleanup patch only: DTO updated **no**;
  JSON updated **no**; CBOR updated
  **no** (unchanged fields); exporter alignment checked **yes**; converter and
  tooling execution validated **no**; regression added **yes**; format spec
  update **no** (no format change, schema version remains 0.1).

- [ ] **Member destructor order — separate nonblocking static finding.**
  `gen_function.cpp::emit_destructor_cleanup()` collects members from
  `st->variables()`, a name-sorted `std::map` (`model_element.hpp`), then reverses
  that list instead of declaration order. Repro: declare destructible member
  `z` before `a`; cleanup emits z then a instead of a then z. This predates the
  F1 union-member repair and does not affect its one-member Expected/Holder
  fixtures. No execution or unrelated ordering change was made here.

- [ ] **Constructor member initializers run in name order, not declaration order.**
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

- [ ] **Designated constructor-form initialization ignores pointer-like members.**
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

- [ ] **Uniform array initialization ignores pointer-like elements.**
  Source-backed finding, not yet executed: the uniform branches of
  `gen_expr_memory.cpp::visit_array_init_expression()` and array `new` handle
  struct constructors and primitive values but omit pointer, link/view and
  owner element types. A uniform declaration `values : T(args)[N]` with such
  an element type leaves the elements empty and never evaluates `args`.
  Reproduce with a pointer-producing argument that increments a counter, then
  check the counter and array entries. An isolated repair must preserve
  per-element evaluation, owner transfer and partial-construction cleanup.

- [x] **Targeted import/resolution follow-up — repaired and regression gates accepted.**
  Later enum/Writer/member-main/source-emitter/private-prelude regressions
  passed; all six function/import-template shards passed within the unchanged
  120-second budgets. The source-only handoff and its commands below are
  historical, not current pending acceptance.
  The saved `compiler-import-kdi-import-templates-shard-0-rerun.log` and
  `compiler-import-kdi-verifier-gdb-ir.log` show synthesized
  `Application::main():int` allocating `Box<int>` but emitting neither `set(42)`
  nor `get()`, then `ret void`. This is not an entry-point return-type override:
  `resolve_instantiated_aggregate()` called `visit_aggregate()` directly,
  bypassing `visit_klass()`'s LLVM vtable typing; virtual call emission returned
  no value when the vtable type was missing. It now uses the aggregate visitor.
  The original consumer fixture is unchanged; `[member-main]` additionally
  covers a typed ordinary member `main` and a derived template-base call chain.
  Rooted member-reference owners now retain the root token in callable-parser
  lookahead. The source-emitter roundtrip checks owner identity and all existing
  ABI/privacy/throws assertions remain; the already-parsed private prelude's
  expected exception spelling is updated to canonical `::k::Exception`.
  Writer's two inherited return contracts have distinct slots, not a same-owner
  `narrow -> wide` chain. The fixture now checks both base contracts and first
  declaration lookup, plus real dispatch to a `FinalWriter` override of the
  broad slot through a `FilterWriter&` receiver and bound callables. Production
  Writer lookup, covariance checks and vtable construction are unchanged.
  No build, test or debugger was run in that implementation task. Its handoff
  requested Luna build
  `klang-tests-import-templates`, `klang-tests-gen-resolution` and
  `klang-tests-gen-functions`, run `[member-main]`, `[consumer-inst]`,
  `[source-emitter]`, the private callback-prelude case and `[writer-overrides]`,
  then rerun all six function/import-template CTest shards before closing.
  Historical follow-up commands (Luna only, serial):
  ```bash
  ninja -C cmake-build-debug -j3 klang-tests-import-templates klang-tests-gen-resolution klang-tests-gen-functions
  cmake-build-debug/klang/klang-tests-import-templates "[member-main],cross-module template — class template consumer instantiation,[source-emitter],import template — private callback preludes preserve native ABI and privacy"
  cmake-build-debug/klang/klang-tests-gen-resolution "Member lookup:*,Reference variable bound to wrong type must be rejected"
  /usr/bin/ctest --test-dir cmake-build-debug -j1 -R '^klang-tests-(gen-functions|import-templates)-shard-[0-2]$' --output-on-failure
  ```
  If a focused selector fails, rerun the failing test name with `-s`; if a shard
  fails, rerun only that CTest entry with `-V --output-on-failure` and then run
  its failing Catch2 test name with `-s`. The six-shard command must be green
  after repairs; earlier runs are not validation of this patch. Use the system
  CTest executable because the saved Python-wrapper invocation failed to import
  its `cmake` package.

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
  `e787c894` (both March 8, 2026): this normalization mismatch predates the
  current callback changes.
  This routes to existing producer/validator normalization and abstract-metadata
  rules, not JSON/CBOR loss or callback-private-dependency serialization. Do not
  normalize the entire format in this callback fix. Consumers use
  `kdi_type_converter.cpp::convert_aggregate_ref()`'s context/namespace lookup,
  not the validator's exact type-table comparison, and the LLVM importer skips
  empty definition fragments while reconstructing method signatures from DTOs.
  Thus successful consumers do not prove that validator/exporter contracts agree.
  A baseline artifact comparison remains necessary before attributing every issue
  to pre-existing behavior; this triage does not claim such a comparison was run.

- [x] **Template lifecycle/overload/late-body repairs — accepted by later foundation gates.**
  Local/imported overloads, free-template closures and late carrier enum
  comparisons passed their regressions. The foundation API's later gate is
  **19 / 216** and executor **16 / 48**; six function/import shards and the
  F2 compiler replay are green. Historical source-only handoff follows.
  `gen_function.cpp` and `gen_constructor.cpp` now keep body typing and fallback
  initialization single-shot within one type-reference pass. Preserve the lifecycle
  regressions' exact expectations: `220`/`222`, and one construction/drop per nested
  payload (historical results were `420`/`422` and four constructions).
  `gen_expr_invocation.cpp` instantiates every explicit function-template overload
  from its own declaration-owned cache; the old free-call branch selected the first
  template and discarded the rest, rather than sharing a function registry entry.
  Type-qualified static calls now finish body typing in the current resolver.
  `template_instantiator.cpp` roots free instance names at creation, including
  dependent free lambda targets. `resolvers_aggregate.cpp` consults imported type
  provenance without discarding a concrete declaration context in the same namespace.
  `k_source_emitter.cpp` emits rooted dependency types and reconstructs concrete
  aggregate template arguments instead of emitting unmaterialized `Result__...`
  names. Private declaration visibility is unchanged. Existing regression assertions
  remain intact; overload declaration-order, rooted lambda-name, canonical native-local
  type, and emitted template-argument assertions were added.
  Minimal combined validation commands (one process at a time, Luna only):
  ```bash
  ninja -C cmake-build-debug -j3 klang-tests-gen-templates-core klang-tests-gen-functions klang-tests-import-templates
  cmake-build-debug/klang/klang-tests-gen-templates-core "Template value members are constructed and destroyed exactly once,Nested template value destruction propagates after releasing owned state,Template carrier resolves enum comparisons before body types,Template lifecycle body symbols preserve synthesized initializers,Nested and base template bodies resolve qualified enum symbols,Template union Kind is declared before body symbol catch-up,Invalid enum entry in instantiated body reports a symbol diagnostic,*Template-qualified static call Type<T>::fn(args)*"
  cmake-build-debug/klang/klang-tests-gen-functions "[free-template-capture],Lambda: explicit generic execute selects owning free and UCS overloads"
  cmake-build-debug/klang/klang-tests-import-templates "import template execute preserves every same-named overload,import template private native handles and nested result callables use lexical types,private FFI source — callable addressers and contracts reparse"
  ```
  Re-run failing selectors with `-s` before diagnosing further. No build/test/debugger
  was run for this batch; a clean whitespace check is not executable validation.

- [x] **Historical deferred foundation failures — resolved by subsequent scoped repairs.**
  Enum qualification, legitimate Writer contracts and imported class-template
  vtable typing passed their regressions. Callable-sequence corruption was
  traced to native fatal-exception underallocation and repaired using complete
  ABI layouts; imported layout **25** and repeated JIT **104** assertions,
  the five-case callable sequence, and full functions **182 / 669** passed.
  This evidence does not resolve the separate unconfirmed I/O allocator
  diagnostic above. Historical failures:
  Writer fixture: `test-gen-resolution.cpp`, "Member lookup: generic Writer
  redeclarations select the final covariant override", rejects binding
  `FilterWriter::write` to `&(const char[]&):Writer&` with `01306` because
  `OutputStream__char` does not derive from `Writer`.
  Enum homonyms: `test-gen-enum.cpp`, "Enum return casts resolve lexical homonyms
  instead of a global Visibility", reports `00F03` for
  `::k::reflection::nested::Visibility` and `::k::Visibility` both mangling to
  `10Visibility`. Compiler-host corruption: the callable non-null argument sequence
  in `test-gen-callable-basic.cpp` aborted with `double free or corruption (!prev)`,
  recorded in `resumed-foundations-functions-import-full-ctest-20261003T0958.log`
  and its existing single/sequence debugger logs. Investigate these separately;
  do not weaken fixtures or infer a host-allocator fix from the lifecycle guards.

- [x] **Free-template owning closure mangling — accepted by the later foundation replay.**
  Local/imported free-template owner closure regressions and all six
  function/import-template CTest shards subsequently passed. The failure
  description below records the earlier implementation-only handoff.
  The existing case "Lambda: free template owner captures use concrete closure
  constructor types" in `klang/tests/test-gen-lambda.cpp`
  (`[free-template-capture]`) previously failed with an empty mangled name for
  `__lambda_44__int`. It constructs a returned owned closure that captures an
  owner inside a free template function. The imported overload-set correction
  does not establish a fix to that closure declaration/mangling path. Keep both
  the local and imported `[free-template-capture]` cases in Luna's follow-up;
  neither was run or rewritten in this implementation-only batch.

- [ ] **Exceptional deallocation through polymorphic base owners needs ABI evidence.**
  `emit_owner_object_destroy()` in `klang/src/gen/gen_helpers.hpp` obtains the
  complete allocation pointer from the virtual destructor's normal return.
  On a destructor exception that return value is unavailable. This batch makes
  the call unwind-aware and clears the owner before it, but cannot safely free
  a nonzero-offset base pointer on the exceptional path without additional ABI
  information. This is a pre-existing, source-level suspicion affecting
  ordinary owner cleanup as well as partial union cleanup; it has not been
  reproduced or fixed. Candidate repro: own a multiply-derived object through a
  secondary base, let its destructor throw inside `try { delete owner; }`,
  then check both catch continuation and allocation release. Non-virtual struct
  destroy/free and closure environment release now have exceptional cleanup;
  do not infer the same allocation guarantee for polymorphic base owners or
  arrays whose element destructor throws.
  The shared exceptional exit in `get_or_create_closure_drop_function()` also
  frees the environment without walking remaining captures. Follow-up repro:
  capture two owners with counted destructors, make the first capture destroyed
  in reverse field order throw, and verify whether the other capture is
  destroyed. The single-owner carrier regression does not establish complete
  multi-capture exceptional cleanup.

- [ ] **Dynamic downcasts to an intermediate class require hierarchy matching.**
  Static inspection of `implementation_generator::emit_dynamic_cast()` in
  `klang/src/gen/gen_expr_cast.cpp` shows that it compares the object's
  most-derived RTTI pointer directly with the target RTTI pointer. For
  `class A {}; class B : public A {}; class C : public B {};`, an `A*` pointing
  to a `C` cannot consequently be recovered as `(B*) a`: the two RTTI pointers
  differ even though `C` derives from `B`. A concrete example is an
  `ExecutionException::getCause()` referring to `ClosedChannelException`,
  cast to `IOException*`. The I/O taxonomy regression now downcasts to each
  concrete exception before reading its metadata; lazy imported RTTI declaration
  does not fix hierarchy matching or virtual-base address adjustment.
  Also, the existing nullable-source path still loads a vptr from null for a
  non-fatal pointer/view target (see its in-code TODO). Neither runtime case
  has been re-run in this implementation-only batch.

- [ ] **Imported-template sibling friend lookup — independent coverage still unconfirmed.**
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

- [ ] **KDI function prototypes still contain definition-only LLVM syntax.**
  Static inspection of the current `cmake-build-debug/libk/libk/libk.kdi` with
  `kditool json-dump` shows `Vector<k::io::file::AnyFileSystemEntry>` constructors
  exported as `define linkonce_odr void @...(ptr %this, ptr %other) comdat`,
  without a body or COMDAT declaration. `llvm_fn_prototype()` in
  `klang/src/model/tools/kdi_exporter.cpp` trims a printed definition's first
  line rather than producing a standalone `declare`; parsing it in
  `context::declare_llvm_function_from_def()` fails and import falls back to
  deriving the ABI from K metadata. Completing forward-referenced signature
  metadata fixes the current null-parameter blocker, but does not restore
  fidelity to the stored LLVM prototype. Reproduce by exporting a concrete
  template constructor, inspecting its `llvm_def`, and passing that snippet to
  LLVM's IR parser. No new build or executable reproduction has been run.

- [ ] **Imported LLVM nominal short-name collisions (separate from alias binding).**
  `symbol_resolver::visit_aggregate` in `klang/src/gen/gen_struct.cpp` creates
  `struct_type` with `get_short_name()`; distinct producers can consequently export
  incompatible `%Error` or `%IoError` layouts. The importer correctly rejects these
  with Error `00F05`, before declaration-origin/alias resolution can be exercised.
  Reproduce with two libraries declaring top-level `struct Error { code: int; }`
  and `struct Error { padding: long; code: int; }`, then import both; alternatively
  import a producer's `IoError { code: int; }` alongside auto-imported `k::io::IoError`.
  Detailed existing evidence is in `import-templates-rerun.log` (Error `00F05` for
  `aliasconsumer.k` and `tplaliashomonyms.k`). The scoped KDI alias regressions now
  use distinct producer DTO names while retaining identically named consumer
  shadows and homonymous aliases. Do not interpret those fixtures as a fix to
  LLVM nominal interning; that requires separate ABI/name-compatibility work.

- [ ] **Function `throws` aliases need lexical resolution (static finding, not run).**
  The raw-name branch in `type_reference_resolver::visit_function`
  (`klang/src/gen/gen_function.cpp`, `get_throws_spec_raw()` handling) creates a
  context unresolved type and then falls back only to aggregate/import lookups.
  Unlike callable-component resolution, it does not use the lexical alias lookup.
  Candidate repro: `alias Failure: k::Exception; fail(): int throws(Failure);`
  with the stdlib resolver enabled. Confirm the expected `ERR_THROWS_TYPE_NOT_FOUND`
  before changing that independent path. Native-prelude coverage keeps the function
  contract `throws(k::Exception)` and tests alias canonicalization in its callable
  component instead, so this does not block the scoped dependency export changes.

- [ ] **Strong typedefs in imported `throws` contracts bypass call checks
  (static finding, not run).** `get_exception_aggregate()` in
  `klang/src/gen/gen_statements.cpp` accepts `struct_type` but does not unwrap
  `alias_type`; `check_call_contract()` skips entries it cannot identify.
  Reproduce with a KDI constructor `throws_spec` containing an `alias` reference
  to a typedef of an exception, then call it from a function declaring only an
  unrelated exception. The import must preserve the typedef, but the call
  checker must still recognize its underlying exception type.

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
  has not been run; unrelated to the free-template `runner` capture fix.

- [x] **Parameterised alias declaration-scope correction — accepted by later alias/import gates.**
  Full aliases passed **83 / 356**, imported callable aliases/typedefs **11 / 11**
  and native-alias import regressions **6 / 207**. Declaration/default/use-site
  provenance and private ABI coverage are green. This does not close the
  separately tracked hidden imported-template homonym extension below.
  Implemented in `klang/src/gen/resolvers_scope_lookup.cpp`,
  `scope_lookup::resolve_alias_template()`: explicit template arguments retain
  use-site resolution, while defaults and the substituted target resolve in the
  declaration scope. Arguments
  belong to the use site, but non-parameter names in the target must resolve in
  the alias declaration's scope, as `materialize_alias_type()` already does.
  Repro: `template<typename T, typename E> struct Pair { value:T; error:E; }`
  followed by `namespace definitions { struct Error {} template<typename T>
  alias Result : Pair<T, Error>; } namespace consumer { struct Error {}
  result : definitions::Result<int>; }`. The result must use
  `definitions::Error`, not `consumer::Error`. Imported aliases additionally
  need their original declaration scope preserved across KDI re-parsing.
  Permanent regressions are in `test-gen-alias-template.cpp` and
  `test-import-templates.cpp`, including defaults, consumer shadows, canonical
  callable parameters, re-export, and two homonymous imported alias families.
  Builds and reproductions were not run in that source-only correction task.
  Its historical carrier `00924` failures subsequently passed the alias gate.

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
  reproduction has not been run; unrelated to the forward-base executor fix.

- Known generic call-site limitations (found by Phase 12, tracked for future fix):
    - [ ] **Generic constructor call with owner `T!` argument.** Symptom: instantiating a
      generic class whose constructor takes `T!` (owner) with a concrete `ConcreteType!`
      argument at the call site fails to compile. Root cause: the "uniform synthesis" model
      erases every generic type parameter `T` to `byte*` in the synthesized body, so a
      constructor parameter declared `v : T!` becomes `v : byte*!` in the emitted IR. The
      call-site overload resolver then tries to implicitly convert the caller's
      `ConcreteType!` (owner of a concrete aggregate) to `byte*!` (owner of an opaque byte
      pointer) and there is currently no adaptation path for owner-to-opaque-owner
      conversion (unlike plain pointers, where `ConcreteType* → byte*` already has an
      adaptation rule). Fix direction: extend `adapt_from_owner` / `gen_adapt_type.cpp`
      with an owner-erasure conversion symmetric to the existing pointer-erasure one, and
      make sure the destructor/move semantics of the erased `byte*!` correctly delegate to
      the concrete type's real destructor (needed because owners run cleanup code, unlike
      raw pointers). Repro: `test-gen-generic.cpp`, "Known-limitation: generic constructor
      with owner arg at call site" (`[.][generic][known-limitation]`).
    - [ ] **Member access on `T*` inside a generic body.** Symptom: inside a generic
      class/function body, writing `v.field` where `v : T*` fails to compile — this is a
      deliberate by-design restriction, not a regression. Root cause: the "uniform
      synthesis" model compiles the generic body exactly once, with every type parameter
      erased to `byte*` (an opaque pointer with no known fields), so the generated IR has no
      layout information to resolve `.field` against. Concrete field access can only happen
      where the concrete type is known, i.e. at the call site, outside the generic body.
      This is an architectural trade-off (single compiled body reused for every
      instantiation, vs. per-instantiation monomorphization like C++ templates) rather than
      a bug — proper support would require either (a) monomorphizing generic bodies per
      concrete type argument (large change: multiplies codegen work and drops the "compile
      generic body once" invariant relied upon elsewhere), or (b) a constrained-generics /
      concept system that lets the body describe the subset of `T`'s layout it needs (e.g.
      "T has field `x : int`") and synthesizes per-field accessor thunks — effectively a
      lightweight vtable-of-accessors passed alongside the erased pointer. Both are
      substantial, cross-cutting designs; recommend scoping as a dedicated future phase
      (concepts / type traits, already listed above) rather than a point fix. Repro:
      `test-gen-generic.cpp`, "Known-limitation: member access on generic T* in generic
      body" (`[.][generic][known-limitation]`).
    - [ ] **Explicit generic type args in a member method call on a non-generic host
      class** (`obj.method<Dog>(arg)`). Symptom: calling a generic *method* of an
      otherwise non-generic host class/struct with an explicit type argument list fails to
      resolve `Dog` as a type argument. Root cause (to be confirmed by deeper
      investigation, not yet root-caused to the same depth as the two items above):
      overload resolution for member-function calls in `resolvers_type_ref.cpp` /
      `gen_expr_invocation.cpp` appears to special-case explicit template argument lists
      primarily for calls where the *enclosing aggregate itself* is generic (so the
      argument-list parsing/binding path is wired through the aggregate's own template
      parameter substitution machinery); when the host class is a plain non-generic
      class but only the *method* is a generic (`generic<class T> method(...)`), the
      explicit `<Dog>` argument list is not threaded through the same substitution path
      and the call fails to bind. Fix direction: audit the explicit-template-argument
      parsing/binding path for member-function invocation expressions and ensure it does
      not assume the host aggregate is itself generic before accepting explicit type
      arguments for a per-method generic. Repro: `test-gen-generic.cpp`,
      "Known-limitation: explicit generic type args in member method call"
      (`[.][generic][known-limitation]`).
    - [ ] `ConcreteType! → byte*` implicit cast at generic setter sites (runtime returns 0 instead of value)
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
      4 `[cross-tpl][consumer-inst]` function-template tests in `test-import.cpp`). The real
      fix is therefore **deeper than homing**: scope lookup (`resolvers_scope_lookup.cpp`)
      must resolve unqualified imported symbols from their origin namespaces (an
      `import`-as-`using-namespace` mechanism) so the flatten can be dropped; homonymous
      imports then naturally require qualification once that mechanism exists. This is a
      structural change to the import/scope-resolution model (affects every unqualified
      symbol lookup path), not a local fix — recommend scoping as a dedicated phase.
      Repro/target-behaviour test: `test-import.cpp`, "Known-limitation: homonymous imported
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

- [x] **Normally enabled foundation stabilization gate — accepted in subsequent validation.**
  The implementation agent did not run builds/tests; separate Luna acceptance
  passed the enabled alias/import/function/template/foundation regressions.
  Historical aliases **83 / 356**, functions **182 / 669**, foundation API
  **15 / 104** and executor **16 / 48** are recorded in the session plan;
  latest foundation API is **19 / 216**. Hidden homonym and unconfirmed sibling
  private-dependency extensions retain their own open entries.
  `resolvers_type_ref.cpp` scores fresh lambda literals by callable signature;
  contextual argument/return materialization remains in the existing adaptation
  paths. Stored borrowed variables still cannot become owners, and existing
  owner-move cleanup remains responsible for clearing a source exactly once.
  `test-gen-lambda.cpp` covers direct owned arguments/returns, owner-capture
  destruction, explicit free-template calls, and borrowed/reference-capture rejection.
  Private FFI fixture helpers opt into the stdlib resolver; emitter callback owners
  omit empty names and void return suffixes. Native-handle provenance regressions
  are in `test-import-templates.cpp`.
  The historical handoff requested build/run of `klang-tests-gen-aliases`,
  `klang-tests-import-templates`,
  `klang-tests-import-core` (including hidden homonym imports),
  `klang-tests-gen-functions`, `klang-tests-gen-resolution`,
  `klang-tests-gen-templates-core`, and `kdi-tests`, then foundations/executor
  cases and the previously green Future/EventLoop/null-upcast baseline.
  KDI impact: DTO/JSON/CBOR changes **yes**, codec/compiler regression additions
  **yes**, spec changes **yes** (version `0.1`); type-converter changes **no**
  (existing canonical alias/type-reference conversion retained), tooling changes
  **no** (existing DTO-backed dump/conversion paths reviewed).
  Historical unresolved outcomes: `test-gen-template-instantiation.cpp`,
  "Template carrier resolves enum comparisons before body types"
  (`[gen][template][instantiation][enum][symbol-order]`), failed with `0F00D`
  at `err == 0`. This local test has no imports, so import-origin correction
  alone does not establish a fix. The codegen diagnostic now identifies both
  operand types and the enclosing function instead of merely reporting
  "non-primitive";
  the IoCompletion carrier/lifecycle cases in `test-gen-alias-template.cpp`
  failed with `00924`.   These normally enabled carrier/enum failures subsequently passed. The
  original source-only gate text is retained as history, not a current blocker.

- [ ] **Private FFI source dependencies from a different lexical namespace.**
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

#### Current bugs and gaps to fix

- [x] **Namespace homonyms exported conflicting LLVM aggregate names.**
  `k::random::Gamma` and `visitor_fixture::container::Gamma` both exported
  `%Gamma`, causing Error00F05 when their KDI files were imported together.
  Non-template aggregates now use qualified structure mangling; KDI exports
  retain the actual materialised LLVM name. The permanent import regression and
  existing RTTI visitor pass, alongside all 82 compiler and 42 libk/crypto entries.

- [ ] **Investigate namespace collisions in template LLVM struct names.**
  `struct_type::llvm_name()` qualifies only non-template aggregates. Two modules
  declaring `generic<typename T> class Box` in different namespaces and
  instantiating `Box<int>` in both can still export the same `%Box...` LLVM name and
  hit Error00F05 on import. Candidate repro: two `TmpKdi` modules (as in the
  "same simple-name classes" test in `klang/tests/test-import-core.cpp`) using
  generic `Box<int>`. This template-specific case has not been executed.

- [ ] **Ordinary struct prvalues without a destructor still incur an extra copy.**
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

- [ ] **Some whole sized-array assignments still bit-copy resource-bearing elements.**
  The cleanup-needing, non-move-only union-element case is fixed and covered by the
  assignment, throwing-copy, noncopyable and exception-contract regressions in
  `klang/tests/test-gen-union.cpp`. Other element kinds still take the plain
  `CreateStore(CreateLoad(...))` in the "Array assignment: element-wise copy" branch of
  `implementation_generator::visit_simple_assignation_expression`
  (`klang/src/gen/gen_operators_assign.cpp`). Remaining STATIC candidates, not yet
  reproduced at runtime: struct elements (`Tracked[3] = Tracked[2]` with counting
  copy/destruction and private/deleted copy constructors); owner and owning-callable
  elements (lvalue `Resource![2]` assignment); statically move-only unions (owner in
  a non-first alternative); unions needing no cleanup but containing a struct with a
  nontrivial copy constructor; nested arrays and structs with union/owner members.
  Verify copy access, destination release, ownership duplication and unwind behavior
  separately before changing these paths. The pinned stash `eec5ff0c` contains excluded
  array-assignment/union-drain prerequisites (`union_array_assign` blocks), requiring
  semantic reconciliation rather than blind restoration.
  Existing confirmed limitation, unchanged here: assignment from an array of const elements
  `copyReadonly(dest: Storage[2]&, source: const Storage[2]&) { dest = source; }`
  is rejected with `00C0E` "element type mismatch" (`const Storage[2]&` to
  `Storage[2]`). Readonly-array compatibility remains outside this fix.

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

- [ ] **Assigning a struct or class value leaks the replaced destination.**
  `g = h` for an aggregate with a copy constructor copy-constructs a staging value
  and stores it over `g` without destroying the previous contents of `g` (only the
  pointer right-hand-side path passes `destroy_dest_first`). With a user-declared or
  synthesized memberwise copy constructor the old owned resources (e.g. a `k::String`
  buffer) leak; there is no double free. Struct operator `=` generated by the compiler
  is correct (it destroys, then copy-constructs). Long-standing; classes have no
  generated `operator=`. Repro: `class H { public: n : k::String; }`, `g : H; h : H;
  g.n = k::String("a"); g = h;` in a loop and watch the heap.

- [x] **Generic aggregate instantiations receive memberwise copy plans.**
  `synthesize_instantiated_memberwise_copy()` in
  `klang/src/gen/resolvers_type_ref.cpp` now synthesizes or upgrades the ordinary
  copy before binding uses, with leaf-first availability, source qualification and
  selected constructor effects. Permanent `[ranked-copy]` regressions in
  `test-gen-lifecycle.cpp` and `test-import-interop.cpp` cover local and imported
  template owners.

- [ ] **Temporary array of a class type rejects direct (implicit-constructor) element values.**
  `Marked[]{1, , 3}` where `Marked` is a `class` (not a `struct`) with
  `Marked(x : int)` compiles but leaves the explicit slots zero-initialised
  (`pick(Marked[]{1, , 3}, 0)` yields 0); the same program with `struct Marked`
  works, and `Marked[]{Marked(1), , Marked(3)}` works for both. Long-standing
  (old and new compiler). Omitted-slot default construction itself is fixed.

- [ ] **Capability discovery is not cancellation-safe inside OpenSSL async jobs.**
  The existing inline discovery path in `libk/crypto/src/openssl_ffi.c` can
  run provider callbacks on an active OpenSSL async job. Cancellation during
  that work may interrupt it or leak native resources. Preserve async provider
  behavior while making cleanup safe; add a pausing-provider cancellation
  regression. This edge case was identified by source inspection.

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

- [x] **Compiler const/meta CTest budget — resolved and accepted, 2026-10-04.**
  The historical full compiler replay passed **33/34** entries; the original
  `klang-tests-gen-types-const-meta` timed out twice at **120 seconds**.
  A full direct run of that original executable passed all **217 cases / 787
  assertions** in **145.72 seconds**, with no skipped or failing cases.
  The source split retains all four files exactly once, using `klang_gen_test`
  with the unchanged **120-second** timeout and shared setup:
  - The original combined target has since been split into
    `klang-tests-gen-types-const` (`test-gen-const.cpp`) and
    `klang-tests-gen-types-null` (`test-gen-null-semantics.cpp`); its recorded
    per-source timings below predate that target split.
  - `klang-tests-gen-types-meta-designated`: `test-gen-annotation-meta.cpp`
    (**70 cases, 35.627s**) + `test-gen-designated-init.cpp` (**40 cases,
    29.979s**); **110 cases**, **65.606s** summed original per-source duration.
  These sums are historical measurements, not measured split runtimes.
  At the original acceptance, the regenerated category routes passed within
  the unchanged **120-second** limit: combined const-null **107 cases / 253
  assertions, 80.35 s**; meta-designated **110 / 534, 66.22 s**. They
  preserved **217 / 787** exactly.
  The 2026-10-09 follow-up splits const/null into separate targets and shards
  the arithmetic and template-core targets. All six affected CTest entries
  passed sequentially under 120 seconds:
  - arithmetic int8/16: shard 0 **3 cases / 306 assertions, 85.56 s**;
    shard 1 **2 / 95, 23.56 s**.
  - const: **54 / 114, 51.82 s**; null: **53 / 139, 50.03 s**.
  - template core: shard 0 **57 / 258, 45.30 s**; shard 1 **56 / 241,
    42.86 s**.
  This replay covers **225 cases / 1,153 assertions** exactly once across the
  six CTest entries; each remains configured with a **120-second** timeout.
  At the original acceptance, the passing 33 entries contained **2,735 /
  13,701**; together with the two replacement entries they covered all **35
  compiler CTest entries at that time**, totaling **2,952 / 14,488**. This was
  combined coverage across replays, **not one single 35-entry CTest run**. The source-only preparation
  preceded this accepted validation; budgeting is not a compiler correctness
  or performance bug fix.

- [x] **Native ABI fatal-diagnostics fixture build blocker — resolved and accepted, 2026-10-04.**
  Historical `archive-final-build.log` records compilation failure at
  `klang/tests/test-compiler-fatal-diagnostics.cpp:211`: the fixture called the
  protected `function::update_mangled_name()`. After `set_extern_c_symbol()`,
  it now reassigns the existing qualified name through public `assign_name()`,
  refreshing the C symbol without changing production visibility. All three
  invalid-ABI sections, `INTERNAL_ERR_F01B`, symbol/type diagnostics and output
  suppression assertions remain unchanged. The source-only correction was
  subsequently validated: `[fatal-diagnostics]` passed **7 cases / 213
  assertions in 0.244 s**, and full regeneration succeeded. The protected
  production API was not widened.

- [x] **Static archive replacement acceptance — resolved and accepted, 2026-10-04.**
  Both `compiler::gen_static_library()` and `gen_libraries()` previously ran
  `ar rcs` on the existing destination. `ar` retained removed input objects,
  including obsolete `async_io.o`, `async_ffi.o` and `network_ffi.o`, and the
  generated K root object's changing temporary name accumulated old module
  definitions that could win static linking. The shared
  `compiler_linker.cpp::create_static_archive()` now creates a unique sibling
  directory with LLVM's filesystem helper, archives only current inputs there,
  and atomically renames the successful result over the destination. Tool,
  archiver and filesystem failures are explicit diagnostics; failed archive
  creation preserves the previous `.a` and KDI. Only owned temporaries are
  cleaned; KDI generation still follows binary publication.
  Four permanent `klangc-tests` cases in `test-klangc-object-input.cpp`,
  selector `[archive-replacement]`, separately cover static-only and combined
  generation, changed function results **1 -> 2**, removed C/K symbols, exact
  member counts, spaced fixture paths, failed `ar` preserving archive/KDI bytes,
  and a consumer forced to the fixture `.a` by removing only its owned `.so`.
  The historical source-only handoff is superseded by final acceptance:
  **4 cases / 141 assertions passed in 11.810 s** and full regeneration
  succeeded. The actual current `.a` contains **31 members**, exactly one
  PID-generated root (`libk_266532_0.o`), no duplicate global definitions and
  no legacy engines. The staged archive hash matches current; `libk.so` has
  `DT_NEEDED liburing.so.2`. A forced-current static-only consumer explicitly
  linked liburing and ICU, has **no `libk.so` DT_NEEDED**, and runs loopback.
  Copied staging tools/libraries/descriptors compile all three channels;
  syscall traces prove staged KDI and runtime opens with no build-default
  artifact opens. This is driver replacement acceptance, not deletion of the
  old archive to conceal the bug.

- [ ] Explicit template type arguments on intrinsic variadic methods (`_slot.construct<T>(value)`) fail in nested template contexts. 
      Workaround: omit explicit type args, rely on argument deduction (`_slot.construct(value)`)
- [ ] KDI export omits module-private helper templates referenced by public templates.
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
- [ ] Binding a drain to a reference variable contradicts the documented
      drain-to-observer conversions. For example, in a template drain assigner,
      `source : Weak<T>& = other` with `other : Weak<T>#` is rejected with
      `00D06: the initializer ... has type Weak<T>#`, although drains are
      specified as implicitly convertible to references. A pointer observer
      is sufficient for the address-only self-drain guard in `Shared`/`Weak`;
      reference initialisation should consistently accept a drain without
      transferring resources or copying the referred object.
- [ ] KDI does not preserve annotation-type retention metadata. Imported
      `ffi::Extern` therefore appears to have RUNTIME rather than SOURCE
      retention and emits spurious `00506` warnings for private declarations.
      Minimal consumer repro: `module retention_repro; struct Host {
      @ffi::Extern("C") private static native(x : int) : int; }`.
      `libk/libk/src/ffi.k` declares SOURCE retention, but `kdi_aggregate` and
      `kdi_builder::begin_aggregate()` export no retention metadata;
      `imported_annotation_type` inherits the default false
      `aggregate::is_source_retention()`. Preserve this metadata across the
      DTO/codecs/export/import boundary rather than suppressing warnings or
      hardcoding standard-library annotation names.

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
      **35 current entries, 2,952 / 14,488**, **not a single 35-entry run**;
      exact budget results and historical timeout evidence are recorded above.
    - Docs/routing, full regeneration, shared/static/KDI artifacts and linkage,
      copied toolchain staging, fresh samples and compiler/KDI replay are
      accepted. Archive/fatal-fixture regressions and staged/static linkage
      evidence are recorded in their resolved entries above.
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
