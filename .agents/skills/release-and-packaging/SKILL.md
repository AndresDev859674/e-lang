---
name: release-and-packaging
description: Release checklist for E// — writing releases/vX.Y.Z.rst in RST, syncing README badges and version strings, updating Nix default.nix/flake.nix packaging and wrapping, coordinating AUR essc-git and CI/nightly artifacts, and verifying builds.
---

# E// release and packaging

Use this skill when cutting or documenting a release, updating version numbers
or README badges, changing Nix/Flake packaging, touching `etc/installer_win.nsi`
metadata, updating AUR `essc-git`, or adjusting CI artifact names.

## 1. Version sources of truth (sync all of them)

Search for every current version string before and after a bump:

```console
grep -RInE "0\.[0-9]+\.[0-9]+|VERSION4?|release-" README.md default.nix flake.nix \
  etc/installer_win.nsi releases .github .drone.yml
```

Places that carry version/release state:

- `README.md` — release shield badge (`img.shields.io/badge/release-X.Y.Z-C84638`)
  and the release-notes list near the bottom (`releases/vX.Y.Z.rst` — current
  marker). Keep badge color `C84638` / labelColor `111111` consistent.
- `default.nix` — `version = "X.Y.Z"`.
- `etc/installer_win.nsi` — `!define VERSION "X.Y.Z"` and
  `!define VERSION4 "X.Y.Z.0"` (and any installer display text).
- `releases/vX.Y.Z.rst` — release note for the new version.
- CI/packaging scripts — artifact names generally come from matrix `name`
  (`e-lang-linux-amd64`, `e-lang-windows-amd64`, etc.); update if naming changes.
  No version is baked into artifact names except installer internals.
- `flake.nix` packages `default.nix`; it has no separate version string.
- `src/frontend`/CLI does not currently expose a `--version` flag; do not invent
  one as part of a release without adding tests/docs.

**Known drift to check:** at the time this skill was written, `README.md` and
`default.nix` said `0.5.0` while `etc/installer_win.nsi` said `0.6.0` (and git
history has `v0.6.0` commits). Before releasing, decide the intended version and
sync all files deliberately rather than copying one mismatched value.

## 2. Release notes (`releases/vX.Y.Z.rst`)

Follow the existing files in `releases/` (v0.1.0 … v0.5.0):

- Filename: `releases/vMAJOR.MINOR.PATCH.rst` (e.g. `releases/v0.6.0.rst`).
- reStructuredText only — no Markdown headings, no `` `code` ``, no links in
  Markdown syntax. Use double backticks for inline literals
  (`` ``essc -nn`` ``) and plain prose for filenames/commands.
- Title block: version string over/underlined with `=` (existing files use an
  8-character overline even for 6-character titles; keep overline and underline
  at least as long as the title and matching each other).
- Section headings use `Added`, `Changed`, `Removed` (add `Fixed`/`Security` only
  if needed) underlined with `-` of matching length.
- Section ordering convention: `Added`, `Changed`, `Removed` (omit empty
  sections; see v0.3.0/v0.4.0). Use one bullet per logical change, past tense,
  naming concrete files/CLI flags/APIs in double backticks.
- Cover user-visible features, behavior/CLI changes, packaging/CI/installer
  changes, removals, and version/documentation updates. Include breaking changes
  explicitly and note limitations rather than overclaiming.
- Add the new file to the README release-notes list (and mark it `current`,
  removing `current` from the prior version).
- The bootstrap subset in `src_ess/essc.ess` is intentionally minimal; describe
  it accurately if touched (stage1/stage2 string-emitting subset, not full
  self-host).

## 3. Nix / Flake packaging

`default.nix` (strict-C99 derivation):

- `pname = "e-lang"`, `version`, `src = ./.`, `enableParallelBuilding = true`.
- `nativeBuildInputs = [ gnumake makeWrapper ]`; `buildInputs = [ nasm binutils ]`.
- `buildPhase`: `rm -rf build essc essvm` then
  `make CC="${stdenv.cc.targetPrefix}cc"` (must stay strict-C99 and cross-build
  clean).
- `doCheck = true; checkPhase = "make test-apps test-tools";` — chosen because
  sandboxed builds lack optional cross tools/SDL; keep it passing when tests
  change.
- `installPhase`: install `essc` and `essvm` to `$out/bin`, license to
  `$out/share/licenses/e-lang/LICENSE`, copy `README.md docs releases tools demos`
  to `$out/share/doc/e-lang/`, and
  `wrapProgram $out/bin/essc --prefix PATH : ${lib.makeBinPath [ nasm binutils ]}`
  so the wrapped compiler finds host tools. If the compiler starts invoking new
  host tools (e.g. `zig`/`python3`), add them to the wrap `PATH` and
  `buildInputs`/`nativeBuildInputs` as appropriate.
- Keep `meta` accurate (`license = lib.licenses.bsd2`, `mainProgram = "essc"`,
  `platforms = lib.platforms.unix`, description/homepage — current homepage is a
  placeholder `"https://github.com"`; fix to the project URL if touching meta).

`flake.nix`:

- `nixpkgs` input `github:NixOS/nixpkgs/nixos-unstable`.
- `systems`: `x86_64-linux`, `aarch64-linux`, `riscv64-linux`, `x86_64-darwin`,
  `aarch64-darwin`.
- Exposes `packages.default`/`packages.e-lang` via `pkgs.callPackage ./default.nix`,
  apps `default` (`essc`) and `essvm`, and a `devShell` containing
  `stdenv gnumake nasm binutils zig python3`.
- Keep `nix run . -- <args>` working (`apps.default.program` points at `essc`);
  `nix profile install` and `nix develop` are documented in README. Don't add
  flake outputs without updating README and verifying evaluation.

Verify when Nix is available:

```console
nix build .#          # or: nix-build default.nix
nix flake check
nix develop -c make test-apps test-tools
nix run . -- --help
```

## 4. AUR (`essc-git`)

The README advertises the Arch User Repository package `essc-git`
(`yay -S essc-git` / `paru -S essc-git`) and a shields.io AUR version badge. The
PKGBUILD is hosted on AUR, not in this repository.

- When releasing or changing the build/install layout, update the AUR
  `PKGBUILD` separately if you maintain it: `pkgname=essc-git`,
  `provides`/`conflicts` as appropriate, `source=("git+https://github.com/AndresDev859674/e-lang.git")`,
  `depends`/`makedepends` matching actual needs (`make`, `gcc`, `nasm`,
  `binutils`; optional `zig` only if used), `build()` running `make`, and
  `package()` installing `essc`, `essvm`, `LICENSE`, docs/releases/tools/demos
  to standard Arch paths (`/usr/bin`, `/usr/share/licenses`, `/usr/share/doc`).
- Keep `pkgver`/`pkgrel` updating via `git describe`/tag logic for a `-git`
  package; do not commit a PKGBUILD into this repo unless explicitly asked.
- If the repo layout or required host tools change (`src/`, docs paths, wrapper
  PATH needs), bump/revalidate the AUR package and update `README.md` install
  instructions only if the install experience changes.
- If the upstream version badge is used, no repo change is needed beyond
  keeping README's AUR links/badge valid.

## 5. CI, GitHub releases, and artifacts

`.github/workflows/main.yml` (`Build E//` on push/PR to `master`):

- Linux matrix (`linux-amd64`, `linux-armv7`, `linux-arm64`, `linux-riscv64`)
  builds with `zig cc -target ...`, packages `essc`, `essvm`, `LICENSE`,
  `README.md` as `e-lang-<name>.tar.gz`.
- Windows matrix builds standard / `-zig` / `-minimal` / installer variants for
  amd64 and i386 with MinGW + msvcrt; standard ZIPs include `essc.exe`,
  `essvm.exe`, `nasm.exe`, `LICENSE.nasm`, `LICENSE`, `README.md`; `-zig` adds
  `zig.exe`, `LICENSE.zig`, `zig/lib/std/README.txt`; `-minimal` has only
  `essc.exe`, `essvm.exe`, `LICENSE`, `README.md`; installer variants run
  `makensis -DARCH=... -DOUT_FILE=... -DSRC_DIR=... etc/installer_win.nsi`
  producing `e-lang-windows-<arch>-installer.exe`. 32-bit MinGW LDFLAGS carry NT
  5.1 version flags.
- Darwin job (macOS) builds native and packages artifacts.

`.github/workflows/deploy_release.yml` triggers on successful `Build E//` runs
on `master`, downloads artifacts, deletes/recreates the `nightly` tag, and
publishes a release titled `e-lang-<YYYY-MM-DD> (<shortsha>)` with all
`.tar.gz`/`.zip`/installer `.exe` artifacts. `.drone.yml` mirrors Linux and
Windows builds for Gitea/Forgejo. Keep artifact filenames matched to README and
installer docs; never drop required license files from shipped bundles.

## 6. Release checklist

1. Decide version and date; ensure working tree clean except intended changes.
2. Bump `README.md` badge, `default.nix` version, `etc/installer_win.nsi`
   `VERSION`/`VERSION4`, and any other occurrences found by grep.
3. Write `releases/vX.Y.Z.rst` in RST conventions; add to README release list as
   `current`; move `current` marker from previous note.
4. Update README feature/install/CLI/layout claims for anything user-visible;
   update `docs/*.rst` and `docs/README.md` when behavior changed.
5. Update AUR `essc-git` PKGBUILD externally if build/install layout or host
   requirements changed; verify `depends`/`makedepends` and wrapper assumptions.
6. Verify packaging:
   - `make clean && make && make test`
   - `make test-cross` where toolchains exist; `make test-no-nasm`
   - `nix flake check` / `nix build .#` if Nix is installed
   - `makensis -DARCH=amd64 -DOUT_FILE=... -DSRC_DIR="$PWD" etc/installer_win.nsi`
     if `nsis` is installed, and check installer `VERSION`/artifact names
   - validate RST syntax (e.g. `python3 -m docutils`/`rst2html` if present) and
     ensure frontmatter/skills unaffected.
7. Commit only source/docs/artwork changes; ensure generated artifacts (`essc`,
   `essvm`, `build/`, `*.o`, `*.asm`, `*.essb`) and `AGENTS.md`/`.agents/` are
   tracked/ignored as intended. Tag/release according to project convention.
