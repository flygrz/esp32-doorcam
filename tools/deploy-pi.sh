#!/bin/bash
set -euo pipefail

# Deployment-specific default. Keep this value in sync with doorcam-fstab,
# receiver.service.example, and --smb-output for the share name and mount
# location used by the target installation.
SMB_MOUNT=/mnt/nas-multimedia
CAMERA_DIRECTORY=raspicam

apt-get update -qq
apt-get install -y -qq cifs-utils

install -d -m 755 /opt/esp32-doorcam/tools
install -m 755 /tmp/receiver.py /opt/esp32-doorcam/tools/receiver.py

install -d -m 700 /etc/esp32-doorcam
chown root:pi /etc/esp32-doorcam
chmod 750 /etc/esp32-doorcam
cut -d= -f2- /tmp/receiver.env > /etc/esp32-doorcam/token
chown root:pi /etc/esp32-doorcam/token
chmod 640 /etc/esp32-doorcam/token
install -m 600 /tmp/cifs.creds /etc/esp32-doorcam/cifs.creds

install -d -o pi -g pi -m 755 \
  /var/lib/esp32-doorcam/incoming \
  /var/lib/esp32-doorcam/firmware
install -d -m 755 "$SMB_MOUNT"

sed -i "\# $SMB_MOUNT #d" /etc/fstab
cat /tmp/doorcam-fstab >> /etc/fstab

install -m 644 /tmp/receiver.service.example \
  /etc/systemd/system/esp32-doorcam-receiver.service

if ! mountpoint -q "$SMB_MOUNT"; then
  mount "$SMB_MOUNT"
fi
mkdir -p "$SMB_MOUNT/$CAMERA_DIRECTORY"

chown -R pi:pi /var/lib/esp32-doorcam
systemctl daemon-reload
systemctl enable --now esp32-doorcam-receiver.service

mountpoint "$SMB_MOUNT"
test -w "$SMB_MOUNT/$CAMERA_DIRECTORY"
systemctl --no-pager --full status esp32-doorcam-receiver.service
