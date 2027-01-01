//! The calls that were running when the code stopped, with their names.

use std::collections::{HashMap, HashSet};

use wasmparser::{BinaryReader, Name, NameSectionReader};

use crate::error::Frame;
use crate::ffi::Module;

/// A call that was running, by the module and the index of its function.
pub(crate) struct Call {
    pub module: *mut Module,
    pub func: u32,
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
            }
        })
        .collect()
}

/// The names of a module and of some of its functions, by their index.
#[derive(Default)]
pub(crate) struct Names {
    pub module: Option<String>,
    pub funcs: HashMap<u32, String>,
}

impl Names {
    /// Reads the names of `funcs` in the contents of a name section. One that is not valid gives the
    /// names before the error, as the section is not part of the program.
    pub fn read(section: &[u8], funcs: &HashSet<u32>) -> Names {
        let mut names = Names::default();
        for part in NameSectionReader::new(BinaryReader::new(section, 0)).map_while(Result::ok) {
            match part {
                Name::Module { name, .. } => names.module = Some(name.to_string()),
                Name::Function(named) => {
                    for func in named.into_iter().map_while(Result::ok) {
                        if funcs.contains(&func.index) {
                            names.funcs.insert(func.index, func.name.to_string());
                        }
                    }
                }
                _ => {}
            }
        }
        names
    }
}
