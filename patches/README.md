# Kernel patch status

There is no original xv6 source commit in the available history. The three author-specific patches and combined patch require that baseline plus the members' own kernel commits. The Linux integration diffs cannot be used as kernel patches.

Once the correct baseline exists, use each member's actual author identity and review the resulting files. The paths must refer to the kernel tree only.

    git format-patch "$BASE"..HEAD --author="$AUTHOR" --stdout -- xv6/ > "patches/member$NUMBER.patch"
    git diff "$BASE" HEAD -- xv6/ > patches/combined.patch

Verify the combined diff against a separate clean checkout of the baseline, boot that tree in QEMU and run netstats, forklimit and cachestat user tests. Do not apply the same diff on top of a tree that already contains it.
