//! Desktop UI.
use crate::client::{Event, Progress};
use crate::image::{Update, UpdateKind};
use crate::link::Target;
use crate::proto::*;
use crate::worker::{Notice, Request, Worker};
use crate::theme::*;
use eframe::egui::{self, RichText, Stroke, vec2};
use egui_plot::{Line, Plot, PlotPoints};
use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::sync::atomic::Ordering;
use std::time::Instant;

/// Below this the rail becomes a row of tabs, as in the ground station.
const RAIL_FROM_WIDTH: f32 = 900.0;
const RAIL_WIDTH: f32 = 200.0;
const CONTROL_WIDTH: f32 = 240.0;
const SENSORS_SHOWN: [&str; 3] = ["Thermocouple", "RTD", "Thermistor (NTC)"];
const CJ_SHOWN: [&str; 3] = ["ADC temperature sensor", "Board RTD (R6)", "Fixed"];
const HISTORY: usize = 200_000;
const LOG_LINES: usize = 5000;

/// The settings table is shared with the command line, which stays ASCII.
fn shown_unit(unit: &str) -> &str {
    match unit {
        "degC" => "°C",
        "uV" => "µV",
        "ohm" => "Ω",
        other => other,
    }
}

/// The first letter in upper case.
fn sentence(text: &str) -> String {
    let mut c = text.chars();
    c.next().map_or_else(String::new, |first| first.to_uppercase().chain(c).collect())
}

#[derive(Clone, Copy, PartialEq)]
enum Tab {
    Live,
    Settings,
    System,
    Update,
    Console,
}

const TABS: [Tab; 5] = [Tab::Live, Tab::Settings, Tab::System, Tab::Update, Tab::Console];

impl Tab {
    fn title(self) -> &'static str {
        match self {
            Tab::Live => "Live",
            Tab::Settings => "Settings",
            Tab::System => "System",
            Tab::Update => "Update",
            Tab::Console => "Console",
        }
    }

    /// Line icons in a 20 x 20 box, like the ground station's rail.
    fn icon(self, p: &egui::Painter, r: egui::Rect, stroke: Stroke) {
        let at = |x: f32, y: f32| r.min + vec2(x, y);
        let path = |points: &[(f32, f32)]| {
            p.line(points.iter().map(|(x, y)| at(*x, *y)).collect(), stroke);
        };
        match self {
            Tab::Live => path(&[(2.0, 11.0), (6.0, 11.0), (9.0, 4.0), (12.0, 16.0), (14.0, 11.0), (18.0, 11.0)]),
            Tab::Settings => {
                for (y, knob) in [(5.0, 13.0), (10.0, 6.0), (15.0, 11.0)] {
                    path(&[(2.0, y), (knob - 2.0, y)]);
                    path(&[(knob + 2.0, y), (18.0, y)]);
                    p.circle_stroke(at(knob, y), 2.0, stroke);
                }
            }
            Tab::System => {
                path(&[(5.0, 5.0), (15.0, 5.0), (15.0, 15.0), (5.0, 15.0), (5.0, 5.0)]);
                for v in [8.0, 12.0] {
                    path(&[(v, 2.0), (v, 5.0)]);
                    path(&[(v, 15.0), (v, 18.0)]);
                    path(&[(2.0, v), (5.0, v)]);
                    path(&[(15.0, v), (18.0, v)]);
                }
            }
            Tab::Update => {
                path(&[(10.0, 3.0), (10.0, 13.0)]);
                path(&[(6.0, 9.0), (10.0, 13.0), (14.0, 9.0)]);
                path(&[(3.0, 17.0), (17.0, 17.0)]);
            }
            Tab::Console => {
                path(&[(3.0, 5.0), (8.0, 10.0), (3.0, 15.0)]);
                path(&[(10.0, 15.0), (17.0, 15.0)]);
            }
        }
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Plotted {
    Temperature,
    Microvolts,
    Ohms,
    ColdJunction,
}

/// The Update page.
struct Ota {
    path: String,
    file: Option<Update>,
    loaded: Result<String, String>,
    kind: UpdateKind,
    /// Nobody has chosen: [`Update::kind_for`] does.
    auto: bool,
    running: bool,
    sent: bool,
    started: Instant,
    progress: Progress,
    /// KiB/s
    rate: f32,
    result: Option<Result<String, String>>,
    log: Vec<String>,
}

impl Default for Ota {
    fn default() -> Self {
        Self {
            path: String::new(),
            file: None,
            loaded: Ok(String::new()),
            kind: UpdateKind::Application,
            auto: true,
            running: false,
            sent: false,
            started: Instant::now(),
            progress: Progress::default(),
            rate: 0.0,
            result: None,
            log: Vec::new(),
        }
    }
}

impl Ota {
    fn load(&mut self) {
        match Update::load(Path::new(self.path.trim())) {
            Ok(u) => {
                (self.kind, self.auto) = (u.default_kind(), true);
                self.loaded = Ok(u.describe());
                self.file = Some(u);
            }
            Err(e) => {
                self.loaded = Err(format!("{e:#}"));
                self.file = None;
            }
        }
        (self.progress, self.sent, self.result) = (Progress::default(), false, None);
    }

    fn offers(&self, kind: UpdateKind) -> bool {
        self.file.as_ref().is_some_and(|u| u.offers(kind))
    }

    /// Why the board would not take the chosen part of the file.
    fn obstacle(&self, s: &Status) -> Option<String> {
        let file = self.file.as_ref()?;
        if s.flags & FLAG_SIGNING != 0 && !file.signed() {
            return Some("This board accepts only signed updates and the file is unsigned.".into());
        }
        if self.kind == UpdateKind::Application {
            return None;
        }
        file.bootloader_skipped(s.bootloader_version).map(|why| format!("{}.", sentence(&why)))
    }
}

pub struct App {
    worker: Worker,
    sources: Vec<(Target, String)>,
    target: Target,
    wanted: bool,
    connected: Option<String>,
    problem: Option<String>,
    tab: Tab,
    status: Option<Status>,
    sample: Option<Sample>,
    history: VecDeque<(f64, Sample)>,
    clock: (u32, f64),
    plotted: Plotted,
    window_s: f64,
    board_config: Option<Config>,
    edit: Config,
    trim_ohms: f32,
    regs: Option<[u8; 16]>,
    crash: Option<Crash>,
    report: String,
    log: VecDeque<(Tone, String)>,
    partial: String,
    recording: Option<(PathBuf, u64)>,
    ota: Ota,
    screenshots: Option<Screenshots>,
}

pub fn run(target: Option<Target>, size: [f32; 2], screenshots: Option<PathBuf>, file: Option<PathBuf>) -> anyhow::Result<()> {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size(size).with_min_inner_size([420.0, 420.0]),
        ..Default::default()
    };
    eframe::run_native(
        "Thermocouple Prototype",
        options,
        Box::new(move |cc| {
            let ctx = cc.egui_ctx.clone();
            set_look(&cc.egui_ctx);
            let mut app = App::new(Worker::start(move || ctx.request_repaint()), target);
            app.screenshots = screenshots.map(Screenshots::new);
            if let Some(f) = file {
                app.ota.path = f.display().to_string();
                app.ota.load();
            }
            Ok(Box::new(app))
        }),
    )
    .map_err(|e| anyhow::anyhow!("{e}"))
}

impl App {
    fn new(worker: Worker, target: Option<Target>) -> Self {
        if let Some(t) = &target {
            worker.tx.send(Request::Connect(t.clone())).ok();
        }
        Self {
            worker,
            sources: Vec::new(),
            wanted: target.is_some(),
            target: target.unwrap_or(Target::Auto),
            connected: None,
            problem: None,
            tab: Tab::Live,
            status: None,
            sample: None,
            history: VecDeque::new(),
            clock: (0, 0.0),
            plotted: Plotted::Temperature,
            window_s: 60.0,
            board_config: None,
            edit: Config::default(),
            trim_ohms: 100.0,
            regs: None,
            crash: None,
            report: String::new(),
            log: VecDeque::new(),
            partial: String::new(),
            recording: None,
            ota: Ota::default(),
            screenshots: None,
        }
    }

    fn send(&self, r: Request) {
        self.worker.tx.send(r).ok();
    }

    fn update_line(&mut self, tone: Tone, text: &str) {
        self.ota.log.push(text.to_string());
        self.line(tone, format!("update: {text}"));
    }

    fn line(&mut self, tone: Tone, text: impl Into<String>) {
        self.log.push_back((tone, text.into()));
        while self.log.len() > LOG_LINES {
            self.log.pop_front();
        }
    }

    fn receive(&mut self) {
        while let Ok(n) = self.worker.rx.try_recv() {
            match n {
                Notice::Sources(s) => self.sources = s,
                Notice::Connected(name) => {
                    self.line(Tone::Ok, format!("connected: {name}"));
                    self.connected = Some(name);
                    self.problem = None;
                }
                Notice::Disconnected(why) => {
                    if self.connected.take().is_some() {
                        self.line(Tone::Warn, format!("disconnected {}", why.as_deref().unwrap_or("")));
                    }
                    (self.sample, self.status) = (None, None);
                    self.problem = why;
                }
                Notice::Info(t) => self.line(Tone::Ok, t),
                Notice::Error(t) => {
                    self.line(Tone::Danger, t.clone());
                    self.problem = Some(t);
                }
                Notice::Recording(r) => self.recording = r,
                Notice::UpdateProgress(p) => {
                    self.ota.progress = p;
                    self.ota.rate = p.done as f32 / 1024.0 / self.ota.started.elapsed().as_secs_f32().max(0.001);
                }
                Notice::UpdateSent => {
                    self.ota.sent = true;
                    self.update_line(Tone::Ok, "sent; the board restarts");
                }
                Notice::UpdateEnd(r) => {
                    let (tone, text) = match &r {
                        Ok(()) => (Tone::Ok, "Installed and confirmed.".to_string()),
                        Err(e) => (Tone::Danger, sentence(e)),
                    };
                    self.update_line(tone, &text);
                    self.ota.running = false;
                    self.ota.result = Some(r.map(|()| text.clone()).map_err(|_| text));
                }
                Notice::Report(t) => self.report = t,
                Notice::Board(e) => self.event(e),
            }
        }
    }

    fn event(&mut self, e: Event) {
        match e {
            Event::Status(s) => self.status = Some(s),
            Event::Sample(s) => {
                // The board's clock restarts with it; the plot's does not.
                if s.t_ms < self.clock.0 {
                    self.clock.1 += self.clock.0 as f64 / 1000.0;
                }
                self.clock.0 = s.t_ms;
                self.history.push_back((self.clock.1 + s.t_ms as f64 / 1000.0, s));
                if self.history.len() > HISTORY {
                    self.history.pop_front();
                }
                self.sample = Some(s);
            }
            Event::Config(c) => {
                // Keep what is being edited.
                if self.board_config.is_none_or(|old| old == self.edit) {
                    self.edit = c;
                }
                self.board_config = Some(c);
            }
            Event::Regs(r) => self.regs = Some(r),
            Event::Crash(c) => self.crash = c,
            Event::Log(t) => {
                self.partial += &t;
                while let Some(end) = self.partial.find('\n') {
                    let line: String = self.partial.drain(..=end).collect();
                    let line = line.trim_end().to_string();
                    let tone = if line.contains("FAIL") {
                        Tone::Danger
                    } else if line.contains("RESULT: PASS") {
                        Tone::Ok
                    } else {
                        Tone::Neutral
                    };
                    if line.contains("] update: ") {
                        self.ota.log.push(line.clone());
                    }
                    self.line(tone, line);
                }
            }
            Event::Ack { .. } | Event::Ota(_) => {}
        }
    }

    fn status_badges(&self, ui: &mut egui::Ui) {
        match (&self.connected, self.wanted) {
            (Some(n), _) if n.starts_with("SWD") => badge(ui, Tone::Info, "SWD"),
            (Some(n), _) if n.starts_with("USB") => badge(ui, Tone::Info, "USB"),
            (Some(_), _) => badge(ui, Tone::Warn, "Simulated"),
            (None, true) => badge(ui, Tone::Warn, "Waiting for the board"),
            (None, false) => badge(ui, Tone::Neutral, "Not connected"),
        };
        if let Some(s) = &self.sample {
            match s.faults {
                0 => badge(ui, Tone::Ok, "Nominal"),
                // The value is still good with only these.
                _ if s.temp_c.is_finite() => badge(ui, Tone::Warn, "Warning"),
                _ => badge(ui, Tone::Danger, "Fault"),
            };
        }
        if self.crash.is_some() {
            badge(ui, Tone::Danger, "Crash record");
        }
        if let Some((path, rows)) = &self.recording {
            badge(ui, Tone::Danger, &format!("Recording {rows}")).on_hover_text(path.display().to_string());
        }
    }

    fn header(&mut self, ui: &mut egui::Ui) {
        ui.horizontal_wrapped(|ui| {
            ui.heading(self.tab.title());
            ui.add_space(GAP);
            self.status_badges(ui);
        });
        ui.horizontal_wrapped(|ui| {
            let label = self
                .sources
                .iter()
                .find(|(t, _)| *t == self.target)
                .map_or_else(|| self.target.to_string(), |(_, l)| l.clone());
            ui.add_enabled_ui(!self.wanted, |ui| {
                egui::ComboBox::from_id_salt("source").width(300.0).selected_text(label).truncate().show_ui(ui, |ui| {
                    for (t, l) in &self.sources {
                        ui.selectable_value(&mut self.target, t.clone(), l);
                    }
                });
            });
            if ui.button("Rescan").clicked() {
                self.send(Request::Scan);
            }
            if self.wanted {
                if danger(ui, true, "Disconnect").clicked() {
                    self.wanted = false;
                    self.send(Request::Disconnect);
                }
            } else if primary(ui, true, "Connect").clicked() {
                self.wanted = true;
                self.history.clear();
                self.send(Request::Connect(self.target.clone()));
            }
        });
        if let Some(p) = self.problem.clone()
            && notice(ui, Tone::Danger, &p)
        {
            self.problem = None;
        }
    }

    fn navigation(&mut self, ui: &mut egui::Ui) {
        ui.label(RichText::new("UB SEDS").size(TEXT_XS).color(colour(MUTED)));
        ui.label(RichText::new("Thermocouple").size(TEXT_LG).strong());
        ui.add_space(GROUP_GAP);
        for (group, tabs) in [("Measure", &TABS[..2]), ("Board", &TABS[2..])] {
            section_label(ui, group);
            for tab in tabs {
                if nav_item(ui, *tab == self.tab, tab.title(), |p, r, s| tab.icon(p, r, s)).clicked() {
                    self.tab = *tab;
                }
            }
            ui.add_space(GROUP_GAP);
        }
        if let Some(s) = &self.status {
            ui.with_layout(egui::Layout::bottom_up(egui::Align::Min), |ui| {
                let trial = if s.flags & FLAG_CONFIRMED == 0 { ", on trial" } else { "" };
                muted(ui, format!("Firmware {}, slot {}{trial}", version_text(s.app_version), s.slot_name()));
            });
        }
    }

    fn window(&self) -> impl Iterator<Item = &(f64, Sample)> + Clone {
        let newest = self.history.back().map_or(0.0, |(t, _)| *t);
        let from = self.history.partition_point(|(t, _)| *t < newest - self.window_s);
        self.history.range(from..)
    }

    /// "min … • max …" over what the chart shows, as the ground station does.
    fn min_max(&self, pick: fn(&Sample) -> f32, digits: usize) -> String {
        let values = self.window().map(|(_, s)| pick(s)).filter(|v| v.is_finite());
        let (lo, hi) = values.fold((f32::INFINITY, f32::NEG_INFINITY), |(a, b), v| (a.min(v), b.max(v)));
        if lo > hi { "no readings".into() } else { format!("min {lo:.digits$} • max {hi:.digits$}") }
    }

    fn live(&mut self, ui: &mut egui::Ui) {
        let value = |v: f32, digits: usize, unit: &str| {
            if v.is_finite() { format!("{v:.digits$} {unit}") } else { "—".into() }
        };
        card(ui, |ui| {
            let Some(s) = &self.sample else {
                muted(ui, "Temperature");
                ui.label(RichText::new("—").size(TEXT_HERO));
                muted(ui, "Connect over USB, or with an ST-Link on J5 if USB does not work.");
                return;
            };
            muted(ui, format!("Temperature, {}", s.sensor_text()));
            ui.label(RichText::new(value(s.temp_c, 2, "°C")).size(TEXT_HERO).strong());
            muted(ui, self.min_max(|s| s.temp_c, 2));
            if s.faults != 0 {
                let tone = if s.temp_c.is_finite() { Tone::Warn } else { Tone::Danger };
                note(ui, tone, &fault_text(s.faults));
            }
        });
        if let Some(s) = self.sample {
            let supply = ("3V3A supply", value(s.avdd, 3, "V"), self.min_max(|s| s.avdd, 3));
            let die = ("ADC temperature", value(s.adc_die_c, 1, "°C"), self.min_max(|s| s.adc_die_c, 1));
            let ohms = |label| (label, value(s.ohms, 2, "Ω"), self.min_max(|s| s.ohms, 2));
            if s.sensor == 0 {
                let cj = ("Cold junction", value(s.cj_c, 2, "°C"), name(&CJ_SHOWN, s.cj_source).into());
                let uv = ("Voltage", value(s.microvolts, 1, "µV"), self.min_max(|s| s.microvolts, 1));
                tiles(ui, &[uv, cj, ohms("Loop resistance"), die, supply]);
            } else {
                tiles(ui, &[ohms("Resistance"), die, supply]);
            }
        }
        card(ui, |ui| self.chart(ui));
    }

    fn chart(&mut self, ui: &mut egui::Ui) {
        ui.horizontal_wrapped(|ui| {
            for (p, l) in [
                (Plotted::Temperature, "Temperature"),
                (Plotted::Microvolts, "Voltage"),
                (Plotted::Ohms, "Resistance"),
                (Plotted::ColdJunction, "Cold junction"),
            ] {
                chip(ui, &mut self.plotted, p, l);
            }
        });
        ui.horizontal_wrapped(|ui| {
            for (seconds, l) in [(30.0, "30 s"), (60.0, "1 min"), (300.0, "5 min"), (1800.0, "30 min"), (7200.0, "2 h")] {
                chip(ui, &mut self.window_s, seconds, l);
            }
            ui.separator();
            if ui.button("Clear").clicked() {
                self.history.clear();
            }
            if self.recording.is_some() {
                if danger(ui, true, "Stop recording").clicked() {
                    self.send(Request::Record(None));
                }
            } else if ui.button("Record CSV…").clicked()
                && let Some(path) = rfd::FileDialog::new().set_file_name("thermocouple.csv").save_file()
            {
                self.send(Request::Record(Some(path)));
            }
        });
        let (pick, unit): (fn(&Sample) -> f32, _) = match self.plotted {
            Plotted::Temperature => (|s| s.temp_c, "°C"),
            Plotted::Microvolts => (|s| s.microvolts, "µV"),
            Plotted::Ohms => (|s| s.ohms, "Ω"),
            Plotted::ColdJunction => (|s| s.cj_c, "°C"),
        };
        let newest = self.history.back().map_or(0.0, |(t, _)| *t);
        let step = (self.window().count() / 4000).max(1);
        // Seconds before now; NaN leaves a gap where the sensor was open.
        let points: PlotPoints = self.window().step_by(step).map(|(t, s)| [t - newest, pick(s) as f64]).collect();
        // The plot takes its grid and axis colours from the text colour.
        ui.visuals_mut().override_text_color = Some(colour(MUTED));
        Plot::new("live")
            .grid_spacing(egui::Rangef::new(40.0, 400.0))
            .height((ui.available_height() - 2.0 * PADDING).max(220.0))
            .include_x(-self.window_s)
            .include_x(0.0)
            .x_axis_label("seconds before now")
            .y_axis_label(unit)
            .allow_scroll(false)
            .show(ui, |p| p.line(Line::new("value", points).color(colour(CURVE)).width(2.0_f32)));
    }

    fn settings(&mut self, ui: &mut egui::Ui) {
        let Some(board) = self.board_config else {
            return card(ui, |ui| muted(ui, "Connect to the board to see its settings."));
        };
        let combo = |ui: &mut egui::Ui, id: &str, list: &[&str], v: &mut u8| {
            egui::ComboBox::from_id_salt(id)
                .width(CONTROL_WIDTH)
                .selected_text(list.get(*v as usize).copied().unwrap_or("?"))
                .show_ui(ui, |ui| {
                    for (i, n) in list.iter().enumerate() {
                        ui.selectable_value(v, i as u8, *n);
                    }
                });
        };
        let field = |ui: &mut egui::Ui, e: &mut Config, i: usize, label: &str| {
            let d = &FLOATS[i];
            form_row(ui, label, d.help, |ui| {
                let suffix = if d.unit.is_empty() { String::new() } else { format!(" {}", shown_unit(d.unit)) };
                let drag = egui::DragValue::new(&mut e.f[i])
                    .range(d.min..=d.max)
                    .speed(((d.max - d.min) / 2000.0) as f64)
                    .max_decimals(10)
                    .suffix(suffix);
                ui.add_sized([CONTROL_WIDTH, BUTTON_MIN_HEIGHT], drag);
            });
        };
        let e = &mut self.edit;
        let sensor = e.sensor;
        card(ui, |ui| {
            title(ui, "Sensor");
            form_row(ui, "Connected to J2", "", |ui| combo(ui, "sensor", &SENSORS_SHOWN, &mut e.sensor));
            match sensor {
                0 => {
                    form_row(ui, "Type", "", |ui| combo(ui, "type", &TC_TYPES, &mut e.tc_type));
                    form_row(
                        ui,
                        "Cold junction",
                        "The board RTD is R6. It needs the rework in docs/hardware-notes.md",
                        |ui| combo(ui, "cj", &CJ_SHOWN, &mut e.cj_source),
                    );
                    if e.cj_source == 2 {
                        field(ui, e, F_CJ_FIXED, "Fixed temperature");
                    }
                    field(ui, e, 7, "Cold-junction offset");
                    field(ui, e, 9, "Voltage offset");
                }
                1 => field(ui, e, F_RTD_R0, "Resistance at 0 °C"),
                _ => {
                    field(ui, e, F_SH_A, "Steinhart-Hart A");
                    if e.f[F_SH_A] == 0.0 {
                        field(ui, e, F_NTC_R0, "Resistance R0");
                        field(ui, e, 3, "R0 is at");
                        field(ui, e, 2, "Beta");
                    } else {
                        field(ui, e, 5, "Steinhart-Hart B");
                        field(ui, e, 6, "Steinhart-Hart C");
                    }
                }
            }
            if sensor != 0 {
                field(ui, e, 10, "Excitation current trim");
            }
            field(ui, e, 11, "Offset on the result");
        });
        card(ui, |ui| {
            title(ui, "Readings");
            let size = [CONTROL_WIDTH, BUTTON_MIN_HEIGHT];
            form_row(ui, "Average", "number of readings, 1 to 64", |ui| {
                ui.add_sized(size, egui::DragValue::new(&mut e.average).range(1..=64));
            });
            form_row(ui, "Report every", "0: every reading; otherwise 50 to 10000 ms", |ui| {
                ui.add_sized(size, egui::DragValue::new(&mut e.report_ms).range(0..=10000).suffix(" ms"));
            });
            form_row(ui, "ADC inputs", "The spare pair helps when a solder joint at the ADC is bad", |ui| {
                combo(ui, "inputs", &["Normal (AIN5, AIN7)", "Spare (AIN4, AIN6)"], &mut e.backup_inputs)
            });
        });
        let edit = self.edit;
        let changed = edit != board;
        let valid = edit.validate();
        ui.horizontal_wrapped(|ui| {
            if primary(ui, changed && valid.is_ok(), "Save to the board").clicked() {
                self.send(Request::SetConfig(edit));
            }
            if ui.add_enabled(changed, egui::Button::new("Undo changes")).clicked() {
                self.edit = board;
            }
            if ui.button("Defaults").on_hover_text("Fills in the defaults; save to use them").clicked() {
                self.edit = Config::default();
            }
            if ui.button("Export…").clicked()
                && let Some(p) = rfd::FileDialog::new().set_file_name("thermocouple-settings.json").save_file()
                && let Err(e) = std::fs::write(&p, edit.to_json())
            {
                self.problem = Some(e.to_string());
            }
            if ui.button("Import…").clicked()
                && let Some(p) = rfd::FileDialog::new().add_filter("settings", &["json"]).pick_file()
            {
                let mut c = edit;
                match std::fs::read_to_string(p).map_err(Into::into).and_then(|t| c.merge_json(&t)) {
                    Ok(()) => self.edit = c,
                    Err(e) => self.problem = Some(format!("{e:#}")),
                }
            }
        });
        match &valid {
            Err(e) => note(ui, Tone::Danger, &e.to_string()),
            Ok(()) if !changed => muted(ui, "The board uses these settings."),
            Ok(()) => muted(ui, "Not saved yet."),
        }
        card(ui, |ui| {
            title(ui, "Calibration");
            if board.sensor == 0 {
                muted(ui, "Short the two terminals with a wire. The voltage measured then becomes the offset.");
                if ui.button("Zero the voltage").clicked() {
                    self.send(Request::Command(Command::ZeroThermocouple));
                }
            } else {
                muted(ui, "Connect a resistor of exactly known value in place of the sensor.");
                ui.horizontal_wrapped(|ui| {
                    let drag = egui::DragValue::new(&mut self.trim_ohms).range(1.0..=1.0e6).speed(0.1).suffix(" Ω");
                    ui.add_sized([120.0, BUTTON_MIN_HEIGHT], drag);
                    if ui.button("Trim the current to this resistor").clicked() {
                        self.send(Request::Command(Command::TrimCurrent(self.trim_ohms)));
                    }
                });
            }
        });
    }

    fn system(&mut self, ui: &mut egui::Ui) {
        ui.horizontal_wrapped(|ui| {
            let on = self.connected.is_some();
            if ui
                .button("Read the chip over SWD")
                .on_hover_text("Needs an ST-Link on J5, but no working firmware")
                .clicked()
            {
                self.send(Request::ChipReport(None));
            }
            if ui.add_enabled(on, egui::Button::new("Refresh")).clicked() {
                self.send(Request::Refresh);
            }
            if danger(ui, on, "Reboot").clicked() {
                self.send(Request::Command(Command::Reboot));
            }
        });
        if let Some(s) = &self.status {
            tiles(
                ui,
                &[
                    ("Application", version_text(s.app_version), format!("slot {}", s.slot_name())),
                    ("Uptime", format!("{} s", s.uptime_ms / 1000), format!("reset: {}", reset_text(s.reset_flags))),
                    ("3V3 supply", format!("{:.3} V", s.vdd), "at the MCU".into()),
                    ("MCU temperature", format!("{:.1} °C", s.mcu_temp_c), format!("{} MHz", s.sysclk_hz / 1_000_000)),
                    ("ADC", s.adc_error_text().into(), format!("{} CRC errors", s.adc_crc_errors)),
                ],
            );
            if s.flags & FLAG_HSE_OK == 0 {
                note(ui, Tone::Warn, "The crystal Y2 does not run; the board uses its internal oscillator.");
            }
            if let Some(text) = s.thermal_warning() {
                note(ui, Tone::Warn, &text);
            }
            card(ui, |ui| {
                title(ui, "Details");
                ui.spacing_mut().interact_size.y = 24.0;
                let rows = [
                    ("Bootloader", format!("v{}, {}, boot attempt {}", s.bootloader_version, s.bootloader_copy_text(), s.boot_attempts)),
                    ("ADC", format!("ID 0x{:02X}, {} frames, {} starts", s.adc_id, s.adc_frames, s.adc_inits)),
                    ("State", s.flag_names()),
                    ("UID", format!("{:08X}{:08X}{:08X}", s.uid[2], s.uid[1], s.uid[0])),
                ];
                for (k, v) in rows {
                    form_row(ui, k, "", |ui| {
                        ui.add(egui::Label::new(v).wrap());
                    });
                }
            });
        } else {
            card(ui, |ui| {
                muted(ui, "No status from the firmware. Reading the chip over SWD works even without any firmware.");
            });
        }
        if let Some(c) = self.crash.clone() {
            card(ui, |ui| {
                title(ui, "Crash record");
                code(ui, &c.text());
                if ui.button("Clear crash record").clicked() {
                    self.send(Request::Command(Command::ClearCrash));
                }
            });
        }
        if !self.report.is_empty() {
            card(ui, |ui| {
                title(ui, "Chip report");
                code(ui, &self.report);
            });
        }
        if let Some(r) = &self.regs {
            card(ui, |ui| {
                title(ui, "ADC registers");
                let cells: Vec<String> =
                    ADC_REGS.iter().zip(r).enumerate().map(|(i, (n, v))| format!("{i:02X} {n:<17}{v:02X}")).collect();
                let columns = ((ui.available_width() / 220.0) as usize).clamp(1, 4);
                let height = cells.len().div_ceil(columns);
                ui.columns(columns, |cols| {
                    for (c, part) in cells.chunks(height).enumerate() {
                        code(&mut cols[c], &part.join("\n"));
                    }
                });
            });
        }
    }

    fn update_tab(&mut self, ui: &mut egui::Ui) {
        if let Some(s) = &self.status {
            let state = if s.flags & FLAG_CONFIRMED != 0 { "confirmed" } else { "on trial" };
            let accepts = if s.flags & FLAG_SIGNING != 0 { "signed" } else { "any" };
            let slot = |i: usize| match s.slot_version[i] {
                NO_VERSION => ("–".to_string(), "free".to_string()),
                v if s.slot as usize == i => (version_text(v), "running".into()),
                v => (version_text(v), "the one before".into()),
            };
            let ((a, a_note), (b, b_note)) = (slot(0), slot(1));
            tiles(
                ui,
                &[
                    ("Running now", version_text(s.app_version), format!("slot {}, {state}", s.slot_name())),
                    ("Slot A", a, a_note),
                    ("Slot B", b, b_note),
                    ("Bootloader", format!("v{}", s.bootloader_version), format!("accepts {accepts} firmware")),
                ],
            );
        }
        card(ui, |ui| self.install_controls(ui));
        if !self.ota.log.is_empty() {
            card(ui, |ui| {
                title(ui, "Log");
                egui::ScrollArea::vertical().id_salt("update log").stick_to_bottom(true).auto_shrink([false, true]).max_height(320.0).show(
                    ui,
                    |ui| {
                        ui.spacing_mut().item_spacing.y = 4.0;
                        for l in &self.ota.log {
                            code(ui, l);
                        }
                    },
                );
            });
        }
    }

    fn install_controls(&mut self, ui: &mut egui::Ui) {
        let ota = &mut self.ota;
        title(ui, "Install firmware");
        if ota.kind != UpdateKind::Bootloader {
            muted(ui, "The new firmware starts on trial. If it does not confirm itself, the board returns to the present one.");
        }
        let mut load = false;
        ui.horizontal_wrapped(|ui| {
            let r = text_field(ui, !ota.running, &mut ota.path, 2.0 * CONTROL_WIDTH, ".seds, .launchcore.img or .lcbundle");
            load |= r.lost_focus() && ui.input(|i| i.key_pressed(egui::Key::Enter));
            if ui.add_enabled(!ota.running, egui::Button::new("Choose…")).clicked()
                && let Some(p) = rfd::FileDialog::new()
                    .add_filter("firmware", &["seds", "img", "lcbundle"])
                    .add_filter("all", &["*"])
                    .pick_file()
            {
                ota.path = p.display().to_string();
                load = true;
            }
            let named = !ota.running && !ota.path.trim().is_empty();
            load |= ui
                .add_enabled(named, egui::Button::new("Read file"))
                .on_hover_text("Read the file again after a new build")
                .clicked();
        });
        if load {
            ota.load();
        }
        match &ota.loaded {
            Ok(m) if !m.is_empty() => muted(ui, sentence(m)),
            Err(e) => note(ui, Tone::Danger, e),
            _ => {}
        }
        let installed = self.status.as_ref().map(|s| s.bootloader_version);
        if let (Some(file), Some(v), true) = (&ota.file, installed, ota.auto && !ota.running) {
            ota.kind = file.kind_for(v);
        }
        form_row(ui, "Install", "", |ui| {
            ui.horizontal_wrapped(|ui| {
                for (kind, text) in [
                    (UpdateKind::Application, "Firmware"),
                    (UpdateKind::Bootloader, "Bootloader"),
                    (UpdateKind::Combined, "Both"),
                ] {
                    let can = ota.offers(kind) && !ota.running;
                    let before = ota.kind;
                    ui.add_enabled_ui(can, |ui| chip(ui, &mut ota.kind, kind, text));
                    ota.auto &= ota.kind == before;
                }
            });
        });
        let obstacle = if ota.running { None } else { self.status.as_ref().and_then(|s| ota.obstacle(s)) };
        if let Some(o) = &obstacle {
            // After a successful update it is simply the result.
            if ota.result.is_none() {
                note(ui, Tone::Warn, o);
            }
        } else if ota.kind != UpdateKind::Application {
            note(
                ui,
                Tone::Info,
                "The new bootloader goes into the copy that does not run and starts once on trial. The board keeps it when the firmware confirms itself, and goes back to the old one otherwise.",
            );
        }
        if ota.auto
            && !ota.running
            && ota.result.is_none()
            && ota.kind == UpdateKind::Application
            && let Some(why) = ota.file.as_ref().zip(installed).and_then(|(f, v)| f.bootloader_skipped(v))
        {
            muted(ui, format!("Firmware only: {why}."));
        }
        ui.horizontal_wrapped(|ui| {
            let ready = !ota.running && self.connected.is_some() && ota.offers(ota.kind) && obstacle.is_none();
            if primary(ui, ready, "Update the board").clicked()
                && let Some(file) = ota.file.clone()
            {
                (ota.running, ota.sent, ota.result) = (true, false, None);
                (ota.progress, ota.started) = (Progress::default(), Instant::now());
                ota.log.clear();
                self.worker.tx.send(Request::Update(Box::new(file), ota.kind)).ok();
            }
            if ota.running && !ota.sent && danger(ui, true, "Cancel").clicked() {
                self.worker.cancel.store(true, Ordering::Relaxed);
            }
            if self.connected.is_none() && !ota.running {
                muted(ui, "Connect to the board first.");
            }
        });
        let p = ota.progress;
        if p.total > 0 {
            ui.add(egui::ProgressBar::new(p.done as f32 / p.total as f32).show_percentage().fill(colour(CURVE)));
            let kib = |n: usize| n as f32 / 1024.0;
            muted(ui, format!("{:.1} of {:.1} KiB, {:.1} KiB/s, {} retries", kib(p.done), kib(p.total), ota.rate, p.retries));
        }
        match &ota.result {
            Some(Ok(t)) => note(ui, Tone::Ok, t),
            Some(Err(t)) => note(ui, Tone::Danger, t),
            None if ota.sent => muted(ui, "The board restarts and tries it. This takes about 10 s."),
            None => {}
        }
    }

    fn console(&mut self, ui: &mut egui::Ui) {
        ui.horizontal_wrapped(|ui| {
            if ui.button("Clear").clicked() {
                self.log.clear();
            }
            if ui.button("Copy").clicked() {
                ui.ctx().copy_text(self.log.iter().map(|(_, l)| l.as_str()).collect::<Vec<_>>().join("\n"));
            }
            let swd = self.connected.as_ref().is_some_and(|n| n.starts_with("SWD"));
            if ui
                .add_enabled(swd, egui::Button::new("Run hardware test again"))
                .on_hover_text("With the hardware test firmware (./build.py hwtest), over SWD")
                .on_disabled_hover_text("Needs the hardware test firmware and a connection over SWD")
                .clicked()
            {
                self.send(Request::Key(b'r'));
            }
        });
        card(ui, |ui| {
            let height = ui.text_style_height(&egui::TextStyle::Monospace);
            ui.spacing_mut().item_spacing.y = 4.0;
            egui::ScrollArea::both()
                .stick_to_bottom(true)
                .auto_shrink([false, false])
                .max_height((ui.available_height() - 2.0 * PADDING).max(120.0))
                .show_rows(ui, height, self.log.len(), |ui, rows| {
                    for (tone, line) in self.log.range(rows) {
                        let t = RichText::new(line).monospace().color(tone.text());
                        ui.add(egui::Label::new(t).extend());
                    }
                });
        });
    }

    fn layout(&mut self, ui: &mut egui::Ui) {
        let panel = |fill, margin: f32| egui::Frame::new().fill(colour(fill)).inner_margin(margin);
        if ui.ctx().content_rect().width() >= RAIL_FROM_WIDTH {
            egui::Panel::left("rail")
                .exact_size(RAIL_WIDTH)
                .resizable(false)
                .frame(panel(BAR, GROUP_GAP))
                .show(ui, |ui| self.navigation(ui));
        } else {
            egui::Panel::top("tabs").frame(panel(BAR, GAP)).show(ui, |ui| {
                egui::ScrollArea::horizontal().show(ui, |ui| {
                    ui.horizontal(|ui| {
                        for tab in TABS {
                            chip(ui, &mut self.tab, tab, tab.title());
                        }
                    });
                });
            });
        }
        egui::Panel::top("header")
            .show_separator_line(false)
            .frame(panel(PAGE, PADDING))
            .show(ui, |ui| self.header(ui));
        let mut page = panel(PAGE, PADDING);
        page.inner_margin.top = 0;
        egui::CentralPanel::default().frame(page).show(ui, |ui| {
            egui::ScrollArea::vertical().id_salt(self.tab.title()).auto_shrink([false, false]).show(ui, |ui| {
                ui.spacing_mut().item_spacing.y = GROUP_GAP;
                match self.tab {
                    Tab::Live => self.live(ui),
                    Tab::Settings => self.settings(ui),
                    Tab::System => self.system(ui),
                    Tab::Update => self.update_tab(ui),
                    Tab::Console => self.console(ui),
                }
            });
        });
    }
}

/// Pictures of every page, for looking at the design without a board.
struct Screenshots {
    folder: PathBuf,
    next: usize,
    ready_at: std::time::Instant,
    asked: bool,
    /// Where the screenshot callback leaves the picture for the next frame.
    picture: std::sync::Arc<std::sync::Mutex<Option<std::sync::Arc<egui::ColorImage>>>>,
}

impl Screenshots {
    fn new(folder: PathBuf) -> Self {
        // Long enough for the simulated board to draw a curve.
        let ready_at = std::time::Instant::now() + std::time::Duration::from_secs(8);
        Self { folder, next: 0, ready_at, asked: false, picture: Default::default() }
    }

    fn step(&mut self, ctx: &egui::Context, tab: &mut Tab) {
        ctx.request_repaint();
        let picture = self.picture.lock().ok().and_then(|mut p| p.take());
        if let Some(p) = picture {
            let path = self.folder.join(format!("{}.png", TABS[self.next].title().to_lowercase()));
            let [w, h] = p.resolution().map(|v| v as u32);
            if let Err(e) = image::save_buffer(&path, p.as_raw(), w, h, image::ExtendedColorType::Rgba8) {
                eprintln!("{}: {e}", path.display());
            }
            self.next += 1;
            self.asked = false;
            self.ready_at = std::time::Instant::now() + std::time::Duration::from_millis(300);
        }
        let Some(now) = TABS.get(self.next) else {
            return ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        };
        *tab = *now;
        if !self.asked && std::time::Instant::now() > self.ready_at {
            self.asked = true;
            let (slot, repaint) = (self.picture.clone(), ctx.clone());
            let done = egui::ScreenshotCallback::new(move |image| {
                if let Ok(mut p) = slot.lock() {
                    *p = Some(image);
                }
                repaint.request_repaint();
            });
            ctx.send_viewport_cmd(egui::ViewportCommand::Screenshot(done));
        }
    }
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _: &mut eframe::Frame) {
        let ctx = &ui.ctx().clone();
        self.receive();
        if let Some(mut s) = self.screenshots.take() {
            s.step(ctx, &mut self.tab);
            self.screenshots = Some(s);
        }
        self.layout(ui);
        if self.wanted {
            ctx.request_repaint_after(std::time::Duration::from_millis(200));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{Duration, Instant};

    /// Every tab draws, empty and with data from the simulated board.
    #[test]
    fn all_tabs_draw() {
        let mut app = App::new(Worker::start(|| {}), Some(Target::Sim));
        let ctx = egui::Context::default();
        set_look(&ctx);
        let draw = |app: &mut App| {
            for width in [420.0, 1180.0] {
                for tab in TABS {
                    app.tab = tab;
                    let screen_rect = Some(egui::Rect::from_min_size(egui::Pos2::ZERO, vec2(width, 700.0)));
                    ctx.run_ui(egui::RawInput { screen_rect, ..Default::default() }, |ui| app.layout(ui)).textures_delta.clear();
                }
            }
        };
        draw(&mut app);
        let end = Instant::now() + Duration::from_secs(10);
        while (app.sample.is_none() || app.regs.is_none() || app.log.len() < 2) && Instant::now() < end {
            app.receive();
            std::thread::sleep(Duration::from_millis(5));
        }
        assert!(app.sample.is_some() && app.regs.is_some() && app.status.is_some());
        for sensor in 0..3 {
            app.edit.sensor = sensor;
            app.edit.f[F_SH_A] = sensor as f32 * 0.001;
            draw(&mut app);
        }
    }

    #[test]
    fn update_page_installs_both() {
        use crate::image::{Bootloader, Image, tests::bundle, tests::image};
        let mut app = App::new(Worker::start(|| {}), Some(Target::Sim));
        let until = |app: &mut App, done: &dyn Fn(&App) -> bool| {
            let end = Instant::now() + Duration::from_secs(10);
            while !done(app) {
                assert!(Instant::now() < end, "{:?}", app.log);
                app.receive();
                std::thread::sleep(Duration::from_millis(5));
            }
        };
        until(&mut app, &|a| a.status.is_some());
        let images = [crate::swd::SLOT_A_BASE, crate::swd::SLOT_B_BASE];
        let file = |bootloader| Update {
            images: images.map(|b| Image::parse(image(b, [2, 0, 0], 5000)).unwrap()).to_vec(),
            bootloader: Some(Bootloader::parse(bundle(bootloader, 3000)).unwrap()),
        };
        app.ota.kind = UpdateKind::Combined;
        app.ota.file = Some(file(3));
        assert!(app.ota.obstacle(app.status.as_ref().unwrap()).unwrap().contains("already installed"));
        app.ota.file = Some(file(4));
        assert_eq!(app.ota.obstacle(app.status.as_ref().unwrap()), None);

        app.ota.running = true;
        app.send(Request::Update(Box::new(file(4)), UpdateKind::Combined));
        until(&mut app, &|a| a.ota.result.is_some());
        assert_eq!(app.ota.result, Some(Ok("Installed and confirmed.".into())));
        assert!(!app.ota.running && app.ota.progress.done == app.ota.progress.total);
        let s = app.status.clone().unwrap();
        assert_eq!((s.slot, s.bootloader_version, s.slot_version), (1, 4, [1 << 24, 2 << 24]));
    }
}
