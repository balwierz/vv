# Contributing to vv

Thanks for your interest in `vv`! Bug reports, feature requests, and pull
requests are all welcome.

## Reporting bugs

Please include:
- `vv --version` output
- The OS / distribution and how you installed `vv` (release `.deb` / `.rpm`,
  static tarball, AUR, Windows installer, built from source, …)
- A minimal file or command that reproduces the issue (a few KB attached
  to the issue is best)
- The expected vs. observed behaviour

For potential security issues, follow [SECURITY.md](SECURITY.md) instead.

## Building locally

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Dependencies: CMake ≥ 3.16, GCC ≥ 10 / Clang ≥ 12, Apache Arrow + Parquet,
htslib, HDF5, SQLite, expat, minizip, zlib, ncurses, and optionally RE2, xz,
bzip2 and c-blosc. See [INSTALL.md](INSTALL.md) for each distribution's
packages.

## Running tests

```sh
tests/run_tests.sh
```

The harness diffs `vv` output against checked-in golden files. If you
intentionally changed user-facing output, regenerate the affected goldens
and include them in your PR.

To regenerate the test fixture data (rare):

```sh
python3 tests/data/generate.py
```

## Documentation and screenshots

`README.md` is the overview; the [formats gallery](docs/formats.md), the
[manual](docs/USAGE.md) and the [vvg guide](docs/vvg.md) hold the detail. The
test suite checks that every relative link and `#anchor` in them resolves, and
that every extension `vv --formats` lists is in the README's formats table.

The screenshots under `docs/img/` are generated from synthetic data — do not
edit them by hand:

```sh
docs/shots/make_shots.sh            # all (~1 min): build/vv, build-gui/gui/vvg
ONLY=vcf,json-tree docs/shots/make_shots.sh
```

It needs tmux, ImageMagick and Python with `rich`, `pyarrow`, `pysam`,
`anndata` and `openpyxl`; the vvg shots need a `-DVV_BUILD_GUI=ON` build. The
output is deterministic, so `git diff --stat docs/img` shows exactly which
screens a change affects. A new view goes in as a `tui` / `cli` / `gui` line in
the script plus a reference from `docs/formats.md`.

## Code style

- Sources live under `src/` (layout in CLAUDE.md). A new format is a file in
  `src/formats/` with its reader class kept private and free functions
  (`open_<format>_source`, small queries) declared in `src/internal.hpp`; the
  dispatch in `src/core/open.cpp` calls those. Add the file to
  `VV_CORE_SOURCES` in CMakeLists.txt.
- Keep changes localized; don't refactor unrelated sections in a feature PR.
- `.clang-format` defines indentation and column limits; please run it on
  any new code.
- Prefer the existing helpers (`cell_to_string`, `truncate`,
  `digits_with_sep`, `display_width`) over reinventing.
- New features that touch user-visible output usually need a new test
  fixture under `tests/data/` and a golden file under `tests/golden/`.

## Pull request checklist

- [ ] CI is green: build + smoke tests on Linux (22.04, 24.04), macOS
      and Windows, plus the ASan/UBSan and fuzzer gates (Linux only).
- [ ] CHANGELOG.md updated under "Unreleased".
- [ ] Help text and man page (`man/vv.1`) updated if a CLI flag changed.
- [ ] Screenshots regenerated (`docs/shots/make_shots.sh`) if a screen changed.
- [ ] Bumped `kVersion` only if releasing.
- [ ] No new compiler warnings.

## Releasing (maintainers)

1. Verify `tests/run_tests.sh` passes locally, and under an ASan+UBSan build.
2. Bump the version in **every** place that hard-codes it. There is no single
   source of truth, and each of these has been missed by at least one past
   release:

   | File | What |
   |---|---|
   | `src/internal.hpp` | `kVersion` — feeds `--version` *and* the Parquet writer's `created_by` |
   | `CMakeLists.txt` | `project(... VERSION ...)` |
   | `CITATION.cff` | `version:` **and** `date-released:` (GitHub's "Cite this repository" box) |
   | `man/vv.1` | the `.TH` line — both the version and the month |
   | `docs/USAGE.md` | the `date:` field in the YAML front matter, **and** the `ver=` install snippet near the end |
   | `README.md`, `INSTALL.md` | the hard-coded version in every install command |
   | `packaging/arch/PKGBUILD` | `pkgver` (the `sha256sums` follow **after** the tag) |
   | `packaging/homebrew/vv.rb` | `url` (its `sha256` follows **after** the tag too) |
   | `packaging/bioconda/meta.yaml` | `version` (its first `sha256` follows **after** the tag too) |
   | `packaging/rpm/vv.spec` | `Version:`, plus a `%changelog` entry |

   `packaging/debian/build-deb.sh` derives its version from `vv --version`,
   `packaging/rpm/build-rpm.sh` overrides the spec's `Version:` from
   `CMakeLists.txt`, and `release.yml` derives every artifact name from the
   tag, so none of those needs an edit — but all are wrong if `kVersion` is.

3. Move "Unreleased" CHANGELOG entries to a new versioned section with the
   release date. `release.yml` extracts that section verbatim as the GitHub
   Release body, so it is the release notes — write it for readers.
4. Commit: `release: X.Y.Z`.
5. Once CI is green on that commit, tag it:
   `git tag -a vX.Y.Z -m "vv X.Y.Z" && git push origin vX.Y.Z`.
6. The `release.yml` workflow builds the static binary for x86_64 and aarch64
   and wraps each in a CLI `.deb`, builds the `vv-gui` `.deb`s (Ubuntu 24.04,
   Debian 13 and Debian testing, amd64 + arm64 each), the Fedora RPMs (`vv` +
   `vv-gui`, x86_64 + aarch64) and the Windows `.msi` and `.zip`, attaches
   everything plus `SHA256SUMS` to the GitHub Release, and publishes the page.
   The macOS tarball is added by its own job when a runner is free, which can
   be hours later; if that job failed, re-run it.
7. **After the tag exists**, pin the source-tarball checksums — none can be
   computed before, because they hash the tarball GitHub generates *from*
   the tag:

   ```sh
   cd packaging/arch && updpkgsums     # pacman-contrib; rewrites sha256sums=
   curl -sL https://github.com/balwierz/vv/archive/refs/tags/vX.Y.Z.tar.gz \
     | sha256sum   # paste into packaging/homebrew/vv.rb and packaging/bioconda/meta.yaml
   ```

   All are the same hash. `makepkg --verifysource` confirms the first. Once
   vv is on Bioconda, its bot usually opens the version bump in
   bioconda-recipes by itself; otherwise copy `packaging/bioconda/` to
   `recipes/vv/` there with the new `version` and `sha256`, `number: 0`.
8. Commit the pinned checksums, then publish the PKGBUILD to the AUR (needs
   the maintainer's SSH key registered on aur.archlinux.org):

   ```sh
   git clone ssh://aur@aur.archlinux.org/vv.git aur-vv
   cp packaging/arch/PKGBUILD packaging/arch/vv.install aur-vv/
   cd aur-vv && makepkg --printsrcinfo > .SRCINFO
   git commit -am "upgpkg: vv X.Y.Z-1" && git push
   ```

   `yay -S vv vv-gui` afterwards confirms it builds from the AUR.
9. Check `vv --version` in a downloaded artifact matches the tag.

`packaging/bioconda/` is a recipe for bioconda-recipes, not submitted yet (built
and tested in a conda environment: conda-forge's Arrow, Bioconda's htslib). `packaging/homebrew/vv.rb` is an
unpublished draft — there is no Homebrew tap.

## Code of conduct

Participation is governed by the
[Contributor Covenant](CODE_OF_CONDUCT.md).
