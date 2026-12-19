/*
 * Copyright 2026 Emilien Kia
 * Licensed under the Apache License, Version 2.0.
 */
#include <catch2/catch_all.hpp>
#include "crypto_test_helpers.hpp"

TEST_CASE("Traditional PEM K API resolves password and IV without enabling generic legacy loads",
          "[crypto][serialization][legacy]") {
    auto jit = gen_jit_with_crypto(R"K(
        module __crypto_legacy_api__;
        import k::crypto;

        class InputsCallback : public EncryptionInputCallback {
        public:
            calls: int;
            InputsCallback() : calls(0) {}
            override resolve(request: const EncryptionInputRequest&)
                    : EncryptionInputResult! throws(CryptoException) {
                calls = calls + 1;
                if (request.kind() != EncryptionInputKind::Iv) throw CryptoInvalidInputException();
                iv: unsigned byte[]! = new unsigned byte[16u];
                return EncryptionInputResult::provided(SecretBytes::copyOf(iv));
            }
        }

        test() : int {
            try {
                pair: RsaKeyPair! = RsaKeyPair::generate(2048u);
                inputs: EncryptionInputs! = new EncryptionInputs();
                password: SecretBytes! = SecretBytes::utf8(String("legacy-password"));
                inputs.setPassword(password);
                cb: InputsCallback! = new InputsCallback();
                encoded: unsigned byte[]! = TraditionalPemSerialization::exportPrivateEncrypted(
                    pair.privateKey(), Pbes2Cipher::Aes256Cbc, CryptoLoadPolicy::defaults(), inputs, cb);
                if (cb.calls != 1) return 1;
                if (!TraditionalPemSerialization::inspect(encoded, CryptoLoadPolicy::defaults()).encrypted())
                    return 2;
                none: NoEncryptionInputCallback! = new NoEncryptionInputCallback();
                loaded: RsaKeyPair! = TraditionalPemSerialization::loadRsaKeyPair(
                    encoded, CryptoLoadPolicy::defaults(), inputs, none);
                message: unsigned byte[]! = new unsigned byte[3u];
                message[0u] = 1; message[1u] = 2; message[2u] = 3;
                ciphertext: unsigned byte[]! = RsaOaep::encrypt(pair.publicKey(), message);
                if (!Hmac::constantTimeEquals(RsaOaep::decrypt(loaded.privateKey(), ciphertext), message))
                    return 3;
                try {
                    AsymmetricKeySerialization::loadPrivate(encoded, KeyLoadOptions::detect(), inputs);
                } catch (e: CryptoUnsupportedException&) {
                    return 0;
                }
                return 4;
            } catch (e: CryptoException&) {
                return -1;
            }
        }
    )K");
    REQUIRE(jit);
    auto run = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(run);
    CHECK(run() == 0);
}
