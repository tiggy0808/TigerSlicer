#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

namespace {

struct FilamentSpec
{
    const char* name;
    const char* filament_id;
    const char* filament_type;
};

// A standalone filament collection of visible, compatible system base presets.
struct FilamentCollection : public PresetCollection
{
    // The way a collection ends up with no preset selected.
    using PresetCollection::select_preset_by_name_strict;

    explicit FilamentCollection(const std::vector<FilamentSpec>& specs)
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(), static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()))
    {
        for (const FilamentSpec& spec : specs) {
            DynamicPrintConfig config(default_preset().config);
            config.option<ConfigOptionStrings>("filament_type", true)->values = {spec.filament_type};
            load_preset(std::string(), spec.name, config, /*select=*/false);
        }
        // A second pass: load_preset() keeps the presets sorted, so earlier references can move.
        for (auto it = begin(); it != end(); ++it) {
            const auto spec = std::find_if(specs.begin(), specs.end(), [&](const FilamentSpec& s) { return it->name == s.name; });
            if (spec == specs.end())
                continue;
            it->filament_id   = spec->filament_id;
            it->is_system     = true;
            it->is_default    = false;
            it->is_visible    = true;
            it->is_compatible = true;
        }
    }
};

} // namespace

TEST_CASE("A filament type resolves to the visible preset of that type", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}, {"Generic ABS", "ABS-GENERIC", "ABS"}});
    CHECK(filaments.filament_id_by_type("ABS") == "ABS-GENERIC");
}

TEST_CASE("A filament type with a modifier resolves to its base type", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}});
    CHECK(filaments.filament_id_by_type("PLA High Speed") == "PLA-GENERIC");
}

TEST_CASE("A filament type with no visible preset resolves to no preset, not another material", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}});
    CHECK(filaments.filament_id_by_type("ABS").empty());
}

TEST_CASE("A filament type with no visible preset has no preset index", "[PresetCollection]")
{
    const FilamentCollection filaments({{"Generic PLA", "PLA-GENERIC", "PLA"}});
    CHECK(filaments.first_visible_idx_by_type("ABS") == size_t(-1));
}

// The resin collections have no preset selected while a filament printer is active, and any collection
// loses its selection when the selected preset stops being compatible.
TEST_CASE("A collection with no preset selected reports nothing modified", "[PresetCollection]")
{
    FilamentCollection collection({{"PLA @System", "OGFL99", "PLA"}});
    REQUIRE_FALSE(collection.select_preset_by_name_strict("a preset that does not exist"));
    REQUIRE(collection.get_selected_idx() == size_t(-1));

    const PresetCollection& unselected = collection;
    CHECK_FALSE(unselected.has_selected_preset());
    // The read-only accessors fall back to the default preset instead of reading past the presets.
    CHECK(unselected.get_selected_preset().name == unselected.default_preset().name);
    CHECK(unselected.get_selected_preset_base().name == unselected.default_preset().name);
    CHECK(unselected.get_selected_preset_name().empty());
    CHECK(unselected.get_selected_preset_parent() == nullptr);
    CHECK_FALSE(unselected.current_is_dirty());
    CHECK(unselected.current_dirty_options().empty());
    CHECK(unselected.current_dirty_options(true).empty());
    CHECK(unselected.current_different_from_parent_options().empty());

    // Changing the edited values does not make an unselected collection modified either.
    collection.get_edited_preset().config.option<ConfigOptionStrings>("filament_type", true)->values = {"PETG"};
    CHECK_FALSE(unselected.current_is_dirty());
    CHECK(unselected.current_dirty_options().empty());
    collection.discard_current_changes(); // nothing to go back to: must do nothing
    CHECK(collection.get_selected_idx() == size_t(-1));
}

TEST_CASE("A collection with a preset selected reports what was modified", "[PresetCollection]")
{
    FilamentCollection collection({{"PLA @System", "OGFL99", "PLA"}});
    REQUIRE(collection.select_preset_by_name_strict("PLA @System"));
    const PresetCollection& selected = collection;
    REQUIRE(selected.has_selected_preset());
    CHECK(selected.get_selected_preset().name == "PLA @System");
    CHECK_FALSE(selected.current_is_dirty());

    collection.get_edited_preset().config.option<ConfigOptionStrings>("filament_type", true)->values = {"PETG"};
    CHECK(selected.current_is_dirty());
    const std::vector<std::string> modified = selected.current_dirty_options();
    CHECK(std::find(modified.begin(), modified.end(), "filament_type") != modified.end());
}
