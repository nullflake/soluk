# Soluk

Soluk is a Wayland task manager for Linux, written in C++23. It uses xdg-shell for windows and Cairo and Pango for drawing. It runs without a dedicated desktop environment, a background service or administrator privileges.

![Processes grouped by app](docs/processes.png)
![CPU history, cores and busiest tasks](docs/performance.png)

## Install

Try it with flakes:

```sh
nix run github:nullflake/soluk
```

To install it on NixOS, add the input and the package. The package includes the desktop entry and icon.

```nix
{
  inputs.soluk = {
    url = "github:nullflake/soluk";
    inputs.nixpkgs.follows = "nixpkgs";
  };
}
```

```nix
environment.systemPackages = [ inputs.soluk.packages.${pkgs.stdenv.hostPlatform.system}.default ];
```

The second snippet needs `inputs` in `specialArgs`. An overlay is available as `overlays.default`.

## Build from source

```sh
nix develop --command make -j4
./build/soluk
```

Without flakes, use `nix-shell` and `nix-build`.

Other distributions require a C++23 compiler, GNU Make, pkg-config, wayland-scanner, wayland-protocols with ext-foreign-toplevel-list, cursor-shape and stable tablet-v2, and development files for Wayland client and cursor, PangoCairo, GLib/GIO, libxkbcommon and librsvg. Linux and glibc must support pidfds.

```sh
make -j4
make install PREFIX="$HOME/.local"
```

## Using Soluk

**Processes** groups processes by application and user. Expand a row to inspect individual instances, windows and processes. A process contributes to its app's totals once, regardless of the number of windows. Search also matches window titles and module names. When the compositor provides a window list, the table shows three groups.

| Group | What it contains |
| --- | --- |
| Windowed apps | Apps with a matching window and windows with no associated process |
| Background apps | Recognized apps without a matching window, including desktop components that use panels or overlays |
| Other processes | Processes that Soluk could not associate with an app |

A **Shared launcher** label indicates that a window has its own desktop entry and starts through the same program as a running app. This suggests a relationship but cannot prove which process owns the window. The parent row shows aggregate usage. An individual module may supply the display name when it has the only window. A **Window only** row has no associated process. When the compositor exposes no window list, both app groups appear under **Apps**.

Window actions target the selected window handle. A window row cannot send process signals. Task controls on an app row cover every process and instance of the app, and the confirmation shows how many and whether any were matched by indirect evidence. To target less, expand the app and choose an instance or process. **Process info** shows the desktop ID, matching method, instance and related windows. An instance uses the root process ID and its start time. Separate roots stay distinct even when they have the same desktop ID.

Click a column header to sort, drag it to reorder, drag its right edge to resize or right-click to choose columns. Right-click a row for usage history, process information, file location and task controls. Priority and CPU affinity apply to existing threads. Lowering a nice value may require additional permissions. Suspend, resume and quit actions require confirmation. Select a child row to target a single process.

The column headers on **Processes** and **Details** show system totals above the matching columns. PID, PPID and nice values have their own columns on **Details**.

**Performance** shows the CPU, memory, GPU, each physical disk and each network interface on the left. The area below the graph lists the tasks that use the selected resource the most. Click one to open it in **Processes**. Disk and network graphs draw reads and writes or downloads and uploads as separate lines. Each core shows its last minute. Disks list their mounted local file systems. Per-process disk and TCP figures cover all disks and interfaces. Scroll the resource list and detail area independently. History stays in memory for up to 15 minutes, with 1, 5 and 15 minute views. App memory history shows a percentage of total system RAM.

**Details** lists individual processes by their raw names. Scroll long commands in the info dialog or use the arrow keys to browse group members.

**Services** lists loaded system and user services from systemd. Use the filter to show active, inactive or failed services. Click a column header to sort. **Logs** or Enter shows the last 300 journal entries that your account may read. Start, stop and restart may ask for authorization through your desktop, and Soluk reports the result when systemd finishes the job.

**Startup** lists XDG Autostart desktop entries. Changes go to your user configuration's autostart directory. Soluk skips edits if the entry changed during confirmation or the local file is a symbolic link. Other desktop launch conditions such as OnlyShowIn and TryExec still apply.

The settings button at the top right controls refresh intervals, columns, window buttons and compact view. **Use native window controls** is on by default. Soluk then hides its minimize, maximize and close buttons and asks the compositor to decorate the window. Right-click the header for the compositor's window menu. When you close the settings and on exit, Soluk saves window dimensions, column layout, sorting and timing preferences in `$XDG_CONFIG_HOME/soluk/settings`. The default path is `~/.config/soluk/settings`.

| Shortcut | Action |
| --- | --- |
| Ctrl+1 … Ctrl+5 | Switch tabs |
| Ctrl+F, Ctrl+U, Esc | Search, clear search or cancel |
| Ctrl+comma, Ctrl+M | Open settings or toggle compact view |
| ↑ ↓, ← → | Select a row or search result, expand or collapse a group, or switch resources on Performance |
| Menu, Enter | Open the context menu, view info or confirm |
| Ctrl+C, Ctrl+V | Copy the selected process, service or open log, or paste into the search |
| Delete | Open the end task confirmation |
| Ctrl+Q | Quit |
| F5 | Rescan processes, desktop entries and icons |

## Desktop integration

With a session D-Bus connection, launching a second instance requests activation of the existing window. Soluk matches Wayland app identifiers to desktop entries. It indexes launcher paths, symlink targets, fixed arguments and Nix store outputs. The catalog checks Nix outputs referenced by the executable, launcher or Electron bundle, including apps outside the user profile. Flatpak metadata, Snap paths, registered AppImage launchers, systemd app units and existing session bus owners provide additional evidence when available. Conflicting direct identities remain unresolved. Window titles and icons never establish process ownership.

The standard Wayland lists below do not expose PIDs. App-level associations cannot determine per-window memory or distinguish individual browser tabs. A portal, sandbox or compositor may limit visibility. No desktop-specific service is required.

**Named browser profiles** can appear under the browser when the window reports the same identifier as the launcher's `--name` or `--class`. Soluk recognizes separate profiles selected with `--profile` or `-P`, including literal commands wrapped by web app managers. A matching desktop shortcut supplies the display name and icon. Without a shortcut, the window identifier must match a unique running profile.

For example, to test a separate Firefox window, run the following with Firefox installed. This creates a dedicated profile directory. Restarting the command reuses that profile.

```sh
profile="${XDG_DATA_HOME:-$HOME/.local/share}/soluk-demo/profile"
mkdir -p "$profile"
firefox --no-remote --profile "$profile" --name WebApp-Example --class WebApp-Example https://example.org
```

| Optional interface | Feature |
| --- | --- |
| ext-foreign-toplevel-list | Window titles and window grouping |
| wlr-foreign-toplevel-management | Active window indicator, switching and close requests |
| wlr-layer-shell | Pin the compact monitor to the top right of the screen |
| xdg-decoration | Window decorations drawn by the compositor |
| fractional-scale, viewporter and cursor-shape | Fractional scaling and system cursors |
| XDG GlobalShortcuts | Request Ctrl+Shift+Esc in settings. The desktop controls approval and assignment. The binding works while Soluk is running. |

To launch Soluk when it is closed, assign the command `soluk` to a shortcut in your desktop settings.

## Measurements

CPU percentages use the combined capacity of all logical CPUs. Pressure shows the Linux PSI “some” averages over the last 10 seconds. CPU temperature uses Tdie when available.

Memory sums proportional set sizes (PSS) read when a process starts, a few seconds after its resident memory changes and otherwise about every 30 seconds. If PSS is unavailable, Soluk uses RSS for that process and marks the total with ≈. Disk combines read and write rates.

Network totals use physical interfaces when available and otherwise sum all non-loopback interfaces. The TCP column samples received and acknowledged bytes from accessible IPv4 and IPv6 sockets owned by the current user. It excludes UDP, QUIC and connections that close between samples. Shared sockets count once.

GPU data comes from NVML for the first NVIDIA card. Per-process GPU usage represents 3D and compute activity, read over the last 3 seconds. The driver samples processes irregularly, so a busy process can briefly show a dash. Enable Encode and Decode columns separately. Without an NVIDIA card, Soluk uses available DRM and hwmon counters for the first AMD or Intel card. A dash means a measurement is unavailable.

## Tests

```sh
nix-shell --run 'make test test-window'
```

Process controls target a dedicated test child. D-Bus tests use a private socket pair. The Python 3 window test drives the compiled client with basic Wayland, ext-only and wlr sessions. To check installed desktop entries for Spotify, Vesktop, Obsidian, Helium, Proton Mail, Heroic and Brave Origin, run `SOLUK_DESKTOP_TEST=1 ./build/tests`. Set `SOLUK_NIX_TEST=1` to also check the installed Zed FHS package in the user’s Nix profile. On a profile with LibreOffice, Helium and its WhatsApp shortcut, also set `SOLUK_RESOURCES_EXE` to the absolute path of the Resources executable in its Nix output for a combined catalog test.

## License

Soluk is available under the [MIT license](LICENSE). The protocol declarations in `src/optional.xml` derive from wlr-protocols and keep their own license, which is included in that file.
