#! /usr/bin/env bash

set -e -x

# This script is run in an ubuntu container, but the chroot has been set to the
# host's root. So it essentially runs on the host.

# Disable transparant huge pages.
echo never > /sys/kernel/mm/transparent_hugepage/enabled
echo never > /sys/kernel/mm/transparent_hugepage/defrag

# Disable hyperthreading.
echo off > /sys/devices/system/cpu/smt/control

# Look up the number of 1GB huge pages.
NUM_SET=$(cat /sys/kernel/mm/hugepages/hugepages-1048576kB/nr_hugepages)
if [[ "$NUM_SET" == "$NUM_HUGE_PAGES" ]]; then
  echo "We already have $NUM_HUGE_PAGES 1GB huge pages."
  
  # Exit 0, meaning nothing needs to be updated.
  exit 0
fi

# We need to change the number of huge pages. Edit the grub command line using
# these instructions: https://serverfault.com/questions/1032557/how-to-get-into-the-single-user-mode-in-linux-vm-in-google-cloud
GCP_GRUB_FILE="/etc/default/grub.d/50-cloudimg-settings.cfg"
EXTRA_GRUB_ARGUMENTS="default_hugepagesz=1G hugepagesz=1G hugepages=$NUM_HUGE_PAGES"

if [ ! -f "$GCP_GRUB_FILE.backup" ]; then
    # This is the first time running on this node. Create a backup.
    cp $GCP_GRUB_FILE "$GCP_GRUB_FILE.backup"
else
    # We have already run on this node. Replace the backup.
    cp "$GCP_GRUB_FILE.backup" $GCP_GRUB_FILE
fi

# Edit the file to add our arguments.
cat $GCP_GRUB_FILE | \
  sed -E "s/GRUB_CMDLINE_LINUX_DEFAULT=\"(.*)\"/GRUB_CMDLINE_LINUX_DEFAULT=\"\1 $EXTRA_GRUB_ARGUMENTS\"/g" \
  > grub_settings.cfg
cp grub_settings.cfg $GCP_GRUB_FILE
cat $GCP_GRUB_FILE

# Then update the grub parameters.
update-grub2

# Exit 1, meaning we changed settings and we need to reboot the node.
exit 1