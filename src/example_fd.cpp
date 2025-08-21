#include <iostream>
#include <thread>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <poll.h>
#include <csignal>
#include <ctime>

// Define the struct
typedef struct MyStruct {
    int temp;           // 4 bytes
    float range;        // 4 bytes
    bool someVal;       // 1 byte
    int values[256];    // 1024 bytes
} MyStruct;

// Constants
const int CAN_ID = 0x123;
const int DATA_PER_FRAME = 61; // 61 bytes data + 2 bytes header + 1 byte CRC
const int TOTAL_BYTES = sizeof(MyStruct); // 1033 bytes
const int NUM_FRAMES = (TOTAL_BYTES + DATA_PER_FRAME - 1) / DATA_PER_FRAME; // 17 frames
const int MAX_RETRIES = 3; // Max send retries
const int TIMEOUT_MS = 5000; // 5-second timeout for receiving all frames

// Global flag for graceful shutdown
volatile bool running = true;

// Signal handler for Ctrl+C
void signal_handler(int) {
    running = false;
}

// Simple CRC8 calculation
uint8_t calculate_crc8(const uint8_t* data, int len) {
    uint8_t crc = 0xFF;
    for (int i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int j = 0; j < 8; ++j) {
            crc = (crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1;
        }
    }
    return crc;
}

// Log function with timestamp
void log_error(const std::string& msg) {
    time_t now = time(nullptr);
    char time_str[32];
    ctime_r(&now, time_str);
    time_str[strlen(time_str) - 1] = '\0'; // Remove newline
    std::cerr << "[" << time_str << "] ERROR: " << msg << std::endl;
}

// Create and bind CAN FD socket
int create_canfd_socket(const char* ifname) {
    int s = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (s < 0) {
        log_error("Failed to create socket: " + std::string(strerror(errno)));
        return -1;
    }

    int enable_fd = 1;
    if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FD_FRAMES, &enable_fd, sizeof(enable_fd)) < 0) {
        log_error("Failed to enable CAN FD");
        close(s);
        return -1;
    }

    struct ifreq ifr;
    std::strcpy(ifr.ifr_name, ifname);
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        log_error("Failed to get interface index for " + std::string(ifname));
        close(s);
        return -1;
    }

    struct sockaddr_can addr;
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        log_error("Failed to bind socket to " + std::string(ifname));
        close(s);
        return -1;
    }

    return s;
}

// Sender thread: serialize and send MyStruct with retries
void send_thread(int sock) {
    MyStruct data;
    data.temp = 25;
    data.range = 12.5f;
    data.someVal = true;
    for (int i = 0; i < 256; ++i) data.values[i] = i;

    struct canfd_frame frame;
    frame.can_id = CAN_ID;
    frame.flags = 0; // No BRS
    uint8_t* raw_data = reinterpret_cast<uint8_t*>(&data);

    for (int seq = 0; seq < NUM_FRAMES && running; ++seq) {
        frame.len = 2; // Header: seq + total_frames
        frame.data[0] = static_cast<uint8_t>(seq);
        frame.data[1] = static_cast<uint8_t>(NUM_FRAMES);

        // Copy up to 61 bytes of data
        int bytes_to_copy = std::min(DATA_PER_FRAME, TOTAL_BYTES - seq * DATA_PER_FRAME);
        for (int i = 0; i < bytes_to_copy; ++i) {
            frame.data[i + 2] = raw_data[seq * DATA_PER_FRAME + i];
            frame.len++;
        }

        // Calculate CRC8 (over header + data)
        frame.data[frame.len] = calculate_crc8(frame.data, frame.len);
        frame.len++;

        // Retry logic
        int retries = 0;
        bool sent = false;
        while (retries < MAX_RETRIES && !sent && running) {
            if (write(sock, &frame, sizeof(struct canfd_frame)) == sizeof(struct canfd_frame)) {
                sent = true;
                std::cout << "Sent CAN FD frame " << seq << " with " << bytes_to_copy << " data bytes" << std::endl;
            } else {
                retries++;
                log_error("Failed to send frame " + std::to_string(seq) + ", retry " + std::to_string(retries));
                usleep(100000); // 100ms delay before retry
            }
        }

        if (!sent) {
            log_error("Abandoning frame " + std::to_string(seq) + " after " + std::to_string(MAX_RETRIES) + " retries");
            break;
        }
        usleep(10000); // 10ms delay between frames
    }

    if (running) {
        std::cout << "Finished sending MyStruct (" << TOTAL_BYTES << " bytes in " << NUM_FRAMES << " frames)" << std::endl;
    } else {
        log_error("Sender thread terminated due to shutdown signal");
    }
}

// Receiver thread: receive and reassemble MyStruct with timeout
void receive_thread(int sock) {
    uint8_t buffer[TOTAL_BYTES] = {0};
    bool received[NUM_FRAMES] = {false};
    int received_count = 0;
    struct pollfd pfd;
    pfd.fd = sock;
    pfd.events = POLLIN;

    time_t start_time = time(nullptr);

    while (received_count < NUM_FRAMES && running) {
        // Check timeout
        if (difftime(time(nullptr), start_time) > TIMEOUT_MS / 1000.0) {
            log_error("Timeout waiting for all frames (received " + std::to_string(received_count) + "/" + std::to_string(NUM_FRAMES) + ")");
            break;
        }

        // Poll for data with 100ms timeout
        int ret = poll(&pfd, 1, 100);
        if (ret < 0) {
            log_error("Poll error: " + std::string(strerror(errno)));
            break;
        }
        if (ret == 0) continue; // No data, loop again

        struct canfd_frame frame;
        ssize_t nbytes = read(sock, &frame, sizeof(struct canfd_frame));
        if (nbytes != sizeof(struct canfd_frame)) {
            log_error("Incomplete frame read: " + std::to_string(nbytes) + " bytes");
            continue;
        }

        if (frame.can_id != CAN_ID) continue;

        // Validate header
        uint8_t seq = frame.data[0];
        uint8_t total_frames = frame.data[1];
        if (total_frames != NUM_FRAMES) {
            log_error("Invalid total_frames: " + std::to_string(total_frames) + ", expected " + std::to_string(NUM_FRAMES));
            continue;
        }
        if (seq >= NUM_FRAMES) {
            log_error("Invalid sequence number: " + std::to_string(seq));
            continue;
        }

        // Verify CRC
        uint8_t received_crc = frame.data[frame.len - 1];
        uint8_t calculated_crc = calculate_crc8(frame.data, frame.len - 1);
        if (received_crc != calculated_crc) {
            log_error("CRC mismatch for frame " + std::to_string(seq) + ": received 0x" + std::to_string(received_crc) + ", expected 0x" + std::to_string(calculated_crc));
            continue;
        }

        if (!received[seq]) {
            int data_bytes = frame.len - 3; // Exclude seq, total_frames, CRC
            int offset = seq * DATA_PER_FRAME;
            for (int i = 0; i < data_bytes; ++i) {
                buffer[offset + i] = frame.data[i + 2];
            }
            received[seq] = true;
            received_count++;
            std::cout << "Received CAN FD frame " << static_cast<int>(seq) << " (" << received_count << "/" << NUM_FRAMES << ")" << std::endl;
        }
    }

    // Check for missing frames
    if (received_count == NUM_FRAMES) {
        MyStruct data;
        std::memcpy(&data, buffer, TOTAL_BYTES);
        std::cout << "Reconstructed MyStruct: temp=" << data.temp
                  << ", range=" << data.range
                  << ", someVal=" << (data.someVal ? "true" : "false")
                  << ", values[0]=" << data.values[0]
                  << ", values[255]=" << data.values[255] << std::endl;
    } else {
        std::string missing;
        for (int i = 0; i < NUM_FRAMES; ++i) {
            if (!received[i]) missing += std::to_string(i) + " ";
        }
        log_error("Incomplete message, missing frames: " + missing);
    }
}

int main() {
    // Set up signal handler
    signal(SIGINT, signal_handler);

    const char* ifname = "vcan0";

    // Create sockets
    int send_sock = create_canfd_socket(ifname);
    if (send_sock < 0) return 1;

    int recv_sock = create_canfd_socket(ifname);
    if (recv_sock < 0) {
        close(send_sock);
        return 1;
    }

    // Launch threads
    std::thread sender(send_thread, send_sock);
    std::thread receiver(receive_thread, recv_sock);

    // Wait for threads to finish
    sender.join();
    receiver.join();

    // Cleanup
    close(send_sock);
    close(recv_sock);
    std::cout << "Program terminated cleanly" << std::endl;

    return 0;
}