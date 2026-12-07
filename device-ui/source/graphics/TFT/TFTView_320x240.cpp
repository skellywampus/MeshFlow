#if HAS_TFT && defined(VIEW_320x240) || defined(VIEW_240x320)

#include "graphics/view/TFT/TFTView_320x240.h"
#include "Arduino.h"
#ifdef ELECROW_ThinkNode_M9
#include "esp_heap_caps.h"
#endif
#include "graphics/MeshFlowPerfStats.h"
#include "graphics/common/BatteryLevel.h"
#include "graphics/common/ChatConversationOrder.h"
#include "graphics/common/ChatHistoryBudget.h"
#include "graphics/common/ChatSenderPresentation.h"
#include "graphics/common/ChatUnreadBadgePresentation.h"
#include "graphics/common/ChatDeliveryPresentation.h"
#include "graphics/common/ChatPreviewPresentation.h"
#include "graphics/common/LoRaPresets.h"
#include "graphics/common/NodeListRowPresentation.h"
#include "graphics/common/DashboardRadioStatus.h"
#include "graphics/common/GpsModeTransition.h"
#include "graphics/common/Ringtones.h"
#include "graphics/common/ViewController.h"
#include "graphics/DeviceGUI.h"
#ifdef ELECROW_ThinkNode_M9
#include "graphics/common/M9NodeActions.h"
#include "input/I2CKeyboardInputDriver.h"
extern "C" bool meshflow_m9_request_gps(bool enabled);
extern "C" void meshflow_m9_request_gps_fix();
extern "C" int meshflow_m9_gps_fix_status();
extern "C" uint8_t meshflow_m9_ringtone_volume();
extern "C" bool meshflow_m9_set_ringtone_volume(uint8_t volume);
#endif
#include "graphics/driver/DisplayDriver.h"
#include "graphics/driver/DisplayDriverFactory.h"
#include "graphics/map/AsyncTileService.h"
#include "graphics/map/CURLService.h"
#include "graphics/map/MapStartupView.h"
#include "graphics/map/MapPanel.h"
#include "graphics/map/PMTileService.h"
#include "graphics/map/StorageTileService.h"
#include "graphics/map/TileProvider.h"
#include "graphics/map/URLService.h"
#include "graphics/view/TFT/DropdownKeyNavigation.h"
#include "graphics/view/TFT/TFTView_Debug.h"
#include "graphics/view/TFT/Themes.h"
#include "graphics/view/TFT/M9FocusTheme.h"
#include "graphics/common/M9ClockSchedule.h"
#include "core/lv_group_private.h"
#include "images.h"
#include "input/InputDriver.h"
#include "input/KeypadReleaseGuard.h"
#include "input/M9ScreenLockPolicy.h"
#include "input/policy/InputContextState.h"
#include "input/policy/UICommandDispatcher.h"
#include "lv_i18n.h"
#include "lvgl_private.h"
#include "storage/IStorage.h"
#include "storage/MapStorage.h"
#include "styles.h"
#include "ui.h"
#include "util/About.h"
#include "util/FileLoader.h"
#include "util/ILog.h"
#include "util/ISpiLock.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iomanip>
#include <list>
#include <locale>
#include <random>
#include <sstream>
#include <time.h>

#ifdef ELECROW_ThinkNode_M9
extern "C" void meshflow_preview_ringtone(const char *tone) __attribute__((weak));

#endif

#if defined(ARCH_PORTDUINO)
#include "PortduinoFS.h"
fs::FS &fileSystem = PortduinoFS;
#else
#include "LittleFS.h"
fs::FS &fileSystem = LittleFS;
#endif

#if defined(ARCH_PORTDUINO)
#include "util/LinuxHelper.h"
#elif defined(HAS_SDCARD) || defined(HAS_SD_MMC)
#include "comms/UiFtpServer.h"
#endif

#ifndef MAX_NUM_NODES_VIEW
#define MAX_NUM_NODES_VIEW 250
#endif

#ifndef PACKET_LOGS_MAX
#define PACKET_LOGS_MAX 200
#endif

#ifndef MAP_DRAG_FRACTION
#define MAP_DRAG_FRACTION 8 // drag panning step as fraction of the map panel size
#endif

static void setLabelTextIfChanged(lv_obj_t *label, const char *text)
{
    if (!label || !text)
        return;
    const char *currentText = lv_label_get_text(label);
    if (currentText && std::strcmp(currentText, text) == 0)
        return;
    lv_label_set_text(label, text);
}

namespace {
struct M9TimezoneChoice {
    const char *zone;
    const char *city;
    const char *tzdef;
};

constexpr M9TimezoneChoice m9TimezoneChoices[] = {
    {"Americas", "Hawaii", "HST10"}, {"Americas", "Alaska", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"Americas", "Pacific", "PST8PDT,M3.2.0,M11.1.0"}, {"Americas", "Arizona", "MST7"},
    {"Americas", "Mountain", "MST7MDT,M3.2.0,M11.1.0"}, {"Americas", "Central", "CST6CDT,M3.2.0,M11.1.0"},
    {"Americas", "Eastern", "EST5EDT,M3.2.0,M11.1.0"}, {"Americas", "Brasilia", "BRT3"},
    {"Europe", "Western", "GMT0BST,M3.5.0/1,M10.5.0"}, {"Europe", "Central", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe", "Eastern", "EET-2EEST,M3.5.0/3,M10.5.0/4"}, {"Asia", "Kolkata", "IST-5:30"},
    {"Asia", "Hong Kong", "HKT-8"}, {"Australia & Pacific", "AWST", "AWST-8"},
    {"Australia & Pacific", "ACST", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"Australia & Pacific", "AEST", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Australia & Pacific", "New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3"}, {"UTC", "UTC", "UTC0"},
};

constexpr const char *m9TimezoneZones = "Auto (GPS)\nAmericas\nEurope\nAsia\nAustralia & Pacific\nUTC";
constexpr const char *m9TimezoneZoneNames[] = {"Americas", "Europe", "Asia", "Australia & Pacific", "UTC"};

const char *m9TimezoneDisplayName(const char *tzdef)
{
    if (!tzdef || !*tzdef)
        return "UTC";
    for (const auto &choice : m9TimezoneChoices) {
        if (std::strcmp(choice.tzdef, tzdef) == 0) {
            static char label[32];
            std::snprintf(label, sizeof(label), "%s/%s", choice.zone, choice.city);
            return label;
        }
    }
    return "Custom";
}

uint16_t m9TimezoneZoneIndex(const char *zone)
{
    for (uint16_t i = 0; i < sizeof(m9TimezoneZoneNames) / sizeof(m9TimezoneZoneNames[0]); ++i)
        if (std::strcmp(m9TimezoneZoneNames[i], zone) == 0)
            return i + 1;
    return 5;
}

void m9RefreshTimezoneCities(uint16_t zoneIndex, const char *selectedTzdef = nullptr)
{
    if (zoneIndex == 0) {
        lv_dropdown_set_options_static(objects.settings_tzcity, "Use current location");
        lv_dropdown_set_selected(objects.settings_tzcity, 0);
        return;
    }
    --zoneIndex;
    if (zoneIndex >= sizeof(m9TimezoneZoneNames) / sizeof(m9TimezoneZoneNames[0]))
        zoneIndex = 4;
    std::string cities;
    uint16_t selected = 0, index = 0;
    for (const auto &choice : m9TimezoneChoices) {
        if (std::strcmp(choice.zone, m9TimezoneZoneNames[zoneIndex]) != 0)
            continue;
        if (!cities.empty())
            cities += '\n';
        cities += choice.city;
        if (selectedTzdef && std::strcmp(choice.tzdef, selectedTzdef) == 0)
            selected = index;
        ++index;
    }
    lv_dropdown_set_options(objects.settings_tzcity, cities.c_str());
    lv_dropdown_set_selected(objects.settings_tzcity, selected);
}

const char *m9SelectedTimezone()
{
    const uint16_t zoneIndex = lv_dropdown_get_selected(objects.settings_tzzone);
    if (zoneIndex == 0)
        return nullptr;
    if (zoneIndex > sizeof(m9TimezoneZoneNames) / sizeof(m9TimezoneZoneNames[0]))
        return nullptr;
    uint16_t cityIndex = lv_dropdown_get_selected(objects.settings_tzcity);
    for (const auto &choice : m9TimezoneChoices) {
        if (std::strcmp(choice.zone, m9TimezoneZoneNames[zoneIndex - 1]) != 0)
            continue;
        if (cityIndex-- == 0)
            return choice.tzdef;
    }
    return nullptr;
}

// This intentionally refuses to guess outside the supported geographic ranges.
// A full world timezone-boundary database is too large for the M9 application slot.
const char *m9TimezoneFromPosition(const NodePosition &position)
{
    if (!position.hasCoordinates())
        return nullptr;
    const double latitude = position.latitude / 1e7;
    const double longitude = position.longitude / 1e7;
    if (latitude >= 15 && latitude <= 75 && longitude >= -170 && longitude <= -60) {
        if (longitude < -127) return "PST8PDT,M3.2.0,M11.1.0";
        if (longitude < -112) return "MST7MDT,M3.2.0,M11.1.0";
        if (longitude < -87) return "CST6CDT,M3.2.0,M11.1.0";
        return "EST5EDT,M3.2.0,M11.1.0";
    }
    if (latitude >= 35 && latitude <= 72 && longitude >= -10 && longitude <= 45)
        return longitude < 7 ? "GMT0BST,M3.5.0/1,M10.5.0" : longitude < 30 ? "CET-1CEST,M3.5.0,M10.5.0/3" : "EET-2EEST,M3.5.0/3,M10.5.0/4";
    if (latitude >= 5 && latitude <= 36 && longitude >= 68 && longitude <= 90) return "IST-5:30";
    if (latitude >= 15 && latitude <= 30 && longitude >= 105 && longitude <= 122) return "HKT-8";
    if (latitude >= -45 && latitude <= -10 && longitude >= 110 && longitude <= 155)
        return longitude < 129 ? "AWST-8" : longitude < 142 ? "ACST-9:30ACDT,M10.1.0,M4.1.0/3" : "AEST-10AEDT,M10.1.0,M4.1.0/3";
    if (latitude >= -50 && latitude <= -30 && longitude >= 165 && longitude <= 180) return "NZST-12NZDT,M9.5.0,M4.1.0/3";
    return nullptr;
}
} // namespace

// LVGL traverses a group in insertion order, which can diverge from the
// visible order when list rows are moved after creation.
static void alignGroupWithChildOrder(lv_group_t *group, lv_obj_t *parent)
{
    if (!group || !parent)
        return;
    std::vector<lv_obj_t *> desired;
    for (uint32_t i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *child = lv_obj_get_child(parent, i);
        if (lv_obj_get_group(child) == group)
            desired.push_back(child);
    }
    // Keep the visible rows together. Swapping only their previous slots can
    // leave unrelated focusable controls between successive settings rows.
    for (auto it = desired.rbegin(); it != desired.rend(); ++it) {
        auto *head = static_cast<lv_obj_t **>(lv_ll_get_head(&group->obj_ll));
        if (!head || *head == *it)
            continue;
        for (void *node = head; node; node = lv_ll_get_next(&group->obj_ll, node)) {
            if (*static_cast<lv_obj_t **>(node) == *it) {
                lv_ll_move_before(&group->obj_ll, node, head);
                break;
            }
        }
    }
}

static void scrollFocusImmediately(lv_event_t *event)
{
    lv_obj_scroll_to_view_recursive(lv_event_get_target_obj(event), LV_ANIM_OFF);
}

static void scrollChatToBottom(lv_obj_t *container)
{
    lv_obj_update_layout(lv_obj_get_screen(container));
    const int32_t remaining = lv_obj_get_scroll_bottom(container);
    if (remaining > 0)
        lv_obj_scroll_to_y(container, lv_obj_get_scroll_y(container) + remaining, LV_ANIM_OFF);
}

static void scrollChatFocus(lv_event_t *event)
{
    if (auto *updating = static_cast<bool *>(lv_event_get_user_data(event)); updating && *updating)
        return;
    lv_obj_t *label = lv_event_get_target_obj(event);
    lv_obj_t *row = lv_obj_get_parent(label);
    lv_obj_t *container = row ? lv_obj_get_parent(row) : nullptr;
    if (container && lv_obj_get_index(row) == lv_obj_get_child_count(container) - 1)
        scrollChatToBottom(container);
    else
        lv_obj_scroll_to_view_recursive(label, LV_ANIM_OFF);
}

LV_IMAGE_DECLARE(img_circle_image);
LV_IMAGE_DECLARE(img_no_tile_image);
LV_IMAGE_DECLARE(node_location_pin24_image);
#ifdef ELECROW_ThinkNode_M9
extern "C" { LV_FONT_DECLARE(meshflow_clock_font_40); }
#endif

#define CR_REPLACEMENT 0x0C              // dummy to record several lines in a one line textarea
#define THIS TFTView_320x240::instance() // need to use this in all static methods

struct MessageDetailsDialog {
    ChatHistory::Entry entry;
    lv_obj_t *container = nullptr;
    lv_obj_t *box = nullptr;
    lv_obj_t *statusLabel = nullptr;
    lv_obj_t *retryButton = nullptr;
    lv_obj_t *closeButton = nullptr;
    lv_obj_t *previousFocus = nullptr;
    bool retryAttempted = false;
};

static bool canRetryUnconfirmed(const ChatHistory::Entry &entry)
{
    if (!entry.sent || entry.payload.empty())
        return false;
    switch (entry.status) {
    case LogMessage::eNone:
    case LogMessage::eDefault:
    case LogMessage::eHeard:
    case LogMessage::eNoResponse:
    case LogMessage::eFailed: return true;
    case LogMessage::eAcked: return entry.to == UINT32_MAX; // A channel ACK does not confirm individual delivery.
    default: return false;
    }
}

#define LV_COLOR_HEX(C) {.blue = (C >> 0) & 0xff, .green = (C >> 8) & 0xff, .red = (C >> 16) & 0xff}

#define VALID_TIME(T) (T > 1000000 && T < UINT32_MAX)

constexpr lv_color_t colorRed = LV_COLOR_HEX(0xff5555);
constexpr lv_color_t colorDarkRed = LV_COLOR_HEX(0xa70a0a);
constexpr lv_color_t colorOrange = LV_COLOR_HEX(0xff8c04);
constexpr lv_color_t colorYellow = LV_COLOR_HEX(0xdbd251);
constexpr lv_color_t colorBlueGreen = LV_COLOR_HEX(0x05f6cb);
constexpr lv_color_t colorGray = LV_COLOR_HEX(0x757575);
constexpr lv_color_t colorLightGray = LV_COLOR_HEX(0xAAFBFF);
constexpr lv_color_t colorMidGray = LV_COLOR_HEX(0x808080);
constexpr lv_color_t colorDarkGray = LV_COLOR_HEX(0x303030);
constexpr lv_color_t colorMesh = LV_COLOR_HEX(0x67ea94);
constexpr uint32_t messageKeyboardSlideMs = 120;

enum ScrollDirection {
    scrollDownLeft = 1,
    scrollDown = 2,
    scrollDownRight = 3,
    scrollLeft = 4,
    scrollRight = 6,
    scrollUpLeft = 7,
    scrollUp = 8,
    scrollUpRight = 9,
};

extern const char *firmware_version;

TFTView_320x240 *TFTView_320x240::gui = nullptr;
lv_obj_t *TFTView_320x240::spinnerButton = nullptr;
uint32_t TFTView_320x240::currentNode = 0;
time_t TFTView_320x240::startTime = 0;
uint32_t TFTView_320x240::pinKeys = 0;
bool TFTView_320x240::screenLocked = false;
bool TFTView_320x240::screenUnlockRequest = false;
TFTView_320x240::KbdSlide TFTView_320x240::kbdSlideState = TFTView_320x240::eKbdHidden;
int32_t TFTView_320x240::kbdPanelBaseY = INT32_MIN;

// file scope so a running slide can be targeted for deletion by exec callback
static void kbdSlideAnimCB(void *var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, v);
}

// LVGL's buttonmatrix moves UP/DOWN by row but does not wrap at the top/bottom row
static uint32_t kbdSelBeforeKey = LV_BUTTONMATRIX_BUTTON_NONE;
static bool kbdRowWrapping = false;

static void kbdRememberSelection(lv_event_t *e)
{
    if (!kbdRowWrapping)
        kbdSelBeforeKey = lv_buttonmatrix_get_selected_button(lv_event_get_current_target_obj(e));
}

static void kbdWrapRow(lv_obj_t *kb, uint32_t key)
{
    if (kbdRowWrapping || (key != LV_KEY_UP && key != LV_KEY_DOWN))
        return;
    uint32_t sel = lv_buttonmatrix_get_selected_button(kb);
    if (sel == LV_BUTTONMATRIX_BUTTON_NONE || sel != kbdSelBeforeKey)
        return;

    // walk the opposite way until the far row is reached; terminates as each step changes row
    uint32_t opposite = key == LV_KEY_UP ? LV_KEY_DOWN : LV_KEY_UP;
    kbdRowWrapping = true;
    for (;;) {
        lv_obj_send_event(kb, LV_EVENT_KEY, &opposite);
        const uint32_t next = lv_buttonmatrix_get_selected_button(kb);
        if (next == sel)
            break;
        sel = next;
    }
    kbdRowWrapping = false;
}

static void clearFocusKeyOnPointerPress(lv_event_t *e)
{
    auto *group = static_cast<lv_group_t *>(lv_event_get_user_data(e));
    lv_obj_t *focused = group ? lv_group_get_focused(group) : nullptr;
    if (focused)
        lv_obj_remove_state(focused, LV_STATE_FOCUS_KEY);
}

// first visible and enabled widget below root that belongs to group
static lv_obj_t *firstFocusable(lv_obj_t *root, lv_group_t *group)
{
    struct Search {
        lv_group_t *group;
        lv_obj_t *found;
    } search{group, nullptr};
    if (!root)
        return nullptr;
    lv_obj_tree_walk(
        root,
        [](lv_obj_t *obj, void *user) -> lv_obj_tree_walk_res_t {
            auto *s = static_cast<Search *>(user);
            if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
                return LV_OBJ_TREE_WALK_SKIP_CHILDREN;
            if (lv_obj_get_group(obj) == s->group && !lv_obj_has_state(obj, LV_STATE_DISABLED)) {
                s->found = obj;
                return LV_OBJ_TREE_WALK_END;
            }
            return LV_OBJ_TREE_WALK_NEXT;
        },
        &search);
    return search.found;
}

static bool isInside(const lv_obj_t *obj, const lv_obj_t *ancestor)
{
    for (; obj; obj = lv_obj_get_parent(obj)) {
        if (obj == ancestor)
            return true;
    }
    return false;
}

// Bubbled scroll events toggle LV_STATE_SCROLLED on every ancestor up to the screen, and LVGL answers
// each toggle with a style refresh of the whole object tree, so keep them local. Text areas also jump
// to the cursor instead of animating the scroll.
static void textareaScrollEvent(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_SCROLL_BEGIN) {
        lv_anim_t *a = static_cast<lv_anim_t *>(lv_event_get_param(e));
        if (a)
            lv_anim_set_duration(a, 0);
    }
    lv_event_stop_bubbling(e);
}

static void containerScrollEvent(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

static void keepScrollEventsLocal(lv_obj_t *obj, lv_event_cb_t cb)
{
    lv_obj_add_event_cb(obj, cb, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(obj, cb, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(obj, cb, LV_EVENT_SCROLL_END, NULL);
}

#if LV_USE_GESTURE_RECOGNITION
static bool mapDragged = false; // suppresses the node click at the end of a drag
#endif

void *TFTView_320x240::traceRouteNodeCallbackUserData(NodeId id) const
{
    return reinterpret_cast<void *>(static_cast<uintptr_t>(id));
}

void TFTView_320x240::selectNode(NodeId id)
{
    currentNode = id;
}

bool TFTView_320x240::nodeIsMessagable(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record && id != ownNode && !record->unmessagable;
}

uint8_t TFTView_320x240::nodeChannel(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record ? record->channel : 0;
}

bool TFTView_320x240::nodeHasKey(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record && record->hasKey && !record->hasBadKey;
}

bool TFTView_320x240::nodeHasBadKey(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record && record->hasBadKey;
}

int8_t TFTView_320x240::nodeHops(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record ? record->hopsAway : -1;
}

const char *TFTView_320x240::nodeDisplayName(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record ? record->user.long_name : nullptr;
}

const char *TFTView_320x240::nodeShortName(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record ? record->user.short_name : nullptr;
}

NodePosition TFTView_320x240::nodePosition(NodeId id) const
{
    const NodeRecord *record = nodeStore.find(id);
    return record ? record->position : NodePosition{};
}

NodeId TFTView_320x240::nodePurgeCandidate(NodeId incoming) const
{
    return nodeStore.selectPurgeCandidate(incoming, ownNode, static_cast<uint32_t>(curtime));
}

uint8_t TFTView_320x240::nodeHopLimit(NodeId id, int8_t unknownHops) const
{
    int8_t hopsAway = nodeHops(id);
    if (hopsAway < 0)
        hopsAway = unknownHops;
    return hopsAway < db.config.lora.hop_limit ? hopsAway + 1 : hopsAway;
}

TFTView_320x240 *TFTView_320x240::instance(void)
{
    if (!gui) {
        gui = new TFTView_320x240(nullptr, DisplayDriverFactory::create(320, 240));
    }
    return gui;
}

TFTView_320x240 *TFTView_320x240::instance(const DisplayDriverConfig &cfg)
{
    if (!gui) {
        gui = new TFTView_320x240(&cfg, DisplayDriverFactory::create(cfg));
    }
    return gui;
}

TFTView_320x240::TFTView_320x240(const DisplayDriverConfig *cfg, DisplayDriver *driver)
    : MeshtasticView(cfg, driver, new ViewController), screensInitialised(false), nodesFiltered(0), nodesChanged(true),
      processingFilter(false), packetLogEnabled(false), detectorRunning(false), cardDetected(false), formatSD(false),
      packetCounter(0), actTime(0), uptime(0), lastHeard(0), hasPosition(false), myLatitude(0), myLongitude(0), scans(0),
      selectedHops(0), chooseNodeSignalScanner(false), chooseNodeTraceRoute(false), qr(nullptr), db{}
{
    filter.active = false;
    highlight.active = false;
    objects.main_screen = nullptr;
    selectNode(0);
}

/**
 * @brief Initialize view and boot screen
 * Note: We'll wait until we got our persistent data and then initialize
 *       the remaining screens.
 */
void TFTView_320x240::init(IClientBase *client)
{
    ILOG_DEBUG("TFTView_320x240 init...");
    ILOG_DEBUG("TFTView_320x240 db size: %d", sizeof(TFTView_320x240));
#ifndef ELECROW_ThinkNode_M9
    // This diagnostic enumerates every image and prevents the linker from
    // discarding unreferenced assets. Keep it on other targets.
    ILOG_DEBUG("### Images size in flash ###");
    uint32_t total_size = 0;
    for (int i = 0; i < sizeof(images) / sizeof(ext_img_desc_t); i++) {
        total_size += images[i].img_dsc->data_size;
        ILOG_DEBUG("    %s: %d", images[i].name, images[i].img_dsc->data_size);
    }
    ILOG_DEBUG("================================");
    ILOG_DEBUG("### Total size: %d bytes ###", total_size);
#endif

    MeshtasticView::init(client);

    ui_init_boot();
    FileLoader::init(&fileSystem);
    if (!FileLoader::loadBootImage(objects.boot_logo))
        lv_image_set_src(objects.boot_logo, &img_meshtastic_boot_logo_image);
    // if boot logo is too big remove the label and center the image
    lv_obj_update_layout(objects.boot_logo);
    if (lv_obj_get_height(objects.boot_logo) > lv_display_get_vertical_resolution(displaydriver->getDisplay()) / 2) {
        lv_obj_set_pos(objects.boot_logo, 0, 0);
        lv_obj_add_flag(objects.firmware_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(objects.firmware_label, firmware_version);
    }

    time(&lastrun60);
    time(&lastrun10);
    time(&lastrun5);
    time(&lastrun1);

    defaultPanelGroup = lv_group_get_default();
    lv_obj_add_event_cb(objects.boot_logo_button, ui_event_LogoButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.blank_screen_button, ui_event_BlankScreenButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.boot_screen, ui_event_screen_focus_policy, LV_EVENT_SCREEN_LOAD_START, NULL);
    lv_obj_add_event_cb(objects.blank_screen, ui_event_screen_focus_policy, LV_EVENT_SCREEN_LOAD_START, NULL);

    // The generated blank_screen SCREEN_LOAD_START handler clears mainButtons but adds nothing back.
    // Register a second handler (fires after the generated one) to populate the group with the
    // wakeup button so keyboard ENTER can click it.
    lv_obj_add_event_cb(
        objects.blank_screen,
        [](lv_event_t *e) {
            lv_group_add_obj(groups.mainButtons, objects.blank_screen_button);
            lv_group_focus_obj(objects.blank_screen_button);
        },
        LV_EVENT_SCREEN_LOAD_START, NULL);

    lv_timer_create(timer_event_programming_mode, 3000, NULL); // timer for programming mode button active
}

/**
 * @brief initialize UI with persistent data
 */
bool TFTView_320x240::setupUIConfig(const meshtastic_DeviceUIConfig &uiconfig)
{
    if (uiconfig.version == 1) {
        ILOG_INFO("setupUIConfig version %d", uiconfig.version);
        db.uiConfig = uiconfig;
        if (db.uiConfig.screen_timeout == 1) {
            db.uiConfig.screen_timeout = 30;
            controller->storeUIConfig(db.uiConfig);
        }
    } else {
        ILOG_WARN("invalid uiconfig version %d, reset UI settings to default", uiconfig.version);
        db.uiConfig.version = 1;
        db.uiConfig.screen_brightness = 153;
        db.uiConfig.screen_timeout = 30;
        db.uiConfig.alert_enabled = true;
        db.uiConfig.banner_enabled = true;
        controller->storeUIConfig(db.uiConfig);
    }

    lv_i18n_init(lv_i18n_language_pack);
    setLocale(db.uiConfig.language);

    if (state == MeshtasticView::eEnterProgrammingMode || state == MeshtasticView::eProgrammingMode ||
        state == MeshtasticView::eWaitingForReboot) {
        enterProgrammingMode();
        return false;
    }

    state = MeshtasticView::eSetupUIConfig;

    // now we have set language, continue creating all screens
    if (!screensInitialised)
        init_screens();

    // set language
    setLanguage(db.uiConfig.language);

    // TODO: set virtual keyboard according language
    //  setKeyboard(db.uiConfig.language);

    // set theme
    setTheme(db.uiConfig.theme);

    // The Home flex layout alternates icons and labels. Every label needs the
    // same text lane so the next icon cannot fit beside the previous value.
    for (lv_obj_t *label : {objects.home_mail_label, objects.home_nodes_label, objects.home_time_label,
                            objects.home_lora_label, objects.home_signal_label, objects.home_bell_label,
                            objects.home_location_label, objects.home_wlan_label, objects.home_ethernet_label,
                            objects.home_bluetooth_label, objects.home_mqtt_label, objects.home_transfer_label,
                            objects.home_sd_card_label, objects.home_memory_label, objects.home_qr_label}) {
        if (!label)
            continue;
        lv_obj_set_width(label, LV_PCT(75));
        lv_obj_set_height(label, LV_SIZE_CONTENT);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    }

    // grey out bell until we got the ringtone (0 = silent)
    Themes::recolorButton(objects.home_bell_button, false);
    Themes::recolorText(objects.home_bell_label, false);

    lv_obj_set_style_bg_img_recolor(objects.home_button, colorMesh,
                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

    // set brightness
    if (displaydriver->hasLight())
        THIS->setBrightness(db.uiConfig.screen_brightness);

    // set timeout
    THIS->setTimeout(db.uiConfig.screen_timeout);

    // set screen/settings lock
    char buf[40];
    lv_snprintf(buf, 40, _("Lock: %s/%s"), db.uiConfig.screen_lock ? _("on") : _("off"),
                db.uiConfig.settings_lock ? _("on") : _("off"));
    lv_label_set_text(objects.basic_settings_screen_lock_label, buf);

    // set node filter options
    meshtastic_NodeFilter &filter = db.uiConfig.node_filter;
    lv_obj_set_state(objects.nodes_filter_unknown_switch, LV_STATE_CHECKED, filter.unknown_switch);
    lv_obj_set_state(objects.nodes_filter_offline_switch, LV_STATE_CHECKED, filter.offline_switch);
    lv_obj_set_state(objects.nodes_filter_public_key_switch, LV_STATE_CHECKED, filter.public_key_switch);
    // lv_dropdown_set_selected(objects.nodes_filter_channel_dropdown, filter.channel);
    lv_dropdown_set_selected(objects.nodes_filter_hops_dropdown, filter.hops_away);
    // lv_obj_set_state(objects.nodes_filter_mqtt_switch, LV_STATE_CHECKED, filter.mqtt_switch);
    lv_obj_set_state(objects.nodes_filter_position_switch, LV_STATE_CHECKED, filter.position_switch);
    lv_textarea_set_text(objects.nodes_filter_name_area, filter.node_name);

    // set node highlight options
    meshtastic_NodeHighlight &highlight = db.uiConfig.node_highlight;
    lv_obj_set_state(objects.nodes_hl_active_chat_switch, LV_STATE_CHECKED, highlight.chat_switch);
    lv_obj_set_state(objects.nodes_hl_position_switch, LV_STATE_CHECKED, highlight.position_switch);
    lv_obj_set_state(objects.nodes_hl_telemetry_switch, LV_STATE_CHECKED, highlight.telemetry_switch);
    lv_obj_set_state(objects.nodes_hliaq_switch, LV_STATE_CHECKED, highlight.iaq_switch);
    lv_textarea_set_text(objects.nodes_hl_name_area, highlight.node_name);

    // touch screen calibration data
    uint16_t *parameters = (uint16_t *)db.uiConfig.calibration_data.bytes;
    if (db.uiConfig.calibration_data.size == 16 && (parameters[0] || parameters[7])) {
#ifndef IGNORE_CALIBRATION_DATA
        bool done = displaydriver->calibrate(parameters);
        char buf[32];
        lv_snprintf(buf, sizeof(buf), _("Screen Calibration: %s"), done ? _("done") : _("default"));
        lv_label_set_text(objects.basic_settings_calibration_label, buf);
#endif
    }

    // update home panel bell text
    setBellText(db.uiConfig.banner_enabled, db.uiConfig.alert_enabled);

    // check SD card
    updateSDCard();

    // function callback for the map panel node symbol
    drawObjectCB = [this](uint32_t id, uint16_t x, uint16_t y, uint8_t zoom) {
        // Retain map model changes while asleep, then place map widgets after wake.
        if (lv_scr_act() != objects.main_screen || screenLocked)
            return;
        auto img = nodeObjects[id];
        if (!x && !y && !zoom) {
            lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        lv_obj_move_foreground(img);
        lv_obj_clear_flag(img, LV_OBJ_FLAG_HIDDEN);
        if (zoom >= 10 || (zoom >= 7 && nodeObjects.size() < 10)) {
            lv_obj_clear_flag(img->spec_attr->children[0], LV_OBJ_FLAG_HIDDEN);
        } else {
            // hide text
            lv_obj_add_flag(img->spec_attr->children[0], LV_OBJ_FLAG_HIDDEN);
        }
        if (zoom >= 4) {
            // pin location image
            lv_img_set_src(img, &img_node_location_pin24_image);
            lv_img_set_zoom(img, 256);
            lv_obj_set_pos(img, x - 20, y - 24); // img has 40x35 size, needle at 24
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_TOP_MID);
            // lv_obj_set_style_align(img->spec_attr->children[0], LV_ALIGN_BOTTOM_MID, (lv_style_selector_t)LV_PART_MAIN |
            // (lv_style_selector_t)LV_STATE_DEFAULT);
        } else {
            // circle image
            lv_img_set_src(img, &img_circle_image);
            lv_img_set_zoom(img, (zoom - 1) * 50 + 80);
            lv_obj_set_pos(img, x - 20, y - 17); // img has 40x35 size, circle at center
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CENTER);
            // lv_obj_set_style_align(img->spec_attr->children[0], LV_ALIGN_CENTER, (lv_style_selector_t)LV_PART_MAIN |
            // (lv_style_selector_t)LV_STATE_DEFAULT);
        }
    };

    // Register command dispatcher handlers so dedicated input keys navigate the UI.
    {
        auto &dispatcher = input_policy::UICommandDispatcher::instance();
        dispatcher.registerHandler(input_policy::UICommand::LauncherNavigate,
                                   [this](const input_policy::CommandPayload &payload) {
                                       navigateLauncher(static_cast<input_policy::InputAction>(payload.argInt));
                                   });
        dispatcher.registerHandler(input_policy::UICommand::GoHome, [this](const input_policy::CommandPayload &) {
            if (screenLocked)
                return;
            if (activePanel == objects.home_panel) {
                if (activeSettings != eNone) {
                    cleanupAllOverlays();
                } else if (!launcherOpen) {
                    cleanupAllOverlays();
                    showLauncher();
                }
                return;
            }
            hideLauncher();
            cleanupAllOverlays();
            ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);
            showLauncher();
        });
        dispatcher.registerHandler(input_policy::UICommand::OpenChats, [this](const input_policy::CommandPayload &) {
            if (screenLocked)
                return;
            hideLauncher();
            lv_obj_send_event(objects.messages_button, LV_EVENT_CLICKED, NULL);
        });
        dispatcher.registerHandler(input_policy::UICommand::QuickChat, [this](const input_policy::CommandPayload &) {
            if (screenLocked)
                return;
            hideLauncher();
            if (!activePanel)
                return;
            if (activePanel != objects.messages_panel) {
                // open most recent received or sent chat (last chat)
                if (!lv_obj_has_flag(objects.messages_panel, LV_OBJ_FLAG_HIDDEN)) {
                    lv_obj_send_event(objects.msg_popup_button, LV_EVENT_CLICKED, NULL);
                } else {
                    if (activeMsgContainer) {
                        uint32_t channelOrNode = (unsigned long)activeMsgContainer->user_data;
                        if (chats.find(channelOrNode) == chats.end())
                            return;
                        if (channelOrNode < c_max_channels) {
                            uint8_t ch = (uint8_t)channelOrNode;
                            THIS->showMessages(ch);
                            THIS->ui_set_active(objects.messages_button, objects.messages_panel, objects.top_group_chat_panel);
                        } else {
                            uint32_t nodeNum = channelOrNode;
                            THIS->showMessages(nodeNum);
                            THIS->ui_set_active(objects.messages_button, objects.messages_panel, objects.top_messages_panel);
                        }
                        lv_obj_set_style_border_color(chats[channelOrNode], colorGray,
                                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                    } else {
                        lv_obj_send_event(objects.messages_button, LV_EVENT_CLICKED, NULL);
                    }
                }
            }
#ifdef QUICK_CHAT
            else {
                // we are on a message panel; toggle quick chat tabview
                if (lv_obj_has_flag(objects.quick_chat_tab_view, LV_OBJ_FLAG_HIDDEN)) {
                    lv_obj_remove_flag(objects.quick_chat_tab_view, LV_OBJ_FLAG_HIDDEN);
                    lv_obj_move_foreground(objects.quick_chat_tab_view);
                } else {
                    lv_obj_add_flag(objects.quick_chat_tab_view, LV_OBJ_FLAG_HIDDEN);
                }
            }
#endif
        });
        dispatcher.registerHandler(input_policy::UICommand::OpenMap, [this](const input_policy::CommandPayload &) {
            if (screenLocked)
                return;
            hideLauncher();
            lv_obj_send_event(objects.map_button, LV_EVENT_CLICKED, NULL);
        });
        dispatcher.registerHandler(input_policy::UICommand::OpenSettings,
                                   [this](const input_policy::CommandPayload &) {
                                       if (screenLocked || activeSettings != eNone)
                                           return;
                                       hideLauncher();
                                       lv_obj_send_event(objects.settings_button, LV_EVENT_CLICKED, NULL);
                                   });
        dispatcher.registerHandler(input_policy::UICommand::ToggleGps, [this](const input_policy::CommandPayload &) {
            if (screenLocked)
                return;
#ifndef ELECROW_ThinkNode_M9
            hideLauncher();
#endif
            toggleGpsMode();
        });
        dispatcher.registerHandler(input_policy::UICommand::SendPing, [this](const input_policy::CommandPayload &) {
            if (screenLocked)
                return;
#ifndef ELECROW_ThinkNode_M9
            hideLauncher();
#endif
            if (db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED) {
                const auto context = input_policy::InputContextState::instance().getSnapshot();
                if (context.focusSemantic == input_policy::FocusSemantic::Map ||
                    context.focusSemantic == input_policy::FocusSemantic::MapZoom ||
                    context.focusSemantic == input_policy::FocusSemantic::MapControls) {
                    // toggle gpsLock checked state
                    lv_obj_set_state(objects.gps_lock_button, LV_STATE_CHECKED,
                                     !lv_obj_has_state(objects.gps_lock_button, LV_STATE_CHECKED));
                    lv_obj_send_event(objects.gps_lock_button, LV_EVENT_CLICKED, NULL);
                } else {
                    controller->sendPing();
                }
#ifdef ELECROW_ThinkNode_M9
            } else {
                meshflow_m9_request_gps_fix();
#endif
            }
        });
        // TODO: implement LeaveEditMode
        dispatcher.registerHandler(input_policy::UICommand::LeaveEditMode, [](const input_policy::CommandPayload &) {});
    }

    lv_disp_trig_activity(NULL);
    return true;
}

/**
 * @brief display custom message on boot screen
 *        Note: currently, the firmware version field is used and set in main()/setup()
 */
void TFTView_320x240::updateBootMessage(const char *msg)
{
    if (msg)
        lv_label_set_text(objects.firmware_label, msg);
}

/**
 * @brief Initialize all screens and apply customizations
 *
 */
void TFTView_320x240::init_screens(void)
{
    ILOG_DEBUG("init screens...");
    state = MeshtasticView::eInitScreens;
    ui_init();
#ifdef ELECROW_ThinkNode_M9
    // These objects belong to the main screen, which does not exist during init().
    chatModeIndicator = lv_label_create(objects.battery_panel);
    lv_label_set_text_static(chatModeIndicator, "\xE2\x9C\x89");
    lv_obj_set_style_text_font(chatModeIndicator, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_add_flag(chatModeIndicator, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_IGNORE_LAYOUT));
    lv_obj_set_style_align(chatModeIndicator, LV_ALIGN_LEFT_MID, LV_PART_MAIN);
    lv_obj_set_pos(chatModeIndicator, 2, 0);
    lv_obj_set_width(objects.battery_panel, LV_PCT(36));
    lv_obj_set_width(objects.battery_percentage_label, LV_PCT(62));
    lv_obj_set_pos(objects.battery_percentage_label, 4, 0);
    lv_obj_set_style_align(objects.battery_percentage_label, LV_ALIGN_LEFT_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_pos(objects.battery_image, -4, 0);
    lv_obj_set_style_align(objects.battery_image, LV_ALIGN_RIGHT_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_width(objects.top_nodes_online_label, LV_PCT(55));
    lv_obj_set_pos(objects.top_nodes_online_label, 25, 0);
    lv_label_set_long_mode(objects.top_nodes_online_label, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(objects.home_bluetooth_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(objects.home_bluetooth_label, LV_OBJ_FLAG_HIDDEN);
#endif
    apply_hotfix();

    activeMsgContainer = objects.messages_container;
    // setup the two channel label panels with arrays that allow indexing
    channel = {objects.channel_label0, objects.channel_label1, objects.channel_label2, objects.channel_label3,
               objects.channel_label4, objects.channel_label5, objects.channel_label6, objects.channel_label7};
    ch_label = {objects.settings_channel0_label, objects.settings_channel1_label, objects.settings_channel2_label,
                objects.settings_channel3_label, objects.settings_channel4_label, objects.settings_channel5_label,
                objects.settings_channel6_label, objects.settings_channel7_label};

    channelGroup = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    ui_events_init();
    createLauncher();
#ifdef ELECROW_ThinkNode_M9
    // Event initialization may add controls to the shared group. Reestablish
    // the visual order after all static settings controls have been added.
    alignGroupWithChildOrder(defaultPanelGroup, objects.tab_page_basic_settings);
    for (lv_group_t *group : {defaultPanelGroup, groups.mainButtons, launcherGroup}) {
        if (!group)
            continue;
        for (uint32_t i = 0; i < lv_group_get_obj_count(group); ++i) {
            lv_obj_t *obj = lv_group_get_obj_by_index(group, i);
            if (lv_obj_check_type(obj, &lv_button_class) || lv_obj_check_type(obj, &lv_label_class) ||
                lv_obj_check_type(obj, &lv_dropdown_class))
                M9FocusTheme::attach(obj);
        }
    }
#endif

    // load main screen
    lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 300, 0, false);

    // re-configuration based on capabilities
    if (!displaydriver->hasLight())
        lv_obj_add_flag(objects.basic_settings_brightness_button, LV_OBJ_FLAG_HIDDEN);

    // The generated MUI screen contains this control but leaves it hidden.
    // Expose it for the M9's keyboard-driven Settings list.
    lv_obj_clear_flag(objects.basic_settings_timezone_button, LV_OBJ_FLAG_HIDDEN);
    lv_dropdown_set_options_static(objects.settings_tzzone, m9TimezoneZones);
    m9RefreshTimezoneCities(5);
    lv_label_set_text_fmt(objects.basic_settings_timezone_label, _("Timezone: %s"),
                           m9TimezoneDisplayName(db.config.device.tzdef));

#ifndef CUSTOM_TOUCH_DRIVER
    if (!displaydriver->hasTouch())
#endif
        lv_obj_add_flag(objects.basic_settings_calibration_button, LV_OBJ_FLAG_HIDDEN);

#if LV_USE_LIBINPUT
    lv_obj_clear_flag(objects.basic_settings_input_button, LV_OBJ_FLAG_HIDDEN);
    setInputGroup();
#endif

#if defined(USE_I2S_BUZZER) || defined(USE_PIN_BUZZER)
    lv_obj_clear_flag(objects.basic_settings_alert_button, LV_OBJ_FLAG_HIDDEN);
    db.uiConfig.ring_tone_id = 0;
#else
    lv_obj_add_flag(objects.basic_settings_alert_button, LV_OBJ_FLAG_HIDDEN);
#endif

#ifndef USE_ROUTER_ROLE
    lv_dropdown_set_options(objects.settings_device_role_dropdown,
                            _("Client\nClient Mute\nTracker\nSensor\nTAK\nClient Hidden\nLost & Found\nTAK Tracker"));
#endif

#ifdef HAS_SDCARD
    if (UiFtpServer::instance()) {
        lv_obj_clear_flag(objects.home_transfer_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(objects.home_transfer_button, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_clear_flag(objects.basic_settings_backup_restore_button, LV_OBJ_FLAG_HIDDEN);
#else
    lv_obj_add_flag(objects.home_transfer_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(objects.home_transfer_button, LV_OBJ_FLAG_HIDDEN);
#endif

    if (controller->isStandalone()) {
        lv_obj_add_flag(objects.progmode_button, LV_OBJ_FLAG_HIDDEN);
    }

    // signal scanner scale
#if defined(USE_SX127x)
    lv_label_set_text(objects.signal_scanner_rssi_scale_label, "-50\n-60\n-70\n-80\n-90\n-100\n-110\n-120\n-130\n-140\n-150");
    lv_slider_set_range(objects.rssi_slider, -150, -50);
    lv_label_set_text(objects.signal_scanner_snr_scale_label,
                      "14.0\n12.0\n10.0\n8.0\n6.0\n4.0\n2.0\n0.0\n-2.0\n-4.0\n-8.0\n-10.0\n-12.0\n-14.0\n-16.0");
    lv_obj_set_style_text_line_space(objects.signal_scanner_snr_scale_label, -2,
                                     (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_slider_set_range(objects.snr_slider, -17, 15);
#else
    lv_label_set_text(objects.signal_scanner_rssi_scale_label, "-20\n-30\n-40\n-50\n-60\n-70\n-80\n-90\n-100\n-110\n-120");
    lv_slider_set_range(objects.rssi_slider, -125, -25);
    lv_label_set_text(objects.signal_scanner_snr_scale_label,
                      "8.0\n6.0\n4.0\n2.0\n0.0\n-2.0\n-4.0\n-8.0\n-10.0\n-12.0\n-14.0\n-16.0\n-18.0");
    lv_obj_set_style_text_line_space(objects.signal_scanner_snr_scale_label, -2,
                                     (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_slider_set_range(objects.snr_slider, -20, 9);
#endif

    setInputButtonLabel();
    ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);

    // user data
    objects.home_time_button->user_data = (void *)0;
    objects.home_wlan_button->user_data = (void *)0;
    objects.home_transfer_button->user_data = (void *)0;
    objects.home_memory_button->user_data = (void *)0;

    updateFreeMem();
    showLauncher();

    screensInitialised = true;
    state = MeshtasticView::eInitDone;
    ILOG_DEBUG("TFTView_320x240 init done.");
}

/**
 * @brief set active button, panel and top panel
 *
 * @param b button to set active
 * @param p main panel to set active
 * @param tp top panel to set active
 */
void TFTView_320x240::ui_set_active(lv_obj_t *b, lv_obj_t *p, lv_obj_t *tp)
{
#if defined(MESHFLOW_PERF_STATS)
    const uint32_t perfStartUs = micros();
#endif
    showActivePanel(b, p, tp);
    focusActivePanel();
#if defined(MESHFLOW_PERF_STATS)
    MeshFlowPerfStats::recordViewSetup((uint32_t)(micros() - perfStartUs));
#endif
}

void TFTView_320x240::createLauncher(void)
{
    if (launcherPanel || !objects.home_panel)
        return;

    launcherGroup = lv_group_create();
    lv_group_set_wrap(launcherGroup, true);

    // Make the MeshFlow launcher the actual full-screen Home surface. Parenting
    // it to the page panel left Meshtastic's navigation rail and status strip
    // visible beside the dashboard, which made Home look like a stock-MUI
    // overlay instead of a coherent app launcher.
    launcherPanel = lv_obj_create(objects.main_screen);
    lv_obj_set_pos(launcherPanel, 0, 0);
    lv_obj_set_size(launcherPanel, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(launcherPanel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(launcherPanel, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(launcherPanel, 0, LV_PART_MAIN);
    const bool darkTheme = Themes::get() == Themes::eDark;
    const lv_color_t launcherBg = darkTheme ? lv_color_hex(0x09120d) : lv_color_hex(0xffffff);
    const lv_color_t launcherCard = darkTheme ? lv_color_hex(0x14251b) : lv_color_hex(0xffffff);
    const lv_color_t launcherText = darkTheme ? lv_color_hex(0xe7f3ea) : lv_color_hex(0x101820);
    const lv_color_t launcherMuted = darkTheme ? lv_color_hex(0xaafbff) : lv_color_hex(0x334155);
    const lv_color_t launcherFocus = darkTheme ? lv_color_hex(0x234633) : lv_color_hex(0x000000);
    const lv_color_t appSurface = darkTheme ? lv_color_hex(0x111915) : lv_color_hex(0xffffff);
    const lv_color_t appHeader = darkTheme ? lv_color_hex(0x1c3023) : lv_color_hex(0xffffff);
    const lv_color_t appBorder = darkTheme ? lv_color_hex(0x315b3e) : lv_color_hex(0x003b70);
    for (lv_obj_t *panel : {objects.chats_panel, objects.messages_panel, objects.nodes_panel, objects.groups_panel}) {
        if (!panel)
            continue;
        lv_obj_set_style_bg_color(panel, appSurface, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(panel, appBorder, LV_PART_MAIN | LV_STATE_DEFAULT);
    }
    for (lv_obj_t *header : {objects.top_chats_panel, objects.top_messages_panel, objects.top_group_chat_panel,
                             objects.top_nodes_panel, objects.top_groups_panel}) {
        if (!header)
            continue;
        lv_obj_set_style_bg_color(header, appHeader, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_opa(header, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(header, appBorder, LV_PART_MAIN | LV_STATE_DEFAULT);
    }
    lv_obj_set_style_bg_color(launcherPanel, launcherBg, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(launcherPanel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(launcherPanel, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_top(launcherPanel, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(launcherPanel, 4, LV_PART_MAIN);
    lv_obj_set_style_layout(launcherPanel, LV_LAYOUT_FLEX, LV_PART_MAIN);
    lv_obj_set_style_flex_flow(launcherPanel, LV_FLEX_FLOW_COLUMN, LV_PART_MAIN);
    lv_obj_set_style_flex_cross_place(launcherPanel, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_pad_row(launcherPanel, 0, LV_PART_MAIN);
    lv_obj_add_flag(launcherPanel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *header = lv_obj_create(launcherPanel);
    lv_obj_set_width(header, LV_PCT(100));
    lv_obj_set_height(header, LV_SIZE_CONTENT);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(header, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(header, 0, LV_PART_MAIN);
    lv_obj_set_style_layout(header, LV_LAYOUT_FLEX, LV_PART_MAIN);
    lv_obj_set_style_flex_flow(header, LV_FLEX_FLOW_ROW, LV_PART_MAIN);
    lv_obj_set_style_flex_main_place(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_PART_MAIN);
    lv_obj_set_style_flex_cross_place(header, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);

    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text_static(title, "MeshFlow");
    lv_obj_set_style_text_font(title, &ui_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(title, darkTheme ? lv_color_hex(0x67ea94) : lv_color_hex(0x003b70), LV_PART_MAIN);

    dashboardDeviceLabel = lv_label_create(header);
    lv_label_set_text(dashboardDeviceLabel, "--  WiFi --  GPS --");
    lv_obj_set_width(dashboardDeviceLabel, 215);
    lv_label_set_long_mode(dashboardDeviceLabel, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(dashboardDeviceLabel, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_set_style_text_font(dashboardDeviceLabel, &ui_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(dashboardDeviceLabel, launcherMuted, LV_PART_MAIN);

    lv_obj_t *statusRow = lv_obj_create(launcherPanel);
    lv_obj_set_size(statusRow, LV_PCT(100), 32);
    lv_obj_remove_flag(statusRow, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(statusRow, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(statusRow, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(statusRow, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(statusRow, 8, LV_PART_MAIN);
    lv_obj_set_style_layout(statusRow, LV_LAYOUT_FLEX, LV_PART_MAIN);
    lv_obj_set_style_flex_flow(statusRow, LV_FLEX_FLOW_ROW, LV_PART_MAIN);
    lv_obj_set_style_flex_cross_place(statusRow, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);

    auto createStatusCard = [statusRow, launcherCard, launcherText, launcherFocus](lv_color_t accent) {
        lv_obj_t *card = lv_button_create(statusRow);
        lv_obj_set_size(card, LV_PCT(47), 30);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_radius(card, 7, LV_PART_MAIN);
        lv_obj_set_style_bg_color(card, launcherCard, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_color(card, launcherFocus, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_text_color(card, launcherText, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_color(card, Themes::get() == Themes::eLight ? lv_color_hex(0x003b70) : accent, LV_PART_MAIN);
        lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(card, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(card, 2, LV_PART_MAIN);
        return card;
    };

    dashboardNodesCard = createStatusCard(lv_color_hex(0x2d6d47));
    dashboardNodesLabel = lv_label_create(dashboardNodesCard);
    lv_label_set_text(dashboardNodesLabel, _("Nodes: waiting"));
    lv_label_set_long_mode(dashboardNodesLabel, LV_LABEL_LONG_DOT);
    lv_obj_set_width(dashboardNodesLabel, LV_PCT(100));
    lv_obj_set_style_text_align(dashboardNodesLabel, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(dashboardNodesLabel, &ui_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(dashboardNodesLabel, launcherText, LV_PART_MAIN);
    lv_obj_center(dashboardNodesLabel);

    dashboardMessagesCard = createStatusCard(lv_color_hex(0x247c82));
    dashboardMessagesLabel = lv_label_create(dashboardMessagesCard);
    lv_label_set_text(dashboardMessagesLabel, _("Unread: 0"));
    lv_label_set_long_mode(dashboardMessagesLabel, LV_LABEL_LONG_DOT);
    lv_obj_set_width(dashboardMessagesLabel, LV_PCT(100));
    lv_obj_set_style_text_align(dashboardMessagesLabel, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_font(dashboardMessagesLabel, &ui_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(dashboardMessagesLabel, launcherText, LV_PART_MAIN);
    lv_obj_center(dashboardMessagesLabel);

    launcherTiles[0] = dashboardNodesCard;
    launcherTiles[1] = dashboardMessagesCard;
    dashboardNodesCard->user_data = objects.nodes_button;
    dashboardMessagesCard->user_data = objects.messages_button;
    lv_group_add_obj(launcherGroup, dashboardNodesCard);
    lv_group_add_obj(launcherGroup, dashboardMessagesCard);
    lv_obj_add_event_cb(dashboardNodesCard, ui_event_launcher_tile, LV_EVENT_CLICKED, this);
#ifdef ELECROW_ThinkNode_M9
    lv_obj_add_event_cb(dashboardNodesCard, ui_event_launcher_tile, LV_EVENT_LONG_PRESSED, this);
#endif
    lv_obj_add_event_cb(dashboardMessagesCard, ui_event_launcher_tile, LV_EVENT_CLICKED, this);

    dashboardTimeLabel = lv_label_create(launcherPanel);
    lv_label_set_text(dashboardTimeLabel, "");
    lv_obj_set_width(dashboardTimeLabel, LV_PCT(100));
#ifdef ELECROW_ThinkNode_M9
    lv_obj_set_style_text_font(dashboardTimeLabel, &meshflow_clock_font_40, LV_PART_MAIN);
#else
    lv_obj_set_style_text_font(dashboardTimeLabel, &ui_font_montserrat_20, LV_PART_MAIN);
#endif
    lv_obj_set_style_text_color(dashboardTimeLabel, launcherMuted, LV_PART_MAIN);

    dashboardRadioLabel = lv_label_create(launcherPanel);
    lv_label_set_text(dashboardRadioLabel, _("Radio: waiting for config"));
    lv_obj_set_width(dashboardRadioLabel, LV_PCT(100));
    lv_obj_set_style_text_color(dashboardRadioLabel, launcherMuted, LV_PART_MAIN);

    lv_obj_t *grid = lv_obj_create(launcherPanel);
    // Give the hardware D-pad launcher targets room to breathe on the M9's
    // 320x240 panel while keeping the dashboard's live mesh/device summary
    // visible above them.
    lv_obj_set_size(grid, LV_PCT(100), LV_PCT(49));
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(grid, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(grid, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(grid, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(grid, 3, LV_PART_MAIN);
    lv_obj_set_style_layout(grid, LV_LAYOUT_FLEX, LV_PART_MAIN);
    lv_obj_set_style_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP, LV_PART_MAIN);
    lv_obj_set_style_flex_main_place(grid, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_flex_cross_place(grid, LV_FLEX_ALIGN_CENTER, LV_PART_MAIN);

    struct LauncherEntry {
        const char *label;
        const lv_image_dsc_t *icon;
        lv_obj_t *target;
    };
    const LauncherEntry entries[] = {{_("Messages"), &img_messages_button_image, objects.messages_button},
                                     {_("Nodes"), &img_nodes_button_image, objects.nodes_button},
                                     {_("Channels"), &img_groups_button_image, objects.groups_button},
                                     {_("Map"), &img_map_button_image, objects.map_button},
                                     {_("Settings"), &img_settings_button_image, objects.settings_button},
                                     {_("Status"), &img_home_memory_button, nullptr}};

    size_t tileIndex = 2;
    for (const auto &entry : entries) {
        lv_obj_t *tile = lv_button_create(grid);
        launcherTiles[tileIndex++] = tile;
        lv_obj_set_size(tile, LV_PCT(47), 32);
        lv_obj_set_style_pad_all(tile, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_left(tile, 5, LV_PART_MAIN);
        lv_obj_set_style_radius(tile, 8, LV_PART_MAIN);
        lv_obj_set_style_bg_color(tile, launcherCard, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_color(tile, launcherFocus, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_bg_color(tile, darkTheme ? lv_color_hex(0x67ea94) : lv_color_hex(0x003b70),
                                  LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_style_border_color(tile, darkTheme ? lv_color_hex(0x2d6d47) : lv_color_hex(0x003b70), LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_width(tile, 1, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(tile, launcherText, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(tile, darkTheme ? lv_color_hex(0x102016) : lv_color_white(), LV_PART_MAIN | LV_STATE_PRESSED);
        tile->user_data = entry.target;

        lv_obj_t *icon = lv_image_create(tile);
        lv_image_set_src(icon, entry.icon);
        lv_obj_set_style_image_recolor(icon, darkTheme ? lv_color_white() : lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, LV_PART_MAIN);
        lv_image_set_scale(icon, 128); // LVGL's 8.8 scale value: 256 is 100%, 128 is 50%.
        lv_obj_set_size(icon, 20, 20);
        lv_obj_align(icon, LV_ALIGN_LEFT_MID, 1, 0);

        lv_obj_t *label = lv_label_create(tile);
        lv_label_set_text(label, entry.label);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(label, LV_PCT(entry.target == objects.messages_button ? 64 : 76));
        lv_obj_set_height(label, LV_SIZE_CONTENT);
        lv_obj_set_style_text_font(label, &ui_font_montserrat_12, LV_PART_MAIN);
        lv_obj_set_style_text_color(label, launcherText, LV_PART_MAIN);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 25, 0);

        if (entry.target == objects.messages_button) {
            launcherUnreadBadge = lv_obj_create(tile);
            lv_obj_set_size(launcherUnreadBadge, LV_SIZE_CONTENT, 18);
            lv_obj_set_style_min_width(launcherUnreadBadge, 18, LV_PART_MAIN);
            lv_obj_set_style_pad_hor(launcherUnreadBadge, 4, LV_PART_MAIN);
            lv_obj_set_style_pad_ver(launcherUnreadBadge, 0, LV_PART_MAIN);
            lv_obj_set_style_radius(launcherUnreadBadge, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_set_style_border_width(launcherUnreadBadge, 0, LV_PART_MAIN);
            lv_obj_set_style_bg_color(launcherUnreadBadge, lv_color_hex(0xc94f58), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(launcherUnreadBadge, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_remove_flag(launcherUnreadBadge,
                               lv_obj_flag_t(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
            lv_obj_align(launcherUnreadBadge, LV_ALIGN_RIGHT_MID, -3, 0);

            launcherUnreadBadgeLabel = lv_label_create(launcherUnreadBadge);
            lv_obj_add_flag(launcherUnreadBadgeLabel, LV_OBJ_FLAG_USER_1);
            lv_obj_set_style_text_color(launcherUnreadBadgeLabel, lv_color_hex(0xffffff), LV_PART_MAIN);
            lv_obj_set_style_text_font(launcherUnreadBadgeLabel, &ui_font_montserrat_12, LV_PART_MAIN);
            lv_obj_center(launcherUnreadBadgeLabel);
            lv_obj_add_flag(launcherUnreadBadge, LV_OBJ_FLAG_HIDDEN);
        }

        lv_group_add_obj(launcherGroup, tile);
        if (!launcherFirstTile)
            launcherFirstTile = tile;
        lv_obj_add_event_cb(tile, ui_event_launcher_tile, LV_EVENT_CLICKED, this);
#ifdef ELECROW_ThinkNode_M9
        if (entry.target == objects.map_button || entry.target == objects.nodes_button)
            lv_obj_add_event_cb(tile, ui_event_launcher_tile, LV_EVENT_LONG_PRESSED, this);
#endif
        lv_obj_add_event_cb(tile, ui_event_launcher_key, LV_EVENT_KEY, this);
    }

}

void TFTView_320x240::navigateLauncher(input_policy::InputAction direction)
{
    if (!launcherOpen || screenLocked || !launcherGroup)
        return;

    lv_obj_t *focused = lv_group_get_focused(launcherGroup);
    size_t index = 0;
    for (; index < launcherTiles.size(); ++index) {
        if (launcherTiles[index] == focused)
            break;
    }
    if (index == launcherTiles.size())
        index = 0;

    index = LauncherGridNavigation::nextIndex(index, direction);
    if (launcherTiles[index])
        lv_group_focus_obj(launcherTiles[index]);
}

void TFTView_320x240::updateDashboardRadio(void)
{
    if (!launcherOpen || !dashboardRadioLabel)
        return;
    time_t now = actTime;
#if defined(ARCH_PORTDUINO) || defined(ELECROW_ThinkNode_M9)
    time(&now);
#endif
    if (!VALID_TIME(now)) {
        setLabelTextIfChanged(dashboardRadioLabel, _("Date unavailable"));
        return;
    }
    tm dateBuffer{};
#if defined(ELECROW_ThinkNode_M9)
    const tm *date = localtime_r(&now, &dateBuffer);
#else
    const tm *date = localtime(&now);
#endif
    char month[24], text[48];
    if (!date || !strftime(month, sizeof(month), "%B", date))
        return;
    lv_snprintf(text, sizeof(text), "%d %s %d", date->tm_mday, month, date->tm_year + 1900);
    setLabelTextIfChanged(dashboardRadioLabel, text);
}

void TFTView_320x240::updateDashboardDeviceStatus(void)
{
    if (!launcherOpen || !dashboardDeviceLabel)
        return;

    char battery[12];
    const NodeRecord *ownRecord = ownNode ? nodeStore.find(ownNode) : nullptr;
    if (ownRecord && ownRecord->hasDeviceMetrics && ownRecord->deviceMetrics.battery_level != UINT32_MAX &&
        ownRecord->deviceMetrics.battery_level <= 100) {
        lv_snprintf(battery, sizeof(battery), "%u%%", (unsigned)ownRecord->deviceMetrics.battery_level);
    } else if (ownRecord && ownRecord->hasDeviceMetrics && ownRecord->deviceMetrics.battery_level != UINT32_MAX &&
               ownRecord->deviceMetrics.battery_level > 100) {
        lv_snprintf(battery, sizeof(battery), "%s", Themes::get() == Themes::eLight ? _("Charging") : _("Charge"));
    } else {
        lv_snprintf(battery, sizeof(battery), "%s", _("--"));
    }

    const char *wifi = !db.config.has_network ? _("--")
                       : !db.config.network.wifi_enabled ? _("off")
                       : db.connectionStatus.has_wifi && db.connectionStatus.wifi.has_status &&
                                 db.connectionStatus.wifi.status.is_connected ? _("on") : _("...");
    const char *gps = !db.config.has_position ? _("--")
                      : db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT ? _("n/a")
                      : db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED ? _("on")
                                                                                                         : _("off");
    char deviceText[96];
    lv_snprintf(deviceText, sizeof(deviceText), _("%s  WiFi %s  GPS %s"), battery, wifi, gps);
    setLabelTextIfChanged(dashboardDeviceLabel, deviceText);
}

void TFTView_320x240::showLauncher(void)
{
    if (!launcherPanel || launcherOpen || activePanel != objects.home_panel || screenLocked)
        return;
    lv_obj_add_flag(objects.home_container, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(launcherPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(launcherPanel);
    launcherOpen = true;
    setInputGroup(launcherGroup);
    input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Launcher);
    lv_group_focus_obj(launcherFirstTile);
    updateDashboardRadio();
    updateNodesStatus();
    updateUnreadMessages();
    updateTime();
    updateDashboardDeviceStatus();
}

void TFTView_320x240::hideLauncher(void)
{
    if (!launcherPanel || !launcherOpen)
        return;
    lv_obj_add_flag(launcherPanel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(objects.home_container, LV_OBJ_FLAG_HIDDEN);
    launcherOpen = false;
    setInputGroup(defaultPanelGroup);
    input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
    if (activePanel == objects.home_panel) {
        lv_group_focus_obj(objects.home_mail_button);
        updateNodesStatus();
        updateUnreadMessages();
        updateTime();
        renderHomeSignalStrength();
        updateConnectionStatus(db.connectionStatus);
        updateTransferStatus();
    }
}

void TFTView_320x240::ui_event_launcher_tile(lv_event_t *e)
{
    auto *view = static_cast<TFTView_320x240 *>(lv_event_get_user_data(e));
    if (!view || view->screenLocked)
        return;
    lv_obj_t *destination = static_cast<lv_obj_t *>(lv_event_get_current_target_obj(e)->user_data);
#ifdef ELECROW_ThinkNode_M9
    if (lv_event_get_code(e) == LV_EVENT_LONG_PRESSED &&
        (destination == objects.map_button || destination == objects.nodes_button)) {
        if (auto *indev = lv_indev_get_act()) lv_indev_wait_release(indev);
        view->hideLauncher();
        if (destination == objects.map_button) {
            view->ui_set_active(objects.map_button, objects.map_panel, objects.top_map_panel);
            view->loadMap();
        }
        lv_obj_send_event(destination, LV_EVENT_LONG_PRESSED, nullptr);
        // Consume the legacy handler's paired click without opening the normal view.
        lv_obj_send_event(destination, LV_EVENT_CLICKED, nullptr);
        return;
    }
#endif
    view->hideLauncher();
    if (destination)
        lv_obj_send_event(destination, LV_EVENT_CLICKED, nullptr);
}

void TFTView_320x240::ui_event_launcher_key(lv_event_t *e)
{
    const uint32_t key = lv_event_get_key(e);
    if (key != LV_KEY_ESC && key != LV_KEY_BACKSPACE)
        return;
    auto *view = static_cast<TFTView_320x240 *>(lv_event_get_user_data(e));
#ifndef ELECROW_ThinkNode_M9
    if (view) {
        view->hideLauncher();
        view->refreshActivePanelAfterWake();
    }
#else
    (void)view; // Back at the launcher must not reveal the legacy Home screen.
#endif
    lv_event_stop_processing(e);
}

/**
 * @brief reset the input context for key navigation inside the active panel
 */
void TFTView_320x240::setPanelInputContext(void)
{
    if (activePanel == objects.map_panel) {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Map);
    } else {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
    }
    input_policy::InputContextState::instance().setEditMode(false);
    input_policy::InputContextState::instance().setCanLeaveEditMode(false);
}

/**
 * @brief move input group and focus into the active panel
 */
void TFTView_320x240::focusActivePanel(void)
{
    setInputGroup(defaultPanelGroup);
    setPanelInputContext();
    setGroupFocus(activePanel);
}

/**
 * @brief switch active button, panel and top panel without touching input group and focus
 */
void TFTView_320x240::showActivePanel(lv_obj_t *b, lv_obj_t *p, lv_obj_t *tp)
{
    hideLauncher();
    const bool panelChanged = p != activePanel;
#ifdef ELECROW_ThinkNode_M9
    if (chatModeIndicator) {
        lv_obj_set_flag(chatModeIndicator, LV_OBJ_FLAG_HIDDEN, p != objects.messages_panel);
        if (p == objects.messages_panel) {
            lv_label_set_text_static(chatModeIndicator, chatStepScroll ? "\xF0\x9F\x93\x8F" : "\xE2\x9C\x89");
            lv_obj_move_foreground(chatModeIndicator);
        }
        lv_obj_set_pos(objects.battery_percentage_label, p == objects.messages_panel ? 20 : 4, 0);
        lv_obj_set_width(objects.battery_percentage_label, p == objects.messages_panel ? 65 :
                         (Themes::get() == Themes::eDark ? LV_PCT(62) : LV_PCT(70)));
    }
#endif
    if (panelChanged && activePanel && !restoringPanelHistory && !previewingMainButton) {
        panelHistory.push_back({activeButton, activePanel, activeTopPanel});
        if (panelHistory.size() > 16)
            panelHistory.erase(panelHistory.begin());
    }
    auto usesFullWidth = [](lv_obj_t *panel) {
        return panel == objects.chats_panel || panel == objects.messages_panel || panel == objects.nodes_panel ||
               panel == objects.node_options_panel || panel == objects.details_panel || panel == objects.groups_panel ||
               panel == objects.map_panel || panel == objects.controller_panel || panel == ui_AdvancedSettingsPanel ||
               panel == objects.settings_about_panel || panel == objects.tools_statistics_panel ||
               panel == objects.tools_packet_log_panel;
    };
    const bool expandedAppPanel = usesFullWidth(p);
    const bool leavingExpandedApp = usesFullWidth(activePanel) && !expandedAppPanel;
    if (expandedAppPanel)
        setFullWidthApps(true);
    else if (leavingExpandedApp)
        setFullWidthApps(false);
    if (activeButton != b) {
        if (activeButton) {
            lv_obj_set_style_border_width(activeButton, 0,
                                          (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            if (Themes::get() == Themes::eDark)
                lv_obj_set_style_bg_img_recolor_opa(activeButton, 0,
                                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_img_recolor(activeButton, colorGray,
                                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
        lv_obj_set_style_border_width(b, 3, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_bg_img_recolor(b, colorMesh,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_bg_img_recolor_opa(b, 255,
                                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }

    if (activePanel && panelChanged) {
        lv_obj_add_flag(activePanel, LV_OBJ_FLAG_HIDDEN);
        if (activePanel == objects.nodes_panel) {
            lv_obj_add_flag(objects.nodes_panel, LV_OBJ_FLAG_HIDDEN);
            virtualNodeListInputVisibilityKnown = false;
        }
        if (activePanel == objects.messages_panel) {
            lv_obj_remove_state(objects.message_input_area, LV_STATE_FOCUSED);
            resetKeyboardSlide();
            uint32_t channelOrNode = (unsigned long)activeMsgContainer->user_data;
            hideChat(activeMsgContainer);
            // remove empty messageContainer if we are leaving messages panel
            if (channelOrNode >= c_max_channels) {
                if (chatHistories.find(activeMsgContainer) == chatHistories.end() ||
                    chatHistories.at(activeMsgContainer).size() == 0) {
                    eraseChat(channelOrNode);
                    updateActiveChats();
                    activeMsgContainer = objects.messages_container;
                }
            }
        } else if (activePanel == objects.node_options_panel) {
            // we're moving away from node options panel, so save latest settings
            storeNodeOptions();
        }
    }

    if (panelChanged) {
        lv_obj_clear_flag(p, LV_OBJ_FLAG_HIDDEN);
        if (p == objects.messages_panel)
            renderChat(activeMsgContainer);
        if (p == objects.nodes_panel) {
            ensureVirtualNodeList();
        } else if (p == objects.map_panel && !displaydriver->hasTouch()) {
            // without touch the map buttons only appear in map controls mode
            showMapControls(false);
        }
    }

    if (tp && activeTopPanel != tp) {
        if (activeTopPanel) {
            lv_obj_add_flag(activeTopPanel, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_clear_flag(tp, LV_OBJ_FLAG_HIDDEN);
        activeTopPanel = tp;
    }

    activeButton = b;
    activePanel = p;
    lastMainButton = b; // Track which main button was selected for ESC return
    input_policy::InputContextState::instance().setActivePanelId((uint32_t)(uintptr_t)activePanel);

    // Node data continues to update while the user is in other apps, but row
    // widgets are rebuilt only when the Nodes workspace is opened. Apply the
    // latest model snapshot now so deferred mesh updates are visible immediately.
    if (p == objects.nodes_panel && panelChanged) {
        updateNodesFiltered(true, true);
    }
    if (p == objects.chats_panel && panelChanged) {
        refreshChatPreviews();
    }

    // Mesh events can arrive while another workspace is open. Refresh Home
    // when entering it instead of repeating clock and status work when its
    // navigation button is selected again while Home is already active.
    if (p == objects.home_panel && panelChanged) {
        updateNodesStatus();
        updateUnreadMessages();
        updateTime();
        renderHomeSignalStrength();
        updateConnectionStatus(db.connectionStatus);
        updateTransferStatus();
    }

    lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(objects.msg_popup_panel, LV_OBJ_FLAG_HIDDEN);
    activeSettings = eNone;
}

void TFTView_320x240::navigateBack(void)
{
    cleanupAllOverlays();
    if (!panelHistory.empty()) {
        const PanelRoute previous = panelHistory.back();
        panelHistory.pop_back();
        restoringPanelHistory = true;
        ui_set_active(previous.button ? previous.button : objects.home_button, previous.panel, previous.topPanel);
        restoringPanelHistory = false;
        if (activePanel == objects.home_panel)
            showLauncher();
        return;
    }
    if (activePanel != objects.home_panel) {
        ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);
        showLauncher();
        return;
    }
#ifdef ELECROW_ThinkNode_M9
    if (!launcherOpen)
        showLauncher();
    return;
#else
    if (launcherOpen)
        hideLauncher();
    setInputGroup(groups.mainButtons);
    lv_group_focus_obj(lastMainButton ? lastMainButton : objects.home_button);
#endif
}

void TFTView_320x240::setFullWidthApps(bool expanded)
{
    if (fullWidthAppsExpanded == expanded)
        return;
    fullWidthAppsExpanded = expanded;

    // The M9 is navigated with its physical keyboard. Primary destinations use
    // the full 320 px app workspace; restore the generated MUI rail geometry
    // only when returning to the Home surface or an auxiliary MUI view.
    const lv_coord_t left = expanded ? 0 : lv_pct(12);
    const lv_coord_t width = lv_pct(expanded ? 100 : 88);
    for (auto *panel : {objects.chats_panel, objects.messages_panel, objects.nodes_panel, objects.node_options_panel,
                        objects.details_panel, objects.groups_panel, objects.map_panel, objects.controller_panel,
                        ui_AdvancedSettingsPanel, objects.settings_about_panel, objects.tools_statistics_panel,
                        objects.tools_packet_log_panel}) {
        lv_obj_set_x(panel, left);
        lv_obj_set_width(panel, width);
    }
    for (auto *panel : {objects.top_chats_panel, objects.top_messages_panel, objects.top_group_chat_panel,
                        objects.top_nodes_panel, objects.top_node_options_panel, objects.top_groups_panel,
                        objects.top_map_panel, objects.top_settings_panel, objects.top_advanced_settings_panel,
                        objects.top_about_panel, objects.top_statistics_panel, objects.top_packet_log_panel}) {
        lv_obj_set_x(panel, left);
        lv_obj_set_width(panel, lv_pct(expanded ? 100 : 80));
    }
}

/**
 * @brief show the panel of a main menu button while the focus stays in the button menu
 */
void TFTView_320x240::previewMainButton(lv_obj_t *button)
{
    if (activeSettings != eNone || button == activeButton)
        return;

    // the default group is the button menu here; panel widgets created on the way belong to the panel group
    GroupGuard group_guard(defaultPanelGroup);
    previewingMainButton = true;
    if (button == objects.home_button) {
        showActivePanel(button, objects.home_panel, objects.top_panel);
    } else if (button == objects.nodes_button) {
        showActivePanel(button, objects.nodes_panel, objects.top_nodes_panel);
    } else if (button == objects.groups_button) {
        showActivePanel(button, objects.groups_panel, objects.top_groups_panel);
    } else if (button == objects.messages_button) {
        if (messagesRestored)
            showActivePanel(button, objects.chats_panel, objects.top_chats_panel);
    } else if (button == objects.map_button) {
        showActivePanel(button, objects.map_panel, objects.top_map_panel);
        loadMap();
    } else if (button == objects.settings_button) {
        if (!db.uiConfig.settings_lock)
            showActivePanel(button, objects.controller_panel, objects.top_settings_panel);
    }
    previewingMainButton = false;
}

void TFTView_320x240::ui_event_MainButtonFocused(lv_event_t *e)
{
    lv_obj_t *button = lv_event_get_current_target_obj(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_KEYPAD || lv_obj_get_group(button) != groups.mainButtons)
        return;
    // only when stepping through the button menu, not when focus returns to it
    const uint32_t key = lv_indev_get_key(indev);
    if (key == LV_KEY_NEXT || key == LV_KEY_PREV)
        THIS->previewMainButton(button);
}

void TFTView_320x240::enterProgrammingMode(void)
{
    if (state == eEnterProgrammingMode && !db.config.bluetooth.enabled) {
        ILOG_INFO("rebooting into programming mode");
        lv_label_set_text(objects.meshtastic_url, _("Rebooting ..."));

        if (ownNode) {
            meshtastic_Config_NetworkConfig &network = THIS->db.config.network;
            if (network.wifi_enabled) {
                network.wifi_enabled = false;
                THIS->controller->sendConfig(meshtastic_Config_NetworkConfig{network});
            }
            meshtastic_Config_BluetoothConfig &bluetooth = THIS->db.config.bluetooth;
            bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_FIXED_PIN;
            bluetooth.fixed_pin = random(100000, 999999);
            bluetooth.enabled = true;
            THIS->controller->sendConfig(meshtastic_Config_BluetoothConfig{bluetooth}, ownNode);
            state = MeshtasticView::eWaitingForReboot;
        }
    } else {
        state = MeshtasticView::eProgrammingMode;
        lv_label_set_text(objects.meshtastic_url, _(">> Programming mode <<"));
        lv_label_set_text_fmt(objects.firmware_label, "%06d", db.config.bluetooth.fixed_pin);
        lv_obj_set_style_text_font(objects.firmware_label, &ui_font_montserrat_20,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_group_remove_obj(objects.boot_logo_button);
        lv_obj_add_flag(objects.boot_logo, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.boot_logo_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(objects.boot_logo_button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
        lv_obj_remove_flag(objects.bluetooth_button, LV_OBJ_FLAG_HIDDEN);
        lv_group_add_obj(lv_group_get_default(), objects.bluetooth_button);
        lv_group_focus_obj(objects.bluetooth_button);
        lv_obj_add_event_cb(objects.bluetooth_button, ui_event_BluetoothButton, LV_EVENT_LONG_PRESSED, NULL);
        ILOG_INFO("### MUI programming mode entered (nodeId=!%08x) ###", ownNode);
    }
}

/**
 * @brief fix quirks in the generated ui
 *
 */
void TFTView_320x240::apply_hotfix(void)
{
    // lv_imagebutton widgets are not group-default in LVGL, so add map controls explicitly.
    if (lv_group_t *group = lv_group_get_default()) {
        lv_group_add_obj(group, objects.nav_button);
        lv_group_add_obj(group, objects.arrow_up_button);
        lv_group_add_obj(group, objects.arrow_left_button);
        lv_group_add_obj(group, objects.arrow_right_button);
        lv_group_add_obj(group, objects.arrow_down_button);
        lv_group_add_obj(group, objects.gps_lock_button);
        lv_group_add_obj(group, objects.zoom_in_button);
        lv_group_add_obj(group, objects.zoom_out_button);
    }

    if (!displaydriver->hasTouch()) {
        // for keyboard control
        // lv_indev_t *keyboard = inputdriver->getKeyboard();
        // if (keyboard && groups.mainButtons) {
        //  main menu button are moved into own group
        lv_group_remove_obj(objects.home_button);
        lv_group_remove_obj(objects.nodes_button);
        lv_group_remove_obj(objects.groups_button);
        lv_group_remove_obj(objects.messages_button);
        lv_group_remove_obj(objects.map_button);
        lv_group_remove_obj(objects.settings_button);

        lv_group_add_obj(groups.mainButtons, objects.home_button);
        lv_group_add_obj(groups.mainButtons, objects.nodes_button);
        lv_group_add_obj(groups.mainButtons, objects.groups_button);
        lv_group_add_obj(groups.mainButtons, objects.messages_button);
        lv_group_add_obj(groups.mainButtons, objects.map_button);
        lv_group_add_obj(groups.mainButtons, objects.settings_button);

        if (defaultPanelGroup) {
            // These live on non-active screens and should never be reached by keyboard NEXT/PREV traversal.
            lv_group_remove_obj(objects.bluetooth_button);
            lv_group_remove_obj(objects.boot_logo_button);
            lv_group_remove_obj(objects.blank_screen_button);
            lv_group_remove_obj(objects.screen_lock_button_matrix);
#if defined(LVGL_DEBUG_FOCUS)
            lv_group_set_focus_cb(defaultPanelGroup, TFTView_Debug::ui_group_focus_debug_cb);
#endif
        }
    } else {
        // bubbling is only needed for key navigation; gesture-related bubbles are re-added below
        auto clearEventBubble = [](lv_obj_t *obj, void *) -> lv_obj_tree_walk_res_t {
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
            return LV_OBJ_TREE_WALK_NEXT;
        };
        lv_obj_t *screens[] = {objects.main_screen, objects.boot_screen, objects.blank_screen, objects.lock_screen,
                               objects.calibration_screen};
        for (lv_obj_t *screen : screens) {
            if (screen)
                lv_obj_tree_walk(screen, clearEventBubble, NULL);
        }
    }

    for (lv_indev_t *indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER)
            lv_indev_add_event_cb(indev, clearFocusKeyOnPointerPress, LV_EVENT_PRESSED, defaultPanelGroup);
        else if (lv_indev_get_type(indev) == LV_INDEV_TYPE_KEYPAD)
            KeypadReleaseGuard::attach(indev);
    }

    // Keep click/touch behavior, but prevent these controls from becoming focus targets.
    lv_obj_clear_flag(objects.bluetooth_button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_clear_flag(objects.boot_logo_button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_clear_flag(objects.blank_screen_button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_clear_flag(objects.screen_lock_button_matrix, LV_OBJ_FLAG_CLICK_FOCUSABLE);

    // Keep screen-specific controls focusable only on their own screen.
    lv_obj_add_event_cb(objects.main_screen, ui_event_screen_focus_policy, LV_EVENT_SCREEN_LOAD_START, NULL);
    lv_obj_add_event_cb(objects.blank_screen, ui_event_screen_focus_policy, LV_EVENT_SCREEN_LOAD_START, NULL);
    lv_obj_add_event_cb(objects.lock_screen, ui_event_screen_focus_policy, LV_EVENT_SCREEN_LOAD_START, NULL);
    lv_obj_add_event_cb(objects.calibration_screen, ui_event_screen_focus_policy, LV_EVENT_SCREEN_LOAD_START, NULL);

    // setInputGroup(groups.mainButtons);
    // }

    // adapt screens to custom display resolution
    uint32_t h = lv_display_get_horizontal_resolution(displaydriver->getDisplay());
    uint32_t v = lv_display_get_vertical_resolution(displaydriver->getDisplay());

    // resize buttons on larger display (assuming 480x480)
    if (h > 320 && v > 320) {
        lv_obj_t *button[] = {objects.home_button,     objects.nodes_button, objects.groups_button,
                              objects.messages_button, objects.map_button,   objects.settings_button};
        for (int i = 0; i < 6; i++) {
            lv_obj_set_size(button[i], 72, 72);
        }
    }

    // On wide displays the button bar stops growing at its max width while the generated panels still start at 12%,
    // leaving a black stripe in between. Move every 12%-anchored panel onto the bar and grow it back to its right edge.
    if (h > 480) {
        int32_t generatedX = (int32_t)(h * 12) / 100;
        int32_t barWidth = LV_CLAMP(lv_obj_get_style_min_width(objects.button_panel, LV_PART_MAIN), generatedX,
                                    lv_obj_get_style_max_width(objects.button_panel, LV_PART_MAIN));
        uint32_t childCount = lv_obj_get_child_count(objects.main_screen);
        for (uint32_t i = 0; i < childCount; i++) {
            lv_obj_t *panel = lv_obj_get_child(objects.main_screen, i);
            int32_t x = lv_obj_get_style_x(panel, LV_PART_MAIN);
            if (!LV_COORD_IS_PCT(x) || LV_COORD_GET_PCT(x) != 12)
                continue;
            int32_t w = lv_obj_get_style_width(panel, LV_PART_MAIN);
            if (LV_COORD_IS_PCT(w))
                w = (int32_t)(h * LV_COORD_GET_PCT(w)) / 100;
            lv_obj_set_x(panel, barWidth);
            lv_obj_set_width(panel, generatedX + w - barWidth);
        }
    }

    // fix size for 480 pixel height displays
    if (v >= 480) {
        // keyboard size limit
        lv_obj_set_size(objects.keyboard, LV_PCT(100), LV_PCT(45));

        // resize channel buttons
        buttonSize = 40;
        lv_obj_set_height(objects.channel_button0, buttonSize);
        lv_obj_set_height(objects.channel_button1, buttonSize);
        lv_obj_set_height(objects.channel_button2, buttonSize);
        lv_obj_set_height(objects.channel_button3, buttonSize);
        lv_obj_set_height(objects.channel_button4, buttonSize);
        lv_obj_set_height(objects.channel_button5, buttonSize);
        lv_obj_set_height(objects.channel_button6, buttonSize);
        lv_obj_set_height(objects.channel_button7, buttonSize);

        lv_obj_set_height(objects.chats_button, buttonSize);
    } else {
        // chat button size
        buttonSize = 36;
    }
    if (h > 400) {
        lv_obj_set_style_text_font(objects.home_qr_label, &ui_font_montserrat_16,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }

    lv_obj_move_foreground(objects.keyboard);
#if LV_USE_GESTURE_RECOGNITION
    // let map gestures started on a node image reach ui_screen_event_cb on the main screen
    lv_obj_add_flag(objects.map_panel, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(objects.raw_map_panel, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(objects.home_location_image, LV_OBJ_FLAG_EVENT_BUBBLE);
#endif
    lv_obj_add_flag(objects.detector_radar_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(objects.detected_node_button, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(objects.detector_start_label, _("Start"));
    lv_obj_clear_flag(objects.detector_start_button_panel, LV_OBJ_FLAG_HIDDEN);

    lv_textarea_set_placeholder_text(objects.message_input_area, _("Enter Text ..."));
#ifdef ELECROW_ThinkNode_M9
    lv_obj_add_flag(objects.keyboard_button_0, LV_OBJ_FLAG_HIDDEN);
    lv_group_remove_obj(objects.keyboard_button_0);
    lv_obj_set_height(objects.messages_container, LV_PCT(82));
#endif
    // Reserve a non-overlapping footer slot for the visible controls.
#ifdef ELECROW_ThinkNode_M9
    lv_obj_set_width(objects.message_input_area, LV_PCT(80));
#else
    lv_obj_set_width(objects.message_input_area, LV_PCT(74));
#endif
    lv_obj_set_style_pad_left(objects.message_input_area, 8, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(objects.message_input_area, 6, LV_PART_MAIN | LV_STATE_DEFAULT);

    messageSendButton = lv_button_create(objects.messages_panel);
#ifdef ELECROW_ThinkNode_M9
    lv_obj_set_pos(messageSendButton, -5, -2);
#else
    lv_obj_set_pos(messageSendButton, -30, -2);
#endif
    lv_obj_set_size(messageSendButton, 36, 24);
    lv_obj_set_align(messageSendButton, LV_ALIGN_BOTTOM_RIGHT);
    lv_obj_clear_flag(messageSendButton,
                      static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_style_pad_all(messageSendButton, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_width(messageSendButton, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_radius(messageSendButton, 8, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_outline_color(messageSendButton, colorMesh, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_opa(messageSendButton, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(messageSendButton, 2, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_t *sendLabel = lv_label_create(messageSendButton);
    lv_label_set_text(sendLabel, _("Send"));
    lv_obj_set_style_text_font(sendLabel, &ui_font_montserrat_12, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_center(sendLabel);
    lv_obj_add_event_cb(messageSendButton, ui_event_message_send, LV_EVENT_CLICKED, this);

    lv_textarea_set_placeholder_text(objects.nodes_filter_name_area, _("!Enter Filter ..."));
    lv_textarea_set_placeholder_text(objects.nodes_hl_name_area, _("Enter Filter ..."));

    auto applyStyle = [](lv_obj_t *tab_buttons) {
        for (int i = 0; i < lv_obj_get_child_count(tab_buttons); i++) {
            if (tab_buttons->spec_attr->children[i]->class_p == &lv_button_class) {
                lv_obj_add_style(tab_buttons->spec_attr->children[i], &style_btn_default, LV_STATE_DEFAULT);
                lv_obj_add_style(tab_buttons->spec_attr->children[i], &style_btn_active, LV_STATE_CHECKED);
                lv_obj_add_style(tab_buttons->spec_attr->children[i], &style_btn_pressed, LV_STATE_PRESSED);
            }
        }
    };

    lv_obj_t *tab_buttons = lv_tabview_get_tab_bar(objects.node_options_tab_view);
    applyStyle(tab_buttons);
    tab_buttons = lv_tabview_get_tab_bar(objects.controller_tab_view);
    applyStyle(tab_buttons);
#ifdef ELECROW_ThinkNode_M9
    lv_tabview_set_tab_bar_size(objects.controller_tab_view, 32);
    lv_obj_set_style_pad_all(tab_buttons, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_column(tab_buttons, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(objects.tab_page_basic_settings, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(objects.tab_page_tools, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(objects.tab_page_basic_settings, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(objects.tab_page_tools, 6, LV_PART_MAIN);
#endif
    tab_buttons = lv_tabview_get_tab_bar(ui_SettingsTabView);
    applyStyle(tab_buttons);

    // Add GPS as a first-class settings row while preserving the existing
    // Meshtastic position-config update and reboot behavior.
    {
        GroupGuard group_guard(defaultPanelGroup);
        gpsSettingsButton = lv_btn_create(objects.tab_page_basic_settings);
        lv_obj_set_size(gpsSettingsButton, LV_PCT(95), 30);
        lv_obj_add_flag(gpsSettingsButton, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_remove_flag(gpsSettingsButton, LV_OBJ_FLAG_SCROLL_WITH_ARROW);
        add_style_settings_button_style(gpsSettingsButton);
        lv_obj_set_style_align(gpsSettingsButton, LV_ALIGN_TOP_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_shadow_width(gpsSettingsButton, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_add_event_cb(gpsSettingsButton, ui_event_gps_settings, LV_EVENT_CLICKED, this);
        gpsSettingsLabel = lv_label_create(gpsSettingsButton);
        lv_obj_set_width(gpsSettingsLabel, LV_PCT(100));
        lv_obj_set_height(gpsSettingsLabel, LV_SIZE_CONTENT);
        lv_label_set_long_mode(gpsSettingsLabel, LV_LABEL_LONG_DOT);
        lv_obj_set_style_align(gpsSettingsLabel, LV_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_text_align(gpsSettingsLabel, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
        refreshGpsSettingsLabel();
    }
    int32_t timeoutIndex = -1;
    for (uint32_t i = 0; i < lv_obj_get_child_count(objects.tab_page_basic_settings); ++i) {
        if (lv_obj_get_child(objects.tab_page_basic_settings, i) == objects.basic_settings_timeout_button) {
            timeoutIndex = static_cast<int32_t>(i);
            break;
        }
    }
    if (timeoutIndex >= 0)
        lv_obj_move_to_index(gpsSettingsButton, timeoutIndex);

    // Give the standard settings controls the same compact card/focus treatment
    // as the MeshFlow channel and conversation lists, without changing their
    // existing MUI event handlers or theme-provided colors.
    const std::array<lv_obj_t *, 20> settingsRows = {
        objects.basic_settings_user_button,          objects.basic_settings_region_button,
        objects.basic_settings_modem_preset_button,  objects.basic_settings_channel_button,
        objects.basic_settings_role_button,          objects.basic_settings_wifi_button,
        objects.basic_settings_timeout_button,       objects.basic_settings_screen_lock_button,
        objects.basic_settings_brightness_button,    objects.basic_settings_theme_button,
        objects.basic_settings_calibration_button,   objects.basic_settings_input_button,
        objects.basic_settings_alert_button,         objects.basic_settings_language_button,
        objects.basic_settings_timezone_button,      objects.basic_settings_reset_button,
        objects.basic_settings_backup_restore_button, objects.basic_settings_reboot_button,
        objects.basic_settings_about_button,         gpsSettingsButton};
    for (lv_obj_t *row : settingsRows) {
        if (!row)
            continue;
#ifdef ELECROW_ThinkNode_M9
        if (lv_obj_get_group(row) != defaultPanelGroup)
            lv_group_add_obj(defaultPanelGroup, row);
#endif
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
        lv_obj_add_event_cb(row, scrollFocusImmediately, LV_EVENT_FOCUSED, nullptr);
        lv_obj_set_style_radius(row, 8,
                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(row, colorMesh,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_FOCUS_KEY);
        lv_obj_set_style_border_width(row, 2,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_FOCUS_KEY);
    }

#ifdef ELECROW_ThinkNode_M9
    {
        GroupGuard group_guard(defaultPanelGroup);
        auto *button = lv_button_create(objects.tab_page_basic_settings);
        lv_obj_set_size(button, LV_PCT(95), 30);
        lv_obj_add_flag(button, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_remove_flag(button, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLL_ON_FOCUS | LV_OBJ_FLAG_SCROLL_WITH_ARROW));
        add_style_settings_button_style(button);
        lv_obj_set_style_align(button, LV_ALIGN_TOP_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_add_event_cb(button, scrollFocusImmediately, LV_EVENT_FOCUSED, nullptr);
        wifiPowerSettingsLabel = lv_label_create(button);
        lv_obj_set_width(wifiPowerSettingsLabel, LV_PCT(100));
        lv_obj_set_height(wifiPowerSettingsLabel, LV_SIZE_CONTENT);
        lv_obj_set_style_align(wifiPowerSettingsLabel, LV_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_long_mode(wifiPowerSettingsLabel, LV_LABEL_LONG_DOT);
        lv_label_set_text_fmt(wifiPowerSettingsLabel, _("WiFi power: %s"),
                              db.config.has_network ? (db.config.network.wifi_enabled ? _("On") : _("Off")) : _("..."));
        lv_obj_add_event_cb(button, [](lv_event_t *event) {
            auto *view = static_cast<TFTView_320x240 *>(lv_event_get_user_data(event));
            if (!view || !view->db.config.has_network || view->activeSettings != eNone)
                return;
            auto network = view->db.config.network;
            network.wifi_enabled = !network.wifi_enabled;
            if (view->controller->sendConfig(std::move(network), view->ownNode))
                view->notifyReboot(true);
        }, LV_EVENT_CLICKED, this);
        lv_obj_move_to_index(button, lv_obj_get_index(objects.basic_settings_wifi_button) + 1);
    }
    {
        GroupGuard group_guard(defaultPanelGroup);
        auto *button = lv_button_create(objects.tab_page_basic_settings);
        lv_obj_set_size(button, LV_PCT(95), 30);
        lv_obj_add_flag(button, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_remove_flag(button, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLL_ON_FOCUS | LV_OBJ_FLAG_SCROLL_WITH_ARROW));
        add_style_settings_button_style(button);
        lv_obj_set_style_align(button, LV_ALIGN_TOP_MID, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_shadow_width(button, 0, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_add_event_cb(button, scrollFocusImmediately, LV_EVENT_FOCUSED, nullptr);
        auto *label = lv_label_create(button);
        lv_obj_set_width(label, LV_PCT(100));
        lv_obj_set_height(label, LV_SIZE_CONTENT);
        lv_obj_set_style_align(label, LV_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        const char *names[] = {_("Off"), _("Low"), _("Medium"), _("High")};
        lv_label_set_text_fmt(label, _("Ringtone volume: %s"), names[meshflow_m9_ringtone_volume()]);
        lv_obj_add_event_cb(button, [](lv_event_t *event) {
            auto *target = lv_event_get_target_obj(event);
            const uint8_t next = (meshflow_m9_ringtone_volume() + 1) % 4;
            if (meshflow_m9_set_ringtone_volume(next)) {
                const char *names[] = {_("Off"), _("Low"), _("Medium"), _("High")};
                lv_label_set_text_fmt(lv_obj_get_child(target, 0), _("Ringtone volume: %s"), names[next]);
            }
        }, LV_EVENT_CLICKED, nullptr);
        lv_obj_move_to_index(button, lv_obj_get_index(objects.basic_settings_alert_button) + 1);

    }
#endif

    alignGroupWithChildOrder(defaultPanelGroup, objects.tab_page_basic_settings);

    lv_obj_add_event_cb(objects.tab_page_highlight, ui_event_tab_page, LV_EVENT_KEY, NULL);
#ifdef ELECROW_ThinkNode_M9
    lv_obj_add_event_cb(objects.tab_page_basic_settings, ui_event_tab_page,
                        static_cast<lv_event_code_t>(LV_EVENT_KEY | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_add_event_cb(objects.tab_page_tools, ui_event_tab_page,
                        static_cast<lv_event_code_t>(LV_EVENT_KEY | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_set_scroll_dir(objects.tab_page_basic_settings, LV_DIR_VER);
    lv_obj_set_scroll_dir(objects.tab_page_tools, LV_DIR_VER);
#endif
    // Favorite filtering is a local view preference; the Meshtastic node filter
    // protobuf has no corresponding field.
    lv_obj_t *favoriteRow = lv_obj_create(objects.tab_page_filter);
    lv_obj_set_size(favoriteRow, LV_PCT(98), 30);
    lv_obj_set_style_pad_all(favoriteRow, 2, LV_PART_MAIN);
    lv_obj_set_style_border_width(favoriteRow, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(favoriteRow, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_flex_flow(favoriteRow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(favoriteRow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(favoriteRow, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_t *favoriteLabel = lv_label_create(favoriteRow);
    lv_label_set_text(favoriteLabel, _("Favorites only"));
    lv_obj_set_flex_grow(favoriteLabel, 1);
    nodesFilterFavoritesSwitch = lv_switch_create(favoriteRow);
    lv_obj_set_size(nodesFilterFavoritesSwitch, 44, 22);
    lv_obj_add_flag(nodesFilterFavoritesSwitch, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(nodesFilterFavoritesSwitch, [](lv_event_t *event) {
        if (lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED) {
            THIS->updateNodesFiltered(true);
            THIS->updateNodesStatus();
        }
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    DropdownKeyNavigation::attach(objects.main_screen);
    // add key navigation for about panel
    lv_group_add_obj(defaultPanelGroup, objects.settings_about_panel);
    lv_group_add_obj(defaultPanelGroup, objects.tools_statistics_panel);
    lv_group_add_obj(defaultPanelGroup, objects.tools_packet_log_panel);
    lv_obj_add_event_cb(objects.settings_about_panel, ui_event_scroll_panel, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(objects.tools_statistics_panel, ui_event_scroll_panel, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(objects.tools_packet_log_panel, ui_event_scroll_panel, LV_EVENT_KEY, NULL);

    // add event callback to to apply custom drawing for statistics table
    lv_obj_add_event_cb(objects.statistics_table, ui_event_statistics_table, LV_EVENT_DRAW_TASK_ADDED, NULL);
    lv_obj_add_flag(objects.statistics_table, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);

    // statistics table item size
    int32_t width = 36;
    int32_t rows = 12;
    if (h > 320) {
        width = (h - 48 - 57) / 6;
    }
    if (v > 240) {
        rows = (v - 32) / 18;
    }
    statisticTableRows = rows;
    lv_table_set_row_count(objects.statistics_table, statisticTableRows);
    lv_table_set_column_count(objects.statistics_table, 7);
    lv_table_set_column_width(objects.statistics_table, 0, 57);
    lv_table_set_column_width(objects.statistics_table, 1, width);
    lv_table_set_column_width(objects.statistics_table, 2, width);
    lv_table_set_column_width(objects.statistics_table, 3, width);
    lv_table_set_column_width(objects.statistics_table, 4, width);
    lv_table_set_column_width(objects.statistics_table, 5, width);
    lv_table_set_column_width(objects.statistics_table, 6, width);
    // fill table heading
    lv_table_set_cell_value(objects.statistics_table, 0, 0, _("Name"));
    lv_table_set_cell_value(objects.statistics_table, 0, 1, "Tel");
    lv_table_set_cell_value(objects.statistics_table, 0, 2, "Pos");
    lv_table_set_cell_value(objects.statistics_table, 0, 3, "Inf");
    lv_table_set_cell_value(objects.statistics_table, 0, 4, "Trc");
    lv_table_set_cell_value(objects.statistics_table, 0, 5, "Nbr");
    lv_table_set_cell_value(objects.statistics_table, 0, 6, "All");

    // remove signal scanner sliders from focus group
    lv_group_remove_obj(objects.rssi_slider);
    lv_group_remove_obj(objects.snr_slider);

    // transform checkbox into radio button
    static lv_style_t style_radio;
    lv_style_init(&style_radio);
    lv_style_set_radius(&style_radio, LV_RADIUS_CIRCLE);

    lv_obj_add_style(objects.settings_backup_checkbox, &style_radio, LV_PART_INDICATOR);
    lv_obj_add_style(objects.settings_restore_checkbox, &style_radio, LV_PART_INDICATOR);

    lv_obj_remove_flag(objects.snr_slider, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(objects.rssi_slider, LV_OBJ_FLAG_CLICKABLE);

    // set about text
    auto createLabel = [](lv_obj_t *parent, const char *label) {
        lv_obj_t *obj = lv_label_create(parent);
        lv_obj_set_pos(obj, 0, 0);
        lv_obj_set_size(obj, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_remove_flag(obj,
                           lv_obj_flag_t(LV_OBJ_FLAG_CHECKABLE | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_PRESS_LOCK |
                                         LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_CHAIN_HOR | LV_OBJ_FLAG_SCROLL_ELASTIC |
                                         LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_WITH_ARROW | LV_OBJ_FLAG_SNAPPABLE));
        lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_label_set_text(obj, label);
    };

    char fw[128];
    snprintf(fw, sizeof(fw), ABOUT_FIRMWARE_TEXT, firmware_version);
    createLabel(objects.settings_about_panel, fw);
    createLabel(objects.settings_about_panel, ABOUT_FRAMEWORK_TEXT);
    createLabel(objects.settings_about_panel, ABOUT_ICONS_TEXT);
    createLabel(objects.settings_about_panel, ABOUT_MAP_TEXT);
    createLabel(objects.settings_about_panel, ABOUT_PNGDEC_TEXT);
    createLabel(objects.settings_about_panel, ABOUT_PMTILES_TEXT);
    createLabel(objects.settings_about_panel, ABOUT_LIBDEFLATE_TEXT);
}

void TFTView_320x240::updateTheme(void)
{
    const bool batteryAlert = lv_color_eq(lv_obj_get_style_text_color(objects.battery_percentage_label, LV_PART_MAIN),
                                          lv_color_hex(0xf72b2b));
    Themes::initStyles();
    Themes::recolorTopLabel(objects.battery_percentage_label, batteryAlert);
#ifdef ELECROW_ThinkNode_M9
    if (chatModeIndicator) Themes::recolorTopLabel(chatModeIndicator, false);
#endif
    // Bubble colors are applied when each message is created. Invalidate the
    // small rendered-thread cache so cached conversations rebuild with the
    // selected palette when the user opens them again.
    chatRenderSnapshots.clear();
    const bool darkTheme = Themes::get() == Themes::eDark;
    const lv_color_t launcherBg = darkTheme ? lv_color_hex(0x09120d) : lv_color_hex(0xffffff);
    const lv_color_t launcherCard = darkTheme ? lv_color_hex(0x14251b) : lv_color_hex(0xffffff);
    const lv_color_t launcherText = darkTheme ? lv_color_hex(0xe7f3ea) : lv_color_hex(0x101820);
    const lv_color_t launcherMuted = darkTheme ? lv_color_hex(0xaafbff) : lv_color_hex(0x334155);
    const lv_color_t launcherFocus = darkTheme ? lv_color_hex(0x234633) : lv_color_hex(0x000000);
    const lv_color_t appSurface = darkTheme ? lv_color_hex(0x111915) : lv_color_hex(0xffffff);
    const lv_color_t appHeader = darkTheme ? lv_color_hex(0x1c3023) : lv_color_hex(0xffffff);
    const lv_color_t appBorder = darkTheme ? lv_color_hex(0x315b3e) : lv_color_hex(0x003b70);
    for (lv_obj_t *panel : {objects.chats_panel, objects.messages_panel, objects.nodes_panel, objects.groups_panel}) {
        if (panel) {
            lv_obj_set_style_bg_color(panel, appSurface, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_border_color(panel, appBorder, LV_PART_MAIN | LV_STATE_DEFAULT);
        }
    }
    for (lv_obj_t *header : {objects.top_chats_panel, objects.top_messages_panel, objects.top_group_chat_panel,
                             objects.top_nodes_panel, objects.top_groups_panel}) {
        if (header) {
            lv_obj_set_style_bg_color(header, appHeader, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_border_color(header, appBorder, LV_PART_MAIN | LV_STATE_DEFAULT);
        }
    }
    if (launcherPanel) {
        lv_obj_set_style_bg_color(launcherPanel, launcherBg, LV_PART_MAIN);
        lv_obj_t *header = lv_obj_get_child(launcherPanel, 0);
        if (header && lv_obj_get_child_count(header) >= 2) {
            lv_obj_set_style_text_color(lv_obj_get_child(header, 0),
                                        darkTheme ? lv_color_hex(0x67ea94) : lv_color_hex(0x003b70), LV_PART_MAIN);
            lv_obj_set_style_text_color(lv_obj_get_child(header, 1), launcherMuted, LV_PART_MAIN);
        }
        for (lv_obj_t *tile : launcherTiles) {
            if (!tile)
                continue;
            lv_obj_set_style_bg_color(tile, launcherCard, LV_PART_MAIN | LV_STATE_DEFAULT);
            lv_obj_set_style_bg_color(tile, launcherFocus, LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_set_style_text_color(tile, launcherText, LV_PART_MAIN | LV_STATE_DEFAULT);
            for (uint32_t i = 0; i < lv_obj_get_child_count(tile); ++i) {
                lv_obj_t *child = lv_obj_get_child(tile, i);
                if (child && child->class_p == &lv_label_class)
                    lv_obj_set_style_text_color(child, launcherText, LV_PART_MAIN);
                else if (child && lv_obj_check_type(child, &lv_image_class)) {
                    lv_obj_set_style_image_recolor(child, darkTheme ? lv_color_white() : lv_color_black(), LV_PART_MAIN);
                    lv_obj_set_style_image_recolor_opa(child, LV_OPA_COVER, LV_PART_MAIN);
                }
            }
        }
        for (lv_obj_t *statusCard : {dashboardNodesCard, dashboardMessagesCard}) {
            if (statusCard) {
                lv_obj_set_style_bg_color(statusCard, launcherCard, LV_PART_MAIN | LV_STATE_DEFAULT);
                lv_obj_set_style_bg_color(statusCard, launcherFocus, LV_PART_MAIN | LV_STATE_FOCUSED);
                lv_obj_set_style_text_color(statusCard, launcherText, LV_PART_MAIN | LV_STATE_DEFAULT);
            }
        }
        for (lv_obj_t *label : {dashboardNodesLabel, dashboardMessagesLabel}) {
            if (label)
                lv_obj_set_style_text_color(label, launcherText, LV_PART_MAIN);
        }
        for (lv_obj_t *label : {dashboardTimeLabel, dashboardRadioLabel, dashboardDeviceLabel}) {
            if (label)
                lv_obj_set_style_text_color(label, launcherMuted, LV_PART_MAIN);
        }
    }
    const lv_color_t composerBackground = darkTheme ? lv_color_hex(0x111915) : lv_color_hex(0xffffff);
    const lv_color_t composerForeground = darkTheme ? lv_color_hex(0xe7f3ea) : lv_color_hex(0x101820);
    const lv_color_t composerMuted = darkTheme ? lv_color_hex(0x8b9a90) : lv_color_hex(0x334155);
    const lv_color_t composerBorder = darkTheme ? lv_color_hex(0x315b3e) : lv_color_hex(0x003b70);
    lv_obj_set_style_bg_color(objects.message_input_area, composerBackground, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(objects.message_input_area, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_text_color(objects.message_input_area, composerForeground, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_text_color(objects.message_input_area, composerMuted, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_border_color(objects.message_input_area, composerBorder, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(objects.message_input_area, 1, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(objects.message_input_area, darkTheme ? colorMesh : lv_color_hex(0x003b70),
                                  LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_set_style_border_width(objects.message_input_area, 2, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_set_style_radius(objects.message_input_area, 8, LV_PART_MAIN | LV_STATE_DEFAULT);
    if (messageSendButton) {
        lv_obj_set_style_bg_color(messageSendButton, darkTheme ? lv_color_hex(0x205b37) : lv_color_white(),
                                  LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_bg_opa(messageSendButton, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(messageSendButton, darkTheme ? colorMesh : lv_color_hex(0x003b70),
                                      LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_width(messageSendButton, 1, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(messageSendButton, darkTheme ? lv_color_white() : lv_color_hex(0x101820), LV_PART_MAIN | LV_STATE_DEFAULT);
    }
    lv_obj_set_style_bg_color(objects.keyboard_button_0, darkTheme ? lv_color_hex(0x183a28) : lv_color_hex(0xffffff),
                              LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_image_recolor(objects.keyboard_button_0,
                                      darkTheme ? lv_color_hex(0xaafbff) : lv_color_hex(0x003b70),
                                      LV_PART_MAIN | LV_STATE_DEFAULT);
    const lv_color_t conversationTitle = darkTheme ? lv_color_hex(0xe7f3ea) : lv_color_hex(0x101820);
    const lv_color_t conversationSecondary = darkTheme ? lv_color_hex(0x93a99a) : lv_color_hex(0x334155);
    for (const auto &conversation : chats) {
        lv_obj_t *title = lv_obj_get_child(conversation.second, 0);
        if (title)
            lv_obj_set_style_text_color(title, conversationTitle,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }
    for (const auto &preview : chatPreviewLabels) {
        if (preview.second)
            lv_obj_set_style_text_color(preview.second, conversationSecondary,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }
    for (const auto &time : chatTimeLabels) {
        if (time.second)
            lv_obj_set_style_text_color(time.second, conversationSecondary,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }
    Themes::recolorButton(objects.home_lora_button, db.config.lora.tx_enabled);
    Themes::recolorButton(objects.home_bell_button, db.uiConfig.banner_enabled || db.uiConfig.alert_enabled);
    Themes::recolorButton(objects.home_location_button,
                          db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED);
    Themes::recolorButton(objects.home_wlan_button, db.config.network.wifi_enabled);
    Themes::recolorButton(objects.home_mqtt_button, db.module_config.mqtt.enabled);
    Themes::recolorButton(objects.home_sd_card_button, cardDetected);
    Themes::recolorButton(objects.home_memory_button, (bool)objects.home_memory_button->user_data);
    Themes::recolorText(objects.home_lora_label, db.config.lora.tx_enabled);
    Themes::recolorText(objects.home_bell_label, db.uiConfig.banner_enabled || db.uiConfig.alert_enabled);
    Themes::recolorText(objects.home_location_label,
                        db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED);
    Themes::recolorText(objects.home_wlan_label, db.config.network.wifi_enabled);
    Themes::recolorText(objects.home_transfer_label, false);
    Themes::recolorText(objects.home_mqtt_label, db.module_config.mqtt.enabled);
    Themes::recolorText(objects.home_sd_card_label, cardDetected);
    Themes::recolorText(objects.home_memory_label, (bool)objects.home_memory_button->user_data);

    lv_opa_t opa = (Themes::get() == Themes::eDark) ? 0 : 255;
    lv_obj_set_style_bg_img_recolor_opa(objects.home_button, opa,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_img_recolor_opa(objects.nodes_button, opa,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_img_recolor_opa(objects.groups_button, opa,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_img_recolor_opa(objects.messages_button, opa,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_img_recolor_opa(objects.map_button, opa,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_img_recolor_opa(objects.settings_button, opa,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

    for (int i = 0; i < c_max_channels; i++) {
        if (db.channel[i].role != meshtastic_Channel_Role_DISABLED)
            updateGroupChannel(i);
    }
#ifdef ELECROW_ThinkNode_M9
    // Refresh after local styles and labels, including the initially focused control.
    lv_obj_tree_walk(objects.main_screen, M9FocusTheme::refresh, nullptr);
    lv_obj_set_width(objects.battery_percentage_label, activePanel == objects.messages_panel ? 65 :
                     (darkTheme ? LV_PCT(62) : LV_PCT(70)));
    lv_obj_set_style_bg_image_recolor(objects.battery_image, darkTheme ? lv_color_white() : lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_image_recolor_opa(objects.battery_image, LV_OPA_COVER, LV_PART_MAIN);
#endif
    lv_obj_report_style_change(nullptr);

    // Re-apply PRESSED-state override after every theme change. Themes::initStyles() resets
    // shared style objects, so the per-object local override must be refreshed here.
    // Without this, a gap touch on nodes_panel (between child buttons) resolves to the
    // panel itself and the PRESSED->DEFAULT style delta triggers lv_obj_refresh_style
    // with PROP_ANY, cascading LV_EVENT_STYLE_CHANGED to all ~200 child labels (~1900
    // mark-dirty calls per event) and causing visible scroll lag.
    if (objects.nodes_panel) {
        const lv_style_selector_t def = (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT;
        const lv_style_selector_t pressed = (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_PRESSED;
        lv_obj_set_style_bg_color(objects.nodes_panel, lv_obj_get_style_bg_color(objects.nodes_panel, def), pressed);
        lv_obj_set_style_bg_opa(objects.nodes_panel, lv_obj_get_style_bg_opa(objects.nodes_panel, def), pressed);
        lv_obj_set_style_border_color(objects.nodes_panel, lv_obj_get_style_border_color(objects.nodes_panel, def), pressed);
        lv_obj_set_style_border_opa(objects.nodes_panel, lv_obj_get_style_border_opa(objects.nodes_panel, def), pressed);
        lv_obj_set_style_border_width(objects.nodes_panel, lv_obj_get_style_border_width(objects.nodes_panel, def), pressed);
    }
}

void TFTView_320x240::ui_events_init(void)
{
    // just a test to implement callback via non-static lambda function
    auto ui_event_HomeButton = [](lv_event_t *e) {
        lv_event_code_t event_code = lv_event_get_code(e);
        if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
            TFTView_320x240 &view = *static_cast<TFTView_320x240 *>(e->user_data);
            view.ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);
            view.showLauncher();
        } else if (event_code == LV_EVENT_LONG_PRESSED) {
            if (THIS->MeshtasticView::getState() >= THIS->MeshtasticView::eConfigComplete) {
                // force re-sync with node
                THIS->controller->setConfigRequested(true);
                THIS->notifyResync(true);
            }
        }
    };

    // main button events
    lv_obj_add_event_cb(objects.home_button, ui_event_HomeButton, LV_EVENT_ALL, this); // uses lambda above
    lv_obj_add_event_cb(objects.nodes_button, this->ui_event_NodesButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.groups_button, this->ui_event_GroupsButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.messages_button, this->ui_event_MessagesButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.map_button, this->ui_event_MapButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_button, this->ui_event_SettingsButton, LV_EVENT_ALL, NULL);
    for (lv_obj_t *button : {objects.home_button, objects.nodes_button, objects.groups_button, objects.messages_button,
                             objects.map_button, objects.settings_button})
        lv_obj_add_event_cb(button, ui_event_MainButtonFocused, LV_EVENT_FOCUSED, NULL);

    lv_obj_add_event_cb(objects.button_panel, this->ui_event_ButtonPanel, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(objects.map_panel, this->ui_event_MapPanel, LV_EVENT_KEY, NULL);
#ifdef ELECROW_ThinkNode_M9
    // The map fills the M9 app canvas. Keep keyboard guidance visible without
    // covering the panning and zoom controls at the lower right.
    auto *mapHint = lv_label_create(objects.map_panel);
    lv_label_set_text(mapHint, "Arrows pan  |  Enter zoom  |  Esc back");
    lv_obj_set_pos(mapHint, 4, 4);
    lv_obj_set_style_text_font(mapHint, &ui_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mapHint, lv_color_white(), 0);
    lv_obj_set_style_bg_color(mapHint, lv_color_hex(0x14232F), 0);
    lv_obj_set_style_bg_opa(mapHint, LV_OPA_90, 0);
    lv_obj_set_style_pad_all(mapHint, 3, 0);
    lv_obj_set_style_radius(mapHint, 4, 0);
    lv_obj_remove_flag(mapHint, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(objects.navigation_panel, lv_color_hex(0x14232F), 0);
    lv_obj_set_style_bg_opa(objects.navigation_panel, LV_OPA_80, 0);
    lv_obj_set_style_border_color(objects.navigation_panel, lv_color_hex(0x539BC4), 0);
    lv_obj_set_style_border_width(objects.navigation_panel, 1, 0);
#endif

    // Global screen key handler for ESC key navigation
    lv_obj_add_event_cb(objects.main_screen, this->ui_event_ScreenKey, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(objects.boot_screen, this->ui_event_ScreenKey, LV_EVENT_KEY, NULL);

    // home buttons
    lv_obj_add_event_cb(objects.home_mail_button, this->ui_event_EnvelopeButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.home_nodes_button, this->ui_event_OnlineNodesButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.home_time_button, this->ui_event_TimeButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.home_lora_button, this->ui_event_LoRaButton, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(objects.home_bell_button, this->ui_event_BellButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.home_location_button, this->ui_event_LocationButton, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(objects.home_wlan_button, this->ui_event_WLANButton, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(objects.home_mqtt_button, this->ui_event_MQTTButton, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.home_transfer_button, this->ui_event_home_transfer_button, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(objects.home_sd_card_button, this->ui_event_SDCardButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.home_memory_button, this->ui_event_MemoryButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.home_qr_button, this->ui_event_QrButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.home_cancel_qr_button, this->ui_event_CancelQrButton, LV_EVENT_CLICKED, NULL);

    // channel buttons
    lv_obj_add_event_cb(objects.channel_button0, ui_event_ChannelButton, LV_EVENT_ALL, (void *)0);
    lv_obj_add_event_cb(objects.channel_button1, ui_event_ChannelButton, LV_EVENT_ALL, (void *)1);
    lv_obj_add_event_cb(objects.channel_button2, ui_event_ChannelButton, LV_EVENT_ALL, (void *)2);
    lv_obj_add_event_cb(objects.channel_button3, ui_event_ChannelButton, LV_EVENT_ALL, (void *)3);
    lv_obj_add_event_cb(objects.channel_button4, ui_event_ChannelButton, LV_EVENT_ALL, (void *)4);
    lv_obj_add_event_cb(objects.channel_button5, ui_event_ChannelButton, LV_EVENT_ALL, (void *)5);
    lv_obj_add_event_cb(objects.channel_button6, ui_event_ChannelButton, LV_EVENT_ALL, (void *)6);
    lv_obj_add_event_cb(objects.channel_button7, ui_event_ChannelButton, LV_EVENT_ALL, (void *)7);

    // message popup
    lv_obj_add_event_cb(objects.msg_popup_button, this->ui_event_MsgPopupButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.msg_popup_panel, this->ui_event_MsgPopupButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.msg_restore_button, this->ui_event_MsgRestoreButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.msg_restore_panel, this->ui_event_MsgRestoreButton, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.alert_panel, this->ui_event_AlertButton, LV_EVENT_CLICKED, NULL);

    // keyboard
    lv_obj_add_event_cb(objects.keyboard, ui_event_Keyboard, LV_EVENT_CLICKED, this);
    lv_obj_add_event_cb(objects.keyboard, kbdRememberSelection, (lv_event_code_t)(LV_EVENT_KEY | LV_EVENT_PREPROCESS), NULL);
    lv_obj_add_event_cb(objects.keyboard, ui_event_Keyboard, LV_EVENT_KEY, this);
    lv_obj_add_event_cb(objects.keyboard_button_0, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)0);
    lv_obj_add_event_cb(objects.keyboard_button_1, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)1);
    lv_obj_add_event_cb(objects.keyboard_button_2, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)2);
    lv_obj_add_event_cb(objects.keyboard_button_3, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)3);
    lv_obj_add_event_cb(objects.keyboard_button_4, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)4);
    lv_obj_add_event_cb(objects.keyboard_button_5, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)5);
    lv_obj_add_event_cb(objects.keyboard_button_6, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)6);
    lv_obj_add_event_cb(objects.keyboard_button_7, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)7);
    lv_obj_add_event_cb(objects.keyboard_button_8, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)8);
    lv_obj_add_event_cb(objects.keyboard_button_9, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)9);
    lv_obj_add_event_cb(objects.keyboard_button_10, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)10);
    lv_obj_add_event_cb(objects.keyboard_button_11, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)11);
    lv_obj_add_event_cb(objects.keyboard_button_12, ui_event_KeyboardButton, LV_EVENT_CLICKED, (void *)12);

    // message text area
    // Remove the LV_EVENT_ALL registration and replace it with these:
    lv_obj_add_event_cb(objects.message_input_area, ui_event_message_ready, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(objects.message_input_area, ui_event_message_ready, LV_EVENT_DEFOCUSED, NULL);
    lv_obj_add_event_cb(objects.message_input_area, ui_event_message_ready, LV_EVENT_LEAVE, NULL);
    lv_obj_add_event_cb(objects.message_input_area, ui_event_message_ready, LV_EVENT_CANCEL, NULL);
    lv_obj_add_event_cb(objects.message_input_area, ui_event_message_ready, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(objects.message_input_area, ui_event_message_ready, LV_EVENT_READY, NULL);

    // text area edit-mode tracking (focus-driven, independent from virtual keyboard visibility)
    lv_obj_add_event_cb(objects.settings_user_short_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_user_long_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_modify_channel_name_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_modify_channel_psk_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.nodes_filter_name_area, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.nodes_hl_name_area, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_screen_lock_password_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_wifi_ssid_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_wifi_password_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.setup_user_short_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.setup_user_long_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);

    // basic settings buttons
    lv_obj_add_event_cb(objects.basic_settings_user_button, ui_event_user_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_role_button, ui_event_role_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_region_button, ui_event_region_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_modem_preset_button, ui_event_preset_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_wifi_button, ui_event_wifi_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_language_button, ui_event_language_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_timezone_button, [](lv_event_t *event) {
        auto *view = static_cast<TFTView_320x240 *>(lv_event_get_user_data(event));
        if (!view || lv_event_get_code(event) != LV_EVENT_CLICKED || view->activeSettings != eNone || !view->db.config.has_device)
            return;
        const char *tzdef = view->db.config.device.tzdef;
        uint16_t zone = 5;
        for (const auto &choice : m9TimezoneChoices) {
            if (std::strcmp(choice.tzdef, tzdef) == 0) {
                zone = m9TimezoneZoneIndex(choice.zone);
                break;
            }
        }
        lv_dropdown_set_selected(objects.settings_tzzone, zone);
        m9RefreshTimezoneCities(zone, tzdef);
        lv_obj_clear_flag(objects.settings_timezone, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_tzzone);
        view->disablePanel(objects.controller_panel);
        view->disablePanel(objects.tab_page_basic_settings);
        view->activeSettings = eTimezone;
    }, LV_EVENT_CLICKED, this);
    lv_obj_add_event_cb(objects.settings_tzzone, [](lv_event_t *event) {
        if (lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED)
            m9RefreshTimezoneCities(lv_dropdown_get_selected(lv_event_get_target_obj(event)));
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(objects.basic_settings_channel_button, ui_event_channel_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_timeout_button, ui_event_timeout_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_screen_lock_button, ui_event_screen_lock_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_brightness_button, ui_event_brightness_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_theme_button, ui_event_theme_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_calibration_button, ui_event_calibration_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_input_button, ui_event_input_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_alert_button, ui_event_alert_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_backup_restore_button, ui_event_backup_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_reset_button, ui_event_reset_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_reboot_button, ui_event_reboot_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.basic_settings_about_button, ui_event_about_button, LV_EVENT_CLICKED, NULL);

    lv_obj_add_event_cb(objects.reboot_button, ui_event_device_reboot_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.progmode_button, ui_event_device_progmode_button, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.shutdown_button, ui_event_device_shutdown_button, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.cancel_reboot_button, ui_event_device_cancel_button, LV_EVENT_CLICKED, NULL);

    // sliders
    lv_obj_add_event_cb(objects.screen_timeout_slider, ui_event_screen_timeout_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.brightness_slider, ui_event_brightness_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.frequency_slot_slider, ui_event_frequency_slot_slider, LV_EVENT_VALUE_CHANGED, NULL);

    // dropdown
    lv_obj_add_event_cb(objects.settings_modem_preset_dropdown, ui_event_modem_preset_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.setup_region_dropdown, ui_event_setup_region_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
#ifdef ELECROW_ThinkNode_M9
    lv_obj_add_event_cb(objects.settings_ringtone_dropdown, ui_event_ringtone_preview, LV_EVENT_VALUE_CHANGED, NULL);
#endif

    // OK / Cancel widget for basic settings dialog
    lv_obj_add_event_cb(objects.obj2__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj2__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj3__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj3__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj4__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj4__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj5__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj5__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj6__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj6__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj7__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj7__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj8__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj8__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj9__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj9__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj10__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj10__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj11__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj11__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj12__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj12__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj13__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj13__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj14__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj14__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj15__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj15__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj16__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj16__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj17__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj17__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj18__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj18__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj19__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj19__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj22__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj22__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj28__ok_button_w, ui_event_ok, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.obj28__cancel_button_w, ui_event_cancel, LV_EVENT_CLICKED, 0);

    // modify channel buttons
    lv_obj_add_event_cb(objects.settings_channel0_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)0);
    lv_obj_add_event_cb(objects.settings_channel1_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)1);
    lv_obj_add_event_cb(objects.settings_channel2_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)2);
    lv_obj_add_event_cb(objects.settings_channel3_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)3);
    lv_obj_add_event_cb(objects.settings_channel4_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)4);
    lv_obj_add_event_cb(objects.settings_channel5_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)5);
    lv_obj_add_event_cb(objects.settings_channel6_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)6);
    lv_obj_add_event_cb(objects.settings_channel7_button, ui_event_modify_channel, LV_EVENT_ALL, (void *)7);
    // delete channel button
    lv_obj_add_event_cb(objects.settings_modify_trash_button, ui_event_delete_channel, LV_EVENT_CLICKED, NULL);
    // generate PSK
    lv_obj_add_event_cb(objects.settings_modify_channel_key_generate_button, ui_event_generate_psk, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.settings_modify_channel_qr_button, ui_event_qr_code, LV_EVENT_CLICKED, NULL);

    // screen
    // keep scroll events of all bubbling scrollable widgets from reaching the screen
    lv_obj_tree_walk(
        objects.main_screen,
        [](lv_obj_t *obj, void *) -> lv_obj_tree_walk_res_t {
            bool isTextarea = lv_obj_check_type(obj, &lv_textarea_class);
            // touch hotfix strips EVENT_BUBBLE from main-screen widgets, including text areas; register
            // text areas by type regardless, so their scroll-begin callback still runs
            if (isTextarea || (lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) && lv_obj_has_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE))) {
                keepScrollEventsLocal(obj, isTextarea ? textareaScrollEvent : containerScrollEvent);
            }
            return LV_OBJ_TREE_WALK_NEXT;
        },
        nullptr);

    lv_obj_add_event_cb(objects.calibration_screen, ui_event_calibration_screen_loaded, LV_EVENT_SCREEN_LOADED, (void *)7);
    lv_obj_add_event_cb(objects.screen_lock_button_matrix, ui_event_pin_screen_button, LV_EVENT_CLICKED, 0);
    // Preprocess so our handler runs before the button matrix class default handler;
    // lv_event_stop_processing then prevents the class default handler from also moving btn_id_sel.
    lv_obj_add_event_cb(objects.screen_lock_button_matrix, ui_event_pin_screen_button,
                        (lv_event_code_t)(LV_EVENT_KEY | LV_EVENT_PREPROCESS), 0);

    lv_obj_add_event_cb(objects.settings_backup_checkbox, ui_event_backup_restore_radio_button, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.settings_restore_checkbox, ui_event_backup_restore_radio_button, LV_EVENT_ALL, NULL);

    // map settings and navigation
    lv_obj_add_event_cb(objects.main_screen, ui_screen_event_cb, LV_EVENT_GESTURE, NULL);
#if LV_USE_GESTURE_RECOGNITION
    lv_obj_add_event_cb(objects.main_screen, ui_event_mapDrag, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(objects.main_screen, ui_event_mapDrag, LV_EVENT_PRESSING, NULL);
#endif
    lv_obj_add_event_cb(objects.arrow_up_button, ui_event_arrow, LV_EVENT_CLICKED, (void *)8);
    lv_obj_add_event_cb(objects.arrow_left_button, ui_event_arrow, LV_EVENT_CLICKED, (void *)4);
    lv_obj_add_event_cb(objects.arrow_right_button, ui_event_arrow, LV_EVENT_CLICKED, (void *)6);
    lv_obj_add_event_cb(objects.arrow_down_button, ui_event_arrow, LV_EVENT_CLICKED, (void *)2);
    lv_obj_add_event_cb(objects.nav_button, ui_event_navHome, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.zoom_slider, ui_event_zoomSlider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.zoom_in_button, ui_event_zoomIn, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.zoom_out_button, ui_event_zoomOut, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.gps_lock_button, ui_event_lockGps, LV_EVENT_CLICKED, NULL);
    // direction keys would toggle the checkable gps lock button without applying the lock
    lv_obj_add_event_cb(
        objects.gps_lock_button,
        [](lv_event_t *e) {
            const uint32_t key = lv_event_get_key(e);
            if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT || key == LV_KEY_UP || key == LV_KEY_DOWN) {
                lv_event_stop_processing(e);
                lv_obj_send_event(objects.map_panel, LV_EVENT_KEY, lv_event_get_param(e));
            }
        },
        (lv_event_code_t)(LV_EVENT_KEY | LV_EVENT_PREPROCESS), NULL);
    lv_obj_add_event_cb(objects.map_brightness_slider, ui_event_mapBrightnessSlider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.map_contrast_slider, ui_event_mapContrastSlider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.map_style_dropdown, ui_event_map_style_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.map_url_dropdown, ui_event_map_url_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(objects.map_url_dropdown, ui_event_map_url_dropdown, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(objects.map_url_dropdown, ui_event_map_url_dropdown, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(objects.map_url_textarea, ui_event_textarea_edit_mode, LV_EVENT_ALL, NULL);
    lv_obj_add_event_cb(objects.map_url_textarea, ui_event_map_url_textarea, LV_EVENT_KEY, NULL);
    lv_obj_add_event_cb(objects.map_url_textarea, ui_event_map_url_textarea, LV_EVENT_READY, NULL);

#ifdef ELECROW_ThinkNode_M9
    setupPowerStatistics();
    // Both pages share an LVGL group. Keep Up/Down on the active page even
    // when LVGL reaches a focusable row on the off-screen tab.
    for (lv_obj_t *page : {objects.tab_page_basic_settings, objects.tab_page_tools}) {
        for (uint32_t i = 0; i < lv_obj_get_child_count(page); ++i) {
            lv_obj_t *row = lv_obj_get_child(page, i);
            lv_obj_add_event_cb(row, [](lv_event_t *event) {
                auto *self = static_cast<TFTView_320x240 *>(lv_event_get_user_data(event));
                lv_indev_t *indev = lv_indev_active();
                if (!self || !indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_KEYPAD ||
                    self->activePanel != objects.controller_panel || self->activeSettings != eNone)
                    return;
                const uint32_t key = lv_indev_get_key(indev);
                if (key != LV_KEY_NEXT && key != LV_KEY_PREV)
                    return;
                lv_obj_t *activePage = lv_tabview_get_tab_active(objects.controller_tab_view) == 0
                                           ? objects.tab_page_basic_settings : objects.tab_page_tools;
                if (lv_obj_get_parent(lv_event_get_target_obj(event)) == activePage)
                    return;
                lv_obj_t *boundary = nullptr;
                for (uint32_t j = 0; j < lv_obj_get_child_count(activePage); ++j) {
                    lv_obj_t *candidate = lv_obj_get_child(activePage, j);
                    if (lv_obj_get_group(candidate) != self->defaultPanelGroup ||
                        lv_obj_has_flag(candidate, LV_OBJ_FLAG_HIDDEN) || lv_obj_has_state(candidate, LV_STATE_DISABLED))
                        continue;
                    boundary = candidate;
                    if (key == LV_KEY_PREV)
                        break;
                }
                if (boundary) {
                    lv_event_stop_processing(event);
                    lv_group_focus_obj(boundary);
                }
            }, static_cast<lv_event_code_t>(LV_EVENT_FOCUSED | LV_EVENT_PREPROCESS), this);
        }
    }
#endif
    // tools buttons
    lv_obj_add_event_cb(objects.tools_mesh_detector_button, ui_event_mesh_detector, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.tools_signal_scanner_button, ui_event_signal_scanner, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.tools_trace_route_button, ui_event_trace_route, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.tools_neighbors_button, ui_event_node_details, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.tools_statistics_button, ui_event_statistics, LV_EVENT_ALL, 0);
    lv_obj_add_event_cb(objects.tools_packet_log_button, ui_event_packet_log, LV_EVENT_ALL, 0);
    // tools
    lv_obj_add_event_cb(objects.detector_start_button, ui_event_mesh_detector_start, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.signal_scanner_node_button, ui_event_signal_scanner_node, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.signal_scanner_start_button, ui_event_signal_scanner_start, LV_EVENT_ALL, 0);
    lv_obj_add_event_cb(objects.trace_route_to_button, ui_event_trace_route_to, LV_EVENT_CLICKED, 0);
    lv_obj_add_event_cb(objects.trace_route_start_button, ui_event_trace_route_start, LV_EVENT_CLICKED, 0);

    // all quick chat buttons
    lv_obj_t *tabs = lv_tabview_get_content(objects.quick_chat_tab_view);
    for (int i = 0; i < lv_obj_get_child_count(tabs); i++) {
        lv_obj_t *tab = tabs->spec_attr->children[i];
        for (int j = 0; j < lv_obj_get_child_count(tab); j++) {
            lv_obj_t *btn = tab->spec_attr->children[j];
            if (btn->class_p == &lv_button_class) {
                lv_obj_add_event_cb(btn, ui_event_quick_chat_button, LV_EVENT_ALL, btn->spec_attr->children[0]);
            }
        }
    }

    // The generated screens.c SCREEN_LOAD_START handler calls lv_group_remove_all_objs(groups.mainButtons),
    // stripping all nav buttons from the group on every screen load. Register a second handler here
    // (called after the generated one, in registration order) to re-populate the group.
    lv_obj_add_event_cb(
        objects.main_screen,
        [](lv_event_t *e) {
            if (lv_event_get_code(e) == LV_EVENT_SCREEN_LOAD_START) {
                lv_group_add_obj(groups.mainButtons, objects.home_button);
                lv_group_add_obj(groups.mainButtons, objects.nodes_button);
                lv_group_add_obj(groups.mainButtons, objects.groups_button);
                lv_group_add_obj(groups.mainButtons, objects.messages_button);
                lv_group_add_obj(groups.mainButtons, objects.map_button);
                lv_group_add_obj(groups.mainButtons, objects.settings_button);
                lv_obj_t *btn = THIS->lastMainButton ? THIS->lastMainButton : objects.home_button;
                lv_group_focus_obj(btn);
            }
        },
        LV_EVENT_SCREEN_LOAD_START, NULL);
}

#if 0 // defined above as lambda function for tests
void TFTView_320x240::ui_event_HomeButton(lv_event_t * e) {
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        TFTView_320x240::instance()->ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);
    }
}
#endif

void TFTView_320x240::timer_event_reboot(lv_timer_t *timer)
{
    ILOG_INFO("Rebooting...");
    THIS->controller->stop();
    delay(4000);
#if defined(ARCH_PORTDUINO)
    extern void reboot();
    reboot();
#elif defined(ARCH_ESP32)
    esp_restart();
#else
    // TODO: implement for other platforms
#endif
}

void TFTView_320x240::timer_event_shutdown(lv_timer_t *timer)
{
    ILOG_INFO("Shutdown...");
    THIS->controller->stop();
    delay(1000);
#if defined(ARCH_PORTDUINO)
    exit(2);
#elif defined(ARCH_ESP32)
    esp_deep_sleep_start();
#else
    // TODO: implement for other platforms
#endif
}

void TFTView_320x240::timer_event_programming_mode(lv_timer_t *timer)
{
    if (THIS->state == eBooting)
        THIS->state = MeshtasticView::eBootScreenDone;
    else if (THIS->state == eHoldingBootLogo) {
        lv_obj_add_flag(objects.boot_logo_arc, LV_OBJ_FLAG_HIDDEN);
        THIS->state = MeshtasticView::eEnterProgrammingMode;
        THIS->enterProgrammingMode();
    }
    lv_obj_remove_event_cb(objects.boot_logo_button, ui_event_LogoButton);
}

void TFTView_320x240::ui_event_LogoButton(lv_event_t *e)
{
    static uint32_t start = 0;
    static lv_anim_t anim;
    static auto animCB = [](void *var, int32_t v) { lv_arc_set_bg_end_angle((lv_obj_t *)var, v); };

    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_anim_del(&objects.boot_logo_arc, animCB);
        lv_obj_add_flag(objects.boot_logo_arc, LV_OBJ_FLAG_HIDDEN);
        if (millis() - start > 800) {
            THIS->state = MeshtasticView::eEnterProgrammingMode;
            THIS->enterProgrammingMode();
        } else {
            lv_obj_add_flag(objects.boot_logo_arc, LV_OBJ_FLAG_HIDDEN);
            THIS->state = MeshtasticView::eBootScreenDone;
        }
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        if (THIS->state != MeshtasticView::eHoldingBootLogo) {
            THIS->state = MeshtasticView::eHoldingBootLogo;
            start = millis();

            lv_obj_clear_flag(objects.boot_logo_arc, LV_OBJ_FLAG_HIDDEN);
            lv_anim_init(&anim);
            lv_anim_set_var(&anim, objects.boot_logo_arc);
            lv_anim_set_values(&anim, 0, 360);
            lv_anim_set_duration(&anim, 800);
            lv_anim_set_exec_cb(&anim, animCB);
            lv_anim_set_path_cb(&anim, lv_anim_path_linear);
            lv_anim_start(&anim);
        }
    }
}

void TFTView_320x240::ui_event_BluetoothButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_LONG_PRESSED) {
        ILOG_INFO("leaving programming mode");
        lv_label_set_text(objects.meshtastic_url, _("Rebooting ..."));
        lv_label_set_text(objects.firmware_label, "");
        lv_obj_remove_flag(objects.boot_logo, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.bluetooth_button, LV_OBJ_FLAG_HIDDEN);

        meshtastic_Config_BluetoothConfig &bluetooth = THIS->db.config.bluetooth;
        bluetooth.enabled = false;
        THIS->controller->sendConfig(meshtastic_Config_BluetoothConfig{bluetooth}, THIS->ownNode);
    }
}

void TFTView_320x240::ui_event_NodesButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    static bool filterNeedsUpdate = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
        if (filterNeedsUpdate) {
            THIS->updateNodesFiltered(true);
            THIS->updateNodesStatus();
            lv_obj_scroll_to_y(objects.nodes_panel, 0, LV_ANIM_ON);
            if (THIS->map) {
                THIS->map->forceRedraw(true);
            }
            filterNeedsUpdate = false;
        }
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        filterNeedsUpdate = true;
        ignoreClicked = true;
        THIS->ui_set_active(objects.nodes_button, objects.node_options_panel, objects.top_node_options_panel);
    }
}

void TFTView_320x240::ui_event_NodeButton(lv_event_t *e)
{
    const lv_event_code_t eventCode = lv_event_get_code(e);
    uint32_t nodeNum = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e->user_data));
    if (!nodeNum)
        nodeNum = THIS->ownNode;
    if (eventCode == LV_EVENT_CLICKED)
        THIS->nodeClicked(nodeNum);
    else if (eventCode == LV_EVENT_LONG_PRESSED)
        THIS->nodeLongPressed(nodeNum);
}

void TFTView_320x240::ui_event_GroupsButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        THIS->ui_set_active(objects.groups_button, objects.groups_panel, objects.top_groups_panel);
    }
}

void TFTView_320x240::ui_event_ChannelButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        uint8_t ch = (uint8_t)(unsigned long)e->user_data;
        if (THIS->db.channel[ch].role != meshtastic_Channel_Role_DISABLED) {
            if (THIS->messagesRestored) {
                THIS->showMessages(ch);
            } else {
                lv_obj_clear_flag(objects.msg_restore_panel, LV_OBJ_FLAG_HIDDEN);
                lv_group_focus_obj(objects.msg_restore_button);
            }
        }
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        // toggle mute channel
        uint8_t ch = (uint8_t)(unsigned long)e->user_data;
        bool mute = THIS->db.channel[ch].settings.module_settings.is_muted;
        THIS->db.channel[ch].settings.module_settings.is_muted = !mute;
        THIS->updateChannelConfig(THIS->db.channel[ch]);
        THIS->controller->sendConfig(THIS->db.channel[ch], THIS->ownNode);
        ignoreClicked = true;
    }
}

void TFTView_320x240::ui_event_MessagesButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        if (THIS->messagesRestored) {
            THIS->ui_set_active(objects.messages_button, objects.chats_panel, objects.top_chats_panel);
        } else {
            lv_obj_clear_flag(objects.msg_restore_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.msg_restore_button);
        }
    }
}

/**
 * Handle ESC, back, and left to move focus to main buttons group
 */
void TFTView_320x240::ui_event_ScreenKey(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_KEY) {
#if defined(MESHFLOW_PERF_STATS)
        MeshFlowPerfStats::markInputEvent();
#endif
        void *param = lv_event_get_param(e);
        if (!param)
            return;

        uint32_t c = *(uint32_t *)param;
#ifdef ELECROW_ThinkNode_M9
        if (c == LV_KEY_ESC && THIS->nodeContextReturn && THIS->activeSettings == eNone) {
            THIS->closeNodeContext(true);
            lv_event_stop_processing(e);
            return;
        }
#endif
        ILOG_DEBUG("ui_event_ScreenKey: 0x%0x", c);

        // if button matrix (lock screen) is active, route all keys to the lock screen handler
        const auto context = input_policy::InputContextState::instance().getSnapshot();
        if (context.focusSemantic == input_policy::FocusSemantic::ButtonMatrix) {
            lv_obj_send_event(objects.screen_lock_button_matrix, LV_EVENT_KEY, param);
            lv_event_stop_processing(e);
            return;
        }

        if (c == LV_KEY_ESC) {
            // leave reboot screen
            if (THIS->activeSettings == eReboot) {
                lv_obj_send_event(objects.cancel_reboot_button, LV_EVENT_CLICKED, nullptr);
                lv_event_stop_processing(e);
                return;
            } else if (THIS->activeSettings != eNone) {
                // in settings dialogs, route ESC/BACKSPACE through existing cancel logic.
                lv_obj_send_event(objects.obj2__cancel_button_w, LV_EVENT_CLICKED, nullptr);
                lv_event_stop_processing(e);
                return;
            }
        }

        if ((c == LV_KEY_LEFT || c == LV_KEY_BACKSPACE) &&
            (THIS->activeSettings != eNone || THIS->activePanel == objects.node_options_panel ||
             !lv_obj_has_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN))) {
            // we're in a settings/options/osd dialog
            return;
        }

        // Handle ESC/LEFT to return to main menu from any right panel.
        // TODO: Check for devices that have only a backspace key
        if (c == LV_KEY_ESC || c == LV_KEY_LEFT) {
            // Clean up any overlays (keyboard, QR code, popups, settings dialogs) before returning to menu
            THIS->navigateBack();
            lv_event_stop_processing(e); // Stop propagation so panel buttons don't see it
            return;
        }

        // All other keys propagate normally to focused widget
        ILOG_DEBUG("ui_event_ScreenKey: pass key to widget: 0x%02x", c);
    }
}

// capture tabview keys
void TFTView_320x240::ui_event_tab_page(lv_event_t *e)
{
    uint32_t key = lv_event_get_key(e);
#ifdef ELECROW_ThinkNode_M9
    lv_obj_t *page = lv_event_get_current_target_obj(e);
    if ((page == objects.tab_page_basic_settings || page == objects.tab_page_tools) &&
        (key == LV_KEY_LEFT || key == LV_KEY_RIGHT) && THIS->activeSettings == eNone) {
        lv_tabview_set_active(objects.controller_tab_view, page == objects.tab_page_basic_settings ? 1 : 0, LV_ANIM_OFF);
        THIS->setGroupFocus(objects.controller_panel);
        lv_event_stop_processing(e);
        return;
    }
#endif
    if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT || key == LV_KEY_ESC) {
        lv_event_stop_processing(e);
        lv_obj_send_event(objects.main_screen, LV_EVENT_KEY, lv_event_get_param(e));
    }
}

void TFTView_320x240::ui_event_screen_focus_policy(lv_event_t *e)
{
    lv_obj_t *screen = lv_event_get_target_obj(e);
    if (!screen) {
        return;
    }

    auto applyButtonPolicy = [&](lv_obj_t *obj, bool enableForScreen) {
        if (!obj) {
            return;
        }

        if (enableForScreen) {
            lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE);
            if (groups.mainButtons) {
                lv_group_add_obj(groups.mainButtons, obj);
            }
        } else {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICK_FOCUSABLE);
            if (groups.mainButtons) {
                lv_group_remove_obj(obj);
            }
        }
    };

    applyButtonPolicy(objects.blank_screen_button, screen == objects.blank_screen);
    applyButtonPolicy(objects.screen_lock_button_matrix, screen == objects.lock_screen);
    if (screen == objects.lock_screen) {
        THIS->setInputGroup(groups.mainButtons);
        lv_buttonmatrix_set_selected_button(objects.screen_lock_button_matrix, 0);
        lv_group_focus_obj(objects.screen_lock_button_matrix);
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::ButtonMatrix);
    }
}

void TFTView_320x240::ui_event_ButtonPanel(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_KEY) {
        const void *param = lv_event_get_param(e);
        if (!param)
            return;

        uint32_t c = *(const uint32_t *)param;
        ILOG_DEBUG("ui_event_ButtonPanel -> processing key '%c'(0x%02x)", (char)c, c);
        switch (c) {
        case 0x0d:
        case LV_KEY_ENTER: {
            // Do NOT manually inject LV_EVENT_CLICKED here.
            // The firmware's LVGL calls lv_group_send_data(g, LV_KEY_ENTER) on PRESS
            // (generating this KEY event) AND sends LV_EVENT_CLICKED natively on RELEASE.
            // A manual injection switches the indev group during PRESS, causing LVGL's
            // RELEASE path to send a spurious LV_EVENT_CLICKED to the newly focused panel
            // object instead of the nav button.
            lv_event_stop_processing(e);
            break;
        }
        case LV_KEY_LEFT: {
            // left key in main menu acts as a complete long press, incl. the CLICKED handlers expect after it
            if (THIS->activeSettings == eNone) {
                lv_obj_t *button = lv_event_get_target_obj(e);
                if (lv_obj_send_event(button, LV_EVENT_LONG_PRESSED, nullptr) == LV_RESULT_OK &&
                    lv_obj_send_event(button, LV_EVENT_RELEASED, nullptr) == LV_RESULT_OK)
                    lv_obj_send_event(button, LV_EVENT_CLICKED, nullptr);
                lv_event_stop_processing(e);
            }
            break;
        }
        case LV_KEY_RIGHT: {
            // move to visible object on right pane; restore the last focused object in the panel group
            lv_obj_t *lastFocused = lv_group_get_focused(THIS->defaultPanelGroup);
            if (THIS->activePanel == objects.nodes_panel && THIS->virtualNodeList && !THIS->visibleNodes.empty()) {
                const NodeId lastNode = THIS->virtualNodeList->lastFocusedNode();
                if (lastNode && THIS->visibleNodes.contains(lastNode)) {
                    THIS->reconcileVirtualNodeListInputGroup(true);
                    THIS->virtualNodeList->focus(lastNode);
                } else {
                    THIS->setGroupFocus(objects.nodes_panel);
                }
                THIS->setPanelInputContext();
            } else if (THIS->activePanel != objects.map_panel && isInside(lastFocused, THIS->activePanel)) {
                THIS->setInputGroup(THIS->defaultPanelGroup);
                lv_group_focus_obj(lastFocused);
                THIS->setPanelInputContext();
            } else {
                // panel was only previewed from the button menu, or the map which always starts panning
                THIS->focusActivePanel();
            }
            lv_event_stop_processing(e);
            break;
        }
        case LV_KEY_UP:
            ILOG_DEBUG("up");
            break;
        case LV_KEY_DOWN:
            ILOG_DEBUG("down");
            break;
        default:
            break;
        }
    }
}

void TFTView_320x240::ui_event_scroll_panel(lv_event_t *e)
{
    lv_obj_t *panel = (lv_obj_t *)lv_event_get_target(e);
    uint32_t key = lv_event_get_key(e);

    // M9 key repeat can restart an animated scroll before it completes. Use a
    // smaller immediate step there so D-pad movement stays responsive and
    // reveals adjacent settings rows without dropping an entire screenful.
#if defined(ELECROW_ThinkNode_M9)
    const lv_coord_t scroll_step = 56;
    constexpr lv_anim_enable_t scroll_animation = LV_ANIM_OFF;
#else
    const lv_coord_t scroll_step = 80;
    constexpr lv_anim_enable_t scroll_animation = LV_ANIM_ON;
#endif

    if (key == LV_KEY_DOWN) {
        lv_obj_scroll_by_bounded(panel, 0, -scroll_step, scroll_animation);
    } else if (key == LV_KEY_UP) {
        lv_obj_scroll_by_bounded(panel, 0, scroll_step, scroll_animation);
    }
    if (key == LV_KEY_ESC || key == LV_KEY_LEFT) {
#ifdef ELECROW_ThinkNode_M9
        if (key == LV_KEY_ESC && THIS->nodeContextReturn) {
            THIS->closeNodeContext(true);
            lv_event_stop_processing(e);
            return;
        }
#endif
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
        THIS->navigateBack();
        lv_event_stop_processing(e);
        return;
    }
}

/**
 * @brief switch the map key handling between panning, zooming and navigating the map buttons
 */
void TFTView_320x240::setMapInputState(input_policy::FocusSemantic semantic)
{
    const auto previous = input_policy::InputContextState::instance().getSnapshot().focusSemantic;
    const bool controls = semantic == input_policy::FocusSemantic::MapControls;
    if (controls)
        showMapControls(true);
    lv_group_focus_obj(objects.nav_button);
    if (!controls) {
        if (semantic == input_policy::FocusSemantic::MapZoom) {
            lv_obj_set_flag(objects.navigation_panel, LV_OBJ_FLAG_HIDDEN, false);
            lv_obj_set_flag(objects.zoom_in_button, LV_OBJ_FLAG_HIDDEN, false);
            lv_obj_set_flag(objects.zoom_out_button, LV_OBJ_FLAG_HIDDEN, false);
            lv_obj_set_flag(objects.gps_lock_button, LV_OBJ_FLAG_HIDDEN, true);
            lv_obj_set_flag(objects.arrow_up_button, LV_OBJ_FLAG_HIDDEN, true);
            lv_obj_set_flag(objects.arrow_left_button, LV_OBJ_FLAG_HIDDEN, true);
            lv_obj_set_flag(objects.nav_button, LV_OBJ_FLAG_HIDDEN, true);
            lv_obj_set_flag(objects.arrow_right_button, LV_OBJ_FLAG_HIDDEN, true);
            lv_obj_set_flag(objects.arrow_down_button, LV_OBJ_FLAG_HIDDEN, true);
        } else {
            if (!displaydriver->hasTouch())
                showMapControls(false);
            else if (previous == input_policy::FocusSemantic::MapZoom)
                showMapControls(true);
        }
        // keys still land on the home button and bubble up to the map panel, but no focus is shown
        lv_obj_remove_state(objects.nav_button, LV_STATE_FOCUS_KEY);
    }
    input_policy::InputContextState::instance().setFocusSemantic(semantic);
}

void TFTView_320x240::showMapControls(bool show)
{
    const bool hasGps = db.config.position.gps_mode != meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT;
    lv_obj_set_flag(objects.navigation_panel, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.zoom_in_button, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.zoom_out_button, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.gps_lock_button, LV_OBJ_FLAG_HIDDEN, !show || !hasGps);
    lv_obj_set_flag(objects.arrow_up_button, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.arrow_left_button, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.nav_button, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.arrow_right_button, LV_OBJ_FLAG_HIDDEN, !show);
    lv_obj_set_flag(objects.arrow_down_button, LV_OBJ_FLAG_HIDDEN, !show);
    if (!show)
        lv_obj_add_flag(objects.zoom_slider, LV_OBJ_FLAG_HIDDEN);
}

void TFTView_320x240::ui_event_MapPanel(lv_event_t *e)
{
    using input_policy::FocusSemantic;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_KEY) {
        const void *param = lv_event_get_param(e);
        if (!param)
            return;

        uint32_t c = *(const uint32_t *)param;
#ifdef ELECROW_ThinkNode_M9
        if (c == LV_KEY_ESC && THIS->nodeContextReturn) {
            THIS->closeNodeContext(true);
            lv_event_stop_processing(e);
            return;
        }
#endif

        const auto context = input_policy::InputContextState::instance().getSnapshot();
        if (context.focusSemantic == FocusSemantic::MapControls) {
            // the focused map button handles ENTER itself
            if (c == LV_KEY_ESC || c == LV_KEY_LEFT) {
                THIS->setMapInputState(FocusSemantic::Map);
                lv_event_stop_processing(e);
            } else if (c == LV_KEY_RIGHT) {
                lv_event_stop_processing(e);
            }
            return;
        }
        if (context.focusSemantic != FocusSemantic::Map && context.focusSemantic != FocusSemantic::MapZoom) {
            lv_obj_t *focus = lv_group_get_focused(lv_group_get_default());
            if (c != LV_KEY_ENTER || focus != objects.map_button) {
                ILOG_DEBUG("ui_event_MapPanel -> ignoring key '%c'(0x%02x), semantic=%d", (char)c, c, (int)context.focusSemantic);
                return;
            }

            ILOG_DEBUG("ui_event_MapPanel -> allowing enter on map_button while semantic=%d", (int)context.focusSemantic);
        }
        const bool zoomMode = context.focusSemantic == FocusSemantic::MapZoom;
        ILOG_DEBUG("ui_event_MapPanel -> processing key '%c'(0x%02x)", (char)c, c);
        switch (c) {
        case LV_KEY_UP:
            if (zoomMode) {
                lv_obj_send_event(objects.zoom_in_button, LV_EVENT_CLICKED, (void *)param);
                break;
            }
            e->user_data = (void *)scrollUp;
            lv_obj_send_event(objects.arrow_up_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_DOWN:
            if (zoomMode) {
                lv_obj_send_event(objects.zoom_out_button, LV_EVENT_CLICKED, (void *)param);
                break;
            }
            e->user_data = (void *)scrollDown;
            lv_obj_send_event(objects.arrow_down_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_LEFT:
            e->user_data = (void *)scrollLeft;
            lv_obj_send_event(objects.arrow_left_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_RIGHT:
            e->user_data = (void *)scrollRight;
            lv_obj_send_event(objects.arrow_right_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_NEXT:
        case 0x21: // KEY_PAGE_UP
        case '+':
            lv_obj_send_event(objects.zoom_in_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_PREV:
        case 0x22: // KEY_PAGE_DOWN
        case '-':
            lv_obj_send_event(objects.zoom_out_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_HOME:
            lv_obj_send_event(objects.nav_button, LV_EVENT_CLICKED, (void *)param);
            break;
        case LV_KEY_ENTER: {
            // swallow the rest of this key press, its release would click the home button
            lv_indev_t *indev = lv_indev_active();
            lv_indev_stop_processing(indev);
            lv_indev_wait_release(indev);
            THIS->setMapInputState(zoomMode ? FocusSemantic::MapControls : FocusSemantic::MapZoom);
            break;
        }
        case 0x0d: { // return
            lv_obj_send_event(lv_event_get_target_obj(e), LV_EVENT_CLICKED, nullptr);
            break;
        }
        case LV_KEY_ESC:
            if (zoomMode) {
                THIS->setMapInputState(FocusSemantic::Map);
                break;
            }
            input_policy::InputContextState::instance().setFocusSemantic(FocusSemantic::Unknown);
#ifdef ELECROW_ThinkNode_M9
            THIS->navigateBack();
#else
            THIS->setInputGroup(groups.mainButtons);
            lv_group_focus_obj(objects.map_button);
#endif
            break;
        case LV_KEY_BACKSPACE:
            input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
#ifdef ELECROW_ThinkNode_M9
            THIS->navigateBack();
#else
            THIS->setInputGroup(groups.mainButtons);
            lv_group_focus_obj(objects.home_button); // TODO
#endif
            break;
        default:
            ILOG_DEBUG("ui_event_MapPanel -> unhandled key '%c'(0x%02x)", (char)c, c);
            break;
        }
        lv_event_stop_processing(e);
    } else {
        ILOG_DEBUG("ui_event_MapPanel -> got event %d", (int)event_code);
    }
}

void TFTView_320x240::ui_event_MapButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        // from the button menu the (previewed) map is entered instead of toggling its controls
        const bool fromButtonMenu =
            THIS->inputdriver->hasKeyboardDevice() && lv_indev_get_group(THIS->inputdriver->getKeyboard()) == groups.mainButtons;
        if (THIS->activePanel == objects.map_panel && !fromButtonMenu) {
            // toggle navigation and zoom buttons
            const bool show = lv_obj_has_flag(objects.navigation_panel, LV_OBJ_FLAG_HIDDEN);
            THIS->setMapInputState(input_policy::FocusSemantic::Map);
            THIS->showMapControls(show);
        } else {
            THIS->ui_set_active(objects.map_button, objects.map_panel, objects.top_map_panel);
            THIS->loadMap();
        }
        lv_obj_add_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN);
    } else if (event_code == LV_EVENT_LONG_PRESSED && THIS->activeSettings == eNone) {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
        lv_obj_clear_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN);
        THIS->setInputGroup(THIS->defaultPanelGroup);
        lv_group_focus_obj(objects.map_brightness_slider);
        ignoreClicked = true;
    }
}

void TFTView_320x240::ui_event_SettingsButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    static bool advancedMode = false;
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        if (THIS->db.uiConfig.settings_lock) {
            lv_obj_add_flag(objects.tab_page_basic_settings, LV_OBJ_FLAG_HIDDEN);
            THIS->ui_set_active(objects.settings_button, objects.controller_panel, objects.top_settings_panel);
            lv_screen_load_anim(objects.lock_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        } else {
            THIS->ui_set_active(objects.settings_button, objects.controller_panel, objects.top_settings_panel);
        }
    } else if (event_code == LV_EVENT_LONG_PRESSED && !advancedMode && THIS->activeSettings == eNone) {
        ILOG_DEBUG("screen locked");
        THIS->requestScreenLock();
        ignoreClicked = true;
    } else if (event_code == LV_EVENT_LONG_PRESSED && advancedMode && THIS->activeSettings == eNone) {
        advancedMode = !advancedMode;
        THIS->ui_set_active(objects.settings_button, ui_AdvancedSettingsPanel, objects.top_advanced_settings_panel);
    }
}

void TFTView_320x240::ui_event_ChatButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    lv_obj_t *target = lv_event_get_target_obj(e);
    uint32_t channelOrNode = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(e->user_data));
    const auto deleteButton = THIS->chatDeleteButtons.find(channelOrNode);
    lv_obj_t *delBtn = deleteButton == THIS->chatDeleteButtons.end() ? nullptr : deleteButton->second;
    if (event_code == LV_EVENT_LONG_PRESSED) {
        ignoreClicked = true;
        if (delBtn)
            lv_obj_clear_flag(delBtn, LV_OBJ_FLAG_HIDDEN);
    } else if ((event_code == LV_EVENT_DEFOCUSED || event_code == LV_EVENT_LEAVE)) {
        if (delBtn)
            lv_obj_add_flag(delBtn, LV_OBJ_FLAG_HIDDEN);
    } else if (event_code == LV_EVENT_CLICKED) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        lv_obj_set_style_border_color(target, colorMidGray,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

        if (channelOrNode < c_max_channels) {
            uint8_t ch = (uint8_t)channelOrNode;
            THIS->showMessages(ch);
            THIS->ui_set_active(objects.messages_button, objects.messages_panel, objects.top_group_chat_panel);
        } else {
            uint32_t nodeNum = channelOrNode;
            THIS->showMessages(nodeNum);
            THIS->ui_set_active(objects.messages_button, objects.messages_panel, objects.top_messages_panel);
        }
    }
}

/**
 * @brief Del button pressed, handle deletion or clearance of chat and messages panel
 *
 * @param e
 */
void TFTView_320x240::ui_event_ChatDelButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_obj_t *target = lv_event_get_target_obj(e);
        lv_obj_add_flag(target, LV_OBJ_FLAG_HIDDEN);

        uint32_t channelOrNode = (unsigned long)e->user_data;
        if (channelOrNode < c_max_channels) {
            THIS->eraseChat(channelOrNode);
            THIS->controller->removeTextMessages(THIS->ownNode, UINT32_MAX, channelOrNode);
        } else {
            THIS->eraseChat(channelOrNode);
            THIS->syncNodeListPresentation();
            THIS->controller->removeTextMessages(THIS->ownNode, channelOrNode, 0);
        }
        THIS->activeMsgContainer = objects.messages_container;
        THIS->updateActiveChats();
        if (THIS->chats.empty()) {
            // last chat was deleted, now we can get rid of all logs :)
            THIS->controller->removeTextMessages(0, 0, 0);
        }
    }
}

/**
 * @brief hide msgPopupPanel on touch; goto message on button press
 *
 */
void TFTView_320x240::ui_event_MsgPopupButton(lv_event_t *e)
{
    lv_obj_t *target = lv_event_get_target_obj(e);
    if (target == objects.msg_popup_panel) {
        THIS->hideMessagePopup();
    } else { // msg button was clicked
        uint32_t channelOrNode = (unsigned long)objects.msg_popup_button->user_data;
        if (channelOrNode < c_max_channels) {
            uint8_t ch = (uint8_t)channelOrNode;
            THIS->showMessages(ch);
        } else {
            uint32_t nodeNum = channelOrNode;
            THIS->showMessages(nodeNum);
        }
    }
}

/**
 * @brief hide msgRestorePanel on touch
 *
 */
void TFTView_320x240::ui_event_MsgRestoreButton(lv_event_t *e)
{
    lv_obj_add_flag(objects.msg_restore_panel, LV_OBJ_FLAG_HIDDEN);
}

void TFTView_320x240::ui_event_EnvelopeButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        if (!THIS->messagesRestored) {
            lv_obj_clear_flag(objects.msg_restore_panel, LV_OBJ_FLAG_HIDDEN);
            return;
        }
        if (THIS->configComplete)
            THIS->ui_set_active(objects.messages_button, objects.chats_panel, objects.top_chats_panel);
    }
}

void TFTView_320x240::ui_event_AlertButton(lv_event_t *e)
{
    lv_obj_add_flag(objects.alert_panel, LV_OBJ_FLAG_HIDDEN);
}

void TFTView_320x240::ui_event_OnlineNodesButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->configComplete) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        lv_obj_set_state(objects.nodes_filter_offline_switch, LV_STATE_CHECKED, true);
        THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
        THIS->updateNodesFiltered(true);
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        // Match the home Map affordance: hold opens the existing configuration
        // surface, while a click keeps the fast "online nodes" action.
        if (auto *indev = lv_indev_get_act())
            lv_indev_wait_release(indev);
        THIS->ui_set_active(objects.nodes_button, objects.node_options_panel, objects.top_node_options_panel);
        ignoreClicked = true;
    }
}

void TFTView_320x240::ui_event_TimeButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        // toggle date/time <-> uptime display
        uint32_t toggle = (unsigned long)objects.home_time_button->user_data;
        objects.home_time_button->user_data = (void *)(1 - toggle);
        THIS->updateTime();
    }
}

void TFTView_320x240::ui_event_LoRaButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_LONG_PRESSED && THIS->db.config.has_lora) {
        // toggle lora tx on/off
        meshtastic_Config_LoRaConfig &lora = THIS->db.config.lora;
        lora.tx_enabled = !lora.tx_enabled;
        THIS->controller->sendConfig(meshtastic_Config_LoRaConfig{lora});
        THIS->showLoRaFrequency(lora);
    }
}

void TFTView_320x240::ui_event_BellButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    auto applyBellState = []() {
        if (THIS->db.uiConfig.ring_tone_id == 0)
            THIS->db.uiConfig.ring_tone_id = 1;
        const uint32_t tone = THIS->db.uiConfig.alert_enabled ? THIS->db.uiConfig.ring_tone_id : 0;
        THIS->controller->sendConfig(ringtone[tone].rtttl, THIS->ownNode);
        THIS->setBellText(THIS->db.uiConfig.banner_enabled, THIS->db.uiConfig.alert_enabled);
        THIS->controller->storeUIConfig(THIS->db.uiConfig);
    };
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->db.module_config.has_external_notification) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        bool &banner = THIS->db.uiConfig.banner_enabled;
        bool &sound = THIS->db.uiConfig.alert_enabled;
        // cycle: banner & sound -> sound only -> banner only -> banner & sound
        if (banner && sound) {
            banner = false;
        } else if (sound) {
            banner = true;
            sound = false;
        } else {
            banner = true;
            sound = true;
        }
        applyBellState();
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        ignoreClicked = true;
        bool off = !THIS->db.uiConfig.banner_enabled && !THIS->db.uiConfig.alert_enabled;
        THIS->db.uiConfig.banner_enabled = off;
        THIS->db.uiConfig.alert_enabled = off;
        applyBellState();
    }
}

void TFTView_320x240::ui_event_LocationButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_PRESSED && THIS->configComplete) {
        // TODO: figure out if there is a way to enabled GPS without a reboot (ala triple-click)
        // over phone api and switch between enabled/disabled with short press
        // uint32_t toggle = (unsigned long)objects.home_location_button->user_data;
        // objects.home_location_button->user_data = (void *)(1 - toggle);
        // Themes::recolorButton(objects.home_location_button, toggle);
    } else if (event_code == LV_EVENT_LONG_PRESSED && THIS->configComplete) {
        // toggle GPS not_present <-> enabled
        uint32_t toggle = (unsigned long)objects.home_location_button->user_data;
        objects.home_location_button->user_data = (void *)(1 - toggle);

        meshtastic_Config_PositionConfig &position = THIS->db.config.position;
        if (position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT)
            position.gps_mode = meshtastic_Config_PositionConfig_GpsMode_ENABLED;
        else {
            position.gps_mode = meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT;
        }
        Themes::recolorButton(objects.home_location_button,
                              position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED);
        THIS->controller->sendConfig(meshtastic_Config_PositionConfig{position});
        THIS->notifyReboot(true);
    }
}

void TFTView_320x240::ui_event_WLANButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_LONG_PRESSED && THIS->db.config.has_network) {
        if ((THIS->db.config.network.wifi_ssid[0] == '\0' || THIS->db.config.network.wifi_psk[0] == '\0') &&
            !THIS->db.connectionStatus.wifi.status.is_connected &&
            !THIS->db.config.network.eth_enabled) { // TODO: this is a workaround for bug in portduino layer
            // open settings dialog
            lv_textarea_set_text(objects.settings_wifi_ssid_textarea, THIS->db.config.network.wifi_ssid);
            lv_textarea_set_text(objects.settings_wifi_password_textarea, THIS->db.config.network.wifi_psk);
            lv_obj_clear_flag(objects.settings_wifi_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.settings_wifi_ssid_textarea);
            THIS->disablePanel(objects.home_panel);
            lv_obj_clear_state(objects.home_wlan_button, LV_STATE_PRESSED);
            THIS->activeSettings = eWifi;
        } else {
            // toggle WLAN on/off
            uint32_t toggle = (unsigned long)objects.home_wlan_button->user_data;
            objects.home_wlan_button->user_data = (void *)(1 - toggle);
            meshtastic_Config_NetworkConfig &network = THIS->db.config.network;
            network.wifi_enabled = !network.wifi_enabled;
            Themes::recolorButton(objects.home_wlan_button, network.wifi_enabled);
            THIS->controller->sendConfig(meshtastic_Config_NetworkConfig{network});
            THIS->notifyReboot(true);
        }
    }
}

void TFTView_320x240::ui_event_MQTTButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_LONG_PRESSED && THIS->configComplete) {
        // toggle MQTT on/off
        uint32_t toggle = (unsigned long)objects.home_mqtt_button->user_data;
        objects.home_mqtt_button->user_data = (void *)(1 - toggle);

        meshtastic_ModuleConfig_MQTTConfig &mqtt = THIS->db.module_config.mqtt;
        mqtt.enabled = !mqtt.enabled;
        Themes::recolorButton(objects.home_mqtt_button, mqtt.enabled);
        THIS->controller->sendConfig(meshtastic_ModuleConfig_MQTTConfig{mqtt});
        THIS->notifyReboot(true);
    }
}

void TFTView_320x240::ui_event_home_transfer_button(lv_event_t *e)
{
#if defined(HAS_SDCARD) && !defined(ARCH_PORTDUINO)
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_LONG_PRESSED) {
        if (THIS->db.config.network.wifi_enabled) {
            lv_label_set_text(objects.home_transfer_label, _("WiFi must be disabled"));
            return;
        }
        // Check prerequisites
        if ((THIS->db.config.network.wifi_ssid[0] == '\0' || THIS->db.config.network.wifi_psk[0] == '\0')) {
            lv_label_set_text(objects.home_transfer_label, _("No WiFi login details"));
            return;
        }
        if (!THIS->cardDetected) {
            lv_label_set_text(objects.home_transfer_label, _("SD card error"));
            return;
        }

        UiFtpServer *ftpServer = UiFtpServer::instance();
        if (!ftpServer) {
            lv_label_set_text(objects.home_transfer_label, _("FTP not available"));
            return;
        }

        uint32_t ftpStatus = (unsigned long)objects.home_transfer_button->user_data;
        if (!ftpStatus) {
            // enter password dialog
            lv_obj_remove_flag(objects.home_ftp_password_panel, LV_OBJ_FLAG_HIDDEN);
            THIS->activeSettings = eFtpPassword;
            THIS->disablePanel(objects.home_panel);
            lv_group_focus_obj(objects.home_ftp_password_text_area);
        } else {
            // switch ftp server off
            THIS->toggleFtpServer();
        }
    }
#endif
}

void TFTView_320x240::toggleFtpServer(void)
{
#if defined(HAS_SDCARD) && !defined(ARCH_PORTDUINO)
    const char *pw = lv_textarea_get_text(objects.home_ftp_password_text_area);
    if (!pw || strlen(pw) < 3) {
        lv_label_set_text(objects.home_transfer_label, _("password too short"));
        return;
    }

    UiFtpServer *ftpServer = UiFtpServer::instance();
    ftpServer->setCredentials(NULL, pw);

    // Toggle FTP on/off
    uint32_t toggle = (unsigned long)objects.home_transfer_button->user_data;
    bool shouldEnable = !toggle;
    objects.home_transfer_button->user_data = (void *)(1 - toggle);

    bool highlight = false;
    if (shouldEnable) {
        // Initialize WiFi (will be no-op if already initialized)
        if (ftpServer->initWiFi(THIS->db.config.network.wifi_ssid, THIS->db.config.network.wifi_psk)) {
            fs::FS *fs = THIS->storage ? THIS->storage->arduinoFS() : nullptr;
            // Try to start server
            if (fs && ftpServer->start(fs)) {
                lv_label_set_text(objects.home_transfer_label, _("FTP server ready"));
                highlight = true;
            } else {
                lv_label_set_text(objects.home_transfer_label, _("FTP start failed"));
                objects.home_transfer_button->user_data = (void *)toggle; // Revert toggle
            }
        } else {
            lv_label_set_text(objects.home_transfer_label, _("WiFi failed"));
            objects.home_transfer_button->user_data = (void *)toggle; // Revert toggle
        }
        MeshtasticView::mustSendHeartbeat = true;
        ILOG_DEBUG("home_transfer_button: FTP initialized");
    } else {
        ftpServer->stop();
        ftpServer->deinitWiFi();
        lv_label_set_text(objects.home_transfer_label, _("FTP server off"));
        MeshtasticView::mustSendHeartbeat = false;
        ILOG_DEBUG("home_transfer_button: FTP disabled");
    }
    Themes::recolorText(objects.home_transfer_label, highlight);
    Themes::recolorButton(objects.home_transfer_button, highlight);
#endif
}

void TFTView_320x240::ui_event_SDCardButton(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        THIS->updateSDCard();
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        if (THIS->formatSD) {
            ignoreClicked = true;
            THIS->formatSDCard();
        } else if (THIS->cardDetected) {
            // release a healthy card so it can be pulled without corrupting
            // it; a tap mounts it again
            ignoreClicked = true;
            THIS->ejectSDCard();
        }
    }
}

void TFTView_320x240::ui_event_MemoryButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        // toggle memory display updates
        uint32_t toggle = (unsigned long)objects.home_memory_button->user_data;
        objects.home_memory_button->user_data = (void *)(1 - toggle);
        Themes::recolorButton(objects.home_memory_button, !toggle);
        Themes::recolorText(objects.home_memory_label, !toggle);
        if ((unsigned long)objects.home_memory_button->user_data) {
            THIS->updateFreeMem();
        }
    }
}

void TFTView_320x240::ui_event_QrButton(lv_event_t *e)
{
    meshtastic_SharedContact contact{.node_num = THIS->ownNode, .has_user = true, .user = THIS->db.user, .should_ignore = false};

    meshtastic_Data_payload_t payload;
    payload.size = pb_encode_to_bytes(payload.bytes, sizeof(payload.bytes), &meshtastic_SharedContact_msg, &contact);
    std::string base64Https = THIS->pskToBase64(payload.bytes, payload.size);
    for (char &c : base64Https) {
        if (c == '+')
            c = '-';
        else if (c == '/')
            c = '_';
        else if (c == '=')
            c = '\0';
    }
    std::string qr = "https://meshtastic.org/v/#" + base64Https;
    lv_obj_remove_flag(objects.home_show_qr_panel, LV_OBJ_FLAG_HIDDEN);
    THIS->qr = THIS->showQrCode(objects.home_show_qr_panel, qr.c_str());
}

void TFTView_320x240::ui_event_CancelQrButton(lv_event_t *e)
{
    lv_obj_add_flag(objects.home_show_qr_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_delete(THIS->qr);
    THIS->qr = nullptr;
}

void TFTView_320x240::ui_event_BlankScreenButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        if (!M9ScreenLockPolicy::shouldAcceptTimeoutWake(THIS->manualLockSession.isActive()))
            return;
        ILOG_DEBUG("screen unlocked by button");
        screenUnlockRequest = true;
    }
}

void TFTView_320x240::ui_event_message_send(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED)
        lv_obj_send_event(objects.message_input_area, LV_EVENT_READY, nullptr);
}

void TFTView_320x240::ui_event_KeyboardButton(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        uint32_t keyBtnIdx = (unsigned long)e->user_data;
        switch (keyBtnIdx) {
        case 0:
            if (kbdSlideState == eKbdHidden) {
                lv_obj_remove_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
                THIS->showKeyboard(objects.message_input_area);
            } else if (kbdSlideState == eKbdShown) {
                THIS->hideKeyboard(objects.messages_panel);
            }
            return; // continue play animation, don't hide keyboard immediately
        case 1:
            lv_group_focus_obj(objects.settings_user_short_textarea);
            THIS->showKeyboard(objects.settings_user_short_textarea);
            break;
        case 2:
            lv_group_focus_obj(objects.settings_user_long_textarea);
            THIS->showKeyboard(objects.settings_user_long_textarea);
            break;
        case 3:
            lv_group_focus_obj(objects.settings_modify_channel_name_textarea);
            THIS->showKeyboard(objects.settings_modify_channel_name_textarea);
            break;
        case 4:
            lv_group_focus_obj(objects.settings_modify_channel_psk_textarea);
            THIS->showKeyboard(objects.settings_modify_channel_psk_textarea);
            break;
        case 5:
            lv_group_focus_obj(objects.nodes_filter_name_area);
            THIS->showKeyboard(objects.nodes_filter_name_area);
            break;
        case 6:
            lv_group_focus_obj(objects.nodes_hl_name_area);
            THIS->showKeyboard(objects.nodes_hl_name_area);
            break;
        case 7:
            lv_group_focus_obj(objects.settings_screen_lock_password_textarea);
            THIS->showKeyboard(objects.settings_screen_lock_password_textarea);
            break;
        case 8:
            lv_group_focus_obj(objects.settings_wifi_ssid_textarea);
            THIS->showKeyboard(objects.settings_wifi_ssid_textarea);
            break;
        case 9:
            lv_group_focus_obj(objects.settings_wifi_password_textarea);
            THIS->showKeyboard(objects.settings_wifi_password_textarea);
            break;
        case 10:
            lv_group_focus_obj(objects.setup_user_short_textarea);
            THIS->showKeyboard(objects.setup_user_short_textarea);
            break;
        case 11:
            lv_group_focus_obj(objects.setup_user_long_textarea);
            THIS->showKeyboard(objects.setup_user_long_textarea);
            break;
        case 12:
            THIS->showKeyboard(objects.map_url_textarea);
            lv_group_focus_obj(objects.map_url_textarea);
            break;
        default:
            ILOG_ERROR("missing keyboard <-> textarea assignment");
        }
        lv_obj_has_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN) ? lv_obj_remove_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN)
                                                              : lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * handle events for virtual keyboard
 */
void TFTView_320x240::ui_event_Keyboard(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_obj_t *kb = lv_event_get_target_obj(e);
        uint32_t btn_id = lv_keyboard_get_selected_button(kb);

        switch (btn_id) {
        case 22: { // enter (filtered out by one-liner text input area, so we replace it)
            // lv_obj_t *ta = lv_keyboard_get_textarea(kb);
            // lv_textarea_add_char(ta, ' ');
            // lv_textarea_add_char(ta, CR_REPLACEMENT);
            break;
        }
        case 35: { // keyboard
            lv_keyboard_set_popovers(objects.keyboard, !lv_keyboard_get_popovers(kb));
            break;
        }
        case 36: { // left
            break;
        }
        case 38: { // right
            break;
        }
        case 39: { // checkmark
            if (THIS->activePanel == objects.messages_panel) {
                THIS->hideKeyboard(objects.messages_panel);
            } else {
                lv_obj_add_flag(kb, LV_OBJ_FLAG_HIDDEN);
            }
            lv_group_focus_obj(objects.message_input_area);
            break;
        }
        default:
            break;
            // const char *txt = lv_keyboard_get_button_text(kb, btn_id);
        }
    } else if (event_code == LV_EVENT_KEY) {
        const void *param = lv_event_get_param(e);
        if (!param)
            return;
        uint32_t key = *(const uint32_t *)param;
        kbdWrapRow(lv_event_get_target_obj(e), key);
        if (key == LV_KEY_ESC && THIS->activePanel == objects.messages_panel) {
            // Escape from the software keyboard leaves the composer in place
            // and preserves its draft; a later Back press can leave the thread.
            if (THIS->kbdSlideState == eKbdSliding)
                THIS->resetKeyboardSlide();
            else if (THIS->kbdSlideState == eKbdShown)
                THIS->hideKeyboard(objects.messages_panel);
            else
                lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
            if (THIS->messageSendButton)
                lv_group_focus_obj(THIS->messageSendButton);
            input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
            input_policy::InputContextState::instance().setEditMode(false);
            input_policy::InputContextState::instance().setCanLeaveEditMode(false);
            lv_event_stop_processing(e);
            return;
        }
        // consume keyboard direction presses, do not pass to screen handler
        if (key != LV_KEY_ESC) {
            lv_event_stop_processing(e);
            return;
        }
    }
}

void TFTView_320x240::ui_event_message_ready(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    ILOG_DEBUG("ui_event_message_ready: event_code=%d", event_code);
    if (event_code == LV_EVENT_FOCUSED) {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::TextEdit);
        input_policy::InputContextState::instance().setEditMode(true);
        input_policy::InputContextState::instance().setCanLeaveEditMode(true);
        return;
    }

    if (event_code == LV_EVENT_DEFOCUSED || event_code == LV_EVENT_LEAVE || event_code == LV_EVENT_CANCEL) {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
        input_policy::InputContextState::instance().setEditMode(false);
        input_policy::InputContextState::instance().setCanLeaveEditMode(false);
        return;
    }
#ifdef ARCH_PORTDUINO
    if (event_code == LV_EVENT_KEY) {
        // LVGL's X11 driver maps only keypad enter to LV_KEY_ENTER; the main Return
        // key arrives as raw '\r' and is silently dropped by the one-line textarea.
        // Treat it as ready-to-send so a physical Enter submits the message.
        uint32_t *key = (uint32_t *)lv_event_get_param(e);
        if (!key || *key != '\r')
            return;
        event_code = LV_EVENT_READY;
    }
#else
    if (event_code == LV_EVENT_KEY) {
        // do not forward keyboard left/right presses to screen handler, they are handled by the keyboard itself
        // only forware LV_KEY_ESC to screen handler
        uint32_t *key = (uint32_t *)lv_event_get_param(e);
        if (!key || *key != LV_KEY_ESC)
            lv_event_stop_processing(e);
    }
#endif

    if (event_code == LV_EVENT_READY) {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
        input_policy::InputContextState::instance().setEditMode(false);
        input_policy::InputContextState::instance().setCanLeaveEditMode(false);

        char *txt = (char *)lv_textarea_get_text(objects.message_input_area);
        uint32_t len = strlen(txt);
        if (len) {
            if (txt[len - 1] == ' ') { // use space+return combo to start new line in same message
                lv_textarea_add_char(objects.message_input_area, CR_REPLACEMENT);
            } else {
                THIS->handleAddMessage(txt);
                lv_textarea_set_text(objects.message_input_area, "");
                THIS->hideKeyboard(objects.messages_panel);
                lv_group_focus_obj(objects.message_input_area);
            }
        }
    }
}

void TFTView_320x240::ui_event_quick_chat_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED || event_code == LV_EVENT_LONG_PRESSED) {
        lv_obj_add_flag(objects.quick_chat_tab_view, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *btn = lv_event_get_target_obj(e);
        if (btn && btn->spec_attr && btn->spec_attr->children[0]) {
            char *quickMsg = lv_label_get_text(btn->spec_attr->children[0]);
            lv_textarea_add_text(objects.message_input_area, quickMsg);
        }
        if (event_code == LV_EVENT_LONG_PRESSED) {
            lv_obj_send_event(objects.message_input_area, LV_EVENT_READY, nullptr);
            lv_event_stop_processing(e);
        }
        lv_group_focus_obj(objects.message_input_area);
    }
}

void TFTView_320x240::ui_event_textarea_edit_mode(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);

    if (event_code == LV_EVENT_FOCUSED) {
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::TextEdit);
        input_policy::InputContextState::instance().setEditMode(true);
        input_policy::InputContextState::instance().setCanLeaveEditMode(true);
    } else if (event_code == LV_EVENT_DEFOCUSED || event_code == LV_EVENT_LEAVE || event_code == LV_EVENT_READY ||
               event_code == LV_EVENT_CANCEL) {
        // Only reset when still on the messages panel. When switching to another panel,
        // activePanel is already updated before DEFOCUSED fires, so this prevents the
        // new panel's semantic (e.g. Map) from being overwritten.
        if (THIS->activePanel == objects.messages_panel) {
            input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
            input_policy::InputContextState::instance().setEditMode(false);
            input_policy::InputContextState::instance().setCanLeaveEditMode(false);
        }
    }
}

// basic settings buttons

void TFTView_320x240::ui_event_user_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        lv_textarea_set_text(objects.settings_user_short_textarea, THIS->db.short_name);
        lv_textarea_set_text(objects.settings_user_long_textarea, THIS->db.long_name);
        lv_obj_clear_flag(objects.settings_username_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_user_short_textarea);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eUsername;
    }
}

void TFTView_320x240::ui_event_role_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone && THIS->db.config.has_device) {
        lv_dropdown_set_selected(objects.settings_device_role_dropdown, THIS->role2val(THIS->db.config.device.role));
        lv_obj_clear_flag(objects.settings_device_role_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_device_role_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eDeviceRole;
    }
}

void TFTView_320x240::ui_event_region_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone && THIS->db.config.has_lora) {
        lv_dropdown_set_selected(objects.settings_region_dropdown, THIS->region2val(THIS->db.config.lora.region));
        lv_obj_clear_flag(objects.settings_region_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_region_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eRegion;
    }
}

void TFTView_320x240::ui_event_preset_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone && THIS->db.config.lora.use_preset) {
        THIS->activeSettings = eModemPreset;
        lv_dropdown_set_selected(objects.settings_modem_preset_dropdown, THIS->preset2val(THIS->db.config.lora.modem_preset));

        char buf[60];
        sprintf(buf, _("FrequencySlot: %d (%g MHz)"), THIS->db.config.lora.channel_num,
                LoRaPresets::getRadioFreq(THIS->db.config.lora.region, THIS->db.config.lora.modem_preset,
                                          THIS->db.config.lora.channel_num));
        lv_label_set_text(objects.frequency_slot_label, buf);

        uint32_t numChannels = LoRaPresets::getNumChannels(THIS->db.config.lora.region, THIS->db.config.lora.modem_preset);
        lv_slider_set_range(objects.frequency_slot_slider, 1, numChannels);
        lv_slider_set_value(objects.frequency_slot_slider, THIS->db.config.lora.channel_num, LV_ANIM_OFF);

        lv_obj_clear_flag(objects.settings_modem_preset_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_modem_preset_dropdown);
        THIS->disablePanel(objects.controller_panel);
    }
}

void TFTView_320x240::ui_event_wifi_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->db.config.has_network && THIS->activeSettings == eNone) {
        lv_textarea_set_text(objects.settings_wifi_ssid_textarea, THIS->db.config.network.wifi_ssid);
        lv_textarea_set_text(objects.settings_wifi_password_textarea, THIS->db.config.network.wifi_psk);
        lv_obj_clear_flag(objects.settings_wifi_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_wifi_ssid_textarea);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eWifi;
    }
}

void TFTView_320x240::ui_event_language_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        lv_dropdown_set_selected(objects.settings_language_dropdown,
                                 static_cast<uint32_t>(THIS->language2val(THIS->db.uiConfig.language)));
        lv_obj_clear_flag(objects.settings_language_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_language_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eLanguage;
    }
}

void TFTView_320x240::ui_event_channel_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        // primary channel is not necessarily channel[0], setup ui with primary on top
        int pos = 1;
        for (int i = 0; i < c_max_channels; i++) {
            meshtastic_Channel &ch = THIS->db.channel[i];
            if (ch.has_settings && ch.role != meshtastic_Channel_Role_DISABLED) {
                const char *channelName = ch.settings.name;
                if (ch.settings.name[0] == '\0' && ch.settings.psk.size == 1 && ch.settings.psk.bytes[0] == 0x01) {
                    channelName = LoRaPresets::modemPresetToString(THIS->db.config.lora.modem_preset);
                }
                if (ch.role == meshtastic_Channel_Role_PRIMARY) {
                    THIS->ch_label[0]->user_data = (void *)i;
                    lv_label_set_text(THIS->ch_label[0], channelName);
                } else {
                    THIS->ch_label[pos]->user_data = (void *)i;
                    lv_label_set_text(THIS->ch_label[pos++], channelName);
                }
            }
        }
        for (int i = pos; i < c_max_channels; i++) {
            THIS->ch_label[i]->user_data = (void *)-1;
            lv_label_set_text(THIS->ch_label[i], _("<unset>"));
        }
        lv_obj_clear_flag(objects.settings_channel_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_channel0_button);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eChannel;

        // create scratch channels to store temporary changes until cancelled or applied
        THIS->channel_scratch = new meshtastic_Channel[c_max_channels];
        for (int i = 0; i < c_max_channels; i++) {
            THIS->channel_scratch[i] = THIS->db.channel[i];
        }
    }
}

void TFTView_320x240::ui_event_brightness_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        char buf[20];
        uint32_t brightness = round(THIS->db.uiConfig.screen_brightness * 100.0 / 255.0);
        lv_snprintf(buf, sizeof(buf), _("Brightness: %d%%"), brightness);
        lv_label_set_text(objects.settings_brightness_label, buf);
        lv_slider_set_value(objects.brightness_slider, brightness, LV_ANIM_OFF);
        lv_obj_clear_flag(objects.settings_brightness_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.brightness_slider);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eScreenBrightness;
    }
}

void TFTView_320x240::ui_event_theme_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        lv_dropdown_set_selected(objects.settings_theme_dropdown, THIS->db.uiConfig.theme);
        lv_obj_clear_flag(objects.settings_theme_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_theme_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eTheme;
    }
}

void TFTView_320x240::ui_event_calibration_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_screen_load_anim(objects.calibration_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    }
}

void TFTView_320x240::ui_event_timeout_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        uint32_t timeout = THIS->db.uiConfig.screen_timeout;
        char buf[32];
        if (timeout == 0)
            lv_snprintf(buf, sizeof(buf), _("Timeout: off"));
        else
            lv_snprintf(buf, sizeof(buf), _("Timeout: %ds"), timeout);
        lv_label_set_text(objects.settings_screen_timeout_label, buf);
        lv_obj_clear_flag(objects.settings_screen_timeout_panel, LV_OBJ_FLAG_HIDDEN);
        lv_slider_set_value(objects.screen_timeout_slider, timeout, LV_ANIM_OFF);
        lv_group_focus_obj(objects.screen_timeout_slider);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eScreenTimeout;
    }
}

void TFTView_320x240::ui_event_screen_lock_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        char buf[10];
        lv_snprintf(buf, 7, "%06d", THIS->db.uiConfig.pin_code);
        lv_textarea_set_text(objects.settings_screen_lock_password_textarea, buf);
        if (THIS->db.uiConfig.screen_lock) {
            lv_obj_add_state(objects.settings_screen_lock_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(objects.settings_screen_lock_switch, LV_STATE_CHECKED);
        }
        if (THIS->db.uiConfig.settings_lock) {
            lv_obj_add_state(objects.settings_settings_lock_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(objects.settings_settings_lock_switch, LV_STATE_CHECKED);
        }

        lv_obj_clear_flag(objects.settings_screen_lock_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_screen_lock_switch);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eScreenLock;
    }
}

void TFTView_320x240::ui_event_input_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        std::vector<std::string> ptr_events = THIS->inputdriver->getPointerDevices();
        std::string ptr_dropdown = _("none");
        for (std::string &s : ptr_events) {
            ptr_dropdown += '\n' + s;
        }
        lv_dropdown_set_options(objects.settings_mouse_input_dropdown, ptr_dropdown.c_str());
        std::string current_ptr = THIS->inputdriver->getCurrentPointerDevice();
        uint32_t ptrOption = lv_dropdown_get_option_index(objects.settings_mouse_input_dropdown, current_ptr.c_str());
        lv_dropdown_set_selected(objects.settings_mouse_input_dropdown, ptrOption);

        std::vector<std::string> kbd_events = THIS->inputdriver->getKeyboardDevices();
        std::string kbd_dropdown = _("none");
        for (std::string &s : kbd_events) {
            kbd_dropdown += '\n' + s;
        }
        lv_dropdown_set_options(objects.settings_keyboard_input_dropdown, kbd_dropdown.c_str());
        std::string current_kbd = THIS->inputdriver->getCurrentKeyboardDevice();
        uint32_t kbdOption = lv_dropdown_get_option_index(objects.settings_keyboard_input_dropdown, current_kbd.c_str());
        lv_dropdown_set_selected(objects.settings_keyboard_input_dropdown, kbdOption);

        lv_dropdown_get_selected_str(objects.settings_keyboard_input_dropdown, THIS->old_val1_scratch, sizeof(old_val1_scratch));
        lv_dropdown_get_selected_str(objects.settings_mouse_input_dropdown, THIS->old_val2_scratch, sizeof(old_val2_scratch));

        lv_obj_clear_flag(objects.settings_input_control_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_mouse_input_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eInputControl;
    }
}

void TFTView_320x240::ui_event_alert_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone && THIS->db.module_config.has_external_notification) {
        bool alert_enabled = THIS->db.module_config.external_notification.alert_message_buzzer &&
                             THIS->db.module_config.external_notification.enabled && THIS->db.uiConfig.alert_enabled;
        if (alert_enabled) {
            lv_obj_add_state(objects.settings_alert_buzzer_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(objects.settings_alert_buzzer_switch, LV_STATE_CHECKED);
        }
        // populate dropdown
        if (lv_dropdown_get_option_count(objects.settings_ringtone_dropdown) <= 1) {
            for (int i = 2; i < numRingtones; i++) {
                lv_dropdown_add_option(objects.settings_ringtone_dropdown, ringtone[i].name, i);
            }
        }

        lv_dropdown_set_selected(objects.settings_ringtone_dropdown, THIS->db.uiConfig.ring_tone_id - 1);
        lv_obj_clear_flag(objects.settings_alert_buzzer_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_alert_buzzer_switch);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eAlertBuzzer;
    }
}

void TFTView_320x240::ui_event_ringtone_preview(lv_event_t *e)
{
#ifdef ELECROW_ThinkNode_M9
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED && meshflow_preview_ringtone) {
        const uint32_t tone = lv_dropdown_get_selected(objects.settings_ringtone_dropdown) + 1;
        if (tone < static_cast<uint32_t>(numRingtones))
            meshflow_preview_ringtone(ringtone[tone].rtttl);
    }
#else
    (void)e;
#endif
}

// backup & restore
void TFTView_320x240::ui_event_backup_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        lv_obj_clear_flag(objects.settings_backup_restore_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_backup_restore_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eBackupRestore;
    }
}

// configuration reset
void TFTView_320x240::ui_event_reset_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        lv_obj_clear_flag(objects.settings_reset_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_reset_dropdown);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eReset;
    }
}

// reboot / shutdown
void TFTView_320x240::ui_event_reboot_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        lv_obj_remove_flag(objects.boot_logo_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.bluetooth_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.boot_logo_arc, LV_OBJ_FLAG_HIDDEN);
        lv_screen_load_anim(objects.boot_screen, LV_SCR_LOAD_ANIM_FADE_IN, 1000, 0, false);
        lv_obj_clear_flag(objects.reboot_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.cancel_reboot_button);
        THIS->disablePanel(objects.controller_panel);
        THIS->disablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eReboot;
    }
}

void TFTView_320x240::ui_event_about_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eNone) {
        THIS->ui_set_active(objects.settings_button, objects.settings_about_panel, objects.top_about_panel);
    }
}

void TFTView_320x240::ui_event_device_reboot_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        THIS->controller->requestReboot(5, THIS->ownNode);
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 4000, 1000, false);
        lv_obj_add_flag(objects.reboot_panel, LV_OBJ_FLAG_HIDDEN);
        if (THIS->controller->isStandalone()) {
            lv_timer_create(timer_event_reboot, 4000, NULL);
        }
    }
}

void TFTView_320x240::ui_event_device_progmode_button(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }

        meshtastic_Config_NetworkConfig &network = THIS->db.config.network;
        if (network.wifi_enabled) {
            network.wifi_enabled = false;
            THIS->controller->sendConfig(meshtastic_Config_NetworkConfig{network});
        }
        meshtastic_Config_BluetoothConfig &bluetooth = THIS->db.config.bluetooth;
        bluetooth.mode = meshtastic_Config_BluetoothConfig_PairingMode_FIXED_PIN;
        bluetooth.fixed_pin = random(100000, 999999);
        bluetooth.enabled = true;
        THIS->controller->sendConfig(meshtastic_Config_BluetoothConfig{bluetooth}, THIS->ownNode);
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 4000, 1000, false);
        lv_obj_add_flag(objects.reboot_panel, LV_OBJ_FLAG_HIDDEN);
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        if (!THIS->controller->isStandalone()) {
#if defined(HAS_SCREEN) && HAS_SCREEN == 1
            ignoreClicked = true;
            // open dialog
            lv_obj_remove_flag(objects.settings_reboot_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.settings_reboot_panel);
            THIS->activeSettings = eDisplayMode;
#endif
        }
    }
}

void TFTView_320x240::ui_event_device_shutdown_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        THIS->controller->requestShutdown(5, THIS->ownNode);
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 4000, 1000, false);
        lv_obj_add_flag(objects.reboot_panel, LV_OBJ_FLAG_HIDDEN);
        if (THIS->controller->isStandalone()) {
            lv_timer_create(timer_event_shutdown, 4000, NULL);
        }
    }
}

void TFTView_320x240::ui_event_device_cancel_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        lv_obj_add_flag(objects.reboot_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.settings_reboot_panel, LV_OBJ_FLAG_HIDDEN);
        THIS->enablePanel(objects.controller_panel);
        THIS->enablePanel(objects.tab_page_basic_settings);
        lv_group_focus_obj(objects.basic_settings_reboot_button);
        THIS->activeSettings = eNone;
    }
}

void TFTView_320x240::ui_event_modify_channel(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && THIS->activeSettings == eChannel) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        uint32_t btn_id = (unsigned long)e->user_data;
        int8_t ch = (signed long)THIS->ch_label[btn_id]->user_data;
        if (ch != -1) {
            meshtastic_ChannelSettings_psk_t &psk = THIS->channel_scratch[ch].settings.psk;
            std::string base64 = THIS->pskToBase64(psk.bytes, psk.size);
            lv_textarea_set_text(objects.settings_modify_channel_psk_textarea, base64.c_str());
            lv_textarea_set_text(objects.settings_modify_channel_name_textarea, THIS->channel_scratch[ch].settings.name);
            objects.settings_modify_channel_name_textarea->user_data = (void *)btn_id;
        } else {
            for (int i = 0; i < c_max_channels; i++) {
                if (THIS->channel_scratch[i].role == meshtastic_Channel_Role_DISABLED) {
                    // the first created channel is PRIMARY
                    bool found = false;
                    for (int j = 0; j < c_max_channels; j++) {
                        if (THIS->channel_scratch[j].role == meshtastic_Channel_Role_PRIMARY) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        THIS->channel_scratch[i].role = meshtastic_Channel_Role_PRIMARY;
                        if (i == 0) {
                            btn_id = 0; // place on top
                        } else {
                            // FIXME: swap ids as in long press
                            ILOG_ERROR("node does not have primary channel!");
                        }
                    } else
                        THIS->channel_scratch[i].role = meshtastic_Channel_Role_SECONDARY;

                    lv_textarea_set_text(objects.settings_modify_channel_psk_textarea, "");
                    lv_textarea_set_text(objects.settings_modify_channel_name_textarea, "");
                    THIS->ch_label[btn_id]->user_data = (void *)i;
                    objects.settings_modify_channel_name_textarea->user_data = (void *)btn_id;
                    break;
                }
            }
        }

        THIS->disablePanel(objects.settings_channel_panel);
        lv_obj_clear_flag(objects.settings_modify_channel_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.settings_modify_channel_name_textarea);
        THIS->activeSettings = eModifyChannel;
    }
#if 0 // TODO: simple swap not allowed: primary channel must be id 0
    else if (event_code == LV_EVENT_LONG_PRESSED && THIS->activeSettings == eChannel) {
        ignoreClicked = true;
        // make channel primary on long press; swap with current primary (role, id and name)
        uint8_t btn_id = (uint8_t)(unsigned long)e->user_data;
        int8_t ch = (signed long)THIS->ch_label[btn_id]->user_data;
        if (btn_id != 0 && ch != -1) {
            int32_t primary_id = (signed long)THIS->ch_label[0]->user_data;
            THIS->channel_scratch[primary_id].role = meshtastic_Channel_Role_SECONDARY;
            THIS->channel_scratch[ch].role = meshtastic_Channel_Role_PRIMARY;
            THIS->ch_label[0]->user_data = (void *)(uint32_t)ch;
            THIS->ch_label[btn_id]->user_data = (void *)primary_id;
            lv_label_set_text(THIS->ch_label[0], THIS->channel_scratch[ch].settings.name);
            lv_label_set_text(THIS->ch_label[btn_id], THIS->channel_scratch[primary_id].settings.name);
        }
    }
#endif
}

void TFTView_320x240::ui_event_generate_psk(lv_event_t *e)
{
    std::string base64 = lv_textarea_get_text(objects.settings_modify_channel_psk_textarea);
    if (base64.size() == 0 || THIS->qr) {
        meshtastic_ChannelSettings_psk_t psk{.size = 32};
        std::mt19937 generator(millis() + psk.bytes[7]); // Mersenne Twister number generator
        for (int i = 0; i < 8; i++) {
            int r = generator();
            memcpy(&psk.bytes[i * 4], &r, 4);
        }
        base64 = THIS->pskToBase64(psk.bytes, psk.size);
        lv_textarea_set_text(objects.settings_modify_channel_psk_textarea, base64.c_str());
    }

    std::string base64Https = base64;
    for (char &c : base64Https) {
        if (c == '+')
            c = '-';
        else if (c == '/')
            c = '_';
        else if (c == '=')
            c = '\0'; // remove paddings at the end of the url
    }
    std::string qr = "https://meshtastic.org/e/#" + base64Https;
    lv_obj_remove_flag(objects.settings_modify_channel_qr_panel, LV_OBJ_FLAG_HIDDEN);
    THIS->qr = THIS->showQrCode(objects.settings_modify_channel_qr_panel, qr.c_str());
    lv_obj_add_state(objects.keyboard_button_3, LV_STATE_DISABLED);
    lv_obj_add_state(objects.keyboard_button_4, LV_STATE_DISABLED);
}

void TFTView_320x240::ui_event_qr_code(lv_event_t *e)
{
    lv_obj_remove_state(objects.keyboard_button_3, LV_STATE_DISABLED);
    lv_obj_remove_state(objects.keyboard_button_4, LV_STATE_DISABLED);
    lv_obj_add_flag(objects.settings_modify_channel_qr_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_delete(THIS->qr);
    THIS->qr = nullptr;
}

void TFTView_320x240::ui_event_delete_channel(lv_event_t *e)
{
    lv_textarea_set_text(objects.settings_modify_channel_psk_textarea, "");
    lv_textarea_set_text(objects.settings_modify_channel_name_textarea, "");
}

void TFTView_320x240::ui_event_calibration_screen_loaded(lv_event_t *e)
{
    uint16_t *parameters = (uint16_t *)THIS->db.uiConfig.calibration_data.bytes;
    memset(parameters, 0, 16); // clear all calibration data
    bool done = THIS->displaydriver->calibrate(parameters);
    THIS->db.uiConfig.calibration_data.size = 16;
    char buf[32];
    lv_snprintf(buf, sizeof(buf), _("Screen Calibration: %s"), done ? _("done") : _("default"));
    lv_label_set_text(objects.basic_settings_calibration_label, buf);
    lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_FADE_ON, 200, 0, false);
    THIS->controller->storeUIConfig(THIS->db.uiConfig);
}

void TFTView_320x240::ui_event_pin_screen_button(lv_event_t *e)
{
    static const char *hidden[7] = {"o o o o o o", "* o o o o o", "* * o o o o", "* * * o o o",
                                    "* * * * o o", "* * * * * o", "* * * * * *"};
    static char pinEntered[7]{};

    auto unlockScreen = []() {
        pinKeys = 0;
        screenLocked = false;
        lv_obj_clear_flag(objects.tab_page_basic_settings, LV_OBJ_FLAG_HIDDEN);
        lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_FADE_IN, 100, 0, false);
        lv_label_set_text(objects.lock_screen_digits_label, hidden[pinKeys]);
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
#ifdef ELECROW_ThinkNode_M9
        THIS->restoreM9InputAfterWake();
#endif
        if (objects.nodes_panel && THIS->activePanel == objects.nodes_panel) {
            THIS->reconcileVirtualNodeListInputGroup(true);
        }
    };

    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED && lv_scr_act() == objects.lock_screen) {
        lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
        uint32_t id = lv_buttonmatrix_get_selected_button(obj);
        const char *key = lv_buttonmatrix_get_button_text(obj, id);
        switch (*key) {
        case 'X': {
            pinKeys = 0;
            lv_label_set_text(objects.lock_screen_digits_label, hidden[pinKeys]);
            if (!screenLocked) {
                lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_FADE_IN, 100, 0, false);
            } else {
                // TODO: init screen saver
            }
            break;
        }
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9': {
            if (pinKeys < 6) {
                pinEntered[pinKeys++] = *key;
                lv_label_set_text(objects.lock_screen_digits_label, hidden[pinKeys]);

                char buf[10];
                lv_snprintf(buf, 7, "%06d", THIS->db.uiConfig.pin_code);
                if (pinKeys == 6 && strcmp(pinEntered, buf) == 0) {
                    unlockScreen();
                }
            }
            break;
        }
        case 'D': {
            if (pinKeys > 0) {
                pinEntered[--pinKeys] = '\0';
                lv_label_set_text(objects.lock_screen_digits_label, hidden[pinKeys]);
            }
            break;
        }
        default:
            break;
        }
    } else if (event_code == LV_EVENT_KEY) {
        uint32_t key = lv_event_get_key(e);
        if (key >= '0' && key <= '9') {
            if (pinKeys < 6) {
                pinEntered[pinKeys++] = (char)key;
                lv_label_set_text(objects.lock_screen_digits_label, hidden[pinKeys]);

                char buf[10];
                lv_snprintf(buf, 7, "%06d", THIS->db.uiConfig.pin_code);
                if (pinKeys == 6 && strcmp(pinEntered, buf) == 0) {
                    unlockScreen();
                }
            }
        } else if (key == LV_KEY_UP || key == LV_KEY_DOWN || key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
            uint32_t cur = lv_buttonmatrix_get_selected_button(objects.screen_lock_button_matrix);
            if (cur == LV_BUTTONMATRIX_BUTTON_NONE)
                cur = 0;
            int32_t target = (int32_t)cur;
            if (key == LV_KEY_UP)
                target -= 3;
            else if (key == LV_KEY_DOWN)
                target += 3;
            else if (key == LV_KEY_LEFT)
                target -= 1;
            else if (key == LV_KEY_RIGHT)
                target += 1;
            if (target >= 0 && target <= 11) {
                lv_buttonmatrix_set_selected_button(objects.screen_lock_button_matrix, (uint32_t)target);
            }
            lv_event_stop_processing(e); // prevent LVGL's native prev/next handler
        } else if (key == LV_KEY_BACKSPACE) {
            if (pinKeys > 0) {
                pinEntered[--pinKeys] = '\0';
                lv_label_set_text(objects.lock_screen_digits_label, hidden[pinKeys]);
            }
        }
    }
}

void TFTView_320x240::ui_event_backup_restore_radio_button(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_obj_remove_state(objects.settings_backup_checkbox, LV_STATE_CHECKED);
        lv_obj_remove_state(objects.settings_restore_checkbox, LV_STATE_CHECKED);
        lv_obj_add_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
    }
}

void TFTView_320x240::ui_event_zoomSlider(lv_event_t *e)
{
    THIS->map->setZoom(lv_slider_get_value(objects.zoom_slider));
    THIS->updateLocationMap(THIS->map->getObjectsOnMap());
}

void TFTView_320x240::ui_event_zoomIn(lv_event_t *e)
{
    THIS->map->setZoom(MapTileSettings::getZoomLevel() + 1);
    THIS->updateLocationMap(THIS->map->getObjectsOnMap());
}

void TFTView_320x240::ui_event_zoomOut(lv_event_t *e)
{
    THIS->map->setZoom(MapTileSettings::getZoomLevel() - 1);
    THIS->updateLocationMap(THIS->map->getObjectsOnMap());
}

/**
 * Two-finger pinch/spread: one zoom level per PINCH_ZOOM_STEP change of the finger distance
 */
void TFTView_320x240::ui_event_mapPinch(lv_event_t *e)
{
#if LV_USE_GESTURE_RECOGNITION
    static int applied = 0; // levels already zoomed during the ongoing pinch
    lv_indev_gesture_state_t state = lv_event_get_gesture_state(e, LV_INDEV_GESTURE_PINCH);
    float scale = lv_event_get_pinch_scale(e);
    if (!THIS->map || scale <= 0.0f)
        return;

    int levels = (int)floorf(fabsf(logf(scale)) / logf(PINCH_ZOOM_STEP));
    if (scale < 1.0f)
        levels = -levels;

    bool ended = state == LV_INDEV_GESTURE_STATE_ENDED;
#ifdef DEBUG_TOUCH_GESTURE
    ILOG_DEBUG("mapPinch state=%d scale=%.2f levels=%d applied=%d zoom=%d redrawComplete=%d", state, scale, levels, applied,
               MapTileSettings::getZoomLevel(), THIS->map->redrawComplete());
#endif
    if (levels != applied && (ended || THIS->map->redrawComplete())) {
        THIS->map->setZoom(MapTileSettings::getZoomLevel() + levels - applied);
        THIS->updateLocationMap(THIS->map->getObjectsOnMap());
        applied = levels;
    }
    if (ended) {
        applied = 0;
        // swallow the click the release would otherwise send to the first finger's object
        lv_indev_reset((lv_indev_t *)lv_event_get_param(e), NULL);
    }
#endif
}

void TFTView_320x240::ui_event_lockGps(lv_event_t *e)
{
    bool gpsLocked = lv_obj_has_state(objects.gps_lock_button, LV_STATE_CHECKED);
    THIS->map->setLocked(gpsLocked);
    THIS->db.uiConfig.map_data.follow_gps = gpsLocked;
    THIS->controller->storeUIConfig(THIS->db.uiConfig);
}

void TFTView_320x240::ui_event_mapBrightnessSlider(lv_event_t *e)
{
    uint32_t br = lv_slider_get_value(objects.map_brightness_slider);
    lv_obj_set_style_bg_color(objects.map_panel, lv_color_make(br, br, br),
                              (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_color(objects.raw_map_panel, lv_color_make(br, br, br),
                              (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
}

void TFTView_320x240::ui_event_mapContrastSlider(lv_event_t *e)
{
    uint32_t ct = lv_slider_get_value(objects.map_contrast_slider);
    lv_obj_set_style_opa(objects.raw_map_panel, ct, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
}

void TFTView_320x240::ui_event_map_style_dropdown(lv_event_t *e)
{
    char style[MapTileSettings::TILE_STYLE_SIZE];
    lv_dropdown_get_selected_str(objects.map_style_dropdown, style, sizeof(style));
    if (strcmp(style, THIS->db.uiConfig.map_data.style) != 0) {
        strcpy(THIS->db.uiConfig.map_data.style, style);
        MapTileSettings::setTileStyle(THIS->db.uiConfig.map_data.style);
        std::string url = THIS->setUrlProvider(THIS->db.uiConfig.map_data.style);
        MapTileSettings::setSaveOK(!url.empty()); // enable SD save if .url exists
        THIS->showUrlInputArea(false);
        THIS->controller->storeUIConfig(THIS->db.uiConfig);
        lv_obj_add_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN);
        THIS->map->forceRedraw();
    } else {
        // copy current url template into textarea for editing
        THIS->showUrlInputArea(true);
        std::string url =
            THIS->storage ? MapStorage::getUrlProvider(*THIS->storage, MapTileSettings::getPrefix(), style) : std::string();
        lv_textarea_set_text(objects.map_url_textarea, url.c_str());
        lv_group_focus_obj(objects.map_url_textarea);
    }
}

void TFTView_320x240::ui_event_map_url_dropdown(lv_event_t *e)
{
    const auto code = lv_event_get_code(e);
    const bool editCurrent = code == LV_EVENT_LONG_PRESSED;
    char url[128];
    lv_dropdown_get_selected_str(objects.map_url_dropdown, url, sizeof(url));
    const bool unset = strcmp(url, _(URL_UNSET)) == 0;
    if (code == LV_EVENT_SHORT_CLICKED && (!unset || lv_dropdown_get_option_count(objects.map_url_dropdown) > 1))
        return;
    if (editCurrent || unset) {
        const std::string currentUrl = unset ? std::string() : TileProvider::url();
        lv_dropdown_close(objects.map_url_dropdown);
        if (auto *indev = lv_indev_get_act())
            lv_indev_wait_release(indev);
        lv_textarea_set_text(objects.map_url_textarea, currentUrl.c_str());
        lv_obj_set_style_border_color(objects.map_url_textarea, lv_color_hex(0xe0e0e0), LV_PART_MAIN | LV_STATE_DEFAULT);
        THIS->showUrlInputArea(true);
        THIS->setInputGroup(THIS->defaultPanelGroup);
        lv_group_focus_obj(objects.map_url_textarea);
    } else {
        uint32_t urlId = lv_dropdown_get_selected(objects.map_url_dropdown);
        TileProvider::selectTemplate(urlId);
        if (strcmp(url, "OpenStreetMap") == 0 && THIS->storage) {
            // Reuse the URL editor's persistent save path without requiring braces from the keyboard.
            lv_textarea_set_text(objects.map_url_textarea, TileProvider::url().c_str());
            THIS->showUrlInputArea(true);
            THIS->setInputGroup(THIS->defaultPanelGroup);
            lv_group_focus_obj(objects.map_url_textarea);
            lv_obj_send_event(objects.map_url_textarea, LV_EVENT_READY, nullptr);
            return;
        }
        MapTileSettings::setSaveOK(false);
        lv_obj_add_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN);
        THIS->attribution(TileProvider::url());
        THIS->map->forceRedraw();
    }
}

/**
 * Check if url template is valid
 */
void TFTView_320x240::ui_event_map_url_textarea(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_KEY) {
        uint32_t *key = (uint32_t *)lv_event_get_param(e);
        if (!key || *key != '\r')
            return;
        event_code = LV_EVENT_READY;
    }
    if (event_code == LV_EVENT_READY) {
        std::string url = lv_textarea_get_text(objects.map_url_textarea);
        if (!url.empty()) {
            bool urlOk = (url.find("https://") == 0 || url.find("http://") == 0) && url.find("{x}") != std::string::npos &&
                         url.find("{y}") != std::string::npos && url.find("{z}") != std::string::npos;

            if (urlOk) {
                ILOG_DEBUG("using user url template: %s", url.c_str());
                std::string defaultStyle = "default";
                char style[40];
                lv_dropdown_get_selected_str(objects.map_style_dropdown, style, sizeof(style));
                if (strlen(style) > 0) {
                    defaultStyle = style;
                }
                char tileDir[MapTileSettings::TILE_STYLE_SIZE];
                MapTileSettings::styleToDir(defaultStyle.c_str(), tileDir, sizeof(tileDir));
                defaultStyle = tileDir;
                if (!THIS->storage || !MapStorage::setUrlProvider(*THIS->storage, MapTileSettings::getPrefix(),
                                                                 defaultStyle.c_str(), url.c_str())) {
                    ILOG_ERROR("failed to save map URL template");
                    lv_obj_set_style_border_color(objects.map_url_textarea, (Themes::get() == Themes::eLight ? lv_color_hex(0xb00020) : colorRed), LV_PART_MAIN | LV_STATE_DEFAULT);
                    return;
                }
                lv_obj_set_style_border_color(objects.map_url_textarea, (Themes::get() == Themes::eLight ? lv_color_hex(0x003b70) : colorBlueGreen), LV_PART_MAIN | LV_STATE_DEFAULT);
                int entry = TileProvider::addTemplate("URL: " + defaultStyle, url);
                TileProvider::selectTemplate(entry);
                auto providers = TileProvider::providers();
                lv_dropdown_set_options(objects.map_url_dropdown, providers.c_str());
                lv_dropdown_set_selected(objects.map_url_dropdown, entry);
                THIS->showUrlInputArea(false);
                MapTileSettings::setSaveOK(true);
                lv_obj_add_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
                THIS->map->forceRedraw();
                THIS->attribution(url);
            } else {
                ILOG_WARN("wrong user url: %s", url.c_str());
                lv_obj_set_style_border_color(objects.map_url_textarea, (Themes::get() == Themes::eLight ? lv_color_hex(0xb00020) : colorRed), LV_PART_MAIN | LV_STATE_DEFAULT);
                MapTileSettings::setSaveOK(false);
            }
        } else {
            if (lv_dropdown_get_option_count(objects.map_url_dropdown) > 0) {
                lv_obj_set_style_border_color(objects.map_url_textarea, lv_color_hex(0xe0e0e0), LV_PART_MAIN | LV_STATE_DEFAULT);
                lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
                THIS->showUrlInputArea(false);
            }
        }
    }
}

void TFTView_320x240::ui_event_mapNodeButton(lv_event_t *e)
{
#if LV_USE_GESTURE_RECOGNITION
    if (mapDragged)
        return;
#endif
    // navigate to node in node list
    uint32_t nodeNum = (unsigned long)e->user_data;
    ILOG_DEBUG("map node %08x", nodeNum);
    if (THIS->nodeRecord(nodeNum)) {
        THIS->selectNode(nodeNum);
        THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
        THIS->syncNodeListPresentation();
        if (THIS->virtualNodeList)
            THIS->virtualNodeList->scrollTo(nodeNum, LV_ANIM_ON);
    }
}

void TFTView_320x240::showUrlInputArea(bool show)
{
    if (show) {
        lv_obj_remove_flag(objects.map_url_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.map_url_dropdown, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(objects.map_url_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(objects.map_url_dropdown, LV_OBJ_FLAG_HIDDEN);
        if (lv_group_get_focused(defaultPanelGroup) == objects.map_url_textarea)
            lv_group_focus_obj(objects.map_url_dropdown);
    }
}

void TFTView_320x240::ui_event_chatNodeButton(lv_event_t *e)
{
    uint32_t nodeNum = (unsigned long)e->user_data;
    if (THIS->nodeRecord(nodeNum)) {
        THIS->selectNode(nodeNum);
        THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
        THIS->syncNodeListPresentation();
        if (THIS->virtualNodeList)
            THIS->virtualNodeList->scrollTo(nodeNum, LV_ANIM_ON);
    }
}

void TFTView_320x240::ui_event_positionButton(lv_event_t *e)
{
    // navigate to position in map
    uint32_t nodeNum = (unsigned long)e->user_data;
    const NodePosition position = THIS->nodePosition(nodeNum);
    if (position.hasCoordinates()) {
        THIS->ui_set_active(objects.map_button, objects.map_panel, objects.top_map_panel);
        if (!THIS->map) {
            THIS->loadMap();
        }
        if (THIS->map)
            THIS->map->setScrolledPosition(position.latitude * 1e-7, position.longitude * 1e-7);
    }
}

void TFTView_320x240::ui_screen_event_cb(lv_event_t *e)
{
    if (THIS->activePanel == objects.map_panel) {
#if LV_USE_GESTURE_RECOGNITION
        // the indev's gesture type is sticky; only an attached recognizer marks a multi-touch event
        for (int type = LV_INDEV_GESTURE_PINCH; type < LV_INDEV_GESTURE_CNT; type++) {
            if (lv_event_get_gesture_state(e, (lv_indev_gesture_type_t)type) != LV_INDEV_GESTURE_STATE_NONE) {
                if (type == LV_INDEV_GESTURE_PINCH)
                    ui_event_mapPinch(e);
                return;
            }
        }
        return; // one-finger swipes are handled continuously by ui_event_mapDrag
#endif
        lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
        switch (dir) {
        case LV_DIR_LEFT:
            e->user_data = (void *)6;
            break;
        case LV_DIR_RIGHT:
            e->user_data = (void *)4;
            break;
        case LV_DIR_TOP:
            e->user_data = (void *)2;
            break;
        case LV_DIR_BOTTOM:
            e->user_data = (void *)8;
            break;
        default:
            break;
        }
        ILOG_DEBUG("gesture: %d", (uint16_t)dir);
        THIS->ui_event_arrow(e);
    }
}

void TFTView_320x240::ui_event_arrow(lv_event_t *e)
{
    if (THIS->map && THIS->map->redrawComplete()) {
        uint16_t deltaX = 0;
        uint16_t deltaY = 0;
        ScrollDirection direction = (ScrollDirection)(unsigned long)e->user_data;
        switch (direction) {
        case scrollDownLeft:
            deltaX = 1;
            deltaY = -1;
            break;
        case scrollDown:
            deltaX = 0;
            deltaY = -1;
            break;
        case scrollDownRight:
            deltaX = -1;
            deltaY = -1;
            break;
        case scrollLeft:
            deltaX = 1;
            deltaY = 0;
            break;
        case scrollRight:
            deltaX = -1;
            deltaY = 0;
            break;
        case scrollUpLeft:
            deltaX = 1;
            deltaY = 1;
            break;
        case scrollUp:
            deltaX = 0;
            deltaY = 1;
            break;
        case scrollUpRight:
            deltaX = -1;
            deltaY = 1;
            break;
        default:
            break;
        };
        if (!THIS->map->scroll(deltaX, deltaY))
            THIS->map->forceRedraw();
    }
    THIS->updateLocationMap(THIS->map->getObjectsOnMap());
}

/**
 * Pan the map in steps while a finger drags over it
 */
void TFTView_320x240::ui_event_mapDrag(lv_event_t *e)
{
#if LV_USE_GESTURE_RECOGNITION
    static lv_point_t acc = {0, 0};
    lv_indev_t *indev = lv_indev_active();
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        acc = {0, 0};
        mapDragged = false;
        return;
    }
    if (THIS->activePanel != objects.map_panel || !THIS->map || !indev)
        return;

    lv_area_t area;
    lv_point_t point, vect;
    lv_obj_get_coords(objects.raw_map_panel, &area);
    lv_indev_get_point(indev, &point);
    if (!lv_area_is_point_on(&area, &point, 0))
        return;

    int32_t tileSize = MapTileSettings::getTileSize();
    int32_t stepX = LV_MIN(lv_area_get_width(&area) / MAP_DRAG_FRACTION, tileSize);
    int32_t stepY = LV_MIN(lv_area_get_height(&area) / MAP_DRAG_FRACTION, tileSize);
    lv_indev_get_vect(indev, &vect);
    // bounded so the map does not keep moving after the finger stopped while redraws lag behind
    acc.x = LV_CLAMP(-2 * stepX, acc.x + vect.x, 2 * stepX);
    acc.y = LV_CLAMP(-2 * stepY, acc.y + vect.y, 2 * stepY);

    int16_t dx = acc.x >= stepX ? 1 : (acc.x <= -stepX ? -1 : 0);
    int16_t dy = acc.y >= stepY ? 1 : (acc.y <= -stepY ? -1 : 0);
    if ((dx || dy) && THIS->map->redrawComplete()) {
        // one axis per call: scroll() rejects the whole request when either axis is at the map edge
        bool scrolled = false;
        if (dx) {
            if (THIS->map->scroll(dx, 0, MAP_DRAG_FRACTION)) {
                acc.x -= dx * stepX;
                scrolled = true;
            } else {
                acc.x = 0;
            }
        }
        if (dy && !scrolled) {
            if (THIS->map->scroll(0, dy, MAP_DRAG_FRACTION)) {
                acc.y -= dy * stepY;
                scrolled = true;
            } else {
                acc.y = 0;
            }
        }
        mapDragged = true;
        if (scrolled)
            THIS->updateLocationMap(THIS->map->getObjectsOnMap());
        else
            THIS->map->forceRedraw();
    }
#endif
}

void TFTView_320x240::ui_event_navHome(lv_event_t *e)
{
    static bool ignoreClicked = false;
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        if (ignoreClicked) { // prevent long press to enter this setting
            ignoreClicked = false;
            return;
        }
        THIS->map->moveHome();
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        ignoreClicked = true;
        // while panning or zooming with keys the keypad focus only parks on the home button
        const auto semantic = input_policy::InputContextState::instance().getSnapshot().focusSemantic;
        lv_indev_t *indev = lv_indev_active();
        if (indev && lv_indev_get_type(indev) == LV_INDEV_TYPE_KEYPAD &&
            (semantic == input_policy::FocusSemantic::Map || semantic == input_policy::FocusSemantic::MapZoom))
            return;
        float lat, lon;
        THIS->map->setHomePosition();
        THIS->map->getHomeLocation(lat, lon);

        int32_t ilat = lat * 1e7f;
        int32_t ilon = lon * 1e7f;
        THIS->db.uiConfig.has_map_data = true;
        THIS->db.uiConfig.map_data.has_home = true;
        THIS->db.uiConfig.map_data.home.latitude = ilat;
        THIS->db.uiConfig.map_data.home.longitude = ilon;
        THIS->db.uiConfig.map_data.home.zoom = MapTileSettings::getZoomLevel();
        THIS->controller->storeUIConfig(THIS->db.uiConfig);

        meshtastic_Config_PositionConfig &position = THIS->db.config.position;
        if (position.fixed_position) {
            THIS->updatePosition(THIS->ownNode, ilat, ilon, 0, 0, 0);
            if (position.gps_mode != meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT) {
                // grey out text to indicate it's a fixed position vs. actual GPS position
                Themes::recolorText(objects.home_location_label, false);
                THIS->controller->sendConfig(meshtastic_Position{.latitude_i = ilat,
                                                                 .longitude_i = ilon,
                                                                 .time = uint32_t(VALID_TIME(THIS->actTime) ? THIS->actTime : 0),
                                                                 .location_source = meshtastic_Position_LocSource_LOC_MANUAL});
            }
        }
    }
}

void TFTView_320x240::loadMap(void)
{
#ifdef ELECROW_ThinkNode_M9
    // Do not start extra map work when the radio/network stack has almost no
    // internal heap left. Large free PSRAM alone cannot satisfy Wi-Fi's needs.
    if (!map && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 4096) {
        showLauncher();
        messageAlert(_("Not enough memory to open map"), true);
        return;
    }
#endif
    if (!map) {
        if (!storage)
            storage = createStorage().release();
        auto tileService = new StorageTileService(*storage);
        auto saveTile = [tileService](const char *name, void *img, size_t len) { return tileService->save(name, img, len); };
        auto *configuredTileService = new TileService(new PMTileService(*storage, tileService));
#if defined(ARCH_PORTDUINO)
        configuredTileService->setBackupService(new CURLService(saveTile));
#elif defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32P4) // P4 needs esp-hosted networking for wifi
        configuredTileService->setBackupService(new URLService(saveTile));
#endif
        // Keep archive/file reads and PNG decoding off the LVGL task. Remote
        // tiles use the same worker after the local archive and cache miss.
        map = new MapPanel(objects.raw_map_panel, new AsyncTileService(configuredTileService));
        mapFilterPublicationValid = false;
        map->setHomeLocationImage(objects.home_location_image);
        lv_obj_add_flag(objects.home_location_image, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(objects.home_location_image, ui_event_mapNodeButton, LV_EVENT_CLICKED, (void *)ownNode);

        // center map to GPS > home > other nodes > default location
        if (db.config.position.gps_mode != meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT) {
            map->setGpsPositionImage(objects.gps_position_image);
            lv_obj_clear_flag(objects.gps_position_image, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(objects.gps_position_image, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(objects.gps_lock_button, LV_OBJ_FLAG_HIDDEN);
        }
        if (hasPosition) {
            if (db.uiConfig.map_data.has_home) {
                map->setHomeLocation(db.uiConfig.map_data.home.latitude * 1e-7, db.uiConfig.map_data.home.longitude * 1e-7);
                map->setZoom(db.uiConfig.map_data.home.zoom);
            } else {
                map->setHomeLocation(myLatitude * 1e-7, myLongitude * 1e-7);
                map->setZoom(13);
            }
            map->setGpsPosition(myLatitude * 1e-7, myLongitude * 1e-7);
        } else if (db.uiConfig.map_data.has_home) {
            map->setHomeLocation(db.uiConfig.map_data.home.latitude * 1e-7, db.uiConfig.map_data.home.longitude * 1e-7);
            map->setZoom(db.uiConfig.map_data.home.zoom);
        } else if (nodeObjects.size() >= 1) {
            // Without GPS or a saved home, center on usable node coordinates.
            std::vector<std::pair<int32_t, int32_t>> nodeCoordinates;
            nodeCoordinates.reserve(nodeObjects.size());
            for (auto it : nodeObjects) {
                const NodePosition position = nodePosition(it.first);
                if (position.hasCoordinates())
                    nodeCoordinates.emplace_back(position.latitude, position.longitude);
            }
            const MapStartupView::Selection initialView = MapStartupView::fromNodeCoordinates(nodeCoordinates);
            if (initialView.hasCenter)
                map->setHomeLocation(initialView.latitude, initialView.longitude);
            map->setZoom(initialView.zoom);
        } else {
            // use default location @theBigBentern
            map->setZoom(3);
        }

        if (db.uiConfig.map_data.follow_gps) {
            lv_obj_set_state(objects.gps_lock_button, LV_STATE_CHECKED, true);
            map->setLocked(true);
        }

        // finally add all node images to the map
        if (!nodeObjects.empty()) {
            for (auto it : nodeObjects) {
                const NodePosition position = nodePosition(it.first);
                map->add(it.first, position.latitude * 1e-7, position.longitude * 1e-7, drawObjectCB);
                lv_obj_add_flag(it.second, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(it.second, ui_event_mapNodeButton, LV_EVENT_CLICKED, (void *)it.first);
            }
        }
        updateLocationMap(map->getObjectsOnMap());
    }

    publishMapFilter();

    if (storage) {
        if (!mapStylesScanned) {
            mapStylesScanned = true;
            map->setNoTileImage(&img_no_tile_image);
            MapTileSettings::setPrefix("/maps");
            std::set<std::string> mapStyles = MapStorage::loadMapStyles(*storage, MapTileSettings::getPrefix());
            if (mapStyles.find("/map") != mapStyles.end()) {
                // no styles found, but the /map directory, so use it
                MapTileSettings::setPrefix("/map");
                MapTileSettings::setTileStyle("");
                MapTileSettings::setPMTiles(false);
                lv_obj_add_flag(objects.map_style_dropdown, LV_OBJ_FLAG_HIDDEN);
#ifdef ELECROW_ThinkNode_M9
                lv_dropdown_set_options(objects.map_url_dropdown, TileProvider::providers().c_str());
                lv_dropdown_set_selected(objects.map_url_dropdown, 0);
                TileProvider::selectTemplate(0);
                attribution(TileProvider::url());
                lv_obj_remove_flag(objects.map_url_dropdown, LV_OBJ_FLAG_HIDDEN);
                showUrlInputArea(false);
#else
                lv_obj_add_flag(objects.map_url_dropdown, LV_OBJ_FLAG_HIDDEN);
#endif
            } else if (!mapStyles.empty()) {
                // populate style dropdown
                bool savedStyleOK = false;
                char savedTileDir[MapTileSettings::TILE_STYLE_SIZE];
                MapTileSettings::styleToDir(db.uiConfig.map_data.style, savedTileDir, sizeof(savedTileDir));
                lv_dropdown_clear_options(objects.map_style_dropdown);
                lv_dropdown_clear_options(objects.map_url_dropdown);
                for (auto it : mapStyles) {
                    // add url provider if exist
                    int urlEntry = -1;
                    char tileDir[MapTileSettings::TILE_STYLE_SIZE];
                    MapTileSettings::styleToDir(it.c_str(), tileDir, sizeof(tileDir));
                    bool hasArchive = MapStorage::hasMapArchive(*storage, MapTileSettings::getPrefix(), tileDir);
                    std::string url = MapStorage::getUrlProvider(*storage, MapTileSettings::getPrefix(), tileDir);
                    if (!url.empty()) {
                        urlEntry = TileProvider::addTemplate("URL: " + it, url);
                        lv_dropdown_add_option(objects.map_url_dropdown, std::string("URL: " + it).c_str(), LV_DROPDOWN_POS_LAST);
                    }
                    lv_dropdown_add_option(objects.map_style_dropdown, it.c_str(), LV_DROPDOWN_POS_LAST);
                    if (it == savedTileDir) {
                        lv_dropdown_set_selected(objects.map_style_dropdown, LV_DROPDOWN_POS_LAST);
                        MapTileSettings::setTileStyle(it.c_str());
                        MapTileSettings::setPMTiles(hasArchive);
                        savedStyleOK = true;
                        if (urlEntry >= 0) {
                            // set provider url to current style
                            ILOG_DEBUG("set provider url to %s", it.c_str());
                            TileProvider::selectTemplate(urlEntry);
                            attribution(url);
                        }
                    }
                }
                auto providers = TileProvider::providers();
                if (!providers.empty()) {
                    lv_dropdown_set_options(objects.map_url_dropdown, providers.c_str());
                } else {
                    lv_dropdown_clear_options(objects.map_url_dropdown);
                }
                showUrlInputArea(providers.empty());

                char style[MapTileSettings::TILE_STYLE_SIZE];
                if (!savedStyleOK) {
                    // no such style on SD, pick first one we found
                    lv_dropdown_set_selected(objects.map_style_dropdown, 0);
                    lv_dropdown_get_selected_str(objects.map_style_dropdown, style, sizeof(style));
                    MapTileSettings::setTileStyle(style);
                } else {
                    strcpy(style, savedTileDir);
                }
                std::string url = setUrlProvider(style);
                if (!url.empty())
                    savedStyleOK = true;

#ifdef ELECROW_ThinkNode_M9
                // Do not mix fallback OSM tiles into another style's local cache.
                MapTileSettings::setSaveOK(!url.empty());
#else
                MapTileSettings::setSaveOK(savedStyleOK); // allow SD save only for identical style
#endif
                MapTileSettings::setPrefix("/maps");
            } else {
                MapTileSettings::setPMTiles(false);
                lv_dropdown_set_options(objects.map_url_dropdown, TileProvider::providers().c_str());
                lv_dropdown_set_selected(objects.map_url_dropdown, 0);
                TileProvider::selectTemplate(0);
#ifdef ELECROW_ThinkNode_M9
                attribution(TileProvider::url());
#endif
                showUrlInputArea(false);
                // messageAlert(_("No map tiles found on SDCard!"), true);
            }
            map->forceRedraw();
        }
    } else {
        MapTileSettings::setPMTiles(false);
        showUrlInputArea(false);
        lv_dropdown_clear_options(objects.map_style_dropdown);
        lv_dropdown_set_options(objects.map_url_dropdown, TileProvider::providers().c_str());
        lv_dropdown_set_selected(objects.map_url_dropdown, 0);
        TileProvider::selectTemplate(0);
#ifdef ELECROW_ThinkNode_M9
        attribution(TileProvider::url());
#endif
    }

    MapTileSettings::setUniqueId(ownNode);

    lv_obj_clear_flag(objects.map_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(objects.raw_map_panel, LV_OBJ_FLAG_HIDDEN);
}

void TFTView_320x240::updateLocationMap(uint32_t num)
{
    if (activePanel == objects.map_panel && lv_scr_act() == objects.main_screen && !screenLocked) {
        char label[48];
        lv_snprintf(label, sizeof(label), _("Locations Map (%d/%d)"), num, nodeCount);
        setLabelTextIfChanged(objects.top_map_label, label);
    }
}

/**
 * add node location image for display on map
 */
void TFTView_320x240::addOrUpdateMap(uint32_t nodeNum, int32_t lat, int32_t lon)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);

    auto it = nodeObjects.find(nodeNum);
    if (it == nodeObjects.end()) {
        uint32_t bgColor, fgColor;
        std::tie(bgColor, fgColor) = nodeColor(nodeNum);
        lv_obj_t *img = lv_image_create(objects.raw_map_panel);
#if LV_USE_GESTURE_RECOGNITION
        lv_obj_add_flag(img, LV_OBJ_FLAG_EVENT_BUBBLE);
#endif
        lv_obj_set_size(img, 40, 35);
        lv_img_set_src(img, &img_circle_image);
        lv_image_set_inner_align(img, LV_IMAGE_ALIGN_TOP_MID);
        lv_obj_set_style_opa(img, 180, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_image_recolor(img, lv_color_hex(bgColor),
                                       (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_image_recolor_opa(img, 255, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_pad_top(img, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_pad_bottom(img, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_pad_left(img, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_pad_right(img, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

        lv_obj_t *lbl = lv_label_create(img);
        lv_obj_set_pos(lbl, 0, 0);
        lv_obj_set_size(lbl, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_text_color(lbl, lv_color_black(),
                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_opa(img, 255, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_image_recolor_opa(img, 255, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_10,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_align(lbl, LV_ALIGN_BOTTOM_MID,
                               (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_align(lbl, LV_ALIGN_BOTTOM_MID,
                               (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

        lv_label_set_text_fmt(lbl, "%s", nodeShortName(nodeNum) ? nodeShortName(nodeNum) : "");

        nodeObjects[nodeNum] = img;
        if (map) {
            map->add(nodeNum, lat * 1e-7, lon * 1e-7, drawObjectCB);
            lv_obj_add_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(img, ui_event_mapNodeButton, LV_EVENT_CLICKED, (void *)nodeNum);
            map->update(nodeNum, !visibleNodes.contains(nodeNum));
            updateLocationMap(map->getObjectsOnMap());
        }
    } else {
        if (map) {
            map->update(it->first, lat * 1e-7, lon * 1e-7);
        }
    }
}

void TFTView_320x240::removeFromMap(uint32_t nodeNum)
{
    auto it = nodeObjects.find(nodeNum);
    if (it == nodeObjects.end())
        return;

    lv_obj_t *img = it->second;
    if (map) {
        map->remove(it->first);
        updateLocationMap(map->getObjectsOnMap());
    }
    nodeObjects.erase(nodeNum);
    lv_obj_remove_event_cb(img, ui_event_mapNodeButton);
    lv_obj_delete(img);
}

void TFTView_320x240::attribution(std::string url)
{
    // set google overlay attribution
    if (url.find("google") != std::string::npos) {
        lv_obj_remove_flag(objects.google_logo_image, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.map_attribution_label, LV_OBJ_FLAG_HIDDEN);
    } else if (url.find("openstreetmap") != std::string::npos) {
        lv_label_set_text(objects.map_attribution_label, "\xC2\xA9 OpenStreetMap");
        lv_obj_remove_flag(objects.map_attribution_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.google_logo_image, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(objects.google_logo_image, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.map_attribution_label, LV_OBJ_FLAG_HIDDEN);
    }
}

std::string TFTView_320x240::setUrlProvider(const char *style)
{
    // set url provider if exist
    char tileDir[MapTileSettings::TILE_STYLE_SIZE];
    MapTileSettings::styleToDir(style, tileDir, sizeof(tileDir));
    MapTileSettings::setPMTiles(storage && MapStorage::hasMapArchive(*storage, MapTileSettings::getPrefix(), tileDir));
    std::string url = storage ? MapStorage::getUrlProvider(*storage, MapTileSettings::getPrefix(), tileDir) : std::string();
    if (!url.empty()) {
        ILOG_DEBUG("set provider url to %s", url.c_str());
        std::string provider = std::string("URL: ") + style;
        int entry = TileProvider::addTemplate(provider, url);
        lv_dropdown_set_selected(objects.map_url_dropdown, entry);
        TileProvider::selectTemplate(entry);
        THIS->attribution(url);
    } else {
#ifdef ELECROW_ThinkNode_M9
        // Missing local style configuration must not disable the built-in online source.
        TileProvider::selectTemplate(0);
        lv_dropdown_set_selected(objects.map_url_dropdown, 0);
        THIS->attribution(TileProvider::url());
#else
        // no .url found for current style; add a <unset>> field if not exist
        ILOG_DEBUG("set provider url to %s", _(URL_UNSET));
        int32_t option = lv_dropdown_get_option_index(objects.map_url_dropdown, _(URL_UNSET));
        uint32_t entries = lv_dropdown_get_option_count(objects.map_url_dropdown);
        if (option < 0) {
            lv_dropdown_add_option(objects.map_url_dropdown, _(URL_UNSET), LV_DROPDOWN_POS_LAST);
            lv_dropdown_set_selected(objects.map_url_dropdown, entries);
        } else {
            lv_dropdown_set_selected(objects.map_url_dropdown, option);
        }
#endif
    }
    return url;
}

void TFTView_320x240::ui_event_mesh_detector(lv_event_t *e)
{
    THIS->ui_set_active(objects.settings_button, objects.mesh_detector_panel, objects.top_mesh_detector_panel);
}

void TFTView_320x240::ui_event_mesh_detector_start(_lv_event_t *e)
{
    lv_obj_add_flag(objects.detector_contact_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(objects.detector_heard_label, LV_OBJ_FLAG_HIDDEN);
    if (!THIS->detectorRunning) {
        lv_label_set_text(objects.detector_start_label, _("Stop"));

        // create radar animation
        lv_anim_t &a = THIS->radar;
        lv_anim_init(&a);
        lv_anim_set_var(&a, objects.radar_beam);
        lv_anim_set_values(&a, 0, 3600);
        lv_anim_set_repeat_count(&a, 1800);
        lv_anim_set_duration(&a, 7200);
        lv_anim_set_exec_cb(&a, ui_anim_radar_cb);
        lv_anim_start(&a);
        lv_obj_clear_flag(objects.detector_radar_panel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(objects.detector_start_label, _("Start"));
        lv_anim_del(&objects.radar_beam, ui_anim_radar_cb);
        lv_obj_add_flag(objects.detector_radar_panel, LV_OBJ_FLAG_HIDDEN);
    }
    THIS->detectorRunning = !THIS->detectorRunning;
    THIS->controller->sendPing();
}

void TFTView_320x240::ui_event_signal_scanner(lv_event_t *e)
{
    if (currentNode && THIS->nodeRecord(currentNode)) {
        const NodeRecord *record = THIS->nodeRecord(currentNode);
        THIS->setNodeImage(currentNode, (MeshtasticView::eRole)record->user.role, record->unmessagable,
                           objects.signal_scanner_node_image);
        const char *lbs = THIS->nodeShortName(currentNode);
        lv_label_set_text(objects.signal_scanner_node_button_label, lbs ? lbs : "");
        lv_obj_clear_state(objects.signal_scanner_start_button, LV_STATE_DISABLED);
    } else {
        lv_label_set_text(objects.signal_scanner_node_button_label, _("choose\nnode"));
        lv_obj_add_state(objects.signal_scanner_start_button, LV_STATE_DISABLED);
    }
    lv_label_set_text(objects.signal_scanner_start_label, _("Start"));
    THIS->ui_set_active(objects.settings_button, objects.signal_scanner_panel, objects.top_signal_scanner_panel);
}

void TFTView_320x240::ui_event_signal_scanner_node(lv_event_t *e)
{
    THIS->chooseNodeSignalScanner = true;
    THIS->selectedHops = lv_dropdown_get_selected(objects.nodes_filter_hops_dropdown);
    lv_dropdown_set_selected(objects.nodes_filter_hops_dropdown, 7); // 0 hops away
    THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
    THIS->updateNodesFiltered(true);
    THIS->updateNodesStatus();
}

void TFTView_320x240::ui_event_signal_scanner_start(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (currentNode) {
        static bool ignoreClicked = false;
        if (event_code == LV_EVENT_CLICKED) {
            if (ignoreClicked) {
                ignoreClicked = false;
                return;
            }
            if (spinnerButton) {
                lv_label_set_text(objects.signal_scanner_start_label, _("Start"));
                lv_obj_delete(spinnerButton);
                spinnerButton = nullptr;
                THIS->scans = 0;
            } else {
                THIS->scanSignal(0);
            }
        } else if (event_code == LV_EVENT_LONG_PRESSED) {
            ignoreClicked = true;
            lv_obj_t *obj = lv_spinner_create(objects.signal_scanner_panel);
            spinnerButton = obj;
            spinnerButton->user_data = (void *)objects.signal_scanner_panel;
            lv_spinner_set_anim_params(obj, 5000, 300);
            lv_obj_set_pos(obj, 0, -50);
            lv_obj_set_size(obj, 68, 68);
            lv_obj_set_style_align(obj, LV_ALIGN_CENTER,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            add_style_spinner_style(obj);
            lv_label_set_text(objects.signal_scanner_start_label, "30s");
            THIS->scans = 6 + 1;
        }
    }
}

void TFTView_320x240::ui_event_trace_route(lv_event_t *e)
{
    // show still old route setup while processing is ongoing
    time_t now;
    time(&now);
    if (spinnerButton && (now - startTime) < 30) {
        THIS->ui_set_active(objects.settings_button, objects.trace_route_panel, objects.top_trace_route_panel);
        return;
    }
    THIS->removeSpinner();

    // remove old route except first button and spinner panel
    ILOG_DEBUG("removing old route: %d %d %d", lv_obj_get_child_cnt(objects.trace_route_panel),
               lv_obj_get_child_cnt(objects.route_towards_panel), lv_obj_get_child_cnt(objects.route_back_panel));

    uint16_t children = lv_obj_get_child_cnt(objects.trace_route_panel) - 1;
    while (children > 1) {
        if (objects.trace_route_panel->spec_attr->children[children]->class_p == &lv_button_class) {
            lv_obj_delete(objects.trace_route_panel->spec_attr->children[children]);
        }
        children--;
    }

    // forward route
    children = lv_obj_get_child_cnt(objects.route_towards_panel);
    while (children > 0) {
        children--;
        if (objects.route_towards_panel->spec_attr->children[children]->class_p == &lv_button_class) {
            lv_obj_delete(objects.route_towards_panel->spec_attr->children[children]);
        }
    }

    // backward route
    children = lv_obj_get_child_cnt(objects.route_back_panel);
    while (children > 0) {
        children--;
        if (objects.route_back_panel->spec_attr->children[children]->class_p == &lv_button_class) {
            lv_obj_delete(objects.route_back_panel->spec_attr->children[children]);
        }
    }

    lv_obj_clear_flag(objects.start_button_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(objects.hop_routes_panel, LV_OBJ_FLAG_HIDDEN);

    if (THIS->currentNode && THIS->nodeRecord(THIS->currentNode)) {
        const NodeRecord *record = THIS->nodeRecord(THIS->currentNode);
        THIS->setNodeImage(THIS->currentNode, (MeshtasticView::eRole)record->user.role, record->unmessagable,
                           objects.trace_route_to_image);
        const char *lbl = THIS->nodeDisplayName(THIS->currentNode);
        lv_label_set_text(objects.trace_route_to_button_label, lbl ? lbl : "");
        lv_obj_clear_state(objects.trace_route_start_button, LV_STATE_DISABLED);
    } else {
        lv_label_set_text(objects.trace_route_to_button_label, _("choose target node"));
        lv_obj_add_state(objects.trace_route_start_button, LV_STATE_DISABLED);
    }
    lv_label_set_text(objects.trace_route_start_label, _("Start"));
    THIS->ui_set_active(objects.settings_button, objects.trace_route_panel, objects.top_trace_route_panel);
}

void TFTView_320x240::ui_event_trace_route_to(lv_event_t *e)
{
    if (!spinnerButton) {
        THIS->chooseNodeTraceRoute = true;
        THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
    }
}

void TFTView_320x240::ui_event_trace_route_start(lv_event_t *e)
{
    if (!spinnerButton) {
        if (currentNode && THIS->nodeRecord(currentNode)) {
            time(&startTime);
            lv_obj_t *obj = lv_spinner_create(objects.start_button_panel);
            spinnerButton = obj;
            lv_spinner_set_anim_params(obj, 5000, 300);
            lv_obj_set_pos(obj, 0, 0);
            lv_obj_set_size(obj, 68, 68);
            lv_obj_set_style_align(obj, LV_ALIGN_CENTER,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            add_style_spinner_style(obj);
            lv_label_set_text(objects.trace_route_start_label, "30s");

            uint32_t requestId;
            uint32_t to = currentNode;
            uint8_t ch = THIS->nodeChannel(to);
            uint8_t hopLimit = THIS->nodeHopLimit(to, 5);
            requestId = THIS->requests.addRequest(to, ResponseHandler::TraceRouteRequest);
            THIS->controller->traceRoute(to, ch, hopLimit, requestId);
        }
    } else {
        // restart
        ui_event_trace_route(e);
    }
}

void TFTView_320x240::ui_event_trace_route_node(lv_event_t *e)
{
    // navigate to node in node list
    uint32_t nodeNum = (unsigned long)e->user_data;
    if (THIS->nodeRecord(nodeNum)) {
        THIS->selectNode(nodeNum);
        THIS->ui_set_active(objects.nodes_button, objects.nodes_panel, objects.top_nodes_panel);
        THIS->syncNodeListPresentation();
        if (THIS->virtualNodeList) {
            THIS->virtualNodeList->scrollTo(nodeNum, LV_ANIM_ON);
        }
    }
}

void TFTView_320x240::removeSpinner(void)
{
    if (spinnerButton) {
        lv_obj_delete(spinnerButton);
        spinnerButton = nullptr;
        startTime = 0;
    }
}

void TFTView_320x240::ui_event_node_details(lv_event_t *e)
{
    THIS->ui_set_active(objects.settings_button, objects.details_panel, objects.top_nodes_panel);
}

void TFTView_320x240::ui_event_statistics(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        THIS->ui_set_active(objects.settings_button, objects.tools_statistics_panel, objects.top_statistics_panel);
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        // clear statistics table
        THIS->updateStatistics(meshtastic_MeshPacket{.from = 0});
    }
}

void TFTView_320x240::ui_event_packet_log(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        THIS->ui_set_active(objects.settings_button, objects.tools_packet_log_panel, objects.top_packet_log_panel);
        THIS->packetLogEnabled = true;
    } else if (event_code == LV_EVENT_LONG_PRESSED) {
        THIS->packetCounter = 0;
        lv_obj_clean(objects.tools_packet_log_panel);
    }
}

void TFTView_320x240::packetDetected(const meshtastic_MeshPacket &p)
{
    uint32_t heard = 0;
    if (p.from != ownNode)
        heard = p.from;
    if (p.to != 0xffffffff && p.to != ownNode)
        heard = p.to;

    if (heard) {
        if (p.to == ownNode && p.decoded.portnum == meshtastic_PortNum_NODEINFO_APP) {
            // we finally sensed a two-way contact to us; stop the detector
            detectorRunning = false;
            lv_label_set_text(objects.detector_start_label, _("Start"));
            lv_anim_del(&objects.radar_beam, ui_anim_radar_cb);
            lv_obj_add_flag(objects.detector_radar_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(objects.detector_heard_label, LV_OBJ_FLAG_HIDDEN);

            const NodeRecord *record = nodeRecord(p.from);
            setNodeImage(p.from, record ? (MeshtasticView::eRole)record->user.role : eRole::unknown,
                         record && record->unmessagable, objects.detector_contact_image);
            const char *lbl = nodeDisplayName(p.from);

            char from[5];
            const char *userShort = nodeShortName(p.from);
            int pos = 0;
            while (userShort && pos < 4 && userShort[pos] != 0) {
                from[pos] = userShort[pos];
                pos++;
            }
            from[pos] = '\0';

            char buf[64];
            lv_snprintf(buf, 64, "%s(%04x)\n%s", from, p.from & 0xffff, lbl ? lbl : "");
            lv_label_set_text(objects.detector_contact_label, buf);
            lv_obj_clear_flag(objects.detector_contact_button, LV_OBJ_FLAG_HIDDEN);
        } else {
            char buf[20];
            lv_snprintf(buf, 20, _("heard: !%08x"), heard);
            lv_label_set_text(objects.detector_heard_label, buf);
            lv_obj_clear_flag(objects.detector_heard_label, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void TFTView_320x240::writePacketLog(const meshtastic_MeshPacket &p)
{
    static std::unordered_map<uint16_t, const char *> name = {
        {0, "unknown"},        {1, "text message"},    {2, "remote hardware"}, {3, "position"},    {4, "node info"},
        {5, "routing"},        {6, "admin"},           {7, "text message"},    {8, "waypoint"},    {9, "audio"},
        {10, "sensor"},        {32, "reply"},          {33, "ip tunnel"},      {34, "paxcounter"}, {64, "serial"},
        {65, "store forward"}, {66, "range test"},     {67, "telemetry"},      {68, "ZPS"},        {69, "simulator"},
        {70, "tracert"},       {71, "neighbor info"},  {72, "atax"},           {73, "map report"}, {74, "power stress"},
        {256, "private"},      {257, "atax forwarder"}};

    // ignore admin packages initiated by us
    if (p.from == ownNode && p.decoded.portnum == meshtastic_PortNum_ADMIN_APP)
        return;

    // get actual time
    char timebuf[16];
    time_t curr_time;
#if defined(ARCH_PORTDUINO) || defined(ELECROW_ThinkNode_M9)
    time(&curr_time);
#else
    curr_time = actTime;
#endif
#ifdef ELECROW_ThinkNode_M9
    tm localTimeBuffer{};
    tm *curr_tm = localtime_r(&curr_time, &localTimeBuffer);
#else
    tm *curr_tm = localtime(&curr_time);
#endif
    if (!curr_tm)
        return;
    if (VALID_TIME(curr_time)) {
        strftime(timebuf, 16, "%T", curr_tm);
    } else {
        strcpy(timebuf, "??:??:??");
    }

    // get node name from
    char from[5];
    const char *userShort = nodeShortName(p.from);
    int pos = 0;
    while (userShort && pos < 4 && userShort[pos] != 0) {
        from[pos] = userShort[pos];
        pos++;
    }
    from[pos] = '\0';

    char buf[256];
    if (p.to == 0xffffffff)
        sprintf(buf, "%s: ch%d %s:%04x->all: %s", timebuf, p.channel, from, p.from & 0xffff,
                name[p.decoded.portnum]); // note: this may crash if there's a new portnum not in this map...
    else
        sprintf(buf, "%s: ch%d %s:%04x->%s%04x: %s", timebuf, p.channel, from, p.from & 0xffff, p.to == ownNode ? "*" : "",
                p.to & 0xffff, name[p.decoded.portnum]);

    if (p.decoded.portnum == meshtastic_PortNum_TELEMETRY_APP) {
        meshtastic_Telemetry telemetry;
        if (pb_decode_from_bytes(p.decoded.payload.bytes, p.decoded.payload.size, &meshtastic_Telemetry_msg, &telemetry)) {
            switch (telemetry.which_variant) {
            case meshtastic_Telemetry_device_metrics_tag: {
                if (p.from == ownNode)
                    return; // suppress (internal) battery level packets
                strcat(buf, " dev");
                break;
            }
            case meshtastic_Telemetry_environment_metrics_tag: {
                strcat(buf, " env");
                break;
            }
            case meshtastic_Telemetry_air_quality_metrics_tag: {
                strcat(buf, " air");
                break;
            }
            case meshtastic_Telemetry_power_metrics_tag: {
                strcat(buf, " pow");
                break;
            }
            case meshtastic_Telemetry_local_stats_tag: {
                strcat(buf, " dev"); // bug in firmware that this is local?
            }
            default:
                break;
            }
        }
    } else if (p.decoded.portnum == meshtastic_PortNum_TRACEROUTE_APP) {
        // print the recorded route and add from/to manually
        strcat(buf, "\n");
        int pos = strlen(buf);
        if (p.to == ownNode) {
            pos += snprintf(&buf[pos], 16, "%04x", ownNode & 0xffff);
        }

        meshtastic_RouteDiscovery route;
        if (pb_decode_from_bytes(p.decoded.payload.bytes, p.decoded.payload.size, &meshtastic_RouteDiscovery_msg, &route)) {
            for (int i = 0; i < route.route_count; i++) {
                uint32_t nodeNum = route.route[i];
                if (nodeNum != UINT32_MAX) {
                    pos += snprintf(&buf[pos], 16, "->%04x", nodeNum & 0xffff);
                } else {
                    strcat(buf, "->unk");
                    pos += 6;
                }
            }
            if (p.to == ownNode) {
                pos += snprintf(&buf[pos], 16, "->%04x", p.from & 0xffff);
            }
        }
    }

    if (packetCounter >= PACKET_LOGS_MAX) {
        // delete oldest entry
        lv_obj_del(objects.tools_packet_log_panel->spec_attr->children[0]);
    } else {
        packetCounter++;
        char top[24];
        sprintf(top, _("Packet Log: %d"), packetCounter);
        lv_label_set_text(objects.top_packet_log_label, top);
    }
    lv_obj_t *pLabel = lv_label_create(objects.tools_packet_log_panel);
    lv_obj_set_pos(pLabel, 0, 0);
    lv_obj_set_size(pLabel, LV_PCT(100), LV_SIZE_CONTENT);
    uint32_t bgColor, fgColor;
    std::tie(bgColor, fgColor) = nodeColor(p.from);
    lv_obj_set_style_bg_color(pLabel, lv_color_hex(bgColor),
                              (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_text_color(pLabel, lv_color_hex(fgColor),
                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(pLabel, 255, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_label_set_text(pLabel, buf);

    // auto-scroll if last item is visible
    if (lv_obj_get_scroll_bottom(objects.tools_packet_log_panel) < 20)
        lv_obj_scroll_to_view(pLabel, LV_ANIM_OFF);
}

void TFTView_320x240::updateStatistics(const meshtastic_MeshPacket &p)
{
    struct Stats {
        uint32_t id;
        uint16_t row;
        uint16_t tel;
        uint16_t pos;
        uint16_t inf;
        uint16_t trc;
        uint16_t txt;
        uint16_t nbr;
        uint32_t sum;

        bool operator==(const Stats &rhs) const { return id == rhs.id; }

        Stats &operator+=(const Stats &rhs)
        {
            this->tel += rhs.tel;
            this->pos += rhs.pos;
            this->inf += rhs.inf;
            this->trc += rhs.trc;
            this->txt += rhs.txt;
            this->nbr += rhs.nbr;
            this->sum += 1;
            return *this;
        }

        bool operator<(const Stats &rhs) const
        {
            return sum > rhs.sum; // sort reverse but skip equal values
        }
    };
    static std::list<Stats> stats;

    if (p.from == 0) {
        // clear table
        stats.clear();
        for (int i = 1; i < statisticTableRows; i++) {
            for (int j = 0; j < 7; j++) {
                lv_table_set_cell_value(objects.statistics_table, i, j, "");
            }
        }
        return;
    }

    // update statistic for node
    Stats stat = {p.from};
    switch (p.decoded.portnum) {
    case meshtastic_PortNum_TELEMETRY_APP: {
        meshtastic_Telemetry telemetry;
        if (pb_decode_from_bytes(p.decoded.payload.bytes, p.decoded.payload.size, &meshtastic_Telemetry_msg, &telemetry)) {
            if (telemetry.which_variant == meshtastic_Telemetry_device_metrics_tag) {
                if (p.from == ownNode)
                    return; // suppress (internal) battery level packets
            }
        }
        stat.tel++;
        break;
    }
    case meshtastic_PortNum_POSITION_APP: {
        stat.pos++;
        break;
    }
    case meshtastic_PortNum_NODEINFO_APP: {
        stat.inf++;
        break;
    }
    case meshtastic_PortNum_ROUTING_APP:
    case meshtastic_PortNum_TRACEROUTE_APP: {
        stat.trc++;
        break;
    }
    case meshtastic_PortNum_TEXT_MESSAGE_APP:
    case meshtastic_PortNum_RANGE_TEST_APP: {
        stat.txt++;
        break;
    }
    case meshtastic_PortNum_NEIGHBORINFO_APP: {
        stat.nbr++;
        break;
    }
    case meshtastic_PortNum_ADMIN_APP: {
        // ignore
        break;
    }
    default:
        ILOG_WARN("packet portnum in stats unhandled: %d", p.decoded.portnum);
        stat.sum++;
        return;
    }

    std::list<Stats>::iterator it = std::find(stats.begin(), stats.end(), stat);
    if (it == stats.end()) {
        stat.row = stats.size();
        stat.sum = 1;
        // TODO: stop if memory limit is reached
        stats.push_back(stat);
    } else {
        *it += stat;
    }

    stats.sort();

    // fill packet statistics table
    char buf[10];
    int row = 1;
    bool move = false;

    for (auto it2 : stats) {
        if (it2.id == p.from || move) {
            buf[0] = '\0';
            const char *shortName = nodeShortName(it2.id);
            if (shortName)
                NodeListRowPresentation::formatShortDisplayName(buf, sizeof(buf), shortName, it2.id);

            lv_table_set_cell_value(objects.statistics_table, row, 0, buf);
            sprintf(buf, "%d", it2.tel);
            lv_table_set_cell_value(objects.statistics_table, row, 1, buf);
            sprintf(buf, "%d", it2.pos);
            lv_table_set_cell_value(objects.statistics_table, row, 2, buf);
            sprintf(buf, "%d", it2.inf);
            lv_table_set_cell_value(objects.statistics_table, row, 3, buf);
            sprintf(buf, "%d", it2.trc);
            lv_table_set_cell_value(objects.statistics_table, row, 4, buf);
            sprintf(buf, "%d", it2.nbr);
            lv_table_set_cell_value(objects.statistics_table, row, 5, buf);
            sprintf(buf, "%d", it2.sum);
            lv_table_set_cell_value(objects.statistics_table, row, 6, buf);

            if (row != it2.row) {
                it2.row = row;
                move = true;
            } else {
                break;
            }
        }
        row++;
        if (row >= statisticTableRows) // fill rows till bottom of 320x240 display
            break;
    }
}

void TFTView_320x240::ui_event_statistics_table(lv_event_t *e)
{
    lv_draw_task_t *draw_task = lv_event_get_draw_task(e);
    lv_draw_dsc_base_t *base_dsc = (lv_draw_dsc_base_t *)lv_draw_task_get_draw_dsc(draw_task);
    // if the cells are drawn...
    if (base_dsc->part == LV_PART_ITEMS) {
        // make the texts in the first cell blueish
        lv_draw_fill_dsc_t *fill_draw_dsc = lv_draw_task_get_fill_dsc(draw_task);
        if (fill_draw_dsc) {
            uint32_t row = base_dsc->id1;
            if (row == 0) {
                fill_draw_dsc->color = lv_color_mix(lv_palette_main(LV_PALETTE_BLUE), fill_draw_dsc->color, LV_OPA_20);
            }
            // make every 2nd row grayish
            else {
                Themes::recolorTableRow(fill_draw_dsc, row % 2 == 0);
            }
        }
    }
}

void TFTView_320x240::requestSetup(void)
{
    ui_set_active(objects.settings_button, objects.initial_setup_panel, objects.top_setup_panel);
    lv_dropdown_set_selected(objects.setup_region_dropdown, 0);
    lv_obj_clear_flag(objects.initial_setup_panel, LV_OBJ_FLAG_HIDDEN);
    lv_group_focus_obj(objects.setup_region_dropdown);
    THIS->disablePanel(objects.controller_panel);
    THIS->activeSettings = eSetup;
}

/**
 * update signal strength text and image for home screen
 */
void TFTView_320x240::updateSignalStrength(int32_t rssi, float snr)
{
    // A packet is still evidence that the mesh is active even when the radio
    // reports the same signal values, so refresh the offline timer first.
    time(&lastHeard);
    const bool signalChanged = rssi != lastHomeSignalRssi || snr != lastHomeSignalSnr;
    if (!signalChanged) {
        const bool homeVisible = lv_scr_act() == objects.main_screen && activePanel == objects.home_panel &&
                                 !launcherOpen && !screenLocked;
        if (!homeVisible || !lastHomeSignalWasOffline)
            return;
    }

    lastHomeSignalRssi = rssi;
    lastHomeSignalSnr = snr;
    renderHomeSignalStrength();
}

void TFTView_320x240::setHomeSignalImageIfChanged(const void *source)
{
    if (lastHomeSignalImageSource == source)
        return;

    lastHomeSignalImageSource = source;
    lv_obj_set_style_bg_image_src(objects.home_signal_button, source,
                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
}

void TFTView_320x240::renderHomeSignalStrength(void)
{
    const bool homeVisible = lv_scr_act() == objects.main_screen && activePanel == objects.home_panel && !screenLocked;
    if (!homeVisible || launcherOpen)
        return;

    if (curtime >= lastHeard && curtime - lastHeard > secs_until_offline) {
        setHomeSignalImageIfChanged(&img_home_no_signal_image);
        setLabelTextIfChanged(objects.home_signal_label, _("no signal"));
        setLabelTextIfChanged(objects.home_signal_pct_label, "");
        lastHomeSignalWasOffline = true;
        return;
    }

    lastHomeSignalWasOffline = false;
    if (lastHomeSignalRssi != 0 || lastHomeSignalSnr != 0.0f) {
        char buf[40];
        sprintf(buf, "SNR: %.1f\nRSSI: %" PRId32, lastHomeSignalSnr, lastHomeSignalRssi);
        setLabelTextIfChanged(objects.home_signal_label, buf);

        uint32_t pct = signalStrength2Percent(lastHomeSignalRssi, lastHomeSignalSnr);
        sprintf(buf, "(%d%%)", pct);
        setLabelTextIfChanged(objects.home_signal_pct_label, buf);
        if (pct > 80) {
            setHomeSignalImageIfChanged(&img_home_signal_button_image);
        } else if (pct > 60) {
            setHomeSignalImageIfChanged(&img_home_strong_signal_image);
        } else if (pct > 40) {
            setHomeSignalImageIfChanged(&img_home_good_signal_image);
        } else if (pct > 20) {
            setHomeSignalImageIfChanged(&img_home_fair_signal_image);
        } else if (pct > 1) {
            setHomeSignalImageIfChanged(&img_home_weak_signal_image);
        } else {
            setHomeSignalImageIfChanged(&img_home_no_signal_image);
        }
    }
}

/**
 * Translate proto modem preset enum value to numerical position in dropdown menu
 */
uint32_t TFTView_320x240::preset2val(meshtastic_Config_LoRaConfig_ModemPreset preset)
{
    int32_t val[] = {0, -1, -1, 4, 3, 7, 6, 1, 8, 2, 9, 10, 11, 12, 13, 14, 5};

    if (preset > (sizeof(val) / sizeof(val[0]) - 1) || val[preset] == -1) {
        ILOG_WARN("unknown or deprecated preset value: %d", preset);
        return 0;
    }
    return uint32_t(val[preset]);
}

/**
 * Translate value from dropdown menu to modem preset proto enum
 */
meshtastic_Config_LoRaConfig_ModemPreset TFTView_320x240::val2preset(uint32_t val)
{
    meshtastic_Config_LoRaConfig_ModemPreset preset[] = {
        meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST,   meshtastic_Config_LoRaConfig_ModemPreset_LONG_MODERATE,
        meshtastic_Config_LoRaConfig_ModemPreset_LONG_TURBO,  meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST,
        meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW, meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_TURBO,
        meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST,  meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW,
        meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO, meshtastic_Config_LoRaConfig_ModemPreset_LITE_FAST,
        meshtastic_Config_LoRaConfig_ModemPreset_LITE_SLOW,   meshtastic_Config_LoRaConfig_ModemPreset_NARROW_FAST,
        meshtastic_Config_LoRaConfig_ModemPreset_NARROW_SLOW, meshtastic_Config_LoRaConfig_ModemPreset_TINY_FAST,
        meshtastic_Config_LoRaConfig_ModemPreset_TINY_SLOW};
    if (val > (sizeof(preset) / sizeof(preset[0]) - 1)) {
        ILOG_ERROR("unknown preset value: %d", val);
        return meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST;
    }
    return preset[val];
}

/**
 * Translate proto region enum value to numerical position in dropdown menu
 * US\nEU_433\nEU_868\nEU_866\nEU_868_NARROW\nCN\nJP\nANZ\nKR\nTW\nRU\nIN\nNZ_865\nTH\nLORA_24\n
 * UA_433\nMY_433\nMY_919\nSG_923\nPH_433\nPH_868\nPH_915\nANZ_433\nKZ_433\nKZ_863\nNP_865\nBR_902
 */
uint32_t TFTView_320x240::region2val(meshtastic_Config_LoRaConfig_RegionCode region)
{
    int32_t val[] = {0,  0,  1,  2,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, -1, 16, 17, 18,
                     19, 20, 21, 22, 23, 24, 25, 26, -1, -1, 3,  -1, -1, 4,  -1, -1, -1, -1, -1};

    if (region > (sizeof(val) / sizeof(val[0]) - 1) || val[region] == -1) {
        ILOG_WARN("unknown or deprecated region value: %d", region);
        return 0;
    }
    return uint32_t(val[region]);
}

meshtastic_Config_LoRaConfig_RegionCode TFTView_320x240::val2region(uint32_t val)
{
    meshtastic_Config_LoRaConfig_RegionCode region[] = {
        meshtastic_Config_LoRaConfig_RegionCode_US,       meshtastic_Config_LoRaConfig_RegionCode_EU_433,
        meshtastic_Config_LoRaConfig_RegionCode_EU_868,   meshtastic_Config_LoRaConfig_RegionCode_EU_866,
        meshtastic_Config_LoRaConfig_RegionCode_EU_N_868, meshtastic_Config_LoRaConfig_RegionCode_CN,
        meshtastic_Config_LoRaConfig_RegionCode_JP,       meshtastic_Config_LoRaConfig_RegionCode_ANZ,
        meshtastic_Config_LoRaConfig_RegionCode_KR,       meshtastic_Config_LoRaConfig_RegionCode_TW,
        meshtastic_Config_LoRaConfig_RegionCode_RU,       meshtastic_Config_LoRaConfig_RegionCode_IN,
        meshtastic_Config_LoRaConfig_RegionCode_NZ_865,   meshtastic_Config_LoRaConfig_RegionCode_TH,
        meshtastic_Config_LoRaConfig_RegionCode_LORA_24,  meshtastic_Config_LoRaConfig_RegionCode_UA_433,
        meshtastic_Config_LoRaConfig_RegionCode_MY_433,   meshtastic_Config_LoRaConfig_RegionCode_MY_919,
        meshtastic_Config_LoRaConfig_RegionCode_SG_923,   meshtastic_Config_LoRaConfig_RegionCode_PH_433,
        meshtastic_Config_LoRaConfig_RegionCode_PH_868,   meshtastic_Config_LoRaConfig_RegionCode_PH_915,
        meshtastic_Config_LoRaConfig_RegionCode_ANZ_433,  meshtastic_Config_LoRaConfig_RegionCode_KZ_433,
        meshtastic_Config_LoRaConfig_RegionCode_KZ_863,   meshtastic_Config_LoRaConfig_RegionCode_NP_865,
        meshtastic_Config_LoRaConfig_RegionCode_BR_902};
    if (val > (sizeof(region) / sizeof(region[0]) - 1)) {
        ILOG_ERROR("unknown region value: %d", val);
        return meshtastic_Config_LoRaConfig_RegionCode_UNSET;
    }
    return region[val];
}

/**
 * Translate proto role enum value to numerical position in dropdown menu
 */
uint32_t TFTView_320x240::role2val(meshtastic_Config_DeviceConfig_Role role)
{
#ifdef USE_ROUTER_ROLE
    int32_t val[] = {0, 1, 2, -1, 3, 4, 5, 6, 7, 8, 9};
#else
    int32_t val[] = {0, 1, -1, -1, -1, 2, 3, 4, 5, 6, 7};
#endif
    if (role > 10 || val[role] == -1) {
        ILOG_WARN("unknown role value: %d", role);
        return 0;
    }
    return uint32_t(val[role]);
}

/**
 * Translate value from dropdown menu to role proto enum
 */
meshtastic_Config_DeviceConfig_Role TFTView_320x240::val2role(uint32_t val)
{
    meshtastic_Config_DeviceConfig_Role role[] = {meshtastic_Config_DeviceConfig_Role_CLIENT,
                                                  meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE,
#ifdef USE_ROUTER_ROLE
                                                  meshtastic_Config_DeviceConfig_Role_ROUTER,
                                                  meshtastic_Config_DeviceConfig_Role_REPEATER,
#endif
                                                  meshtastic_Config_DeviceConfig_Role_TRACKER,
                                                  meshtastic_Config_DeviceConfig_Role_SENSOR,
                                                  meshtastic_Config_DeviceConfig_Role_TAK,
                                                  meshtastic_Config_DeviceConfig_Role_CLIENT_HIDDEN,
                                                  meshtastic_Config_DeviceConfig_Role_LOST_AND_FOUND,
                                                  meshtastic_Config_DeviceConfig_Role_TAK_TRACKER,
                                                  meshtastic_Config_DeviceConfig_Role_ROUTER_LATE};
    if (val > 10) {
        ILOG_WARN("unknown role value: %d", val);
        return meshtastic_Config_DeviceConfig_Role_CLIENT;
    }
    return role[val];
}

/**
 * Translate language proto enum value to (alphabetical) position in dropdown menu
 */
TFTView_320x240::Language TFTView_320x240::language2val(meshtastic_Language lang)
{
    switch (lang) {
    case meshtastic_Language_ENGLISH:
        return Language::English;
    case meshtastic_Language_FRENCH:
        return Language::French;
    case meshtastic_Language_GERMAN:
        return Language::Deutsch;
    case meshtastic_Language_ITALIAN:
        return Language::Italian;
    case meshtastic_Language_PORTUGUESE:
        return Language::Portuguese;
    case meshtastic_Language_SPANISH:
        return Language::Spanish;
    case meshtastic_Language_SWEDISH:
        return Language::Swedish;
    case meshtastic_Language_FINNISH:
        return Language::Finnish;
    case meshtastic_Language_POLISH:
        return Language::Polish;
    case meshtastic_Language_TURKISH:
        return Language::Turkish;
    case meshtastic_Language_SERBIAN:
        return Language::Serbian;
    case meshtastic_Language_RUSSIAN:
        return Language::Russian;
    case meshtastic_Language_DUTCH:
        return Language::Dutch;
    case meshtastic_Language_GREEK:
        return Language::Greek;
    case meshtastic_Language_NORWEGIAN:
        return Language::Norwegian;
    case meshtastic_Language_SLOVENIAN:
        return Language::Slovenian;
    case meshtastic_Language_UKRAINIAN:
        return Language::Ukrainian;
    case meshtastic_Language_BULGARIAN:
        return Language::Bulgarian;
    case meshtastic_Language_CZECH:
        return Language::Czech;
    case meshtastic_Language_DANISH:
        return Language::Danish;
    case meshtastic_Language_HUNGARIAN:
        return Language::Hungarian;
    case meshtastic_Language_AZERBAIJANI:
        return Language::Azerbaijani;
    case meshtastic_Language_SIMPLIFIED_CHINESE:
        return Language::SimplyfiedChinese;
    case meshtastic_Language_TRADITIONAL_CHINESE:
        return Language::TraditionalChinese;
    default:
        ILOG_WARN("unknown language uiconfig: %d", lang);
    }
    return Language::English;
}

/**
 * Translate value from dropdown menu to language proto enum
 */
meshtastic_Language TFTView_320x240::val2language(enum class Language lang)
{
    switch (lang) {
    case Language::English:
        return meshtastic_Language_ENGLISH;
    case Language::Azerbaijani:
        return meshtastic_Language_AZERBAIJANI;
    case Language::Bulgarian:
        return meshtastic_Language_BULGARIAN;
    case Language::Czech:
        return meshtastic_Language_CZECH;
    case Language::Danish:
        return meshtastic_Language_DANISH;
    case Language::Deutsch:
        return meshtastic_Language_GERMAN;
    case Language::Greek:
        return meshtastic_Language_GREEK;
    case Language::Spanish:
        return meshtastic_Language_SPANISH;
    case Language::French:
        return meshtastic_Language_FRENCH;
    case Language::Italian:
        return meshtastic_Language_ITALIAN;
    case Language::Hungarian:
        return meshtastic_Language_HUNGARIAN;
    case Language::Dutch:
        return meshtastic_Language_DUTCH;
    case Language::Norwegian:
        return meshtastic_Language_NORWEGIAN;
    case Language::Polish:
        return meshtastic_Language_POLISH;
    case Language::Portuguese:
        return meshtastic_Language_PORTUGUESE;
    case Language::Russian:
        return meshtastic_Language_RUSSIAN;
    case Language::Slovenian:
        return meshtastic_Language_SLOVENIAN;
    case Language::Serbian:
        return meshtastic_Language_SERBIAN;
    case Language::Finnish:
        return meshtastic_Language_FINNISH;
    case Language::Swedish:
        return meshtastic_Language_SWEDISH;
    case Language::Turkish:
        return meshtastic_Language_TURKISH;
    case Language::Ukrainian:
        return meshtastic_Language_UKRAINIAN;
    case Language::SimplyfiedChinese:
        return meshtastic_Language_SIMPLIFIED_CHINESE;
    case Language::TraditionalChinese:
        return meshtastic_Language_TRADITIONAL_CHINESE;
    default:
        ILOG_WARN("unknown language: %d", static_cast<uint32_t>(lang));
    }
    return meshtastic_Language_ENGLISH;
}

/**
 * @brief Set lv_i18n language
 */
void TFTView_320x240::setLocale(meshtastic_Language lang)
{
    const char *locale = "en_US.UTF-8";
    switch (lang) {
    case meshtastic_Language_ENGLISH:
        lv_i18n_set_locale("en");
        break;
    case meshtastic_Language_BULGARIAN:
        lv_i18n_set_locale("bg");
        locale = "bg_BG.UTF-8";
        break;
    case meshtastic_Language_GERMAN:
        lv_i18n_set_locale("de");
        locale = "de_DE.UTF-8";
        break;
    case meshtastic_Language_SPANISH:
        lv_i18n_set_locale("es");
        locale = "es_ES.UTF-8";
        break;
    case meshtastic_Language_FRENCH:
        lv_i18n_set_locale("fr");
        locale = "fr_FR.UTF-8";
        break;
    case meshtastic_Language_ITALIAN:
        lv_i18n_set_locale("it");
        locale = "it_IT.UTF-8";
        break;
    case meshtastic_Language_PORTUGUESE:
        lv_i18n_set_locale("pt");
        locale = "pt_PT.UTF-8";
        break;
    case meshtastic_Language_SWEDISH:
        lv_i18n_set_locale("se");
        locale = "sv_SE.UTF-8";
        break;
    case meshtastic_Language_FINNISH:
        lv_i18n_set_locale("fi");
        locale = "fi_FI.UTF-8";
        break;
    case meshtastic_Language_POLISH:
        lv_i18n_set_locale("pl");
        locale = "pl_PL.UTF-8";
        break;
    case meshtastic_Language_TURKISH:
        lv_i18n_set_locale("tr");
        locale = "tr_TR.UTF-8";
        break;
    case meshtastic_Language_SERBIAN:
        lv_i18n_set_locale("sr");
        locale = "sr_RS.UTF-8";
        break;
    case meshtastic_Language_DUTCH:
        lv_i18n_set_locale("nl");
        locale = "nl_NL.UTF-8";
        break;
    case meshtastic_Language_RUSSIAN:
        lv_i18n_set_locale("ru");
        locale = "ru_RU.UTF-8";
        break;
    case meshtastic_Language_GREEK:
        lv_i18n_set_locale("el");
        locale = "el_GR.UTF-8";
        break;
    case meshtastic_Language_NORWEGIAN:
        lv_i18n_set_locale("no");
        locale = "no_NO.UTF-8";
        break;
    case meshtastic_Language_SLOVENIAN:
        lv_i18n_set_locale("sl");
        locale = "sl_SI.UTF-8";
        break;
    case meshtastic_Language_UKRAINIAN:
        lv_i18n_set_locale("uk");
        locale = "uk_UA.UTF-8";
        break;
    case meshtastic_Language_CZECH:
        lv_i18n_set_locale("cs");
        locale = "cs_CZ.UTF-8";
        break;
    case meshtastic_Language_DANISH:
        lv_i18n_set_locale("da");
        locale = "da_DK.UTF-8";
        break;
    case meshtastic_Language_HUNGARIAN:
        lv_i18n_set_locale("hu");
        locale = "hu_HU.UTF-8";
        break;
    case meshtastic_Language_AZERBAIJANI:
        lv_i18n_set_locale("az");
        locale = "az_AZ.UTF-8";
        break;
    case meshtastic_Language_SIMPLIFIED_CHINESE:
        lv_i18n_set_locale("cn");
        locale = "zh_CN.UTF-8";
        break;
    case meshtastic_Language_TRADITIONAL_CHINESE:
        lv_i18n_set_locale("tw");
        locale = "zh_TW.UTF-8";
        break;
    default:
        ILOG_WARN("Language %d not implemented", lang);
        break;
    }

#if defined(LOCALE_SUPPORT)
    std::locale::global(std::locale(locale));
#else
    (void)locale;
#endif
}

/**
 * @brief Set language (using dropdown strings)
 */
void TFTView_320x240::setLanguage(meshtastic_Language lang)
{
    char buf1[20], buf2[40];
    lv_dropdown_set_selected(objects.settings_language_dropdown, static_cast<uint32_t>(language2val(lang)));
    lv_dropdown_get_selected_str(objects.settings_language_dropdown, buf1, sizeof(buf1));
    lv_snprintf(buf2, sizeof(buf2), _("Language: %s"), buf1);
    lv_label_set_text(objects.basic_settings_language_label, buf2);
}

/**
 * @brief Set timeout
 */
void TFTView_320x240::setTimeout(uint32_t timeout)
{
    char buf[32];
    if (timeout == 0)
        lv_snprintf(buf, sizeof(buf), _("Screen Timeout: off"));
    else
        lv_snprintf(buf, sizeof(buf), _("Screen Timeout: %ds"), timeout);
    lv_label_set_text(objects.basic_settings_timeout_label, buf);
    THIS->displaydriver->setScreenTimeout(timeout);
}

/**
 * @brief Set brightness
 */
void TFTView_320x240::setBrightness(uint32_t brightness)
{
    char buf[32];
    lv_snprintf(buf, sizeof(buf), _("Screen Brightness: %d%%"), uint16_t(round((brightness * 100) / 255.0)));
    lv_label_set_text(objects.basic_settings_brightness_label, buf);
    THIS->displaydriver->setBrightness((uint8_t)brightness);
}

/**
 * @brief Set theme to new value
 */
void TFTView_320x240::setTheme(uint32_t value)
{
    char buf1[30], buf2[30];
    lv_dropdown_set_selected(objects.settings_theme_dropdown, value);
    lv_dropdown_get_selected_str(objects.settings_theme_dropdown, buf1, sizeof(buf1));
    lv_snprintf(buf2, sizeof(buf2), _("Theme: %s"), buf1);
    lv_label_set_text(objects.basic_settings_theme_label, buf2);

    // change theme and redraw UI
    Themes::set(Themes::Theme(value));
    updateTheme();
}

/**
 * @brief Save all data from node options panel
 */
void TFTView_320x240::storeNodeOptions(void)
{
    // store node filter options
    meshtastic_NodeFilter &filter = db.uiConfig.node_filter;
    db.uiConfig.has_node_filter = true;
    filter.unknown_switch = lv_obj_has_state(objects.nodes_filter_unknown_switch, LV_STATE_CHECKED);
    filter.offline_switch = lv_obj_has_state(objects.nodes_filter_offline_switch, LV_STATE_CHECKED);
    filter.public_key_switch = lv_obj_has_state(objects.nodes_filter_public_key_switch, LV_STATE_CHECKED);
    // filter.channel = lv_dropdown_get_selected(objects.nodes_filter_channel_dropdown);
    filter.hops_away = lv_dropdown_get_selected(objects.nodes_filter_hops_dropdown);
    // filter.mqtt_switch = lv_obj_has_state(objects.nodes_filter_mqtt_switch, LV_STATE_CHECKED);
    filter.position_switch = lv_obj_has_state(objects.nodes_filter_position_switch, LV_STATE_CHECKED);
    strncpy(filter.node_name, lv_textarea_get_text(objects.nodes_filter_name_area), sizeof(filter.node_name));

    // store node highlight options
    meshtastic_NodeHighlight &highlight = db.uiConfig.node_highlight;
    db.uiConfig.has_node_highlight = true;
    highlight.chat_switch = lv_obj_has_state(objects.nodes_hl_active_chat_switch, LV_STATE_CHECKED);
    highlight.position_switch = lv_obj_has_state(objects.nodes_hl_position_switch, LV_STATE_CHECKED);
    highlight.telemetry_switch = lv_obj_has_state(objects.nodes_hl_telemetry_switch, LV_STATE_CHECKED);
    highlight.iaq_switch = lv_obj_has_state(objects.nodes_hliaq_switch, LV_STATE_CHECKED);
    strncpy(highlight.node_name, lv_textarea_get_text(objects.nodes_hl_name_area), sizeof(highlight.node_name));

    controller->storeUIConfig(db.uiConfig);
}

/**
 * @brief erase chat and all its resources
 */
void TFTView_320x240::eraseChat(uint32_t channelOrNode)
{
    if (chats.find(channelOrNode) == chats.end()) {
        ILOG_WARN("eraseChat: channelOrNode %d not found", channelOrNode);
        return;
    }
    if (channelOrNode < c_max_channels) {
        uint8_t ch = (uint8_t)channelOrNode;
        if (state == MeshtasticView::eRunning) {
            lv_obj_delete_delayed(chats.at(ch), 500);
        } else {
            lv_obj_del(chats.at(ch));
        }
        lv_obj_t *chGrp = channelGroup.at(ch);
        if (chGrp) {
            lv_obj_del(chGrp);
            channelGroup[ch] = nullptr;
        }
        chats.erase(ch);
    } else {
        uint32_t nodeNum = channelOrNode;
        if (state == MeshtasticView::eRunning) {
            lv_obj_delete_delayed(chats.at(nodeNum), 500);
        } else {
            lv_obj_delete(chats.at(nodeNum));
        }
        lv_obj_del(messages.at(nodeNum));
        messages.erase(nodeNum);
        chats.erase(nodeNum);
        requestNodeListPresentation(nodeStore.setActiveChat(nodeNum, false));
    }
    clearChatUnread(channelOrNode);
    chatPreviewLabels.erase(channelOrNode);
    chatTimeLabels.erase(channelOrNode);
    chatUnreadLabels.erase(channelOrNode);
    chatDeleteButtons.erase(channelOrNode);
}

/**
 * @brief clears all (persistent) chat messages
 */
void TFTView_320x240::clearChatHistory(void)
{
    for (auto &it : chats) {
        lv_obj_delete(it.second);
        if (it.first < c_max_channels) {
            lv_obj_delete(channelGroup[it.first]);
            channelGroup[it.first] = nullptr;
        } else {
            lv_obj_delete(messages[it.first]);
            nodeStore.setActiveChat(it.first, false);
        }
    }
    chats.clear();
    messages.clear();
    chatPreviewLabels.clear();
    chatTimeLabels.clear();
    chatUnreadLabels.clear();
    chatDeleteButtons.clear();
    chatHistories.clear();
    cachedChatEntryCount = 0;
    chatUnreadTracker.clearAll();
    updateUnreadMessages();
    updateActiveChats();
    updateNodesFiltered(true);
    // Bulk state change: force visible-row rebinding even when the filtered
    // order is unchanged, so active-chat borders clear immediately.
    syncNodeListPresentation(true);
    controller->removeTextMessages(0, 0, 0);
}

/**
 * @brief User widget OK button handling
 *
 * @param e
 */
void TFTView_320x240::ui_event_ok(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        switch (THIS->activeSettings) {
        case eSetup: {
            meshtastic_Config_LoRaConfig &lora = THIS->db.config.lora;
            meshtastic_Config_LoRaConfig_RegionCode region =
                THIS->val2region(lv_dropdown_get_selected(objects.setup_region_dropdown));

            if (region != lora.region) {
                if (lora.use_preset)
                    lora.modem_preset = LoRaPresets::getDefaultPreset(region);

                char buf1[20], buf2[30];
                lv_dropdown_get_selected_str(objects.setup_region_dropdown, buf1, sizeof(buf1));
                lv_snprintf(buf2, sizeof(buf2), _("Region: %s"), buf1);
                lv_label_set_text(objects.basic_settings_region_label, buf2);
                lv_snprintf(buf2, sizeof(buf2), _("Modem Preset: %s"), LoRaPresets::modemPresetToString(lora.modem_preset));
                lv_label_set_text(objects.basic_settings_modem_preset_label, buf2);

                uint32_t defaultSlot = LoRaPresets::getDefaultSlot(region, lora.modem_preset, THIS->db.channel[0].settings.name);
                uint32_t numChannels = LoRaPresets::getNumChannels(region, lora.modem_preset);
                lora.region = region;
                lora.channel_num = (defaultSlot <= numChannels ? defaultSlot : 1);
                THIS->showLoRaFrequency(lora);
                THIS->controller->sendConfig(meshtastic_Config_LoRaConfig{lora}, THIS->ownNode);
            }

            char buf[30];
            const char *userShort = lv_textarea_get_text(objects.setup_user_short_textarea);
            const char *userLong = lv_textarea_get_text(objects.setup_user_long_textarea);
            if (userShort[0] == '\0' && userLong[0] == '\0') {
                THIS->ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);
            } else if (strcmp(userShort, THIS->db.short_name) || strcmp(userLong, THIS->db.long_name)) {
                lv_snprintf(buf, sizeof(buf), _("User name: %s"), userShort);
                lv_label_set_text(objects.basic_settings_user_label, buf);
                strcpy(THIS->db.short_name, userShort);
                strcpy(THIS->db.long_name, userLong);
                meshtastic_User user{}; // TODO: don't overwrite is_licensed
                strcpy(user.short_name, userShort);
                strcpy(user.long_name, userLong);
                THIS->controller->sendConfig(user, THIS->ownNode);
                THIS->notifyReboot(true);
            }

            lv_obj_add_flag(objects.initial_setup_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.home_button);
            break;
        }
        case eUsername: {
            char buf[30];
            const char *userShort = lv_textarea_get_text(objects.settings_user_short_textarea);
            const char *userLong = lv_textarea_get_text(objects.settings_user_long_textarea);
            if (strcmp(userShort, THIS->db.short_name) || strcmp(userLong, THIS->db.long_name)) {
                lv_snprintf(buf, sizeof(buf), _("User name: %s"), userShort);
                lv_label_set_text(objects.basic_settings_user_label, buf);
                strcpy(THIS->db.short_name, userShort);
                strcpy(THIS->db.long_name, userLong);
                meshtastic_User user{}; // TODO: don't overwrite is_licensed
                strcpy(user.short_name, userShort);
                strcpy(user.long_name, userLong);
                THIS->controller->sendConfig(user, THIS->ownNode);
                THIS->notifyReboot(true);
            }
            lv_obj_add_flag(objects.settings_username_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_user_button);
            break;
        }
        case eDeviceRole: {
            meshtastic_Config_DeviceConfig &device = THIS->db.config.device;
            meshtastic_Config_DeviceConfig_Role role =
                THIS->val2role(lv_dropdown_get_selected(objects.settings_device_role_dropdown));

            if (role != device.role) {
                char buf1[30], buf2[40];
                lv_dropdown_get_selected_str(objects.settings_device_role_dropdown, buf1, sizeof(buf1));
                lv_snprintf(buf2, sizeof(buf2), _("Device Role: %s"), buf1);
                lv_label_set_text(objects.basic_settings_role_label, buf2);

                device.role = role;
                THIS->controller->sendConfig(meshtastic_Config_DeviceConfig{device}, THIS->ownNode);
                THIS->notifyReboot(true);
            }
            lv_obj_add_flag(objects.settings_device_role_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_role_button);
            break;
        }
        case eTimezone: {
            meshtastic_Config_DeviceConfig &device = THIS->db.config.device;
            const char *tzdef = m9SelectedTimezone();
            if (!tzdef) {
                const NodeRecord *record = THIS->ownNode ? THIS->nodeStore.find(THIS->ownNode) : nullptr;
                tzdef = record ? m9TimezoneFromPosition(record->position) : nullptr;
            }
            if (tzdef && std::strcmp(device.tzdef, tzdef) != 0) {
                std::strncpy(device.tzdef, tzdef, sizeof(device.tzdef));
                device.tzdef[sizeof(device.tzdef) - 1] = '\0';
                THIS->controller->sendConfig(meshtastic_Config_DeviceConfig{device}, THIS->ownNode);
                lv_label_set_text_fmt(objects.basic_settings_timezone_label, _("Timezone: %s"),
                                       m9TimezoneDisplayName(device.tzdef));
            }
            lv_obj_add_flag(objects.settings_timezone, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_timezone_button);
            break;
        }
        case eRegion: {
            meshtastic_Config_LoRaConfig &lora = THIS->db.config.lora;
            meshtastic_Config_LoRaConfig_ModemPreset preset = lora.modem_preset;
            meshtastic_Config_LoRaConfig_RegionCode region =
                THIS->val2region(lv_dropdown_get_selected(objects.settings_region_dropdown));
            if (lora.use_preset) {
                preset = LoRaPresets::getDefaultPreset(region);
            }
            uint32_t numChannels = LoRaPresets::getNumChannels(region, preset);
            if (numChannels == 0) {
                // region not possible for selected preset, revert
                lv_dropdown_set_selected(objects.settings_region_dropdown, THIS->region2val(lora.region));
                return;
            }

            if (region != lora.region) {
                lora.modem_preset = preset;

                char buf1[20], buf2[30];
                lv_dropdown_get_selected_str(objects.settings_region_dropdown, buf1, sizeof(buf1));
                lv_snprintf(buf2, sizeof(buf2), _("Region: %s"), buf1);
                lv_label_set_text(objects.basic_settings_region_label, buf2);
                lv_snprintf(buf2, sizeof(buf2), _("Modem Preset: %s"), LoRaPresets::modemPresetToString(lora.modem_preset));
                lv_label_set_text(objects.basic_settings_modem_preset_label, buf2);

                meshtastic_Channel &ch = THIS->db.channel[0];
                uint32_t defaultSlot = lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET ? lora.channel_num : 0;
                if (defaultSlot == 0) {
                    defaultSlot = LoRaPresets::getDefaultSlot(region, lora.modem_preset, ch.settings.name);
                }
                lora.region = region;
                lora.channel_num = (defaultSlot <= numChannels ? defaultSlot : 1);
                THIS->setChannelName(ch);
                THIS->controller->sendConfig(meshtastic_Config_LoRaConfig{lora}, THIS->ownNode);
                THIS->showLoRaFrequency(lora);
            }
            lv_obj_add_flag(objects.settings_region_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_region_button);
            break;
        }
        case eModemPreset: {
            meshtastic_Config_LoRaConfig &lora = THIS->db.config.lora;
            meshtastic_Config_LoRaConfig_ModemPreset preset =
                THIS->val2preset(lv_dropdown_get_selected(objects.settings_modem_preset_dropdown));
            meshtastic_Channel &ch = THIS->db.channel[0];
            uint16_t channelNum = lv_slider_get_value(objects.frequency_slot_slider);
            if (preset != lora.modem_preset || lora.channel_num != channelNum) {
                char buf1[20], buf2[32];
                lv_dropdown_get_selected_str(objects.settings_modem_preset_dropdown, buf1, sizeof(buf1));
                lv_snprintf(buf2, sizeof(buf2), _("Modem Preset: %s"), buf1);
                lv_label_set_text(objects.basic_settings_modem_preset_label, buf2);

                lora.use_preset = true;
                lora.modem_preset = preset;
                lora.channel_num = channelNum;
                THIS->setChannelName(ch);
                THIS->showLoRaFrequency(lora);
                THIS->controller->sendConfig(meshtastic_Config_LoRaConfig{lora}, THIS->ownNode);
            }
            lv_obj_add_flag(objects.settings_modem_preset_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_modem_preset_button);
            break;
        }
        case eChannel: {
            for (int i = 0; i < c_max_channels; i++) {
                // check if channel changed, then update and send to radio
                if (memcmp(&THIS->db.channel[i], &THIS->channel_scratch[i], sizeof(THIS->channel_scratch[i])) != 0) {
                    THIS->channel_scratch[i].has_settings = true;
                    THIS->updateChannelConfig(THIS->channel_scratch[i]);
                    THIS->controller->sendConfig(THIS->channel_scratch[i], THIS->ownNode);
                }
            }

            int8_t ch = (signed long)THIS->ch_label[0]->user_data;
            THIS->setChannelName(THIS->db.channel[ch]);
            lv_obj_clear_state(objects.settings_channel_panel, LV_STATE_DISABLED);
            lv_obj_add_flag(objects.settings_channel_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_channel_button);
            delete[] THIS->channel_scratch;
            break;
        }
        case eWifi: {
            char buf[30];
            const char *ssid = lv_textarea_get_text(objects.settings_wifi_ssid_textarea);
            const char *psk = lv_textarea_get_text(objects.settings_wifi_password_textarea);
            if (strlen(ssid) == 0 || strlen(psk) == 0)
                return;
            lv_snprintf(buf, sizeof(buf), _("WiFi: %s"), ssid[0] ? ssid : _("<not set>"));
            lv_label_set_text(objects.basic_settings_wifi_label, buf);
            if (strcmp(THIS->db.config.network.wifi_ssid, ssid) != 0 || strcmp(THIS->db.config.network.wifi_psk, psk) != 0) {
                strcpy(THIS->db.config.network.wifi_ssid, ssid);
                strcpy(THIS->db.config.network.wifi_psk, psk);
                THIS->db.config.network.wifi_enabled = true;
                THIS->controller->sendConfig(meshtastic_Config_NetworkConfig{THIS->db.config.network}, THIS->ownNode);
                THIS->notifyReboot(true);
            }
            THIS->enablePanel(objects.home_panel);
            lv_obj_add_flag(objects.settings_wifi_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_wifi_button);
            break;
        }
        case eLanguage: {
            uint32_t value = lv_dropdown_get_selected(objects.settings_language_dropdown);
            meshtastic_Language lang = THIS->val2language(static_cast<Language>(value));
            if (lang != THIS->db.uiConfig.language) {
                THIS->db.uiConfig.language = lang;
                THIS->controller->storeUIConfig(THIS->db.uiConfig);
                THIS->controller->requestReboot(3, THIS->ownNode);
                THIS->notifyReboot(true);
            }

            lv_obj_add_flag(objects.settings_language_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_language_button);
            break;
        }
        case eScreenTimeout: {
            uint32_t value = lv_slider_get_value(objects.screen_timeout_slider);
            if (value > 5)
                value -= value % 5;
            if (value != THIS->db.uiConfig.screen_timeout) {
                THIS->setTimeout(value);
                THIS->db.uiConfig.screen_timeout = value;
                THIS->controller->storeUIConfig(THIS->db.uiConfig);
            }
            lv_obj_add_flag(objects.settings_screen_timeout_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_timeout_button);
            break;
        }
        case eScreenLock: {
            const char *pin = lv_textarea_get_text(objects.settings_screen_lock_password_textarea);
            bool screenLock = lv_obj_has_state(objects.settings_screen_lock_switch, LV_STATE_CHECKED);
            bool settingsLock = lv_obj_has_state(objects.settings_settings_lock_switch, LV_STATE_CHECKED);
            if ((screenLock || settingsLock) && (atol(pin) == 0 || strlen(pin) != 6))
                return; // require pin != "000000"
            if ((screenLock != THIS->db.uiConfig.screen_lock) || settingsLock != THIS->db.uiConfig.settings_lock ||
                atol(pin) != THIS->db.uiConfig.pin_code) {
                THIS->db.uiConfig.screen_lock = screenLock;
                THIS->db.uiConfig.settings_lock = settingsLock;
                THIS->db.uiConfig.pin_code = atol(pin);
                THIS->controller->storeUIConfig(THIS->db.uiConfig);
            }

            char buf[40];
            lv_snprintf(buf, 40, _("Lock: %s/%s"), screenLock ? _("on") : _("off"), settingsLock ? _("on") : _("off"));
            lv_label_set_text(objects.basic_settings_screen_lock_label, buf);
            lv_obj_add_flag(objects.settings_screen_lock_panel, LV_OBJ_FLAG_HIDDEN);

            break;
        }
        case eScreenBrightness: {
            int32_t value = lv_slider_get_value(objects.brightness_slider) * 255 / 100;
            if (value != THIS->db.uiConfig.screen_brightness) {
                THIS->setBrightness(value);
                THIS->db.uiConfig.screen_brightness = value;
                THIS->controller->storeUIConfig(THIS->db.uiConfig);
            }
            lv_obj_add_flag(objects.settings_brightness_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_brightness_button);
            break;
        }
        case eTheme: {
            uint32_t value = lv_dropdown_get_selected(objects.settings_theme_dropdown);
            if (value != THIS->db.uiConfig.theme) {
                THIS->setTheme(value);
                THIS->db.uiConfig.theme = meshtastic_Theme(value);
                THIS->controller->storeUIConfig(THIS->db.uiConfig);
                lv_obj_set_style_bg_img_recolor(objects.settings_button, colorMesh,
                                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            }

            lv_obj_add_flag(objects.settings_theme_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_theme_button);
            lv_obj_invalidate(objects.main_screen);
            break;
        }
        case eInputControl: {
            char new_val_kbd[10], new_val_ptr[10];
            lv_dropdown_get_selected_str(objects.settings_keyboard_input_dropdown, new_val_kbd, sizeof(new_val_kbd));
            lv_dropdown_get_selected_str(objects.settings_mouse_input_dropdown, new_val_ptr, sizeof(new_val_ptr));

            bool error = false;
            if (strcmp(THIS->old_val1_scratch, new_val_kbd) != 0) {
                if (strcmp(THIS->old_val1_scratch, _("none")) != 0) {
                    THIS->inputdriver->releaseKeyboardDevice();
                }
                if (strcmp(new_val_kbd, _("none")) != 0) {
                    error &= THIS->inputdriver->useKeyboardDevice(new_val_kbd);
                    KeypadReleaseGuard::attach(THIS->inputdriver->getKeyboard());
                }
            }
            if (strcmp(THIS->old_val2_scratch, new_val_ptr) != 0) {
                if (strcmp(THIS->old_val2_scratch, _("none")) != 0) {
                    THIS->inputdriver->releasePointerDevice();
                }
                if (strcmp(new_val_ptr, _("none")) != 0) {
                    error &= THIS->inputdriver->usePointerDevice(new_val_ptr);
                }
            }

            THIS->setInputButtonLabel();

            if (error) {
                ILOG_WARN("failed to use %s/%s", new_val_kbd, new_val_ptr);
                return;
            }

            std::string current_kbd = THIS->inputdriver->getCurrentKeyboardDevice();
            std::string current_ptr = THIS->inputdriver->getCurrentPointerDevice();
            if (strcmp(THIS->old_val1_scratch, current_kbd.c_str()) != 0 ||
                strcmp(THIS->old_val2_scratch, current_ptr.c_str()) != 0) {
                THIS->setInputGroup();
            }

            lv_obj_add_flag(objects.settings_input_control_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_input_button);
            break;
        }
        case eAlertBuzzer: {
#ifdef ELECROW_ThinkNode_M9
            if (meshflow_preview_ringtone)
                meshflow_preview_ringtone(nullptr);
#endif
            meshtastic_ModuleConfig_ExternalNotificationConfig &config = THIS->db.module_config.external_notification;
            int tone = lv_dropdown_get_selected(objects.settings_ringtone_dropdown) + 1;

            bool alert_message = lv_obj_has_state(objects.settings_alert_buzzer_switch, LV_STATE_CHECKED);
            if ((!config.enabled || !config.alert_message_buzzer) && alert_message) {
                if (!config.enabled || !config.alert_message_buzzer || !config.use_pwm || !config.use_i2s_as_buzzer) {
                    config.enabled = true;
                    config.alert_message_buzzer = true;
                    config.use_pwm = true;
                    config.nag_timeout = 0;
#ifdef USE_I2S_BUZZER
                    config.use_i2s_as_buzzer = true;
                    config.use_pwm = false;
#endif
                }
                THIS->notifyReboot(true);
                THIS->controller->sendConfig(meshtastic_ModuleConfig_ExternalNotificationConfig{config}, THIS->ownNode);
            }

            // the banner setting is not part of this dialog and stays untouched
            THIS->db.uiConfig.alert_enabled = alert_message;
            THIS->db.uiConfig.ring_tone_id = tone;
            THIS->controller->sendConfig(ringtone[alert_message ? tone : 0].rtttl, THIS->ownNode);
            THIS->setBellText(THIS->db.uiConfig.banner_enabled, THIS->db.uiConfig.alert_enabled);
            THIS->controller->storeUIConfig(THIS->db.uiConfig);

            lv_obj_add_flag(objects.settings_alert_buzzer_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_alert_button);
            break;
        }
        case eBackupRestore: {
            uint32_t option = lv_dropdown_get_selected(objects.settings_backup_restore_dropdown);
            if (lv_obj_has_state(objects.settings_backup_checkbox, LV_STATE_CHECKED)) {
                THIS->backup(option);
            } else if (lv_obj_has_state(objects.settings_restore_checkbox, LV_STATE_CHECKED)) {
                THIS->restore(option);
            }
            lv_obj_add_flag(objects.settings_backup_restore_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_backup_restore_button);
            break;
        }
        case eReset: {
            uint32_t option = lv_dropdown_get_selected(objects.settings_reset_dropdown);
            if (option == 2) {
                THIS->clearChatHistory();
            } else {
                THIS->notifyReboot(true);
                THIS->controller->requestReset(option, THIS->ownNode);
            }
            lv_obj_add_flag(objects.settings_reset_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_reset_button);
            break;
        }
        case eDisplayMode: {
            meshtastic_Config_DisplayConfig &display = THIS->db.config.display;
            meshtastic_Config_BluetoothConfig &bluetooth = THIS->db.config.bluetooth;
            display.displaymode = meshtastic_Config_DisplayConfig_DisplayMode_DEFAULT;
            bluetooth.enabled = true;
            THIS->controller->sendConfig(meshtastic_Config_DisplayConfig{display}, THIS->ownNode);
            THIS->controller->sendConfig(meshtastic_Config_BluetoothConfig{bluetooth}, THIS->ownNode);
            THIS->controller->requestReboot(5, THIS->ownNode);
            lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 4000, 1000, false);
            lv_obj_add_flag(objects.reboot_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(objects.settings_reboot_panel, LV_OBJ_FLAG_HIDDEN);
            break;
        }
        case eModifyChannel: {
            meshtastic_ChannelSettings_psk_t psk = {};
            const char *name = lv_textarea_get_text(objects.settings_modify_channel_name_textarea);
            const char *base64 = lv_textarea_get_text(objects.settings_modify_channel_psk_textarea);
            uint8_t btn_id = (unsigned long)objects.settings_modify_channel_name_textarea->user_data;
            int8_t ch = (signed long)THIS->ch_label[btn_id]->user_data;

            if (strlen(base64) == 0 && strlen(name) == 0) {
                // delete channel
                THIS->channel_scratch[ch].role = meshtastic_Channel_Role_DISABLED;
                THIS->channel_scratch[ch].settings.psk.size = 0;
                memset(THIS->channel_scratch[ch].settings.name, 0, sizeof(THIS->channel_scratch[ch].settings.name));
                memset(THIS->channel_scratch[ch].settings.psk.bytes, 0, sizeof(THIS->channel_scratch[ch].settings.psk.bytes));
                THIS->channel_scratch[ch].has_settings = false;
                lv_label_set_text(THIS->ch_label[btn_id], _("<unset>"));
                THIS->activeSettings = eChannel;
            } else {
                int paddings = (4 - strlen(base64) % 4) % 4;
                while (paddings-- > 0) {
                    lv_textarea_add_text(objects.settings_modify_channel_psk_textarea, "=");
                }

                if (THIS->base64ToPsk(lv_textarea_get_text(objects.settings_modify_channel_psk_textarea), psk.bytes, psk.size)) {
                    if (strlen(name) || psk.size) {
                        // TODO: fill temp storage -> user data
                        lv_label_set_text(THIS->ch_label[btn_id], name);
                        strcpy(THIS->channel_scratch[ch].settings.name, name);
                        memcpy(THIS->channel_scratch[ch].settings.psk.bytes, psk.bytes, 32);
                        THIS->channel_scratch[ch].settings.psk.size = psk.size;
                        THIS->activeSettings = eChannel;
                    }
                }
                THIS->channel_scratch[ch].role = (ch == 0) ? meshtastic_Channel_Role_PRIMARY : meshtastic_Channel_Role_SECONDARY;
            }
            if (THIS->activeSettings == eChannel) {
                lv_obj_add_flag(objects.settings_modify_channel_panel, LV_OBJ_FLAG_HIDDEN);
                THIS->enablePanel(objects.settings_channel_panel);
                lv_group_focus_obj(objects.settings_channel0_button);
            }
            return;
        }
        case TFTView_320x240::eFtpPassword: {
            lv_obj_add_flag(objects.home_ftp_password_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.home_transfer_button);
            THIS->enablePanel(objects.home_panel);
            THIS->toggleFtpServer();
            return;
        }
        default:
            ILOG_ERROR("Unhandled ok event");
            break;
        }
        lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
        THIS->enablePanel(objects.controller_panel);
        THIS->enablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eNone;
    }
}

/**
 * @brief Cancel button user widget handling
 *
 * @param e
 */
void TFTView_320x240::ui_event_cancel(lv_event_t *e)
{
    lv_event_code_t event_code = lv_event_get_code(e);
    if (event_code == LV_EVENT_CLICKED) {
        lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
        switch (THIS->activeSettings) {
        case TFTView_320x240::eSetup: {
            THIS->ui_set_active(objects.home_button, objects.home_panel, objects.top_panel);
            // lv_obj_add_flag(objects.initial_setup_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.home_button);
            break;
        }
        case TFTView_320x240::eUsername: {
            lv_obj_add_flag(objects.settings_username_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_user_button);
            break;
        }
        case TFTView_320x240::eDeviceRole: {
            lv_obj_add_flag(objects.settings_device_role_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_role_button);
            break;
        }
        case TFTView_320x240::eRegion: {
            lv_obj_add_flag(objects.settings_region_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_region_button);
            break;
        }
        case TFTView_320x240::eModemPreset: {
            lv_obj_add_flag(objects.settings_modem_preset_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_modem_preset_button);
            break;
        }
        case TFTView_320x240::eChannel: {
            delete[] THIS->channel_scratch;
            lv_obj_add_flag(objects.settings_channel_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_channel_button);
            break;
        }
        case TFTView_320x240::eWifi: {
            lv_obj_add_flag(objects.settings_wifi_panel, LV_OBJ_FLAG_HIDDEN);
            THIS->enablePanel(objects.home_panel);
            lv_group_focus_obj(objects.home_wlan_button);
            break;
        }
        case TFTView_320x240::eLanguage: {
            lv_obj_add_flag(objects.settings_language_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_language_button);
            break;
        }
        case TFTView_320x240::eTimezone: {
            lv_obj_add_flag(objects.settings_timezone, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_timezone_button);
            break;
        }
        case TFTView_320x240::eScreenTimeout: {
            lv_obj_add_flag(objects.settings_screen_timeout_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_timeout_button);
            break;
        }
        case eScreenLock: {
            lv_obj_add_flag(objects.settings_screen_lock_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_screen_lock_button);
            break;
        }
        case TFTView_320x240::eScreenBrightness: {
            lv_obj_add_flag(objects.settings_brightness_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_brightness_button);
            // revert to old brightness value
            uint32_t old_brightness = THIS->db.uiConfig.screen_brightness;
            THIS->displaydriver->setBrightness((uint8_t)old_brightness);
            break;
        }
        case TFTView_320x240::eTheme: {
            lv_obj_add_flag(objects.settings_theme_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_theme_button);
            break;
        }
        case TFTView_320x240::eInputControl: {
            lv_obj_add_flag(objects.settings_input_control_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_input_button);
            break;
        }
        case TFTView_320x240::eAlertBuzzer: {
#ifdef ELECROW_ThinkNode_M9
            if (meshflow_preview_ringtone)
                meshflow_preview_ringtone(nullptr);
#endif
            lv_obj_add_flag(objects.settings_alert_buzzer_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_alert_button);
            break;
        }
        case TFTView_320x240::eBackupRestore: {
            lv_obj_add_flag(objects.settings_backup_restore_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_backup_restore_button);
            break;
        }
        case TFTView_320x240::eReset: {
            lv_obj_add_flag(objects.settings_reset_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_reset_button);
            break;
        }
        case TFTView_320x240::eDisplayMode: {
            lv_obj_add_flag(objects.settings_reboot_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.basic_settings_reset_button);
            break;
        }
        case TFTView_320x240::eModifyChannel: {
            lv_obj_add_flag(objects.settings_modify_channel_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.settings_channel0_button);
            THIS->enablePanel(objects.settings_channel_panel);
            THIS->activeSettings = eChannel;
            return;
        }
        case TFTView_320x240::eFtpPassword: {
            lv_obj_add_flag(objects.home_ftp_password_panel, LV_OBJ_FLAG_HIDDEN);
            lv_group_focus_obj(objects.home_transfer_button);
            THIS->enablePanel(objects.home_panel);
            THIS->activeSettings = eNone;
            return;
        }
        default:
            ILOG_ERROR("Unhandled cancel event");
            break;
        }

        THIS->enablePanel(objects.controller_panel);
        THIS->enablePanel(objects.tab_page_basic_settings);
        THIS->activeSettings = eNone;
    }
}

// end button event handlers

void TFTView_320x240::ui_event_screen_timeout_slider(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target_obj(e);
    char buf[20];
    uint32_t value = lv_slider_get_value(slider);
    if (value > 5)
        value -= value % 5;
    if (value == 0)
        lv_snprintf(buf, sizeof(buf), _("Timeout: off"));
    else
        lv_snprintf(buf, sizeof(buf), _("Timeout: %ds"), value);
    lv_label_set_text(objects.settings_screen_timeout_label, buf);
}

void TFTView_320x240::ui_event_brightness_slider(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target_obj(e);
    char buf[20];
    lv_snprintf(buf, sizeof(buf), _("Brightness: %d%%"), (int)lv_slider_get_value(slider));
    lv_label_set_text(objects.settings_brightness_label, buf);
    THIS->displaydriver->setBrightness((uint8_t)(lv_slider_get_value(slider) * 255 / 100));
}

void TFTView_320x240::ui_event_frequency_slot_slider(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target_obj(e);
    char buf[40];
    uint32_t channel = (uint32_t)lv_slider_get_value(slider);
    sprintf(buf, _("FrequencySlot: %d (%g MHz)"), channel,
            LoRaPresets::getRadioFreq(THIS->db.config.lora.region,
                                      THIS->val2preset(lv_dropdown_get_selected(objects.settings_modem_preset_dropdown)),
                                      channel));
    lv_label_set_text(objects.frequency_slot_label, buf);
}

void TFTView_320x240::ui_event_modem_preset_dropdown(lv_event_t *e)
{
    lv_obj_t *dropdown = lv_event_get_target_obj(e);
    meshtastic_Config_LoRaConfig_ModemPreset preset = THIS->val2preset(lv_dropdown_get_selected(dropdown));
    uint32_t numChannels = LoRaPresets::getNumChannels(THIS->db.config.lora.region, preset);
    if (numChannels == 0) {
        // preset not possible for this region, revert
        lv_dropdown_set_selected(dropdown, THIS->db.config.lora.modem_preset);
        numChannels = LoRaPresets::getNumChannels(THIS->db.config.lora.region, THIS->db.config.lora.modem_preset);
        return;
    }

    uint32_t channel = LoRaPresets::getDefaultSlot(THIS->db.config.lora.region, preset, THIS->db.channel[0].settings.name);
    if (channel > numChannels)
        channel = 1;
    lv_slider_set_range(objects.frequency_slot_slider, 1, numChannels);
    lv_slider_set_value(objects.frequency_slot_slider, channel, LV_ANIM_ON);

    char buf[40];
    sprintf(buf, _("FrequencySlot: %d (%g MHz)"), channel,
            LoRaPresets::getRadioFreq(THIS->db.config.lora.region, preset, channel));
    lv_label_set_text(objects.frequency_slot_label, buf);
}

void TFTView_320x240::ui_event_setup_region_dropdown(lv_event_t *e) {}

// animations
void TFTView_320x240::ui_anim_radar_cb(void *var, int32_t r)
{
    lv_img_set_angle(objects.radar_beam, r);
}

/**
 * @brief Dynamically show user widget
 *        First a panel is created where the widget is located in, then the widget is drawn.
 *        "active_widget" contains the surrounding panel which must be destroyed
 *        to remove the widget from the screen (e.g. by pressing OK/Cancel).
 *
 * @param func
 */
void TFTView_320x240::showUserWidget(UserWidgetFunc createWidget)
{
    lv_obj_t *obj = lv_obj_create(objects.main_screen);
    lv_obj_set_pos(obj, 39, 25);
    lv_obj_set_size(obj, LV_PCT(88), LV_PCT(90));
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(obj, colorDarkGray, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(obj, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_radius(obj, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    activeWidget = obj;

    createWidget(activeWidget, NULL, 0);
}

void TFTView_320x240::handleAddMessage(char *msg)
{
    // retrieve nodeNum + channel from activeMsgContainer
    uint32_t to = UINT32_MAX;
    uint8_t ch = 0;
    uint8_t hopLimit = db.config.lora.hop_limit;
    uint32_t requestId;
    uint32_t channelOrNode = (unsigned long)activeMsgContainer->user_data;
    bool usePkc = false;

    auto callback = [this](const ResponseHandler::Request &req, ResponseHandler::EventType evt, int32_t pass) {
        this->onTextMessageCallback(req, evt, pass);
    };

    if (channelOrNode < c_max_channels) {
        ch = (uint8_t)channelOrNode;
        requestId = requests.addRequest(ch, ResponseHandler::TextMessageRequest, (void *)(long)ch, callback);
    } else {
        ch = nodeChannel(channelOrNode);
        to = channelOrNode;
        usePkc = nodeHasKey(to);
        requestId = requests.addRequest(to, ResponseHandler::TextMessageRequest, (void *)to, callback);
        // trial: hoplimit optimization for direct text messages
        hopLimit = nodeHopLimit(to, db.config.lora.hop_limit);
    }

    // tweak to allow multiple lines in single line text area
    for (int i = 0; i < strlen(msg); i++)
        if (msg[i] == CR_REPLACEMENT)
            msg[i] = '\n';

    addMessage(activeMsgContainer, actTime, requestId, msg, LogMessage::eNone, to, ch);
    controller->sendTextMessage(to, ch, hopLimit, actTime, requestId, usePkc, msg);
}

/**
 * display message that has just been written and sent out
 */
void TFTView_320x240::addMessage(lv_obj_t *container, uint32_t msgTime, uint32_t requestId, char *msg,
                                 LogMessage::MsgStatus status, uint32_t to, uint8_t ch)
{
    char text[284]{};
    const uint32_t length = timestamp(text, msgTime, status == LogMessage::eNone);
    snprintf(text + length, sizeof(text) - length, "%s", msg);
    ChatHistory::Entry entry;
    entry.text = text;
    entry.sent = true;
    entry.requestId = requestId;
    entry.status = status;
    entry.to = to;
    entry.channel = ch;
    entry.payload = msg;
    appendChatEntry(container, std::move(entry));
}

lv_obj_t *TFTView_320x240::createChatBubble(lv_obj_t *container, const ChatHistory::Entry &entry)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);

    lv_obj_t *hiddenPanel = lv_obj_create(container);
    lv_obj_set_width(hiddenPanel, lv_pct(100));
    lv_obj_set_height(hiddenPanel, LV_SIZE_CONTENT);
    lv_obj_set_align(hiddenPanel, LV_ALIGN_CENTER);
    lv_obj_add_flag(hiddenPanel, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_clear_flag(hiddenPanel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(hiddenPanel, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    add_style_panel_style(hiddenPanel);

    lv_obj_set_style_border_width(hiddenPanel, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_left(hiddenPanel, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(hiddenPanel, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_top(hiddenPanel, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_bottom(hiddenPanel, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    hiddenPanel->user_data = reinterpret_cast<void *>(static_cast<uintptr_t>(entry.requestId));
    const char *statusLabel = entry.sent ? chatDeliveryStatusLabel(entry.status) : nullptr;
    const std::string displayText = formatChatBubbleText(entry.text, statusLabel ? _(statusLabel) : nullptr);

    const uint32_t conversationId =
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(container->user_data));
    lv_obj_t *senderLabel = nullptr;
    if (ChatSenderPresentation::isIncomingGroupMessage(conversationId, c_max_channels, entry.sent, entry.node)) {
        const char *sender = ChatSenderPresentation::preferredName(nodeDisplayName(entry.node), nodeShortName(entry.node));
        if (sender) {
            senderLabel = lv_label_create(hiddenPanel);
            lv_label_set_text(senderLabel, sender);
            lv_label_set_long_mode(senderLabel, LV_LABEL_LONG_DOT);
            lv_obj_set_width(senderLabel, LV_PCT(100));
            lv_obj_set_height(senderLabel, LV_SIZE_CONTENT);
            lv_obj_set_style_text_font(senderLabel, &ui_font_montserrat_12, LV_PART_MAIN);
            lv_obj_set_style_text_color(senderLabel, Themes::get() == Themes::eLight ? lv_color_black() : (Themes::get() == Themes::eLight ? lv_color_hex(0x003b70) : colorBlueGreen),
                                        LV_PART_MAIN);
            lv_obj_set_align(senderLabel, LV_ALIGN_TOP_LEFT);
        }
    }

    lv_obj_t *textLabel = lv_label_create(hiddenPanel);
    lv_group_add_obj(defaultPanelGroup, textLabel);
    // calculate expected size of text bubble, to make it look nicer
#if LV_VERSION_CHECK(9, 3, 0)
    lv_coord_t width = lv_text_get_width(displayText.c_str(), displayText.size(), &ui_font_montserrat_14, 0);
#else // 9.5.0
    lv_text_attributes_t attributes = {0};
    lv_coord_t width = lv_text_get_width(displayText.c_str(), displayText.size(), &ui_font_montserrat_14, &attributes);
#endif
    lv_obj_set_width(textLabel, entry.sent ? std::max<int32_t>(std::min<int32_t>((int32_t)width + 10, 200) + 10, 135)
                                           : std::max<int32_t>(std::min<int32_t>((int32_t)width, 160) + 10, 45));
    lv_obj_set_height(textLabel, LV_SIZE_CONTENT);
    if (senderLabel)
        lv_obj_align_to(textLabel, senderLabel, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 2);
    else
        lv_obj_set_align(textLabel, entry.sent ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID);
    lv_obj_add_flag(textLabel, lv_obj_flag_t(LV_OBJ_FLAG_EVENT_BUBBLE | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE));
#ifdef ELECROW_ThinkNode_M9
    M9FocusTheme::attach(textLabel);
#endif
    lv_obj_remove_flag(textLabel, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_event_cb(textLabel, scrollChatFocus, LV_EVENT_FOCUSED, &updatingChat);
    lv_label_set_text(textLabel, displayText.c_str());
    // Give the conversation a clear left/right rhythm while keeping the
    // existing theme, sender lookup, and Meshtastic delivery-state borders.
    const bool darkTheme = Themes::get() == Themes::eDark;
    lv_obj_set_style_radius(textLabel, 12, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_pad_left(textLabel, 7, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(textLabel, 7, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_pad_top(textLabel, 4, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_pad_bottom(textLabel, 4, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_set_style_bg_opa(textLabel, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_DEFAULT);
    if (entry.sent) {
        lv_obj_set_style_bg_color(textLabel, darkTheme ? lv_color_hex(0x234634) : lv_color_hex(0xffffff),
                                  LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(textLabel, darkTheme ? lv_color_hex(0xecfff2) : lv_color_hex(0x101820),
                                    LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(textLabel, colorMesh, LV_PART_MAIN | LV_STATE_DEFAULT);
    } else {
        lv_obj_set_style_bg_color(textLabel, darkTheme ? lv_color_hex(0x182920) : lv_color_hex(0xffffff),
                                  LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_text_color(textLabel, darkTheme ? lv_color_hex(0xd9eadf) : lv_color_hex(0x101820),
                                    LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_obj_set_style_border_color(textLabel, darkTheme ? lv_color_hex(0x3c7251) : lv_color_hex(0x003b70),
                                      LV_PART_MAIN | LV_STATE_DEFAULT);
    }

    if (entry.sent) {
        add_style_chat_message_style(textLabel);
        auto *details = new ChatHistory::Entry(entry);
        textLabel->user_data = details;
        lv_obj_add_event_cb(textLabel, ui_event_message_details, LV_EVENT_LONG_PRESSED, details);
        lv_obj_add_event_cb(textLabel, [](lv_event_t *e) {
            delete static_cast<ChatHistory::Entry *>(lv_event_get_user_data(e));
        }, LV_EVENT_DELETE, details);
    } else {
        add_style_new_message_style(textLabel);
        lv_obj_add_event_cb(textLabel, ui_event_chatNodeButton, LV_EVENT_CLICKED,
                            reinterpret_cast<void *>(static_cast<uintptr_t>(entry.node)));
    }

    switch (entry.status) {
    case LogMessage::eHeard:
        lv_obj_set_style_border_color(textLabel, colorYellow,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        break;
    case LogMessage::eAcked:
        lv_obj_set_style_border_color(textLabel, (Themes::get() == Themes::eLight ? lv_color_hex(0x003b70) : colorBlueGreen),
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        break;
    case LogMessage::eFailed:
    case LogMessage::eNoResponse:
        lv_obj_set_style_border_color(textLabel, (Themes::get() == Themes::eLight ? lv_color_hex(0xb00020) : colorRed),
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        break;
    default:
        break;
    }
    return hiddenPanel;
}

void TFTView_320x240::ui_event_message_details(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED)
        return;
    auto *entry = static_cast<ChatHistory::Entry *>(lv_event_get_user_data(e));
    if (!entry || !entry->sent)
        return;
    auto *dialog = new MessageDetailsDialog;
    dialog->entry = *entry;
    dialog->container = lv_obj_get_parent(lv_obj_get_parent(lv_event_get_target_obj(e)));
    dialog->previousFocus = lv_group_get_focused(THIS->defaultPanelGroup);
    dialog->box = lv_msgbox_create(nullptr);
    lv_obj_set_width(dialog->box, lv_pct(90));
    lv_msgbox_add_title(dialog->box, _("Message details"));
    const char *state = _("Pending or unknown");
    switch (entry->status) {
    case LogMessage::eDefault: state = _("Sent to mesh; delivery unconfirmed"); break;
    case LogMessage::eHeard: state = _("Heard by mesh"); break;
    case LogMessage::eAcked:
        state = entry->to == UINT32_MAX ? _("Acknowledged by mesh; channel delivery unconfirmed")
                                        : _("Acknowledged by recipient");
        break;
    case LogMessage::eFailed: state = _("Failed"); break;
    case LogMessage::eNoResponse: state = _("No mesh response"); break;
    default: break;
    }
    dialog->statusLabel = lv_msgbox_add_text(dialog->box, state);
    if (canRetryUnconfirmed(*entry)) {
        dialog->retryButton = lv_msgbox_add_footer_button(dialog->box, _("Retry"));
        lv_group_add_obj(THIS->defaultPanelGroup, dialog->retryButton);
        lv_obj_add_event_cb(dialog->retryButton, ui_event_message_retry, LV_EVENT_CLICKED, dialog);
    }
    lv_obj_t *close = lv_msgbox_add_footer_button(dialog->box, _("Close"));
    dialog->closeButton = close;
#ifdef ELECROW_ThinkNode_M9
    if (Themes::get() == Themes::eLight) {
        for (auto *part : {dialog->box, lv_msgbox_get_header(dialog->box),
                           lv_msgbox_get_content(dialog->box), lv_msgbox_get_footer(dialog->box)}) {
            add_style_settings_panel_style(part);
        }
        lv_obj_tree_walk(dialog->box, M9FocusTheme::refresh, nullptr);
    }
#endif
    lv_group_add_obj(THIS->defaultPanelGroup, close);
    lv_obj_add_event_cb(close, ui_event_message_close, LV_EVENT_CLICKED, dialog);
    lv_obj_add_event_cb(dialog->box, [](lv_event_t *event) {
        delete static_cast<MessageDetailsDialog *>(lv_event_get_user_data(event));
    }, LV_EVENT_DELETE, dialog);
    lv_group_focus_obj(dialog->retryButton ? dialog->retryButton : close);
}

void TFTView_320x240::ui_event_message_retry(lv_event_t *e)
{
    auto *dialog = static_cast<MessageDetailsDialog *>(lv_event_get_user_data(e));
    if (!dialog || dialog->retryAttempted || !canRetryUnconfirmed(dialog->entry) || !lv_obj_is_valid(dialog->container))
        return;
    dialog->retryAttempted = true;
    lv_obj_add_state(dialog->retryButton, LV_STATE_DISABLED);
    const auto &entry = dialog->entry;
    const uint32_t destination = entry.to == UINT32_MAX ? entry.channel : entry.to;
    auto callback = [](const ResponseHandler::Request &req, ResponseHandler::EventType evt, int32_t result) {
        THIS->onTextMessageCallback(req, evt, result);
    };
    const uint32_t requestId = THIS->requests.addRequest(destination, ResponseHandler::TextMessageRequest,
                                                          reinterpret_cast<void *>(static_cast<uintptr_t>(destination)), callback);
    const uint8_t hopLimit = entry.to == UINT32_MAX ? THIS->db.config.lora.hop_limit
                                                    : THIS->nodeHopLimit(entry.to, THIS->db.config.lora.hop_limit);
    THIS->addMessage(dialog->container, THIS->actTime, requestId, const_cast<char *>(entry.payload.c_str()),
                     LogMessage::eNone, entry.to, entry.channel);
    THIS->controller->sendTextMessage(entry.to, entry.channel, hopLimit, THIS->actTime, requestId,
                                      entry.to != UINT32_MAX && THIS->nodeHasKey(entry.to), entry.payload.c_str());
    lv_obj_t *focus = dialog->previousFocus;
    lv_msgbox_close(dialog->box);
    if (focus && lv_obj_is_valid(focus))
        lv_group_focus_obj(focus);
}

void TFTView_320x240::ui_event_message_close(lv_event_t *e)
{
    auto *dialog = static_cast<MessageDetailsDialog *>(lv_event_get_user_data(e));
    if (!dialog)
        return;
    lv_obj_t *focus = dialog->previousFocus;
    lv_msgbox_close(dialog->box);
    if (focus && lv_obj_is_valid(focus))
        lv_group_focus_obj(focus);
}

void TFTView_320x240::appendChatEntry(lv_obj_t *container, ChatHistory::Entry entry)
{
#ifdef ELECROW_ThinkNode_M9
    // Keep a viewport plus nearby messages in LVGL; retain the complete bounded model.
    auto &history = chatHistories.try_emplace(container, 8, 3).first->second;
#else
    auto &history = chatHistories[container];
#endif
    const size_t previousFirst = history.first();
    const size_t previousSize = history.size();
    const bool visible = messagesRestored && container == activeMsgContainer && activePanel == objects.messages_panel &&
                         lv_scr_act() == objects.main_screen && !screenLocked;
    if (visible)
        lv_obj_update_layout(container);
    const bool ownMessage = entry.sent && entry.status == LogMessage::eNone;
    const bool jump = ownMessage && !history.atLatest();
    const bool follow =
        ownMessage || !history.opened ||
        (history.atLatest() && (visible ? lv_obj_get_scroll_bottom(container) <= 20 : history.scrollY == INT32_MAX));
    entry.sequence = ++nextChatEntrySequence;
    const size_t trimmed = history.append(std::move(entry), follow);
    cachedChatEntryCount += history.size() - previousSize;
    bool currentHistoryTrimmed = trimmed != 0;
    bool activeOldestVisibleTrimmed = false;
    ChatHistoryBudget::trim(chatHistories, cachedChatEntryCount,
                            [&](lv_obj_t *trimmedContainer, ChatHistory &trimmedHistory) {
                                if (trimmedContainer == container)
                                    currentHistoryTrimmed = true;
                                if (trimmedContainer == activeMsgContainer && activePanel == objects.messages_panel &&
                                    lv_scr_act() == objects.main_screen && !screenLocked && trimmedHistory.first() == 0)
                                    activeOldestVisibleTrimmed = true;
                            });
    updateChatPreview(container, history.at(history.size() - 1));
    if (activeOldestVisibleTrimmed && activeMsgContainer != container) {
        auto *focused = lv_group_get_focused(defaultPanelGroup);
        if (focused && isInside(focused, activeMsgContainer))
            lv_group_focus_obj(objects.message_input_area);
        renderChat(activeMsgContainer, false, 0);
    }
    if (!visible || (!follow && (!currentHistoryTrimmed || previousFirst != 0)))
        return;
    if (currentHistoryTrimmed && !follow) {
        auto *focused = lv_group_get_focused(defaultPanelGroup);
        if (focused && isInside(focused, container))
            lv_group_focus_obj(objects.message_input_area);
        renderChat(container, false, previousFirst);
        return;
    }
    if (jump || !lv_obj_get_child_count(container)) {
        renderChat(container, true, previousFirst);
        return;
    }
    updatingChat = true;
    if (history.first() > previousFirst || currentHistoryTrimmed) {
        auto *oldest = lv_obj_get_child(container, 0);
        auto *focused = lv_group_get_focused(defaultPanelGroup);
        if (focused && isInside(focused, oldest))
            lv_group_focus_obj(objects.message_input_area);
        lv_obj_delete(oldest);
    }
    auto *newest = createChatBubble(container, history.at(history.last() - 1));
    lv_obj_update_layout(container);
#if defined(ELECROW_ThinkNode_M9)
    // Bursts of received packets can otherwise restart an animated scroll for
    // every bubble and keep the M9 rendering between message arrivals.
    scrollChatToBottom(container);
#else
    lv_obj_scroll_to_view(newest, LV_ANIM_ON);
#endif
    history.scrollY = INT32_MAX;
    chatRenderSnapshots[container] = {history.at(history.first()).sequence, history.at(history.last() - 1).sequence,
                                      history.first(), history.last()};
    updatingChat = false;
}

void TFTView_320x240::updateChatPreview(lv_obj_t *container, const ChatHistory::Entry &entry)
{
    const uint32_t channelOrNode = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(container->user_data));
    if (activePanel == objects.chats_panel && lv_scr_act() == objects.main_screen && !screenLocked) {
        const auto conversation = chats.find(channelOrNode);
        if (conversation != chats.end()) {
            moveConversationToFront(objects.chats_panel, objects.chats_button, conversation->second);
            refreshChatConversationOrder();
        }
    }

    // History and conversation recency remain current while other workspaces
    // are open, but mutating hidden picker rows needlessly invalidates the M9 UI.
    if (activePanel != objects.chats_panel || lv_scr_act() != objects.main_screen || screenLocked)
        return;
    setChatPreviewLabels(channelOrNode, entry);
}

void TFTView_320x240::refreshChatPreviews(void)
{
    for (const auto &conversation : chats) {
        const uint32_t channelOrNode = conversation.first;
        lv_obj_t *container = nullptr;
        if (channelOrNode < c_max_channels) {
            container = channelGroup[channelOrNode];
        } else {
            const auto messageContainer = messages.find(channelOrNode);
            if (messageContainer != messages.end())
                container = messageContainer->second;
        }
        if (!container)
            continue;

        const auto history = chatHistories.find(container);
        if (history != chatHistories.end() && history->second.size() != 0)
            setChatPreviewLabels(channelOrNode, history->second.at(history->second.size() - 1));
    }
    refreshChatConversationOrder();
}

void TFTView_320x240::refreshChatConversationOrder(void)
{
    std::vector<ChatConversationRecency> rows;
    rows.reserve(chats.size());
    for (const auto &conversation : chats) {
        const uint32_t channelOrNode = conversation.first;
        lv_obj_t *container = nullptr;
        if (channelOrNode < c_max_channels) {
            container = channelGroup[channelOrNode];
        } else {
            const auto messageContainer = messages.find(channelOrNode);
            if (messageContainer != messages.end())
                container = messageContainer->second;
        }

        uint64_t sequence = 0;
        const auto history = container ? chatHistories.find(container) : chatHistories.end();
        if (history != chatHistories.end() && history->second.size() != 0)
            sequence = history->second.at(history->second.size() - 1).sequence;
        rows.push_back({conversation.second, sequence, lv_obj_get_index(conversation.second)});
    }
    orderConversationsByRecency(objects.chats_panel, objects.chats_button, rows);

    // Conversation rows are reordered by recency in the object tree. Keep the
    // keypad group's row slots in that same order so Up/Down focus follows the
    // visible list after a new message promotes a chat.
    std::vector<lv_obj_t *> desiredRows;
    desiredRows.reserve(rows.size());
    for (const auto &row : rows) {
        if (row.row && lv_obj_get_group(row.row) == defaultPanelGroup)
            desiredRows.push_back(row.row);
    }
    std::vector<lv_obj_t *> groupRowSlots;
    const uint32_t groupCount = lv_group_get_obj_count(defaultPanelGroup);
    for (uint32_t i = 0; i < groupCount; ++i) {
        lv_obj_t *obj = lv_group_get_obj_by_index(defaultPanelGroup, i);
        if (std::find(desiredRows.begin(), desiredRows.end(), obj) != desiredRows.end())
            groupRowSlots.push_back(obj);
    }
    if (groupRowSlots.size() == desiredRows.size()) {
        for (size_t slot = 0; slot < desiredRows.size(); ++slot) {
            if (groupRowSlots[slot] == desiredRows[slot])
                continue;
            const auto found = std::find(groupRowSlots.begin() + slot + 1, groupRowSlots.end(), desiredRows[slot]);
            if (found == groupRowSlots.end())
                continue;
            lv_group_swap_obj(groupRowSlots[slot], desiredRows[slot]);
            std::iter_swap(groupRowSlots.begin() + slot, found);
        }
    }
}

void TFTView_320x240::setChatPreviewLabels(uint32_t channelOrNode, const ChatHistory::Entry &entry)
{
    const auto preview = chatPreviewLabels.find(channelOrNode);
    if (preview == chatPreviewLabels.end())
        return;

    const bool groupMessage = channelOrNode < c_max_channels && !entry.sent && entry.node != 0;
    const ChatPreviewFields fields = formatChatPreview(entry.text, groupMessage);
    lv_label_set_text(preview->second, fields.text.c_str());

    const auto time = chatTimeLabels.find(channelOrNode);
    if (time != chatTimeLabels.end()) {
        lv_label_set_text(time->second, fields.time.c_str());
        if (fields.time.empty())
            lv_obj_add_flag(time->second, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_clear_flag(time->second, LV_OBJ_FLAG_HIDDEN);
    }
}

void TFTView_320x240::clearChatUnread(uint32_t channelOrNode)
{
    if (chatUnreadTracker.clear(channelOrNode)) {
        updateUnreadMessages();
    }
    const auto unread = chatUnreadLabels.find(channelOrNode);
    if (unread != chatUnreadLabels.end())
        lv_obj_add_flag(unread->second, LV_OBJ_FLAG_HIDDEN);
    const auto chat = chats.find(channelOrNode);
    if (chat != chats.end())
        lv_obj_set_style_border_color(chat->second, colorMidGray,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
}

void TFTView_320x240::hideChat(lv_obj_t *container)
{
    auto found = chatHistories.find(container);
    if (found == chatHistories.end() || !lv_obj_get_child_count(container))
        return;
    auto &history = found->second;
    history.scrollY =
        history.atLatest() && lv_obj_get_scroll_bottom(container) <= 20 ? INT32_MAX : lv_obj_get_scroll_y(container);
    updatingChat = true;
    auto *focused = lv_group_get_focused(defaultPanelGroup);
    if (focused && isInside(focused, container))
        lv_group_focus_obj(objects.message_input_area);
    // Keep a small number of conversation views alive. Reopening one of these
    // chats can then reuse its LVGL objects instead of rebuilding every bubble.
    // Detach the bubbles from the keyboard group while hidden so D-pad focus
    // never walks through an off-screen conversation.
    for (uint32_t i = 0; i < lv_obj_get_child_count(container); ++i) {
        auto *panel = lv_obj_get_child(container, i);
        if (lv_obj_get_child_count(panel))
            lv_group_remove_obj(lv_obj_get_child(panel, -1));
    }
    cachedChatContainers.erase(std::remove(cachedChatContainers.begin(), cachedChatContainers.end(), container),
                               cachedChatContainers.end());
    cachedChatContainers.push_back(container);
    constexpr size_t maxCachedConversations = 2;
    while (cachedChatContainers.size() > maxCachedConversations) {
        auto *oldest = cachedChatContainers.front();
        cachedChatContainers.erase(cachedChatContainers.begin());
        if (oldest != container) {
            lv_obj_clean(oldest);
            chatRenderSnapshots.erase(oldest);
        }
    }
    updatingChat = false;
}

void TFTView_320x240::renderChat(lv_obj_t *container, bool follow, size_t previousFirst)
{
    auto found = chatHistories.find(container);
    if (found == chatHistories.end())
        return;
#if defined(MESHFLOW_PERF_STATS)
    const uint32_t perfStartUs = micros();
#endif
    auto &history = found->second;
    const bool wasUpdatingChat = updatingChat;
    if (!history.opened) {
        history.latest();
        follow = true;
        history.opened = true;
    }
    const ChatRenderSnapshot snapshot = {
        history.first() < history.last() ? history.at(history.first()).sequence : 0,
        history.first() < history.last() ? history.at(history.last() - 1).sequence : 0,
        history.first(), history.last()};
    const auto cached = chatRenderSnapshots.find(container);
    if (lv_obj_get_child_count(container) && cached != chatRenderSnapshots.end() &&
        cached->second.firstSequence == snapshot.firstSequence && cached->second.lastSequence == snapshot.lastSequence &&
        cached->second.first == snapshot.first && cached->second.last == snapshot.last &&
        lv_obj_get_child_count(container) == history.last() - history.first()) {
        updatingChat = true;
        const auto cachedPosition = std::find(cachedChatContainers.begin(), cachedChatContainers.end(), container);
        if (cachedPosition != cachedChatContainers.end()) {
            for (uint32_t i = 0; i < lv_obj_get_child_count(container); ++i) {
                auto *panel = lv_obj_get_child(container, i);
                if (lv_obj_get_child_count(panel))
                    lv_group_add_obj(defaultPanelGroup, lv_obj_get_child(panel, -1));
            }
            cachedChatContainers.erase(cachedPosition);
        }
        if (follow || history.scrollY == INT32_MAX)
            scrollChatToBottom(container);
        else
            lv_obj_scroll_to_y(container, history.scrollY, LV_ANIM_OFF);
        updatingChat = wasUpdatingChat;
        return;
    }
    const int32_t scroll = lv_obj_get_child_count(container) ? lv_obj_get_scroll_y(container) : history.scrollY;
    updatingChat = true;
    auto *focused = lv_group_get_focused(defaultPanelGroup);
    int32_t focusedIndex = -1;
    if (focused && isInside(focused, container)) {
        const size_t logicalIndex =
            (previousFirst == SIZE_MAX ? history.first() : previousFirst) + lv_obj_get_index(lv_obj_get_parent(focused));
        if (logicalIndex >= history.first() && logicalIndex < history.last())
            focusedIndex = logicalIndex - history.first();
        lv_group_focus_obj(objects.message_input_area);
    }
    lv_obj_clean(container);
    for (size_t index = history.first(); index < history.last(); ++index)
        createChatBubble(container, history.at(index));
    lv_obj_update_layout(container);
    if (lv_obj_get_child_count(container)) {
        if (follow || scroll == INT32_MAX)
            scrollChatToBottom(container);
        else
            lv_obj_scroll_to_y(container, scroll, LV_ANIM_OFF);
    }
    if (focusedIndex >= 0 && lv_obj_get_child_count(container)) {
        auto *panel = lv_obj_get_child(container, std::min<int32_t>(focusedIndex, lv_obj_get_child_count(container) - 1));
        lv_group_focus_obj(lv_obj_get_child(panel, -1));
    }
    if (follow)
        scrollChatToBottom(container);
    history.scrollY =
        history.atLatest() && lv_obj_get_scroll_bottom(container) <= 20 ? INT32_MAX : lv_obj_get_scroll_y(container);
    chatRenderSnapshots[container] = snapshot;
    updatingChat = wasUpdatingChat;
#if defined(MESHFLOW_PERF_STATS)
    MeshFlowPerfStats::recordChatRender((uint32_t)(micros() - perfStartUs));
#endif
}

bool TFTView_320x240::handleChatScrollKey(uint32_t key)
{
    const bool vertical = key == LV_KEY_UP || key == LV_KEY_DOWN;
    const bool horizontal = key == LV_KEY_LEFT || key == LV_KEY_RIGHT;
    if ((!vertical && !horizontal) || activePanel != objects.messages_panel ||
        !activeMsgContainer || screenLocked || lv_scr_act() != objects.main_screen || updatingChat)
        return false;
    if (!inputdriver || !inputdriver->hasKeyboardDevice() ||
        lv_indev_get_group(inputdriver->getKeyboard()) != defaultPanelGroup)
        return false;
    auto *focus = lv_group_get_focused(defaultPanelGroup);
    if (!focus || !(isInside(focus, activeMsgContainer) || focus == objects.message_input_area || focus == messageSendButton))
        return false;
    if (horizontal) {
        // The composer keeps normal cursor movement. In history, Left selects
        // messages and Right switches Up/Down to fixed-distance scrolling.
        if (!isInside(focus, activeMsgContainer))
            return false;
        chatStepScroll = key == LV_KEY_RIGHT;
        if (chatModeIndicator)
            lv_label_set_text_static(chatModeIndicator, chatStepScroll ? "\xF0\x9F\x93\x8F" : "\xE2\x9C\x89");
        if (!chatStepScroll && lv_obj_get_child_count(activeMsgContainer)) {
            // Select the bubble at the viewport center, even after scrolling far
            // away from the previously focused message. Keep the reading position.
            const int32_t center = lv_obj_get_scroll_y(activeMsgContainer) + lv_obj_get_height(activeMsgContainer) / 2;
            lv_obj_t *nearest = nullptr;
            int32_t distance = INT32_MAX;
            for (uint32_t i = 0; i < lv_obj_get_child_count(activeMsgContainer); ++i) {
                auto *row = lv_obj_get_child(activeMsgContainer, i);
                const int32_t top = lv_obj_get_y(row);
                const int32_t bottom = top + lv_obj_get_height(row);
                const int32_t delta = center < top ? top - center : center > bottom ? center - bottom : 0;
                if (delta < distance) {
                    nearest = row;
                    distance = delta;
                }
            }
            if (nearest && lv_obj_get_child_count(nearest)) {
                updatingChat = true;
                lv_group_focus_obj(lv_obj_get_child(nearest, -1));
                updatingChat = false;
            }
        }
        return true;
    }
    if (!isInside(focus, activeMsgContainer)) {
        if (key != LV_KEY_UP || !lv_obj_get_child_count(activeMsgContainer))
            return false;
        updatingChat = true;
        lv_group_focus_obj(lv_obj_get_child(lv_obj_get_child(activeMsgContainer, -1), -1));
        updatingChat = false;
        // First Up enters the history at the latest message in selection mode.
        if (!chatStepScroll)
            return true;
    }
    if (!chatStepScroll) {
        auto *selected = lv_group_get_focused(defaultPanelGroup);
        auto *row = selected ? lv_obj_get_parent(selected) : nullptr;
        if (!row || lv_obj_get_parent(row) != activeMsgContainer)
            return false;
        auto history = chatHistories.find(activeMsgContainer);
        int32_t index = lv_obj_get_index(row);
        const bool older = key == LV_KEY_UP;
        if (history != chatHistories.end() &&
            ((older && index == 0 && history->second.first()) ||
             (!older && index == static_cast<int32_t>(lv_obj_get_child_count(activeMsgContainer)) - 1 &&
              !history->second.atLatest()))) {
            shiftChat(activeMsgContainer, older);
            selected = lv_group_get_focused(defaultPanelGroup);
            row = selected ? lv_obj_get_parent(selected) : nullptr;
            if (!row || lv_obj_get_parent(row) != activeMsgContainer)
                return true;
            index = lv_obj_get_index(row);
        }
        const int32_t next = index + (older ? -1 : 1);
        if (next >= 0 && next < static_cast<int32_t>(lv_obj_get_child_count(activeMsgContainer)))
            lv_group_focus_obj(lv_obj_get_child(lv_obj_get_child(activeMsgContainer, next), -1));
        else if (!older)
            lv_group_focus_obj(objects.message_input_area);
        return true;
    }
    // Read even a bubble taller than the display without jumping focus to its ends.
    lv_obj_scroll_by_bounded(activeMsgContainer, 0, key == LV_KEY_UP ? 48 : -48, LV_ANIM_OFF);
    const auto found = chatHistories.find(activeMsgContainer);
    if (found != chatHistories.end()) {
        auto &history = found->second;
        if (key == LV_KEY_UP && history.first() && lv_obj_get_scroll_top(activeMsgContainer) <= 56)
            shiftChat(activeMsgContainer, true);
        else if (key == LV_KEY_DOWN && !history.atLatest() && lv_obj_get_scroll_bottom(activeMsgContainer) <= 56)
            shiftChat(activeMsgContainer, false);
        // Paging may have removed the previously selected bubble. Keep keyboard
        // focus in history so Left can immediately return to message selection.
        if (!isInside(lv_group_get_focused(defaultPanelGroup), activeMsgContainer) &&
            lv_obj_get_child_count(activeMsgContainer)) {
            updatingChat = true;
            lv_group_focus_obj(lv_obj_get_child(lv_obj_get_child(activeMsgContainer, -1), -1));
            updatingChat = false;
        }
        history.scrollY = history.atLatest() && lv_obj_get_scroll_bottom(activeMsgContainer) <= 20
                              ? INT32_MAX : lv_obj_get_scroll_y(activeMsgContainer);
    }
    return true;
}

void TFTView_320x240::shiftChat(lv_obj_t *container, bool older)
{
    auto found = chatHistories.find(container);
    if (updatingChat || found == chatHistories.end())
        return;
    auto &history = found->second;
    const size_t previousFirst = history.first();
    const size_t anchor = older ? previousFirst : history.last() - 1;
    auto *panel = lv_obj_get_child(container, anchor - previousFirst);
    const int32_t previousY = lv_obj_get_y(panel) - lv_obj_get_scroll_y(container);
    if (!(older ? history.older() : history.newer()))
        return;
    updatingChat = true;
    renderChat(container, false, previousFirst);
    updatingChat = true;
    auto *replacement = lv_obj_get_child(container, anchor - history.first());
    lv_obj_scroll_to_y(container, lv_obj_get_y(replacement) - previousY, LV_ANIM_OFF);
    history.scrollY = lv_obj_get_scroll_y(container);
    updatingChat = false;
}

void TFTView_320x240::ui_event_chat_history(lv_event_t *event)
{
    auto *container = lv_event_get_current_target_obj(event);
    auto *target = lv_event_get_target_obj(event);
    const auto code = lv_event_get_code(event);
    if (code == LV_EVENT_DELETE && target == container) {
        THIS->chatRenderSnapshots.erase(container);
        THIS->cachedChatContainers.erase(
            std::remove(THIS->cachedChatContainers.begin(), THIS->cachedChatContainers.end(), container),
            THIS->cachedChatContainers.end());
        const auto history = THIS->chatHistories.find(container);
        if (history != THIS->chatHistories.end()) {
            THIS->cachedChatEntryCount -= std::min(THIS->cachedChatEntryCount, history->second.size());
            THIS->chatHistories.erase(history);
        }
        if (THIS->activeMsgContainer == container)
            THIS->activeMsgContainer = objects.messages_container;
        return;
    }
    if (THIS->updatingChat || !lv_obj_get_child_count(container))
        return;
    if (code == LV_EVENT_SCROLL_END && target == container) {
        const auto &history = THIS->chatHistories.at(container);
        if (history.first() && lv_obj_get_scroll_top(container) <= 56)
            THIS->shiftChat(container, true);
        else if (!history.atLatest() && lv_obj_get_scroll_bottom(container) <= 56)
            THIS->shiftChat(container, false);
    } else if (code == LV_EVENT_FOCUSED && !THIS->chatStepScroll &&
               lv_obj_get_parent(lv_obj_get_parent(target)) == container) {
        const int32_t index = lv_obj_get_index(lv_obj_get_parent(target));
        if (index == 0 || index == lv_obj_get_child_count(container) - 1) {
            lv_async_call(
                [](void *data) {
                    auto *chat = static_cast<lv_obj_t *>(data);
                    if (!THIS->chatHistories.count(chat) || THIS->activeMsgContainer != chat ||
                        THIS->activePanel != objects.messages_panel)
                        return;
                    auto *focused = lv_group_get_focused(THIS->defaultPanelGroup);
                    if (!focused || !isInside(focused, chat))
                        return;
                    auto *panel = lv_obj_get_parent(focused);
                    const int32_t focusedIndex = lv_obj_get_index(panel);
                    if (focusedIndex == 0 || focusedIndex == lv_obj_get_child_count(chat) - 1)
                        THIS->shiftChat(chat, focusedIndex == 0);
                },
                container);
        }
    }
}

void TFTView_320x240::addNode(uint32_t nodeNum, uint8_t ch, const char *userShort, const char *userLong, uint32_t lastHeard,
                              eRole role, bool hasKey, bool unmessagable)
{
    const uint32_t modelLastHeard =
        lastHeard && curtime && lastHeard > static_cast<uint32_t>(curtime) ? static_cast<uint32_t>(curtime) : lastHeard;
    const NodeId purgeCandidate =
        !nodeStore.find(nodeNum) && nodeStore.size() >= MAX_NUM_NODES_VIEW ? nodePurgeCandidate(nodeNum) : 0;
    if (!nodeStore.find(nodeNum) && nodeStore.size() >= MAX_NUM_NODES_VIEW && !purgeCandidate) {
        nodesChanged = true;
        return;
    }

    meshtastic_User user = meshtastic_User_init_default;
    if (userShort)
        std::strncpy(user.short_name, userShort, sizeof(user.short_name) - 1);
    if (userLong)
        std::strncpy(user.long_name, userLong, sizeof(user.long_name) - 1);
    user.role = static_cast<meshtastic_Config_DeviceConfig_Role>(role);
    if (hasKey)
        user.public_key.size = 32;
    user.has_is_unmessagable = true;
    user.is_unmessagable = unmessagable;
    const NodeMutation mutation = nodeStore.upsertUser(nodeNum, ch, modelLastHeard, user, false);
    if (purgeCandidate) {
        purgeNode(purgeCandidate);
    }
    requestNodeListPresentation(mutation);
}

void TFTView_320x240::setMyInfo(uint32_t nodeNum, meshtastic_MyNodeInfo_device_id_t device_id)
{
    ownNode = nodeNum;
    onlineCountDirty = true;
    sprintf(db.device_str, "%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x", device_id.bytes[0],
            device_id.bytes[1], device_id.bytes[2], device_id.bytes[3], device_id.bytes[4], device_id.bytes[5],
            device_id.bytes[6], device_id.bytes[7], device_id.bytes[8], device_id.bytes[9], device_id.bytes[10],
            device_id.bytes[11], device_id.bytes[12], device_id.bytes[13], device_id.bytes[14], device_id.bytes[15]);
    ILOG_INFO("own node: 0x%02x(%u) device_id: %s", nodeNum, nodeNum, db.device_str);
}

void TFTView_320x240::setDeviceMetaData(int hw_model, const char *version, bool has_bluetooth, bool has_wifi, bool has_eth,
                                        bool can_shutdown)
{
}

void TFTView_320x240::addOrUpdateNode(uint32_t nodeNum, uint8_t channel, uint32_t lastHeard, eRole role, bool hasKey,
                                      bool viaMqtt)
{
    NodeMutation mutation{};
    const uint32_t modelLastHeard =
        lastHeard && curtime && lastHeard > static_cast<uint32_t>(curtime) ? static_cast<uint32_t>(curtime) : lastHeard;
    const NodeId purgeCandidate =
        !nodeStore.find(nodeNum) && nodeStore.size() >= MAX_NUM_NODES_VIEW ? nodePurgeCandidate(nodeNum) : 0;
    if (!nodeStore.find(nodeNum) && nodeStore.size() >= MAX_NUM_NODES_VIEW && !purgeCandidate) {
        nodesChanged = true;
        return;
    }
    mutation = nodeStore.upsertUnknown(nodeNum, channel, modelLastHeard, static_cast<uint8_t>(role), hasKey, viaMqtt);
    if (purgeCandidate) {
        purgeNode(purgeCandidate);
    }
    requestNodeListPresentation(mutation);
}

void TFTView_320x240::addOrUpdateNode(uint32_t nodeNum, uint8_t channel, uint32_t lastHeard, const meshtastic_User &cfg)
{
    NodeMutation mutation{};
    const auto *existing = nodeStore.find(nodeNum);
    const uint32_t incomingLastHeard =
        lastHeard && curtime && lastHeard > static_cast<uint32_t>(curtime) ? static_cast<uint32_t>(curtime) : lastHeard;
    const uint32_t modelLastHeard = existing ? existing->lastHeard : incomingLastHeard;
    const uint8_t modelChannel = existing ? existing->channel : channel;
    const NodeId purgeCandidate =
        !nodeStore.find(nodeNum) && nodeStore.size() >= MAX_NUM_NODES_VIEW ? nodePurgeCandidate(nodeNum) : 0;
    if (!nodeStore.find(nodeNum) && nodeStore.size() >= MAX_NUM_NODES_VIEW && !purgeCandidate) {
        nodesChanged = true;
        return;
    }
    mutation = nodeStore.upsertUser(nodeNum, modelChannel, modelLastHeard, cfg, false);
    if (purgeCandidate) {
        purgeNode(purgeCandidate);
    }
    requestNodeListPresentation(mutation);
}

/**
 * @brief update node userName and image
 *
 * @param nodeNum
 * @param ch
 * @param userShort
 * @param userLong
 * @param lastHeard
 * @param role
 * @param viaMqtt
 */
// void TFTView_320x240::updateNode(uint32_t nodeNum, uint8_t ch, const char *userShort, const char *userLong, uint32_t lastHeard,
//                                  eRole role, bool hasKey, bool viaMqtt)
void TFTView_320x240::updateNode(uint32_t nodeNum, uint8_t ch, const meshtastic_User &cfg)
{
    const auto *existing = nodeStore.find(nodeNum);
    const uint32_t lastHeard = existing ? existing->lastHeard : static_cast<uint32_t>(curtime);
    const uint8_t channel = ch < c_max_channels ? ch : (existing ? existing->channel : 0);
    const NodeId purgeCandidate = !existing && nodeStore.size() >= MAX_NUM_NODES_VIEW ? nodePurgeCandidate(nodeNum) : 0;
    if (!existing && nodeStore.size() >= MAX_NUM_NODES_VIEW && !purgeCandidate) {
        nodesChanged = true;
        return;
    }
    const NodeMutation mutation = nodeStore.upsertUser(nodeNum, channel, lastHeard, cfg, false);
    if (purgeCandidate) {
        purgeNode(purgeCandidate);
    }
    db.user = cfg;

    if (nodeNum == ownNode) {
        char userLabel[30];
        lv_snprintf(userLabel, sizeof(userLabel), _("User name: %s"), cfg.short_name);
        lv_label_set_text(objects.basic_settings_user_label, userLabel);

        char roleName[30], roleLabel[40];
        lv_dropdown_set_selected(objects.settings_device_role_dropdown, role2val(meshtastic_Config_DeviceConfig_Role(cfg.role)));
        lv_dropdown_get_selected_str(objects.settings_device_role_dropdown, roleName, sizeof(roleName));
        lv_snprintf(roleLabel, sizeof(roleLabel), _("Device Role: %s"), roleName);
        lv_label_set_text(objects.basic_settings_role_label, roleLabel);
        strcpy(db.short_name, cfg.short_name);
        strcpy(db.long_name, cfg.long_name);
        db.config.device.role = cfg.role;
    }

    auto chat = chats.find(nodeNum);
    char title[96];
    if (chat != chats.end() && chatTitleFromModel(nodeNum, title, sizeof(title)))
        lv_label_set_text(chat->second->spec_attr->children[0], title);
    requestNodeListPresentation(mutation);
}

void TFTView_320x240::updatePosition(uint32_t nodeNum, int32_t lat, int32_t lon, int32_t alt, uint32_t sats, uint32_t precision)
{
    const NodePosition position{true, lat, lon, alt, sats, precision};
    const NodeMutation mutation = nodeStore.updatePosition(nodeNum, position);
    int32_t shownAltitude = alt > -10000 && alt < 10000 ? alt : 0;
    const bool metric = db.config.display.units == meshtastic_Config_DisplayConfig_DisplayUnits_METRIC;
    const char *units = metric ? "m" : "ft";
    if (!metric)
        shownAltitude = int32_t(float(shownAltitude) * 3.28084);

    if (nodeNum == ownNode) {
        char buf[64];
        const int latTotal = static_cast<int>(round(lat * 1e-7 * 3600));
        const int lonTotal = static_cast<int>(round(lon * 1e-7 * 3600));
        const int latMinutes = abs(latTotal % 3600) / 60;
        const int lonMinutes = abs(lonTotal % 3600) / 60;
        const int latSeconds = abs(latTotal % 60);
        const int lonSeconds = abs(lonTotal % 60);
        if (sats)
            sprintf(buf, "%c%02i° %2i'%02i\"   %u sats\n%c%02i° %2i'%02i\"   %d%s", lat > 0 ? 'N' : 'S', abs(latTotal / 3600),
                    latMinutes, latSeconds, sats, lon > 0 ? 'E' : 'W', abs(lonTotal / 3600), lonMinutes, lonSeconds,
                    shownAltitude, units);
        else
            sprintf(buf, "%c%02i° %2i'%02i\"\n%c%02i° %2i'%02i\"   %d%s", lat > 0 ? 'N' : 'S', abs(latTotal / 3600), latMinutes,
                    latSeconds, lon > 0 ? 'E' : 'W', abs(lonTotal / 3600), lonMinutes, lonSeconds, shownAltitude, units);
        lv_label_set_text(objects.home_location_label, buf);
        if (position.hasCoordinates()) {
            hasPosition = true;
            myLatitude = lat;
            myLongitude = lon;
            if (map)
                map->setGpsPosition(lat * 1e-7, lon * 1e-7);
        }
    } else if (position.hasCoordinates()) {
        addOrUpdateMap(nodeNum, lat, lon);
    }
    requestNodeListPresentation(mutation);
}

/**
 * @brief Update battery level and air utilisation
 *
 * @param nodeNum
 * @param bat_level
 * @param voltage
 * @param chUtil
 * @param airUtil
 */
void TFTView_320x240::updateMetrics(uint32_t nodeNum, const meshtastic_DeviceMetrics &metrics)
{
    const NodeMutation mutation = nodeStore.updateDeviceMetrics(nodeNum, metrics);

    if (nodeNum == ownNode && (metrics.has_battery_level || metrics.has_voltage)) {
        char buf[20] = "";
        if (metrics.has_battery_level && metrics.battery_level <= 100)
            sprintf(buf, "%d%%", metrics.battery_level);

        bool alert = false;
        bool charging = false;
        BatteryLevel level;
        const BatteryLevel::Status batteryStatus =
            level.calcStatus(metrics.has_battery_level ? metrics.battery_level : 0,
                             metrics.has_voltage ? metrics.voltage : 3.8f);
        switch (batteryStatus) {
        case BatteryLevel::Plugged:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_plug_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            break;
        case BatteryLevel::Charging:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_bolt_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            charging = true;
            break;
        case BatteryLevel::Full:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_full_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            break;
        case BatteryLevel::Mid:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_mid_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            break;
        case BatteryLevel::Low:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_low_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            break;
        case BatteryLevel::Empty:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_empty_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            break;
        case BatteryLevel::Warn:
            lv_obj_set_style_bg_image_src(objects.battery_image, &img_battery_empty_warn_image, LV_PART_MAIN | LV_STATE_DEFAULT);
            if (!metrics.has_battery_level || metrics.battery_level > 100)
                buf[0] = '\0';
            alert = true;
        }
        if (!buf[0] && charging)
            lv_snprintf(buf, sizeof(buf), "%s", Themes::get() == Themes::eLight ? _("Charging") : _("Charge"));
        else if (!buf[0] && batteryStatus == BatteryLevel::Plugged)
            lv_snprintf(buf, sizeof(buf), "%s", Themes::get() == Themes::eLight ? _("Charging") : _("Charge"));
        else if (!buf[0])
            lv_snprintf(buf, sizeof(buf), "%s", _("--"));
        Themes::recolorTopLabel(objects.battery_percentage_label, alert);
        lv_obj_set_style_bg_image_recolor_opa(objects.battery_image, 255, LV_PART_MAIN | LV_STATE_DEFAULT);
        lv_label_set_text(objects.battery_percentage_label, buf);
        updateDashboardDeviceStatus();
    }
    requestNodeListPresentation(mutation);
}

void TFTView_320x240::updateEnvironmentMetrics(uint32_t nodeNum, const meshtastic_EnvironmentMetrics &metrics)
{
    requestNodeListPresentation(nodeStore.updateEnvironmentMetrics(nodeNum, metrics));
}

void TFTView_320x240::updateAirQualityMetrics(uint32_t nodeNum, const meshtastic_AirQualityMetrics &metrics)
{
    requestNodeListPresentation(nodeStore.updateAirQualityMetrics(nodeNum, metrics));
}

void TFTView_320x240::updatePowerMetrics(uint32_t nodeNum, const meshtastic_PowerMetrics &metrics)
{
    requestNodeListPresentation(nodeStore.updatePowerMetrics(nodeNum, metrics));
}

/**
 * update signal strength for direct neighbors
 */
void TFTView_320x240::updateSignalStrength(uint32_t nodeNum, int32_t rssi, float snr)
{
    requestNodeListPresentation(nodeStore.updateSignal(nodeNum, rssi, snr));
}

void TFTView_320x240::updateHopsAway(uint32_t nodeNum, uint8_t hopsAway)
{
    requestNodeListPresentation(nodeStore.updateHops(nodeNum, hopsAway));
}

void TFTView_320x240::updateConnectionStatus(const meshtastic_DeviceConnectionStatus &status)
{
    ILOG_DEBUG("connection status: has_wifi:%d has_status:%d", status.has_wifi, status.wifi.has_status);
    db.connectionStatus = status;
    const bool homeVisible = lv_scr_act() == objects.main_screen && activePanel == objects.home_panel && !screenLocked;
    if (!homeVisible)
        return;
    if (launcherOpen) {
        updateDashboardDeviceStatus();
        return;
    }
    if (status.has_wifi) {
        if (db.config.network.wifi_enabled || db.config.network.eth_enabled) {
            if (status.wifi.has_status) {
                char buf[20];
                uint32_t ip = status.wifi.status.ip_address;
                sprintf(buf, "%d.%d.%d.%d", ip & 0xff, (ip & 0xff00) >> 8, (ip & 0xff0000) >> 16, (ip & 0xff000000) >> 24);
                lv_label_set_text(objects.home_wlan_label, buf);
                Themes::recolorButton(objects.home_wlan_button, true);
                Themes::recolorText(objects.home_wlan_label, true);
                if (status.wifi.status.is_connected) {
                    lv_obj_set_style_bg_img_src(objects.home_wlan_button, &img_home_wlan_button_image,
                                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                } else {
                    lv_obj_set_style_bg_img_src(objects.home_wlan_button, &img_home_wlan_off_image,
                                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                }

                if (status.wifi.status.is_mqtt_connected) {
                    Themes::recolorButton(objects.home_mqtt_button, true, 255);
                    Themes::recolorText(objects.home_mqtt_label, true);
                } else {
                    Themes::recolorButton(objects.home_mqtt_button, db.module_config.mqtt.enabled);
                    Themes::recolorText(objects.home_mqtt_label, false);
                }
            } else {
                ILOG_WARN("wifi has_status is false");
            }
        } else {
            Themes::recolorButton(objects.home_wlan_button, false);
            Themes::recolorText(objects.home_wlan_label, false);
            if (status.wifi.status.is_mqtt_connected) {
                Themes::recolorButton(objects.home_mqtt_button, true, 255);
                Themes::recolorText(objects.home_mqtt_label, true);
            } else {
                Themes::recolorButton(objects.home_mqtt_button, db.module_config.mqtt.enabled, 100);
                Themes::recolorText(objects.home_mqtt_label, false);
            }
            lv_obj_set_style_bg_img_src(objects.home_wlan_button, &img_home_wlan_off_image,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
    } else {
        lv_obj_add_flag(objects.home_wlan_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.home_wlan_button, LV_OBJ_FLAG_HIDDEN);
    }

    if (status.has_bluetooth) {
        if (db.config.bluetooth.enabled) {
            if (status.bluetooth.is_connected) {
                char buf[20];
                uint32_t mac = ownNode;
                lv_obj_set_style_text_color(objects.home_bluetooth_label, colorLightGray,
                                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                sprintf(buf, "??:??:%02x:%02x:%02x:%02x", mac & 0xff, (mac & 0xff00) >> 8, (mac & 0xff0000) >> 16,
                        (mac & 0xff000000) >> 24);
                lv_label_set_text(objects.home_bluetooth_label, buf);
                lv_obj_set_style_bg_opa(objects.home_bluetooth_button, 0,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                lv_obj_set_style_bg_img_src(objects.home_bluetooth_button, &img_home_bluetooth_on_button_image,
                                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            } else {
                lv_obj_set_style_text_color(objects.home_bluetooth_label, colorMidGray,
                                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                lv_obj_set_style_bg_img_src(objects.home_bluetooth_button, &img_home_bluetooth_on_button_image,
                                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                lv_obj_set_style_bg_img_recolor_opa(objects.home_bluetooth_button, 255,
                                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            }
        } else {
            lv_obj_set_style_text_color(objects.home_bluetooth_label, colorMidGray,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_img_src(objects.home_bluetooth_button, &img_home_bluetooth_off_button_image,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_img_recolor_opa(objects.home_bluetooth_button, 255,
                                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
    } else {
        lv_obj_add_flag(objects.home_bluetooth_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.home_bluetooth_button, LV_OBJ_FLAG_HIDDEN);
    }
    updateDashboardDeviceStatus();

    if (status.has_ethernet) {
        if (status.ethernet.status.is_connected) {
            char buf[20];
            uint32_t mac = ownNode;
            sprintf(buf, "??:??:%02x:%02x:%02x:%02x", mac & 0xff000000, mac & 0xff0000, mac & 0xff00, mac & 0xff);
            lv_label_set_text(objects.home_ethernet_label, buf);
            lv_obj_set_style_text_color(objects.home_ethernet_label, colorLightGray,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_opa(objects.home_ethernet_button, 0,
                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        } else {
            lv_obj_set_style_bg_img_recolor_opa(objects.home_ethernet_button, 255,
                                                (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_color(objects.home_ethernet_label, colorMidGray,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
    } else {
        lv_obj_add_flag(objects.home_ethernet_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.home_ethernet_button, LV_OBJ_FLAG_HIDDEN);
    }
}

void TFTView_320x240::updateTransferStatus(void)
{
    if (lv_scr_act() != objects.main_screen || activePanel != objects.home_panel || launcherOpen || screenLocked)
        return;
#if defined(HAS_SDCARD)
    // Check ftp server status and transfer progress (polled every 1s)
    UiFtpServer *ftpServer = UiFtpServer::instance();
    if (!ftpServer)
        return;

    bool wifiConnected = ftpServer->isWiFiConnected();
    bool serverRunning = ftpServer->isRunning();

    if (ftpServer->checkStatusChanged()) {
        // Initialize mDNS only once WiFi is actually connected
        static bool mdnsInitialized = false;
        if (wifiConnected && serverRunning && !mdnsInitialized) {
            ftpServer->initMDNS();
            mdnsInitialized = true;
        } else if (!wifiConnected) {
            mdnsInitialized = false;
        }

        if (wifiConnected && serverRunning) {
            lv_label_set_text(objects.home_transfer_label, _("FTP server ready\nftp://" FTP_HOSTNAME ".local"));
        } else if (serverRunning) {
            lv_label_set_text(objects.home_transfer_label, _("Connecting..."));
        } else if (wifiConnected) {
            lv_label_set_text(objects.home_transfer_label, _("FTP not ready"));
        } else {
            lv_label_set_text(objects.home_transfer_label, _("FTP server off"));
        }

        // Update label color based on status
        Themes::recolorText(objects.home_transfer_label, wifiConnected && serverRunning);
    }
    // check for ongoing transfers
    else {
        static bool transferring = false;
        bool previous = transferring;
        transferring = ftpServer->isTransferInProgress();
        if (transferring != previous) {
            if (transferring) {
                lv_label_set_text(objects.home_transfer_label, _("Transfer in progress..."));
            } else {
                lv_label_set_text(objects.home_transfer_label, _("FTP server ready\nftp://" FTP_HOSTNAME ".local"));
            }
        }

        // check for degraded wifi signal
        static bool degraded = false;
        if (wifiConnected && serverRunning) {
            uint32_t rssi = ftpServer->RSSI();
            if (rssi > -70) {
                if (degraded) {
                    lv_label_set_text(objects.home_transfer_label, _("FTP server ready\nftp://" FTP_HOSTNAME ".local"));
                    degraded = false;
                }
            } else {
                if (!degraded) {
                    lv_label_set_text_fmt(objects.home_transfer_label, _("Weak WiFi Signal\nRSSI: %d dBm"), rssi);
                    degraded = true;
                }
            }
        }
    }
#endif
}

// ResponseHandler callbacks

void TFTView_320x240::onTextMessageCallback(const ResponseHandler::Request &req, ResponseHandler::EventType evt, int32_t result)
{
    ILOG_DEBUG("onTextMessageCallback: %d %d", evt, result);
    if (evt == ResponseHandler::found) {
        handleTextMessageResponse((unsigned long)req.cookie, req.packetId, false, result);
    } else if (evt == ResponseHandler::removed) {
        handleTextMessageResponse((unsigned long)req.cookie, req.packetId, true, result);
    } else if (evt == ResponseHandler::timeout) {
        automaticTextRetries.erase(req.packetId);
        controller->setTextMessageStatus(req.packetId, LogMessage::eNoResponse, true);
        updateChatStatus((unsigned long)req.cookie, req.packetId, LogMessage::eNoResponse);
        ILOG_DEBUG("onTextMessageCallback: timeout!");
    }
}

bool TFTView_320x240::retryFailedText(uint32_t channelOrNode, uint32_t requestId)
{
    lv_obj_t *container = nullptr;
    if (channelOrNode < c_max_channels)
        container = channelGroup[static_cast<uint8_t>(channelOrNode)];
    else {
        const auto found = messages.find(channelOrNode);
        if (found != messages.end()) container = found->second;
    }
    const auto history = chatHistories.find(container);
    if (history == chatHistories.end()) return false;
    auto *entry = history->second.findRequest(requestId);
    if (!entry || entry->payload.empty()) return false;
    const auto current = automaticTextRetries.find(requestId);
    const uint8_t retries = current == automaticTextRetries.end() ? 0 : current->second;
    if (retries >= 2) {
        automaticTextRetries.erase(requestId);
        return false;
    }
    const uint32_t to = entry->to;
    const uint8_t channel = entry->channel;
    const std::string text(entry->payload.c_str());
    auto callback = [this](const ResponseHandler::Request &req, ResponseHandler::EventType evt, int32_t result) {
        onTextMessageCallback(req, evt, result);
    };
    const uint32_t nextId = requests.addRequest(channelOrNode, ResponseHandler::TextMessageRequest,
                                                 reinterpret_cast<void *>(static_cast<uintptr_t>(channelOrNode)), callback);
    if (!controller->prepareTextRetry(requestId, nextId)) {
        requests.removeRequest(nextId);
        return false;
    }
    requests.removeRequest(requestId);
    automaticTextRetries.erase(requestId);
    automaticTextRetries[nextId] = retries + 1;
#ifdef ELECROW_ThinkNode_M9
    if (nodeContextOps[1].id == requestId) {
        nodeContextOps[1].id = nextId;
        nodeContextOps[1].started = millis();
    }
#endif
    entry->requestId = nextId;
    entry->status = LogMessage::eNone;
    for (uint32_t i = 0; i < lv_obj_get_child_count(container); ++i) {
        auto *row = lv_obj_get_child(container, i);
        if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(row->user_data)) != requestId) continue;
        row->user_data = reinterpret_cast<void *>(static_cast<uintptr_t>(nextId));
        auto *label = lv_obj_get_child(row, 0);
        if (label && label->user_data) *static_cast<ChatHistory::Entry *>(label->user_data) = *entry;
        break;
    }
    updateChatStatus(channelOrNode, nextId, LogMessage::eNone);
    const uint8_t hops = to == UINT32_MAX ? db.config.lora.hop_limit : nodeHopLimit(to, db.config.lora.hop_limit);
    controller->sendRetriedText(nextId, to, channel, hops, to != UINT32_MAX && nodeHasKey(to), text.c_str());
    return true;
}

void TFTView_320x240::onPositionCallback(const ResponseHandler::Request &req, ResponseHandler::EventType evt, int32_t) {}

void TFTView_320x240::onTracerouteCallback(const ResponseHandler::Request &req, ResponseHandler::EventType evt, int32_t) {}

/**
 * handle response from routing
 */
void TFTView_320x240::handleResponse(uint32_t from, const uint32_t id, const meshtastic_Routing &routing,
                                     const meshtastic_MeshPacket &p)
{
    ResponseHandler::Request req{};
    bool ack = false;
    const bool routingError = routing.which_variant == meshtastic_Routing_error_reason_tag &&
                              routing.error_reason != meshtastic_Routing_Error_NONE;
    if (from == ownNode || routingError) {
        req = requests.findRequest(id);
    } else {
        req = requests.removeRequest(id);
        ack = true;
    }

    if (req.type == ResponseHandler::noRequest) {
        ILOG_WARN("request id 0x%08x not valid (anymore)", id);
    } else {
        ILOG_DEBUG("handleResponse request id 0x%08x", id);
    }
    ILOG_DEBUG("routing tag variant: %d, error: %d", routing.which_variant, routing.error_reason);
    switch (routing.which_variant) {
    case meshtastic_Routing_error_reason_tag: {
        if (routing.error_reason == meshtastic_Routing_Error_NONE) {
            if (req.type == ResponseHandler::TraceRouteRequest) {
                handleTraceRouteResponse(routing);
            } else if (req.type == ResponseHandler::TextMessageRequest) {
                handleTextMessageResponse((unsigned long)req.cookie, id, ack, false);
            } else if (req.type == ResponseHandler::PositionRequest) {
                handlePositionResponse(from, id, p.rx_rssi, p.rx_snr, p.hop_limit == p.hop_start);
            }
        } else if (routing.error_reason == meshtastic_Routing_Error_MAX_RETRANSMIT) {
            req = requests.removeRequest(id);
            if (req.type == ResponseHandler::TraceRouteRequest) {
                handleTraceRouteResponse(routing);
            } else if (req.type == ResponseHandler::TextMessageRequest) {
                handleTextMessageResponse((unsigned long)req.cookie, id, ack, true);
            }
        } else if (routing.error_reason == meshtastic_Routing_Error_NO_RESPONSE) {
            if (req.type == ResponseHandler::PositionRequest) {
                handlePositionResponse(from, id, p.rx_rssi, p.rx_snr, p.hop_limit == p.hop_start);
            }
        } else if (routing.error_reason == meshtastic_Routing_Error_NO_CHANNEL ||
                   routing.error_reason == meshtastic_Routing_Error_PKI_UNKNOWN_PUBKEY) {
            if (req.type == ResponseHandler::TextMessageRequest) {
                // we probably have a wrong key; mark it as bad and don't use in future
                if (nodeHasKey(from)) {
                    ILOG_DEBUG("public key mismatch");
                    requestNodeListPresentation(nodeStore.markBadKey(from));
                    lv_obj_set_style_bg_image_src(objects.top_messages_node_image, &img_lock_slash_image,
                                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                }
                handleTextMessageResponse((unsigned long)req.cookie, id, ack, true);
            }
        } else {
            ILOG_DEBUG("got Routing_Error %d", routing.error_reason);
        }
        break;
    }
    case meshtastic_Routing_route_request_tag: {
        ILOG_ERROR("got meshtastic_Routing_route_request_tag");
        break;
    }
    case meshtastic_Routing_route_reply_tag: {
        ILOG_DEBUG("got meshtastic_Routing_route_reply_tag");
        handleResponse(from, id, routing.route_reply);
        break;
    }
    default:
        ILOG_ERROR("unhandled meshtastic_Routing tag");
        break;
    }
}

/**
 * Signal scanner
 */
void TFTView_320x240::scanSignal(uint32_t scanNo)
{
    if (scans == 1 && spinnerButton) {
        lv_label_set_text(objects.signal_scanner_start_label, _("Start"));
        removeSpinner();
    } else {
        uint32_t requestId;
        uint32_t to = currentNode;
        uint8_t ch = nodeChannel(to);
        requestId = requests.addRequest(to, ResponseHandler::PositionRequest, (void *)to);
        controller->requestPosition(to, ch, requestId);
        objects.signal_scanner_panel->user_data = (void *)requestId;
    }
}

void TFTView_320x240::handlePositionResponse(uint32_t from, uint32_t request_id, int32_t rx_rssi, float rx_snr, bool isNeighbor)
{
    if (request_id == (unsigned long)objects.signal_scanner_panel->user_data) {
        requests.removeRequest(request_id);

        if (from == currentNode && isNeighbor) {
            char buf[20];
            sprintf(buf, "SNR\n%.1f", rx_snr);
            lv_label_set_text(objects.signal_scanner_snr_label, buf);
            sprintf(buf, "RSSI\n%d", rx_rssi);
            lv_label_set_text(objects.signal_scanner_rssi_label, buf);
#if defined(ELECROW_ThinkNode_M9)
            // Position responses are packet-driven; don't keep the M9 drawing
            // an obsolete signal value while a new scan result is available.
            lv_slider_set_value(objects.snr_slider, rx_snr, LV_ANIM_OFF);
            lv_slider_set_value(objects.rssi_slider, rx_rssi, LV_ANIM_OFF);
#else
            lv_slider_set_value(objects.snr_slider, rx_snr, LV_ANIM_ON);
            lv_slider_set_value(objects.rssi_slider, rx_rssi, LV_ANIM_ON);
#endif
            sprintf(buf, "%d%%", signalStrength2Percent(rx_rssi, rx_snr));
            lv_label_set_text(objects.signal_scanner_start_label, buf);
        }
    } else {
        ILOG_DEBUG("handlePositionResponse: drop reply with not matching request 0x%08x", request_id);
    }
}

/**
 * Trace Route: handle  ack or timeout
 */
void TFTView_320x240::handleTraceRouteResponse(const meshtastic_Routing &routing)
{
    ILOG_DEBUG("handleTraceRouteResponse: route has %d hops", routing.route_reply.route_count);
    if (routing.error_reason != meshtastic_Routing_Error_NONE) {
        lv_label_set_text(objects.trace_route_start_label, _("Start"));
        removeSpinner();
    } else {
        // we got a first ACK to our route request
        if (spinnerButton) {
            lv_obj_set_style_outline_color(objects.trace_route_start_button, lv_color_hex(0xDBD251),
                                           (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
    }
}

void TFTView_320x240::handleResponse(uint32_t from, uint32_t id, const meshtastic_RouteDiscovery &route)
{
    ILOG_DEBUG("handleResponse: trace route has %d / %d hops", route.route_count, route.route_back_count);
    lv_obj_add_flag(objects.start_button_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(objects.hop_routes_panel, LV_OBJ_FLAG_HIDDEN);

    if (id && requests.findRequest(id).type == ResponseHandler::TraceRouteRequest) {
        requests.removeRequest(id);
    }

    for (int i = route.route_count; i > 0; i--) {
        addNodeToTraceRoute(route.route[i - 1], objects.route_towards_panel);
    }

    for (int i = 0; i < route.route_back_count; i++) {
        addNodeToTraceRoute(route.route_back[i], objects.route_back_panel);
    }

    // route contains only intermediate nodes, so add our node
    addNodeToTraceRoute(ownNode, objects.trace_route_panel);
}

void TFTView_320x240::addNodeToTraceRoute(uint32_t nodeNum, lv_obj_t *panel)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);

    const NodeRecord *record = nodeRecord(nodeNum);
    lv_obj_t *btn = lv_btn_create(panel);
    // objects.trace_route_to_button = btn;
    lv_obj_set_pos(btn, 0, 0);
    lv_obj_set_size(btn, LV_PCT(100), 38);
    add_style_settings_button_style(btn);
    lv_obj_set_style_align(btn, LV_ALIGN_TOP_MID, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_top(btn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_bottom(btn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_radius(btn, 6, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_width(btn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_shadow_ofs_y(btn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(btn, 1, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(btn, colorMidGray, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    {
        {
            lv_obj_t *img = lv_img_create(btn);
            if (record) {
                setNodeImage(nodeNum, (MeshtasticView::eRole)record->user.role, record->unmessagable, img);
            } else {
                setNodeImage(0, eRole::unknown, false, img);
            }
            lv_obj_set_pos(img, -5, 3);
            lv_obj_set_size(img, 32, 32);
            lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_border_width(img, 3, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_image_recolor_opa(img, 255,
                                               (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_align(img, LV_ALIGN_TOP_LEFT,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_radius(img, 6, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_opa(img, 255, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
        {
            // TraceRouteToButtonLabel
            lv_obj_t *label = lv_label_create(btn);
            lv_obj_set_pos(label, 35, 10);
            lv_obj_set_size(label, LV_PCT(80), LV_SIZE_CONTENT);
            lv_label_set_long_mode(label, LV_LABEL_LONG_SCROLL);
            if (record) {
                if (nodeNum != ownNode) {
                    lv_obj_add_event_cb(btn, ui_event_trace_route_node, LV_EVENT_CLICKED,
                                        traceRouteNodeCallbackUserData(nodeNum));
                    lv_label_set_text(label, nodeShortName(nodeNum) ? nodeShortName(nodeNum) : "");
                    if (strlen(lv_label_get_text(label)) >= 5)
                        lv_obj_set_pos(label, 35, -1);
                } else {
                    lv_label_set_text(label, nodeDisplayName(nodeNum) ? nodeDisplayName(nodeNum) : "");
                }
            } else {
                char buf[20];
                if (nodeNum != UINT32_MAX) {
                    lv_snprintf(buf, 16, "!%08x", nodeNum);
                    lv_label_set_text(label, buf);
                } else
                    lv_label_set_text(label, _("unknown"));
            }
            lv_obj_set_style_align(label, LV_ALIGN_TOP_LEFT,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
    }
}

/**
 * @brief purge oldest node from node list (and all its memory)
 * @param nodeNum node to remove
 */
void TFTView_320x240::purgeNode(uint32_t nodeNum)
{
    ILOG_INFO("removing oldest node 0x%08x", nodeNum);
    auto message = messages.find(nodeNum);
    if (message != messages.end()) {
        lv_obj_delete(message->second);
        messages.erase(message);
    }
    auto chat = chats.find(nodeNum);
    if (chat != chats.end()) {
        lv_obj_delete(chat->second);
        chats.erase(chat);
        updateActiveChats();
    }
    removeFromMap(nodeNum);
    nodeStore.remove(nodeNum);
    onlineCountDirty = true;
    if (currentNode == nodeNum)
        selectNode(0);
}

void TFTView_320x240::messageAlert(const char *alert, bool show)
{
    lv_label_set_text(objects.alert_label, alert);
    if (show)
        lv_obj_clear_flag(objects.alert_panel, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(objects.alert_panel, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief mark the sent message as either heard or acknowledged or failed
 *
 * @param channelOrNode
 * @param id
 * @param ack
 */
void TFTView_320x240::handleTextMessageResponse(uint32_t channelOrNode, const uint32_t id, bool ack, bool err)
{
#ifdef ELECROW_ThinkNode_M9
    if (err && retryFailedText(channelOrNode, id)) return;
#endif
    const bool final = err || ack || channelOrNode < c_max_channels;
    const auto status = err                                       ? LogMessage::eFailed
                        : (ack || channelOrNode < c_max_channels) ? LogMessage::eAcked
                                                                  : LogMessage::eHeard;
    controller->setTextMessageStatus(id, status, final);
    updateChatStatus(channelOrNode, id, status);
    if (final) automaticTextRetries.erase(id);
}

void TFTView_320x240::updateChatStatus(uint32_t channelOrNode, uint32_t id, LogMessage::MsgStatus status)
{
    lv_obj_t *msgContainer;
    if (channelOrNode < c_max_channels) {
        msgContainer = channelGroup[(uint8_t)channelOrNode];
    } else {
        const auto found = messages.find(channelOrNode);
        msgContainer = found == messages.end() ? nullptr : found->second;
    }
    if (!msgContainer) {
        ILOG_WARN("received unexpected response nodeNum/channel 0x%08x for request id 0x%08x", channelOrNode, id);
        return;
    }
    const bool visible = msgContainer == activeMsgContainer && activePanel == objects.messages_panel &&
                         lv_scr_act() == objects.main_screen && !screenLocked;
    if (visible) lv_obj_update_layout(lv_obj_get_screen(msgContainer));
    const bool follow = visible && lv_obj_get_scroll_bottom(msgContainer) <= 20;
    auto history = chatHistories.find(msgContainer);
    const ChatHistory::Entry *updatedEntry = nullptr;
    if (history != chatHistories.end()) {
        history->second.setStatus(id, status);
        for (size_t index = history->second.first(); index < history->second.last(); ++index) {
            if (history->second.at(index).requestId == id) {
                updatedEntry = &history->second.at(index);
                status = updatedEntry->status;
                break;
            }
        }
    }
    // go through all hiddenPanels and search for requestId
    uint16_t i = msgContainer->spec_attr->child_cnt;
    while (i-- > 0) {
        lv_obj_t *panel = msgContainer->spec_attr->children[i];
        uint32_t requestId = (unsigned long)panel->user_data;
        if (id && requestId == id) {
            // now give the textlabel border another color
            lv_obj_t *textLabel = panel->spec_attr->children[0];
            if (auto *details = static_cast<ChatHistory::Entry *>(textLabel->user_data))
                details->status = status;
            if (updatedEntry) {
                const char *statusLabel = chatDeliveryStatusLabel(updatedEntry->status);
                const std::string displayText =
                    formatChatBubbleText(updatedEntry->text, statusLabel ? _(statusLabel) : nullptr);
                lv_label_set_text(textLabel, displayText.c_str());
            }
            lv_obj_set_style_border_color(textLabel,
                                          status == LogMessage::eFailed || status == LogMessage::eNoResponse ? (Themes::get() == Themes::eLight ? lv_color_hex(0xb00020) : colorRed)
                                          : status == LogMessage::eAcked                                     ? colorBlueGreen
                                                                                                             : colorYellow,
                                          (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

            if (follow && history != chatHistories.end() && history->second.atLatest()) {
                scrollChatToBottom(msgContainer);
                history->second.scrollY = INT32_MAX;
            }

            // store message
            break;
        }
    }
}

void TFTView_320x240::textMessageStatus(uint32_t requestId, LogMessage::MsgStatus status)
{
    const auto request = requests.findRequest(requestId, ResponseHandler::TextMessageRequest);
    if (request.type != ResponseHandler::TextMessageRequest)
        return;
    const uint32_t channelOrNode = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(request.cookie));
#ifdef ELECROW_ThinkNode_M9
    if (status == LogMessage::eFailed && retryFailedText(channelOrNode, requestId)) return;
    if (nodeContextOps[1].id == requestId && status == LogMessage::eFailed) {
        nodeContextOps[1].status = "Text message failed";
        nodeContextOps[1].pending = false;
    }
#endif
    if (channelOrNode < c_max_channels && status == LogMessage::eHeard)
        status = LogMessage::eAcked;
    updateChatStatus(channelOrNode, requestId, status);
    if (status == LogMessage::eAcked || status == LogMessage::eFailed || status == LogMessage::eNoResponse)
        automaticTextRetries.erase(requestId);
    if (status == LogMessage::eAcked || status == LogMessage::eFailed || status == LogMessage::eNoResponse)
        requests.removeRequest(requestId);
}

void TFTView_320x240::packetReceived(const meshtastic_MeshPacket &p)
{
#ifdef ELECROW_ThinkNode_M9
    nodeContextPacket(p);
#endif
    MeshtasticView::packetReceived(p);

    // try update time from packet
    if (!VALID_TIME(actTime) && VALID_TIME(p.rx_time))
        updateTime(p.rx_time);

    if (detectorRunning) {
        packetDetected(p);
    }
    if (packetLogEnabled) {
        writePacketLog(p);
    }
    if (p.from != ownNode) {
        updateSignalStrength(p.rx_rssi, p.rx_snr);
    }
    updateStatistics(p);
}

void TFTView_320x240::notifyConnected(const char *info)
{
    if (state == MeshtasticView::eBooting) {
        updateBootMessage(info);
    } else {
        if (state == MeshtasticView::eDisconnected) {
            messageAlert(_("Connected!"), true);
            // force re-sync with node
            THIS->controller->setConfigRequested(true);
        }
        state = MeshtasticView::eRunning;
    }
}

void TFTView_320x240::notifyDisconnected(const char *info)
{
    if (state == MeshtasticView::eBooting) {
        updateBootMessage(info);
    } else {
        if (state == MeshtasticView::eRunning) {
            messageAlert(_("Disconnected!"), true);
        }
        state = MeshtasticView::eDisconnected;
    }
}

void TFTView_320x240::notifyResync(bool show)
{
    if (controller->isStandalone()) {
        if (show)
            notifyReboot(true);
    } else {
        messageAlert(_("Resync ..."), show);
        if (!show) {
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        }
    }
    syncNodeListPresentation(true);
}

void TFTView_320x240::notifyReboot(bool show)
{
    messageAlert(_("Rebooting ..."), show);
    if (controller->isStandalone()) {
        lv_timer_create(timer_event_reboot, 8000, NULL);
    }
}

void TFTView_320x240::notifyShutdown(void)
{
    messageAlert(_("Shutting down ..."), true);
}

void TFTView_320x240::refreshActivePanelAfterWake(void)
{
    if (lv_scr_act() != objects.main_screen)
        return;

    if (activePanel == objects.home_panel) {
        updateNodesStatus();
        updateUnreadMessages();
        updateTime();
        renderHomeSignalStrength();
        updateConnectionStatus(db.connectionStatus);
        updateTransferStatus();
    } else if (activePanel == objects.nodes_panel) {
        // Mesh changes are retained in the model while the panel is asleep.
        updateNodesFiltered(true, true);
    } else if (activePanel == objects.chats_panel) {
        refreshChatPreviews();
    } else if (activePanel == objects.messages_panel && messagesRestored && activeMsgContainer) {
        // Rebuild deferred bubbles while preserving the user's scroll position.
        renderChat(activeMsgContainer, false);
    } else if (activePanel == objects.map_panel && map) {
        updateLocationMap(map->getObjectsOnMap());
        map->forceRedraw(true);
    }
}

void TFTView_320x240::blankScreen(bool enable)
{
    ILOG_DEBUG("%s screen (%s)", enable ? "blank" : "unblank", screenLocked ? "locked" : "timeout");
    if (enable) {
        setInputGroup(groups.mainButtons);
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 1000, 0, false);
    } else {
        if (objects.main_screen)
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        else
            lv_screen_load_anim(objects.boot_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        refreshActivePanelAfterWake();
        if (objects.nodes_panel && activePanel == objects.nodes_panel) {
            reconcileVirtualNodeListInputGroup(true);
        }
    }
}

void TFTView_320x240::manualScreenLock(void)
{
    if (!objects.blank_screen)
        return;
    lv_obj_t *currentScreen = lv_scr_act();
    lv_group_t *currentInputGroup = inputdriver && inputdriver->getKeyboard()
                                       ? lv_indev_get_group(inputdriver->getKeyboard())
                                       : defaultPanelGroup;
    if (!manualLockSession.begin(currentScreen, currentInputGroup))
        return;
    screenLocked = true;
    screenUnlockRequest = false;
    setInputGroup(groups.mainButtons);
    lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
}

void TFTView_320x240::manualScreenUnlock(void)
{
    lv_obj_t *restore = nullptr;
    lv_group_t *restoreGroup = nullptr;
    if (!manualLockSession.end(restore, restoreGroup))
        return;
    screenLocked = false;
    screenUnlockRequest = false;
    if (restore)
        lv_screen_load_anim(restore, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
    setInputGroup(restoreGroup ? restoreGroup : defaultPanelGroup);
    refreshActivePanelAfterWake();
    if (objects.nodes_panel && activePanel == objects.nodes_panel)
        reconcileVirtualNodeListInputGroup(true);
}

#ifdef ELECROW_ThinkNode_M9
void TFTView_320x240::restoreM9InputAfterWake(void)
{
    // A transient dialog may have disappeared while the display was off.
    if (sleepFocusedObject && lv_obj_is_valid(sleepFocusedObject) &&
        lv_obj_get_group(sleepFocusedObject) == sleepInputGroup) {
        setInputGroup(sleepInputGroup);
        lv_group_focus_obj(sleepFocusedObject);
        // LVGL closes an open dropdown on defocus.
        if (sleepInputContext.focusSemantic == input_policy::FocusSemantic::Dropdown &&
            lv_obj_check_type(sleepFocusedObject, &lv_dropdown_class) && !lv_dropdown_is_open(sleepFocusedObject)) {
            sleepInputContext.focusSemantic = input_policy::FocusSemantic::Unknown;
            sleepInputContext.isEditMode = false;
            sleepInputContext.canLeaveEditMode = false;
        }
        input_policy::InputContextState::instance().setSnapshot(sleepInputContext);
    } else if (launcherOpen) {
        setInputGroup(launcherGroup);
        lv_group_focus_obj(launcherFirstTile);
    } else {
        focusActivePanel();
    }
    sleepInputGroup = nullptr;
    sleepFocusedObject = nullptr;
}
#endif

void TFTView_320x240::screenSaving(bool enabled)
{
    if (!enabled && !M9ScreenLockPolicy::shouldAllowAutomaticDisplayWake(manualLockSession.isActive())) {
        ILOG_DEBUG("ignoring automatic display wake while manually locked");
        return;
    }
#ifdef ELECROW_ThinkNode_M9
    I2CKeyboardInputDriver::setM9Backlight(enabled ? 0 : 255);
    // Dismiss this read-only modal before handing keyboard focus to stock sleep/lock UI.
    // Collection continues independently; reopening returns current statistics.
    if (enabled && powerStatisticsView) closeNodeContext(false);
#endif
    if (enabled) {
        ILOG_DEBUG("showing blank screen");
#ifdef ELECROW_ThinkNode_M9
        sleepInputGroup = inputdriver && inputdriver->getKeyboard() ? lv_indev_get_group(inputdriver->getKeyboard()) : nullptr;
        sleepFocusedObject = sleepInputGroup ? lv_group_get_focused(sleepInputGroup) : nullptr;
        sleepInputContext = input_policy::InputContextState::instance().getSnapshot();
#endif
        // switch the keyboard indev to mainButtons now; the SCREEN_LOAD_START handler will
        // add blank_screen_button to the group and focus it once the screen starts loading
        setInputGroup(groups.mainButtons);
        // overlay main screen with blank screen to prevent accidentally pressing buttons
        lv_screen_load_anim(objects.blank_screen, LV_SCR_LOAD_ANIM_FADE_OUT, 0, 0, false);
        screenLocked = true;
        screenUnlockRequest = false;
    } else {
        if (db.uiConfig.screen_lock) {
            ILOG_DEBUG("showing lock screen");
            lv_screen_load_anim(objects.lock_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
        } else if (objects.main_screen) {
            ILOG_DEBUG("showing main screen");
            lv_screen_load_anim(objects.main_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
            screenLocked = false;
            refreshActivePanelAfterWake();
#ifdef ELECROW_ThinkNode_M9
            restoreM9InputAfterWake();
#else
            if (activeSettings != eNone) {
                lv_event_t e = {.code = LV_EVENT_CLICKED};
                ui_event_cancel(&e);
            }
#endif
            if (objects.nodes_panel && activePanel == objects.nodes_panel) {
                reconcileVirtualNodeListInputGroup(true);
            }
        } else {
            ILOG_DEBUG("showing boot screen");
            setInputGroup(defaultPanelGroup);
            lv_screen_load_anim(objects.boot_screen, LV_SCR_LOAD_ANIM_NONE, 0, 0, false);
            screenLocked = false;
        }
    }
}

bool TFTView_320x240::isScreenLocked(void)
{
    return screenLocked && !screenUnlockRequest;
}

void TFTView_320x240::requestScreenLock(bool immediate)
{
    screenLocked = true;
    screenUnlockRequest = false;
#ifdef ELECROW_ThinkNode_M9
    DeviceGUI::noteM9ScreenLock();
    if (immediate) I2CKeyboardInputDriver::setM9Backlight(0);
#endif
    if (immediate)
        displaydriver->requestImmediateScreenSleep();
}

void TFTView_320x240::requestScreenWake()
{
    screenUnlockRequest = true;
#ifdef ELECROW_ThinkNode_M9
    // A key can arrive while a requested lock is still dimming the panel,
    // before screenSaving(true) has switched to the blank screen. In that
    // case there will be no power-saving exit to clear screenLocked for us.
    if (!displaydriver->isPowersaving() && lv_scr_act() != objects.blank_screen) {
        screenLocked = false;
        screenUnlockRequest = false;
        I2CKeyboardInputDriver::setM9Backlight(255);
    }
    DeviceGUI::noteM9ScreenWake();
#endif
}

void TFTView_320x240::updateChannelConfig(const meshtastic_Channel &ch)
{
    static lv_obj_t *btn[c_max_channels] = {objects.channel_button0, objects.channel_button1, objects.channel_button2,
                                            objects.channel_button3, objects.channel_button4, objects.channel_button5,
                                            objects.channel_button6, objects.channel_button7};
    db.channel[ch.index] = ch;

    // Treat channels as full-width, keyboard-first cards. Keep the existing
    // Meshtastic lock/mute indicators and event handlers attached to each row.
    lv_obj_set_height(btn[ch.index], 28);
    lv_obj_set_style_radius(btn[ch.index], 9,
                            (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_left(btn[ch.index], 9,
                              (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(btn[ch.index], 9,
                               (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(btn[ch.index], colorMesh,
                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_FOCUS_KEY);
    lv_obj_set_style_border_width(btn[ch.index], 2,
                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_FOCUS_KEY);

    if (ch.role != meshtastic_Channel_Role_DISABLED) {
        setChannelName(ch);

        lv_obj_set_width(btn[ch.index], lv_pct(92));

        lv_obj_t *lockImage = NULL;
        if (lv_obj_get_child_cnt(btn[ch.index]) == 1)
            lockImage = lv_img_create(btn[ch.index]);
        else
            lockImage = lv_obj_get_child(btn[ch.index], 1);

        uint32_t recolor = 0;

        if (memcmp(ch.settings.psk.bytes, "\001\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000", 16) == 0) {
            lv_image_set_src(lockImage, &img_groups_key_image);
            recolor = 0xF2E459; // yellow
        } else if (memcmp(ch.settings.psk.bytes, "\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000", 16) == 0) {
            lv_image_set_src(lockImage, &img_groups_unlock_image);
            recolor = 0xF72B2B; // reddish
        } else {
            lv_image_set_src(lockImage, &img_groups_lock_image);
            recolor = 0x1EC174; // green
        }
        lv_obj_set_width(lockImage, LV_SIZE_CONTENT);  /// 1
        lv_obj_set_height(lockImage, LV_SIZE_CONTENT); /// 1
        lv_obj_set_align(lockImage, LV_ALIGN_LEFT_MID);
        lv_obj_add_flag(lockImage, LV_OBJ_FLAG_ADV_HITTEST);  /// Flags
        lv_obj_clear_flag(lockImage, LV_OBJ_FLAG_SCROLLABLE); /// Flags
        lv_obj_set_style_img_recolor(lockImage, lv_color_hex(recolor),
                                     (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_obj_set_style_img_recolor_opa(lockImage, 255,
                                         (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

        lv_obj_t *bellImage = NULL;
        if (lv_obj_get_child_cnt(btn[ch.index]) < 3)
            bellImage = lv_img_create(btn[ch.index]);
        else
            bellImage = lv_obj_get_child(btn[ch.index], 2);
        lv_obj_set_width(bellImage, LV_SIZE_CONTENT);  /// 1
        lv_obj_set_height(bellImage, LV_SIZE_CONTENT); /// 1
        lv_obj_set_align(bellImage, LV_ALIGN_RIGHT_MID);
        lv_obj_add_flag(bellImage, LV_OBJ_FLAG_ADV_HITTEST);  /// Flags
        lv_obj_clear_flag(bellImage, LV_OBJ_FLAG_SCROLLABLE); /// Flags
        lv_obj_set_style_img_recolor_opa(bellImage, 255,
                                         (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        updateGroupChannel(ch.index);
    } else {
        // display smaller button with just the channel number
        char buf[10];
        lv_snprintf(buf, sizeof(buf), "%d", ch.index);
        lv_label_set_text(channel[ch.index], buf);
        lv_obj_set_width(btn[ch.index], lv_pct(30));

        if (lv_obj_get_child_cnt(btn[ch.index]) == 2) {
            lv_obj_delete(lv_obj_get_child(btn[ch.index], 1));
        }
    }
    if (ch.index == 0)
        updateDashboardRadio();
}

// redraw bell icons and color
void TFTView_320x240::updateGroupChannel(uint8_t chId)
{
    static lv_obj_t *btn[c_max_channels] = {objects.channel_button0, objects.channel_button1, objects.channel_button2,
                                            objects.channel_button3, objects.channel_button4, objects.channel_button5,
                                            objects.channel_button6, objects.channel_button7};

    lv_obj_t *bellImage = lv_obj_get_child(btn[chId], 2);
    if (db.channel[chId].settings.module_settings.is_muted) {
        lv_obj_set_style_img_recolor(bellImage, lv_color_hex(0xffab0000),
                                     (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        lv_image_set_src(bellImage, &img_groups_bell_slash_image);
    } else {
        Themes::recolorImage(bellImage, true);
        lv_image_set_src(bellImage, &img_groups_bell_image);
    }
}

void TFTView_320x240::updateDeviceConfig(const meshtastic_Config_DeviceConfig &cfg)
{
    db.config.device = cfg;
    db.config.has_device = true;

    char buf1[30], buf2[40];
    lv_dropdown_set_selected(objects.settings_device_role_dropdown, role2val(cfg.role));
    lv_dropdown_get_selected_str(objects.settings_device_role_dropdown, buf1, sizeof(buf1));
    lv_snprintf(buf2, sizeof(buf2), _("Device Role: %s"), buf1);
    lv_label_set_text(objects.basic_settings_role_label, buf2);
    lv_label_set_text_fmt(objects.basic_settings_timezone_label, _("Timezone: %s"), m9TimezoneDisplayName(cfg.tzdef));
}

void TFTView_320x240::updatePositionConfig(const meshtastic_Config_PositionConfig &cfg)
{
    db.config.position = cfg;
    db.config.has_position = true;
    if (cfg.gps_mode != meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT) {
        if (cfg.fixed_position && db.uiConfig.map_data.has_home) {
            updatePosition(ownNode, db.uiConfig.map_data.home.latitude, db.uiConfig.map_data.home.longitude, 0, 0, 0);
        }
        // grey out text to indicate it's a fixed position vs. actual GPS position
        Themes::recolorText(objects.home_location_label, !cfg.fixed_position);
    }
    Themes::recolorButton(objects.home_location_button, cfg.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED);
    refreshGpsSettingsLabel();
    updateDashboardDeviceStatus();
}

void TFTView_320x240::toggleGpsMode(void)
{
    if (screenLocked || !controller)
        return;

    meshtastic_Config_PositionConfig &position = db.config.position;
    position.gps_mode = GpsModeTransition::toggle(
        position.gps_mode, meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT,
        meshtastic_Config_PositionConfig_GpsMode_DISABLED, meshtastic_Config_PositionConfig_GpsMode_ENABLED);
    bool enabled = position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED;
    Themes::recolorButton(objects.home_location_button, enabled);
    Themes::recolorText(objects.home_location_label, enabled);
    refreshGpsSettingsLabel();
#ifdef ELECROW_ThinkNode_M9
    if (meshflow_m9_request_gps(enabled))
        return;
#endif
    controller->sendConfig(meshtastic_Config_PositionConfig{position});
    notifyReboot(true); // TODO: remove when firmware supports enable/disable GPS w/o reboot over protobuf API
}

void TFTView_320x240::refreshGpsSettingsLabel(void)
{
    if (!gpsSettingsLabel)
        return;

    const char *status = db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_NOT_PRESENT
                             ? _("Not present")
                         : db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_ENABLED
                             ? _("On")
                         : db.config.position.gps_mode == meshtastic_Config_PositionConfig_GpsMode_DISABLED
                             ? _("Off")
                             : _("Unknown");
    lv_label_set_text_fmt(gpsSettingsLabel, _("GPS: %s"), status);
}

void TFTView_320x240::ui_event_gps_settings(lv_event_t *e)
{
    auto *view = static_cast<TFTView_320x240 *>(lv_event_get_user_data(e));
    if (view)
        view->toggleGpsMode();
}

void TFTView_320x240::updatePowerConfig(const meshtastic_Config_PowerConfig &cfg)
{
    db.config.power = cfg;
    db.config.has_power = true;
}

void TFTView_320x240::updateNetworkConfig(const meshtastic_Config_NetworkConfig &cfg)
{
    db.config.network = cfg;
    db.config.has_network = true;

    char buf[40];
    lv_snprintf(buf, sizeof(buf), _("WiFi: %s"), cfg.wifi_ssid[0] ? cfg.wifi_ssid : _("<not set>"));
    lv_label_set_text(objects.basic_settings_wifi_label, buf);
#ifdef ELECROW_ThinkNode_M9
    if (wifiPowerSettingsLabel)
        lv_label_set_text_fmt(wifiPowerSettingsLabel, _("WiFi power: %s"), cfg.wifi_enabled ? _("On") : _("Off"));
#endif
}

void TFTView_320x240::updateDisplayConfig(const meshtastic_Config_DisplayConfig &cfg)
{
    db.config.display = cfg;
    db.config.has_display = true;
    if (!controller->isStandalone() && cfg.displaymode != meshtastic_Config_DisplayConfig_DisplayMode_COLOR) {
        meshtastic_Config_DisplayConfig &display = db.config.display;
        display.displaymode = meshtastic_Config_DisplayConfig_DisplayMode_COLOR;
        THIS->controller->sendConfig(meshtastic_Config_DisplayConfig{display}, THIS->ownNode);
    }
}

void TFTView_320x240::updateLoRaConfig(const meshtastic_Config_LoRaConfig &cfg)
{
    db.config.lora = cfg;
    db.config.has_lora = true;

    if (cfg.use_preset) {
        // This must be run before displaying LoRa frequency as channel of 0 ("calculate from hash") leads to an integer underflow
        if (!db.config.lora.channel_num) {
            db.config.lora.channel_num = LoRaPresets::getDefaultSlot(db.config.lora.region, THIS->db.config.lora.modem_preset,
                                                                     THIS->db.channel[0].settings.name);
        }
        char buf1[20], buf2[32];
        lv_dropdown_set_selected(objects.settings_modem_preset_dropdown, preset2val(cfg.modem_preset));
        lv_dropdown_get_selected_str(objects.settings_modem_preset_dropdown, buf1, sizeof(buf1));
        lv_snprintf(buf2, sizeof(buf2), _("Modem Preset: %s"), buf1);
        lv_label_set_text(objects.basic_settings_modem_preset_label, buf2);

        uint32_t numChannels = LoRaPresets::getNumChannels(cfg.region, cfg.modem_preset);
        lv_slider_set_range(objects.frequency_slot_slider, 1, numChannels);
        lv_slider_set_value(objects.frequency_slot_slider, db.config.lora.channel_num, LV_ANIM_OFF);
    } else {
        lv_label_set_text(objects.basic_settings_modem_preset_label, _("Modem Preset: custom"));
    }

    char region[30];
    lv_snprintf(region, sizeof(region), _("Region: %s"), LoRaPresets::loRaRegionToString(cfg.region));
    lv_label_set_text(objects.basic_settings_region_label, region);

    showLoRaFrequency(db.config.lora);

    if (db.config.lora.region != meshtastic_Config_LoRaConfig_RegionCode_UNSET) {
        // update channel names again now that region is known
        for (int i = 0; i < c_max_channels; i++) {
            if (db.channel[i].has_settings && db.channel[i].role != meshtastic_Channel_Role_DISABLED) {
                setChannelName(db.channel[i]);
            }
        }
    } else {
        requestSetup();
    }

    updateDashboardRadio();
}

void TFTView_320x240::showLoRaFrequency(const meshtastic_Config_LoRaConfig &cfg)
{
    char loraFreq[48];
    if (!cfg.region) {
        strcpy(loraFreq, _("region unset"));
    } else if (cfg.use_preset) {
        float frequency = LoRaPresets::getRadioFreq(cfg.region, cfg.modem_preset, cfg.channel_num) + cfg.frequency_offset;
        sprintf(loraFreq, "LoRa %g MHz\n[%s kHz]", frequency, LoRaPresets::getBandwidthString(cfg.modem_preset));
        lv_obj_remove_state(objects.basic_settings_modem_preset_button, LV_STATE_DISABLED);
    } else {
        float frequency = cfg.override_frequency + cfg.frequency_offset;
        sprintf(loraFreq, "LoRa %g MHz\n[%d kHz]", frequency, cfg.bandwidth);
        lv_obj_add_state(objects.basic_settings_modem_preset_button, LV_STATE_DISABLED);
    }

    lv_label_set_text(objects.home_lora_label, loraFreq);
    Themes::recolorButton(objects.home_lora_button, cfg.tx_enabled);
    Themes::recolorText(objects.home_lora_label, cfg.tx_enabled);
    if (!cfg.tx_enabled) {
        lv_obj_clear_flag(objects.top_lora_tx_panel, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(objects.top_lora_tx_panel, LV_OBJ_FLAG_HIDDEN);
    }
}

void TFTView_320x240::setBellText(bool banner, bool sound)
{
    if (banner && sound) {
        lv_label_set_text(objects.home_bell_label, _("Banner & Sound"));
    } else if (banner) {
        lv_label_set_text(objects.home_bell_label, _("Banner only"));
    } else if (sound) {
        lv_label_set_text(objects.home_bell_label, _("Sound only"));
    } else {
        lv_label_set_text(objects.home_bell_label, _("silent"));
    }

    char buf[40];
    lv_snprintf(buf, sizeof(buf), _("Message Alert: %s"),
                db.module_config.external_notification.alert_message_buzzer
                    ? (!sound ? _("silent") : ringtone[db.uiConfig.ring_tone_id].name)
                    : "off");
    lv_label_set_text(objects.basic_settings_alert_label, buf);

    Themes::recolorButton(objects.home_bell_button, banner || sound);
    Themes::recolorText(objects.home_bell_label, banner || sound);
}

/**
 * auto set primary(secondary) channel name (based on region)
 */
void TFTView_320x240::setChannelName(const meshtastic_Channel &ch)
{
    char buf[40];
    if (ch.role == meshtastic_Channel_Role_PRIMARY) {
        sprintf(buf, _("Channel: %s"),
                strlen(ch.settings.name) ? ch.settings.name
                : db.config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET
                    ? ("<unset>")
                    : LoRaPresets::modemPresetToString(db.config.lora.modem_preset));
        lv_label_set_text(objects.basic_settings_channel_label, buf);

        sprintf(buf, "*%s",
                strlen(ch.settings.name) ? ch.settings.name
                : db.config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_UNSET
                    ? ("<unset>")
                    : LoRaPresets::modemPresetToString(db.config.lora.modem_preset));
    } else {
        if (ch.settings.name[0] == '\0' && ch.settings.psk.size == 1 && ch.settings.psk.bytes[0] == 0x01) {
            sprintf(buf, "%s", LoRaPresets::modemPresetToString(db.config.lora.modem_preset));
        } else {
            strcpy(buf, ch.settings.name);
        }
    }

    lv_label_set_text(channel[ch.index], buf);

    // rename chat
    auto it = chats.find(ch.index);
    if (it != chats.end()) {
        char buf2[64];
        sprintf(buf2, "%d: %s", (int)ch.index, buf);
        lv_label_set_text(it->second->spec_attr->children[0], buf2);
    }
}

void TFTView_320x240::backup(uint32_t option)
{
    meshtastic_Config_SecurityConfig_public_key_t &pubkey = db.config.security.public_key;
    meshtastic_Config_SecurityConfig_private_key_t &privkey = db.config.security.private_key;

    std::string fullPath = std::string("/keys/") + db.device_str + ".yml";

    bool written = false;
    if (storage) {
        if (!storage->mkdir("/keys"))
            ILOG_WARN("mkdir /keys failed");

        auto file = storage->open(fullPath.c_str(), OpenMode::Write);
        if (file) {
            std::string content = "config:\n  security:\n      privateKey: base64:" + pskToBase64(privkey.bytes, privkey.size) +
                                  "\n      publicKey: base64:" + pskToBase64(pubkey.bytes, pubkey.size) + "\n";
            written = file->print(content.c_str());
        }
    }

    if (written) {
        ILOG_INFO("backup pub/priv keys done.");
    } else {
        ILOG_ERROR("open file %s for backup failed", fullPath.c_str());
        messageAlert(_("Failed to write keys!"), true);
    }
}

void TFTView_320x240::restore(uint32_t option)
{
    meshtastic_Config_SecurityConfig_public_key_t &pubkey = db.config.security.public_key;
    meshtastic_Config_SecurityConfig_private_key_t &privkey = db.config.security.private_key;

    std::string fullPath = std::string("/keys/") + db.device_str + ".yml";

    // read the file out completely first: sendConfig() goes to the radio and messageAlert() is LVGL
    bool opened = false;
    std::string privateLine;
    std::string publicLine;
    if (auto file = storage ? storage->open(fullPath.c_str(), OpenMode::Read) : nullptr) {
        opened = true;
        char line[320];
        while (file->readLine(line, sizeof(line))) {
            if (strstr(line, "privateKey:") != nullptr) {
                privateLine = line;
            } else if (strstr(line, "publicKey:") != nullptr) {
                publicLine = line;
            }
        }
    }

    if (!opened) {
        ILOG_ERROR("open file %s failed", fullPath.c_str());
        messageAlert(_("Failed to retrieve keys!"), true);
    } else if (!privateLine.empty() && !publicLine.empty()) {
        // trim whitespace and extract base64 values
        auto trim = [](std::string &s) {
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) {
                s.pop_back();
            }
            size_t p = 0;
            while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) {
                p++;
            }
            if (p > 0) {
                s.erase(0, p);
            }
        };

        std::string b64priv = privateLine.substr(privateLine.find_last_of(':') + 1);
        std::string b64pub = publicLine.substr(publicLine.find_last_of(':') + 1);
        trim(b64priv);
        trim(b64pub);

        // decode and send to radio
        if (base64ToPsk(b64priv.c_str(), privkey.bytes, privkey.size) && base64ToPsk(b64pub.c_str(), pubkey.bytes, pubkey.size) &&
            controller->sendConfig(meshtastic_Config_SecurityConfig{db.config.security})) {
            ILOG_INFO("restore pub/priv keys sent to radio");
        } else {
            ILOG_ERROR("decoding keys failed");
            messageAlert(_("Failed to restore keys!"), true);
        }
    } else {
        ILOG_ERROR("file %s contents don't match backup", fullPath.c_str());
        messageAlert(_("Failed to parse keys!"), true);
    }
}

/**
 * @brief write local time stamp into buffer
 *        if date is not current also add day/month
 *        Note: time string ends with linefeed
 *
 * @param buf allocated buffer
 * @param datetime date/time to write
 * @param update update with actual time, otherwise using time from parameter 'time'
 * @return length of time string
 */
uint32_t TFTView_320x240::timestamp(char *buf, uint32_t datetime, bool update)
{
    time_t local = datetime;
    if (update) {
#ifdef ARCH_PORTDUINO
        time(&local);
#else
        if (VALID_TIME(actTime))
            local = actTime;
#endif
    }
    if (VALID_TIME(local)) {
        std::tm date_tm{};
        localtime_r(&local, &date_tm);
        if (!update)
            return strftime(buf, 20, "%y/%m/%d %R\n", &date_tm);
        else
            return strftime(buf, 20, "%R\n", &date_tm);
    } else
        return 0;
}

/**
 * calculate percentage value from rssi and snr
 * Note: ranges are based on the axis values of the signal scanner
 */
int32_t TFTView_320x240::signalStrength2Percent(int32_t rx_rssi, float rx_snr)
{
#if defined(USE_SX127x)
    int p_snr = ((std::max<int32_t>(rx_snr, -19.0f) + 19.0f) / 33.0f) * 100.0f; // range -19..14
    int p_rssi = ((std::max<int32_t>(rx_rssi, -145L) + 145) * 100) / 90;        // range -145..-55
#else
    int p_snr = ((std::max<int32_t>(rx_snr, -18.0f) + 18.0f) / 26.0f) * 100.0f; // range -18..8
    int p_rssi = ((std::max<int32_t>(rx_rssi, -125) + 125) * 100) / 100;        // range -125..-25
#endif
    return std::min<int32_t>((p_snr + p_rssi * 2) / 3, 100);
}

void TFTView_320x240::updateBluetoothConfig(const meshtastic_Config_BluetoothConfig &cfg, uint32_t id)
{
    db.config.bluetooth = cfg;
    db.config.has_bluetooth = true;
    updateDashboardDeviceStatus();

    if (ownNode == 0) {
        ownNode = id;
    }

    if (state <= MeshtasticView::eBootScreenDone && state != MeshtasticView::eWaitingForReboot) {
        enterProgrammingMode();
    }
}

void TFTView_320x240::updateSecurityConfig(const meshtastic_Config_SecurityConfig &cfg)
{
    db.config.security = cfg;
    db.config.has_security = true;

    // display public key in qr code label
    char buf[64];
    lv_snprintf(buf, sizeof(buf), "%s", pskToBase64((uint8_t *)cfg.public_key.bytes, cfg.public_key.size).c_str());
    lv_label_set_text(objects.home_qr_label, buf);
}

void TFTView_320x240::updateSessionKeyConfig(const meshtastic_Config_SessionkeyConfig &cfg)
{
    // TODO
}

/// ---- module updates ----

void TFTView_320x240::updateMQTTModule(const meshtastic_ModuleConfig_MQTTConfig &cfg)
{
    db.module_config.mqtt = cfg;
    db.module_config.has_mqtt = true;

    char buf[32];
    lv_snprintf(buf, sizeof(buf), "%s", db.module_config.mqtt.root);
    lv_label_set_text(objects.home_mqtt_label, buf);

    if (!db.module_config.mqtt.enabled) {
        Themes::recolorButton(objects.home_mqtt_button, false);
        Themes::recolorText(objects.home_mqtt_label, false);
    }
}

void TFTView_320x240::updateExtNotificationModule(const meshtastic_ModuleConfig_ExternalNotificationConfig &cfg)
{
    db.module_config.external_notification = cfg;
    db.module_config.has_external_notification = true;

    char buf[32];
    lv_snprintf(buf, sizeof(buf), _("Message Alert: %s"),
                db.module_config.external_notification.alert_message_buzzer && db.module_config.external_notification.enabled
                    ? _("on")
                    : _("off"));
    lv_label_set_text(objects.basic_settings_alert_label, buf);
}

void TFTView_320x240::updateRingtone(const char rtttl[231])
{
    // retrieving ringtone index for dropdown
    uint16_t rtIndex = 0;
    for (int i = 0; i < numRingtones; i++) {
        if (strncmp(ringtone[i].rtttl, rtttl, 16) == 0) {
            rtIndex = i;
            break;
        }
    }
    if (rtIndex != 0)
        db.uiConfig.ring_tone_id = rtIndex;
    if (db.uiConfig.ring_tone_id == 0)
        db.uiConfig.ring_tone_id = 1;

    // update home panel bell text
    setBellText(db.uiConfig.banner_enabled, db.uiConfig.alert_enabled);
}

void TFTView_320x240::updateTime(uint32_t timeVal)
{
    time_t localtime;
    time(&localtime);

    if (VALID_TIME(localtime)) {
        if (actTime != localtime) {
            ILOG_DEBUG("update (local)time: %d -> %d", actTime, localtime);
            actTime = localtime;
        }
    } else {
        if (timeVal > actTime) {
            ILOG_DEBUG("update (act)time: %d -> %d", actTime, timeVal);
            actTime = timeVal;
        }
    }
}

/**
 * @brief Create a new container for a node or group channel if it does not exist
 *
 * @param from
 * @param to: UINT32_MAX for broadcast, ownNode (= us) otherwise
 * @param channel
 */
lv_obj_t *TFTView_320x240::newMessageContainer(uint32_t from, uint32_t to, uint8_t ch)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);
    if (to == UINT32_MAX || from == 0) {
        if (channelGroup[ch] != nullptr)
            return channelGroup[ch];
    } else {
        auto it = messages.find(from);
        if (it != messages.end() && it->second)
            return it->second;
    }

    // create container for new messages
    lv_obj_t *container = lv_obj_create(objects.messages_panel);
    lv_obj_remove_style_all(container);
    lv_obj_set_width(container, lv_pct(100));
#ifdef ELECROW_ThinkNode_M9
    lv_obj_set_height(container, lv_pct(78));
#else
    lv_obj_set_height(container, lv_pct(88));
#endif
    lv_obj_set_x(container, 0);
    lv_obj_set_y(container, 0);
    lv_obj_set_align(container, LV_ALIGN_TOP_MID);
    lv_obj_set_flex_flow(container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(container, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_add_flag(container, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_clear_flag(container, lv_obj_flag_t(LV_OBJ_FLAG_PRESS_LOCK | LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_GESTURE_BUBBLE |
                                               LV_OBJ_FLAG_SNAPPABLE | LV_OBJ_FLAG_SCROLL_ELASTIC)); /// Flags
    lv_obj_set_scrollbar_mode(container, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_set_scroll_dir(container, LV_DIR_VER);
    lv_obj_add_event_cb(container, ui_event_chat_history, LV_EVENT_DELETE, nullptr);
    lv_obj_add_event_cb(container, ui_event_chat_history, LV_EVENT_SCROLL_END, nullptr);
    lv_obj_add_event_cb(container, ui_event_chat_history, LV_EVENT_FOCUSED, nullptr);
    keepScrollEventsLocal(container, containerScrollEvent);
    lv_obj_set_style_pad_left(container, 6, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(container, 6, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_top(container, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
#ifdef ELECROW_ThinkNode_M9
    lv_obj_set_style_pad_bottom(container, 8, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
#else
    lv_obj_set_style_pad_bottom(container, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
#endif
    lv_obj_set_style_pad_row(container, 6, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_column(container, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);

    // store new message container
    if (to == UINT32_MAX || from == 0) {
        channelGroup[ch] = container;
        container->user_data = reinterpret_cast<void *>(static_cast<uintptr_t>(ch));
    } else {
        messages[from] = container;
        container->user_data = reinterpret_cast<void *>(static_cast<uintptr_t>(from));
    }

    // optionally add chat to chatPanel to access the container
    addChat(from, to, ch);

    return container;
}

/**
 * @brief insert a mew message that arrived into a <channel group> or <from node> container
 *
 * @param from source node
 * @param to destination node
 * @param ch channel
 * @param size length of msg
 * @param msg text message
 * @param time in/out: message time (maybe overwritten when 0)
 * @param restore if restoring then skip banners and highlight
 */
void TFTView_320x240::newMessage(uint32_t from, uint32_t to, uint8_t ch, const char *msg, uint32_t &msgTime, bool restore)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);

    ILOG_DEBUG("newMessage: from:0x%08x, to:0x%08x, ch:%d, time:%d", from, to, ch, msgTime);
    int pos = 0;
    char buf[284]; // 237 + 4 + 40 + 2 + 1
    lv_obj_t *container = nullptr;
    if (to == UINT32_MAX) { // message for group, prepend short name to msg
        const char *userShort = nodeShortName(from);
        if (!userShort) {
            pos += sprintf(buf, "%04x ", from & 0xffff);
        } else {
            while (pos < 4 && userShort[pos] != 0) {
                buf[pos] = userShort[pos];
                pos++;
            }
        }
        buf[pos++] = ' ';
        container = channelGroup[ch];
    } else { // message for us
        container = messages[from];
    }

    // if it's the first message we need a container
    if (!container) {
        container = newMessageContainer(from, to, ch);
    }

    pos += timestamp(&buf[pos], msgTime, !restore);
    sprintf(&buf[pos], "%s", msg);

    // place message into container
    newMessage(from, container, ch, buf);

    if (!restore) {
        // display msg popup if not already viewing the messages
        const bool viewingChat = container == activeMsgContainer && activePanel == objects.messages_panel;
#ifdef ELECROW_ThinkNode_M9
        const bool unseen = !viewingChat || screenLocked;
#else
        const bool unseen = !viewingChat;
#endif
        if (unseen) {
            chatUnreadTracker.record((to == UINT32_MAX || from == 0) ? ch : from);
            updateUnreadMessages();
            if (activePanel != objects.messages_panel && db.uiConfig.banner_enabled &&
                !db.channel[ch].settings.module_settings.is_muted) {
                showMessagePopup(from, to, ch, nodeDisplayName(from) ? nodeDisplayName(from) : "");
            }
            if (!viewingChat) lv_obj_add_flag(container, LV_OBJ_FLAG_HIDDEN);
        }
        if (unseen) {
            highlightChat(from, to, ch);
            if (container != activeMsgContainer && activePanel != objects.messages_panel) {
                lv_obj_add_flag(activeMsgContainer, LV_OBJ_FLAG_HIDDEN);
                activeMsgContainer = container;
                activeMsgContainer->user_data = (to == UINT32_MAX) ? (void *)(uint32_t)ch : (void *)from;
            }
        }
    } else {
        if (container != activeMsgContainer)
            lv_obj_add_flag(container, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Display message bubble in related message container
 *
 * @param nodeNum
 * @param container
 * @param ch
 * @param msg
 */
void TFTView_320x240::newMessage(uint32_t nodeNum, lv_obj_t *container, uint8_t ch, const char *msg)
{
    ChatHistory::Entry entry;
    entry.text = msg;
    entry.node = nodeNum;
    appendChatEntry(container, std::move(entry));
}

/**
 * restore messages from persistent log
 */
void TFTView_320x240::restoreMessage(const LogMessage &msg)
{
    //((uint8_t *)msg.bytes)[msg._size] = 0;
    // ILOG_DEBUG("restoring msg from:0x%08x, to:0x%08x, ch:%d, time:%d, status:%d, trash:%d, size:%d, '%s'", msg.from, msg.to,
    //           msg.ch, msg.time, (int)msg.status, msg.trashFlag, msg._size, msg.bytes);

    if (msg.from == ownNode) {
        lv_obj_t *container = nullptr;
        if (msg.to == UINT32_MAX) {
            if (msg.trashFlag && chats.find(msg.ch) != chats.end()) {
                ILOG_DEBUG("trashFlag set for channel %d", msg.ch);
                eraseChat(msg.ch);
                return;
            } else {
                container = newMessageContainer(msg.from, msg.to, msg.ch);
            }
        } else {
            if (nodeStore.find(msg.to)) {
                if (msg.trashFlag && chats.find(msg.to) != chats.end()) {
                    ILOG_DEBUG("trashFlag set for node %08x", msg.to);
                    eraseChat(msg.to);
                    return;
                } else {
                    container = newMessageContainer(msg.to, msg.from, msg.ch);
                }
            } else {
                ILOG_DEBUG("to node 0x%08x not in db", msg.to);
                addOrUpdateNode(msg.to, msg.ch, 0, eRole::unknown, false, false);
            }
        }
        if (container) {
            if (container != activeMsgContainer)
                lv_obj_add_flag(container, LV_OBJ_FLAG_HIDDEN);
            addMessage(container, msg.time, 0, (char *)msg.bytes, msg.status, msg.to, msg.ch);
        }
    } else if (nodeStore.find(msg.from)) {
        if (msg.trashFlag && chats.find(msg.from) != chats.end()) {
            ILOG_DEBUG("trashFlag set for node %08x", msg.from);
            eraseChat(msg.from);
            return;
        } else {
            uint32_t time = msg.time ? msg.time : UINT32_MAX; // don't overwrite 0 with actual time
            newMessage(msg.from, msg.to, msg.ch, (const char *)msg.bytes, time);
        }
    } else {
        int pos = 0;
        char buf[284]; // 237 + 4 + 40 + 2 + 1
        if (msg.to != UINT32_MAX) {
            // from node not in db
            ILOG_DEBUG("from node 0x%08x not in db", msg.from);
            addOrUpdateNode(msg.from, msg.ch, 0, eRole::unknown, false, false);
        } else {
            // ILOG_DEBUG("from node 0x%08x not in db and no need to insert", msg.from);
            pos += sprintf(buf, "%04x ", msg.from & 0xffff);
        }
        uint32_t len = timestamp(buf + pos, msg.time, false);
        memcpy(buf + pos + len, msg.bytes, msg.length());
        buf[pos + len + msg.length()] = 0;

        lv_obj_t *container = newMessageContainer(msg.from, msg.to, msg.ch);
        lv_obj_add_flag(container, LV_OBJ_FLAG_HIDDEN);
        newMessage(msg.from, container, msg.ch, buf);
    }
}

/**
 * @brief Add a new chat to the chat panel to access the message container
 *
 * @param from
 * @param to
 * @param ch
 */
void TFTView_320x240::addChat(uint32_t from, uint32_t to, uint8_t ch)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);

    uint32_t index = ((to == UINT32_MAX || from == 0) ? ch : from);
    auto it = chats.find(index);
    if (it != chats.end())
        return;

    NodeMutation mutation = index >= c_max_channels ? nodeStore.setActiveChat(index, true) : NodeMutation{};
    requestNodeListPresentation(mutation);

    lv_obj_t *chatDelBtn = nullptr;
    lv_obj_t *parent_obj = objects.chats_panel;

    // ChatsButton
    lv_obj_t *chatBtn = lv_btn_create(parent_obj);
#ifdef ELECROW_ThinkNode_M9
    M9FocusTheme::attach(chatBtn);
#endif
    lv_obj_set_pos(chatBtn, 0, 0);
    lv_obj_set_size(chatBtn, LV_PCT(100), buttonSize + 8);
    lv_obj_add_flag(chatBtn, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_remove_flag(chatBtn, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_event_cb(chatBtn, scrollFocusImmediately, LV_EVENT_FOCUSED, nullptr);
    lv_obj_clear_flag(chatBtn, LV_OBJ_FLAG_SCROLLABLE);
    add_style_home_button_style(chatBtn);
    lv_obj_set_style_align(chatBtn, LV_ALIGN_TOP_MID, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    const bool darkTheme = Themes::get() == Themes::eDark;
    const lv_color_t cardText = darkTheme ? lv_color_hex(0xe7f3ea) : lv_color_hex(0x101820);
    const lv_color_t secondaryText = darkTheme ? lv_color_hex(0x93a99a) : lv_color_hex(0x334155);
    lv_obj_set_style_border_color(chatBtn, darkTheme ? lv_color_hex(0x526b5b) : lv_color_hex(0x003b70),
                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_border_width(chatBtn, 1, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    // The compact conversation list is frequently invalidated as unread counts
    // and previews change. Avoid per-card shadows and use a clear focus border.
    lv_obj_set_style_shadow_width(chatBtn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_radius(chatBtn, 9, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_border_color(chatBtn, colorMesh,
                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_FOCUS_KEY);
    lv_obj_set_style_border_width(chatBtn, 2,
                                  (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_FOCUS_KEY);
    lv_obj_set_style_pad_left(chatBtn, 3, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_right(chatBtn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_top(chatBtn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_bottom(chatBtn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_row(chatBtn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    lv_obj_set_style_pad_column(chatBtn, 0, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    char buf[64];
    if (to == UINT32_MAX || from == 0) {
        sprintf(buf, "%d: %s", (int)ch, lv_label_get_text(channel[ch]));
    } else {
        if (!chatTitleFromModel(from, buf, sizeof(buf))) {
            sprintf(buf, "!%08x", from);
        }
    }

    {
        lv_obj_t *parent_obj = chatBtn;
        {
            // ChatsButtonLabel
            lv_obj_t *obj = lv_label_create(parent_obj);
            objects.chats_button_label = obj;
            lv_obj_set_pos(obj, 6, 3);
            lv_obj_set_size(obj, LV_PCT(78), 19);
            lv_label_set_long_mode(obj, LV_LABEL_LONG_DOT);
            lv_label_set_text(obj, buf);
            lv_obj_set_style_align(obj, LV_ALIGN_TOP_LEFT,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_LEFT,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_color(obj, cardText,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
        }
        {
            lv_obj_t *obj = lv_label_create(parent_obj);
            lv_obj_set_pos(obj, 6, 23);
            lv_obj_set_size(obj, LV_PCT(78), 15);
            lv_label_set_long_mode(obj, LV_LABEL_LONG_DOT);
            lv_label_set_text(obj, _("No messages yet"));
            lv_obj_set_style_text_font(obj, &ui_font_montserrat_12,
                                       (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_color(obj, secondaryText,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            chatPreviewLabels[index] = obj;
        }
        {
            lv_obj_t *obj = lv_label_create(parent_obj);
            lv_obj_set_size(obj, 42, 14);
            lv_obj_set_align(obj, LV_ALIGN_TOP_RIGHT);
            lv_obj_set_pos(obj, -4, 3);
            lv_label_set_text(obj, "");
            lv_obj_set_style_text_font(obj, &ui_font_montserrat_12,
                                       (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_RIGHT,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_color(obj, secondaryText,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            chatTimeLabels[index] = obj;
        }
        {
            lv_obj_t *obj = lv_label_create(parent_obj);
            lv_obj_set_size(obj, 32, 14);
            lv_obj_add_flag(obj, LV_OBJ_FLAG_USER_1);
            lv_obj_set_align(obj, LV_ALIGN_TOP_RIGHT);
            lv_obj_set_pos(obj, -4, 22);
            lv_label_set_text(obj, _("NEW"));
            lv_obj_set_style_text_font(obj, &ui_font_montserrat_12,
                                       (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_text_color(obj, lv_color_hex(0xffffff),
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_color(obj, lv_color_hex(0xc94f58),
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_opa(obj, LV_OPA_COVER,
                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE,
                                    (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_pad_left(obj, 4, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_pad_right(obj, 4, (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            chatUnreadLabels[index] = obj;
        }
        {
            // ChatDelButton
            lv_obj_t *obj = lv_btn_create(parent_obj);
            chatDelBtn = obj;
            lv_obj_set_pos(obj, -3, -1);
            lv_obj_set_size(obj, 40, 23);
            lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_align(obj, LV_ALIGN_RIGHT_MID,
                                   (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_set_style_bg_color(obj, colorDarkRed,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            {
                lv_obj_t *parent_obj = obj;
                {
                    // DelLabel
                    lv_obj_t *chatDelBtn = lv_label_create(parent_obj);
                    lv_obj_set_pos(chatDelBtn, 0, 0);
                    lv_obj_set_size(chatDelBtn, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
                    lv_label_set_text(chatDelBtn, _("DEL"));
                    lv_obj_set_style_align(chatDelBtn, LV_ALIGN_CENTER,
                                           (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                }
            }
        }
    }

    chats[index] = chatBtn;
    chatDeleteButtons[index] = chatDelBtn;
    updateActiveChats();

    lv_obj_add_event_cb(chatBtn, ui_event_ChatButton, LV_EVENT_ALL, (void *)index);
    lv_obj_add_event_cb(chatDelBtn, ui_event_ChatDelButton, LV_EVENT_CLICKED, (void *)index);
}

void TFTView_320x240::highlightChat(uint32_t from, uint32_t to, uint8_t ch)
{
    uint32_t index = ((to == UINT32_MAX || from == 0) ? ch : from);
    auto it = chats.find(index);
    if (it != chats.end()) {
        // mark chat in color
        lv_obj_set_style_border_color(it->second, colorOrange,
                                      (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }
    const auto unread = chatUnreadLabels.find(index);
    const size_t unreadCount = chatUnreadTracker.countFor(index);
    if (unread != chatUnreadLabels.end() && unreadCount > 0) {
        char unreadText[8];
        if (unreadCount > 99)
            strcpy(unreadText, "99+");
        else
            lv_snprintf(unreadText, sizeof(unreadText), "%u", static_cast<unsigned>(unreadCount));
        lv_label_set_text(unread->second, unreadText);
        lv_obj_clear_flag(unread->second, LV_OBJ_FLAG_HIDDEN);
    }
}

void TFTView_320x240::updateActiveChats(void)
{
    char buf[48];
    sprintf(buf, _p("%d active chat(s)", chats.size()), chats.size());
    lv_label_set_text(objects.top_chats_label, buf);
}

/**
 * @brief Display banner showing to be patient while restoring messages
 */
void TFTView_320x240::notifyRestoreMessages(int32_t percentage)
{
    lv_bar_set_value(objects.message_restore_bar, percentage, LV_ANIM_OFF);
}

void TFTView_320x240::notifyMessagesRestored(void)
{
    MeshtasticView::notifyMessagesRestored();
    lv_obj_add_flag(objects.msg_restore_panel, LV_OBJ_FLAG_HIDDEN);
    updateActiveChats();
    updateNodesFiltered(true);
}

/**
 * @brief display new message popup panel
 *
 * @param from sender (NULL for removing popup)
 * @param to individual or group message
 * @param ch received channel
 */
void TFTView_320x240::showMessagePopup(uint32_t from, uint32_t to, uint8_t ch, const char *name)
{
    if (!M9ScreenLockPolicy::shouldPresentIncomingBanner(manualLockSession.isActive()))
        return;
#ifdef ELECROW_ThinkNode_M9
    // Incoming traffic is still recorded, but must not reset inactivity or
    // steal keyboard focus while the display is asleep.
    if (screenLocked || displaydriver->isPowersaving())
        return;
#endif

    if (name) {
        static char buf[64];
        sprintf(buf, _("New message from \n%s"), name);
        buf[38] = '\0'; // cut too long userName
        lv_label_set_text(objects.msg_popup_label, buf);
        if (to == UINT32_MAX)
            objects.msg_popup_button->user_data = (void *)(uint32_t)ch; // store the channel in the button's data
        else
            objects.msg_popup_button->user_data = (void *)from; // store the node in the button's data
        lv_obj_clear_flag(objects.msg_popup_panel, LV_OBJ_FLAG_HIDDEN);

        if (db.module_config.external_notification.alert_message)
            lv_disp_trig_activity(NULL);

        lv_group_focus_obj(objects.msg_popup_button);
    }
}

void TFTView_320x240::hideMessagePopup(void)
{
    lv_obj_add_flag(objects.msg_popup_panel, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Display messages of a group channel
 *
 * @param ch
 */
void TFTView_320x240::showMessages(uint8_t ch)
{
    chatStepScroll = false;
    if (chatModeIndicator) lv_label_set_text_static(chatModeIndicator, "\xE2\x9C\x89");
    if (!messagesRestored) {
        // display message restoration progress banner
        lv_obj_clear_flag(objects.msg_popup_panel, LV_OBJ_FLAG_HIDDEN);
        lv_group_focus_obj(objects.msg_popup_button);
        return;
    }

    hideChat(activeMsgContainer);
    lv_obj_add_flag(activeMsgContainer, LV_OBJ_FLAG_HIDDEN);
    activeMsgContainer = channelGroup[ch];
    if (!activeMsgContainer) {
        activeMsgContainer = newMessageContainer(0, UINT32_MAX, ch);
    }

    activeMsgContainer->user_data = (void *)(uint32_t)ch;
    clearChatUnread(ch);
    auto history = chatHistories.find(activeMsgContainer);
    if (history != chatHistories.end()) {
        history->second.latest();
        history->second.scrollY = INT32_MAX;
    }
    lv_obj_clear_flag(activeMsgContainer, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(objects.top_group_chat_label, lv_label_get_text(channel[ch]));
    ui_set_active(objects.messages_button, objects.messages_panel, objects.top_group_chat_panel);
    renderChat(activeMsgContainer, true);
}

/**
 * @brief Display messages from a node
 *
 * @param nodeNum
 */
void TFTView_320x240::showMessages(uint32_t nodeNum)
{
    chatStepScroll = false;
    if (chatModeIndicator) lv_label_set_text_static(chatModeIndicator, "\xE2\x9C\x89");
    hideChat(activeMsgContainer);
    lv_obj_add_flag(activeMsgContainer, LV_OBJ_FLAG_HIDDEN);
    activeMsgContainer = messages[nodeNum];
    if (!activeMsgContainer) {
        activeMsgContainer = newMessageContainer(nodeNum, 0, 0);
    }
    activeMsgContainer->user_data = (void *)nodeNum;
    clearChatUnread(nodeNum);
    auto history = chatHistories.find(activeMsgContainer);
    if (history != chatHistories.end()) {
        history->second.latest();
        history->second.scrollY = INT32_MAX;
    }
    lv_obj_clear_flag(activeMsgContainer, LV_OBJ_FLAG_HIDDEN);
    if (nodeStore.find(nodeNum)) {
        lv_label_set_text(objects.top_messages_node_label, nodeDisplayName(nodeNum) ? nodeDisplayName(nodeNum) : "");
        ui_set_active(objects.messages_button, objects.messages_panel, objects.top_messages_panel);
        renderChat(activeMsgContainer, true);
        if (nodeHasBadKey(nodeNum)) {
            lv_obj_set_style_bg_image_src(objects.top_messages_node_image, &img_lock_slash_image,
                                          LV_PART_MAIN | LV_STATE_DEFAULT);
        } else if (nodeHasKey(nodeNum)) {
            lv_obj_set_style_bg_image_src(objects.top_messages_node_image, &img_lock_secure_image,
                                          LV_PART_MAIN | LV_STATE_DEFAULT);
        } else {
            lv_obj_set_style_bg_image_src(objects.top_messages_node_image, &img_lock_channel_image,
                                          LV_PART_MAIN | LV_STATE_DEFAULT);
        }
    } else {
        // TODO: log error
    }
}

/**
 * @brief Place keyboard at a suitable space above or below the text input area
 *
 * @param textArea
 */
void TFTView_320x240::showKeyboard(lv_obj_t *textArea)
{
    lv_area_t text_coords, kb_coords;
    lv_obj_get_coords(textArea, &text_coords);
    lv_obj_get_coords(objects.keyboard, &kb_coords);
    uint32_t kb_h = kb_coords.y2 - kb_coords.y1;
    uint32_t v = lv_display_get_vertical_resolution(displaydriver->getDisplay());

    if (textArea == objects.message_input_area) {
        if (kbdSlideState != eKbdHidden)
            return;

        // if keyboard is to be shown in message input area then scroll the panel using animation
        static auto shown_cb = [](_lv_anim_t *) { kbdSlideState = eKbdShown; };

        static lv_anim_t a1;
        int32_t panelY = lv_obj_get_y(objects.messages_panel);
        if (kbdPanelBaseY == INT32_MIN)
            kbdPanelBaseY = panelY;

        kbdSlideState = eKbdSliding;
        lv_anim_init(&a1);
        lv_anim_set_var(&a1, objects.messages_panel);
        lv_anim_set_exec_cb(&a1, kbdSlideAnimCB);
        lv_anim_set_values(&a1, panelY, kbdPanelBaseY - kb_h);
        lv_anim_set_duration(&a1, messageKeyboardSlideMs);
        lv_anim_set_path_cb(&a1, lv_anim_path_linear);
        lv_anim_start(&a1);

        static lv_anim_t a2;
        lv_anim_init(&a2);
        lv_anim_set_var(&a2, objects.keyboard);
        lv_anim_set_exec_cb(&a2, kbdSlideAnimCB);
        lv_anim_set_values(&a2, v, v - kb_h);
        lv_anim_set_duration(&a2, messageKeyboardSlideMs);
        lv_anim_set_path_cb(&a2, lv_anim_path_linear);
        lv_anim_set_deleted_cb(&a2, shown_cb);
        lv_anim_start(&a2);
    } else {
        if (text_coords.y1 > kb_h + 30) {
            // if enough place above put under top panel
            lv_obj_set_pos(objects.keyboard, 0, 28);
        } else if ((text_coords.y1 + 10) > v / 2) {
            // if text area is at lower half then place above text area
            lv_obj_set_pos(objects.keyboard, 0, text_coords.y1 - kb_h - 2);
        } else {
            // place below text area
            lv_obj_set_pos(objects.keyboard, 0, text_coords.y2 + 3);
        }
    }
    lv_keyboard_set_textarea(objects.keyboard, textArea);
    lv_group_focus_obj(objects.keyboard);
    input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Keyboard);
}

void TFTView_320x240::hideKeyboard(lv_obj_t *panel)
{
    input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Unknown);
    lv_area_t kb_coords;
    lv_obj_get_coords(objects.keyboard, &kb_coords);
    uint32_t kb_h = kb_coords.y2 - kb_coords.y1;
    uint32_t v = lv_display_get_vertical_resolution(displaydriver->getDisplay());

    if (panel == objects.messages_panel) {
        if (kbdSlideState != eKbdShown)
            return;

        static auto deleted_cb = [](_lv_anim_t *) {
            lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
            kbdSlideState = eKbdHidden;
        };

        static lv_anim_t a1;

        kbdSlideState = eKbdSliding;
        lv_anim_init(&a1);
        lv_anim_set_var(&a1, panel);
        lv_anim_set_exec_cb(&a1, kbdSlideAnimCB);
        lv_anim_set_values(&a1, lv_obj_get_y(panel), kbdPanelBaseY);
        lv_anim_set_duration(&a1, messageKeyboardSlideMs);
        lv_anim_set_path_cb(&a1, lv_anim_path_linear);
        lv_anim_start(&a1);

        static lv_anim_t a2;
        lv_anim_init(&a2);
        lv_anim_set_var(&a2, objects.keyboard);
        lv_anim_set_exec_cb(&a2, kbdSlideAnimCB);
        lv_anim_set_values(&a2, lv_obj_get_y(objects.keyboard), v);
        lv_anim_set_duration(&a2, messageKeyboardSlideMs);
        lv_anim_set_path_cb(&a2, lv_anim_path_linear);
        lv_anim_set_deleted_cb(&a2, deleted_cb);
        lv_anim_start(&a2);
    }
}

void TFTView_320x240::cleanupAllOverlays(void)
{
#ifdef ELECROW_ThinkNode_M9
    if (nodeContextBox) closeNodeContext(false);
    nodeContextReturn = 0;
#endif
    // Close settings dialog if open by triggering cancel button
    if (activeSettings != eNone) {
        lv_obj_send_event(objects.obj2__cancel_button_w, LV_EVENT_CLICKED, NULL);
        return; // Cancel button handler will manage the rest
    }

    // Close keyboard if visible
    if (objects.keyboard && !lv_obj_has_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN)) {
        hideKeyboard(activePanel);
    }

    // Close QR code if visible
    if (qr) {
        lv_obj_add_flag(objects.home_show_qr_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_delete(qr);
        qr = nullptr;
    }

    // Close message popup if visible
    if (objects.msg_popup_panel && !lv_obj_has_flag(objects.msg_popup_panel, LV_OBJ_FLAG_HIDDEN)) {
        hideMessagePopup();
    }

    // Hide map overlay if visible
    lv_obj_add_flag(objects.map_osd_panel, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Put keyboard and message panel back to their rest position without animating,
 *        e.g. when a menu button switches panels while a slide is still running.
 */
void TFTView_320x240::resetKeyboardSlide(void)
{
    lv_anim_delete(objects.messages_panel, kbdSlideAnimCB);
    lv_anim_delete(objects.keyboard, kbdSlideAnimCB);
    if (kbdPanelBaseY != INT32_MIN)
        lv_obj_set_y(objects.messages_panel, kbdPanelBaseY);
    lv_obj_set_y(objects.keyboard, lv_display_get_vertical_resolution(displaydriver->getDisplay()));
    lv_obj_add_flag(objects.keyboard, LV_OBJ_FLAG_HIDDEN);
    kbdSlideState = eKbdHidden;
}

lv_obj_t *TFTView_320x240::showQrCode(lv_obj_t *parent, const char *data)
{
    // Ensure all dynamically created widgets go to the panel content group
    GroupGuard group_guard(defaultPanelGroup);

    lv_color_t bg_color = colorMesh;
    lv_color_t fg_color = lv_palette_darken(LV_PALETTE_BLUE, 4);
    qr = lv_qrcode_create(parent);
    int32_t size = std::min<int32_t>(lv_obj_get_width(parent), lv_obj_get_height(parent)) - 8;
    lv_qrcode_set_size(qr, size);
    lv_qrcode_set_dark_color(qr, fg_color);
    lv_qrcode_set_light_color(qr, bg_color);
    lv_qrcode_update(qr, data, strlen(data));
    lv_obj_center(qr);
    lv_obj_set_style_border_color(qr, fg_color, 0);
    lv_obj_set_style_border_width(qr, 4, 0);
    return qr;
}

/**
 * Enable underlying panel, buttons and scrollbar after it was disabled
 */
void TFTView_320x240::enablePanel(lv_obj_t *panel)
{
    lv_obj_clear_state(panel, LV_STATE_DISABLED);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    auto enableButtons = [](lv_obj_t *obj, void *) -> lv_obj_tree_walk_res_t {
        if (obj->class_p == &lv_button_class) {
            lv_obj_clear_state(obj, LV_STATE_DISABLED);
        }
        return LV_OBJ_TREE_WALK_NEXT;
    };

    lv_obj_tree_walk(panel, enableButtons, NULL);
}

/**
 * Disable underlying panel with it's children buttons and scrollbar
 */
void TFTView_320x240::disablePanel(lv_obj_t *panel)
{
    lv_obj_add_state(panel, LV_STATE_DISABLED);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    auto disableButtons = [](lv_obj_t *obj, void *) -> lv_obj_tree_walk_res_t {
        if (obj->class_p == &lv_button_class) {
            lv_obj_add_state(obj, LV_STATE_DISABLED);
        }
        return LV_OBJ_TREE_WALK_NEXT;
    };

    lv_obj_tree_walk(panel, disableButtons, NULL);
}

/**
 * Set focus to first button of a panel
 */
void TFTView_320x240::setGroupFocus(lv_obj_t *panel)
{
    if (panel == objects.home_panel) {
        lv_group_focus_obj(objects.home_mail_button);
    } else if (panel == objects.nodes_panel) {
        reconcileVirtualNodeListInputGroup(true);
        if (virtualNodeList) {
            if (currentNode && visibleNodes.contains(currentNode)) {
                virtualNodeList->focus(currentNode);
            } else if (!visibleNodes.ids().empty()) {
                virtualNodeList->focus(visibleNodes.ids().front());
            } else {
                nodeFocusBoundary(true);
            }
        }
    } else if (panel == objects.groups_panel) {
        lv_group_focus_obj(objects.channel_button0);
    } else if (panel == objects.messages_panel) {
        lv_group_focus_obj(objects.message_input_area);
    } else if (panel == objects.chats_panel) {
        // The generated child array is not a stable way to find a dynamic
        // conversation row. Pick the topmost active chat from the model map.
        lv_obj_t *firstChat = nullptr;
        uint32_t firstChatIndex = UINT32_MAX;
        for (const auto &chat : chats) {
            lv_obj_t *row = chat.second;
            if (row && lv_obj_get_parent(row) == panel && !lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN)) {
                const uint32_t index = static_cast<uint32_t>(lv_obj_get_index(row));
                if (!firstChat || index < firstChatIndex) {
                    firstChat = row;
                    firstChatIndex = index;
                }
            }
        }
        if (firstChat) {
            if (lv_obj_get_group(firstChat) != defaultPanelGroup)
                lv_group_add_obj(defaultPanelGroup, firstChat);
            lv_group_focus_obj(firstChat);
        }
    } else if (panel == objects.map_panel) {
        setMapInputState(input_policy::FocusSemantic::Map);
    } else if (panel == objects.settings_about_panel) {
        lv_group_focus_obj(objects.settings_about_panel);
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Scrollable);
    } else if (panel == objects.tools_statistics_panel) {
        lv_group_focus_obj(objects.tools_statistics_panel);
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Scrollable);
    } else if (panel == objects.tools_packet_log_panel) {
        lv_group_focus_obj(objects.tools_packet_log_panel);
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::Scrollable);
    } else if (panel == objects.settings_screen_lock_panel) {
        lv_buttonmatrix_set_selected_button(objects.screen_lock_button_matrix, 0);
        lv_group_focus_obj(objects.screen_lock_button_matrix);
        input_policy::InputContextState::instance().setFocusSemantic(input_policy::FocusSemantic::ButtonMatrix);
    } else if (panel == objects.controller_panel) {
        lv_obj_t *pages = lv_tabview_get_content(objects.controller_tab_view);
        const int32_t activeTab = static_cast<int32_t>(lv_tabview_get_tab_active(objects.controller_tab_view));
        lv_obj_t *page = pages ? lv_obj_get_child(pages, activeTab) : nullptr;
        if (page && firstFocusable(page, defaultPanelGroup)) {
            lv_group_focus_obj(firstFocusable(page, defaultPanelGroup));
        }
    } else if (panel == objects.node_options_panel) {
        lv_obj_t *pages = lv_tabview_get_content(objects.node_options_tab_view);
        lv_obj_t *page = lv_obj_get_child(pages, (int32_t)lv_tabview_get_tab_active(objects.node_options_tab_view));
        if (lv_obj_t *first = firstFocusable(page, defaultPanelGroup))
            lv_group_focus_obj(first);
    } else {
        ILOG_DEBUG("focus: children count: %d", lv_obj_get_child_count(panel));
        for (int i = 0; i < lv_obj_get_child_count(panel); i++) {
            if (panel->spec_attr->children[i]->class_p == &lv_button_class) {
                lv_group_focus_obj(panel->spec_attr->children[i]);
                break;
            }
        }
        for (int i = 0; i < lv_obj_get_child_count(panel); i++) {
            if (panel->spec_attr->children[i]->class_p == &lv_label_class) {
                lv_group_focus_obj(panel->spec_attr->children[i]);
                break;
            }
        }
    }
}

/**
 * input group used by keyboard and/or pointer for dynamic assignment
 */
void TFTView_320x240::setInputGroup(lv_group_t *group)
{
    // defocus old object in current group if it changed
    if (inputdriver->hasKeyboardDevice()) {
        lv_group_t *old_group = lv_indev_get_group(inputdriver->getKeyboard());
        if (old_group == group)
            return;
        if (old_group) {
            lv_obj_t *old_focused = lv_group_get_focused(old_group);
            if (old_focused) {
                lv_obj_remove_state(old_focused, LV_STATE_FOCUSED | LV_STATE_FOCUS_KEY);
                lv_obj_send_event(old_focused, LV_EVENT_DEFOCUSED, NULL);
                lv_obj_invalidate(old_focused);
            }
        }
    }

    // a panel's key handling (e.g. map panning) must not survive in the button menu, also not across screen blanking
    if (group && group == groups.mainButtons) {
        auto &context = input_policy::InputContextState::instance();
        context.setFocusSemantic(input_policy::FocusSemantic::Unknown);
        context.setEditMode(false);
        context.setCanLeaveEditMode(false);
        if (activePanel && activePanel == objects.map_panel && !displaydriver->hasTouch())
            showMapControls(false);
    }

    lv_group_t *inputGroup = nullptr;
    if (group) {
        // the node list navigation group must not collect dynamically created widgets
        if (!virtualNodeList || group != virtualNodeList->navigationGroup())
            lv_group_set_default(group);
        inputGroup = group;
    } else {
        lv_indev_t *indev = lv_indev_get_act();
        if (indev == NULL)
            inputGroup = inputdriver->getInputGroup();
        else
            inputGroup = lv_indev_get_group(indev);
    }

    if (inputGroup && inputdriver->hasKeyboardDevice())
        lv_indev_set_group(inputdriver->getKeyboard(), inputGroup);

    if (inputGroup && inputdriver->hasPointerDevice())
        lv_indev_set_group(inputdriver->getPointer(), inputGroup);

    if (inputGroup && inputdriver->hasEncoderDevice())
        lv_indev_set_group(inputdriver->getEncoder(), inputGroup);
}

void TFTView_320x240::setInputButtonLabel(void)
{
    // update input button label
    std::string current_kbd = inputdriver->getCurrentKeyboardDevice();
    std::string current_ptr = inputdriver->getCurrentPointerDevice();

    char label[40];
    lv_snprintf(label, sizeof(label), _("Input Control: %s/%s"), current_ptr.c_str(), current_kbd.c_str());
    lv_label_set_text(objects.basic_settings_input_label, label);
}

NodeListFilter TFTView_320x240::currentNodeListFilter(void) const
{
    NodeListFilter modelFilter;
    modelFilter.unknown = lv_obj_has_state(objects.nodes_filter_unknown_switch, LV_STATE_CHECKED);
    modelFilter.offline = lv_obj_has_state(objects.nodes_filter_offline_switch, LV_STATE_CHECKED);
    modelFilter.publicKey = lv_obj_has_state(objects.nodes_filter_public_key_switch, LV_STATE_CHECKED);
    modelFilter.channel = static_cast<uint8_t>(lv_dropdown_get_selected(objects.nodes_filter_channel_dropdown));
    modelFilter.hops = static_cast<int>(lv_dropdown_get_selected(objects.nodes_filter_hops_dropdown));
    modelFilter.position = lv_obj_has_state(objects.nodes_filter_position_switch, LV_STATE_CHECKED);
    modelFilter.favoritesOnly = nodesFilterFavoritesSwitch &&
                                lv_obj_has_state(nodesFilterFavoritesSwitch, LV_STATE_CHECKED);
    modelFilter.viaMqtt = lv_obj_has_state(objects.nodes_filter_mqtt_switch, LV_STATE_CHECKED);
    const char *name = lv_textarea_get_text(objects.nodes_filter_name_area);
    if (name) {
        modelFilter.name = name;
    }
    modelFilter.curTime = static_cast<uint32_t>(curtime);
    modelFilter.secsUntilOffline = secs_until_offline;
    modelFilter.hasOwnPosition = hasPosition;
    modelFilter.ownLatitude = myLatitude;
    modelFilter.ownLongitude = myLongitude;
    modelFilter.metricUnits = db.config.display.units == meshtastic_Config_DisplayConfig_DisplayUnits_METRIC;
    return modelFilter;
}

NodeListRenderContext TFTView_320x240::nodeListRenderContext(void) const
{
    NodeListRenderContext context;
    context.ownNode = ownNode;
    context.hasOwnPosition = hasPosition;
    context.ownLatitude = myLatitude;
    context.ownLongitude = myLongitude;
    context.metricUnits = db.config.display.units == meshtastic_Config_DisplayConfig_DisplayUnits_METRIC;
    context.highlightActiveChat = lv_obj_has_state(objects.nodes_hl_active_chat_switch, LV_STATE_CHECKED);
    context.highlightPosition = lv_obj_has_state(objects.nodes_hl_position_switch, LV_STATE_CHECKED);
    context.highlightTelemetry = lv_obj_has_state(objects.nodes_hl_telemetry_switch, LV_STATE_CHECKED);
    context.highlightIaq = lv_obj_has_state(objects.nodes_hliaq_switch, LV_STATE_CHECKED);
    std::snprintf(context.highlightName, sizeof(context.highlightName), "%s", lv_textarea_get_text(objects.nodes_hl_name_area));
    return context;
}

// Chat entry title resolved from the node model, for nodes without a row panel.
bool TFTView_320x240::chatTitleFromModel(uint32_t nodeNum, char *buf, size_t bufSize) const
{
    const auto *record = nodeStore.find(nodeNum);
    if (!record) {
        return false;
    }
    char renderedShort[32];
    if (nodeNum != ownNode && hasPosition && record->position.hasCoordinates()) {
        NodeListRowPresentation::formatShortNameWithDistance(
            renderedShort, sizeof(renderedShort), record->user.short_name, nodeNum, hasPosition, myLatitude, myLongitude,
            record->position.latitude, record->position.longitude,
            db.config.display.units == meshtastic_Config_DisplayConfig_DisplayUnits_METRIC);
    } else {
        NodeListRowPresentation::formatShortDisplayName(renderedShort, sizeof(renderedShort), record->user.short_name, nodeNum);
    }
    snprintf(buf, bufSize, "%s: %s", renderedShort, record->user.long_name);
    // Node-list distance is formatted on a second line. A chat card reserves
    // that line for the last-message preview, so keep its title on one line.
    for (char *p = buf; *p; ++p)
        if (*p == '\n' || *p == '\r') *p = ' ';
    return true;
}

void TFTView_320x240::syncVisibleNodeIndex(void)
{
    visibleNodes.rebuild(nodeStore, currentNodeListFilter(), ownNode);
    publishMapFilter();
}

void TFTView_320x240::updateFavorite(uint32_t nodeNum, bool favorite)
{
    requestNodeListPresentation(nodeStore.setFavorite(nodeNum, favorite));
}

void TFTView_320x240::publishMapFilter()
{
    if (!map || (mapFilterPublicationValid && publishedMapFilterGeneration == visibleNodes.membershipGeneration())) {
        return;
    }

    for (const auto &entry : nodeObjects) {
        map->update(entry.first, !visibleNodes.contains(entry.first));
    }
    publishedMapFilterGeneration = visibleNodes.membershipGeneration();
    mapFilterPublicationValid = true;
}

void TFTView_320x240::reconcileVirtualNodeListInputGroup(bool enteringNodeScreen)
{
#ifdef ELECROW_ThinkNode_M9
    if (nodeContextBox) return;
#endif
    if (!virtualNodeList) {
        return;
    }

    const bool hasVisibleNodes = !visibleNodes.empty();
    if (!enteringNodeScreen && virtualNodeListInputVisibilityKnown && virtualNodeListInputHadVisibleNodes == hasVisibleNodes) {
        return;
    }

    if (hasVisibleNodes) {
        setInputGroup(virtualNodeList->navigationGroup());
    } else {
        setInputGroup(defaultPanelGroup);
    }
    virtualNodeListInputVisibilityKnown = true;
    virtualNodeListInputHadVisibleNodes = hasVisibleNodes;
}

void TFTView_320x240::syncNodeListPresentation(void)
{
    syncNodeListPresentation(false);
}

void TFTView_320x240::flushNodeListPresentation(void)
{
    // Keep queued node mutations in the model while the list is hidden or the
    // display is asleep. Wake/entry performs one full synchronization.
    if (activePanel != objects.nodes_panel || lv_scr_act() != objects.main_screen || screenLocked)
        return;

    if (nodesChanged || processingFilter) {
        updateNodesFiltered(true);
        return;
    }

    std::set<NodeId> refreshIds;
    refreshIds.swap(nodeListPresentationRefreshIds);
    for (NodeId id : refreshIds) {
        refreshVirtualNodePresentation(id);
    }
}

void TFTView_320x240::syncNodeListPresentation(bool forceRebind)
{
#if defined(MESHFLOW_PERF_STATS)
    const uint32_t perfStartUs = micros();
#endif
    forceRebind = forceRebind || nodeListPresentationForceRebind || !nodeListPresentationRefreshIds.empty();
    nodeListPresentationForceRebind = false;
    nodeListPresentationRefreshIds.clear();
    syncVisibleNodeIndex();
    if (currentNode && !nodeStore.find(currentNode)) {
        selectNode(0);
    }
    nodeCount = static_cast<uint16_t>(nodeStore.size());
    nodesFiltered = static_cast<uint16_t>(nodeCount - visibleNodes.size());
    onlineCountDirty = true;
    updateNodesStatus();
    if (activePanel == objects.nodes_panel) {
        ensureVirtualNodeList();
    }
    if (virtualNodeList && activePanel == objects.nodes_panel) {
        virtualNodeList->sync(nodeStore, visibleNodes, currentNode, static_cast<uint32_t>(curtime), nodeListRenderContext(),
                              forceRebind);
        reconcileVirtualNodeListInputGroup(false);
    } else if (virtualNodeList) {
        // Mutations accumulated while hidden are reconciled with one full sync
        // when the screen becomes visible instead of touching off-screen rows.
        nodeListPresentationForceRebind = true;
    }
    nodesChanged = false;
#if defined(MESHFLOW_PERF_STATS)
    MeshFlowPerfStats::recordNodeListSync((uint32_t)(micros() - perfStartUs));
#endif
}

void TFTView_320x240::requestNodeListPresentation(const NodeMutation &mutation)
{
    if (mutation.kind == NodeMutationKind::Unchanged) {
        return;
    }
    if (mutation.kind == NodeMutationKind::Inserted || mutation.kind == NodeMutationKind::Removed ||
        (mutation.changedFields & NodeFieldLastHeard))
        onlineCountDirty = true;
    if (mutation.kind == NodeMutationKind::Updated && mutation.id) {
        nodeListPresentationRefreshIds.insert(mutation.id);
        if (!mutationCanRefreshVirtualRow(mutation)) {
            nodesChanged = true;
        }
    } else {
        nodesChanged = true;
        nodeListPresentationForceRebind = true;
    }
}

bool TFTView_320x240::mutationCanRefreshVirtualRow(const NodeMutation &mutation) const
{
    if (mutation.kind != NodeMutationKind::Updated || mutation.id == 0) {
        return false;
    }

    uint32_t contentFields = NodeFieldSignal | NodeFieldDeviceMetrics | NodeFieldEnvironmentMetrics | NodeFieldAirQualityMetrics |
                             NodeFieldPowerMetrics | NodeFieldActiveChat;
    const int hopsFilter = static_cast<int>(lv_dropdown_get_selected(objects.nodes_filter_hops_dropdown));
    if (!hopsFilter) {
        contentFields |= NodeFieldHops;
    }

    return (mutation.changedFields & ~contentFields) == 0;
}

bool TFTView_320x240::refreshVirtualNodePresentation(NodeId id)
{
    if (!virtualNodeList) {
        return false;
    }
    return virtualNodeList->refreshNode(id, static_cast<uint32_t>(curtime), nodeListRenderContext());
}

void TFTView_320x240::ensureVirtualNodeList(void)
{
    if (virtualNodeList) {
        return;
    }
    if (!objects.nodes_panel) {
        return;
    }

    GroupGuard group_guard(defaultPanelGroup);
    virtualNodeList.reset(new VirtualNodeList(objects.nodes_panel, *this));
}

void TFTView_320x240::nodeClicked(NodeId id)
{
    if (!id || !nodeStore.find(id)) {
        return;
    }

    if (currentNode == id) {
        selectNode(0);
    } else {
        selectNode(id);
    }

    if (chooseNodeSignalScanner) {
        chooseNodeSignalScanner = false;
        ui_event_signal_scanner(nullptr);
        lv_dropdown_set_selected(objects.nodes_filter_hops_dropdown, selectedHops);
        updateNodesFiltered(true);
        updateNodesStatus();
    } else if (chooseNodeTraceRoute) {
        chooseNodeTraceRoute = false;
        ui_event_trace_route(nullptr);
    } else {
        if (virtualNodeList) {
            virtualNodeList->setExpanded(currentNode);
        }
    }
}

void TFTView_320x240::nodeLongPressed(NodeId id)
{
#ifdef ELECROW_ThinkNode_M9
    openNodeContext(id);
#else
    if (nodeIsMessagable(id)) {
        showMessages(id);
    }
#endif
}

void TFTView_320x240::nodeFocusBoundary(bool forward)
{
    (void)forward;
#ifdef ELECROW_ThinkNode_M9
    if (visibleNodes.ids().empty())
        navigateBack();
#else
    setInputGroup(groups.mainButtons);
    lv_obj_t *target = lastMainButton ? lastMainButton : objects.nodes_button;
    lv_group_focus_obj(target);
#endif
}

void TFTView_320x240::nodePositionClicked(NodeId id)
{
    const NodePosition position = nodePosition(id);
    if (position.hasCoordinates()) {
        ui_set_active(objects.map_button, objects.map_panel, objects.top_map_panel);
        if (!map) {
            loadMap();
        }
        if (map)
            map->setScrolledPosition(position.latitude * 1e-7, position.longitude * 1e-7);
    }
}

void TFTView_320x240::nodeFavoriteToggle(NodeId id)
{
    const NodeRecord *record = nodeStore.find(id);
    if (record && controller->setNodeFavorite(!record->favorite, id))
        controller->requestNodeInfoRefresh();
}
// -------- helpers --------

void TFTView_320x240::removeNode(uint32_t nodeNum)
{
    requestNodeListPresentation(nodeStore.remove(nodeNum));
}

bool TFTView_320x240::hasKnownNodeForPacket(uint32_t nodeNum) const
{
    return nodeStore.find(nodeNum) != nullptr;
}

void TFTView_320x240::setNodeImage(uint32_t nodeNum, eRole role, bool unmessagable, lv_obj_t *img)
{
    const void *source = &img_node_client_image;
    if (unmessagable) {
        source = &img_unmessagable_image;
    } else {
        switch (role) {
        case client_mute:
        case client_hidden: {
            source = &img_node_client_image;
            break;
        }
        case tak:
        case client: {
            source = &img_top_nodes_image;
            break;
        }
        case repeater:
        case router:
        case router_client:
        case router_late: {
            source = &img_node_router_image;
            break;
        }
        case tracker:
        case sensor:
        case lost_and_found:
        case tak_tracker: {
            source = &img_node_sensor_image;
            break;
        }
        case unknown: {
            source = &img_circle_question_image;
            break;
        }
        default:
            source = &img_node_client_image;
            break;
        }
    }
    NodeListRowPresentation::applyNodeImage(img, nodeNum, source, unmessagable, false);
}

void TFTView_320x240::refreshOnlineCount(void)
{
    nodesOnline = static_cast<uint32_t>(nodeStore.onlineCount(static_cast<uint32_t>(curtime), ownNode, secs_until_offline));
    onlineCountDirty = false;
}

void TFTView_320x240::updateNodesStatus(void)
{
    if (onlineCountDirty)
        refreshOnlineCount();
    char buf[40];
    lv_snprintf(buf, sizeof(buf), _("%d Online"), nodesOnline);
    const bool homeSurfaceVisible = lv_scr_act() == objects.main_screen && activePanel == objects.home_panel;
    if (homeSurfaceVisible && !launcherOpen)
        setLabelTextIfChanged(objects.home_nodes_label, buf);
    if (homeSurfaceVisible && launcherOpen && dashboardNodesLabel) {
        char dashboardText[64];
        lv_snprintf(dashboardText, sizeof(dashboardText), _("%d Online"), nodesOnline);
        setLabelTextIfChanged(dashboardNodesLabel, dashboardText);
    }

    if (nodesFiltered)
        lv_snprintf(buf, sizeof(buf), _("Filter: %d of %d nodes"), nodeCount - nodesFiltered, nodeCount);
    if (activePanel == objects.nodes_panel)
        setLabelTextIfChanged(objects.top_nodes_online_label, buf);
}

/**
 * @brief Dynamically update all nodes filter and highlight
 *        Because the update can take quite some time (tens of ms) it is done in smaller
 *        chunks of 10 nodes per invocation, so it must be periodically called
 *        TODO: check for side effects if new nodes are inserted or removed during filter processing
 * @param reset indicates to start update from beginning of node list otherwise
 *        continue with iterator position or skip if done
 */
void TFTView_320x240::updateNodesFiltered(bool reset, bool forceRebind)
{
    if (!reset && !nodesChanged && !processingFilter)
        return;
    nodesChanged = false;
    processingFilter = false;
    syncNodeListPresentation(forceRebind);
}

/**
 * @brief Update last heard display/user_data/counter to current time
 *
 * @param nodeNum
 */
void TFTView_320x240::updateLastHeard(uint32_t nodeNum)
{
    requestNodeListPresentation(nodeStore.updateLastHeard(nodeNum, curtime));
}

/**
 * @brief update last heard display for all nodes; also update nodes online
 *
 */
void TFTView_320x240::updateAllLastHeard(void)
{
    if (ownNode)
        nodeStore.updateLastHeard(ownNode, curtime);
    nodesChanged = true;
    onlineCountDirty = true;
}

void TFTView_320x240::updateUnreadMessages(void)
{
    char buf[64];
    const int unreadMessages = static_cast<int>(chatUnreadTracker.total());
    const uint32_t unreadCount = static_cast<uint32_t>(unreadMessages);
    const bool unreadVisible = ChatUnreadBadgePresentation::isVisible(unreadCount);
    const bool homeSurfaceVisible = lv_scr_act() == objects.main_screen && activePanel == objects.home_panel;
    const bool unreadVisibilityChanged = homeSurfaceVisible && unreadVisibilityState.update(unreadCount);
    if (unreadMessages > 0) {
        sprintf(buf, unreadMessages == 1 ? _("%d new message") : _("%d new messages"), unreadMessages);
        if (homeSurfaceVisible && unreadVisibilityChanged)
            lv_obj_set_style_bg_img_src(objects.home_mail_button, &img_home_mail_unread_button_image,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    } else {
        strcpy(buf, _("no new messages"));
        if (homeSurfaceVisible && unreadVisibilityChanged)
            lv_obj_set_style_bg_img_src(objects.home_mail_button, &img_home_mail_button_image,
                                        (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
    }
    if (homeSurfaceVisible && !launcherOpen)
        setLabelTextIfChanged(objects.home_mail_label, buf);
    if (homeSurfaceVisible && launcherOpen && dashboardMessagesLabel) {
        char dashboardText[48];
        if (unreadMessages > 0)
            lv_snprintf(dashboardText, sizeof(dashboardText), _("Unread: %d"), unreadMessages);
        else
            lv_snprintf(dashboardText, sizeof(dashboardText), _("Unread: 0"));
        setLabelTextIfChanged(dashboardMessagesLabel, dashboardText);
    }
    if (homeSurfaceVisible && launcherOpen && launcherUnreadBadge && launcherUnreadBadgeLabel) {
        const bool badgeHidden = lv_obj_has_flag(launcherUnreadBadge, LV_OBJ_FLAG_HIDDEN);
        if (unreadVisible) {
            char badgeText[5];
            ChatUnreadBadgePresentation::format(badgeText, sizeof(badgeText), unreadCount);
            setLabelTextIfChanged(launcherUnreadBadgeLabel, badgeText);
            if (badgeHidden)
                lv_obj_remove_flag(launcherUnreadBadge, LV_OBJ_FLAG_HIDDEN);
        } else if (!badgeHidden) {
            lv_obj_add_flag(launcherUnreadBadge, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/**
 * @brief Called once a second to update time label
 *
 */
void TFTView_320x240::updateTime(void)
{
    // Clock conversion and formatting are only useful while the Home surface
    // is visible. The periodic UI tick still runs for mesh services on other
    // screens, so leave the calendar/uptime work out of those passes.
    if (lv_scr_act() != objects.main_screen || activePanel != objects.home_panel || screenLocked)
        return;

    char buf[80];
    time_t curr_time;
#ifdef ARCH_PORTDUINO
    time(&curr_time);
#else
    curr_time = actTime;
#endif
    tm *curr_tm = localtime(&curr_time);

    int len = 0;
    if (VALID_TIME(curr_time) && (unsigned long)objects.home_time_button->user_data == 0) {
        if (db.config.display.use_12h_clock) {
            len = strftime(buf, 40, "%I:%M %p\n%a %d-%b-%g", curr_tm);
        } else {
            len = strftime(buf, 40, "%H:%M\n%a %d-%b-%g", curr_tm);
        }
    } else {
        uint32_t uptime = millis() / 1000;
        int hours = uptime / 3600;
        uptime -= hours * 3600;
        int minutes = uptime / 60;
        sprintf(&buf[len], _("uptime: %02d:%02d"), hours, minutes);
    }
    if (launcherOpen && dashboardTimeLabel) {
        updateDashboardRadio();
#ifdef ELECROW_ThinkNode_M9
        const lv_font_t *clockFont = VALID_TIME(curr_time) && (unsigned long)objects.home_time_button->user_data == 0
                                         ? &meshflow_clock_font_40 : &ui_font_montserrat_20;
        if (lv_obj_get_style_text_font(dashboardTimeLabel, LV_PART_MAIN) != clockFont)
            lv_obj_set_style_text_font(dashboardTimeLabel, clockFont, LV_PART_MAIN);
#endif
        char *lineBreak = strchr(buf, '\n');
        if (lineBreak)
            *lineBreak = '\0';
        setLabelTextIfChanged(dashboardTimeLabel, buf);
    } else if (!launcherOpen && objects.home_time_label) {
        setLabelTextIfChanged(objects.home_time_label, buf);
    }
}

bool TFTView_320x240::updateSDCard(void)
{
    formatSD = false;
    sdStatsPolls = 0; // a fresh detection gets a fresh poll budget
    mapStylesScanned = false;
    if (!storage)
        storage = createStorage().release();

    ILOG_DEBUG("init SDCard");
    IStorage::Status status = storage->mount();
    cardDetected = status == IStorage::Status::Ok;

    if (!storage->hasSlot()) {
        lv_obj_add_flag(objects.home_sd_card_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(objects.home_sd_card_label, LV_OBJ_FLAG_HIDDEN);
        return cardDetected;
    }

    char buf[64];
    StorageInfo info;
    if (cardDetected && storage->info(info)) {
        ILOG_DEBUG("SdCard init successful, card type: %d", info.card);
        formatSDCardLabel(info, buf, sizeof(buf));
        if (!info.statsValid) {
            // used/free are still being computed in the background on the
            // co-processor; the label shows a placeholder until they arrive
            armSDCardStatsPoll();
        }
        Themes::recolorButton(objects.home_sd_card_button, true);
        Themes::recolorText(objects.home_sd_card_label, true);
        lv_obj_clear_state(objects.basic_settings_backup_restore_button, LV_STATE_DISABLED);
    } else {
        cardDetected = false; // a poll must not paint stats over the error
        switch (status) {
        case IStorage::Status::SlotEmpty:
            ILOG_ERROR("SD card slot empty");
            lv_snprintf(buf, sizeof(buf), _("SD slot empty"));
            break;
        case IStorage::Status::NoFilesystem:
            ILOG_ERROR("SD invalid format");
            lv_snprintf(buf, sizeof(buf), _("SD invalid format"));
            formatSD = true;
            break;
        default:
            ILOG_ERROR("SD card error");
            lv_snprintf(buf, sizeof(buf), _("SD card error"));
            break;
        }
        Themes::recolorButton(objects.home_sd_card_button, false);
        Themes::recolorText(objects.home_sd_card_label, false);
        // allow backup/restore only if there is an SD card detected
        lv_obj_add_state(objects.basic_settings_backup_restore_button, LV_STATE_DISABLED);
    }
    lv_label_set_text(objects.home_sd_card_label, buf);
    return cardDetected;
}

/**
 * Poll the card statistics until the co-processor has finished computing
 * them. Only the numbers are re-read: a re-mount would make the next
 * loadMap() rescan the styles.
 */
void TFTView_320x240::armSDCardStatsPoll(void)
{
    static bool pollPending = false;
    if (pollPending)
        return;
    // a scan of a large card takes a while, but not forever: give up rather
    // than block the UI thread with a link round trip every 10s for good
    if (++sdStatsPolls > 30) {
        ILOG_WARN("SD card statistics never became available");
        return;
    }
    lv_timer_t *poll = lv_timer_create(
        [](lv_timer_t *) {
            pollPending = false;
            THIS->refreshSDCardStats();
        },
        10 * 1000, NULL);
    if (!poll)
        return; // out of timers, the label just keeps its placeholder
    pollPending = true;
    lv_timer_set_repeat_count(poll, 1);
}

void TFTView_320x240::refreshSDCardStats(void)
{
    if (!storage || !cardDetected)
        return;
    StorageInfo info;
    if (!storage->info(info)) {
        // the card is gone or the link is down: re-detect, which paints the
        // proper error state instead of stale numbers
        updateSDCard();
        return;
    }
    if (!info.statsValid) {
        armSDCardStatsPoll();
        return;
    }
    char buf[64];
    formatSDCardLabel(info, buf, sizeof(buf));
    lv_label_set_text(objects.home_sd_card_label, buf);
}

// used/free are only printed once the card knows them (a co-processor computes them in the background)
void TFTView_320x240::formatSDCardLabel(const StorageInfo &info, char *buf, size_t len)
{
    uint32_t usedSpace = info.used / (1024 * 1024);
    uint32_t totalSpace = info.size / (1024 * 1024);
    uint32_t totalSpaceGB = (info.size + 500000000ULL) / (1000ULL * 1000ULL * 1000ULL);
    const char *cardTypeStr = info.card == StorageInfo::eMMC    ? "MMC"
                              : info.card == StorageInfo::eSD   ? "SDSC"
                              : info.card == StorageInfo::eSDHC ? "SDHC"
                              : info.card == StorageInfo::eSDXC ? "SDXC"
                                                                : "UNKN";
    const char *fatTypeStr = info.fat == StorageInfo::eExFat   ? "exFAT"
                             : info.fat == StorageInfo::eFat32 ? "FAT32"
                             : info.fat == StorageInfo::eFat16 ? "FAT16"
                                                               : "???";
    if (info.statsValid) {
        // snprintf, not lv_snprintf: the LVGL one has no %f unless LVGL is
        // built with float support, and prints the conversion verbatim
        snprintf(buf, len, _("%s: %d GB (%s)\nUsed: %0.2f GB (%d%%)"), cardTypeStr, totalSpaceGB, fatTypeStr,
                 float(info.used) / 1024.0f / 1024.0f / 1024.0f,
                 totalSpace ? ((usedSpace * 100) + totalSpace / 2) / totalSpace : 0);
    } else {
        lv_snprintf(buf, len, "%s: %d GB (%s)\n%s", cardTypeStr, totalSpaceGB, fatTypeStr, _("Used: ..."));
    }
}

void TFTView_320x240::formatSDCard(void)
{
    ILOG_DEBUG("formatting SD card");
    if (storage && storage->format()) {
        updateSDCard();
    } else {
        lv_label_set_text(objects.home_sd_card_label, "SD format failed");
    }
}

/**
 * Release the card so it can be pulled without corrupting it. A tap on the
 * button mounts whatever is in the slot again.
 */
void TFTView_320x240::ejectSDCard(void)
{
    if (!storage || !storage->eject())
        return;
    ILOG_DEBUG("SD card ejected");
    cardDetected = false;
    formatSD = false;
    sdStatsPolls = 0;
    mapStylesScanned = false;
    lv_label_set_text(objects.home_sd_card_label, _("SD ejected"));
    Themes::recolorButton(objects.home_sd_card_button, false);
    Themes::recolorText(objects.home_sd_card_label, false);
    lv_obj_add_state(objects.basic_settings_backup_restore_button, LV_STATE_DISABLED);
}

void TFTView_320x240::updateFreeMem(void)
{
    // only update if HomePanel is active (since this is some critical code that did crash sporadically)
    if (activePanel == objects.home_panel && lv_scr_act() == objects.main_screen && !launcherOpen && !screenLocked &&
        (unsigned long)objects.home_memory_button->user_data) {
        char buf[64];
        uint32_t freeHeap = 0;
        uint32_t freeHeap_pct = 0;

        lv_mem_monitor_t mon;
        lv_mem_monitor(&mon);

#ifdef ARDUINO_ARCH_ESP32
        freeHeap = ESP.getFreeHeap();
        freeHeap_pct = 100 * freeHeap / ESP.getHeapSize();
        sprintf(buf, _("Heap: %d (%d%%)\nLVGL: %d (%d%%)"), freeHeap, freeHeap_pct, mon.free_size, 100 - mon.used_pct);
#elif defined(ARCH_PORTDUINO)
        static uint32_t totalMem = LinuxHelper::getTotalMem();
        if (totalMem != 0) {
            freeHeap = LinuxHelper::getAvailableMem();
            freeHeap_pct = 100 * freeHeap / totalMem;
        }
        sprintf(buf, _("Heap: %d (%d%%)\nLVGL: %d (%d%%)"), freeHeap, freeHeap_pct, mon.free_size / 1024, 100 - mon.used_pct);
#else
        buf[0] = '\0';
#endif
        lv_label_set_text(objects.home_memory_label, buf);
    }
}

void TFTView_320x240::task_handler(void)
{
    MeshtasticView::task_handler();
#ifdef ELECROW_ThinkNode_M9
    // Protocol/model processing above must continue while the panel sleeps.
    if (displaydriver->isPowersaving() && !detectorRunning) return;
#endif

    if (screensInitialised) {

        const bool activeDisplaySurface = lv_scr_act() == objects.main_screen && !screenLocked;
        if (map && activePanel == objects.map_panel && activeDisplaySurface)
            map->task_handler();

#ifdef ELECROW_ThinkNode_M9
        // A wall-clock correction backwards must not freeze the UI tick until it catches up.
        m9RebaseClockDeadlines(curtime, lastrun1, lastrun5, lastrun10, lastrun60);
#endif
        if (curtime - lastrun1 >= 1) { // call every 1s
            if (activeDisplaySurface && activePanel == objects.home_panel && onlineCountDirty)
                updateNodesStatus();
#ifdef ELECROW_ThinkNode_M9
            static int previousFixStatus = 0;
            const int fixStatus = meshflow_m9_gps_fix_status();
            if (fixStatus != previousFixStatus) {
                previousFixStatus = fixStatus;
                const char *text = fixStatus == 1 ? _("GPS: acquiring; press GPS to cancel")
                                   : fixStatus == 2 ? _("GPS: fresh position acquired")
                                   : fixStatus == 3 ? _("GPS: no fix within five minutes")
                                   : fixStatus == 4 ? _("GPS: request cancelled")
                                   : fixStatus == 5 ? _("GPS unavailable or fixed position enabled") : nullptr;
                if (text) {
                    auto *label = lv_label_create(lv_layer_top());
                    lv_label_set_text(label, text);
                    lv_obj_set_width(label, LV_PCT(92));
                    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
                    lv_obj_set_style_bg_color(label, lv_color_hex(0x203b2c), LV_PART_MAIN);
                    lv_obj_set_style_bg_opa(label, LV_OPA_COVER, LV_PART_MAIN);
                    lv_obj_set_style_text_color(label, lv_color_white(), LV_PART_MAIN);
                    lv_obj_set_style_pad_all(label, 6, LV_PART_MAIN);
                    lv_obj_set_style_radius(label, 6, LV_PART_MAIN);
                    lv_obj_align(label, LV_ALIGN_BOTTOM_MID, 0, -8);
                    auto *timer = lv_timer_create([](lv_timer_t *t) {
                        auto *toast = static_cast<lv_obj_t *>(lv_timer_get_user_data(t));
                        if (toast && lv_obj_is_valid(toast)) lv_obj_delete(toast);
                        lv_timer_delete(t);
                    }, 4000, label);
                    (void)timer;
                }
            }
#endif
            if (map && activePanel == objects.map_panel && activeDisplaySurface) {
                updateLocationMap(THIS->map->getObjectsOnMap());
            }

#ifdef ELECROW_ThinkNode_M9
            // The system clock may already have been sampled by packet handling
            // while the screen was off. Adding the whole UI tick gap to actTime
            // again would count that interval twice on wake.
            if (VALID_TIME(curtime))
                actTime = curtime;
            else
                actTime += curtime - lastrun1;
#else
            actTime += curtime - lastrun1;
#endif
            lastrun1 = curtime;
            updateTime();
            updateTransferStatus();

            if (curtime - lastrun5 >= 5) { // call every 5s
                lastrun5 = curtime;
#ifdef ELECROW_ThinkNode_M9
                refreshPowerStatistics();
#endif
                if (scans > 0 && activePanel == objects.signal_scanner_panel) {
                    scanSignal(scans);
                    scans--;
                }
                if (startTime) {
                    if (curtime - startTime > 30) {
                        lv_label_set_text(objects.trace_route_start_label, _("Start"));
                        lv_obj_set_style_outline_color(objects.trace_route_start_button, colorMesh,
                                                       (lv_style_selector_t)LV_PART_MAIN | (lv_style_selector_t)LV_STATE_DEFAULT);
                        removeSpinner();
                    } else {
                        char buf[16];
                        sprintf(buf, "%ds", ((35 - (curtime - startTime)) / 5) * 5);
                        lv_label_set_text(objects.trace_route_start_label, buf);
                    }
                }
            }
            if (curtime - lastrun10 >= 10) { // call every 10s
                lastrun10 = curtime;
                updateFreeMem();

                if ((db.config.network.wifi_enabled || db.module_config.mqtt.enabled) && !displaydriver->isPowersaving()) {
                    controller->requestDeviceConnectionStatus();
                }
            }
            if (curtime - lastrun60 >= 60) { // call every 60s
                lastrun60 = curtime;
                updateAllLastHeard();

                if (detectorRunning) {
                    controller->sendPing();
                }

                // Signal display is refreshed only when Home is visible.
                if (curtime >= lastHeard && curtime - lastHeard > secs_until_offline)
                    renderHomeSignalStrength();
            }
            flushNodeListPresentation();
        }
    }
}

// === lvgl C style callbacks ===

extern "C" {

void action_on_boot_screen_displayed(lv_event_t *e)
{
    ILOG_DEBUG("action_on_boot_screen_displayed()");
}
}

#endif
