#pragma once

#include <events.hpp>

#include <lvgl.h>
#include <stddef.h>
#include <stdint.h>

/* 
* Class that converts commands from the Display class into lvgl buttons and graphs and text
*/
class LVGLManager
{
public:
    void build_ui();

    unsigned update();

    /* Apply a node snapshot from the network thread. Call from the display thread only. */
    void apply_node_update(const NodeUpdate& update);

private:
    /* One panel per demo node: name, online indicator, temperature, light button */
    struct NodePanel
    {
        uint8_t   node_id = 0;
        lv_obj_t* status_dot = nullptr;
        lv_obj_t* status_label = nullptr;
        lv_obj_t* temp_label = nullptr;
        lv_obj_t* light_btn = nullptr;
        lv_obj_t* light_btn_label = nullptr;

        bool    online = false;
        bool    light_on = false;     /* as reported by the node */
        bool    pending = false;      /* command sent, not yet confirmed */
        int16_t temp_centi_c = 0;
        bool    has_temp = false;
    };

    static constexpr size_t  NUM_PANELS = 2;
    static constexpr uint8_t PANEL_NODE_IDS[NUM_PANELS] = { 1, 2 };

    NodePanel m_panels[NUM_PANELS];

    void build_panel(NodePanel& panel, lv_obj_t* parent, uint8_t node_id);
    void refresh_panel(NodePanel& panel);
    NodePanel* find_panel(uint8_t node_id);

    /* The static C-compatible event bridge; user_data is the NodePanel* */
    static void light_btn_event_cb(lv_event_t * e);

    /* The actual C++ method that does the work */
    void on_light_btn(NodePanel& panel);
};
