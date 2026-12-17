//! USB CDC connection and port discovery.
use crate::link::Transport;
use anyhow::{Context, Result, anyhow};
use std::io::{ErrorKind, Read, Write};
use std::time::Duration;

/// ST's virtual COM port ID, which other boards use too: the product string decides.
const VID: u16 = 0x0483;
const PID: u16 = 0x5740;
const PRODUCT: &str = "Thermocouple Prototype";

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PortInfo {
    pub name: String,
    pub description: String,
    pub is_board: bool,
}

pub fn list() -> Vec<PortInfo> {
    let mut out: Vec<PortInfo> = serialport::available_ports()
        .unwrap_or_default()
        .into_iter()
        // macOS lists every device twice; cu.* is the one to open.
        .filter(|p| !(cfg!(target_os = "macos") && p.port_name.starts_with("/dev/tty.")))
        .map(|p| match p.port_type {
            serialport::SerialPortType::UsbPort(u) => {
                let product = u.product.unwrap_or_default();
                // Windows reports its driver's name instead of the product string.
                let is_board = (u.vid, u.pid) == (VID, PID)
                    && (is_our_product(&product) || (cfg!(windows) && !product.contains("H7")));
                PortInfo { name: p.port_name, description: format!("{product} ({:04x}:{:04x})", u.vid, u.pid), is_board }
            }
            _ => PortInfo { name: p.port_name, description: String::new(), is_board: false },
        })
        .collect();
    out.sort_by_key(|p| (!p.is_board, p.name.clone()));
    out
}

/// Some systems replace the spaces of the product string.
fn is_our_product(product: &str) -> bool {
    product.replace('_', " ").contains(PRODUCT)
}

pub fn find_board() -> Option<String> {
    list().into_iter().find(|p| p.is_board).map(|p| p.name)
}

pub fn resolve(port: Option<&str>) -> Result<String> {
    port.map(str::to_string)
        .or_else(find_board)
        .ok_or_else(|| anyhow!("no Thermocouple Prototype on USB; with an ST-Link on J5 use --target swd"))
}

pub struct UsbLink {
    port: Box<dyn serialport::SerialPort>,
    name: String,
}

impl UsbLink {
    pub fn open(name: &str) -> Result<Self> {
        // The baud rate means nothing on CDC. DTR tells the board that a program listens.
        let mut port = serialport::new(name, 115_200)
            .timeout(Duration::from_millis(5))
            .open()
            .with_context(|| format!("opening {name}"))?;
        port.write_data_terminal_ready(true).ok();
        Ok(Self { port, name: name.to_string() })
    }
}

impl Transport for UsbLink {
    fn read(&mut self) -> Result<Vec<u8>> {
        let mut buf = [0u8; 4096];
        match self.port.read(&mut buf) {
            Ok(0) => Err(anyhow!("{} disconnected", self.name)),
            Ok(n) => Ok(buf[..n].to_vec()),
            Err(e) if matches!(e.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock | ErrorKind::Interrupted) => {
                Ok(Vec::new())
            }
            Err(e) => Err(e).with_context(|| format!("reading {}", self.name)),
        }
    }

    fn write(&mut self, data: &[u8]) -> Result<()> {
        let mut at = 0;
        let mut stalls = 0;
        while at < data.len() {
            match self.port.write(&data[at..]) {
                Ok(n) => at += n,
                Err(e) if matches!(e.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) && stalls < 400 => stalls += 1,
                Err(e) => return Err(e).with_context(|| format!("writing {}", self.name)),
            }
        }
        Ok(())
    }

    fn name(&self) -> String {
        format!("USB {}", self.name)
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn h7_board_with_the_same_usb_id_is_not_ours() {
        assert!(super::is_our_product("Thermocouple Prototype"));
        assert!(super::is_our_product("Thermocouple_Prototype"));
        assert!(!super::is_our_product("H7 Prototype"));
        assert!(!super::is_our_product("Thermocouple HwTest"));
    }
}
