#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <errno.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "../include/shared_defs.h"

/* =========================================================================
 * 1. SETTINGS & STORED DATA
 * ========================================================================= */
#define EXPECTED_AUTH_TOKEN     0x1234ABCD  // token used by all
#define MAX_REGISTERED_CLIENTS  8

typedef struct {
    int             rcvid;
    int             scoid;
    struct sigevent event;
    bool            active;
} EventSubscriber_t;

static SmartHomeMsg_t    g_latest_state;                  // Saves newest smart home status
static bool              g_has_state = false;
static EventSubscriber_t g_subscribers[MAX_REGISTERED_CLIENTS];

// Set to false when running with "--baseline" (turns off security checks for the demo)
static bool g_enforce_security_policy = true;

/* =========================================================================
 * 2. HELPER FUNCTIONS (CHECKSUM & EMERGENCY ALERTS)
 * ========================================================================= */

// Matches Member 4's simple_checksum() formula
static uint32_t calculate_checksum(const SmartHomeMsg_t *msg) {
    return (uint32_t)(msg->msg_type + msg->auth_token + msg->sensor_data.sample_id);
}

// Sends an instant wake-up alert (event) to subscribed processes (e.g., Member 2)
static void broadcast_async_event(int event_code) {
    for (int i = 0; i < MAX_REGISTERED_CLIENTS; i++) {
        if (g_subscribers[i].active) {
            g_subscribers[i].event.sigev_value.sival_int = event_code;
            if (MsgDeliverEvent(g_subscribers[i].rcvid, &g_subscribers[i].event) == -1) {
                perror("[Member 3 Broker] Failed to deliver alert");
                g_subscribers[i].active = false;
            } else {
                printf("[Member 3 Broker] Sent emergency alert (code=%d) to scoid=%d\n",
                       event_code, g_subscribers[i].scoid);
            }
        }
    }
}

/* =========================================================================
 * 3. MAIN SERVER LOOP (POST OFFICE & SECURITY GUARD)
 * ========================================================================= */
int main(int argc, char *argv[]) {
    if (argc > 1 && strcmp(argv[1], "--baseline") == 0) {
        g_enforce_security_policy = false;
        printf("=================================================================\n");
        printf("[Member 3 Broker] BASELINE MODE: Security & alarm locks are OFF\n");
        printf("=================================================================\n");
    } else {
        printf("=================================================================\n");
        printf("[Member 3 Broker] QNX RESOLUTION MODE: Security & locks are ON\n");
        printf("=================================================================\n");
    }

    memset(&g_latest_state, 0, sizeof(g_latest_state));
    memset(g_subscribers, 0, sizeof(g_subscribers));

    // Open named IPC channel ("smarthome_ipc_broker") so Members 1, 2, 4 can connect
    name_attach_t *attach = name_attach(NULL, BROKER_ATTACH_NAME, 0);
    if (attach == NULL) {
        perror("[Member 3 Broker] Could not create named channel");
        return EXIT_FAILURE;
    }
    printf("[Member 3 Broker] Ready at /dev/name/local/%s (chid=%d)\n",
           BROKER_ATTACH_NAME, attach->chid);

    SmartHomeMsg_t msg;
    struct _msg_info info;
    int rcvid;

    while (1) {
        rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);
        if (rcvid == -1) {
            perror("[Member 3 Broker] Error receiving message");
            continue;
        }

        /* -----------------------------------------------------------------
         * PART A: HANDLE QNX PULSES (rcvid == 0)
         * Receives high-priority threshold alerts from Member 1 & disconnects
         * ----------------------------------------------------------------- */
        if (rcvid == 0) {
            if (msg.hdr.code == _PULSE_CODE_DISCONNECT) {
                printf("[Member 3 Broker] Client disconnected (scoid=%d). Cleaning up.\n",
                       msg.hdr.scoid);
                for (int i = 0; i < MAX_REGISTERED_CLIENTS; i++) {
                    if (g_subscribers[i].active && g_subscribers[i].scoid == msg.hdr.scoid) {
                        g_subscribers[i].active = false;
                    }
                }
                ConnectDetach(msg.hdr.scoid);

            } else if (msg.hdr.code == PULSE_CODE_TEMP_HIGH) {
                float spiked_temp = msg.hdr.value.sival_int / 100.0f;
                g_latest_state.sensor_data.filtered_temp_c = spiked_temp;
                g_latest_state.fan_active = true;
                printf("[Member 3 PULSE] High Temp Alert (%.2f C > %.1f C)! Fan forced ON.\n",
                       spiked_temp, TEMP_THRESHOLD_C);
                broadcast_async_event(PULSE_CODE_TEMP_HIGH);

            } else if (msg.hdr.code == PULSE_CODE_DOOR_INTRUSION) {
                printf("[Member 3 PULSE] DOOR INTRUSION (MC-38)! Intrusion alarm locked ON.\n");
                g_latest_state.sensor_data.door_open = 1;
                g_latest_state.alarm_active = true;
                broadcast_async_event(PULSE_CODE_DOOR_INTRUSION);

            } else if (msg.hdr.code == PULSE_CODE_WATCHDOG_ALERT) {
                printf("[Member 3 PULSE] Watchdog alert received!\n");
                broadcast_async_event(PULSE_CODE_WATCHDOG_ALERT);

            } else {
                printf("[Member 3 PULSE] Received pulse code: %d\n", msg.hdr.code);
            }
            continue;
        }

        /* -----------------------------------------------------------------
         * PART B: HANDLE SYNCHRONOUS MESSAGES (rcvid > 0)
         * Validates auth_token & checksum, updates state, and replies with status
         * ----------------------------------------------------------------- */
        int reply_status = 0; // Matches Member 4's int reply_status buffer

        // Step 1: Security Guard Check (Active in QNX Resolution Mode)
        if (g_enforce_security_policy) {
            if (msg.auth_token != EXPECTED_AUTH_TOKEN) {
                printf("[Security BLOCK] Wrong password (0x%X) from PID %d!\n",
                       msg.auth_token, info.pid);
                MsgError(rcvid, EACCES);
                continue;
            }

            if (msg.checksum != calculate_checksum(&msg)) {
                printf("[Security BLOCK] Tampered data (bad checksum 0x%X != 0x%X) from PID %d!\n",
                       msg.checksum, calculate_checksum(&msg), info.pid);
                MsgError(rcvid, EBADMSG);
                continue;
            }
        }

        // Step 2: Post Office Routing & State Protection
        switch (msg.msg_type) {
            case MSG_TYPE_TELEMETRY:
                // Security Rule: If MC-38 door intrusion triggered alarm, prevent normal telemetry from clearing it
                if (g_enforce_security_policy && g_latest_state.alarm_active && !msg.alarm_active) {
                    printf("[Security POLICY] Blocked attempt to clear active intrusion alarm!\n");
                    msg.alarm_active = true;
                }
                g_latest_state = msg;
                g_has_state = true;
                printf("[Member 3 Broker] Verified Telemetry #%u | Temp=%.2fC | Hum=%.1f%% | Fan=%d | Alarm=%d\n",
                       msg.sensor_data.sample_id,
                       msg.sensor_data.filtered_temp_c,
                       msg.sensor_data.humidity_pct,
                       msg.fan_active,
                       msg.alarm_active);
                reply_status = 1; // 1 = OK / Verified
                MsgReply(rcvid, EOK, &reply_status, sizeof(reply_status));
                break;

            case MSG_TYPE_ACTUATOR_LOG:
                g_latest_state.fan_active   = msg.fan_active;
                g_latest_state.alarm_active = msg.alarm_active;
                printf("[Member 3 Broker] Actuator state logged (Fan=%d, Alarm=%d)\n",
                       msg.fan_active, msg.alarm_active);
                reply_status = 1;
                MsgReply(rcvid, EOK, &reply_status, sizeof(reply_status));
                break;

            case MSG_TYPE_FAULT_INJECT:
                printf("[Member 3 Broker] Fault-Injection alert received from Member 4 (PID %d)!\n",
                       info.pid);
                broadcast_async_event(PULSE_CODE_WATCHDOG_ALERT);
                reply_status = 2; // 2 = Fault acknowledged
                MsgReply(rcvid, EOK, &reply_status, sizeof(reply_status));
                break;

            default:
                printf("[Member 3 Broker] Unknown message type 0x%X from PID %d\n",
                       msg.msg_type, info.pid);
                MsgError(rcvid, ENOSYS);
                break;
        }
    }

    name_detach(attach, 0);
    return EXIT_SUCCESS;
}