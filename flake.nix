{
  description = "The tools that build and check swasm";

  # A stable release, locked by flake.lock.
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.05";

  # The Rust of nixpkgs has no standard library for musl.
  inputs.rust-overlay = {
    url = "github:oxalica/rust-overlay";
    inputs.nixpkgs.follows = "nixpkgs";
  };

  # Only the compiler for aarch64, which the cache of the release above does not
  # have.
  inputs.nixpkgs-aarch64.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs =
    {
      nixpkgs,
      nixpkgs-aarch64,
      rust-overlay,
      ...
    }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs {
        inherit system;
        overlays = [ rust-overlay.overlays.default ];
      };

      rustWithCC = pkgs.rust-bin.stable."1.100.1".default.override {
        extensions = [
          "clippy"
          # the llvm-cov and llvm-profdata of the LLVM of this rustc, for
          # tests/check.py --coverage
          "llvm-tools"
          "rustfmt"
        ];
        targets = [
          "x86_64-unknown-linux-musl"
          "aarch64-unknown-linux-musl"
          "wasm32-unknown-unknown" # a part of sgleam
          "x86_64-pc-windows-gnu"
        ];
      };
      # It brings the default GCC of nixpkgs, which would come before the one of
      # the shell.
      rust = rustWithCC.overrideAttrs {
        depsHostHostPropagated = [ ];
        propagatedBuildInputs = [ ];
      };

      # Not in the PATH, where its variables would reach the compiler of glibc.
      muslX86 = "${pkgs.pkgsMusl.stdenv.cc}/bin/cc";
      muslArm =
        let
          inherit (nixpkgs-aarch64.legacyPackages.${system}.pkgsCross.aarch64-multiplatform-musl.stdenv) cc;
        in
        "${cc}/bin/${cc.targetPrefix}cc";

      # The format check calls these two by the names of version 21.
      # Scripts, not links: nixpkgs' clang-format finds its binary by the
      # name it was called with.
      clangFormat21 = pkgs.runCommand "clang-format-21" { } ''
        mkdir -p $out/bin
        for tool in clang-format git-clang-format; do
          printf '#!${pkgs.runtimeShell}\nexec %s "$@"\n' ${pkgs.llvmPackages_21.clang-tools}/bin/$tool > $out/bin/$tool-21
          chmod +x $out/bin/$tool-21
        done
      '';

      # The C fixtures of the unit tests are built with wasi-sdk: its
      # release, with its binaries pointed at nixpkgs' glibc.
      wasiSdk = pkgs.stdenv.mkDerivation {
        pname = "wasi-sdk";
        version = "22.0";
        src = pkgs.fetchurl {
          url = "https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-22/wasi-sdk-22.0-linux.tar.gz";
          hash = "sha256-+ka48bUXCw/swNr0Z8OfRKbTJrgM7Tg+xFhqULw417g=";
        };
        nativeBuildInputs = [ pkgs.autoPatchelfHook ];
        buildInputs = [
          pkgs.stdenv.cc.cc.lib
          pkgs.zlib
        ];
        installPhase = "cp -r . $out";
        # the release is stripped already
        dontStrip = true;
        # CMake 4 refuses a minimum under 3.5, and its toolchain files ask
        # for 3.4.
        postFixup = ''
          for file in wasi-sdk wasi-sdk-pthread; do
            substituteInPlace $out/share/cmake/$file.cmake --replace-fail \
              "cmake_minimum_required(VERSION 3.4.0)" "cmake_minimum_required(VERSION 3.5)"
          done
        '';
      };

      # ruff and ty from their releases, as a pair. The musl builds are static.
      astralRelease =
        {
          name,
          version,
          hash,
        }:
        pkgs.stdenv.mkDerivation {
          pname = name;
          inherit version;
          src = pkgs.fetchurl {
            url = "https://github.com/astral-sh/${name}/releases/download/${version}/${name}-x86_64-unknown-linux-musl.tar.gz";
            inherit hash;
          };
          installPhase = "install -D ${name} $out/bin/${name}";
        };
      ruff = astralRelease {
        name = "ruff";
        version = "0.17.7";
        hash = "sha256-8b4RltZjyny0gJ/bn6FzmYfmtL3lo0s7aZ1IkZnNwhI=";
      };
      ty = astralRelease {
        name = "ty";
        version = "1.4.0";
        hash = "sha256-gOyHkHbCyX8zwZ8iYA6jpgvJv2MXA7600Xv7uP6nywE=";
      };
      default =
        # GCC 14, not nixpkgs' default 15: the speed was measured with it.
        (pkgs.mkShell.override { stdenv = pkgs.gcc14Stdenv; }) {
          # The wrapper's hardening flags change the code of the dispatch
          # loops; the build chooses its own flags.
          hardeningDisable = [ "all" ];

          packages = [
            pkgs.cmake # the build
            pkgs.gnumake # the build
            # the scripts of tests/; gcovr, for check.py --coverage
            (pkgs.python3.withPackages (_: [ pkgs.gcovr ]))
            # the reference interpreter of the GC spec suites
            pkgs.ocaml
            pkgs.dune_3
            pkgs.ocamlPackages.menhir
            # the format check: git clang-format calls clang-format
            pkgs.llvmPackages_21.clang-tools
            clangFormat21
            pkgs.nixfmt # the format check of flake.nix
            pkgs.wabt # wat2wasm, for the spec suites and the .wat of the unit tests
            pkgs.wasm-tools # the GC .wat fixtures of the unit tests
            pkgs.wasmtime # the reference of spython's cases in accept.py
            ruff # the Python checks
            ty
            rust # the crate, and sgleam, which accept.py builds
            # run.py builds its Java load with javac and counts its
            # instructions with perf
            pkgs.jdk25
            pkgs.perf
            pkgs.hyperfine # measures by hand
            # tests/spec/run.py fetches the repositories of the proposals
            pkgs.git
            pkgs.curl
            pkgs.cacert
          ];

          # FindWASISDK.cmake reads it before it looks in /opt.
          WASI_SDK_DIR = "${wasiSdk}";

          # tests/check.py builds the tests of the stack with musl too, whose
          # answer about the stack of the main thread is not glibc's. It has
          # nixpkgs' default GCC, as its GCC 14 has no build in the cache.
          MUSL_CC_DIR = "${pkgs.pkgsMusl.stdenv.cc}/bin";

          # The crate for the static programs of Linux. Without them its build
          # takes the CC of the shell, which is for glibc.
          CC_x86_64_unknown_linux_musl = muslX86;
          CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_LINKER = muslX86;
        };

      # The crate for aarch64, under qemu. A shell of its own, as its compiler is
      # large and only this check needs it.
      aarch64 = pkgs.mkShell {
        packages = [ rust ];
        CC_aarch64_unknown_linux_musl = muslArm;
        CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_LINKER = muslArm;
        CARGO_TARGET_AARCH64_UNKNOWN_LINUX_MUSL_RUNNER = "${pkgs.qemu-user}/bin/qemu-aarch64";
      };

      # The crate for Windows, in Wine. A shell of its own, for the same reason. The
      # releases are for MSVC, whose compiler does not run here: that is in the
      # workflow of GitHub.
      windows =
        let
          inherit (pkgs.pkgsCross.mingwW64) stdenv windows;
          cc = "${stdenv.cc}/bin/${stdenv.cc.targetPrefix}cc";
        in
        pkgs.mkShell {
          packages = [ rust ];
          CC_x86_64_pc_windows_gnu = cc;
          CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER = cc;
          # tests/api/files.rs reads it: what Wine does not do.
          SWASM_IN_WINE = "1";
          # The names of the files of Wine.
          LC_ALL = "C.UTF-8";
          # Rust links the first, and the thread locals of this GCC need the second.
          CARGO_TARGET_X86_64_PC_WINDOWS_GNU_RUSTFLAGS = toString [
            "-Lnative=${windows.pthreads}/lib"
            "-Lnative=${windows.mcfgthreads}/lib"
            "-Clink-args=-l:libmcfgthread.a"
            "-Clink-args=-lntdll"
            "-Clink-args=-lkernel32"
          ];
          CARGO_TARGET_X86_64_PC_WINDOWS_GNU_RUNNER = "${pkgs.wineWow64Packages.stable}/bin/wine";
        };

      # The default one with a clang that has libFuzzer, for tests/fuzz/run.py. A
      # shell of its own, as only the fuzzer needs it.
      fuzz = pkgs.mkShell {
        inputsFrom = [ default ];
        hardeningDisable = [ "all" ];
        # Not in the PATH, where it would come before GCC.
        FUZZ_CC = "${pkgs.llvmPackages_21.clang}/bin/clang";
        # The sanitizers give the lines of the code with it.
        ASAN_SYMBOLIZER_PATH = "${pkgs.llvmPackages_21.llvm}/bin/llvm-symbolizer";
      };
    in
    {
      devShells.${system} = {
        inherit
          aarch64
          default
          fuzz
          windows
          ;
      };
    };
}
