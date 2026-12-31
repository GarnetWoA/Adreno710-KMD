# Sourced by the test scripts: mutants run side by side, each with its own $O. Needs $O; any failure ends the script at join.
P=$O J=$(nproc)
par() {
   while (($(jobs -rp | wc -l) >= J)); do wait -n || true; done
   ( trap 'r=$?; [ $r = 0 ] || : >"$P/failed"' EXIT; O=$(mktemp -d "$P/m.XXXXXX"); "$@"; rm -rf "$O" ) &
}
join() { wait; [ ! -e "$P/failed" ] || { echo "a mutant failed, see above"; exit 1; }; }
