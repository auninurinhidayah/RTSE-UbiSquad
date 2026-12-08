#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "shared_defs.h"

#define ACTUATOR_PRIO         25
#define WATCHDOG_PRIO         24
#define WATCHDOG_PERIOD_MS    250
#define WATCHDOG_TIMEOUT_NS   600000000ULL /* 600 ms liveness timeout */
#define ACTUATOR_DEADLINE_NS  15000000ULL  /* 15 ms relative deadline */

typedef struct {
    bool cooling_on;
    bool sleep_lights_off;
    bool door_locked;
    bool intruder_alarm;
    uint32_t last_sample_id;
} ActuatorState_t;

static ActuatorState_t g_actuator_state = {
    .cooling_on       = false,
    .sleep_lights_off = false,
    .door_locked      = true,
    .intruder_alarm   = false,
    .last_sample_id   = 0
};

static volatile uint64_t g_last_hb_ns = 0;
static uint64_t g_wcet_ns = 0;
static uint64_t g_deadline_misses = 0;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static bool pop_sensor_reading(SensorReading_t *out) {
    if (g_ring_buffer.count <= 0) {
        return false;
    }
    *out = g_ring_buffer.buffer[g_ring_buffer.tail];
    g_ring_buffer.tail = (g_ring_buffer.tail + 1) % RING_BUFFER_SIZE;
    g_ring_buffer.count--;
    return true;
}

static void send_alert_pulse(int code, int value, int prio) {
    int coid = name_open(BROKER_ATTACH_NAME, 0);
    if (coid != -1) {
        MsgSendPulse(coid, prio, code, value);
        name_close(coid);
    }
}

static void apply_actuator_actions(const SensorReading_t *reading) {
    /* Cooling / HVAC sustainability control */
    if (reading->filtered_temp_c > TEMP_THRESHOLD_C) {
        g_actuator_state.cooling_on = true;
    } else if (reading->filtered_temp_c < 22.0f) {
        g_actuator_state.cooling_on = false;
    }

    /* Sleep Mode lighting energy saving */
    g_actuator_state.sleep_lights_off = ((reading->sample_id / 10) % 2 == 1);

    /* Secure Mode door lock & intruder alarm */
    if (reading->door_open == 1) {
        g_actuator_state.door_locked = true;
        g_actuator_state.intruder_alarm = true;
    } else {
        g_actuator_state.intruder_alarm = false;
    }

    g_actuator_state.last_sample_id = reading->sample_id;

    printf("[M2 Actuator #%u] Temp: %.2fC | Cooling: %s | Lights: %s | Door: %s | Alarm: %s\n",
           reading->sample_id,
           reading->filtered_temp_c,
           g_actuator_state.cooling_on ? "ON" : "OFF",
           g_actuator_state.sleep_lights_off ? "OFF (Sleep)" : "ON",
           g_actuator_state.door_locked ? "LOCKED" : "UNLOCKED",
           g_actuator_state.intruder_alarm ? "ACTIVE!" : "NORMAL");

    if (g_actuator_state.intruder_alarm) {
        send_alert_pulse(PULSE_CODE_DOOR_INTRUSION, (int)reading->sample_id, ACTUATOR_PRIO);
    } else if (g_actuator_state.cooling_on) {
        send_alert_pulse(PULSE_CODE_TEMP_HIGH, (int)(reading->filtered_temp_c * 100), ACTUATOR_PRIO);
    }
}

static void* watchdog_thread(void *arg) {
    (void)arg;

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = WATCHDOG_PRIO;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    printf("[Member 2 - Watchdog] Started (period=%d ms, timeout=%llu ms).\n",
           WATCHDOG_PERIOD_MS, (unsigned long long)(WATCHDOG_TIMEOUT_NS / 1000000ULL));

    while (g_system_running) {
        usleep(WATCHDOG_PERIOD_MS * 1000);
        if (!g_system_running) {
            break;
        }

        uint64_t elapsed = now_ns() - g_last_hb_ns;
        if (elapsed > WATCHDOG_TIMEOUT_NS) {
            g_actuator_state.door_locked = true;
            g_actuator_state.intruder_alarm = true;
            printf("[M2 WATCHDOG] Actuator stalled for %.1f ms -> Failsafe LOCK engaged!\n",
                   elapsed / 1e6);
            send_alert_pulse(PULSE_CODE_WATCHDOG_ALERT, (int)(elapsed / 1000000ULL), WATCHDOG_PRIO);
        }
    }

    return NULL;
}

void* actuator_ctrl_thread(void *arg) {
    (void)arg;

    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = ACTUATOR_PRIO;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != EOK) {
        perror("[Member 2] SCHED_FIFO warning on actuator_ctrl_thread");
    }

    g_last_hb_ns = now_ns();

    pthread_t wd_tid;
    if (pthread_create(&wd_tid, NULL, watchdog_thread, NULL) != 0) {
        perror("[Member 2] Failed to create watchdog_thread");
        return NULL;
    }

    printf("[Member 2 - Actuator Ctrl] Started (deadline=%llu ms).\n",
           (unsigned long long)(ACTUATOR_DEADLINE_NS / 1000000ULL));

    while (g_system_running) {
        SensorReading_t reading;
        bool got_sample = false;

#if ENABLE_MUTEX_SYNC
        pthread_mutex_lock(&g_buffer_mutex);
        while (g_ring_buffer.count == 0 && g_system_running) {
            pthread_cond_wait(&g_data_ready_cond, &g_buffer_mutex);
        }
        if (!g_system_running) {
            pthread_mutex_unlock(&g_buffer_mutex);
            break;
        }
        got_sample = pop_sensor_reading(&reading);
        pthread_mutex_unlock(&g_buffer_mutex);
#else
        got_sample = pop_sensor_reading(&reading);
        if (!got_sample) {
            usleep(1000);
            continue;
        }
#endif

        if (got_sample) {
            uint64_t t_start = now_ns();
            apply_actuator_actions(&reading);
            uint64_t t_end = now_ns();

            uint64_t exec_ns = t_end - t_start;
            uint64_t e2e_ns = t_end - reading.timestamp_ns;

            if (exec_ns > g_wcet_ns) {
                g_wcet_ns = exec_ns;
            }
            if (e2e_ns > ACTUATOR_DEADLINE_NS) {
                g_deadline_misses++;
                printf("  -> [M2 DEADLINE MISS] Sample #%u latency: %.2f ms (WCET: %.2f ms)\n",
                       reading.sample_id, e2e_ns / 1e6, g_wcet_ns / 1e6);
            }

            g_last_hb_ns = t_end;
        }
    }

    pthread_join(wd_tid, NULL);

    printf("[Member 2 Summary] Max WCET: %.3f ms | Deadline Misses: %llu | Last Sample: #%u\n",
           g_wcet_ns / 1e6,
           (unsigned long long)g_deadline_misses,
           g_actuator_state.last_sample_id);

    return NULL;
}