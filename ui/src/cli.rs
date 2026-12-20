//! Command line. Without a command the window opens.
use crate::client::{Client, Event, check_update};
use crate::image::{Update, UpdateKind};
use crate::link::{Target, open};
use crate::proto::*;
use crate::record::Recorder;
use crate::swd::SwdLink;
use anyhow::{Context, Result, bail, ensure};
use clap::{Parser, Subcommand};
use std::io::Write;
use std::path::PathBuf;
use std::process::ExitCode;
use std::time::{Duration, Instant};

#[derive(Parser)]
#[command(name = "tc-ui", version, about = "Thermocouple Prototype host UI and CLI, over USB or ST-Link (SWD)")]
struct Args {
    /// auto, usb, usb:<port>, swd, swd:<probe serial> or sim (simulated board)
    #[arg(short, long, global = true)]
    target: Option<Target>,
    #[command(subcommand)]
    command: Option<Cmd>,
}

#[derive(Subcommand)]
enum Cmd {
    /// Open the window (default)
    Gui {
        /// Save a picture of every page in this folder, then close
        #[arg(long, hide = true)]
        screenshots: Option<PathBuf>,
        /// Window size for the pictures
        #[arg(long, hide = true, num_args = 2, default_values_t = [1180.0, 780.0])]
        size: Vec<f32>,
        /// Update file to have ready on the Update page
        #[arg(long)]
        file: Option<PathBuf>,
    },
    /// List USB ports and debug probes
    Ports,
    /// Show firmware, supply and ADC status
    Status,
    /// Print readings as they arrive
    Monitor {
        /// Stop after this many readings
        #[arg(short = 'n', long)]
        count: Option<u64>,
        /// Also write them to a new CSV file
        #[arg(long)]
        csv: Option<PathBuf>,
    },
    /// Show or change settings
    Config {
        #[command(subcommand)]
        action: ConfigCmd,
    },
    /// With the terminals shorted: make the present voltage the offset
    ZeroTc,
    /// With a known resistor connected: trim the excitation current
    TrimCurrent { ohms: f32 },
    /// Install a .seds package and wait until the board confirms it. The board gets what
    /// it needs: the firmware, and the bootloader when the package has a newer one
    Ota {
        file: PathBuf,
        /// Only the firmware
        #[arg(long)]
        application: bool,
        /// Only the bootloader. It goes into the copy that does not run and starts once
        /// on trial; the board keeps it when the firmware confirms itself
        #[arg(long, conflicts_with = "application")]
        bootloader: bool,
        /// Both, with one restart: what happens anyway when both are needed
        #[arg(long, conflicts_with_all = ["application", "bootloader"])]
        combined: bool,
    },
    /// Print the board's log text
    Log {
        /// Keep printing
        #[arg(short, long)]
        follow: bool,
    },
    /// Follow the hardware test over SWD. Exit code: 0 pass, 1 fail, 3 incomplete
    Hwtest {
        /// Run it again first
        #[arg(long)]
        rerun: bool,
        #[arg(long, default_value_t = 60)]
        timeout_s: u64,
    },
    /// Read chip, flash, crash and log data straight from memory (SWD; needs no working firmware)
    Info,
    /// Show the ADC's registers
    Regs,
    /// Show the last crash
    Crash {
        #[arg(long)]
        clear: bool,
    },
    Reboot,
}

#[derive(Subcommand)]
enum ConfigCmd {
    Show,
    /// key=value ...
    Set { pairs: Vec<String> },
    Defaults,
    Export { file: PathBuf },
    Import { file: PathBuf },
}

pub fn main() -> ExitCode {
    match run(Args::parse()) {
        Ok(code) => ExitCode::from(code),
        Err(e) => {
            eprintln!("error: {e:#}");
            ExitCode::FAILURE
        }
    }
}

fn say(line: impl std::fmt::Display) -> Result<()> {
    // A closed pipe (| head) ends the program quietly.
    if writeln!(std::io::stdout(), "{line}").is_err() {
        std::process::exit(0);
    }
    Ok(())
}

fn print_text(text: &str) {
    if write!(std::io::stdout(), "{text}").and_then(|_| std::io::stdout().flush()).is_err() {
        std::process::exit(0);
    }
}

fn show_config(c: &Config) -> Result<()> {
    for (k, v) in c.pairs() {
        let d = FLOATS.iter().find(|d| d.key == k);
        say(format!("{k:<14} {v:<12} {}", d.map_or(String::new(), |d| format!("{} ({})", d.unit, d.help))))?;
    }
    Ok(())
}

fn run(args: Args) -> Result<u8> {
    let target = args.target;
    let swd_only = |t: &Option<Target>| -> Result<SwdLink> {
        match t {
            None | Some(Target::Auto) => SwdLink::open(None),
            Some(Target::Swd(p)) => SwdLink::open(p.as_deref()),
            Some(t) => bail!("this needs the SWD pins (an ST-Link on J5), not {t}"),
        }
    };
    let connect = |t: &Option<Target>| -> Result<Client> {
        let link = open(t.as_ref().unwrap_or(&Target::Auto))?;
        eprintln!("{}", link.name());
        Ok(Client::new(link))
    };
    match args.command.unwrap_or(Cmd::Gui { screenshots: None, size: vec![1180.0, 780.0], file: None }) {
        Cmd::Gui { screenshots, size, file } => crate::gui::run(target, [size[0], size[1]], screenshots, file)?,
        Cmd::Ports => {
            for p in crate::usb::list() {
                say(format!("usb:{:<28} {}{}", p.name, p.description, if p.is_board { "  <- board" } else { "" }))?;
            }
            for p in crate::swd::list() {
                say(format!("swd:{:<28} {}", p.selector, p.name))?;
            }
        }
        Cmd::Status => {
            let mut c = connect(&target)?;
            let s = c.status()?;
            say(format!("application   {} in slot {}", version_text(s.app_version), s.slot_name()))?;
            say(format!("bootloader    v{}, {}, boot attempt {}", s.bootloader_version, s.bootloader_copy_text(), s.boot_attempts))?;
            say(format!("uptime        {:.1} s, last reset: {}", s.uptime_ms as f64 / 1000.0, reset_text(s.reset_flags)))?;
            say(format!("MCU           {:.1} degC, {:.3} V, {} MHz", s.mcu_temp_c, s.vdd, s.sysclk_hz / 1_000_000))?;
            if let Some(w) = s.thermal_warning() {
                say(format!("warning       {w}"))?;
            }
            say(format!("ADC           {}, {} frames, {} CRC errors, {} starts", s.adc_error_text(), s.adc_frames, s.adc_crc_errors, s.adc_inits))?;
            say(format!("state         {}", s.flag_names()))?;
            say(format!("reading       {}", c.sample()?.line().trim_start()))?;
        }
        Cmd::Monitor { count, csv } => {
            let mut c = connect(&target)?;
            let mut recorder = csv.map(|p| Recorder::create(&p)).transpose()?;
            let mut n = 0;
            while count.is_none_or(|max| n < max) {
                for e in c.poll()? {
                    match e {
                        Event::Sample(s) if count.is_none_or(|max| n < max) => {
                            n += 1;
                            if let Some(r) = &mut recorder {
                                r.add(&s)?;
                            }
                            say(s.line())?;
                        }
                        Event::Log(t) => eprint!("{t}"),
                        _ => {}
                    }
                }
            }
        }
        Cmd::Config { action } => {
            let mut c = connect(&target)?;
            let mut cfg = c.config()?;
            match action {
                ConfigCmd::Show => {}
                ConfigCmd::Set { pairs } => {
                    ensure!(!pairs.is_empty(), "give settings as key=value; see 'config show'");
                    for p in &pairs {
                        let (k, v) = p.split_once('=').with_context(|| format!("'{p}' is not key=value"))?;
                        cfg.set(k.trim(), v.trim())?;
                    }
                    c.set_config(&cfg)?;
                }
                ConfigCmd::Defaults => c.command(Command::Defaults)?,
                ConfigCmd::Export { file } => {
                    std::fs::write(&file, cfg.to_json()).with_context(|| format!("writing {}", file.display()))?;
                    return Ok(0);
                }
                ConfigCmd::Import { file } => {
                    let text = std::fs::read_to_string(&file).with_context(|| format!("reading {}", file.display()))?;
                    cfg.merge_json(&text)?;
                    c.set_config(&cfg)?;
                }
            }
            show_config(&c.config()?)?;
        }
        Cmd::ZeroTc => {
            let mut c = connect(&target)?;
            c.command(Command::ZeroThermocouple)?;
            say(format!("offset is now {} uV", c.config()?.f[9]))?;
        }
        Cmd::TrimCurrent { ohms } => {
            let mut c = connect(&target)?;
            c.command(Command::TrimCurrent(ohms))?;
            say(format!("current trim is now {}", c.config()?.f[10]))?;
        }
        Cmd::Ota { file, application, bootloader, combined } => {
            let update = Update::load(&file)?;
            let target = target.unwrap_or(Target::Auto);
            let mut c = connect(&Some(target.clone()))?;
            eprintln!("{}", update.describe());
            ensure!(!combined || update.offers(UpdateKind::Combined), "the file does not contain both");
            let installed = c.status()?.bootloader_version;
            let kind = match (application, bootloader) {
                (true, _) => UpdateKind::Application,
                (_, true) => UpdateKind::Bootloader,
                _ => update.kind_for(installed),
            };
            if kind != UpdateKind::Application {
                eprintln!("The new bootloader starts once on trial; the board goes back to the old one unless the firmware confirms itself.");
            } else if !application && let Some(why) = update.bootloader_skipped(installed) {
                eprintln!("firmware only: {why}");
            }
            let mut shown = 101;
            let want = c.send_update(&update, kind, &mut |p| {
                let percent = p.done * 100 / p.total;
                if percent != shown {
                    shown = percent;
                    eprint!("\r{percent:3} %");
                }
                true
            })?;
            eprintln!("\nrestarting");
            if target == Target::Sim {
                // A new connection would be a new simulated board.
                check_update(want, &c.status()?).context("the simulated board did not restart")??;
            } else {
                drop(c);
                wait_for_update(&target, want)?;
            }
            say("installed and confirmed")?;
        }
        Cmd::Log { follow } => {
            if !follow && !matches!(target, Some(Target::Usb(_) | Target::Sim)) {
                print_text(&swd_only(&target)?.rings.peek_log()?);
                return Ok(0);
            }
            let mut c = connect(&target)?;
            let start = Instant::now();
            while follow || start.elapsed() < Duration::from_secs(3) {
                for e in c.poll()? {
                    if let Event::Log(t) = e {
                        print_text(&t);
                    }
                }
            }
        }
        Cmd::Hwtest { rerun, timeout_s } => {
            let mut swd = swd_only(&target)?;
            if rerun {
                swd.send_key(b'r')?;
            }
            return follow_hwtest(&mut || crate::link::Transport::read_log(&mut swd), Duration::from_secs(timeout_s));
        }
        Cmd::Info => print_text(&swd_only(&target)?.report()?),
        Cmd::Regs => {
            for (i, (n, v)) in ADC_REGS.iter().zip(connect(&target)?.regs()?).enumerate() {
                say(format!("{i:02X}  {n:<18} {v:02X}"))?;
            }
        }
        Cmd::Crash { clear } => {
            let mut c = connect(&target)?;
            say(c.crash()?.map_or("no crash recorded".into(), |c| c.text()))?;
            if clear {
                c.command(Command::ClearCrash)?;
            }
        }
        Cmd::Reboot => connect(&target)?.command(Command::Reboot)?,
    }
    Ok(0)
}

fn wait_for_update(target: &Target, want: crate::client::Expected) -> Result<()> {
    let deadline = Instant::now() + Duration::from_secs(45);
    // USB disappears during the restart.
    while Instant::now() < deadline {
        std::thread::sleep(Duration::from_millis(500));
        let Ok(link) = open(target) else { continue };
        let mut c = Client::new(link);
        while Instant::now() < deadline {
            let Ok(s) = c.status() else { break };
            if let Some(result) = check_update(want, &s) {
                return result;
            }
            std::thread::sleep(Duration::from_millis(400));
        }
    }
    bail!("the board did not report back; try 'tc-ui info' with an ST-Link")
}

fn follow_hwtest(read: &mut dyn FnMut() -> Result<String>, timeout: Duration) -> Result<u8> {
    let start = Instant::now();
    let mut line = String::new();
    while start.elapsed() < timeout {
        let text = read()?;
        print_text(&text);
        for ch in text.chars() {
            if ch != '\n' {
                line.push(ch);
                continue;
            }
            if let Some(code) = hwtest_result(&line) {
                return Ok(code);
            }
            line.clear();
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    bail!("no result from the hardware test; flash it with ./build.py hwtest")
}

fn hwtest_result(line: &str) -> Option<u8> {
    let verdict = line.trim().strip_prefix("HWTEST RESULT: ")?;
    Some(match verdict.split(' ').next() {
        Some("PASS") => 0,
        Some("FAIL") => 1,
        Some("INCOMPLETE") => 3,
        _ => return None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn arguments_are_consistent() {
        use clap::CommandFactory;
        Args::command().debug_assert();
    }

    #[test]
    fn hwtest_verdict_over_split_text() {
        let mut parts = ["[adc] PASS\r\nHWTEST RES", "ULT: INCOMPLETE (8 passed, 0 failed, 1 skipped)\r\n"].into_iter();
        let code = follow_hwtest(&mut || Ok(parts.next().unwrap_or("").into()), Duration::from_secs(1)).unwrap();
        assert_eq!(code, 3);
        assert!(follow_hwtest(&mut || Ok(String::new()), Duration::from_millis(20)).is_err());
    }
}
