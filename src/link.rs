//! What gives each import of a module that is being loaded.

use crate::error::{Error, Failure};
use crate::host::ValType;
use crate::process::{Attachment, LoadedModule};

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

/// A function that the host gives.
pub(crate) struct Provided {
    pub module: String,
    pub name: String,
    pub params: &'static [ValType],
    pub results: &'static [ValType],
    pub attachment: Attachment,
}

/// An import that the C asks for.
pub(crate) struct Request<'a> {
    /// How many imports the module has.
    pub count: usize,
    pub module: &'a str,
    pub name: &'a str,
    /// The type of a function, or `None` if it is not one.
    pub func: Option<FuncType>,
}

/// The types of the parameters and of the results, where `None` is one that no
/// function of the host has.
pub(crate) struct FuncType {
    pub params: Vec<Option<ValType>>,
    pub results: Vec<Option<ValType>>,
}

impl FuncType {
    fn is(&self, params: &[ValType], results: &[ValType]) -> bool {
        let same = |types: &[Option<ValType>], others: &[ValType]| {
            types.iter().copied().eq(others.iter().copied().map(Some))
        };
        same(&self.params, params) && same(&self.results, results)
    }
}

/// The value of an import.
pub(crate) enum Value<'a> {
    Export(&'a Origin<'a>),
    Function(&'a Attachment),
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
    /// How many imports the C asked for.
    asked: usize,
    /// The names of the last of them.
    last: (String, String),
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
            asked: 0,
            last: Default::default(),
            refused: None,
        }
    }

    /// The value of the next import, or `None` to refuse the module.
    pub fn value(&mut self, import: &Request<'_>) -> Option<Value<'_>> {
        let index = self.asked;
        self.asked += 1;
        self.last = (import.module.to_string(), import.name.to_string());
        if let Origins::Each(origins) = &self.origins {
            if origins.len() != import.count {
                self.refused = Some(wrong_count(origins.len(), import.count));
                return None;
            }
            if let Some(origin) = &origins[index] {
                return Some(Value::Export(origin));
            }
        }
        let given = self.provided.iter().find(|given| {
            (given.module.as_str(), given.name.as_str()) == (import.module, import.name)
        });
        match (given, &import.func) {
            (Some(given), Some(func)) if func.is(given.params, given.results) => {
                Some(Value::Function(&given.attachment))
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
        let failure = match loaded {
            Ok(loaded) => {
                // The C asks for nothing if there is no import.
                return match &self.origins {
                    Origins::Each(origins) if origins.len() != self.asked => {
                        Err(wrong_count(origins.len(), self.asked))
                    }
                    Origins::Each(_) | Origins::Host => Ok(loaded),
                };
            }
            Err(failure) => failure,
        };
        Err(match failure {
            LoadFailure::NoImport => self.refused.unwrap_or(Error::NoImport {
                module: self.last.0,
                name: self.last.1,
            }),
            LoadFailure::ImportType => self.another_type(),
            LoadFailure::Other(failure) => {
                failure.into_error(|exception| Error::Invalid(exception.text))
            }
        })
    }

    /// What to say of the last import, whose value is not of its type.
    fn another_type(&self) -> Error {
        let (module, name) = &self.last;
        Error::Invalid(format!("the import `{module}.{name}` has another type"))
    }
}

fn wrong_count(given: usize, imports: usize) -> Error {
    Error::Invalid(format!("{given} values for {imports} imports"))
}
