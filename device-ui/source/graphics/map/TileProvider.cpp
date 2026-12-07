#include "graphics/map/TileProvider.h"
#include "graphics/map/MapTileSettings.h"
#include "util/ILog.h"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>

std::vector<std::tuple<std::string, std::string>> TileProvider::urlTemplates = {
    {"OpenStreetMap", "https://tile.openstreetmap.org/{z}/{x}/{y}.png"}};

std::string TileProvider::url(const char *filename)
{
    // Read coordinates from the final three path components. Style directory
    // names can contain digits, and local cache extensions can differ.
    if (!filename) return {};
    const char *yStart = std::strrchr(filename, '/');
    if (!yStart || yStart == filename) return {};
    const char *xSlash = yStart - 1;
    while (xSlash > filename && *xSlash != '/') --xSlash;
    if (*xSlash != '/' || xSlash == filename) return {};
    const char *zSlash = xSlash - 1;
    while (zSlash > filename && *zSlash != '/') --zSlash;
    if (*zSlash != '/') return {};
    auto component = [](const char *start, const char *end, int &value) {
        if (start >= end) return false;
        unsigned parsed = 0;
        for (const char *p = start; p < end; ++p) {
            if (*p < '0' || *p > '9') return false;
            const unsigned digit = static_cast<unsigned>(*p - '0');
            if (parsed > (static_cast<unsigned>(std::numeric_limits<int>::max()) - digit) / 10) return false;
            parsed = parsed * 10 + digit;
        }
        value = static_cast<int>(parsed);
        return true;
    };
    const char *yEnd = std::strrchr(yStart + 1, '.');
    int z, x, y;
    if (!yEnd || !component(zSlash + 1, xSlash, z) || !component(xSlash + 1, yStart, x) ||
        !component(yStart + 1, yEnd, y)) {
        ILOG_ERROR("failed to extract tile coordinates from %s", filename);
        return {};
    }
    return url(z, x, y);
}

std::string TileProvider::url(int z, int x, int y)
{
    std::string provider, url;
    if (urlTemplates.empty() || MapTileSettings::getTileProvider() == -1) {
        ILOG_WARN("no URL template available");
        return url;
    }

    int16_t selected = MapTileSettings::getTileProvider();
    if (selected >= urlTemplates.size()) {
        ILOG_WARN("tile provider index out of range: %u (max %u)", (unsigned int)selected,
                  (unsigned int)(urlTemplates.size() - 1));
        return url;
    }

    std::tie(provider, url) = urlTemplates[selected];
    size_t pos;
    while ((pos = url.find("{z}")) != std::string::npos)
        url.replace(pos, 3, std::to_string(z));
    while ((pos = url.find("{x}")) != std::string::npos)
        url.replace(pos, 3, std::to_string(x));
    while ((pos = url.find("{y}")) != std::string::npos)
        url.replace(pos, 3, std::to_string(y));
    return url;
}

const std::string TileProvider::url(void)
{
    std::string provider, url;
    int16_t providerId = MapTileSettings::getTileProvider();
    if (providerId >= 0) {
        std::tie(provider, url) = urlTemplates[providerId];
    }
    return url;
}

const std::vector<std::string> TileProvider::templates(void)
{
    std::vector<std::string> templates;
    for (auto &it : urlTemplates) {
        std::string provider, url;
        std::tie(provider, url) = it;
        templates.push_back(url);
    }
    return templates;
}

const std::string TileProvider::providers()
{
    std::string providers;
    for (auto &it : urlTemplates) {
        std::string provider, url;
        std::tie(provider, url) = it;
        if (!providers.empty())
            providers += "\n";
        providers += provider;
    }
    return providers;
}

int TileProvider::addTemplate(const std::string &name, const std::string &tmpl)
{
    auto it = std::find(urlTemplates.begin(), urlTemplates.end(), std::tuple<std::string, std::string>({name, tmpl}));
    if (it == urlTemplates.end()) {
        urlTemplates.push_back({name, tmpl});
        return urlTemplates.size() - 1;
    } else {
        return it - urlTemplates.begin();
    }
}

void TileProvider::selectTemplate(int idx)
{
    if (idx >= 0 && idx < (int)urlTemplates.size()) {
        MapTileSettings::setTileProvider(idx);
    }
}

int TileProvider::selectedTemplate(void)
{
    return MapTileSettings::getTileProvider();
}
