#! /usr/bin/env bash

set -e -x

# Install kubectl.
apt update && apt install -y curl
curl -LO "https://dl.k8s.io/release/$(curl -L -s https://dl.k8s.io/release/stable.txt)/bin/linux/amd64/kubectl"
install -o root -g root -m 0755 kubectl /usr/local/bin/kubectl
kubectl get nodes

# Update the host settings, chroot-ing into the host's root directory, to effectively
# run this script on the host.
if chroot /root /scripts/update-node-settings-on-host.sh; then
  
  # This script exited 0, meaning no settings need to be changed, and we can remove the startup taint, if it exists.
  kubectl taint nodes $NODE_NAME startup-taint.cluster-autoscaler.kubernetes.io/node-setup=value:NoSchedule- || true

  # And make sure the node is uncordoned.
  kubectl uncordon $NODE_NAME || true

  # And then sleep forever, so the daemon set doesnt restart this script.
  sleep infinity

else

  # This script exited 1, meaning settings were updated and we need to restart the node. Drain the node.
  kubectl drain $NODE_NAME --ignore-daemonsets

  # And reboot after exiting this script, so that the pod can complete successfully.
  # We run this in a detached docker container so that this container can finish before we reboot.
  chroot /root docker run --privileged --detach \
    -v /usr/bin/systemctl:/usr/bin/systemctl \
    -v /run/systemd/system:/run/systemd/system \
    -v /var/run/dbus/system_bus_socket:/var/run/dbus/system_bus_socket \
    ubuntu bash -c "sleep 5; systemctl reboot"

fi
