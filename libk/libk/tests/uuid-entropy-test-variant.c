/*
 * Isolated UUID runtime variant with deterministic entropy and node failure.
 * Copyright 2026 Emilien Kia
 * Licensed under the Apache License, Version 2.0.
 */
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include "../src/runtime/random_os.h"

static int failing_entropy(uint8_t* out, uint64_t length) {
    memset(out, 0, (size_t)length);
    return EIO;
}

static int missing_node_socket(int domain, int type, int protocol) {
    (void)domain;
    (void)type;
    (void)protocol;
    errno = ENODEV;
    return -1;
}

#define __k_random_os_fill failing_entropy
#define socket missing_node_socket
#define __k_uuid_random_bytes test_uuid_random_bytes
#define __k_uuid_random_u64 test_uuid_random_u64
#define __k_uuid_gregorian_time_100ns test_uuid_gregorian_time_100ns
#define __k_uuid_unix_time_millis test_uuid_unix_time_millis
#define __k_uuid_get_node_id test_uuid_get_node_id
#define __k_uuid_get_clock_sequence test_uuid_get_clock_sequence
#include "../src/runtime/uuid_ffi.c"
