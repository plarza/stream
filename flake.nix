{
  description = "The Stream node, built, and the NixOS module that runs it";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    crane.url = "github:ipetkov/crane/v0.24.0";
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
      crane,
      rust-overlay,
      forge,
    }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs {
        inherit system;
        overlays = [ rust-overlay.overlays.default forge.overlays.toolchain ];
      };
      craneLib = (crane.mkLib pkgs).overrideToolchain (
        pkgs.forgeToolchain (pkgs.rust-bin.fromRustupToolchainFile ./node/rust-toolchain.toml)
      );
      args = {
        pname = "stream-node";
        version = "0.1.0";
        src = craneLib.cleanCargoSource ./node;
        strictDeps = true;
        doCheck = false;
        cargoExtraArgs = "--locked";
        nativeBuildInputs = [
          pkgs.cmake
          pkgs.perl
          pkgs.rustPlatform.bindgenHook
        ];
        CARGO_BUILD_RUSTFLAGS = "-C target-cpu=x86-64-v3";
      };
      stream-node = craneLib.buildPackage (
        args
        // {
          cargoArtifacts = craneLib.buildDepsOnly args;
          meta.mainProgram = "stream-node";
        }
      );
    in
    {
      packages.${system} = {
        inherit stream-node;
        default = stream-node;
      };

      # What nixbot builds on every push (ci.aza.network): what production runs, which the homelab
      # pins once it has built.
      checks.${system} = { inherit stream-node; };

      nixosModules.default =
        { lib, pkgs, ... }:
        {
          imports = [ ./nix/module.nix ];
          services.stream-node.package =
            lib.mkDefault
              self.packages.${pkgs.stdenv.hostPlatform.system}.default;
        };
    };
}
