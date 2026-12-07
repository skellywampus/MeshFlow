#include "graphics/map/MapTileSettings.h"
#include "graphics/map/TileProvider.h"
#include <doctest/doctest.h>

TEST_CASE("built-in OpenStreetMap provider expands tile coordinates")
{
    TileProvider::selectTemplate(0);
    CHECK(TileProvider::url(13, 1234, 4321) == "https://tile.openstreetmap.org/13/1234/4321.png");
    CHECK(TileProvider::url("/maps/osm/13/1234/4321.png") == "https://tile.openstreetmap.org/13/1234/4321.png");
    CHECK(TileProvider::url("/maps/style2026/13/1234/4321.png") == "https://tile.openstreetmap.org/13/1234/4321.png");
    CHECK(TileProvider::url("/maps/osm/13/1234/4321.jpg") == "https://tile.openstreetmap.org/13/1234/4321.png");
    CHECK(TileProvider::url("/maps/osm/13/invalid/4321.png").empty());
    CHECK(TileProvider::url(static_cast<const char *>(nullptr)).empty());
    CHECK(TileProvider::url("/maps/osm/13/999999999999999999999/1.png").empty());
    CHECK(TileProvider::url("/13/1234/4321.png") == "https://tile.openstreetmap.org/13/1234/4321.png");
}

TEST_CASE("custom URL providers remain selectable after switching to fallback")
{
    const int custom = TileProvider::addTemplate("Test source", "https://example.org/{z}/{x}/{y}.png");
    TileProvider::selectTemplate(custom);
    CHECK(TileProvider::url(5, 6, 7) == "https://example.org/5/6/7.png");
    TileProvider::selectTemplate(0);
    CHECK(TileProvider::url(5, 6, 7) == "https://tile.openstreetmap.org/5/6/7.png");
    TileProvider::selectTemplate(custom);
    CHECK(TileProvider::url(5, 6, 7) == "https://example.org/5/6/7.png");
    TileProvider::selectTemplate(0);
}
