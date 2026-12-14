{
  description = "ncollectd, statistics collection and monitoring daemon";

  # The flake lives in packaging/nix:
  #
  #   nix build 'github:ncollectd/ncollectd?dir=packaging/nix'
  #   nix build ./packaging/nix#minimal
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;

      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "aarch64-darwin"
      ];
      forAllSystems = f: lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});

      # Build the tree this flake is part of.
      localSource = {
        src = lib.cleanSource ../..;
        version = "0.0.0+git${self.shortRev or self.dirtyShortRev or "unknown"}";
        releaseDate = "${lib.substring 6 2 self.lastModifiedDate}/${lib.substring 4 2 self.lastModifiedDate}/${lib.substring 0 4 self.lastModifiedDate}";
      };

      minimalPlugins = [
        "cpu"
        "interface"
        "load"
        "log_file"
        "memory"
        "write_log"
      ];
    in
    {
      overlays.default = final: _prev: {
        ncollectd = final.callPackage ./package.nix localSource;
      };

      packages = forAllSystems (
        pkgs:
        let
          ncollectd = pkgs.callPackage ./package.nix localSource;
        in
        {
          default = ncollectd;
          inherit ncollectd;
          minimal = ncollectd.override { enabledPlugins = minimalPlugins; };
        }
      );

      nixosModules.default =
        { pkgs, lib, ... }:
        {
          imports = [ ./module.nix ];
          services.ncollectd.package = lib.mkDefault self.packages.${pkgs.stdenv.hostPlatform.system}.default;
        };

      devShells = forAllSystems (pkgs: {
        default = pkgs.mkShell {
          inputsFrom = [ self.packages.${pkgs.stdenv.hostPlatform.system}.default ];
        };
      });

      checks = forAllSystems (
        pkgs:
        {
          minimal = self.packages.${pkgs.stdenv.hostPlatform.system}.minimal;
        }
        // lib.optionalAttrs pkgs.stdenv.hostPlatform.isLinux {
          # Starts the service in a virtual machine (needs KVM).
          nixos = pkgs.testers.runNixOSTest {
            name = "ncollectd";
            nodes.machine = {
              imports = [ self.nixosModules.default ];
              services.ncollectd = {
                enable = true;
                buildMinimalPackage = true;
                capabilities = [ ];
                plugins = {
                  cpu = "";
                  load = "";
                  memory = "";
                  write_log = "";
                };
              };
            };
            testScript = ''
              machine.wait_for_unit("ncollectd.service")
              machine.succeed("ncollectd -h | grep -q 'Config file'")
            '';
          };
        }
      );
    };
}
