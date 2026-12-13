/*
 * K Language standard library — random byte sources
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

// Fills exactly `len` bytes from the operating-system CSPRNG. Returns 0 or a
// positive errno value; the whole range is zeroed on failure.
@ffi::Extern("C") private __k_random_os_fill(out: unsigned byte*, len: unsigned long) : int;

namespace random {

/** Base class of every random facility error. */
public class RandomException : public Exception {
public:
    RandomException() : Exception(600) {}
    RandomException(code: int) : Exception(code) {}
}

/** Raised when a buffer, offset or length argument is invalid. */
public class RandomInvalidInputException : public RandomException {
public:
    RandomInvalidInputException() : RandomException(601) {}
}

/**
 * Raised when a source cannot produce bytes. The message is generic by design;
 * only the platform error number, when any, is exposed.
 */
public class RandomOperationException : public RandomException {
    _errno : int;

public:
    RandomOperationException() : RandomException(602), _errno(0) {}
    RandomOperationException(err: int) : RandomException(602), _errno(err) {}

    /** Platform `errno` value that caused the failure, or 0 when unknown. */
    const getErrno() : int {
        return _errno;
    }
}

/** Shared argument validation for sources. */
public final class RandomSupport {
public:
    /**
     * Validate a destination range without overflow:
     * `offset <= size` and `length <= size - offset`.
     */
    public static checkRange(size: unsigned long, offset: unsigned int, length: unsigned int) : void throws(RandomInvalidInputException) {
        wideOffset : unsigned long = (unsigned long) offset;
        wideLength : unsigned long = (unsigned long) length;
        if (wideOffset > size) {
            throw RandomInvalidInputException();
        }
        if (wideLength > size - wideOffset) {
            throw RandomInvalidInputException();
        }
    }
}

/**
 * Abstract stream of random bytes.
 *
 * Contract:
 * - `fill` writes exactly the requested range or throws; there is no partial
 *   success. An empty valid range is a no-op and never reaches a backend.
 * - Invalid arguments throw RandomInvalidInputException and leave the buffer
 *   unchanged.
 * - On backend failure the requested range is cleared, bytes outside it are
 *   untouched, and the source may already have advanced (no rollback).
 * - Integer helpers decode bytes little-endian, independent of machine order.
 * - Deterministic sources keep stream order across chunking and mixed calls.
 * - Sources are not thread-safe unless an implementation states otherwise.
 */
public interface RandomSource {
    /** Fill `length` bytes of `buffer` starting at `offset`. */
    fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(RandomException);

    /** Fill the whole buffer. */
    default fill(buffer: unsigned byte[]) : void throws(RandomException) {
        if (buffer.size > 0xffffffffuL) throw RandomInvalidInputException();
        fill(buffer, 0u, (unsigned int) buffer.size);
    }

    /** Return a new owned array of `length` random bytes. */
    default bytes(length: unsigned int) : unsigned byte[]! throws(RandomException) {
        out : unsigned byte[]! = new unsigned byte[length];
        success : bool = false;
        try {
            fill(out, 0u, length);
            success = true;
            return out;
        } finally {
            if (!success) delete out;
        }
    }

    /** Return the next byte of the stream. */
    default nextByte() : unsigned byte throws(RandomException) {
        tmp : unsigned byte[1];
        fill(tmp, 0u, 1u);
        return tmp[0];
    }

    /** Return the next four stream bytes decoded little-endian. */
    default nextUInt32() : unsigned int throws(RandomException) {
        tmp : unsigned byte[4];
        fill(tmp, 0u, 4u);
        v : unsigned int = 0u;
        i : unsigned int = 0u;
        while (i < 4u) {
            v = v | (((unsigned int) tmp[i]) << (i * 8u));
            ++i;
        }
        return v;
    }

    /** Return the next eight stream bytes decoded little-endian. */
    default nextUInt64() : unsigned long throws(RandomException) {
        tmp : unsigned byte[8];
        fill(tmp, 0u, 8u);
        v : unsigned long = 0uL;
        i : unsigned int = 0u;
        while (i < 8u) {
            v = v | (((unsigned long) tmp[i]) << (i * 8u));
            ++i;
        }
        return v;
    }
}

/**
 * Random bytes straight from the operating-system CSPRNG (getrandom, then
 * /dev/urandom when getrandom is unavailable). There is never a clock, pid or
 * rand() fallback: failures throw RandomOperationException. The class is
 * stateless and safe to share between threads.
 */
public final class OsEntropySource : public RandomSource {
public:
    OsEntropySource() {}

    override fill(buffer: unsigned byte[], offset: unsigned int, length: unsigned int) : void throws(RandomException) {
        RandomSupport::checkRange(buffer.size, offset, length);
        if (length == 0u) {
            return;
        }
        status : int = __k_random_os_fill(&buffer[offset], (unsigned long) length);
        if (status != 0) {
            throw RandomOperationException(status);
        }
    }
}

}
