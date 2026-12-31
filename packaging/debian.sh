#!/usr/bin/env bash
# Build an installable package for Debian 13 from the same files as make install.
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
version=$(build/temper --version | cut -d ' ' -f2)
arch=$(dpkg --print-architecture)
staging=$(mktemp -d)
trap 'rm -rf -- "$staging"' EXIT
chmod 755 "$staging"
make -s install PREFIX=/usr DESTDIR="$staging"
strip --strip-unneeded "$staging/usr/bin/temper"
docs="$staging/usr/share/doc/temper"
install -d "$staging/DEBIAN" "$docs/examples" "$docs/integration/jwm"
install -m644 README.md docs/parity.zh-CN.md docs/shared-eva.zh-CN.md "$docs/"
install -m644 integration/jwm/README.md integration/jwm/temper.patch "$docs/integration/jwm/"
install -m644 config.toml.example examples/welcome.jtnb.md "$docs/examples/"
# Keep the README's relative links usable from the installed package.
install -d "$docs/docs"
install -m644 docs/temper.png docs/welcome.png docs/vim-completion.png docs/preview-outline.png docs/markdown-preview.png docs/document-pages.png docs/codex-files.png docs/workspace-materials.png docs/workspace-missions.png docs/workspace-history.png "$docs/docs/"
install -m644 LICENSE-MIT LICENSE-APACHE "$docs/"
ln -s ../parity.zh-CN.md "$docs/docs/parity.zh-CN.md"
ln -s ../shared-eva.zh-CN.md "$docs/docs/shared-eva.zh-CN.md"
ln -s examples/config.toml.example "$docs/config.toml.example"
cat LICENSE-MIT LICENSE-APACHE > "$docs/copyright"
cat > "$staging/DEBIAN/control" <<CONTROL
Package: temper
Version: $version
Architecture: $arch
Section: x11
Priority: optional
Maintainer: beamiter <beamiter@users.noreply.github.com>
Homepage: https://github.com/beamiter/temper
Depends: bash, adwaita-icon-theme, libgtk-4-1 (>= 4.18), libgtksourceview-5-0, libvte-2.91-gtk4-0 (>= 0.80), libpango-1.0-0, libgdk-pixbuf-2.0-0, libcairo2, libtomlplusplus3t64, libjson-glib-1.0-0, libglib2.0-0t64 (>= 2.84), libyaml-0-2, libcurl4t64, libgit2-1.9, libstdc++6 (>= 14), libgcc-s1, libc6 (>= 2.41), libarchive13t64, libxml2
Suggests: ffmpeg, vim, tmux, openssh-client, gvfs-backends, fonts-noto-cjk, poppler-utils
Description: GTK terminal with split panes and command history
 Compare and export command output, work in multiple shells, preview
 files, and run notebooks from one window.
CONTROL
dpkg-deb --root-owner-group --build "$staging" "build/temper_${version}_${arch}.deb"
