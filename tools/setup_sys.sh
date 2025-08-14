#!/usr/bin/env bash

set -e -u -x -o pipefail

# Set sys
echo "1" |  tee /proc/sys/vm/overcommit_memory
echo 2000 | tee /proc/sys/vm/nr_hugepages

SYSCTL_CONF="/etc/sysctl.d/10-somnia.conf"

# Make changes permanent by adding to sysctl
echo "# Required for somnia" >> $SYSCTL_CONF
echo "vm.nr_hugepages = 2000" >> $SYSCTL_CONF
echo "vm.overcommit_memory = 1" >> $SYSCTL_CONF
