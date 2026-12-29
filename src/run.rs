//! The code that runs: what the functions of the host know of it, the calls that
//! fail, and the stop that comes from another thread.
#![expect(unsafe_code, reason = "calls the C functions, which call back")]

use std::cell::RefCell;
use std::ffi::{CStr, c_void};
use std::ptr::null;
use std::rc::Rc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, PoisonError};

use crate::error::{Error, Trap, TrapKind, UNCAUGHT};
use crate::ffi::{self, CallFrame, ExecEnv};
use crate::frames::{Call, NameSections, frames};
use crate::host::{Bound, Exit};
use crate::instance::{Env, exception};
use crate::process::{Attachment, ErrorText};

/// What the functions of the host know of the code that runs.
pub(crate) struct State {
    stop: Arc<AtomicBool>,
    running: Arc<Running>,
    name_sections: Rc<NameSections>,
    /// The code was told of a stop.
    interrupted: bool,
    /// The code that ended the run.
    exit: Option<i32>,
    /// The calls that were running when one last failed, innermost first.
    calls: Vec<Call>,
    /// `calls` are of a trap, which ends all the code, so the calls that fail
    /// after it have less to tell.
    settled: bool,
}

thread_local! {
    /// The state of the code that runs on this thread. The C runs a start
    /// function in an `ExecEnv` of its own, which could not say whose it is.
    static STATE: RefCell<Option<State>> = const { RefCell::new(None) };
}

/// Calls `f` with the state of the code that runs. Only what that code calls
/// calls this one, so there is a state.
fn with_state<T>(f: impl FnOnce(&mut State) -> T) -> T {
    STATE.with_borrow_mut(|state| f(state.as_mut().expect("code that runs")))
}

impl State {
    pub fn new(
        stop: Arc<AtomicBool>,
        running: Arc<Running>,
        name_sections: Rc<NameSections>,
    ) -> State {
        State {
            stop,
            running,
            name_sections,
            interrupted: false,
            exit: None,
            calls: Vec::new(),
            settled: false,
        }
    }

    /// Runs `f`, which runs code of the modules: what it returns, and what the
    /// functions of the host kept. A function of the host can run other code, whose
    /// state takes the place of this one until it ends.
    pub fn during<R>(self, f: impl FnOnce() -> R) -> (R, State) {
        let outer = STATE.replace(Some(self));
        let result = f();
        let state = STATE.replace(outer).expect("the state of this call");
        (result, state)
    }

    /// The code that ended the run, if one did.
    pub fn exit(&self) -> Option<i32> {
        self.exit
    }

    /// How the code that `exception` stopped ended.
    pub fn ended(&self, exception: String) -> Error {
        if let Some(code) = self.exit {
            return Error::Exit(code);
        }
        let kind = match TrapKind::of(&exception) {
            // The code stops itself with `unreachable` when it is told of a stop.
            TrapKind::Unreachable if self.interrupted => TrapKind::Interrupt,
            kind => kind,
        };
        Error::Trap(self.trap(kind, exception))
    }

    fn trap(&self, kind: TrapKind, message: String) -> Trap {
        Trap {
            kind,
            message,
            frames: frames(&self.name_sections, &self.calls),
        }
    }

    /// Whether a stop was asked for, which the code is now told.
    fn stop_asked(&mut self) -> bool {
        self.interrupted |= self.stop.load(Ordering::Relaxed);
        self.interrupted
    }
}

/// The call that runs, for the thread that stops it. The thread of the code takes
/// the lock only before and after a call, and never in a function that the call
/// calls, since the stop waits for locks of the C with this one taken.
#[derive(Default)]
pub(crate) struct Running {
    env: Mutex<Option<RunningEnv>>,
    /// A stop came to this call.
    struck: AtomicBool,
}

/// The `ExecEnv` of a call.
struct RunningEnv(*mut ExecEnv);

// SAFETY: another thread only gives it to `wasm_cluster_set_exception`, which
// takes the locks of the C for that.
unsafe impl Send for RunningEnv {}

/// The exception of a stop.
const STRUCK: &CStr = c"stopped";

impl Running {
    pub fn begin(&self, env: &Env) {
        *self.env.lock().unwrap_or_else(PoisonError::into_inner) = Some(RunningEnv(env.as_ptr()));
    }

    /// Ends what [`Running::begin`] began, before its `Env` goes, and says if a
    /// stop came.
    pub fn end(&self) -> bool {
        *self.env.lock().unwrap_or_else(PoisonError::into_inner) = None;
        // A start function that runs later has no call, and looks at it too.
        self.struck.swap(false, Ordering::Relaxed)
    }

    /// Stops the call, if there is one.
    pub fn strike(&self) {
        let env = self.env.lock().unwrap_or_else(PoisonError::into_inner);
        if let Some(env) = &*env {
            // First, as `catch_overflow` looks at it after it clears an exception.
            self.struck.store(true, Ordering::SeqCst);
            // SAFETY: the `ExecEnv` is alive until `end`, which waits for the
            // lock.
            unsafe { ffi::wasm_cluster_set_exception(env.0, STRUCK.as_ptr()) };
        }
    }
}

/// Calls the function of the host that the module imports, with its arguments in
/// `slots`, where the result goes.
pub(crate) extern "C" fn call_host(env: *mut ExecEnv, slots: *mut u64) {
    // SAFETY: the C gives the `ExecEnv` of the call, whose instance is alive, the
    // attachment of the registration, which lives as long as the module, and 16
    // slots or more.
    let (function, slots) = unsafe {
        let attachment = &*ffi::wasm_runtime_get_function_attachment(env).cast::<Attachment>();
        let slots = std::slice::from_raw_parts_mut(slots, attachment.slots);
        (&attachment.function, slots)
    };
    let ended = match function {
        // SAFETY: the memory does not move or grow before the function returns,
        // since only the modules grow it, and nothing else refers to it.
        Bound::Call(call) => call(unsafe { memory(env) }, slots),
        Bound::StopAsked => {
            slots[0] = with_state(State::stop_asked).into();
            Ok(())
        }
        Bound::CatchOverflow(on_overflow) => {
            let [f, x] = [slots[0], slots[1]].map(|slot| slot as *mut c_void);
            // SAFETY: the `ExecEnv` is that of the call, and the C keeps `f` and
            // `x`, of the types of `HostFunction::catch_overflow`, alive as
            // parameters of the call.
            match unsafe { overflow_of(env, f, x) } {
                Some(trap) => {
                    slots[0] = 1;
                    on_overflow(trap)
                }
                None => {
                    slots[0] = 0;
                    Ok(())
                }
            }
        }
    };
    if let Err(Exit(code)) = ended {
        with_state(|state| state.exit = Some(code));
        // An exception that no `catch` of the module sees.
        // SAFETY: the instance of the `ExecEnv` is alive.
        unsafe {
            ffi::wasm_runtime_set_exception(
                ffi::wasm_runtime_get_module_inst(env),
                c"exit".as_ptr(),
            );
        }
    }
}

/// The memory that the instance of `env` exports as `memory`, or an empty one.
///
/// # Safety
///
/// `env` is that of the call that runs, and nothing else uses the memory while
/// the slice lives.
unsafe fn memory<'a>(env: *mut ExecEnv) -> &'a mut [u8] {
    // SAFETY: the instance of the `ExecEnv` is alive, and the base and the size
    // are those of its memory.
    unsafe {
        let instance = ffi::wasm_runtime_get_module_inst(env);
        let memory = ffi::wasm_runtime_lookup_memory(instance, c"memory".as_ptr());
        if memory.is_null() {
            return &mut [];
        }
        let size = ffi::wasm_memory_get_cur_page_count(memory)
            * ffi::wasm_memory_get_bytes_per_page(memory);
        let base = ffi::wasm_memory_get_base_address(memory);
        if base.is_null() {
            return &mut [];
        }
        std::slice::from_raw_parts_mut(base, size as usize)
    }
}

/// Calls `f` with `x`, and gives the stack overflow that ended the call, if one
/// did. Any other exception stays in the instance.
///
/// # Safety
///
/// `env` is that of the call that runs, `f` is a reference to a function or null,
/// and `x` an `anyref`, and both stay alive.
unsafe fn overflow_of(env: *mut ExecEnv, f: *mut c_void, x: *mut c_void) -> Option<Trap> {
    // SAFETY: by the contract of this function, and the instance of the `ExecEnv`
    // is alive.
    unsafe {
        let instance = ffi::wasm_runtime_get_module_inst(env);
        if f.is_null() {
            ffi::wasm_runtime_set_exception(instance, c"null function reference".as_ptr());
            return None;
        }
        let ty = ffi::wasm_func_obj_get_func_type(f);
        if (
            ffi::wasm_func_type_get_param_count(ty),
            ffi::wasm_func_type_get_result_count(ty),
        ) != (1, 0)
            || ffi::wasm_func_type_get_param_type(ty, 0).value_type != ffi::TYPE_ANYREF
        {
            let message = c"the function to call is not of type [anyref] -> []";
            ffi::wasm_runtime_set_exception(instance, message.as_ptr());
            return None;
        }
        // A reference takes two cells of the stack.
        let x = x as u64;
        let mut cells = [x as u32, (x >> 32) as u32];
        with_state(|state| state.calls.clear());
        if ffi::wasm_runtime_call_func_ref(env, f, cells.len() as u32, cells.as_mut_ptr()) {
            return None;
        }
        let exception = exception(instance).unwrap_or_default();
        if TrapKind::of(&exception) != TrapKind::StackOverflow {
            // The code can still catch an exception that it threw.
            with_state(|state| state.settled = exception != UNCAUGHT);
            return None;
        }
        // By the `ExecEnv`. `wasm_runtime_clear_exception` looks for one of the
        // instance, and can find the one that the C keeps for the calls from other
        // instances. This one would then end at its next jump.
        ffi::wasm_cluster_set_exception(env, null());
        if with_state(|state| state.running.struck.load(Ordering::SeqCst)) {
            // The stop came with the overflow, and was cleared too.
            ffi::wasm_cluster_set_exception(env, STRUCK.as_ptr());
            return None;
        }
        // The C says nothing of a call that had no stack for its first frame.
        if with_state(|state| state.calls.is_empty()) {
            record_failed_call(env);
        }
        Some(with_state(|state| {
            state.trap(TrapKind::StackOverflow, exception)
        }))
    }
}

/// How many calls a [`Trap`] has. Without a limit, each stack overflow that is
/// caught would copy a stack with hundreds of thousands.
pub(crate) const MAX_FRAMES: usize = 1024;

/// Keeps the calls that were running when one from the host ended with an
/// exception. The C calls it with the frames still there.
pub(crate) extern "C" fn record_failed_call(env: *mut ExecEnv) {
    with_state(|state| {
        if state.settled {
            return;
        }
        let mut frames = vec![CallFrame::default(); MAX_FRAMES];
        let mut error = ErrorText::new();
        // SAFETY: the C gives the `ExecEnv` of the call that failed, and the
        // buffers have the sizes given. The instance of a frame is alive.
        unsafe {
            let count = ffi::wasm_copy_callstack(
                env,
                frames.as_mut_ptr(),
                MAX_FRAMES as u32,
                0,
                error.as_mut_ptr(),
                ErrorText::SIZE,
            );
            state.calls = frames[..count as usize]
                .iter()
                .map(|frame| Call {
                    module: ffi::wasm_runtime_get_module(frame.instance),
                    func: frame.func_index,
                })
                .collect();
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_unreachable_is_an_interrupt_only_after_the_code_was_told_of_a_stop() {
        let kind = |state: &State| match state.ended("unreachable".to_string()) {
            Error::Trap(trap) => trap.kind,
            other => panic!("not a trap: {other:?}"),
        };
        let stop = Arc::new(AtomicBool::new(true));
        let mut state = State::new(stop, Arc::default(), Rc::default());
        assert_eq!(kind(&state), TrapKind::Unreachable);
        assert!(state.stop_asked());
        assert_eq!(kind(&state), TrapKind::Interrupt);
    }
}
