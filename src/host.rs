//! The functions that the host gives to the modules.
//!
//! The type of a function in wasm comes from its type in Rust, so the two can
//! not differ.

use std::cell::RefCell;
use std::fmt;
use std::rc::Rc;

use crate::error::Trap;

/// The error with which a function of the host ends the code, as
/// [`Error::Exit`](crate::Error::Exit).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Exit(pub i32);

/// A type of the values that go to a function of the host and come from it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ValType {
    I32,
    I64,
    F32,
    F64,
    FuncRef,
    AnyRef,
}

/// A function that a module can import, which sees the state `T` of the
/// [`Session`](crate::Session) or of the [`Program`](crate::Program).
pub struct HostFunction<T> {
    pub(crate) module: String,
    pub(crate) name: String,
    pub(crate) params: &'static [ValType],
    pub(crate) results: &'static [ValType],
    bind: Box<Bind<T>>,
}

/// Gives what the function does over a state, without the type of it.
type Bind<T> = dyn FnOnce(Rc<RefCell<T>>) -> Bound;

impl<T: 'static> HostFunction<T> {
    /// The function `name` of the module `module`, which calls `f` with the
    /// memory that the instance exports as `memory`, the state, and the arguments
    /// in a tuple. The memory is empty if the instance has none. A panic of `f`
    /// ends the process.
    pub fn new<P: Params, R: HostResult>(
        module: impl Into<String>,
        name: impl Into<String>,
        f: impl Fn(&mut [u8], &mut T, P) -> Result<R, Exit> + 'static,
    ) -> HostFunction<T> {
        HostFunction {
            module: module.into(),
            name: name.into(),
            params: P::TYPES,
            results: R::TYPES,
            bind: Box::new(|state| {
                Bound::Call(Box::new(move |memory, slots| {
                    let result = f(memory, &mut state.borrow_mut(), P::read(slots))?;
                    if let (Some(slot), Some(value)) = (slots.first_mut(), result.slot()) {
                        *slot = value;
                    }
                    Ok(())
                }))
            }),
        }
    }

    /// A function `[] -> [i32]` that answers 1 if a stop was asked for, and 0 if
    /// not. An `unreachable` of the code after a 1 is a
    /// [`TrapKind::Interrupt`](crate::TrapKind::Interrupt).
    pub fn stop_asked(module: impl Into<String>, name: impl Into<String>) -> HostFunction<T> {
        HostFunction {
            module: module.into(),
            name: name.into(),
            params: &[],
            results: &[ValType::I32],
            bind: Box::new(|_| Bound::StopAsked),
        }
    }

    /// A function `[funcref anyref] -> [i32]` that calls the first argument, of
    /// type `[anyref] -> []`, with the second one. It answers 0, or 1 if a stack
    /// overflow ended the call. `on_overflow` gets that overflow first, and its
    /// `Err` ends the code. Anything else that ends the call also ends the code
    /// that called this function, but for an exception that it catches.
    pub fn catch_overflow(
        module: impl Into<String>,
        name: impl Into<String>,
        on_overflow: impl Fn(&mut T, Trap) -> Result<(), Exit> + 'static,
    ) -> HostFunction<T> {
        HostFunction {
            module: module.into(),
            name: name.into(),
            params: &[ValType::FuncRef, ValType::AnyRef],
            results: &[ValType::I32],
            bind: Box::new(|state| {
                Bound::CatchOverflow(Box::new(move |trap| {
                    on_overflow(&mut state.borrow_mut(), trap)
                }))
            }),
        }
    }

    /// The module that an import of this function names.
    pub fn module(&self) -> &str {
        &self.module
    }

    /// The name that an import of this function has.
    pub fn name(&self) -> &str {
        &self.name
    }

    /// The function over `state`, without the type of it.
    pub(crate) fn bind(self, state: Rc<RefCell<T>>) -> Bound {
        (self.bind)(state)
    }
}

impl<T> fmt::Debug for HostFunction<T> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "HostFunction({}.{})", self.module, self.name)
    }
}

/// What a function does, with its state.
pub(crate) enum Bound {
    /// Takes the memory, and a slot for each argument, or one if there is none.
    /// The result goes into the first.
    Call(Box<BoundCall>),
    StopAsked,
    CatchOverflow(Box<BoundOnOverflow>),
}

type BoundCall = dyn Fn(&mut [u8], &mut [u64]) -> Result<(), Exit>;
type BoundOnOverflow = dyn Fn(Trap) -> Result<(), Exit>;

mod sealed {
    pub trait Sealed {}
}
use sealed::Sealed;

/// A number of wasm.
pub trait Number: Sealed + Copy {
    #[doc(hidden)]
    const TYPE: ValType;
    #[doc(hidden)]
    fn from_slot(slot: u64) -> Self;
    #[doc(hidden)]
    fn to_slot(self) -> u64;
}

macro_rules! numbers {
    ($($number:ty, $ty:ident, |$slot:ident| $from:expr, |$value:ident| $to:expr;)*) => {$(
        impl Sealed for $number {}
        impl Number for $number {
            const TYPE: ValType = ValType::$ty;
            fn from_slot($slot: u64) -> $number { $from }
            fn to_slot(self) -> u64 { let $value = self; $to }
        }
        impl HostResult for $number {
            const TYPES: &'static [ValType] = &[ValType::$ty];
            fn slot(self) -> Option<u64> { Some(self.to_slot()) }
        }
    )*};
}
numbers! {
    i32, I32, |slot| slot as i32, |value| u64::from(value as u32);
    i64, I64, |slot| slot as i64, |value| value as u64;
    f32, F32, |slot| f32::from_bits(slot as u32), |value| u64::from(value.to_bits());
    f64, F64, |slot| f64::from_bits(slot), |value| value.to_bits();
}

/// What a [`HostFunction`] returns: a [`Number`], or `()`.
pub trait HostResult: Sealed {
    #[doc(hidden)]
    const TYPES: &'static [ValType];
    #[doc(hidden)]
    fn slot(self) -> Option<u64>;
}

impl HostResult for () {
    const TYPES: &'static [ValType] = &[];
    fn slot(self) -> Option<u64> {
        None
    }
}

/// The parameters of a [`HostFunction`]: a tuple of up to 8 [`Number`]s.
pub trait Params: Sealed {
    #[doc(hidden)]
    const TYPES: &'static [ValType];
    #[doc(hidden)]
    fn read(slots: &[u64]) -> Self;
}

// Also what a function with no result returns.
impl Sealed for () {}
impl Params for () {
    const TYPES: &'static [ValType] = &[];
    fn read(_: &[u64]) {}
}

macro_rules! params {
    ($($param:ident $index:tt),*) => {
        impl<$($param: Number),*> Sealed for ($($param,)*) {}
        impl<$($param: Number),*> Params for ($($param,)*) {
            const TYPES: &'static [ValType] = &[$($param::TYPE),*];
            fn read(slots: &[u64]) -> Self {
                ($($param::from_slot(slots[$index]),)*)
            }
        }
    };
}
params!(A 0);
params!(A 0, B 1);
params!(A 0, B 1, C 2);
params!(A 0, B 1, C 2, D 3);
params!(A 0, B 1, C 2, D 3, E 4);
params!(A 0, B 1, C 2, D 3, E 4, F 5);
params!(A 0, B 1, C 2, D 3, E 4, F 5, G 6);
params!(A 0, B 1, C 2, D 3, E 4, F 5, G 6, H 7);

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_function_says_its_module_and_its_name() {
        for function in [
            HostFunction::new("m", "f", |_, (): &mut (), ()| Ok(())),
            HostFunction::stop_asked("m", "f"),
            HostFunction::catch_overflow("m", "f", |(), _| Ok(())),
        ] {
            assert_eq!((function.module(), function.name()), ("m", "f"));
        }
    }
}
