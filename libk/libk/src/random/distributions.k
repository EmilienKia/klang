/*
 * K Language standard library — random distributions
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

// Private libm bridge (runtime/math_ffi.c).
@ffi::Extern("C") private __k_math_log(x: double) : double;
@ffi::Extern("C") private __k_math_exp(x: double) : double;
@ffi::Extern("C") private __k_math_sqrt(x: double) : double;
@ffi::Extern("C") private __k_math_floor(x: double) : double;
@ffi::Extern("C") private __k_math_log1p(x: double) : double;
@ffi::Extern("C") private __k_math_lgamma(x: double) : double;
@ffi::Extern("C") private __k_math_nextafter(x: double, y: double) : double;
@ffi::Extern("C") private __k_math_is_finite(x: double) : int;
@ffi::Extern("C") private __k_math_u53_to_double(v: unsigned long) : double;
@ffi::Extern("C") private __k_math_to_int64_checked(x: double, out: long*) : int;

namespace random {

/** Raised when a distribution computation overflows or leaves its numeric range. */
public class RandomNumericException : public RandomException {
public:
    RandomNumericException() : RandomException(603) {}
}

/** Shared helpers for distributions. */
private final class DistributionSupport {
public:
    /** True when `x` is neither infinite nor NaN. */
    public static isFinite(x: double) : bool {
        return __k_math_is_finite(x) != 0;
    }

    /** Uniform double in [0, 1) with 53 random bits (multiples of 2^-53). */
    public static unitDouble(source: RandomSource+) : double throws(RandomException) {
        bits : unsigned long = source->nextUInt64() >> 11u;
        return __k_math_u53_to_double(bits) * (1.0d / 9007199254740992.0d);
    }

    /**
     * Marsaglia polar method: returns one standard normal value and stores the
     * paired second value in `second`.
     */
    public static polarPair(source: RandomSource+, second: double*) : double throws(RandomException) {
        while (true) {
            x : double = 2.0d * unitDouble(source) - 1.0d;
            y : double = 2.0d * unitDouble(source) - 1.0d;
            s : double = x * x + y * y;
            if (s >= 1.0d || s == 0.0d) {
                continue;
            }
            f : double = __k_math_sqrt(-2.0d * __k_math_log(s) / s);
            *second = y * f;
            return x * f;
        }
        return 0.0d;
    }

    /** Standard normal value; the paired second variate is discarded (stateless). */
    public static standardNormal(source: RandomSource+) : double throws(RandomException) {
        second : double = 0.0d;
        return polarPair(source, &second);
    }

    /**
     * Natural log of a Gamma(shape, 1) variate, shape in (0, 1e9]. Shape >= 1
     * uses Marsaglia-Tsang; shape < 1 boosts with log(U') / shape where
     * U' = 1 - U lies in (0, 1], so U' is never 0. Working in log space keeps
     * tiny shapes (where U'^(1/shape) underflows) and huge ratios free of 0/0.
     */
    public static logGamma(source: RandomSource+, shape: double) : double throws(RandomException) {
        if (shape < 1.0d) {
            boosted : double = logGamma(source, shape + 1.0d);
            value : double = boosted + __k_math_log1p(0.0d - unitDouble(source)) / shape;
            if (!isFinite(value)) {
                throw RandomNumericException();
            }
            return value;
        }
        d : double = shape - 1.0d / 3.0d;
        c : double = 1.0d / __k_math_sqrt(9.0d * d);
        while (true) {
            x : double = standardNormal(source);
            t : double = 1.0d + c * x;
            if (t <= 0.0d) {
                continue;
            }
            v : double = t * t * t;
            u : double = unitDouble(source);
            x2 : double = x * x;
            if (u < 1.0d - 0.0331d * x2 * x2) {
                return __k_math_log(d) + __k_math_log(v);
            }
            if (__k_math_log(u) < 0.5d * x2 + d * (1.0d - v + __k_math_log(v))) {
                return __k_math_log(d) + __k_math_log(v);
            }
        }
        return 0.0d;
    }

    /** exp(logValue) that must be finite and strictly positive; otherwise throws. */
    public static expPositive(logValue: double) : double throws(RandomNumericException) {
        v : double = __k_math_exp(logValue);
        if (!isFinite(v) || !(v > 0.0d)) {
            throw RandomNumericException();
        }
        return v;
    }

    /** Truncate a finite double in [-2^63, 2^63) to long; anything else throws. */
    public static toLongChecked(x: double) : long throws(RandomNumericException) {
        v : long = 0;
        if (__k_math_to_int64_checked(x, &v) == 0) {
            throw RandomNumericException();
        }
        return v;
    }
}

/**
 * Unbiased value in [0, span) for a 32-bit span; span 0 stands for the full
 * 2^32 width. Uses rejection sampling, never modulo bias.
 */
public final class UniformSampler {
public:
    public static below32(source: RandomSource+, span: unsigned int) : unsigned int throws(RandomException) {
        if (span == 0u) {
            return source->nextUInt32();
        }
        threshold : unsigned int = (0u - span) % span;
        while (true) {
            r : unsigned int = source->nextUInt32();
            if (r >= threshold) {
                return r % span;
            }
        }
        return 0u;
    }

    public static below64(source: RandomSource+, span: unsigned long) : unsigned long throws(RandomException) {
        if (span == 0uL) {
            return source->nextUInt64();
        }
        threshold : unsigned long = (0uL - span) % span;
        while (true) {
            r : unsigned long = source->nextUInt64();
            if (r >= threshold) {
                return r % span;
            }
        }
        return 0uL;
    }
}

/** Uniform integer in the inclusive range [min, max], full 32-bit width supported. */
public final class UniformInt32 {
    _source : RandomSource+;
    _min : int;
    _span : unsigned int;

public:
    UniformInt32(source: RandomSource+, min: int, max: int) : _source(source), _min(min), _span(0u) throws(RandomInvalidInputException) {
        if (min > max) {
            throw RandomInvalidInputException();
        }
        _span = ((unsigned int) max) - ((unsigned int) min) + 1u;
    }

    next() : int throws(RandomException) {
        off : unsigned int = UniformSampler::below32(_source, _span);
        return (int) (((unsigned int) _min) + off);
    }
}

/** Uniform integer in the inclusive range [min, max], full 64-bit width supported. */
public final class UniformInt64 {
    _source : RandomSource+;
    _min : long;
    _span : unsigned long;

public:
    UniformInt64(source: RandomSource+, min: long, max: long) : _source(source), _min(min), _span(0uL) throws(RandomInvalidInputException) {
        if (min > max) {
            throw RandomInvalidInputException();
        }
        _span = ((unsigned long) max) - ((unsigned long) min) + 1uL;
    }

    next() : long throws(RandomException) {
        off : unsigned long = UniformSampler::below64(_source, _span);
        return (long) (((unsigned long) _min) + off);
    }
}

/** Uniform unsigned integer in the inclusive range [min, max]. */
public final class UniformUInt32 {
    _source : RandomSource+;
    _min : unsigned int;
    _span : unsigned int;

public:
    UniformUInt32(source: RandomSource+, min: unsigned int, max: unsigned int) : _source(source), _min(min), _span(0u) throws(RandomInvalidInputException) {
        if (min > max) {
            throw RandomInvalidInputException();
        }
        _span = max - min + 1u;
    }

    next() : unsigned int throws(RandomException) {
        return _min + UniformSampler::below32(_source, _span);
    }
}

/** Uniform unsigned integer in the inclusive range [min, max]. */
public final class UniformUInt64 {
    _source : RandomSource+;
    _min : unsigned long;
    _span : unsigned long;

public:
    UniformUInt64(source: RandomSource+, min: unsigned long, max: unsigned long) : _source(source), _min(min), _span(0uL) throws(RandomInvalidInputException) {
        if (min > max) {
            throw RandomInvalidInputException();
        }
        _span = max - min + 1uL;
    }

    next() : unsigned long throws(RandomException) {
        return _min + UniformSampler::below64(_source, _span);
    }
}

/**
 * Uniform double in the half-open range [low, high). Bounds must be finite and
 * low < high; intervals whose width overflows (e.g. [-DBL_MAX, DBL_MAX]) are
 * valid. The value is the convex combination (1-u)*low + u*high, which cannot
 * overflow, and is then forced into [low, high): a rounded result reaching
 * `high` becomes nextafter(high, low).
 */
public final class UniformReal {
    _source : RandomSource+;
    _low : double;
    _high : double;

public:
    UniformReal(source: RandomSource+, low: double, high: double) : _source(source), _low(low), _high(high) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(low) || !DistributionSupport::isFinite(high) || !(low < high)) {
            throw RandomInvalidInputException();
        }
    }

    next() : double throws(RandomException) {
        u : double = DistributionSupport::unitDouble(_source);
        v : double = (1.0d - u) * _low + u * _high;
        if (v >= _high) {
            v = __k_math_nextafter(_high, _low);
        }
        if (v < _low) {
            v = _low;
        }
        return v;
    }
}

/** Bernoulli trial with success probability p in [0, 1]; p 0 and 1 are exact. */
public final class Bernoulli {
    _source : RandomSource+;
    _p : double;

public:
    Bernoulli(source: RandomSource+, p: double) : _source(source), _p(p) throws(RandomInvalidInputException) {
        if (!(p >= 0.0d && p <= 1.0d)) {
            throw RandomInvalidInputException();
        }
    }

    next() : bool throws(RandomException) {
        if (_p <= 0.0d) {
            return false;
        }
        if (_p >= 1.0d) {
            return true;
        }
        return DistributionSupport::unitDouble(_source) < _p;
    }
}

/** Exponential distribution with a finite positive rate (inverse transform via log1p). */
public final class Exponential {
    _source : RandomSource+;
    _rate : double;

public:
    Exponential(source: RandomSource+, rate: double) : _source(source), _rate(rate) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(rate) || !(rate > 0.0d)) {
            throw RandomInvalidInputException();
        }
    }

    next() : double throws(RandomException) {
        u : double = DistributionSupport::unitDouble(_source);
        v : double = (0.0d - __k_math_log1p(0.0d - u)) / _rate;
        if (!DistributionSupport::isFinite(v)) {
            throw RandomNumericException();
        }
        return v;
    }
}

/**
 * Normal distribution using the Marsaglia polar method. Each accepted pair
 * yields two values; the second is cached until consumed or `reset()`.
 *
 * `stddev` must be finite and >= 0. The degenerate `stddev == 0` is supported:
 * every draw returns `mean` exactly, consumes nothing from the source and
 * leaves the cache untouched. A scaled result that overflows to infinity throws
 * RandomNumericException.
 */
public final class Normal {
    _source : RandomSource+;
    _mean : double;
    _stddev : double;
    _hasCached : bool;
    _cached : double;

public:
    Normal(source: RandomSource+, mean: double, stddev: double) : _source(source), _mean(mean), _stddev(stddev), _hasCached(false), _cached(0.0d) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(mean) || !DistributionSupport::isFinite(stddev) || !(stddev >= 0.0d)) {
            throw RandomInvalidInputException();
        }
    }

    /** Drop the cached value so the next sample draws fresh source output. */
    reset() : void {
        _hasCached = false;
        _cached = 0.0d;
    }

    next() : double throws(RandomException) {
        if (_stddev == 0.0d) {
            return _mean;
        }
        z : double = 0.0d;
        if (_hasCached) {
            z = _cached;
            _hasCached = false;
            _cached = 0.0d;
        } else {
            second : double = 0.0d;
            z = DistributionSupport::polarPair(_source, &second);
            _cached = second;
            _hasCached = true;
        }
        v : double = _mean + _stddev * z;
        if (!DistributionSupport::isFinite(v)) {
            throw RandomNumericException();
        }
        return v;
    }
}

/**
 * Poisson distribution. Supported lambda range is [0, 1e9]; anything else
 * (including NaN and infinities) throws at construction. lambda 0 always
 * yields 0. Knuth multiplication is used below 10, Hörmann's PTRS above. A
 * result that cannot be represented throws RandomNumericException.
 */
public final class Poisson {
    _source : RandomSource+;
    _lambda : double;

    sampleKnuth() : long throws(RandomException) {
        limit : double = __k_math_exp(0.0d - _lambda);
        k : long = 0;
        p : double = 1.0d;
        while (true) {
            p = p * DistributionSupport::unitDouble(_source);
            if (p <= limit) {
                return k;
            }
            ++k;
        }
        return k;
    }

    samplePtrs() : long throws(RandomException) {
        sq : double = __k_math_sqrt(_lambda);
        b : double = 0.931d + 2.53d * sq;
        a : double = -0.059d + 0.02483d * b;
        invAlpha : double = 1.1239d + 1.1328d / (b - 3.4d);
        vr : double = 0.9277d - 3.6224d / (b - 2.0d);
        logLambda : double = __k_math_log(_lambda);
        logInvAlpha : double = __k_math_log(invAlpha);
        while (true) {
            u : double = DistributionSupport::unitDouble(_source) - 0.5d;
            v : double = DistributionSupport::unitDouble(_source);
            au : double = u;
            if (au < 0.0d) {
                au = 0.0d - au;
            }
            us : double = 0.5d - au;
            if (us == 0.0d) {
                continue;
            }
            k : double = __k_math_floor((2.0d * a / us + b) * u + _lambda + 0.43d);
            if (!DistributionSupport::isFinite(k) || k < 0.0d) {
                continue;
            }
            if (us >= 0.07d && v <= vr) {
                return DistributionSupport::toLongChecked(k);
            }
            if (us < 0.013d && v > us) {
                continue;
            }
            lhs : double = __k_math_log(v) + logInvAlpha - __k_math_log(a / (us * us) + b);
            rhs : double = 0.0d - _lambda + k * logLambda - __k_math_lgamma(k + 1.0d);
            if (lhs != lhs || !DistributionSupport::isFinite(rhs)) {
                throw RandomNumericException();
            }
            if (lhs <= rhs) {
                return DistributionSupport::toLongChecked(k);
            }
        }
        return 0;
    }

public:
    Poisson(source: RandomSource+, lambda: double) : _source(source), _lambda(lambda) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(lambda) || !(lambda >= 0.0d) || lambda > 1000000000.0d) {
            throw RandomInvalidInputException();
        }
    }

    next() : long throws(RandomException) {
        if (_lambda == 0.0d) {
            return 0;
        }
        if (_lambda < 10.0d) {
            return sampleKnuth();
        }
        return samplePtrs();
    }
}

/**
 * Binomial distribution B(n, p), n in [0, 2^53], p in [0, 1]. p 0 and 1 are
 * exact and consume no source output. Uses Bernoulli trials sampled by
 * geometric waiting times (cost O(n * min(p, 1-p)) draws, symmetric for p > 0.5),
 * which is distributionally identical to n independent trials.
 */
public final class Binomial {
    _source : RandomSource+;
    _n : long;
    _p : double;

public:
    Binomial(source: RandomSource+, n: long, p: double) : _source(source), _n(n), _p(p) throws(RandomInvalidInputException) {
        if (n < 0 || n > 9007199254740992L || !(p >= 0.0d && p <= 1.0d)) {
            throw RandomInvalidInputException();
        }
    }

    next() : long throws(RandomException) {
        if (_n == 0 || _p <= 0.0d) {
            return 0;
        }
        if (_p >= 1.0d) {
            return _n;
        }
        flip : bool = _p > 0.5d;
        q : double = _p;
        if (flip) {
            q = 1.0d - _p;
        }
        logFail : double = __k_math_log1p(0.0d - q);
        remaining : long = _n;
        count : long = 0;
        while (remaining > 0) {
            gap : double = __k_math_floor(__k_math_log1p(0.0d - DistributionSupport::unitDouble(_source)) / logFail);
            if (gap >= (double) remaining) {
                break;
            }
            remaining -= DistributionSupport::toLongChecked(gap) + 1;
            ++count;
        }
        if (flip) {
            return _n - count;
        }
        return count;
    }
}

/**
 * Geometric distribution: number of failures before the first success, support
 * {0, 1, ...}, p in (0, 1]. p 1 always yields 0 without consuming the source.
 * Inverse transform floor(log1p(-U) / log1p(-p)); a result outside long throws
 * RandomNumericException.
 */
public final class Geometric {
    _source : RandomSource+;
    _p : double;

public:
    Geometric(source: RandomSource+, p: double) : _source(source), _p(p) throws(RandomInvalidInputException) {
        if (!(p > 0.0d && p <= 1.0d)) {
            throw RandomInvalidInputException();
        }
    }

    next() : long throws(RandomException) {
        if (_p >= 1.0d) {
            return 0;
        }
        g : double = __k_math_floor(__k_math_log1p(0.0d - DistributionSupport::unitDouble(_source)) / __k_math_log1p(0.0d - _p));
        return DistributionSupport::toLongChecked(g);
    }
}

/**
 * Log-normal distribution: exp(mu + sigma * Z) with finite mu and finite
 * sigma >= 0 (sigma 0 yields exp(mu) without consuming the source). The result
 * must be finite and positive: overflow and underflow to 0 throw
 * RandomNumericException.
 */
public final class LogNormal {
    _source : RandomSource+;
    _mu : double;
    _sigma : double;

public:
    LogNormal(source: RandomSource+, mu: double, sigma: double) : _source(source), _mu(mu), _sigma(sigma) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(mu) || !DistributionSupport::isFinite(sigma) || !(sigma >= 0.0d)) {
            throw RandomInvalidInputException();
        }
    }

    next() : double throws(RandomException) {
        if (_sigma == 0.0d) {
            return DistributionSupport::expPositive(_mu);
        }
        return DistributionSupport::expPositive(_mu + _sigma * DistributionSupport::standardNormal(_source));
    }
}

/**
 * Weibull distribution with finite shape > 0 and finite scale > 0, support
 * [0, inf). Inverse transform scale * E^(1/shape) with E = -log1p(-U),
 * evaluated as exp(log(E)/shape + log(scale)); U = 0 gives exactly 0. Overflow
 * and underflow of a positive result to 0 throw RandomNumericException (small
 * shapes underflow often).
 */
public final class Weibull {
    _source : RandomSource+;
    _shape : double;
    _scale : double;

public:
    Weibull(source: RandomSource+, shape: double, scale: double) : _source(source), _shape(shape), _scale(scale) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(shape) || !DistributionSupport::isFinite(scale) || !(shape > 0.0d) || !(scale > 0.0d)) {
            throw RandomInvalidInputException();
        }
    }

    next() : double throws(RandomException) {
        e : double = 0.0d - __k_math_log1p(0.0d - DistributionSupport::unitDouble(_source));
        if (e == 0.0d) {
            return 0.0d;
        }
        return DistributionSupport::expPositive(__k_math_log(e) / _shape + __k_math_log(_scale));
    }
}

/**
 * Gamma distribution with shape in (0, 1e9] and finite scale > 0. Sampled in
 * log space (Marsaglia-Tsang, shape augmentation below 1) and exponentiated
 * once with scale folded in as log(scale). A result that overflows or
 * underflows to 0 throws RandomNumericException.
 */
public final class Gamma {
    _source : RandomSource+;
    _shape : double;
    _logScale : double;

public:
    Gamma(source: RandomSource+, shape: double, scale: double) : _source(source), _shape(shape), _logScale(0.0d) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(shape) || !DistributionSupport::isFinite(scale) || !(shape > 0.0d) || shape > 1000000000.0d || !(scale > 0.0d)) {
            throw RandomInvalidInputException();
        }
        _logScale = __k_math_log(scale);
    }

    next() : double throws(RandomException) {
        return DistributionSupport::expPositive(DistributionSupport::logGamma(_source, _shape) + _logScale);
    }
}

/**
 * Beta distribution with alpha, beta in (0, 1e9]. With X ~ Gamma(alpha),
 * Y ~ Gamma(beta) drawn in log space, X / (X + Y) = 1 / (1 + exp(logY - logX)),
 * which never forms 0/0 even when both gammas would underflow. A result that
 * underflows to 0 throws RandomNumericException; a result that rounds to 1.0
 * (alpha >> beta) is returned as 1.0.
 */
public final class Beta {
    _source : RandomSource+;
    _alpha : double;
    _beta : double;

public:
    Beta(source: RandomSource+, alpha: double, beta: double) : _source(source), _alpha(alpha), _beta(beta) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(alpha) || !DistributionSupport::isFinite(beta) || !(alpha > 0.0d) || alpha > 1000000000.0d || !(beta > 0.0d) || beta > 1000000000.0d) {
            throw RandomInvalidInputException();
        }
    }

    next() : double throws(RandomException) {
        lx : double = DistributionSupport::logGamma(_source, _alpha);
        ly : double = DistributionSupport::logGamma(_source, _beta);
        delta : double = ly - lx;
        v : double = 0.0d;
        if (delta >= 0.0d) {
            e : double = __k_math_exp(0.0d - delta);
            v = e / (1.0d + e);
        } else {
            v = 1.0d / (1.0d + __k_math_exp(delta));
        }
        if (!(v > 0.0d)) {
            throw RandomNumericException();
        }
        return v;
    }
}

/**
 * Chi-squared distribution with positive degrees of freedom <= 2e9 and a
 * representable positive half-value, i.e.
 * 2 * Gamma(dof / 2). Overflow/underflow throw RandomNumericException.
 */
public final class ChiSquared {
    _source : RandomSource+;
    _halfDof : double;

public:
    ChiSquared(source: RandomSource+, dof: double) : _source(source), _halfDof(0.0d) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(dof) || !(dof / 2.0d > 0.0d) || dof > 2000000000.0d) {
            throw RandomInvalidInputException();
        }
        _halfDof = dof / 2.0d;
    }

    next() : double throws(RandomException) {
        return DistributionSupport::expPositive(DistributionSupport::logGamma(_source, _halfDof) + 0.6931471805599453d);
    }
}

/**
 * Student's t distribution with positive degrees of freedom nu <= 2e9 and a
 * representable positive half-value:
 * Z / sqrt(C / nu), Z standard normal, C ~ ChiSquared(nu), computed as
 * Z * exp(-(logC - log nu) / 2) from the log-space gamma. A non-finite result
 * throws RandomNumericException (heavy tails at small nu overflow).
 */
public final class StudentT {
    _source : RandomSource+;
    _halfDof : double;
    _logDof : double;

public:
    StudentT(source: RandomSource+, dof: double) : _source(source), _halfDof(0.0d), _logDof(0.0d) throws(RandomInvalidInputException) {
        if (!DistributionSupport::isFinite(dof) || !(dof / 2.0d > 0.0d) || dof > 2000000000.0d) {
            throw RandomInvalidInputException();
        }
        _halfDof = dof / 2.0d;
        _logDof = __k_math_log(dof);
    }

    next() : double throws(RandomException) {
        z : double = DistributionSupport::standardNormal(_source);
        logChi : double = DistributionSupport::logGamma(_source, _halfDof) + 0.6931471805599453d;
        if (z == 0.0d) {
            return 0.0d;
        }
        magnitude : double = z;
        if (z < 0.0d) {
            magnitude = 0.0d - z;
        }
        v : double = DistributionSupport::expPositive(__k_math_log(magnitude) + 0.5d * (_logDof - logChi));
        if (z < 0.0d) {
            return 0.0d - v;
        }
        return v;
    }
}

}
