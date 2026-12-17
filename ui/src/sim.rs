//! A simulated board behind the real protocol, for tests and for trying the UI
//! without hardware (`--target sim`). Its readings are invented.
use crate::framing::{Deframer, Frame, encode, encode_text};
use crate::link::Transport;
use crate::proto::*;
use crate::swd::{SLOT_A_BASE, SLOT_B_BASE};
use anyhow::Result;
use std::time::{Duration, Instant};

pub struct SimBoard {
    out: Vec<u8>,
    input: Deframer,
    config: Config,
    slot: u8,
    version: u32,
    started: Instant,
    last_sample: Instant,
    last_status: Instant,
    seq: u32,
    update: Option<(usize, Vec<u8>)>,
}

impl Default for SimBoard {
    fn default() -> Self {
        Self::new()
    }
}

impl SimBoard {
    pub fn new() -> Self {
        let now = Instant::now();
        Self {
            out: encode_text("[0.012] SIMULATED BOARD: all readings are invented\r\n"),
            input: Deframer::default(),
            config: Config::default(),
            slot: 0,
            version: 0x01_00_00_00,
            started: now,
            last_sample: now,
            last_status: now,
            seq: 0,
            update: None,
        }
    }

    fn sample(&mut self) -> Sample {
        self.seq += 1;
        let t = self.started.elapsed().as_secs_f32();
        let temp = 60.0 + 35.0 * (t / 7.0).sin() + 0.05 * (t * 31.0).sin();
        let (uv, ohms) = match self.config.sensor {
            0 => ((temp - 25.0) * 41.0, 4.2),
            1 => (0.0, self.config.f[F_RTD_R0] * (1.0 + 0.00385 * temp)),
            _ => (0.0, 10000.0 * (3950.0 * (1.0 / (temp + 273.15) - 1.0 / 298.15)).exp()),
        };
        Sample {
            seq: self.seq,
            t_ms: self.started.elapsed().as_millis() as u32,
            faults: 0,
            sensor: self.config.sensor,
            tc_type: self.config.tc_type,
            cj_source: if self.config.cj_source == 2 { 2 } else { 0 },
            range: 0,
            temp_c: temp + self.config.f[11],
            microvolts: uv,
            ohms,
            cj_c: if self.config.cj_source == 2 { self.config.f[F_CJ_FIXED] } else { 25.0 },
            adc_die_c: 25.0,
            avdd: 3.301,
            dvdd: 3.299,
            raw: (uv * 100.0) as i32,
        }
    }

    fn status(&self) -> Status {
        Status {
            uptime_ms: self.started.elapsed().as_millis() as u32,
            app_version: self.version,
            bootloader_version: 3,
            reset_flags: 1 << 27,
            flags: 0b1110_1000_0111,
            sysclk_hz: 48_000_000,
            protocol: 1,
            slot: self.slot,
            boot_attempts: 1,
            adc_id: 0x0B,
            adc_revision: 1,
            adc_error: 0,
            mx_errors: 0,
            mcu_temp_c: 29.0,
            vdd: 3.3,
            adc_frames: self.seq * 12,
            adc_crc_errors: 0,
            adc_inits: 1,
            samples: self.seq,
            uid: [1, 2, 3],
        }
    }

    fn ota(&mut self, b: &[u8]) -> OtaReply {
        let mut status = 0;
        let mut expected = 0;
        match b[0] {
            1 => self.update = Some((u32_at(b, 1) as usize, Vec::new())),
            2 => match &mut self.update {
                Some((total, data)) => {
                    let (at, part) = (u32_at(b, 1) as usize, &b[5..]);
                    if at == data.len() && at + part.len() <= *total {
                        data.extend(part);
                    } else {
                        status = 3;
                    }
                    expected = data.len() as u32;
                }
                None => status = 2,
            },
            3 => match self.update.take().map(|(_, d)| crate::image::Image::parse(d)) {
                Some(Ok(i)) => {
                    self.slot ^= 1;
                    self.version = i.header.packed_version();
                }
                _ => status = 6,
            },
            4 => self.update = None,
            _ => expected = self.update.as_ref().map_or(0, |u| u.1.len() as u32),
        }
        let target = self.slot ^ 1;
        OtaReply {
            op: b[0],
            status,
            slot: self.slot,
            target,
            expected,
            max_chunk: 512,
            target_base: if target == 0 { SLOT_A_BASE } else { SLOT_B_BASE },
        }
    }

    fn handle(&mut self, kind: u8, seq: u8, body: &[u8]) {
        let mut ack = 0;
        let (reply, data) = match (kind, body) {
            (msg::GET, [msg::STATUS]) => (msg::STATUS, self.status().encode()),
            (msg::GET, [msg::SAMPLE]) => (msg::SAMPLE, self.sample().encode()),
            (msg::GET, [msg::CONFIG]) => (msg::CONFIG, self.config.encode()),
            (msg::GET, [msg::REGS]) => (msg::REGS, (0..16).collect()),
            (msg::GET, [msg::CRASH]) => (msg::CRASH, vec![]),
            (msg::OTA_REQ, b) if !b.is_empty() => (msg::OTA, self.ota(b).encode()),
            _ => {
                match (kind, body) {
                    (msg::SET_CONFIG, b) => match Config::decode(b) {
                        Ok(c) if c.validate().is_ok() => self.config = c,
                        _ => ack = 2,
                    },
                    (msg::COMMAND, [1]) => self.started = Instant::now(),
                    (msg::COMMAND, [3]) => self.config = Config::default(),
                    (msg::COMMAND, [2 | 5 | 6]) => {}
                    (msg::COMMAND, _) => ack = 3,
                    _ => ack = 1,
                }
                (msg::ACK, vec![kind, ack])
            }
        };
        self.out.extend(encode(reply, seq, &data));
    }
}

impl Transport for SimBoard {
    fn read(&mut self) -> Result<Vec<u8>> {
        if self.last_sample.elapsed() > Duration::from_millis(250) {
            self.last_sample = Instant::now();
            let s = self.sample().encode();
            self.out.extend(encode(msg::SAMPLE, 0, &s));
        }
        if self.last_status.elapsed() > Duration::from_secs(1) {
            self.last_status = Instant::now();
            self.out.extend(encode(msg::STATUS, 0, &self.status().encode()));
        }
        if self.out.is_empty() {
            std::thread::sleep(Duration::from_millis(2));
        }
        Ok(std::mem::take(&mut self.out))
    }
    fn write(&mut self, data: &[u8]) -> Result<()> {
        for f in self.input.push(data) {
            if let Frame::Data { kind, seq, body } = f {
                self.handle(kind, seq, &body);
            }
        }
        Ok(())
    }
    fn name(&self) -> String {
        "SIMULATED BOARD".into()
    }
}
