#ifndef SHARED_DEFS_H
#define SHARED_DEFS_H

#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>

/* =========================================================================
 * 1. SYSTEM CONFIGURATION & THRESHOLDS (Member 1 & Member 2)
 * ========================================================================= */
#define RING_BUFFER_SIZE        16
#define SENSOR_PERIOD_MS        500     // 500 ms periodic sampling
#define TEMP_THRESHOLD_C        30.0f   // > 30°C triggers high-priority pulse
#define HUMIDITY_THRESHOLD_PCT  80.0f

// Toggle to 0 for Baseline Run (demonstrates race condition), 1 for QNX Resolution Run
#define ENABLE_MUTEX_SYNC       1

/* =========================================================================
 * 2. QNX IPC & PULSE DEFINITIONS (Member 1, Member 3 & Member 4)
 * ========================================================================= */
// Channel name registered by Member 3 (ipc_security_broker) via name_attach()
#define BROKER_ATTACH_NAME      "smarthome_ipc_broker"

// High-priority QNX Pulse codes sent via MsgSendPulse()
#define PULSE_CODE_TEMP_HIGH        (_PULSE_CODE_MINAVAIL + 1)
#define PULSE_CODE_DOOR_INTRUSION   (_PULSE_CODE_MINAVAIL + 2)
#define PULSE_CODE_WATCHDOG_ALERT   (_PULSE_CODE_MINAVAIL + 3)

// Synchronous message types sent via MsgSend() to Member 3
#define MSG_TYPE_TELEMETRY          0x01
#define MSG_TYPE_ACTUATOR_LOG       0x02
#define MSG_TYPE_FAULT_INJECT       0x03

/* =========================================================================
 * 3. SENSOR & ACTUATOR DATA STRUCTURES (Member 1 & Member 2 Shared Memory)
 * ========================================================================= */
typedef struct {
    uint32_t sample_id;
    float    raw_temp_c;        // Raw DHT11 temperature (with injected noise)
    float    filtered_temp_c;   // Moving-average filtered temperature
    float    humidity_pct;      // DHT11 humidity (%)
    int      door_open;         // MC-38 contact sensor: 0 = Closed, 1 = Open (Intrusion)
    uint64_t timestamp_ns;      // CLOCK_MONOTONIC timestamp
} SensorReading_t;

typedef struct {
    SensorReading_t buffer[RING_BUFFER_SIZE];
    int head;                   // Write index (updated by Member 1)
    int tail;                   // Read index (updated by Member 2)
    int count;                  // Number of unread samples in buffer
} SensorRingBuffer_t;

/* =========================================================================
 * 4. IPC MESSAGE PAYLOADS (Sent to Member 3 & Forwarded to Member 4 UDP)
 * ========================================================================= */
typedef struct {
    struct _pulse   hdr;        // Required QNX message header for MsgReceive()
    uint16_t        msg_type;
    uint32_t        auth_token; // Security token validated by Member 3
    uint32_t        checksum;   // Simple integrity checksum
    SensorReading_t sensor_data;
    bool            fan_active;
    bool            alarm_active;
} SmartHomeMsg_t;

/* =========================================================================
 * 5. SHARED SYNCHRONIZATION PRIMITIVES (Defined in RTSE-UbiSquad.c)
 * ========================================================================= */
extern SensorRingBuffer_t g_ring_buffer;
extern pthread_mutex_t    g_buffer_mutex;
extern pthread_cond_t     g_data_ready_cond;
extern volatile bool      g_system_running;

/* =========================================================================
 * 6. THREAD ENTRY PROTOTYPES (Process 1: Member 1 & Member 2)
 * ========================================================================= */
void* sensor_node_thread(void* arg);    // Implemented by Member 1
void* actuator_ctrl_thread(void* arg);  // Implemented by Member 2

#endif // SHARED_DEFS_H