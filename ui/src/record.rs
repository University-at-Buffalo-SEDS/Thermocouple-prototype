//! CSV recording.
use crate::proto::{Sample, fault_text};
use anyhow::{Context, Result};
use std::fs::File;
use std::io::{BufWriter, Write};
use std::path::Path;

pub struct Recorder {
    out: BufWriter<File>,
    pub rows: u64,
}

fn cell(v: f32) -> String {
    if v.is_finite() { v.to_string() } else { String::new() }
}

impl Recorder {
    /// Refuses to replace an existing file.
    pub fn create(path: &Path) -> Result<Self> {
        let file = File::create_new(path).with_context(|| format!("creating {}", path.display()))?;
        let mut out = BufWriter::new(file);
        writeln!(out, "unix_time,board_ms,seq,sensor,temp_c,microvolts,ohms,cold_junction_c,adc_die_c,avdd,dvdd,raw,faults")?;
        Ok(Self { out, rows: 0 })
    }

    pub fn add(&mut self, s: &Sample) -> Result<()> {
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
        let floats = [s.temp_c, s.microvolts, s.ohms, s.cj_c, s.adc_die_c, s.avdd, s.dvdd].map(cell).join(",");
        writeln!(
            self.out,
            "{:.3},{},{},{},{floats},{},{}",
            now.as_secs_f64(),
            s.t_ms,
            s.seq,
            s.sensor_text(),
            s.raw,
            fault_text(s.faults)
        )?;
        self.rows += 1;
        self.out.flush()?;
        Ok(())
    }
}
