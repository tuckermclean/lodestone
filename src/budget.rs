//! Guest pressure policy. The host can also feed its own memory samples.
use std::fs;
use std::io::{BufRead, BufReader};

const KIB: usize = 1024;
/// Spare memory after kernel reservations, in KiB.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Memory {
    pub total_kib: usize,
    pub available_kib: usize,
}
impl Memory {
    pub fn system() -> Option<Self> {
        let path = std::env::var_os("M33_MEMINFO").unwrap_or_else(|| "/proc/meminfo".into());
        let mut total = None;
        let mut avail = None;
        for line in BufReader::new(fs::File::open(path).ok()?).lines().take(16) {
            let line = line.ok()?;
            let mut words = line.split_ascii_whitespace();
            match words.next() {
                Some("MemTotal:") => total = words.next()?.parse().ok(),
                Some("MemAvailable:") => avail = words.next()?.parse().ok(),
                _ => {}
            }
            if total.is_some() && avail.is_some() {
                break;
            }
        }
        Some(Self {
            total_kib: total?,
            available_kib: avail?,
        })
    }
    /// Shared host budget in bytes. Leave at least 4 MiB for non-render work.
    pub fn cache_bytes(self) -> usize {
        let max = config_kib("M33_CACHE_KIB", 8192).min(8192);
        (self.total_kib / 24)
            .min(max)
            .min(self.available_kib.saturating_sub(4096) / 3)
            * KIB
    }
}

pub(crate) fn config_kib(name: &str, default: usize) -> usize {
    std::env::var(name)
        .ok()
        .and_then(|n| n.parse().ok())
        .unwrap_or(default)
}
