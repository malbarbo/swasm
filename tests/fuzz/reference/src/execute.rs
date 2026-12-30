//! What a module does in wasmtime, in the text that `engine.c` writes.

use std::fmt::Write as _;
use std::sync::LazyLock;

use wasmtime::{
    AnyRef, Collector, Config, Engine, Error, Extern, Func, GcHeapOutOfMemory, Global, Instance,
    Memory, Module, OptLevel, Ref, Rooted, StorageType, Store, Table, ThrownException, Trap, Val,
    ValType,
};

/// As in `engine.c`.
const MAX_ELEMENTS: usize = 16;

/// Half of what the main thread of a process has.
const STACK_SIZE: usize = 4 << 20;

static ENGINE: LazyLock<Engine> = LazyLock::new(|| {
    let mut config = Config::new();
    config
        .wasm_gc(true)
        .wasm_function_references(true)
        .wasm_exceptions(true)
        .wasm_tail_call(true)
        .wasm_extended_const(true)
        // Most of the time is to compile.
        .cranelift_opt_level(OptLevel::None)
        // The default one takes 14 ms to start.
        .collector(Collector::Null)
        .gc_heap_reservation(0)
        .gc_heap_reservation_for_growth(0)
        .gc_heap_guard_size(0)
        .memory_reservation(0)
        .memory_reservation_for_growth(0)
        .memory_guard_size(0)
        .memory_init_cow(false)
        // The sanitizers and libFuzzer have the signals.
        .signals_based_traps(false)
        .concurrency_support(false)
        .max_wasm_stack(STACK_SIZE)
        // Not used, but it can not be less.
        .async_stack_size(STACK_SIZE);
    Engine::new(&config).expect("the options are right")
});

/// The word of `engine.c` for a trap. The message of one that it does not have makes
/// a finding, as no record of `engine.c` has it.
fn trap_of(error: &Error) -> String {
    if error.is::<ThrownException>() {
        return "exception".to_string();
    }
    if error.is::<GcHeapOutOfMemory<()>>() {
        return "no memory".to_string();
    }
    let word = match error.downcast_ref::<Trap>() {
        Some(Trap::UnreachableCodeReached) => "unreachable",
        Some(Trap::IntegerDivisionByZero) => "divide by zero",
        Some(Trap::IntegerOverflow) => "integer overflow",
        Some(Trap::BadConversionToInteger) => "invalid conversion",
        Some(Trap::MemoryOutOfBounds) => "out of memory bounds",
        Some(Trap::TableOutOfBounds) => "out of table bounds",
        Some(Trap::IndirectCallToNull) => "uninitialized element",
        Some(Trap::BadSignature) => "type of an indirect call",
        Some(Trap::ArrayOutOfBounds) => "out of array bounds",
        Some(Trap::CastFailure) => "cast",
        Some(Trap::NullReference) => "null",
        Some(Trap::StackOverflow) => "no stack",
        Some(Trap::AllocationTooLarge) => "no memory",
        _ => return format!("{error:#}"),
    };
    word.to_string()
}

/// Writes the record of one instance.
struct Recorder {
    store: Store<()>,
    text: String,
}

impl Recorder {
    fn write(&mut self, text: impl std::fmt::Display) {
        write!(self.text, " {text}").expect("a String takes it");
    }

    /// What is inside an object that is not `open` is not written.
    fn write_value(&mut self, value: &Val, open: bool) {
        match value {
            Val::I32(value) => self.write(value),
            Val::I64(value) => self.write(value),
            Val::F32(bits) if f32::from_bits(*bits).is_nan() => self.write("nan"),
            Val::F32(bits) => self.write(format_args!("f32:{bits:x}")),
            Val::F64(bits) if f64::from_bits(*bits).is_nan() => self.write("nan"),
            Val::F64(bits) => self.write(format_args!("f64:{bits:x}")),
            Val::AnyRef(Some(value)) => self.write_any(value, open),
            Val::FuncRef(Some(_)) => self.write("func"),
            Val::ExternRef(Some(_)) => self.write("extern"),
            Val::ExnRef(Some(_)) => self.write("exn"),
            Val::AnyRef(None) | Val::FuncRef(None) | Val::ExternRef(None) | Val::ExnRef(None) => {
                self.write("null");
            }
            Val::V128(_) | Val::ContRef(_) => todo!("a value of a feature that is off"),
        }
    }

    /// A field or an element, whose type says if it has a sign to extend.
    fn write_inner(&mut self, value: &Val, ty: &StorageType) {
        match (ty, value) {
            (StorageType::I8, Val::I32(value)) => self.write(*value as i8),
            (StorageType::I16, Val::I32(value)) => self.write(*value as i16),
            _ => self.write_value(value, false),
        }
    }

    fn write_any(&mut self, value: &Rooted<AnyRef>, open: bool) {
        const ROOTED: &str = "the store is alive";
        if let Some(value) = value.as_i31(&self.store).expect(ROOTED) {
            self.write(format_args!("i31:{}", value.get_i32()));
        } else if let Some(object) = value.as_struct(&self.store).expect(ROOTED) {
            if !open {
                return self.write("struct");
            }
            self.write("struct(");
            let ty = object.ty(&self.store).expect(ROOTED);
            let fields: Vec<_> = object.fields(&mut self.store).expect(ROOTED).collect();
            for (value, field) in fields.iter().zip(ty.fields()) {
                self.write_inner(value, field.element_type());
            }
            self.write(")");
        } else if let Some(object) = value.as_array(&self.store).expect(ROOTED) {
            if !open {
                return self.write("array");
            }
            let length = object.len(&self.store).expect(ROOTED);
            self.write(format_args!("array:{length}("));
            let ty = object.ty(&self.store).expect(ROOTED).element_type();
            let elements: Vec<_> = (object.elems(&mut self.store).expect(ROOTED))
                .take(MAX_ELEMENTS)
                .collect();
            for value in &elements {
                self.write_inner(value, &ty);
            }
            self.write(")");
        } else {
            self.write("extern");
        }
    }

    fn write_call(&mut self, function: Func) {
        let ty = function.ty(&self.store);
        let arguments: Option<Vec<_>> = (ty.params().enumerate())
            .map(|(position, ty)| argument(position as i32, &ty))
            .collect();
        let Some(arguments) = arguments else {
            return self.write("not called");
        };
        let mut results = vec![Val::I32(0); ty.results().len()];
        match function.call(&mut self.store, &arguments, &mut results) {
            Ok(()) => {
                for value in &results {
                    self.write_value(value, true);
                }
            }
            Err(error) => {
                // Else the next call finds it.
                self.store.take_pending_exception();
                self.write(format_args!("trap: {}", trap_of(&error)));
            }
        }
    }

    fn write_memory(&mut self, memory: Memory) {
        let mut hash = 0xcbf2_9ce4_8422_2325_u64;
        let (words, _) = memory.data(&self.store).as_chunks();
        for (index, word) in words.iter().enumerate() {
            let word = u64::from_le_bytes(*word);
            if word != 0 {
                hash = (hash ^ word ^ (index as u64 * 8)).wrapping_mul(0x100_0000_01b3);
            }
        }
        let pages = memory.size(&self.store);
        self.write(format_args!("{pages} pages, {hash:x}"));
    }

    fn write_table(&mut self, table: Table) {
        let size = table.size(&self.store);
        self.write(format_args!("{size} elements"));
        for index in 0..size.min(MAX_ELEMENTS as u64) {
            let element = table
                .get(&mut self.store, index)
                .expect("it is in the table");
            let value = match element {
                Ref::Any(value) => Val::AnyRef(value),
                Ref::Extern(value) => Val::ExternRef(value),
                Ref::Func(value) => Val::FuncRef(value),
                Ref::Exn(value) => Val::ExnRef(value),
            };
            self.write_value(&value, true);
        }
    }

    fn write_event(&mut self, name: &str, index: usize, write: impl FnOnce(&mut Self)) {
        write!(self.text, "{name} {index}:").expect("a String takes it");
        write(self);
        self.text.push('\n');
    }

    fn write_instance(&mut self, exports: &[Extern], fuel: Option<(Global, i32)>) {
        for (index, export) in exports.iter().enumerate() {
            if let Extern::Func(function) = export {
                if let Some((global, fuel)) = fuel {
                    global
                        .set(&mut self.store, Val::I32(fuel))
                        .expect("the fuel is an i32 that changes");
                }
                self.write_event("function", index, |this| this.write_call(*function));
            }
        }
        for (index, export) in exports.iter().enumerate() {
            match export {
                Extern::Global(global) => self.write_event("global", index, |this| {
                    let value = global.get(&mut this.store);
                    this.write_value(&value, true);
                }),
                Extern::Memory(memory) => {
                    self.write_event("memory", index, |this| this.write_memory(*memory));
                }
                Extern::Table(table) => {
                    self.write_event("table", index, |this| this.write_table(*table));
                }
                _ => {}
            }
        }
    }
}

/// The argument of `engine.c` for a parameter, or `None` if it can not be null.
fn argument(position: i32, ty: &ValType) -> Option<Val> {
    Some(match ty {
        ValType::I32 => Val::I32(position * 7 - 3),
        ValType::I64 => Val::I64(i64::from(position) * 1_000_000_007 - 5),
        ValType::F32 => Val::F32((position as f32 * 1.5 - 1.0).to_bits()),
        ValType::F64 => Val::F64((f64::from(position) * 2.25 - 1.0).to_bits()),
        ValType::Ref(ty) if ty.is_nullable() => Val::null_ref(ty.heap_type()),
        ValType::Ref(_) => return None,
        ValType::V128 => todo!("a value of a feature that is off"),
    })
}

/// The record of a module. If its last export is a mutable i32, that is the fuel,
/// which each call starts with.
pub fn execute(module: &[u8], fuel: i32) -> String {
    let module = match Module::new(&ENGINE, module) {
        Ok(module) => module,
        Err(error) => return format!("load: {error:#}\n"),
    };
    let mut store = Store::new(&ENGINE, ());
    let instance = match Instance::new(&mut store, &module, &[]) {
        Ok(instance) => instance,
        Err(error) => return format!("instantiation: {}\n", trap_of(&error)),
    };
    // In the order of the module, which that of the instance is not.
    let names: Vec<_> = module.exports().map(|export| export.name()).collect();
    let mut exports: Vec<_> = (names.iter())
        .map(|name| (instance.get_export(&mut store, name)).expect("the module has it"))
        .collect();
    let fuel = match exports.last() {
        Some(Extern::Global(global)) => {
            let ty = global.ty(&store);
            (ty.content().is_i32() && ty.mutability().is_var()).then_some((*global, fuel))
        }
        _ => None,
    };
    if fuel.is_some() {
        exports.pop();
    }
    let mut recorder = Recorder {
        store,
        text: String::new(),
    };
    recorder.write_instance(&exports, fuel);
    recorder.text
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_a_mutable_i32_is_the_fuel() {
        for (global, value) in [
            ("i32 (i32.const 7)", "7"),
            ("(mut i64) (i64.const 7)", "7"),
            ("(mut anyref) (ref.null any)", "null"),
        ] {
            let text = format!(r#"(module (func (export "f")) (global (export "g") {global}))"#);
            let module = wat::parse_str(text).expect("it is right");
            assert_eq!(
                execute(&module, 1000),
                format!("function 0:\nglobal 1: {value}\n")
            );
        }
    }

    #[test]
    fn a_record_has_the_words_of_engine_c() {
        let module = wat::parse_str(
            r#"(module
              (type $s (struct (field i8) (field (ref null $s)) (field f32)))
              (type $a (array i16))
              (global $fuel (mut i32) (i32.const 0))
              (memory (export "m") 1)
              (data (i32.const 8) "\01")
              (table (export "t") 2 funcref)
              (elem (i32.const 1) func $f)
              (func $f (export "f") (param i32 i64 anyref) (result i32 i64 i32 anyref)
                (local.get 0) (local.get 1) (global.get $fuel) (local.get 2))
              (func (export "refs") (result (ref $s) (ref $a) anyref externref funcref)
                (struct.new $s (i32.const 0xff) (struct.new_default $s) (f32.const nan))
                (array.new $a (i32.const 0x8000) (i32.const 2))
                (ref.i31 (i32.const -1))
                (extern.convert_any (ref.i31 (i32.const 1)))
                (ref.func $f))
              (func (export "not called") (param (ref $s)))
              (func (export "trap") (unreachable))
              (global (export "g") f64 (f64.const 1))
              (export "fuel" (global $fuel)))"#,
        )
        .expect("it is right");
        // The hash of one word with 1 at 8
        let hash = (0xcbf2_9ce4_8422_2325_u64 ^ 1 ^ 8).wrapping_mul(0x100_0000_01b3);
        assert_eq!(
            execute(&module, 1000),
            format!(
                "function 2: -3 1000000002 1000 null\n\
                 function 3: struct( -1 struct nan ) array:2( -32768 -32768 ) \
                 i31:-1 extern func\n\
                 function 4: not called\n\
                 function 5: trap: unreachable\n\
                 memory 0: 1 pages, {hash:x}\n\
                 table 1: 2 elements null func\n\
                 global 6: f64:3ff0000000000000\n"
            )
        );
    }
}
