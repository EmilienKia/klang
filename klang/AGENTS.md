# Klang Compiler (`klang/`) — AI Agent Guide

Scope: compiler implementation (`lex`/`parse`/`model`/`gen`), `klangc`, and compiler tests.

---

## 1. Directory map (where to start)

| Path | Purpose | Typical use |
|------|---------|-------------|
| `src/compiler*.cpp` | orchestration, linker wiring, diagnostics | pipeline/debug/link bugs |
| `src/lex/` | lexer + lexemes | tokenization issues |
| `src/parse/` | AST + parser | syntax/grammar/AST construction issues |
| `src/model/` | semantic model + templates + mangling + KDI model tools | type/model/template/name issues |
| `src/gen/` | resolver passes + code generation | resolution/codegen/runtime behavior issues |
| `tests/` | Catch2 suites | regressions and behavior checks |
| `CMakeLists.txt` | test grouping/targets | timeout and test architecture |

---

## 2. Investigation playbook (by symptom)

| Symptom | Start with | Then check |
|---------|------------|------------|
| Parse error / wrong AST shape | `src/parse/parser_*.cpp`, `src/parse/ast.hpp` | `src/lex/lexemes.*`, `src/parse/doc_comment_parser.*` |
| Symbol not found / wrong lookup | `src/gen/resolvers_symbol.cpp` | `src/gen/resolvers_scope_lookup.cpp`, `src/model/model_ns.hpp` |
| Type mismatch in semantic pass | `src/gen/resolvers_type_ref.cpp` | `src/model/type.*`, relevant `src/gen/gen_expr_*.cpp` |
| Wrong overload/operator selected | `src/gen/gen_operators_overload.cpp` | `src/gen/gen_callable*.cpp`, `src/gen/gen_operators_logical.cpp` |
| Wrong cast/upcast/downcast behavior | `src/gen/gen_expr_cast.cpp` | `src/gen/gen_expr_member.cpp`, `src/model/type.*` |
| Exception not caught / unwind broken | `src/gen/gen_statements.cpp` | `src/gen/gen_helpers.hpp`, `libk/libk/src/rtti.c` |
| Template instantiation loses code/symbols | `src/model/template_instantiator.cpp` | `src/gen/gen_expr_invocation.cpp`, `src/gen/gen_expressions.cpp` |
| Imported symbol/link mismatch | `src/model/tools/kdi_importer.cpp` | `src/compiler_linker.cpp`, `src/model/imported.*` |
| Mangling collision / link ambiguity | `src/model/mangler.cpp` | `src/compiler.cpp` (`verify_mangled_names`) |
| Application return/unwind shutdown ordering | `src/gen/gen_unit.cpp` | `libk/libk/src/runtime/application_ffi.c`, `libk/libk/src/runtime/io_runtime.c`, `libk/libk/tests/test-application-lifecycle.cpp` |
| Private constructor/static helper friend access | `src/gen/resolvers_scope_lookup.cpp` | `src/gen/gen_expr_construct.cpp`, `tests/test-gen-friend.cpp` |

Relative friend targets use the declaring aggregate's lexical scope, not the
consumer root. Direct friend members include constructor/default member
initializers and static helpers; inherited and nested members do not acquire
friendship. Keep private dependency declarations private and preserve negative
access checks.

The generated standard-library entry point invokes `__k_application_shutdown`
before the concrete Application destructor on normal return and unwind.
The FFI owns the completed barrier and must leave an unused runtime virgin.
Bootstrap entry points without `::k::Application` must not acquire this hook.

KDI export runs after the frontend exception boundary. Its private-dependency
lookup logger throws structured diagnostics without printing them; `gen_kdi`
must report these through the compiler logger before propagating the exception.
Dependency collection is not a semantic pass: never resolve a deferred `this`
in an uninstantiated template body or latch an error for that speculative probe.
Native declarations with unavailable LLVM ABI types must diagnose the function,
symbol and affected parameter/return type instead of silently skipping emission.
Imported callable signatures are completed after all KDI namespaces have been
materialised: an aggregate can refer to a union or alias declared in a later
namespace. Pointer return subtypes also need lexical signature resolution before
any function body uses them; matching LLVM pointer shapes does not establish K
type identity.
Imported re-exports sharing a linkage entry must each be registered in the
declaration pass's model-to-LLVM map. A symbol-only lookup is not registration:
source declarations retain independent defaults and receiver ordinals. Preserve
the provider prototype's calling convention and ABI attributes, including sret.
Imported generic aggregate facades and their erased synthesis share a source
name. Namespace lookup must retain the facade; the import cache retains the
concrete synthesis. Nested template arguments can be semantically resolved
aggregate types before LLVM layout exists, in both signature and body passes.
An imported recipe parse/model error is fatal: continuing can expose a partial,
invalid declaration as a viable overload.

---

## 3. Compiler architecture (must preserve order)

### 3.1 End-to-end flow (`compiler::parse_sources()`)

1. **Source load**
   - load input files into internal source list.
2. **Module name discovery**
   - lightweight pre-parse (`lookup_module_name`) to build module map early.
3. **Frontend**
   - lex/parse each source -> `parse::ast::unit`.
4. **Model build**
   - AST -> `k::model::unit` via `model_builder`.
   - resolve KDI imports (`kdi_importer`) and materialize imported model nodes.
5. **Resolver pass chain**
   - Pass A: `symbol_resolver::resolve()` + `context::resolve_types()`
   - Pass B: `aggregate_type_resolver::resolve()` + `context::resolve_types()` (re-run after template instantiation)
   - Pass C: `model_materializer::materialize()`
   - Pass D: `type_reference_resolver::resolve()` + `importer.check_unused_imports()`
6. **Code generation**
   - declaration pass (`declaration_generator`)
   - implementation pass (`implementation_generator`)
   - optional LLVM optimization
7. **Output and link**
   - emit IR/object
   - generate executable/shared/static library or KDI (`compiler_linker.cpp`).

Do not collapse/reorder phases.

Borrowed `Argument` packaging must construct `call_argument_cleanup_scope` before
source evaluation and explicitly pass the consumer's return type (null for void).
The two-argument constructor is for ordinary by-value argument cleanup and cannot
materialize borrowed sources. Keep ordinary construction cleanup until successful
handoff, preserve original aggregate/array storage, and do not evaluate source
producers into the consumer's `_sret_destination`. Leave the consumer result in
`_value` before closing the scope: it guards pending owned results while retained
normal cleanup may throw. Explicit storable capture never materializes temporaries.
Retained aggregate allocas must be in the function entry. Guard a late result
destination by spilling its address, not by copying its resource-bearing payload.

Aggregate instantiations created after Pass A receive a body-only symbol-resolution
catch-up before their parameter expressions and bodies are type-resolved. This uses
the canonical symbol resolver after completing missing nested union declarations,
preserves already-bound cloned targets, and must not repeat aggregate layout or
constructor-initializer synthesis.
Full body typing is idempotent per concrete function within the type-reference pass.
Assignment-return convention warnings share that concrete-function guard, after
lexical signature resolution and return deduction. Never inspect dependent
member recipes during aggregate revisits. Display source operator/type names in
diagnostics without changing mangled symbols or template-instantiation cache keys.
Before leaving that pass, drain unvisited concrete instantiation bodies to a fixed
point: late declaration resolution can append signature-only dependencies to an
imported namespace whose body walk has already finished.
Parameter default expressions are parented to their declaring parameter for lexical
lookup. Template instantiations clone defaults before attachment; sharing a default
would move its declaration scope to the last instantiated parameter.
Template-qualified static calls use that pass's instantiation path, not a fresh
declaration-only aggregate resolver. Explicit function template calls instantiate
every candidate declaration; argument caches are declaration-owned, not name-owned.
KDI constructor tables for aggregate template specializations contain only concrete
constructors. Dependent member-constructor templates remain in the primary recipe
source, just like member methods; exporting them as ABI signatures loses their types.

Private FFI dependencies of imported templates remain private declarations in a
definition-scope namespace carried by template source (not exported KDI functions).
Cloned functions must retain that scope for symbol lookup, overload lookup, and
visibility checks, including across re-export. Do not widen FFI visibility.
Hosted member-template source can start with private type and native dependency
namespace preludes: materialise those scopes before attaching the matching recipe
to its imported host; never assume the first declaration is the member function.
Conditional operand adaptation must attach load/cast wrappers to the ternary.
Codegen finds implicit member access through lexical ancestors; orphan wrappers
lose the enclosing method even when the original access passed visibility checks.
Unresolved-type declaration origins belong only to re-parsed imported declarations.
Do not attach them to ordinary local types or substituted caller arguments. Origin
references use lexical resolver lookup, not a parallel context-registry lookup;
enum return signatures and cast targets must share their declaration's enum type.
Wrapper subtypes use the same lexical type-resolution chain as bare names;
an unsized array under an owner must retain using-imported aliases and element const.
Resolved composite wrappers can be freshly pinned nodes; enclosing owner/const
wrappers must pin them too rather than leave their subtype weak and unowned.
Recursive template signatures may be semantically resolved before LLVM layout;
retain complete const/reference chains when no unresolved nodes remain.
Lexically bound primary-template nested declarations are authoritative even
without LLVM layout. Never replace them with a context short-name registry hit:
namespace homonyms must retain their own primary declaration before cloning.
Imported definition namespaces retain declaration-origin lookup for peer
templates even when type resolution enters the namespace without its aggregate.
Late signature-created local specializations must complete their member
resolution even when their LLVM layout is already materialized; snapshot
aggregate member lists when this completion can add constructor specializations.
Exported concrete template specializations keep their imported nominal type and
LLVM layout. Missing member recipes hydrate their original host; private field
names must match KDI slot indices/types, retain private visibility, and never
rebuild layout. Template friends resolve in the primary declaration's scope.
Qualified local enum entries use lexical enum lookup before imported fallback;
resolve forward declarations in place so cross-file constructor and function
arguments retain the declaration's nominal type, including rooted module names.
Enum field and callable signature references bind in that same symbol pass before
the context's short-name registry can select an unrelated namespace homonym.
Overload ambiguity must propagate its structured diagnostic, including candidates,
rather than return an unresolved call that raises a secondary type/constructor error.
Private dependency signatures retain rooted type references. Concrete aggregate
types are emitted with source template arguments, never only their internal
instantiation-cache names.
Template cache keys and concrete short names share `type_display_name()`.
Its `const` operand is grouped when composite: `const (T!)` is a readonly
owner slot, while `const T!` is an owner of a const referent. Preserve every
wrapper boundary, including beneath references and arrays; ABI type mangling
cannot replace this nominal encoding because it deliberately erases typedefs.
Leaf-qualified and unqualified wrapper names remain unchanged. Composite-const
specializations acquire corrected internal names; rebuild their KDI producers
and consumers together, including generated nested declarations. The existing
structural template-argument mangling and KDI schema are not changed by grouping.

Nullable class upcasts must preserve null before adjusting a base-subobject
address or loading a virtual-base pointer. Owner cleanup must never receive a
base offset manufactured from null.
Vtable receiver adjustments use the final LLVM DataLayout and the same live
virtual-base storage as vptr initialization. An inherited collector remains live
unless an enclosing layout owns a replacement; dead nested copies must not enter
offset lookup, including shadowed non-virtual copies left by late promotion.
Semantic subobject presence is separate from physical offset certainty. Inherited
receivers can follow a validated vbptr path; a vbptr-only base has no inline vptr
for a secondary table to patch. Same-subobject dispatch needs no adjustment.
When a physical adjustment is required, unknown offsets must fail compilation,
never become zero, an ancestor's offset, or a stale materialization-time estimate.
Exception dispatch chains and Throwable cause bookkeeping use named ABI fields
with the final DataLayout, never LLVM identified-type pointer equality. Walk live
collector storage once, excluding nested copies replaced by an enclosing collector;
missing fields, unresolved bases and unrepresentable chain offsets are codegen errors.
After copying a thrown object, rebind live virtual-base pointers to the exception
allocation rather than retaining addresses into the source object.

Namespace-level lambda declarations synthesized inside free template functions
must retain the function's template parameters until instantiation. Bind their
concrete declarations and capture arguments before resolving closure constructors.
Find the enclosing function through the lexical context stack, not only its top
entry (normally a block). Original dependent closures must remain unvisited.
Member overload collection uses `scope_lookup::lookup_member_functions`, whose
signature comparison must work both before and after callable normalization.
Hiding must be independent of base traversal order. Same-owner equal-parameter
redeclarations preserve the first declaration for lookup (including Writer's
covariant adapters); virtual dispatch still uses the final implementation in
that slot. Unrelated inherited equal-signature declarations remain ambiguous.

### 3.2 Architectural layering

| Layer | Primary types | Main files |
|------|----------------|------------|
| Frontend lexing | token stream (`lex::lexeme` etc.) | `src/lex/lexemes.*`, `src/lex/lexer.*` |
| Frontend parsing | AST (`parse::ast::*`) | `src/parse/ast.*`, `src/parse/parser_*.cpp` |
| Semantic model | model graph (`k::model::*`) | `src/model/model_*.hpp`, `src/model/model.cpp` |
| Semantic resolution | resolver visitors | `src/gen/resolvers_*.cpp` |
| IR generation | LLVM IR builders/visitors | `src/gen/gen_*.cpp` |
| Artifact generation | link/library/kdi emission | `src/compiler_linker.cpp`, `src/model/tools/kdi_exporter.*` |

### 3.3 Critical architectural boundaries

- **AST vs Model boundary**
  - syntax-only decisions stay in parser/AST;
  - semantic/type decisions happen in model/resolver passes.
- **Resolver vs Codegen boundary**
  - resolver passes establish symbols/types/overloads;
  - codegen should consume resolved model, not re-derive semantics ad hoc.
- **Declaration vs Implementation codegen**
  - declaration pass must create LLVM declarations/types first;
  - implementation pass emits bodies and executable IR.
- **Local vs Imported entities**
  - imported entities are represented via `imported_*` model nodes;
  - cross-module behavior must not assume local concrete definitions.

### 3.4 Auto-import/auto-link architecture

- For every module except `k`, compiler injects base stdlib import (`import k;`).
- Link arguments include `-lk` by default except when compiling module `k`.
- Optional stdlib modules (e.g. `k::math`) remain explicit imports.

### 3.5 KDI dependency architecture

- KDI lookup chain: local dir -> `-I` paths -> `KLANG_LIB_PATH` env -> system dirs.
- `header.dependencies` are loaded transitively.
- Missing transitive KDI is fatal and must fail compilation early.

---

## 4. High-risk invariants

- `import k;` is auto-injected for non-`k` modules.
- `build_import_link_args()` auto-links `-lk` except for module `k`.
- `mangler::mangle_type()` must be total and injective.
- `template_instantiator::clone_statement()` must handle every statement kind.
- Indirection cast path must handle `* & + ? ! #`.
- Calls that may throw must use unwind-aware emission (`invoke` path).
- Stub files are documentation only (do not add logic):
  - `src/parse/parser.cpp`
  - `src/gen/resolvers.cpp`
  - `src/gen/gen_operators.cpp`

---

## 5. Deeper file groups for targeted work

### 5.1 Frontend and AST
- Lexer:
  - `src/lex/lexemes.hpp/.cpp`
  - `src/lex/lexer.hpp/.cpp`
- Parser and AST:
  - `src/parse/ast.hpp/.cpp`
  - `src/parse/parser.hpp`
  - `src/parse/parser_declarations.cpp`
  - `src/parse/parser_statements.cpp`
  - `src/parse/parser_expressions.cpp`
  - `src/parse/doc_comment_parser.hpp/.cpp`

### 5.2 Model and template system
- Core model:
  - `src/model/model_*.hpp`, `src/model/model.cpp`
  - `src/model/statements.*`, `src/model/operators.*`, `src/model/type.*`
- Context/type materialization:
  - `src/model/context.hpp/.cpp`
- Template machinery:
  - `src/model/template.hpp/.cpp`
  - `src/model/template_instantiator.hpp/.cpp`
- Naming:
  - `src/model/mangler.hpp/.cpp`

### 5.3 Resolver passes
- `src/gen/resolvers_scope_lookup.*`
- `src/gen/resolvers_symbol.*`
- `src/gen/resolvers_aggregate.*`
- `src/gen/resolvers_materializer.*`
- `src/gen/resolvers_type_ref.*`
- `src/gen/resolvers_init_order.*`

### 5.4 Codegen visitors
- Units/functions/classes:
  - `src/gen/gen_unit.cpp`, `gen_function.cpp`, `gen_class.cpp`, `gen_struct.cpp`, `gen_constructor.cpp`
- Statements/variables:
  - `src/gen/gen_statements.cpp`, `gen_variable_definition.cpp`
- Expressions:
  - `src/gen/gen_expressions.cpp`, `gen_expr_unary.cpp`, `gen_expr_member.cpp`, `gen_expr_invocation.cpp`, `gen_expr_memory.cpp`, `gen_expr_construct.cpp`, `gen_expr_cast.cpp`
- Callables:
  - `src/gen/gen_callable.cpp`, `gen_callable_compat.cpp`, `gen_callable_helpers.hpp`, `gen_adapt_type.cpp`
- Operators:
  - `src/gen/gen_operators_overload.cpp`, `gen_operators_arithmetic.cpp`, `gen_operators_assign.cpp`, `gen_operators_unary.cpp`, `gen_operators_logical.cpp`, `gen_operators_spaceship.cpp`

### 5.5 Compiler entry/link/diagnostics
- Pipeline + global checks:
  - `src/compiler.hpp/.cpp`
- Link and library generation:
  - `src/compiler_linker.cpp`
- Diagnostic rendering:
  - `src/compiler_diagnostic.cpp`
- CLI executable:
  - `src/klang.cpp`

---

## 6. Test architecture and search strategy

Use this mapping to choose the smallest relevant executable first:

| Executable | Focus |
|------------|-------|
| `klang-tests-frontend` | lexer/parser/file-resolver/process |
| `klang-tests-model` | model/documentation/materializer/phase checks |
| `klang-tests-gen-core` | general codegen + literals + variable init |
| `klang-tests-gen-resolution` | symbol resolution, visibility, multi-source; CTest shards 0–1 |
| `klang-tests-gen-extern-intrinsics` | extern C, compiler intrinsics, varargs; CTest shards 0–1 |
| `klang-tests-gen-functions` | callables/lambda/func-ref; CTest shards 0-4 |
| `klang-tests-gen-control` | statements/control-flow/init-order/static ctor-dtor; CTest shards 0-5 |
| `klang-tests-gen-exceptions` | throw/catch/contracts/rethrow/unwinding; CTest shards 0-5 |
| `klang-tests-gen-ternary` | ternary expression behavior matrix |
| `klang-tests-gen-arithmetic-int8-16` | 8/16-bit integer arithmetic (byte..uint16); CTest shards 0–2 |
| `klang-tests-gen-arithmetic-int32-64` | 32/64-bit integer arithmetic (int32..uint64); CTest shards 0–3 |
| `klang-tests-gen-arithmetic-float` | float/double/bool/incr-decr arithmetic; CTest shards 0–1 |
| `klang-tests-gen-operators` | operator overload/comparison/spaceship/assign |
| `klang-tests-gen-casts` | scalar casts and indirection casts; CTest shards 0–1 |
| `klang-tests-gen-types-enums-unions` | enums, typed enums, and union hierarchies; CTest shards 0–7 |
| `klang-tests-gen-types-const` | const semantics (`test-gen-const.cpp`); CTest shards 0–1 |
| `klang-tests-gen-types-null` | null semantics (`test-gen-null-semantics.cpp`) |
| `klang-tests-gen-types-meta-designated` | annotations and designated init (`test-gen-annotation-meta.cpp`, `test-gen-designated-init.cpp`); CTest shards 0–1 |
| `klang-tests-gen-aliases` | alias/typedef/callable-alias; CTest shards 0–2 |
| `klang-tests-gen-classes` | class basics/inheritance/upcasts |
| `klang-tests-gen-virtuality` | virtual/interface/override/diamond; CTest shards 0–4 |
| `klang-tests-gen-memory-ownership` | owner/drain/indirection; CTest shards 0–2 |
| `klang-tests-gen-arrays` | fixed/dynamic arrays and foreach; CTest shards 0–4 |
| `klang-tests-gen-oop-lifecycle` | lifecycle and RVO; CTest shards 0–2 |
| `klang-tests-gen-oop-temporary` | named return + temporary construction; CTest shards 0–2 |
| `klang-tests-gen-scoping` | using/friend; CTest shards 0–2 |
| `klang-tests-gen-templates-core` | template functions/instantiation/mangling/members; CTest shards 0–1 |
| `klang-tests-gen-templates-deduction` | template deduction/constraints/packs/value params; CTest shards 0–4 |
| `klang-tests-gen-generics` | generic (type-erased) declarations, restrictions, single synthesis |
| `klang-tests-import-core` | KDI import core, namespaces, enums, transitive; CTest shards 0–15 |
| `klang-tests-import-templates` | KDI cross-module template instantiation; CTest shards 0–14 |
| `klang-tests-import-interop` | KDI aliases, typedefs, callables, prod-lib; CTest shards 0-1 |
| `klangc-tests` | CLI/integration behavior; CTest shards 0–1 |

Grouping policy:
- keep thematic coherence,
- keep per-executable runtime under timeout budget,
- register new/redistributed files with `klang_gen_test(<target> 120 ...)`.
- `SHARD_COUNT 5` follows the same scheme with shards `0` to `4`
  (`gen-templates-deduction`, `gen-virtuality`, `gen-arrays`).
- `SHARD_COUNT 8` keeps the enum/union suite's executable and source selection
  unchanged, registering shards `0` to `7` with the same lexical order, RNG seed
  and 120-second timeout.
- `SHARD_COUNT 16` registers shards `0` to `15` (`import-core`) with the same
  executable, sources, lexical order, RNG seed and 120-second timeout.
- `SHARD_COUNT 3` keeps heavy-suite executable names and build dependencies
  unchanged, but replaces their unsharded CTest entry with
  `<target>-shard-0`, `<target>-shard-1`, and `<target>-shard-2`.
  All shards use identical lexical ordering and RNG seed, run serially, and
  retain the 120-second timeout; every normally enabled Catch2 test case runs
  exactly once. Hidden (`[.]`) cases remain opt-in as before.
- `SHARD_COUNT 2` likewise registers `<target>-shard-0` and
  `<target>-shard-1`, preserving the executable/build target name and 120-second
  per-entry timeout while running each normally enabled Catch2 case once.
- `SHARD_COUNT 5` gives the metadata-heavy virtuality suite five serial entries,
  `<target>-shard-0` through `<target>-shard-4`, preserving its executable,
  case selection, lexical order, RNG seed and 120-second timeout.
- `SHARD_COUNT 4` gives the 32/64-bit integer arithmetic suite four serial entries,
  `<target>-shard-0` through `<target>-shard-3`, so that its four large
  per-type arithmetic cases fall into two separate entries, without changing its
  executable, sources, case selection, lexical order, RNG seed or 120-second timeout.
- `SHARD_COUNT 6` gives the exception and control-flow suites six serial entries,
  `<target>-shard-0` through `<target>-shard-5`, without changing their executables,
  sources, case selection, lexical order, RNG seed or 120-second timeout.
- `SHARD_COUNT 15` gives the import-template suite fifteen serial entries,
  `<target>-shard-0` through `<target>-shard-14`, without changing its executable,
  dependencies, case selection, lexical order, RNG seed or 120-second timeout.
- Use `ctest -R "^klang-tests-gen-functions-shard-" --output-on-failure` or
  `ctest -R "^klang-tests-import-templates-shard-" --output-on-failure` to run
  a full heavy suite within the per-entry budget. Direct executable invocation
  remains available for focused selectors or standalone whole-suite runs.

---

## 7. Practical commands

```bash
# Build one test executable
cd cmake-build-debug && ninja -j3 klang-tests-gen-operators

# Run one executable
cd cmake-build-debug && ./klang/klang-tests-gen-operators

# Run compiler-related suites
cd cmake-build-debug && ctest -R "klang-tests|klangc-tests" --output-on-failure
```
