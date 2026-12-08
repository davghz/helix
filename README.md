# Helix

Helix is a **tweak loader** for jailbroken iPhones.

Here are the two words you need first:

- A **jailbreak** unlocks your iPhone so it can run extra software Apple normally
  doesn't allow.
- A **tweak** is one of those extras. It changes how an app or iOS itself behaves
  — hides ads, adds a button, changes the look.

A tweak can't sneak into an app on its own. It needs a doorman to open the door
and let it in. **Helix is that doorman.** When an app starts up, Helix looks at
which tweaks are meant for it and slips them inside.

## What you need

- An iPhone with a **rootless** jailbreak (everything lives under `/var/jb`).
- **iOS 15 or newer.**
- Built and tested on the **Dopamine** jailbreak.

## Helix replaces ElleKit

Most rootless jailbreaks already ship a doorman called **ElleKit**. Helix does the
same job — so **you run one or the other, never both at once.**

Helix comes in two flavors:

- **coexist** (default): Helix handles loading tweaks but leaves the rest of
  ElleKit alone. Good for trying it out.
- **replace**: Helix takes over everything and removes ElleKit. The full swap.

## Install it

Install the `.deb` with your package app (Sileo / Zebra), or by hand over SSH as
root:

```sh
# coexist (default)
dpkg -i com.davghz.helix_1.1.0_iphoneos-arm64.deb
# full replacement of ElleKit
dpkg -i com.davghz.helix_1.1.0+replace_iphoneos-arm64.deb
```

Then respring (restart the home screen) so apps pick it up.

## Build it yourself (on the phone)

Helix builds right on the iPhone, using the jailbreak's own compiler. You need the
on-device build tools under `/var/jb` (clang and the iOS SDK). From the repo
folder:

```sh
python3 build.py                     # coexist flavor
python3 build.py --variant replace   # full-replacement flavor
```

The finished `.deb` lands in the `packages/` folder.

## If your phone gets stuck

A bad tweak can make your phone loop or act strange. Helix has a **safe mode** that
turns every tweak off for one boot:

- **Easy way:** hold the **Volume Up** button while the phone is starting. Tweaks
  stay off until you respring normally.
- **By hand:** create the file `/var/jb/var/lib/helix/manual.safe`. Delete it to
  turn tweaks back on.

In safe mode Helix shows a small message on the home screen; tap it to leave safe
mode.

## Go back to ElleKit

Remove Helix like any package:

```sh
dpkg -r com.davghz.helix
```

If you used the **replace** flavor, reinstall ElleKit afterward to get your doorman
back.

## What's in this repo

| Folder | What it is |
|---|---|
| `Sources/` | The actual Helix code. |
| `Layout/` | The box it ships in — package control files and settings. |
| `Tools/` | Small helpers that compile and sign Helix. |
| `build.py` | The one command that turns the code into a `.deb`. |

## License

See [LICENSE](LICENSE).
