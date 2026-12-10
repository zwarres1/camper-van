#include <events.hpp>

/* Actually allocate the memory for the semaphore */
K_SEM_DEFINE(ui_wake_sem, 0, 1);

K_MSGQ_DEFINE(node_update_msgq, sizeof(NodeUpdate), 16, 4);
K_MSGQ_DEFINE(light_cmd_msgq, sizeof(LightCommand), 8, 4);
