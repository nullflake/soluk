{ pkgs ? import <nixpkgs> { } }:
pkgs.stdenv.mkDerivation {
  pname = "soluk";
  version = "1.2.0";
  src = pkgs.lib.cleanSourceWith {
    src = ./.;
    filter = path: _: !builtins.elem (baseNameOf path) [ "build" ".git" "result" "docs" "README.md" "flake.nix" "flake.lock" ];
  };
  nativeBuildInputs = with pkgs; [ pkg-config wayland-scanner ];
  buildInputs = with pkgs; [
    wayland wayland-protocols cairo pango glib libsysprof-capture libxkbcommon librsvg
  ];
  enableParallelBuilding = true;
  doCheck = true;
  checkTarget = "test";
  installPhase = ''
    runHook preInstall
    install -Dm755 build/soluk "$out/bin/soluk"
    install -Dm644 soluk.desktop "$out/share/applications/soluk.desktop"
    install -Dm644 soluk.svg "$out/share/icons/hicolor/scalable/apps/soluk.svg"
    install -Dm644 LICENSE "$out/share/licenses/soluk/LICENSE"
    runHook postInstall
  '';
  meta = {
    description = "Wayland task manager for Linux";
    homepage = "https://github.com/nullflake/soluk";
    # HPND covers the wlr protocol declarations in src/optional.xml.
    license = with pkgs.lib.licenses; [ mit hpndSellVariant ];
    mainProgram = "soluk";
    platforms = pkgs.lib.platforms.linux;
  };
}
