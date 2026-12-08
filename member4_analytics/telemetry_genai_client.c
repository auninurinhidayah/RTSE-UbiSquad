#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "../include/shared_defs.h"

#define HOST_IP     "10.0.2.2"
#define HOST_PORT   5005

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static long long now_ms(void) {
    return (long long)(now_ns() / 1000000ULL);
}

static uint32_t simple_checksum(const SmartHomeMsg_t *msg) {
    return (uint32_t)(msg->msg_type + msg->auth_token + msg->sensor_data.sample_id);
}

static void send_udp_to_host(int udp_sock, struct sockaddr_in *dest, const char *json) {
    sendto(udp_sock, json, strlen(json), 0,
           (struct sockaddr *)dest, sizeof(*dest));
}

int main(int argc, char *argv[]) {
    int baseline_mode = 0;
    int fault_mode = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "baseline") == 0) {
            baseline_mode = 1;
        } else if (strcmp(argv[i], "fault") == 0) {
            fault_mode = 1;
        }
    }

    int udp_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (udp_sock < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_in dest;
    memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    dest.sin_port = htons(HOST_PORT);
    if (inet_pton(AF_INET, HOST_IP, &dest.sin_addr) != 1) {
        perror("inet_pton");
        close(udp_sock);
        return 1;
    }

    /* Connect to Member 3's ipc_security_broker using QNX native IPC */
    int coid = name_open(BROKER_ATTACH_NAME, 0);
    if (coid == -1) {
        printf("[INFO] '%s' not running yet; running standalone test mode.\n", BROKER_ATTACH_NAME);
    }

    long long start_ms = now_ms();

    for (int seq = 1; seq <= 10; seq++) {
        /* Baseline mode injects a transient error (temporary delay/hiccup) */
        if (baseline_mode && (seq % 3 == 0)) {
            printf("[BASELINE] Transient error at seq=%d (temporary stall)\n", seq);
            usleep(400000);
            continue;
        }

        SmartHomeMsg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.hdr.type = _IO_MSG;
        msg.msg_type = (fault_mode && seq == 5) ? MSG_TYPE_FAULT_INJECT : MSG_TYPE_TELEMETRY;
        msg.auth_token = 0x1234ABCD;
        msg.sensor_data.sample_id = (uint32_t)seq;
        msg.sensor_data.raw_temp_c = 24.0f + (seq * 0.3f);
        msg.sensor_data.filtered_temp_c = msg.sensor_data.raw_temp_c;
        msg.sensor_data.humidity_pct = 60.0f + (seq * 0.5f);
        msg.sensor_data.door_open = 0;
        msg.sensor_data.timestamp_ns = now_ns();
        msg.fan_active = (msg.sensor_data.filtered_temp_c > TEMP_THRESHOLD_C);
        msg.alarm_active = false;
        msg.checksum = simple_checksum(&msg);

        int reply_status = 0;
        if (coid != -1) {
            if (MsgSend(coid, &msg, sizeof(msg), &reply_status, sizeof(reply_status)) == -1) {
                perror("MsgSend");
            }
        }

        long long elapsed_ms = now_ms() - start_ms;
        char json[256];
        snprintf(json, sizeof(json),
                 "{\"seq\":%d,\"device\":\"hvac_living_room\",\"temp_c\":%.1f,\"elapsed_ms\":%lld,\"mode\":\"%s\",\"msg_type\":%u}",
                 seq, msg.sensor_data.filtered_temp_c, elapsed_ms,
                 baseline_mode ? "baseline" : (fault_mode ? "fault_test" : "qnx_resolution"),
                 msg.msg_type);

        send_udp_to_host(udp_sock, &dest, json);
        printf("Sent: %s\n", json);
        usleep(200000);
    }

    if (coid != -1) {
        name_close(coid);
    }
    close(udp_sock);
    return 0;
}