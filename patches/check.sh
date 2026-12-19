#!/bin/sh
# Launch from the repository root on Linux. No changes to the checkout.
set -eu
base=4a04b195443f1fd3cb27a899f9e0fed970b0353b
root=$(pwd)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
git archive "$base" xv6 > "$tmp/base.tar"
for dir in combined numbered; do
    mkdir "$tmp/$dir"
    tar -xf "$tmp/base.tar" -C "$tmp/$dir"
done
git -C "$tmp/combined" apply --check "$root/patches/combined.patch"
git -C "$tmp/combined" apply "$root/patches/combined.patch"
for n in 1 2 3; do
    git -C "$tmp/numbered" apply "$root/patches/member$n.patch"
done
diff -qr "$tmp/combined/xv6" "$tmp/numbered/xv6"
git archive HEAD xv6 > "$tmp/head.tar"
tar -xf "$tmp/head.tar" -C "$tmp"
diff -qr "$tmp/combined/xv6" "$tmp/xv6"
echo 'PASS combined and numbered patches match the committed xv6 tree'
make -C "$tmp/combined/xv6" fs.img xv6.img
echo 'Run nettest, limittest and cachetest in the guest. Ctrl+A then X exits.'
make -C "$tmp/combined/xv6" qemu-nox
