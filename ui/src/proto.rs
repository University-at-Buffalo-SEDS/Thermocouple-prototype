//! Message layouts (docs/protocol.md), the counterpart of Common/Inc/protocol.h.
//! tests/golden holds bytes produced by the firmware code; both sides test against them.
use anyhow::{Result, bail, ensure};

pub mod msg {
    pub const STATUS: u8 = 0x01;
    pub const SAMPLE: u8 = 0x02;
    pub const CONFIG: u8 = 0x03;
    pub const ACK: u8 = 0x04;
    pub const REGS: u8 = 0x05;
    pub const OTA: u8 = 0x06;
    pub const CRASH: u8 = 0x07;
    pub const GET: u8 = 0x81;
    pub const SET_CONFIG: u8 = 0x82;
    pub const COMMAND: u8 = 0x83;
    pub const OTA_REQ: u8 = 0x86;
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Command {
    Reboot,
    Confirm,
    Defaults,
    /// The resistance (ohm) now connected.
    TrimCurrent(f32),
    ZeroThermocouple,
    ClearCrash,
}

impl Command {
    pub fn encode(self) -> Vec<u8> {
        match self {
            Command::Reboot => vec![1],
            Command::Confirm => vec![2],
            Command::Defaults => vec![3],
            Command::TrimCurrent(ohms) => [&[4u8][..], &ohms.to_le_bytes()].concat(),
            Command::ZeroThermocouple => vec![5],
            Command::ClearCrash => vec![6],
        }
    }
}

pub fn ack_text(status: u8) -> &'static str {
    match status {
        0 => "ok",
        1 => "the board did not understand the message",
        2 => "value out of range",
        3 => "not possible now",
        4 => "in use, but could not be stored in flash",
        _ => "unknown error",
    }
}

pub fn u16_at(b: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([b[at], b[at + 1]])
}
pub fn u32_at(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}
pub fn f32_at(b: &[u8], at: usize) -> f32 {
    f32::from_bits(u32_at(b, at))
}
/// LaunchCore's packing: major, minor, patch, build.
pub fn version_text(v: u32) -> String {
    format!("{}.{}.{}", v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF)
}

// ------------------------------------------------------------------- STATUS

pub const STATUS_FLAGS: [(u32, &str); 20] = [
    (1 << 0, "crystal ok"),
    (1 << 1, "48 MHz"),
    (1 << 2, "boot info"),
    (1 << 3, "USB configured"),
    (1 << 4, "USB open"),
    (1 << 5, "SWD host"),
    (1 << 6, "crash record"),
    (1 << 7, "watchdog"),
    (1 << 8, "settings stored"),
    (1 << 9, "settings flash ok"),
    (1 << 10, "USB started"),
    (1 << 11, "image confirmed"),
    (1 << 12, "signed updates only"),
    (1 << 13, "chip hot"),
    (1 << 14, "restarted after overheating"),
    (1 << 15, "bootloader slowed for heat"),
    (1 << 16, "critical: powering down"),
    (1 << 17, "two bootloader copies"),
    (1 << 18, "bootloader copy B"),
    (1 << 19, "bootloader on trial"),
];
pub const FLAG_HSE_OK: u32 = 1 << 0;
pub const FLAG_CRASH: u32 = 1 << 6;
pub const FLAG_CONFIRMED: u32 = 1 << 11;
pub const FLAG_SIGNING: u32 = 1 << 12;
pub const FLAG_HOT: u32 = 1 << 13;
pub const FLAG_AFTER_THERMAL_SHUTDOWN: u32 = 1 << 14;
pub const FLAG_CRITICAL: u32 = 1 << 16;
pub const FLAG_TWO_COPIES: u32 = 1 << 17;
pub const FLAG_COPY_B: u32 = 1 << 18;
pub const FLAG_COPY_TRIAL: u32 = 1 << 19;

#[derive(Debug, Clone, PartialEq, Default)]
pub struct Status {
    pub uptime_ms: u32,
    pub app_version: u32,
    pub bootloader_version: u32,
    pub reset_flags: u32,
    pub flags: u32,
    pub sysclk_hz: u32,
    pub protocol: u8,
    pub slot: u8,
    pub boot_attempts: u8,
    pub adc_id: u8,
    pub adc_revision: u8,
    pub adc_error: u8,
    pub mx_errors: u8,
    pub mcu_temp_c: f32,
    pub vdd: f32,
    pub adc_frames: u32,
    pub adc_crc_errors: u32,
    pub adc_inits: u32,
    pub samples: u32,
    pub uid: [u32; 3],
    /// Versions in slots A and B; [`NO_VERSION`] where nothing can be started.
    pub slot_version: [u32; 2],
}

pub const NO_VERSION: u32 = u32::MAX;

impl Status {
    pub const SIZE: usize = 76;

    pub fn decode(b: &[u8]) -> Result<Self> {
        ensure!(b.len() == Self::SIZE, "STATUS of {} bytes", b.len());
        Ok(Self {
            uptime_ms: u32_at(b, 0),
            app_version: u32_at(b, 4),
            bootloader_version: u32_at(b, 8),
            reset_flags: u32_at(b, 12),
            flags: u32_at(b, 16),
            sysclk_hz: u32_at(b, 20),
            protocol: b[24],
            slot: b[25],
            boot_attempts: b[26],
            adc_id: b[27],
            adc_revision: b[28],
            adc_error: b[29],
            mx_errors: b[30],
            mcu_temp_c: f32_at(b, 32),
            vdd: f32_at(b, 36),
            adc_frames: u32_at(b, 40),
            adc_crc_errors: u32_at(b, 44),
            adc_inits: u32_at(b, 48),
            samples: u32_at(b, 52),
            uid: [u32_at(b, 56), u32_at(b, 60), u32_at(b, 64)],
            slot_version: [u32_at(b, 68), u32_at(b, 72)],
        })
    }

    pub fn encode(&self) -> Vec<u8> {
        let mut o = Vec::with_capacity(Self::SIZE);
        for v in [self.uptime_ms, self.app_version, self.bootloader_version, self.reset_flags, self.flags, self.sysclk_hz]
        {
            o.extend(v.to_le_bytes());
        }
        o.extend([
            self.protocol,
            self.slot,
            self.boot_attempts,
            self.adc_id,
            self.adc_revision,
            self.adc_error,
            self.mx_errors,
            0,
        ]);
        o.extend(self.mcu_temp_c.to_le_bytes());
        o.extend(self.vdd.to_le_bytes());
        for v in [self.adc_frames, self.adc_crc_errors, self.adc_inits, self.samples] {
            o.extend(v.to_le_bytes());
        }
        self.uid.iter().chain(&self.slot_version).for_each(|v| o.extend(v.to_le_bytes()));
        o
    }

    pub fn slot_name(&self) -> &'static str {
        if self.slot == 0 { "A" } else { "B" }
    }

    /// What the thermal flags mean for the person at the bench, if anything.
    pub fn thermal_warning(&self) -> Option<String> {
        if self.flags & FLAG_CRITICAL != 0 {
            Some(format!(
                "The chip is at {:.1} °C, critical: the board is powering down and stays down until it cools.",
                self.mcu_temp_c
            ))
        } else if self.flags & FLAG_HOT != 0 {
            Some(format!("The chip is hot ({:.1} °C).", self.mcu_temp_c))
        } else if self.flags & FLAG_AFTER_THERMAL_SHUTDOWN != 0 {
            Some("The board restarted after powering down for heat.".into())
        } else {
            None
        }
    }

    /// Which bootloader copy runs, for the details.
    pub fn bootloader_copy_text(&self) -> &'static str {
        match (self.flags & FLAG_TWO_COPIES != 0, self.flags & FLAG_COPY_B != 0, self.flags & FLAG_COPY_TRIAL != 0) {
            (false, _, _) => "single bootloader (or no first stage)",
            (true, false, false) => "copy A",
            (true, true, false) => "copy B",
            (true, false, true) => "copy A, on trial",
            (true, true, true) => "copy B, on trial",
        }
    }

    pub fn flag_names(&self) -> String {
        STATUS_FLAGS.iter().filter(|(b, _)| self.flags & b != 0).map(|(_, n)| *n).collect::<Vec<_>>().join(", ")
    }

    pub fn adc_error_text(&self) -> &'static str {
        ["ok", "SPI error", "no ADS122S14 answers", "CRC error", "register readback"]
            .get(self.adc_error as usize)
            .unwrap_or(&"?")
    }
}

/// RCC_CSR reset flags of the STM32U5.
pub fn reset_text(csr: u32) -> String {
    let names = [(25, "option bytes"), (27, "brown-out/power-on"), (28, "software"), (29, "watchdog"), (30, "window watchdog"), (31, "low power")];
    let found: Vec<&str> = names.iter().filter(|(b, _)| csr & (1 << b) != 0).map(|(_, n)| *n).collect();
    if found.is_empty() { "reset pin".into() } else { found.join(", ") }
}

// ------------------------------------------------------------------- SAMPLE

pub const FAULTS: [(u32, &str); 7] = [
    (1 << 0, "ADC does not answer"),
    (1 << 1, "sensor open"),
    (1 << 2, "sensor shorted"),
    (1 << 3, "out of range for this sensor type"),
    (1 << 4, "board RTD unusable, cold junction from the ADC"),
    (1 << 5, "ADC supply out of range"),
    (1 << 6, "ADC reset itself"),
];

pub fn fault_text(faults: u32) -> String {
    FAULTS.iter().filter(|(b, _)| faults & b != 0).map(|(_, n)| *n).collect::<Vec<_>>().join("; ")
}

pub const SENSORS: [&str; 3] = ["thermocouple", "rtd", "thermistor"];
pub const TC_TYPES: [&str; 8] = ["B", "E", "J", "K", "N", "R", "S", "T"];
pub const CJ_SOURCES: [&str; 3] = ["adc", "board-rtd", "fixed"];

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Sample {
    pub seq: u32,
    pub t_ms: u32,
    pub faults: u32,
    pub sensor: u8,
    pub tc_type: u8,
    pub cj_source: u8,
    pub range: u8,
    /// NaN without a valid value.
    pub temp_c: f32,
    pub microvolts: f32,
    pub ohms: f32,
    pub cj_c: f32,
    pub adc_die_c: f32,
    pub avdd: f32,
    pub dvdd: f32,
    pub raw: i32,
}

impl Sample {
    pub const SIZE: usize = 48;

    pub fn decode(b: &[u8]) -> Result<Self> {
        ensure!(b.len() == Self::SIZE, "SAMPLE of {} bytes", b.len());
        Ok(Self {
            seq: u32_at(b, 0),
            t_ms: u32_at(b, 4),
            faults: u32_at(b, 8),
            sensor: b[12],
            tc_type: b[13],
            cj_source: b[14],
            range: b[15],
            temp_c: f32_at(b, 16),
            microvolts: f32_at(b, 20),
            ohms: f32_at(b, 24),
            cj_c: f32_at(b, 28),
            adc_die_c: f32_at(b, 32),
            avdd: f32_at(b, 36),
            dvdd: f32_at(b, 40),
            raw: u32_at(b, 44) as i32,
        })
    }

    pub fn encode(&self) -> Vec<u8> {
        let mut o = Vec::with_capacity(Self::SIZE);
        for v in [self.seq, self.t_ms, self.faults] {
            o.extend(v.to_le_bytes());
        }
        o.extend([self.sensor, self.tc_type, self.cj_source, self.range]);
        for v in [self.temp_c, self.microvolts, self.ohms, self.cj_c, self.adc_die_c, self.avdd, self.dvdd] {
            o.extend(v.to_le_bytes());
        }
        o.extend(self.raw.to_le_bytes());
        o
    }

    pub fn sensor_text(&self) -> String {
        match self.sensor {
            0 => format!("type {} thermocouple", name(&TC_TYPES, self.tc_type)),
            1 => "RTD".into(),
            _ => "thermistor".into(),
        }
    }

    pub fn line(&self) -> String {
        let mut s = format!("{:>10.3} s  ", self.t_ms as f64 / 1000.0);
        s += &if self.temp_c.is_finite() { format!("{:>9.3} degC", self.temp_c) } else { "        - degC".into() };
        s += &format!("  {}", self.sensor_text());
        if self.sensor == 0 {
            s += &format!("  {:.1} uV  cold junction {:.2} degC", self.microvolts, self.cj_c);
        }
        if self.ohms.is_finite() {
            s += &format!("  {:.3} ohm", self.ohms);
        }
        if self.faults != 0 {
            s += &format!("  FAULT: {}", fault_text(self.faults));
        }
        s
    }
}

pub fn name(list: &[&'static str], i: u8) -> &'static str {
    list.get(i as usize).copied().unwrap_or("?")
}

// ------------------------------------------------------------------- CONFIG

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Config {
    pub sensor: u8,
    pub tc_type: u8,
    pub cj_source: u8,
    pub backup_inputs: u8,
    pub average: u8,
    pub report_ms: u16,
    /// In the order of [`FLOATS`].
    pub f: [f32; 12],
}

pub struct FloatField {
    pub key: &'static str,
    pub unit: &'static str,
    pub min: f32,
    pub max: f32,
    pub help: &'static str,
}

const fn ff(key: &'static str, unit: &'static str, min: f32, max: f32, help: &'static str) -> FloatField {
    FloatField { key, unit, min, max, help }
}

pub const FLOATS: [FloatField; 12] = [
    ff("rtd_r0", "ohm", 10.0, 2000.0, "RTD resistance at 0 degC (Pt100: 100, Pt1000: 1000)"),
    ff("ntc_r0", "ohm", 10.0, 1.0e6, "thermistor resistance at ntc_t0"),
    ff("ntc_beta", "K", 500.0, 10000.0, "thermistor Beta"),
    ff("ntc_t0", "degC", -50.0, 200.0, "temperature of ntc_r0"),
    ff("sh_a", "", -1.0, 1.0, "Steinhart-Hart A; 0 uses Beta"),
    ff("sh_b", "", -1.0, 1.0, "Steinhart-Hart B"),
    ff("sh_c", "", -1.0, 1.0, "Steinhart-Hart C"),
    ff("cj_offset", "degC", -50.0, 50.0, "added to the cold-junction temperature"),
    ff("cj_fixed", "degC", -55.0, 150.0, "cold-junction temperature with cj_source=fixed"),
    ff("tc_offset_uv", "uV", -5000.0, 5000.0, "added to the thermocouple voltage"),
    ff("idac_trim", "", 0.9, 1.1, "real excitation current / nominal"),
    ff("offset", "degC", -50.0, 50.0, "added to the result"),
];
pub const F_RTD_R0: usize = 0;
pub const F_NTC_R0: usize = 1;
pub const F_SH_A: usize = 4;
pub const F_CJ_FIXED: usize = 8;

impl Default for Config {
    /// The firmware's defaults (tc_config_defaults).
    fn default() -> Self {
        Self {
            sensor: 0,
            tc_type: 3,
            cj_source: 0,
            backup_inputs: 0,
            average: 1,
            report_ms: 0,
            f: [100.0, 10000.0, 3950.0, 25.0, 0.0, 0.0, 0.0, 0.0, 25.0, 0.0, 1.0, 0.0],
        }
    }
}

impl Config {
    pub const SIZE: usize = 64;
    pub const VERSION: u8 = 1;

    pub fn decode(b: &[u8]) -> Result<Self> {
        ensure!(b.len() == Self::SIZE, "CONFIG of {} bytes", b.len());
        ensure!(crc32fast::hash(&b[..60]) == u32_at(b, 60), "CONFIG checksum is wrong");
        ensure!(b[0] == Self::VERSION, "CONFIG version {} is not supported: update tc-ui", b[0]);
        let mut f = [0f32; 12];
        for (i, v) in f.iter_mut().enumerate() {
            *v = f32_at(b, 8 + 4 * i);
        }
        Ok(Self {
            sensor: b[1],
            tc_type: b[2],
            cj_source: b[3],
            backup_inputs: b[4],
            average: b[5],
            report_ms: u16_at(b, 6),
            f,
        })
    }

    pub fn encode(&self) -> Vec<u8> {
        let mut o =
            vec![Self::VERSION, self.sensor, self.tc_type, self.cj_source, self.backup_inputs, self.average];
        o.extend(self.report_ms.to_le_bytes());
        self.f.iter().for_each(|v| o.extend(v.to_le_bytes()));
        o.extend([0; 4]);
        o.extend(crc32fast::hash(&o).to_le_bytes());
        o
    }

    pub fn validate(&self) -> Result<()> {
        ensure!((self.sensor as usize) < SENSORS.len(), "unknown sensor");
        ensure!((self.tc_type as usize) < TC_TYPES.len(), "unknown thermocouple type");
        ensure!((self.cj_source as usize) < CJ_SOURCES.len(), "unknown cold-junction source");
        ensure!(self.backup_inputs <= 1, "backup_inputs is 0 or 1");
        ensure!((1..=64).contains(&self.average), "average is 1 to 64");
        ensure!(self.report_ms == 0 || (50..=10000).contains(&self.report_ms), "report_ms is 0 or 50 to 10000");
        for (d, v) in FLOATS.iter().zip(self.f) {
            ensure!(v >= d.min && v <= d.max, "{} is {} to {} {}", d.key, d.min, d.max, d.unit);
        }
        Ok(())
    }

    /// All settings as key and value, in the notation `set` accepts.
    pub fn pairs(&self) -> Vec<(&'static str, String)> {
        let mut out = vec![
            ("sensor", name(&SENSORS, self.sensor).to_string()),
            ("tc_type", name(&TC_TYPES, self.tc_type).to_string()),
            ("cj_source", name(&CJ_SOURCES, self.cj_source).to_string()),
            ("backup_inputs", self.backup_inputs.to_string()),
            ("average", self.average.to_string()),
            ("report_ms", self.report_ms.to_string()),
        ];
        out.extend(FLOATS.iter().zip(self.f).map(|(d, v)| (d.key, v.to_string())));
        out
    }

    pub fn set(&mut self, key: &str, value: &str) -> Result<()> {
        let pick = |list: &[&str]| -> Result<u8> {
            match list.iter().position(|n| n.eq_ignore_ascii_case(value)) {
                Some(i) => Ok(i as u8),
                None => bail!("{key} is one of: {}", list.join(", ")),
            }
        };
        let number = || value.parse::<f32>().map_err(|_| anyhow::anyhow!("{key}: '{value}' is not a number"));
        let whole = || value.parse::<u16>().map_err(|_| anyhow::anyhow!("{key}: '{value}' is not a whole number"));
        match key {
            "sensor" => self.sensor = pick(&SENSORS)?,
            "tc_type" => self.tc_type = pick(&TC_TYPES)?,
            "cj_source" => self.cj_source = pick(&CJ_SOURCES)?,
            "backup_inputs" => self.backup_inputs = whole()?.min(255) as u8,
            "average" => self.average = whole()?.min(255) as u8,
            "report_ms" => self.report_ms = whole()?,
            _ => match FLOATS.iter().position(|d| d.key == key) {
                Some(i) => self.f[i] = number()?,
                None => bail!(
                    "unknown setting '{key}'. Known: {}",
                    self.pairs().iter().map(|(k, _)| *k).collect::<Vec<_>>().join(", ")
                ),
            },
        }
        Ok(())
    }

    pub fn to_json(&self) -> String {
        let map: serde_json::Map<_, _> = self.pairs().into_iter().map(|(k, v)| (k.to_string(), v.into())).collect();
        serde_json::to_string_pretty(&map).unwrap_or_default() + "\n"
    }

    /// Settings missing from the file keep their value in `self`.
    pub fn merge_json(&mut self, text: &str) -> Result<()> {
        let map: serde_json::Map<String, serde_json::Value> = serde_json::from_str(text)?;
        for (k, v) in map {
            self.set(&k, &v.as_str().map(str::to_string).unwrap_or_else(|| v.to_string()))?;
        }
        self.validate()
    }
}

// ------------------------------------------------------------- CRASH and REGS

#[derive(Debug, Clone, PartialEq)]
pub struct Crash(pub [u32; 16]);

impl Crash {
    pub const MAGIC: u32 = u32::from_le_bytes(*b"CSH1");

    pub fn decode(b: &[u8]) -> Result<Option<Self>> {
        if b.is_empty() {
            return Ok(None);
        }
        ensure!(b.len() == 64, "CRASH of {} bytes", b.len());
        let mut w = [0; 16];
        for (i, v) in w.iter_mut().enumerate() {
            *v = u32_at(b, 4 * i);
        }
        Ok((w[0] == Self::MAGIC).then_some(Self(w)))
    }

    pub fn text(&self) -> String {
        let w = &self.0;
        let why: Vec<&str> = [
            (0, "instruction access"),
            (1, "data access"),
            (8, "instruction bus error"),
            (9, "bus error"),
            (10, "imprecise bus error"),
            (12, "stacking bus error"),
            (16, "undefined instruction"),
            (17, "invalid state"),
            (18, "invalid return"),
            (19, "coprocessor"),
            (20, "stack overflow"),
            (24, "unaligned access"),
            (25, "division by zero"),
        ]
        .iter()
        .filter(|(b, _)| w[10] & (1 << b) != 0)
        .map(|(_, n)| *n)
        .collect();
        format!(
            "{} crash(es) since power-on; the last after {:.3} s: {}\n  PC 0x{:08X}  LR 0x{:08X}  SP 0x{:08X}  xPSR 0x{:08X}\n  \
             R0 0x{:08X}  R1 0x{:08X}  R2 0x{:08X}  R3 0x{:08X}  R12 0x{:08X}\n  \
             CFSR 0x{:08X}  HFSR 0x{:08X}  MMFAR 0x{:08X}  BFAR 0x{:08X}\n  \
             arm-none-eabi-addr2line -fe <elf of that slot> 0x{:08X}",
            w[1],
            w[15] as f64 / 1000.0,
            if why.is_empty() { "reason unknown".into() } else { why.join(", ") },
            w[8], w[7], w[14], w[9], w[2], w[3], w[4], w[5], w[6], w[10], w[11], w[12], w[13], w[8],
        )
    }
}

pub const ADC_REGS: [&str; 16] = [
    "DEVICE_ID", "REVISION_ID", "STATUS_MSB", "STATUS_LSB", "CONVERSION_CTRL", "DEVICE_CFG", "DATA_RATE_CFG",
    "MUX_CFG", "GAIN_CFG", "REFERENCE_CFG", "DIGITAL_CFG", "GPIO_CFG", "GPIO_DATA_OUTPUT", "IDAC_MAG_CFG",
    "IDAC_MUX_CFG", "REG_MAP_CRC",
];

// ---------------------------------------------------------------------- OTA

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct OtaReply {
    pub op: u8,
    pub status: u8,
    pub slot: u8,
    /// 0 A, 1 B, 255 none
    pub target: u8,
    pub expected: u32,
    pub max_chunk: u32,
    pub target_base: u32,
}

impl OtaReply {
    pub fn decode(b: &[u8]) -> Result<Self> {
        ensure!(b.len() == 24, "OTA reply of {} bytes", b.len());
        Ok(Self {
            op: b[0],
            status: b[1],
            slot: b[2],
            target: b[3],
            expected: u32_at(b, 4),
            max_chunk: u32_at(b, 8),
            target_base: u32_at(b, 12),
        })
    }

    pub fn encode(&self) -> Vec<u8> {
        let mut o = vec![self.op, self.status, self.slot, self.target];
        for v in [self.expected, self.max_chunk, self.target_base, 0, 0] {
            o.extend(v.to_le_bytes());
        }
        o
    }

    pub fn error(status: u8) -> &'static str {
        match status {
            0 => "ok",
            1 => "bad message",
            2 => "not possible now (the running image is still on trial?)",
            3 => "wrong offset",
            4 => "the file is too large for its place in flash",
            5 => "flash error",
            6 => "image rejected: damaged, or its signature is missing or wrong",
            8 => "the image is linked for the other slot",
            9 => "the board already has this bootloader or a newer one",
            _ => "internal error",
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn golden(name: &str) -> Vec<u8> {
        let path = format!("{}/../tests/golden/{name}.hex", env!("CARGO_MANIFEST_DIR"));
        let text = std::fs::read_to_string(&path).unwrap_or_else(|e| panic!("{path}: {e}"));
        let t = text.trim();
        (0..t.len()).step_by(2).map(|i| u8::from_str_radix(&t[i..i + 2], 16).unwrap()).collect()
    }

    fn body(name: &str, want: u8) -> Vec<u8> {
        let frames = crate::framing::Deframer::default().push(&golden(name));
        match &frames[..] {
            [crate::framing::Frame::Data { kind, seq: 7, body }] if *kind == want => body.clone(),
            other => panic!("{name}: {other:?}"),
        }
    }

    #[test]
    fn status_matches_firmware() {
        let b = body("status", msg::STATUS);
        let s = Status::decode(&b).unwrap();
        assert_eq!((s.uptime_ms, version_text(s.app_version)), (123456, "1.2.3".into()));
        assert_eq!((s.slot_name(), s.mcu_temp_c, s.vdd), ("B", 31.5, 3.25));
        assert_eq!(s.uid, [0x11111111, 0x22222222, 0x33333333]);
        assert_eq!(s.encode(), b);
    }

    #[test]
    fn thermal_flags_warn() {
        let mut s = Status { mcu_temp_c: 96.0, ..Default::default() };
        assert_eq!(s.thermal_warning(), None);
        s.flags = FLAG_HOT | FLAG_CRITICAL;
        assert!(s.thermal_warning().unwrap().contains("96.0 °C, critical"));
        s.flags = FLAG_HOT;
        assert_eq!(s.thermal_warning().unwrap(), "The chip is hot (96.0 °C).");
        s.flags = FLAG_AFTER_THERMAL_SHUTDOWN;
        assert!(s.thermal_warning().unwrap().contains("restarted"));
        s.flags = FLAG_TWO_COPIES | FLAG_COPY_B | FLAG_COPY_TRIAL;
        assert_eq!(s.bootloader_copy_text(), "copy B, on trial");
        // One name per bit, bits 0 to 19 in order (Common/Inc/protocol.h).
        assert!(STATUS_FLAGS.iter().enumerate().all(|(i, (bit, _))| *bit == 1 << i));
    }

    #[test]
    fn sample_matches_firmware() {
        let b = body("sample", msg::SAMPLE);
        let s = Sample::decode(&b).unwrap();
        assert_eq!((s.seq, s.faults, s.temp_c, s.ohms, s.raw), (42, 16, 99.5, 12.25, -1234));
        assert_eq!(s.encode(), b);
        assert_eq!(crate::framing::encode(msg::SAMPLE, 7, &b), golden("sample"));
    }

    #[test]
    fn config_matches_firmware() {
        let b = body("config_default", msg::CONFIG);
        assert_eq!(Config::decode(&b).unwrap(), Config::default());
        assert_eq!(Config::default().encode(), b);
        Config::default().validate().unwrap();
    }

    #[test]
    fn config_text_and_limits() {
        let mut c = Config::default();
        c.set("sensor", "RTD").unwrap();
        c.set("rtd_r0", "1000").unwrap();
        assert_eq!((c.sensor, c.f[F_RTD_R0]), (1, 1000.0));
        assert!(c.set("sensor", "banana").is_err());
        assert!(c.set("nonsense", "1").is_err());
        let mut d = Config::default();
        d.merge_json(&c.to_json()).unwrap();
        assert_eq!(c, d);
        assert!(d.merge_json("{\"average\": 65}").is_err());
        c.set("ntc_beta", "nan").unwrap();
        assert!(c.validate().is_err());
    }
}
