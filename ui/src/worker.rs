//! The GUI's background thread: owns the connection, reconnects, records and updates.
use crate::client::{Client, Event, Expected, Progress, check_update};
use crate::image::{Update, UpdateKind};
use crate::link::{Target, open};
use crate::proto::{Command as BoardCommand, Config};
use crate::record::Recorder;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{Receiver, Sender, TryRecvError, channel};
use std::time::{Duration, Instant};

pub enum Request {
    Connect(Target),
    Disconnect,
    Refresh,
    SetConfig(Config),
    Command(BoardCommand),
    Record(Option<PathBuf>),
    Update(Box<Update>, UpdateKind),
    /// Read chip, flash and crash data straight from memory, over SWD.
    ChipReport(Option<String>),
    Key(u8),
    Scan,
}

pub enum Notice {
    Connected(String),
    Disconnected(Option<String>),
    Board(Event),
    Info(String),
    Error(String),
    Sources(Vec<(Target, String)>),
    Recording(Option<(PathBuf, u64)>),
    UpdateProgress(Progress),
    /// Everything is sent; the board restarts.
    UpdateSent,
    UpdateEnd(Result<(), String>),
    Report(String),
}

pub struct Worker {
    pub tx: Sender<Request>,
    pub rx: Receiver<Notice>,
    pub cancel: Arc<AtomicBool>,
}

impl Worker {
    pub fn start(wake: impl Fn() + Send + 'static) -> Self {
        let (tx, requests) = channel();
        let (notices, rx) = channel();
        let cancel = Arc::new(AtomicBool::new(false));
        let stop = cancel.clone();
        // Built in the thread: a debug probe session cannot move between threads.
        std::thread::spawn(move || {
            State {
                out: notices,
                wake: Box::new(wake),
                cancel: stop,
                target: None,
                client: None,
                retry: Instant::now(),
                recorder: None,
                expected: None,
            }
            .run(requests)
        });
        Self { tx, rx, cancel }
    }
}

struct State {
    out: Sender<Notice>,
    wake: Box<dyn Fn() + Send>,
    cancel: Arc<AtomicBool>,
    target: Option<Target>,
    client: Option<Client>,
    retry: Instant,
    recorder: Option<(PathBuf, Recorder)>,
    expected: Option<(Expected, Instant)>,
}

impl State {
    fn say(&self, n: Notice) {
        self.out.send(n).ok();
        (self.wake)();
    }

    fn result(&self, what: &str, r: anyhow::Result<()>) {
        self.say(match r {
            Ok(()) => Notice::Info(format!("{what}: ok")),
            Err(e) => Notice::Error(format!("{what}: {e:#}")),
        });
    }

    fn run(mut self, requests: Receiver<Request>) {
        self.scan();
        loop {
            match requests.try_recv() {
                Ok(r) => {
                    self.handle(r);
                    continue;
                }
                Err(TryRecvError::Disconnected) => return,
                Err(TryRecvError::Empty) => {}
            }
            if self.client.is_some() {
                self.pump();
            } else {
                if self.target.is_some() && Instant::now() >= self.retry {
                    self.connect();
                }
                std::thread::sleep(Duration::from_millis(20));
            }
        }
    }

    fn scan(&self) {
        let mut all = vec![(Target::Auto, "Automatic (USB, then ST-Link)".to_string())];
        all.extend(crate::usb::list().into_iter().map(|p| {
            let mark = if p.is_board { "Board: " } else { "" };
            (Target::Usb(Some(p.name.clone())), format!("{mark}USB {} {}", p.name, p.description))
        }));
        all.extend(crate::swd::list().into_iter().map(|p| {
            let label = format!("SWD {} {}", p.name, p.selector);
            (Target::Swd(Some(p.selector)), label)
        }));
        all.push((Target::Sim, "Simulated board (invented data)".into()));
        self.say(Notice::Sources(all));
    }

    fn connect(&mut self) {
        let Some(target) = self.target.clone() else { return };
        self.retry = Instant::now() + Duration::from_secs(2);
        match open(&target) {
            Ok(link) => {
                self.say(Notice::Connected(link.name()));
                self.client = Some(Client::new(link));
                self.refresh();
            }
            // While waiting for a board to come back, its absence is not news.
            Err(e) => self.say(Notice::Disconnected(Some(format!("{e:#}")))),
        }
    }

    fn lost(&mut self, why: String) {
        self.client = None;
        self.retry = Instant::now() + Duration::from_millis(700);
        self.say(Notice::Disconnected(Some(why)));
    }

    fn pump(&mut self) {
        let Some(client) = &mut self.client else { return };
        match client.poll() {
            Ok(events) => events.into_iter().for_each(|e| self.event(e)),
            Err(e) => self.lost(format!("{e:#}")),
        }
        if let Some((_, deadline)) = self.expected
            && Instant::now() > deadline
        {
            self.expected = None;
            self.say(Notice::UpdateEnd(Err("the board did not report back; read its memory over SWD (System page)".into())));
        }
    }

    fn event(&mut self, e: Event) {
        if let (Event::Sample(s), Some((path, r))) = (&e, &mut self.recorder) {
            let written = r.add(s);
            let (path, rows) = (path.clone(), r.rows);
            match written {
                Ok(()) => self.say(Notice::Recording(Some((path, rows)))),
                Err(e) => {
                    self.recorder = None;
                    self.say(Notice::Recording(None));
                    self.say(Notice::Error(format!("recording stopped: {e:#}")));
                }
            }
        }
        if let (Event::Status(s), Some((want, _))) = (&e, self.expected)
            && let Some(done) = check_update(want, s)
        {
            self.expected = None;
            self.say(Notice::UpdateEnd(done.map_err(|e| format!("{e:#}"))));
            self.refresh();
        }
        self.say(Notice::Board(e));
    }

    fn refresh(&mut self) {
        let Some(c) = &mut self.client else { return };
        let mut events = Vec::new();
        let mut run = || -> anyhow::Result<()> {
            events.push(Event::Status(c.status()?));
            events.push(Event::Config(c.config()?));
            events.push(Event::Crash(c.crash()?));
            events.push(Event::Regs(c.regs()?));
            Ok(())
        };
        if let Err(e) = run() {
            self.say(Notice::Error(format!("reading the board: {e:#}")));
        }
        events.into_iter().for_each(|e| self.say(Notice::Board(e)));
    }

    fn handle(&mut self, r: Request) {
        match r {
            Request::Connect(t) => {
                self.client = None;
                self.target = Some(t);
                self.connect();
                return;
            }
            Request::Disconnect => {
                self.client = None;
                self.target = None;
                if self.expected.take().is_some() {
                    self.say(Notice::UpdateEnd(Err("disconnected before the board reported back".into())));
                }
                self.say(Notice::Disconnected(None));
                return;
            }
            Request::Scan => return self.scan(),
            Request::Record(None) => {
                self.recorder = None;
                return self.say(Notice::Recording(None));
            }
            Request::Record(Some(path)) => {
                match Recorder::create(&path) {
                    Ok(r) => {
                        self.say(Notice::Recording(Some((path.clone(), 0))));
                        self.recorder = Some((path, r));
                    }
                    Err(e) => self.say(Notice::Error(format!("{e:#}"))),
                }
                return;
            }
            Request::ChipReport(probe) => {
                let report = match self.client.as_mut().and_then(|c| c.link.as_swd()) {
                    Some(swd) => swd.report(),
                    None => crate::swd::SwdLink::open(probe.as_deref()).and_then(|mut s| s.report()),
                };
                return match report {
                    Ok(t) => self.say(Notice::Report(t)),
                    Err(e) => self.say(Notice::Error(format!("reading the chip: {e:#}"))),
                };
            }
            _ => {}
        }
        let Some(c) = &mut self.client else {
            let text = "not connected".to_string();
            return self.say(if matches!(r, Request::Update(..)) { Notice::UpdateEnd(Err(text)) } else { Notice::Error(text) });
        };
        match r {
            Request::Refresh => self.refresh(),
            Request::SetConfig(cfg) => {
                let r = c.set_config(&cfg);
                self.result("settings", r);
                self.refresh();
            }
            Request::Command(cmd) => {
                let r = c.command(cmd);
                let reads_back = !matches!(cmd, BoardCommand::Reboot);
                self.result(&format!("{cmd:?}"), r);
                if reads_back {
                    self.refresh();
                }
            }
            Request::Key(k) => {
                let r = match c.link.as_swd() {
                    Some(s) => s.send_key(k),
                    None => Err(anyhow::anyhow!("keys work over SWD only")),
                };
                self.result("key", r);
            }
            Request::Update(update, kind) => {
                self.cancel.store(false, Ordering::Relaxed);
                let (out, wake, cancel) = (&self.out, &self.wake, &self.cancel);
                let mut shown = None;
                let sent = c.send_update(&update, kind, &mut |p| {
                    if shown.is_none_or(|s| p.done - s > p.total / 200) || p.done == p.total {
                        shown = Some(p.done);
                        out.send(Notice::UpdateProgress(p)).ok();
                        wake();
                    }
                    !cancel.load(Ordering::Relaxed)
                });
                match sent {
                    Ok(want) => {
                        self.expected = Some((want, Instant::now() + Duration::from_secs(45)));
                        self.say(Notice::UpdateSent);
                    }
                    Err(e) => self.say(Notice::UpdateEnd(Err(format!("{e:#}")))),
                }
            }
            _ => {}
        }
    }
}
