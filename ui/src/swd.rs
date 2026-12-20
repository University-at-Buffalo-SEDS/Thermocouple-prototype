//! Connection over the SWD pins (J5): the RAM rings of Common/Src/swd_link.c,
//! and direct memory reads that need no working firmware at all. The CPU keeps
//! running the whole time.
//!
//! The control block has the SEGGER RTT layout, and the rings are found from
//! its channel counts: the application has two channels each way, the
//! SparkCore hardware test one (its text and keys are channel 0, as here).
//!
//! All ring logic works on [`Memory`], so it is tested against a plain array.
use crate::link::Transport;
use crate::proto::{Crash, reset_text, u32_at, version_text};
use anyhow::{Context, Result, anyhow, bail};
use probe_rs::probe::{DebugProbeSelector, list::Lister};
use probe_rs::{MemoryInterface, Permissions, Session};
use std::time::{Duration, Instant};

const CHIP: &str = "STM32U535CEUx";
const SPEED_KHZ: u32 = 4000;

// Bootloader/board_config.h; tests/test_layout.py compares them.
pub const RAM_BOOT_INFO: u32 = 0x2000_0000;
pub const RAM_CRASH: u32 = 0x2000_0100;
pub const RAM_SWD_LINK: u32 = 0x2000_0400;
pub const SLOT_A_BASE: u32 = 0x0800_8000;
pub const SLOT_B_BASE: u32 = 0x0804_0000;
pub const METADATA0_BASE: u32 = 0x0807_8000;
pub const METADATA1_BASE: u32 = 0x0807_A000;

/// Room for up to two channels each way and the host heartbeat after them.
const BLOCK: usize = 24 + 24 * 4 + 4;
const ID: &[u8; 10] = b"SEGGER RTT";
const MAX_CHANNELS: u32 = 2;

#[derive(Clone, Copy)]
enum Channel {
    Up(u32),
    Down(u32),
}
const UP_LOG: Channel = Channel::Up(0);
const UP_LINK: Channel = Channel::Up(1);
const DOWN_KEYS: Channel = Channel::Down(0);
const DOWN_LINK: Channel = Channel::Down(1);

fn counts(block: &[u8]) -> Option<(u32, u32)> {
    let (up, down) = (u32_at(block, 16), u32_at(block, 20));
    ((1..=MAX_CHANNELS).contains(&up) && (1..=MAX_CHANNELS).contains(&down)).then_some((up, down))
}

/// Offset of a channel's descriptor in the block, if the firmware has it.
fn descriptor(block: &[u8], channel: Channel) -> Option<usize> {
    let (up, down) = counts(block)?;
    let at = match channel {
        Channel::Up(n) if n < up => n,
        Channel::Down(n) if n < down => up + n,
        _ => return None,
    };
    Some(24 + 24 * at as usize)
}

fn host_beat(block: &[u8]) -> Option<u32> {
    let (up, down) = counts(block)?;
    Some(24 + 24 * (up + down))
}

pub trait Memory {
    fn read(&mut self, address: u32, out: &mut [u8]) -> Result<()>;
    fn write(&mut self, address: u32, data: &[u8]) -> Result<()>;

    fn word(&mut self, address: u32) -> Result<u32> {
        let mut b = [0; 4];
        self.read(address, &mut b)?;
        Ok(u32::from_le_bytes(b))
    }
    fn put_word(&mut self, address: u32, value: u32) -> Result<()> {
        self.write(address, &value.to_le_bytes())
    }
}

/// probe-rs, widened to whole words: the fast and always supported access.
pub struct ProbeMemory(Session);

impl Memory for ProbeMemory {
    fn read(&mut self, address: u32, out: &mut [u8]) -> Result<()> {
        let first = address & !3;
        let words = ((address - first) as usize + out.len()).div_ceil(4);
        let mut buf = vec![0u32; words];
        self.0.core(0)?.read_32(first as u64, &mut buf).with_context(|| format!("reading 0x{address:08X}"))?;
        let bytes: Vec<u8> = buf.iter().flat_map(|w| w.to_le_bytes()).collect();
        let skip = (address - first) as usize;
        out.copy_from_slice(&bytes[skip..skip + out.len()]);
        Ok(())
    }

    fn write(&mut self, address: u32, data: &[u8]) -> Result<()> {
        let mut core = self.0.core(0)?;
        core.write(address as u64, data).with_context(|| format!("writing 0x{address:08X}"))?;
        core.flush()?;
        Ok(())
    }
}

/// The RAM rings, seen from the host.
pub struct Rings<M> {
    pub mem: M,
    beat: u32,
    beat_at: Option<Instant>,
    alive: bool,
}

struct Ring {
    descriptor: u32,
    buffer: u32,
    size: u32,
    wr: u32,
    rd: u32,
}

impl Ring {
    fn parse(block: &[u8], at: usize) -> Option<Self> {
        let r = Ring {
            descriptor: RAM_SWD_LINK + at as u32,
            buffer: u32_at(block, at + 4),
            size: u32_at(block, at + 8),
            wr: u32_at(block, at + 12),
            rd: u32_at(block, at + 16),
        };
        let sane = (16..=65536).contains(&r.size)
            && r.wr < r.size
            && r.rd < r.size
            && (0x2000_0000..0x2004_0000).contains(&r.buffer);
        sane.then_some(r)
    }
}

impl<M: Memory> Rings<M> {
    pub fn new(mem: M) -> Self {
        // Differs from the last host's value, so the board notices at once.
        let start = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(1, |d| d.subsec_nanos());
        Self { mem, beat: start, beat_at: None, alive: false }
    }

    /// Firmware with the SWD link is running (or was, before it hung).
    pub fn alive(&self) -> bool {
        self.alive
    }

    /// None while the firmware has not set the rings up (boot, or no firmware).
    fn block(&mut self) -> Result<Option<[u8; BLOCK]>> {
        let mut b = [0u8; BLOCK];
        self.mem.read(RAM_SWD_LINK, &mut b)?;
        self.alive = &b[..ID.len()] == ID;
        Ok(self.alive.then_some(b))
    }

    fn heartbeat(&mut self, block: &[u8]) -> Result<()> {
        let Some(at) = host_beat(block) else { return Ok(()) };
        if self.beat_at.is_none_or(|t| t.elapsed() > Duration::from_millis(300)) {
            self.beat = self.beat.wrapping_add(1);
            self.mem.put_word(RAM_SWD_LINK + at, self.beat)?;
            self.beat_at = Some(Instant::now());
        }
        Ok(())
    }

    fn take(&mut self, ring: &Ring) -> Result<Vec<u8>> {
        let mut out = Vec::new();
        let parts = if ring.wr >= ring.rd {
            [(ring.rd, ring.wr), (0, 0)]
        } else {
            [(ring.rd, ring.size), (0, ring.wr)]
        };
        for (from, to) in parts {
            if to > from {
                let at = out.len();
                out.resize(at + (to - from) as usize, 0);
                self.mem.read(ring.buffer + from, &mut out[at..])?;
            }
        }
        if !out.is_empty() {
            self.mem.put_word(ring.descriptor + 16, ring.wr)?;
        }
        Ok(out)
    }

    fn read_up(&mut self, channel: Channel) -> Result<Vec<u8>> {
        let Some(block) = self.block()? else { return Ok(Vec::new()) };
        self.heartbeat(&block)?;
        match descriptor(&block, channel).and_then(|at| Ring::parse(&block, at)) {
            Some(ring) => self.take(&ring),
            None => Ok(Vec::new()),
        }
    }

    /// The last 4 KiB of log text, without disturbing anything.
    pub fn peek_log(&mut self) -> Result<String> {
        let Some(block) = self.block()? else { return Ok(String::new()) };
        let Some(r) = descriptor(&block, UP_LOG).and_then(|at| Ring::parse(&block, at)) else {
            return Ok(String::new());
        };
        let mut all = vec![0u8; r.size as usize];
        self.mem.read(r.buffer, &mut all)?;
        all.rotate_left(r.wr as usize);
        all.retain(|b| *b != 0);
        Ok(String::from_utf8_lossy(&all).into_owned())
    }

    fn write_down(&mut self, channel: Channel, data: &[u8]) -> Result<()> {
        let deadline = Instant::now() + Duration::from_secs(5);
        let mut left = data;
        while !left.is_empty() {
            let block = self.block()?;
            if let Some(b) = &block {
                self.heartbeat(b)?;
            }
            let room = block.and_then(|b| descriptor(&b, channel).and_then(|at| Ring::parse(&b, at))).map(|r| {
                let used = (r.wr + r.size - r.rd) % r.size;
                (r.size - 1 - used, r)
            });
            match room {
                Some((room, r)) if room > 0 => {
                    let n = (room.min(r.size - r.wr) as usize).min(left.len());
                    self.mem.write(r.buffer + r.wr, &left[..n])?;
                    self.mem.put_word(r.descriptor + 12, (r.wr + n as u32) % r.size)?;
                    left = &left[n..];
                }
                _ if Instant::now() > deadline => bail!("the firmware does not read the SWD link"),
                _ => std::thread::sleep(Duration::from_millis(2)),
            }
        }
        Ok(())
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ProbeInfo {
    pub name: String,
    pub selector: String,
}

pub fn list() -> Vec<ProbeInfo> {
    Lister::new()
        .list_all()
        .into_iter()
        .map(|p| ProbeInfo {
            selector: match &p.serial_number {
                Some(s) => format!("{:04x}:{:04x}:{s}", p.vendor_id, p.product_id),
                None => format!("{:04x}:{:04x}", p.vendor_id, p.product_id),
            },
            name: p.identifier,
        })
        .collect()
}

pub struct SwdLink {
    pub rings: Rings<ProbeMemory>,
    name: String,
}

impl SwdLink {
    /// `wanted`: `VID:PID[:serial]` or a serial number. None: the only probe.
    pub fn open(wanted: Option<&str>) -> Result<Self> {
        let probes = list();
        let found: Vec<&ProbeInfo> = probes
            .iter()
            .filter(|p| wanted.is_none_or(|w| p.selector.eq_ignore_ascii_case(w) || p.selector.ends_with(&format!(":{w}")) || p.selector.starts_with(&format!("{w}:"))))
            .collect();
        let info = match found[..] {
            [one] => one,
            [] if probes.is_empty() => bail!("no debug probe found; connect the ST-Link's USB"),
            [] => bail!("probe '{}' not found", wanted.unwrap_or_default()),
            _ => bail!(
                "several debug probes; pick one with --target swd:<serial>: {}",
                found.iter().map(|p| p.selector.as_str()).collect::<Vec<_>>().join(", ")
            ),
        };
        let selector: DebugProbeSelector = info.selector.parse().map_err(|e| anyhow!("{e}"))?;
        let mut probe = Lister::new().open(selector).context("opening the probe (is another program using it?)")?;
        probe.set_speed(SPEED_KHZ).ok();
        let session = probe.attach(CHIP, Permissions::default()).context(
            "no STM32U535 answers on SWD: check J5 (1 SWDIO, 2 SWCLK), a common GND, and that the board has power",
        )?;
        Ok(Self { rings: Rings::new(ProbeMemory(session)), name: info.name.clone() })
    }

    pub fn send_key(&mut self, key: u8) -> Result<()> {
        self.rings.write_down(DOWN_KEYS, &[key])
    }

    pub fn reset_board(&mut self) -> Result<()> {
        self.rings.mem.0.core(0)?.reset()?;
        Ok(())
    }

    pub fn report(&mut self) -> Result<String> {
        chip_report(&mut self.rings)
    }
}

impl Transport for SwdLink {
    fn read(&mut self) -> Result<Vec<u8>> {
        let data = self.rings.read_up(UP_LINK)?;
        if data.is_empty() {
            std::thread::sleep(Duration::from_millis(3));
        }
        Ok(data)
    }
    fn write(&mut self, data: &[u8]) -> Result<()> {
        self.rings.write_down(DOWN_LINK, data)
    }
    fn read_log(&mut self) -> Result<String> {
        Ok(String::from_utf8_lossy(&self.rings.read_up(UP_LOG)?).into_owned())
    }
    fn name(&self) -> String {
        format!("SWD {}", self.name)
    }
    fn as_swd(&mut self) -> Option<&mut SwdLink> {
        Some(self)
    }
}

fn slot_text(slot: u8) -> &'static str {
    ["A", "B"].get(slot as usize).unwrap_or(&"none")
}

/// Everything that can be said about the board from its memory alone.
pub fn chip_report<M: Memory>(rings: &mut Rings<M>) -> Result<String> {
    let mut o = String::new();
    let m = &mut rings.mem;
    let id = m.word(0xE004_4000)?;
    let flash_kib = m.word(0x0BFA_07A0)? & 0xFFFF;
    o += &format!("Chip        ID 0x{:03X} revision 0x{:04X}{}, {flash_kib} KiB flash\n", id & 0xFFF, id >> 16,
        if id & 0xFFF == 0x455 { " (STM32U535)" } else { " (NOT an STM32U535)" });
    let uid = [m.word(0x0BFA_0700)?, m.word(0x0BFA_0704)?, m.word(0x0BFA_0708)?];
    o += &format!("UID         {:08X}{:08X}{:08X}\n", uid[2], uid[1], uid[0]);
    let optr = m.word(0x4002_2040)?;
    o += &format!("Options     0x{optr:08X}: {} bank, {}swapped, readout protection {}\n",
        if optr & (1 << 21) != 0 { "dual" } else { "SINGLE" }, if optr & (1 << 20) != 0 { "" } else { "not " },
        if optr & 0xFF == 0xAA { "off" } else { "ON" });

    // Program counter samples (DWT_PCSR) show where it runs without stopping it.
    let mut pcs = Vec::new();
    for _ in 0..6 {
        pcs.push(format!("{:08X}", m.word(0xE000_101C)?));
    }
    let vtor = m.word(0xE000_ED08)?;
    let running = match vtor {
        v if (SLOT_A_BASE..SLOT_B_BASE).contains(&v) => "application, slot A",
        v if (SLOT_B_BASE..METADATA0_BASE).contains(&v) => "application, slot B",
        v if v >= 0x2000_0000 => "firmware with its vector table in RAM",
        _ => "bootloader, hardware test or nothing",
    };
    o += &format!("CPU         {running} (VTOR 0x{vtor:08X}), PC samples {}\n", pcs.join(" "));
    let cfsr = m.word(0xE000_ED28)?;
    if cfsr != 0 {
        o += &format!("            fault status CFSR 0x{cfsr:08X}\n");
    }
    o += &format!("Last reset  {}\n", reset_text(m.word(0x4602_0CF4)?));

    let mut info = [0u8; 96];
    m.read(RAM_BOOT_INFO, &mut info)?;
    let size = u16::from_le_bytes([info[6], info[7]]) as usize;
    let mut zeroed = info;
    zeroed[8..12].fill(0);
    if &info[..4] == b"LCBI" && (44..=96).contains(&size) && crc32fast::hash(&zeroed[..size]) == u32_at(&info, 8) {
        o += &format!("Bootloader  v{}, started slot {} version {}, trial boot {} of {}\n", u32_at(&info, 12),
            slot_text(info[20]), version_text(u32_at(&info, 24)), info[22], info[23]);
    } else {
        o += "Bootloader  left no boot information (not run since power-on)\n";
    }

    let mut best: Option<[u8; METADATA_SIZE]> = None;
    for base in [METADATA0_BASE, METADATA1_BASE] {
        let mut md = [0u8; METADATA_SIZE];
        m.read(base, &mut md)?;
        let valid = u32_at(&md, 0) == 0x4C43_4D44 && crc32fast::hash(&md[..METADATA_SIZE - 4]) == u32_at(&md, METADATA_SIZE - 4);
        if valid && best.is_none_or(|b| u32_at(&md, 8).wrapping_sub(u32_at(&b, 8)) as i32 > 0) {
            best = Some(md);
        }
    }
    match best {
        Some(md) => {
            o += &format!("Slots       active {}, confirmed {}, pending {}\n", slot_text(md[12]), slot_text(md[13]), slot_text(md[14]));
        }
        None => o += "Slots       no valid boot record\n",
    }
    for (name, base) in [("A", SLOT_A_BASE), ("B", SLOT_B_BASE)] {
        let mut h = [0u8; 512];
        m.read(base, &mut h)?;
        o += &match crate::image::Header::parse(&h) {
            Ok(h) => format!("Slot {name}      version {}, {} bytes, {}\n", h.version_text(), h.image_size, if h.signed { "signed" } else { "unsigned" }),
            Err(_) => format!("Slot {name}      empty\n"),
        };
    }

    let mut crash = [0u8; 64];
    m.read(RAM_CRASH, &mut crash)?;
    o += &match Crash::decode(&crash)? {
        Some(c) => format!("Crash       {}\n", c.text()),
        None => "Crash       none recorded\n".into(),
    };
    let log = rings.peek_log()?;
    o += &if rings.alive() {
        format!("SWD link    set up by the firmware\n\nLast log text:\n{log}\n")
    } else {
        "SWD link    not set up: no application or hardware test has started\n".to_string()
    };
    Ok(o)
}

pub const METADATA_SIZE: usize = 156;

#[cfg(test)]
pub mod tests {
    use super::*;

    /// The board's RAM, with the firmware side of the rings.
    pub struct Ram(pub Vec<u8>);
    impl Memory for Ram {
        fn read(&mut self, a: u32, out: &mut [u8]) -> Result<()> {
            let at = (a - 0x2000_0000) as usize;
            out.copy_from_slice(&self.0[at..at + out.len()]);
            Ok(())
        }
        fn write(&mut self, a: u32, data: &[u8]) -> Result<()> {
            let at = (a - 0x2000_0000) as usize;
            self.0[at..at + data.len()].copy_from_slice(data);
            Ok(())
        }
    }

    const HOST_BEAT: u32 = 120;

    fn at(channel: Channel, up: u32) -> u32 {
        24 + 24 * match channel {
            Channel::Up(n) => n,
            Channel::Down(n) => up + n,
        }
    }

    /// Common/Src/swd_link.c: two channels each way.
    fn board() -> Rings<Ram> {
        let mut r = Rings::new(Ram(vec![0; 0x4000]));
        let base = RAM_SWD_LINK + 128;
        for (ch, buffer, size) in
            [(UP_LOG, base, 4096), (UP_LINK, base + 4096, 4096), (DOWN_KEYS, base + 9216, 16), (DOWN_LINK, base + 8192, 1024)]
        {
            r.mem.put_word(RAM_SWD_LINK + at(ch, 2) + 4, buffer).unwrap();
            r.mem.put_word(RAM_SWD_LINK + at(ch, 2) + 8, size).unwrap();
        }
        r.mem.put_word(RAM_SWD_LINK + 16, 2).unwrap();
        r.mem.put_word(RAM_SWD_LINK + 20, 2).unwrap();
        r.mem.write(RAM_SWD_LINK, ID).unwrap();
        r
    }

    fn firmware_writes(r: &mut Rings<Ram>, ch: Channel, data: &[u8]) {
        let d = RAM_SWD_LINK + at(ch, 2);
        let (buffer, size, mut wr) = (r.mem.word(d + 4).unwrap(), r.mem.word(d + 8).unwrap(), r.mem.word(d + 12).unwrap());
        for b in data {
            r.mem.write(buffer + wr, &[*b]).unwrap();
            wr = (wr + 1) % size;
        }
        r.mem.put_word(d + 12, wr).unwrap();
    }

    #[test]
    fn reads_across_the_end_of_the_ring() {
        let mut r = board();
        for round in 0..20u8 {
            let data = vec![round; 1000];
            firmware_writes(&mut r, UP_LINK, &data);
            assert_eq!(r.read_up(UP_LINK).unwrap(), data, "round {round}");
        }
        assert!(r.read_up(UP_LINK).unwrap().is_empty());
    }

    #[test]
    fn writes_across_the_end_of_the_ring() {
        let mut r = board();
        let d = RAM_SWD_LINK + at(DOWN_LINK, 2);
        for v in [1000u32, 10] {
            r.mem.put_word(d + 12, v).unwrap();
            r.mem.put_word(d + 16, v).unwrap();
            let data: Vec<u8> = (0..600).map(|i| i as u8).collect();
            r.write_down(DOWN_LINK, &data).unwrap();
            let buffer = r.mem.word(d + 4).unwrap();
            let got: Vec<u8> = (0..600u32).map(|i| r.mem.0[(buffer - 0x2000_0000 + (v + i) % 1024) as usize]).collect();
            assert_eq!(got, data);
            assert_eq!(r.mem.word(d + 12).unwrap(), (v + 600) % 1024);
        }
    }

    #[test]
    fn heartbeat_changes_and_dead_firmware_is_quiet() {
        let mut r = board();
        r.read_up(UP_LINK).unwrap();
        let first = r.mem.word(RAM_SWD_LINK + HOST_BEAT).unwrap();
        std::thread::sleep(Duration::from_millis(320));
        r.read_up(UP_LINK).unwrap();
        assert_ne!(first, r.mem.word(RAM_SWD_LINK + HOST_BEAT).unwrap());
        assert!(r.alive());

        let mut dead = Rings::new(Ram(vec![0; 0x4000]));
        assert!(dead.read_up(UP_LINK).unwrap().is_empty());
        assert!(!dead.alive());
        assert!(dead.mem.0.iter().all(|b| *b == 0), "nothing is written into unknown RAM");
    }

    #[test]
    fn peek_shows_text_already_read() {
        let mut r = board();
        firmware_writes(&mut r, UP_LOG, b"boot ok\r\n");
        r.read_up(UP_LOG).unwrap();
        assert_eq!(r.peek_log().unwrap(), "boot ok\r\n");
    }

    /// SparkCore's hardware test: one channel each way, the heartbeat at 72.
    #[test]
    fn reads_the_sparkcore_test_image() {
        let mut r = Rings::new(Ram(vec![0; 0x4000]));
        let base = RAM_SWD_LINK + 80;
        r.mem.put_word(RAM_SWD_LINK + 16, 1).unwrap();
        r.mem.put_word(RAM_SWD_LINK + 20, 1).unwrap();
        for (d, buffer, size) in [(24u32, base, 4096u32), (48, base + 4096, 1024)] {
            r.mem.put_word(RAM_SWD_LINK + d + 4, buffer).unwrap();
            r.mem.put_word(RAM_SWD_LINK + d + 8, size).unwrap();
        }
        r.mem.write(RAM_SWD_LINK, ID).unwrap();
        r.mem.write(base, b"HWTEST START").unwrap();
        r.mem.put_word(RAM_SWD_LINK + 24 + 12, 12).unwrap();
        assert_eq!(r.read_up(UP_LOG).unwrap(), b"HWTEST START");
        assert!(r.read_up(UP_LINK).unwrap().is_empty(), "no second channel");
        assert_ne!(r.mem.word(RAM_SWD_LINK + 72).unwrap(), 0, "heartbeat after one channel each way");
        r.write_down(DOWN_KEYS, b"r").unwrap();
        assert_eq!(r.mem.0[(base + 4096 - 0x2000_0000) as usize], b'r');
        assert_eq!(r.mem.word(RAM_SWD_LINK + 48 + 12).unwrap(), 1);
    }
}
