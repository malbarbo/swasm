//! The calls that were running when the code stopped, with their names.

use std::collections::{HashMap, HashSet};

use crate::error::Frame;
use crate::ffi::Module;

/// A call that was running, by the module and the index of its function, with the
/// offset of the call that it was making.
pub(crate) struct Call {
    pub module: *mut Module,
    pub func: u32,
    pub offset: Option<usize>,
}

/// The frames of `calls`. `section` gives the contents of the name section of a
/// module, or nothing.
pub(crate) fn frames<'a>(calls: &[Call], section: impl Fn(*mut Module) -> &'a [u8]) -> Vec<Frame> {
    // A module can have many functions, and few of them are here.
    let mut funcs: HashMap<_, HashSet<u32>> = HashMap::new();
    for call in calls {
        funcs.entry(call.module).or_default().insert(call.func);
    }
    let names: HashMap<_, _> = funcs
        .iter()
        .map(|(module, funcs)| (*module, Names::read(section(*module), funcs)))
        .collect();
    calls
        .iter()
        .map(|call| {
            let names = &names[&call.module];
            Frame {
                module: names.module.clone(),
                func: names.funcs.get(&call.func).cloned(),
                index: call.func,
                offset: call.offset,
            }
        })
        .collect()
}

/// The names of a module and of some of its functions, by their index.
#[derive(Debug, Default, PartialEq)]
struct Names {
    module: Option<String>,
    funcs: HashMap<u32, String>,
}

/// The subsections of a name section that have the name of the module and those of its
/// functions.
const MODULE_NAME: u8 = 0;
const FUNCTION_NAMES: u8 = 1;

impl Names {
    /// Reads the names of `funcs` in the contents of a name section. One that is not
    /// valid gives the names before the error, as the section is not part of the
    /// program.
    fn read(section: &[u8], funcs: &HashSet<u32>) -> Names {
        let mut names = Names::default();
        let mut section = Reader(section);
        while !section.0.is_empty() && names.read_subsection(&mut section, funcs).is_some() {}
        names
    }

    /// Reads the next subsection, or gives `None` if it is not valid.
    fn read_subsection(&mut self, section: &mut Reader<'_>, funcs: &HashSet<u32>) -> Option<()> {
        let id = section.byte()?;
        let mut contents = Reader(section.bytes()?);
        match id {
            MODULE_NAME => {
                let name = contents.text()?;
                contents.end()?;
                self.module = Some(name.to_string());
            }
            FUNCTION_NAMES => {
                for _ in 0..contents.number()? {
                    let (index, name) = (contents.number()?, contents.text()?);
                    if funcs.contains(&index) {
                        self.funcs.insert(index, name.to_string());
                    }
                }
                contents.end()?;
            }
            _ => {}
        }
        Some(())
    }
}

/// What is left to read of a section. Each function gives `None` if it is not there,
/// or is not valid.
struct Reader<'a>(&'a [u8]);

impl<'a> Reader<'a> {
    fn byte(&mut self) -> Option<u8> {
        let (byte, rest) = self.0.split_first()?;
        self.0 = rest;
        Some(*byte)
    }

    /// A number of 32 bits, in LEB128.
    fn number(&mut self) -> Option<u32> {
        let mut number = 0;
        for shift in (0..32).step_by(7) {
            let byte = self.byte()?;
            let bits = u32::from(byte & 0x7f);
            // The fifth byte has the last four bits.
            if shift == 28 && byte > 0x0f {
                return None;
            }
            number |= bits << shift;
            if byte & 0x80 == 0 {
                return Some(number);
            }
        }
        None
    }

    /// Bytes with their number before them.
    fn bytes(&mut self) -> Option<&'a [u8]> {
        let size = self.number()?;
        let (bytes, rest) = self.0.split_at_checked(size as usize)?;
        self.0 = rest;
        Some(bytes)
    }

    fn text(&mut self) -> Option<&'a str> {
        std::str::from_utf8(self.bytes()?).ok()
    }

    fn end(&self) -> Option<()> {
        self.0.is_empty().then_some(())
    }
}

#[cfg(test)]
mod tests {
    use std::path::Path;

    use wasmparser::{BinaryReader, Name, NameSectionReader, Parser, Payload};

    use super::*;

    /// What wasmparser reads until its first error.
    fn expected(section: &[u8], funcs: &HashSet<u32>) -> Names {
        let mut names = Names::default();
        for part in NameSectionReader::new(BinaryReader::new(section, 0)) {
            match part {
                Ok(Name::Module { name, .. }) => names.module = Some(name.to_string()),
                Ok(Name::Function(named)) => {
                    for func in named {
                        let Ok(func) = func else { return names };
                        if funcs.contains(&func.index) {
                            names.funcs.insert(func.index, func.name.to_string());
                        }
                    }
                }
                Ok(_) => {}
                Err(_) => return names,
            }
        }
        names
    }

    fn name_section(wasm: &[u8]) -> Option<&[u8]> {
        Parser::new(0)
            .parse_all(wasm)
            .find_map(|payload| match payload.expect("a valid module") {
                Payload::CustomSection(custom) if custom.name() == "name" => Some(custom.data()),
                _ => None,
            })
    }

    /// Compares the two readers over the section, each cut of it, and each change of a
    /// bit in what the crate reads: it does not check the other subsections.
    fn compare(section: &[u8], funcs: &HashSet<u32>) {
        let same = |section: &[u8]| {
            assert_eq!(
                Names::read(section, funcs),
                expected(section, funcs),
                "{section:x?}"
            );
        };
        for end in 0..=section.len() {
            same(&section[..end]);
        }
        let mut changed = section.to_vec();
        for part in NameSectionReader::new(BinaryReader::new(section, 0)) {
            let read = match part.expect("a valid section") {
                Name::Module { name_range, .. } => name_range,
                Name::Function(named) => named.range(),
                _ => continue,
            };
            for (byte, bit) in read.flat_map(|byte| (0..8).map(move |bit| (byte, bit))) {
                changed[byte] ^= 1 << bit;
                same(&changed);
                changed[byte] ^= 1 << bit;
            }
        }
    }

    #[test]
    fn the_names_are_those_of_wasmparser() {
        // Indices and sizes of more than a byte, and names for other things.
        let many: String = (0..150).map(|i| format!("(func $f{i})")).collect();
        let long = "\u{e9}".repeat(100);
        for wat in [
            format!("(module $many {many})"),
            format!(
                r#"(module $"{long}" (func $"{long}") (func) (func (@name "") (param $p i32)))"#
            ),
            "(module (type $t (struct (field $x i32))) (memory $m 1) (global $g i32 (i32.const 0))
                (func $f (local $l i32) (block $b)) (func $h))"
                .to_string(),
            "(module $only)".to_string(),
        ] {
            let wasm = wat::parse_str(&wat).expect("a module");
            let section = name_section(&wasm).expect("names");
            let names = Names::read(section, &(0..200).collect());
            assert!(names.module.is_some() || !names.funcs.is_empty(), "{wat}");
            compare(section, &(0..200).collect());
            compare(section, &[1, 130].into());
        }
    }

    #[test]
    fn the_names_of_the_modules_of_the_tests_are_those_of_wasmparser() {
        let suites = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/unit");
        let mut compared = 0;
        for suite in suites.read_dir().expect("the suites") {
            let Ok(modules) = suite.expect("a suite").path().join("wasm-apps").read_dir() else {
                continue;
            };
            for module in modules {
                let path = module.expect("a module").path();
                // Some are of proposals that `wat` does not have.
                if path.extension().is_some_and(|extension| extension == "wat")
                    && let Ok(wasm) = wat::parse_file(&path)
                    && let Some(section) = name_section(&wasm)
                {
                    compare(section, &(0..1000).collect());
                    compared += 1;
                }
            }
        }
        assert!(compared > 50, "{compared} modules");
    }

    #[test]
    fn a_number_has_at_most_32_bits() {
        let number = |bytes: &[u8]| Reader(bytes).number();
        assert_eq!(number(b"\xff\xff\xff\xff\x0f"), Some(u32::MAX));
        assert_eq!(number(b"\x80\x80\x80\x80\0"), Some(0));
        for wrong in [
            &b"\xff\xff\xff\xff\x1f"[..],
            b"\x80\x80\x80\x80\x80\0",
            b"\x80\x80\x80\x80\x8f",
            b"\x80",
            b"",
        ] {
            assert_eq!(number(wrong), None, "{wrong:x?}");
        }
    }
}
