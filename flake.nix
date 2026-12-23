{
  description = "Soluk, a Wayland task manager for Linux";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in
    {
      packages = forAllSystems (pkgs: rec {
        soluk = import ./default.nix { inherit pkgs; };
        default = soluk;
      });

      overlays.default = final: _: { soluk = import ./default.nix { pkgs = final; }; };

      devShells = forAllSystems (pkgs: { default = import ./shell.nix { inherit pkgs; }; });
    };
}
