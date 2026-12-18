{
  description = "E// - a lightweight universal systems programming language";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "riscv64-linux"
        "x86_64-darwin"
        "aarch64-darwin"
      ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f {
        inherit system;
        pkgs = nixpkgs.legacyPackages.${system};
      });
    in
    {
      packages = forAllSystems ({ pkgs, ... }: {
        default = pkgs.callPackage ./default.nix { };
        e-lang = pkgs.callPackage ./default.nix { };
      });

      apps = forAllSystems ({ system, ... }: {
        default = {
          type = "app";
          program = "${self.packages.${system}.default}/bin/essc";
        };
        essvm = {
          type = "app";
          program = "${self.packages.${system}.default}/bin/essvm";
        };
      });

      devShells = forAllSystems ({ pkgs, ... }: {
        default = pkgs.mkShell {
          packages = [
            pkgs.stdenv
            pkgs.gnumake
            pkgs.nasm
            pkgs.binutils
            pkgs.zig
            pkgs.python3
          ];
        };
      });
    };
}
