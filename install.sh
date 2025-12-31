#!/usr/bin/env bash
set -euo pipefail

APP_ID="ttyx"
BIN_BUILD="ttyx"
BIN_INSTALL="/usr/local/bin/ttyx"

MAN_SRC="./ttyx.1"
MAN_INSTALL_DIR="/usr/local/share/man/man1"
MAN_INSTALL="${MAN_INSTALL_DIR}/ttyx.1"

DESKTOP_SRC="./ttyx.desktop"
DESKTOP_INSTALL="/usr/share/applications/ttyx.desktop"

echo "[ttyx] Installing ttyx editor..."

# --- sanity ---
if [[ ! -f "./ttyx.cpp" ]]; then
  echo "[ttyx] ERROR: ttyx.cpp not found. Run this from the project folder."
  exit 1
fi

# --- deps + build ---
echo "[ttyx] Building..."
make

if [[ ! -f "./${BIN_BUILD}" ]]; then
  echo "[ttyx] ERROR: build did not produce ./${BIN_BUILD}"
  exit 1
fi

# --- install binary ---
echo "[ttyx] Installing binary -> ${BIN_INSTALL}"
sudo install -m 755 "./${BIN_BUILD}" "${BIN_INSTALL}"
echo "[ttyx] Installing launcher -> /usr/local/bin/ttyx-launch"
sudo install -m 755 "./ttyx-launch" "/usr/local/bin/ttyx-launch"


# --- install man page ---
if [[ -f "${MAN_SRC}" ]]; then
  echo "[ttyx] Installing man page -> ${MAN_INSTALL}"
  sudo install -d "${MAN_INSTALL_DIR}"
  sudo install -m 644 "${MAN_SRC}" "${MAN_INSTALL}"

  # update man db if available (ignore failure)
  if command -v mandb >/dev/null 2>&1; then
    echo "[ttyx] Updating man database..."
    sudo mandb >/dev/null 2>&1 || true
  fi
else
  echo "[ttyx] (skip) man page not found: ${MAN_SRC}"
fi

# --- install desktop entry ---
if [[ -f "${DESKTOP_SRC}" ]]; then
  echo "[ttyx] Installing desktop entry -> ${DESKTOP_INSTALL}"
  sudo install -m 644 "${DESKTOP_SRC}" "${DESKTOP_INSTALL}"

  # update desktop db if available (ignore failure)
  if command -v update-desktop-database >/dev/null 2>&1; then
    echo "[ttyx] Updating desktop database..."
    sudo update-desktop-database >/dev/null 2>&1 || true
  fi
else
  echo "[ttyx] (skip) desktop file not found: ${DESKTOP_SRC}"
fi

echo
echo "[ttyx] Done."
echo "[ttyx] Try: ttyx test.txt"
echo "[ttyx] Man page: man ttyx"
