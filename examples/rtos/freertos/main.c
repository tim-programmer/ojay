/*
 * The C side of the FreeRTOS example. main itself is Jai's (../app.jai): it
 * creates the demo task, calls start_c_worker below, and starts the
 * scheduler. Here:
 *
 *   c_worker          a FreeRTOS task written in C that calls into Jai
 *                     (jai_crc32, jai_c_report: #program_export procedures)
 *   the hooks         configASSERT, stack overflow, out of memory: reported
 *                     through Jai (jai_panic), which owns the console
 */
#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"

/* Jai procedures (#program_export in app.jai). */
uint32_t jai_crc32(const uint8_t *data, int32_t count);
void jai_c_report(int32_t round, uint32_t crc);
void jai_panic(const char *what, int32_t detail);

#define C_ROUNDS 4 /* (app.jai: C_ROUNDS) */

static void c_worker(void *arg) {
  (void)arg;
  static const char text[] = "The quick brown fox jumps over the lazy dog";
  for (int32_t round = 1; round <= C_ROUNDS; round++) {
    uint32_t crc = jai_crc32((const uint8_t *)text, (int32_t)sizeof text - 1);
    jai_c_report(round, crc);
    vTaskDelay(pdMS_TO_TICKS(400));
  }
  vTaskDelete(NULL);
}

/* Called by Jai's main, before it starts the scheduler. */
void start_c_worker(void) {
  if (xTaskCreate(c_worker, "c_worker", 512, NULL, 2, NULL) != pdPASS) jai_panic("xTaskCreate failed", 0);
}

void app_assert_failed(const char *file, int line) {
  (void)file;
  jai_panic("configASSERT failed at line", line);
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
  (void)task;
  jai_panic(name, -1); /* ("<task name>: -1") */
}

void vApplicationMallocFailedHook(void) { jai_panic("out of FreeRTOS heap (configTOTAL_HEAP_SIZE)", 0); }
