# NewSheep host dependencies for macOS (Apple Silicon).
#
#   brew bundle --file=Brewfile          # install
#   brew bundle check --file=Brewfile    # report what is missing
#
# Not installed by Homebrew (see docs/GETTING-STARTED.md#toolchain):
#   - Xcode Command Line Tools (`xcode-select --install`): the C/C++ compiler, make, git.
#   - Rust stable through rustup (https://rustup.rs): SheepStation's Tauri backend.
#   - pnpm through corepack (`npm install -g corepack` or `brew install corepack`, then
#     `corepack enable` in SheepStation/): Node 26 no longer bundles corepack; package.json pins pnpm.
#   - capstone's Python bindings (`python3 -m pip install capstone`): optional
#     disassembly/diagnostic tools only. The capstone formula alone does not provide them.
#
# No Apple ROM or Mac OS media comes from here; see docs/INSTALLER-MEDIA.md.

# --- Build: SheepShaver/src/Unix/autogen.sh and configure ---------------------
brew "autoconf"       # autogen.sh runs autoheader/autoconf
brew "automake"       # autogen.sh runs aclocal
brew "pkgconf"        # configure.ac uses PKG_CHECK_MODULES (SDL3)
brew "sdl3"           # default video/audio backend (--with-sdl2 opts back)
brew "vde"            # libvdeplug.h for --with-vdeplug (configure default: yes)
brew "libvncserver"   # optional; legacy VNC dev builds only (Native SDL3 Console and --without-vnc releases do not need it)
brew "ccache"         # optional; SheepShaver/tools/ns-ccache shares one cache across worktrees

# --- Test and tooling ---------------------------------------------------------
# Node 26 (Active LTS; CI uses 26). link: true keeps `node` on PATH even if Homebrew later makes
# node@26 keg-only. Skip this line if you already manage Node with nvm/fnm.
brew "node@26", link: true   # SheepStation frontend: make e2e-smoke, golden path
brew "hfsutils"       # disk tooling and e2e benchmark-history export (optional for e2e)
brew "unar"           # `sheep stage`: unpacks .sit/.hqx/.dmg software archives

# --- Maintainer-only test tiers -----------------------------------------------
brew "tesseract"      # OCR in the Photoshop and AppleWorks e2e runners
