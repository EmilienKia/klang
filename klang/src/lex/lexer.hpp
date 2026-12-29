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

#ifndef KLANG_LEXER_HPP
#define KLANG_LEXER_HPP

#include "../common/any_of.hpp"
#include "../common/common.hpp"
#include "../common/logger.hpp"
#include "lexemes.hpp"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace k::lex {

    class lexer : protected k::log::logger_relay {
    public:
        enum LEX_STATE {
            START,
            CR,
            IDENTIFIER,
            ZERO,
            BIN_PREFIX,
            OCTAL_PREFIX,
            HEXA_PREFIX,
            BINARY,
            OCTAL,
            DECIMAL,
            HEXADECIMAL,
            SLASH,
            POINT,
            COMMENT_SINGLE_LINE_FIRST,
            COMMENT_SINGLE_LINE,
            COMMENT_MULTI_LINES_FIRST,
            COMMENT_MULTI_LINES,
            COMMENT_MULTI_LINES_CR,
            COMMENT_MULTI_LINES_END,
            DOC_COMMENT_LINE_FWD,
            DOC_COMMENT_LINE_BWD,
            DOC_COMMENT_BLOCK_FWD,
            DOC_COMMENT_BLOCK_FWD_CR,
            DOC_COMMENT_BLOCK_FWD_END,
            DOC_COMMENT_BLOCK_BWD,
            DOC_COMMENT_BLOCK_BWD_CR,
            DOC_COMMENT_BLOCK_BWD_END,
            CHAR,
            STRING,
            ESCAPE,
            ESCAPE_OCTAL,
            ESCAPE_HEXA,
            ESCAPE_UNIVERSAL,
            ESCAPE_UNIVERSAL_LONG,
            INT_UNSIGNED_SUFFIX,
            INT_LONG_SUFFIX,
            INT_LONG64_SUFFIX,
            INT_LONG128A_SUFFIX,
            INT_LONG128B_SUFFIX,
            INT_BIGINT_SUFFIX,
            FLOAT_DIGIT_POINT_DIGIT,
            FLOAT_DIGIT_POINT_DIGIT_EXP,
            FLOAT_DIGIT_POINT_DIGIT_EXP_DIGIT,
            FLOAT_POINT_DIGIT,
            FLOAT_POINT_DIGIT_EXP,
            FLOAT_POINT_DIGIT_EXP_DIGIT,
            FLOAT_DIGIT_EXP,
            FLOAT_DIGIT_EXP_DIGIT,
            OPERATOR
        };
    protected:

        std::vector<any_lexeme> lexemes;

        /** Current lexer state. */
        LEX_STATE lex_state = START;
        /** Saved lexer state. Used to process escape sequence in chars and strings.*/
        LEX_STATE saved_state = START;

        /** Temporary counter, used for repeatable states like integer escaping.*/
        size_t lex_temp_count = 0;

        /** Encoding prefix (u8/u/U/u16/u32) pending for the literal being lexed. */
        literal_encoding current_literal_enc = literal_encoding::unspecified;

        k::source* source;

        size_t pos = 0;
        size_t begin = 0;

        size_t index = 0;

        /** Whether the last get() call consumed a real token (vs hitting EOF).
         *  Used by unget() to avoid rewinding a real token after an EOF get(). */
        bool _last_get_consumed = false;

        numeric_base base = numeric_base::DECIMAL;
        bool unsigned_num = false;
        integer_size size = INT;
        size_t num_prefix_size = 0;
        size_t num_content_size = 0;

        float_size fsize = FLOAT;

    private:

        inline std::string_view get_content() {
            return std::string_view(&source->content[begin], pos-begin);
        }
        inline std::string_view get_content(size_t size) {
            return std::string_view(&source->content[begin], size);
        }
        inline std::string_view get_content(size_t start, size_t size) {
            return std::string_view(&source->content[start], size);
        }

        inline size_t get_current_size() const {
            return pos-begin;
        }

        /// List of all chars used in operators or punctuators
        static std::set<char> operator_punctuator_chars;
        /// Test if a char can be part of an operator or a punctuator
        inline static  bool is_operator_punctuator_char(char c) {
            return operator_punctuator_chars.contains(c);
        }

        /// Type of operator or punctuator
        typedef std::variant<punctuator::type_t, operator_::type_t> punct_or_op_type_t;
        /// Sorting operator for longer tokens come before their prefix (<<= come before <<, << come before <)
        struct less_order_op_punct_for_lookup {
            bool operator()(const std::string &a, const std::string &b) const;
        };
        /// Specific map of punctuator or operator type indexed by their token string
        /// This map is ordered to ensure, when it is iterated, longer tokens come before their prefix (<<= come before <<, << come before <)
        /// Enable faster chained operator-punctuator parsing
        static std::map<std::string, punct_or_op_type_t, lexer::less_order_op_punct_for_lookup> puncts_or_ops;

        void push_integer_and_reset(bool include_last_char = true);
        void push_float_and_reset(bool include_last_char = true);

        static void init();

        void warn(unsigned int code, const std::string_view& msg, const std::vector<std::string>& args, size_t pos);
        void error(unsigned int code, const std::string_view& msg, const std::vector<std::string>& args, size_t pos);
        void error(unsigned int code, const std::string_view& msg, const std::vector<std::string>& args, size_t start, size_t end);

    public:
        lexer(k::log::logger& logger);

        std::vector<any_lexeme> parse(k::source& src);

        opt_ref_any_lexeme get();
        void unget(size_t count = 1);

        /**
         * Replace the lexeme at the current position (index-1, i.e. the last consumed token)
         * with the given lexeme. Used by the parser to inject synthetic tokens.
         */
        void replace_last(any_lexeme lexeme) {
            if (index > 0 && index <= lexemes.size()) {
                lexemes[index - 1] = std::move(lexeme);
            }
        }

        /**
         * Get a mutable reference to the last consumed lexeme (at index-1).
         */
        opt_ref_any_lexeme pick_last_mutable() {
            if (index > 0 && index <= lexemes.size()) {
                return std::ref(lexemes[index - 1]);
            }
            return std::nullopt;
        }

        size_t tell() const;
        void seek(size_t pos);

        opt_ref_any_lexeme pick_next();
        opt_ref_any_lexeme pick_current();
        opt_ref_any_lexeme pick_previous();

        bool eof() const;

        /**
         * Scan the raw lexeme stream starting at start_index, skipping regular
         * comments. Collect consecutive forward doc_comments (LINE_FWD, BLOCK_FWD)
         * until a non-comment, non-doc-comment lexeme is encountered.
         * Does NOT advance the lexer position.
         */
        std::vector<lex::doc_comment> collect_leading_fwd_doc_comments(size_t start_index) const;

        /**
         * Scan the raw lexeme stream starting at start_index, skipping regular
         * comments. Collect consecutive backward doc_comments (LINE_BWD, BLOCK_BWD)
         * until a non-comment, non-doc-comment lexeme is encountered.
         * Does NOT advance the lexer position.
         */
        std::vector<lex::doc_comment> collect_trailing_bwd_doc_comments(size_t start_index) const;

    };

    class lex_holder {
    protected:
        lexer& _lexer;
        size_t _index;

    public:
        lex_holder(lexer& lex):_lexer(lex),_index(lex.tell()) {}
        void sync() { _index = _lexer.tell(); }
        void rollback() { _lexer.seek(_index); }
    };


} // k::lex
#endif //KLANG_LEXER_HPP
