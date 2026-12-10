#include <display.hpp>

#include <events.hpp>
#include <display_hardware.hpp>

void Display::run()
{
    m_lvgl_manager.build_ui();

    while(1)
    {
        /* Apply node updates from the network thread (only this thread touches LVGL) */
        NodeUpdate update;
        while (k_msgq_get(&node_update_msgq, &update, K_NO_WAIT) == 0) {
            m_lvgl_manager.apply_node_update(update);
        }

        // TODO: This should all be reactive to interrupts and such
        auto sleep_ms = m_lvgl_manager.update();

        if (sleep_ms == 0) {
            /* If 0, LVGL has immediate work pending (e.g., mid-animation) */
            k_yield();
        } else {
            /* k_sem_take returns 0 if it was woken by the touch interrupt or the network,
             * or -EAGAIN if the LVGL timeout expired naturally */
            int sem_result = k_sem_take(&ui_wake_sem, K_MSEC(sleep_ms));

            /* Only read touch if the EVE interrupt fired (the network also gives the semaphore) */
            if (sem_result == 0 && DisplayHardware::take_touch_pending()) {
                DisplayHardware::clear_isr();
                lv_indev_t * indev = lv_indev_get_next(NULL);
                if (indev) {
                    lv_indev_read(indev);
                }
            }
        }
    }
}
