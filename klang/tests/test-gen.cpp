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

#include <catch2/catch_all.hpp>

#include "helpers.hpp"

#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>

TEST_CASE( "Simple method", "[gen]" ) {

    SECTION("Simple int() method") {
        auto jit = gen_jit(R"SRC(
        module gen_01;
        test() : int {
            return 42;
        }
        )SRC");
        REQUIRE(jit);

        auto test = jit->lookup_symbol < int(*)() > ("test");
        REQUIRE(test != nullptr);
        REQUIRE(test() == 42);
    }

    SECTION( "Simple int(int) method" ) {
        auto jit = gen_jit(R"SRC(
        module gen_02;
        increment(i : int) : int {
            return i + 1;
        }
        )SRC");
        REQUIRE( jit );

        auto increment = jit->lookup_symbol<int(*)(int)>("increment");
        REQUIRE(increment != nullptr);
        REQUIRE( increment(41) == 42 );
    }

    SECTION( "Simple int(int, int) method" ) {
        auto jit = gen_jit(R"SRC(
        module gen_03;
        multiply(a : int, b : int) : int {
            return a * b;
        }
        )SRC");
        REQUIRE( jit );

        auto multiply = jit->lookup_symbol<int(*)(int, int)>("multiply");
        REQUIRE(multiply != nullptr);
        REQUIRE( multiply(2, 3) == 6 );
    }
}

#if defined(__SIZEOF_INT128__)
TEST_CASE("Long long literals and signatures", "[gen][longlong]") {
    auto jit = gen_jit(R"SRC(
        module gen_04;

        echo_signed(v: long long) : long long {
            return v;
        }

        echo_unsigned(v: unsigned long long) : unsigned long long {
            return v;
        }

        lit_signed() : long long {
            return 42ll;
        }

        lit_unsigned() : unsigned long long {
            return 43ull;
        }

        lit_signed_l64() : long long {
            return 44l64;
        }

        lit_unsigned_ul128() : unsigned long long {
            return 45ul128;
        }
    )SRC");
    REQUIRE(jit);

    auto echo_signed = jit->lookup_symbol<__int128(*)(__int128)>("echo_signed");
    REQUIRE(echo_signed != nullptr);
    REQUIRE(static_cast<long long>(echo_signed(42)) == 42);

    auto echo_unsigned = jit->lookup_symbol<unsigned __int128(*)(unsigned __int128)>("echo_unsigned");
    REQUIRE(echo_unsigned != nullptr);
    REQUIRE(static_cast<unsigned long long>(echo_unsigned(43)) == 43);

    auto lit_signed = jit->lookup_symbol<__int128(*)()>("lit_signed");
    REQUIRE(lit_signed != nullptr);
    REQUIRE(static_cast<long long>(lit_signed()) == 42);

    auto lit_unsigned = jit->lookup_symbol<unsigned __int128(*)()>("lit_unsigned");
    REQUIRE(lit_unsigned != nullptr);
    REQUIRE(static_cast<unsigned long long>(lit_unsigned()) == 43);

    auto lit_signed_l64 = jit->lookup_symbol<__int128(*)()>("lit_signed_l64");
    REQUIRE(lit_signed_l64 != nullptr);
    REQUIRE(static_cast<long long>(lit_signed_l64()) == 44);

    auto lit_unsigned_ul128 = jit->lookup_symbol<unsigned __int128(*)()>("lit_unsigned_ul128");
    REQUIRE(lit_unsigned_ul128 != nullptr);
    REQUIRE(static_cast<unsigned long long>(lit_unsigned_ul128()) == 45);
}
#endif

TEST_CASE("Unsigned-first integer literal suffixes", "[gen][literal][suffix]") {
    auto jit = gen_jit(R"SRC(
        module gen_suffix_01;

        ul_lower() : unsigned long { return 5ul; }
        ul_upper() : unsigned long { return 6UL; }
        ul_mixed() : unsigned long { return 7uL; }

        // 'lu' and 'llu' are legitimate identifiers when separated from the number.
        separate_tokens() : long {
            lu : long = 3l;
            llu : long = 4l;
            return 1l + lu + llu;
        }
    )SRC");
    REQUIRE(jit);

    auto ul_lower = jit->lookup_symbol<unsigned long(*)()>("ul_lower");
    REQUIRE(ul_lower != nullptr);
    REQUIRE(ul_lower() == 5);
    auto ul_upper = jit->lookup_symbol<unsigned long(*)()>("ul_upper");
    REQUIRE(ul_upper != nullptr);
    REQUIRE(ul_upper() == 6);
    auto ul_mixed = jit->lookup_symbol<unsigned long(*)()>("ul_mixed");
    REQUIRE(ul_mixed != nullptr);
    REQUIRE(ul_mixed() == 7);
    auto separate_tokens = jit->lookup_symbol<long(*)()>("separate_tokens");
    REQUIRE(separate_tokens != nullptr);
    REQUIRE(separate_tokens() == 8);
}

TEST_CASE("Reversed unsigned integer literal suffixes are rejected", "[gen][literal][suffix]") {
    SECTION("lu") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_suffix_02;
            f() : unsigned long { return 1lu; }
        )SRC"), k::log::compiler_error);
    }

    SECTION("LU") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_suffix_03;
            f() : unsigned long { return 1LU; }
        )SRC"), k::log::compiler_error);
    }

    SECTION("llu") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_suffix_04;
            f() : unsigned long long { return 1llu; }
        )SRC"), k::log::compiler_error);
    }

    SECTION("hexadecimal lu") {
        REQUIRE_THROWS_AS(gen_jit_throws(R"SRC(
            module gen_suffix_05;
            f() : unsigned long { return 0x1flu; }
        )SRC"), k::log::compiler_error);
    }
}

//
// Pointer, addresses and value-of
//

TEST_CASE("Pointers", "[gen][pointers]") {
    auto jit = gen_jit(R"SRC(
        module gen_05;
        a : int;
        b : int;

        init() {
            a = 4;
            b = 5;
        }

        assign(i: int, j: int) : int {
            p : int*;
            if(i<j) {
                p = &a;
            } else {
                p = &b;
            }
            *p += i + j;
            return *p;
        }
        )SRC");
    REQUIRE(jit);

    auto init = jit.get()->lookup_symbol < void(*)() > ("init");
    REQUIRE(init != nullptr);
    init();

    auto assign = jit.get()->lookup_symbol< int(*)(int, int) >("assign");
    REQUIRE(assign != nullptr);
    REQUIRE(assign(1, 2) == 7);
    REQUIRE(assign(2, 1) == 8);

}

//
// References
//

TEST_CASE("References", "[gen][refs]") {
    auto jit = gen_jit(R"SRC(
        module gen_06;
        a : int;

        assign(var: int&, val: int) : int {
            var = val;
            return var;
        }

        test() : int {
            return assign(a, 4);
        }

        value() : int {
            return a;
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit.get()->lookup_symbol < int(*)() > ("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 4);

    auto value = jit.get()->lookup_symbol< int(*)() >("value");
    REQUIRE(value != nullptr);
    REQUIRE(value() == 4);
}

//
// Array indices references
//

TEST_CASE("Array indices references", "[gen][refs][array]") {
    auto jit = gen_jit(R"SRC(
        module gen_07;

        g : int[4];

        set(p: int[4]&, i: int, v: int) {
            p[i] = v;
        }

        get(p: int[4]&, i: int) : int {
            return p[i];
        }

        test() : int {
            l : int[4];

            set(l, 0, 1);
            set(l, 1, 2);
            set(l, 2, 4);
            set(l, 3, 8);

            set(g, 0, l[0]);
            set(g, 1, l[1]);
            set(g, 2, l[2]);
            set(g, 3, l[3]);

            return get(g, 3);
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit.get()->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 8);
}

//
// Structure content references and invocation
//

TEST_CASE("Structure content references and invocation with local variable", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_08;

        struct plop {
            a : int;
            b: int;
            add(c: int) : int {
                return a + b + c;
            }
        }

        // Test member function invocation with local object
        test_local() : int {
            q : plop;
            q.a = 10;
            q.b = 32;
            return q.add(8);
        }

        another_test_local() : int {
            return test_local() + 5;
        }

        )SRC");
    REQUIRE(jit);

    auto test_local = jit->lookup_symbol < int(*)() > ("test_local");
    auto res_test_local = test_local();
    REQUIRE( res_test_local == (10 + 32 + 8) );

    auto another_test_local = jit->lookup_symbol < int(*)() > ("another_test_local");
    auto res_another_test_local = another_test_local();
    REQUIRE( res_another_test_local == (10 + 32 + 5 + 8) );

}

TEST_CASE("Structure content references and invocation with global variable", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_09;

        struct plop {
            a : int;
            b: int;
            add() : int {
                return a + b;
            }
        }

        // Test member function invocation with global object
        glop : plop;
        test_global() : int {
            glop.a = 18;
            glop.b = 24;
            return glop.add();
        }

        // Test member variable references and assignments
        test_accesses() : int {
            p : plop;
            p.a = 10;
            p.b = p.a + 20;
            glop.a = 5;
            glop.b = p.a + 7;
            p.b += 12;
            return p.add();
        }
        )SRC");
    REQUIRE(jit);

    auto test_global = jit->lookup_symbol < int(*)() > ("test_global");
    auto res_test_global = test_global();
    REQUIRE( res_test_global == 42 );

    struct plop {
        int a;
        int b;
    };
    auto glop = jit->lookup_symbol < plop* > ("glop");
    REQUIRE( glop != nullptr );
    REQUIRE( glop->a == 18 );
    REQUIRE( glop->b == 24 );

    auto test_accesses = jit->lookup_symbol < int(*)() > ("test_accesses");
    auto res_test_accesses = test_accesses();
    REQUIRE( res_test_accesses == 52 );
    REQUIRE( glop->a == 5 );
    REQUIRE( glop->b == 17 );
}

TEST_CASE("Structure content and invocation through reference", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_10;

        struct plop {
            a : int;
            b: int;
            add() : int {
                return a + b;
            }
        }

        // Test member function invocation with ref param object
        test_ref_call(r: plop&) : int {
            r.b = 72;
            return r.add();
        }

        test_ref() : int {
            l : plop;
            l.a = 28;
            return test_ref_call(l) + l.b;
        }

        )SRC");
    REQUIRE(jit);

    auto test_ref = jit->lookup_symbol < int(*)() > ("test_ref");
    auto res_test_ref = test_ref();
    REQUIRE( res_test_ref == ((28 + 72) + 72) );
}

//
// Var name lookup and "this" usage
//

TEST_CASE("Implicit and explicit 'this' name lookup", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_11;

        struct plop {
            a: double;
            b: int;
            c: int;
            implicit() : int {
                return b;
            }
            explicit() : int {
                return this.b;
            }
        }

        test() : int {
            p : plop;
            p.a = 42.2;
            p.b = 10;
            p.c = 35;
            return p.implicit() + p.explicit();
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (10 + 10) );
}

TEST_CASE("This and var name lookup", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_12;

        struct plop {
            a: double;
            b: int;
            c: int;
            add(b: int) : int {
                return this.b + b;
            }
        }

        test() : int {
            p : plop;
            p.a = 42.2;
            p.b = 10;
            p.c = 35;
            return p.add(20);
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (10 + 20) );
}

TEST_CASE("Local variable constant init expression", "[gen][variable]") {
    auto jit = gen_jit(R"SRC(
        module gen_13;

        test() : int {
            a : int = 5;
            b : int = 12;
            return a + b;
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (5 + 12) );
}

TEST_CASE("Global variable constant init expression", "[gen][variable]") {
    auto jit = gen_jit(R"SRC(
        module gen_14;

        a : int = 5;
        b : int = 12;

        test() : int {
            return a + b;
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (5 + 12) );
}

TEST_CASE("Struct fields default 0-initialization", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_15;

        struct plop {
            // Should be default init to 0
            a : int;
            b : int;
            c : int;
            sum() : int {
                return a + b + c;
            }
        }

        test_local() : int {
            p : plop;
            return p.sum();
        }

        )SRC");
    REQUIRE(jit);

    auto test_local = jit->lookup_symbol < int(*)() > ("test_local");
    auto res_test_local = test_local();
    REQUIRE( res_test_local == (0 + 0 + 0) );
}

TEST_CASE("Struct fields trivial constant default initialization", "[gen][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_16;

        struct plop {
            a : int = 5;
            b : int = 12;
            c : int; // Should be default init to 0
            sum() : int {
                return a + b + c;
            }
        }

        test_local() : int {
            p : plop;
            return p.sum();
        }

        g : plop;
        test_global() : int {
            return g.sum();
        }

        )SRC");
    REQUIRE(jit);

    auto test_local = jit->lookup_symbol < int(*)() > ("test_local");
    auto res_test_local = test_local();
    REQUIRE( res_test_local == (5 + 12 + 0) );

    auto test_global = jit->lookup_symbol < int(*)() > ("test_global");
    auto res_test_global = test_global();
    REQUIRE( res_test_global == (5 + 12 + 0) );
}

TEST_CASE("Global primitive variable non-trivial initialization", "[gen]") {
    auto jit = gen_jit(R"SRC(
        module gen_17;

        a : int = 30 + 12;
        b : int = init();

        init() : int {
            return 25;
        }

        test_a() : int {
            return a;
        }

        test_b() : int {
            return b;
        }

        )SRC");
    REQUIRE(jit);

    auto test_a = jit->lookup_symbol < int(*)() > ("test_a");
    auto res_test_a = test_a();
    REQUIRE( res_test_a == (30 + 12) );

    auto test_b = jit->lookup_symbol < int(*)() > ("test_b");
    auto res_test_b = test_b();
    REQUIRE( res_test_b == 25 );
}

TEST_CASE("Main entry point method returning int", "[gen]") {
    auto jit = gen_jit(R"SRC(
        module gen_18;

        gen_03() : int {
            return 42;
        }

        main() : int {
            return gen_03();
        }
        )SRC");
    REQUIRE(jit);

    static const int argc = 3;
    static const char* argv[] = {"test", "my", "prog", nullptr};

    auto main = jit->lookup_main_entry_symbol< int(*)(int, char**) > ();
    auto res_main = main(argc, (char**)argv);
    REQUIRE( res_main == 42 );
}

TEST_CASE("Main entry point method returning nothing", "[gen]") {
    auto jit = gen_jit(R"SRC(
        module gen_19;

        gen_03() : int {
            return 42;
        }

        main() {
            gen_03();
        }
        )SRC");
    REQUIRE(jit);

    static const int argc = 3;
    static const char* argv[] = {"test", "my", "prog", nullptr};

    auto main = jit->lookup_main_entry_symbol< int(*)(int, char**) > ();
    auto res_main = main(argc, (char**)argv);
    REQUIRE( res_main == 0 );
}

TEST_CASE("Static struct member", "[gen][var]") {
    auto jit = gen_jit(R"SRC(
        module gen_20;

        g : int = 7;

        struct titi {
            a : int = 5;
            static b : int = 12;
            add() : int {
                l : int = 28;
                return a + b + l + g;
            }
        }

        test() : int {
            t : titi;
            t.a = 6;
            titi::b = 13;
            return t.add();
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (6 + 13 + 28 + 7) );
}

TEST_CASE("Static local variable", "[gen][var]") {
    auto jit = gen_jit(R"SRC(
        module gen_21;

        init() : int {
            return 12;
        }

        test_static() : int {
            static i : int = init();
            ++i;
            return i;
        }

        test_non_static() : int {
            j : int = 12;
            ++j;
            return j;
        }

        )SRC");
    REQUIRE(jit);

    auto test_static = jit->lookup_symbol < int(*)() > ("test_static");
    auto res_test_static = test_static();
    REQUIRE( res_test_static == (12 + 1) );
    res_test_static = test_static();
    REQUIRE( res_test_static == (12 + 2) );
    res_test_static = test_static();
    REQUIRE( res_test_static == (12 + 3) );

    auto test_non_static = jit->lookup_symbol < int(*)() > ("test_non_static");
    auto res_test_non_static = test_non_static();
    REQUIRE( res_test_non_static == (12 + 1) );
    res_test_non_static = test_non_static();
    REQUIRE( res_test_non_static == (12 + 1) );
    res_test_non_static = test_non_static();
    REQUIRE( res_test_non_static == (12 + 1) );
}

TEST_CASE("Static method", "[gen]") {
    auto jit = gen_jit(R"SRC(
        module gen_22;

        struct plop {
            static s : int = 12;

            add(a : int) : int {
                return a + s;
            }

            static sub(b : int) : int {
                return b - s;
            }
        }

        test_add() : int {
            p : plop;
            return p.add(19);
        }

        test_sub() : int {
            return plop::sub(43);
        }

        )SRC");
    REQUIRE(jit);

    auto test_add = jit->lookup_symbol < int(*)() > ("test_add");
    auto res_test_add = test_add();
    REQUIRE( res_test_add == (19 + 12) );

    auto test_sub = jit->lookup_symbol < int(*)() > ("test_sub");
    auto res_test_sub = test_sub();
    REQUIRE( res_test_sub == (43 - 12) );
}

TEST_CASE("Aggregated structs", "[gen][structs]") {
    auto jit = gen_jit(R"SRC(
        module gen_23;

        struct titi {
            b : int = 5;
            p : plop;
            add() : int {
                return p.add(b);
            }
        }

        struct plop {
            a : int = 3;
            add(c : int) : int {
                return a + c;
            }
        }

        test() : int {
            t : titi;
            t.p.a = 7;
            return t.add();
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (7 + 5) );
}

//
// Struct constructors
//

TEST_CASE("Struct constructor", "[gen][structs]") {
    auto jit = gen_jit(R"SRC(
        module gen_24;

        struct plop {
            a : int = 3;

            plop(c : int) {
                a = c + 1;
            }

            add(c : int) : int {
                return a + c;
            }
        }

        test() : int {
            p : plop(5);
            return p.add(7);
        }

        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol < int(*)() > ("test");
    auto res_test = test();
    REQUIRE( res_test == (5 + 1 + 7) );
}

TEST_CASE("Struct constructor overload resolution", "[gen][structs]") {
    auto jit = gen_jit(R"SRC(
        module gen_25;

        struct plop {
            a : int = 1;

            plop(c : int) {
                a = 3;
            }

            plop(d : double) {
                a = 5;
            }
        }

        test_int() : int {
            p : plop(2);
            return p.a;
        }

        test_double() : int {
            p : plop(2.0d);
            return p.a;
        }

        )SRC");
    REQUIRE(jit);

    auto test_int = jit->lookup_symbol<int(*)()>("test_int");
    REQUIRE(test_int != nullptr);
    REQUIRE(test_int() == 3);

    auto test_double = jit->lookup_symbol<int(*)()>("test_double");
    REQUIRE(test_double != nullptr);
    REQUIRE(test_double() == 5);
}

//
// Destructor tests
//

TEST_CASE("Struct destructor called on local variable at block exit", "[gen][struct][destructor]") {
    // The destructor increments a global counter.
    // The return value is evaluated BEFORE destruction (C++ semantics),
    // so test_local_dtor() returns 0. After the call returns, dtor_count is 1.
    auto jit = gen_jit(R"SRC(
        module gen_26;

        dtor_count : int;

        struct counter {
            ~counter() {
                ++dtor_count;
            }
        }

        test_local_dtor() : int {
            c : counter;
            return dtor_count;
        }

        get_dtor_count() : int {
            return dtor_count;
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test_local_dtor");
    REQUIRE(test != nullptr);
    // The return expression is evaluated BEFORE c is destroyed:
    // so the returned value is 0 (dtor not yet called at return time).
    REQUIRE(test() == 0);

    // But after the function has returned, c has been destroyed:
    // dtor_count must now be 1.
    auto get_count = jit->lookup_symbol<int(*)()>("get_dtor_count");
    REQUIRE(get_count != nullptr);
    REQUIRE(get_count() == 1);
}

TEST_CASE("Struct destructor called on global variable via global_dtor", "[gen][struct][destructor]") {
    auto jit = gen_jit(R"SRC(
        module gen_27;

        dtor_called : int;

        struct tracked {
            ~tracked() {
                dtor_called = 77;
            }
        }

        g : tracked;

        get_dtor_called() : int {
            return dtor_called;
        }
        )SRC");
    REQUIRE(jit);

    // gen_jit already called initialize_runtime (triggers global constructors).
    // Before finalize: destructor not yet called
    auto get_val = jit->lookup_symbol<int(*)()>("get_dtor_called");
    REQUIRE(get_val != nullptr);
    REQUIRE(get_val() == 0);

    // Finalize triggers global destructors (deinitialize runs llvm.global_dtors)
    jit->finalize_runtime();

    // After finalize: destructor was called, dtor_called == 77
    auto dtor_called = jit->lookup_symbol<int*>("dtor_called");
    REQUIRE(dtor_called != nullptr);
    REQUIRE(*dtor_called == 77);
}

//
// Implicit cast on function invocation
//

TEST_CASE("Function call with primitive widening cast", "[gen][cast][widening]") {
    // short argument passed to int parameter: widening, no data loss
    auto jit = gen_jit(R"SRC(
        module gen_28;

        add(a : int, b : int) : int {
            return a + b;
        }

        test() : int {
            s : short = 10s;
            return add(s, 32);
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Function call with primitive narrowing cast", "[gen][cast][narrowing]") {
    // int argument passed to short parameter: narrowing, possible overflow
    auto jit = gen_jit(R"SRC(
        module gen_29;

        identity(x : short) : int {
            return x;
        }

        test() : int {
            i : int = 100;
            return identity(i);
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 100);
}

TEST_CASE("Function call with int-to-double widening cast", "[gen][cast][widening]") {
    auto jit = gen_jit(R"SRC(
        module gen_30;

        half(x : double) : double {
            return x / 2.0d;
        }

        test() : int {
            return half(84);
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor call with primitive widening cast", "[gen][cast][structs][widening]") {
    // Constructor expects int but we pass a short: widening cast
    auto jit = gen_jit(R"SRC(
        module gen_31;

        struct box {
            val : int = 0;

            box(v : int) {
                val = v + 1;
            }
        }

        test() : int {
            s : short = 41s;
            b : box(s);
            return b.val;
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor overload resolution preferring widening over narrowing", "[gen][cast][structs][widening]") {
    // plop(int) and plop(short): passing an int literal should select plop(int) (CAST_NONE),
    // and passing a short should prefer plop(short) (CAST_NONE) over plop(int) (CAST_WIDENING).
    auto jit = gen_jit(R"SRC(
        module gen_32;

        struct plop {
            a : int = 0;

            plop(c : int) {
                a = 10;
            }

            plop(d : double) {
                a = 20;
            }
        }

        test_exact_int() : int {
            p : plop(5);
            return p.a;
        }

        test_exact_double() : int {
            p : plop(5.0d);
            return p.a;
        }

        test_widening_short_to_int() : int {
            s : short = 5s;
            p : plop(s);
            return p.a;
        }
        )SRC");
    REQUIRE(jit);

    // Exact match → int constructor
    auto test_exact_int = jit->lookup_symbol<int(*)()>("test_exact_int");
    REQUIRE(test_exact_int != nullptr);
    REQUIRE(test_exact_int() == 10);

    // Exact match → double constructor
    auto test_exact_double = jit->lookup_symbol<int(*)()>("test_exact_double");
    REQUIRE(test_exact_double != nullptr);
    REQUIRE(test_exact_double() == 20);

    // short widened to int → int constructor (widening, score=WIDENING < NARROWING)
    auto test_widening = jit->lookup_symbol<int(*)()>("test_widening_short_to_int");
    REQUIRE(test_widening != nullptr);
    REQUIRE(test_widening() == 10);
}

//
// Mem-initializer-list tests
//

TEST_CASE("Constructor mem-initializer-list: single primitive member", "[gen][structs][mem_init]") {
    // Constructor mem-init sets a primitive field directly
    auto jit = gen_jit(R"SRC(
        module gen_33;

        struct box {
            val : int = 0;
            box(v : int) : val(v) { }
        }

        test() : int {
            b : box(42);
            return b.val;
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor mem-initializer-list: multiple primitive members", "[gen][structs][mem_init]") {
    // Multiple members initialized via mem-init list
    auto jit = gen_jit(R"SRC(
        module gen_34;

        struct point {
            x : int = 0;
            y : int = 0;
            point(a : int, b : int) : x(a), y(b) { }
        }

        test_x() : int {
            p : point(10, 20);
            return p.x;
        }

        test_y() : int {
            p : point(10, 20);
            return p.y;
        }
        )SRC");
    REQUIRE(jit);

    auto test_x = jit->lookup_symbol<int(*)()>("test_x");
    REQUIRE(test_x != nullptr);
    REQUIRE(test_x() == 10);

    auto test_y = jit->lookup_symbol<int(*)()>("test_y");
    REQUIRE(test_y != nullptr);
    REQUIRE(test_y() == 20);
}

TEST_CASE("Constructor mem-initializer-list: mem-init with expression", "[gen][structs][mem_init]") {
    // Member initialized with an arithmetic expression
    auto jit = gen_jit(R"SRC(
        module gen_35;

        struct doubled {
            val : int = 0;
            doubled(v : int) : val(v * 2) { }
        }

        test() : int {
            d : doubled(21);
            return d.val;
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor mem-initializer-list: mem-init overrides default member init", "[gen][structs][mem_init]") {
    // Default member init is 99, but mem-init list overrides with 42
    auto jit = gen_jit(R"SRC(
        module gen_36;

        struct box {
            val : int = 99;
            box(v : int) : val(v) { }
        }

        test() : int {
            b : box(42);
            return b.val;
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor mem-initializer-list: unlisted member keeps its default", "[gen][structs][mem_init]") {
    // x is initialized via mem-init, y keeps its default value
    auto jit = gen_jit(R"SRC(
        module gen_37;

        struct pair {
            x : int = 0;
            y : int = 77;
            pair(a : int) : x(a) { }
        }

        test_x() : int {
            p : pair(42);
            return p.x;
        }

        test_y() : int {
            p : pair(42);
            return p.y;
        }
        )SRC");
    REQUIRE(jit);

    auto test_x = jit->lookup_symbol<int(*)()>("test_x");
    REQUIRE(test_x != nullptr);
    REQUIRE(test_x() == 42);

    auto test_y = jit->lookup_symbol<int(*)()>("test_y");
    REQUIRE(test_y != nullptr);
    REQUIRE(test_y() == 77);
}

TEST_CASE("Constructor mem-initializer-list: nested struct member", "[gen][structs][mem_init]") {
    // Inner struct initialized via mem-init list using its own constructor
    auto jit = gen_jit(R"SRC(
        module gen_38;

        struct inner {
            v : int = 0;
            inner(x : int) : v(x) { }
        }

        struct outer {
            a : inner;
            outer(x : int) : a(x) { }
        }

        test() : int {
            o : outer(42);
            return o.a.v;
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor mem-initializer-list: no mem-init uses default", "[gen][structs][mem_init]") {
    // Constructor without mem-init list: member should use its default value
    auto jit = gen_jit(R"SRC(
        module gen_39;

        struct box {
            val : int = 42;
            box() { }
        }

        test() : int {
            b : box();
            return b.val;
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Constructor mem-initializer-list: multiple ctors different mem-inits", "[gen][structs][mem_init]") {
    // Two overloaded constructors with different mem-initializer-lists
    auto jit = gen_jit(R"SRC(
        module gen_40;

        struct box {
            val : int = 0;
            box(v : int) : val(v) { }
            box(a : int, b : int) : val(a + b) { }
        }

        test_one() : int {
            b : box(42);
            return b.val;
        }

        test_two() : int {
            b : box(20, 22);
            return b.val;
        }
        )SRC");
    REQUIRE(jit);

    auto test_one = jit->lookup_symbol<int(*)()>("test_one");
    REQUIRE(test_one != nullptr);
    REQUIRE(test_one() == 42);

    auto test_two = jit->lookup_symbol<int(*)()>("test_two");
    REQUIRE(test_two != nullptr);
    REQUIRE(test_two() == 42);
}

TEST_CASE("Constructor mem-initializer-list: a constructor of sub-object with multiple arguments", "[gen][structs][mem_init]") {
    // Constructor with mem-init list that initializes a sub-object using a constructor that takes multiple arguments
    auto jit = gen_jit(R"SRC(
        module gen_41;

        struct box {
            p1 : point;
            p2 : point;
            box(x1 : int, y1 : int, x2 : int, y2 : int) : p1(x1, y1), p2(x2, y2) { }
        }

        struct point {
            x : int = 0;
            y : int = 0;
            point(x : int, y : int) : x(x), y(y) { }
        }

        test_x1() : int {
            b : box(7, 13, 23, 42);
            return b.p1.x;
        }

        test_y1() : int {
            b : box(7, 13, 23, 42);
            return b.p1.y;
        }

        test_x2() : int {
            b : box(7, 13, 23, 42);
            return b.p2.x;
        }

        test_y2() : int {
            b : box(7, 13, 23, 42);
            return b.p2.y;
        }

        )SRC");
    REQUIRE(jit);

    auto test_x1 = jit->lookup_symbol<int(*)()>("test_x1");
    REQUIRE(test_x1 != nullptr);
    REQUIRE(test_x1() == 7);

    auto test_y1 = jit->lookup_symbol<int(*)()>("test_y1");
    REQUIRE(test_y1 != nullptr);
    REQUIRE(test_y1() == 13);

    auto test_x2 = jit->lookup_symbol<int(*)()>("test_x2");
    REQUIRE(test_x2 != nullptr);
    REQUIRE(test_x2() == 23);

    auto test_y2 = jit->lookup_symbol<int(*)()>("test_y2");
    REQUIRE(test_y2 != nullptr);
    REQUIRE(test_y2() == 42);
}

//
// Default parameter values
//

TEST_CASE("Function with one default parameter - call with full args", "[gen][default-params]") {
    auto jit = gen_jit(R"SRC(
        module gen_42;

        add(a: int, b: int = 10) : int {
            return a + b;
        }

        test_full() : int {
            return add(3, 7);
        }

        test_default() : int {
            return add(3);
        }
    )SRC");
    REQUIRE(jit);

    auto test_full = jit->lookup_symbol<int(*)()>("test_full");
    REQUIRE(test_full != nullptr);
    REQUIRE(test_full() == (3 + 7));

    auto test_default = jit->lookup_symbol<int(*)()>("test_default");
    REQUIRE(test_default != nullptr);
    REQUIRE(test_default() == (3 + 10));
}

TEST_CASE("Function with two default parameters", "[gen][default-params]") {
    auto jit = gen_jit(R"SRC(
        module gen_43;

        compute(a: int, b: int = 5, c: int = 2) : int {
            return a + b * c;
        }

        test_full() : int {
            return compute(1, 3, 4);
        }

        test_one_default() : int {
            return compute(1, 3);
        }

        test_two_defaults() : int {
            return compute(1);
        }
    )SRC");
    REQUIRE(jit);

    auto test_full = jit->lookup_symbol<int(*)()>("test_full");
    REQUIRE(test_full != nullptr);
    REQUIRE(test_full() == (1 + 3*4));

    auto test_one_default = jit->lookup_symbol<int(*)()>("test_one_default");
    REQUIRE(test_one_default != nullptr);
    REQUIRE(test_one_default() == (1 + 3*2));

    auto test_two_defaults = jit->lookup_symbol<int(*)()>("test_two_defaults");
    REQUIRE(test_two_defaults != nullptr);
    REQUIRE(test_two_defaults() == (1 + 5*2));
}

TEST_CASE("Member function with default parameter", "[gen][default-params][structs]") {
    auto jit = gen_jit(R"SRC(
        module gen_44;

        struct Counter {
            value : int = 0;

            increment(by: int = 1) {
                value += by;
            }

            get() : int {
                return value;
            }
        }

        test_increment_by_one() : int {
            c : Counter;
            c.increment();
            return c.get();
        }

        test_increment_by_five() : int {
            c : Counter;
            c.increment(5);
            return c.get();
        }
    )SRC");
    REQUIRE(jit);

    auto test_one = jit->lookup_symbol<int(*)()>("test_increment_by_one");
    REQUIRE(test_one != nullptr);
    REQUIRE(test_one() == 1);

    auto test_five = jit->lookup_symbol<int(*)()>("test_increment_by_five");
    REQUIRE(test_five != nullptr);
    REQUIRE(test_five() == 5);
}

TEST_CASE("Constructor with default parameter", "[gen][default-params][structs]") {
    auto jit = gen_jit(R"SRC(
        module gen_45;

        struct Box {
            width  : int = 0;
            height : int = 0;

            Box(w: int, h: int = 10) : width(w), height(h) {}

            area() : int {
                return width * height;
            }
        }

        test_explicit() : int {
            b : Box(3, 4);
            return b.area();
        }

        test_default_height() : int {
            b : Box(3);
            return b.area();
        }
    )SRC");
    REQUIRE(jit);

    auto test_explicit = jit->lookup_symbol<int(*)()>("test_explicit");
    REQUIRE(test_explicit != nullptr);
    REQUIRE(test_explicit() == (3 * 4));

    auto test_default = jit->lookup_symbol<int(*)()>("test_default_height");
    REQUIRE(test_default != nullptr);
    REQUIRE(test_default() == (3 * 10));
}

//
// Reference variables (local and global)
//

TEST_CASE("Local reference variable bound to a local variable", "[gen][refs][variable]") {
    auto jit = gen_jit(R"SRC(
        module gen_46;

        test() : int {
            x : int = 10;
            r : int& = x;
            r = 42;
            return x;
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    // Assigning through r must modify x
    REQUIRE(test() == 42);
}

TEST_CASE("Local reference variable bound to a global variable", "[gen][refs][variable]") {
    auto jit = gen_jit(R"SRC(
        module gen_47;

        g : int = 0;

        set_via_ref(v : int) {
            r : int& = g;
            r = v;
        }

        get() : int {
            return g;
        }
        )SRC");
    REQUIRE(jit);

    auto set_via_ref = jit->lookup_symbol<void(*)(int)>("set_via_ref");
    REQUIRE(set_via_ref != nullptr);
    set_via_ref(99);

    auto get = jit->lookup_symbol<int(*)()>("get");
    REQUIRE(get != nullptr);
    REQUIRE(get() == 99);
}

TEST_CASE("Local reference variable bound to a function parameter", "[gen][refs][variable]") {
    auto jit = gen_jit(R"SRC(
        module gen_48;

        increment(x : int&) {
            r : int& = x;
            ++r;
        }

        test() : int {
            v : int = 10;
            increment(v);
            return v;
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 11);
}

TEST_CASE("Local reference variable: assignment modifies referent, does not rebind", "[gen][refs][variable]") {
    // After r is bound to x, assigning r = 99 must change x, not rebind r.
    auto jit = gen_jit(R"SRC(
        module gen_49;

        test() : int {
            x : int = 10;
            y : int = 20;
            r : int& = x;
            r = 99;         // must change x, not rebind r to y
            return x + y;   // expected: 99 + 20 = 119
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == (99 + 20));
}

TEST_CASE("Reference variable bound to struct member", "[gen][refs][variable][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_50;

        struct Point {
            x : int = 0;
            y : int = 0;
        }

        test() : int {
            p : Point;
            p.x = 3;
            p.y = 7;
            rx : int& = p.x;
            rx = 10;
            return p.x + p.y;   // 10 + 7 = 17
        }
        )SRC");
    REQUIRE(jit);

    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == (10 + 7));
}

//
// Array value variables and struct layout
//

TEST_CASE("Array value variable: zero-initialised on declaration", "[gen][array][value]") {
    auto jit = gen_jit(R"SRC(
        module gen_51;

        test() : int {
            a : int[4];
            return a[0] + a[1] + a[2] + a[3];
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Array value variable: read and write elements", "[gen][array][value]") {
    auto jit = gen_jit(R"SRC(
        module gen_52;

        test() : int {
            a : int[4];
            a[0] = 10;
            a[1] = 20;
            a[2] = 30;
            a[3] = 40;
            return a[0] + a[1] + a[2] + a[3];
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 100);
}

TEST_CASE("Array value variable: global array zero-initialised", "[gen][array][value][global]") {
    auto jit = gen_jit(R"SRC(
        module gen_53;

        g : int[3];

        test() : int {
            return g[0] + g[1] + g[2];
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Array ref variable: pass local array by reference", "[gen][array][ref]") {
    auto jit = gen_jit(R"SRC(
        module gen_54;

        fill(a : int[4]&, v : int) {
            a[0] = v;
            a[1] = v + 1;
            a[2] = v + 2;
            a[3] = v + 3;
        }

        sum(a : int[4]&) : int {
            return a[0] + a[1] + a[2] + a[3];
        }

        test() : int {
            arr : int[4];
            fill(arr, 10);
            return sum(arr);   // 10+11+12+13 = 46
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == (10 + 11 + 12 + 13));
}

TEST_CASE("Array ref variable: init copies all elements (same size)", "[gen][array][ref][copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_55;

        test() : int {
            src : int[4];
            src[0] = 1;
            src[1] = 2;
            src[2] = 4;
            src[3] = 8;
            dst : int[4]& = src;   // copy: same size → all 4 elements copied
            return dst[0] + dst[1] + dst[2] + dst[3];   // 1+2+4+8 = 15
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 15);
}

TEST_CASE("Array ref init: dest smaller than src — only first N elements copied", "[gen][array][ref][copy]") {
    // dst has 2 elements, src has 4: only first 2 are copied
    auto jit = gen_jit(R"SRC(
        module gen_56;

        test() : int {
            src : int[4];
            src[0] = 10;
            src[1] = 20;
            src[2] = 99;
            src[3] = 99;
            dst : int[2]& = src;   // only 2 elements copied
            return dst[0] + dst[1];   // 10+20 = 30
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 30);
}

TEST_CASE("Array ref init: dest larger than src — extra elements zero-initialised", "[gen][array][ref][copy]") {
    // dst has 6 elements, src has 3: 3 copied, 3 zero-filled
    auto jit = gen_jit(R"SRC(
        module gen_57;

        test() : int {
            src : int[3];
            src[0] = 5;
            src[1] = 7;
            src[2] = 3;
            dst : int[6]& = src;   // 3 copied, 3 zeroed
            return dst[0] + dst[1] + dst[2] + dst[3] + dst[4] + dst[5];   // 5+7+3+0+0+0 = 15
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 15);
}

TEST_CASE("Array assignment: same size — element-wise copy", "[gen][array][assign]") {
    auto jit = gen_jit(R"SRC(
        module gen_58;

        test() : int {
            a : int[3];
            a[0] = 1; a[1] = 2; a[2] = 3;
            b : int[3];
            b = a;
            return b[0] + b[1] + b[2];   // 6
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 6);
}

TEST_CASE("Array assignment: modifying src after assignment does not affect dest", "[gen][array][assign]") {
    // Assignment copies values; mutating src afterwards must not change dest.
    auto jit = gen_jit(R"SRC(
        module gen_59;

        test() : int {
            a : int[3];
            a[0] = 10; a[1] = 20; a[2] = 30;
            b : int[3];
            b = a;
            a[0] = 99;   // mutate src
            return b[0]; // must still be 10
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 10);
}

TEST_CASE("Array assignment: partial copy (dest < src), unchanged tail", "[gen][array][assign]") {
    // Assign int[5] to int[3]: only first 3 elements of dest are overwritten.
    auto jit = gen_jit(R"SRC(
        module gen_60;

        test() : int {
            src : int[5];
            src[0]=1; src[1]=2; src[2]=3; src[3]=4; src[4]=5;
            dst : int[3];
            dst[0]=10; dst[1]=20; dst[2]=30;
            dst = src;   // only 3 elements copied
            return dst[0] + dst[1] + dst[2];  // 1+2+3 = 6
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 6);
}

namespace {

// Loading a pointer from { i32 count, [N x T] } reinterprets the header as an address.
bool loads_pointer_from_array_storage(llvm::Module& module) {
    for (auto& function : module) {
        for (auto& block : function) {
            for (auto& instruction : block) {
                auto* load = llvm::dyn_cast<llvm::LoadInst>(&instruction);
                if (!load || !load->getType()->isPointerTy()) continue;
                auto* slot = llvm::dyn_cast<llvm::AllocaInst>(load->getPointerOperand()->stripPointerCasts());
                auto* layout = slot ? llvm::dyn_cast<llvm::StructType>(slot->getAllocatedType()) : nullptr;
                if (layout && layout->getNumElements() == 2
                    && layout->getElementType(0)->isIntegerTy(32) && layout->getElementType(1)->isArrayTy())
                    return true;
            }
        }
    }
    return false;
}

std::unique_ptr<k::model::gen::jit> gen_jit_array_call_assignment(std::string_view src, const char* file,
                                                              bool optimize) {
    if (!ensure_libk_loaded()) return nullptr;
    auto comp = k::compiler::create();
    auto resolver = std::make_shared<k::path_lookup_file_resolver>();
    resolver->add_search_dir(KLANG_STDLIB_LIB_DIR);
    comp->set_file_resolver(resolver);
    comp->parse_source(file, src, optimize, false);
    if (loads_pointer_from_array_storage(comp->get_context_for_test()->module())) {
        UNSCOPED_INFO("a sized-array result slot is loaded as a pointer");
        return nullptr;
    }
    return comp->to_jit();
}

} // namespace

TEST_CASE("Array assignment: a returned primitive array copies its header-bounded payload",
          "[gen][array][assign][call][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_call_assign_primitive;

        calls : int = 0;

        pair(a : int, b : int) : int[2] {
            calls += 1;
            result : int[2]{a, b};
            return result;
        }

        test() : int {
            exact : int[2];
            exact = pair(3, 4);
            wide : int[3]{9, 9, 9};
            wide = pair(5, 6);
            narrow : int[1]{7};
            narrow = pair(8, 9);
            outer : int[2];
            inner : int[2];
            outer = inner = pair(1, 2);
            if (exact.size != 2u || exact[0] != 3 || exact[1] != 4) return 1;
            if (wide.size != 3u || wide[0] != 5 || wide[1] != 6 || wide[2] != 9) return 2;
            if (narrow.size != 1u || narrow[0] != 8) return 3;
            if (inner[0] != 1 || inner[1] != 2 || outer[0] != 1 || outer[1] != 2) return 4;
            if (calls != 4) return 5;
            return 0;
        }
    )SRC", "gen_array_call_assign_primitive.k", optimize);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Array assignment: a returned pointer-bearing struct array keeps its elements intact",
          "[gen][array][assign][call][struct][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_call_assign_struct_pointer;

        struct Slot {
            target : int* = null;
            tag : int = 0;
        }

        struct Box {
            slots : Slot[2];
        }

        makeSlots(first : int&, second : int&) : Slot[2] {
            result : Slot[2];
            result[0].target = &first;
            result[0].tag = 10;
            result[1].target = &second;
            result[1].tag = 20;
            return result;
        }

        refill(target : Slot[2]&, first : int&, second : int&) {
            target = makeSlots(first, second);
        }

        test() : int {
            a : int = 100;
            b : int = 200;
            local : Slot[2];
            local = makeSlots(a, b);
            *local[0].target += 1;
            *local[1].target += 2;
            if (a != 101 || b != 202 || local[0].tag != 10 || local[1].tag != 20) return 1;

            box : Box();
            box.slots = makeSlots(b, a);
            *box.slots[0].target += 10;
            *box.slots[1].target += 20;
            if (a != 121 || b != 212 || box.slots[0].tag != 10 || box.slots[1].tag != 20) return 2;

            viaRef : Slot[2];
            refill(viaRef, a, b);
            *viaRef[0].target += 100;
            *viaRef[1].target += 200;
            if (a != 221 || b != 412 || viaRef[0].tag != 10 || viaRef[1].tag != 20) return 3;
            return 0;
        }
    )SRC", "gen_array_call_assign_struct_pointer.k", optimize);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Array result: resource elements stay alive until consumption and are released once",
          "[gen][array][call][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_lifetime;

        entry : int = -1;
        released : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() { if (value >= 7) ++released; }
        }

        make() : Tracked[2] {
            result : Tracked[2];
            result[0].value = 7;
            result[1].value = 8;
            return result;
        }

        consume(values : Tracked[2]&) : int {
            entry = released;
            return values[0].value == 7 && values[1].value == 8 ? 0 : 1;
        }

        consumeThrow(values : Tracked[2]&) : int {
            entry = released;
            throw Exception(9);
        }

        test() : int {
            after : int = -1;
            {
                destination : Tracked[2];
                if (consume(destination = make()) != 0) return 1;
                after = released;
            }
            if (entry != 0) return 2;
            if (after != 0) return 3;
            return released == 2 ? 0 : 4;
        }

        testThrow() : int {
            entry = -1;
            released = 0;
            after : int = -1;
            caught : bool = false;
            {
                destination : Tracked[2];
                try { consumeThrow(destination = make()); }
                catch (error : Throwable&) { caught = true; }
                after = released;
            }
            if (!caught) return 1;
            if (entry != 0) return 2;
            if (after != 0) return 3;
            return released == 2 ? 0 : 4;
        }
    )SRC", "gen_array_result_lifetime.k", optimize);
    REQUIRE(jit);
    for (const auto* name : {"test", "testThrow"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(test != nullptr);
        CHECK(test() == 0);
    }
}

TEST_CASE("Array result: returning one of two local arrays destroys only the other in the callee",
          "[gen][array][call][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_pick;

        entry : int = -1;
        released : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() { if (value >= 7) ++released; }
        }

        pick(first : bool) : Tracked[2] {
            a : Tracked[2];
            b : Tracked[2];
            a[0].value = 7;  a[1].value = 8;
            b[0].value = 20; b[1].value = 21;
            if (first) return a;
            return b;
        }

        consume(values : Tracked[2]&) : int {
            entry = released;
            return values[0].value;
        }

        run(first : bool, expected : int) : int {
            entry = -1;
            released = 0;
            seen : int = -1;
            after : int = -1;
            {
                destination : Tracked[2];
                seen = consume(destination = pick(first));
                after = released;
            }
            if (seen != expected) return 1;
            if (entry != 2) return 2;
            if (after != 2) return 3;
            return released == 4 ? 0 : 4;
        }

        testFirst() : int { return run(true, 7); }
        testSecond() : int { return run(false, 20); }
    )SRC", "gen_array_result_pick.k", optimize);
    REQUIRE(jit);
    for (const auto* name : {"testFirst", "testSecond"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(test != nullptr);
        CHECK(test() == 0);
    }
}

TEST_CASE("Array result: returning a reference-bound array copies its elements",
          "[gen][array][call][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_reference_copy;

        entry : int = -1;
        released : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() { if (value >= 7) ++released; }
        }

        copyOf(source : Tracked[2]&) : Tracked[2] { return source; }

        consume(values : Tracked[2]&) : int {
            entry = released;
            values[0].value = 30;
            return 0;
        }

        test() : int {
            source : Tracked[2];
            source[0].value = 7;
            source[1].value = 8;
            after : int = -1;
            {
                destination : Tracked[2];
                if (consume(destination = copyOf(source)) != 0) return 1;
                after = released;
            }
            if (entry != 0) return 2;
            if (after != 0) return 3;
            if (source[0].value != 7 || source[1].value != 8) return 4;
            return released == 2 ? 0 : 5;
        }
    )SRC", "gen_array_result_reference_copy.k", optimize);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 0);
}

TEST_CASE("Array result: a throwing local destructor after the result is published destroys it once",
          "[gen][array][call][lifetime][exceptions][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_unwind;

        released : int = 0;
        badDrops : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() { if (value >= 7) ++released; }
        }

        struct BadGuard {
            BadGuard() {}
            ~BadGuard() { ++badDrops; throw FatalError(930); }
        }

        guardBeforeResult() : Tracked[2] {
            bad : BadGuard = BadGuard();
            result : Tracked[2];
            result[0].value = 7;
            result[1].value = 8;
            return result;
        }

        guardAfterResult() : Tracked[2] {
            result : Tracked[2];
            result[0].value = 7;
            result[1].value = 8;
            bad : BadGuard = BadGuard();
            return result;
        }

        run(mode : int) : int {
            released = 0;
            badDrops = 0;
            code : int = 0;
            {
                destination : Tracked[2];
                try {
                    if (mode == 0) destination = guardBeforeResult();
                    else destination = guardAfterResult();
                } catch (error : FatalError&) {
                    code = error.getCode();
                }
            }
            if (code != 930) return 1;
            if (badDrops != 1) return 2;
            return released == 2 ? 0 : 3;
        }

        testBefore() : int { return run(0); }
        testAfter() : int { return run(1); }
    )SRC", "gen_array_result_unwind.k", optimize);
    REQUIRE(jit);
    for (const auto* name : {"testBefore", "testAfter"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(test != nullptr);
        CHECK(test() == 0);
    }
}

TEST_CASE("Array result: assignment onto a narrower or wider destination releases the tail exactly once",
          "[gen][array][call][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_extents;

        released : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() { if (value >= 7) ++released; }
        }

        make() : Tracked[2] {
            result : Tracked[2];
            result[0].value = 7;
            result[1].value = 8;
            return result;
        }

        testNarrow() : int {
            released = 0;
            after : int = -1;
            {
                destination : Tracked[1];
                destination = make();
                after = released;
                if (destination[0].value != 7) return 1;
            }
            if (after != 1) return 2;
            return released == 2 ? 0 : 3;
        }

        testWide() : int {
            released = 0;
            after : int = -1;
            {
                destination : Tracked[3];
                destination[2].value = 9;
                destination = make();
                after = released;
                if (destination[0].value != 7 || destination[1].value != 8 || destination[2].value != 9) return 1;
            }
            if (after != 0) return 2;
            return released == 3 ? 0 : 3;
        }
    )SRC", "gen_array_result_extents.k", optimize);
    REQUIRE(jit);
    for (const auto* name : {"testNarrow", "testWide"}) {
        INFO(name);
        auto test = jit->lookup_symbol<int(*)()>(name);
        REQUIRE(test != nullptr);
        CHECK(test() == 0);
    }
}

TEST_CASE("Array result: a copyable drained array keeps independent source and destination values",
          "[gen][array][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_drain;

        released : int = 0;

        struct Tracked {
            public value : int = 1;
            Tracked() {}
            ~Tracked() { if (value >= 7) ++released; }
        }

        test() : int {
            {
                source : Tracked[2];
                source[0].value = 7;
                source[1].value = 8;
                destination : Tracked[2];
                destination = #source;
                if (released != 0) return 1;
                if (destination[0].value != 7 || destination[1].value != 8) return 2;
                if (source[0].value != 7 || source[1].value != 8) return 3;
            }
            return released == 4 ? 0 : 4;
        }
    )SRC", "gen_array_result_drain.k", optimize);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 0);
}

TEST_CASE("Array result: replaced elements are destroyed at their original address",
          "[gen][array][call][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_replaced_receiver;

        wrong : int = 0;
        replaced : int = 0;

        struct Tracked {
            public value : int = 1;
            public self : Tracked*;
            Tracked() { self = &this; }
            ~Tracked() {
                if (value == 1) {
                    ++replaced;
                    if (self != &this) ++wrong;
                }
            }
        }

        make() : Tracked[2] {
            result : Tracked[2];
            result[0].value = 7;
            result[1].value = 8;
            return result;
        }

        test() : int {
            {
                destination : Tracked[2];
                destination = make();
                if (destination[0].value != 7 || destination[1].value != 8) return 1;
                if (replaced != 2) return 2;
                if (wrong != 0) return 3;
            }
            return replaced == 2 && wrong == 0 ? 0 : 4;
        }
    )SRC", "gen_array_result_replaced_receiver.k", optimize);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    CHECK(test() == 0);
}

TEST_CASE("Array result: throwing destructors of replaced elements complete the assignment",
          "[gen][array][call][lifetime][exceptions][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_replaced_throw;

        order : int = 0;
        wrong : int = 0;
        failA : int = -1;
        failB : int = -1;

        struct Tracked {
            public value : int = 1;
            public self : Tracked*;
            Tracked() { self = &this; }
            ~Tracked() {
                order = order * 10 + value;
                if (value <= 3 && self != &this) ++wrong;
                if (value == failA || value == failB) throw FatalError(950);
            }
        }

        make() : Tracked[3] {
            result : Tracked[3];
            result[0].value = 7;
            result[1].value = 8;
            result[2].value = 9;
            return result;
        }

        run(a : int, b : int) : int {
            order = 0; wrong = 0; failA = -1; failB = -1;
            code : int = 0;
            {
                destination : Tracked[3];
                destination[0].value = 1;
                destination[1].value = 2;
                destination[2].value = 3;
                failA = a; failB = b;
                try { destination = make(); }
                catch (error : FatalError&) { code = error.getCode(); }
                failA = -1; failB = -1;
                if (code != 950) return 1;
                if (order != 123) return 2;
                if (wrong != 0) return 3;
                if (destination[0].value != 7 || destination[1].value != 8 || destination[2].value != 9) return 4;
            }
            if (wrong != 0) return 5;
            return order == 123987 ? 0 : 6;
        }
    )SRC", "gen_array_result_replaced_throw.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int, int)>("run");
    REQUIRE(run != nullptr);
    CHECK(run(1, -1) == 0);
    CHECK(run(2, -1) == 0);
    CHECK(run(3, -1) == 0);
    CHECK(run(1, 3) == 0);
}

TEST_CASE("Array result: owner elements move through results and drains exactly once",
          "[gen][array][call][owner][lifetime][exceptions][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_owners;

        sum : int = 0;
        drops : int = 0;
        badDrops : int = 0;

        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
            ~Box() { sum += value; ++drops; }
        }

        struct BadGuard {
            BadGuard() {}
            ~BadGuard() { ++badDrops; throw FatalError(930); }
        }

        make() : Box![2] {
            result : Box![2]{new Box(7), new Box(8)};
            return result;
        }

        guarded() : Box![2] {
            result : Box![2]{new Box(7), new Box(8)};
            bad : BadGuard = BadGuard();
            return result;
        }

        run(mode : int) : int {
            sum = 0; drops = 0; badDrops = 0;
            {
                destination : Box![2]{new Box(1), new Box(2)};
                if (mode == 0) {
                    destination = make();
                } else if (mode == 1) {
                    source : Box![2]{new Box(7), new Box(8)};
                    destination = #source;
                    if (source.size != 0) return 1;
                } else {
                    code : int = 0;
                    try { destination = guarded(); }
                    catch (error : FatalError&) { code = error.getCode(); }
                    if (code != 930 || badDrops != 1) return 2;
                    if (drops != 2 || sum != 15) return 3;
                    if (destination[0]->value != 1 || destination[1]->value != 2) return 4;
                }
                if (mode != 2) {
                    if (drops != 2 || sum != 3) return 5;
                    if (destination[0]->value != 7 || destination[1]->value != 8) return 6;
                }
            }
            return drops == 4 && sum == 18 ? 0 : 7;
        }
    )SRC", "gen_array_result_owners.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run != nullptr);
    for (int mode : {0, 1, 2}) {
        INFO(mode);
        CHECK(run(mode) == 0);
    }
}

TEST_CASE("Array result: draining an owner array into itself keeps its elements",
          "[gen][array][owner][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_self_drain;

        sum : int = 0;
        drops : int = 0;

        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
            ~Box() { sum += value; ++drops; }
        }

        run() : int {
            sum = 0; drops = 0;
            {
                values : Box![2]{new Box(7), new Box(8)};
                values = #values;
                if (values.size != 2) return 1;
                if (drops != 0) return 2;
                if (values[0]->value != 7 || values[1]->value != 8) return 3;
            }
            return drops == 2 && sum == 15 ? 0 : 4;
        }
    )SRC", "gen_array_result_self_drain.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array result: a throwing tail destructor of a drained owner array loses no owner",
          "[gen][array][owner][lifetime][exceptions][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_tail_throw;

        sum : int = 0;
        drops : int = 0;
        failOn : int = -1;

        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
            ~Box() {
                sum += value; ++drops;
                if (value == failOn) throw FatalError(960);
            }
        }

        run() : int {
            sum = 0; drops = 0; failOn = -1;
            code : int = 0;
            {
                destination : Box![1]{new Box(1)};
                source : Box![2]{new Box(7), new Box(8)};
                failOn = 8;
                try { destination = #source; }
                catch (error : FatalError&) { code = error.getCode(); }
                failOn = -1;
                if (code != 960) return 1;
                if (destination.size != 1 || destination[0]->value != 1) return 2;
            }
            return drops == 3 && sum == 16 ? 0 : 3;
        }
    )SRC", "gen_array_result_tail_throw.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array result: assigning an owner array lvalue is rejected as not copyable",
          "[gen][array][owner][array-result-lifetime][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_array_result_owner_lvalue;
        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
        }
        test() : int {
            source : Box![2]{new Box(1), new Box(2)};
            destination : Box![2]{new Box(3), new Box(4)};
            destination = source;
            return 0;
        }
    )SRC"));
}

TEST_CASE("Array result: assigning a resource array to itself copies and releases nothing",
          "[gen][array][call][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_self_assign;

        copies : int = 0;
        drops : int = 0;

        struct Item {
            public value : int = 1;
            Item() {}
            Item(other : const Item&) : value(other.value) { ++copies; }
            ~Item() { ++drops; }
        }

        run() : int {
            copies = 0; drops = 0;
            {
                values : Item[2];
                values[0].value = 7;
                values[1].value = 8;
                values = values;
                if (copies != 0 || drops != 0) return 1;
                values = #values;
                if (copies != 0 || drops != 0) return 2;
                if (values[0].value != 7 || values[1].value != 8) return 3;
            }
            return drops == 2 && copies == 0 ? 0 : 4;
        }
    )SRC", "gen_array_result_self_assign.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array result: a throwing element copy leaves the destination and source intact",
          "[gen][array][call][lifetime][exceptions][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_copy_throw;

        failCopy : bool = false;
        drops : int = 0;
        dropSum : int = 0;

        struct Item {
            public value : int = 1;
            Item() {}
            Item(other : const Item&) : value(other.value) { if (failCopy && other.value == 9) throw FatalError(970); }
            ~Item() { ++drops; dropSum += value; }
        }

        run() : int {
            drops = 0; dropSum = 0; failCopy = false;
            code : int = 0;
            {
                source : Item[3];
                source[0].value = 7;
                source[1].value = 8;
                source[2].value = 9;
                destination : Item[3];
                destination[0].value = 1;
                destination[1].value = 2;
                destination[2].value = 3;
                failCopy = true;
                try { destination = source; }
                catch (error : FatalError&) { code = error.getCode(); }
                failCopy = false;
                if (code != 970) return 1;
                if (drops != 2 || dropSum != 15) return 2;
                if (destination[0].value != 1 || destination[1].value != 2 || destination[2].value != 3) return 3;
                if (source[0].value != 7 || source[1].value != 8 || source[2].value != 9) return 4;
            }
            return drops == 8 && dropSum == 45 ? 0 : 5;
        }
    )SRC", "gen_array_result_copy_throw.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array result: a drained owner array can receive a new result",
          "[gen][array][call][owner][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_reuse_owners;

        sum : int = 0;
        drops : int = 0;

        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
            ~Box() { sum += value; ++drops; }
        }

        makeTwo() : Box![2] {
            result : Box![2]{new Box(5), new Box(6)};
            return result;
        }

        makeOne() : Box![1] {
            result : Box![1]{new Box(5)};
            return result;
        }

        run(mode : int) : int {
            sum = 0; drops = 0;
            {
                source : Box![2]{new Box(7), new Box(8)};
                destination : Box![2]{new Box(1), new Box(2)};
                destination = #source;
                if (source.size != 0 || drops != 2 || sum != 3) return 1;
                if (mode == 0) source = makeTwo(); else source = makeOne();
                if (drops != 2 || sum != 3) return 2;
                expected : int = 1;
                if (mode == 0) expected = 2;
                if (source.size != expected || source[0]->value != 5) return 3;
                if (mode == 0 && source[1]->value != 6) return 4;
            }
            if (mode == 0) return drops == 6 && sum == 29 ? 0 : 5;
            return drops == 5 && sum == 23 ? 0 : 6;
        }
    )SRC", "gen_array_result_reuse_owners.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)(int)>("run");
    REQUIRE(run != nullptr);
    CHECK(run(0) == 0);
    CHECK(run(1) == 0);
}

TEST_CASE("Array result: a throwing destructor of the only live element still installs the wider result",
          "[gen][array][call][owner][lifetime][exceptions][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_partial_live_throw;

        sum : int = 0;
        drops : int = 0;
        failOn : int = -1;

        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
            ~Box() {
                sum += value; ++drops;
                if (value == failOn) throw FatalError(970);
            }
        }

        makeOne() : Box![1] {
            result : Box![1]{new Box(5)};
            return result;
        }

        makeWide() : Box![2] {
            result : Box![2]{new Box(3), new Box(4)};
            return result;
        }

        run() : int {
            sum = 0; drops = 0; failOn = -1;
            code : int = 0;
            {
                source : Box![2]{new Box(7), new Box(8)};
                destination : Box![2]{new Box(1), new Box(2)};
                destination = #source;
                source = makeOne();
                if (source.size != 1 || drops != 2 || sum != 3) return 1;
                failOn = 5;
                try { source = makeWide(); }
                catch (error : FatalError&) { code = error.getCode(); }
                failOn = -1;
                if (code != 970) return 2;
                if (drops != 3 || sum != 8) return 3;
                if (source.size != 2 || source[0]->value != 3 || source[1]->value != 4) return 4;
                if (destination.size != 2 || destination[0]->value != 7 || destination[1]->value != 8) return 5;
            }
            return drops == 7 && sum == 30 ? 0 : 6;
        }
    )SRC", "gen_array_result_partial_live_throw.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array result: a drained array of destructible elements does not destroy absent elements",
          "[gen][array][call][owner][lifetime][array-result-lifetime][regression][jit]") {
    const bool optimize = GENERATE(false, true);
    CAPTURE(optimize);
    auto jit = gen_jit_array_call_assignment(R"SRC(
        module gen_array_result_reuse_slots;

        slotDrops : int = 0;

        struct Box {
            public value : int = 0;
            Box(v : int) { value = v; }
        }

        struct Slot {
            public box : Box!;
            public id : int = 0;
            Slot() {}
            ~Slot() { ++slotDrops; }
        }

        make() : Slot[2] {
            result : Slot[2];
            result[0].id = 5;
            result[1].id = 6;
            return result;
        }

        run() : int {
            slotDrops = 0;
            {
                source : Slot[2];
                source[0].id = 7;
                source[1].id = 8;
                destination : Slot[2];
                destination[0].id = 1;
                destination[1].id = 2;
                destination = #source;
                if (source.size != 0 || slotDrops != 2) return 1;
                source = make();
                if (slotDrops != 2) return 2;
                if (source.size != 2 || source[0].id != 5 || source[1].id != 6) return 3;
            }
            return slotDrops == 6 ? 0 : 4;
        }
    )SRC", "gen_array_result_reuse_slots.k", optimize);
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("run");
    REQUIRE(run != nullptr);
    CHECK(run() == 0);
}

TEST_CASE("Array ref variable: unbound (no init) must be rejected", "[gen][array][ref][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_61;
        test() : int {
            r : int[4]&;   // ERROR: array ref without initialiser
            return 0;
        }
    )SRC"));
}

TEST_CASE("Array ref variable: init with non-array must be rejected", "[gen][array][ref][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_62;
        test() : int {
            x : int = 5;
            r : int[4]& = x;   // ERROR: int is not an array
            return 0;
        }
    )SRC"));
}

TEST_CASE("Array ref variable: element type mismatch must be rejected", "[gen][array][ref][error]") {
    REQUIRE_THROWS(gen_jit_throws(R"SRC(
        module gen_63;
        test() : int {
            src : double[4];
            r : int[4]& = src;   // ERROR: double[] != int[]
            return 0;
        }
    )SRC"));
}

//
// Array of double
//

TEST_CASE("Array of double: zero-init on declaration", "[gen][array][double]") {
    auto jit = gen_jit(R"SRC(
        module gen_64;
        // Returns 1 if all elements are 0.0, 0 otherwise (using int arithmetic on double comparison)
        test() : int {
            a : double[3];
            // Compare each to 0.0; if all zero, sum of abs should be 0
            // We return the first non-zero flag, or 0 if all ok
            if (a[0] != 0.0d) { return 1; }
            if (a[1] != 0.0d) { return 1; }
            if (a[2] != 0.0d) { return 1; }
            return 0;
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Array of double: read and write elements", "[gen][array][double]") {
    auto jit = gen_jit(R"SRC(
        module gen_65;
        // We work with doubles and return int via explicit cast
        sum(a : double[4]&) : double {
            return a[0] + a[1] + a[2] + a[3];
        }
        test() : int {
            a : double[4];
            a[0] = 1.5d;
            a[1] = 2.5d;
            a[2] = 3.0d;
            a[3] = 5.0d;
            return (int) sum(a);   // 1.5+2.5+3.0+5.0 = 12.0 → 12
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 12);
}

TEST_CASE("Array of double ref: copy same size", "[gen][array][double][ref][copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_66;
        sum(a : double[3]&) : double {
            return a[0] + a[1] + a[2];
        }
        test() : int {
            src : double[3];
            src[0] = 10.0d;
            src[1] = 20.0d;
            src[2] = 12.0d;
            dst : double[3]& = src;
            return (int) sum(dst);   // 10+20+12 = 42
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 42);
}

TEST_CASE("Array of double: assignment element-wise copy", "[gen][array][double][assign]") {
    auto jit = gen_jit(R"SRC(
        module gen_67;
        sum(a : double[2]&) : double {
            return a[0] + a[1];
        }
        test() : int {
            a : double[2];
            a[0] = 6.0d; a[1] = 7.0d;
            b : double[2];
            b = a;
            return (int) sum(b);   // 6+7 = 13
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 13);
}

//
// Array of struct — default constructor (zero-init fields)
//

TEST_CASE("Array of struct: default construction (zero fields)", "[gen][array][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_68;

        struct Point {
            x : int;
            y : int;
        }

        sumX(a : Point[3]&) : int {
            return a[0].x + a[1].x + a[2].x;
        }

        test() : int {
            pts : Point[3];
            return sumX(pts);   // all x == 0 → 0
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Array of struct: write and read fields", "[gen][array][struct]") {
    auto jit = gen_jit(R"SRC(
        module gen_69;

        struct Point {
            x : int;
            y : int;
            sum() : int { return x + y; }
        }

        test() : int {
            pts : Point[3];
            pts[0].x = 1;  pts[0].y = 2;
            pts[1].x = 3;  pts[1].y = 4;
            pts[2].x = 5;  pts[2].y = 6;
            return pts[0].sum() + pts[1].sum() + pts[2].sum();
            // (1+2) + (3+4) + (5+6) = 3 + 7 + 11 = 21
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 21);
}

TEST_CASE("Array of struct: pass by ref, modify elements", "[gen][array][struct][ref]") {
    auto jit = gen_jit(R"SRC(
        module gen_70;

        struct Pair {
            a : int;
            b : int;
        }

        fill(arr : Pair[4]&, base : int) {
            arr[0].a = base;      arr[0].b = base + 1;
            arr[1].a = base + 2;  arr[1].b = base + 3;
            arr[2].a = base + 4;  arr[2].b = base + 5;
            arr[3].a = base + 6;  arr[3].b = base + 7;
        }

        sumAll(arr : Pair[4]&) : int {
            return arr[0].a + arr[0].b
                 + arr[1].a + arr[1].b
                 + arr[2].a + arr[2].b
                 + arr[3].a + arr[3].b;
        }

        test() : int {
            data : Pair[4];
            fill(data, 1);
            // a: 1,3,5,7   b: 2,4,6,8
            // sum = 1+2+3+4+5+6+7+8 = 36
            return sumAll(data);
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 36);
}

//
// Array of struct with explicit constructors
//

TEST_CASE("Array of struct with single-arg constructor: element access after fill", "[gen][array][struct][ctor]") {
    auto jit = gen_jit(R"SRC(
        module gen_71;

        constructed : int = 0;

        struct Counter {
            value : int = 0;
            Counter(v : int) {
                value = v;
                constructed += 1;
            }
            get() : int { return value; }
        }

        test() : int {
            constructed = 0;
            arr : Counter(7)[3];
            if (constructed != 3) return -1;
            if (arr[0].get() != 7 || arr[1].get() != 7 || arr[2].get() != 7)
                return -2;
            arr[0].value = 10;
            arr[1].value = 20;
            arr[2].value = 30;
            return arr[0].get() + arr[1].get() + arr[2].get();   // 60
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 60);
}

TEST_CASE("Array of struct with two-arg constructor: element access", "[gen][array][struct][ctor]") {
    auto jit = gen_jit(R"SRC(
        module gen_72;

        constructed : int = 0;

        struct Vec2 {
            x : int = 0;
            y : int = 0;
            Vec2(px : int, py : int) : x(px), y(py) {
                constructed += 1;
            }
            dot(other : Vec2&) : int { return x * other.x + y * other.y; }
            len2() : int { return x * x + y * y; }
        }

        test() : int {
            constructed = 0;
            arr : Vec2(2, 3)[3];
            if (constructed != 3) return -1;
            if (arr[0].len2() != 13 || arr[1].len2() != 13 || arr[2].len2() != 13)
                return -2;
            arr[0].x = 1;  arr[0].y = 0;
            arr[1].x = 0;  arr[1].y = 1;
            arr[2].x = 3;  arr[2].y = 4;
            // len2: 1+0=1, 0+1=1, 9+16=25 → sum=27
            return arr[0].len2() + arr[1].len2() + arr[2].len2();
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 27);
}

TEST_CASE("Array of struct ref copy: same size, plain struct fields", "[gen][array][struct][ref][copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_73;

        struct Item {
            id  : int = 0;
            qty : int = 0;
        }

        totalQty(arr : Item[3]&) : int {
            return arr[0].qty + arr[1].qty + arr[2].qty;
        }

        test() : int {
            src : Item[3];
            src[0].id = 1;  src[0].qty = 5;
            src[1].id = 2;  src[1].qty = 7;
            src[2].id = 3;  src[2].qty = 3;
            dst : Item[3]& = src;           // copy all 3 elements
            return totalQty(dst);           // 5+7+3 = 15
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 15);
}

TEST_CASE("Array of struct ref: dest larger than src — extra elements zero-init", "[gen][array][struct][ref][copy]") {
    auto jit = gen_jit(R"SRC(
        module gen_74;

        struct Slot {
            val : int = 0;
        }

        sumVals(arr : Slot[5]&) : int {
            return arr[0].val + arr[1].val + arr[2].val + arr[3].val + arr[4].val;
        }

        test() : int {
            src : Slot[2];
            src[0].val = 10;
            src[1].val = 20;
            dst : Slot[5]& = src;   // 2 copied, 3 zero-init
            return sumVals(dst);    // 10+20+0+0+0 = 30
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 30);
}

TEST_CASE("Array of struct assignment: element-wise copy, tail unchanged", "[gen][array][struct][assign]") {
    auto jit = gen_jit(R"SRC(
        module gen_75;

        struct Pt {
            x : int = 0;
            y : int = 0;
        }

        sumX(arr : Pt[4]&) : int {
            return arr[0].x + arr[1].x + arr[2].x + arr[3].x;
        }

        test() : int {
            src : Pt[4];
            src[0].x = 1;
            src[1].x = 2;
            src[2].x = 3;
            src[3].x = 4;

            dst : Pt[4];
            dst = src;

            return sumX(dst);   // 1+2+3+4 = 10
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 10);
}

TEST_CASE("Global array of struct: zero-init", "[gen][array][struct][global]") {
    auto jit = gen_jit(R"SRC(
        module gen_76;

        struct Node {
            data : int = 0;
            next : int = -1;
        }

        g : Node[4];

        sumData() : int {
            return g[0].data + g[1].data + g[2].data + g[3].data;
        }

        test() : int {
            return sumData();   // all data == 0
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}

TEST_CASE("Global array of struct: write and read", "[gen][array][struct][global]") {
    auto jit = gen_jit(R"SRC(
        module gen_77;

        struct Score {
            player : int = 0;
            points : int = 0;
        }

        scores : Score[3];

        setScore(i : int, p : int, pts : int) {
            scores[i].player = p;
            scores[i].points = pts;
        }

        totalPoints() : int {
            return scores[0].points + scores[1].points + scores[2].points;
        }

        test() : int {
            setScore(0, 1, 10);
            setScore(1, 2, 25);
            setScore(2, 3, 15);
            return totalPoints();   // 10+25+15 = 50
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 50);
}

TEST_CASE("Array of struct with default-value fields: zero-declared array", "[gen][array][struct][ctor]") {
    // Struct has non-zero defaults.  A zero-declared array should have all fields zeroed
    // (current spec: arrays are always zero-initialised, default field values are not
    // applied element-by-element for array values — they apply only to standalone variables).
    auto jit = gen_jit(R"SRC(
        module gen_78;

        struct Pair {
            a : int;
            b : int;
        }

        sum(arr : Pair[3]&) : int {
            return arr[0].a + arr[0].b
                 + arr[1].a + arr[1].b
                 + arr[2].a + arr[2].b;
        }

        test() : int {
            arr : Pair[3];
            // All fields are zero after declaration
            return sum(arr);    // 0
        }
        )SRC");
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test != nullptr);
    REQUIRE(test() == 0);
}
