# R Battery

[English](README.md) | [한국어](README.ko.md)

A Deskbar tray battery gauge for Haiku. The tray shows only a small battery icon;
hover over it for the percentage, the charging state, the time left and the
battery health.

![The R Battery item in the Deskbar tray](docs/deskbar-tray.png)

## What it shows

- **Time left**: on battery the time to empty, while charging the time to
  full. The rate is smoothed over the last few minutes (an exponential moving
  average), and the first half minute after plugging in or unplugging is
  skipped, so the estimate does not jump around. Until it has a minute of
  readings it says "estimating…". If the battery reports no rate, the rate is
  worked out from how fast the charge moves.
- **Health**: the last full charge as a percentage of the design capacity.
- **Battery details** (click the icon): charge, smoothed rate, health, cycle
  count, voltage, chemistry, manufacturer, model and serial number, as far as
  the firmware reports them. Older (pre-ACPI 4.0) firmware has no cycle count;
  the Sony VAIO P, for one, reports "Lion" and "Sony Corporation" but no
  cycle count, model or serial number.
- **Battery health history** ("Battery health…" in the icon's menu): the
  current health and a graph of it over time. While the tray item runs it
  records one sample a day (date, last full charge, design capacity, health,
  cycle count) in `~/config/settings/rbattery_health`, a small text file; days
  on which R Battery does not run have no sample, and samples older than
  about a year are thinned to one a month. Batteries that do not report a
  design capacity have no health to record, and a missing cycle count is
  shown as such.
- **Notifications**: a low battery warning (15% by default) and a critical
  one (7%), each once per discharge and armed again when the charger is
  plugged in; optionally one when charging has finished. Set them from the
  icon's menu or on the command line (below).

The text is in English or Korean, following the preferred languages in the
Locale preferences.

## Install with pkgman

| Haiku | Add the repository |
| --- | --- |
| 32-bit x86 (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64` |
| arm64 | `pkgman add-repo http://pkgman.rainygirl.com/arm64` |

```sh
pkgman install rbattery
rbattery            # adds the item to the tray; it comes back after a reboot
```

To take it out of the tray: `rbattery --remove`.

From the command line (no tray item needed):

```sh
rbattery --print        # one line: charge, state, health
rbattery --info         # everything the battery reports, raw values too
rbattery --health       # the battery health window
rbattery --history      # the recorded health history
rbattery --watch 5      # a reading every 5 s with the smoothed rate, the
                        # estimate and the notifications it would send
rbattery --settings     # show the notification settings
rbattery --set warning=20 critical=5 full=on    # 0 turns a warning off
```

The settings live in `~/config/settings/rbattery_settings`; a running tray item
picks up changes made with `--set`.

For testing without a battery (a virtual machine, say), R Battery reads the
battery from a file instead of the driver when `RBATTERY_FAKE_BATTERY` names
one or `~/config/settings/rbattery_fake_battery` exists. The file holds the
driver's text report, as `cat /dev/power/acpi_battery/0` prints it, plus an
optional `Cycle Count N` line. `RBATTERY_TODAY=YYYY-MM-DD` sets the date a
sample is recorded under.

If `pkgman add-repo` fails with `Operation not supported`, the network kit of
that image has no TLS; use `http://` instead of `https://`.

Or with one command, which picks the repository for the architecture by itself ([how it works](https://github.com/rainygirl/renkuos-rappmarket#install-with-one-command)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- rbattery
```

## Install from source

On the Haiku machine:

```sh
make deploy         # builds, copies to ~/config/non-packaged/bin and adds it to the tray
```

On a 32-bit x86 hybrid, build with the default `g++` (gcc2): Deskbar only loads
replicants of its own architecture.

`make test` runs the host tests of the time estimate, the notification rules and
the translations with synthetic battery series (any C++ compiler; no Haiku
needed). `tools/cross-build.sh <arch>` and `tools/make-hpkg.sh <arch>` build the
binary and the package for x86_gcc2, x86_64 or arm64 from another machine with
Docker and RenkuOS build trees.

## AI disclosure

Parts of R Battery were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.

## License

MIT
