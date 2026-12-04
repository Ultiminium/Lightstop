# Contributing to Lightstop

Thanks for helping. Bug reports, testing on other GPUs and desktops, and pull requests are all welcome.

## Reporting bugs

Include `lightstop doctor` output, your GPU, desktop (KDE, GNOME, Hyprland...), and what you expected to happen.

## Pull requests

- One change per pull request; explain what it fixes or adds.
- Build and run the tests: `cmake -B build && cmake --build build && ctest --test-dir build`.
- New source files start with the MPL-2.0 header used in the existing files.

## Contributor License Agreement

Lightstop is licensed under the Mozilla Public License 2.0 and maintained by Ultiminium. So that the project can
stay under one owner who can keep maintaining and, if ever needed, relicense it, every contribution is made under
these terms. By opening a pull request you agree to them:

1. You wrote the contribution, or otherwise have the right to submit it under these terms.
2. You license your contribution to the public under the Mozilla Public License 2.0, like the rest of Lightstop.
3. You also grant Ultiminium a perpetual, worldwide, non-exclusive, royalty-free, irrevocable license to use,
   modify, sublicense and distribute your contribution under any license terms, including future versions of
   Lightstop under a different license.
4. You grant Ultiminium and everyone receiving Lightstop a patent license for your contribution on the same
   terms as section 2 of the MPL 2.0.
5. You keep the copyright to your contribution and may use it however you like.

Add this line to the description of your first pull request:

> I have read CONTRIBUTING.md and agree to the Contributor License Agreement.
