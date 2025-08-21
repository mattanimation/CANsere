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

typedef struct ActuatorCommand {
    uint8_t actuator_id;  // Actuator ID (e.g., 1 for left-front knee)
    float target_position; // Target angle (radians)
    float max_velocity;   // Max velocity (rad/s)
} ActuatorCommand; // 9 bytes

// CAN FD message structure for system stats
typedef struct {
    uint32_t can_id;          // CAN ID (11-bit or 29-bit)
    uint8_t dlc;              // Data Length Code (0–64 bytes for CAN FD)
    uint8_t data[64];         // Data payload (up to 64 bytes for CAN FD)
} CanFdMessage;

// System status data structure
typedef struct {
    uint8_t cpu_usage;        // CPU usage (0–100%)
    uint16_t memory_used_kb;  // Memory used in KB (0–65535 KB)
    uint16_t memory_total_kb; // Total memory in KB
    uint8_t temperature;      // System temperature in °C (0–255°C)
    uint8_t status_flags;     // Status flags (e.g., bit 0: error, bit 1: warning)
    uint32_t timestamp_ms;    // Timestamp in milliseconds
} SystemStats;

// Function to encode system stats into a CAN FD message
void encode_system_stats(CanFdMessage *msg, SystemStats *stats) {
    msg->can_id = 0x100; // Example CAN ID for system status
    msg->dlc = 8;        // Using 8 bytes for this example

    msg->data[0] = stats->cpu_usage;
    msg->data[1] = (stats->memory_used_kb >> 8) & 0xFF; // High byte
    msg->data[2] = stats->memory_used_kb & 0xFF;       // Low byte
    msg->data[3] = (stats->memory_total_kb >> 8) & 0xFF;
    msg->data[4] = stats->memory_total_kb & 0xFF;
    msg->data[5] = stats->temperature;
    msg->data[6] = stats->status_flags;
    msg->data[7] = (stats->timestamp_ms >> 24) & 0xFF; // High byte of timestamp
    // Add more bytes for timestamp or other fields as needed
}

// Function to decode system stats from a CAN FD message
void decode_system_stats(CanFdMessage *msg, SystemStats *stats) {
    stats->cpu_usage = msg->data[0];
    stats->memory_used_kb = (msg->data[1] << 8) | msg->data[2];
    stats->memory_total_kb = (msg->data[3] << 8) | msg->data[4];
    stats->temperature = msg->data[5];
    stats->status_flags = msg->data[6];
    stats->timestamp_ms = (msg->data[7] << 24); // Add more bytes if needed
}

// Constants
const int CAN_ID_A = 0x123;
const int CAN_ID_B = 0x234;
const int DATA_PER_FRAME = 55; // 55 bytes data + 4 bytes header + 4 bytes MAC + 1 byte CRC = 64 bytes
const int TOTAL_BYTES_MYSTRUCT = sizeof(MyStruct); // 1033 bytes
const int TOTAL_BYTES_ACTUATOR = sizeof(ActuatorCommand); // 9 bytes
const int NUM_FRAMES_MYSTRUCT = (TOTAL_BYTES_MYSTRUCT + DATA_PER_FRAME - 1) / DATA_PER_FRAME; // 19 frames
const int NUM_FRAMES_ACTUATOR = 1; // 9 bytes fits in one frame

const int MAX_RETRIES = 3; // Max send retries
const int TIMEOUT_MS = 5000; // 5-second timeout for receiving all frames
const uint8_t SECRET_KEY[] = {0x1A, 0x2B, 0x3C, 0x4D}; // Shared secret (4 bytes for demo)

// Global flag for graceful shutdown
volatile bool running = true;

// Signal handler for Ctrl+C
void signal_handler(int) {
    running = false;
}

// Simple HMAC simulation (for demo; replace with SipHash or HMAC in production)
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

    // Set CAN ID filter
    // struct can_filter filter;
    // filter.can_id = CAN_ID_A;
    // filter.can_mask = CAN_SFF_MASK;
    // if (setsockopt(s, SOL_CAN_RAW, CAN_RAW_FILTER, &filter, sizeof(filter)) < 0) {
    //     log_error("Failed to set CAN filter");
    //     close(s);
    //     return -1;
    // }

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
    ActuatorCommand cmd;
    cmd.max_velocity = 0.23;
    cmd.target_position = 1.5;

    static uint16_t counter = 0;

    struct canfd_frame frame;
    frame.flags = 0; // No BRS

    for(int i=0; i < 2; i++){
        uint8_t* raw_data;
        int total_bytes, num_frames;
        uint32_t can_id;

        if (i == 0) {
            raw_data = reinterpret_cast<uint8_t*>(&data);
            total_bytes = TOTAL_BYTES_MYSTRUCT;
            num_frames = NUM_FRAMES_MYSTRUCT;
            can_id = CAN_ID_A;
        } else {
            raw_data = reinterpret_cast<uint8_t*>(&cmd);
            total_bytes = TOTAL_BYTES_ACTUATOR;
            num_frames = NUM_FRAMES_ACTUATOR;
            can_id = CAN_ID_B;
        }

        frame.can_id = can_id;

        for (int seq = 0; seq < num_frames && running; ++seq) {
            frame.len = 4; // Header: seq + total_frames + counter
            frame.data[0] = static_cast<uint8_t>(seq);
            frame.data[1] = static_cast<uint8_t>(num_frames);
            frame.data[2] = static_cast<uint8_t>(counter >> 8);
            frame.data[3] = static_cast<uint8_t>(counter & 0xFF);

            // Copy up to DATA_PER_FRAME bytes of data
            int bytes_to_copy = std::min(DATA_PER_FRAME, total_bytes - seq * DATA_PER_FRAME);
            for (int j = 0; j < bytes_to_copy; ++j) {
                frame.data[j + 4] = raw_data[seq * DATA_PER_FRAME + j];
                frame.len++;
            }

            // Add MAC
            uint32_t mac = simple_hmac(frame.data, frame.len, SECRET_KEY, sizeof(SECRET_KEY));
            std::memcpy(&frame.data[frame.len], &mac, 4);
            frame.len += 4;

            // Calculate CRC8 (over header + data + MAC)
            frame.data[frame.len] = calculate_crc8(frame.data, frame.len);
            frame.len++;

            // Retry logic
            int retries = 0;
            bool sent = false;
            while (retries < MAX_RETRIES && !sent && running) {
                ssize_t ret = write(sock, &frame, sizeof(struct canfd_frame));
                if (ret == sizeof(struct canfd_frame)) {
                    sent = true;
                    std::cout << "Sent CAN FD frame " << seq << " with " << bytes_to_copy << " data bytes on CAN ID 0x" << std::hex << can_id << std::dec << std::endl;
                } else {
                    retries++;
                    log_error("Failed to send frame " + std::to_string(seq) + " on CAN ID 0x" + std::to_string(can_id) + ", retry " + std::to_string(retries) + ": " + std::string(strerror(errno)));
                    usleep(100000); // 100ms delay before retry
                }
            }

            if (!sent) {
                log_error("Abandoning frame " + std::to_string(seq) + " on CAN ID 0x" + std::to_string(can_id) + " after " + std::to_string(MAX_RETRIES) + " retries");
                break;
            }
            usleep(10000); // 10ms delay between frames
        }
        counter++;
    }

    if (running) {
        std::cout << "Finished sending data " << std::endl;
    } else {
        log_error("Sender thread terminated due to shutdown signal");
    }
}

int main() {
    // Set up signal handler
    signal(SIGINT, signal_handler);

    const char* ifname = "vcan0";

    // Create sockets
    int send_sock = create_canfd_socket(ifname);
    if (send_sock < 0) return 1;

    // Launch threads
    std::thread sender(send_thread, send_sock);
    // Wait for threads to finish
    sender.join();

    // Cleanup
    close(send_sock);
    std::cout << "Program terminated cleanly" << std::endl;

    return 0;
}