/*
 * Native tests of the OpenSSH key serialization helper (src/serialization_ssh.c).
 *
 * Fixtures were produced by OpenSSH ssh-keygen (-a 4 -Z aes256-ctr for the
 * encrypted ones, passphrase "klang-pass").
 */

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <sys/stat.h>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <openssl/err.h>
#include <openssl/evp.h>

extern "C" {
#include "../src/serialization_ssh.h"
}

namespace {

struct PkeyDel { void operator()(EVP_PKEY *k) const { EVP_PKEY_free(k); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyDel>;

struct Buf {
    uint8_t *p = nullptr;
    size_t n = 0;
    ~Buf() { klang_ssh_free(p, n); }
    std::string str() const { return std::string(reinterpret_cast<char *>(p), n); }
};

const uint8_t *U(const std::string &s) { return reinterpret_cast<const uint8_t *>(s.data()); }

const char *const kPass = "klang-pass";
size_t passLen() { return std::strlen(kPass); }

const std::string kEdClear = R"(-----BEGIN OPENSSH PRIVATE KEY-----
b3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQAAAAAAAAABAAAAMwAAAAtzc2gtZW
QyNTUxOQAAACA093kJev/oECDe9j6b/9+QJlRFVfRxNxfpt5B0chQ24wAAAJCKU7u8ilO7
vAAAAAtzc2gtZWQyNTUxOQAAACA093kJev/oECDe9j6b/9+QJlRFVfRxNxfpt5B0chQ24w
AAAEA531KezdUbYr7UB74BObmOi3oXAXRvki3JwX3uGv/d1jT3eQl6/+gQIN72Ppv/35Am
VEVV9HE3F+m3kHRyFDbjAAAADWtsYW5nLWVkMjU1MTk=
-----END OPENSSH PRIVATE KEY-----
)";
const std::string kEdClearPub =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDT3eQl6/+gQIN72Ppv/35AmVEVV9HE3F+m3kHRyFDbj klang-ed25519";

const std::string kEdEnc = R"(-----BEGIN OPENSSH PRIVATE KEY-----
b3BlbnNzaC1rZXktdjEAAAAACmFlczI1Ni1jdHIAAAAGYmNyeXB0AAAAGAAAABA/D/oMTB
nSh/uBTSyn/Hm/AAAABAAAAAEAAAAzAAAAC3NzaC1lZDI1NTE5AAAAIOhD2BLKMg/YIn2W
LdPlKxLrUIIGWs/5cTUipmCcZu0gAAAAkMMwS5SMKuaufdAAqXglVMAxQ4osuu68ye/kKe
Kt7OYFQi+rYJPS8thvAHxvIXDX7Uk25FG0nvc1e3ZusOBMehdg5sR1ZI+yndY2JNiyoLhP
SQtOL6vB0orB3oyDVmlnqNAC3AExWK05l0PtJXqZHK0MMc3MYgZBQtdU1JsntzaZkfM2Fv
mrLAQcZFwg3l756w==
-----END OPENSSH PRIVATE KEY-----
)";
const std::string kEdEncPub =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOhD2BLKMg/YIn2WLdPlKxLrUIIGWs/5cTUipmCcZu0g klang-ed-enc";

const std::string kEc256Clear = R"(-----BEGIN OPENSSH PRIVATE KEY-----
b3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQAAAAAAAAABAAAAaAAAABNlY2RzYS
1zaGEyLW5pc3RwMjU2AAAACG5pc3RwMjU2AAAAQQQOXH3tgVcCK89jvkVGF5cvpD/N/JIO
rFHB/Aqs683kefsn/5u6pD6XORHzpWjIWxV5mGrx21H1girsq7VKSmJFAAAAqEGVpItBla
SLAAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABBBA5cfe2BVwIrz2O+
RUYXly+kP838kg6sUcH8CqzrzeR5+yf/m7qkPpc5EfOlaMhbFXmYavHbUfWCKuyrtUpKYk
UAAAAhAMtWvpViU5b5FP+TCi1mfHhXdRrvyCs9xOOJtbpALQ9GAAAAD2tsYW5nLWVjZHNh
YjI1Ng==
-----END OPENSSH PRIVATE KEY-----
)";
const std::string kEc256ClearPub =
    "ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABBBA5cfe2BVwIrz2O+RUYXly+kP838kg6sUcH8CqzrzeR5+yf/m7qkPpc5EfOlaMhbFXmYavHbUfWCKuyrtUpKYkU= klang-ecdsab256";

const std::string kEc384Enc = R"(-----BEGIN OPENSSH PRIVATE KEY-----
b3BlbnNzaC1rZXktdjEAAAAACmFlczI1Ni1jdHIAAAAGYmNyeXB0AAAAGAAAABDV5QCcWt
u7142RVzD00WgOAAAABAAAAAEAAACIAAAAE2VjZHNhLXNoYTItbmlzdHAzODQAAAAIbmlz
dHAzODQAAABhBAVNbbMOZFWBu5gQLE6HybOXYG/9ED7yx9Twcf5hz3YhMJW4d2Zzz6kYi3
TpWNLVfOQj6kW/eDItnWfyOUKLb2tvdxY7qsdk58hsUQeqj5aD4drwzHt0LTxRwy+GX982
ggAAAOAZ/HWzJuhjvQ7/3dwdR8zg0SFbWUadGMwaTZcrmlksz1S9D7+ks2eXd46o8Y8aKm
MQdWq8M3gp2d6DgvpJBBB/71GGTl2MJSHlqcspEZTDRUXjXBDMvJiqd29OOZDgdoqJIZd5
/Uj6pPkmb6kVMzDU664T6UKqTWlrTOyxFT/POnUi01zfHW4NQVzVykjIHkq2G3QMnwHlmp
o2n0u/JaUClKwxJd+/D5XT7TbhkuUSNuwd4me54PzAdgbF9y1bXNbCufGNxrwhPnHfqae9
Tx17Ib14tHkJLR4j9yt1U86t7w==
-----END OPENSSH PRIVATE KEY-----
)";
const std::string kEc384EncPub =
    "ecdsa-sha2-nistp384 AAAAE2VjZHNhLXNoYTItbmlzdHAzODQAAAAIbmlzdHAzODQAAABhBAVNbbMOZFWBu5gQLE6HybOXYG/9ED7yx9Twcf5hz3YhMJW4d2Zzz6kYi3TpWNLVfOQj6kW/eDItnWfyOUKLb2tvdxY7qsdk58hsUQeqj5aD4drwzHt0LTxRwy+GX982gg== klang-ec-enc";

const std::string kEc521Clear = R"(-----BEGIN OPENSSH PRIVATE KEY-----
b3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQAAAAAAAAABAAAArAAAABNlY2RzYS
1zaGEyLW5pc3RwNTIxAAAACG5pc3RwNTIxAAAAhQQBtd7hs5/6mJz/3PYaiqUvaxdG9bkr
ceKlafLfzawBLWCvtdlIem/oAflYaxH5F3ZB/+goIFcVfD3qkocx+/3ULu4A7+xFMJPjJR
lEcSr6YTEOMt/hGX9dRtqp6WWeZSjin34wP5dh6NJ9ViWmLx4yCU+f6zwfgP96lRx1zjVS
z0Zg5FgAAAEQnmOujp5jro4AAAATZWNkc2Etc2hhMi1uaXN0cDUyMQAAAAhuaXN0cDUyMQ
AAAIUEAbXe4bOf+pic/9z2GoqlL2sXRvW5K3HipWny382sAS1gr7XZSHpv6AH5WGsR+Rd2
Qf/oKCBXFXw96pKHMfv91C7uAO/sRTCT4yUZRHEq+mExDjLf4Rl/XUbaqellnmUo4p9+MD
+XYejSfVYlpi8eMglPn+s8H4D/epUcdc41Us9GYORYAAAAQgHiN8bY9oRnEXuPKcZM+OHx
X9um8P6AeCwb8iPQ82SmAVJeLjJoooc8moJrMLPMwAUKwApJ35XVZWNxVvbnBGGuCQAAAA
9rbGFuZy1lY2RzYWI1MjEBAgM=
-----END OPENSSH PRIVATE KEY-----
)";
const std::string kEc521ClearPub =
    "ecdsa-sha2-nistp521 AAAAE2VjZHNhLXNoYTItbmlzdHA1MjEAAAAIbmlzdHA1MjEAAACFBAG13uGzn/qYnP/c9hqKpS9rF0b1uStx4qVp8t/NrAEtYK+12Uh6b+gB+VhrEfkXdkH/6CggVxV8PeqShzH7/dQu7gDv7EUwk+MlGURxKvphMQ4y3+EZf11G2qnpZZ5lKOKffjA/l2Ho0n1WJaYvHjIJT5/rPB+A/3qVHHXONVLPRmDkWA== klang-ecdsab521";

const std::string kRsaEc = R"(-----BEGIN OPENSSH PRIVATE KEY-----
b3BlbnNzaC1rZXktdjEAAAAACmFlczI1Ni1jdHIAAAAGYmNyeXB0AAAAGAAAABComD/GeT
djilURrr8+tHThAAAABAAAAAEAAAEXAAAAB3NzaC1yc2EAAAADAQABAAABAQD4XyZOjtFE
1TYpO4ApSH0+iGxqe7jjrCjf1C+CMY21QjTDBbjuf26TlwXb1EwOYZ+BvScfHkweVOaGCz
NGzrwLJj29TPZzsxQ7Yo527NfPs1erw+ZXHqE0W4b3jpchStFotftleY4q4hGH003is+XA
5eIxFGb8x+mjHs8TvYV9sNG8qwwcvYu2ceCfhOZr54v8lwpo9vRCHW+6kzeh1fL5Oss82t
PMXBKag1jIIhimwtyOwrGhxo+0bG3mqMs+V6+S/ToifkSoy5IoC5mXOXUgNmMw8nz0YOUd
oy10J6KE30URJwxVvJ+r0UV9asFOUfDgsc+oVLeot/082d8U9p27AAAD0PmCdAf4pbU3U1
UkmNxRKiR3cqSC4Znh/RpKFai21rDgG61OoRqvJSHcMUlKI5i2jEREzrNmvR11STl4ILGM
nYsXAaW604+l57CwCumWHPK/8b7CqReXhXJMo7hsMpaCaOxwN3YkTljQgSyTXd/ubRn17p
2ib/TfJDRaMYBnLqyc8n8+crH0268hppmdg7d6pssqL6MAd3ysC2qSeZXfU870H9NyRRO5
TZ2a6GN63rLdq4z8lMqVoRAYffYQdCd73HQAwrFtCf9D58gCXNjjPICoeyeqj9WokoSh0i
F2OpHgYfyksdTxRHoMH9higBSmm03ga/MMRne89aQ8LL5cIzR+nEbxJ2pGFY2bdZ5fWz5j
SO/ViszxBfBXN9MbAk1AhkPTYQTh/A5MN6tBsbeZn1AZNUQBxobkDlZZa4LAu6cH/GVi2g
vltnAtN/MAtCASYzRale6Auw41MGg2llKQBbtU/b2LJSwTlVdd7paacCX2raFr7Hkn4wHQ
FrwzR+NRvreE7QyhZMNZfcXnc+Joq3eftLotbV8Q3J1xeuYjJyOY3dyzYYG4KFGRuWVMlN
avXwuaXqIc+R7xks6doPFviuBaFlWv2meF3DiVnHRNmcRzTp/uVCKvi7KbKXIM2sic9r+J
A6KMS1o9g8e8Dc3J8QBXWWU0cOXPRAzhhxmbLiHt/kkJnDfdufPNkSh+5NBXjgOAtVwhwq
RWVN+c9k411fDUg7vtMYFCOispSUCkY4lpXWEniTDz5JIgRhzXqrGQLHpE+LAC7Iwfvzt5
WTnWc/bwENMWmfrMqxFt4lrW5yXJQEKFxZgWQ6iTxjk85eY8/7LOLQl74VWTlZ3Yzbt0Do
vQ4VL+aQgyfGIl9HdmJke37Ip28GBBbFY70JMtf0BKoXMTKnoSaGETvjpH8RDuNBI1U0Sl
O2Z+Pm4jI3UazU/nkr5trO72WSCXHCN1VQldoPkoQ3iVPFZWvrh7TC1vZZnnmkqnXmKTjx
8CVuY0LeNGBXpPrwCGDvWG+wXBe8Pm63qlWbxN206ElX+PCpJVXTpfoNiIK54dKXQxcRXn
tPchELe7gUOMLzGubHokVEiwfY3mI9b/a6cd37yyhjx5OGuF2NWa0kFWATp/Ngz2i4bzkH
36sbTxo28Fq4ObwwwINnWzdQ0tIB4wp8bq4Rp00K/bHSlOh/hucAsekKGZ3afPc2zl+gEX
bHZAWJfszp5yMYEuBoeYeDUYRwzeLodERjXzkW3tctJEgzqefIB53RzNNUaeHGmACY2els
Mf0KvOQxl/Y3wGQ0u+M1aPV/2f6gw=
-----END OPENSSH PRIVATE KEY-----
)";
const std::string kRsaEncPub =
    "ssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAABAQD4XyZOjtFE1TYpO4ApSH0+iGxqe7jjrCjf1C+CMY21QjTDBbjuf26TlwXb1EwOYZ+BvScfHkweVOaGCzNGzrwLJj29TPZzsxQ7Yo527NfPs1erw+ZXHqE0W4b3jpchStFotftleY4q4hGH003is+XA5eIxFGb8x+mjHs8TvYV9sNG8qwwcvYu2ceCfhOZr54v8lwpo9vRCHW+6kzeh1fL5Oss82tPMXBKag1jIIhimwtyOwrGhxo+0bG3mqMs+V6+S/ToifkSoy5IoC5mXOXUgNmMw8nz0YOUdoy10J6KE30URJwxVvJ+r0UV9asFOUfDgsc+oVLeot/082d8U9p27 klang-rsa-enc";

Pkey parsePubText(const std::string &line)
{
    EVP_PKEY *k = nullptr;
    REQUIRE(klang_ssh_public_parse_text(U(line), line.size(), nullptr, &k, nullptr, nullptr, nullptr) ==
            KLANG_SSH_OK);
    return Pkey(k);
}

int decode(const std::string &file, const char *pw, size_t pwl, Pkey &priv, Pkey *pub = nullptr,
           std::string *comment = nullptr, klang_ssh_info *info = nullptr,
           const klang_ssh_limits *limits = nullptr)
{
    EVP_PKEY *k = nullptr, *p = nullptr;
    uint8_t *cm = nullptr;
    size_t cml = 0;
    int rc = klang_ssh_private_decode(U(file), file.size(), reinterpret_cast<const uint8_t *>(pw), pwl,
                                      limits, &k, &p, &cm, &cml, info);
    priv.reset(k);
    if (pub) pub->reset(p); else EVP_PKEY_free(p);
    if (comment) *comment = std::string(reinterpret_cast<char *>(cm), cml);
    klang_ssh_free(cm, cml);
    if (rc != KLANG_SSH_OK) {
        REQUIRE(k == nullptr);
        REQUIRE(p == nullptr);
    }
    return rc;
}

Pkey generate(const char *type, const char *param)
{
    EVP_PKEY *k = nullptr;
    if (std::strcmp(type, "RSA") == 0)
        k = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", (size_t)2048);
    else if (param)
        k = EVP_PKEY_Q_keygen(nullptr, nullptr, type, param);
    else
        k = EVP_PKEY_Q_keygen(nullptr, nullptr, type);
    REQUIRE(k != nullptr);
    return Pkey(k);
}

} // namespace

TEST_CASE("OpenSSH public text parse and re-encode", "[crypto][ssh]")
{
    const std::string *lines[] = { &kEdClearPub, &kEc256ClearPub, &kEc521ClearPub, &kRsaEncPub };
    for (const std::string *line : lines) {
        klang_ssh_info info{};
        EVP_PKEY *k = nullptr;
        uint8_t *cm = nullptr;
        size_t cml = 0;
        REQUIRE(klang_ssh_public_parse_text(U(*line), line->size(), nullptr, &k, &info, &cm, &cml) ==
                KLANG_SSH_OK);
        Pkey key(k);
        CHECK(info.key_type != 0);
        CHECK(cml > 0);

        Buf text;
        REQUIRE(klang_ssh_public_encode(key.get(), 1, cm, cml, nullptr, &text.p, &text.n) == KLANG_SSH_OK);
        CHECK(text.str() == *line);
        klang_ssh_free(cm, cml);

        Buf blob;
        REQUIRE(klang_ssh_public_encode(key.get(), 0, nullptr, 0, nullptr, &blob.p, &blob.n) == KLANG_SSH_OK);
        EVP_PKEY *k2 = nullptr;
        REQUIRE(klang_ssh_public_parse_blob(blob.p, blob.n, nullptr, &k2, nullptr) == KLANG_SSH_OK);
        Pkey key2(k2);
        CHECK(EVP_PKEY_eq(key.get(), key2.get()) == 1);
    }
}

TEST_CASE("OpenSSH public text strictness", "[crypto][ssh]")
{
    EVP_PKEY *k = nullptr;
    auto parse = [&](const std::string &s) {
        k = nullptr;
        int rc = klang_ssh_public_parse_text(U(s), s.size(), nullptr, &k, nullptr, nullptr, nullptr);
        Pkey guard(k);
        if (rc != KLANG_SSH_OK) CHECK(k == nullptr);
        return rc;
    };
    CHECK(parse(kEdClearPub + "\n") == KLANG_SSH_OK);
    CHECK(parse(kEdClearPub + "\n" + kEdClearPub + "\n") == KLANG_SSH_INVALID);
    CHECK(parse("command=\"x\" " + kEdClearPub) == KLANG_SSH_UNSUPPORTED);
    CHECK(parse("ssh-dss AAAA") == KLANG_SSH_UNSUPPORTED);
    CHECK(parse("ssh-ed25519") == KLANG_SSH_INVALID);
    CHECK(parse("ssh-rsa" + kEdClearPub.substr(11)) == KLANG_SSH_INVALID); // type mismatch
    CHECK(parse("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDT3eQl6/+gQIN72Ppv/35AmVEVV9HE3F+m3kHRyFDb") ==
          KLANG_SSH_INVALID); // truncated base64 / blob
    CHECK(parse("ssh-ed25519 !!!!") == KLANG_SSH_INVALID);
    CHECK(parse("") == KLANG_SSH_ARGUMENT);
}

TEST_CASE("OpenSSH public blob rejects malformed input", "[crypto][ssh]")
{
    Buf blob;
    Pkey key = parsePubText(kEdClearPub);
    REQUIRE(klang_ssh_public_encode(key.get(), 0, nullptr, 0, nullptr, &blob.p, &blob.n) == KLANG_SSH_OK);
    std::vector<uint8_t> v(blob.p, blob.p + blob.n);
    EVP_PKEY *k = nullptr;

    CHECK(klang_ssh_public_parse_blob(v.data(), v.size() - 1, nullptr, &k, nullptr) == KLANG_SSH_INVALID);
    CHECK(k == nullptr);
    v.push_back(0);
    CHECK(klang_ssh_public_parse_blob(v.data(), v.size(), nullptr, &k, nullptr) == KLANG_SSH_INVALID);
    CHECK(k == nullptr);

    klang_ssh_limits small{};
    small.max_input = 8;
    CHECK(klang_ssh_public_parse_blob(blob.p, blob.n, &small, &k, nullptr) == KLANG_SSH_LIMIT);
}

TEST_CASE("OpenSSH inspect reports cost before any password", "[crypto][ssh]")
{
    klang_ssh_info info{};
    EVP_PKEY *pub = nullptr;
    REQUIRE(klang_ssh_private_inspect(U(kEdEnc), kEdEnc.size(), nullptr, &info, &pub) == KLANG_SSH_OK);
    Pkey pubKey(pub);
    CHECK(info.encrypted == 1);
    CHECK(info.cipher == KLANG_SSH_CIPHER_AES256_CTR);
    CHECK(info.kdf == KLANG_SSH_KDF_BCRYPT);
    CHECK(info.rounds == 4);
    CHECK(info.salt_len == 16);
    CHECK(info.key_type == KLANG_SSH_ED25519);
    CHECK(EVP_PKEY_eq(pubKey.get(), parsePubText(kEdEncPub).get()) == 1);

    REQUIRE(klang_ssh_private_inspect(U(kEc384Enc), kEc384Enc.size(), nullptr, &info, nullptr) == KLANG_SSH_OK);
    CHECK(info.key_type == KLANG_SSH_ECDSA);
    CHECK(info.bits == 384);

    REQUIRE(klang_ssh_private_inspect(U(kRsaEc), kRsaEc.size(), nullptr, &info, nullptr) == KLANG_SSH_OK);
    CHECK(info.key_type == KLANG_SSH_RSA);
    CHECK(info.bits == 2048);

    REQUIRE(klang_ssh_private_inspect(U(kEdClear), kEdClear.size(), nullptr, &info, nullptr) == KLANG_SSH_OK);
    CHECK(info.encrypted == 0);
    CHECK(info.rounds == 0);

    klang_ssh_limits low{};
    low.max_rounds = 2;
    CHECK(klang_ssh_private_inspect(U(kEdEnc), kEdEnc.size(), &low, &info, nullptr) == KLANG_SSH_LIMIT);
    low = {};
    low.min_rsa_bits = 4096;
    CHECK(klang_ssh_private_inspect(U(kRsaEc), kRsaEc.size(), &low, &info, nullptr) == KLANG_SSH_LIMIT);
}

TEST_CASE("OpenSSH decodes ssh-keygen cleartext private files", "[crypto][ssh]")
{
    struct Case { const std::string *file, *pub; const char *comment; };
    const Case cases[] = { { &kEdClear, &kEdClearPub, "klang-ed25519" },
                           { &kEc256Clear, &kEc256ClearPub, "klang-ecdsab256" },
                           { &kEc521Clear, &kEc521ClearPub, "klang-ecdsab521" } };
    for (const Case &c : cases) {
        Pkey priv, pub;
        std::string comment;
        klang_ssh_info info{};
        REQUIRE(decode(*c.file, nullptr, 0, priv, &pub, &comment, &info) == KLANG_SSH_OK);
        CHECK(comment == c.comment);
        CHECK(info.encrypted == 0);
        Pkey expected = parsePubText(*c.pub);
        CHECK(EVP_PKEY_eq(priv.get(), expected.get()) == 1);
        CHECK(EVP_PKEY_eq(pub.get(), expected.get()) == 1);
        // The public output is public-only: it cannot be re-exported as private.
        Buf out;
        CHECK(klang_ssh_private_encode(pub.get(), nullptr, 0, nullptr, 0, nullptr, 0, 0, nullptr, &out.p,
                                       &out.n) == KLANG_SSH_NOT_PRIVATE);
        CHECK(out.p == nullptr);
    }
}

TEST_CASE("OpenSSH decodes ssh-keygen encrypted private files", "[crypto][ssh]")
{
    struct Case { const std::string *file, *pub; };
    const Case cases[] = { { &kEdEnc, &kEdEncPub }, { &kEc384Enc, &kEc384EncPub }, { &kRsaEc, &kRsaEncPub } };
    for (const Case &c : cases) {
        Pkey priv, pub;
        klang_ssh_info info{};
        REQUIRE(decode(*c.file, kPass, passLen(), priv, &pub, nullptr, &info) == KLANG_SSH_OK);
        CHECK(info.encrypted == 1);
        Pkey expected = parsePubText(*c.pub);
        CHECK(EVP_PKEY_eq(priv.get(), expected.get()) == 1);
        CHECK(EVP_PKEY_eq(pub.get(), expected.get()) == 1);

        Pkey none;
        CHECK(decode(*c.file, nullptr, 0, none) == KLANG_SSH_NEED_PASSWORD);
        CHECK(decode(*c.file, "wrong-pass", 10, none) == KLANG_SSH_AUTH);
        CHECK(decode(*c.file, "klang-pass\0", 11, none) == KLANG_SSH_AUTH);
        CHECK(decode(*c.file, "", 0, none) == KLANG_SSH_ARGUMENT);
        klang_ssh_limits lim{};
        lim.max_password = 4;
        CHECK(decode(*c.file, kPass, passLen(), none, nullptr, nullptr, nullptr, &lim) == KLANG_SSH_LIMIT);
    }
}

TEST_CASE("OpenSSH private encode/decode roundtrips", "[crypto][ssh]")
{
    struct Case { const char *type; const char *param; };
    const Case cases[] = { { "RSA", nullptr }, { "EC", "P-256" }, { "EC", "P-384" },
                           { "EC", "P-521" }, { "ED25519", nullptr } };
    const uint8_t salt[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    const uint8_t binPass[6] = { 'a', 0x00, 0xff, 'b', 0x80, 'c' };
    const std::string comment = "roundtrip comment";

    for (const Case &c : cases) {
        INFO(c.type << " " << (c.param ? c.param : ""));
        Pkey key = generate(c.type, c.param);

        Buf clear;
        REQUIRE(klang_ssh_private_encode(key.get(), U(comment), comment.size(), nullptr, 0, nullptr, 0, 0,
                                         nullptr, &clear.p, &clear.n) == KLANG_SSH_OK);
        CHECK(clear.str().rfind("-----BEGIN OPENSSH PRIVATE KEY-----\n", 0) == 0);
        CHECK(clear.str().back() == '\n');
        Pkey back, pub;
        std::string cm;
        REQUIRE(decode(clear.str(), nullptr, 0, back, &pub, &cm) == KLANG_SSH_OK);
        CHECK(cm == comment);
        CHECK(EVP_PKEY_eq(key.get(), back.get()) == 1);
        CHECK(EVP_PKEY_eq(key.get(), pub.get()) == 1);

        Buf enc;
        REQUIRE(klang_ssh_private_encode(key.get(), U(comment), comment.size(), binPass, sizeof binPass, salt,
                                         sizeof salt, 4, nullptr, &enc.p, &enc.n) == KLANG_SSH_OK);
        klang_ssh_info info{};
        REQUIRE(klang_ssh_private_inspect(enc.p, enc.n, nullptr, &info, nullptr) == KLANG_SSH_OK);
        CHECK(info.encrypted == 1);
        CHECK(info.rounds == 4);
        CHECK(info.salt_len == 16);
        Pkey back2;
        REQUIRE(decode(enc.str(), reinterpret_cast<const char *>(binPass), sizeof binPass, back2) ==
                KLANG_SSH_OK);
        CHECK(EVP_PKEY_eq(key.get(), back2.get()) == 1);
        Pkey bad;
        CHECK(decode(enc.str(), reinterpret_cast<const char *>(binPass), 2, bad) == KLANG_SSH_AUTH);

        // Public export from the private key matches the decoded public output.
        Buf text;
        REQUIRE(klang_ssh_public_encode(key.get(), 1, nullptr, 0, nullptr, &text.p, &text.n) == KLANG_SSH_OK);
        CHECK(text.str().find(' ') != std::string::npos);
        CHECK(text.str().find("PRIVATE") == std::string::npos);
    }
}

TEST_CASE("OpenSSH encode argument and family validation", "[crypto][ssh]")
{
    const uint8_t salt[16] = {};
    Pkey ed = generate("ED25519", nullptr);
    Buf out;
    CHECK(klang_ssh_private_encode(ed.get(), nullptr, 0, U(std::string("pw")), 2, salt, 4, 4, nullptr, &out.p,
                                   &out.n) == KLANG_SSH_ARGUMENT);
    CHECK(klang_ssh_private_encode(ed.get(), nullptr, 0, U(std::string("pw")), 2, salt, 16, 0, nullptr,
                                   &out.p, &out.n) == KLANG_SSH_LIMIT);
    CHECK(klang_ssh_private_encode(ed.get(), nullptr, 0, U(std::string("pw")), 0, salt, 16, 4, nullptr,
                                   &out.p, &out.n) == KLANG_SSH_ARGUMENT);
    CHECK(out.p == nullptr);

    Pkey k1 = generate("EC", "secp256k1");
    CHECK(klang_ssh_public_encode(k1.get(), 1, nullptr, 0, nullptr, &out.p, &out.n) == KLANG_SSH_UNSUPPORTED);
    CHECK(klang_ssh_private_encode(k1.get(), nullptr, 0, nullptr, 0, nullptr, 0, 0, nullptr, &out.p,
                                   &out.n) == KLANG_SSH_UNSUPPORTED);
    Pkey x = generate("X25519", nullptr);
    CHECK(klang_ssh_public_encode(x.get(), 1, nullptr, 0, nullptr, &out.p, &out.n) == KLANG_SSH_UNSUPPORTED);

    Pkey pub = parsePubText(kEdClearPub);
    CHECK(klang_ssh_private_encode(pub.get(), nullptr, 0, nullptr, 0, nullptr, 0, 0, nullptr, &out.p,
                                   &out.n) == KLANG_SSH_NOT_PRIVATE);
    const std::string bad = "bad\ncomment";
    CHECK(klang_ssh_public_encode(ed.get(), 1, U(bad), bad.size(), nullptr, &out.p, &out.n) ==
          KLANG_SSH_ARGUMENT);
}

TEST_CASE("OpenSSH private file malformed input", "[crypto][ssh]")
{
    Pkey k;
    CHECK(decode("", nullptr, 0, k) == KLANG_SSH_ARGUMENT);
    CHECK(decode("garbage", nullptr, 0, k) == KLANG_SSH_INVALID);
    CHECK(decode(kEdClear.substr(0, kEdClear.size() - 34), nullptr, 0, k) == KLANG_SSH_INVALID); // no footer
    CHECK(decode(kEdClear + "trailing", nullptr, 0, k) == KLANG_SSH_INVALID);
    CHECK(decode(kEdClear.substr(0, 150) + "\n-----END OPENSSH PRIVATE KEY-----\n", nullptr, 0, k) !=
          KLANG_SSH_OK);

    std::string magic = kEdClear;
    magic[36] = 'c';
    CHECK(decode(magic, nullptr, 0, k) == KLANG_SSH_INVALID);

    klang_ssh_limits tiny{};
    tiny.max_input = 64;
    CHECK(decode(kEdClear, nullptr, 0, k, nullptr, nullptr, nullptr, &tiny) == KLANG_SSH_LIMIT);

    // Any single-character corruption in the structural/key part must be rejected.
    const size_t first = 36;
    size_t checked = 0;
    for (size_t i = first; i < first + 250; i += 5) {
        if (kEdClear[i] == '\n') continue;
        std::string m = kEdClear;
        m[i] = m[i] == 'A' ? 'B' : 'A';
        CHECK(decode(m, nullptr, 0, k) != KLANG_SSH_OK);
        ++checked;
    }
    CHECK(checked > 30);

    // Same for an encrypted file: corruption is reported uniformly as wrong credentials.
    for (size_t i = first + 190; i < first + 320; i += 7) {
        if (kEdEnc[i] == '\n') continue;
        std::string m = kEdEnc;
        m[i] = m[i] == 'A' ? 'B' : 'A';
        int rc = decode(m, kPass, passLen(), k);
        CHECK(rc != KLANG_SSH_OK);
    }
}

TEST_CASE("OpenSSH preserves OpenSSL error queue discipline", "[crypto][ssh]")
{
    ERR_clear_error();
    Pkey k;
    CHECK(decode(kEdEnc, "wrong-pass", 10, k) == KLANG_SSH_AUTH);
    CHECK(ERR_peek_error() == 0);
    CHECK(decode("garbage", nullptr, 0, k) == KLANG_SSH_INVALID);
    CHECK(ERR_peek_error() == 0);
}

namespace {

// Runs the external OpenSSH tool on files generated by the native writer.
// Files live in a private subdirectory of the working directory.
struct InteropDir {
    std::filesystem::path dir;
    InteropDir()
    {
        dir = std::filesystem::current_path() / ("ssh-interop-" + std::to_string(getpid()));
        std::filesystem::create_directories(dir);
        chmod(dir.c_str(), 0700);
    }
    ~InteropDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    std::string write(const std::string &name, const std::string &data) const
    {
        std::string path = (dir / name).string();
        {
            std::ofstream f(path, std::ios::binary);
            f.write(data.data(), (std::streamsize)data.size());
        }
        chmod(path.c_str(), 0600);
        return path;
    }
    // Returns the exit status of ssh-keygen -y and its stdout in out.
    int publicOf(const std::string &keyPath, const std::string &pass, std::string &out) const
    {
        std::string outPath = (dir / "out.txt").string();
        std::string cmd = "ssh-keygen -y -P '" + pass + "' -f '" + keyPath + "' > '" + outPath + "' 2>/dev/null";
        int rc = std::system(cmd.c_str());
        std::ifstream f(outPath);
        std::stringstream ss;
        ss << f.rdbuf();
        out = ss.str();
        return rc;
    }
};

std::string firstTwoTokens(const std::string &line)
{
    std::istringstream in(line);
    std::string a, b;
    in >> a >> b;
    return a + " " + b;
}

} // namespace

TEST_CASE("OpenSSH ssh-keygen reads writer output", "[crypto][ssh][interop]")
{
    if (std::system("ssh-keygen -?  >/dev/null 2>&1; test $? -ne 127") != 0) SKIP("ssh-keygen not available");

    InteropDir dir;
    struct Case { const char *type; const char *param; };
    const Case cases[] = { { "RSA", nullptr }, { "EC", "P-256" }, { "EC", "P-384" },
                           { "EC", "P-521" }, { "ED25519", nullptr } };
    const uint8_t salt[16] = { 9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6 };
    const std::string pass = "interop-pass";

    for (const Case &c : cases) {
        INFO(c.type << " " << (c.param ? c.param : ""));
        Pkey key = generate(c.type, c.param);
        Buf expected;
        REQUIRE(klang_ssh_public_encode(key.get(), 1, nullptr, 0, nullptr, &expected.p, &expected.n) ==
                KLANG_SSH_OK);

        Buf clear, enc;
        REQUIRE(klang_ssh_private_encode(key.get(), U(std::string("interop")), 7, nullptr, 0, nullptr, 0, 0,
                                         nullptr, &clear.p, &clear.n) == KLANG_SSH_OK);
        REQUIRE(klang_ssh_private_encode(key.get(), U(std::string("interop")), 7, U(pass), pass.size(), salt,
                                         sizeof salt, 4, nullptr, &enc.p, &enc.n) == KLANG_SSH_OK);

        std::string out;
        std::string clearPath = dir.write("clear_key", clear.str());
        REQUIRE(dir.publicOf(clearPath, "", out) == 0);
        CHECK(firstTwoTokens(out) == firstTwoTokens(expected.str()));

        std::string encPath = dir.write("enc_key", enc.str());
        REQUIRE(dir.publicOf(encPath, pass, out) == 0);
        CHECK(firstTwoTokens(out) == firstTwoTokens(expected.str()));

        // OpenSSH must reject a wrong passphrase for our encrypted output.
        CHECK(dir.publicOf(encPath, "not-the-pass", out) != 0);
    }
}

namespace {

constexpr int kQueued = 15;

void fillQueue()
{
    ERR_clear_error();
    for (int i = 0; i < kQueued; ++i) ERR_raise(ERR_LIB_USER, 100 + i);
    ERR_set_mark();
}

// The 15 caller records and the mark must survive: popping to the mark leaves
// exactly the original codes, oldest first.
void checkQueuePreserved()
{
    CHECK(ERR_pop_to_mark() == 1);
    for (int i = 0; i < kQueued; ++i) {
        INFO("record " << i);
        CHECK(ERR_get_error() == ERR_PACK(ERR_LIB_USER, 0, 100 + i));
    }
    CHECK(ERR_get_error() == 0);
}

} // namespace

TEST_CASE("OpenSSH import failure keeps a full caller error queue", "[crypto][ssh][errors]")
{
    Pkey rsa = generate("RSA", nullptr);
    Buf blob;
    REQUIRE(klang_ssh_public_encode(rsa.get(), 0, nullptr, 0, nullptr, &blob.p, &blob.n) == KLANG_SSH_OK);
    std::vector<uint8_t> evenModulus(blob.p, blob.p + blob.n);
    evenModulus.back() &= 0xfe; // still a well-formed blob, but not a valid modulus

    Pkey ec = generate("EC", "P-256");
    Buf ecBlob;
    REQUIRE(klang_ssh_public_encode(ec.get(), 0, nullptr, 0, nullptr, &ecBlob.p, &ecBlob.n) == KLANG_SSH_OK);
    std::vector<uint8_t> offCurve(ecBlob.p, ecBlob.p + ecBlob.n);
    offCurve.back() ^= 0x01; // point no longer on the curve

    SECTION("RSA modulus rejected")
    {
        fillQueue();
        EVP_PKEY *k = reinterpret_cast<EVP_PKEY *>(0x1);
        CHECK(klang_ssh_public_parse_blob(evenModulus.data(), evenModulus.size(), nullptr, &k, nullptr) !=
              KLANG_SSH_OK);
        CHECK(k == nullptr);
        checkQueuePreserved();
    }

    SECTION("EC point rejected by OpenSSL")
    {
        fillQueue();
        EVP_PKEY *k = reinterpret_cast<EVP_PKEY *>(0x1);
        CHECK(klang_ssh_public_parse_blob(offCurve.data(), offCurve.size(), nullptr, &k, nullptr) ==
              KLANG_SSH_KEY_REJECTED);
        CHECK(k == nullptr);
        CHECK(klang_ssh_last_openssl_error() != 0);
        checkQueuePreserved();
    }

    SECTION("success and decode failures also leave the queue untouched")
    {
        fillQueue();
        EVP_PKEY *k = nullptr;
        REQUIRE(klang_ssh_public_parse_blob(blob.p, blob.n, nullptr, &k, nullptr) == KLANG_SSH_OK);
        Pkey guard(k);
        Pkey priv;
        CHECK(decode(kEdEnc, "wrong-pass", 10, priv) == KLANG_SSH_AUTH);
        CHECK(decode(kEdClear, nullptr, 0, priv) == KLANG_SSH_OK);
        checkQueuePreserved();
    }
}
