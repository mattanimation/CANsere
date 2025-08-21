#!/bin/bash
[ "$UID" -eq 0 ] || exec sudo bash "$0" "$@" 
modprobe vcan
ip link add dev vcan0 type vcan
ip link set vcan0 type can bitrate 500000 dbitrate 2000000 fd on
ip link set up vcan0