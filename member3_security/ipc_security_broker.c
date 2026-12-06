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
#define EXPECTED_AUTH_TOKEN     0x5A112026  // Secret password all teammates must use
#define MAX_REGISTERED_CLIENTS  8           // Max programs that can subscribe for alerts

// Keeps track of programs (like Member 2's actuator) waiting for emergency alerts
typedef struct {
    int             rcvid;   // Client's reply ID
    int             scoid;   // Client's connection ID (used to clean up if they disconnect)
    struct sigevent event;   // The alert event to trigger
    bool            active;  // True if this slot is currently in use
} EventSubscriber_t;

static SmartHomeMsg_t    g_latest_state;                  // Saves the newest house sensor & device status
static bool              g_has_state = false;             // True once we receive our first sensor reading
static EventSubscriber_t g_subscribers[MAX_REGISTERED_CLIENTS];

// Set to false when running with "--baseline" (turns off security checks for the demo)
static bool g_enforce_security_policy = true;

/* =========================================================================
 * 2. HELPER FUNCTIONS (CHECKSUM & EMERGENCY ALERTS)
 * ========================================================================= */

// Creates a simple math fingerprint (XOR) to check if a message was tampered with
static uint32_t calculate_checksum(const SmartHomeMsg_t *msg) {
    uint32_t sum = 0;
    sum ^= (uint32_t)msg->msg_type;
    sum ^= msg->auth_token;
    sum ^= msg->sensor_data.sample_id;
    sum ^= (uint32_t)msg->sensor_data.door_open;
    sum ^= (uint32_t)(msg->fan_active ? 1 : 0);
    sum ^= (uint32_t)(msg->alarm_active ? 1 : 0);
    return sum;
}

// Saves a client's alert info so we can notify them later without blocking
static void register_subscriber(int rcvid, int scoid, const struct sigevent *ev) {
    if (ev == NULL || ev->sigev_notify == SIGEV_NONE) {
        return;
    }
    for (int i = 0; i < MAX_REGISTERED_CLIENTS; i++) {
        // Reuse an empty slot or update an existing client
        if (!g_subscribers[i].active || g_subscribers[i].scoid == scoid) {
            g_subscribers[i].rcvid  = rcvid;
            g_subscribers[i].scoid  = scoid;
            g_subscribers[i].event  = *ev;
            g_subscribers[i].active = true;
            printf("[Member 3 Broker] Client subscribed for emergency alerts (scoid=%d)\n", scoid);
            return;
        }
    }
}

// Sends an instant wake-up alert (event) to all subscribed programs (like Member 2)
static void broadcast_async_event(int event_code) {
    for (int i = 0; i < MAX_REGISTERED_CLIENTS; i++) {
        if (g_subscribers[i].active) {
            g_subscribers[i].event.sigev_value.sival_int = event_code;
            if (MsgDeliverEvent(g_subscribers[i].rcvid, &g_subscribers[i].event) == -1) {
                perror("[Member 3 Broker] Failed to deliver alert");
                g_subscribers[i].active = false; // Disable if client is gone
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
    // Check if the user started the program with "--baseline" for the buggy demo run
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

    // Clear memory before starting
    memset(&g_latest_state, 0, sizeof(g_latest_state));
    memset(g_subscribers, 0, sizeof(g_subscribers));

    // Open our named "post office" channel so other programs can find us by name
    name_attach_t *attach = name_attach(NULL, BROKER_ATTACH_NAME, 0);
    if (attach == NULL) {
        perror("[Member 3 Broker] Could not create named channel");
        return EXIT_FAILURE;
    }
    printf("[Member 3 Broker] Ready at /dev/name/local/%s (chid=%d)\n",
           BROKER_ATTACH_NAME, attach->chid);

    SmartHomeMsg_t msg;    // Incoming message box
    SmartHomeMsg_t reply;  // Outgoing reply box
    struct _msg_info info; // Info about who sent the message (like their PID)
    int rcvid;

    // Run forever, waiting for messages or emergency pulses
    while (1) {
        // Pause here until a client sends a message or a QNX pulse arrives
        rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);
        if (rcvid == -1) {
            perror("[Member 3 Broker] Error receiving message");
            continue;
        }

        /* -----------------------------------------------------------------
         * PART A: HANDLE PULSES (rcvid == 0 means it's a quick signal, not a full message)
         * ----------------------------------------------------------------- */
        if (rcvid == 0) {
            if (msg.hdr.code == _PULSE_CODE_DISCONNECT) {
                // A client program closed or crashed -> clean up its connection
                printf("[Member 3 Broker] Client disconnected (scoid=%d). Cleaning up.\n",
                       msg.hdr.scoid);
                for (int i = 0; i < MAX_REGISTERED_CLIENTS; i++) {
                    if (g_subscribers[i].active && g_subscribers[i].scoid == msg.hdr.scoid) {
                        g_subscribers[i].active = false;
                    }
                }
                ConnectDetach(msg.hdr.scoid);

            } else if (msg.hdr.code == PULSE_CODE_TEMP_HIGH) {
                // Member 1 detected temperature > 30°C -> warn Member 2
                printf("[Member 3 PULSE] High Temp Alert (> %.1f C)! Value=%d\n",
                       TEMP_THRESHOLD_C, msg.hdr.value.sival_int);
                broadcast_async_event(PULSE_CODE_TEMP_HIGH);

            } else if (msg.hdr.code == PULSE_CODE_DOOR_INTRUSION) {
                // Member 1 detected door opened illegally -> turn on alarm & warn Member 2
                printf("[Member 3 PULSE] DOOR INTRUSION! Triggering alarm.\n");
                g_latest_state.alarm_active = true;
                broadcast_async_event(PULSE_CODE_DOOR_INTRUSION);

            } else if (msg.hdr.code == PULSE_CODE_WATCHDOG_ALERT) {
                // System liveness warning -> forward alert
                printf("[Member 3 PULSE] Watchdog alert received!\n");
                broadcast_async_event(PULSE_CODE_WATCHDOG_ALERT);

            } else {
                printf("[Member 3 PULSE] Received other pulse code: %d\n", msg.hdr.code);
            }
            continue; // Pulses don't need a MsgReply, so go back to waiting
        }

        /* -----------------------------------------------------------------
         * PART B: HANDLE FULL MESSAGES (Requires checking security & replying)
         * ----------------------------------------------------------------- */
        memset(&reply, 0, sizeof(reply));

        // Step 1: Security Guard Check (only active in QNX Resolution Mode)
        if (g_enforce_security_policy) {
            // Check 1: Does the sender have the right secret password?
            if (msg.auth_token != EXPECTED_AUTH_TOKEN) {
                printf("[Security BLOCK] Wrong password (0x%X) from PID %d!\n",
                       msg.auth_token, info.pid);
                MsgError(rcvid, EACCES); // Reject sender with "Permission Denied"
                continue;
            }

            // Check 2: Does the math fingerprint match? (Catches corrupted/tampered data)
            if (msg.checksum != 0 && msg.checksum != calculate_checksum(&msg)) {
                printf("[Security BLOCK] Tampered data (bad checksum 0x%X) from PID %d!\n",
                       msg.checksum, info.pid);
                MsgError(rcvid, EBADMSG); // Reject sender with "Bad Message"
                continue;
            }
        }

        // Step 2: Post Office Routing (Process the valid message and reply)
        switch (msg.msg_type) {
            case MSG_TYPE_TELEMETRY:
                if (msg.sensor_data.sample_id > 0) {
                    // Case 1: Member 1 is sending new sensor data to save
                    // Security Rule: Don't let an incoming update accidentally turn off an active intrusion alarm
                    if (g_enforce_security_policy && g_latest_state.alarm_active && !msg.alarm_active) {
                        printf("[Security POLICY] Kept intrusion alarm locked ON.\n");
                        msg.alarm_active = true;
                    }
                    g_latest_state = msg;
                    g_has_state = true;
                    printf("[Member 3 Broker] Saved Sample #%u | Temp=%.2fC | Hum=%.1f%% | Door=%d | Fan=%d | Alarm=%d\n",
                           msg.sensor_data.sample_id,
                           msg.sensor_data.filtered_temp_c,
                           msg.sensor_data.humidity_pct,
                           msg.sensor_data.door_open,
                           msg.fan_active,
                           msg.alarm_active);
                } else {
                    // Case 2: Member 4 is asking for the latest house update (sample_id == 0)
                    printf("[Member 3 Broker] Sending latest house state to PID %d.\n", info.pid);
                }

                // Send the latest house status back to the caller so they can unblock
                reply = g_has_state ? g_latest_state : msg;
                reply.msg_type = MSG_TYPE_TELEMETRY;
                MsgReply(rcvid, EOK, &reply, sizeof(reply));
                break;

            case MSG_TYPE_ACTUATOR_LOG:
                // Member 2 is reporting that it turned the fan or alarm ON/OFF
                g_latest_state.fan_active   = msg.fan_active;
                g_latest_state.alarm_active = msg.alarm_active;
                printf("[Member 3 Broker] Updated actuator state (Fan=%d, Alarm=%d)\n",
                       msg.fan_active, msg.alarm_active);
                reply = g_latest_state;
                reply.msg_type = MSG_TYPE_ACTUATOR_LOG;
                MsgReply(rcvid, EOK, &reply, sizeof(reply));
                break;

            case MSG_TYPE_FAULT_INJECT:
                // Member 4 pressed a "chaos test" button -> alert the system
                printf("[Member 3 Broker] Fault test triggered by Member 4 (PID %d)!\n", info.pid);
                broadcast_async_event(PULSE_CODE_WATCHDOG_ALERT);
                reply = g_latest_state;
                reply.msg_type = MSG_TYPE_FAULT_INJECT;
                MsgReply(rcvid, EOK, &reply, sizeof(reply));
                break;

            default:
                // Unknown message type
                printf("[Member 3 Broker] Unknown message type 0x%X from PID %d\n",
                       msg.msg_type, info.pid);
                MsgError(rcvid, ENOSYS);
                break;
        }
    }

    // Close the channel if the loop ever exits
    name_detach(attach, 0);
    return EXIT_SUCCESS;
}