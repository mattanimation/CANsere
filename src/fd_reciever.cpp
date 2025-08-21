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

// Define the structs
typedef struct MyStruct {
    int temp;           // 4 bytes
    float range;        // 4 bytes
    bool someVal;       // 1 byte
    int values[256];    // 1024 bytes
} MyStruct;

typedef struct ActuatorCommand {
    uint8_t actuator_id;  // Actuator ID (e.g., 1 for left-front knee)
    float target_position; // Target angle (radians)
    float max_velocity;   // Max velocity (rad/s)
} ActuatorCommand; // 9 bytes

// Constants
const int CAN_ID_A = 0x123;
const int CAN_ID_B = 0x234;
const int DATA_PER_FRAME = 55; // 55 bytes data + 4 bytes header + 4 bytes MAC + 1 byte CRC = 64 bytes
const int TOTAL_BYTES_MYSTRUCT = sizeof(MyStruct); // 1033 bytes
const int TOTAL_BYTES_ACTUATOR = sizeof(ActuatorCommand); // 9 bytes
const int NUM_FRAMES_MYSTRUCT = (TOTAL_BYTES_MYSTRUCT + DATA_PER_FRAME - 1) / DATA_PER_FRAME; // 19 frames
const int NUM_FRAMES_ACTUATOR = 1; // 9 bytes fits in one frame
const int TIMEOUT_MS = 5000; // 5-second timeout for receiving all frames
const uint8_t SECRET_KEY[] = {0x1A, 0x2B, 0x3C, 0x4D}; // Shared secret (4 bytes for demo)

// Global flag for graceful shutdown
volatile bool running = true;

// Signal handler for Ctrl+C
void signal_handler(int) {
    running = false;
}

// Simple HMAC simulation
uint32_t simple_hmac(const uint8_t* data, int len, const uint8_t* key, int key_len) {
    uint32_t hash = 0;
    for (int i = 0; i < len; ++i) {
        hash ^= (data[i] ^ key[i % key_len]);
        hash = (hash << 1) | (hash >> 31);
    }
    return hash;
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
        log_error("Failed to enable CAN FD: " + std::string(strerror(errno)));
        close(s);
        return -1;
    }

    struct ifreq ifr;
    std::strcpy(ifr.ifr_name, ifname);
    if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
        log_error("Failed to get interface index for " + std::string(ifname) + ": " + std::string(strerror(errno)));
        close(s);
        return -1;
    }

    struct sockaddr_can addr;
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    // Set CAN ID filter for CAN_ID_A and CAN_ID_B
    struct can_filter filter[2];
    filter[0].can_id = CAN_ID_A;
    filter[0].can_mask = CAN_SFF_MASK;
    filter[1].can_id = CAN_ID_B;
    filter[1].can_mask = CAN_SFF_MASK;
    if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FILTER, &filter, sizeof(filter)) < 0) {
        log_error("Failed to set CAN filter: " + std::string(strerror(errno)));
        close(s);
        return -1;
    }

    if (bind(s, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        log_error("Failed to bind socket to " + std::string(ifname) + ": " + std::string(strerror(errno)));
        close(s);
        return -1;
    }

    return s;
}

// Receiver thread: receive and reassemble MyStruct and ActuatorCommand
void receive_thread(int sock) {
    uint8_t buffer_mystruct[TOTAL_BYTES_MYSTRUCT] = {0};
    uint8_t buffer_actuator[TOTAL_BYTES_ACTUATOR] = {0};
    bool received_mystruct[NUM_FRAMES_MYSTRUCT] = {false};
    bool received_actuator[NUM_FRAMES_ACTUATOR] = {false};
    int received_count_mystruct = 0;
    int received_count_actuator = 0;
    static uint16_t last_counter_mystruct = 0;
    static uint16_t last_counter_actuator = 0;

    struct pollfd pfd;
    pfd.fd = sock;
    pfd.events = POLLIN;

    time_t start_time = time(nullptr);

    while ((received_count_mystruct < NUM_FRAMES_MYSTRUCT || received_count_actuator < NUM_FRAMES_ACTUATOR) && running) {
        // Check timeout
        if (difftime(time(nullptr), start_time) > TIMEOUT_MS / 1000.0) {
            log_error("Timeout waiting for frames: MyStruct received " + std::to_string(received_count_mystruct) + "/" + std::to_string(NUM_FRAMES_MYSTRUCT) +
                      ", ActuatorCommand received " + std::to_string(received_count_actuator) + "/" + std::to_string(NUM_FRAMES_ACTUATOR));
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
            log_error("Incomplete frame read: " + std::to_string(nbytes) + " bytes, errno: " + std::string(strerror(errno)));
            continue;
        }

        // Validate CAN ID
        bool is_mystruct = (frame.can_id == CAN_ID_A);
        bool is_actuator = (frame.can_id == CAN_ID_B);
        if (!is_mystruct && !is_actuator) {
            log_error("Unexpected CAN ID: 0x" + std::to_string(frame.can_id));
            continue;
        }

        // Validate header
        uint8_t seq = frame.data[0];
        uint8_t total_frames = frame.data[1];
        uint16_t counter = (frame.data[2] << 8) | frame.data[3];

        int expected_frames = is_mystruct ? NUM_FRAMES_MYSTRUCT : NUM_FRAMES_ACTUATOR;
        if (total_frames != expected_frames) {
            log_error("Invalid total_frames for CAN ID 0x" + std::to_string(frame.can_id) + ": " + std::to_string(total_frames) + ", expected " + std::to_string(expected_frames));
            continue;
        }
        if (seq >= expected_frames) {
            log_error("Invalid sequence number for CAN ID 0x" + std::to_string(frame.can_id) + ": " + std::to_string(seq));
            continue;
        }

        // Verify counter for replay protection
        uint16_t& last_counter = is_mystruct ? last_counter_mystruct : last_counter_actuator;
        if (counter <= last_counter) {
            log_error("Replay attack detected for CAN ID 0x" + std::to_string(frame.can_id) + ", counter: " + std::to_string(counter));
            continue;
        }

        // Verify CRC
        uint8_t received_crc = frame.data[frame.len - 1];
        uint8_t calculated_crc = calculate_crc8(frame.data, frame.len - 1);
        if (received_crc != calculated_crc) {
            log_error("CRC mismatch for frame " + std::to_string(seq) + " on CAN ID 0x" + std::to_string(frame.can_id) +
                      ": received 0x" + std::to_string(received_crc) + ", expected 0x" + std::to_string(calculated_crc));
            continue;
        }

        // Verify MAC
        uint32_t received_mac;
        std::memcpy(&received_mac, &frame.data[frame.len - 5], 4);
        uint32_t calculated_mac = simple_hmac(frame.data, frame.len - 5, SECRET_KEY, sizeof(SECRET_KEY));
        if (received_mac != calculated_mac) {
            log_error("MAC verification failed for frame " + std::to_string(seq) + " on CAN ID 0x" + std::to_string(frame.can_id));
            continue;
        }

        // Process frame based on CAN ID
        uint8_t* buffer = is_mystruct ? buffer_mystruct : buffer_actuator;
        bool* received = is_mystruct ? received_mystruct : received_actuator;
        int& received_count = is_mystruct ? received_count_mystruct : received_count_actuator;
        int total_bytes = is_mystruct ? TOTAL_BYTES_MYSTRUCT : TOTAL_BYTES_ACTUATOR;

        if (!received[seq]) {
            int data_bytes = frame.len - 9; // Exclude header (4), MAC (4), CRC (1)
            int offset = seq * DATA_PER_FRAME;
            int bytes_to_copy = std::min(data_bytes, total_bytes - offset);
            for (int i = 0; i < bytes_to_copy; ++i) {
                buffer[offset + i] = frame.data[i + 4];
            }
            received[seq] = true;
            received_count++;
            last_counter = counter;
            std::cout << "Received CAN FD frame " << static_cast<int>(seq) << " (" << received_count << "/" << expected_frames << ") on CAN ID 0x" << std::hex << frame.can_id << std::dec << std::endl;
        }

        // Check if complete message received
        if (received_count == expected_frames) {
            if (is_mystruct) {
                MyStruct data;
                std::memcpy(&data, buffer_mystruct, TOTAL_BYTES_MYSTRUCT);
                std::cout << "Reconstructed MyStruct: temp=" << data.temp
                          << ", range=" << data.range
                          << ", someVal=" << (data.someVal ? "true" : "false")
                          << ", values[0]=" << data.values[0]
                          << ", values[255]=" << data.values[255] << std::endl;
            } else {
                ActuatorCommand cmd;
                std::memcpy(&cmd, buffer_actuator, TOTAL_BYTES_ACTUATOR);
                std::cout << "Reconstructed ActuatorCommand: actuator_id=" << static_cast<int>(cmd.actuator_id)
                          << ", target_position=" << cmd.target_position
                          << ", max_velocity=" << cmd.max_velocity << std::endl;
            }
            // Reset for next message
            received_count = 0;
            std::fill(received, received + expected_frames, false);
            start_time = time(nullptr); // Reset timeout
        }
    }

    // Log missing frames if incomplete
    if (received_count_mystruct < NUM_FRAMES_MYSTRUCT) {
        std::string missing;
        for (int i = 0; i < NUM_FRAMES_MYSTRUCT; ++i) {
            if (!received_mystruct[i]) missing += std::to_string(i) + " ";
        }
        log_error("Incomplete MyStruct message, missing frames: " + missing);
    }
    if (received_count_actuator < NUM_FRAMES_ACTUATOR) {
        std::string missing;
        for (int i = 0; i < NUM_FRAMES_ACTUATOR; ++i) {
            if (!received_actuator[i]) missing += std::to_string(i) + " ";
        }
        log_error("Incomplete ActuatorCommand message, missing frames: " + missing);
    }
}

int main() {
    // Set up signal handler
    signal(SIGINT, signal_handler);

    const char* ifname = "vcan0";

    // Create socket
    int recv_sock = create_canfd_socket(ifname);
    if (recv_sock < 0) {
        return 1;
    }

    // Launch receiver thread
    std::thread receiver(receive_thread, recv_sock);
    receiver.join();

    // Cleanup
    close(recv_sock);
    std::cout << "Program terminated cleanly" << std::endl;

    return 0;
}