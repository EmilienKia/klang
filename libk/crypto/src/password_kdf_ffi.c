/*
 * K Language standard library -- private provider-backed password KDF bridge
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include <openssl/async.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/evperr.h>
#include <openssl/kdf.h>
#include <openssl/opensslv.h>
#include <openssl/params.h>
#include <openssl/proverr.h>

/* Argon2 parameters exist from OpenSSL 3.2. Older headers report it unavailable. */
#if OPENSSL_VERSION_NUMBER >= 0x30200000L && defined(OSSL_KDF_PARAM_ARGON2_LANES) && \
    defined(OSSL_KDF_PARAM_ARGON2_MEMCOST) && defined(OSSL_KDF_PARAM_ARGON2_VERSION)
#define K_PWKDF_HAS_ARGON2 1
#else
#define K_PWKDF_HAS_ARGON2 0
#endif

enum { PW_OK = 0, PW_UNAVAILABLE = 1, PW_INVALID = -1, PW_OPERATION = -3 };
enum { PW_ARGON2ID = 1, PW_SCRYPT = 2, PW_PBKDF2 = 3 };
enum { PW_CREATE = -1, PW_CAPABILITY = -2, PW_DERIVE = 0 };

#define PW_ARGON2_VERSION 0x13u
#define PW_ARGON2_MAX_LANES ((uint64_t)0xffffffu)
#define PW_PBKDF2_STANDARD_MIN_ITERATIONS 1000u
#define PW_PBKDF2_STANDARD_MIN_SALT 16u
#define PW_PBKDF2_STANDARD_MIN_OUTPUT 14u

typedef struct {
    int kind;
    int compatibility;
    unsigned int digest_size;
    uint64_t a, b, c;
    uint64_t max_password, max_salt, max_output, max_memory, max_threads, max_cpu;
    OSSL_LIB_CTX *context;
    EVP_KDF *kdf;
    EVP_MD *digest;
    char *digest_name;
} pwkdf;

static const char *kdf_name(int kind) {
    switch (kind) {
    case PW_ARGON2ID: return "ARGON2ID";
    case PW_SCRYPT: return "SCRYPT";
    default: return "PBKDF2";
    }
}

static int add_overflows(uint64_t a, uint64_t b, uint64_t *r) {
    return __builtin_add_overflow(a, b, r);
}

static int mul_overflows(uint64_t a, uint64_t b, uint64_t *r) {
    return __builtin_mul_overflow(a, b, r);
}

static void pwkdf_free(pwkdf *h) {
    if (!h) return;
    EVP_KDF_free(h->kdf);
    EVP_MD_free(h->digest);
    OPENSSL_free(h->digest_name);
    OPENSSL_free(h);
}

void __k_pwkdf_free(pwkdf *h) { pwkdf_free(h); }

void __k_pwkdf_clear(unsigned char *data, unsigned long length) {
    if (data && length) OPENSSL_cleanse(data, (size_t)length);
}

static int fetch_failure(void) {
    unsigned long e;
    int unsupported = 0, other = 0;
    while ((e = ERR_get_error()) != 0) {
        int lib = ERR_GET_LIB(e), reason = ERR_GET_REASON(e);
        if (!ERR_SYSTEM_ERROR(e) && reason == ERR_R_DISABLED)
            unsupported = 1;
        else if (!ERR_SYSTEM_ERROR(e) && !ERR_FATAL_ERROR(e) &&
                 (reason == ERR_R_UNSUPPORTED ||
                  (lib == ERR_LIB_EVP &&
                   (reason == EVP_R_UNSUPPORTED_ALGORITHM || reason == EVP_R_INVALID_DIGEST)) ||
                  (lib == ERR_LIB_PROV &&
                   (reason == PROV_R_INVALID_DIGEST || reason == PROV_R_NOT_SUPPORTED))))
            unsupported = 1;
        else
            other = 1;
    }
    return unsupported && !other ? PW_UNAVAILABLE : PW_OPERATION;
}

/* Parameter validation. It never touches OpenSSL and never rewrites a value. */
static int digest_info(const char *name, int compatibility, unsigned int *size) {
    if (strcmp(name, "SHA-256") == 0) *size = 32;
    else if (strcmp(name, "SHA-512") == 0) *size = 64;
    else if (compatibility && strcmp(name, "SHA-1") == 0) *size = 20;
    else return 0;
    return 1;
}

/* Algorithm working memory in bytes, or UINT64_MAX when it does not fit. */
static uint64_t algorithm_memory(const pwkdf *h) {
    uint64_t bytes, blocks;
    switch (h->kind) {
    case PW_ARGON2ID:
        return mul_overflows(h->a, 1024u, &bytes) ? UINT64_MAX : bytes;
    case PW_SCRYPT:
        /* OpenSSL accounts B (p * 128r) plus V ((N + 2) * 128r). */
        if (add_overflows(h->a, h->c, &blocks) || add_overflows(blocks, 2u, &blocks) ||
            mul_overflows(blocks, 128u, &bytes) || mul_overflows(bytes, h->b, &bytes))
            return UINT64_MAX;
        return bytes;
    default:
        return 0;
    }
}

static int validate_config(const pwkdf *h) {
    uint64_t t, mem;
    if (h->max_threads < 1) return PW_INVALID;
    switch (h->kind) {
    case PW_ARGON2ID: {
        uint64_t lanes = h->c, memory = h->a, iterations = h->b;
        if (iterations < 1 || iterations > UINT32_MAX || lanes < 1 ||
            lanes > PW_ARGON2_MAX_LANES || memory > UINT32_MAX || memory < 8 * lanes)
            return PW_INVALID;
        if (mul_overflows(memory, iterations, &t) || t > h->max_cpu) return PW_INVALID;
        break;
    }
    case PW_SCRYPT: {
        uint64_t n = h->a, r = h->b, p = h->c;
        if (n < 2 || (n & (n - 1)) != 0 || r < 1 || p < 1 || r > UINT32_MAX ||
            p > UINT32_MAX || mul_overflows(r, p, &t) || t >= ((uint64_t)1 << 30) ||
            (r < 4 && n >= ((uint64_t)1 << (16 * r))))
            return PW_INVALID;
        /* OpenSSL scrypt computes Blen = 128 * r * p as an int. */
        if (t > (uint64_t)INT_MAX / 128u) return PW_INVALID;
        if (mul_overflows(n, t, &t) || t > h->max_cpu) return PW_INVALID;
        break;
    }
    case PW_PBKDF2:
        if (h->a < 1 || h->a > UINT32_MAX ||
            (!h->compatibility && h->a < PW_PBKDF2_STANDARD_MIN_ITERATIONS) ||
            h->a > h->max_cpu)
            return PW_INVALID;
        break;
    default:
        return PW_INVALID;
    }
    mem = algorithm_memory(h);
    if (mem == UINT64_MAX || mem > h->max_memory) return PW_INVALID;
    return PW_OK;
}

static int validate_inputs(const pwkdf *h, unsigned long password, unsigned long salt,
                           unsigned long output) {
    uint64_t memory = algorithm_memory(h), cpu, blocks;
    if (password > h->max_password || salt > h->max_salt || output > h->max_output ||
        output == 0)
        return PW_INVALID;
    if (add_overflows(memory, password, &memory) || add_overflows(memory, salt, &memory) ||
        add_overflows(memory, output, &memory) || memory > h->max_memory)
        return PW_INVALID;
    switch (h->kind) {
    case PW_ARGON2ID:
        if (salt < 8 || output < 4 || password > UINT32_MAX || salt > UINT32_MAX ||
            output > UINT32_MAX)
            return PW_INVALID;
        break;
    case PW_SCRYPT:
        break;
    case PW_PBKDF2:
        if (!h->compatibility &&
            (salt < PW_PBKDF2_STANDARD_MIN_SALT || output < PW_PBKDF2_STANDARD_MIN_OUTPUT))
            return PW_INVALID;
        blocks = (uint64_t)output / h->digest_size +
                 ((uint64_t)output % h->digest_size != 0);
        /* RFC 8018 limits the derived key to (2^32 - 1) digest-sized blocks. */
        if (blocks > UINT32_MAX || mul_overflows(h->a, blocks, &cpu) || cpu > h->max_cpu)
            return PW_INVALID;
        break;
    default:
        return PW_INVALID;
    }
    return PW_OK;
}

typedef struct {
    int kind;
    int compatibility;
    unsigned int version;
    char *digest;
} pw_cap_entry;

#define PW_CAP_MAX 5

typedef struct {
    size_t count;
    pw_cap_entry entries[PW_CAP_MAX];
} pw_caps;

static void caps_free(pw_caps *caps) {
    size_t i;
    if (!caps) return;
    for (i = 0; i < caps->count; ++i) OPENSSL_free(caps->entries[i].digest);
    OPENSSL_free(caps);
}

void __k_cap_pwkdf_free(pw_caps *caps) { caps_free(caps); }

typedef struct {
    int kind, status, done, classify;
    OSSL_LIB_CTX *context;
    pwkdf *created;
    pw_caps *caps;
    const pwkdf *algorithm;
    const unsigned char *password, *salt;
    size_t password_length, salt_length, output_length;
    unsigned char *output;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
} pw_work;

static int fetch_methods(OSSL_LIB_CTX *ctx, int kind, const char *digest_name,
                         EVP_KDF **kdf, EVP_MD **md, unsigned int expected_size) {
    *kdf = NULL;
    *md = NULL;
    if (kind == PW_ARGON2ID && !K_PWKDF_HAS_ARGON2) return PW_UNAVAILABLE;
    *kdf = EVP_KDF_fetch(ctx, kdf_name(kind), NULL);
    if (!*kdf) return fetch_failure();
    if (kind == PW_PBKDF2) {
        *md = EVP_MD_fetch(ctx, digest_name, NULL);
        if (!*md) return fetch_failure();
        if ((EVP_MD_get_flags(*md) & EVP_MD_FLAG_XOF) != 0 ||
            EVP_MD_get_size(*md) != (int)expected_size)
            return PW_UNAVAILABLE;
    }
    if (ERR_peek_error() != 0) return PW_OPERATION;
    return PW_OK;
}

static void execute_create(pw_work *w) {
    EVP_KDF *kdf = NULL;
    EVP_MD *md = NULL;
    pwkdf *h = w->created;
    w->status = fetch_methods(w->context, h->kind, h->digest_name, &kdf, &md, h->digest_size);
    if (w->status == PW_OK) {
        h->context = w->context;
        h->kdf = kdf;
        h->digest = md;
    } else {
        EVP_KDF_free(kdf);
        EVP_MD_free(md);
    }
    ERR_clear_error();
}

static int same_method(const pwkdf *h, const EVP_KDF *kdf, const EVP_MD *md) {
    if (EVP_KDF_get0_provider(kdf) != EVP_KDF_get0_provider(h->kdf) ||
        !EVP_KDF_get0_name(kdf) || !EVP_KDF_get0_name(h->kdf) ||
        !EVP_KDF_is_a(kdf, EVP_KDF_get0_name(h->kdf)) ||
        !EVP_KDF_is_a(h->kdf, EVP_KDF_get0_name(kdf)))
        return 0;
    if (h->kind != PW_PBKDF2) return 1;
    return EVP_MD_get0_provider(md) == EVP_MD_get0_provider(h->digest) &&
           EVP_MD_get0_name(md) && EVP_MD_get0_name(h->digest) &&
           EVP_MD_is_a(md, EVP_MD_get0_name(h->digest)) &&
           EVP_MD_is_a(h->digest, EVP_MD_get0_name(md));
}

/*
 * Capability probes only: drains the error queue after a failed derivation and
 * reports whether it holds exclusively provider policy rejections of the tiny
 * probe parameters. An empty queue, an unknown error or a mix is not a rejection.
 */
static int probe_rejection(void) {
    unsigned long e;
    int rejected = 0, other = 0;
    while ((e = ERR_get_error()) != 0) {
        int lib = ERR_GET_LIB(e), reason = ERR_GET_REASON(e);
        if (!ERR_SYSTEM_ERROR(e) && reason == ERR_R_DISABLED) {
            rejected = 1;
        } else if (!ERR_SYSTEM_ERROR(e) && !ERR_FATAL_ERROR(e) &&
                   (reason == ERR_R_UNSUPPORTED ||
                    (lib == ERR_LIB_EVP &&
                     (reason == EVP_R_UNSUPPORTED_ALGORITHM || reason == EVP_R_INVALID_DIGEST)) ||
                    (lib == ERR_LIB_PROV &&
                     (reason == PROV_R_INVALID_DIGEST || reason == PROV_R_INVALID_DIGEST_SIZE ||
                      reason == PROV_R_INVALID_DIGEST_LENGTH ||
                      reason == PROV_R_DIGEST_NOT_ALLOWED ||
                      reason == PROV_R_XOF_DIGESTS_NOT_ALLOWED ||
                      reason == PROV_R_NOT_SUPPORTED || reason == PROV_R_INVALID_SALT_LENGTH ||
                      reason == PROV_R_INVALID_ITERATION_COUNT ||
                      reason == PROV_R_INVALID_KEY_LENGTH ||
                      reason == PROV_R_INVALID_OUTPUT_LENGTH
#ifdef PROV_R_INVALID_MEMORY_SIZE
                      || reason == PROV_R_INVALID_MEMORY_SIZE
#endif
                      )))) {
            rejected = 1;
        } else {
            other = 1;
        }
    }
    return rejected && !other;
}

static void execute_derive(pw_work *w) {
    const pwkdf *h = w->algorithm;
    EVP_KDF *kdf = NULL;
    EVP_MD *md = NULL;
    EVP_KDF_CTX *ctx = NULL;
    unsigned char empty = 0;
    OSSL_PARAM params[10], *p = params;
    uint32_t memcost = 0, iterations = 0, lanes = 0, threads = 1, version = PW_ARGON2_VERSION;
    uint32_t r = 0, par = 0;
    uint64_t n = 0, maxmem = 0;
    int pkcs5 = h->compatibility ? 1 : 0;
    char *digest_name = NULL;
    w->status = PW_OPERATION;
    if (fetch_methods(h->context, h->kind, h->digest_name, &kdf, &md, h->digest_size) != PW_OK ||
        !same_method(h, kdf, md))
        goto done;
    ctx = EVP_KDF_CTX_new(kdf);
    if (!ctx || ERR_peek_error() != 0) goto done;
    *p++ = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD,
        (void *)(w->password ? w->password : &empty), w->password_length);
    *p++ = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT,
        (void *)(w->salt ? w->salt : &empty), w->salt_length);
    switch (h->kind) {
    case PW_ARGON2ID:
#if K_PWKDF_HAS_ARGON2
        memcost = (uint32_t)h->a;
        iterations = (uint32_t)h->b;
        lanes = (uint32_t)h->c;
        /* Lanes are the algorithm parameter; threads stay one and never use a pool. */
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &iterations);
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &memcost);
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &lanes);
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_THREADS, &threads);
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_VERSION, &version);
#endif
        break;
    case PW_SCRYPT:
        n = h->a;
        r = (uint32_t)h->b;
        par = (uint32_t)h->c;
        maxmem = algorithm_memory(h);
        *p++ = OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_N, &n);
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_R, &r);
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_SCRYPT_P, &par);
        *p++ = OSSL_PARAM_construct_uint64(OSSL_KDF_PARAM_SCRYPT_MAXMEM, &maxmem);
        break;
    default:
        iterations = (uint32_t)h->a;
        digest_name = h->digest_name;
        *p++ = OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &iterations);
        *p++ = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest_name, 0);
        *p++ = OSSL_PARAM_construct_int(OSSL_KDF_PARAM_PKCS5, &pkcs5);
        break;
    }
    *p = OSSL_PARAM_construct_end();
    (void)threads; (void)version; (void)memcost; (void)lanes;
    if (EVP_KDF_derive(ctx, w->output, w->output_length, params) == 1) {
        if (ERR_peek_error() == 0) w->status = PW_OK;
    } else if (w->classify && probe_rejection()) {
        w->status = PW_UNAVAILABLE;
    }
done:
    if (w->status != PW_OK && w->output && w->output_length)
        OPENSSL_cleanse(w->output, w->output_length);
    EVP_KDF_CTX_free(ctx);
    EVP_KDF_free(kdf);
    EVP_MD_free(md);
    ERR_clear_error();
}

static pwkdf *build_descriptor(int kind, const char *digest, uint64_t a, uint64_t b,
                               uint64_t c, int compatibility, uint64_t max_password,
                               uint64_t max_salt, uint64_t max_output, uint64_t max_memory,
                               uint64_t max_threads, uint64_t max_cpu, int *status) {
    pwkdf *h;
    int st;
    *status = PW_OPERATION;
    h = OPENSSL_zalloc(sizeof(*h));
    if (!h) return NULL;
    h->kind = kind;
    h->compatibility = compatibility != 0;
    h->a = a; h->b = b; h->c = c;
    h->max_password = max_password; h->max_salt = max_salt; h->max_output = max_output;
    h->max_memory = max_memory; h->max_threads = max_threads; h->max_cpu = max_cpu;
    h->digest_name = OPENSSL_strdup(digest);
    if (!h->digest_name) {
        pwkdf_free(h);
        return NULL;
    }
    if (kind == PW_PBKDF2) {
        if (!digest_info(h->digest_name, h->compatibility, &h->digest_size)) {
            *status = PW_INVALID;
            pwkdf_free(h);
            return NULL;
        }
    } else if (h->digest_name[0] != '\0') {
        *status = PW_INVALID;
        pwkdf_free(h);
        return NULL;
    }
    st = validate_config(h);
    if (st != PW_OK) {
        *status = st;
        pwkdf_free(h);
        return NULL;
    }
    *status = PW_OK;
    return h;
}

/* Documented default limits, shared with the K PasswordKdfLimits defaults. */
#define PW_DEFAULT_PASSWORD (1024u * 1024u)
#define PW_DEFAULT_SALT 1024u
#define PW_DEFAULT_OUTPUT 1024u
#define PW_DEFAULT_MEMORY (256u * 1024u * 1024u)
#define PW_DEFAULT_THREADS 1u
#define PW_DEFAULT_CPU 20000000u

typedef struct {
    int kind, compatibility;
    unsigned int version;
    const char *digest;
    uint64_t a, b, c;
} pw_candidate;

/* Low-cost valid probes; never production costs. */
static const pw_candidate pw_candidates[PW_CAP_MAX] = {
    {PW_ARGON2ID, 0, PW_ARGON2_VERSION, "", 8, 1, 1},
    {PW_SCRYPT, 0, 0, "", 2, 1, 1},
    {PW_PBKDF2, 0, 0, "SHA-256", 1000, 0, 0},
    {PW_PBKDF2, 0, 0, "SHA-512", 1000, 0, 0},
    {PW_PBKDF2, 1, 0, "SHA-1", 1, 0, 0},
};

/* Returns PW_OK (witnessed), PW_UNAVAILABLE (skipped) or PW_OPERATION. */
static int probe_candidate(OSSL_LIB_CTX *context, const pw_candidate *cand) {
    static const unsigned char password[] = "password";
    static const unsigned char salt[] = "saltsaltsaltsalt";
    unsigned char output[20];
    pw_work create, derive;
    pwkdf *h;
    int status;
    h = build_descriptor(cand->kind, cand->digest, cand->a, cand->b, cand->c,
                         cand->compatibility, PW_DEFAULT_PASSWORD, PW_DEFAULT_SALT,
                         PW_DEFAULT_OUTPUT, PW_DEFAULT_MEMORY, PW_DEFAULT_THREADS,
                         PW_DEFAULT_CPU, &status);
    if (!h) return PW_OPERATION;
    memset(&create, 0, sizeof(create));
    create.kind = PW_CREATE;
    create.created = h;
    create.context = context;
    execute_create(&create);
    if (create.status != PW_OK) {
        pwkdf_free(h);
        return create.status == PW_UNAVAILABLE ? PW_UNAVAILABLE : PW_OPERATION;
    }
    memset(&derive, 0, sizeof(derive));
    derive.kind = PW_DERIVE;
    derive.classify = 1;
    derive.algorithm = h;
    derive.password = password;
    derive.password_length = sizeof(password) - 1;
    derive.salt = salt;
    derive.salt_length = sizeof(salt) - 1;
    derive.output = output;
    derive.output_length = sizeof(output);
    execute_derive(&derive);
    status = derive.status;
    OPENSSL_cleanse(output, sizeof(output));
    pwkdf_free(h);
    return status == PW_OK ? PW_OK : status == PW_UNAVAILABLE ? PW_UNAVAILABLE : PW_OPERATION;
}

static void execute_capability(pw_work *w) {
    size_t i;
    pw_caps *caps = OPENSSL_zalloc(sizeof(*caps));
    w->status = PW_OPERATION;
    if (!caps) return;
    for (i = 0; i < PW_CAP_MAX; ++i) {
        const pw_candidate *cand = &pw_candidates[i];
        int st = probe_candidate(w->context, cand);
        if (st == PW_UNAVAILABLE) continue;
        if (st != PW_OK) {
            caps_free(caps);
            ERR_clear_error();
            return;
        }
        caps->entries[caps->count].digest = OPENSSL_strdup(cand->digest);
        if (!caps->entries[caps->count].digest) {
            caps_free(caps);
            ERR_clear_error();
            return;
        }
        caps->entries[caps->count].kind = cand->kind;
        caps->entries[caps->count].compatibility = cand->compatibility;
        caps->entries[caps->count].version = cand->version;
        ++caps->count;
    }
    ERR_clear_error();
    w->caps = caps;
    w->status = PW_OK;
}

static void execute(pw_work *w) {
    w->status = PW_OPERATION;
    if (w->kind == PW_CREATE) execute_create(w);
    else if (w->kind == PW_CAPABILITY) execute_capability(w);
    else execute_derive(w);
}

static void discard_work(void *arg) {
    pw_work *w = arg;
    pwkdf_free(w->created);
    w->created = NULL;
    caps_free(w->caps);
    w->caps = NULL;
    if (w->output && w->output_length) OPENSSL_cleanse(w->output, w->output_length);
    w->status = PW_OPERATION;
}

static void *worker(void *arg) {
    pw_work *w = arg;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    execute(w);
    OPENSSL_thread_stop_ex(w->context);
    OPENSSL_thread_stop();
    pthread_mutex_lock(&w->mutex);
    w->done = 1;
    pthread_cond_signal(&w->condition);
    pthread_mutex_unlock(&w->mutex);
    return NULL;
}

/*
 * Runs on the caller thread with an empty error queue, otherwise on an isolated
 * worker so caller errors are neither consumed nor mistaken for failures.
 * Descriptor creation and derivation reject active ASYNC jobs; discovery is
 * isolated on a worker.
 */
static void run(pw_work *w) {
    pthread_t thread;
    int old_cancel_state, use_worker;
    w->status = PW_OPERATION;
    /* Discovery alone is isolated on a worker, which has no ASYNC job, instead of rejected. */
    use_worker = ERR_peek_error() != 0 ||
                 (w->kind == PW_CAPABILITY && ASYNC_get_current_job() != NULL);
    if (ASYNC_get_current_job() != NULL && w->kind != PW_CAPABILITY) goto rejected;
    if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old_cancel_state) != 0) goto rejected;
    pthread_cleanup_push(discard_work, w);
    w->context = w->algorithm ? w->algorithm->context : OSSL_LIB_CTX_set0_default(NULL);
    if (!w->context) goto done;
    if (!use_worker) {
        execute(w);
        goto done;
    }
    if (pthread_mutex_init(&w->mutex, NULL) != 0) goto done;
    if (pthread_cond_init(&w->condition, NULL) != 0) {
        pthread_mutex_destroy(&w->mutex);
        goto done;
    }
    if (pthread_create(&thread, NULL, worker, w) != 0) {
        pthread_cond_destroy(&w->condition);
        pthread_mutex_destroy(&w->mutex);
        goto done;
    }
    if (pthread_join(thread, NULL) != 0) {
        pthread_mutex_lock(&w->mutex);
        while (!w->done) pthread_cond_wait(&w->condition, &w->mutex);
        pthread_mutex_unlock(&w->mutex);
        pthread_detach(thread);
        discard_work(w);
    }
    pthread_cond_destroy(&w->condition);
    pthread_mutex_destroy(&w->mutex);
done:
    if (w->status != PW_OK) {
        int status = w->status;
        discard_work(w);
        w->status = status;
    }
    pthread_setcancelstate(old_cancel_state, NULL);
    if (old_cancel_state == PTHREAD_CANCEL_ENABLE) pthread_testcancel();
    pthread_cleanup_pop(0);
    return;
rejected:
    discard_work(w);
}

pwkdf *__k_pwkdf_new(int kind, const unsigned char *digest, unsigned long a,
                     unsigned long b, unsigned long c, int compatibility,
                     unsigned long max_password, unsigned long max_salt,
                     unsigned long max_output, unsigned long max_memory,
                     unsigned long max_threads, unsigned long max_cpu, int *status) {
    pw_work w;
    if (!status) return NULL;
    *status = PW_OPERATION;
    if (!digest) return NULL;
    memset(&w, 0, sizeof(w));
    w.created = build_descriptor(kind, (const char *)digest, a, b, c, compatibility,
                                 max_password, max_salt, max_output, max_memory,
                                 max_threads, max_cpu, status);
    if (!w.created) return NULL;
    w.kind = PW_CREATE;
    run(&w);
    *status = w.status;
    return w.status == PW_OK ? w.created : NULL;
}

void *__k_cap_pwkdf_new(int *status) {
    pw_work w;
    if (!status) return NULL;
    memset(&w, 0, sizeof(w));
    w.kind = PW_CAPABILITY;
    run(&w);
    *status = w.status;
    return w.caps;
}

unsigned int __k_cap_pwkdf_count(const pw_caps *caps) { return (unsigned int)caps->count; }
int __k_cap_pwkdf_kind(const pw_caps *caps, unsigned int i) { return caps->entries[i].kind; }
int __k_cap_pwkdf_compatibility(const pw_caps *caps, unsigned int i) {
    return caps->entries[i].compatibility;
}
unsigned int __k_cap_pwkdf_version(const pw_caps *caps, unsigned int i) {
    return caps->entries[i].version;
}
unsigned int __k_cap_pwkdf_digest_size(const pw_caps *caps, unsigned int i) {
    return (unsigned int)strlen(caps->entries[i].digest);
}
void __k_cap_pwkdf_digest_copy(const pw_caps *caps, unsigned int i, unsigned char *out) {
    memcpy(out, caps->entries[i].digest, strlen(caps->entries[i].digest) + 1);
}

int __k_pwkdf_check(const pwkdf *h, unsigned long password, unsigned long salt,
                    unsigned long output) {
    if (!h) return PW_INVALID;
    return validate_inputs(h, password, salt, output);
}

int __k_pwkdf_derive(const pwkdf *h, const unsigned char *password, unsigned long password_length,
                     const unsigned char *salt, unsigned long salt_length,
                     unsigned char *out, unsigned long length) {
    pw_work w;
    int st;
    if (!h) return PW_INVALID;
    st = validate_inputs(h, password_length, salt_length, length);
    if (st == PW_OK && ((password_length && !password) || (salt_length && !salt) || !out))
        st = PW_INVALID;
    if (st != PW_OK) {
        if (out && length) OPENSSL_cleanse(out, (size_t)length);
        return st;
    }
    memset(&w, 0, sizeof(w));
    w.kind = PW_DERIVE;
    w.algorithm = h;
    w.password = password;
    w.password_length = (size_t)password_length;
    w.salt = salt;
    w.salt_length = (size_t)salt_length;
    w.output = out;
    w.output_length = (size_t)length;
    run(&w);
    if (w.status != PW_OK) OPENSSL_cleanse(out, (size_t)length);
    return w.status;
}
