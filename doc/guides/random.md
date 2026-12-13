# Choosing a Random Source

Random generation has two layers: a source supplies bytes, and a distribution
turns those bytes into values. The base library provides both layers without
requiring the crypto library.

## Choose the source first

Use `k::random::StandardRandomSource` for ordinary simulation and sampling. It
is an alias for `Pcg32`, so an explicitly supplied seed and stream allow a run
to be reproduced. It is not suitable for secrets or unpredictable tokens.

Use `k::random::OsEntropySource` to initialize deterministic generators from
operating-system entropy. Failure is reported rather than silently replacing
entropy with a time-based seed or weak generator.

Use `k::crypto::SecureRandom` for crypto random bytes. Import `k::crypto` and
link the crypto library. OpenSSL is a private backend, not part of the K API.

## Bind a distribution

Construct a distribution with its parameters and a mutable borrowed source.
Keep the source alive longer than the distribution. Multiple distributions
may borrow one source, but their calls consume the same sequence; changing
call order changes a deterministic run.

```k
module simulation;

roll() : unsigned int throws(k::random::RandomException) {
    source : k::random::StandardRandomSource(42uL, 54uL);
    die : k::random::UniformUInt32(source, 1u, 6u);
    return die.next();
}
```

Uniform integer distributions use inclusive bounds. Uniform real generation
uses a half-open interval: it may return the lower endpoint but must not
return the upper endpoint. Bernoulli generates booleans; exponential, normal,
and Poisson distributions provide common nonuniform sampling.

Further distributions are `Binomial`, `Geometric`, `LogNormal`, `Weibull`,
`Gamma`, `Beta`, `ChiSquared` and `StudentT`. They never clamp: an
unrepresentable result throws `RandomNumericException`, so catch it when using
small shapes or heavy tails.

```k
module statistics;

sample() : double throws(k::random::RandomException) {
    source : k::random::StandardRandomSource(7uL, 11uL);
    hits : k::random::Binomial(source, 20L, 0.25d);
    wait : k::random::Geometric(source, 0.5d);
    share : k::random::Beta(source, 2.0d, 5.0d);
    t : k::random::StudentT(source, 5.0d);
    return (double) (hits.next() + wait.next()) + share.next() + t.next();
}
```

A normal distribution may cache another sample. Resetting that cache does
not reset or rewind its source. Sharing mutable sources or distribution
instances across threads requires appropriate synchronization.

## Separate reproducibility from security

A repeatable random sequence is useful for tests and simulations, but is
predictable to anyone who knows the state. Do not use PCG output to construct
keys, authentication secrets, or security tokens.

Conversely, a secure source is not a promise that every distribution is
appropriate for a cryptographic protocol. Use the protocol's required byte
lengths and sampling rules. Existing key objects provide ownership and
destruction-time clearing of their internal material; ordinary random byte
arrays do not automatically provide that protection.

Random nonces are not guaranteed unique. Keep the cipher's nonce-reuse
requirements, collision risk, and per-key usage limits in mind. See the
[crypto guide](crypto.md) and the [random API reference](../spec/stdlib/random.md).
