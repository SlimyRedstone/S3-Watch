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

struct ListenerSlot {
    UserButton::Listener cb;
    void *arg;
};
static ListenerSlot s_listeners[UserButton::MAX_LISTENERS] = {};

// Sequence, s_mux held
static int s_seq_count = 0;
static int64_t s_seq_first_us = 0;
static int64_t s_seq_last_us = 0;
static int64_t s_seq_up_us = 0;     // released, end pending; 0 = none
static bool s_seq_ignore = false;   // cancelled or held: not reported
static bool s_hold_ok = false;      // the press down may still give a HOLD

struct Report {
    UserButton::Event event;
    int presses;
    bool quick;
};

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

static void reset_sequence()
{
    s_seq_count = 0;
    s_seq_up_us = 0;
    s_seq_ignore = false;
    s_hold_ok = false;
}

static void sequence_press(int64_t now)
{
    s_seq_up_us = 0;
    if (s_owner != nullptr) {
        reset_sequence();
        return;
    }
    if (!s_seq_ignore) {
        if (s_seq_count == 0) s_seq_first_us = now;
        s_seq_count++;
        s_seq_last_us = now;
    }
    s_hold_ok = !s_seq_ignore && s_seq_count == 1;
}

static void sequence_release(int64_t now)
{
    s_hold_ok = false;
    if (s_seq_count > 0 || s_seq_ignore) s_seq_up_us = now;
}

// Ticks to the next hold / sequence end, s_mux held.
static TickType_t next_wait(int64_t now)
{
    int64_t due;
    if (s_suspended) {
        return portMAX_DELAY;
    } else if (s_pressed && s_hold_ok) {
        due = s_down_us + UserButton::HOLD_US;
    } else if (!s_pressed && s_seq_up_us != 0) {
        due = s_seq_up_us + UserButton::SEQ_GAP_US;
    } else {
        return portMAX_DELAY;
    }
    if (due <= now) return 0;
    return pdMS_TO_TICKS((uint32_t)((due - now + 999) / 1000)) + 1;
}

static void button_task(void *)
{
    for (;;) {
        taskENTER_CRITICAL(&s_mux);
        const TickType_t wait = next_wait(esp_timer_get_time());
        taskEXIT_CRITICAL(&s_mux);

        const bool notified = ulTaskNotifyTake(pdTRUE, wait) > 0;
        if (notified) {
            do {
                vTaskDelay(pdMS_TO_TICKS(DEBOUNCE_MS));
            } while (ulTaskNotifyTake(pdTRUE, 0) > 0);
        }

        const bool down = raw_pressed();
        const int64_t now = esp_timer_get_time();
        Report reports[2];
        int n = 0;
        bool edge = false;
        UserButton::Callback cb = nullptr;
        void *cb_arg = nullptr;
        ListenerSlot listeners[UserButton::MAX_LISTENERS];
        taskENTER_CRITICAL(&s_mux);
        if (!s_suspended) {
            if (notified && down != s_pressed) {
                edge = true;
                s_pressed = down;
                s_down_us = down ? now : 0;
                cb = s_cb;
                cb_arg = s_cb_arg;
                reports[n++] = { down ? UserButton::Event::PRESS : UserButton::Event::RELEASE, 0, false };
                if (down) {
                    s_presses = s_presses + 1;
                    sequence_press(now);
                } else {
                    sequence_release(now);
                }
            }
            if (s_pressed && s_hold_ok && now - s_down_us >= UserButton::HOLD_US) {
                s_hold_ok = false;
                s_seq_ignore = true;   // its release is no press
                reports[n++] = { UserButton::Event::HOLD, 0, false };
            } else if (!s_pressed && s_seq_up_us != 0 && now - s_seq_up_us >= UserButton::SEQ_GAP_US) {
                const int count = s_seq_ignore ? 0 : s_seq_count;
                const bool quick = (s_seq_last_us - s_seq_first_us) <= UserButton::SEQ_WINDOW_US;
                reset_sequence();
                if (count > 0) reports[n++] = { UserButton::Event::SEQUENCE, count, quick };
            }
        }
        for (int i = 0; i < UserButton::MAX_LISTENERS; i++) listeners[i] = s_listeners[i];
        taskEXIT_CRITICAL(&s_mux);

        if (edge && cb != nullptr) cb(reports[0].event, cb_arg);
        for (int r = 0; r < n; r++) {
            for (const ListenerSlot &l : listeners) {
                if (l.cb != nullptr) l.cb(reports[r].event, reports[r].presses, reports[r].quick, l.arg);
            }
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
    s_pressed = raw_pressed();   // a press held at boot is no PRESS, no HOLD
    s_down_us = s_pressed ? esp_timer_get_time() : 0;
    if (xTaskCreatePinnedToCore(button_task, "user_btn", 4 * 1024, nullptr, 5, &s_task, 0) != pdPASS) {
        s_task = nullptr;
        ESP_LOGE(TAG, "Task creation failed");
        return false;
    }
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
    reset_sequence();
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

bool UserButton::listen(Listener cb, void *arg)
{
    bool added = false;
    taskENTER_CRITICAL(&s_mux);
    for (ListenerSlot &l : s_listeners) {
        if (l.cb == nullptr) {
            l = { cb, arg };
            added = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (!added) ESP_LOGE(TAG, "Listener list full");
    return added;
}

void UserButton::unlisten(Listener cb, void *arg)
{
    taskENTER_CRITICAL(&s_mux);
    for (ListenerSlot &l : s_listeners) {
        if (l.cb == cb && l.arg == arg) l = {};
    }
    taskEXIT_CRITICAL(&s_mux);
}

void UserButton::cancelSequence()
{
    taskENTER_CRITICAL(&s_mux);
    if (s_pressed || s_seq_up_us != 0) {   // else no sequence: the next one must count
        s_seq_ignore = true;
        s_hold_ok = false;
    }
    taskEXIT_CRITICAL(&s_mux);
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
    reset_sequence();
    s_hold_ok = down && s_owner == nullptr;
    s_suspended = false;
    taskEXIT_CRITICAL(&s_mux);
    arm();
    xTaskNotifyGive(s_task);     // wait for the hold deadline
}

} // namespace esp_brookesia::apps
