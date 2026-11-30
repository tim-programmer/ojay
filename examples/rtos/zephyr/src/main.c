/*
 * The C side of the Zephyr example. main itself is Jai's (../../app.jai):
 * Zephyr calls it in its main thread. Here:
 *
 *   app_led_set, app_sleep_ms   what Jai calls (#foreign) where Zephyr's API
 *                               is C macros and inline functions: the LEDs
 *                               from the devicetree (led0..led2) through the
 *                               GPIO driver, and k_msleep
 *   c_worker                    a Zephyr thread written in C that calls into
 *                               Jai (jai_crc32, jai_c_report)
 */
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

/* Jai procedures (#program_export in app.jai). */
uint32_t jai_crc32(const uint8_t *data, int32_t count);
void jai_c_report(int32_t round, uint32_t crc);

#define C_ROUNDS 4 /* (app.jai: C_ROUNDS) */

/* ---------------------------------------------------------------- for Jai */

static const struct gpio_dt_spec leds[] = {
    GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios), /* red */
    GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios), /* green */
    GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios), /* blue */
};

static int leds_init(void) {
  for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
    if (!gpio_is_ready_dt(&leds[i])) return -ENODEV;
    gpio_pin_configure_dt(&leds[i], GPIO_OUTPUT_INACTIVE);
  }
  return 0;
}
SYS_INIT(leds_init, APPLICATION, 0);

void app_led_set(int32_t led, bool on) {
  if (led >= 0 && (size_t)led < ARRAY_SIZE(leds)) gpio_pin_set_dt(&leds[led], on);
}

void app_sleep_ms(int32_t ms) { k_msleep(ms); }

/* ---------------------------------------------------------------- C's thread */

static void c_worker(void *p1, void *p2, void *p3) {
  ARG_UNUSED(p1);
  ARG_UNUSED(p2);
  ARG_UNUSED(p3);
  static const char text[] = "The quick brown fox jumps over the lazy dog";
  printk("[C task] printk from C: thread \"%s\" calls Jai\n", k_thread_name_get(k_current_get()));
  for (int32_t round = 1; round <= C_ROUNDS; round++) {
    uint32_t crc = jai_crc32((const uint8_t *)text, (int32_t)sizeof text - 1);
    jai_c_report(round, crc);
    k_msleep(400);
  }
}

K_THREAD_STACK_DEFINE(c_worker_stack, 2048);
static struct k_thread c_worker_thread;

/* Called by Jai's main. Same priority as main (0, preemptible). */
void start_c_worker(void) {
  k_thread_create(&c_worker_thread, c_worker_stack, K_THREAD_STACK_SIZEOF(c_worker_stack), c_worker, NULL, NULL,
                  NULL, 0, 0, K_NO_WAIT);
  k_thread_name_set(&c_worker_thread, "c_worker");
}
