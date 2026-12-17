//! Update files: .tcfw packages (tools/mkpackage.py) and single slot images.
use crate::proto::u32_at;
use anyhow::{Context, Result, bail, ensure};
use sha2::{Digest, Sha256};
use std::io::Read;
use std::path::Path;

const MAGIC: u32 = 0x4C43_494D;
const HEADER: usize = 164;
const FLAG_SIGNED: u32 = 1 << 2;
pub const BOARD: &str = "Thermocouple-Prototype";

/// launchcore_image_header_t.
#[derive(Debug, Clone, PartialEq)]
pub struct Header {
    pub header_size: u32,
    pub image_size: u32,
    pub version: [u32; 3],
    pub slot_base: u32,
    pub signed: bool,
    sha256: [u8; 32],
}

impl Header {
    pub fn parse(b: &[u8]) -> Result<Self> {
        ensure!(b.len() >= HEADER && u32_at(b, 0) == MAGIC, "not a LaunchCore image");
        ensure!(crc32fast::hash(&b[..HEADER - 4]) == u32_at(b, HEADER - 4), "the image header is damaged");
        Ok(Self {
            header_size: u16::from_le_bytes([b[6], b[7]]) as u32,
            image_size: u32_at(b, 8),
            sha256: b[16..48].try_into()?,
            version: [u32_at(b, 48), u32_at(b, 52), u32_at(b, 56)],
            signed: u32_at(b, 64) & FLAG_SIGNED != 0,
            slot_base: u32_at(b, 68),
        })
    }
    pub fn version_text(&self) -> String {
        self.version.map(|v| v.to_string()).join(".")
    }
    pub fn packed_version(&self) -> u32 {
        self.version[0] << 24 | self.version[1] << 16 | self.version[2] << 8
    }
}

#[derive(Debug, Clone)]
pub struct Image {
    pub header: Header,
    pub bytes: Vec<u8>,
}

impl Image {
    pub fn parse(bytes: Vec<u8>) -> Result<Self> {
        let header = Header::parse(&bytes)?;
        let start = header.header_size as usize;
        ensure!(start + header.image_size as usize == bytes.len(), "the image is incomplete");
        ensure!(Sha256::digest(&bytes[start..])[..] == header.sha256, "the image is damaged (SHA-256)");
        Ok(Self { header, bytes })
    }
}

/// One or both slot images of one version.
#[derive(Debug, Clone)]
pub struct Update {
    pub images: Vec<Image>,
}

impl Update {
    pub fn load(path: &Path) -> Result<Self> {
        let data = std::fs::read(path).with_context(|| format!("reading {}", path.display()))?;
        Self::parse(data).with_context(|| path.display().to_string())
    }

    pub fn parse(data: Vec<u8>) -> Result<Self> {
        if !data.starts_with(b"PK") {
            return Ok(Self { images: vec![Image::parse(data)?] });
        }
        let mut zip = zip::ZipArchive::new(std::io::Cursor::new(data))?;
        let mut member = |name: &str| -> Result<Vec<u8>> {
            let mut out = Vec::new();
            // Larger than any slot: a damaged archive cannot fill the memory.
            zip.by_name(name).with_context(|| format!("{name} is missing"))?.take(1 << 20).read_to_end(&mut out)?;
            Ok(out)
        };
        let manifest: serde_json::Value = serde_json::from_slice(&member("manifest.json")?)?;
        ensure!(manifest["board"] == BOARD, "this package is for {}", manifest["board"]);
        ensure!(manifest["format"] == 1, "package format {} is not supported", manifest["format"]);
        let mut images = Vec::new();
        for slot in ["A", "B"] {
            let Some(name) = manifest["images"][slot].as_str() else { bail!("no image for slot {slot}") };
            images.push(Image::parse(member(name)?).with_context(|| format!("slot {slot}"))?);
        }
        ensure!(
            images[0].header.version == images[1].header.version && images[0].header.signed == images[1].header.signed,
            "the two slot images do not belong together"
        );
        Ok(Self { images })
    }

    pub fn header(&self) -> &Header {
        &self.images[0].header
    }

    pub fn for_slot(&self, base: u32) -> Result<&Image> {
        self.images
            .iter()
            .find(|i| i.header.slot_base == base)
            .with_context(|| format!("no image for the free slot at 0x{base:08X}; use the .tcfw package"))
    }

    pub fn describe(&self) -> String {
        let h = self.header();
        format!("version {}, {}", h.version_text(), if h.signed { "signed" } else { "unsigned" })
    }
}

#[cfg(test)]
pub mod tests {
    use super::*;

    /// A valid image as tools/mkimage.py lays it out.
    pub fn image(base: u32, version: [u32; 3], payload: usize) -> Vec<u8> {
        let body: Vec<u8> = (0..payload).map(|i| (i * 7) as u8).collect();
        let mut h = vec![0u8; 1024];
        h[0..4].copy_from_slice(&MAGIC.to_le_bytes());
        h[6..8].copy_from_slice(&1024u16.to_le_bytes());
        h[8..12].copy_from_slice(&(payload as u32).to_le_bytes());
        h[16..48].copy_from_slice(&Sha256::digest(&body));
        for (i, v) in version.iter().enumerate() {
            h[48 + 4 * i..52 + 4 * i].copy_from_slice(&v.to_le_bytes());
        }
        h[68..72].copy_from_slice(&base.to_le_bytes());
        let crc = crc32fast::hash(&h[..HEADER - 4]);
        h[HEADER - 4..HEADER].copy_from_slice(&crc.to_le_bytes());
        h.extend(body);
        h
    }

    #[test]
    fn damaged_images_are_refused() {
        let good = image(0x0800_8000, [1, 2, 3], 5000);
        assert_eq!(Image::parse(good.clone()).unwrap().header.version_text(), "1.2.3");
        for at in [0, 9, 50, 2000] {
            let mut bad = good.clone();
            bad[at] ^= 1;
            assert!(Image::parse(bad).is_err(), "byte {at}");
        }
        assert!(Image::parse(good[..good.len() - 1].to_vec()).is_err());
    }

    /// Set by ./build.py test when a package has been built.
    #[test]
    fn built_package_loads() {
        let Ok(path) = std::env::var("TC_TEST_PACKAGE") else { return };
        let u = Update::load(Path::new(&path)).unwrap();
        u.for_slot(crate::swd::SLOT_A_BASE).unwrap();
        u.for_slot(crate::swd::SLOT_B_BASE).unwrap();
    }
}
