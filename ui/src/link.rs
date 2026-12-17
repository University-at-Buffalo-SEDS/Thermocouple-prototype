//! What a connection to the board looks like, whichever wires it uses.
use anyhow::Result;

pub trait Transport {
    /// Protocol bytes that arrived; empty when there are none.
    fn read(&mut self) -> Result<Vec<u8>>;
    fn write(&mut self, data: &[u8]) -> Result<()>;
    /// Log text that does not travel in the byte stream (SWD).
    fn read_log(&mut self) -> Result<String> {
        Ok(String::new())
    }
    fn name(&self) -> String;
    /// The SWD connection, for what only a debug probe can do.
    fn as_swd(&mut self) -> Option<&mut crate::swd::SwdLink> {
        None
    }
}

/// Where to connect. Text form: `usb`, `usb:<port>`, `swd`, `swd:<probe>`, `sim`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Target {
    /// USB when a board is found there, otherwise a debug probe.
    Auto,
    Usb(Option<String>),
    /// Probe serial number or `VID:PID[:serial]`.
    Swd(Option<String>),
    /// A simulated board inside this program, for trying the UI.
    Sim,
}

impl std::str::FromStr for Target {
    type Err = String;
    fn from_str(s: &str) -> Result<Self, String> {
        let (kind, rest) = s.split_once(':').map_or((s, None), |(k, r)| (k, Some(r.to_string())));
        match (kind, rest) {
            ("auto", None) => Ok(Target::Auto),
            ("usb", r) => Ok(Target::Usb(r)),
            ("swd", r) => Ok(Target::Swd(r)),
            ("sim", None) => Ok(Target::Sim),
            _ => Err(format!("'{s}': use auto, usb, usb:<port>, swd, swd:<probe serial> or sim")),
        }
    }
}

impl std::fmt::Display for Target {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Target::Auto => write!(f, "auto"),
            Target::Usb(None) => write!(f, "usb"),
            Target::Usb(Some(p)) => write!(f, "usb:{p}"),
            Target::Swd(None) => write!(f, "swd"),
            Target::Swd(Some(p)) => write!(f, "swd:{p}"),
            Target::Sim => write!(f, "sim"),
        }
    }
}

pub fn open(target: &Target) -> Result<Box<dyn Transport>> {
    Ok(match target {
        Target::Auto => match crate::usb::find_board() {
            Some(port) => Box::new(crate::usb::UsbLink::open(&port)?),
            None if crate::swd::list().is_empty() => {
                anyhow::bail!("no board on USB and no debug probe; connect the board, or an ST-Link to J5")
            }
            None => Box::new(crate::swd::SwdLink::open(None)?),
        },
        Target::Usb(port) => Box::new(crate::usb::UsbLink::open(&crate::usb::resolve(port.as_deref())?)?),
        Target::Swd(probe) => Box::new(crate::swd::SwdLink::open(probe.as_deref())?),
        Target::Sim => Box::new(crate::sim::SimBoard::new()),
    })
}

#[cfg(test)]
mod tests {
    use super::Target;

    #[test]
    fn targets_parse_and_print() {
        for t in ["auto", "usb", "usb:/dev/cu.usbmodem1", "usb:COM3", "swd", "swd:0483:374b:ABC", "sim"] {
            assert_eq!(t.parse::<Target>().unwrap().to_string(), t);
        }
        assert!("wifi".parse::<Target>().is_err());
    }
}
