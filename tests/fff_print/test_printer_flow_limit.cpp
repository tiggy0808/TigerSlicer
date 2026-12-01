#include <catch2/catch_all.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "test_helpers.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

const char *PRINTER_LIMIT  = "machine_max_volumetric_speed";
const char *FILAMENT_LIMIT = "filament_max_volumetric_speed";

bool has_text(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

bool has_key(const std::vector<std::string> &keys, const std::string &key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

// A 20 mm cube printed fast, so that only the volumetric limit holds the speed back.
DynamicPrintConfig fast_config(std::initializer_list<ConfigBase::SetDeserializeItem> items)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"layer_height", "0.2"},          {"initial_layer_print_height", "0.2"}, {"slow_down_for_layer_cooling", "0"},
        {"outer_wall_speed", "300"},      {"inner_wall_speed", "300"},           {"sparse_infill_speed", "300"},
        {"internal_solid_infill_speed", "300"}, {"top_surface_speed", "300"},    {"initial_layer_speed", "300"},
        {"initial_layer_infill_speed", "300"},  {"skirt_loops", "0"},            {"brim_type", "no_brim"},
        {"machine_start_gcode", ""},      {"machine_end_gcode", ""},
    });
    config.set_deserialize_strict(items);
    return config;
}

// The highest volume per second (mm³/s) among the printing moves of a G-code.
double highest_volumetric_speed(const std::string &gcode, double filament_diameter)
{
    const double filament_area = M_PI * filament_diameter * filament_diameter / 4.;
    double       highest       = 0.;
    GCodeReader  reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const double length = line.dist_XY(self);
        if (!line.extruding(self) || length < 1.)
            return; // travel, retraction, or too short to be exact in a file with rounded numbers
        const double seconds = length / (line.new_F(self) / 60.);
        highest              = std::max(highest, line.dist_E(self) * filament_area / seconds);
    });
    return highest;
}

} // namespace

TEST_CASE("The max volumetric speed is a printer setting, not a filament setting", "[PrinterFlowLimit]")
{
    CHECK(has_key(Preset::printer_options(), PRINTER_LIMIT));
    CHECK_FALSE(has_key(Preset::filament_options(), PRINTER_LIMIT));
    CHECK_FALSE(has_key(Preset::filament_options(), FILAMENT_LIMIT));
    CHECK(print_config_def.get(FILAMENT_LIMIT) == nullptr);
    CHECK(printer_options_with_variant_1.count(PRINTER_LIMIT) == 1);
    CHECK(filament_options_with_variant.count(FILAMENT_LIMIT) == 0);

    const DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    REQUIRE(config.option<ConfigOptionFloats>(PRINTER_LIMIT) != nullptr);
    REQUIRE(config.option<ConfigOptionFloats>(PRINTER_LIMIT)->values.size() == 1);
    CHECK_THAT(config.option<ConfigOptionFloats>(PRINTER_LIMIT)->values.front(), Catch::Matchers::WithinAbs(DEFAULT_MACHINE_MAX_VOLUMETRIC_SPEED, 1e-9));
    CHECK_FALSE(config.has(FILAMENT_LIMIT));
}

TEST_CASE("A filament limit in an older file is dropped", "[PrinterFlowLimit]")
{
    t_config_option_key key   = FILAMENT_LIMIT;
    std::string         value = "4";
    PrintConfigDef::handle_legacy(key, value);
    CHECK(key.empty());

    // The printer's own key passes through.
    key   = PRINTER_LIMIT;
    value = "4";
    PrintConfigDef::handle_legacy(key, value);
    CHECK(key == PRINTER_LIMIT);
    CHECK(value == "4");
}

TEST_CASE("The printer's max volumetric speed limits the print speed", "[PrinterFlowLimit]")
{
    const double limit = GENERATE(2., 6., 15.);
    CAPTURE(limit);
    std::ostringstream text;
    text << limit;
    const std::string gcode   = slice({make_cube(20, 20, 20)}, fast_config({{PRINTER_LIMIT, text.str()}}));
    const double      highest = highest_volumetric_speed(gcode, 1.75);
    // 300 mm/s asks for about 25 mm³/s, so the limit is reached and never passed.
    CHECK(highest <= limit * 1.02);
    CHECK(highest >= limit * 0.9);
}

TEST_CASE("Each nozzle has its own max volumetric speed", "[PrinterFlowLimit]")
{
    const int tool = GENERATE(1, 2);
    CAPTURE(tool);
    // Two nozzles; filament 1 prints through nozzle 1 and filament 2 through nozzle 2.
    DynamicPrintConfig config = multifilament_config(2, {
        {"nozzle_diameter", "0.4,0.4"},   {"printer_extruder_id", "1,2"},
        {"printer_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"single_extruder_multi_material", "0"}, {"filament_map", "1,2"}, {"filament_map_mode", "Manual"},
        {PRINTER_LIMIT, "12,3"},          {"enable_prime_tower", "0"},      {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"}, {"slow_down_for_layer_cooling", "0"}, {"outer_wall_speed", "300"},
        {"inner_wall_speed", "300"},      {"sparse_infill_speed", "300"},   {"internal_solid_infill_speed", "300"},
        {"top_surface_speed", "300"},     {"initial_layer_speed", "300"},   {"initial_layer_infill_speed", "300"},
        {"skirt_loops", "0"},             {"brim_type", "no_brim"},
    });
    size_flush_to_nozzles(config);
    const std::string gcode   = slice_with_object_overrides({make_cube(20, 20, 20)}, config, {{{"extruder", std::to_string(tool)}}});
    const double      limit   = tool == 1 ? 12. : 3.;
    const double      highest = highest_volumetric_speed(gcode, 1.75);
    CHECK(highest <= limit * 1.02);
    CHECK(highest >= limit * 0.9);
}

TEST_CASE("Filaments that share a nozzle share its max volumetric speed", "[PrinterFlowLimit]")
{
    const int filament = GENERATE(1, 2);
    CAPTURE(filament);
    const DynamicPrintConfig config = multifilament_config(2, {
        {PRINTER_LIMIT, "5"},             {"enable_prime_tower", "0"},      {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"}, {"slow_down_for_layer_cooling", "0"}, {"outer_wall_speed", "300"},
        {"inner_wall_speed", "300"},      {"sparse_infill_speed", "300"},   {"internal_solid_infill_speed", "300"},
        {"top_surface_speed", "300"},     {"initial_layer_speed", "300"},   {"initial_layer_infill_speed", "300"},
        {"skirt_loops", "0"},             {"brim_type", "no_brim"},
    });
    const std::string gcode   = slice_with_object_overrides({make_cube(20, 20, 20)}, config, {{{"extruder", std::to_string(filament)}}});
    const double      highest = highest_volumetric_speed(gcode, 1.75);
    CHECK(highest <= 5. * 1.02);
    CHECK(highest >= 5. * 0.9);
}

TEST_CASE("Custom G-code that reads the filament's max volumetric speed gets the printer's", "[PrinterFlowLimit]")
{
    DynamicPrintConfig config = fast_config({{PRINTER_LIMIT, "7"}});
    config.set_key_value("machine_start_gcode",
                         new ConfigOptionString("; limit {filament_max_volumetric_speed[initial_extruder]} of {machine_max_volumetric_speed[0]}\n"));
    const std::string gcode = slice({make_cube(20, 20, 20)}, config);
    CHECK(has_text(gcode, "; limit 7 of 7\n"));
    // The configuration written into the file has the printer's limit and no filament limit.
    CHECK(has_text(gcode, "; machine_max_volumetric_speed = 7\n"));
    CHECK_FALSE(has_text(gcode, "; filament_max_volumetric_speed"));
}

TEST_CASE("Bundled profiles keep the max volumetric speed on the printer", "[PrinterFlowLimit][Profiles]")
{
    namespace fs = boost::filesystem;
    if (!fs::exists(PROFILES_DIR))
        SKIP("profiles are not present in this checkout");
    const std::string filament_key = std::string("\"") + FILAMENT_LIMIT + "\"";
    const std::string printer_key  = std::string("\"") + PRINTER_LIMIT + "\"";
    size_t            printers_with_limit = 0;
    for (fs::recursive_directory_iterator it(PROFILES_DIR), end; it != end; ++it) {
        const fs::path &path = it->path();
        if (path.extension() != ".json")
            continue;
        const std::string folder = path.parent_path().generic_string();
        const bool is_filament   = has_text(folder, "/filament");
        const bool is_printer    = has_text(folder, "/machine");
        if (!is_filament && !is_printer)
            continue;
        boost::nowide::ifstream file(path.string());
        const std::string       content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        INFO("profile: " << path.string());
        if (is_filament) {
            CHECK_FALSE(has_text(content, filament_key));
            CHECK_FALSE(has_text(content, printer_key));
            continue;
        }
        CHECK_FALSE(has_text(content, filament_key));
        if (!has_text(content, printer_key))
            continue; // the printer takes the default
        DynamicPrintConfig                 config;
        std::map<std::string, std::string> key_values;
        std::string                        reason;
        config.load_from_json(path.string(), ForwardCompatibilitySubstitutionRule::Enable, key_values, reason);
        const ConfigOptionFloats *limits = config.option<ConfigOptionFloats>(PRINTER_LIMIT);
        REQUIRE(limits != nullptr);
        REQUIRE_FALSE(limits->values.empty());
        for (const double limit : limits->values) {
            CHECK(limit >= 0.5);
            // A profile only sets the limit to go below the default.
            CHECK(limit <= DEFAULT_MACHINE_MAX_VOLUMETRIC_SPEED);
        }
        ++printers_with_limit;
    }
    CHECK(printers_with_limit > 0);
}
