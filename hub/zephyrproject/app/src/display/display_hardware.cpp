#include <display_hardware.hpp>

#include <events.hpp>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <lvgl.h>
#include <libs/FT800-FT813/EVE.h>

LOG_MODULE_REGISTER(display_hw, LOG_LEVEL_INF);

static struct gpio_callback eve_int_cb_data;
/* Set by the EVE ISR; ui_wake_sem is shared with the network thread */
static atomic_t eve_touch_pending = ATOMIC_INIT(0);

namespace
{
    const gpio_dt_spec* m_eve_cs = nullptr;
    const gpio_dt_spec* m_eve_pd = nullptr;
    const gpio_dt_spec* m_eve_int = nullptr;
    const spi_dt_spec*  m_eve_spi = nullptr;

    void zephyr_spi_cb(lv_display_t * disp, lv_draw_eve_operation_t operation,
                    void * data, uint32_t length)
    {
        switch(operation) {
            case LV_DRAW_EVE_OPERATION_POWERDOWN_SET:
                /* setting the pin low powers down the EVE chip */
                gpio_pin_set_dt(m_eve_pd, 0);
                break;
            case LV_DRAW_EVE_OPERATION_POWERDOWN_CLEAR:
                /* setting the pin high powers on the EVE chip */
                gpio_pin_set_dt(m_eve_pd, 1);
                break;
            case LV_DRAW_EVE_OPERATION_CS_ASSERT:
                /* setting the pin low asserts the EVE chip SPI device */
                gpio_pin_set_dt(m_eve_cs, 0);
                break;
            case LV_DRAW_EVE_OPERATION_CS_DEASSERT:
                /* setting the pin high de-asserts the EVE chip SPI device */
                gpio_pin_set_dt(m_eve_cs, 1);
                break;
            case LV_DRAW_EVE_OPERATION_SPI_SEND:
            {
                /* `data` is the data to send */
                spi_buf tx_buf = { .buf = data, .len = length };
                spi_buf_set tx_set = { .buffers = &tx_buf, .count = 1 };
                spi_write_dt(m_eve_spi, &tx_set);
                break;
            }
            case LV_DRAW_EVE_OPERATION_SPI_RECEIVE:
            {
                /* `data` is the destination for the data */
                const spi_buf rx_buf = { .buf = data, .len = length };
                const spi_buf_set rx_set = { .buffers = &rx_buf, .count = 1 };
                spi_read_dt(m_eve_spi, &rx_set);
                break;
            }
        }
    }

    constexpr int     EVE_INIT_MAX_ATTEMPTS = 3;
    constexpr int32_t EVE_INIT_RETRY_DELAY_MS = 100;
    /* Settle time before checking, so a supply sag from the backlight
     * switching on (the last step of EVE_init) has had time to reset the chip. */
    constexpr int32_t EVE_SETTLE_MS = 50;
    /* Pause between rounds of attempts when the EVE won't start at all */
    constexpr int32_t EVE_REINIT_BACKOFF_MS = 5000;
    constexpr uint8_t EVE_REG_ID_VALUE = 0x7C;

    /*
     * True only if EVE_init() ran to completion: chip answers (REG_ID), the
     * coprocessor is out of reset (REG_CPURESET) and the pixel clock was
     * enabled (REG_PCLK), which is one of the last steps of EVE_init().
     */
    bool eve_is_running(uint8_t& reg_id, uint8_t& cpureset, uint8_t& pclk)
    {
        reg_id   = EVE_memRead8(REG_ID);
        cpureset = EVE_memRead8(REG_CPURESET);
        pclk     = EVE_memRead8(REG_PCLK);
        return reg_id == EVE_REG_ID_VALUE && (cpureset & 0x07) == 0 && pclk != 0;
    }

    /*
     * lv_draw_eve_display_create() does LVGL-side setup (pure software, always
     * succeeds) and then calls EVE_init() for the hardware, ignoring its result.
     * EVE_init() is the complete hardware bring-up (PD power-cycle, clocks,
     * display timing, pixel clock, backlight), so re-running just EVE_init() is a
     * full retry. Re-calling lv_draw_eve_display_create() would instead create a
     * second LVGL display. Must run after lv_draw_eve_display_create(), which
     * stores the parameters EVE_init() reads.
     */
    bool ensure_eve_running()
    {
        uint8_t reg_id, cpureset, pclk;

        k_msleep(EVE_SETTLE_MS);
        if (eve_is_running(reg_id, cpureset, pclk)) {
            LOG_INF("EVE up on first attempt");
            return true;
        }

        for (int attempt = 2; attempt <= EVE_INIT_MAX_ATTEMPTS; attempt++) {
            LOG_WRN("EVE not running (REG_ID=0x%02x CPURESET=0x%02x PCLK=%u), "
                    "retrying init (%d/%d)",
                    reg_id, cpureset, pclk, attempt, EVE_INIT_MAX_ATTEMPTS);
            k_msleep(EVE_INIT_RETRY_DELAY_MS);

            uint8_t ret = EVE_init();   /* also restores the backlight PWM on success */
            k_msleep(EVE_SETTLE_MS);
            if (ret == E_OK && eve_is_running(reg_id, cpureset, pclk)) {
                LOG_INF("EVE up on attempt %d", attempt);
                return true;
            }
            LOG_WRN("EVE_init() returned %u", ret);
        }

        LOG_ERR("EVE failed to start after %d attempts "
                "(REG_ID=0x%02x CPURESET=0x%02x PCLK=%u)",
                EVE_INIT_MAX_ATTEMPTS, reg_id, cpureset, pclk);
        return false;
    }

    /* The Hardware Interrupt: executes inside the Zephyr ISR context */
    static void eve_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins) {
        atomic_set(&eve_touch_pending, 1);
        k_sem_give(&ui_wake_sem);
    }
}

void DisplayHardware::init(const EveHardware* eve_hw_ptr)
{
    m_eve_cs = eve_hw_ptr->cs;
    m_eve_pd = eve_hw_ptr->pd;
    m_eve_int = eve_hw_ptr->int_pin;
    m_eve_spi = eve_hw_ptr->spi;

    lv_draw_eve_parameters_t params = {
        .hor_res = 1024,
        .ver_res = 600,
        .hcycle = 1344,
        .hoffset = 160,
        .hsync0 = 0,
        .hsync1 = 70,
        .vcycle = 635,
        .voffset = 23,
        .vsync0 = 0,
        .vsync1 = 10,
        .swizzle = 0,
        .pclkpol = 1,
        .cspread = 0,
        .pclk = 1,
        .has_crystal = true,
        .has_gt911 = false,
        .backlight_pwm = 20,
        .backlight_freq = 4000,
    };
    
    // TODO: On PCB, undo rotation, increase backlight_pwm
    // Make sure power/rst pin is held low for 50msec on startup before initialization.
    // This is overkill but makes startup more consistent on power-on
    k_msleep(50);
    
    lv_init();
    lv_tick_set_cb(k_uptime_get_32);
    auto disp = lv_draw_eve_display_create(&params, zephyr_spi_cb, NULL);

    /*
     * Never continue into LVGL with a dead EVE: the EVE library busy-waits
     * forever (EVE_execute_cmd) on a chip that doesn't answer, which starves the
     * shell and logging threads. Keep retrying with a real sleep in between so
     * the rest of the system (network, shell, logs) keeps running.
     */
    while (!ensure_eve_running()) {
        LOG_ERR("display unavailable; check EVE power and wiring. Retrying in %d ms",
                EVE_REINIT_BACKOFF_MS);
        k_msleep(EVE_REINIT_BACKOFF_MS);
    }

    lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_180);
    auto touch_indev = lv_draw_eve_touch_create(disp);
    lv_indev_set_mode(touch_indev, LV_INDEV_MODE_EVENT);
    
    lv_draw_eve_memwrite32(disp, REG_INT_MASK, 0x2);
    lv_draw_eve_memwrite32(disp, REG_INT_EN, 1);
    lv_draw_eve_memread32(lv_display_get_default(), REG_INT_FLAGS);

    /* Register the Zephyr callback */
    gpio_init_callback(&eve_int_cb_data, eve_isr, BIT(m_eve_int->pin));
    gpio_add_callback(m_eve_int->port, &eve_int_cb_data);
}

void DisplayHardware::clear_isr()
{
    lv_draw_eve_memread32(lv_display_get_default(), REG_INT_FLAGS);
}

bool DisplayHardware::take_touch_pending()
{
    return atomic_set(&eve_touch_pending, 0) != 0;
}
