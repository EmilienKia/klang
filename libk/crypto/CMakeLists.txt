# ─────────────────────────────────────────────────────────────────────────────
# libk/crypto — Crypto standard library for the K language (module "k::crypto")
#
# This library is compiled from K source using the klangc compiler built
# by the klang/ sub-project.  It produces:
#   - libk.crypto.so   (shared library)
#   - libk.crypto.a    (static library)
#   - libk.crypto.kdi  (K descriptor interface for import resolution)
# ─────────────────────────────────────────────────────────────────────────────
set(LIBK_CRYPTO_DIGEST_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/digest.k)
set(LIBK_CRYPTO_GENERATED_SOURCE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated-sources)
set(LIBK_CRYPTO_DIGEST_CORE_SOURCE ${LIBK_CRYPTO_GENERATED_SOURCE_DIR}/digest.k)
set(LIBK_CRYPTO_IO_DIGEST_SOURCE ${LIBK_CRYPTO_GENERATED_SOURCE_DIR}/io_crypto_digest.k)

# digest.k contains both modules' implementations. K source files belong to a
# single module, so generate the two module-specific compiler inputs from the
# shared source at configure time.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${LIBK_CRYPTO_DIGEST_SOURCE}
)
file(READ ${LIBK_CRYPTO_DIGEST_SOURCE} _libk_crypto_digest_source)
set(_libk_crypto_io_marker "// KLANG_CRYPTO_IO_DIGEST_SOURCE")
string(FIND "${_libk_crypto_digest_source}" "${_libk_crypto_io_marker}"
       _libk_crypto_io_marker_offset)
if(_libk_crypto_io_marker_offset EQUAL -1)
    message(FATAL_ERROR "Missing crypto I/O digest source marker in digest.k")
endif()
string(LENGTH "${_libk_crypto_io_marker}" _libk_crypto_io_marker_length)
string(SUBSTRING "${_libk_crypto_digest_source}" 0
       ${_libk_crypto_io_marker_offset} _libk_crypto_digest_core)
math(EXPR _libk_crypto_io_source_offset
     "${_libk_crypto_io_marker_offset} + ${_libk_crypto_io_marker_length}")
string(SUBSTRING "${_libk_crypto_digest_source}" ${_libk_crypto_io_source_offset}
       -1 _libk_crypto_io_digest)
file(MAKE_DIRECTORY ${LIBK_CRYPTO_GENERATED_SOURCE_DIR})
file(WRITE ${LIBK_CRYPTO_DIGEST_CORE_SOURCE} "${_libk_crypto_digest_core}")
file(WRITE ${LIBK_CRYPTO_IO_DIGEST_SOURCE}
    "module k::io::crypto;\nimport k::crypto;\n${_libk_crypto_io_digest}")

set(LIBK_CRYPTO_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/crypto.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/capabilities.k
    ${LIBK_CRYPTO_DIGEST_CORE_SOURCE}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/hmac.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/hkdf.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/password_kdf.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/keys.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/asymmetric.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_capabilities.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_jose.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_secret.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_archive.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_legacy.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_io.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_time.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_bundle.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_builder.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_request.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_verify.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_crl.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_ocsp.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_info_access.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_crl_distribution_points.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_certificate_policies.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_name_constraints.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_dns_name.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/symmetric.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/secure_random.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/libcrypto_ffi.k
)
set(LIBK_CRYPTO_IO_SOURCES
    ${LIBK_CRYPTO_IO_DIGEST_SOURCE}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/hmac_stream.k
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cipher_stream.k
)

set(LIBK_CRYPTO_OPENSSL_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/openssl_ffi.c)
set(LIBK_CRYPTO_OPENSSL_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/openssl_ffi.o)
set(LIBK_CRYPTO_SYMMETRIC_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/symmetric_ffi.c)
set(LIBK_CRYPTO_SYMMETRIC_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/symmetric_ffi.o)
set(LIBK_CRYPTO_HMAC_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/hmac_ffi.c)
set(LIBK_CRYPTO_HMAC_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/hmac_ffi.o)
set(LIBK_CRYPTO_HKDF_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/hkdf_ffi.c)
set(LIBK_CRYPTO_HKDF_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/hkdf_ffi.o)
set(LIBK_CRYPTO_PASSWORD_KDF_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/password_kdf_ffi.c)
set(LIBK_CRYPTO_PASSWORD_KDF_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/password_kdf_ffi.o)
set(LIBK_CRYPTO_ASYMMETRIC_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/asymmetric_ffi.c)
set(LIBK_CRYPTO_ASYMMETRIC_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/asymmetric_ffi.o)
set(LIBK_CRYPTO_SERIALIZATION_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_ffi.c)
set(LIBK_CRYPTO_SERIALIZATION_FFI_H ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_ffi.h)
set(LIBK_CRYPTO_SERIALIZATION_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/serialization_ffi.o)
set(LIBK_CRYPTO_X509_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_ffi.c)
set(LIBK_CRYPTO_X509_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/x509_ffi.o)
set(LIBK_CRYPTO_X509_NAME_PREP_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_name_prep_ffi.c)
set(LIBK_CRYPTO_X509_NAME_PREP_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/x509_name_prep_ffi.o)
set(LIBK_CRYPTO_X509_IDNA_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_idna_ffi.c)
set(LIBK_CRYPTO_X509_IDNA_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/x509_idna_ffi.o)
set(LIBK_CRYPTO_X509_CRL_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_crl_ffi.c)
set(LIBK_CRYPTO_X509_CRL_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/x509_crl_ffi.o)
set(LIBK_CRYPTO_X509_OCSP_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_ocsp_ffi.c)
set(LIBK_CRYPTO_X509_OCSP_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/x509_ocsp_ffi.o)
set(LIBK_CRYPTO_SECURE_RANDOM_FFI_C ${CMAKE_CURRENT_SOURCE_DIR}/src/secure_random_ffi.c)
set(LIBK_CRYPTO_SECURE_RANDOM_FFI_H ${CMAKE_CURRENT_SOURCE_DIR}/src/secure_random_ffi.h)
set(LIBK_CRYPTO_SECURE_RANDOM_FFI_OBJ ${CMAKE_CURRENT_BINARY_DIR}/secure_random_ffi.o)
set(LIBK_CRYPTO_CCM_C ${CMAKE_CURRENT_SOURCE_DIR}/src/ccm_engine.c)
set(LIBK_CRYPTO_CCM_H ${CMAKE_CURRENT_SOURCE_DIR}/src/ccm_engine.h)
set(LIBK_CRYPTO_CCM_OBJ ${CMAKE_CURRENT_BINARY_DIR}/ccm_engine.o)
set(LIBK_CRYPTO_C_FLAGS -c -fPIC -fexceptions -fasynchronous-unwind-tables -pthread
    -I${OPENSSL_INCLUDE_DIR})
if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND LIBK_CRYPTO_C_FLAGS -DNDEBUG)
endif()

# Optional ICU: RFC 4518 string preparation for X.509 name comparison (x509_name_prep_ffi.c)
# and UTS #46 DNS name conversion (x509_idna_ffi.c), both built with these flags.
set(LIBK_CRYPTO_NAME_PREP_C_FLAGS -DK_X509_HAVE_ICU=0)
set(LIBK_CRYPTO_ICU_LINK_ARGS)
set(LIBK_CRYPTO_PC_ICU "")
if(KLANG_HAVE_ICU)
    set(LIBK_CRYPTO_NAME_PREP_C_FLAGS -DK_X509_HAVE_ICU=1)
    set(LIBK_CRYPTO_PC_ICU " -licuuc -licui18n -licudata")
    foreach(_dir ${ICU_INCLUDE_DIRS})
        list(APPEND LIBK_CRYPTO_NAME_PREP_C_FLAGS -I${_dir})
    endforeach()
    foreach(_dir ${ICU_LIBRARY_DIRS})
        list(APPEND LIBK_CRYPTO_ICU_LINK_ARGS -L ${_dir})
    endforeach()
    foreach(_lib ${ICU_LIBRARIES})
        list(APPEND LIBK_CRYPTO_ICU_LINK_ARGS -l ${_lib})
    endforeach()
endif()

set(LIBK_CRYPTO_SERIALIZATION_NATIVE_OBJECTS)
foreach(_serialization_source
        serialization_error_queue.c serialization_json.cpp serialization_json_ffi.cpp serialization_ssh.c
        serialization_pkcs12.c serialization_archive_ffi.c)
    get_filename_component(_serialization_name "${_serialization_source}" NAME_WE)
    set(_serialization_object "${CMAKE_CURRENT_BINARY_DIR}/${_serialization_name}.o")
    set(_serialization_compiler "${CMAKE_C_COMPILER}")
    set(_serialization_flags ${LIBK_CRYPTO_C_FLAGS})
    if(_serialization_source MATCHES "\\.cpp$")
        set(_serialization_compiler "${CMAKE_CXX_COMPILER}")
        list(APPEND _serialization_flags -std=c++20)
    endif()
    add_custom_command(
        OUTPUT "${_serialization_object}"
        COMMAND "${_serialization_compiler}" ${_serialization_flags}
                -I${CMAKE_CURRENT_SOURCE_DIR}/src/compat
                -o "${_serialization_object}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/${_serialization_source}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/${_serialization_source}"
                ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_ffi.h
                ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_json.h
                ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_error_queue.h
                ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_ssh.h
                ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_pkcs12.h
                ${CMAKE_CURRENT_SOURCE_DIR}/src/compat/klang_bcrypt_compat.h
        COMMENT "Compiling libk-crypto ${_serialization_source}"
        VERBATIM
    )
    list(APPEND LIBK_CRYPTO_SERIALIZATION_NATIVE_OBJECTS "${_serialization_object}")
endforeach()
foreach(_bcrypt_source bcrypt_pbkdf.c blowfish.c)
    get_filename_component(_bcrypt_name "${_bcrypt_source}" NAME_WE)
    set(_bcrypt_object "${CMAKE_CURRENT_BINARY_DIR}/${_bcrypt_name}.o")
    add_custom_command(
        OUTPUT "${_bcrypt_object}"
        COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
                -I${CMAKE_CURRENT_SOURCE_DIR}/src/compat
                -o "${_bcrypt_object}"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/${_bcrypt_source}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/compat/${_bcrypt_source}"
                ${CMAKE_CURRENT_SOURCE_DIR}/src/compat/klang_bcrypt_compat.h
                ${CMAKE_CURRENT_SOURCE_DIR}/src/compat/blf.h
        COMMENT "Compiling libk-crypto ${_bcrypt_source}"
        VERBATIM
    )
    list(APPEND LIBK_CRYPTO_SERIALIZATION_NATIVE_OBJECTS "${_bcrypt_object}")
endforeach()
set(LIBK_CRYPTO_SERIALIZATION_IO_OBJ "${CMAKE_CURRENT_BINARY_DIR}/serialization_io_ffi.o")
add_custom_command(
    OUTPUT "${LIBK_CRYPTO_SERIALIZATION_IO_OBJ}"
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o "${LIBK_CRYPTO_SERIALIZATION_IO_OBJ}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_io_ffi.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_io_ffi.c"
    COMMENT "Compiling libk-crypto serialization I/O bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_OPENSSL_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_OPENSSL_FFI_OBJ} ${LIBK_CRYPTO_OPENSSL_FFI_C}
    DEPENDS ${LIBK_CRYPTO_OPENSSL_FFI_C}
    COMMENT "Compiling libk-crypto OpenSSL FFI wrappers (openssl_ffi.c)"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_SYMMETRIC_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_SYMMETRIC_FFI_OBJ} ${LIBK_CRYPTO_SYMMETRIC_FFI_C}
    DEPENDS ${LIBK_CRYPTO_SYMMETRIC_FFI_C} ${LIBK_CRYPTO_CCM_H}
            ${LIBK_CRYPTO_SECURE_RANDOM_FFI_H}
    COMMENT "Compiling libk-crypto symmetric OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_SECURE_RANDOM_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_SECURE_RANDOM_FFI_OBJ} ${LIBK_CRYPTO_SECURE_RANDOM_FFI_C}
    DEPENDS ${LIBK_CRYPTO_SECURE_RANDOM_FFI_C} ${LIBK_CRYPTO_SECURE_RANDOM_FFI_H}
    COMMENT "Compiling libk-crypto secure random OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_HMAC_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_HMAC_FFI_OBJ} ${LIBK_CRYPTO_HMAC_FFI_C}
    DEPENDS ${LIBK_CRYPTO_HMAC_FFI_C}
    COMMENT "Compiling libk-crypto HMAC OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_HKDF_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_HKDF_FFI_OBJ} ${LIBK_CRYPTO_HKDF_FFI_C}
    DEPENDS ${LIBK_CRYPTO_HKDF_FFI_C}
    COMMENT "Compiling libk-crypto HKDF OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_PASSWORD_KDF_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_PASSWORD_KDF_FFI_OBJ} ${LIBK_CRYPTO_PASSWORD_KDF_FFI_C}
    DEPENDS ${LIBK_CRYPTO_PASSWORD_KDF_FFI_C}
    COMMENT "Compiling libk-crypto password KDF OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_ASYMMETRIC_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_ASYMMETRIC_FFI_OBJ} ${LIBK_CRYPTO_ASYMMETRIC_FFI_C}
    DEPENDS ${LIBK_CRYPTO_ASYMMETRIC_FFI_C} ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_verify_core.h
    COMMENT "Compiling libk-crypto asymmetric capability OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_SERIALIZATION_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_SERIALIZATION_FFI_OBJ} ${LIBK_CRYPTO_SERIALIZATION_FFI_C}
    DEPENDS ${LIBK_CRYPTO_SERIALIZATION_FFI_C} ${LIBK_CRYPTO_SERIALIZATION_FFI_H}
    COMMENT "Compiling libk-crypto key serialization OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_X509_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_X509_FFI_OBJ} ${LIBK_CRYPTO_X509_FFI_C}
    DEPENDS ${LIBK_CRYPTO_X509_FFI_C} ${LIBK_CRYPTO_SERIALIZATION_FFI_H}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_error_queue.h
            ${CMAKE_CURRENT_SOURCE_DIR}/src/x509_verify_core.h
    COMMENT "Compiling libk-crypto X.509 OpenSSL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_X509_NAME_PREP_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS} ${LIBK_CRYPTO_NAME_PREP_C_FLAGS}
            -o ${LIBK_CRYPTO_X509_NAME_PREP_FFI_OBJ} ${LIBK_CRYPTO_X509_NAME_PREP_FFI_C}
    DEPENDS ${LIBK_CRYPTO_X509_NAME_PREP_FFI_C} ${LIBK_CRYPTO_SERIALIZATION_FFI_H}
    COMMENT "Compiling libk-crypto X.509 name string preparation bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_X509_IDNA_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS} ${LIBK_CRYPTO_NAME_PREP_C_FLAGS}
            -o ${LIBK_CRYPTO_X509_IDNA_FFI_OBJ} ${LIBK_CRYPTO_X509_IDNA_FFI_C}
    DEPENDS ${LIBK_CRYPTO_X509_IDNA_FFI_C} ${LIBK_CRYPTO_SERIALIZATION_FFI_H}
    COMMENT "Compiling libk-crypto X.509 internationalized DNS name bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_X509_CRL_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_X509_CRL_FFI_OBJ} ${LIBK_CRYPTO_X509_CRL_FFI_C}
    DEPENDS ${LIBK_CRYPTO_X509_CRL_FFI_C} ${LIBK_CRYPTO_SERIALIZATION_FFI_H}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_error_queue.h
    COMMENT "Compiling libk-crypto X.509 CRL bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_X509_OCSP_FFI_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_X509_OCSP_FFI_OBJ} ${LIBK_CRYPTO_X509_OCSP_FFI_C}
    DEPENDS ${LIBK_CRYPTO_X509_OCSP_FFI_C} ${LIBK_CRYPTO_SERIALIZATION_FFI_H}
            ${CMAKE_CURRENT_SOURCE_DIR}/src/serialization_error_queue.h
    COMMENT "Compiling libk-crypto X.509 OCSP bridge"
    VERBATIM
)

add_custom_command(
    OUTPUT ${LIBK_CRYPTO_CCM_OBJ}
    COMMAND ${CMAKE_C_COMPILER} ${LIBK_CRYPTO_C_FLAGS}
            -o ${LIBK_CRYPTO_CCM_OBJ} ${LIBK_CRYPTO_CCM_C}
    DEPENDS ${LIBK_CRYPTO_CCM_C} ${LIBK_CRYPTO_CCM_H}
    COMMENT "Compiling libk-crypto streaming CCM engine"
    VERBATIM
)

set(LIBK_CRYPTO_OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR})
set(LIBK_CRYPTO_SO  ${LIBK_CRYPTO_OUTPUT_DIR}/libk.crypto.so)
set(LIBK_CRYPTO_A   ${LIBK_CRYPTO_OUTPUT_DIR}/libk.crypto.a)
set(LIBK_CRYPTO_KDI ${LIBK_CRYPTO_OUTPUT_DIR}/libk.crypto.kdi)
set(LIBK_CRYPTO_KDI_LINK ${LIBK_CRYPTO_OUTPUT_DIR}/k.crypto.kdi)
set(LIBK_CRYPTO_IO_SO ${LIBK_CRYPTO_OUTPUT_DIR}/libk.io.crypto.so)
set(LIBK_CRYPTO_IO_A ${LIBK_CRYPTO_OUTPUT_DIR}/libk.io.crypto.a)
set(LIBK_CRYPTO_IO_KDI ${LIBK_CRYPTO_OUTPUT_DIR}/libk.io.crypto.kdi)
set(LIBK_CRYPTO_IO_KDI_LINK ${LIBK_CRYPTO_OUTPUT_DIR}/k.io.crypto.kdi)
set(LIBK_CRYPTO_MD_DOC_ROOT ${LIBK_CRYPTO_OUTPUT_DIR}/doc/md)
set(LIBK_CRYPTO_DOC_STAMP ${LIBK_CRYPTO_MD_DOC_ROOT}/.docgen.stamp)
set(LIBK_CRYPTO_IO_MD_DOC_STAMP ${LIBK_CRYPTO_MD_DOC_ROOT}/k::io::crypto/.docgen.stamp)
set(LIBK_CRYPTO_HTML_DOC_ROOT ${LIBK_CRYPTO_OUTPUT_DIR}/doc/html)
set(LIBK_CRYPTO_HTML_DOC_STAMP ${LIBK_CRYPTO_HTML_DOC_ROOT}/.docgen-html.stamp)
set(LIBK_CRYPTO_IO_HTML_DOC_STAMP ${LIBK_CRYPTO_HTML_DOC_ROOT}/k::io::crypto/.docgen-html.stamp)

configure_file(libk.crypto.pc.in "${LIBK_CRYPTO_OUTPUT_DIR}/libk.crypto.pc" @ONLY)

# ── Compile the K crypto library using klangc ────────────────────────────────
# klangc places --lib dependencies after the native objects.
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_SO} ${LIBK_CRYPTO_A} ${LIBK_CRYPTO_KDI}
    COMMAND $<TARGET_FILE:klangc>
        --dyn-lib --static-lib
        --module-name k::crypto
        --lib ${OPENSSL_CRYPTO_LIBRARY}
        --lib pthread
        --lib stdc++
        ${LIBK_CRYPTO_ICU_LINK_ARGS}
        ${LIBK_CRYPTO_SOURCES}
        ${LIBK_CRYPTO_OPENSSL_FFI_OBJ}
        ${LIBK_CRYPTO_SYMMETRIC_FFI_OBJ}
        ${LIBK_CRYPTO_HMAC_FFI_OBJ}
        ${LIBK_CRYPTO_HKDF_FFI_OBJ}
        ${LIBK_CRYPTO_PASSWORD_KDF_FFI_OBJ}
        ${LIBK_CRYPTO_ASYMMETRIC_FFI_OBJ}
        ${LIBK_CRYPTO_SERIALIZATION_FFI_OBJ}
        ${LIBK_CRYPTO_X509_FFI_OBJ}
        ${LIBK_CRYPTO_X509_NAME_PREP_FFI_OBJ}
        ${LIBK_CRYPTO_X509_IDNA_FFI_OBJ}
        ${LIBK_CRYPTO_X509_CRL_FFI_OBJ}
        ${LIBK_CRYPTO_X509_OCSP_FFI_OBJ}
        ${LIBK_CRYPTO_SERIALIZATION_NATIVE_OBJECTS}
        ${LIBK_CRYPTO_SERIALIZATION_IO_OBJ}
        ${LIBK_CRYPTO_SECURE_RANDOM_FFI_OBJ}
        ${LIBK_CRYPTO_CCM_OBJ}
    DEPENDS klangc libk_stdlib ${LIBK_CRYPTO_SOURCES}
            ${LIBK_CRYPTO_OPENSSL_FFI_OBJ} ${LIBK_CRYPTO_SYMMETRIC_FFI_OBJ}
            ${LIBK_CRYPTO_HMAC_FFI_OBJ} ${LIBK_CRYPTO_HKDF_FFI_OBJ}
            ${LIBK_CRYPTO_PASSWORD_KDF_FFI_OBJ} ${LIBK_CRYPTO_ASYMMETRIC_FFI_OBJ}
            ${LIBK_CRYPTO_CCM_OBJ} ${LIBK_CRYPTO_SECURE_RANDOM_FFI_OBJ}
            ${LIBK_CRYPTO_SERIALIZATION_FFI_OBJ} ${LIBK_CRYPTO_X509_FFI_OBJ}
            ${LIBK_CRYPTO_X509_NAME_PREP_FFI_OBJ} ${LIBK_CRYPTO_X509_IDNA_FFI_OBJ}
            ${LIBK_CRYPTO_X509_CRL_FFI_OBJ} ${LIBK_CRYPTO_X509_OCSP_FFI_OBJ}
            ${LIBK_CRYPTO_SERIALIZATION_NATIVE_OBJECTS}
            ${LIBK_CRYPTO_SERIALIZATION_IO_OBJ}
            ${OPENSSL_CRYPTO_LIBRARY}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Compiling K crypto standard library (module k::crypto)"
    VERBATIM
)
# The resolver uses the module-name-based filename k.crypto.kdi, while the
# compiler emits libk.crypto.kdi next to the library.
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_KDI_LINK}
    COMMAND ${CMAKE_COMMAND} -E create_symlink libk.crypto.kdi k.crypto.kdi
    DEPENDS ${LIBK_CRYPTO_KDI}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Creating k.crypto.kdi symlink for the directory-based resolver"
    VERBATIM
)
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_IO_SO} ${LIBK_CRYPTO_IO_A} ${LIBK_CRYPTO_IO_KDI}
    COMMAND $<TARGET_FILE:klangc>
        --dyn-lib --static-lib
        --module-name k::io::crypto
        --lib ${LIBK_CRYPTO_SO}
        ${LIBK_CRYPTO_IO_SOURCES}
    DEPENDS klangc libk_stdlib ${LIBK_CRYPTO_SO} ${LIBK_CRYPTO_KDI_LINK}
            ${LIBK_CRYPTO_IO_SOURCES}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Compiling K crypto I/O module (module k::io::crypto)"
    VERBATIM
)
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_IO_KDI_LINK}
    COMMAND ${CMAKE_COMMAND} -E create_symlink libk.io.crypto.kdi k.io.crypto.kdi
    DEPENDS ${LIBK_CRYPTO_IO_KDI}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Creating k.io.crypto.kdi symlink for the directory-based resolver"
    VERBATIM
)
add_custom_target(libk_crypto_stdlib ALL
    DEPENDS ${LIBK_CRYPTO_SO} ${LIBK_CRYPTO_A} ${LIBK_CRYPTO_KDI} ${LIBK_CRYPTO_KDI_LINK}
            ${LIBK_CRYPTO_IO_SO} ${LIBK_CRYPTO_IO_A} ${LIBK_CRYPTO_IO_KDI}
            ${LIBK_CRYPTO_IO_KDI_LINK}
)
add_dependencies(libk_crypto_stdlib libk_stdlib)

# ── Generate Markdown documentation from the produced KDI ────────────────────
# Output tree root: ${LIBK_CRYPTO_MD_DOC_ROOT}/k::crypto/
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_DOC_STAMP}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${LIBK_CRYPTO_MD_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LIBK_CRYPTO_MD_DOC_ROOT}/k::crypto"
    COMMAND $<TARGET_FILE:kdi-tool> docgen --md ${LIBK_CRYPTO_KDI} ${LIBK_CRYPTO_MD_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E touch ${LIBK_CRYPTO_DOC_STAMP}
    DEPENDS kdi-tool ${LIBK_CRYPTO_KDI}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Generating libk.crypto Markdown documentation"
    VERBATIM
)
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_IO_MD_DOC_STAMP}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${LIBK_CRYPTO_MD_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LIBK_CRYPTO_MD_DOC_ROOT}/k::io::crypto"
    COMMAND $<TARGET_FILE:kdi-tool> docgen --md ${LIBK_CRYPTO_IO_KDI} ${LIBK_CRYPTO_MD_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E touch ${LIBK_CRYPTO_IO_MD_DOC_STAMP}
    DEPENDS kdi-tool ${LIBK_CRYPTO_IO_KDI}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Generating libk.crypto I/O Markdown documentation"
    VERBATIM
)

# ── Generate static HTML documentation from the produced KDI ─────────────────
# Output tree root: ${LIBK_CRYPTO_HTML_DOC_ROOT}/k::crypto/
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_HTML_DOC_STAMP}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${LIBK_CRYPTO_HTML_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LIBK_CRYPTO_HTML_DOC_ROOT}/k::crypto"
    COMMAND $<TARGET_FILE:kdi-tool> docgen --html ${LIBK_CRYPTO_KDI} ${LIBK_CRYPTO_HTML_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E touch ${LIBK_CRYPTO_HTML_DOC_STAMP}
    DEPENDS kdi-tool ${LIBK_CRYPTO_KDI}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Generating libk.crypto HTML documentation"
    VERBATIM
)
add_custom_command(
    OUTPUT ${LIBK_CRYPTO_IO_HTML_DOC_STAMP}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${LIBK_CRYPTO_HTML_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LIBK_CRYPTO_HTML_DOC_ROOT}/k::io::crypto"
    COMMAND $<TARGET_FILE:kdi-tool> docgen --html ${LIBK_CRYPTO_IO_KDI} ${LIBK_CRYPTO_HTML_DOC_ROOT}
    COMMAND ${CMAKE_COMMAND} -E touch ${LIBK_CRYPTO_IO_HTML_DOC_STAMP}
    DEPENDS kdi-tool ${LIBK_CRYPTO_IO_KDI}
    WORKING_DIRECTORY ${LIBK_CRYPTO_OUTPUT_DIR}
    COMMENT "Generating libk.crypto I/O HTML documentation"
    VERBATIM
)

add_custom_target(libk_crypto_stdlib_doc ALL
    DEPENDS ${LIBK_CRYPTO_DOC_STAMP} ${LIBK_CRYPTO_HTML_DOC_STAMP}
            ${LIBK_CRYPTO_IO_MD_DOC_STAMP} ${LIBK_CRYPTO_IO_HTML_DOC_STAMP}
)
add_dependencies(libk_crypto_stdlib_doc libk_crypto_stdlib)

# ── Export paths so compiler and tests can find the crypto stdlib ─────────────
set(KLANG_LIBK_CRYPTO_KDI_DIR "${LIBK_CRYPTO_OUTPUT_DIR}" CACHE INTERNAL
    "Directory containing k.crypto.kdi (K crypto descriptor)" FORCE)
set(KLANG_LIBK_CRYPTO_LIB_DIR "${LIBK_CRYPTO_OUTPUT_DIR}" CACHE INTERNAL
    "Directory containing libk.crypto and libk.io.crypto binaries" FORCE)

# ── Crypto test helper and registration macro ─────────────────────────────────
add_library(libk-crypto-test-helpers STATIC tests/crypto_test_helpers.cpp)
target_link_libraries(libk-crypto-test-helpers PUBLIC klang-test-helpers ${CMAKE_DL_LIBS})
target_include_directories(libk-crypto-test-helpers PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_definitions(libk-crypto-test-helpers PUBLIC
    LIBK_KDI_DIR="${KLANG_STDLIB_KDI_DIR}"
    LIBK_LIB_DIR="${KLANG_STDLIB_LIB_DIR}"
    LIBK_CRYPTO_KDI_DIR="${LIBK_CRYPTO_OUTPUT_DIR}"
    LIBK_CRYPTO_LIB_DIR="${LIBK_CRYPTO_OUTPUT_DIR}"
)
add_dependencies(libk-crypto-test-helpers libk_stdlib libk_crypto_stdlib)

macro(libk_crypto_add_test TARGET TIMEOUT)
    add_executable(${TARGET} ${ARGN})
    target_link_libraries(${TARGET} PRIVATE libk-crypto-test-helpers Catch2::Catch2WithMain)
    add_dependencies(${TARGET} libk_stdlib libk_crypto_stdlib)
    add_test(NAME ${TARGET} COMMAND ${TARGET})
    klang_scale_ctest_timeout(_libk_crypto_test_timeout "${TIMEOUT}")
    set_tests_properties(${TARGET} PROPERTIES TIMEOUT "${_libk_crypto_test_timeout}")
endmacro()

libk_crypto_add_test(libk-crypto-tests 120 tests/test-crypto.cpp)
libk_crypto_add_test(libk-crypto-hmac-tests 120
    tests/test-hmac.cpp tests/test-hmac-stream.cpp tests/test-hmac-capabilities.cpp)
target_include_directories(libk-crypto-hmac-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-hmac-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-hkdf-tests 120
    tests/test-hkdf.cpp tests/test-hkdf-capabilities.cpp)
target_include_directories(libk-crypto-hkdf-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-hkdf-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-password-kdf-tests 120 tests/test-password-kdf.cpp
    tests/test-password-kdf-capabilities.cpp)
target_include_directories(libk-crypto-password-kdf-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-password-kdf-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY} pthread)
libk_crypto_add_test(libk-crypto-secure-random-tests 120 tests/test-secure-random.cpp)
libk_crypto_add_test(libk-crypto-asymmetric-tests 120
    tests/test-asymmetric-capabilities.cpp tests/test-asymmetric-keys.cpp)
target_include_directories(libk-crypto-asymmetric-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-asymmetric-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-serialization-tests 120 tests/test-serialization.cpp)
target_include_directories(libk-crypto-serialization-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-serialization-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
add_executable(libk-crypto-x509-tests tests/test-x509.cpp tests/test-x509-builder.cpp tests/test-x509-request.cpp tests/test-x509-verify.cpp tests/test-x509-crl.cpp tests/test-x509-ocsp.cpp tests/test-x509-issuance.cpp)
target_link_libraries(libk-crypto-x509-tests PRIVATE libk-crypto-test-helpers Catch2::Catch2WithMain)
add_dependencies(libk-crypto-x509-tests libk_stdlib libk_crypto_stdlib)
# The RSA PKCS#1 signing cases (tag [rsa-pkcs1]) dominate the runtime: the main CTest entry
# excludes them and a dedicated entry of the same binary runs them, so every case runs once.
klang_scale_ctest_timeout(_libk_crypto_x509_timeout 120)
# The request RSA cases (tag [rsa-pkcs1-request]) have their own entry to keep each entry within budget.
add_test(NAME libk-crypto-x509-tests COMMAND libk-crypto-x509-tests "~[rsa-pkcs1]~[rsa-pkcs1-request]~[rsa-pkcs1-crl]~[rsa-pkcs1-direct]~[bundle]")
add_test(NAME libk-crypto-x509-rsa-tests COMMAND libk-crypto-x509-tests "[rsa-pkcs1]")
add_test(NAME libk-crypto-x509-request-rsa-tests COMMAND libk-crypto-x509-tests "[rsa-pkcs1-request]")
# The PEM bundle cases (tag [bundle]) have their own entry.
add_test(NAME libk-crypto-x509-bundle-tests COMMAND libk-crypto-x509-tests "[bundle]")
# The CRL RSA cases (tag [rsa-pkcs1-crl]) likewise have their own entry.
add_test(NAME libk-crypto-x509-crl-rsa-tests COMMAND libk-crypto-x509-tests "[rsa-pkcs1-crl]")
# The direct-check RSA cases (tag [rsa-pkcs1-direct]) likewise have their own entry.
add_test(NAME libk-crypto-x509-direct-rsa-tests COMMAND libk-crypto-x509-tests "[rsa-pkcs1-direct]")
set_tests_properties(libk-crypto-x509-tests libk-crypto-x509-rsa-tests libk-crypto-x509-request-rsa-tests libk-crypto-x509-crl-rsa-tests libk-crypto-x509-direct-rsa-tests libk-crypto-x509-bundle-tests
    PROPERTIES TIMEOUT "${_libk_crypto_x509_timeout}")
target_include_directories(libk-crypto-x509-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-x509-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-x509-info-access-tests 120 tests/test-x509-info-access.cpp)
target_include_directories(libk-crypto-x509-info-access-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-x509-info-access-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-x509-crl-distribution-points-tests 120 tests/test-x509-crl-distribution-points.cpp)
target_include_directories(libk-crypto-x509-crl-distribution-points-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-x509-crl-distribution-points-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-x509-certificate-policies-tests 120 tests/test-x509-certificate-policies.cpp)
target_include_directories(libk-crypto-x509-certificate-policies-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-x509-certificate-policies-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
libk_crypto_add_test(libk-crypto-x509-idna-tests 120 tests/test-x509-idna.cpp)
libk_crypto_add_test(libk-crypto-x509-name-constraints-tests 120 tests/test-x509-name-constraints.cpp)
target_include_directories(libk-crypto-x509-name-constraints-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-x509-name-constraints-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
# Native core tests compile the bridge directly; asymmetric_ffi.c provides __k_asym_public_new.
add_executable(libk-crypto-serialization-native-tests tests/test-serialization-native.cpp
    src/serialization_ffi.c src/asymmetric_ffi.c src/serialization_error_queue.c)
target_include_directories(libk-crypto-serialization-native-tests PRIVATE ${OPENSSL_INCLUDE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(libk-crypto-serialization-native-tests PRIVATE Catch2::Catch2WithMain ${OPENSSL_CRYPTO_LIBRARY} pthread)
add_test(NAME libk-crypto-serialization-native-tests COMMAND libk-crypto-serialization-native-tests)
klang_scale_ctest_timeout(_ser_native_timeout 120)
set_tests_properties(libk-crypto-serialization-native-tests PROPERTIES TIMEOUT "${_ser_native_timeout}")
libk_crypto_add_test(libk-crypto-serialization-io-tests 120 tests/test-serialization-io.cpp)
libk_crypto_add_test(libk-crypto-serialization-jose-tests 120 tests/test-serialization-jose.cpp)
libk_crypto_add_test(libk-crypto-serialization-secret-tests 120 tests/test-serialization-secret.cpp)
libk_crypto_add_test(libk-crypto-serialization-archive-tests 120 tests/test-serialization-archive.cpp)
libk_crypto_add_test(libk-crypto-serialization-legacy-api-tests 120 tests/test-serialization-legacy-api.cpp)

macro(libk_crypto_add_native_serialization_test TARGET)
    add_executable(${TARGET} ${ARGN})
    target_include_directories(${TARGET} PRIVATE ${OPENSSL_INCLUDE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/src/compat)
    target_link_libraries(${TARGET} PRIVATE Catch2::Catch2WithMain ${OPENSSL_CRYPTO_LIBRARY} pthread)
    add_test(NAME ${TARGET} COMMAND ${TARGET})
    klang_scale_ctest_timeout(_native_serialization_timeout 120)
    set_tests_properties(${TARGET} PROPERTIES TIMEOUT "${_native_serialization_timeout}")
endmacro()
libk_crypto_add_native_serialization_test(libk-crypto-serialization-json-native-tests
    tests/test-serialization-json.cpp src/serialization_json.cpp src/serialization_error_queue.c)
libk_crypto_add_native_serialization_test(libk-crypto-serialization-ssh-native-tests
    tests/test-serialization-ssh.cpp src/serialization_ssh.c src/serialization_error_queue.c
    src/compat/bcrypt_pbkdf.c src/compat/blowfish.c)
libk_crypto_add_native_serialization_test(libk-crypto-serialization-pkcs12-native-tests
    tests/test-serialization-pkcs12.cpp src/serialization_pkcs12.c src/serialization_error_queue.c)
libk_crypto_add_native_serialization_test(libk-crypto-bcrypt-pbkdf-tests
    tests/test-bcrypt-pbkdf.cpp src/compat/bcrypt_pbkdf.c src/compat/blowfish.c)
libk_crypto_add_native_serialization_test(libk-crypto-serialization-legacy-tests
    tests/test-serialization-legacy.cpp src/serialization_ffi.c src/asymmetric_ffi.c
    src/serialization_error_queue.c)
target_include_directories(libk-crypto-secure-random-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-secure-random-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY} pthread)
libk_crypto_add_test(libk-crypto-symmetric-tests 120
    tests/test-symmetric-descriptors.cpp tests/test-symmetric-cipher-streams.cpp)
target_sources(libk-crypto-symmetric-tests PRIVATE tests/test-crypto-capabilities.cpp)
target_include_directories(libk-crypto-symmetric-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-symmetric-tests PRIVATE ${OPENSSL_CRYPTO_LIBRARY})
add_executable(libk-crypto-ccm-engine-tests tests/test-ccm-engine.cpp src/ccm_engine.c)
target_include_directories(libk-crypto-ccm-engine-tests PRIVATE ${OPENSSL_INCLUDE_DIR})
target_link_libraries(libk-crypto-ccm-engine-tests PRIVATE Catch2::Catch2WithMain ${OPENSSL_CRYPTO_LIBRARY})
add_test(NAME libk-crypto-ccm-engine-tests COMMAND libk-crypto-ccm-engine-tests)
klang_scale_ctest_timeout(_ccm_test_timeout 120)
set_tests_properties(libk-crypto-ccm-engine-tests PROPERTIES TIMEOUT "${_ccm_test_timeout}")