#!/bin/sh
# install.sh install|uninstall: put dist/Chisel.app in $PREFIX, or take it away
# (`make install`, `make uninstall`). PREFIX is /Applications, or ~/Applications
# when that is not writable.
cd "$(dirname "$0")/.." || exit 2
ID=com.sblocktechnologies.chisel
die() { echo "chisel: $1" >&2; exit 1; }

if [ -z "$PREFIX" ]; then
    PREFIX=/Applications
    [ -w "$PREFIX" ] || PREFIX=$HOME/Applications
    [ "$1" = uninstall ] && [ ! -d "$PREFIX/Chisel.app" ] && PREFIX=$HOME/Applications
fi
APP=$PREFIX/Chisel.app

if [ -e "$APP" ]; then
    # Another app may have the same name.
    id=
    [ -f "$APP/Contents/Info.plist" ] && id=$(/usr/libexec/PlistBuddy -c "Print CFBundleIdentifier" "$APP/Contents/Info.plist" 2>/dev/null)
    [ "$id" = "$ID" ] || die "$APP is another app (${id:-no bundle identifier}). Nothing was changed. Choose another folder with PREFIX=..."
    pid=$(/usr/sbin/lsof -t "$APP/Contents/MacOS/chisel" 2>/dev/null | head -1)
    [ -z "$pid" ] || die "Chisel is running from $APP (pid $pid). Nothing was changed. Quit it (its shells end with it), then try again."
fi

case $1 in
install)
    mkdir -p "$PREFIX" && [ -w "$PREFIX" ] || die "cannot write to $PREFIX. Choose another folder with PREFIX=..."
    rm -rf "$PREFIX/.Chisel.app.new"
    cp -R dist/Chisel.app "$PREFIX/.Chisel.app.new" || die "cannot copy to $PREFIX"
    rm -rf "$APP" && mv "$PREFIX/.Chisel.app.new" "$APP" || die "cannot replace $APP"
    echo
    echo "Installed $APP"
    echo
    echo "  1. Open it:       open \"$APP\""
    echo "  2. Press Cmd-K:   ask for a change, such as \"add a status bar with the git branch\""
    echo "  3. Requirements:  Cmd-K uses Claude Code and your Claude account, and compiles with the"
    echo "                    Xcode Command Line Tools. Run make doctor to check for both."
    ;;
uninstall)
    [ -d "$APP" ] || die "there is no Chisel.app in $PREFIX"
    rm -rf "$APP" || die "cannot remove $APP"
    echo "Removed $APP"
    echo "Your customizations are in ${CHISEL_HOME:-$HOME/.chisel} and were left alone. Delete that folder to remove them too."
    ;;
*) echo "usage: install.sh install|uninstall" >&2; exit 2 ;;
esac
