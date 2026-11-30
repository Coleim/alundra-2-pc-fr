# Alundra 2 – Une Légende Est Née (France) — Recompiled

Static recompilation of the French PAL release of **Alundra 2** (`SLES-02601`),
started from [alexbeavs-ps1-ports/alundra-2-recomp](https://github.com/alexbeavs-ps1-ports/alundra-2-recomp)
(USA, `SLUS-01017`), now a standalone engine.

**BIOS:** none required.

**Disc:** your own dump of `Alundra 2 - Une Legende Est Nee (France)`
(single-track MODE2/2352 CUE/BIN, 633193680 bytes). Disc images live under
`disc/` and are never committed.

## The standalone game (`alundra2`, phases 4 and 5)

The game now runs without the simulated console: its code, translated to C from your disc,
runs on a small native engine (`src/native/`, see `docs/NATIVE.md`): software GPU and GTE,
sound chip, CD drive reading the files imported from your disc, memory cards in the standard
`.mcd` format, SDL3 for window, sound and pads. No PSXRecomp, no BIOS.

```bash
# after the "game code in C" steps below (src/game/lifted/ must exist)
cmake -S . -B build-native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-native --target alundra2
build-native/alundra2 --import "disc/Alundra 2 - Une Legende Est Nee (France).cue"
```

At first launch without `--import`, the program asks for the disc image itself. Players'
instructions (French): `docs/INSTALL_FR.md`. Release packages, without any file of the game:
`scripts/package_native.sh` (`docs/NATIVE.md`, "Building"). They are derived from the game's
code: personal use only.

## Building the game code (from your disc)

The game's own code runs as C translated from your disc. It is generated locally and never
committed. `scripts/build_full.sh --disc alundra.cue` does everything; step by step:

```bash
python3 -m venv .venv-decomp && .venv-decomp/bin/pip install -r tools/requirements-decomp.txt
python3 tools/extract_disc.py alundra.cue --out extracted
for c in config/*.yaml; do .venv-decomp/bin/python -m splat split "$c"; done
.venv-decomp/bin/python tools/a2lift.py          # writes src/game/lifted/
```

The earlier PSXRecomp-based reference runtime used to verify the engine was removed from the
tree; it remains in the Git history (commit `170439b` and before).

## Status

Version 0.3.0: the standalone game boots, plays its movies, and runs the game and its menus;
see `PLAN.md` (phase 6: full playthrough and 1:1 validation still to do).
