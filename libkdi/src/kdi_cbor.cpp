/*
 * K Language compiler — libkdi
 *
 * Copyright 2026 Emilien Kia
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
 * @file kdi_cbor.cpp
 *
 * CBOR serialisation / deserialisation for KDI files.
 *
 * Uses libcbor (https://libcbor.readthedocs.io/) for low-level CBOR encoding.
 *
 * Encoding strategy
 * -----------------
 * Every DTO is encoded as a CBOR map with text-string keys matching the field
 * names used in the abstract schema (kdi-schema-abstract.md).
 * Optional fields are omitted from the map when absent.
 * Enum values are encoded as unsigned integers (their underlying uint8_t value).
 *
 * NOTE (phase 1): this file contains only stub implementations that throw
 * std::runtime_error("not implemented").  Full implementations are provided
 * in phase 2.
 */

#include "kdi_cbor.hpp"

#include <cbor.h>

#include <fstream>
#include <stdexcept>
#include <vector>

namespace kdi {

// ─────────────────────────────────────────────────────────────────────────────
// Internal helpers — forward declarations
// ─────────────────────────────────────────────────────────────────────────────

namespace {

// ── Serialisation helpers ────────────────────────────────────────────────────

cbor_item_t* encode_file(const kdi_file& file);

// Forward declarations for template DTOs (used in function/method/aggregate encode)
cbor_item_t*         encode_template_origin(const kdi_template_origin& o);
kdi_template_origin  decode_template_origin(cbor_item_t* item, const std::string& path);

// ── Deserialisation helpers ──────────────────────────────────────────────────

kdi_file decode_file(cbor_item_t* item);

} // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Public API
// ─────────────────────────────────────────────────────────────────────────────

void kdi_write_cbor(const kdi_file& file, std::ostream& out) {
    cbor_item_t* root = encode_file(file);

    // Serialise to a heap buffer
    unsigned char* buffer = nullptr;
    size_t buffer_size    = 0;
    size_t written        = cbor_serialize_alloc(root, &buffer, &buffer_size);
    cbor_decref(&root);

    if (written == 0 || buffer == nullptr) {
        if (buffer) free(buffer);
        throw std::runtime_error("kdi_write_cbor: cbor_serialize_alloc failed");
    }

    out.write(reinterpret_cast<const char*>(buffer), static_cast<std::streamsize>(written));
    free(buffer);

    if (!out) {
        throw std::runtime_error("kdi_write_cbor: I/O error writing to stream");
    }
}

kdi_file kdi_read_cbor(std::istream& in) {
    // Read the entire stream into a buffer
    std::vector<unsigned char> buf(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());

    if (buf.empty()) {
        throw kdi_parse_error("kdi_read_cbor: empty input");
    }

    struct cbor_load_result load_result{};
    cbor_item_t* root = cbor_load(buf.data(), buf.size(), &load_result);

    if (load_result.error.code != CBOR_ERR_NONE) {
        throw kdi_parse_error(
            std::string("kdi_read_cbor: CBOR load error at offset ")
            + std::to_string(load_result.error.position));
    }

    kdi_file result;
    try {
        result = decode_file(root);
    } catch (...) {
        cbor_decref(&root);
        throw;
    }
    cbor_decref(&root);
    return result;
}

bool kdi_write_cbor_file(const kdi_file& file, const std::string& path) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) return false;
    try {
        kdi_write_cbor(file, out);
        return true;
    } catch (...) {
        return false;
    }
}

kdi_file kdi_read_cbor_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        throw std::runtime_error("kdi_read_cbor_file: cannot open '" + path + "'");
    }
    return kdi_read_cbor(in);
}

// ─────────────────────────────────────────────────────────────────────────────
// Internal implementation
// ─────────────────────────────────────────────────────────────────────────────

namespace {

// ─── tiny helpers ────────────────────────────────────────────────────────────

/** Create a CBOR text-string item from a std::string. */
cbor_item_t* cbor_str(const std::string& s) {
    return cbor_build_string(s.c_str());
}

/** Create a CBOR boolean item. */
cbor_item_t* cbor_bool(bool v) {
    return cbor_build_bool(v);
}

/** Append a key/value pair to a CBOR map. */
void map_push(cbor_item_t* map, const std::string& key, cbor_item_t* value) {
    struct cbor_pair pair;
    pair.key   = cbor_move(cbor_str(key));
    pair.value = cbor_move(value);
    cbor_map_add(map, pair);
}

/** Get a value from a CBOR map by text-string key. Returns nullptr if absent. */
cbor_item_t* map_get(cbor_item_t* map, const std::string& key) {
    if (!cbor_isa_map(map)) return nullptr;
    size_t n = cbor_map_size(map);
    struct cbor_pair* pairs = cbor_map_handle(map);
    for (size_t i = 0; i < n; ++i) {
        if (cbor_isa_string(pairs[i].key)) {
            std::string k(reinterpret_cast<const char*>(cbor_string_handle(pairs[i].key)),
                          cbor_string_length(pairs[i].key));
            if (k == key) return pairs[i].value;
        }
    }
    return nullptr;
}

/** Read a text string from a CBOR item, throw on type mismatch. */
std::string read_string(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_isa_string(item)) {
        throw kdi_parse_error("expected string at " + path);
    }
    return {reinterpret_cast<const char*>(cbor_string_handle(item)),
            cbor_string_length(item)};
}

/** Read a required string field from a map. */
std::string req_string(cbor_item_t* map, const std::string& key, const std::string& path) {
    auto* v = map_get(map, key);
    return read_string(v, path + "." + key);
}

/** Read an optional string field (returns "" if absent). */
std::string opt_string(cbor_item_t* map, const std::string& key) {
    auto* v = map_get(map, key);
    if (!v) return {};
    if (!cbor_isa_string(v)) return {};
    return {reinterpret_cast<const char*>(cbor_string_handle(v)),
            cbor_string_length(v)};
}

/** Read a uint from a CBOR item. */
uint64_t read_uint(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_isa_uint(item)) {
        throw kdi_parse_error("expected uint at " + path);
    }
    return cbor_get_uint64(item);
}

/** Read a required uint from a map. */
uint64_t req_uint(cbor_item_t* map, const std::string& key, const std::string& path) {
    auto* v = map_get(map, key);
    return read_uint(v, path + "." + key);
}

/** Read an optional uint (returns default if absent). */
uint64_t opt_uint(cbor_item_t* map, const std::string& key, uint64_t def = 0) {
    auto* v = map_get(map, key);
    if (!v) return def;
    if (cbor_isa_uint(v)) return cbor_get_uint64(v);
    return def;
}

/** Read a boolean from a CBOR item. */
bool read_bool(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_is_bool(item)) {
        throw kdi_parse_error("expected bool at " + path);
    }
    return cbor_ctrl_value(item) == CBOR_CTRL_TRUE;
}

bool opt_bool(cbor_item_t* map, const std::string& key, bool def = false) {
    auto* v = map_get(map, key);
    if (!v || !cbor_is_bool(v)) return def;
    return cbor_ctrl_value(v) == CBOR_CTRL_TRUE;
}

bool opt_strict_bool(cbor_item_t* map, const std::string& key, const std::string& path) {
    auto* v = map_get(map, key);
    return v ? read_bool(v, path + "." + key) : false;
}

// ─── int (may be negative) ────────────────────────────────────────────────────

cbor_item_t* cbor_int32(int32_t v) {
    if (v >= 0) return cbor_build_uint32(static_cast<uint32_t>(v));
    return cbor_build_negint32(static_cast<uint32_t>(-(v + 1)));
}

int32_t read_int32(cbor_item_t* item, const std::string& path) {
    if (!item) throw kdi_parse_error("expected int at " + path);
    if (cbor_isa_uint(item))   return static_cast<int32_t>(cbor_get_uint64(item));
    if (cbor_isa_negint(item)) return -static_cast<int32_t>(cbor_get_uint64(item)) - 1;
    throw kdi_parse_error("expected int at " + path);
}

int32_t opt_int32(cbor_item_t* map, const std::string& key, int32_t def = 0) {
    auto* v = map_get(map, key);
    if (!v) return def;
    if (cbor_isa_uint(v))   return static_cast<int32_t>(cbor_get_uint64(v));
    if (cbor_isa_negint(v)) return -static_cast<int32_t>(cbor_get_uint64(v)) - 1;
    return def;
}

// ─── visibility ───────────────────────────────────────────────────────────────

cbor_item_t* encode_visibility(kdi_visibility v) {
    return cbor_build_uint8(static_cast<uint8_t>(v));
}

kdi_visibility decode_visibility(cbor_item_t* map, const std::string& key,
                                  const std::string& path) {
    auto raw = static_cast<uint8_t>(opt_uint(map, key, 0));
    return static_cast<kdi_visibility>(raw);
}

cbor_item_t* encode_doc_block(const kdi_doc_block& d) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "brief", cbor_str(d.brief));
    map_push(m, "description", cbor_str(d.description));
    return m;
}

kdi_doc_block decode_doc_block(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_isa_map(item)) {
        throw kdi_parse_error("expected doc block map at " + path);
    }
    kdi_doc_block d;
    d.brief = opt_string(item, "brief");
    d.description = opt_string(item, "description");
    return d;
}

cbor_item_t* encode_doc_function(const kdi_doc_function& d) {
    cbor_item_t* m = encode_doc_block(d);

    if (!d.params.empty()) {
        cbor_item_t* params = cbor_new_indefinite_array();
        for (const auto& p : d.params) {
            cbor_item_t* pm = cbor_new_indefinite_map();
            map_push(pm, "name", cbor_str(p.name));
            map_push(pm, "description", cbor_str(p.description));
            cbor_array_push(params, cbor_move(pm));
        }
        map_push(m, "params", params);
    }
    if (d.returns.has_value()) {
        map_push(m, "returns", cbor_str(*d.returns));
    }
    if (!d.throws.empty()) {
        cbor_item_t* throws_arr = cbor_new_indefinite_array();
        for (const auto& t : d.throws) {
            cbor_item_t* tm = cbor_new_indefinite_map();
            map_push(tm, "type_name", cbor_str(t.type_name));
            map_push(tm, "description", cbor_str(t.description));
            cbor_array_push(throws_arr, cbor_move(tm));
        }
        map_push(m, "throws", throws_arr);
    }
    if (!d.template_params.empty()) {
        cbor_item_t* tparams = cbor_new_indefinite_array();
        for (const auto& tp : d.template_params) {
            cbor_item_t* tpm = cbor_new_indefinite_map();
            map_push(tpm, "name", cbor_str(tp.name));
            map_push(tpm, "description", cbor_str(tp.description));
            cbor_array_push(tparams, cbor_move(tpm));
        }
        map_push(m, "template_params", tparams);
    }
    if (!d.tags.empty()) {
        cbor_item_t* tags = cbor_new_indefinite_array();
        for (const auto& tag : d.tags) {
            cbor_item_t* tm = cbor_new_indefinite_map();
            map_push(tm, "tag", cbor_str(tag.tag));
            map_push(tm, "value", cbor_str(tag.value));
            cbor_array_push(tags, cbor_move(tm));
        }
        map_push(m, "tags", tags);
    }

    return m;
}

kdi_doc_function decode_doc_function(cbor_item_t* item, const std::string& path) {
    kdi_doc_function d;
    auto base = decode_doc_block(item, path);
    d.brief = std::move(base.brief);
    d.description = std::move(base.description);

    if (auto* params = map_get(item, "params"); params && cbor_isa_array(params)) {
        size_t n = cbor_array_size(params);
        for (size_t i = 0; i < n; ++i) {
            auto* pm = cbor_array_get(params, i);
            auto pp = path + ".params[" + std::to_string(i) + "]";
            kdi_doc_param p;
            p.name = req_string(pm, "name", pp);
            p.description = opt_string(pm, "description");
            d.params.push_back(std::move(p));
        }
    }
    if (auto* ret = map_get(item, "returns"); ret && cbor_isa_string(ret)) {
        d.returns = read_string(ret, path + ".returns");
    }
    if (auto* throws_arr = map_get(item, "throws"); throws_arr && cbor_isa_array(throws_arr)) {
        size_t n = cbor_array_size(throws_arr);
        for (size_t i = 0; i < n; ++i) {
            auto* tm = cbor_array_get(throws_arr, i);
            auto tp = path + ".throws[" + std::to_string(i) + "]";
            kdi_doc_throws t;
            t.type_name = req_string(tm, "type_name", tp);
            t.description = opt_string(tm, "description");
            d.throws.push_back(std::move(t));
        }
    }
    if (auto* tparams = map_get(item, "template_params"); tparams && cbor_isa_array(tparams)) {
        size_t n = cbor_array_size(tparams);
        for (size_t i = 0; i < n; ++i) {
            auto* tpm = cbor_array_get(tparams, i);
            auto tp = path + ".template_params[" + std::to_string(i) + "]";
            kdi_doc_template_param p;
            p.name = req_string(tpm, "name", tp);
            p.description = opt_string(tpm, "description");
            d.template_params.push_back(std::move(p));
        }
    }
    if (auto* tags = map_get(item, "tags"); tags && cbor_isa_array(tags)) {
        size_t n = cbor_array_size(tags);
        for (size_t i = 0; i < n; ++i) {
            auto* tm = cbor_array_get(tags, i);
            auto tp = path + ".tags[" + std::to_string(i) + "]";
            kdi_doc_tag tag;
            tag.tag = req_string(tm, "tag", tp);
            tag.value = opt_string(tm, "value");
            d.tags.push_back(std::move(tag));
        }
    }
    return d;
}

// ─────────────────────────────────────────────────────────────────────────────
// Type encoding / decoding
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_type(const kdi_type& t);
kdi_type     decode_type(cbor_item_t* item, const std::string& path);

cbor_item_t* encode_type(const kdi_type& t) {
    cbor_item_t* m = cbor_new_indefinite_map();
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        if constexpr (std::is_same_v<T, kdi_void_type>) {
            map_push(m, "kind", cbor_str("void"));
        } else if constexpr (std::is_same_v<T, kdi_bool_type>) {
            map_push(m, "kind", cbor_str("bool"));
        } else if constexpr (std::is_same_v<T, kdi_char_type>) {
            map_push(m, "kind", cbor_str("char"));
        } else if constexpr (std::is_same_v<T, kdi_int_type>) {
            map_push(m, "kind",   cbor_str("int"));
            map_push(m, "bits",   cbor_build_uint32(v.bits));
            map_push(m, "signed", cbor_bool(v.is_signed));
        } else if constexpr (std::is_same_v<T, kdi_float_type>) {
            map_push(m, "kind", cbor_str("float"));
            map_push(m, "bits", cbor_build_uint32(v.bits));
        } else if constexpr (std::is_same_v<T, kdi_ref_type>) {
            map_push(m, "kind",  cbor_str("ref"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_ptr_type>) {
            map_push(m, "kind",  cbor_str("ptr"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_link_type>) {
            map_push(m, "kind",  cbor_str("link"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_view_type>) {
            map_push(m, "kind",  cbor_str("view"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_owner_type>) {
            map_push(m, "kind", cbor_str("owner"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_drain_type>) {
            map_push(m, "kind",  cbor_str("drain"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_const_type>) {
            map_push(m, "kind",  cbor_str("const"));
            map_push(m, "inner", encode_type(*v.inner));
        } else if constexpr (std::is_same_v<T, kdi_array_type>) {
            map_push(m, "kind", cbor_str("array"));
            map_push(m, "elem", encode_type(*v.elem));
        } else if constexpr (std::is_same_v<T, kdi_sized_array_type>) {
            map_push(m, "kind", cbor_str("sized_array"));
            map_push(m, "elem", encode_type(*v.elem));
            map_push(m, "size", cbor_build_uint64(v.size));
        } else if constexpr (std::is_same_v<T, kdi_callable_type>) {
            map_push(m, "kind", cbor_str("callable"));
            map_push(m, "addresser", cbor_str(to_string(v.addresser)));
            map_push(m, "ret",  v.ret ? encode_type(*v.ret)
                                      : encode_type(kdi_type::make_void()));
            cbor_item_t* pa = cbor_new_indefinite_array();
            for (auto& p : v.params) cbor_array_push(pa, cbor_move(encode_type(*p)));
            map_push(m, "params", pa);
            if (!v.throws.empty()) {
                cbor_item_t* ta = cbor_new_indefinite_array();
                for (auto& th : v.throws) cbor_array_push(ta, cbor_move(encode_type(*th)));
                map_push(m, "throws", ta);
            }
            if (!v.member_of.empty()) map_push(m, "member_of", cbor_str(v.member_of));
        } else if constexpr (std::is_same_v<T, kdi_aggregate_ref>) {
            map_push(m, "kind",    cbor_str("aggregate"));
            map_push(m, "fq_name", cbor_str(v.fq_name));
        } else if constexpr (std::is_same_v<T, kdi_enum_ref>) {
            map_push(m, "kind",    cbor_str("enum"));
            map_push(m, "fq_name", cbor_str(v.fq_name));
        } else if constexpr (std::is_same_v<T, kdi_alias_ref>) {
            map_push(m, "kind",    cbor_str("alias"));
            map_push(m, "fq_name", cbor_str(v.fq_name));
        } else if constexpr (std::is_same_v<T, kdi_template_param_ref>) {
            map_push(m, "kind", cbor_str("template_param"));
            map_push(m, "name", cbor_str(v.name));
        } else if constexpr (std::is_same_v<T, kdi_erased_param_type>) {
            map_push(m, "kind", cbor_str("erased_param"));
        } else if constexpr (std::is_same_v<T, kdi_generic_ref_type>) {
            map_push(m, "kind", cbor_str("generic_ref"));
            map_push(m, "name", cbor_str(v.name));
            cbor_item_t* aa = cbor_new_indefinite_array();
            for (auto& a : v.args) cbor_array_push(aa, cbor_move(encode_type(*a)));
            map_push(m, "args", aa);
        }
    }, t.value);
    return m;
}

kdi_type decode_type(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_isa_map(item)) {
        throw kdi_parse_error("expected type map at " + path);
    }
    std::string kind = req_string(item, "kind", path);

    if (kind == "void")   return {kdi_void_type{}};
    if (kind == "bool")   return {kdi_bool_type{}};
    if (kind == "char")   return {kdi_char_type{}};
    if (kind == "int") {
        kdi_int_type t;
        t.bits      = static_cast<uint32_t>(opt_uint(item, "bits", 32));
        t.is_signed = opt_bool(item, "signed", true);
        return {t};
    }
    if (kind == "float") {
        kdi_float_type t;
        t.bits = static_cast<uint32_t>(opt_uint(item, "bits", 64));
        return {t};
    }
    auto decode_inner = [&](const std::string& k) {
        auto* inner = map_get(item, k);
        if (!inner) throw kdi_parse_error("missing '" + k + "' at " + path);
        return std::make_shared<kdi_type>(decode_type(inner, path + "." + k));
    };
    if (kind == "ref")    return {kdi_ref_type{decode_inner("inner")}};
    if (kind == "ptr")    return {kdi_ptr_type{decode_inner("inner")}};
    if (kind == "link")   return {kdi_link_type{decode_inner("inner")}};
    if (kind == "view") return {kdi_view_type{decode_inner("inner")}};
    if (kind == "owner")  return {kdi_owner_type{decode_inner("inner")}};
    if (kind == "drain") return {kdi_drain_type{decode_inner("inner")}};
    if (kind == "const")  return {kdi_const_type{decode_inner("inner")}};
    if (kind == "array")  return {kdi_array_type{decode_inner("elem")}};
    if (kind == "sized_array") {
        kdi_sized_array_type t;
        t.elem = decode_inner("elem");
        t.size = opt_uint(item, "size", 0);
        return {t};
    }
    if (kind == "callable") {
        kdi_callable_type t;
        t.addresser = callable_addresser_from_string(opt_string(item, "addresser"));
        auto* rp = map_get(item, "ret");
        t.ret = rp ? std::make_shared<kdi_type>(decode_type(rp, path + ".ret"))
                   : std::make_shared<kdi_type>(kdi_type::make_void());
        auto decode_list = [&](const char* key,
                               std::vector<std::shared_ptr<kdi_type>>& out) {
            auto* arr = map_get(item, key);
            if (!arr || !cbor_isa_array(arr)) return;
            size_t n = cbor_array_size(arr);
            for (size_t i = 0; i < n; ++i) {
                out.push_back(std::make_shared<kdi_type>(
                    decode_type(cbor_array_get(arr, i),
                                path + "." + key + "[" + std::to_string(i) + "]")));
            }
        };
        decode_list("params", t.params);
        decode_list("throws", t.throws);
        t.member_of = opt_string(item, "member_of");
        return {t};
    }
    if (kind == "aggregate") {
        return {kdi_aggregate_ref{req_string(item, "fq_name", path)}};
    }
    if (kind == "enum") {
        return {kdi_enum_ref{req_string(item, "fq_name", path)}};
    }
    if (kind == "alias") {
        return {kdi_alias_ref{req_string(item, "fq_name", path)}};
    }
    if (kind == "template_param") {
        return {kdi_template_param_ref{req_string(item, "name", path)}};
    }
    if (kind == "erased_param") {
        return {kdi_erased_param_type{}};
    }
    if (kind == "generic_ref") {
        kdi_generic_ref_type t;
        t.name = req_string(item, "name", path);
        auto* aa = map_get(item, "args");
        if (aa && cbor_isa_array(aa)) {
            size_t n = cbor_array_size(aa);
            for (size_t i = 0; i < n; ++i) {
                t.args.push_back(std::make_shared<kdi_type>(
                    decode_type(cbor_array_get(aa, i),
                                path + ".args[" + std::to_string(i) + "]")));
            }
        }
        return {t};
    }
    throw kdi_parse_error("unknown type kind '" + kind + "' at " + path);
}

// ─────────────────────────────────────────────────────────────────────────────
// Param
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_param(const kdi_param& p) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name", cbor_str(p.name));
    map_push(m, "type", encode_type(p.type));
    if (p.is_varargs) map_push(m, "is_varargs", cbor_build_bool(true));
    if (p.is_ffi_cstring) map_push(m, "is_ffi_cstring", cbor_bool(true));
    if (p.default_source) map_push(m, "default_source", cbor_str(*p.default_source));
    return m;
}

kdi_param decode_param(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_isa_map(item)) throw kdi_parse_error("expected param map at " + path);
    kdi_param p;
    p.name = req_string(item, "name", path);
    auto* tp = map_get(item, "type");
    if (!tp) throw kdi_parse_error("missing 'type' at " + path);
    p.type = decode_type(tp, path + ".type");
    p.is_varargs = opt_bool(item, "is_varargs", false);
    p.is_ffi_cstring = opt_strict_bool(item, "is_ffi_cstring", path);
    if (auto* source = map_get(item, "default_source"))
        p.default_source = read_string(source, path + ".default_source");
    return p;
}

cbor_item_t* encode_params(const std::vector<kdi_param>& params) {
    cbor_item_t* a = cbor_new_indefinite_array();
    for (auto& p : params) cbor_array_push(a, cbor_move(encode_param(p)));
    return a;
}

std::vector<kdi_param> decode_params(cbor_item_t* map, const std::string& key,
                                     const std::string& path) {
    std::vector<kdi_param> result;
    auto* a = map_get(map, key);
    if (!a || !cbor_isa_array(a)) return result;
    size_t n = cbor_array_size(a);
    for (size_t i = 0; i < n; ++i) {
        result.push_back(decode_param(cbor_array_get(a, i),
                                      path + "." + key + "[" + std::to_string(i) + "]"));
    }
    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
// Variable / Function / Method
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_variable(const kdi_variable& v) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name",         cbor_str(v.name));
    map_push(m, "fq_name",      cbor_str(v.fq_name));
    map_push(m, "visibility",   encode_visibility(v.visibility));
    map_push(m, "type",         encode_type(v.type));
    if (v.is_const) map_push(m, "is_const", cbor_bool(true));
    if (v.is_thread_local) map_push(m, "is_thread_local", cbor_bool(true));
    map_push(m, "mangled_name", cbor_str(v.mangled_name));
    if (v.doc) map_push(m, "doc", encode_doc_block(*v.doc));
    return m;
}

kdi_variable decode_variable(cbor_item_t* item, const std::string& path) {
    kdi_variable v;
    v.name            = req_string(item, "name", path);
    v.fq_name         = req_string(item, "fq_name", path);
    v.visibility      = decode_visibility(item, "visibility", path);
    auto* tp = map_get(item, "type");
    if (!tp) throw kdi_parse_error("missing 'type' at " + path);
    v.type            = decode_type(tp, path + ".type");
    v.is_const        = opt_bool(item, "is_const");
    v.is_thread_local = opt_bool(item, "is_thread_local");
    v.mangled_name    = req_string(item, "mangled_name", path);
    if (auto* doc = map_get(item, "doc")) v.doc = decode_doc_block(doc, path + ".doc");
    return v;
}

cbor_item_t* encode_redirect_target(const kdi_redirect_target& target) {
    auto* map = cbor_new_indefinite_map();
    map_push(map, "symbol", cbor_str(target.symbol));
    map_push(map, "is_member", cbor_bool(target.is_member));
    if (target.receiver_type) map_push(map, "receiver_type", encode_type(*target.receiver_type));
    return map;
}

kdi_redirect_target decode_redirect_target(cbor_item_t* item, const std::string& path) {
    kdi_redirect_target target;
    target.symbol = req_string(item, "symbol", path);
    target.is_member = read_bool(map_get(item, "is_member"), path + ".is_member");
    if (auto* receiver = map_get(item, "receiver_type"))
        target.receiver_type = decode_type(receiver, path + ".receiver_type");
    return target;
}

cbor_item_t* encode_function(const kdi_function& f) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name",         cbor_str(f.name));
    map_push(m, "fq_name",      cbor_str(f.fq_name));
    map_push(m, "visibility",   encode_visibility(f.visibility));
    if (f.is_static)   map_push(m, "is_static",   cbor_bool(true));
    if (f.is_operator) map_push(m, "is_operator",  cbor_bool(true));
    map_push(m, "is_extern", cbor_bool(f.is_extern));
    map_push(m, "return_type",  encode_type(f.return_type));
    map_push(m, "params",       encode_params(f.params));
    map_push(m, "mangled_name", cbor_str(f.mangled_name));
    map_push(m, "llvm_def",     cbor_str(f.llvm_def));
    if (f.template_origin)
        map_push(m, "template_origin", encode_template_origin(*f.template_origin));
    if (!f.throws_spec.empty()) {
        cbor_item_t* ts = cbor_new_indefinite_array();
        for (auto& t : f.throws_spec) cbor_array_push(ts, cbor_move(encode_type(t)));
        map_push(m, "throws_spec", ts);
    }
    if (f.doc) map_push(m, "doc", encode_doc_function(*f.doc));
    if (f.redirect_target) map_push(m, "redirect_target", encode_redirect_target(*f.redirect_target));
    return m;
}

kdi_function decode_function(cbor_item_t* item, const std::string& path) {
    kdi_function f;
    f.name         = req_string(item, "name", path);
    f.fq_name      = req_string(item, "fq_name", path);
    f.visibility   = decode_visibility(item, "visibility", path);
    f.is_static    = opt_bool(item, "is_static");
    f.is_operator  = opt_bool(item, "is_operator");
    f.is_extern    = opt_strict_bool(item, "is_extern", path);
    auto* rt = map_get(item, "return_type");
    if (!rt) throw kdi_parse_error("missing 'return_type' at " + path);
    f.return_type  = decode_type(rt, path + ".return_type");
    f.params       = decode_params(item, "params", path);
    f.mangled_name = req_string(item, "mangled_name", path);
    f.llvm_def     = req_string(item, "llvm_def", path);
    if (auto* to = map_get(item, "template_origin"))
        f.template_origin = decode_template_origin(to, path + ".template_origin");
    if (auto* ts = map_get(item, "throws_spec")) {
        size_t n = cbor_array_size(ts);
        for (size_t i = 0; i < n; ++i)
            f.throws_spec.push_back(decode_type(cbor_array_get(ts, i), path + ".throws_spec[" + std::to_string(i) + "]"));
    }
    if (auto* doc = map_get(item, "doc")) f.doc = decode_doc_function(doc, path + ".doc");
    if (auto* target = map_get(item, "redirect_target"))
        f.redirect_target = decode_redirect_target(target, path + ".redirect_target");
    return f;
}

cbor_item_t* encode_method(const kdi_method& m) {
    cbor_item_t* map = cbor_new_indefinite_map();
    map_push(map, "name",         cbor_str(m.name));
    map_push(map, "fq_name",      cbor_str(m.fq_name));
    map_push(map, "visibility",   encode_visibility(m.visibility));
    if (m.is_static)       map_push(map, "is_static",        cbor_bool(true));
    if (m.is_const_member) map_push(map, "is_const_member",  cbor_bool(true));
    if (m.is_virtual)      map_push(map, "is_virtual",       cbor_bool(true));
    if (m.is_abstract)     map_push(map, "is_abstract",      cbor_bool(true));
    if (m.is_final)        map_push(map, "is_final",         cbor_bool(true));
    if (m.is_operator)     map_push(map, "is_operator",      cbor_bool(true));
    if (m.is_deleted)      map_push(map, "is_deleted",       cbor_bool(true));
    if (m.is_private)      map_push(map, "is_private",       cbor_bool(true));
    map_push(map, "is_extern", cbor_bool(m.is_extern));
    if (m.vtable_slot >= 0) map_push(map, "vtable_slot",     cbor_build_uint32(static_cast<uint32_t>(m.vtable_slot)));
    map_push(map, "return_type",  encode_type(m.return_type));
    map_push(map, "params",       encode_params(m.params));
    map_push(map, "mangled_name", cbor_str(m.mangled_name));
    map_push(map, "llvm_def",     cbor_str(m.llvm_def));
    if (m.template_origin)
        map_push(map, "template_origin", encode_template_origin(*m.template_origin));
    if (!m.throws_spec.empty()) {
        cbor_item_t* ts = cbor_new_indefinite_array();
        for (auto& t : m.throws_spec) cbor_array_push(ts, cbor_move(encode_type(t)));
        map_push(map, "throws_spec", ts);
    }
    if (m.doc) map_push(map, "doc", encode_doc_function(*m.doc));
    if (m.redirect_target) map_push(map, "redirect_target", encode_redirect_target(*m.redirect_target));
    return map;
}

kdi_method decode_method(cbor_item_t* item, const std::string& path) {
    kdi_method m;
    m.name           = req_string(item, "name", path);
    m.fq_name        = req_string(item, "fq_name", path);
    m.visibility     = decode_visibility(item, "visibility", path);
    m.is_static      = opt_bool(item, "is_static");
    m.is_const_member= opt_bool(item, "is_const_member");
    m.is_virtual     = opt_bool(item, "is_virtual");
    m.is_abstract    = opt_bool(item, "is_abstract");
    m.is_final       = opt_bool(item, "is_final");
    m.is_operator    = opt_bool(item, "is_operator");
    m.is_deleted     = opt_strict_bool(item, "is_deleted", path);
    m.is_private     = opt_strict_bool(item, "is_private", path);
    m.is_extern      = opt_strict_bool(item, "is_extern", path);
    m.vtable_slot    = opt_int32(item, "vtable_slot", -1);
    auto* rt = map_get(item, "return_type");
    if (!rt) throw kdi_parse_error("missing 'return_type' at " + path);
    m.return_type    = decode_type(rt, path + ".return_type");
    m.params         = decode_params(item, "params", path);
    m.mangled_name   = req_string(item, "mangled_name", path);
    m.llvm_def       = req_string(item, "llvm_def", path);
    if (auto* to = map_get(item, "template_origin"))
        m.template_origin = decode_template_origin(to, path + ".template_origin");
    if (auto* ts = map_get(item, "throws_spec")) {
        size_t n = cbor_array_size(ts);
        for (size_t i = 0; i < n; ++i)
            m.throws_spec.push_back(decode_type(cbor_array_get(ts, i), path + ".throws_spec[" + std::to_string(i) + "]"));
    }
    if (auto* doc = map_get(item, "doc")) m.doc = decode_doc_function(doc, path + ".doc");
    if (auto* target = map_get(item, "redirect_target"))
        m.redirect_target = decode_redirect_target(target, path + ".redirect_target");
    return m;
}

cbor_item_t* encode_constructor(const kdi_constructor& c) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "visibility",   encode_visibility(c.visibility));
    if (c.is_copy_constructor) map_push(m, "is_copy_constructor", cbor_bool(true));
    if (c.is_defaulted)        map_push(m, "is_defaulted",        cbor_bool(true));
    if (c.is_deleted)          map_push(m, "is_deleted",          cbor_bool(true));
    if (c.is_private)          map_push(m, "is_private",          cbor_bool(true));
    if (c.is_member_template_instance) map_push(m, "is_member_template_instance", cbor_bool(true));
    map_push(m, "params",          encode_params(c.params));
    map_push(m, "mangled_name",    cbor_str(c.mangled_name));
    map_push(m, "mangled_name_c2", cbor_str(c.mangled_name_c2));
    map_push(m, "llvm_def",        cbor_str(c.llvm_def));
    if (c.throws_spec) {
        cbor_item_t* ts = cbor_new_indefinite_array();
        for (const auto& t : *c.throws_spec) cbor_array_push(ts, cbor_move(encode_type(t)));
        map_push(m, "throws_spec", ts);
    }
    if (c.doc) map_push(m, "doc", encode_doc_function(*c.doc));
    return m;
}

kdi_constructor decode_constructor(cbor_item_t* item, const std::string& path) {
    kdi_constructor c;
    c.visibility         = decode_visibility(item, "visibility", path);
    c.is_copy_constructor= opt_bool(item, "is_copy_constructor");
    c.is_defaulted       = opt_bool(item, "is_defaulted");
    c.is_deleted         = opt_strict_bool(item, "is_deleted", path);
    c.is_private         = opt_strict_bool(item, "is_private", path);
    c.is_member_template_instance = opt_strict_bool(item, "is_member_template_instance", path);
    c.params             = decode_params(item, "params", path);
    c.mangled_name       = req_string(item, "mangled_name", path);
    c.mangled_name_c2    = opt_string(item, "mangled_name_c2");
    c.llvm_def           = req_string(item, "llvm_def", path);
    if (auto* ts = map_get(item, "throws_spec")) {
        if (!cbor_isa_array(ts))
            throw kdi_parse_error("constructor throws_spec must be an array at " + path);
        c.throws_spec.emplace();
        size_t n = cbor_array_size(ts);
        for (size_t i = 0; i < n; ++i)
            c.throws_spec->push_back(decode_type(cbor_array_get(ts, i), path + ".throws_spec[" + std::to_string(i) + "]"));
    }
    if (auto* doc = map_get(item, "doc")) c.doc = decode_doc_function(doc, path + ".doc");
    return c;
}

cbor_item_t* encode_destructor(const kdi_destructor& d) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "visibility",   encode_visibility(d.visibility));
    if (d.is_virtual)            map_push(m, "is_virtual",            cbor_bool(true));
    if (d.is_compiler_generated) map_push(m, "is_compiler_generated", cbor_bool(true));
    if (d.vtable_slot >= 0) map_push(m, "vtable_slot", cbor_build_uint32(static_cast<uint32_t>(d.vtable_slot)));
    map_push(m, "mangled_name",    cbor_str(d.mangled_name));
    map_push(m, "mangled_name_d2", cbor_str(d.mangled_name_d2));
    map_push(m, "llvm_def",        cbor_str(d.llvm_def));
    if (d.doc) map_push(m, "doc", encode_doc_function(*d.doc));
    return m;
}

kdi_destructor decode_destructor(cbor_item_t* item, const std::string& path) {
    kdi_destructor d;
    d.visibility            = decode_visibility(item, "visibility", path);
    d.is_virtual            = opt_bool(item, "is_virtual");
    d.is_compiler_generated = opt_bool(item, "is_compiler_generated");
    d.vtable_slot           = opt_int32(item, "vtable_slot", -1);
    d.mangled_name          = req_string(item, "mangled_name", path);
    d.mangled_name_d2       = opt_string(item, "mangled_name_d2");
    d.llvm_def              = req_string(item, "llvm_def", path);
    if (auto* doc = map_get(item, "doc")) d.doc = decode_doc_function(doc, path + ".doc");
    return d;
}

// ─────────────────────────────────────────────────────────────────────────────
// Layout fields
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_layout_field(const kdi_layout_field& f) {
    cbor_item_t* m = cbor_new_indefinite_map();
    std::visit([&](const auto& v) {
        using T = std::decay_t<decltype(v)>;
        map_push(m, "llvm_field_index", cbor_build_uint32(v.llvm_field_index));
        if constexpr (std::is_same_v<T, kdi_layout_member>) {
            map_push(m, "kind",         cbor_str("member"));
            map_push(m, "name",         cbor_str(v.name));
            map_push(m, "fq_name",      cbor_str(v.fq_name));
            map_push(m, "visibility",   encode_visibility(v.visibility));
            map_push(m, "type",         encode_type(v.type));
            if (v.is_const) map_push(m, "is_const", cbor_bool(true));
            map_push(m, "mangled_name", cbor_str(v.mangled_name));
        } else if constexpr (std::is_same_v<T, kdi_layout_vptr>) {
            map_push(m, "kind",          cbor_str("vptr"));
            map_push(m, "vtable_symbol", cbor_str(v.vtable_symbol));
        } else if constexpr (std::is_same_v<T, kdi_layout_vptr_secondary>) {
            map_push(m, "kind",          cbor_str("vptr_secondary"));
            map_push(m, "base_fq_name",  cbor_str(v.base_fq_name));
            map_push(m, "vtable_symbol", cbor_str(v.vtable_symbol));
        } else if constexpr (std::is_same_v<T, kdi_layout_base_subobject>) {
            map_push(m, "kind",         cbor_str("base_subobject"));
            map_push(m, "base_fq_name", cbor_str(v.base_fq_name));
        } else if constexpr (std::is_same_v<T, kdi_layout_vbptr>) {
            map_push(m, "kind",          cbor_str("vbptr"));
            map_push(m, "vbase_fq_name", cbor_str(v.vbase_fq_name));
        } else if constexpr (std::is_same_v<T, kdi_layout_vbase_subobject>) {
            map_push(m, "kind",          cbor_str("vbase_subobject"));
            map_push(m, "vbase_fq_name", cbor_str(v.vbase_fq_name));
        } else if constexpr (std::is_same_v<T, kdi_layout_parent_ref>) {
            map_push(m, "kind",            cbor_str("parent_ref"));
            map_push(m, "parent_fq_name",  cbor_str(v.parent_fq_name));
        } else if constexpr (std::is_same_v<T, kdi_layout_opaque_block>) {
            map_push(m, "kind",        cbor_str("opaque_block"));
            map_push(m, "field_count", cbor_build_uint32(v.field_count));
            map_push(m, "size_bits",   cbor_build_uint64(v.size_bits));
        }
    }, f);
    return m;
}

kdi_layout_field decode_layout_field(cbor_item_t* item, const std::string& path) {
    if (!item || !cbor_isa_map(item)) throw kdi_parse_error("expected layout field map at " + path);
    std::string kind = req_string(item, "kind", path);
    uint32_t idx = static_cast<uint32_t>(opt_uint(item, "llvm_field_index", 0));

    if (kind == "member") {
        kdi_layout_member f;
        f.llvm_field_index = idx;
        f.name         = req_string(item, "name", path);
        f.fq_name      = req_string(item, "fq_name", path);
        f.visibility   = decode_visibility(item, "visibility", path);
        auto* tp = map_get(item, "type");
        if (!tp) throw kdi_parse_error("missing 'type' at " + path);
        f.type         = decode_type(tp, path + ".type");
        f.is_const     = opt_bool(item, "is_const");
        f.mangled_name = opt_string(item, "mangled_name");
        return f;
    }
    if (kind == "vptr") {
        kdi_layout_vptr f;
        f.llvm_field_index = idx;
        f.vtable_symbol    = req_string(item, "vtable_symbol", path);
        return f;
    }
    if (kind == "vptr_secondary") {
        kdi_layout_vptr_secondary f;
        f.llvm_field_index = idx;
        f.base_fq_name     = req_string(item, "base_fq_name", path);
        f.vtable_symbol    = req_string(item, "vtable_symbol", path);
        return f;
    }
    if (kind == "base_subobject") {
        kdi_layout_base_subobject f;
        f.llvm_field_index = idx;
        f.base_fq_name     = req_string(item, "base_fq_name", path);
        return f;
    }
    if (kind == "vbptr") {
        kdi_layout_vbptr f;
        f.llvm_field_index = idx;
        f.vbase_fq_name    = req_string(item, "vbase_fq_name", path);
        return f;
    }
    if (kind == "vbase_subobject") {
        kdi_layout_vbase_subobject f;
        f.llvm_field_index = idx;
        f.vbase_fq_name    = req_string(item, "vbase_fq_name", path);
        return f;
    }
    if (kind == "parent_ref") {
        kdi_layout_parent_ref f;
        f.llvm_field_index = idx;
        f.parent_fq_name   = req_string(item, "parent_fq_name", path);
        return f;
    }
    if (kind == "opaque_block") {
        kdi_layout_opaque_block f;
        f.llvm_field_index = idx;
        f.field_count      = static_cast<uint32_t>(opt_uint(item, "field_count", 0));
        f.size_bits        = opt_uint(item, "size_bits", 0);
        return f;
    }
    throw kdi_parse_error("unknown layout field kind '" + kind + "' at " + path);
}

// ─────────────────────────────────────────────────────────────────────────────
// Vtable
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_vtable(const kdi_vtable& vt) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "vtable_symbol", cbor_str(vt.vtable_symbol));
    map_push(m, "rtti_symbol",   cbor_str(vt.rtti_symbol));
    map_push(m, "llvm_def",      cbor_str(vt.llvm_def));

    cbor_item_t* slots = cbor_new_indefinite_array();
    for (auto& s : vt.slots) {
        cbor_item_t* sm = cbor_new_indefinite_map();
        map_push(sm, "slot_index",       cbor_build_uint32(s.slot_index));
        map_push(sm, "introducing_func", cbor_str(s.introducing_func));
        map_push(sm, "override_symbol",  cbor_str(s.override_symbol));
        if (s.is_abstract) map_push(sm, "is_abstract", cbor_bool(true));
        cbor_array_push(slots, cbor_move(sm));
    }
    map_push(m, "slots", slots);

    cbor_item_t* secs = cbor_new_indefinite_array();
    for (auto& sec : vt.secondary) {
        cbor_item_t* sm = cbor_new_indefinite_map();
        map_push(sm, "base_fq_name",   cbor_str(sec.base_fq_name));
        map_push(sm, "base_offset",    cbor_build_uint64(sec.base_offset));
        map_push(sm, "vtable_symbol",  cbor_str(sec.vtable_symbol));
        cbor_item_t* thunks = cbor_new_indefinite_array();
        for (auto& t : sec.thunks) {
            cbor_item_t* tm = cbor_new_indefinite_map();
            map_push(tm, "slot_index",       cbor_build_uint32(t.slot_index));
            map_push(tm, "real_func_symbol", cbor_str(t.real_func_symbol));
            map_push(tm, "this_adjustment",  cbor_int32(t.this_adjustment));
            if (t.needs_thunk) map_push(tm, "needs_thunk", cbor_bool(true));
            cbor_array_push(thunks, cbor_move(tm));
        }
        map_push(sm, "thunks", thunks);
        cbor_array_push(secs, cbor_move(sm));
    }
    map_push(m, "secondary", secs);
    return m;
}

kdi_vtable decode_vtable(cbor_item_t* item, const std::string& path) {
    kdi_vtable vt;
    vt.vtable_symbol = req_string(item, "vtable_symbol", path);
    vt.rtti_symbol   = req_string(item, "rtti_symbol", path);
    vt.llvm_def      = req_string(item, "llvm_def", path);

    auto* sa = map_get(item, "slots");
    if (sa && cbor_isa_array(sa)) {
        size_t n = cbor_array_size(sa);
        for (size_t i = 0; i < n; ++i) {
            auto* si = cbor_array_get(sa, i);
            auto sp = path + ".slots[" + std::to_string(i) + "]";
            kdi_vtable_slot s;
            s.slot_index       = static_cast<uint32_t>(opt_uint(si, "slot_index", i));
            s.introducing_func = req_string(si, "introducing_func", sp);
            s.override_symbol  = opt_string(si, "override_symbol");
            s.is_abstract      = opt_bool(si, "is_abstract");
            vt.slots.push_back(s);
        }
    }

    auto* sea = map_get(item, "secondary");
    if (sea && cbor_isa_array(sea)) {
        size_t n = cbor_array_size(sea);
        for (size_t i = 0; i < n; ++i) {
            auto* sei = cbor_array_get(sea, i);
            auto sep = path + ".secondary[" + std::to_string(i) + "]";
            kdi_secondary_vtable sec;
            sec.base_fq_name  = req_string(sei, "base_fq_name", sep);
            sec.base_offset   = opt_uint(sei, "base_offset", 0);
            sec.vtable_symbol = opt_string(sei, "vtable_symbol");
            auto* ta = map_get(sei, "thunks");
            if (ta && cbor_isa_array(ta)) {
                size_t tn = cbor_array_size(ta);
                for (size_t j = 0; j < tn; ++j) {
                    auto* ti = cbor_array_get(ta, j);
                    kdi_thunk t;
                    t.slot_index      = static_cast<uint32_t>(opt_uint(ti, "slot_index", j));
                    t.real_func_symbol= opt_string(ti, "real_func_symbol");
                    t.this_adjustment = opt_int32(ti, "this_adjustment", 0);
                    t.needs_thunk     = opt_bool(ti, "needs_thunk");
                    sec.thunks.push_back(t);
                }
            }
            vt.secondary.push_back(sec);
        }
    }
    return vt;
}

// ─────────────────────────────────────────────────────────────────────────────
// Base
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_base(const kdi_base& b) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "fq_name",          cbor_str(b.fq_name));
    map_push(m, "visibility",       encode_visibility(b.visibility));
    if (b.is_virtual) map_push(m, "is_virtual", cbor_bool(true));
    map_push(m, "base_field_index", cbor_int32(b.base_field_index));
    map_push(m, "byte_offset",      cbor_build_uint64(b.byte_offset));
    return m;
}

kdi_base decode_base(cbor_item_t* item, const std::string& path) {
    kdi_base b;
    b.fq_name          = req_string(item, "fq_name", path);
    b.visibility       = decode_visibility(item, "visibility", path);
    b.is_virtual       = opt_bool(item, "is_virtual");
    b.base_field_index = opt_int32(item, "base_field_index", -1);
    b.byte_offset      = opt_uint(item, "byte_offset", 0);
    return b;
}

// ─────────────────────────────────────────────────────────────────────────────
// Aggregate
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_aggregate(const kdi_aggregate& agg);
kdi_aggregate decode_aggregate(cbor_item_t* item, const std::string& path);
static cbor_item_t* encode_annotation(const kdi_annotation& annotation);
static kdi_annotation decode_annotation(cbor_item_t* item);
cbor_item_t* encode_union(const kdi_union& u);
kdi_union decode_union(cbor_item_t* item, const std::string& path);
cbor_item_t* encode_alias(const kdi_alias& a);
cbor_item_t* encode_template_param(const kdi_template_param& p);
kdi_template_param decode_template_param(cbor_item_t* item, const std::string& path);
kdi_alias decode_alias(cbor_item_t* item, const std::string& path);

static const char* copy_policy_to_str(kdi_copy_policy p) {
    switch (p) {
        case kdi_copy_policy::bytewise:    return "bytewise";
        case kdi_copy_policy::constructor: return "constructor";
        default:                           return "none";
    }
}

static kdi_copy_policy decode_copy_policy(cbor_item_t* item, const std::string& path) {
    const std::string s = read_string(item, path);
    if (s == "bytewise")    return kdi_copy_policy::bytewise;
    if (s == "constructor") return kdi_copy_policy::constructor;
    if (s == "none")        return kdi_copy_policy::none;
    throw kdi_parse_error("unknown copy_policy '" + s + "' at " + path);
}

static const char* zero_state_kind_to_str(kdi_zero_state_kind k) {
    switch (k) {
        case kdi_zero_state_kind::trivial:    return "trivial";
        case kdi_zero_state_kind::destructor: return "destructor";
        default:                              return "unsupported";
    }
}

static kdi_zero_state_kind decode_zero_state_kind(cbor_item_t* item, const std::string& path) {
    const std::string s = read_string(item, path);
    if (s == "trivial")     return kdi_zero_state_kind::trivial;
    if (s == "destructor")  return kdi_zero_state_kind::destructor;
    if (s == "unsupported") return kdi_zero_state_kind::unsupported;
    throw kdi_parse_error("unknown zero_state_kind '" + s + "' at " + path);
}

cbor_item_t* encode_aggregate(const kdi_aggregate& agg) {
    cbor_item_t* m = cbor_new_indefinite_map();

    // kind
    const char* kind_str = "struct";
    if (agg.kind == kdi_aggregate_kind::class_)     kind_str = "class";
    if (agg.kind == kdi_aggregate_kind::interface_) kind_str = "interface";
    if (agg.kind == kdi_aggregate_kind::annotation_) kind_str = "annotation";
    map_push(m, "kind",         cbor_str(kind_str));
    map_push(m, "name",         cbor_str(agg.name));
    map_push(m, "fq_name",      cbor_str(agg.fq_name));
    map_push(m, "mangled_name", cbor_str(agg.mangled_name));
    map_push(m, "visibility",   encode_visibility(agg.visibility));
    if (agg.is_abstract)    map_push(m, "is_abstract",     cbor_bool(true));
    if (agg.is_final)       map_push(m, "is_final",        cbor_bool(true));
    if (agg.is_const_struct)map_push(m, "is_const_struct", cbor_bool(true));
    if (agg.is_static_nested) map_push(m, "is_static_nested", cbor_bool(true));
    if (!agg.enclosing_fq_name.empty())
        map_push(m, "enclosing_fq_name", cbor_str(agg.enclosing_fq_name));
    if (!agg.annotations.empty()) {
        cbor_item_t* annotations = cbor_new_indefinite_array();
        for (const auto& annotation : agg.annotations)
            cbor_array_push(annotations, cbor_move(encode_annotation(annotation)));
        map_push(m, "annotations", annotations);
    }

    // bases
    cbor_item_t* bases = cbor_new_indefinite_array();
    for (auto& b : agg.bases) cbor_array_push(bases, cbor_move(encode_base(b)));
    map_push(m, "bases", bases);
    if (agg.bases_complete) map_push(m, "bases_complete", cbor_bool(true));
    if (agg.has_resource_ownership)
        map_push(m, "has_resource_ownership", cbor_bool(*agg.has_resource_ownership));
    if (agg.copy_policy)
        map_push(m, "copy_policy", cbor_str(copy_policy_to_str(*agg.copy_policy)));
    if (agg.zero_state_kind)
        map_push(m, "zero_state_kind", cbor_str(zero_state_kind_to_str(*agg.zero_state_kind)));

    // layout
    cbor_item_t* layout = cbor_new_indefinite_array();
    for (auto& f : agg.layout) cbor_array_push(layout, cbor_move(encode_layout_field(f)));
    map_push(m, "layout", layout);

    // constructors
    cbor_item_t* ctors = cbor_new_indefinite_array();
    for (auto& c : agg.constructors) cbor_array_push(ctors, cbor_move(encode_constructor(c)));
    map_push(m, "constructors", ctors);

    // destructor
    if (agg.destructor) map_push(m, "destructor", encode_destructor(*agg.destructor));

    // methods
    cbor_item_t* methods = cbor_new_indefinite_array();
    for (auto& mth : agg.methods) cbor_array_push(methods, cbor_move(encode_method(mth)));
    map_push(m, "methods", methods);

    // static_vars
    cbor_item_t* svars = cbor_new_indefinite_array();
    for (auto& v : agg.static_vars) cbor_array_push(svars, cbor_move(encode_variable(v)));
    map_push(m, "static_vars", svars);

    // vtable
    if (agg.vtable) map_push(m, "vtable", encode_vtable(*agg.vtable));

    // nested
    cbor_item_t* nested = cbor_new_indefinite_array();
    for (auto& n : agg.nested) cbor_array_push(nested, cbor_move(encode_aggregate(n)));
    map_push(m, "nested", nested);

    // aliases
    if (!agg.aliases.empty()) {
        cbor_item_t* als = cbor_new_indefinite_array();
        for (auto& al : agg.aliases) cbor_array_push(als, cbor_move(encode_alias(al)));
        map_push(m, "aliases", als);
    }
    // nested_unions
    if (!agg.nested_unions.empty()) {
        cbor_item_t* nested_uns = cbor_new_indefinite_array();
        for (auto& u : agg.nested_unions) cbor_array_push(nested_uns, cbor_move(encode_union(u)));
        map_push(m, "nested_unions", nested_uns);
    }

    // llvm_def
    map_push(m, "llvm_def", cbor_str(agg.llvm_def));

    // default_constructor_mangled_name
    if (!agg.default_constructor_mangled_name.empty())
        map_push(m, "default_constructor_mangled_name", cbor_str(agg.default_constructor_mangled_name));

    // template_origin
    if (agg.template_origin)
        map_push(m, "template_origin", encode_template_origin(*agg.template_origin));
    if (agg.doc)
        map_push(m, "doc", encode_doc_block(*agg.doc));

    return m;
}

kdi_aggregate decode_aggregate(cbor_item_t* item, const std::string& path) {
    kdi_aggregate agg;
    std::string kind_str = opt_string(item, "kind");
    if (kind_str == "class")     agg.kind = kdi_aggregate_kind::class_;
    else if (kind_str == "interface") agg.kind = kdi_aggregate_kind::interface_;
    else if (kind_str == "annotation") agg.kind = kdi_aggregate_kind::annotation_;
    else                         agg.kind = kdi_aggregate_kind::struct_;

    agg.name         = req_string(item, "name", path);
    agg.fq_name      = req_string(item, "fq_name", path);
    agg.mangled_name = opt_string(item, "mangled_name");
    agg.visibility   = decode_visibility(item, "visibility", path);
    agg.is_abstract  = opt_bool(item, "is_abstract");
    agg.is_final     = opt_bool(item, "is_final");
    agg.is_const_struct = opt_bool(item, "is_const_struct");
    agg.is_static_nested = opt_bool(item, "is_static_nested");
    agg.enclosing_fq_name = opt_string(item, "enclosing_fq_name");
    if (auto* annotations = map_get(item, "annotations");
        annotations && cbor_isa_array(annotations)) {
        for (size_t i = 0; i < cbor_array_size(annotations); ++i)
            agg.annotations.push_back(decode_annotation(cbor_array_get(annotations, i)));
    }

    auto* ba = map_get(item, "bases");
    if (ba && cbor_isa_array(ba)) {
        size_t n = cbor_array_size(ba);
        for (size_t i = 0; i < n; ++i)
            agg.bases.push_back(decode_base(cbor_array_get(ba, i),
                                            path + ".bases[" + std::to_string(i) + "]"));
    }
    agg.bases_complete = opt_bool(item, "bases_complete");
    if (auto* v = map_get(item, "has_resource_ownership"))
        agg.has_resource_ownership = read_bool(v, path + ".has_resource_ownership");
    if (auto* v = map_get(item, "copy_policy"))
        agg.copy_policy = decode_copy_policy(v, path + ".copy_policy");
    if (auto* v = map_get(item, "zero_state_kind"))
        agg.zero_state_kind = decode_zero_state_kind(v, path + ".zero_state_kind");
    auto* la = map_get(item, "layout");
    if (la && cbor_isa_array(la)) {
        size_t n = cbor_array_size(la);
        for (size_t i = 0; i < n; ++i)
            agg.layout.push_back(decode_layout_field(cbor_array_get(la, i),
                                                      path + ".layout[" + std::to_string(i) + "]"));
    }
    auto* ca = map_get(item, "constructors");
    if (ca && cbor_isa_array(ca)) {
        size_t n = cbor_array_size(ca);
        for (size_t i = 0; i < n; ++i)
            agg.constructors.push_back(decode_constructor(cbor_array_get(ca, i),
                                                           path + ".constructors[" + std::to_string(i) + "]"));
    }
    auto* di = map_get(item, "destructor");
    if (di) agg.destructor = decode_destructor(di, path + ".destructor");

    auto* ma = map_get(item, "methods");
    if (ma && cbor_isa_array(ma)) {
        size_t n = cbor_array_size(ma);
        for (size_t i = 0; i < n; ++i)
            agg.methods.push_back(decode_method(cbor_array_get(ma, i),
                                                path + ".methods[" + std::to_string(i) + "]"));
    }
    auto* sva = map_get(item, "static_vars");
    if (sva && cbor_isa_array(sva)) {
        size_t n = cbor_array_size(sva);
        for (size_t i = 0; i < n; ++i)
            agg.static_vars.push_back(decode_variable(cbor_array_get(sva, i),
                                                       path + ".static_vars[" + std::to_string(i) + "]"));
    }
    auto* vti = map_get(item, "vtable");
    if (vti) agg.vtable = decode_vtable(vti, path + ".vtable");

    auto* na = map_get(item, "nested");
    if (na && cbor_isa_array(na)) {
        size_t n = cbor_array_size(na);
        for (size_t i = 0; i < n; ++i)
            agg.nested.push_back(decode_aggregate(cbor_array_get(na, i),
                                                  path + ".nested[" + std::to_string(i) + "]"));
    }
    if (auto* alz = map_get(item, "aliases"); alz && cbor_isa_array(alz)) {
        size_t n = cbor_array_size(alz);
        for (size_t i = 0; i < n; ++i)
            agg.aliases.push_back(decode_alias(cbor_array_get(alz, i),
                                               path + ".aliases[" + std::to_string(i) + "]"));
    }
    auto* nua = map_get(item, "nested_unions");
    if (nua && cbor_isa_array(nua)) {
        size_t n = cbor_array_size(nua);
        for (size_t i = 0; i < n; ++i)
            agg.nested_unions.push_back(decode_union(cbor_array_get(nua, i),
                                                     path + ".nested_unions[" + std::to_string(i) + "]"));
    }
    agg.llvm_def = req_string(item, "llvm_def", path);
    agg.default_constructor_mangled_name = opt_string(item, "default_constructor_mangled_name");
    if (auto* to = map_get(item, "template_origin"))
        agg.template_origin = decode_template_origin(to, path + ".template_origin");
    if (auto* doc = map_get(item, "doc"))
        agg.doc = decode_doc_block(doc, path + ".doc");
    return agg;
}

// ─────────────────────────────────────────────────────────────────────────────
// Enum
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_int64(int64_t v) {
    if (v >= 0) return cbor_build_uint64(static_cast<uint64_t>(v));
    return cbor_build_negint64(static_cast<uint64_t>(-(v + 1)));
}

int64_t read_int64(cbor_item_t* item, const std::string& path) {
    if (!item) throw kdi_parse_error("expected int at " + path);
    if (cbor_isa_uint(item))   return static_cast<int64_t>(cbor_get_uint64(item));
    if (cbor_isa_negint(item)) return -static_cast<int64_t>(cbor_get_uint64(item)) - 1;
    throw kdi_parse_error("expected int at " + path);
}

cbor_item_t* encode_alias(const kdi_alias& a) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name",       cbor_str(a.name));
    map_push(m, "fq_name",    cbor_str(a.fq_name));
    map_push(m, "visibility", encode_visibility(a.visibility));
    if (a.is_strong) map_push(m, "is_strong", cbor_bool(true));
    if (a.target_type.has_value())
        map_push(m, "target_type", encode_type(*a.target_type));
    if (a.target_fq_name.has_value())
        map_push(m, "target_fq_name", cbor_str(*a.target_fq_name));
    if (a.is_template) {
        map_push(m, "is_template", cbor_bool(true));
        if (!a.source.empty()) map_push(m, "source", cbor_str(a.source));
        if (!a.origin_module.empty()) map_push(m, "origin_module", cbor_str(a.origin_module));
        if (!a.params.empty()) {
            cbor_item_t* params = cbor_new_indefinite_array();
            for (auto& p : a.params) cbor_array_push(params, cbor_move(encode_template_param(p)));
            map_push(m, "params", params);
        }
    }
    if (a.doc) map_push(m, "doc", encode_doc_block(*a.doc));
    return m;
}

kdi_alias decode_alias(cbor_item_t* item, const std::string& path) {
    kdi_alias a;
    a.name       = req_string(item, "name", path);
    a.fq_name    = req_string(item, "fq_name", path);
    a.visibility = decode_visibility(item, "visibility", path);
    a.is_strong  = opt_bool(item, "is_strong");
    if (auto* tt = map_get(item, "target_type"))
        a.target_type = decode_type(tt, path + ".target_type");
    if (auto* tn = map_get(item, "target_fq_name"); tn && cbor_isa_string(tn))
        a.target_fq_name = read_string(tn, path + ".target_fq_name");
    a.is_template = opt_bool(item, "is_template");
    a.origin_module = opt_string(item, "origin_module");
    if (auto* sr = map_get(item, "source"); sr && cbor_isa_string(sr))
        a.source = read_string(sr, path + ".source");
    if (auto* pa = map_get(item, "params"); pa && cbor_isa_array(pa)) {
        for (std::size_t i = 0; i < cbor_array_size(pa); ++i)
            a.params.push_back(decode_template_param(cbor_array_get(pa, i),
                                                     path + ".params[" + std::to_string(i) + "]"));
    }
    if (auto* d = map_get(item, "doc")) a.doc = decode_doc_block(d, path + ".doc");
    return a;
}

cbor_item_t* encode_enum(const kdi_enum& e) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name",            cbor_str(e.name));
    map_push(m, "fq_name",         cbor_str(e.fq_name));
    map_push(m, "visibility",      encode_visibility(e.visibility));
    map_push(m, "underlying_type", encode_type(e.underlying_type));
    if (e.object_type.has_value())
        map_push(m, "object_type", encode_type(*e.object_type));
    if (e.object_table_symbol.has_value())
        map_push(m, "object_table_symbol", cbor_str(*e.object_table_symbol));
    if (e.object_table_kind.has_value())
        map_push(m, "object_table_kind", cbor_str(*e.object_table_kind));
    if (e.base_fq_name.has_value())
        map_push(m, "base_fq_name", cbor_str(*e.base_fq_name));
    cbor_item_t* entries = cbor_new_indefinite_array();
    for (auto& en : e.entries) {
        cbor_item_t* em = cbor_new_indefinite_map();
        map_push(em, "name",       cbor_str(en.name));
        map_push(em, "value",      encode_int64(en.value));
        if (en.is_default) map_push(em, "is_default", cbor_bool(true));
        if (!en.object_init_members.empty()) {
            cbor_item_t* members = cbor_new_indefinite_array();
            for (const auto& [member_name, member_value] : en.object_init_members) {
                cbor_item_t* mm = cbor_new_indefinite_map();
                map_push(mm, "name", cbor_str(member_name));
                map_push(mm, "value", encode_int64(member_value));
                cbor_array_push(members, cbor_move(mm));
            }
            map_push(em, "object_init_members", members);
        }
        cbor_array_push(entries, cbor_move(em));
    }
    map_push(m, "entries", entries);
    if (e.doc) map_push(m, "doc", encode_doc_block(*e.doc));
    return m;
}

kdi_enum decode_enum(cbor_item_t* item, const std::string& path) {
    kdi_enum e;
    e.name       = req_string(item, "name", path);
    e.fq_name    = req_string(item, "fq_name", path);
    e.visibility = decode_visibility(item, "visibility", path);
    auto* ut = map_get(item, "underlying_type");
    if (ut) e.underlying_type = decode_type(ut, path + ".underlying_type");
    if (auto* ot = map_get(item, "object_type"))
        e.object_type = decode_type(ot, path + ".object_type");
    if (auto* ots = map_get(item, "object_table_symbol"); ots && cbor_isa_string(ots))
        e.object_table_symbol = read_string(ots, path + ".object_table_symbol");
    if (auto* kind = map_get(item, "object_table_kind"))
        e.object_table_kind = read_string(kind, path + ".object_table_kind");
    auto* bn = map_get(item, "base_fq_name");
    if (bn && cbor_isa_string(bn))
        e.base_fq_name = read_string(bn, path + ".base_fq_name");
    auto* ea = map_get(item, "entries");
    if (ea && cbor_isa_array(ea)) {
        size_t n = cbor_array_size(ea);
        for (size_t i = 0; i < n; ++i) {
            auto* ei = cbor_array_get(ea, i);
            auto ep = path + ".entries[" + std::to_string(i) + "]";
            kdi_enum_entry en;
            en.name       = req_string(ei, "name", ep);
            en.value      = read_int64(map_get(ei, "value"), ep + ".value");
            en.is_default = opt_bool(ei, "is_default");
            if (auto* members = map_get(ei, "object_init_members"); members && cbor_isa_array(members)) {
                size_t mn = cbor_array_size(members);
                for (size_t mi = 0; mi < mn; ++mi) {
                    auto* mm = cbor_array_get(members, mi);
                    auto mp = ep + ".object_init_members[" + std::to_string(mi) + "]";
                    en.object_init_members.emplace_back(
                        req_string(mm, "name", mp),
                        read_int64(map_get(mm, "value"), mp + ".value"));
                }
            }
            e.entries.push_back(en);
        }
    }
    if (auto* doc = map_get(item, "doc")) {
        e.doc = decode_doc_block(doc, path + ".doc");
    }
    return e;
}

// ─────────────────────────────────────────────────────────────────────────────
// Template DTOs
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_template_param(const kdi_template_param& p) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "kind", cbor_str(p.kind));
    map_push(m, "name", cbor_str(p.name));
    if (p.constraint_type) map_push(m, "constraint_type", encode_type(*p.constraint_type));
    if (p.default_type)    map_push(m, "default_type", encode_type(*p.default_type));
    if (p.value_type)      map_push(m, "value_type", encode_type(*p.value_type));
    if (p.default_value)   map_push(m, "default_value", cbor_str(*p.default_value));
    return m;
}

kdi_template_param decode_template_param(cbor_item_t* item, const std::string& path) {
    kdi_template_param p;
    p.kind = req_string(item, "kind", path);
    p.name = req_string(item, "name", path);
    if (auto* ct = map_get(item, "constraint_type")) p.constraint_type = decode_type(ct, path + ".constraint_type");
    if (auto* dt = map_get(item, "default_type"))     p.default_type = decode_type(dt, path + ".default_type");
    if (auto* vt = map_get(item, "value_type"))        p.value_type = decode_type(vt, path + ".value_type");
    auto dv = opt_string(item, "default_value");
    if (!dv.empty()) p.default_value = dv;
    return p;
}

cbor_item_t* encode_template_arg(const kdi_template_arg& a) {
    cbor_item_t* m = cbor_new_indefinite_map();
    if (a.type_arg)  map_push(m, "type_arg", encode_type(*a.type_arg));
    if (a.value_arg) map_push(m, "value_arg", cbor_str(*a.value_arg));
    if (a.value_type) map_push(m, "value_type", encode_type(*a.value_type));
    return m;
}

kdi_template_arg decode_template_arg(cbor_item_t* item, const std::string& path) {
    kdi_template_arg a;
    if (auto* ta = map_get(item, "type_arg")) a.type_arg = decode_type(ta, path + ".type_arg");
    auto va = opt_string(item, "value_arg");
    if (!va.empty()) a.value_arg = va;
    if (auto* vt = map_get(item, "value_type")) a.value_type = decode_type(vt, path + ".value_type");
    return a;
}

cbor_item_t* encode_template_origin(const kdi_template_origin& o) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "base_name", cbor_str(o.base_name));
    map_push(m, "base_fq_name", cbor_str(o.base_fq_name));
    cbor_item_t* args = cbor_new_indefinite_array();
    for (auto& a : o.args) cbor_array_push(args, cbor_move(encode_template_arg(a)));
    map_push(m, "args", args);
    return m;
}

kdi_template_origin decode_template_origin(cbor_item_t* item, const std::string& path) {
    kdi_template_origin o;
    o.base_name    = req_string(item, "base_name", path);
    o.base_fq_name = req_string(item, "base_fq_name", path);
    auto* aa = map_get(item, "args");
    if (aa && cbor_isa_array(aa)) {
        size_t n = cbor_array_size(aa);
        for (size_t i = 0; i < n; ++i)
            o.args.push_back(decode_template_arg(cbor_array_get(aa, i),
                                                  path + ".args[" + std::to_string(i) + "]"));
    }
    return o;
}

cbor_item_t* encode_template_def(const kdi_template_def& d) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name", cbor_str(d.name));
    map_push(m, "fq_name", cbor_str(d.fq_name));
    map_push(m, "entity_kind", cbor_str(d.entity_kind));
    map_push(m, "visibility", cbor_str(d.visibility));
    if (d.is_generic) map_push(m, "is_generic", cbor_bool(true));
    if (!d.origin_module.empty()) map_push(m, "origin_module", cbor_str(d.origin_module));
    if (!d.host_fq_name.empty()) map_push(m, "host_fq_name", cbor_str(d.host_fq_name));
    cbor_item_t* params = cbor_new_indefinite_array();
    for (auto& p : d.params) cbor_array_push(params, cbor_move(encode_template_param(p)));
    map_push(m, "params", params);
    map_push(m, "source", cbor_str(d.source));
    if (d.aggregate_signature) map_push(m, "aggregate_signature", encode_aggregate(*d.aggregate_signature));
    if (d.function_signature) map_push(m, "function_signature", encode_function(*d.function_signature));
    return m;
}

kdi_template_def decode_template_def(cbor_item_t* item, const std::string& path) {
    kdi_template_def d;
    d.name        = req_string(item, "name", path);
    d.fq_name     = req_string(item, "fq_name", path);
    d.entity_kind = req_string(item, "entity_kind", path);
    d.visibility  = opt_string(item, "visibility");
    d.is_generic  = opt_bool(item, "is_generic", false);
    auto* pa = map_get(item, "params");
    d.origin_module = opt_string(item, "origin_module");
    d.host_fq_name = opt_string(item, "host_fq_name");
    if (pa && cbor_isa_array(pa)) {
        size_t n = cbor_array_size(pa);
        for (size_t i = 0; i < n; ++i)
            d.params.push_back(decode_template_param(cbor_array_get(pa, i),
                                                      path + ".params[" + std::to_string(i) + "]"));
    }
    d.source = opt_string(item, "source");
    if (auto* agg = map_get(item, "aggregate_signature")) {
        d.aggregate_signature = std::make_shared<kdi_aggregate>(decode_aggregate(agg, path + ".aggregate_signature"));
    }
    if (auto* fn = map_get(item, "function_signature")) {
        d.function_signature = std::make_shared<kdi_function>(decode_function(fn, path + ".function_signature"));
    }
    return d;
}

// ─────────────────────────────────────────────────────────────────────────────
// Union DTOs
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_union(const kdi_union& u) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name",         cbor_str(u.name));
    map_push(m, "fq_name",      cbor_str(u.fq_name));
    map_push(m, "mangled_name", cbor_str(u.mangled_name));
    map_push(m, "visibility",   encode_visibility(u.visibility));
    if (!u.base_union_fq_name.empty())
        map_push(m, "base_union", cbor_str(u.base_union_fq_name));
    if (!u.polymorphic_base_fq_name.empty())
        map_push(m, "polymorphic_base", cbor_str(u.polymorphic_base_fq_name));
    if (!u.llvm_def.empty())
        map_push(m, "llvm_def", cbor_str(u.llvm_def));
    cbor_item_t* alts = cbor_new_indefinite_array();
    for (auto& a : u.alternatives) {
        cbor_item_t* am = cbor_new_indefinite_map();
        map_push(am, "name", cbor_str(a.name));
        map_push(am, "type", encode_type(a.type));
        if (a.is_const) map_push(am, "is_const", cbor_bool(true));
        cbor_array_push(alts, cbor_move(am));
    }
    map_push(m, "alternatives", alts);
    if (u.template_origin)
        map_push(m, "template_origin", encode_template_origin(*u.template_origin));
    if (u.doc) map_push(m, "doc", encode_doc_block(*u.doc));
    return m;
}

kdi_union decode_union(cbor_item_t* item, const std::string& path) {
    kdi_union u;
    u.name               = req_string(item, "name", path);
    u.fq_name            = req_string(item, "fq_name", path);
    u.mangled_name       = opt_string(item, "mangled_name");
    u.visibility         = decode_visibility(item, "visibility", path);
    u.base_union_fq_name        = opt_string(item, "base_union");
    u.polymorphic_base_fq_name  = opt_string(item, "polymorphic_base");
    u.llvm_def                  = opt_string(item, "llvm_def");
    auto* to = map_get(item, "template_origin");
    if (to)
        u.template_origin = decode_template_origin(to, path + ".template_origin");
    if (auto* doc = map_get(item, "doc"))
        u.doc = decode_doc_block(doc, path + ".doc");
    auto* aa = map_get(item, "alternatives");
    if (aa && cbor_isa_array(aa)) {
        size_t n = cbor_array_size(aa);
        for (size_t i = 0; i < n; ++i) {
            auto* ai = cbor_array_get(aa, i);
            auto ap = path + ".alternatives[" + std::to_string(i) + "]";
            kdi_union_alternative a;
            a.name     = req_string(ai, "name", ap);
            a.type     = decode_type(map_get(ai, "type"), ap + ".type");
            a.is_const = opt_bool(ai, "is_const");
            u.alternatives.push_back(std::move(a));
        }
    }
    return u;
}

// ─────────────────────────────────────────────────────────────────────────────
// Namespace
// ─────────────────────────────────────────────────────────────────────────────

static cbor_item_t* encode_annotation(const kdi_annotation& annotation) {
    cbor_item_t* map = cbor_new_indefinite_map();
    map_push(map, "name", cbor_str(annotation.name));
    map_push(map, "source", cbor_str(annotation.source));
    return map;
}

static kdi_annotation decode_annotation(cbor_item_t* item) {
    return {
        .name = opt_string(item, "name"),
        .source = opt_string(item, "source")
    };
}

cbor_item_t* encode_namespace(const kdi_namespace& ns);
kdi_namespace decode_namespace(cbor_item_t* item, const std::string& path);

cbor_item_t* encode_namespace(const kdi_namespace& ns) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "name",    cbor_str(ns.name));
    map_push(m, "fq_name", cbor_str(ns.fq_name));
    if (ns.doc) map_push(m, "doc", encode_doc_block(*ns.doc));
    if (!ns.annotations.empty()) {
        cbor_item_t* annotations = cbor_new_indefinite_array();
        for (const auto& annotation : ns.annotations)
            cbor_array_push(annotations, cbor_move(encode_annotation(annotation)));
        map_push(m, "annotations", annotations);
    }

    cbor_item_t* aggs = cbor_new_indefinite_array();
    for (auto& a : ns.aggregates) cbor_array_push(aggs, cbor_move(encode_aggregate(a)));
    map_push(m, "aggregates", aggs);

    cbor_item_t* enums = cbor_new_indefinite_array();
    for (auto& e : ns.enums) cbor_array_push(enums, cbor_move(encode_enum(e)));
    map_push(m, "enums", enums);
    if (!ns.aliases.empty()) {
        cbor_item_t* aliases = cbor_new_indefinite_array();
        for (auto& al : ns.aliases) cbor_array_push(aliases, cbor_move(encode_alias(al)));
        map_push(m, "aliases", aliases);
    }

    if (!ns.unions.empty()) {
        cbor_item_t* unions = cbor_new_indefinite_array();
        for (auto& u : ns.unions) cbor_array_push(unions, cbor_move(encode_union(u)));
        map_push(m, "unions", unions);
    }

    cbor_item_t* fns = cbor_new_indefinite_array();
    for (auto& f : ns.functions) cbor_array_push(fns, cbor_move(encode_function(f)));
    map_push(m, "functions", fns);

    cbor_item_t* vars = cbor_new_indefinite_array();
    for (auto& v : ns.variables) cbor_array_push(vars, cbor_move(encode_variable(v)));
    map_push(m, "variables", vars);

    cbor_item_t* nss = cbor_new_indefinite_array();
    for (auto& n : ns.namespaces) cbor_array_push(nss, cbor_move(encode_namespace(n)));
    map_push(m, "namespaces", nss);

    if (!ns.template_defs.empty()) {
        cbor_item_t* tdefs = cbor_new_indefinite_array();
        for (auto& td : ns.template_defs) cbor_array_push(tdefs, cbor_move(encode_template_def(td)));
        map_push(m, "template_defs", tdefs);
    }

    return m;
}

kdi_namespace decode_namespace(cbor_item_t* item, const std::string& path) {
    kdi_namespace ns;
    ns.name    = opt_string(item, "name");
    ns.fq_name = opt_string(item, "fq_name");
    if (auto* doc = map_get(item, "doc")) ns.doc = decode_doc_block(doc, path + ".doc");
    if (auto* annotations = map_get(item, "annotations"); annotations && cbor_isa_array(annotations)) {
        size_t count = cbor_array_size(annotations);
        for (size_t i = 0; i < count; ++i)
            ns.annotations.push_back(decode_annotation(cbor_array_get(annotations, i)));
    }

    auto* aa = map_get(item, "aggregates");
    if (aa && cbor_isa_array(aa)) {
        size_t n = cbor_array_size(aa);
        for (size_t i = 0; i < n; ++i)
            ns.aggregates.push_back(decode_aggregate(cbor_array_get(aa, i),
                                                     path + ".aggregates[" + std::to_string(i) + "]"));
    }
    if (auto* alz = map_get(item, "aliases"); alz && cbor_isa_array(alz)) {
        size_t n = cbor_array_size(alz);
        for (size_t i = 0; i < n; ++i)
            ns.aliases.push_back(decode_alias(cbor_array_get(alz, i),
                                              path + ".aliases[" + std::to_string(i) + "]"));
    }
    auto* ea = map_get(item, "enums");
    if (ea && cbor_isa_array(ea)) {
        size_t n = cbor_array_size(ea);
        for (size_t i = 0; i < n; ++i)
            ns.enums.push_back(decode_enum(cbor_array_get(ea, i),
                                           path + ".enums[" + std::to_string(i) + "]"));
    }
    auto* ua = map_get(item, "unions");
    if (ua && cbor_isa_array(ua)) {
        size_t n = cbor_array_size(ua);
        for (size_t i = 0; i < n; ++i)
            ns.unions.push_back(decode_union(cbor_array_get(ua, i),
                                            path + ".unions[" + std::to_string(i) + "]"));
    }
    auto* fa = map_get(item, "functions");
    if (fa && cbor_isa_array(fa)) {
        size_t n = cbor_array_size(fa);
        for (size_t i = 0; i < n; ++i)
            ns.functions.push_back(decode_function(cbor_array_get(fa, i),
                                                   path + ".functions[" + std::to_string(i) + "]"));
    }
    auto* va = map_get(item, "variables");
    if (va && cbor_isa_array(va)) {
        size_t n = cbor_array_size(va);
        for (size_t i = 0; i < n; ++i)
            ns.variables.push_back(decode_variable(cbor_array_get(va, i),
                                                   path + ".variables[" + std::to_string(i) + "]"));
    }
    auto* na = map_get(item, "namespaces");
    if (na && cbor_isa_array(na)) {
        size_t n = cbor_array_size(na);
        for (size_t i = 0; i < n; ++i)
            ns.namespaces.push_back(decode_namespace(cbor_array_get(na, i),
                                                      path + ".namespaces[" + std::to_string(i) + "]"));
    }
    auto* tda = map_get(item, "template_defs");
    if (tda && cbor_isa_array(tda)) {
        size_t n = cbor_array_size(tda);
        for (size_t i = 0; i < n; ++i)
            ns.template_defs.push_back(decode_template_def(cbor_array_get(tda, i),
                                                            path + ".template_defs[" + std::to_string(i) + "]"));
    }
    return ns;
}

// ─────────────────────────────────────────────────────────────────────────────
// Type table
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_type_table(const kdi_type_table& tt) {
    cbor_item_t* m = cbor_new_indefinite_map();
    cbor_item_t* a = cbor_new_indefinite_array();
    for (auto& e : tt.aggregates) {
        cbor_item_t* em = cbor_new_indefinite_map();
        map_push(em, "fq_name",      cbor_str(e.fq_name));
        map_push(em, "mangled_name", cbor_str(e.mangled_name));
        cbor_array_push(a, cbor_move(em));
    }
    map_push(m, "aggregates", a);
    if (!tt.enums.empty()) {
        cbor_item_t* ea = cbor_new_indefinite_array();
        for (auto& e : tt.enums) {
            cbor_item_t* em = cbor_new_indefinite_map();
            map_push(em, "fq_name", cbor_str(e.fq_name));
            cbor_array_push(ea, cbor_move(em));
        }
        map_push(m, "enums", ea);
    }
    return m;
}

kdi_type_table decode_type_table(cbor_item_t* item, const std::string& path) {
    kdi_type_table tt;
    auto* a = map_get(item, "aggregates");
    if (a && cbor_isa_array(a)) {
        size_t n = cbor_array_size(a);
        for (size_t i = 0; i < n; ++i) {
            auto* ei = cbor_array_get(a, i);
            auto ep = path + ".aggregates[" + std::to_string(i) + "]";
            kdi_aggregate_type_entry e;
            e.fq_name      = req_string(ei, "fq_name", ep);
            e.mangled_name = opt_string(ei, "mangled_name");
            tt.aggregates.push_back(e);
        }
    }
    auto* ea = map_get(item, "enums");
    if (ea && cbor_isa_array(ea)) {
        size_t n = cbor_array_size(ea);
        for (size_t i = 0; i < n; ++i) {
            auto* ei = cbor_array_get(ea, i);
            auto ep = path + ".enums[" + std::to_string(i) + "]";
            kdi_enum_type_entry e;
            e.fq_name = req_string(ei, "fq_name", ep);
            tt.enums.push_back(e);
        }
    }
    return tt;
}

// ─────────────────────────────────────────────────────────────────────────────
// Header
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_header(const kdi_header& h) {
    cbor_item_t* m = cbor_new_indefinite_map();
    map_push(m, "schema_major",  cbor_build_uint32(h.schema_major));
    map_push(m, "schema_minor",  cbor_build_uint32(h.schema_minor));
    map_push(m, "module_name",   cbor_str(h.module_name));
    map_push(m, "lib_base",      cbor_str(h.lib_base));
    map_push(m, "lib_path",      cbor_str(h.lib_path));
    map_push(m, "target_triple", cbor_str(h.target_triple));
    map_push(m, "compiler_ver",  cbor_str(h.compiler_ver));
    // Encode dependencies as an array of strings (only if non-empty)
    if (!h.dependencies.empty()) {
        cbor_item_t* deps = cbor_new_indefinite_array();
        for (const auto& dep : h.dependencies)
            cbor_array_push(deps, cbor_move(cbor_str(dep)));
        map_push(m, "dependencies", deps);
    }
    return m;
}

kdi_header decode_header(cbor_item_t* item, const std::string& path) {
    kdi_header h;
    h.schema_major  = static_cast<uint32_t>(opt_uint(item, "schema_major", KDI_SCHEMA_MAJOR));
    h.schema_minor  = static_cast<uint32_t>(opt_uint(item, "schema_minor", KDI_SCHEMA_MINOR));
    h.module_name   = req_string(item, "module_name", path);
    h.lib_base      = opt_string(item, "lib_base");
    h.lib_path      = opt_string(item, "lib_path");
    h.target_triple = opt_string(item, "target_triple");
    h.compiler_ver  = opt_string(item, "compiler_ver");
    // Decode optional dependencies array
    if (auto* deps_item = map_get(item, "dependencies")) {
        if (cbor_isa_array(deps_item)) {
            size_t n = cbor_array_size(deps_item);
            h.dependencies.reserve(n);
            for (size_t i = 0; i < n; ++i) {
                auto* si = cbor_array_get(deps_item, i);
                if (si && cbor_isa_string(si)) {
                    h.dependencies.emplace_back(
                        reinterpret_cast<const char*>(cbor_string_handle(si)),
                        cbor_string_length(si));
                }
            }
        }
    }
    return h;
}

// ─────────────────────────────────────────────────────────────────────────────
// Top-level file
// ─────────────────────────────────────────────────────────────────────────────

cbor_item_t* encode_file(const kdi_file& file) {
    cbor_item_t* root = cbor_new_indefinite_map();

    map_push(root, "header", encode_header(file.header));
    map_push(root, "types",  encode_type_table(file.types));

    // unit
    cbor_item_t* unit = cbor_new_indefinite_map();
    map_push(unit, "name",    cbor_str(file.unit.name));
    map_push(unit, "root_ns", encode_namespace(file.unit.root_ns));
    if (!file.unit.annotations.empty()) {
        cbor_item_t* annotations = cbor_new_indefinite_array();
        for (const auto& annotation : file.unit.annotations)
            cbor_array_push(annotations, cbor_move(encode_annotation(annotation)));
        map_push(unit, "annotations", annotations);
    }
    map_push(root, "unit", unit);

    return root;
}

kdi_file decode_file(cbor_item_t* item) {
    if (!item || !cbor_isa_map(item)) {
        throw kdi_parse_error("top-level item must be a CBOR map");
    }
    kdi_file f;

    auto* hi = map_get(item, "header");
    if (!hi) throw kdi_parse_error("missing 'header'");
    f.header = decode_header(hi, "header");

    auto* ti = map_get(item, "types");
    if (ti) f.types = decode_type_table(ti, "types");

    auto* ui = map_get(item, "unit");
    if (!ui) throw kdi_parse_error("missing 'unit'");
    f.unit.name    = opt_string(ui, "name");
    auto* rni = map_get(ui, "root_ns");
    if (!rni) throw kdi_parse_error("missing 'unit.root_ns'");
    f.unit.root_ns = decode_namespace(rni, "unit.root_ns");
    if (auto* annotations = map_get(ui, "annotations"); annotations && cbor_isa_array(annotations)) {
        size_t count = cbor_array_size(annotations);
        for (size_t i = 0; i < count; ++i)
            f.unit.annotations.push_back(decode_annotation(cbor_array_get(annotations, i)));
    }

    return f;
}

} // anonymous namespace
} // namespace kdi
