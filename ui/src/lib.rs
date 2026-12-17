//! Host side of the Thermocouple Prototype: the framed protocol
//! (docs/protocol.md) over USB CDC or over the SWD pins.
pub mod cli;
pub mod client;
pub mod framing;
pub mod gui;
pub mod image;
pub mod link;
pub mod proto;
pub mod record;
pub mod sim;
pub mod swd;
pub mod theme;
pub mod usb;
pub mod worker;
