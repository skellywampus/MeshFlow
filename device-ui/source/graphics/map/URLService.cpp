#include "graphics/map/URLService.h"
#include "WiFiClient.h"
#include "graphics/map/MapTileSettings.h"
#include "graphics/map/TileProvider.h"
#include "lvgl.h"
#include "util/ILog.h"
#include "util/PNGDecoder.h"

#if defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32P4)

#include "WiFi.h"
#include "HTTPClient.h"
#include "esp_wifi.h"
#ifdef ELECROW_ThinkNode_M9
#include "graphics/common/M9AutoLightSleep.h"
#include "esp_heap_caps.h"
#endif

#ifndef MUI_MAX_TLS_TIMEOUT
#ifdef ELECROW_ThinkNode_M9
#define MUI_MAX_TLS_TIMEOUT 5000
#else
#define MUI_MAX_TLS_TIMEOUT 2000
#endif
#endif

#ifndef MUI_MAX_IDLE_SPINS
#ifdef ELECROW_ThinkNode_M9
#define MUI_MAX_IDLE_SPINS 400 // 2 seconds of idle reads on the background tile worker
#else
#define MUI_MAX_IDLE_SPINS 100
#endif
#endif

#ifndef MUI_MAX_TILE_BYTES
// Tile servers occasionally return a captive-portal page or another oversized
// response.  Never let that turn one background tile request into heap pressure.
#ifdef ELECROW_ThinkNode_M9
#define MUI_MAX_TILE_BYTES (256U * 1024U)
#else
#define MUI_MAX_TILE_BYTES (192U * 1024U)
#endif
#endif

URLService::URLService(Callback cb) : ITileService("HTTP:"), saveCB(cb)
{
    initPNGDecoder();
}

URLService::~URLService() {}

bool URLService::load(const char *name, void *img)
{
    lv_image_dsc_t *img_dsc = loadRaw(name);
    if (!img_dsc)
        return false;
    lv_obj_t *img_obj = (lv_obj_t *)img;
    lv_image_set_src(img_obj, img_dsc);
    if (lv_image_get_src(img_obj) != img_dsc) {
        ILOG_ERROR("lv_image_set_src failed for tile %s", name);
        if (img_dsc->data && img_dsc->data_size > 0)
            lv_free((void *)img_dsc->data);
        lv_free(img_dsc);
        return false;
    }
    return true;
}

lv_image_dsc_t *URLService::loadRaw(const char *name)
{
    if (WiFi.status() != WL_CONNECTED) {
        ILOG_DEBUG("URLService::loadRaw skipped (WiFi not connected)");
        return nullptr;
    }

#ifdef ELECROW_ThinkNode_M9
    // HTTP/TLS allocates transient internal-RAM buffers.  Do not start a tile
    // transfer when a fragmented heap cannot safely accommodate them; cached
    // tiles remain available and the loader will retry this tile later.
    constexpr size_t M9_MAP_MIN_INTERNAL_BLOCK = 8U * 1024U;
    constexpr size_t M9_MAP_MIN_INTERNAL_FREE = 16U * 1024U;
    const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    if (heap_caps_get_free_size(internalCaps) < M9_MAP_MIN_INTERNAL_FREE ||
        heap_caps_get_largest_free_block(internalCaps) < M9_MAP_MIN_INTERNAL_BLOCK) {
        ILOG_WARN("map tile deferred: insufficient internal heap");
        return nullptr;
    }
    // The display normally blocks automatic light sleep while Map is visible,
    // but hold an explicit guard for the complete HTTP/decode transaction so a
    // delayed UI state update cannot suspend an in-flight Wi-Fi transfer.
    const bool m9PowerHeld = meshflow_m9_pm_bus_acquire();
    struct M9PowerGuard {
        bool held;
        ~M9PowerGuard() { meshflow_m9_pm_bus_release(held); }
    } m9PowerGuard{m9PowerHeld};
#endif

#if defined(MUI_WIFI_PS_MIN_MODEM) && !defined(ELECROW_ThinkNode_M9)
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#elif defined(MUI_WIFI_PS_NONE)
    esp_wifi_set_ps(WIFI_PS_NONE);
#endif

    std::string url = TileProvider::url(name);
    if (url.empty()) {
        return nullptr;
    }

    size_t len = 0;
    uint8_t *pngImage = nullptr;
    // guard frees pngImage on all exit paths; never call lv_free(pngImage) explicitly
    struct LvFreeGuard {
        uint8_t *&ptr;
        ~LvFreeGuard()
        {
            if (ptr)
                lv_free(ptr);
        }
    } pngGuard{pngImage};
    // The ESP32 HTTP client's keep-alive state can retain a socket which Wi-Fi
    // has already torn down between tile requests.  Tiles are background work;
    // a clean connection is preferable to a stale client crash or lockup.
    HTTPClient http;
    http.setReuse(false);

    if (!http.begin(url.c_str())) {
        ILOG_ERROR("ERROR begin %s", url.c_str());
        return nullptr;
    }

    http.addHeader("Accept", "image/png,image/*;q=0.9,*/*;q=0.8");
    http.addHeader("Connection", "keep-alive");
    char userAgentBuf[128];
#ifdef ELECROW_ThinkNode_M9
    snprintf(userAgentBuf, sizeof(userAgentBuf), "MeshFlow/0.1 (+https://github.com/skellywampus/MeshFlow)");
#else
    snprintf(userAgentBuf, sizeof(userAgentBuf), "meshtastic/2.8 (ESP32; ID-%08X) contact@meshtastic.org",
             MapTileSettings::getUniqueId());
#endif

    http.setUserAgent(userAgentBuf);
    http.setTimeout(MUI_MAX_TLS_TIMEOUT);

    int httpCode = http.GET();
    if (httpCode != HTTP_CODE_OK) {
        ILOG_ERROR("ERROR GET %s : %d", url.c_str(), httpCode);
        http.end();
        return nullptr;
    }

    int contentLen = http.getSize();
    if (contentLen <= 0 || static_cast<uint32_t>(contentLen) > MUI_MAX_TILE_BYTES) {
        ILOG_WARN("GET %s : invalid tile size %d", url.c_str(), contentLen);
        http.end();
        return nullptr;
    }

    len = (size_t)contentLen;
    pngImage = (uint8_t *)lv_malloc(len);
    if (!pngImage) {
        ILOG_ERROR("lv_malloc failed for %s (%u bytes)", url.c_str(), (unsigned int)len);
        http.end();
        return nullptr;
    }

    WiFiClient *stream = http.getStreamPtr();
    if (!stream) {
        ILOG_ERROR("no WiFiClient stream");
        http.end();
        return nullptr;
    }

    size_t bytesRead = 0;
    uint16_t idleSpins = 0;
    const uint16_t maxIdleSpins = MUI_MAX_IDLE_SPINS;
    while (bytesRead < len) {
        size_t available = stream->available();
        if (available == 0) {
            if (++idleSpins > maxIdleSpins) {
                break;
            }
            delay(5);
            continue;
        }

        idleSpins = 0;
        size_t toRead = available;
        size_t remaining = len - bytesRead;
        if (toRead > remaining) {
            toRead = remaining;
        }

        int got = stream->read(pngImage + bytesRead, toRead);
        if (got <= 0) {
            break;
        }
        bytesRead += (size_t)got;
    }

    if (bytesRead != len) {
        ILOG_ERROR("http read error %s : %u != %u", url.c_str(), (unsigned int)bytesRead, (unsigned int)len);
        http.end();
        return nullptr;
    }

    ILOG_DEBUG("SUCCESS: GET %s (%u bytes)", url.c_str(), (unsigned int)len);

    lv_image_dsc_t *img_dsc = nullptr;
    bool decoded = MapTileSettings::color() ? decodeImgColor(pngImage, len, &img_dsc) : decodeImgGrey(pngImage, len, &img_dsc);
    http.end();
    if (!decoded) {
        ILOG_ERROR("Failed to decode tile image %s", name);
        return nullptr; // pngGuard frees pngImage
    }

    if (saveCB && MapTileSettings::saveOK()) {
        bool saveResult = saveCB(name, pngImage, len);
        ILOG_DEBUG("save png to SD -> %s", saveResult ? "OK" : "failed");
    }
    // pngGuard frees pngImage; img_dsc->data (decoded pixels) is a separate allocation
    return img_dsc;
}

#endif
