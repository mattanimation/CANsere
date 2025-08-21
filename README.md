# CANsere
send and receive examples with CAN / socketCAN in c / c++

## Setup
- run the `./scripts/vcan.sh` or `./scripts/vcan_fd.sh` to create vcan device
- `sudo apt-get install can-utils`

## Build
- `gcc src/example.c -o example`
- `gcc src/fd_sender.cpp -o fd_sender`
- `gcc src/fd_reciever.cpp -o fd_reciever`


## Run
- `./bin/example`
- `./bin/fd_sender`
- `./bin/fd_reciever`


