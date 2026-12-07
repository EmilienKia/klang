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
#include <optional>

#include <fmt/core.h>
#include <fmt/format.h>
#include <fmt/args.h>

#include "../src/lex/lexer.hpp"

#include "helpers.hpp"

using namespace k::lex;
using namespace k::log;

TEST_CASE( "Lex empty source", "[lexer]" ) {
    test_logger log;
    lexer lex(log);
    k::source src{""};
    auto lexemes = lex.parse(src);
    REQUIRE( lexemes.empty() );
}

TEST_CASE( "Lex one identifier", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex char-only identifier") {
        k::source src{"toto"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<identifier>(the_lexeme) );

        identifier l = std::get<identifier>(the_lexeme);
        REQUIRE( l.content == "toto" );

    }

    SECTION("Lex char-and-digit identifier") {
        k::source src{"to42to"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<identifier>(the_lexeme) );

        identifier l = std::get<identifier>(the_lexeme);
        REQUIRE( l.content == "to42to" );

    }
}

TEST_CASE( "Lex one keyword", "[lexer]" ) {
    test_logger log;
    lexer lex(log);
/*
    SECTION("Lex true keyword") {
        k::source src{"true "};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<keyword>(the_lexeme) );

        keyword l = std::get<keyword>(the_lexeme);
        REQUIRE( l.content == "true" );
    }

    SECTION("Lex false keyword") {
        k::source src{"false "};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<keyword>(the_lexeme) );

        keyword l = std::get<keyword>(the_lexeme);
        REQUIRE( l.content == "false" );
    }

    SECTION("Lex null keyword") {
        k::source src{"null "};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<keyword>(the_lexeme) );

        keyword l = std::get<keyword>(the_lexeme);
        REQUIRE( l.content == "null" );
    }
    */

    SECTION("Lex template keyword") {
        k::source src{"template"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<keyword>(the_lexeme) );

        keyword l = std::get<keyword>(the_lexeme);
        REQUIRE( l.content == "template" );
        REQUIRE( l.type == keyword::TEMPLATE );
    }

    SECTION("Lex typename keyword") {
        k::source src{"typename"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<keyword>(the_lexeme) );

        keyword l = std::get<keyword>(the_lexeme);
        REQUIRE( l.content == "typename" );
        REQUIRE( l.type == keyword::TYPENAME );
    }

    SECTION("Lex template keyword in context") {
        k::source src{"template<typename T>"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 5 );

        REQUIRE( std::holds_alternative<keyword>(lexemes[0]) );
        REQUIRE( std::get<keyword>(lexemes[0]).type == keyword::TEMPLATE );

        REQUIRE( std::holds_alternative<operator_>(lexemes[1]) );
        REQUIRE( std::get<operator_>(lexemes[1]).type == operator_::CHEVRON_OPEN );

        REQUIRE( std::holds_alternative<keyword>(lexemes[2]) );
        REQUIRE( std::get<keyword>(lexemes[2]).type == keyword::TYPENAME );

        REQUIRE( std::holds_alternative<identifier>(lexemes[3]) );
        REQUIRE( std::get<identifier>(lexemes[3]).content == "T" );

        REQUIRE( std::holds_alternative<operator_>(lexemes[4]) );
        REQUIRE( std::get<operator_>(lexemes[4]).type == operator_::CHEVRON_CLOSE );
    }
}

TEST_CASE( "Lex one integer", "[lexer][integer]" ) {
    // TODO Add lexing and tests for bi suffices
    // TODO Add lexing, tests and spec for i8, i16, i32, i64, i128, u8, u16, u32, u64 and u128 suffices
    test_logger log;
    lexer lex(log);

    SECTION("Lex decimal", "[decimal]") {

        SECTION("Lex decimal 0 integer") {
            k::source src{"0"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 0 unsigned integer", "[unsigned]") {
            k::source src{"0u"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0u");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 0 explicit integer") {
            k::source src{"0i"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0i");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 0 unsigned explicit integer", "[unsigned]") {
            k::source src{"0ui"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0ui");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 0 short integer", "[short]") {
            k::source src{"0s"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0s");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex decimal 0 unsigned short integer", "[unsigned][short]") {
            k::source src{"0us"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0us");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex decimal 0 long integer", "[long]") {
            k::source src{"0l"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0l");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal 0 unsigned long integer", "[unsigned][long]") {
            k::source src{"0ul"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0ul");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal 0 longlong integer", "[longlong]") {
            k::source src{"0ll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0ll");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex decimal 0 unsigned longlong integer", "[unsigned][longlong]") {
            k::source src{"0ull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0ull");
            REQUIRE(l.int_content() == "0");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex decimal 1 integer") {
            k::source src{"1"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 1 unsigned integer", "[unsigned]") {
            k::source src{"1u"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1u");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 1 explicit integer") {
            k::source src{"1i"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1i");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 1 unsigned explicit integer", "[unsigned]") {
            k::source src{"1ui"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1ui");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal 1 short integer", "[short]") {
            k::source src{"1s"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1s");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex decimal 1 unsigned short integer", "[unsigned][short]") {
            k::source src{"1us"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1us");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex decimal 1 long integer", "[long]") {
            k::source src{"1l"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1l");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal 1 unsigned long integer", "[unsigned][long]") {
            k::source src{"1ul"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1ul");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal 1 longlong integer", "[longlong]") {
            k::source src{"1ll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1ll");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex decimal 1 unsigned longlong integer", "[unsigned][longlong]") {
            k::source src{"1ull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "1ull");
            REQUIRE(l.int_content() == "1");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex decimal integer") {
            k::source src{"123"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal unsigned integer", "[unsigned]") {
            k::source src{"123u"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123u");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal explicit integer") {
            k::source src{"123i"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123i");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal unsigned explicit integer", "[unsigned]") {
            k::source src{"123ui"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123ui");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex decimal short integer", "[short]") {
            k::source src{"123s"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123s");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex decimal unsigned short integer", "[unsigned][short]") {
            k::source src{"123us"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123us");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex decimal long integer", "[long]") {
            k::source src{"123l"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123l");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal unsigned long integer", "[unsigned][long]") {
            k::source src{"123ul"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123ul");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal longlong integer", "[longlong]") {
            k::source src{"123ll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123ll");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex decimal unsigned longqlong integer", "[unsigned][longlong]") {
            k::source src{"123ull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123ull");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex decimal long64 integer", "[long][long64]") {
            k::source src{"123l64"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123l64");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex decimal unsigned long128 integer", "[unsigned][longlong][long128]") {
            k::source src{"123ul128"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "123ul128");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::DECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex case-insensitive unsigned-first long suffixes", "[unsigned][long][longlong]") {
            struct expectation { const char* text; integer_size size; };
            for (auto [text, size] : {expectation{"7UL", integer_size::LONG},
                                      expectation{"7Ul", integer_size::LONG},
                                      expectation{"7uL", integer_size::LONG},
                                      expectation{"7ULL", integer_size::LONGLONG},
                                      expectation{"7uLl", integer_size::LONGLONG},
                                      expectation{"7UL128", integer_size::LONGLONG}}) {
                CAPTURE(text);
                lexer case_lex(log);
                k::source src{text};
                auto lexemes = case_lex.parse(src);
                REQUIRE(lexemes.size() == 1);
                REQUIRE(std::holds_alternative<integer>(lexemes[0]));
                integer l = std::get<integer>(lexemes[0]);
                REQUIRE(l.content == text);
                REQUIRE(l.int_content() == "7");
                REQUIRE(l.unsigned_num);
                REQUIRE(l.size == size);
            }
        }

        SECTION("Reversed lu is a signed long followed by identifier u", "[unsigned][long]") {
            for (const char* text : {"123lu", "123LU", "123lU"}) {
                CAPTURE(text);
                lexer case_lex(log);
                k::source src{text};
                auto lexemes = case_lex.parse(src);
                REQUIRE(lexemes.size() == 2);
                REQUIRE(std::holds_alternative<integer>(lexemes[0]));
                integer l = std::get<integer>(lexemes[0]);
                REQUIRE(l.int_content() == "123");
                REQUIRE(!l.unsigned_num);
                REQUIRE(l.size == integer_size::LONG);
                REQUIRE(std::holds_alternative<identifier>(lexemes[1]));
                REQUIRE(std::get<identifier>(lexemes[1]).content.size() == 1);
            }
        }

        SECTION("Reversed llu is a signed long long followed by identifier u", "[unsigned][longlong]") {
            for (const char* text : {"123llu", "123LLU"}) {
                CAPTURE(text);
                lexer case_lex(log);
                k::source src{text};
                auto lexemes = case_lex.parse(src);
                REQUIRE(lexemes.size() == 2);
                REQUIRE(std::holds_alternative<integer>(lexemes[0]));
                integer l = std::get<integer>(lexemes[0]);
                REQUIRE(l.int_content() == "123");
                REQUIRE(!l.unsigned_num);
                REQUIRE(l.size == integer_size::LONGLONG);
                REQUIRE(std::holds_alternative<identifier>(lexemes[1]));
            }
        }
    }

    SECTION("Lex hexadecimal", "[hexadecimal]") {

        SECTION("Lex hexadecimal identifier") {
            k::source src{"0x123def"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123def");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex hexadecimal unsigned identifier", "[unsigned]") {
            k::source src{"0x123defu"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defu");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex hexadecimal explicit identifier") {
            k::source src{"0x123defi"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defi");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex hexadecimal unsigned explicit identifier", "[unsigned]") {
            k::source src{"0x123defui"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defui");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex hexadecimal short identifier", "[short]") {
            k::source src{"0x123defs"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defs");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex hexadecimal unsigned short identifier", "[unsigned][short]") {
            k::source src{"0x123defus"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defus");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex hexadecimal long identifier", "[long]") {
            k::source src{"0x123defl"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defl");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex hexadecimal unsigned long identifier", "[unsigned][long]") {
            k::source src{"0x123deful"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123deful");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex hexadecimal longlong identifier", "[longlong]") {
            k::source src{"0x123defll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defll");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex hexadecimal unsigned longlong identifier", "[unsigned][longlong]") {
            k::source src{"0x123defull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defull");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex hexadecimal long64 identifier", "[long][long64]") {
            k::source src{"0x123defl64"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123defl64");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex hexadecimal unsigned long128 identifier", "[unsigned][longlong][long128]") {
            k::source src{"0x123deful128"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0x123deful128");
            REQUIRE(l.int_content() == "123def");
            REQUIRE(l.base == numeric_base::HEXADECIMAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }
    }

    SECTION("Lex octal", "[hexadecimal]") {

        SECTION("Lex octal identifier") {
            k::source src{"0123"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex octal unsigned identifier", "[unsigned]") {
            k::source src{"0123u"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123u");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex octal explicit identifier") {
            k::source src{"0123i"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123i");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex octal unsigned explicit identifier", "[unsigned]") {
            k::source src{"0123ui"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123ui");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex octal short identifier", "[short]") {
            k::source src{"0123s"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123s");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex octal unsigned short identifier", "[unsigned][short]") {
            k::source src{"0123us"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123us");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex octal long identifier", "[long]") {
            k::source src{"0123l"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123l");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex octal unsigned long identifier", "[unsigned][long]") {
            k::source src{"0123ul"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123ul");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex octal longlong identifier", "[longlong]") {
            k::source src{"0123ll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123ll");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex octal unsigned longlong identifier", "[unsigned][longlong]") {
            k::source src{"0123ull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0123ull");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex octal identifier with long prefix") {
            k::source src{"0o123"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex octal unsigned identifier with long prefix", "[unsigned]") {
            k::source src{"0o123u"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123u");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex octal short identifier with long prefix", "[short]") {
            k::source src{"0o123s"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123s");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex octal unsigned short identifier with long prefix", "[unsigned][short]") {
            k::source src{"0o123us"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123us");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex octal long identifier with long prefix", "[long]") {
            k::source src{"0o123l"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123l");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex octal unsigned long identifier with long prefix", "[unsigned][long]") {
            k::source src{"0o123ul"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123ul");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex octal longlong identifier with long prefix", "[longlong]") {
            k::source src{"0o123ll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123ll");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex octal unsigned longlong identifier with long prefix", "[unsigned][longlong]") {
            k::source src{"0o123ull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0o123ull");
            REQUIRE(l.int_content() == "123");
            REQUIRE(l.base == numeric_base::OCTAL);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }
    }

    SECTION("Lex binary", "[binary]") {

        SECTION("Lex binary identifier") {
            k::source src{"0b1010"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex binary unsigned identifier", "[unsigned]") {
            k::source src{"0b1010u"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010u");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex binary explicit identifier") {
            k::source src{"0b1010i"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010i");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex binary unsigned explicit identifier", "[unsigned]") {
            k::source src{"0b1010ui"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010ui");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::INT);
        }

        SECTION("Lex binary short identifier", "[short]") {
            k::source src{"0b1010s"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010s");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex binary unsigned short identifier", "[unsigned][short]") {
            k::source src{"0b1010us"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010us");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::SHORT);
        }

        SECTION("Lex binary long identifier", "[long]") {
            k::source src{"0b1010l"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010l");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex binary unsigned long identifier", "[unsigned][long]") {
            k::source src{"0b1010ul"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010ul");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONG);
        }

        SECTION("Lex binary longlong identifier", "[longlong]") {
            k::source src{"0b1010ll"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010ll");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(!l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }

        SECTION("Lex binary unsigned longlong identifier", "[unsigned][longlongggggggg]") {
            k::source src{"0b1010ull"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);

            any_lexeme the_lexeme = lexemes[0];
            REQUIRE(std::holds_alternative<integer>(the_lexeme));

            integer l = std::get<integer>(the_lexeme);
            REQUIRE(l.content == "0b1010ull");
            REQUIRE(l.int_content() == "1010");
            REQUIRE(l.base == numeric_base::BINARY);
            REQUIRE(l.unsigned_num);
            REQUIRE(l.size == integer_size::LONGLONG);
        }
    }
}

TEST_CASE( "Lex one float", "[lexer][float]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex implicit float") {

        SECTION("Lex float 123.45e8") {
            k::source src{"123.45e8"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123.45e8");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float 123e8") {
            k::source src{"123e8"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123e8");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float 123e-8") {
            k::source src{"123e-8"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123e-8");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float .45e8") {
            k::source src{".45e8"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == ".45e8");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float 123.45") {
            k::source src{"123.45"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123.45");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float .45") {
            k::source src{".45"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == ".45");
            REQUIRE(l.size == FLOAT);
        }

    }

    SECTION("Lex explicit float") {

        SECTION("Lex float 123.45e8f") {
            k::source src{"123.45e8f"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123.45e8f");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float 123e8f") {
            k::source src{"123e8f"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123e8f");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float 123e-8f") {
            k::source src{"123e-8f"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123e-8f");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float .45e8f") {
            k::source src{".45e8f"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == ".45e8f");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float 123.45f") {
            k::source src{"123.45f"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123.45f");
            REQUIRE(l.size == FLOAT);
        }

        SECTION("Lex float .45f") {
            k::source src{".45f"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == ".45f");
            REQUIRE(l.size == FLOAT);
        }

    }

    SECTION("Lex explicit double") {

        SECTION("Lex double 123.45e8d") {
            k::source src{"123.45e8d"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123.45e8d");
            REQUIRE(l.size == DOUBLE);
        }

        SECTION("Lex double 123e8d") {
            k::source src{"123e8d"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123e8d");
            REQUIRE(l.size == DOUBLE);
        }

        SECTION("Lex double 123e-8d") {
            k::source src{"123e-8d"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123e-8d");
            REQUIRE(l.size == DOUBLE);
        }

        SECTION("Lex double .45e8d") {
            k::source src{".45e8d"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == ".45e8d");
            REQUIRE(l.size == DOUBLE);
        }

        SECTION("Lex double 123.45d") {
            k::source src{"123.45d"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == "123.45d");
            REQUIRE(l.size == DOUBLE);
        }

        SECTION("Lex double .45d") {
            k::source src{".45d"};
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<float_num>(lexemes[0]));
            float_num l = std::get<float_num>(lexemes[0]);
            REQUIRE(l.content == ".45d");
            REQUIRE(l.size == DOUBLE);
        }

    }

    // TODO
}

TEST_CASE( "Lex one char", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex char char") {
        k::source src{"'c'"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<character>(the_lexeme) );

        character l = std::get<character>(the_lexeme);
        REQUIRE( l.content == "'c'" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<unsigned int>(val) );
        REQUIRE( std::get<unsigned int>(val) == 0x63u );
    }

    SECTION("Lex digit char") {
        k::source src{"'0'"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<character>(the_lexeme) );

        character l = std::get<character>(the_lexeme);
        REQUIRE( l.content == "'0'" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<unsigned int>(val) );
        REQUIRE( std::get<unsigned int>(val) == 0x30u );
    }

    SECTION("Lex special char") {
        k::source src{"'&'"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<character>(the_lexeme) );

        character l = std::get<character>(the_lexeme);
        REQUIRE( l.content == "'&'" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<unsigned int>(val) );
        REQUIRE( std::get<unsigned int>(val) == 0x26u );
    }

    SECTION("Lex anti-slash escape char") {
        k::source src{"'\\\\'"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<character>(the_lexeme) );

        character l = std::get<character>(the_lexeme);
        REQUIRE( l.content == "'\\\\'" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<unsigned int>(val) );
        REQUIRE( std::get<unsigned int>(val) == 0x5Cu );
    }

    SECTION("Lex simple quote escape char") {
        k::source src{"'\\\''"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<character>(the_lexeme) );

        character l = std::get<character>(the_lexeme);
        REQUIRE( l.content == "'\\\''" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<unsigned int>(val) );
        REQUIRE( std::get<unsigned int>(val) == 0x27u );
    }
}

TEST_CASE( "Lex one string", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex string") {
        k::source src{"\"Hell0\\\' world \\\\ !\""};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<string>(the_lexeme) );

        string l = std::get<string>(the_lexeme);
        REQUIRE( l.content == "\"Hell0\\\' world \\\\ !\"" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<std::string>(val) );
        // TODO add escape decoding
        // REQUIRE( std::get<std::string>(val) == '\\' );
    }

    // TODO add unicode escape tests
}

TEST_CASE( "Lex character escape decoding", "[lexer][unicode]" ) {
    test_logger log;

    auto cp_of = [&](const std::string& text) -> char32_t {
        lexer lex(log);
        k::source src{text};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::holds_alternative<character>(lexemes[0]) );
        const auto& literal = std::get<character>(lexemes[0]);
        const auto cp = literal.code_point();
        const auto val = literal.value();
        REQUIRE( std::holds_alternative<unsigned int>(val) );
        REQUIRE( std::get<unsigned int>(val) == static_cast<unsigned int>(cp) );
        return cp;
    };

    REQUIRE( cp_of("'A'") == U'A' );
    REQUIRE( cp_of("'\\n'") == 0x0A );
    REQUIRE( cp_of("'\\t'") == 0x09 );
    REQUIRE( cp_of("'\\r'") == 0x0D );
    REQUIRE( cp_of("'\\\\'") == 0x5C );
    REQUIRE( cp_of("'\\''") == 0x27 );
    REQUIRE( cp_of("'\\0'") == 0x00 );
    REQUIRE( cp_of("'\\x41'") == 0x41 );
    REQUIRE( cp_of("'\\u20AC'") == 0x20AC );
    REQUIRE( cp_of("'\\U0001F600'") == 0x1F600 );
}

TEST_CASE( "Lex character with UTF-8 body", "[lexer][unicode]" ) {
    test_logger log;
    lexer lex(log);

    auto [text, expected] = GENERATE(table<std::string, unsigned int>({
        {"'\xC3\xA9'", 0xE9u},
        {"'\xE2\x82\xAC'", 0x20ACu},
        {"'\xF0\x9F\x98\x80'", 0x1F600u}
    }));
    CAPTURE(text, expected);
    k::source src{text};
    auto lexemes = lex.parse(src);
    REQUIRE( lexemes.size() == 1 );
    REQUIRE( std::holds_alternative<character>(lexemes[0]) );
    const auto& literal = std::get<character>(lexemes[0]);
    REQUIRE( literal.content == text );
    REQUIRE( literal.code_point() == expected );
    const auto val = literal.value();
    REQUIRE( std::holds_alternative<unsigned int>(val) );
    REQUIRE( std::get<unsigned int>(val) == expected );
}

TEST_CASE( "Lex string escape and UTF-8 decoding", "[lexer][unicode]" ) {
    test_logger log;

    auto cps_of = [&](const std::string& text) -> std::vector<char32_t> {
        lexer lex(log);
        k::source src{text};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::holds_alternative<string>(lexemes[0]) );
        return std::get<string>(lexemes[0]).code_points();
    };

    REQUIRE( cps_of("\"abc\"") == std::vector<char32_t>{'a','b','c'} );
    REQUIRE( cps_of("\"a\\nb\"") == std::vector<char32_t>{'a', 0x0A, 'b'} );
    REQUIRE( cps_of("\"\\u20AC\"") == std::vector<char32_t>{0x20AC} );
    // "é€" as UTF-8 → U+00E9, U+20AC
    REQUIRE( cps_of("\"\xC3\xA9\xE2\x82\xAC\"") == std::vector<char32_t>{0xE9, 0x20AC} );
}

TEST_CASE( "Lex encoding-prefixed string literals", "[lexer][unicode]" ) {
    test_logger log;
    lexer lex(log);

    auto enc_of = [&](const std::string& text) -> literal_encoding {
        lexer lex(log);
        k::source src{text};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::holds_alternative<string>(lexemes[0]) );
        return std::get<string>(lexemes[0]).enc;
    };

    REQUIRE( enc_of("\"plain\"") == literal_encoding::unspecified );
    REQUIRE( enc_of("u8\"text\"") == literal_encoding::utf8 );
    REQUIRE( enc_of("u\"text\"") == literal_encoding::utf16 );
    REQUIRE( enc_of("u16\"text\"") == literal_encoding::utf16 );
    REQUIRE( enc_of("U\"text\"") == literal_encoding::utf32 );
    REQUIRE( enc_of("u32\"text\"") == literal_encoding::utf32 );

    SECTION("prefix content excludes the prefix") {
        k::source src{"u8\"hi\""};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::get<string>(lexemes[0]).content == "\"hi\"" );
    }
}

TEST_CASE( "Lex encoding-prefixed character literals", "[lexer][unicode]" ) {
    test_logger log;

    auto enc_of = [&](const std::string& text) -> literal_encoding {
        lexer lex(log);
        k::source src{text};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::holds_alternative<character>(lexemes[0]) );
        return std::get<character>(lexemes[0]).enc;
    };

    REQUIRE( enc_of("'a'") == literal_encoding::unspecified );
    REQUIRE( enc_of("u8'a'") == literal_encoding::utf8 );
    REQUIRE( enc_of("u'a'") == literal_encoding::utf16 );
    REQUIRE( enc_of("U'a'") == literal_encoding::utf32 );
    REQUIRE( enc_of("u32'a'") == literal_encoding::utf32 );
}

TEST_CASE( "Lex prefix requires adjacency to quote", "[lexer][unicode]" ) {
    test_logger log;
    lexer lex(log);

    // With a space, 'u8' is an identifier and the string is a separate token.
    k::source src{"u8 \"text\""};
    auto lexemes = lex.parse(src);
    REQUIRE( lexemes.size() == 2 );
    REQUIRE( std::holds_alternative<identifier>(lexemes[0]) );
    REQUIRE( std::holds_alternative<string>(lexemes[1]) );
    REQUIRE( std::get<string>(lexemes[1]).enc == literal_encoding::unspecified );
}

TEST_CASE( "Lex UTF-8 BOM is skipped", "[lexer][unicode]" ) {
    test_logger log;
    lexer lex(log);

    // BOM (EF BB BF) followed by an identifier.
    k::source src{"\xEF\xBB\xBFtoto"};
    auto lexemes = lex.parse(src);
    REQUIRE( lexemes.size() == 1 );
    REQUIRE( std::holds_alternative<identifier>(lexemes[0]) );
    REQUIRE( std::get<identifier>(lexemes[0]).content == "toto" );
}

TEST_CASE( "Lex comment with extended UTF-8 characters", "[lexer][unicode]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("single-line comment with accented text") {
        k::source src{"// caf\xC3\xA9 \xE2\x82\xAC\n"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::holds_alternative<comment>(lexemes[0]) );
    }

    SECTION("block comment with accented text") {
        k::source src{"/* caf\xC3\xA9 */"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );
        REQUIRE( std::holds_alternative<comment>(lexemes[0]) );
    }
}

TEST_CASE( "Lex one boolean", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex true boolean") {
        k::source src{"true"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<boolean>(the_lexeme) );

        boolean l = std::get<boolean>(the_lexeme);
        REQUIRE( l.content == "true" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<bool>(val) );
        REQUIRE( std::get<bool>(val) == true );
    }

    SECTION("Lex false boolean") {
        k::source src{"false"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<boolean>(the_lexeme) );

        boolean l = std::get<boolean>(the_lexeme);
        REQUIRE( l.content == "false" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<bool>(val) );
        REQUIRE( std::get<bool>(val) == false );
    }
}

TEST_CASE( "Lex null", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex one null") {
        k::source src{"null"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<null>(the_lexeme) );

        null l = std::get<null>(the_lexeme);
        REQUIRE( l.content == "null" );

        k::value_type val = l.value();
        REQUIRE( std::holds_alternative<nullptr_t>(val) );
        REQUIRE( std::get<nullptr_t>(val) == nullptr );
    }
}

TEST_CASE( "Lex one comment", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex end-of-line comment") {
        k::source src{"// Hello my comment\n"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<comment>(the_lexeme) );

        comment l = std::get<comment>(the_lexeme);
        REQUIRE( l.content == "// Hello my comment" );
    }

    SECTION("Lex end-of-line end-of-file comment") {
        k::source src{"// Hello my comment"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<comment>(the_lexeme) );

        comment l = std::get<comment>(the_lexeme);
        REQUIRE( l.content == "// Hello my comment" );
    }

    SECTION("Lex multi-line comment") {
        k::source src{"/* Hello my\n comment*/"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<comment>(the_lexeme) );

        comment l = std::get<comment>(the_lexeme);
        REQUIRE( l.content == "/* Hello my\n comment*/" );
    }

}

TEST_CASE( "Lex one punctuator", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex parenthesis") {
        k::source src{"("};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<punctuator>(the_lexeme) );
        REQUIRE( the_lexeme == punctuator::PARENTHESIS_OPEN );
    }

    SECTION("Lex two parenthesis") {
        k::source src{"( )"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 2 );

        any_lexeme lex0 = lexemes[0];
        REQUIRE( std::holds_alternative<punctuator>(lex0) );
        REQUIRE( lex0 == punctuator::PARENTHESIS_OPEN );

        any_lexeme lex1 = lexemes[1];
        REQUIRE( std::holds_alternative<punctuator>(lex1) );
        REQUIRE( lex1 == punctuator::PARENTHESIS_CLOSE );
    }

    SECTION("Lex two parenthesis without separator") {
        k::source src{"()"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 2 );

        any_lexeme lex0 = lexemes[0];
        REQUIRE( std::holds_alternative<punctuator>(lex0) );
        REQUIRE( lex0 == punctuator::PARENTHESIS_OPEN );

        any_lexeme lex1 = lexemes[1];
        REQUIRE( std::holds_alternative<punctuator>(lex1) );
        REQUIRE( lex1 == punctuator::PARENTHESIS_CLOSE );
    }

    SECTION("Lex semicolon") {
        k::source src{";"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<punctuator>(the_lexeme) );
        REQUIRE( the_lexeme == punctuator::SEMICOLON );
    }
}

TEST_CASE( "Lex one operator", "[lexer]" ) {
    test_logger log;
    lexer lex(log);

    SECTION("Lex dot") {
        k::source src{"."};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<operator_>(the_lexeme) );
        REQUIRE( the_lexeme == operator_::DOT );
    }

    SECTION("Lex arrow") {
        k::source src{"->"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 1 );

        any_lexeme the_lexeme = lexemes[0];
        REQUIRE( std::holds_alternative<operator_>(the_lexeme) );
        REQUIRE( the_lexeme == operator_::ARROW );
    }
}

TEST_CASE("Additional lexer tests", "[lexer]") {
    test_logger log;
    lexer lex(log);

    SECTION("Lex \"ident(0)\"") {
        k::source src{"ident(0)"};
        auto lexemes = lex.parse(src);
        REQUIRE( lexemes.size() == 4 );

        any_lexeme lex0 = lexemes[0];
        REQUIRE( std::holds_alternative<identifier>(lex0) );
        identifier l0 = std::get<identifier>(lex0);
        REQUIRE( l0.content == "ident" );

        any_lexeme lex1 = lexemes[1];
        REQUIRE( std::holds_alternative<punctuator>(lex1) );
        REQUIRE( lex1 == punctuator::PARENTHESIS_OPEN );

        any_lexeme lex2 = lexemes[2];
        REQUIRE( std::holds_alternative<integer>(lex2) );
        integer l2 = std::get<integer>(lex2);
        REQUIRE( l2.content == "0" );

        any_lexeme lex3 = lexemes[3];
        REQUIRE( std::holds_alternative<punctuator>(lex3) );
        REQUIRE( lex3 == punctuator::PARENTHESIS_CLOSE );
    }
}

//
// Test k::name parsing
//

TEST_CASE("Name parsing - nominal cases",  "[lexer][name]") {
    using Case = std::tuple<std::string, bool, std::vector<std::string>>;
    auto [input, expected_abs, expected_parts] = GENERATE(table<std::string, bool, std::vector<std::string>>({
        // Simple relatives
        Case{"Alpha",                       false, {"Alpha"}},
        Case{"_hidden",                     false, {"_hidden"}},
        Case{"_",                           false, {"_"}},

        // Qualified relatives
        Case{"AppCore::EngineX::Renderer2D", false, {"AppCore","EngineX","Renderer2D"}},
        Case{"Layer1::_Private2::Codec3_",    false, {"Layer1","_Private2","Codec3_"}},
        Case{"N0::N1::N2::N3",                false, {"N0","N1","N2","N3"}},

        // Simple absolutes
        Case{"::Rooted",                    true,  {"Rooted"}},
        // Qualified absolutes
        Case{"::RootProject::Module_42::Service9", true, {"RootProject","Module_42","Service9"}},
        Case{"::Top::_Inner::_Leaf1",       true,  {"Top","_Inner","_Leaf1"}},

        // Letters, digits and underscore mixes
        Case{"Alpha1::_2::C3_",             false, {"Alpha1","_2","C3_"}},
        Case{"Sys2D::Filter_3",             false, {"Sys2D","Filter_3"}},

        // Various additional cases
        Case{"Project", false, {"Project"}},
        Case{"Model_X", false, {"Model_X"}},
        Case{"Sys2D::Filter_3", false, {"Sys2D", "Filter_3"}},
        Case{"::Root::FeatureA", true, {"Root", "FeatureA"}},
        Case{"::Top::_Inner::_Leaf1", true, {"Top", "_Inner", "_Leaf1"}},
        Case{"Alpha1::_2::C3_", false, {"Alpha1", "_2", "C3_"}}
    }));

    CAPTURE(input);

    auto n = k::name::from(input);

    // Check for root prefix
    CHECK(n.has_root_prefix() == expected_abs);

    // Check size and order
    REQUIRE(n.size() == expected_parts.size());
    CHECK(n.parts() == expected_parts);

    // Indexes
    for (std::size_t i = 0; i < expected_parts.size(); ++i) {
        CHECK(n[i] == expected_parts[i]);
    }

    // Front and back access
    CHECK(n.front() == expected_parts.front());
    CHECK(n.back()  == expected_parts.back());
}

TEST_CASE("Name parsing - Invalid names", "[lexer][name]") {
    const std::vector<std::string> invalids = {
        "",            // Empty
        "::",          // Empty with heading prefix
        "A::",         // Finishing with separator
        "1Alpha",      // Starting with a digit
        "Alpha::9B",   // Starting with a digit
        "Alpha:::Beta",// Triple ':'
        "Alpha:B",     // Unique ':'
        "Alpha::Beta::", // Finishing by '::'
        "::Gamma::",   // Finishing by '::'
        "App:: Core",  // Space
        "App ::Core",  // Space
        "Némo",        // Non ASCII
        "Node-1",      // Dash
    };

    for (const auto& s : invalids) {
        CAPTURE(s);
        REQUIRE_THROWS_AS(k::name::from(s), std::runtime_error);
    }
}

//
// Doc-comment lexeme tests
//

TEST_CASE("Lex /// as doc_comment LINE_FWD", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"/// A forward line doc"};
    auto lexemes = lex.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<doc_comment>(lexemes[0]));
    const auto& dc = std::get<doc_comment>(lexemes[0]);
    REQUIRE(dc.type == doc_comment::doc_type::LINE_FWD);
    REQUIRE(dc.content == "/// A forward line doc");
}

TEST_CASE("Lex //! as doc_comment LINE_BWD", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"//! A backward line doc"};
    auto lexemes = lex.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<doc_comment>(lexemes[0]));
    const auto& dc = std::get<doc_comment>(lexemes[0]);
    REQUIRE(dc.type == doc_comment::doc_type::LINE_BWD);
    REQUIRE(dc.content == "//! A backward line doc");
}

TEST_CASE("Lex /** */ as doc_comment BLOCK_FWD", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"/** A forward block doc */"};
    auto lexemes = lex.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<doc_comment>(lexemes[0]));
    const auto& dc = std::get<doc_comment>(lexemes[0]);
    REQUIRE(dc.type == doc_comment::doc_type::BLOCK_FWD);
    REQUIRE(dc.content.starts_with("/**"));
    REQUIRE(dc.content.ends_with("*/"));
}

TEST_CASE("Lex /*! */ as doc_comment BLOCK_BWD", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"/*! A backward block doc */"};
    auto lexemes = lex.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<doc_comment>(lexemes[0]));
    const auto& dc = std::get<doc_comment>(lexemes[0]);
    REQUIRE(dc.type == doc_comment::doc_type::BLOCK_BWD);
    REQUIRE(dc.content.starts_with("/*!"));
    REQUIRE(dc.content.ends_with("*/"));
}

TEST_CASE("Regular // comment is still a plain comment", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"// just a comment"};
    auto lexemes = lex.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<comment>(lexemes[0]));
    REQUIRE(!std::holds_alternative<doc_comment>(lexemes[0]));
}

TEST_CASE("Regular /* */ comment is still a plain comment", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"/* just a block comment */"};
    auto lexemes = lex.parse(src);

    REQUIRE(lexemes.size() == 1);
    REQUIRE(std::holds_alternative<comment>(lexemes[0]));
    REQUIRE(!std::holds_alternative<doc_comment>(lexemes[0]));
}

TEST_CASE("Doc-comment tokens are skipped by lexer::get()", "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"/// doc\nident"};
    lex.parse(src);

    // get() must skip the doc_comment and return the identifier.
    auto tok = lex.get();
    REQUIRE(tok.has_value());
    REQUIRE(std::holds_alternative<identifier>(tok->get()));
    REQUIRE(std::get<identifier>(tok->get()).content == "ident");
}

TEST_CASE("collect_leading_fwd_doc_comments returns FWD docs before real token",
          "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    k::source src{"/// line1\n/// line2\nident"};
    lex.parse(src);

    auto fwd = lex.collect_leading_fwd_doc_comments(0);
    REQUIRE(fwd.size() == 2);
    REQUIRE(fwd[0].type == doc_comment::doc_type::LINE_FWD);
    REQUIRE(fwd[1].type == doc_comment::doc_type::LINE_FWD);
}

TEST_CASE("collect_trailing_bwd_doc_comments returns BWD docs after position",
          "[lexer][doc-comment]") {
    test_logger log;
    lexer lex(log);
    // After lexing, index=0. Consume the identifier so index points past it.
    k::source src{"ident //! bwd1\n//! bwd2\nother"};
    lex.parse(src);
    lex.get(); // consume 'ident'
    size_t pos = lex.tell(); // now points at the bwd docs

    auto bwd = lex.collect_trailing_bwd_doc_comments(pos);
    REQUIRE(bwd.size() == 2);
    REQUIRE(bwd[0].type == doc_comment::doc_type::LINE_BWD);
    REQUIRE(bwd[1].type == doc_comment::doc_type::LINE_BWD);
}

TEST_CASE("Integer literal conversion is exact and checked", "[lexer][integer][regression]") {
    auto make = [](std::string_view text, size_t prefix, numeric_base base,
                   bool is_unsigned, integer_size size) {
        return integer{text, prefix, text.size() - prefix, base, is_unsigned, size};
    };

    SECTION("Bounds of signed and unsigned widths") {
        CHECK(make("2147483647", 0, DECIMAL, false, INT).convert());
        CHECK(make("2147483648", 0, DECIMAL, false, INT).convert().error == integer_error::out_of_range);
        CHECK(make("4294967295", 0, DECIMAL, true, INT).convert());
        CHECK(make("4294967296", 0, DECIMAL, true, INT).convert().error == integer_error::out_of_range);
        CHECK(make("127", 0, DECIMAL, false, BYTE).convert());
        CHECK(make("128", 0, DECIMAL, false, BYTE).convert().error == integer_error::out_of_range);
        CHECK(make("0xff", 2, HEXADECIMAL, true, BYTE).convert());
    }
    SECTION("Signed minimum is accepted only when negated") {
        auto lit = make("2147483648", 0, DECIMAL, false, INT);
        lit.negated = true;
        auto conv = lit.convert();
        REQUIRE(conv);
        CHECK(conv.negative);
        CHECK(std::get<int>(lit.value()) == INT32_MIN);
        lit.content = "2147483649";
        lit.num_content_size = lit.content.size();
        CHECK(lit.convert().error == integer_error::out_of_range);
    }
    SECTION("Never returns a zero fallback") {
        CHECK_THROWS_AS(make("2147483648", 0, DECIMAL, false, INT).value(), integer_literal_error);
        CHECK_THROWS_AS(make("99999999999999999999999999999999999999999999", 0, DECIMAL, false, LONGLONG).value(),
                        integer_literal_error);
        CHECK_THROWS_AS(make("", 0, DECIMAL, false, INT).value(), integer_literal_error);
        CHECK(make("0x12z", 2, HEXADECIMAL, false, INT).convert().error == integer_error::malformed);
        CHECK(make("8", 0, OCTAL, false, INT).convert().error == integer_error::malformed);
    }
    SECTION("Values keep the literal type") {
        CHECK(std::get<unsigned int>(make("0xffffffff", 2, HEXADECIMAL, true, INT).value()) == 0xFFFFFFFFu);
        CHECK(std::get<long>(make("9223372036854775807", 0, DECIMAL, false, LONG).value()) == INT64_MAX);
        CHECK(std::get<unsigned long>(make("18446744073709551615", 0, DECIMAL, true, LONG).value()) == UINT64_MAX);
        CHECK(std::get<char>(make("-128", 0, DECIMAL, false, BYTE).value()) == INT8_MIN);
    }
    SECTION("128-bit literals keep every bit of their constant value") {
        CHECK(std::get<k::int128_t>(make("18446744073709551616", 0, DECIMAL, false, LONGLONG).value())
              == (static_cast<k::int128_t>(1) << 64));
        CHECK(std::get<k::int128_t>(make("170141183460469231731687303715884105727", 0, DECIMAL, false, LONGLONG).value())
              == k::int128_max);
        CHECK(std::get<k::uint128_t>(make("340282366920938463463374607431768211455", 0, DECIMAL, true, LONGLONG).value())
              == k::uint128_max);
        CHECK(std::get<k::int128_t>(make("0x7fffffffffffffffffffffffffffffff", 2, HEXADECIMAL, false, LONGLONG).value())
              == k::int128_max);
        CHECK_THROWS_AS(make("340282366920938463463374607431768211456", 0, DECIMAL, true, LONGLONG).value(),
                        integer_literal_error);
        CHECK_THROWS_AS(make("170141183460469231731687303715884105728", 0, DECIMAL, false, LONGLONG).value(),
                        integer_literal_error);
    }
}

TEST_CASE("Integer byte suffix is lexed as a byte", "[lexer][integer][byte][regression]") {
    test_logger log;

    // Lexemes keep views into the source, and a lexer accumulates lexemes across
    // parse() calls: each literal gets its own source and lexer, kept alive here.
    struct lexed_one {
        k::source src;
        lexer lex;
        std::optional<integer> value;
        lexed_one(const char* text, k::log::logger& log) : src{text}, lex(log) {
            auto lexemes = lex.parse(src);
            REQUIRE(lexemes.size() == 1);
            REQUIRE(std::holds_alternative<integer>(lexemes[0]));
            value = std::get<integer>(lexemes[0]);
        }
    };
    auto lex_one = [&](const char* text) {
        return std::make_shared<lexed_one>(text, log);
    };

    SECTION("Signed and unsigned byte") {
        auto s_holder = lex_one("128b");
        const auto& s = *s_holder->value;
        CHECK(s.size == integer_size::BYTE);
        CHECK_FALSE(s.unsigned_num);
        CHECK(s.int_content() == "128");
        auto u_holder = lex_one("255ub");
        const auto& u = *u_holder->value;
        CHECK(u.size == integer_size::BYTE);
        CHECK(u.unsigned_num);
        CHECK(u.int_content() == "255");
    }
    SECTION("Big integer suffix is unchanged") {
        CHECK(lex_one("5bi")->value->size == integer_size::BIGINT);
    }
    SECTION("Byte suffix raises no lexer warning") {
        lex_one("127b");
        CHECK_FALSE(log.has_warning());
    }
}
