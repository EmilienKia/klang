# Random Sources and Distributions

**Module:** `k`

**Namespace:** `k::random`
**Linking:** Automatic, as part of the base standard library.

## Two-layer model

Random generation separates a **source of bytes** from a **distribution** that
transforms those bytes into values. Distributions borrow a source; they do not
own it. The source must remain alive for the entire lifetime of each borrowing
distribution.

The base library does not depend on OpenSSL. The optional
[`k::crypto`](crypto.md) library supplies a secure source implementing the same
abstraction.

## Byte sources

`RandomSource` provides exact-range byte filling, owned byte-array generation,
and unsigned byte, 32-bit and 64-bit accessors. Integer accessors interpret the
source byte stream in little-endian order, independently of machine byte order.

An invalid range must be rejected before changing the destination. Range checks
must not overflow when adding an offset and length. A valid empty range is a
no-op. A source operation must either fill the requested range or throw; partial
output must not be reported as successful. On backend failure, the requested
range is cleared and bytes outside that range remain unchanged. The operation
may already have consumed source state; failure does not rewind it.

Owned arrays returned by a source are ordinary arrays. Ownership does not imply
secure storage or automatic erasure of their contents.

### Common API

| Method | Result |
|---|---|
| `fill(buffer, offset, length)` | Fill a slice of an `unsigned byte[]`. |
| `fill(buffer)` | Fill the entire array. |
| `bytes(length)` | Return a newly allocated `unsigned byte[]!`. |
| `nextByte()` | Consume one byte. |
| `nextUInt32()` | Consume four bytes and decode an `unsigned int`. |
| `nextUInt64()` | Consume eight bytes and decode an `unsigned long`. |

Lengths and offsets are unsigned 32-bit integers. Whole-array operations must
reject arrays whose size is not representable by their length parameter.
`RandomException` is the common checked error base.
`RandomInvalidInputException` reports invalid arguments;
`RandomOperationException` reports generation failures and may include a
platform error number through `getErrno()`. `RandomNumericException` reports a
distribution computation outside its supported numerical range.

Source implementations may reuse `RandomSupport::checkRange(size, offset,
length)` for overflow-safe range validation. `UniformSampler::below32(source,
span)` and `below64(source, span)` provide shared unbiased unsigned sampling
in `[0, span)`; a zero span denotes the full width rather than an empty range.

### OS entropy

`OsEntropySource` obtains bytes from operating-system entropy facilities. It is
suitable for seeding deterministic generators without adding a dependency on
the crypto library. Its OS backend is cryptographically generated; it is not a
time-based seed generator.

OS failures must be observable. The source must not fall back to clocks,
process identifiers, `rand()`, or a deterministic generator. Applications
requiring the crypto library's provider policy should use
`k::crypto::SecureRandom`.

### Deterministic generation

`Pcg32` implements PCG-XSH-RR 64/32. It is intended for simulation, sampling,
and reproducible tests, **not cryptography**. A known seed and stream reproduce
the output; the generator must not be used for keys, tokens, unpredictable
nonces, or authentication secrets.

`StandardRandomSource` is a type alias for `Pcg32`, not another implementation
or a wrapper. Code requiring a particular reproducible algorithm should name
`Pcg32` explicitly.

`Pcg32(seed, stream)` uses the reference PCG initialization procedure. The
64-bit seed is retained; only the lower 63 bits of the stream selector identify
a stream. `fromEntropy()` initializes a new owned generator from the OS source;
`fromSource(source)` consumes sixteen bytes from a supplied borrowed source.
`clone()` explicitly duplicates the remaining state, including unread bytes.
Implicit copying must not duplicate a generator.

For a deterministic source, splitting a fill into multiple calls must preserve
the byte stream. Byte and integer accessors consume that same stream, including
remaining bytes from a generated word.

Duplicating a generator state duplicates its sequence. A fork likewise
duplicates process-local deterministic state; applications requiring independent
sequences must explicitly initialize independent generators. Sharing a mutable
generator requires external synchronization.

```k
module reproducible_random;

sample() : unsigned int throws(k::random::RandomException) {
    source : k::random::StandardRandomSource! =
        new k::random::StandardRandomSource(42uL, 54uL);
    try {
        return source->nextUInt32();
    } finally {
        delete source;
    }
}
```

## Distributions

Distribution constructors take a mutable non-null borrowed source and validated
parameters. They must not silently select a global generator. A source failure
is propagated, not replaced with a default result.

| Distribution | Result and parameter contract |
|---|---|
| `UniformUInt32`, `UniformUInt64` | Unsigned integer in the inclusive bounds; singleton and full-width ranges are supported. |
| `UniformInt32`, `UniformInt64` | Signed integer in the inclusive bounds, including signed extremes. |
| `UniformReal` | Floating-point value in a finite, ordered half-open interval `[minimum, maximum)`. |
| `Bernoulli` | Boolean with probability in `[0, 1]`; zero and one have exact endpoint behavior. |
| `Exponential` | Nonnegative floating-point value with a finite positive rate. |
| `Normal` | `double` with finite mean and finite nonnegative standard deviation; zero returns the mean without consuming the source. |
| `Poisson` | Nonnegative `long` with finite lambda in `[0, 1e9]`; lambda zero produces zero without consuming the source. |
| `Binomial(source, n, p)` | `long` successes; `n` in `[0, 2^53]`, `p` in `[0, 1]`; `p` 0 and 1 are exact and consume nothing. |
| `Geometric(source, p)` | `long` failures before the first success, `p` in `(0, 1]`; `p` 1 yields 0 without consuming the source. |
| `LogNormal(source, mu, sigma)` | `exp(mu + sigma Z)`, finite `mu`, finite `sigma >= 0`. |
| `Weibull(source, shape, scale)` | Value in `[0, inf)`, finite positive shape and scale. |
| `Gamma(source, shape, scale)` | Positive value; shape in `(0, 1e9]`, finite positive scale. |
| `Beta(source, alpha, beta)` | Value in `(0, 1]` after rounding; both parameters in `(0, 1e9]`. |
| `ChiSquared(source, dof)` | Positive value; finite positive degrees of freedom up to `2e9`, with representable positive `dof/2`. |
| `StudentT(source, dof)` | `double`; same degrees-of-freedom constraints as `ChiSquared`. |

Bounded integer generation uses rejection sampling rather than a biased modulo
reduction or floating-point conversion. Floating-point distributions represent
finite-precision approximations to their mathematical distributions. Bernoulli
probabilities are correspondingly quantized by the finite random-bit resolution.

Normal generation may cache a second variate. Resetting that cache does not
rewind the source. Distribution instances require external synchronization when
shared, even if their underlying source supports concurrent calls.

`Exponential` uses a stable inverse transform. `Normal` uses the Marsaglia polar
method. `Poisson` uses Knuth multiplication below lambda 10 and transformed
rejection at lambda 10 and above.

`Binomial` samples independent Bernoulli trials through geometric waiting times
(expected cost approximately `n * min(p, 1 - p) + 1` draws). Very large `n`
with `p` near `0.5` can therefore be expensive. `Geometric`
and `Weibull` use inverse transforms with `log1p`. `Gamma` uses Marsaglia-Tsang
and, below shape 1, the augmentation `G(a) = G(a + 1) * U^(1/a)`. `Gamma`,
`Beta`, `ChiSquared` and `StudentT` are composed in log space, so tiny shapes and
extreme ratios never produce `0/0` or NaN: `Beta` is `1 / (1 + exp(logY - logX))`,
`StudentT` is `Z * exp((log nu - log C) / 2)`. Gamma-family and `LogNormal`
draws use a stateless standard normal that discards the polar method's second
variate.

These distributions never clamp or substitute a fallback. Overflow, and
underflow of a strictly positive result to 0 (frequent for small shapes), throw
`RandomNumericException`. A `Beta` result that rounds to exactly 1.0 is returned
as 1.0. Out-of-range or non-finite parameters throw
`RandomInvalidInputException` at construction.

Poisson generation must not silently substitute a normal approximation or
clamp an out-of-range result. Unsupported numerical parameters and result
overflow are explicit errors.

Deterministic byte-stream reproducibility does not imply bit-identical
transcendental-distribution results across different architectures or mathematical
library implementations.

```k
module uniform_random;

roll() : unsigned int throws(k::random::RandomException) {
    source : k::random::StandardRandomSource(42uL, 54uL);
    die : k::random::UniformUInt32(source, 1u, 6u);
    return die.next();
}
```

## Security boundary

Applying a distribution to a secure source does not make it appropriate for
every cryptographic protocol. Protocols may require fixed-length uniform bytes,
unique nonces, domain-specific integer sampling, or managed private-key storage.
Crypto key and nonce operations must not accept a nonsecure generator through
an overridable security flag.

Random nonce generation is not a uniqueness guarantee. Applications must obey
the cipher's collision-risk and per-key usage limits.

## UUID integration

`k::Uuid::v4()`, `random()`, and the entropy-generating `v7()` overloads use
the shared OS source. They may throw `RandomOperationException` rather than
silently generate predictable identifiers when entropy is unavailable.

System-generated v1/v2/v6 clock sequences and fallback node identifiers likewise
propagate entropy failure. Explicit-value UUID builders remain deterministic.
Successful generation preserves UUID version and variant layouts.
