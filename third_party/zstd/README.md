Zstandard 1.5.7, BSD-3-Clause (licenses/Zstandard.txt).
Upstream https://github.com/facebook/zstd commit f8745da6ff1ad1e7bab384bd1f9d742439278e99.
From build/single_file_libs run the upstream generator

    python combine.py -r ../../lib -x legacy/zstd_legacy.h -o zstddeclib.c zstddeclib-in.c

Only the standalone decoder is compiled into Windows builds.
