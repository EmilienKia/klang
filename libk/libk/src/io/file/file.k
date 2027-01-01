/*
 * K Language standard library — base module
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

namespace io::file {

/**
 * Opaque wrapper type representing a native C `FILE*` handle.
 */
public struct CFile {
}

// ── FFI declarations for file I/O C wrappers ────────────────────────────
@ffi::Extern("C") private __k_io_file_fopen(path: const char*, mode: const char*) : CFile*;
@ffi::Extern("C") private __k_io_file_fclose(fp: CFile*) : int;
@ffi::Extern("C") private __k_io_file_fread_byte(fp: CFile*) : int;
@ffi::Extern("C") private __k_io_file_fwrite_byte(fp: CFile*, b: int) : int;
@ffi::Extern("C") private __k_io_file_fread(fp: CFile*, buf: byte*, len: int) : int;
@ffi::Extern("C") private __k_io_file_fwrite(fp: CFile*, buf: const byte*, len: int) : int;
@ffi::Extern("C") private __k_io_file_fflush(fp: CFile*) : int;
@ffi::Extern("C") private __k_io_file_errno() : int;
@ffi::Extern("C") private __k_io_file_fileno(fp: CFile*) : int;
@ffi::Extern("C") private __k_io_file_exists(path: const char*) : int;
@ffi::Extern("C") private __k_io_file_is_file(path: const char*) : int;
@ffi::Extern("C") private __k_io_file_is_directory(path: const char*) : int;
@ffi::Extern("C") private __k_io_file_length(path: const char*) : long;
@ffi::Extern("C") private __k_io_file_delete(path: const char*) : int;
@ffi::Extern("C") private __k_io_file_create_new(path: const char*) : int;
@ffi::Extern("C") private __k_io_file_last_separator(path: const char*) : int;

// ── FFI declarations for standard stream handles ────────────────────────
@ffi::Extern("C") protected __k_io_file_get_stdin() : CFile*;
@ffi::Extern("C") protected __k_io_file_get_stdout() : CFile*;
@ffi::Extern("C") protected __k_io_file_get_stderr() : CFile*;


/**
 * Wrap a platform file descriptor value.
 */
public struct FileDescriptor {
    _fd : int;

public:
    /** Default constructor — invalid descriptor (-1). */
    FileDescriptor() : _fd(-1) {}

    /**
     * Construct from a raw descriptor value.
     *
     * @param fd Native file descriptor.
     */
    FileDescriptor(fd: int) : _fd(fd) {}

    /**
     * Return the wrapped descriptor value.
     *
     * @return Native file descriptor integer.
     */
    const getFd() : int {
        return _fd;
    }

    /**
     * Tell whether this descriptor value is valid.
     *
     * @return `true` when `fd >= 0`.
     */
    const valid() : bool {
        return _fd >= 0;
    }
}


/**
 * Read bytes from a file-backed input stream.
 */
public class FileInputStream : public InputStream<byte> {
    _fp : CFile*;
    _ownsFile : bool;

public:
    /**
     * Open a file for reading from a character array path.
     *
     * @param path Null-terminated file path.
     */
    FileInputStream(path: const char[]) : _fp(null), _ownsFile(true) {
        _fp = __k_io_file_fopen(&path[0], &"rb\0"[0]);
    }

    /**
     * Open a file for reading from a Path.
     *
     * @param path File system path.
     */
    FileInputStream(path: const Path&) : _fp(null), _ownsFile(true) {
        _fp = __k_io_file_fopen(path.nativePath(), &"rb\0"[0]);
    }

    /**
     * Construct a FileInputStream borrowing a raw CFile* handle. Closing this
     * stream detaches it without closing the native handle.
     */
    FileInputStream(fp: CFile*) : _fp(fp), _ownsFile(false) {}

    ~FileInputStream() {
        close();
    }

    /**
     * Tell whether the stream currently has an open native handle.
     *
     * @return `true` when the underlying file is open.
     */
    const isOpen() : bool {
        return _fp != null;
    }

    // ── InputStream implementation ───────────────────────────────────────

    override read() : ::k::Optional<byte> {
        if (_fp == null) {
            return ::k::Optional<byte>();
        }
        raw : int = __k_io_file_fread_byte(_fp);
        if (raw < 0) {
            return ::k::Optional<byte>();
        }
        val : byte = (byte) raw;
        result : ::k::Optional<byte>;
        result.set(val);
        return result;
    }

    override read(buf: byte[], off: unsigned int, len: unsigned int) : Expected<unsigned int, ::k::io::StreamOutOfData> {
        if (_fp == null) {
            err : ::k::io::StreamOutOfData = ::k::io::StreamOutOfData::Closed;
            return Expected<unsigned int, ::k::io::StreamOutOfData>::error(err);
        }
        if (len == 0) {
            zero : unsigned int = 0;
            return Expected<unsigned int, ::k::io::StreamOutOfData>::expected(zero);
        }
         n : int = __k_io_file_fread(_fp, &buf[off], (int) len);
         if (n < 0) {
              // Propagate backend failures through the stream error channel.
              // The byte-stream API currently exposes closed/broken as the only
              // recoverable failure mode here.
              err : ::k::io::StreamOutOfData = ::k::io::StreamOutOfData::Closed;
              return Expected<unsigned int, ::k::io::StreamOutOfData>::error(err);
         }
        actual : unsigned int = (unsigned int) n;
        return Expected<unsigned int, ::k::io::StreamOutOfData>::expected(actual);
    }

    override read(buf: byte[]) : Expected<unsigned int, ::k::io::StreamOutOfData> {
        return read(buf, 0, (unsigned int) buf.size);
    }

    override skip(n: unsigned long) : unsigned long {
        skipped : unsigned long = 0;
        while (skipped < n) {
            if (read().hasValue() == false) return skipped;
            ++skipped;
        }
        return skipped;
    }

    override available() : Expected<unsigned int, ::k::io::StreamOutOfData> {
        zero : unsigned int = 0;
        return Expected<unsigned int, ::k::io::StreamOutOfData>::expected(zero);
    }

    override close() {
        // Detach before closing: fclose may suspend a managed task, and no one
        // else may then reach the handle.
        fp : CFile* = _fp;
        _fp = null;
        if (fp != null && _ownsFile) {
            __k_io_file_fclose(fp);
        }
    }

    // ── Additional ───────────────────────────────────────────────────────

    /** Return a FileDescriptor for the underlying OS file descriptor. */
    getFD() : FileDescriptor {
        if (_fp == null) {
            invalid : FileDescriptor;
            return invalid;
        }
        fd : FileDescriptor(__k_io_file_fileno(_fp));
        return fd;
    }
}


/**
 * Write bytes to a file-backed output stream.
 */
public class FileOutputStream : public OutputStream<byte> {
    _fp : CFile*;
    _ownsFile : bool;

public:
    /**
     * Open a file for writing (truncate mode) from a character array path.
     *
     * @param path Null-terminated file path.
     */
    FileOutputStream(path: const char[]) : _fp(null), _ownsFile(true) {
        _fp = __k_io_file_fopen(&path[0], &"wb\0"[0]);
    }

    /**
     * Open a file for writing with optional append mode from a character array path.
     *
     * @param path Null-terminated file path.
     * @param append `true` to append, `false` to truncate.
     */
    FileOutputStream(path: const char[], append: bool) : _fp(null), _ownsFile(true) {
        if (append) {
            _fp = __k_io_file_fopen(&path[0], &"ab\0"[0]);
        } else {
            _fp = __k_io_file_fopen(&path[0], &"wb\0"[0]);
        }
    }

    /**
     * Open a file for writing (truncate mode) from a Path.
     *
     * @param path File system path.
     */
    FileOutputStream(path: const Path&) : _fp(null), _ownsFile(true) {
        _fp = __k_io_file_fopen(path.nativePath(), &"wb\0"[0]);
    }

    /**
     * Open a file for writing with optional append mode from a Path.
     *
     * @param path File system path.
     * @param append `true` to append, `false` to truncate.
     */
    FileOutputStream(path: const Path&, append: bool) : _fp(null), _ownsFile(true) {
        if (append) {
            _fp = __k_io_file_fopen(path.nativePath(), &"ab\0"[0]);
        } else {
            _fp = __k_io_file_fopen(path.nativePath(), &"wb\0"[0]);
        }
    }

    /**
     * Construct a FileOutputStream borrowing a raw CFile* handle. Closing this
     * stream flushes and detaches it without closing the native handle.
     */
    FileOutputStream(fp: CFile*) : _fp(fp), _ownsFile(false) {}

    ~FileOutputStream() {
        if (_ownsFile) {
            close();
        } else {
            _fp = null;
        }
    }

    /**
     * Tell whether the stream currently has an open native handle.
     *
     * @return `true` when the underlying file is open.
     */
    const isOpen() : bool {
        return _fp != null;
    }

    // ── OutputStream implementation ──────────────────────────────────────

    override write(b: byte) : OutputStream<byte>& {
        if (_fp != null) {
            __k_io_file_fwrite_byte(_fp, (int) b);
        }
        return this;
    }

    override write(buf: const byte[], off: unsigned int, len: unsigned int) : OutputStream<byte>& {
        if (_fp != null && len > 0) {
            __k_io_file_fwrite(_fp, &buf[off], (int) len);
        }
        return this;
    }

    override write(buf: const byte[]) : OutputStream<byte>& {
        return write(buf, 0, (unsigned int) buf.size);
    }

    override flush() : OutputStream<byte>& {
        if (_fp != null) {
            if (__k_io_file_fflush(_fp) != 0) {
                throw IOException(__k_io_file_errno());
            }
        }
        return this;
    }

    override close() : OutputStream<byte>& {
        // Detach before closing or flushing, which may suspend a managed task.
        fp : CFile* = _fp;
        _fp = null;
        if (fp != null) {
            if (_ownsFile) {
                __k_io_file_fclose(fp);
            } else {
                __k_io_file_fflush(fp);
            }
        }
        return this;
    }

    // ── Additional ───────────────────────────────────────────────────────

    /** Return a FileDescriptor for the underlying OS file descriptor. */
    getFD() : FileDescriptor {
        if (_fp == null) {
            invalid : FileDescriptor;
            return invalid;
        }
        fd : FileDescriptor(__k_io_file_fileno(_fp));
        return fd;
    }
}

} // namespace io::file
