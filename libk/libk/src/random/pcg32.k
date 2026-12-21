/*
 * K Language standard library — PCG32 deterministic generator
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

module k;

namespace random {

/**
 * PCG-XSH-RR 64/32 generator (O'Neill's reference pcg32). NOT cryptographically
 * secure: use it for reproducible simulation only.
 *
 * Reference seeding (`pcg32_srandom_r(seed, stream)`): the increment is
 * `(stream << 1) | 1`, so the top bit of `stream` is discarded and 2^63 distinct
 * streams exist. With seed 42 and stream 54 the 32-bit outputs begin
 * 0xa15c02b7, 0x7b47f409, 0xba1d3330, 0x83d2f293, 0xbfa4784b, 0xcbed606e.
 *
 * Byte stream: each 32-bit output is serialized little-endian and consumed byte
 * by byte, with the unread remainder of the current word buffered. Any mix of
 * fill/nextByte/nextUInt32/nextUInt64 therefore yields the same concatenated
 * stream regardless of chunking.
 *
 * There is no time-seeded default, hidden reseeding or global state. The class
 * is not thread-safe, and duplication is only possible through the explicit
 * `clone()`. A clone (or a process fork) replays the same stream; use
 * `fromEntropy()` when independent streams are required.
 */
public final class Pcg32 : public RandomSource {
    _state : unsigned long;
    _inc : unsigned long;
    _word : unsigned int;
    _avail : unsigned int;

    Pcg32(other: const Pcg32&) -> delete;
    operator =(other: const Pcg32&) -> delete;

    nextWord() : unsigned int {
        old : unsigned long = _state;
        _state = old * 6364136223846793005uL + _inc;
        xs : unsigned int = (unsigned int) (((old >> 18u) ^ old) >> 27u);
        rot : unsigned int = (unsigned int) (old >> 59u);
        return (xs >> rot) | (xs << ((32u - rot) & 31u));
    }

    takeByte() : unsigned byte {
        if (_avail == 0u) {
            _word = nextWord();
            _avail = 4u;
        }
        b : unsigned byte = (unsigned byte) (_word & 0xFFu);
        _word = _word >> 8u;
        --_avail;
        return b;
    }

public:
    /** Seed with the reference `pcg32_srandom_r(seed, stream)` procedure. */
    Pcg32(seed: unsigned long, stream: unsigned long) : _state(0uL), _inc((stream << 1u) | 1uL), _word(0u), _avail(0u) {
        _state = _state * 6364136223846793005uL + _inc;
        _state = _state + seed;
        _state = _state * 6364136223846793005uL + _inc;
    }

    /** Create a generator seeded from the OS entropy source. */
    static fromEntropy() : Pcg32! throws(RandomException) {
        os : OsEntropySource;
        seed : unsigned long = os.nextUInt64();
        stream : unsigned long = os.nextUInt64();
        return new Pcg32(seed, stream);
    }

    /** Create a generator seeded with 16 bytes drawn from `source`. */
    static fromSource(source: RandomSource+) : Pcg32! throws(RandomException) {
        seed : unsigned long = source->nextUInt64();
        stream : unsigned long = source->nextUInt64();
        return new Pcg32(seed, stream);
    }

    /** Explicit duplicate that replays exactly the same remaining stream. */
    const clone() : Pcg32! {
        copy : Pcg32! = new Pcg32(0uL, 0uL);
        copy->_state = _state;
        copy->_inc = _inc;
        copy->_word = _word;
        copy->_avail = _avail;
        return copy;
    }

    override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(RandomException) {
        RandomSupport::checkRange(buffer.size, offset, length);
        i : unsigned int = 0u;
        while (i < length) {
            buffer[((unsigned long) offset) + ((unsigned long) i)] = takeByte();
            ++i;
        }
    }
}

/** The default general-purpose reproducible generator (not cryptographic). */
public alias StandardRandomSource : Pcg32;

}
