/*
 * K Language password KDF capability snapshot integration tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include "crypto_test_helpers.hpp"

#include <openssl/async.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/core_dispatch.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/opensslv.h>
#include <openssl/params.h>
#include <openssl/proverr.h>
#include <openssl/provider.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr auto prelude = R"K(
    module __password_kdf_capabilities_test__;
    import k::crypto;

    // Bit mask: 1 Argon2id, 2 scrypt, 4 PBKDF2 SHA-256 Standard, 8 PBKDF2 SHA-512 Standard,
    // 16 PBKDF2 SHA-1 Compatibility, 4096 anything unexpected.
    classify(c: const k::crypto::PasswordKdfConfiguration&) : unsigned int {
        if (c.algorithm() == k::crypto::PasswordKdfAlgorithm::Argon2id) {
            if (c.version() == 19u && c.digestAlgorithm() == String("")) return 1u;
            return 4096u;
        }
        if (c.algorithm() == k::crypto::PasswordKdfAlgorithm::Scrypt) {
            if (c.version() == 0u && c.digestAlgorithm() == String("")) return 2u;
            return 4096u;
        }
        if (c.version() != 0u) return 4096u;
        if (c.digestAlgorithm() == String("SHA-256") &&
            c.validation() == k::crypto::Pbkdf2Validation::Standard) return 4u;
        if (c.digestAlgorithm() == String("SHA-512") &&
            c.validation() == k::crypto::Pbkdf2Validation::Standard) return 8u;
        if (c.digestAlgorithm() == String("SHA-1") &&
            c.validation() == k::crypto::Pbkdf2Validation::Compatibility) return 16u;
        return 4096u;
    }

    mask(seq: const Sequence<k::crypto::PasswordKdfConfiguration>&) : unsigned int {
        it: ConstIterator<k::crypto::PasswordKdfConfiguration>! = seq.constIterator();
        cur: OptionalConstRef<k::crypto::PasswordKdfConfiguration> = it.next();
        result: unsigned int = 0u;
        while (cur.hasValue()) {
            bit: unsigned int = classify(cur.get());
            if ((result & bit) != 0u) return 8192u;
            result = result | bit;
            cur = it.next();
        }
        return result;
    }

    // The factory accepts, with low-cost parameters, exactly what discovery reported.
    factoryAgrees(c: const k::crypto::PasswordKdfConfiguration&) : bool {
        try {
            if (c.algorithm() == k::crypto::PasswordKdfAlgorithm::Argon2id)
                return k::crypto::PasswordKdf::Argon2id(
                    k::crypto::Argon2idOptions(8u, 1u, 1u)) != null;
            if (c.algorithm() == k::crypto::PasswordKdfAlgorithm::Scrypt)
                return k::crypto::PasswordKdf::Scrypt(
                    k::crypto::ScryptOptions(2uL, 1u, 1u)) != null;
            return k::crypto::PasswordKdf::Pbkdf2(c.digestAlgorithm(),
                k::crypto::Pbkdf2Options(1000u, c.validation())) != null;
        } catch (e: k::crypto::CryptoException&) { return false; }
    }

    allAgree(seq: const Sequence<k::crypto::PasswordKdfConfiguration>&) : bool {
        it: ConstIterator<k::crypto::PasswordKdfConfiguration>! = seq.constIterator();
        cur: OptionalConstRef<k::crypto::PasswordKdfConfiguration> = it.next();
        while (cur.hasValue()) {
            if (!factoryAgrees(cur.get())) return false;
            cur = it.next();
        }
        return true;
    }

    saved: k::crypto::CryptoCapabilities! = null;
    configs: Sequence<k::crypto::PasswordKdfConfiguration>! = null;
    savedMask: unsigned int = 0u;

    prepare() : int {
        try {
            saved = k::crypto::CryptoCapabilities::snapshot();
            configs = saved.passwordKdfConfigurations();
            savedMask = mask(*configs);
            return (savedMask & 6u) == 6u ? 0 : 77;
        } catch (e: k::crypto::CryptoException&) { return 1; }
    }

    // Under a restrictive or missing provider a new snapshot is empty and the
    // saved snapshot keeps its independently owned values.
    verifyRestricted() : int {
        try {
            old: Sequence<k::crypto::PasswordKdfConfiguration>! = saved.passwordKdfConfigurations();
            fresh: k::crypto::CryptoCapabilities! = k::crypto::CryptoCapabilities::snapshot();
            restricted: Sequence<k::crypto::PasswordKdfConfiguration>! =
                fresh.passwordKdfConfigurations();
            if (mask(*old) != savedMask || mask(*configs) != savedMask) return 2;
            if (mask(*restricted) != 0u) return 3;
            return 0;
        } catch (e: k::crypto::CryptoException&) { return 4; }
    }

    test() : int {
        try {
            first: k::crypto::CryptoCapabilities! = k::crypto::CryptoCapabilities::snapshot();
            second: k::crypto::CryptoCapabilities! = k::crypto::CryptoCapabilities::snapshot();
            a: Sequence<k::crypto::PasswordKdfConfiguration>! = first.passwordKdfConfigurations();
            b: Sequence<k::crypto::PasswordKdfConfiguration>! = first.passwordKdfConfigurations();
            c: Sequence<k::crypto::PasswordKdfConfiguration>! = second.passwordKdfConfigurations();
            delete first;
            delete second;
            m: unsigned int = mask(*a);
            if ((m & 4096u) != 0u || (m & 8192u) != 0u) return 1;
            if (mask(*b) != m || mask(*c) != m) return 2;
            // PBKDF2 and scrypt are always present with the default provider.
            if ((m & 30u) != 30u) return 3;
            if (!allAgree(*a)) return 4;
            return (int) m;
        } catch (e: k::crypto::CryptoException&) { return -1; }
    }
)K";

int childResult(pid_t child) {
    int status = 0;
    pid_t waited;
    do { waited = waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    return waited == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

using CapNew = void *(*)(int *);
using CapCount = unsigned int (*)(const void *);
using CapKind = int (*)(const void *, unsigned int);
using CapFree = void (*)(void *);

struct CapApi {
    CapNew make;
    CapCount count;
    CapKind kind;
    CapFree release;
};

CapApi loadApi() {
    return {reinterpret_cast<CapNew>(dlsym(RTLD_DEFAULT, "__k_cap_pwkdf_new")),
            reinterpret_cast<CapCount>(dlsym(RTLD_DEFAULT, "__k_cap_pwkdf_count")),
            reinterpret_cast<CapKind>(dlsym(RTLD_DEFAULT, "__k_cap_pwkdf_kind")),
            reinterpret_cast<CapFree>(dlsym(RTLD_DEFAULT, "__k_cap_pwkdf_free"))};
}

bool argonAvailable() {
#if OPENSSL_VERSION_NUMBER >= 0x30200000L && defined(OSSL_KDF_PARAM_ARGON2_LANES) && \
    defined(OSSL_KDF_PARAM_ARGON2_MEMCOST) && defined(OSSL_KDF_PARAM_ARGON2_VERSION)
    ERR_set_mark();
    EVP_KDF *kdf = EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr);
    const bool available = kdf != nullptr;
    EVP_KDF_free(kdf);
    ERR_pop_to_mark();
    return available;
#else
    return false;
#endif
}

struct AsyncCapture {
    CapApi api;
    int status = -100;
    unsigned int count = 0;
    bool hasArgon = false;
};

int asyncDiscover(void *argument) {
    auto *capture = *static_cast<AsyncCapture **>(argument);
    void *caps = capture->api.make(&capture->status);
    if (caps) {
        capture->count = capture->api.count(caps);
        for (unsigned int i = 0; i < capture->count; ++i)
            if (capture->api.kind(caps, i) == 1) capture->hasArgon = true;
        capture->api.release(caps);
    }
    return 1;
}

} // namespace

TEST_CASE("Password KDF capability snapshots own witnessed configurations",
          "[crypto][password-kdf][capabilities]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    const int result = test();
    REQUIRE(result >= 0);
    CHECK((result & 4096) == 0);
    CHECK((result & 30) == 30);
    // Argon2id is discovered exactly when the runtime backend provides it.
    CHECK(((result & 1) != 0) == argonAvailable());
}

TEST_CASE("Password KDF discovery preserves the caller error queue and survives ASYNC jobs",
          "[crypto][password-kdf][capabilities][async]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    const CapApi api = loadApi();
    REQUIRE(api.make);
    REQUIRE(api.count);
    REQUIRE(api.kind);
    REQUIRE(api.release);

    ERR_clear_error();
    int status = -100;
    std::unique_ptr<void, CapFree> plain(api.make(&status), api.release);
    REQUIRE(plain);
    CHECK(status == 0);
    const unsigned int expected = api.count(plain.get());
    CHECK(expected >= 4);

    ERR_raise(ERR_LIB_USER, 90);
    REQUIRE(ERR_set_mark() == 1);
    ERR_raise(ERR_LIB_USER, 91);
    const auto first = ERR_peek_error();
    const auto last = ERR_peek_last_error();
    status = -100;
    std::unique_ptr<void, CapFree> queued(api.make(&status), api.release);
    REQUIRE(queued);
    CHECK(status == 0);
    CHECK(api.count(queued.get()) == expected);
    CHECK(ERR_peek_error() == first);
    CHECK(ERR_peek_last_error() == last);
    CHECK(ERR_pop_to_mark() == 1);
    ERR_clear_error();

    if (!ASYNC_is_capable()) SKIP("OpenSSL async jobs are unsupported on this platform");
    // Discovery inside an active ASYNC job runs isolated and yields the same catalog.
    AsyncCapture capture{api};
    AsyncCapture *argument = &capture;
    std::unique_ptr<ASYNC_WAIT_CTX, decltype(&ASYNC_WAIT_CTX_free)> waitContext(
        ASYNC_WAIT_CTX_new(), ASYNC_WAIT_CTX_free);
    REQUIRE(waitContext);
    ASYNC_JOB *job = nullptr;
    int result = -1;
    REQUIRE(ASYNC_start_job(&job, waitContext.get(), &result, asyncDiscover, &argument,
                            sizeof(argument)) == ASYNC_FINISH);
    CHECK(result == 1);
    CHECK(capture.status == 0);
    CHECK(capture.count == expected);
    CHECK(capture.hasArgon == argonAvailable());
    ERR_clear_error();
}

TEST_CASE("Password KDF discovery handles restrictive and missing providers",
          "[crypto][password-kdf][capabilities][provider]") {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto prepare = jit->lookup_symbol<int(*)()>("prepare");
    auto verify = jit->lookup_symbol<int(*)()>("verifyRestricted");
    REQUIRE(prepare);
    REQUIRE(verify);
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        ERR_clear_error();
        const int prepared = prepare();
        if (prepared != 0) _exit(prepared);

        // Restrictive policy: a provider that does not exist.
        OSSL_LIB_CTX *restrictive = OSSL_LIB_CTX_new();
        if (!restrictive) _exit(80);
        OSSL_PROVIDER *standard = OSSL_PROVIDER_load(restrictive, "default");
        if (!standard) _exit(77);
        if (!EVP_set_default_properties(restrictive, "provider=klangtestmissing")) _exit(81);
        OSSL_LIB_CTX *previous = OSSL_LIB_CTX_set0_default(restrictive);
        if (!previous) _exit(82);
        ERR_raise(ERR_LIB_USER, 7);
        const unsigned long error = ERR_peek_error();
        if (!ERR_set_mark()) _exit(83);
        ERR_raise(ERR_LIB_USER, 8);
        const unsigned long last = ERR_peek_last_error();
        if (verify() != 0 || ERR_peek_error() != error || ERR_peek_last_error() != last ||
            !ERR_pop_to_mark() || ERR_get_error() != error || ERR_get_error() != 0)
            _exit(84);
        if (OSSL_LIB_CTX_set0_default(previous) != restrictive) _exit(85);
        OSSL_PROVIDER_unload(standard);
        OSSL_LIB_CTX_free(restrictive);

        // Missing provider: a context that only loads the null provider.
        OSSL_LIB_CTX *missing = OSSL_LIB_CTX_new();
        if (!missing) _exit(86);
        OSSL_PROVIDER *none = OSSL_PROVIDER_load(missing, "null");
        if (!none) _exit(87);
        previous = OSSL_LIB_CTX_set0_default(missing);
        if (!previous) _exit(88);
        const int missingResult = verify();
        if (OSSL_LIB_CTX_set0_default(previous) != missing) _exit(89);
        OSSL_PROVIDER_unload(none);
        OSSL_LIB_CTX_free(missing);
        _exit(missingResult == 0 ? 0 : 100 + missingResult);
    }
    const int result = childResult(child);
    if (result == 77) SKIP("Password KDF discovery found no PBKDF2 or scrypt configuration");
    CHECK(result == 0);
}

namespace {

enum class MockBehavior { ok, rejectCompat, rejectInner, rejectSalt, unknown, mixed, silent, successError,
                          noMemory };
MockBehavior behavior = MockBehavior::ok;

struct MockCtx { int pkcs5 = 0; unsigned int iterations = 0; char digest[16] = {0}; };

void *mockNew(void *) { return new MockCtx(); }
void mockFree(void *ctx) { delete static_cast<MockCtx *>(ctx); }

void mockRead(MockCtx *c, const OSSL_PARAM params[]) {
    if (!params) return;
    if (const OSSL_PARAM *p = OSSL_PARAM_locate_const(params, OSSL_KDF_PARAM_PKCS5))
        OSSL_PARAM_get_int(p, &c->pkcs5);
    if (const OSSL_PARAM *p = OSSL_PARAM_locate_const(params, OSSL_KDF_PARAM_ITER))
        OSSL_PARAM_get_uint(p, &c->iterations);
    if (const OSSL_PARAM *p = OSSL_PARAM_locate_const(params, OSSL_KDF_PARAM_DIGEST)) {
        char *d = c->digest;
        OSSL_PARAM_get_utf8_string(p, &d, sizeof(c->digest));
    }
}

int mockSetParams(void *ctx, const OSSL_PARAM params[]) {
    mockRead(static_cast<MockCtx *>(ctx), params);
    return 1;
}

int mockDerive(void *ctx, unsigned char *output, size_t outputSize, const OSSL_PARAM params[]) {
    auto *c = static_cast<MockCtx *>(ctx);
    mockRead(c, params);
    const int pkcs5 = c->pkcs5;
    const unsigned int iterations = c->iterations;
    switch (behavior) {
    case MockBehavior::rejectCompat:
        if (std::strcmp(c->digest, "SHA-1") == 0 && pkcs5 == 1) {
            ERR_raise(ERR_LIB_PROV, PROV_R_INVALID_ITERATION_COUNT);
            return 0;
        }
        break;
    case MockBehavior::rejectInner:
        // scrypt's internal single-iteration PBKDF2 call: an unclassified wrapper failure.
        if (iterations == 1 && std::strcmp(c->digest, "SHA-1") != 0) {
            ERR_raise(ERR_LIB_PROV, PROV_R_INVALID_ITERATION_COUNT);
            return 0;
        }
        break;
    case MockBehavior::rejectSalt:
        if (std::strcmp(c->digest, "SHA-1") == 0 || iterations >= 1000) {
            ERR_raise(ERR_LIB_PROV, PROV_R_INVALID_SALT_LENGTH);
            return 0;
        }
        break;
    case MockBehavior::unknown:
        ERR_raise(ERR_LIB_PROV, PROV_R_IN_ERROR_STATE);
        return 0;
    case MockBehavior::mixed:
        ERR_raise(ERR_LIB_PROV, PROV_R_INVALID_SALT_LENGTH);
        ERR_raise(ERR_LIB_PROV, PROV_R_IN_ERROR_STATE);
        return 0;
    case MockBehavior::silent:
        return 0;
    case MockBehavior::successError:
        ERR_raise(ERR_LIB_USER, 3);
        return 1;
    case MockBehavior::noMemory:
        ERR_raise(ERR_LIB_PROV, ERR_R_MALLOC_FAILURE);
        return 0;
    case MockBehavior::ok:
        break;
    }
    for (size_t i = 0; i < outputSize; ++i) output[i] = 0;
    return 1;
}

const OSSL_DISPATCH mockKdfDispatch[] = {
    {OSSL_FUNC_KDF_NEWCTX, reinterpret_cast<void (*)(void)>(mockNew)},
    {OSSL_FUNC_KDF_FREECTX, reinterpret_cast<void (*)(void)>(mockFree)},
    {OSSL_FUNC_KDF_DERIVE, reinterpret_cast<void (*)(void)>(mockDerive)},
    {OSSL_FUNC_KDF_SET_CTX_PARAMS, reinterpret_cast<void (*)(void)>(mockSetParams)},
    {0, nullptr}
};

const OSSL_ALGORITHM mockKdfs[] = {
    {"PBKDF2", "provider=klangpwmock", mockKdfDispatch, nullptr},
    {nullptr, nullptr, nullptr, nullptr}
};

const OSSL_ALGORITHM *mockQuery(void *, int operation, int *noStore) {
    *noStore = 0;
    return operation == OSSL_OP_KDF ? mockKdfs : nullptr;
}

const OSSL_DISPATCH mockProviderDispatch[] = {
    {OSSL_FUNC_PROVIDER_QUERY_OPERATION, reinterpret_cast<void (*)(void)>(mockQuery)},
    {0, nullptr}
};

int mockProviderInit(const OSSL_CORE_HANDLE *, const OSSL_DISPATCH *, const OSSL_DISPATCH **out,
                     void **ctx) {
    *out = mockProviderDispatch;
    *ctx = nullptr;
    return 1;
}

using NativeNew = void *(*)(int, const unsigned char *, unsigned long, unsigned long,
                            unsigned long, int, unsigned long, unsigned long, unsigned long,
                            unsigned long, unsigned long, unsigned long, int *);
using NativeDerive = int (*)(const void *, const unsigned char *, unsigned long,
                             const unsigned char *, unsigned long, unsigned char *,
                             unsigned long);

} // namespace

TEST_CASE("Password KDF discovery skips only probe rejections and keeps other failures fatal",
          "[crypto][password-kdf][capabilities][provider]") {
    auto jit = gen_jit_with_crypto(std::string(prelude) + R"K(
        probeMask() : int {
            try {
                snapshot: k::crypto::CryptoCapabilities! = k::crypto::CryptoCapabilities::snapshot();
                found: Sequence<k::crypto::PasswordKdfConfiguration>! =
                    snapshot.passwordKdfConfigurations();
                return (int) mask(*found);
            } catch (e: k::crypto::CryptoOperationException&) { return -1; }
            catch (e: k::crypto::CryptoException&) { return -2; }
        }
    )K");
    REQUIRE(jit);
    auto probeMask = jit->lookup_symbol<int(*)()>("probeMask");
    auto make = reinterpret_cast<NativeNew>(dlsym(RTLD_DEFAULT, "__k_pwkdf_new"));
    auto release = reinterpret_cast<CapFree>(dlsym(RTLD_DEFAULT, "__k_pwkdf_free"));
    auto derive = reinterpret_cast<NativeDerive>(dlsym(RTLD_DEFAULT, "__k_pwkdf_derive"));
    REQUIRE(probeMask);
    REQUIRE(make);
    REQUIRE(release);
    REQUIRE(derive);
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        ERR_clear_error();
        OSSL_LIB_CTX *custom = OSSL_LIB_CTX_new();
        if (!custom) _exit(80);
        OSSL_PROVIDER *standard = OSSL_PROVIDER_load(custom, "default");
        if (!standard) _exit(77);
        if (!OSSL_PROVIDER_add_builtin(custom, "klangpwmock", mockProviderInit)) _exit(81);
        OSSL_PROVIDER *mock = OSSL_PROVIDER_load(custom, "klangpwmock");
        if (!mock || !EVP_set_default_properties(custom, "?provider=klangpwmock")) _exit(82);
        EVP_KDF *kdf = EVP_KDF_fetch(custom, "PBKDF2", nullptr);
        if (!kdf || EVP_KDF_get0_provider(kdf) != mock) _exit(83);
        EVP_KDF_free(kdf);
        OSSL_LIB_CTX *previous = OSSL_LIB_CTX_set0_default(custom);
        if (!previous) _exit(84);

        // Prove the mock is the selected PBKDF2 and rejects SHA-1 compatibility iter 1.
        {
            const unsigned char sha1[] = "SHA-1";
            const unsigned char pw[] = "password";
            const unsigned char sl[] = "saltsaltsaltsalt";
            unsigned char out[20];
            int st = -100;
            void *probe = make(3, sha1, 1, 0, 0, 1, 1048576, 1024, 1024, 268435456, 1,
                               20000000, &st);
            if (!probe) _exit(90);
            behavior = MockBehavior::ok;
            if (derive(probe, pw, 8, sl, 16, out, sizeof(out)) != 0) _exit(91);
            behavior = MockBehavior::rejectCompat;
            if (derive(probe, pw, 8, sl, 16, out, sizeof(out)) != -3) _exit(92);
            release(probe);
            ERR_clear_error();
        }

        behavior = MockBehavior::ok;
        const int baseline = probeMask();
        if (baseline < 0 || (baseline & 30) != 30 || (baseline & 4096) != 0) _exit(86);

        struct Case { MockBehavior mode; int expected; };
        const Case cases[] = {
            {MockBehavior::ok, baseline},
            {MockBehavior::rejectCompat, baseline & ~16},
            {MockBehavior::rejectInner, -1},
            {MockBehavior::rejectSalt, baseline & ~28},
            {MockBehavior::unknown, -1}, {MockBehavior::mixed, -1},
            {MockBehavior::silent, -1}, {MockBehavior::successError, -1},
            {MockBehavior::noMemory, -1}
        };
        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            behavior = cases[i].mode;
            ERR_clear_error();
            const int got = probeMask();
            // Distinct codes survive buffered stderr: 100+mask, 200 for -1, 201 for -2.
            if (got != cases[i].expected)
                _exit(got >= 0 && got < 32 ? 100 + got : got == -1 ? 200 : 201);
            if (ERR_peek_error()) _exit(202);
            ERR_raise(ERR_LIB_USER, 99);
            const unsigned long error = ERR_peek_error();
            if (!error || probeMask() != cases[i].expected || ERR_get_error() != error ||
                ERR_get_error())
                _exit(30 + i);
        }

        // Real derivations never classify: a policy rejection is an operational failure.
        behavior = MockBehavior::ok;
        const unsigned char sha256[] = "SHA-256";
        const unsigned char password[] = "password";
        const unsigned char salt[] = "saltsaltsaltsalt";
        int status = -100;
        void *handle = make(3, sha256, 1000, 0, 0, 0, 1048576, 1024, 1024, 268435456, 1,
                            20000000, &status);
        if (!handle || status != 0) _exit(60);
        unsigned char output[32];
        if (derive(handle, password, 8, salt, 16, output, sizeof(output)) != 0) _exit(61);
        behavior = MockBehavior::rejectSalt;
        std::memset(output, 0xa5, sizeof(output));
        if (derive(handle, password, 8, salt, 16, output, sizeof(output)) != -3) _exit(62);
        for (unsigned char byte : output) if (byte != 0) _exit(63);
        if (ERR_peek_error()) _exit(64);
        release(handle);

        if (OSSL_LIB_CTX_set0_default(previous) != custom) _exit(85);
        OSSL_PROVIDER_unload(mock);
        OSSL_PROVIDER_unload(standard);
        OSSL_LIB_CTX_free(custom);
        _exit(0);
    }
    const int result = childResult(child);
    if (result == 77) SKIP("The default provider is unavailable");
    CHECK(result == 0);
}
