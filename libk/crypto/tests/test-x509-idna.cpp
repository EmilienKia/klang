/*
 * K Language crypto internationalized DNS name tests
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */

#include <catch2/catch_all.hpp>

#include <memory>
#include <string>

#include "crypto_test_helpers.hpp"

namespace {

// Every function returns a bit mask; each case behaves the same in builds with and without ICU
// by checking the outcome that build must give (values, or CryptoUnsupportedException).
const char* kBody = R"K(
    module __x509_idna_test__;
    import k::crypto;

    instant(seconds: long) : k::time::Instant {
        return k::time::Instant::fromPosixTimestamp(k::time::PosixTimestamp::ofSeconds(seconds));
    }
    name(commonName: const String&) : X509Name! throws(CryptoException) {
        builder: X509NameBuilder;
        builder.commonName(commonName);
        return builder.build();
    }
    usage(bit: X509KeyUsageBit) : X509KeyUsage {
        value: X509KeyUsage = X509KeyUsage::none();
        return value.with(bit);
    }

    // 1 the policy accepted the certificate, 0 the policy refused it, -1 the host name was refused
    // when set, -2 any other failure.
    identity(san: const String&, host: const String&, international: bool) : int {
        try {
            caPair: EdKeyPair! = EdKeyPair::ed25519();
            caKey: EdPrivateKey! = caPair.privateKey();
            leafPair: EdKeyPair! = EdKeyPair::ed25519();
            leafPub: EdPublicKey! = leafPair.publicKey();
            ca: X509CertificateBuilder! = new X509CertificateBuilder();
            caName: X509Name! = name(String("IDNA CA"));
            ca.subject(caName);
            ca.validity(instant(1700000000L), instant(4102444800L));
            ca.certificateAuthority(0u);
            ca.keyUsage(usage(X509KeyUsageBit::KeyCertSign));
            root: X509Certificate! = ca.selfSignEdDsa(caKey);
            leaf: X509CertificateBuilder! = new X509CertificateBuilder();
            leafName: X509Name! = name(String("leaf"));
            leaf.subject(leafName);
            leaf.validity(instant(1700000000L), instant(2000000000L));
            leaf.endEntity();
            leaf.keyUsage(usage(X509KeyUsageBit::DigitalSignature));
            leaf.subjectPublicKey(leafPub);
            sans: X509GeneralNamesBuilder;
            sans.addDns(san);
            names: X509GeneralNames! = sans.build();
            leaf.subjectAltNames(names, false);
            issued: X509Certificate! = leaf.signEdDsa(root, caKey);
            p: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(instant(1800000000L));
            try {
                if (international) p.expectInternationalizedDnsName(host);
                else p.expectDnsName(host);
            } catch (e: CryptoException&) {
                return -1;
            }
            r: X509DirectCheckResult! = X509DirectCheckResult::evaluate(issued, root, p);
            if (r.satisfiesPolicy()) return 1;
            return 0;
        } catch (e: CryptoException&) {
            return -2;
        }
    }

    // The outcome of converting a name: 0 converted to the expected text, 1 Malformed, 2 Unsupported,
    // 3 Limit, 4 other text, 5 other failure.
    asciiOutcome(input: const String&, expected: const String&) : int {
        try {
            if (X509DnsName::toAscii(input) == expected) return 0;
            return 4;
        } catch (e: CryptoMalformedInputException&) {
            return 1;
        } catch (e: CryptoUnsupportedException&) {
            return 2;
        } catch (e: CryptoLimitException&) {
            return 3;
        } catch (e: CryptoException&) {
            return 5;
        }
    }

    // Outcome expected of one conversion in this build: icu when ICU is available, else Unsupported.
    wanted(withIcu: int) : int {
        if (X509DnsName::isAvailable()) return withIcu;
        return 2;
    }
    asciiIs(input: const String&, expected: const String&) : bool {
        return asciiOutcome(input, expected) == wanted(0);
    }
    asciiRefused(input: const String&) : bool {
        return asciiOutcome(input, String("x")) == wanted(1);
    }

    // 1 U-labels, mixed case, NFD, ideographic stop and mixed A-label/U-label input convert to the same
    // A-label, 2 non-transitional sharp s, 4 toUnicode, 8 refusals (empty, empty label, root label,
    // wildcard, underscore, space, hyphens, unassigned, bidi, ContextJ, invalid A-label, long label),
    // 16 strict A-label check, 32 capability and Unsupported agree
    conversionTest() : int {
        result: int = 0;
        bcher: String = String("xn--bcher-kva.example");
        if (asciiIs(String("b\u00fccher.example"), bcher) && asciiIs(String("B\u00dcCHER.Example"), bcher) &&
            asciiIs(String("bu\u0308cher.example"), bcher) && asciiIs(String("b\u00fccher\u3002example"), bcher) &&
            asciiIs(String("XN--BCHER-KVA.example"), bcher) && asciiIs(String("example.org"), String("example.org")) &&
            asciiIs(String("Example.ORG"), String("example.org"))) result = result | 1;
        if (asciiIs(String("fa\u00df.de"), String("xn--fa-hia.de"))) result = result | 2;
        try {
            if (X509DnsName::toUnicode(bcher) == String("b\u00fccher.example") &&
                X509DnsName::toUnicode(String("B\u00fccher.Example")) == String("b\u00fccher.example")) result = result | 4;
        } catch (e: CryptoUnsupportedException&) {
            if (!X509DnsName::isAvailable()) result = result | 4;
        } catch (e: CryptoException&) {
            result = result | 0;
        }
        if (asciiRefused(String("")) && asciiRefused(String("a..b")) && asciiRefused(String("example.org.")) &&
            asciiRefused(String("*.example.org")) && asciiRefused(String("a_b.example")) &&
            asciiRefused(String("a b.example")) && asciiRefused(String("-a.example")) &&
            asciiRefused(String("a-.example")) && asciiRefused(String("ab--c.example")) &&
            asciiRefused(String("a\u0378.example")) && asciiRefused(String("\u05d0a.example")) &&
            asciiRefused(String("a\u200db.example")) && asciiRefused(String("xn--0.example")) &&
            asciiRefused(String("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.example"))) result = result | 8;
        try {
            if (X509DnsName::isValidAscii(String("XN--BCHER-KVA.example")) &&
                X509DnsName::isValidAscii(String("example.org")) &&
                !X509DnsName::isValidAscii(String("xn--0.example")) &&
                !X509DnsName::isValidAscii(String("b\u00fccher.example")) &&
                !X509DnsName::isValidAscii(String("a_b.example"))) result = result | 16;
        } catch (e: CryptoUnsupportedException&) {
            if (!X509DnsName::isAvailable()) result = result | 16;
        } catch (e: CryptoException&) {
            result = result | 0;
        }
        unsupported: bool = false;
        try {
            X509DnsName::toAscii(String("example.org"));
        } catch (e: CryptoUnsupportedException&) {
            unsupported = true;
        } catch (e: CryptoException&) {
            unsupported = false;
        }
        if (unsupported == !X509DnsName::isAvailable()) result = result | 32;
        return result;
    }

    // Identity outcome expected in this build: icu when ICU is available, -1 (name refused) otherwise.
    idn(san: const String&, host: const String&, withIcu: int) : bool {
        want: int = -1;
        if (X509DnsName::isAvailable()) want = withIcu;
        return identity(san, host, true) == want;
    }

    // 1 U-label, mixed-case and A-label hosts match an A-label SAN, 2 a wildcard SAN covers one label,
    // 4 a different host, a different wildcard span and an invalid host are refused, 8 an uppercase
    // A-label SAN matches, 16 no ICU never approximates, even for ASCII hosts,
    // 32 a refused name leaves the previous requirement unchanged, 64 the strict API is unchanged
    identityTest() : int {
        result: int = 0;
        san: String = String("xn--bcher-kva.example.org");
        if (idn(san, String("b\u00fccher.example.org"), 1) && idn(san, String("B\u00dcCHER.Example.ORG"), 1) &&
            idn(san, san, 1)) result = result | 1;
        wild: String = String("*.example.org");
        if (idn(wild, String("b\u00fccher.example.org"), 1) && idn(wild, String("xn--bcher-kva.example.org"), 1) &&
            idn(wild, String("a.b\u00fccher.example.org"), 0)) result = result | 2;
        if (idn(san, String("b\u00fcchez.example.org"), 0) && idn(san, String("example.org"), 0) &&
            idn(san, String("*.example.org"), -1) && idn(san, String("b\u00fccher.example.org."), -1) &&
            idn(san, String("b\u00fc_cher.example.org"), -1)) result = result | 4;
        if (idn(String("XN--BCHER-KVA.EXAMPLE.ORG"), String("b\u00fccher.example.org"), 1)) result = result | 8;
        unsupported: bool = false;
        try {
            p: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(instant(1800000000L));
            p.expectInternationalizedDnsName(String("example.org"));
        } catch (e: CryptoUnsupportedException&) {
            unsupported = true;
        } catch (e: CryptoException&) {
            unsupported = false;
        }
        if (unsupported == !X509DnsName::isAvailable()) result = result | 16;
        try {
            p: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(instant(1800000000L));
            p.expectDnsName(String("a.example.org"));
            try {
                p.expectInternationalizedDnsName(String("a_b.example.org"));
            } catch (e: CryptoException&) {
                result = result | 0;
            }
            if (p.hasDnsName()) result = result | 32;
        } catch (e: CryptoException&) {
            result = result | 0;
        }
        refusedUnicode: bool = false;
        try {
            q: X509DirectCheckPolicy! = X509DirectCheckPolicy::atTime(instant(1800000000L));
            q.expectDnsName(String("b\u00fccher.example.org"));
        } catch (e: CryptoInvalidInputException&) {
            refusedUnicode = true;
        } catch (e: CryptoException&) {
            refusedUnicode = false;
        }
        // The strict path never converts and keeps its ASCII behavior, including underscores and
        // an invalid A-label that is only compared as text.
        if (refusedUnicode && identity(String("a_b.example.org"), String("A_B.example.org"), false) == 1 &&
            identity(String("xn--0.example.org"), String("xn--0.example.org"), false) == 1 &&
            identity(san, String("b\u00fccher.example.org"), false) == -1) result = result | 64;
        return result;
    }
)K";

struct Harness {
    std::unique_ptr<k::model::gen::jit> jit;
    Harness() {
        static const std::string source = std::string("    ") + kBody;
        jit = gen_jit_with_crypto(source);
    }
};

Harness& harness() {
    static Harness h;
    return h;
}

int run(const char* name) {
    auto& h = harness();
    REQUIRE(h.jit);
    auto fn = h.jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

}  // namespace

TEST_CASE("X.509 DNS names convert deterministically between U-label and A-label forms",
          "[crypto][x509][idna]") {
    CHECK(run("conversionTest") == 63);
}

TEST_CASE("X.509 direct checks match internationalized host names only through the opt-in policy",
          "[crypto][x509][idna][verify]") {
    CHECK(run("identityTest") == 127);
}
