//! Modules that end, made from the input of the fuzzer.

use arbitrary::Unstructured;
use wasm_smith::{Config, InstructionKind, InstructionKinds, Module};
use wasmparser::{Parser, Payload};

/// The kinds that a bit of the input turns off each. Without the others few modules
/// would do anything.
const OPTIONAL_KINDS: [InstructionKind; 6] = [
    InstructionKind::Numeric,
    InstructionKind::Reference,
    InstructionKind::Aggregate,
    InstructionKind::Table,
    InstructionKind::Memory,
    InstructionKind::Control,
];

/// What the generator may use. The first byte has the options, and the second one the
/// kinds of instructions: with fewer kinds, those that are seldom made appear more.
fn config(options: u8, kinds: u8) -> Config {
    let mut allowed = vec![InstructionKind::Variable, InstructionKind::Parametric];
    allowed.extend(
        (OPTIONAL_KINDS.iter().enumerate())
            .filter(|(bit, _)| kinds >> bit & 1 == 1)
            .map(|(_, kind)| *kind),
    );
    Config {
        allowed_instructions: InstructionKinds::new(&allowed),
        // A load, a division or a cast only traps without it.
        disallow_traps: options & 0b11 != 0,
        allow_start_export: options & 0b100 != 0,
        // The interpreters and wasmtime may give other bits to a NaN.
        canonicalize_nans: true,
        export_everything: true,
        min_funcs: 8,
        max_funcs: 20,
        max_imports: 0,
        // All the engines can give what these allow.
        max_memories: 1,
        max_memory32_bytes: 16 << 16,
        memory_max_size_required: true,
        max_table_elements: 1000,
        table_max_size_required: true,
        // The features that are not in `c/crate.txt`.
        compact_imports_enabled: false,
        custom_descriptors_enabled: false,
        memory64_enabled: false,
        relaxed_simd_enabled: false,
        simd_enabled: false,
        threads_enabled: false,
        wide_arithmetic_enabled: false,
        ..Config::default()
    }
}

/// Appends a number in LEB128.
fn write_leb(bytes: &mut Vec<u8>, mut value: u32) {
    while value >= 0x80 {
        bytes.push(value as u8 | 0x80);
        value >>= 7;
    }
    bytes.push(value as u8);
}

/// The module with one more export, the last one, of the global `index`. `None` if it
/// exports nothing, or a name that the C may give a meaning, as `__post_instantiate`,
/// which it calls by itself: a module of `wasm_runtime_load_linked` has none of those.
fn export_global(module: &[u8], index: u32) -> Option<Vec<u8>> {
    let mut names = Vec::new();
    let mut section = None;
    for payload in Parser::new(0).parse_all(module) {
        if let Payload::ExportSection(exports) = payload.expect("the generator is right") {
            section = Some((exports.range(), exports.original_position()));
            names = exports
                .into_iter()
                .map(|export| export.expect("the generator is right").name)
                .collect();
        }
    }
    let (range, first) = section?;
    if names.iter().any(|name| name.starts_with("__")) {
        return None;
    }
    // libFuzzer would learn a fixed name, and make a module that has it already.
    let name = (0..)
        .map(|number| format!("fuel{number}"))
        .find(|name| !names.contains(&name.as_str()))?;

    let mut exports = Vec::new();
    write_leb(&mut exports, names.len() as u32 + 1);
    exports.extend(&module[first..range.end]);
    write_leb(&mut exports, name.len() as u32);
    exports.extend(name.as_bytes());
    exports.push(0x03);
    write_leb(&mut exports, index);

    // The section starts with its number and its size.
    let mut size = Vec::new();
    write_leb(&mut size, range.len() as u32);
    let mut result = module[..range.start - size.len()].to_vec();
    write_leb(&mut result, exports.len() as u32);
    result.extend(exports);
    result.extend(&module[range.end..]);
    Some(result)
}

/// The module of these choices. Each call ends, as it spends the fuel, a global that
/// is its last export.
pub fn generate(choices: &[u8], fuel: u32) -> Option<Vec<u8>> {
    let (&[options, kinds], choices) = choices.split_first_chunk()?;
    let mut module = Module::new(config(options, kinds), &mut Unstructured::new(choices)).ok()?;
    // Whoever runs it sets the fuel before each call. The start function has this one.
    let fuel_global = module
        .ensure_termination(fuel)
        .expect("all the functions are valid");
    export_global(&module.to_bytes(), fuel_global)
}

#[cfg(test)]
mod tests {
    use wasmparser::ExternalKind;

    use super::*;
    use crate::{Verdict, validate};

    /// Bytes that look like chance.
    fn choices(seed: u32) -> Vec<u8> {
        let mut state = seed.wrapping_mul(0x9e37_79b9) | 1;
        std::iter::repeat_with(|| {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            state as u8
        })
        .take(3000)
        .collect()
    }

    #[test]
    fn the_last_export_is_the_fuel() {
        // Some choices make no type, and so no function.
        let modules: Vec<_> = (0..50)
            .filter_map(|seed| generate(&choices(seed), 1000))
            .collect();
        assert!(modules.len() > 25);
        for module in modules {
            assert_eq!(validate(&module, false), (Verdict::Accepted, String::new()));
            let mut globals = 0;
            let mut last = None;
            for payload in Parser::new(0).parse_all(&module) {
                match payload.expect("it is valid") {
                    Payload::GlobalSection(section) => globals = section.count(),
                    Payload::ExportSection(section) => {
                        last = section.into_iter().last();
                    }
                    _ => {}
                }
            }
            let last = last.expect("an export").expect("it is valid");
            assert_eq!(last.kind, ExternalKind::Global);
            assert_eq!(last.index, globals - 1);
        }
    }

    #[test]
    fn a_name_that_is_taken_is_not_used_again() {
        // (module (global i32 i32.const 0) (export "fuel0" (global 0)))
        let module = b"\0asm\x01\0\0\0\x06\x06\x01\x7f\0\x41\0\x0b\
            \x07\x09\x01\x05fuel0\x03\0";
        let result = export_global(module, 0).expect("it has exports");
        assert_eq!(
            result,
            b"\0asm\x01\0\0\0\x06\x06\x01\x7f\0\x41\0\x0b\
            \x07\x11\x02\x05fuel0\x03\0\x05fuel1\x03\0"
        );
    }

    #[test]
    fn a_name_with_a_meaning_makes_no_module() {
        // (module (global i32 i32.const 0) (export "__new" (global 0)))
        let module = b"\0asm\x01\0\0\0\x06\x06\x01\x7f\0\x41\0\x0b\
            \x07\x09\x01\x05__new\x03\0";
        assert_eq!(export_global(module, 0), None);
    }

    #[test]
    fn too_few_choices_make_no_module() {
        assert_eq!(generate(&[], 1000), None);
        assert_eq!(generate(&[0], 1000), None);
    }
}
