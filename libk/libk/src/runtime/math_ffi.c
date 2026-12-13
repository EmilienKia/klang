/*
 * K Language runtime — private libm bridge for random distributions (C)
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

#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>

/*
 * Minimal thin wrappers over libm. Results are those of the platform libm and
 * are not promised to be bit-identical across implementations.
 */

double __k_math_log(double x) { return log(x); }

double __k_math_exp(double x) { return exp(x); }

double __k_math_sqrt(double x) { return sqrt(x); }

double __k_math_floor(double x) { return floor(x); }

/* Natural log of |Gamma(x)| using the reentrant form (no global signgam). */
double __k_math_lgamma(double x) {
    int sign = 0;
    return lgamma_r(x, &sign);
}

/* 1 when x is neither infinite nor NaN. */
int __k_math_is_finite(double x) { return isfinite(x) ? 1 : 0; }

/* Exact conversion of the low 53 bits of v to a double. */
double __k_math_u53_to_double(uint64_t v) { return (double)(v & 0x1FFFFFFFFFFFFFULL); }

/*
 * Checked truncating conversion. Returns 1 and stores the result when x is
 * finite and -2^63 <= trunc(x) < 2^63; otherwise returns 0 and leaves *out
 * untouched.
 */
int __k_math_to_int64_checked(double x, int64_t *out) {
    if (!isfinite(x) || x < -9223372036854775808.0 || x >= 9223372036854775808.0) {
        return 0;
    }
    *out = (int64_t)x;
    return 1;
}

/* log(1 + x) with full precision for small x. */
double __k_math_log1p(double x) { return log1p(x); }

/* Next representable double after x in the direction of y. */
double __k_math_nextafter(double x, double y) { return nextafter(x, y); }
