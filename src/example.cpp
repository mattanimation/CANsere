#include <iostream>
#include <thread>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <linux/can.h>
#include <linux/can/raw.h>

// Function to create and bind a CAN socket to the specified interface
int create_can_socket(const char* ifname) {
    int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        perror("Error creating socket");
        return -1;
    }

    struct ifreq ifr;
    std::strcpy(ifr.ifr_name, ifname);
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        perror("Error getting interface index");
        close(s);
        return -1;
    }

    struct sockaddr_can addr;
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("Error binding socket");
        close(s);
        return -1;
    }

    return s;
}

// Thread function for sending CAN frames
void send_thread(int sock) {
    struct can_frame frame;
    frame.can_id = 0x123;  // Arbitrary CAN ID
    frame.can_dlc = 4;     // Data length: 4 bytes for float

    float temperature = 25.5f;  // Starting temperature, increment for demo

    while (true) {
        // Prepare data: encode temperature as float
        std::memcpy(frame.data, &temperature, sizeof(float));

        // Send the frame
        if (write(sock, &frame, sizeof(struct can_frame)) != sizeof(struct can_frame)) {
            perror("Error sending frame");
            break;
        }

        std::cout << "Sent CAN message with temperature " << temperature << "°C" << std::endl;

        temperature += 0.5f;  // Increment for next send
        sleep(2);  // Send every 2 seconds
    }
}

// Thread function for receiving and parsing CAN frames
void receive_thread(int sock) {
    struct can_frame frame;

    while (true) {
        // Read a frame
        ssize_t nbytes = read(sock, &frame, sizeof(struct can_frame));
        if (nbytes < 0) {
            perror("Error reading frame");
            break;
        } else if (nbytes != sizeof(struct can_frame)) {
            std::cerr << "Incomplete frame received" << std::endl;
            continue;
        }

        // Parse the message
        std::cout << "Received CAN frame with ID 0x" << std::hex << frame.can_id
                  << ", DLC " << std::dec << static_cast<int>(frame.can_dlc) << std::endl;

        // Example parsing: if ID matches 0x123 and DLC >=4, interpret as temperature
        if (frame.can_id == 0x123 && frame.can_dlc >= 4) {
            float temperature;
            std::memcpy(&temperature, frame.data, sizeof(float));
            std::cout << "Parsed temperature: " << temperature << "°C" << std::endl;
        } else {
            // Generic hex dump for other messages
            std::cout << "Data: ";
            for (int i = 0; i < frame.can_dlc; ++i) {
                std::cout << std::hex << static_cast<int>(frame.data[i]) << " ";
            }
            std::cout << std::dec << std::endl;
        }
    }
}

int main() {
    const char* ifname = "vcan0";  // Change to your CAN interface if needed

    // Create separate sockets for send and receive to avoid potential threading issues
    int send_sock = create_can_socket(ifname);
    if (send_sock < 0) return 1;

    int recv_sock = create_can_socket(ifname);
    if (recv_sock < 0) {
        close(send_sock);
        return 1;
    }

    // Launch threads
    std::thread sender(send_thread, send_sock);
    std::thread receiver(receive_thread, recv_sock);

    // Wait for threads to finish (they run infinitely, so Ctrl+C to stop)
    sender.join();
    receiver.join();

    // Cleanup (won't reach here in this example)
    close(send_sock);
    close(recv_sock);

    return 0;
}