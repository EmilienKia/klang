/*
 * K Language serialization I/O tests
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

#include <catch2/catch_all.hpp>

#include "crypto_test_helpers.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

namespace {

namespace fs = std::filesystem;

constexpr auto prelude = R"K(
    module __crypto_serialization_io_test__;
    import k::crypto;

    pattern(n: unsigned int) : byte[]! {
        data : byte[]! = new byte[n];
        i : unsigned int = 0u;
        while (i < n) {
            data[i] = (byte) (i * 7u + 3u);
            ++i;
        }
        return data;
    }

    same(a: const byte[], b: const byte[]) : bool {
        if (a.size != b.size) return false;
        i : unsigned int = 0u;
        while (i < a.size) {
            if (a[i] != b[i]) return false;
            ++i;
        }
        return true;
    }

    toPath(text: const String&) : char[]! {
        encoded : char[]! = text.toUtf32();
        path : char[]! = new char[text.size()];
        i : unsigned int = 0u;
        while (i < path.size) {
            path[i] = encoded[i];
            ++i;
        }
        return path;
    }

    class InputSpy : public k::io::FilterInputStream<byte> {
    public:
        closed : bool;
        InputSpy(input: k::io::InputStream<byte>&) : FilterInputStream(&input), closed(false) {}
        override close() { closed = true; }
    }

    class OutputSpy : public k::io::FilterOutputStream<byte> {
    public:
        closed : bool;
        OutputSpy(output: k::io::OutputStream<byte>&) : FilterOutputStream(&output), closed(false) {}
        override close() : k::io::OutputStream<byte>& { closed = true; return this; }
    }
)K";

void check_jit(const std::string& source) {
    auto jit = gen_jit_with_crypto(source);
    REQUIRE(jit);
    auto test = jit->lookup_symbol<int(*)()>("test");
    REQUIRE(test);
    CHECK(test() == 0);
}

struct TempDir {
    fs::path path;
    TempDir() {
        std::string pattern = (fs::current_path() / "serialization-io-XXXXXX").string();
        REQUIRE(mkdtemp(pattern.data()) != nullptr);
        path = pattern;
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
    std::set<std::string> names() const {
        std::set<std::string> out;
        for (auto& e : fs::directory_iterator(path)) out.insert(e.path().filename().string());
        return out;
    }
};

std::string kstr(const fs::path& p) { return "String(\"" + p.string() + "\")"; }

} // namespace

TEST_CASE("Serialization stream reads are bounded and never close the source",
          "[crypto][serialization-io][stream]") {
    check_jit(std::string(prelude) + R"K(
        test() : int {
            try {
                data : byte[]! = pattern(10000u);
                source : k::io::ArrayInputStream<byte>(data, (int) data.size);
                spy : InputSpy(source);
                got : byte[]! = k::crypto::io::readBounded(spy, 10000u);
                if (spy.closed || !same(got, data)) return 1;

                over : k::io::ArrayInputStream<byte>(data, (int) data.size);
                thrown : bool = false;
                try {
                    k::crypto::io::readBounded(over, 9999u);
                } catch (e: k::crypto::io::SerializationSizeLimitException&) {
                    thrown = true;
                }
                if (!thrown) return 2;

                empty : k::io::ArrayInputStream<byte>(data, 0);
                none : byte[]! = k::crypto::io::readBounded(empty, 0u);
                if (none.size != 0u) return 3;

                exactSrc : k::io::ArrayInputStream<byte>(data, (int) data.size);
                head : byte[]! = k::crypto::io::readExact(exactSrc, 5000u, 5000u);
                rest : byte[]! = k::crypto::io::readBounded(exactSrc, 10000u);
                if (head.size != 5000u || rest.size != 5000u || head[4999u] != data[4999u] ||
                    rest[0u] != data[5000u]) return 4;

                shortSrc : k::io::ArrayInputStream<byte>(data, 10);
                thrown = false;
                try {
                    k::crypto::io::readExact(shortSrc, 11u, 100u);
                } catch (e: k::crypto::io::SerializationStreamException&) {
                    thrown = true;
                }
                if (!thrown) return 5;

                thrown = false;
                try {
                    k::crypto::io::readExact(shortSrc, 101u, 100u);
                } catch (e: k::crypto::io::SerializationSizeLimitException&) {
                    thrown = true;
                }
                return thrown ? 0 : 6;
            } catch (e: Throwable&) {
                return -1;
            }
        }
    )K");
}

TEST_CASE("Serialization stream writes are bounded and never close the sink",
          "[crypto][serialization-io][stream]") {
    check_jit(std::string(prelude) + R"K(
        test() : int {
            try {
                data : byte[]! = pattern(9000u);
                sink : k::io::ArrayOutputStream<byte>;
                spy : OutputSpy(sink);
                k::crypto::io::writeBounded(spy, data, 9000u);
                if (spy.closed || sink.size() != 9000 || !same(sink.toArray(), data)) return 1;

                thrown : bool = false;
                try {
                    k::crypto::io::writeBounded(spy, data, 8999u);
                } catch (e: k::crypto::io::SerializationSizeLimitException&) {
                    thrown = true;
                }
                if (!thrown || sink.size() != 9000) return 2;
                return 0;
            } catch (e: Throwable&) {
                return -1;
            }
        }
    )K");
}

TEST_CASE("Serialization file save is atomic, private and leaves no temporary file",
          "[crypto][serialization-io][file]") {
    TempDir dir;
    const auto target = dir.path / "key.bin";
    const std::string t = kstr(target);

    check_jit(std::string(prelude) + R"K(
        test() : int {
            try {
                path : char[]! = toPath()K" + t + R"K();
                first : byte[]! = pattern(100000u);
                k::crypto::io::saveFileAtomic(path, first);
                if (!same(k::crypto::io::loadFile(path, 100000u), first)) return 1;
                second : byte[]! = pattern(3u);
                k::crypto::io::saveFileAtomic(path, second);
                if (!same(k::crypto::io::loadFile(path, 100000u), second)) return 2;
                empty : byte[]! = new byte[0u];
                k::crypto::io::saveFileAtomic(path, empty);
                if (k::crypto::io::loadFile(path, 0u).size != 0u) return 3;
                k::crypto::io::saveFileAtomic(path, first);
                thrown : bool = false;
                try {
                    k::crypto::io::loadFile(path, 99999u);
                } catch (e: k::crypto::io::SerializationSizeLimitException&) {
                    thrown = true;
                }
                return thrown ? 0 : 4;
            } catch (e: Throwable&) {
                return -1;
            }
        }
    )K");

    struct stat st {};
    REQUIRE(stat(target.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    CHECK(st.st_size == 100000);
    CHECK(dir.names() == std::set<std::string>{"key.bin"});
}

TEST_CASE("Serialization file String paths preserve UTF-8 names",
          "[crypto][serialization-io][file]") {
    TempDir dir;
    const auto target = dir.path / "key-\xc3\xa9.bin";
    check_jit(std::string(prelude) + R"K(
            test() : int {
                try {
                    data : byte[]! = pattern(32u);
                    path : String = )K" + kstr(target) + R"K(;
                    k::crypto::io::saveFileAtomic(path, data);
                    if (!same(k::crypto::io::loadFile(path, 32u), data)) return 1;
                    if (!same(k::crypto::io::loadFile()K" + "\"" + target.string() + "\"" + R"K(, 32u), data))
                        return 5;
                    bytes : unsigned byte[]! = k::crypto::io::loadFileUnsigned(path, 32u);
                    if (bytes.size != data.size || bytes[31u] != (unsigned byte) data[31u]) return 2;
                    k::crypto::io::saveFileAtomic(path, bytes);
                    sink : k::io::ArrayOutputStream<byte>;
                    k::crypto::io::writeBounded(sink, bytes, 32u);
                    if (!same(sink.toArray(), data)) return 3;
                    source : k::io::ArrayInputStream<byte>(data, (int) data.size);
                    loaded : unsigned byte[]! = k::crypto::io::readBoundedUnsigned(source, 32u);
                    return loaded.size == bytes.size && loaded[31u] == bytes[31u] ? 0 : 4;
                } catch (e: Throwable&) {
                    return -1;
                }
            }
    )K");
    CHECK(fs::file_size(target) == 32);
    CHECK(dir.names() == std::set<std::string>{target.filename().string()});
}

TEST_CASE("Serialization IO saves and restores an encrypted private key",
          "[crypto][serialization-io][file]") {
    TempDir dir;
    const auto target = dir.path / "private.pem";
    check_jit(std::string(prelude) + R"K(
        test() : int {
            try {
                pair: EdKeyPair! = EdKeyPair::ed25519();
                password: SecretBytes! = SecretBytes::utf8(String("test credential"));
                inputs: EncryptionInputs! = new EncryptionInputs();
                inputs.setPassword(password);
                path: String = )K" + kstr(target) + R"K(;
                encoded: unsigned byte[]! =
                    AsymmetricKeySerialization::exportPrivateEncrypted(
                        pair.privateKey(), PrivateKeyExportOptions::pem(), inputs);
                k::crypto::io::saveFileAtomic(path, encoded);
                stored: unsigned byte[]! =
                    k::crypto::io::loadFileUnsigned(path, 1048576u);
                loaded: EdKeyPair! = AsymmetricKeySerialization::loadEdKeyPair(
                    stored, KeyLoadOptions::detect(), inputs);
                message: unsigned byte[]! = new unsigned byte[1u];
                message[0u] = 42u;
                signature: unsigned byte[]! = EdDsa::sign(loaded.privateKey(), message);
                return EdDsa::verify(pair.publicKey(), message, signature) ? 0 : 1;
            } catch (e: Throwable&) {
                return -1;
            }
        }
    )K");
    std::ifstream saved(target, std::ios::binary);
    std::string contents((std::istreambuf_iterator<char>(saved)), {});
    CHECK(contents.find("-----BEGIN ENCRYPTED PRIVATE KEY-----") == 0u);
}

TEST_CASE("Serialization file failures are explicit and clean up",
          "[crypto][serialization-io][file]") {
    TempDir dir;
    fs::create_directory(dir.path / "subdir");
    {
        std::ofstream(dir.path / "real.bin") << "secret";
    }
    fs::create_symlink(dir.path / "real.bin", dir.path / "link.bin");
    const auto before = dir.names();

    check_jit(std::string(prelude) + R"K(
        badPath(i: unsigned int) : String {
            if (i == 0u) return String("");
            if (i == 1u) return String("dir/");
            if (i == 2u) return String("dir/..");
            return String(".");
        }

        expectNotFound(p: const char[], save: bool) : bool {
            try {
                if (save) {
                    k::crypto::io::saveFileAtomic(p, pattern(4u));
                } else {
                    k::crypto::io::loadFile(p, 100u);
                }
            } catch (e: k::crypto::io::SerializationFileNotFoundException&) {
                return true;
            } catch (e: Throwable&) {
                return false;
            }
            return false;
        }

        test() : int {
            try {
                if (!expectNotFound(toPath()K" + kstr(dir.path / "missing.bin") + R"K(), false)) return 1;
                if (!expectNotFound(toPath()K" + kstr(dir.path / "nodir" / "x.bin") + R"K(), true)) return 2;

                thrown : bool = false;
                try {
                    k::crypto::io::loadFile(toPath()K" + kstr(dir.path / "link.bin") + R"K(), 100u);
                } catch (e: k::crypto::io::SerializationNotRegularFileException&) {
                    thrown = true;
                }
                if (!thrown) return 3;

                thrown = false;
                try {
                    k::crypto::io::loadFile(toPath()K" + kstr(dir.path / "subdir") + R"K(), 100u);
                } catch (e: k::crypto::io::SerializationNotRegularFileException&) {
                    thrown = true;
                }
                if (!thrown) return 4;

                // Renaming a file over a directory fails; the temporary file must be removed.
                thrown = false;
                try {
                    k::crypto::io::saveFileAtomic(toPath()K" + kstr(dir.path / "subdir") + R"K(), pattern(4u));
                } catch (e: k::crypto::io::SerializationFileException&) {
                    thrown = true;
                }
                if (!thrown) return 5;

                i : unsigned int = 0u;
                while (i < 4u) {
                    thrown = false;
                    try {
                        k::crypto::io::saveFileAtomic(toPath(badPath(i)), pattern(1u));
                    } catch (e: k::crypto::io::SerializationInvalidArgumentException&) {
                        thrown = true;
                    }
                    if (!thrown) return 6;
                    ++i;
                }

                nul : char[]! = new char[3u];
                nul[0u] = (char) 'a';
                nul[1u] = (char) 0;
                nul[2u] = (char) 'b';
                thrown = false;
                try {
                    k::crypto::io::saveFileAtomic(nul, pattern(1u));
                } catch (e: k::crypto::io::SerializationInvalidArgumentException&) {
                    thrown = true;
                }
                return thrown ? 0 : 7;
            } catch (e: Throwable&) {
                return -1;
            }
        }
    )K");

    CHECK(dir.names() == before);
    std::ifstream in(dir.path / "real.bin");
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "secret");
}

TEST_CASE("Serialization loadFile unwinds cleanly from a missing String path",
          "[crypto][serialization-io][file]") {
    TempDir dir;
    check_jit(std::string(prelude) + R"K(
        test() : int {
            try {
                k::crypto::io::loadFile(String(")K" + (dir.path / "missing.bin").string() + R"K("), 100u);
                return 1;
            } catch (e: k::crypto::io::SerializationFileNotFoundException&) {
            } catch (e: k::io::IOException&) {
                return 3;
            }
            try {
                k::crypto::io::loadFile(String(")K" + (dir.path / "missing.bin").string() + R"K("), 100u);
                return 2;
            } catch (e: k::crypto::io::SerializationIoException&) {
            } catch (e: k::io::IOException&) {
                return 4;
            }
            return 0;
        }
    )K");
}
