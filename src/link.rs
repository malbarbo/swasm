//! What gives each import of a module that is being loaded.

use crate::error::{Error, Failure};
use crate::host::{Bound, ValType};
use crate::process::{FuncType, LoadedModule};

/// What gives the imports of a module.
pub(crate) enum Origins<'a> {
    /// The host gives them all.
    Host,
    /// One for each import, in the order of the module, where `None` is the host.
    Each(Vec<Option<Origin<'a>>>),
}

/// An export of an earlier instance.
pub(crate) struct Origin<'a> {
    pub module: &'a LoadedModule,
    pub export: &'a str,
}

/// A function that the host gives. The C gives its pointer back in each call.
pub(crate) struct Provided {
    pub module: String,
    pub name: String,
    pub params: &'static [ValType],
    pub results: &'static [ValType],
    pub function: Bound,
}

/// An import that the C asks for.
pub(crate) struct Request<'a> {
    /// Its place in the module.
    pub index: usize,
    /// How many imports the module has.
    pub count: usize,
    pub module: &'a str,
    pub name: &'a str,
    /// The type of a function, or `None` if it is not one.
    pub func: Option<FuncType<'a>>,
}

/// The value of an import.
pub(crate) enum Value<'a> {
    Export(&'a Origin<'a>),
    Function(&'a Provided),
    /// The function of the WASI of the C with the names of the import, if it has it.
    Wasi,
}

/// Why the C did not load a module.
pub(crate) enum LoadFailure {
    /// The last import that it asked for has no value.
    NoImport,
    /// The value of the last import that it asked for has another type.
    ImportType,
    Other(Failure),
}

/// Gives the imports of a module, and keeps what is wrong with one.
pub(crate) struct Linker<'a> {
    origins: Origins<'a>,
    provided: &'a [Provided],
    has_wasi: bool,
    /// The names of the last import that the C asked for.
    last: Option<(String, String)>,
    /// Why it has no value, if the C can not say it.
    refused: Option<Error>,
}

impl<'a> Linker<'a> {
    /// What the host gives is one of `provided`, or of WASI if `has_wasi`.
    pub fn new(origins: Origins<'a>, provided: &'a [Provided], has_wasi: bool) -> Linker<'a> {
        Linker {
            origins,
            provided,
            has_wasi,
            last: None,
            refused: None,
        }
    }

    /// The value of the next import, or `None` to refuse the module.
    pub fn value(&mut self, import: &Request<'_>) -> Option<Value<'_>> {
        self.last = Some((import.module.to_string(), import.name.to_string()));
        if let Origins::Each(origins) = &self.origins {
            if origins.len() != import.count {
                self.refused = Some(wrong_count(origins.len(), import.count));
                return None;
            }
            if let Some(origin) = &origins[import.index] {
                return Some(Value::Export(origin));
            }
        }
        let given = self.provided.iter().find(|given| {
            (given.module.as_str(), given.name.as_str()) == (import.module, import.name)
        });
        match (given, &import.func) {
            (Some(given), Some(func)) if func.is(given.params, given.results) => {
                Some(Value::Function(given))
            }
            (Some(_), _) => {
                self.refused = Some(self.another_type());
                None
            }
            (None, Some(_)) if self.has_wasi => Some(Value::Wasi),
            (None, _) => None,
        }
    }

    /// What the load of the module gave.
    pub fn finish<T>(self, loaded: Result<T, LoadFailure>) -> Result<T, Error> {
        Err(match (loaded, &self.origins) {
            // With no import, the C asked for nothing that could say it.
            (Ok(_), Origins::Each(origins)) if self.last.is_none() && !origins.is_empty() => {
                wrong_count(origins.len(), 0)
            }
            (Ok(loaded), _) => return Ok(loaded),
            (Err(LoadFailure::NoImport), _) => self.refused.unwrap_or_else(|| {
                let (module, name) = self.last.expect("the C asked for an import");
                Error::NoImport { module, name }
            }),
            (Err(LoadFailure::ImportType), _) => self.another_type(),
            (Err(LoadFailure::Other(failure)), _) => {
                failure.into_error(|exception| Error::Invalid(exception.text))
            }
        })
    }

    /// What to say of the last import, whose value is not of its type.
    fn another_type(&self) -> Error {
        let (module, name) = self.last.as_ref().expect("the C asked for an import");
        Error::Invalid(format!("the import `{module}.{name}` has another type"))
    }
}

fn wrong_count(given: usize, imports: usize) -> Error {
    Error::Invalid(format!("{given} values for {imports} imports"))
}
