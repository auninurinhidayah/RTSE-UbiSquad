#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <errno.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "shared_defs.h"

#define FILTER_WINDOW_SIZE 5
#define PULSE_PRIORITY     20

/* Helper: Get monotonic timestamp in nanoseconds for timing & profiling */
static uint64_t get_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Helper: Moving average filter to smooth injected DHT11 sensor noise */
static float apply_moving_average(float new_sample) {
    static float history[FILTER_WINDOW_SIZE] = {25.0f, 25.0f, 25.0f, 25.0f, 25.0f};
    static int idx = 0;
    float sum = 0.0f;

    history[idx] = new_sample;
    idx = (idx + 1) % FILTER_WINDOW_SIZE;

    for (int i = 0; i < FILTER_WINDOW_SIZE; i++) {
        sum += history[i];
    }
    return sum / FILTER_WINDOW_SIZE;
}

/* Helper: Push filtered reading into shared ring buffer for Member 2 */
static void push_to_ring_buffer(SensorReading_t reading) {
#if ENABLE_MUTEX_SYNC
    pthread_mutex_lock(&g_buffer_mutex);
#endif

    // Write to ring buffer head
    g_ring_buffer.buffer[g_ring_buffer.head] = reading;
    g_ring_buffer.head = (g_ring_buffer.head + 1) % RING_BUFFER_SIZE;

    if (g_ring_buffer.count < RING_BUFFER_SIZE) {
        g_ring_buffer.count++;
    } else {
        // Buffer full: overwrite oldest sample and advance tail
        g_ring_buffer.tail = (g_ring_buffer.tail + 1) % RING_BUFFER_SIZE;
    }

#if ENABLE_MUTEX_SYNC
    // Wake up Member 2's actuator_ctrl thread immediately
    pthread_cond_signal(&g_data_ready_cond);
    pthread_mutex_unlock(&g_buffer_mutex);
#endif
}

/* Main Thread Entry Point for Member 1 (Spawned by RTSE-UbiSquad.c) */
void* sensor_node_thread(void* arg) {
    (void)arg;
    printf("[Member 1 - Sensor Node] Starting periodic edge sampling (%d ms)...\n", SENSOR_PERIOD_MS);

    /* 1. Connect to Member 3's IPC Security Broker channel (if running) */
    int broker_coid = name_open(BROKER_ATTACH_NAME, 0);
    if (broker_coid == -1) {
        printf("[Member 1 - Warning] Could not connect to '%s' yet (will retry on anomaly).\n", BROKER_ATTACH_NAME);
    }

    /* 2. Setup QNX Channel & Periodic POSIX Timer (CLOCK_MONOTONIC) */
    int chid = ChannelCreate(0);
    int self_coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

    struct sigevent event;
    SIGEV_PULSE_INIT(&event, self_coid, SIGEV_PULSE_PRIO_INHERIT, _PULSE_CODE_MINAVAIL, 0);

    timer_t timer_id;
    if (timer_create(CLOCK_MONOTONIC, &event, &timer_id) == -1) {
        perror("[Member 1] timer_create failed");
        return NULL;
    }

    struct itimerspec itime;
    itime.it_value.tv_sec = 0;
    itime.it_value.tv_nsec = SENSOR_PERIOD_MS * 1000000L;
    itime.it_interval.tv_sec = 0;
    itime.it_interval.tv_nsec = SENSOR_PERIOD_MS * 1000000L;
    timer_settime(timer_id, 0, &itime, NULL);

    /* 3. Periodic Sampling Loop */
    uint32_t sample_counter = 0;
    struct _pulse pulse;

    while (g_system_running) {
        // Block cleanly until the 500 ms POSIX timer fires a pulse
        int rcvid = MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL);
        if (rcvid != 0) continue;

        sample_counter++;

        // Simulate DHT11 baseline (~26.5°C) + random sensor noise (-1.0 to +1.0°C)
        float noise = ((float)(rand() % 200) / 100.0f) - 1.0f;
        float raw_temp = 26.5f + noise;

        // Every 20 cycles (10 seconds), simulate a heat spike (> 30°C) for testing
        if (sample_counter % 20 == 0) {
            raw_temp = 34.5f;
        }

        // Smooth out noise with moving average filter
        float filtered_temp = apply_moving_average(raw_temp);
        float humidity = 55.0f + ((float)(rand() % 100) / 10.0f);

        // Every 30 cycles (15 seconds), simulate an MC-38 door intrusion event
        int door_status = (sample_counter % 30 == 0) ? 1 : 0;

        // Build sensor packet
        SensorReading_t reading = {
            .sample_id       = sample_counter,
            .raw_temp_c      = raw_temp,
            .filtered_temp_c = filtered_temp,
            .humidity_pct    = humidity,
            .door_open       = door_status,
            .timestamp_ns    = get_time_ns()
        };

        // Push to shared ring buffer for Member 2
        push_to_ring_buffer(reading);

        printf("[M1 Sensor #%u] Raw: %.2f°C | Filtered: %.2f°C | Hum: %.1f%% | Door: %s\n",
               sample_counter, raw_temp, filtered_temp, humidity,
               door_status ? "OPEN (INTRUSION!)" : "CLOSED");

        // Lazy-reconnect to Member 3 if Member 3 started after Process 1
        if (broker_coid == -1) {
            broker_coid = name_open(BROKER_ATTACH_NAME, 0);
        }

        // Fire high-priority QNX Pulses on threshold breach or intrusion
        if (broker_coid != -1) {
            if (filtered_temp > TEMP_THRESHOLD_C) {
                printf("  -> [M1 ALERT] Temp > %.1f°C! Sending PULSE_CODE_TEMP_HIGH to Broker...\n", TEMP_THRESHOLD_C);
                MsgSendPulse(broker_coid, PULSE_PRIORITY, PULSE_CODE_TEMP_HIGH, (int)(filtered_temp * 100));
            }
            if (door_status == 1) {
                printf("  -> [M1 ALERT] Door Breach! Sending PULSE_CODE_DOOR_INTRUSION to Broker...\n");
                MsgSendPulse(broker_coid, PULSE_PRIORITY, PULSE_CODE_DOOR_INTRUSION, 1);
            }
        }
    }

    /* 4. Cleanup */
    timer_delete(timer_id);
    if (broker_coid != -1) name_close(broker_coid);
    ConnectDetach(self_coid);
    ChannelDestroy(chid);
    return NULL;
}