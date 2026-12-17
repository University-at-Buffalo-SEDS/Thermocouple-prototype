//! Byte-stream framing (docs/protocol.md section 1), the counterpart of
//! Common/Src/link_framing.c: `A5 5A len16 payload+CRC32` or `A7 7A len16 text`.

pub const MAX_PAYLOAD: usize = 640;
const DATA: [u8; 2] = [0xA5, 0x5A];
const TEXT: [u8; 2] = [0xA7, 0x7A];

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Frame {
    Data { kind: u8, seq: u8, body: Vec<u8> },
    Text(String),
}

pub fn encode(kind: u8, seq: u8, body: &[u8]) -> Vec<u8> {
    let mut payload = vec![kind, seq];
    payload.extend_from_slice(body);
    payload.extend_from_slice(&crc32fast::hash(&payload).to_le_bytes());
    wrap(DATA, &payload)
}

pub fn encode_text(text: &str) -> Vec<u8> {
    wrap(TEXT, text.as_bytes())
}

fn wrap(magic: [u8; 2], payload: &[u8]) -> Vec<u8> {
    assert!(payload.len() <= MAX_PAYLOAD);
    let mut out = magic.to_vec();
    out.extend_from_slice(&(payload.len() as u16).to_le_bytes());
    out.extend_from_slice(payload);
    out
}

/// Finds frames in a byte stream. After noise it scans on from the next byte;
/// a data frame counts only when its CRC matches.
#[derive(Default)]
pub struct Deframer {
    buf: Vec<u8>,
    pub crc_errors: u64,
    pub skipped: u64,
}

impl Deframer {
    pub fn push(&mut self, data: &[u8]) -> Vec<Frame> {
        self.buf.extend_from_slice(data);
        let mut out = Vec::new();
        let mut at = 0;
        while self.buf.len() - at >= 4 {
            let b = &self.buf[at..];
            let magic = [b[0], b[1]];
            let len = u16::from_le_bytes([b[2], b[3]]) as usize;
            let min = if magic == DATA { 6 } else { 1 };
            if (magic != DATA && magic != TEXT) || len < min || len > MAX_PAYLOAD {
                at += 1;
                self.skipped += 1;
                continue;
            }
            if b.len() < 4 + len {
                break;
            }
            let payload = &b[4..4 + len];
            if magic == TEXT {
                if !payload.iter().all(|c| matches!(c, 9 | 10 | 13 | 0x20..=0x7E)) {
                    at += 1;
                    self.skipped += 1;
                    continue;
                }
                out.push(Frame::Text(String::from_utf8_lossy(payload).into_owned()));
            } else {
                let (head, crc) = payload.split_at(len - 4);
                if crc32fast::hash(head).to_le_bytes() != crc {
                    at += 1;
                    self.crc_errors += 1;
                    continue;
                }
                out.push(Frame::Data { kind: head[0], seq: head[1], body: head[2..].to_vec() });
            }
            at += 4 + len;
        }
        self.buf.drain(..at);
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frames_survive_noise_and_any_split() {
        let mut stream = vec![0xA5, 0x00, 0xA5, 0x5A, 0xFF, 0xFF];
        stream.extend(encode(2, 9, &[1, 2, 3]));
        stream.extend(encode_text("hello\r\n"));
        stream.extend([0xA5, 0x5A, 6, 0, 1, 2, 3, 4, 5, 6]); // bad CRC
        stream.extend(encode(1, 10, &[]));
        let want = vec![
            Frame::Data { kind: 2, seq: 9, body: vec![1, 2, 3] },
            Frame::Text("hello\r\n".into()),
            Frame::Data { kind: 1, seq: 10, body: vec![] },
        ];
        for split in 1..stream.len() {
            let mut d = Deframer::default();
            let got: Vec<Frame> = stream.chunks(split).flat_map(|c| d.push(c)).collect();
            assert_eq!(got, want, "split {split}");
            assert_eq!(d.crc_errors, 1);
        }
    }
}
