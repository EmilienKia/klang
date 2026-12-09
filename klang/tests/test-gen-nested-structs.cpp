/*
 * K Language compiler
 *
 * Copyright 2023-2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/**
 * Tests for nested/inner structures.
 *
 * Covers:
 *   - Static nested struct (behaves as top-level, no __parent__ field)
 *   - Non-static inner struct basic: implicit parent pointer, outer field access
 *   - Constructor: implicit parent param when constructing from within outer struct method
 *   - Constructor: explicit parent param when constructing from outside
 *   - Name shadowing: inner field hides outer field of the same name
 *   - Implicit up-cast: ref<Inner> → ref<Outer>
 *   - Multi-level nesting: three levels, access from innermost to outermost
 */

#include <catch2/catch_all.hpp>

#include "helpers.hpp"

// =============================================================================
// Static nested struct: behaves exactly like a top-level struct
// =============================================================================

TEST_CASE("Static nested struct: basic use as a scoped type", "[gen][nested][static]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_01;

        struct Outer {
            value : int = 10;

            static struct Inner {
                x : int = 0;
                Inner(v : int) : x(v) {}
                get() : int { return x; }
            }

            get_value() : int { return value; }
        }

        test_static_nested() : int {
            // Static nested struct can be constructed directly without an outer instance
            i : Outer::Inner(42);
            return i.get();
        }

        test_static_no_parent_field() : int {
            // A static nested struct has no __parent__ field: its first field is x at index 0
            // Verify by constructing and reading
            i : Outer::Inner(7);
            return i.get();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_static_nested");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 42);

    auto fn2 = jit->lookup_symbol<int(*)()>("test_static_no_parent_field");
    REQUIRE(fn2 != nullptr);
    REQUIRE(fn2() == 7);
}

// =============================================================================
// Non-static inner struct: implicit parent pointer, inner constructor param
// =============================================================================

TEST_CASE("Non-static inner struct: construct from within outer method, read inner field", "[gen][nested][inner]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_02;

        struct Outer {
            outer_val : int = 100;

            struct Inner {
                inner_val : int = 0;
                Inner(v : int) : inner_val(v) {}
                get() : int { return inner_val; }
            }

            make_and_get(v : int) : int {
                i : Inner(v);
                return i.get();
            }
        }

        test_inner_field() : int {
            o : Outer;
            return o.make_and_get(7);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_inner_field");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 7);
}

// =============================================================================
// Non-static inner struct: access outer struct field from inner method
// =============================================================================

TEST_CASE("Non-static inner struct: inner method reads outer struct field via __parent__", "[gen][nested][inner][parent-access]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_03;

        struct Outer {
            outer_val : int = 55;

            struct Inner {
                inner_val : int = 0;
                Inner(v : int) : inner_val(v) {}
                get_outer() : int { return outer_val; }
                get_inner() : int { return inner_val; }
                sum() : int { return inner_val + outer_val; }
            }

            make_and_sum(v : int) : int {
                i : Inner(v);
                return i.sum();
            }

            get_outer_via_inner() : int {
                i : Inner(3);
                return i.get_outer();
            }
        }

        test_inner_reads_outer() : int {
            o : Outer;
            return o.get_outer_via_inner();
        }

        test_inner_sum() : int {
            o : Outer;
            return o.make_and_sum(5);
        }
    )SRC");
    REQUIRE(jit);

    auto test_reads = jit->lookup_symbol<int(*)()>("test_inner_reads_outer");
    REQUIRE(test_reads != nullptr);
    REQUIRE(test_reads() == 55);

    auto test_sum = jit->lookup_symbol<int(*)()>("test_inner_sum");
    REQUIRE(test_sum != nullptr);
    REQUIRE(test_sum() == 60);  // 5 + 55
}

// =============================================================================
// Name shadowing: inner field hides outer field with same name
// =============================================================================

TEST_CASE("Non-static inner struct: inner field shadows outer field with same name", "[gen][nested][inner][shadowing]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_04;

        struct Outer {
            value : int = 10;

            struct Inner {
                value : int = 0;
                Inner(v : int) : value(v) {}
                get_inner_value() : int { return value; }
                get_outer_value() : int { return Outer::value; }
            }

            test(v : int) : int {
                i : Inner(v);
                return i.get_inner_value();
            }

            test_outer_via_inner(v : int) : int {
                i : Inner(v);
                return i.get_outer_value();
            }
        }

        test_shadow_inner() : int {
            o : Outer;
            return o.test(99);
        }

        test_shadow_outer() : int {
            o : Outer;
            return o.test_outer_via_inner(99);
        }
    )SRC");
    REQUIRE(jit);

    auto fn_inner = jit->lookup_symbol<int(*)()>("test_shadow_inner");
    REQUIRE(fn_inner != nullptr);
    REQUIRE(fn_inner() == 99);  // inner field wins

    auto fn_outer = jit->lookup_symbol<int(*)()>("test_shadow_outer");
    REQUIRE(fn_outer != nullptr);
    REQUIRE(fn_outer() == 10);  // explicit Outer::value reaches outer field
}

// =============================================================================
// Multi-level nesting: three levels, read from innermost to outermost field
// =============================================================================

TEST_CASE("Multi-level nested structs: access grandparent field from innermost method", "[gen][nested][inner][multilevel]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_05;

        struct Outer {
            outer_val : int = 1;

            struct Middle {
                middle_val : int = 2;

                struct Inner {
                    inner_val : int = 3;
                    Inner(v : int) : inner_val(v) {}
                    get_inner() : int { return inner_val; }
                    get_middle() : int { return middle_val; }
                    get_outer() : int { return outer_val; }
                    sum_all() : int { return inner_val + middle_val + outer_val; }
                }

                Middle(mv : int) : middle_val(mv) {}

                make_and_sum(iv : int) : int {
                    i : Inner(iv);
                    return i.sum_all();
                }
            }

            test_all(mv : int, iv : int) : int {
                m : Middle(mv);
                return m.make_and_sum(iv);
            }
        }

        test_multilevel() : int {
            o : Outer;
            return o.test_all(20, 300);
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_multilevel");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 321);  // 300 + 20 + 1
}

// =============================================================================
// Inner struct with default constructor (compiler-generated)
// =============================================================================

TEST_CASE("Non-static inner struct: compiler-generated default constructor", "[gen][nested][inner][default-ctor]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_06;

        struct Outer {
            outer_val : int = 7;

            struct Inner {
                inner_val : int = 42;
                get() : int { return inner_val; }
                get_outer() : int { return outer_val; }
            }

            test() : int {
                i : Inner;
                return i.get() + i.get_outer();
            }
        }

        test_default_ctor() : int {
            o : Outer;
            return o.test();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_default_ctor");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 49);  // 42 + 7
}

// --------------------------------------------------------------------------
// Nested struct inside a template aggregate
// --------------------------------------------------------------------------

TEST_CASE("Nested static struct inside template: member variable of nested type", "[gen][nested][template]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_07;

        template<typename T>
        struct Wrapper {
            protected:
            static struct Inner {
                _val : int;
                Inner() { _val = 0; }
                get() : int { return _val; }
            }
            private:
            _inner : Inner;
            public:
            Wrapper() {}
            getVal() : int {
                return _inner.get();
            }
        }

        test_nested_tpl() : int {
            w : Wrapper<int>;
            return w.getVal();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested_tpl");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 0);
}

TEST_CASE("Nested static struct inside template: constructor with init value", "[gen][nested][template]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_08;

        template<typename T>
        struct Container {
            protected:
            static struct Node {
                _data : int;
                Node() { _data = 99; }
                nodeData() : int { return _data; }
            }
            private:
            _node : Node;
            public:
            Container() {}
            getData() : int {
                return _node.nodeData();
            }
        }

        test_nested_tpl_init() : int {
            c : Container<double>;
            return c.getData();
        }
    )SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test_nested_tpl_init");
    REQUIRE(fn != nullptr);
    REQUIRE(fn() == 99);
}

TEST_CASE("Template struct method with while loop and local variable", "[gen][nested][while-bug]") {
    auto jit = gen_jit(R"SRC(
module gen_nested_structs_09;

template<typename T>
struct Container {
    _data : T;

    Container() { _data = 0; }

    countTo(n : int) : int {
        i : int = 0;
        while (i < n) {
            ++i;
        }
        return i;
    }
}

test() : int {
    c : Container<int>;
    return c.countTo(3);
}
)SRC");
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(fn);
    CHECK(fn() == 3);
}

// =============================================================================
// Inner struct copies: hidden __parent__ must not hide copy construction
// =============================================================================

TEST_CASE("Non-static inner constructors bind parents independently of overload order",
          "[gen][nested][inner][copy]") {
    auto jit = gen_jit(R"K(
        module gen_nested_structs_order;
        sources : int = 0;
        struct Host {
            marker : int = 7;
            struct DefaultFirst {
                value : int;
                DefaultFirst() : value(0) {}
                DefaultFirst(v : int, extra : int = 0) : value(v + extra) {}
                read() : int { return value + marker; }
            }
            struct CopyFirst {
                value : int;
                CopyFirst(other : const CopyFirst&) : value(other.value) {}
                CopyFirst(v : int) : value(v) {}
                CopyFirst() : value(0) {}
                read() : int { return value + marker; }
            }
            struct Templated {
                value : int;
                template<typename T>
                Templated(v : T) : value(v) {}
                read() : int { return value + marker; }
            }
            struct OuterArgument {
                value : int;
                OuterArgument(source : Host&) : value(source.marker + 28) {}
                read() : int { return value + marker; }
            }
            once(value : CopyFirst&) : CopyFirst& { ++sources; return value; }
            run() : int {
                first : DefaultFirst(35);
                second : CopyFirst(35);
                copied : CopyFirst(once(second));
                heap : DefaultFirst! = new DefaultFirst(35);
                values : CopyFirst(second)[2];
                count : int = 2;
                heapValues : CopyFirst[]! = new CopyFirst(second)[count];
                templated : Templated(35);
                outerArgument : OuterArgument(this);
                result : int = first.read() + copied.read() + heap.read()
                    + values[0].read() + values[1].read()
                    + heapValues[1].read() + templated.read() + outerArgument.read();
                delete heap;
                delete heapValues;
                return result;
            }
        }
        run() : int {
            host : Host;
            result : int = host.run();
            if (sources != 1) return -1;
            return result;
        }
    )K");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run);
    CHECK(run() == 336);
}

TEST_CASE("Non-static inner member-template copy recipes bind their parent whatever their order",
          "[gen][nested][inner][copy][ranked-copy]") {
    auto jit = gen_jit(R"K(
        module gen_nested_structs_recipe_probe;
        tpl : int = 0;
        ded : int = 0;
        struct Host {
            marker : int = 7;
            struct RecipeLast {
                value : int;
                RecipeLast() : value(1) {}
                RecipeLast(other : const RecipeLast&) : value(other.value + marker) { ++ded; }
                template<typename U> RecipeLast(other : U&) : value(2) { ++tpl; }
            }
            struct RecipeFirst {
                value : int;
                RecipeFirst() : value(1) {}
                template<typename U> RecipeFirst(other : U&) : value(2) { ++tpl; }
                RecipeFirst(other : const RecipeFirst&) : value(other.value + marker) { ++ded; }
            }
            last() : int {
                tpl = 0; ded = 0;
                a : RecipeLast;
                ro : const RecipeLast& = a;
                p : RecipeLast! = new RecipeLast(a);
                q : RecipeLast! = new RecipeLast(ro);
                result : int = tpl * 100 + ded + p.value * 1000 + q.value * 10000;
                delete p;
                delete q;
                return result;
            }
            first() : int {
                tpl = 0; ded = 0;
                a : RecipeFirst;
                ro : const RecipeFirst& = a;
                p : RecipeFirst! = new RecipeFirst(a);
                q : RecipeFirst! = new RecipeFirst(ro);
                result : int = tpl * 100 + ded + p.value * 1000 + q.value * 10000;
                delete p;
                delete q;
                return result;
            }
        }
        last() : int { host : Host; return host.last(); }
        first() : int { host : Host; return host.first(); }
    )K");
    REQUIRE(jit);
    auto last = jit->lookup_symbol<int(*)()>("last");
    auto first = jit->lookup_symbol<int(*)()>("first");
    REQUIRE(last);
    REQUIRE(first);
    // The mutable source selects the generic recipe, the const source the dedicated copy.
    CHECK(last() == 101 + 2 * 1000 + 8 * 10000);
    CHECK(first() == 101 + 2 * 1000 + 8 * 10000);
}

TEST_CASE("Non-static inner generated copies rank their leaf copies and keep the parent",
          "[gen][nested][inner][copy][ranked-copy]") {
    auto jit = gen_jit(R"K(
        module gen_nested_structs_ranked_leaf;
        mutableCopies : int = 0;
        recipes : int = 0;
        struct Leaf {
            n : int;
            Leaf() { n = 1; }
            Leaf(other : const Leaf&) -> delete;
            Leaf(other : Leaf&) { ++mutableCopies; n = other.n + 100; }
            ~Leaf() {}
        }
        struct RecipeLeaf {
            n : int;
            RecipeLeaf() { n = 1; }
            RecipeLeaf(other : const RecipeLeaf&) -> delete;
            template<typename U> RecipeLeaf(other : U&) { ++recipes; n = 2; }
            ~RecipeLeaf() {}
        }
        struct Host {
            marker : int = 7;
            struct Pair {
                leaf : Leaf;
                Pair() {}
                read() : int { return leaf.n + marker; }
            }
            struct RecipePair {
                leaf : RecipeLeaf;
                RecipePair() {}
                read() : int { return leaf.n + marker; }
            }
            plain() : int {
                mutableCopies = 0;
                a : Pair;
                b : Pair = a;
                return mutableCopies * 1000 + b.read();
            }
            recipe() : int {
                recipes = 0;
                a : RecipePair;
                b : RecipePair = a;
                return recipes * 1000 + b.read();
            }
        }
        plain() : int { host : Host; return host.plain(); }
        recipe() : int { host : Host; return host.recipe(); }
    )K");
    REQUIRE(jit);
    auto plain = jit->lookup_symbol<int(*)()>("plain");
    auto recipe = jit->lookup_symbol<int(*)()>("recipe");
    REQUIRE(plain);
    REQUIRE(recipe);
    // The deleted const leaf copy leaves the mutable-source form, whose leaf still reads the parent.
    CHECK(plain() == 1000 + 101 + 7);
    CHECK(recipe() == 1000 + 2 + 7);
}

TEST_CASE("Non-static inner copy recipes with an empty pack tail keep their parent",
          "[gen][nested][inner][copy][ranked-copy]") {
    auto jit = gen_jit(R"K(
        module gen_nested_structs_pack_tail;
        tpl : int = 0;
        struct Host {
            marker : int = 7;
            struct Packed {
                n : int;
                Packed() { n = 1; }
                template<typename U, typename... Ts> Packed(first : U&, Ts... rest) { ++tpl; n = marker + 100; }
            }
            run() : int {
                tpl = 0;
                a : Packed;
                p : Packed! = new Packed(a);
                result : int = tpl * 1000 + p.n;
                delete p;
                return result;
            }
        }
        run() : int { host : Host; return host.run(); }
    )K");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run);
    CHECK(run() == 1107);
}

TEST_CASE("Non-static inner struct: memberwise copy support does not break plain construction",
          "[gen][nested][inner][copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_10;

        copies : int = 0;
        drops : int = 0;

        struct Part {
            value : int;
            Part() : value(0) {}
            Part(other : const Part&) : value(other.value) { ++copies; }
            ~Part() { ++drops; }
        }

        struct Host {
            marker : int;

            struct Inner {
                part : Part;
                read() : int { return part.value + marker; }
            }

            construct() : int {
                value : Inner;
                value.part.value = 35;
                return value.read();
            }
        }

        run() : int {
            copies = 0;
            drops = 0;
            host : Host;
            host.marker = 7;
            return host.construct();
        }

        getCopies() : int { return copies; }
        getDrops() : int { return drops; }
    )SRC");
    REQUIRE(jit);

    auto run = jit->lookup_symbol<int(*)()>("run");
    auto get_copies = jit->lookup_symbol<int(*)()>("getCopies");
    auto get_drops = jit->lookup_symbol<int(*)()>("getDrops");
    REQUIRE(run != nullptr);
    REQUIRE(get_copies != nullptr);
    REQUIRE(get_drops != nullptr);

    CHECK(run() == 42);
    CHECK(get_copies() == 0);
    CHECK(get_drops() == 1);
}

TEST_CASE("Non-static inner copies preserve access and const-source checks",
          "[gen][nested][inner][copy]") {
    std::string source;
    SECTION("private copy remains inaccessible outside its declaring inner type") {
        source = R"K(
            module inner_copy_access;
            struct Host {
                struct Inner {
                    public Inner() {}
                    private Inner(other : const Inner&) {}
                }
                run() { first : Inner; second : Inner = first; }
            }
        )K";
    }
    SECTION("const source cannot bind to a mutable copy constructor") {
        source = R"K(
            module inner_copy_const;
            struct Host {
                struct Inner {
                    Inner() {}
                    Inner(other : Inner&) {}
                }
                run(source : const Inner&) { copied : Inner = source; }
            }
        )K";
    }
    REQUIRE_THROWS_AS(gen_jit_throws(source, false, false), k::log::compiler_error);
}

TEST_CASE("Non-static inner struct: copies keep the source enclosing instance",
          "[gen][nested][inner][copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_11;

        copies : int = 0;
        drops : int = 0;

        struct Part {
            value : int;
            Part() : value(0) {}
            Part(other : const Part&) : value(other.value) { ++copies; }
            ~Part() { ++drops; }
        }

        struct Host {
            marker : int;

            struct Inner {
                part : Part;
                read() : int { return part.value + marker; }
            }

            struct Manual {
                part : Part;
                Manual() {}
                Manual(other : const Manual&) : part(other.part) {}
                read() : int { return part.value + marker; }
            }

            struct DerivedManual : public Manual {
                DerivedManual(parent : Host&) : Manual(parent) {}
                DerivedManual(other : const DerivedManual&) : Manual(other) {}
            }

            copyGenerated() : int {
                original : Inner;
                original.part.value = 35;
                copied : Inner = original;
                return copied.read();
            }

            copyManual() : int {
                original : Manual;
                original.part.value = 35;
                copied : Manual = original;
                return copied.read();
            }

            constructManual() : int {
                original : Manual;
                original.part.value = 35;
                copied : Manual(original);
                return copied.read();
            }

            readByValue(value : Inner) : int { return value.read(); }

            passByValue() : int {
                original : Inner;
                original.part.value = 35;
                return readByValue(original);
            }

            copyOnHeap() : int {
                original : Inner;
                original.part.value = 35;
                heap : Inner! = new Inner(original);
                result : int = heap.read();
                delete heap;
                return result;
            }

            assignGenerated(other : Host&) : int {
                original : Inner;
                original.part.value = 35;
                return other.assignFrom(original);
            }

            assignFrom(source : const Inner&) : int {
                target : Inner;
                target = source;
                return target.read();
            }

            // Copies are made inside another Host instance: the copy must keep
            // the parent of its source, not the current 'this'.
            adopt(source : const Inner&) : int {
                copied : Inner = source;
                return copied.read();
            }

            adoptManual(source : const Manual&) : int {
                copied : Manual = source;
                return copied.read();
            }

            adoptDerived(source : const DerivedManual&) : int {
                copied : Manual(source);
                return copied.read();
            }

            giveTo(other : Host&) : int {
                local : Inner;
                local.part.value = 35;
                return other.adopt(local);
            }

            giveManualTo(other : Host&) : int {
                local : Manual;
                local.part.value = 35;
                return other.adoptManual(local);
            }

            giveDerivedTo(other : Host&) : int {
                local : DerivedManual(this);
                local.part.value = 35;
                return other.adoptDerived(local);
            }
        }

        runCopyGenerated() : int {
            copies = 0;
            drops = 0;
            host : Host;
            host.marker = 7;
            return host.copyGenerated();
        }

        runCopyManual() : int {
            copies = 0;
            drops = 0;
            host : Host;
            host.marker = 7;
            return host.copyManual();
        }

        runConstructManual() : int {
            copies = 0;
            drops = 0;
            host : Host;
            host.marker = 7;
            return host.constructManual();
        }

        runPassByValue() : int {
            copies = 0;
            drops = 0;
            host : Host;
            host.marker = 7;
            return host.passByValue();
        }

        runCopyOnHeap() : int {
            copies = 0;
            drops = 0;
            host : Host;
            host.marker = 7;
            return host.copyOnHeap();
        }

        runCrossHost() : int {
            copies = 0;
            drops = 0;
            first : Host;
            first.marker = 7;
            second : Host;
            second.marker = 100;
            return first.giveTo(second);
        }

        runCrossHostManual() : int {
            copies = 0;
            drops = 0;
            first : Host;
            first.marker = 7;
            second : Host;
            second.marker = 100;
            return first.giveManualTo(second);
        }

        runCrossHostDerived() : int {
            copies = 0;
            drops = 0;
            first : Host;
            first.marker = 7;
            second : Host;
            second.marker = 100;
            return first.giveDerivedTo(second);
        }

        runAssignGenerated() : int {
            copies = 0;
            drops = 0;
            first : Host;
            first.marker = 7;
            second : Host;
            second.marker = 100;
            return first.assignGenerated(second);
        }

        getCopies() : int { return copies; }
        getDrops() : int { return drops; }
    )SRC");
    REQUIRE(jit);

    auto get_copies = jit->lookup_symbol<int(*)()>("getCopies");
    auto get_drops = jit->lookup_symbol<int(*)()>("getDrops");
    REQUIRE(get_copies != nullptr);
    REQUIRE(get_drops != nullptr);

    // Each probe: source part + exactly one copied part, both destroyed.
    for (const char* name : {"runCopyGenerated", "runCopyManual", "runConstructManual",
                             "runPassByValue", "runCopyOnHeap", "runCrossHost",
                             "runCrossHostManual", "runCrossHostDerived"}) {
        INFO("probe: " << name);
        auto run = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(run != nullptr);
        CHECK(run() == 42);
        CHECK(get_copies() == 1);
        CHECK(get_drops() == 2);
    }
    auto assign = jit->lookup_symbol<int(*)()>("runAssignGenerated");
    REQUIRE(assign);
    CHECK(assign() == 42);
    CHECK(get_copies() == 1);
    CHECK(get_drops() == 3);
}

TEST_CASE("Non-static inner base: generated derived copy does not default-initialize its base",
          "[gen][nested][inner][copy][base]") {
    auto jit = gen_jit(R"SRC(
        module gen_nested_structs_12;

        built : int = 0;
        copies : int = 0;

        struct Host {
            marker : int;

            struct Inner {
                value : int;
                Inner() : value(0) { ++built; }
                Inner(other : const Inner&) : value(other.value) { ++copies; }
                read() : int { return value + marker; }
            }

            // No user copy constructor: the copy is generated and must reuse Inner's copy.
            struct Derived : public Inner {
                extra : int;
                Derived(parent : Host&) : Inner(parent), extra(5) {}
                total() : int { return read() + extra; }
            }

            copySame() : int {
                original : Derived(this);
                original.value = 30;
                copied : Derived = original;
                return copied.total();
            }

            // The copy keeps the parent of its source, not the current 'this'.
            adopt(source : const Derived&) : int {
                copied : Derived = source;
                return copied.total();
            }

            giveTo(other : Host&) : int {
                local : Derived(this);
                local.value = 30;
                return other.adopt(local);
            }
        }

        runCopySame() : int {
            built = 0;
            copies = 0;
            host : Host;
            host.marker = 7;
            return host.copySame();
        }

        runCrossHost() : int {
            built = 0;
            copies = 0;
            first : Host;
            first.marker = 7;
            second : Host;
            second.marker = 100;
            return first.giveTo(second);
        }

        getBuilt() : int { return built; }
        getCopies() : int { return copies; }
    )SRC");
    REQUIRE(jit);

    auto get_built = jit->lookup_symbol<int(*)()>("getBuilt");
    auto get_copies = jit->lookup_symbol<int(*)()>("getCopies");
    REQUIRE(get_built != nullptr);
    REQUIRE(get_copies != nullptr);

    // The base is constructed once through the user initializer, then copied once.
    for (const char* name : {"runCopySame", "runCrossHost"}) {
        INFO("probe: " << name);
        auto run = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(run != nullptr);
        CHECK(run() == 42);
        CHECK(get_built() == 1);
        CHECK(get_copies() == 1);
    }
}
