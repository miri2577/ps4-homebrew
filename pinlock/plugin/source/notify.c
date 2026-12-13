#include "plugin_common.h"
#include <string.h>

void NotifyStatic(const char *icon_uri, const char *text) {
    OrbisNotificationRequest req;
    memset(&req, 0, sizeof req);
    req.type = NotificationRequest;
    req.useIconImageUri = 1;
    req.targetId = -1;
    strncpy(req.message, text, sizeof req.message - 1);
    strncpy(req.iconUri, icon_uri, sizeof req.iconUri - 1);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}
