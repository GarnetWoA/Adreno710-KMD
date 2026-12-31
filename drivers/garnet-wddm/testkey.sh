# Sourced from the repo root: what the miniport tests depend on. test.sh writes it after a PASS, new.sh skips the tests while it is the same.
W=drivers/garnet-wddm
key=$({ find drivers/garnet-wddm drivers/garnet-gpu drivers/garnet-gmuboot \( -name out -o -name phone \) -prune -o -type f ! -name '.*' ! -name garnetwddm_full.inf ! -name '*.ps1' -print0 |
   LC_ALL=C sort -z | xargs -0 sha256sum; sha256sum "$W"/*.ps1; grep -v '^DriverVer=' "$W/garnetwddm_full.inf"; sha256sum tools/kmdf_toolchain/SOURCES.txt; clang --version; } | sha256sum | cut -d' ' -f1)
