#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <linux/can.h>
#include <linux/can/raw.h>

int main() {
    int s;
    struct sockaddr_can addr;
    struct ifreq ifr;
    struct can_frame frame;

    // Create CAN socket
    s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        perror("Error creating socket");
        return 1;
    }

    // Specify the interface (vcan0)
    strcpy(ifr.ifr_name, "vcan0");
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        perror("Error getting interface index");
        return 1;
    }

    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    // Bind socket to the interface
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("Error binding socket");
        return 1;
    }

    // Prepare the CAN frame
    frame.can_id = 0x123;  // Arbitrary CAN ID
    frame.can_dlc = 4;     // Data length: 4 bytes for float

    float temperature = 25.5;  // Example temperature in °C
    memcpy(frame.data, &temperature, sizeof(float));  // Copy float to data bytes

    // Send the frame
    if (write(s, &frame, sizeof(struct can_frame)) != sizeof(struct can_frame)) {
        perror("Error sending frame");
        return 1;
    }

    printf("Sent CAN message with temperature %.2f°C\n", temperature);

    // Clean up
    close(s);
    return 0;
}
