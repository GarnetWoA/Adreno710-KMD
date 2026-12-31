# Sourced by phone scripts: one shared SSH connection, opened apart so that ControlPersist never holds a caller's pipe (WIN_DISK_STALLS.md).
# Clients never become master; without a master they connect directly. ssh keeps the FIRST value of an option: overrides go before O.
T=${T:-garnet}; CP=${XDG_RUNTIME_DIR:-$HOME/.ssh}/garnet-%C
O=(-o BatchMode=yes -o ConnectTimeout=20 -o ServerAliveInterval=10 -o ServerAliveCountMax=6 -o ControlMaster=no -o "ControlPath=$CP")
link() { # [tries]: only the connection is retried, never a command
  local i
  for ((i=0; i<${1:-3}; i++)); do
    timeout 10 ssh "${O[@]}" -O check "$T" >/dev/null 2>&1 && return 0
    timeout 30 ssh -o ControlMaster=auto -o ControlPersist=600 "${O[@]}" -fN "$T" </dev/null >/dev/null 2>&1 9>&- && return 0 # 9: the master outlives the trial, never its lock
    sleep 2
  done
  return 1
}
unlink_ssh() { timeout 10 ssh "${O[@]}" -O exit "$T" >/dev/null 2>&1; return 0; }
dump_pending() { lsusb -d 05c6:900e 2>/dev/null | grep -q .; }
phone_state() { # state.ps1 without a file on the phone
  timeout 60 ssh "${O[@]}" "$T" "powershell -NoProfile -EncodedCommand $(iconv -t UTF-16LE "$SD/state.ps1" | base64 -w0)" 2>/dev/null | tr -d '\r'
}
g() { sed -n "s/^$1 //p" <<<"$s"; }
