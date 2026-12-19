# xv6 kernel demo

The untouched [MIT xv6-public x86 tree](https://github.com/mit-pdos/xv6-public/tree/eeb7b415dbcb12cc362d0783e41c3d1f44066b17) is commit 4a04b195443f1fd3cb27a899f9e0fed970b0353b under xv6/. The distribution retains its LICENSE. This is a separate OS exercise. The Linux HTTP processes do not run inside xv6.

## Boot the included implementation

On x86-64 Ubuntu, install make, gcc-multilib, binutils, perl and qemu-system-x86. From the repository root run

    make -C xv6 qemu-nox

At the xv6 prompt run nettest, limittest and cachetest separately. Each prints PASS or the first failing line. Press Ctrl+A then X to exit QEMU. For the graphical console use make -C xv6 qemu.

## Reproduce the clean patch check

Run sh patches/check.sh from the repository root to compare both sets against HEAD, build a temporary copy and boot it. For the manual combined-patch check, start with a clean, unbuilt xv6/ directory and use a temporary directory outside the repository.

    base=4a04b195443f1fd3cb27a899f9e0fed970b0353b
    tmp=$(mktemp -d)
    git archive "$base" xv6 | tar -x -C "$tmp"
    git -C "$tmp" apply --check "$PWD/patches/combined.patch"
    git -C "$tmp" apply "$PWD/patches/combined.patch"
    git diff --no-index --exit-code -- "$tmp/xv6" xv6
    make -C "$tmp/xv6" qemu-nox

Alternatively apply member1.patch, member2.patch and member3.patch in numeric order to a separate fresh copy. They share dispatch and build files. Do not apply both sets to one tree. The paths already include xv6/. Member numbers identify the assignment areas. The author headers identify Codex, which generated this implementation. The course requires students' own work and commit history. These files cannot establish individual student authorship.

## What the tests measure

- netstats (22) samples distinct readable pipes in the caller's file table. One unread byte represents one queued request. The kernel ignores duplicate descriptors, snapshots each pipe under its own lock and stores the aggregate in struct proc. No atomic snapshot across pipes or Linux TCP data is implied.
- forklimit (23) accepts 0 through NPROC. Zero prevents new forks. Existing children remain alive. Direct children occupy slots through wait, including zombies. A new process starts at NPROC. The limit survives exec. xv6 returns -1 on failure and has no errno interface.
- cachestat (24) returns free 4096-byte pages. The allocator updates its count alongside the freelist. cachetest sets a low watermark four pages below its starting value, allocates eight pages and releases them on crossing the threshold. This illustrates a cache policy inside xv6 independently of the Linux cache.
