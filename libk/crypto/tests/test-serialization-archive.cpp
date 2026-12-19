/*
 * K Language crypto key archive (PKCS#12) and OpenSSH serialization integration tests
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

namespace {

constexpr auto prelude = R"K(
    module __serialization_archive_test__;
    import k::crypto;

    utf(text: const String&) : unsigned byte[]! {
        enc: unsigned byte[]! = text.toUtf8();
        n: unsigned int = enc.size - 1u;
        out: unsigned byte[]! = new unsigned byte[n];
        i: unsigned int = 0u;
        while (i < n) { out[i] = enc[i]; i = i + 1u; }
        return out;
    }
    same(a: const unsigned byte[], b: const unsigned byte[]) : bool {
        if (a.size != b.size) return false;
        i: unsigned int = 0u;
        while (i < a.size) { if (a[i] != b[i]) return false; i = i + 1u; }
        return true;
    }
    startsWith(data: const unsigned byte[], prefix: const String&) : bool {
        p: unsigned byte[]! = utf(prefix);
        if (data.size < p.size) return false;
        i: unsigned int = 0u;
        while (i < p.size) { if (data[i] != p[i]) return false; i = i + 1u; }
        return true;
    }
    endsWith(data: const unsigned byte[], suffix: const String&) : bool {
        p: unsigned byte[]! = utf(suffix);
        if (data.size < p.size) return false;
        off: unsigned int = data.size - p.size;
        i: unsigned int = 0u;
        while (i < p.size) { if (data[off + i] != p[i]) return false; i = i + 1u; }
        return true;
    }
    sec(text: const String&) : SecretBytes! { return SecretBytes::utf8(text); }
    pubBytes(k: const PublicKey&) : unsigned byte[]! throws(CryptoException) { return k.octetParameter(String("pub")); }

    fastP12() : Pkcs12ExportOptions {
        return Pkcs12ExportOptions::defaults().withEncryptionIterations(1000uL).withMacIterations(1000uL);
    }
    bothInputs(enc: const String&, mac: const String&) : EncryptionInputs! {
        inputs: EncryptionInputs! = new EncryptionInputs();
        inputs.set(EncryptionInputKind::Password, sec(enc));
        inputs.set(EncryptionInputKind::IntegrityPassword, sec(mac));
        return inputs;
    }

    // encMode / macMode: 0 provide fixed secret, 1 not provided, 2 cancel, 3 provide empty
    class KindCallback : public EncryptionInputCallback {
    public:
        calls: int;
        exportCalls: int;
        passwords: int;
        integrity: int;
        encMode: int;
        macMode: int;
        KindCallback(e: int, m: int) : calls(0), exportCalls(0), passwords(0), integrity(0), encMode(e), macMode(m) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (request.forExport()) exportCalls = exportCalls + 1;
            mode: int = 0;
            text: String = String("enc-secret");
            if (request.kind() == EncryptionInputKind::IntegrityPassword) {
                integrity = integrity + 1;
                mode = macMode;
                text = String("mac-secret");
            } else if (request.kind() == EncryptionInputKind::Password) {
                passwords = passwords + 1;
                mode = encMode;
            } else {
                return EncryptionInputResult::notProvided();
            }
            if (mode == 1) return EncryptionInputResult::notProvided();
            if (mode == 2) return EncryptionInputResult::cancelled();
            if (mode == 3) return EncryptionInputResult::provided(SecretBytes::empty());
            return EncryptionInputResult::provided(SecretBytes::utf8(text));
        }
    }

    // 1 order/types/names/ids restored, 2 absent attributes stay absent, 4 public halves match,
    // 8 wrong encryption password, 16 swapped passwords, 32 missing MAC credential,
    // 64 inspect, 128 name lookup
    p12Test() : int {
        result: int = 0;
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            ec: EcKeyPair! = EcKeyPair::generate(String("P-256"));
            x: XKeyPair! = XKeyPair::x25519();
            id1: unsigned byte[]! = utf(String("id-one"));
            id2: unsigned byte[]! = new unsigned byte[2];
            id2[0u] = 0; id2[1u] = 255;
            archive: CryptoKeyArchive! = new CryptoKeyArchive();
            archive.add(ed, String("signing"), id1);
            archive.add(ec, String("agreement"), id2);
            archive.add(x.privateKey());
            inputs: EncryptionInputs! = bothInputs(String("enc-pw"), String("mac-pw"));
            pfx: unsigned byte[]! = CryptoArchiveSerialization::exportPkcs12(archive, fastP12(), inputs);
            loaded: CryptoKeyArchive! = CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), inputs);
            if (loaded.size() == 3u && loaded.keyType(0u) == AsymmetricKeyType::Ed25519 &&
                loaded.keyType(1u) == AsymmetricKeyType::Ec && loaded.keyType(2u) == AsymmetricKeyType::X25519 &&
                loaded.friendlyName(0u) == String("signing") && loaded.friendlyName(1u) == String("agreement") &&
                same(loaded.localId(0u), id1) && same(loaded.localId(1u), id2)) result = result | 1;
            if (!loaded.hasFriendlyName(2u) && !loaded.hasLocalId(2u)) result = result | 2;
            if (same(pubBytes(loaded.publicKey(0u)), pubBytes(ed.publicKey())) &&
                same(pubBytes(loaded.publicKey(1u)), pubBytes(ec.publicKey())) &&
                same(pubBytes(loaded.publicKey(2u)), pubBytes(x.publicKey()))) result = result | 4;
            try {
                CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), bothInputs(String("wrong"), String("mac-pw")));
            } catch (a: CryptoAuthenticationException&) { result = result | 8; }
            try {
                CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), bothInputs(String("mac-pw"), String("enc-pw")));
            } catch (a: CryptoAuthenticationException&) { result = result | 16; }
            onlyEnc: EncryptionInputs! = new EncryptionInputs();
            onlyEnc.set(EncryptionInputKind::Password, sec(String("enc-pw")));
            try {
                CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), onlyEnc);
            } catch (m: CryptoMissingInputException&) { result = result | 32; }
            info: Pkcs12Info = CryptoArchiveSerialization::inspectPkcs12(pfx, CryptoArchivePolicy::defaults());
            if (info.needsEncryptionPassword() && info.macIterations() == 1000uL && info.visibleKeyCount() == 3uL) result = result | 64;
            if (loaded.indexOfFriendlyName(String("agreement")) == 1 && loaded.indexOfFriendlyName(String("nope")) == -1) result = result | 128;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 callbacks resolve both credentials independently on export and load, 2 export asked as export
    // and load as load, 4 direct input overrides the callback, 8 empty credentials round trip,
    // 16 cancel, 32 not provided, 64 callback exception propagates
    p12CallbackTest() : int {
        result: int = 0;
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            archive: CryptoKeyArchive! = new CryptoKeyArchive();
            archive.add(ed.privateKey());
            cb: KindCallback! = new KindCallback(0, 0);
            pfx: unsigned byte[]! = CryptoArchiveSerialization::exportPkcs12(archive, fastP12(), cb);
            exportOnly: int = cb.exportCalls;
            if (cb.passwords == 1 && cb.integrity == 1 && cb.calls == 2) result = result | 1;
            loadCb: KindCallback! = new KindCallback(0, 0);
            loaded: CryptoKeyArchive! = CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), loadCb);
            if (exportOnly == 2 && loadCb.exportCalls == 0 && loaded.size() == 1u) result = result | 2;

            direct: EncryptionInputs! = new EncryptionInputs();
            direct.set(EncryptionInputKind::Password, sec(String("enc-secret")));
            mixed: KindCallback! = new KindCallback(2, 0);
            CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), direct, mixed);
            if (mixed.passwords == 0 && mixed.integrity == 1) result = result | 4;

            empties: KindCallback! = new KindCallback(3, 3);
            emptyPfx: unsigned byte[]! = CryptoArchiveSerialization::exportPkcs12(archive, fastP12(), empties);
            again: KindCallback! = new KindCallback(3, 3);
            if (CryptoArchiveSerialization::loadPkcs12(emptyPfx, CryptoArchivePolicy::defaults(), again).size() == 1u)
                result = result | 8;
            try {
                CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults(), new KindCallback(2, 0));
            } catch (c: CryptoInputCancelledException&) { result = result | 16; }
            try {
                CryptoArchiveSerialization::exportPkcs12(archive, fastP12(), new KindCallback(0, 1));
            } catch (m: CryptoMissingInputException&) { result = result | 32; }
            try {
                CryptoArchiveSerialization::exportPkcs12(archive, fastP12(), new ThrowingCallback());
            } catch (s: CryptoStateException&) { result = result | 64; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    class ThrowingCallback : public EncryptionInputCallback {
    public:
        ThrowingCallback() {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            throw CryptoStateException();
        }
    }

    // 1 cost over limit refused before callback, 2 empty archive refused before callback,
    // 4 entry limit, 8 preflight limit on load before callback, 16 input size limit, 32 garbage,
    // 64 invalid attributes
    p12RejectionTest() : int {
        result: int = 0;
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            archive: CryptoKeyArchive! = new CryptoKeyArchive();
            archive.add(ed.privateKey());
            cb: KindCallback! = new KindCallback(0, 0);
            tight: CryptoArchivePolicy = CryptoArchivePolicy::defaults().withPolicy(CryptoLoadPolicy::defaults().withMaxCpu(10uL));
            try {
                CryptoArchiveSerialization::exportPkcs12(archive, fastP12().withPolicy(tight), cb);
            } catch (l: CryptoLimitException&) { if (cb.calls == 0) result = result | 1; }
            try {
                CryptoArchiveSerialization::exportPkcs12(new CryptoKeyArchive(), fastP12(), cb);
            } catch (i: CryptoInvalidInputException&) { if (cb.calls == 0) result = result | 2; }
            two: CryptoKeyArchive! = new CryptoKeyArchive();
            two.add(ed.privateKey());
            two.add(ed.privateKey());
            try {
                CryptoArchiveSerialization::exportPkcs12(two, fastP12().withPolicy(CryptoArchivePolicy::defaults().withMaxEntries(1uL)), cb);
            } catch (i: CryptoInvalidInputException&) { if (cb.calls == 0) result = result | 4; }

            pfx: unsigned byte[]! = CryptoArchiveSerialization::exportPkcs12(archive, fastP12(), bothInputs(String("e"), String("m")));
            loadCb: KindCallback! = new KindCallback(0, 0);
            try {
                CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults().withPolicy(CryptoLoadPolicy::defaults().withMaxCpu(1500uL)), loadCb);
            } catch (l: CryptoLimitException&) { if (loadCb.calls == 0) result = result | 8; }
            try {
                CryptoArchiveSerialization::loadPkcs12(pfx, CryptoArchivePolicy::defaults().withPolicy(CryptoLoadPolicy::defaults().withMaxInput(16uL)), loadCb);
            } catch (l: CryptoLimitException&) { result = result | 16; }
            try {
                CryptoArchiveSerialization::loadPkcs12(utf(String("not a pfx")), CryptoArchivePolicy::defaults(), loadCb);
            } catch (m: CryptoMalformedInputException&) { if (loadCb.calls == 0) result = result | 32; }
            bad: int = 0;
            try { archive.addWithLocalId(ed.privateKey(), new unsigned byte[0]); } catch (i: CryptoInvalidInputException&) { bad = bad + 1; }
            try { archive.addWithLocalId(ed.privateKey(), new unsigned byte[1025]); } catch (i: CryptoInvalidInputException&) { bad = bad + 1; }
            try { archive.privateKey(7u); } catch (i: CryptoInvalidInputException&) { bad = bad + 1; }
            if (bad == 3 && archive.size() == 1u) result = result | 64;
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 1 fixture authorized_keys line parsed with comment, 2 text and blob exports round trip for
    // Ed25519/EC/RSA, 4 comment kept, 5 -> see 8, 8 exportOf equals export, 16 malformed,
    // 32 unsupported families, 64 newline comment refused
    sshPublicTest() : int {
        result: int = 0;
        opts: OpenSshOptions = OpenSshOptions::defaults();
        try {
            line: unsigned byte[]! = utf(String("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDT3eQl6/+gQIN72Ppv/35AmVEVV9HE3F+m3kHRyFDbj klang-ed25519"));
            fixture: OpenSshPublicKeyData! = CryptoArchiveSerialization::loadOpenSshPublicText(line, opts);
            if (fixture.keyType() == AsymmetricKeyType::Ed25519 && fixture.comment() == String("klang-ed25519") &&
                pubBytes(fixture.publicKey()).size == 32u) result = result | 1;

            ed: EdKeyPair! = EdKeyPair::ed25519();
            ec: EcKeyPair! = EcKeyPair::generate(String("P-384"));
            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            good: int = 0;
            t1: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPublicText(ed.publicKey(), String("me@host"), opts);
            if (startsWith(t1, String("ssh-ed25519 ")) && endsWith(t1, String(" me@host"))) result = result | 4;
            r1: OpenSshPublicKeyData! = CryptoArchiveSerialization::loadOpenSshPublicText(t1, opts);
            if (same(pubBytes(r1.publicKey()), pubBytes(ed.publicKey())) && r1.comment() == String("me@host")) good = good + 1;
            t2: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPublicText(ec.publicKey(), String(""), opts);
            if (startsWith(t2, String("ecdsa-sha2-nistp384 "))) {
                r2: OpenSshPublicKeyData! = CryptoArchiveSerialization::loadOpenSshPublicText(t2, opts);
                if (same(pubBytes(r2.publicKey()), pubBytes(ec.publicKey())) && r2.commentBytes().size == 0u) good = good + 1;
            }
            b3: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPublicBlob(rsa.publicKey(), opts);
            r3: OpenSshPublicKeyData! = CryptoArchiveSerialization::loadOpenSshPublicBlob(b3, opts);
            if (r3.keyType() == AsymmetricKeyType::Rsa &&
                same(r3.publicKey().unsignedIntegerParameter(String("n")), rsa.publicKey().unsignedIntegerParameter(String("n")))) good = good + 1;
            if (good == 3) result = result | 2;
            if (same(CryptoArchiveSerialization::exportOpenSshPublicTextOf(ed.privateKey(), String("me@host"), opts), t1) &&
                same(CryptoArchiveSerialization::exportOpenSshPublicBlobOf(rsa.privateKey(), opts), b3)) result = result | 8;
            try {
                CryptoArchiveSerialization::loadOpenSshPublicText(utf(String("ssh-ed25519 !!!!")), opts);
            } catch (m: CryptoMalformedInputException&) { result = result | 16; }
            unsup: int = 0;
            try { CryptoArchiveSerialization::exportOpenSshPublicBlob(XKeyPair::x25519().publicKey(), opts); }
            catch (u: CryptoUnsupportedException&) { unsup = unsup + 1; }
            try { CryptoArchiveSerialization::exportOpenSshPublicBlob(EdKeyPair::ed448().publicKey(), opts); }
            catch (u: CryptoUnsupportedException&) { unsup = unsup + 1; }
            if (unsup == 2) result = result | 32;
            try { CryptoArchiveSerialization::exportOpenSshPublicText(ed.publicKey(), String("a\nb"), opts); }
            catch (i: CryptoInvalidInputException&) { result = result | 64; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    class PasswordCallback : public EncryptionInputCallback {
    public:
        calls: int;
        mode: int; // 0 "ssh-pass", 1 not provided, 2 empty, 3 wrong
        PasswordCallback(m: int) : calls(0), mode(m) {}
        override resolve(request: const EncryptionInputRequest&) : EncryptionInputResult! throws(CryptoException) {
            calls = calls + 1;
            if (request.kind() != EncryptionInputKind::Password) return EncryptionInputResult::notProvided();
            if (mode == 1) return EncryptionInputResult::notProvided();
            if (mode == 2) return EncryptionInputResult::provided(SecretBytes::empty());
            if (mode == 3) return EncryptionInputResult::provided(SecretBytes::utf8(String("wrong-pass")));
            return EncryptionInputResult::provided(SecretBytes::utf8(String("ssh-pass")));
        }
    }

    // 1 cleartext Ed25519 round trip signs/verifies with no callback, 2 comment kept, 4 public half
    // public-only, 8 encrypted export with explicit salt/rounds inspected, 16 encrypted load by callback,
    // 32 wrong/missing/empty passphrase, 64 EC and RSA typed pairs, 128 family mismatch
    sshPrivateTest() : int {
        result: int = 0;
        opts: OpenSshOptions = OpenSshOptions::defaults().withRounds(4uL);
        try {
            msg: unsigned byte[]! = utf(String("hello"));
            ed: EdKeyPair! = EdKeyPair::ed25519();
            clear: SecretBytes! = CryptoArchiveSerialization::exportOpenSshPrivateUnencrypted(ed.privateKey(), String("ed@test"), opts);
            clearBytes: unsigned byte[]! = clear.copyBytes();
            nocb: PasswordCallback! = new PasswordCallback(0);
            data: OpenSshPrivateKeyData! = CryptoArchiveSerialization::loadOpenSshPrivate(clearBytes, opts, nocb);
            pair: EdKeyPair! = data.edKeyPair();
            if (nocb.calls == 0 && !data.encrypted() &&
                EdDsa::verify(ed.publicKey(), msg, EdDsa::sign(pair.privateKey(), msg)) &&
                EdDsa::verify(pair.publicKey(), msg, EdDsa::sign(ed.privateKey(), msg))) result = result | 1;
            if (data.comment() == String("ed@test")) result = result | 2;
            if (same(pubBytes(data.publicKey()), pubBytes(ed.publicKey()))) result = result | 4;

            inputs: EncryptionInputs! = new EncryptionInputs();
            inputs.set(EncryptionInputKind::Password, sec(String("ssh-pass")));
            salt: unsigned byte[]! = new unsigned byte[12];
            i: unsigned int = 0u;
            while (i < 12u) { salt[i] = (unsigned byte)(i + 1u); i = i + 1u; }
            inputs.set(EncryptionInputKind::Salt, SecretBytes::copyOf(salt));
            enc: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String("ed@test"), opts, inputs);
            info: OpenSshKeyInfo = CryptoArchiveSerialization::inspectOpenSshPrivate(enc, opts);
            if (info.encrypted() && info.rounds() == 4uL && info.saltSize() == 12uL && info.keyType() == AsymmetricKeyType::Ed25519) result = result | 8;
            good: PasswordCallback! = new PasswordCallback(0);
            loaded: OpenSshPrivateKeyData! = CryptoArchiveSerialization::loadOpenSshPrivate(enc, opts, good);
            if (good.calls == 1 && loaded.encrypted() && loaded.rounds() == 4uL &&
                EdDsa::verify(ed.publicKey(), msg, EdDsa::sign(loaded.edKeyPair().privateKey(), msg))) result = result | 16;
            bad: int = 0;
            try { CryptoArchiveSerialization::loadOpenSshPrivate(enc, opts, new PasswordCallback(3)); }
            catch (a: CryptoAuthenticationException&) { bad = bad + 1; }
            try { CryptoArchiveSerialization::loadOpenSshPrivate(enc, opts, new PasswordCallback(1)); }
            catch (m: CryptoMissingInputException&) { bad = bad + 1; }
            try { CryptoArchiveSerialization::loadOpenSshPrivate(enc, opts, new PasswordCallback(2)); }
            catch (v: CryptoInvalidInputException&) { bad = bad + 1; }
            if (bad == 3) result = result | 32;

            ec: EcKeyPair! = EcKeyPair::generate(String("P-256"));
            rsa: RsaKeyPair! = RsaKeyPair::generate(2048u);
            ecFile: SecretBytes! = CryptoArchiveSerialization::exportOpenSshPrivateUnencrypted(ec.privateKey(), String(""), opts);
            rsaEnc: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(rsa.privateKey(), String("rsa"), opts, inputs);
            ecData: OpenSshPrivateKeyData! = CryptoArchiveSerialization::loadOpenSshPrivate(ecFile.copyBytes(), opts, nocb);
            rsaData: OpenSshPrivateKeyData! = CryptoArchiveSerialization::loadOpenSshPrivate(rsaEnc, opts, inputs);
            sha256: k::crypto::MessageDigestAlgorithm = MessageDigestAlgorithms::SHA256;
            ecPair: EcKeyPair! = ecData.ecKeyPair();
            rsaPair: RsaKeyPair! = rsaData.rsaKeyPair();
            ct: unsigned byte[]! = RsaOaep::encrypt(rsa.publicKey(), msg);
            if (Ecdsa::verify(ec.publicKey(), sha256, msg, Ecdsa::sign(ecPair.privateKey(), sha256, msg)) &&
                RsaOaep::decrypt(rsaPair.privateKey(), ct).size == 5u) result = result | 64;
            try { rsaData.ecKeyPair(); } catch (m: CryptoKeyMismatchException&) { result = result | 128; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }

    // 64 SSH no-input forms, 128 PKCS#12 no-input forms (missing after validation), cleartext loads without callback
    // 1 refusals happen before the callback (X25519, bad rounds, salt too small), 2 empty passphrase
    // refused (no silent cleartext), 4 rounds above max refused before passphrase on load,
    // 8 missing passphrase on export, 16 random salt differs between exports, 32 garbage
    sshRejectionTest() : int {
        result: int = 0;
        opts: OpenSshOptions = OpenSshOptions::defaults().withRounds(4uL);
        try {
            ed: EdKeyPair! = EdKeyPair::ed25519();
            cb: PasswordCallback! = new PasswordCallback(0);
            refused: int = 0;
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(XKeyPair::x25519().privateKey(), String(""), opts, cb); }
            catch (u: CryptoUnsupportedException&) { refused = refused + 1; }
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts.withRounds(0uL), cb); }
            catch (i: CryptoInvalidInputException&) { refused = refused + 1; }
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts.withSaltSize(4uL), cb); }
            catch (i: CryptoInvalidInputException&) { refused = refused + 1; }
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts.withRounds(100000uL), cb); }
            catch (l: CryptoLimitException&) { refused = refused + 1; }
            if (refused == 4 && cb.calls == 0) result = result | 1;
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts, new PasswordCallback(2)); }
            catch (i: CryptoInvalidInputException&) { result = result | 2; }
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts, new PasswordCallback(1)); }
            catch (m: CryptoMissingInputException&) { result = result | 8; }
            inputs: EncryptionInputs! = new EncryptionInputs();
            inputs.set(EncryptionInputKind::Password, sec(String("ssh-pass")));
            a: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts, inputs);
            b: unsigned byte[]! = CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts, inputs);
            if (!same(a, b)) result = result | 16;
            pfxArchive: CryptoKeyArchive! = new CryptoKeyArchive();
            pfxArchive.add(ed.privateKey());
            pfxNeither: int = 0;
            try { CryptoArchiveSerialization::exportPkcs12(pfxArchive, fastP12()); }
            catch (m: CryptoMissingInputException&) { pfxNeither = pfxNeither + 1; }
            try { CryptoArchiveSerialization::exportPkcs12(new CryptoKeyArchive(), fastP12()); }
            catch (i: CryptoInvalidInputException&) { pfxNeither = pfxNeither + 1; }
            pfxData: unsigned byte[]! = CryptoArchiveSerialization::exportPkcs12(pfxArchive, fastP12(), bothInputs(String("e"), String("m")));
            try { CryptoArchiveSerialization::loadPkcs12(pfxData, CryptoArchivePolicy::defaults()); }
            catch (m: CryptoMissingInputException&) { pfxNeither = pfxNeither + 1; }
            try { CryptoArchiveSerialization::loadPkcs12(pfxData, CryptoArchivePolicy::defaults().withPolicy(CryptoLoadPolicy::defaults().withMaxCpu(10uL))); }
            catch (l: CryptoLimitException&) { pfxNeither = pfxNeither + 1; }
            if (pfxNeither == 4) result = result | 128;
            lowMax: PasswordCallback! = new PasswordCallback(0);
            try { CryptoArchiveSerialization::loadOpenSshPrivate(a, opts.withMaxRounds(2uL), lowMax); }
            catch (l: CryptoLimitException&) { if (lowMax.calls == 0) result = result | 4; }
            neither: int = 0;
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts); }
            catch (m: CryptoMissingInputException&) { neither = neither + 1; }
            try { CryptoArchiveSerialization::exportOpenSshPrivateEncrypted(ed.privateKey(), String(""), opts.withRounds(0uL)); }
            catch (i: CryptoInvalidInputException&) { neither = neither + 1; }
            try { CryptoArchiveSerialization::loadOpenSshPrivate(a, opts); }
            catch (m: CryptoMissingInputException&) { neither = neither + 1; }
            clearOnly: OpenSshPrivateKeyData! = CryptoArchiveSerialization::loadOpenSshPrivate(
                CryptoArchiveSerialization::exportOpenSshPrivateUnencrypted(ed.privateKey(), String(""), opts).copyBytes(), opts);
            if (neither == 3 && !clearOnly.encrypted()) result = result | 64;
            try { CryptoArchiveSerialization::loadOpenSshPrivate(utf(String("-----BEGIN OPENSSH PRIVATE KEY-----\nAAAA\n-----END OPENSSH PRIVATE KEY-----\n")), opts, cb); }
            catch (m: CryptoMalformedInputException&) { result = result | 32; }
        } catch (x: CryptoException&) {
            return -1;
        }
        return result;
    }
)K";

int run(const char* name) {
    auto jit = gen_jit_with_crypto(prelude);
    REQUIRE(jit);
    auto fn = jit->lookup_symbol<int(*)()>(name);
    REQUIRE(fn);
    return fn();
}

}  // namespace

TEST_CASE("PKCS#12 archives round trip keys, order and attributes with independent credentials",
          "[crypto][serialization][archive]") {
    CHECK(run("p12Test") == 255);
}

TEST_CASE("PKCS#12 callbacks resolve encryption and MAC credentials independently",
          "[crypto][serialization][archive]") {
    CHECK(run("p12CallbackTest") == 127);
}

TEST_CASE("PKCS#12 limits and malformed input are refused before secrets are resolved",
          "[crypto][serialization][archive]") {
    CHECK(run("p12RejectionTest") == 127);
}

TEST_CASE("OpenSSH public keys import and export as text and blobs",
          "[crypto][serialization][ssh]") {
    CHECK(run("sshPublicTest") == 127);
}

TEST_CASE("OpenSSH private keys round trip cleartext and encrypted with callbacks",
          "[crypto][serialization][ssh]") {
    CHECK(run("sshPrivateTest") == 255);
}

TEST_CASE("OpenSSH export and load refusals happen before secrets and never downgrade",
          "[crypto][serialization][ssh]") {
    CHECK(run("sshRejectionTest") == 255);
}
