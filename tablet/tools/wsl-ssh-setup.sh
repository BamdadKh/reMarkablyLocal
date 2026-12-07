#!/bin/bash
# Sets up a WSL-side ssh alias "rm" for the tablet.
# usage: bash tablet/tools/wsl-ssh-setup.sh <tablet-ip> [private key, default ~/.ssh/id_ed25519_remarkable]
set -e
RM_IP="${1:?usage: wsl-ssh-setup.sh <tablet-ip> [key]}"
KEY="${2:-$HOME/.ssh/id_ed25519_remarkable}"
mkdir -p ~/.ssh && chmod 700 ~/.ssh
[ "$KEY" -ef ~/.ssh/id_ed25519_remarkable ] || cp "$KEY" ~/.ssh/id_ed25519_remarkable
chmod 600 ~/.ssh/id_ed25519_remarkable
touch ~/.ssh/config && chmod 600 ~/.ssh/config
sed -i '/^# >>> rm-tablet/,/^# <<< rm-tablet/d' ~/.ssh/config
cat >> ~/.ssh/config <<C
# >>> rm-tablet
Host rm
  HostName $RM_IP
  User root
  IdentityFile ~/.ssh/id_ed25519_remarkable
  StrictHostKeyChecking accept-new
  ConnectTimeout 10
# <<< rm-tablet
C
ssh -o BatchMode=yes rm 'echo connected: $(hostname)'
