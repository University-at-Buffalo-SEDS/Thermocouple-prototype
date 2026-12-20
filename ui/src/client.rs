//! Requests, replies and the firmware update, over any [`Transport`].
use crate::framing::{Deframer, Frame, encode};
use crate::image::{Update, UpdateKind};
use crate::link::Transport;
use crate::proto::*;
use anyhow::{Context, Result, bail, ensure};
use std::collections::VecDeque;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, PartialEq)]
pub enum Event {
    Status(Status),
    Sample(Sample),
    Config(Config),
    Ack { request: u8, status: u8 },
    Regs([u8; 16]),
    Crash(Option<Crash>),
    Ota(OtaReply),
    Log(String),
}

impl Event {
    fn decode(kind: u8, body: &[u8]) -> Result<Self> {
        Ok(match kind {
            msg::STATUS => Event::Status(Status::decode(body)?),
            msg::SAMPLE => Event::Sample(Sample::decode(body)?),
            msg::CONFIG => Event::Config(Config::decode(body)?),
            msg::ACK if body.len() == 2 => Event::Ack { request: body[0], status: body[1] },
            msg::REGS => Event::Regs(body.try_into().context("REGS size")?),
            msg::CRASH => Event::Crash(Crash::decode(body)?),
            msg::OTA => Event::Ota(OtaReply::decode(body)?),
            _ => bail!("unknown message 0x{kind:02X} ({} bytes)", body.len()),
        })
    }
}

pub const TIMEOUT: Duration = Duration::from_millis(1500);
/// The first chunk also erases flash.
const CHUNK_TIMEOUT: Duration = Duration::from_secs(10);
const FINISH_TIMEOUT: Duration = Duration::from_secs(15);

pub struct Client {
    pub link: Box<dyn Transport>,
    deframer: Deframer,
    seq: u8,
    queue: VecDeque<(u8, Event)>,
    pub bad_messages: u64,
}

impl Client {
    pub fn new(link: Box<dyn Transport>) -> Self {
        Self { link, deframer: Deframer::default(), seq: 0, queue: VecDeque::new(), bad_messages: 0 }
    }

    pub fn crc_errors(&self) -> u64 {
        self.deframer.crc_errors
    }

    fn pump(&mut self) -> Result<()> {
        let log = self.link.read_log()?;
        if !log.is_empty() {
            self.queue.push_back((0, Event::Log(log)));
        }
        let data = self.link.read()?;
        for frame in self.deframer.push(&data) {
            match frame {
                Frame::Text(t) => self.queue.push_back((0, Event::Log(t))),
                Frame::Data { kind, seq, body } => match Event::decode(kind, &body) {
                    Ok(e) => self.queue.push_back((seq, e)),
                    Err(_) => self.bad_messages += 1,
                },
            }
        }
        Ok(())
    }

    /// Everything that has arrived.
    pub fn poll(&mut self) -> Result<Vec<Event>> {
        self.pump()?;
        Ok(self.queue.drain(..).map(|(_, e)| e).collect())
    }

    /// Sends a request and waits for its reply, matched by the sequence number.
    /// Anything else that arrives stays queued for [`Client::poll`].
    fn request<T>(
        &mut self,
        kind: u8,
        body: &[u8],
        timeout: Duration,
        pick: impl Fn(&Event) -> Option<T>,
    ) -> Result<T> {
        self.seq = self.seq.wrapping_add(1);
        let seq = self.seq;
        self.link.write(&encode(kind, seq, body))?;
        let deadline = Instant::now() + timeout;
        let mut seen = self.queue.len();
        loop {
            while seen < self.queue.len() {
                let (s, e) = &self.queue[seen];
                if *s == seq {
                    if let Some(value) = pick(e) {
                        self.queue.remove(seen);
                        return Ok(value);
                    }
                    if let Event::Ack { request, status } = e
                        && *request == kind
                        && *status != 0
                    {
                        let text = ack_text(*status);
                        self.queue.remove(seen);
                        bail!("{text}");
                    }
                }
                seen += 1;
            }
            ensure!(Instant::now() < deadline, "no answer from the board over {}", self.link.name());
            self.pump()?;
        }
    }

    fn get<T>(&mut self, what: u8, pick: impl Fn(&Event) -> Option<T>) -> Result<T> {
        self.request(msg::GET, &[what], TIMEOUT, pick)
    }
    pub fn status(&mut self) -> Result<Status> {
        self.get(msg::STATUS, |e| if let Event::Status(s) = e { Some(s.clone()) } else { None })
    }
    pub fn sample(&mut self) -> Result<Sample> {
        self.get(msg::SAMPLE, |e| if let Event::Sample(s) = e { Some(*s) } else { None })
    }
    pub fn config(&mut self) -> Result<Config> {
        self.get(msg::CONFIG, |e| if let Event::Config(c) = e { Some(*c) } else { None })
    }
    pub fn regs(&mut self) -> Result<[u8; 16]> {
        self.get(msg::REGS, |e| if let Event::Regs(r) = e { Some(*r) } else { None })
    }
    pub fn crash(&mut self) -> Result<Option<Crash>> {
        self.get(msg::CRASH, |e| if let Event::Crash(c) = e { Some(c.clone()) } else { None })
    }

    fn acked(&mut self, kind: u8, body: &[u8]) -> Result<()> {
        let ok = |e: &Event| matches!(e, Event::Ack { request, status: 0 } if *request == kind).then_some(());
        self.request(kind, body, Duration::from_secs(3), ok)
    }
    pub fn command(&mut self, c: Command) -> Result<()> {
        self.acked(msg::COMMAND, &c.encode())
    }
    pub fn set_config(&mut self, c: &Config) -> Result<()> {
        c.validate()?;
        self.acked(msg::SET_CONFIG, &c.encode())
    }

    fn ota(&mut self, body: &[u8], timeout: Duration) -> Result<OtaReply> {
        let op = body[0];
        self.request(msg::OTA_REQ, body, timeout, |e| match e {
            Event::Ota(r) if r.op == op => Some(*r),
            _ => None,
        })
    }

    fn ota_ok(&mut self, body: &[u8], timeout: Duration) -> Result<OtaReply> {
        let r = self.ota(body, timeout)?;
        ensure!(r.status == 0, "the board refused the update: {}", OtaReply::error(r.status));
        Ok(r)
    }

    /// Sends the image for the free slot, the bootloader, or both. The board
    /// restarts at the end. Returns what [`check_update`] needs.
    pub fn send_update(
        &mut self,
        update: &Update,
        kind: UpdateKind,
        progress: &mut dyn FnMut(Progress) -> bool,
    ) -> Result<Expected> {
        ensure!(update.offers(kind), "the file does not contain that");
        let status = self.status()?;
        ensure!(
            update.signed() || status.flags & FLAG_SIGNING == 0,
            "this board accepts only signed updates and the file is unsigned; build with ./build.py build --release"
        );
        let now = self.ota_ok(&[5], TIMEOUT)?;
        ensure!(now.target <= 1, "the board cannot take an update now: its running image is still on trial");
        let image = if kind == UpdateKind::Bootloader { None } else { Some(update.for_slot(now.target_base)?) };
        let bootloader = if kind == UpdateKind::Application { None } else { update.bootloader.as_ref() };
        if let Some(why) = update.bootloader_skipped(status.bootloader_version).filter(|_| bootloader.is_some()) {
            bail!("{why}");
        }
        let size = (now.max_chunk as usize & !15).clamp(16, 512);
        let total = image.map_or(0, |i| i.bytes.len()) + bootloader.map_or(0, |b| b.bytes.len());
        let mut p = Progress { done: 0, total, retries: 0 };
        let mut uptime_ms = status.uptime_ms;
        let mut run = || -> Result<()> {
            if let Some(i) = image {
                self.transfer(0, &i.bytes, size, &mut p, progress)?;
                uptime_ms = self.status()?.uptime_ms;
                self.ota_ok(&[3, bootloader.is_some() as u8], FINISH_TIMEOUT)?;
            }
            if let Some(b) = bootloader {
                let mut send = || -> Result<()> {
                    self.transfer(1, &b.bytes, size, &mut p, progress)?;
                    uptime_ms = self.status()?.uptime_ms;
                    self.ota_ok(&[3, 0], FINISH_TIMEOUT).map(|_| ())
                };
                let sent = send();
                if image.is_some() {
                    sent.context("the firmware is installed and starts now, but the bootloader is not")?;
                } else {
                    sent?;
                }
            }
            Ok(())
        };
        let sent = run();
        if sent.is_err() {
            self.ota(&[4], TIMEOUT).ok();
        }
        sent?;
        Ok(Expected {
            slot: if image.is_some() { now.target } else { status.slot },
            version: image.map_or(status.app_version, |i| i.header.packed_version()),
            bootloader: bootloader.map_or(status.bootloader_version, |b| b.version),
            uptime_ms,
        })
    }

    fn transfer(
        &mut self,
        kind: u8,
        bytes: &[u8],
        size: usize,
        p: &mut Progress,
        progress: &mut dyn FnMut(Progress) -> bool,
    ) -> Result<()> {
        self.ota_ok(&[&[1u8][..], &(bytes.len() as u32).to_le_bytes(), &[kind]].concat(), TIMEOUT)?;
        let mut at = 0;
        while at < bytes.len() {
            ensure!(progress(*p), "cancelled");
            let part = &bytes[at..bytes.len().min(at + size)];
            let body = [&[2u8][..], &(at as u32).to_le_bytes(), part].concat();
            // A repeated chunk does no harm.
            let mut reply = self.ota_ok(&body, CHUNK_TIMEOUT);
            for _ in 0..3 {
                if reply.is_ok() {
                    break;
                }
                let state = self.ota(&[5], TIMEOUT)?;
                if state.expected as usize != at && state.expected as usize != at + part.len() {
                    break;
                }
                p.retries += 1;
                reply = self.ota_ok(&body, CHUNK_TIMEOUT);
            }
            let r = reply?;
            ensure!(r.expected as usize == at + part.len(), "the board lost its place in the update");
            at += part.len();
            p.done += part.len();
        }
        progress(*p);
        Ok(())
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Progress {
    pub done: usize,
    pub total: usize,
    pub retries: u32,
}

/// What the board must report after its restart.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Expected {
    pub slot: u8,
    pub version: u32,
    pub bootloader: u32,
    /// Just before the restart.
    pub uptime_ms: u32,
}

/// After the reboot: is everything new running and confirmed? None: ask again.
pub fn check_update(want: Expected, s: &Status) -> Option<Result<()>> {
    let matches = s.slot == want.slot && s.app_version == want.version && s.bootloader_version == want.bootloader;
    if matches {
        return (s.flags & FLAG_CONFIRMED != 0).then_some(Ok(()));
    }
    if s.uptime_ms >= want.uptime_ms {
        return None; // not restarted yet
    }
    let running = format!("slot {} runs version {}", s.slot_name(), version_text(s.app_version));
    Some(Err(if s.slot != want.slot {
        anyhow::anyhow!("the new firmware was rejected or did not start: {running}")
    } else if s.app_version != want.version {
        anyhow::anyhow!("{running}")
    } else {
        anyhow::anyhow!("the board refused the new bootloader and kept v{}; {running}", s.bootloader_version)
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::image::{Bootloader, Image, tests::bundle, tests::image};
    use crate::sim::SimBoard;

    const APP: UpdateKind = UpdateKind::Application;

    fn client() -> Client {
        Client::new(Box::new(SimBoard::new()))
    }

    fn update(version: [u32; 3]) -> Update {
        let images = [crate::swd::SLOT_A_BASE, crate::swd::SLOT_B_BASE]
            .map(|b| Image::parse(image(b, version, 3001)).unwrap())
            .to_vec();
        Update { images, bootloader: Some(Bootloader::parse(bundle(4, 2001)).unwrap()) }
    }

    #[test]
    fn settings_round_trip() {
        let mut c = client();
        let mut cfg = c.config().unwrap();
        assert_eq!(cfg, Config::default());
        cfg.set("sensor", "rtd").unwrap();
        c.set_config(&cfg).unwrap();
        assert_eq!(c.config().unwrap(), cfg);
        assert_eq!(c.sample().unwrap().sensor, 1);
        cfg.average = 0;
        assert!(c.set_config(&cfg).is_err());
        c.command(Command::Defaults).unwrap();
        assert_eq!(c.config().unwrap(), Config::default());
    }

    #[test]
    fn refused_command_reports_why() {
        let e = client().command(Command::TrimCurrent(1e9)).unwrap_err();
        assert_eq!(e.to_string(), "not possible now");
    }

    #[test]
    fn update_goes_to_the_free_slot_and_is_confirmed() {
        let mut c = client();
        assert_eq!(c.status().unwrap().slot, 0);
        let mut last = 0;
        let want = c.send_update(&update([2, 0, 1]), APP, &mut |p| { last = p.done; true }).unwrap();
        assert_eq!((want.slot, last), (1, 1024 + 3001));
        let s = c.status().unwrap();
        check_update(want, &s).unwrap().unwrap();
        assert_eq!(version_text(s.app_version), "2.0.1");
        // And back into A.
        assert_eq!(c.send_update(&update([2, 0, 2]), APP, &mut |_| true).unwrap().slot, 0);
    }

    #[test]
    fn cancelled_update_leaves_the_board_alone() {
        let mut c = client();
        assert!(c.send_update(&update([2, 0, 1]), APP, &mut |p| p.done < 1024).is_err());
        assert_eq!(c.status().unwrap().slot, 0);
        c.send_update(&update([2, 0, 1]), APP, &mut |_| true).unwrap();
    }

    #[test]
    fn bootloader_alone_and_with_the_application() {
        let mut c = client();
        let want = c.send_update(&update([2, 0, 1]), UpdateKind::Bootloader, &mut |_| true).unwrap();
        let s = c.status().unwrap();
        check_update(want, &s).unwrap().unwrap();
        assert_eq!((s.slot, s.app_version, s.bootloader_version), (0, 1 << 24, 4));
        // The same one again is refused before anything is sent.
        for kind in [UpdateKind::Bootloader, UpdateKind::Combined] {
            let e = c.send_update(&update([2, 0, 1]), kind, &mut |_| panic!("sent")).unwrap_err();
            assert!(e.to_string().contains("already installed"), "{e}");
        }

        let mut c = client();
        let mut last = Progress::default();
        let want = c.send_update(&update([2, 0, 1]), UpdateKind::Combined, &mut |p| { last = p; true }).unwrap();
        assert_eq!((last.done, last.total), (1024 + 3001 + 256 + 2001, last.done));
        let s = c.status().unwrap();
        check_update(want, &s).unwrap().unwrap();
        assert_eq!((s.slot, version_text(s.app_version).as_str(), s.bootloader_version), (1, "2.0.1", 4));
    }

    #[test]
    fn firmware_still_starts_when_the_bootloader_is_cancelled() {
        let mut c = client();
        let e = c.send_update(&update([2, 0, 1]), UpdateKind::Combined, &mut |p| p.done < 4500).unwrap_err();
        assert_eq!(format!("{e:#}"), "the firmware is installed and starts now, but the bootloader is not: cancelled");
        let s = c.status().unwrap();
        assert_eq!((s.slot, s.bootloader_version), (1, 3));
    }

    #[test]
    fn rollback_is_noticed() {
        let want = Expected { slot: 1, version: 0x0200_0100, bootloader: 4, uptime_ms: 5000 };
        let s = |slot, app_version, bootloader_version, uptime_ms, flags| {
            check_update(want, &Status { slot, app_version, bootloader_version, uptime_ms, flags, ..Default::default() })
        };
        assert!(s(0, 1 << 24, 3, 5400, FLAG_CONFIRMED).is_none()); // the old image, about to restart
        assert!(s(1, 0x0200_0100, 4, 1000, 0).is_none());
        assert!(s(1, 0x0200_0100, 4, 6000, FLAG_CONFIRMED).unwrap().is_ok());
        assert!(s(0, 1 << 24, 4, 1000, FLAG_CONFIRMED).unwrap().is_err());
        let e = s(1, 0x0200_0100, 3, 1000, 0).unwrap().unwrap_err().to_string();
        assert!(e.contains("kept v3"), "{e}");
    }
}
