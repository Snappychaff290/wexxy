#!/bin/sh
# Installs what the wake word needs into ~/.local/share/wexxy/wake: a private
# Python environment with the Vosk speech recognizer, and its small English
# model (about 100 MB together). Nothing is installed system-wide.
set -eu

DIR="${XDG_DATA_HOME:-$HOME/.local/share}/wexxy/wake"
MODEL=vosk-model-small-en-us-0.15

command -v uv >/dev/null || { echo "The wake word needs uv to set up Python. Install it with: omarchy pkg add uv" >&2; exit 1; }
mkdir -p "$DIR"
cd "$DIR"

echo "Setting up Python in $DIR/venv"
[ -x venv/bin/python ] || uv venv -q venv
uv pip install -q --python venv/bin/python vosk

if [ ! -d model ]; then
  echo "Downloading the speech model"
  curl -fL --progress-bar -o model.zip "https://alphacephei.com/vosk/models/$MODEL.zip"
  unzip -q model.zip
  mv "$MODEL" model
  rm model.zip
fi
echo "The wake word is ready. Turn it on with: wexxy wake on"
