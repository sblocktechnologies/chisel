#!/bin/sh
# doctor.sh: can this Mac build and run Chisel? (`make doctor`; `make` runs it
# once per checkout.) Exits 1 when something required is missing. Claude Code and
# tmux are optional, so without them it only says what will not work.
bad=0
ok()   { echo "ok    $1"; }
warn() { echo "warn  $1"; echo "      $2"; }
fail() { echo "FAIL  $1"; echo "      $2"; bad=1; }

if [ "$(uname -s)" != Darwin ]; then
    fail "macOS" "Chisel is a macOS app. It does not build on $(uname -s)."
    exit 1
fi
# uname says x86_64 in a shell that runs under Rosetta, so ask the hardware.
if [ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ]; then ok "Apple Silicon"
else fail "Apple Silicon" "This is an Intel Mac. Chisel builds for arm64 only."; fi

version=$(sw_vers -productVersion)
if [ "${version%%.*}" -ge 14 ]; then ok "macOS $version"
else fail "macOS $version" "Chisel needs macOS 14 or newer. Update in System Settings > General > Software Update."; fi

if xcode-select -p > /dev/null 2>&1; then
    for tool in clang make git; do
        if "/usr/bin/$tool" --version > /dev/null 2>&1; then ok "$tool"
        else fail "$tool" "It is installed but does not run. Try: sudo xcodebuild -license accept, or: xcode-select --install"; fi
    done
else
    fail "Xcode Command Line Tools (clang, make, git)" "Install them with: xcode-select --install"
fi

claude=
IFS=:
for dir in $PATH /opt/homebrew/bin "$HOME/.local/bin" /usr/local/bin; do
    [ -z "$claude" ] && [ -x "$dir/claude" ] && claude=$dir/claude
done
unset IFS
if [ -n "$claude" ]; then ok "Claude Code"
else warn "Claude Code not found" "Chisel works as a terminal, but Cmd-K needs it: https://claude.com/claude-code"; fi

if command -v tmux > /dev/null; then ok "tmux (only for make test)"
else warn "tmux not found" "Only make test uses it, and skips the comparison with tmux. To get it: brew install tmux"; fi
exit $bad
