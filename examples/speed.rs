//! Prints the time of what a language does most: calls, loops, objects, and the
//! calls and the instantiations of a session. The machine has to be quiet.

use std::error::Error;
use std::time::{Duration, Instant};

use swasm::{Options, Session};

const CODE: &str = r#"(module
    (type $node (struct (field i32) (field (ref null eq))))
    (func $fib (param $n i32) (result i32)
        (if (result i32) (i32.lt_s (local.get $n) (i32.const 2))
            (then (local.get $n))
            (else (i32.add
                (call $fib (i32.sub (local.get $n) (i32.const 1)))
                (call $fib (i32.sub (local.get $n) (i32.const 2)))))))
    (func (export "calls") (drop (call $fib (i32.const 32))))
    (func (export "loop") (local $i i32) (local $x i64)
        (loop $next
            (local.set $x (i64.xor (i64.mul (local.get $x) (i64.const 31))
                (i64.extend_i32_u (local.get $i))))
            (local.set $i (i32.add (local.get $i) (i32.const 1)))
            (br_if $next (i32.lt_u (local.get $i) (i32.const 20000000)))))
    (func (export "objects") (local $i i32) (local $kept (ref null $node))
        (loop $next
            (local.set $kept (struct.new $node (local.get $i) (ref.i31 (local.get $i))))
            (local.set $i (i32.add (local.get $i) (i32.const 1)))
            (br_if $next (i32.lt_u (local.get $i) (i32.const 5000000)))))
    (memory (export "memory") 1)
    (func (export "grow") (local $i i32)
        (loop $next
            (if (i32.eq (memory.grow (i32.const 1)) (i32.const -1)) (then unreachable))
            (local.set $i (i32.add (local.get $i) (i32.const 1)))
            (br_if $next (i32.lt_u (local.get $i) (i32.const 1024)))))
    (func (export "nothing")))"#;

/// The least time of `runs` runs of `f`.
fn least(
    runs: u32,
    mut f: impl FnMut() -> Result<(), swasm::Error>,
) -> Result<Duration, swasm::Error> {
    let mut least = Duration::MAX;
    for _ in 0..runs {
        let start = Instant::now();
        f()?;
        least = least.min(start.elapsed());
    }
    Ok(least)
}

fn main() -> Result<(), Box<dyn Error>> {
    let mut session = Session::new(Options::default())?;
    session.start();
    let code = session.instantiate(&wat::parse_str(CODE)?, &[])?;
    let export = |name: &str| session.export(code, name).ok_or(format!("no {name}"));
    let [calls, turns, objects, grow, nothing] = [
        export("calls")?,
        export("loop")?,
        export("objects")?,
        export("grow")?,
        export("nothing")?,
    ];
    println!(
        "fib(32)                    {:.1?}",
        least(7, || session.call(&calls))?
    );
    println!(
        "20 million turns of a loop {:.1?}",
        least(7, || session.call(&turns))?
    );
    println!(
        "5 million struct.new       {:.1?}",
        least(7, || session.call(&objects))?
    );
    let time = least(1, || session.call(&grow))?;
    println!("1024 memory.grow of a page {time:.1?}");
    let many = |time: Duration| time / 200;
    let time = least(15, || (0..200).try_for_each(|_| session.call(&nothing)))?;
    println!("a call of the session      {:.1?}", many(time));
    let starts = wat::parse_str("(module (func $f) (start $f))")?;
    let time = least(15, || {
        (0..200).try_for_each(|_| session.instantiate(&starts, &[]).map(drop))
    })?;
    println!("an instantiation           {:.1?}", many(time));
    Ok(())
}
