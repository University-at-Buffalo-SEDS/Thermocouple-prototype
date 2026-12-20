//! Update files: .seds packages (LaunchCore's docs/seds_package.md), single slot
//! images and bootloader bundles.
use crate::proto::u32_at;
use anyhow::{Context, Result, bail, ensure};
use sha2::{Digest, Sha256};
use std::io::Read;
use std::path::Path;

const MAGIC: u32 = 0x4C43_494D;
const HEADER: usize = 164;
const FLAG_SIGNED: u32 = 1 << 2;
const BUNDLE_MAGIC: u32 = 0x4C43_424E;
const BUNDLE_HEADER: usize = 172;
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

/// A `.lcbundle` with a bootloader (LaunchCore's mkbundle.py).
#[derive(Debug, Clone)]
pub struct Bootloader {
    pub version: u32,
    pub signed: bool,
    pub bytes: Vec<u8>,
}

impl Bootloader {
    pub fn parse(bytes: Vec<u8>) -> Result<Self> {
        let b = &bytes;
        ensure!(b.len() >= BUNDLE_HEADER && u32_at(b, 0) == BUNDLE_MAGIC, "not a LaunchCore bundle");
        ensure!(crc32fast::hash(&b[..BUNDLE_HEADER - 4]) == u32_at(b, BUNDLE_HEADER - 4), "the bundle header is damaged");
        ensure!(u32_at(b, 8) as usize == b.len(), "the bundle is incomplete");
        let (at, size) = (u32_at(b, 12) as usize, u32_at(b, 16) as usize);
        ensure!(size != 0 && u32_at(b, 132) == 0, "the bundle must hold a bootloader and nothing else");
        let body = at.checked_add(size).and_then(|end| b.get(at..end)).context("the bundle is damaged")?;
        ensure!(Sha256::digest(body)[..] == b[28..60], "the bootloader is damaged (SHA-256)");
        Ok(Self { version: u32_at(b, 20), signed: u32_at(b, 124) != 0, bytes })
    }
}

/// What to install from a file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum UpdateKind {
    Application,
    Bootloader,
    /// The application, then the bootloader, with one restart.
    Combined,
}

/// The contents of an update file: both slot images, one, or none; and a bootloader.
#[derive(Debug, Clone)]
pub struct Update {
    pub images: Vec<Image>,
    pub bootloader: Option<Bootloader>,
}

impl Update {
    pub fn load(path: &Path) -> Result<Self> {
        let data = std::fs::read(path).with_context(|| format!("reading {}", path.display()))?;
        Self::parse(data).with_context(|| path.display().to_string())
    }

    pub fn parse(data: Vec<u8>) -> Result<Self> {
        if !data.starts_with(b"PK") {
            if data.len() >= 4 && u32_at(&data, 0) == BUNDLE_MAGIC {
                return Ok(Self { images: Vec::new(), bootloader: Some(Bootloader::parse(data)?) });
            }
            return Ok(Self { images: vec![Image::parse(data)?], bootloader: None });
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
        let mut member = |name: &str| -> Result<Vec<u8>> {
            let data = member(name)?;
            let want = manifest["sha256"][name].as_str().with_context(|| format!("no SHA-256 for {name}"))?;
            let is: String = Sha256::digest(&data).iter().map(|b| format!("{b:02x}")).collect();
            ensure!(is.eq_ignore_ascii_case(want), "{name} is damaged (SHA-256)");
            Ok(data)
        };
        let mut images = Vec::new();
        for slot in ["A", "B"] {
            let Some(name) = manifest["images"][slot].as_str() else { bail!("no image for slot {slot}") };
            images.push(Image::parse(member(name)?).with_context(|| format!("slot {slot}"))?);
        }
        ensure!(
            images[0].header.version == images[1].header.version && images[0].header.signed == images[1].header.signed,
            "the two slot images do not belong together"
        );
        let bootloader = match manifest["bootloader_bundle"].as_str() {
            Some(name) => Some(Bootloader::parse(member(name)?).context("bootloader")?),
            None => None,
        };
        ensure!(
            bootloader.as_ref().is_none_or(|b| b.signed == images[0].header.signed),
            "the bootloader does not belong to the slot images"
        );
        Ok(Self { images, bootloader })
    }

    pub fn offers(&self, kind: UpdateKind) -> bool {
        let (app, bootloader) = (!self.images.is_empty(), self.bootloader.is_some());
        match kind {
            UpdateKind::Application => app,
            UpdateKind::Bootloader => bootloader,
            UpdateKind::Combined => app && bootloader,
        }
    }

    /// Everything in the file.
    pub fn default_kind(&self) -> UpdateKind {
        match (self.images.is_empty(), self.bootloader.is_some()) {
            (true, _) => UpdateKind::Bootloader,
            (false, true) => UpdateKind::Combined,
            (false, false) => UpdateKind::Application,
        }
    }

    /// What to install on a board with this bootloader version.
    pub fn kind_for(&self, installed: u32) -> UpdateKind {
        match self.default_kind() {
            UpdateKind::Combined if self.bootloader_skipped(installed).is_some() => UpdateKind::Application,
            kind => kind,
        }
    }

    /// Why this file's bootloader does not go onto the board, if so.
    pub fn bootloader_skipped(&self, installed: u32) -> Option<String> {
        let new = self.bootloader.as_ref()?.version;
        if installed == 0 {
            Some("the board does not know its bootloader's version; flash it over SWD once".into())
        } else if new == installed {
            Some(format!("bootloader version {installed} is already installed"))
        } else if new < installed {
            Some(format!("the board has bootloader version {installed}, which is newer than {new}"))
        } else {
            None
        }
    }

    pub fn signed(&self) -> bool {
        self.images.first().map_or_else(|| self.bootloader.as_ref().is_some_and(|b| b.signed), |i| i.header.signed)
    }

    pub fn for_slot(&self, base: u32) -> Result<&Image> {
        self.images
            .iter()
            .find(|i| i.header.slot_base == base)
            .with_context(|| format!("no image for the free slot at 0x{base:08X}; use the .seds package"))
    }

    pub fn describe(&self) -> String {
        let mut parts: Vec<String> = self.images.first().map(|i| format!("firmware {}", i.header.version_text())).into_iter().collect();
        parts.extend(self.bootloader.as_ref().map(|b| format!("bootloader v{}", b.version)));
        parts.push(if self.signed() { "signed" } else { "unsigned" }.into());
        parts.join(", ")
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

    /// A valid bootloader bundle as LaunchCore's mkbundle.py lays it out.
    pub fn bundle(version: u32, payload: usize) -> Vec<u8> {
        let body: Vec<u8> = (0..payload).map(|i| (i * 11) as u8).collect();
        let mut h = vec![0u8; 256];
        for (at, v) in [(0, BUNDLE_MAGIC), (4, 1 | (BUNDLE_HEADER as u32) << 16), (8, 256 + payload as u32), (12, 256)] {
            h[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
        for (at, v) in [(16, payload as u32), (20, version), (24, crc32fast::hash(&body))] {
            h[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
        h[28..60].copy_from_slice(&Sha256::digest(&body));
        let crc = crc32fast::hash(&h[..BUNDLE_HEADER - 4]);
        h[BUNDLE_HEADER - 4..BUNDLE_HEADER].copy_from_slice(&crc.to_le_bytes());
        h.extend(body);
        h
    }

    #[test]
    fn bootloader_bundles() {
        let good = bundle(4, 3000);
        let u = Update::parse(good.clone()).unwrap();
        assert_eq!((u.default_kind(), u.describe().as_str()), (UpdateKind::Bootloader, "bootloader v4, unsigned"));
        assert!(!u.offers(UpdateKind::Application) && !u.offers(UpdateKind::Combined));
        for at in [0, 9, 21, 2000] {
            let mut bad = good.clone();
            bad[at] ^= 1;
            assert!(Bootloader::parse(bad).is_err(), "byte {at}");
        }
        assert!(Bootloader::parse(good[..good.len() - 1].to_vec()).is_err());
    }

    #[test]
    fn the_board_gets_what_it_needs() {
        let both = Update {
            images: vec![Image::parse(image(0x0800_8000, [1, 0, 0], 100)).unwrap()],
            bootloader: Some(Bootloader::parse(bundle(4, 100)).unwrap()),
        };
        for (installed, kind) in [(3, UpdateKind::Combined), (4, UpdateKind::Application), (5, UpdateKind::Application), (0, UpdateKind::Application)] {
            assert_eq!(both.kind_for(installed), kind, "{installed}");
            assert_eq!(both.bootloader_skipped(installed).is_none(), kind == UpdateKind::Combined);
        }
        // Alone it stays the choice; the board's version then says no.
        let alone = Update { images: vec![], ..both };
        assert_eq!(alone.kind_for(4), UpdateKind::Bootloader);
    }

    /// A package whose checksum list does not fit its contents.
    #[test]
    fn package_checksums_are_checked() {
        use std::io::Write;
        let parts = [("a", image(0x0800_8000, [1, 0, 0], 100)), ("b", image(0x0804_0000, [1, 0, 0], 100))];
        for good in [true, false] {
            let sha = |d: &[u8]| Sha256::digest(d).iter().map(|b| format!("{b:02x}")).collect::<String>();
            let b_sha = if good { sha(&parts[1].1) } else { sha(b"other") };
            let manifest = serde_json::json!({"format": 1, "board": BOARD, "images": {"A": "a", "B": "b"},
                "sha256": {"a": sha(&parts[0].1), "b": b_sha}});
            let mut zip = zip::ZipWriter::new(std::io::Cursor::new(Vec::new()));
            let options = zip::write::SimpleFileOptions::default();
            let json = manifest.to_string().into_bytes();
            for (name, data) in [("manifest.json", &json), (parts[0].0, &parts[0].1), (parts[1].0, &parts[1].1)] {
                zip.start_file(name, options).unwrap();
                zip.write_all(data).unwrap();
            }
            let parsed = Update::parse(zip.finish().unwrap().into_inner());
            assert_eq!(parsed.is_ok(), good, "{:?}", parsed.err());
        }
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
        assert!(u.offers(UpdateKind::Combined));
    }
}
