//! Writes the import and the export sections of a module again, with the names
//! that the C links by.
//!
//! The C gives an import what the module registered under its first name exports
//! under the second, and keeps the names for the whole process. So an import of an
//! earlier instance gets the name that the session registered its module with, and
//! that of the export. A function of the host is one of a single session, so its
//! module gets a name of the session.
//!
//! The C also gives a meaning to some names of exports: it calls
//! `__post_instantiate` by itself, takes `_start` for a program, and cuts a
//! memory by `__heap_base`. A module exports what its author named, so
//! [`exported`] gives each export a name that means nothing.

use std::ffi::CString;
use std::ops::Range;

use wasmparser::{
    BinaryReader, BinaryReaderError, CompositeInnerType, SubType, TypeRef, TypeSectionReader,
    ValType,
};

/// What gives an import of an earlier instance.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct Origin {
    /// The name that the session registered its module with.
    pub module: String,
    /// The name of the export, by [`exported`].
    pub export: CString,
}

/// The name that the C knows the export `name` by.
pub(crate) fn exported(name: &str) -> CString {
    // The one that its WASI asks for, by the specification of WASI.
    if name == "memory" {
        return c"memory".into();
    }
    // The texts of the errors of the C, where `Failure::of` finds a name, cut it at a 0.
    let name = name.replace('\u{1}', "\u{1}1").replace('\0', "\u{1}0");
    CString::new(format!(".{name}")).expect("a name with no 0")
}

/// A module that the C can link.
#[derive(Debug)]
pub(crate) struct Relinked {
    pub wasm: Vec<u8>,
    /// The contents of the name section, or nothing. `wasm` does not have it.
    pub names: Vec<u8>,
    /// In the order of the module.
    pub imports: Vec<Linked>,
}

/// An import of a [`Relinked`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) struct Linked {
    /// The names in the module.
    pub module: String,
    pub name: String,
    pub kind: Kind,
    pub source: Source,
}

/// What gives an import.
#[derive(Clone, Debug, PartialEq, Eq)]
pub(crate) enum Source {
    /// An earlier instance.
    Instance(Origin),
    /// The host, with a [`Provided`] whose type was checked.
    Host,
    /// The WASI of the C, if it has it.
    Wasi,
}

/// A function that the host gives.
#[derive(Debug)]
pub(crate) struct Provided {
    pub module: String,
    pub name: String,
    /// The name of the module for the C.
    pub registered: String,
    pub params: &'static [ValType],
    pub results: &'static [ValType],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Kind {
    Func,
    Table,
    Memory,
    Global,
    Tag,
}

/// What gives each import of a module.
pub(crate) enum Origins {
    /// The host gives them all.
    Host,
    /// One for each import, in the order of the module, where `None` is the host.
    Each(Vec<Option<Origin>>),
}

const TYPE_SECTION: u8 = 1;
const IMPORT_SECTION: u8 = 2;
const EXPORT_SECTION: u8 = 7;
const CUSTOM_SECTION: u8 = 0;

/// Gives each import of `wasm` what `origins` has for it. What the host gives is
/// one of `provided`, or of WASI. An `Err` says what is wrong with the module.
pub(crate) fn relink(
    wasm: &[u8],
    origins: Origins,
    provided: &[Provided],
) -> Result<Relinked, String> {
    let invalid = |error: BinaryReaderError| error.to_string();
    let mut reader = BinaryReader::new(wasm, 0);
    // The magic number and the version, which the C checks.
    let mut relinked = Vec::with_capacity(wasm.len());
    relinked.extend(reader.read_bytes(8).map_err(invalid)?);
    let mut types = Vec::new();
    let mut names = Vec::new();
    let mut imports = Vec::new();
    while !reader.eof() {
        let start = reader.original_position();
        let id = reader.read_u8().map_err(invalid)?;
        let mut contents = reader.read_reader().map_err(invalid)?;
        match id {
            TYPE_SECTION => types = read_types(contents.clone()).map_err(invalid)?,
            IMPORT_SECTION => {
                let declared = declared(wasm, &mut contents).map_err(invalid)?;
                ended(&contents)?;
                let mut section = Vec::new();
                write_u32(&mut section, declared.len());
                for import in declared {
                    let mut linked = Linked {
                        module: import.module.to_string(),
                        name: import.name.to_string(),
                        kind: import.kind,
                        source: match &origins {
                            Origins::Host => Source::Wasi,
                            Origins::Each(origins) => match origins.get(imports.len()) {
                                Some(Some(origin)) => Source::Instance(origin.clone()),
                                // The count is checked at the end.
                                Some(None) | None => Source::Wasi,
                            },
                        },
                    };
                    let has_type = |params: &[ValType], results: &[ValType]| {
                        import.func.is_some_and(|index| {
                            is_function(types.get(index as usize), params, results)
                        })
                    };
                    if let Source::Instance(origin) = &linked.source {
                        write_name(&mut section, origin.module.as_bytes());
                        write_name(&mut section, origin.export.as_bytes());
                    } else {
                        let names = (import.module, import.name);
                        let given = provided
                            .iter()
                            .find(|given| (given.module.as_str(), given.name.as_str()) == names);
                        if let Some(given) = given {
                            if !has_type(given.params, given.results) {
                                return Err(another_type(&linked));
                            }
                            linked.source = Source::Host;
                        }
                        let module = given.map_or(import.module, |given| &given.registered);
                        write_name(&mut section, module.as_bytes());
                        write_name(&mut section, import.name.as_bytes());
                    }
                    section.extend(&wasm[import.ty]);
                    imports.push(linked);
                }
                write_section(&mut relinked, IMPORT_SECTION, &section);
                continue;
            }
            EXPORT_SECTION => {
                let section = exports(wasm, &mut contents).map_err(invalid)?;
                ended(&contents)?;
                write_section(&mut relinked, EXPORT_SECTION, &section);
                continue;
            }
            CUSTOM_SECTION if contents.read_string().map_err(invalid)? == "name" => {
                names = wasm[contents.original_position()..contents.range().end].to_vec();
                continue;
            }
            _ => {}
        }
        relinked.extend(&wasm[start..reader.original_position()]);
    }
    if let Origins::Each(origins) = &origins
        && origins.len() != imports.len()
    {
        let (given, imports) = (origins.len(), imports.len());
        return Err(format!("{given} values for {imports} imports"));
    }
    Ok(Relinked {
        wasm: relinked,
        names,
        imports,
    })
}

/// Refuses a section with something after its last entry. The C does not see it, as
/// the section is written again.
fn ended(section: &BinaryReader<'_>) -> Result<(), String> {
    if section.eof() {
        Ok(())
    } else {
        Err("section size mismatch".to_string())
    }
}

/// What to say of an import whose value is not of its type.
pub(crate) fn another_type(import: &Linked) -> String {
    format!(
        "the import `{}.{}` has another type",
        import.module, import.name
    )
}

/// An import as the module declares it.
struct Declared<'a> {
    module: &'a str,
    name: &'a str,
    kind: Kind,
    /// The index of the type, if it is a function.
    func: Option<u32>,
    /// Where the bytes of the kind and of the type are.
    ty: Range<usize>,
}

/// The imports of a section. wasmparser reads them too, but it does not say
/// where the type of each is.
fn declared<'a>(
    wasm: &'a [u8],
    section: &mut BinaryReader<'a>,
) -> Result<Vec<Declared<'a>>, BinaryReaderError> {
    let mut imports = Vec::new();
    let mut add = |module, name, (ty, range): (TypeRef, Range<usize>)| {
        let (kind, func) = match ty {
            TypeRef::Func(index) | TypeRef::FuncExact(index) => (Kind::Func, Some(index)),
            TypeRef::Table(_) => (Kind::Table, None),
            TypeRef::Memory(_) => (Kind::Memory, None),
            TypeRef::Global(_) => (Kind::Global, None),
            TypeRef::Tag(_) => (Kind::Tag, None),
        };
        imports.push(Declared {
            module,
            name,
            kind,
            func,
            ty: range,
        });
    };
    for _ in 0..section.read_var_u32()? {
        let module = section.read_string()?;
        let name = section.read_string()?;
        // A group of imports of one module, that the C does not read: with a
        // type for each, or with one for all.
        match (name, wasm.get(section.original_position())) {
            ("", Some(0x7f)) => {
                section.read_u8()?;
                for _ in 0..section.read_var_u32()? {
                    let name = section.read_string()?;
                    add(module, name, ty(section)?);
                }
            }
            ("", Some(0x7e)) => {
                section.read_u8()?;
                let ty = ty(section)?;
                for _ in 0..section.read_var_u32()? {
                    add(module, section.read_string()?, ty.clone());
                }
            }
            _ => add(module, name, ty(section)?),
        }
    }
    Ok(imports)
}

/// Reads a type, and where it is.
fn ty(reader: &mut BinaryReader<'_>) -> Result<(TypeRef, Range<usize>), BinaryReaderError> {
    let start = reader.original_position();
    let ty = reader.read()?;
    Ok((ty, start..reader.original_position()))
}

/// The types of a type section, by their index.
fn read_types(section: BinaryReader<'_>) -> Result<Vec<SubType>, BinaryReaderError> {
    let mut types = Vec::new();
    for group in TypeSectionReader::new(section)? {
        types.extend(group?.into_types());
    }
    Ok(types)
}

/// Says if `ty` is the type of a function with `params` and `results`.
fn is_function(ty: Option<&SubType>, params: &[ValType], results: &[ValType]) -> bool {
    ty.is_some_and(|ty| {
        matches!(&ty.composite_type.inner, CompositeInnerType::Func(ty)
            if ty.params() == params && ty.results() == results)
    })
}

/// The contents of an export section, with the names of [`exported`].
fn exports(wasm: &[u8], section: &mut BinaryReader<'_>) -> Result<Vec<u8>, BinaryReaderError> {
    let count = section.read_var_u32()?;
    let mut exports = Vec::new();
    write_u32(&mut exports, count as usize);
    for _ in 0..count {
        write_name(&mut exports, exported(section.read_string()?).as_bytes());
        let start = section.original_position();
        // The kind and the index.
        section.read_u8()?;
        section.read_var_u32()?;
        exports.extend(&wasm[start..section.original_position()]);
    }
    Ok(exports)
}

fn write_section(out: &mut Vec<u8>, id: u8, contents: &[u8]) {
    out.push(id);
    write_name(out, contents);
}

/// Writes a list of bytes, such as a name, after its length.
fn write_name(out: &mut Vec<u8>, bytes: &[u8]) {
    write_u32(out, bytes.len());
    out.extend(bytes);
}

/// Writes a length in LEB128. One that does not fit in 32 bits is of a module
/// that the C refuses.
fn write_u32(out: &mut Vec<u8>, mut value: usize) {
    while value >= 0x80 {
        out.push(value as u8 | 0x80);
        value >>= 7;
    }
    out.push(value as u8);
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frames::Names;
    use wasmparser::{Parser, Payload};

    fn origin(module: &str, export: &str) -> Origin {
        Origin {
            module: module.to_string(),
            export: CString::new(export).unwrap(),
        }
    }

    /// The names and the type of each import.
    fn imports(wasm: &[u8]) -> Vec<(String, String, TypeRef)> {
        let mut imports = Vec::new();
        for payload in Parser::new(0).parse_all(wasm) {
            if let Payload::ImportSection(section) = payload.unwrap() {
                for import in section.into_imports() {
                    let import = import.unwrap();
                    imports.push((import.module.into(), import.name.into(), import.ty));
                }
            }
        }
        imports
    }

    const KINDS: &str = r#"(module $named
        (type $t (struct))
        (type $f (func (param (ref $t))))
        (import "repl" "f" (func (type $f)))
        (import "wasi_snapshot_preview1" "proc_exit" (func (param i32)))
        (import "repl" "t" (table 1 2 (ref null $t)))
        (import "repl" "m" (memory 1 300))
        (import "repl" "g" (global (mut (ref null $t))))
        (import "repl" "e" (tag (param i32)))
        (func $run (export "run")))"#;

    #[test]
    fn only_the_names_of_the_imports_of_instances_change() {
        let wasm = wat::parse_str(KINDS).unwrap();
        // A name longer than 127 bytes, whose length takes two.
        let long = "x".repeat(200);
        let origins: Vec<Origin> = ["f", "t", "m", "g", &long]
            .iter()
            .map(|name| origin("instance", name))
            .collect();
        let mut values: Vec<Option<Origin>> = origins.iter().cloned().map(Some).collect();
        values.insert(1, None);
        let relinked = relink(&wasm, Origins::Each(values), &[]).unwrap();
        let mut expected = imports(&wasm);
        assert_eq!(expected.len(), 6);
        for (i, origin) in [0, 2, 3, 4, 5].into_iter().zip(&origins) {
            expected[i].0.clone_from(&origin.module);
            expected[i].1 = origin.export.to_str().unwrap().to_string();
        }
        assert_eq!(imports(&relinked.wasm), expected);
        // The code comes last, and the name section is not there.
        assert!(relinked.wasm.ends_with(b"\x0a\x04\x01\x02\0\x0b"));
        let kinds: Vec<Kind> = relinked.imports.iter().map(|i| i.kind).collect();
        use Kind::{Func, Global, Memory, Table, Tag};
        assert_eq!(kinds, [Func, Func, Table, Memory, Global, Tag]);
        assert_eq!(relinked.imports[2].name, "t");
        let names = Names::read(&relinked.names, &[2].into());
        assert_eq!(names.module.as_deref(), Some("named"));
        assert_eq!(names.funcs[&2], "run");
    }

    #[test]
    fn a_module_with_no_import_and_no_export_is_the_same() {
        let wasm = wat::parse_str("(module (func))").unwrap();
        let relinked = relink(&wasm, Origins::Host, &[]).unwrap();
        assert_eq!(relinked.wasm, wasm);
        assert_eq!(relinked.names, []);
    }

    #[test]
    fn an_export_gets_a_name_that_means_nothing() {
        let wat = |start: &str, dotted: &str| {
            let wat = format!(
                r#"(module (memory (export "memory") 1) (func (export "{start}"))
                    (func (export "{dotted}")))"#
            );
            wat::parse_str(wat).unwrap()
        };
        let relinked = relink(&wat("_start", "._start"), Origins::Host, &[]).unwrap();
        assert_eq!(relinked.wasm, wat("._start", ".._start"));
    }

    #[test]
    fn a_group_of_imports_becomes_single_ones() {
        let head = b"\0asm\x01\0\0\0";
        // Two groups: `a` with a type for each, and `b` with one for all.
        let section = [
            &b"\x02\x01a\0\x7f\x02\x01x\x03\x7f\0\x01y\x02\0\x01"[..],
            b"\x01b\0\x7e\x03\x7e\x01\x02\x01z\x01w",
        ]
        .concat();
        let mut wasm = head.to_vec();
        wasm.extend([IMPORT_SECTION, section.len() as u8]);
        wasm.extend(section);
        let before = imports(&wasm);
        assert_eq!(before.len(), 4);
        let one = origin("one", "e");
        let values = [None, Some(one.clone()), None, Some(one)];
        let after = imports(
            &relink(&wasm, Origins::Each(values.to_vec()), &[])
                .unwrap()
                .wasm,
        );
        let names: Vec<_> = after
            .iter()
            .map(|(m, n, _)| (m.as_str(), n.as_str()))
            .collect();
        assert_eq!(names, [("a", "x"), ("one", "e"), ("b", "z"), ("one", "e")]);
        for (before, after) in before.iter().zip(&after) {
            assert_eq!(before.2, after.2);
        }
    }

    #[test]
    fn a_wrong_count_of_values_is_refused() {
        let wasm = wat::parse_str(KINDS).unwrap();
        for count in [5, 7] {
            let error = relink(&wasm, Origins::Each(vec![None; count]), &[]).unwrap_err();
            assert_eq!(error, format!("{count} values for 6 imports"));
        }
        assert_eq!(relink(&wasm, Origins::Host, &[]).unwrap().imports.len(), 6);
    }

    #[test]
    fn a_function_of_the_host_has_a_name_of_its_session() {
        let provided = [Provided {
            module: "lang".to_string(),
            name: "f".to_string(),
            registered: "swasm-7-lang".to_string(),
            params: &[ValType::I32, ValType::F64],
            results: &[ValType::I64],
        }];
        let relinked = |import: &str| {
            let wasm = wat::parse_str(format!("(module (import {import}))")).unwrap();
            relink(&wasm, Origins::Host, &provided)
        };
        let good = relinked(r#""lang" "f" (func (param i32 f64) (result i64))"#).unwrap();
        assert_eq!(good.imports[0].source, Source::Host);
        assert_eq!(good.imports[0].module, "lang");
        let names = &imports(&good.wasm)[0];
        assert_eq!((names.0.as_str(), names.1.as_str()), ("swasm-7-lang", "f"));
        let other = relinked(r#""lang" "g" (func)"#).unwrap();
        assert_eq!(other.imports[0].source, Source::Wasi);
        assert_eq!(imports(&other.wasm)[0].0, "lang");
        for wrong in [
            r#""lang" "f" (func (param i32 f64))"#,
            r#""lang" "f" (func (param i32 i64) (result i64))"#,
            r#""lang" "f" (global i32)"#,
        ] {
            let error = relinked(wrong).unwrap_err();
            assert_eq!(error, "the import `lang.f` has another type", "{wrong}");
        }
    }
}
