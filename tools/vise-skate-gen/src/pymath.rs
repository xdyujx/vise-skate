//! CPython 3.12 float semantics the Python generators depend on, reproduced bit for bit: `round()` (ties to even),
//! `math.hypot` (CPython's own correctly rounded vector_norm, not the C library's hypot), `sum()` of floats (Neumaier
//! compensated summation since 3.12), `max(a, b)` (the first argument wins ties / NaN). Plain IEEE operations (+ - * /,
//! sqrt) are the same in both languages as long as the evaluation order is the same (Rust does not contract a * b + c
//! into an FMA unless asked).

/// Python's `int(round(x))` for finite x: round half to even. Non-finite values are an error in Python
/// (ValueError / OverflowError); the caller decides what that fails.
#[inline]
pub fn py_round(x: f64) -> Option<i64> {
    if !x.is_finite() {
        return None;
    }
    let r = x.round_ties_even();
    if r.abs() >= 9.2e18 {
        return None;
    }
    Some(r as i64)
}

/// Python's `round(x, n)` of a float: the correctly rounded n-decimal value (ties to even on the exact binary value),
/// as CPython does it (dtoa mode 3, then strtod). Rust's exact `{:.n}` formatting rounds the same way.
pub fn py_round_n(x: f64, n: usize) -> f64 {
    if !x.is_finite() || x == 0.0 {
        return x;
    }
    let r: f64 = format!("{x:.n$}").parse().unwrap();
    if r == 0.0 {
        0.0f64.copysign(x) // round(-0.00001, 4) is -0.0
    } else {
        r
    }
}

/// `max(a, b)` of Python: b only when b > a.
#[inline]
pub fn py_max(a: f64, b: f64) -> f64 {
    if b > a {
        b
    } else {
        a
    }
}

/// `sum(iterable_of_floats)` of CPython 3.12 (start 0): Neumaier summation, compensation added at the end when it is
/// non-zero and finite.
pub struct NeumaierSum {
    f: f64,
    c: f64,
    any: bool,
}

impl NeumaierSum {
    pub fn new() -> Self {
        NeumaierSum { f: 0.0, c: 0.0, any: false }
    }
    #[inline]
    pub fn add(&mut self, x: f64) {
        if !self.any {
            // 0 (int) + the first float
            self.f = 0.0 + x;
            self.any = true;
            return;
        }
        let t = self.f + x;
        if self.f.abs() >= x.abs() {
            self.c += (self.f - t) + x;
        } else {
            self.c += (x - t) + self.f;
        }
        self.f = t;
    }
    pub fn value(&self) -> f64 {
        if !self.any {
            return 0.0;
        }
        let mut f = self.f;
        if self.c != 0.0 && self.c.is_finite() {
            f += self.c;
        }
        f
    }
}

#[inline]
fn dl_mul(x: f64, y: f64) -> (f64, f64) {
    let z = x * y;
    let zz = x.mul_add(y, -z);
    (z, zz)
}

#[inline]
fn dl_fast_sum(a: f64, b: f64) -> (f64, f64) {
    let x = a + b;
    let z = x - a;
    let y = b - z;
    (x, y)
}

/// frexp's exponent: max = m * 2^e with m in [0.5, 1).
fn frexp_exp(x: f64) -> i32 {
    let bits = x.to_bits();
    let e = ((bits >> 52) & 0x7FF) as i32;
    if e == 0 {
        // subnormal: normalise
        let y = x * f64::from_bits(0x4350000000000000); // 2^54
        return frexp_exp(y) - 54;
    }
    e - 1022
}

pub fn vector_norm(vec: &mut [f64], max: f64, found_nan: bool) -> f64 {
    if max.is_infinite() {
        return max;
    }
    if found_nan {
        return f64::NAN;
    }
    if max == 0.0 || vec.len() <= 1 {
        return max;
    }
    let max_e = frexp_exp(max);
    if max_e < -1023 {
        for v in vec.iter_mut() {
            *v /= f64::MIN_POSITIVE;
        }
        return f64::MIN_POSITIVE * vector_norm(vec, max / f64::MIN_POSITIVE, found_nan);
    }
    let scale = 2f64.powi(-max_e);
    let (mut csum, mut frac1, mut frac2) = (1.0f64, 0.0f64, 0.0f64);
    for &v in vec.iter() {
        let x = v * scale;
        let pr = dl_mul(x, x);
        let sm = dl_fast_sum(csum, pr.0);
        csum = sm.0;
        frac1 += pr.1;
        frac2 += sm.1;
    }
    let mut h = (csum - 1.0 + (frac1 + frac2)).sqrt();
    let pr = dl_mul(-h, h);
    let sm = dl_fast_sum(csum, pr.0);
    csum = sm.0;
    frac1 += pr.1;
    frac2 += sm.1;
    let x = csum - 1.0 + (frac1 + frac2);
    h += x / (2.0 * h);
    h / scale
}

/// `math.hypot(a, b)` of CPython 3.12.
pub fn py_hypot(a: f64, b: f64) -> f64 {
    let mut v = [a.abs(), b.abs()];
    let mut max = 0.0f64;
    let mut nan = false;
    for &x in &v {
        nan |= x.is_nan();
        if x > max {
            max = x;
        }
    }
    vector_norm(&mut v, max, nan)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rounding() {
        assert_eq!(py_round(0.5), Some(0));
        assert_eq!(py_round(1.5), Some(2));
        assert_eq!(py_round(-2.5), Some(-2));
        assert_eq!(py_round(f64::NAN), None);
        // values from CPython 3.12 round(x, n)
        assert_eq!(py_round_n(0.125, 2), 0.12);
        assert_eq!(py_round_n(0.375, 2), 0.38);
        assert_eq!(py_round_n(2.675, 2), 2.67);
        assert_eq!(py_round_n(-1061.54699707031, 4), -1061.547);
        assert_eq!(py_round_n(2.5, 0), 2.0);
        assert!(py_round_n(-0.00001, 4).is_sign_negative());
    }
    #[test]
    fn hypot() {
        assert_eq!(py_hypot(3.0, 4.0), 5.0);
        assert_eq!(py_hypot(0.0, 0.0), 0.0);
    }
    #[test]
    fn neumaier() {
        let mut s = NeumaierSum::new();
        for x in [1.0, 1e100, 1.0, -1e100] {
            s.add(x);
        }
        assert_eq!(s.value(), 2.0);
    }
}
