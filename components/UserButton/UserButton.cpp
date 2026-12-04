#include "UserButton.hpp"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace esp_brookesia::apps {

static const char *TAG = "UserButton";
static constexpr uint32_t DEBOUNCE_MS = 20;   // pin quiet this long = stable

static TaskHandle_t s_task = nullptr;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_pressed = false;
static volatile bool s_suspended = false;
static volatile int64_t s_down_us = 0;
static volatile uint32_t s_presses = 0;
static const void *s_owner = nullptr;
static UserButton::Callback s_cb = nullptr;
static void *s_cb_arg = nullptr;

static bool raw_pressed()
{
    return gpio_get_level(UserButton::GPIO) == 0;
}

static void IRAM_ATTR edge_isr(void *)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_task, &woken);
    portYIELD_FROM_ISR(woken);
}

static void arm()
{
    gpio_set_intr_type(UserButton::GPIO, GPIO_INTR_ANYEDGE);
    gpio_isr_handler_add(UserButton::GPIO, edge_isr, nullptr);   // enables the interrupt
}

static void button_task(void *)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        do {
            vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
        } while (ulTaskNotifyTake(pdTRUE, 0) > 0);

        const bool down = raw_pressed();
        const int64_t now = esp_timer_get_time();
        UserButton::Callback cb = nullptr;
        void *arg = nullptr;
        bool changed = false;
        taskENTER_CRITICAL(&s_mux);
        if (!s_suspended && down != s_pressed) {
            changed = true;
            s_pressed = down;
            s_down_us = down ? now : 0;
            s_presses = s_presses + (down ? 1 : 0);
            cb = s_cb;
            arg = s_cb_arg;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (changed && cb != nullptr) {
            cb(down ? UserButton::Event::PRESS : UserButton::Event::RELEASE, arg);
        }
    }
}

bool UserButton::begin()
{
    if (s_task != nullptr) return true;

    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << GPIO;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) return false;

    const esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {   // INVALID_STATE: already installed
        ESP_LOGE(TAG, "GPIO ISR service: %s", esp_err_to_name(err));
        return false;
    }
    if (xTaskCreatePinnedToCore(button_task, "user_btn", 4 * 1024, nullptr, 5, &s_task, 0) != pdPASS) {
        s_task = nullptr;
        ESP_LOGE(TAG, "Task creation failed");
        return false;
    }
    s_pressed = raw_pressed();
    s_down_us = s_pressed ? esp_timer_get_time() : 0;
    arm();
    return true;
}

bool UserButton::isPressed()
{
    return (s_suspended || s_task == nullptr) ? raw_pressed() : s_pressed;
}

int64_t UserButton::pressedSinceUs()
{
    taskENTER_CRITICAL(&s_mux);   // 64-bit read
    const int64_t t = s_down_us;
    taskEXIT_CRITICAL(&s_mux);
    return t;
}

uint32_t UserButton::pressCount()
{
    return s_presses;
}

void UserButton::claim(const void *owner, Callback cb, void *arg)
{
    taskENTER_CRITICAL(&s_mux);
    s_owner = owner;
    s_cb = cb;
    s_cb_arg = arg;
    taskEXIT_CRITICAL(&s_mux);
}

void UserButton::release(const void *owner)
{
    taskENTER_CRITICAL(&s_mux);
    if (s_owner == owner) {
        s_owner = nullptr;
        s_cb = nullptr;
        s_cb_arg = nullptr;
    }
    taskEXIT_CRITICAL(&s_mux);
}

bool UserButton::isClaimed()
{
    return s_owner != nullptr;
}

bool UserButton::isOwner(const void *owner)
{
    return owner != nullptr && s_owner == owner;
}

void UserButton::suspend()
{
    s_suspended = true;
    if (s_task != nullptr) gpio_isr_handler_remove(GPIO);   // also disables the interrupt
}

void UserButton::resume()
{
    if (s_task == nullptr) {
        s_suspended = false;
        return;
    }
    gpio_wakeup_disable(GPIO);   // light sleep left a LOW_LEVEL type on the pin
    const bool down = raw_pressed();
    const int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    s_pressed = down;            // a held wake press is no PRESS event
    s_down_us = down ? now : 0;
    s_suspended = false;
    taskEXIT_CRITICAL(&s_mux);
    arm();
}

} // namespace esp_brookesia::apps
