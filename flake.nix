{
  description = "Stream's server, built, and the NixOS module that runs it";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    rust-overlay = {
      url = "github:oxalica/rust-overlay";
      inputs.nixpkgs.follows = "nixpkgs";
    };
    forge = {
      url = "git+https://git.aza.network/aza/forge";
      inputs.nixpkgs.follows = "nixpkgs";
      inputs.rust-overlay.follows = "rust-overlay";
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      rust-overlay,
      forge,
    }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs {
        inherit system;
        overlays = [ rust-overlay.overlays.default forge.overlays.toolchain ];
      };
      inherit (pkgs) lib;
      toolchain = pkgs.forgeToolchain (pkgs.rust-bin.fromRustupToolchainFile ./server/rust-toolchain.toml);
      platform = pkgs.makeRustPlatform {
        cargo = toolchain;
        rustc = toolchain;
      };
      # Our own libraries at the commits server/deps.lock pins, laid out as server/deps.sh does.
      deps = pkgs.runCommand "stream-server-deps" { } (
        "mkdir $out\n"
        + lib.concatMapStrings (
          line:
          let
            p = lib.splitString " " line;
            name = builtins.head p;
            to = if name == "store" || name == "protocol" then "server/.deps/${name}" else name;
            from = builtins.fetchGit {
              url = "https://git.aza.network/aza/${name}";
              rev = builtins.elemAt p 1;
              allRefs = true;
            };
          in
          "mkdir -p $out/${to}; cp -r --no-preserve=mode ${from}/. $out/${to}/\n"
        ) (lib.filter (l: l != "") (lib.splitString "\n" (builtins.readFile ./server/deps.lock)))
      );
      stream-server = platform.buildRustPackage {
        pname = "stream-server";
        version = "2.0.0";
        src = lib.fileset.toSource {
          root = ./server;
          fileset = lib.fileset.unions [
            ./server/Cargo.toml
            ./server/Cargo.lock
            ./server/src
          ];
        };
        cargoLock.lockFile = ./server/Cargo.lock;
        postUnpack = "ln -s ${deps} $sourceRoot/.deps";
        doCheck = false;
        CARGO_BUILD_RUSTFLAGS = "-C target-cpu=x86-64-v3";
        meta.mainProgram = "stream-server";
      };
    in
    {
      packages.${system} = {
        inherit stream-server;
        default = stream-server;
      };

      # What nixbot builds on every push (ci.aza.network): what production runs, which the homelab
      # pins once it has built.
      checks.${system} = { inherit stream-server; };

      nixosModules.default =
        { lib, pkgs, ... }:
        {
          imports = [ ./nix/module.nix ];
          services.stream-server.package =
            lib.mkDefault
              self.packages.${pkgs.stdenv.hostPlatform.system}.default;
        };
    };
}
