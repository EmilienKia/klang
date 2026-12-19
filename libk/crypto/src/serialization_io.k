/*
 * K Language standard library -- bounded serialization I/O
 *
 * Copyright 2026 Emilien Kia
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
module k::crypto;

namespace io {

@ffi::Extern("C") private __k_serialization_io_wipe(data: byte*, length: unsigned long);
@ffi::Extern("C") private __k_serialization_io_wipe_unsigned(data: unsigned byte*, length: unsigned long);
@ffi::Extern("C") private __k_serialization_io_open(path: const unsigned byte*, maxBytes: unsigned long,
    size: unsigned long*, err: int*) : int;
@ffi::Extern("C") private __k_serialization_io_read(fd: int, out: byte*, size: unsigned long,
    err: int*) : int;
@ffi::Extern("C") private __k_serialization_io_close(fd: int) : int;
@ffi::Extern("C") private __k_serialization_io_save(path: const unsigned byte*, data: const byte*,
    length: unsigned long, err: int*, cleanupErr: int*) : int;
@ffi::Extern("C") private __k_serialization_io_save_unsigned(path: const unsigned byte*,
    data: const unsigned byte*, length: unsigned long, err: int*, cleanupErr: int*) : int;

/** Base class of every serialization I/O failure. */
public class SerializationIoException : public k::io::IOException {
public:
    SerializationIoException() : IOException(710, 0) {}
    SerializationIoException(code: int, err: int) : IOException(code, err) {}
}

/** A bound, range or path argument is invalid. */
public class SerializationInvalidArgumentException : public SerializationIoException {
public:
    SerializationInvalidArgumentException() : SerializationIoException(711, 0) {}
}

/** Data exceeds the caller's byte limit, or a file changed size while it was read. */
public class SerializationSizeLimitException : public SerializationIoException {
public:
    SerializationSizeLimitException() : SerializationIoException(712, 0) {}
}

/** A borrowed stream is closed, broken, truncated or misbehaves. */
public class SerializationStreamException : public SerializationIoException {
public:
    SerializationStreamException() : SerializationIoException(713, 0) {}
}

/** A file operation failed; getErrno() carries the system error when known. */
public class SerializationFileException : public SerializationIoException {
public:
    SerializationFileException() : SerializationIoException(714, 0) {}
    SerializationFileException(code: int, err: int) : SerializationIoException(code, err) {}
}

/** The path does not exist (or a directory component is missing). */
public class SerializationFileNotFoundException : public SerializationFileException {
public:
    SerializationFileNotFoundException(err: int) : SerializationFileException(715, err) {}
}

/** The path is not a regular file, or is a symbolic link. */
public class SerializationNotRegularFileException : public SerializationFileException {
public:
    SerializationNotRegularFileException(err: int) : SerializationFileException(716, err) {}
}

/**
 * The new file replaced the target but the directory entry could not be made
 * durable. The target holds the new content; do not treat the save as safe.
 */
public class SerializationNotDurableException : public SerializationFileException {
public:
    SerializationNotDurableException(err: int) : SerializationFileException(717, err) {}
}

/** Cleanup failed after a save failure; a private temporary file may remain. */
public class SerializationCleanupException : public SerializationFileException {
    _primaryStatus : int;
    _primaryErrno : int;
public:
    SerializationCleanupException(err: int, primaryStatus: int, primaryErrno: int)
        : SerializationFileException(718, err), _primaryStatus(primaryStatus),
          _primaryErrno(primaryErrno) {}
    const primaryStatus() : int { return _primaryStatus; }
    const primaryErrno() : int { return _primaryErrno; }
}

private chunkSize() : unsigned int { return 4096u; }

// Largest accepted bound; leaves room for the one-byte overflow probe.
private maxBound() : unsigned int { return 2147483647u; }

/** Overwrites the array with zeros in a way the optimizer cannot remove. */
public wipe(data: byte[]) {
    if (data.size != 0u) __k_serialization_io_wipe(&data[0u], (unsigned long) data.size);
}

public wipe(data: unsigned byte[]) {
    if (data.size != 0u) __k_serialization_io_wipe_unsigned(&data[0u], (unsigned long) data.size);
}

private checkBound(maxBytes: unsigned int) throws(SerializationIoException) {
    if (maxBytes > maxBound()) throw SerializationInvalidArgumentException();
}

/**
 * Reads a borrowed stream to end of data into a new exact-size array. At most
 * maxBytes bytes are accepted; one more byte throws SerializationSizeLimitException.
 * The stream is never closed. Partial and intermediate buffers are wiped on every
 * path, so on failure no data is returned.
 */
public readBounded(input: k::io::InputStream<byte>&, maxBytes: unsigned int)
        : byte[]! throws(k::io::IOException) {
    checkBound(maxBytes);
    return readCore(input, maxBytes, false, 0u);
}

/**
 * Reads exactly count bytes from a borrowed stream (count <= maxBytes). Early end
 * of data throws SerializationStreamException; the stream is not read past count.
 */
public readExact(input: k::io::InputStream<byte>&, count: unsigned int, maxBytes: unsigned int)
        : byte[]! throws(k::io::IOException) {
    checkBound(maxBytes);
    if (count > maxBytes) throw SerializationSizeLimitException();
    return readCore(input, maxBytes, true, count);
}

private unsignedResult(data: byte[]!) : unsigned byte[]! {
    try {
        out : unsigned byte[]! = new unsigned byte[data.size];
        i : unsigned int = 0u;
        while (i < data.size) {
            out[i] = (unsigned byte) data[i];
            ++i;
        }
        return out;
    } finally {
        wipe(data);
    }
}

public readBoundedUnsigned(input: k::io::InputStream<byte>&, maxBytes: unsigned int)
        : unsigned byte[]! throws(k::io::IOException) {
    return unsignedResult(readBounded(input, maxBytes));
}

public readExactUnsigned(input: k::io::InputStream<byte>&, count: unsigned int,
                        maxBytes: unsigned int)
        : unsigned byte[]! throws(k::io::IOException) {
    return unsignedResult(readExact(input, count, maxBytes));
}

private readCore(input: k::io::InputStream<byte>&, maxBytes: unsigned int, exact: bool,
                 count: unsigned int) : byte[]! throws(k::io::IOException) {
    limit : unsigned int = exact ? count : maxBytes + 1u;
    cap : unsigned int = limit < chunkSize() ? limit : chunkSize();
    buf : byte[]! = new byte[cap];
    used : unsigned int = 0u;
    try {
        while (true) {
            if (exact && used == count) break;
            if (!exact && used > maxBytes) throw SerializationSizeLimitException();
            if (used == cap) {
                grown : unsigned int = cap > limit / 2u ? limit : cap * 2u;
                bigger : byte[]! = new byte[grown];
                i : unsigned int = 0u;
                while (i < used) {
                    bigger[i] = buf[i];
                    ++i;
                }
                wipe(buf);
                buf = bigger;
                cap = grown;
            }
            result : Expected<unsigned int, k::io::StreamOutOfData> =
                input.read(buf, used, cap - used);
            if (result.hasError()) throw SerializationStreamException();
            got : unsigned int = result.getResult();
            if (got > cap - used) throw SerializationStreamException();
            if (got == 0u) {
                if (exact) throw SerializationStreamException();
                break;
            }
            used += got;
        }
        out : byte[]! = new byte[used];
        j : unsigned int = 0u;
        while (j < used) {
            out[j] = buf[j];
            ++j;
        }
        return out;
    } finally {
        wipe(buf);
    }
}

/**
 * Writes all of data (at most maxBytes) to a borrowed output in bounded chunks,
 * then flushes it. The output is never closed. A stream failure propagates; the
 * output may then contain a partial prefix and the caller must discard it.
 */
public writeBounded(output: k::io::OutputStream<byte>&, data: const byte[], maxBytes: unsigned int)
        throws(k::io::IOException) {
    checkBound(maxBytes);
    if (data.size > maxBytes) throw SerializationSizeLimitException();
    off : unsigned int = 0u;
    while (off < data.size) {
        n : unsigned int = data.size - off;
        if (n > chunkSize()) n = chunkSize();
        output.write(data, off, n);
        off += n;
    }
    output.flush();
}

public writeBounded(output: k::io::OutputStream<byte>&, data: const unsigned byte[],
                    maxBytes: unsigned int) throws(k::io::IOException) {
    checkBound(maxBytes);
    if (data.size > maxBytes) throw SerializationSizeLimitException();
    buf : byte[]! = new byte[chunkSize()];
    try {
        off : unsigned int = 0u;
        while (off < data.size) {
            n : unsigned int = data.size - off;
            if (n > chunkSize()) n = chunkSize();
            i : unsigned int = 0u;
            while (i < n) {
                buf[i] = (byte) data[off + i];
                ++i;
            }
            output.write(buf, 0u, n);
            off += n;
        }
        output.flush();
    } finally {
        wipe(buf);
    }
}

private copyPath(path: const char[]) : unsigned byte[]! throws(k::io::IOException) {
    count : unsigned int = path.size;
    if (count != 0u && path[count - 1u] == (char) 0) --count;
    if (count == 0u || count >= 4096u) throw SerializationInvalidArgumentException();
    i : unsigned int = 0u;
    while (i < count) {
        c : char = path[i];
        if (c == (char) 0 || c > 0x10FFFFu || (c >= 0xD800u && c <= 0xDFFFu))
            throw SerializationInvalidArgumentException();
        ++i;
    }
    encoded : unsigned byte[]! = CharHelpers::toUtf8(path, count);
    if (encoded.size > 4096u) throw SerializationInvalidArgumentException();
    return encoded;
}

private copyPath(path: const String&) : unsigned byte[]! throws(k::io::IOException) {
    encoded : unsigned byte[]! = path.toUtf8();
    if (encoded.size <= 1u || encoded.size > 4096u) throw SerializationInvalidArgumentException();
    i : unsigned int = 0u;
    while (i + 1u < encoded.size) {
        if (encoded[i] == 0) throw SerializationInvalidArgumentException();
        ++i;
    }
    return encoded;
}

private fileFailure(status: int, err: int) throws(k::io::IOException) {
    if (status == -1) throw SerializationInvalidArgumentException();
    if (status == -2) throw SerializationFileNotFoundException(err);
    if (status == -3) throw SerializationSizeLimitException();
    if (status == -5) throw SerializationNotDurableException(err);
    if (status == -6) throw SerializationNotRegularFileException(err);
    throw SerializationFileException(714, err);
}

/**
 * Loads a regular file (symbolic links and other file types are rejected) of at
 * most maxBytes into a new array. Character paths may have one final NUL; the
 * file must not change while it is read. On failure the partial buffer is wiped.
 */
public loadFile(path: const char[], maxBytes: unsigned int) : byte[]! throws(k::io::IOException) {
    checkBound(maxBytes);
    encoded : unsigned byte[]! = copyPath(path);
    return loadEncodedPath(encoded, maxBytes);
}

public loadFile(path: const String&, maxBytes: unsigned int) : byte[]! throws(k::io::IOException) {
    checkBound(maxBytes);
    encoded : unsigned byte[]! = copyPath(path);
    return loadEncodedPath(encoded, maxBytes);
}

public loadFileUnsigned(path: const String&, maxBytes: unsigned int)
        : unsigned byte[]! throws(k::io::IOException) {
    return unsignedResult(loadFile(path, maxBytes));
}

public loadFileUnsigned(path: const char[], maxBytes: unsigned int)
        : unsigned byte[]! throws(k::io::IOException) {
    return unsignedResult(loadFile(path, maxBytes));
}

private loadEncodedPath(cpath: const unsigned byte[], maxBytes: unsigned int)
        : byte[]! throws(k::io::IOException) {
    size : unsigned long = 0uL;
    err : int = 0;
    fd : int = __k_serialization_io_open(&cpath[0u], (unsigned long) maxBytes, &size, &err);
    if (fd < 0) fileFailure(fd, err);
    data : byte[]! = null;
    complete : bool = false;
    try {
        data = new byte[(unsigned int) size];
        status : int = 0;
        if (size == 0uL) {
            status = __k_serialization_io_read(fd, null, 0uL, &err);
        } else {
            status = __k_serialization_io_read(fd, &data[0u], size, &err);
        }
        if (status != 0) fileFailure(status, err);
        status = __k_serialization_io_close(fd);
        fd = -1;
        if (status != 0) fileFailure(status, 0);
        complete = true;
        return data;
    } finally {
        if (fd >= 0) __k_serialization_io_close(fd);
        if (!complete && data != null) wipe(data);
    }
}

/**
 * Atomically replaces the file at path with data: private (0600) temporary file in
 * the same directory created with O_EXCL, full write, fsync, rename, directory
 * fsync. The temporary file is removed on failure and the previous target is left
 * untouched, except for SerializationNotDurableException (renamed, not yet durable).
 * The final path component must be a plain name (not empty, "." or "..").
 * Callers keep ownership of data and wipe it themselves if it is secret.
 */
public saveFileAtomic(path: const char[], data: const byte[]) throws(k::io::IOException) {
    encoded : unsigned byte[]! = copyPath(path);
    saveEncodedPath(encoded, data);
}

public saveFileAtomic(path: const String&, data: const byte[]) throws(k::io::IOException) {
    encoded : unsigned byte[]! = copyPath(path);
    saveEncodedPath(encoded, data);
}

public saveFileAtomic(path: const char[], data: const unsigned byte[]) throws(k::io::IOException) {
    encoded : unsigned byte[]! = copyPath(path);
    saveUnsignedEncodedPath(encoded, data);
}

public saveFileAtomic(path: const String&, data: const unsigned byte[]) throws(k::io::IOException) {
    encoded : unsigned byte[]! = copyPath(path);
    saveUnsignedEncodedPath(encoded, data);
}

private saveUnsignedEncodedPath(cpath: const unsigned byte[], data: const unsigned byte[])
        throws(k::io::IOException) {
    err : int = 0;
    cleanupErr : int = 0;
    ptr : const unsigned byte* = null;
    if (data.size != 0u) ptr = &data[0u];
    status : int = __k_serialization_io_save_unsigned(&cpath[0u], ptr,
        (unsigned long) data.size, &err, &cleanupErr);
    checkSave(status, err, cleanupErr);
}

private saveEncodedPath(cpath: const unsigned byte[], data: const byte[])
        throws(k::io::IOException) {
    err : int = 0;
    cleanupErr : int = 0;
    status : int = 0;
    if (data.size == 0u) {
        status = __k_serialization_io_save(&cpath[0u], null, 0uL, &err, &cleanupErr);
    } else {
        status = __k_serialization_io_save(&cpath[0u], &data[0u], (unsigned long) data.size,
            &err, &cleanupErr);
    }
    checkSave(status, err, cleanupErr);
}

private checkSave(status: int, err: int, cleanupErr: int) throws(k::io::IOException) {
    if (cleanupErr != 0) throw SerializationCleanupException(cleanupErr, status, err);
    if (status != 0) fileFailure(status, err);
}

}
