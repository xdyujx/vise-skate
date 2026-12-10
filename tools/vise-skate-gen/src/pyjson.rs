//! Python's `json.dump(obj, f, indent=N)` (ensure_ascii, float repr) and `time.strftime('%Y-%m-%d %H:%M:%S')`, so the
//! catalogues the generators write (ramp_models.json, park_assets.json) come out byte-identical to the Python's.

/// A JSON value in the Python's dict insertion order.
pub enum J {
    Null,
    Bool(bool),
    Int(i128),
    F(f64),
    S(String),
    L(Vec<J>),
    O(Vec<(String, J)>),
}

pub fn s(x: &str) -> J {
    J::S(x.to_string())
}
pub fn fl(v: &[f64]) -> J {
    J::L(v.iter().map(|&x| J::F(x)).collect())
}
pub fn opt<T>(v: Option<T>, f: impl FnOnce(T) -> J) -> J {
    v.map_or(J::Null, f)
}

/// `repr(float)` of CPython: the shortest round-trip digits, exponent form when the point is <= -4 or > 16 places.
pub fn repr(x: f64) -> String {
    if x == 0.0 {
        return if x.is_sign_negative() { "-0.0".into() } else { "0.0".into() };
    }
    let e = format!("{x:e}"); // shortest round-trip digits, as CPython's dtoa mode 0
    let (m, ex) = e.split_once('e').unwrap();
    let (neg, m) = match m.strip_prefix('-') {
        Some(r) => (true, r),
        None => (false, m),
    };
    let digits: String = m.chars().filter(|c| *c != '.').collect();
    let decpt = ex.parse::<i32>().unwrap() + 1;
    let n = digits.len() as i32;
    let body = if decpt <= -4 || decpt > 16 {
        let x = decpt - 1;
        let rest = if n > 1 { format!(".{}", &digits[1..]) } else { String::new() };
        format!("{}{rest}e{}{:02}", &digits[..1], if x < 0 { '-' } else { '+' }, x.abs())
    } else if decpt <= 0 {
        format!("0.{}{digits}", "0".repeat((-decpt) as usize))
    } else if decpt >= n {
        format!("{digits}{}.0", "0".repeat((decpt - n) as usize))
    } else {
        format!("{}.{}", &digits[..decpt as usize], &digits[decpt as usize..])
    };
    if neg {
        format!("-{body}")
    } else {
        body
    }
}

fn string(out: &mut String, s: &str) {
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            '\u{8}' => out.push_str("\\b"),
            '\u{c}' => out.push_str("\\f"),
            ' '..='~' => out.push(c),
            _ => {
                let mut b = [0u16; 2];
                for u in c.encode_utf16(&mut b) {
                    out.push_str(&format!("\\u{u:04x}"));
                }
            }
        }
    }
    out.push('"');
}

fn write(out: &mut String, v: &J, ind: usize, lvl: usize) {
    let pad = |out: &mut String, l: usize| {
        out.push('\n');
        out.push_str(&" ".repeat(ind * l));
    };
    match v {
        J::Null => out.push_str("null"),
        J::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
        J::Int(i) => out.push_str(&i.to_string()),
        J::F(x) if x.is_nan() => out.push_str("NaN"),
        J::F(x) if x.is_infinite() => out.push_str(if *x > 0.0 { "Infinity" } else { "-Infinity" }),
        J::F(x) => out.push_str(&repr(*x)),
        J::S(s) => string(out, s),
        J::L(l) if l.is_empty() => out.push_str("[]"),
        J::O(o) if o.is_empty() => out.push_str("{}"),
        J::L(l) => {
            out.push('[');
            for (i, x) in l.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                pad(out, lvl + 1);
                write(out, x, ind, lvl + 1);
            }
            pad(out, lvl);
            out.push(']');
        }
        J::O(o) => {
            out.push('{');
            for (i, (k, x)) in o.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                pad(out, lvl + 1);
                string(out, k);
                out.push_str(": ");
                write(out, x, ind, lvl + 1);
            }
            pad(out, lvl);
            out.push('}');
        }
    }
}

/// `json.dump(v, f, indent=ind)` (no trailing newline).
pub fn dump(v: &J, ind: usize) -> String {
    let mut out = String::new();
    write(&mut out, v, ind, 0);
    out
}

/// `time.strftime('%Y-%m-%d %H:%M:%S')` (local time).
pub fn now() -> String {
    #[cfg(windows)]
    {
        let mut t = unsafe { std::mem::zeroed::<windows_sys::Win32::Foundation::SYSTEMTIME>() };
        unsafe { windows_sys::Win32::System::SystemInformation::GetLocalTime(&mut t) };
        format!("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond)
    }
    #[cfg(not(windows))]
    {
        // shortcut: no local time off Windows (the tool runs on Windows: setup.ps1); only this json field differs
        String::from("1970-01-01 00:00:00")
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn float_repr() {
        // values from CPython 3.12 repr()
        for (x, want) in [
            (1.0, "1.0"),
            (0.1, "0.1"),
            (1e-05, "1e-05"),
            (0.0001, "0.0001"),
            (1e16, "1e+16"),
            (1e15, "1000000000000000.0"),
            (-1.08, "-1.08"),
            (123.456, "123.456"),
            (1.5e-10, "1.5e-10"),
            (-0.0, "-0.0"),
            (2.5e20, "2.5e+20"),
        ] {
            assert_eq!(repr(x), want);
        }
    }
    #[test]
    fn dump_shape() {
        let v = J::O(vec![("a".into(), J::L(vec![J::Int(1), J::F(2.0)])), ("b".into(), J::L(vec![])), ("c".into(), s("x\u{e9}\"")), ("d".into(), J::Null)]);
        assert_eq!(dump(&v, 1), "{\n \"a\": [\n  1,\n  2.0\n ],\n \"b\": [],\n \"c\": \"x\\u00e9\\\"\",\n \"d\": null\n}");
    }
}
