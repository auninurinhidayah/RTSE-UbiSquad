#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include "shared_defs.h"

/* =========================================================================
 * 1. GLOBAL SHARED MEMORY DEFINITIONS (Declared extern in shared_defs.h)
 * ========================================================================= */
SensorRingBuffer_t g_ring_buffer;
pthread_mutex_t    g_buffer_mutex    = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t     g_data_ready_cond = PTHREAD_COND_INITIALIZER;
volatile bool      g_system_running  = true;

/* Toggle to 1 once Member 2 adds actuator_ctrl.c to member2_actuator/ */
#define ENABLE_MEMBER2_ACTUATOR 1

/* Clean shutdown handler (Ctrl+C or SIGTERM) */
static void handle_sigint(int sig) {
    (void)sig;
    printf("\n[Process 1] Shutdown signal received. Stopping threads cleanly...\n");
    g_system_running = false;
    pthread_cond_broadcast(&g_data_ready_cond);
}

int main(void) {
    printf("============================================================\n");
    printf("  RTSE-UbiSquad: Smart Home Edge Process (Process 1)          \n");
    printf("  Mutex Synchronization: %s\n", ENABLE_MUTEX_SYNC ? "ENABLED (Resolution)" : "DISABLED (Baseline)");
    printf("============================================================\n");

    /* Register signal handlers for graceful exit */
    signal(SIGINT, handle_sigint);
    signal(SIGTERM, handle_sigint);

    /* Zero-initialize the shared ring buffer */
    memset(&g_ring_buffer, 0, sizeof(SensorRingBuffer_t));

    /* Configure real-time FIFO scheduling attributes for Member 1 */
    pthread_t sensor_tid;
    pthread_attr_t sensor_attr;
    struct sched_param sensor_param;

    pthread_attr_init(&sensor_attr);
    pthread_attr_setinheritsched(&sensor_attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&sensor_attr, SCHED_FIFO);
    sensor_param.sched_priority = 15; // Mid-high priority (Member 2 actuator uses higher e.g. 20)
    pthread_attr_setschedparam(&sensor_attr, &sensor_param);

    /* Spawn Member 1: Edge Sensor & Context-Awareness Thread */
    if (pthread_create(&sensor_tid, &sensor_attr, sensor_node_thread, NULL) != 0) {
        // Fallback to default attributes if target permissions restrict SCHED_FIFO
        perror("[Process 1] SCHED_FIFO fallback to default scheduler");
        if (pthread_create(&sensor_tid, NULL, sensor_node_thread, NULL) != 0) {
            perror("[Process 1] Failed to create sensor_node_thread");
            return EXIT_FAILURE;
        }
    }
    pthread_attr_destroy(&sensor_attr);

#if ENABLE_MEMBER2_ACTUATOR 
    /* Spawn Member 2: Hard Real-Time Actuator & Safety Thread */
    pthread_t actuator_tid;
    pthread_attr_t actuator_attr;
    struct sched_param actuator_param;

    pthread_attr_init(&actuator_attr);
    pthread_attr_setinheritsched(&actuator_attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&actuator_attr, SCHED_FIFO);
    actuator_param.sched_priority = 20; // Highest priority per assignment spec
    pthread_attr_setschedparam(&actuator_attr, &actuator_param);

    if (pthread_create(&actuator_tid, &actuator_attr, actuator_ctrl_thread, NULL) != 0) {
        pthread_create(&actuator_tid, NULL, actuator_ctrl_thread, NULL);
    }
    pthread_attr_destroy(&actuator_attr);
#endif

    /* Wait for worker threads to finish */
    pthread_join(sensor_tid, NULL);

#if ENABLE_MEMBER2_ACTUATOR
    pthread_join(actuator_tid, NULL);
#endif

    /* Cleanup synchronization primitives */
    pthread_mutex_destroy(&g_buffer_mutex);
    pthread_cond_destroy(&g_data_ready_cond);

    printf("[Process 1] Exited cleanly.\n");
    return EXIT_SUCCESS;
}