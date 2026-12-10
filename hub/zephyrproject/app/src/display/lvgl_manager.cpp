#include <lvgl_manager.hpp>

#include <van_proto.h>

#include <zephyr/kernel.h>
#include <stdlib.h>

namespace
{
    constexpr uint32_t COLOR_BG          = 0x222222;
    constexpr uint32_t COLOR_PANEL       = 0x2E2E2E;
    constexpr uint32_t COLOR_ONLINE      = 0x2ECC71;
    constexpr uint32_t COLOR_OFFLINE     = 0x666666;
    constexpr uint32_t COLOR_LIGHT_ON    = 0xF5B041;
    constexpr uint32_t COLOR_LIGHT_OFF   = 0x4A4A4A;
    constexpr uint32_t COLOR_PENDING     = 0x5D6D7E;

    /* Only the display thread uses LVGL, so passing the manager via a file-scope
     * pointer is safe; it lets the static callback reach the instance. */
    LVGLManager* g_manager = nullptr;
}

void LVGLManager::build_ui() {
    g_manager = this;

    lv_obj_t * screen = lv_screen_active();
    lv_obj_set_style_bg_color(screen, lv_color_hex(COLOR_BG), 0);

    /* Two panels side by side */
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(screen, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    for (size_t i = 0; i < NUM_PANELS; i++) {
        build_panel(m_panels[i], screen, PANEL_NODE_IDS[i]);
    }
}

void LVGLManager::build_panel(NodePanel& panel, lv_obj_t* parent, uint8_t node_id)
{
    panel.node_id = node_id;

    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_set_size(box, 440, 480);
    lv_obj_set_style_bg_color(box, lv_color_hex(COLOR_PANEL), 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_radius(box, 16, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    /* Title */
    lv_obj_t* title = lv_label_create(box);
    lv_label_set_text_fmt(title, "Node %u", node_id);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);

    /* Online indicator: dot + text */
    lv_obj_t* status_row = lv_obj_create(box);
    lv_obj_remove_style_all(status_row);
    lv_obj_set_size(status_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(status_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(status_row, 12, 0);

    panel.status_dot = lv_obj_create(status_row);
    lv_obj_remove_style_all(panel.status_dot);
    lv_obj_set_size(panel.status_dot, 20, 20);
    lv_obj_set_style_radius(panel.status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(panel.status_dot, LV_OPA_COVER, 0);

    panel.status_label = lv_label_create(status_row);
    lv_obj_set_style_text_font(panel.status_label, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(panel.status_label, lv_color_white(), 0);

    /* Temperature */
    panel.temp_label = lv_label_create(box);
    lv_obj_set_style_text_font(panel.temp_label, &lv_font_montserrat_44, 0);
    lv_obj_set_style_text_color(panel.temp_label, lv_color_white(), 0);

    /* Light button */
    panel.light_btn = lv_button_create(box);
    lv_obj_set_size(panel.light_btn, 320, 110);
    lv_obj_add_event_cb(panel.light_btn, light_btn_event_cb, LV_EVENT_CLICKED, &panel);

    panel.light_btn_label = lv_label_create(panel.light_btn);
    lv_obj_set_style_text_font(panel.light_btn_label, &lv_font_montserrat_24, 0);
    lv_obj_center(panel.light_btn_label);

    refresh_panel(panel);
}

void LVGLManager::refresh_panel(NodePanel& panel)
{
    /* Online indicator */
    lv_obj_set_style_bg_color(panel.status_dot,
                              lv_color_hex(panel.online ? COLOR_ONLINE : COLOR_OFFLINE), 0);
    lv_label_set_text(panel.status_label, panel.online ? "Online" : "Offline");

    /* Temperature (integer formatting: no float printf needed) */
    if (panel.has_temp && panel.online) {
        int t = panel.temp_centi_c;
        lv_label_set_text_fmt(panel.temp_label, "%s%d.%d \xC2\xB0""C",
                              t < 0 ? "-" : "", abs(t) / 100, (abs(t) % 100) / 10);
    } else {
        lv_label_set_text(panel.temp_label, "-- \xC2\xB0""C");
    }

    /* Light button: shows the state the node reports; greyed while offline */
    const char* text;
    uint32_t color;
    if (panel.pending) {
        text = panel.light_on ? "Turning off..." : "Turning on...";
        color = COLOR_PENDING;
    } else {
        text = panel.light_on ? "Light: ON" : "Light: OFF";
        color = panel.light_on ? COLOR_LIGHT_ON : COLOR_LIGHT_OFF;
    }
    lv_label_set_text(panel.light_btn_label, text);
    lv_obj_set_style_bg_color(panel.light_btn, lv_color_hex(color), 0);

    if (panel.online) {
        lv_obj_remove_state(panel.light_btn, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(panel.light_btn, LV_STATE_DISABLED);
    }
}

LVGLManager::NodePanel* LVGLManager::find_panel(uint8_t node_id)
{
    for (auto& panel : m_panels) {
        if (panel.node_id == node_id) {
            return &panel;
        }
    }
    return nullptr;
}

void LVGLManager::apply_node_update(const NodeUpdate& update)
{
    NodePanel* panel = find_panel(update.node_id);
    if (!panel) {
        return;   /* a node without a panel on this screen */
    }

    panel->online = update.online;
    panel->pending = update.command_pending;
    panel->light_on = (update.outputs & 0x01) != 0;
    panel->has_temp = update.temp_centi_c != VAN_TEMP_INVALID;
    panel->temp_centi_c = update.temp_centi_c;
    refresh_panel(*panel);
}

unsigned LVGLManager::update() {
    return lv_task_handler();
}

/* The Static Bridge: LVGL calls this */
void LVGLManager::light_btn_event_cb(lv_event_t * e) {
    NodePanel* panel = static_cast<NodePanel*>(lv_event_get_user_data(e));
    if (panel && g_manager) {
        g_manager->on_light_btn(*panel); /* Route it back into the C++ instance */
    }
}

/* The Instance Method: Has full access to private variables */
void LVGLManager::on_light_btn(NodePanel& panel) {
    if (!panel.online || panel.pending) {
        return;
    }

    /* Ask for the opposite of what the node reports; the button only changes
     * colour once the node confirms (via the network thread's NodeUpdate). */
    LightCommand cmd = {
        .node_id = panel.node_id,
        .output = 0,
        .value = static_cast<uint8_t>(panel.light_on ? 0 : 1),
    };
    if (k_msgq_put(&light_cmd_msgq, &cmd, K_NO_WAIT) == 0) {
        panel.pending = true;
        refresh_panel(panel);
    }
}
