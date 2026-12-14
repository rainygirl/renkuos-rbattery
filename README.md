# R Battery

[English](README.md) | [한국어](README.ko.md)

A Deskbar tray battery gauge for Haiku. The tray shows only a small battery icon;
hover over it for the percentage and the charging state.

![The R Battery item in the Deskbar tray](docs/deskbar-tray.png)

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

## AI disclosure

Parts of R Battery were developed with the assistance of AI coding tools
(Anthropic's Claude). All code has been reviewed and tested by the author.

## License

MIT
