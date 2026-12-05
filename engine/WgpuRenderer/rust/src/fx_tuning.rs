//! E9 (niagara-opensource-entscheidungen.md, owner 2026-11-24): effect values in a text file the running game
//! reads again when it changes -- change a number, save, and the next explosion shows it, no restart.
//!
//! The file: `vfx-effekte.txt` beside the executable, or the path in `WGR_FX_FILE`. One value a line,
//! `NAME = number`, the same names as the `WGR_...` switches (`WGR_FIRE_BLAST_LIFE = 0.35`); `#` or `;` starts a
//! comment. Rules (owner): a switch set in the environment wins over the file (the test runs depend on them); a
//! value missing from the file keeps its built-in default; a line that does not parse is reported once and skipped,
//! never fatal. The file is looked at at most once a second (its modification time); a change is logged with the
//! file and every value that changed.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::{Mutex, OnceLock};
use std::time::{Instant, SystemTime};

struct State {
    path: Option<PathBuf>,
    values: HashMap<String, f32>,
    stamp: Option<SystemTime>,
    checked: Option<Instant>,
    env: HashMap<String, Option<f32>>,
}

fn state() -> &'static Mutex<State> {
    static S: OnceLock<Mutex<State>> = OnceLock::new();
    S.get_or_init(|| {
        let path = std::env::var_os("WGR_FX_FILE").map(PathBuf::from).or_else(|| {
            std::env::current_exe().ok().and_then(|e| e.parent().map(|d| d.join("vfx-effekte.txt")))
        });
        Mutex::new(State { path, values: HashMap::new(), stamp: None, checked: None, env: HashMap::new() })
    })
}

/// Parses the file's text: the values and the lines that did not parse (1-based line, text).
pub(crate) fn parse(text: &str) -> (HashMap<String, f32>, Vec<(usize, String)>) {
    let mut values = HashMap::new();
    let mut bad = Vec::new();
    for (i, raw) in text.lines().enumerate() {
        let line = raw.split(['#', ';']).next().unwrap_or("").trim();
        if line.is_empty() {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            bad.push((i + 1, raw.trim().to_string()));
            continue;
        };
        let k = k.trim();
        match v.trim().replace(',', ".").parse::<f32>() {
            Ok(x) if !k.is_empty() && x.is_finite() => {
                values.insert(k.to_string(), x);
            }
            _ => bad.push((i + 1, raw.trim().to_string())),
        }
    }
    (values, bad)
}

fn refresh(s: &mut State) {
    let now = Instant::now();
    if s.checked.is_some_and(|t| now.duration_since(t).as_secs_f32() < 1.0) {
        return;
    }
    s.checked = Some(now);
    let Some(path) = s.path.clone() else { return };
    let stamp = std::fs::metadata(&path).and_then(|m| m.modified()).ok();
    if stamp == s.stamp {
        return;
    }
    s.stamp = stamp;
    let text = if stamp.is_some() { std::fs::read_to_string(&path).unwrap_or_default() } else { String::new() };
    let (values, bad) = parse(&text);
    for (line, t) in &bad {
        eprintln!("[wgr] FX-TUNING {}: line {line} skipped (not NAME = number): {t}", path.display());
    }
    let mut changes = Vec::new();
    for (k, v) in &values {
        if s.values.get(k) != Some(v) {
            changes.push(format!("{k}={v}"));
        }
    }
    for k in s.values.keys() {
        if !values.contains_key(k) {
            changes.push(format!("{k}=(default)"));
        }
    }
    if !changes.is_empty() {
        changes.sort();
        eprintln!("[wgr] FX-TUNING {}: {}", path.display(), changes.join(", "));
    }
    s.values = values;
}

/// The value of an effect switch: the environment's if set, else the file's, else `default`; clamped to lo..hi.
pub(crate) fn f32_value(name: &str, default: f32, lo: f32, hi: f32) -> f32 {
    let mut s = state().lock().unwrap_or_else(|e| e.into_inner());
    let env = *s
        .env
        .entry(name.to_string())
        .or_insert_with(|| std::env::var(name).ok().and_then(|v| v.trim().replace(',', ".").parse::<f32>().ok()));
    if let Some(v) = env {
        return v.clamp(lo, hi);
    }
    refresh(&mut s);
    s.values.get(name).copied().unwrap_or(default).clamp(lo, hi)
}

#[cfg(test)]
mod tests {
    use super::parse;

    #[test]
    fn a_bad_line_is_skipped_not_fatal() {
        let (v, bad) = parse("# Raketeneinschlag\nWGR_FIRE_BLAST_LIFE = 0,4\nWGR_SPARK_AIR=3 ; m/s\nquatsch\nWGR_X = abc\n");
        assert_eq!(v.get("WGR_FIRE_BLAST_LIFE"), Some(&0.4));
        assert_eq!(v.get("WGR_SPARK_AIR"), Some(&3.0));
        assert_eq!(bad.len(), 2);
    }
}
