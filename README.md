# Soluk

Soluk is a Wayland task manager for Linux. It groups processes by app, shows what each one uses, and needs no particular desktop environment, background service or administrator privileges.

![Processes grouped by app, with one app expanded](docs/processes.png)

## Features

- **Processes:** CPU, memory, disk, GPU and VRAM for each app, with its windows and processes one click away
- **Performance:** up to 15 minutes of history for the CPU, memory, GPU, disks and networks, and the tasks that use them most
- **Task controls:** end, suspend or resume a task, or change its priority and CPU affinity
- **Services and startup:** manage systemd services, read their logs and choose what starts with your session
- **Compact monitor:** a small view that can stay pinned to a corner of the screen

![CPU history, cores, busiest tasks and sensors](docs/performance.png)

What works with windows depends on the compositor: grouping needs ext-foreign-toplevel-list or wlr-foreign-toplevel-management, switching needs the latter, and pinning needs wlr-layer-shell.

## Install

Try it with Nix:

```sh
nix run github:nullflake/soluk
```

On NixOS, add the flake input and then the package:

```nix
inputs.soluk = {
  url = "github:nullflake/soluk";
  inputs.nixpkgs.follows = "nixpkgs";
};
```

```nix
# Needs `inputs` in specialArgs
environment.systemPackages = [ inputs.soluk.packages.${pkgs.stdenv.hostPlatform.system}.default ];
```

## Build from source

You need a C++23 compiler, GNU Make, pkg-config, wayland-scanner, a recent wayland-protocols, and development files for Wayland, PangoCairo, GLib/GIO, libxkbcommon and librsvg. `nix develop` provides all of them.

```sh
make -j4
make install PREFIX="$HOME/.local"
```

## License

[MIT](LICENSE). The protocol declarations in `src/optional.xml` derive from wlr-protocols and keep their own license, which is included in that file.
