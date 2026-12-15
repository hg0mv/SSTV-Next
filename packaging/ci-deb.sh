#!/bin/sh
# Test build of the Debian/Ubuntu package from the committed state of this git tree.
#   packaging/ci-deb.sh VERSION [SERIES]      e.g. packaging/ci-deb.sh 1.1~ci42 noble
# The .deb goes to build-deb/. Used by .github/workflows/test-builds.yml; needs
# dpkg-dev, debhelper and the Build-Depends of packaging/debian/control.
set -e
VER=${1:?usage: $0 VERSION [SERIES]}
SERIES=${2:-unstable}
top=$(git rev-parse --show-toplevel)
out=$top/build-deb
rm -rf "$out"; mkdir -p "$out/src"
git -C "$top" archive HEAD | tar -x -C "$out/src"
cp -r "$out/src/packaging/debian" "$out/src/debian"
echo "3.0 (native)" > "$out/src/debian/source/format"     # a test build: no orig tarball
{
    printf 'sstv-next (%s) %s; urgency=medium\n\n  * Test build of git %s.\n\n' \
        "$VER" "$SERIES" "$(git -C "$top" rev-parse --short HEAD)"
    printf ' -- SSTV Next test build <hg0mv@users.noreply.github.com>  %s\n\n' "$(date -R)"
    cat "$out/src/debian/changelog"
} > "$out/changelog" && mv "$out/changelog" "$out/src/debian/changelog"
cd "$out/src"
dpkg-buildpackage -us -uc -b
ls -l "$out"/*.deb
