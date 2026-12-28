#include <catch2/catch_all.hpp>

#include "libslic3r/libslic3r.h"
#include "libslic3r/PrintConfig.hpp"

#include "test_helpers.hpp"

#include <boost/filesystem.hpp>

#include <cctype>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

// The start G-code of the shipped Prusa machine profile `name`.
static std::string shipped_prusa_start_gcode(const std::string &name)
{
    const std::string path = std::string(PROFILES_DIR) + "/Prusa/machine/" + name + ".json";
    if (!boost::filesystem::exists(path))
        SKIP("shipped profile not present in this checkout: " << path);
    DynamicPrintConfig                 config;
    std::map<std::string, std::string> key_values;
    std::string                        reason;
    config.load_from_json(path, ForwardCompatibilitySubstitutionRule::Enable, key_values, reason);
    INFO("profile: " << path << (reason.empty() ? "" : ("  load reason: " + reason)));
    REQUIRE(config.has("machine_start_gcode"));
    return config.opt_string("machine_start_gcode");
}

// A 20 mm cube sliced for the CORE One L with one filament of `type`, printed at `temperature` on the first layer.
static std::string slice_for_core_one_l(const std::string &type, int temperature)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("machine_start_gcode", new ConfigOptionString(shipped_prusa_start_gcode("Prusa CORE One L HF 0.4 nozzle")));
    config.set_key_value("filament_type", new ConfigOptionStrings({type}));
    config.set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts({temperature}));
    config.set_key_value("nozzle_temperature", new ConfigOptionInts({temperature}));
    config.set_deserialize_strict({{"gcode_flavor", "marlin2"}});
    return slice({make_cube(20, 20, 20)}, config);
}

static bool has_text(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

TEST_CASE("The CORE One L levels the bed at a nozzle temperature for the filament type", "[PrusaStartGCode][Profiles]")
{
    // The firmware's and PrusaSlicer's rules: 170 by default, 25 below the print for nylons and PC, 210 for flexibles,
    // and for the high temperature materials 40 below, 310 at most, with PEEK at 330.
    const auto [type, temperature, standby] = GENERATE(table<std::string, int, int>({
        {"PLA", 215, 170},    {"PETG-CF", 250, 170}, {"PCTG", 250, 170},  {"ABS", 255, 170},
        {"PA", 285, 260},     {"PA-CF", 290, 265},   {"PA6-GF", 280, 255}, {"PAHT-CF", 300, 275}, {"PA12-CF", 270, 245},
        {"PC", 275, 250},     {"PC-CF", 280, 255},
        {"PPA-CF", 310, 270}, {"PPA-GF", 300, 260},  {"PPS", 320, 280},   {"PPS-CF", 360, 310},  {"PEI-1010", 400, 310},
        {"PEEK", 420, 330},   {"PEEK-CF", 400, 330}, {"PEKK", 380, 310},
        {"TPU", 230, 210},    {"FLEX", 230, 210},
    }));
    CAPTURE(type, temperature);
    const std::string gcode = slice_for_core_one_l(type, temperature);
    CHECK(has_text(gcode, "M109 R" + std::to_string(standby) + " ; wait for temp\n"));
    CHECK(has_text(gcode, "M109 R" + std::to_string(standby) + " ; wait for MBL temp\n"));
    // Then it heats to the print temperature for the purge line.
    CHECK(has_text(gcode, "M109 S" + std::to_string(temperature) + "\n"));
}

TEST_CASE("The CORE One L retracts a flexible filament further before cleaning the nozzle", "[PrusaStartGCode][Profiles]")
{
    CHECK(has_text(slice_for_core_one_l("TPU", 230), "G1 E-4 F2400 ; retraction\n"));
    CHECK(has_text(slice_for_core_one_l("PLA", 215), "G1 E-2 F2400 ; retraction\n"));
}

TEST_CASE("G-code for Prusa's firmware ends with the firmware's filament names", "[PrusaStartGCode][Profiles]")
{
    // The firmware reads the last filament_type of the file.
    auto last_filament_type = [](const std::string &gcode) {
        const size_t pos = gcode.rfind("; filament_type = ");
        REQUIRE(pos != std::string::npos);
        return gcode.substr(pos, gcode.find('\n', pos) - pos);
    };
    CHECK(last_filament_type(slice_for_core_one_l("PPA-CF", 310)) == "; filament_type = PPA");
    CHECK(last_filament_type(slice_for_core_one_l("TPU", 230)) == "; filament_type = FLEX");
    // The configuration block keeps the slicer's type.
    CHECK(has_text(slice_for_core_one_l("PPA-CF", 310), "; filament_type = PPA-CF\n"));
    CHECK(last_filament_type(slice_for_core_one_l("PLA", 215)) == "; filament_type = PLA");

    // Other firmware gets the type as it is.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("filament_type", new ConfigOptionStrings({"PPA-CF"}));
    CHECK(last_filament_type(slice({make_cube(20, 20, 20)}, config)) == "; filament_type = PPA-CF");
}

// The first line of `gcode` that sets a pressure advance, without its comment and line end.
static std::string first_pressure_advance(const std::string &gcode)
{
    size_t pos = 0;
    while (pos < gcode.size()) {
        const size_t      end  = std::min(gcode.find('\n', pos), gcode.size());
        const std::string line = gcode.substr(pos, end - pos);
        if (line.rfind("M572 S", 0) == 0 || line.rfind("M900 K", 0) == 0) {
            const std::string command = line.substr(0, line.find(';'));
            return command.substr(0, command.find_last_not_of(' ') + 1);
        }
        pos = end + 1;
    }
    return {};
}

TEST_CASE("A filament without its own pressure advance gets Prusa's on the CORE One L", "[PrusaStartGCode][Profiles]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // The CORE One L's nozzles share this start G-code; the printer's notes say which one has a high flow nozzle.
    config.set_key_value("machine_start_gcode", new ConfigOptionString(shipped_prusa_start_gcode("Prusa CORE One L HF 0.4 nozzle")));
    config.set_key_value("printer_notes", new ConfigOptionString("PRINTER_MODEL_COREONE_L\nPG"));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PETG"}));
    config.set_key_value("enable_pressure_advance", new ConfigOptionBools({false}));
    config.set_deserialize_strict({{"gcode_flavor", "marlin2"}});

    SECTION("PrusaSlicer's value for the material and nozzle, after the start G-code")
    {
        const std::string gcode = slice({make_cube(20, 20, 20)}, config);
        CHECK(first_pressure_advance(gcode) == "M572 S0.053");
        CHECK(gcode.find("M572 S0.053") > gcode.find("printer model check"));
    }
    SECTION("a high flow nozzle has its own value")
    {
        config.set_key_value("printer_notes", new ConfigOptionString("PRINTER_MODEL_COREONE_L\nHF_NOZZLE\nPG"));
        CHECK(first_pressure_advance(slice({make_cube(20, 20, 20)}, config)) == "M572 S0.047");
    }
    SECTION("a nozzle set to high flow in the printer settings counts as one")
    {
        config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {int(nvtHighFlow)};
        CHECK(first_pressure_advance(slice({make_cube(20, 20, 20)}, config)) == "M572 S0.047");
    }
    SECTION("a printer profile that sets one at each filament change keeps it")
    {
        config.set_key_value("change_filament_gcode", new ConfigOptionString("M572 S0.05 ; my own"));
        CHECK(!has_text(slice({make_cube(20, 20, 20)}, config), "M572 S0.053"));
    }
    SECTION("other firmware on the same printer sets its own")
    {
        config.set_deserialize_strict({{"gcode_flavor", "klipper"}});
        const std::string gcode = slice({make_cube(20, 20, 20)}, config);
        CHECK(first_pressure_advance(gcode).empty());
        CHECK(!has_text(gcode, "SET_PRESSURE_ADVANCE"));
    }
    SECTION("another nozzle size has its own value")
    {
        config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.6}));
        CHECK(first_pressure_advance(slice({make_cube(20, 20, 20)}, config)) == "M572 S0.032");
    }
    SECTION("the filament's own pressure advance is written instead")
    {
        config.set_key_value("enable_pressure_advance", new ConfigOptionBools({true}));
        config.set_key_value("pressure_advance", new ConfigOptionFloats({0.04}));
        const std::string gcode = slice({make_cube(20, 20, 20)}, config);
        CHECK(first_pressure_advance(gcode) == "M900 K0.04");
        CHECK(!has_text(gcode, "M572 S0.053"));
    }
    SECTION("a filament start G-code that sets one is left alone")
    {
        config.set_key_value("filament_start_gcode", new ConfigOptionStrings({"M572 S0.061 ; Filament gcode"}));
        const std::string gcode = slice({make_cube(20, 20, 20)}, config);
        CHECK(first_pressure_advance(gcode) == "M572 S0.061");
        CHECK(!has_text(gcode, "M572 S0.053"));
    }
}

TEST_CASE("Other firmware gets no pressure advance it was not asked for", "[PrusaStartGCode]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("filament_type", new ConfigOptionStrings({"PETG"}));
    config.set_key_value("enable_pressure_advance", new ConfigOptionBools({false}));
    config.set_deserialize_strict({{"gcode_flavor", "marlin2"}});
    CHECK(first_pressure_advance(slice({make_cube(20, 20, 20)}, config)).empty());
}

// The pressure advance commands of `gcode` in order, each with the tool (T command) that was active before it.
static std::vector<std::pair<int, std::string>> pressure_advance_by_tool(const std::string &gcode)
{
    std::vector<std::pair<int, std::string>> out;
    int                                      tool = 0;
    size_t                                   pos  = 0;
    while (pos < gcode.size()) {
        const size_t      end  = std::min(gcode.find('\n', pos), gcode.size());
        const std::string line = gcode.substr(pos, end - pos);
        if (line.size() >= 2 && line[0] == 'T' && std::isdigit(static_cast<unsigned char>(line[1])))
            tool = std::stoi(line.substr(1));
        else if (line.rfind("M572 S", 0) == 0)
            out.emplace_back(tool, line.substr(0, line.find(' ', 5)));
        pos = end + 1;
    }
    return out;
}

TEST_CASE("Each filament of a print gets Prusa's pressure advance when the printer changes to it", "[PrusaStartGCode]")
{
    // The firmware has one pressure advance for all its tools, so it is set again with every filament.
    // One nozzle and two filaments, as with an MMU3: the walls in PLA, the infill in PETG.
    const bool with_prime_tower = GENERATE(false, true);
    CAPTURE(with_prime_tower);
    auto config = multifilament_config(2, {{"enable_prime_tower", with_prime_tower ? "1" : "0"}, {"gcode_flavor", "marlin2"},
                                           {"sparse_infill_filament", "2"}, {"sparse_infill_density", "20%"},
                                           {"wipe_tower_x", "50"}, {"wipe_tower_y", "50"}}); // inside the 200x200 test bed
    config.set_key_value("machine_start_gcode", new ConfigOptionString("M862.3 P \"MK4S\" ; printer model check\nG28\n"));
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats({0.4}));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PLA", "PETG"}));
    config.set_key_value("enable_pressure_advance", new ConfigOptionBools({false, false}));

    Print print;
    Model model;
    init_print({cube(20)}, print, model, config);
    const auto commands = pressure_advance_by_tool(Slic3r::Test::gcode(print));

    // The cube has many layers with both filaments, so the printer goes back and forth between them.
    int for_pla = 0, for_petg = 0;
    for (const auto &[tool, command] : commands) {
        CAPTURE(tool);
        CHECK(command == (tool == 0 ? "M572 S0.03" : "M572 S0.053"));
        (tool == 0 ? for_pla : for_petg) += 1;
    }
    CHECK(for_pla > 2);
    CHECK(for_petg > 2);
}

TEST_CASE("Each nozzle of a printer gets Prusa's pressure advance for its size", "[PrusaStartGCode]")
{
    const int tool = GENERATE(1, 2);
    CAPTURE(tool);
    // Two nozzles, 0.4 and 0.6; filament 1 prints through the first and filament 2 through the second.
    DynamicPrintConfig config = multifilament_config(2, {
        {"nozzle_diameter", "0.4,0.6"}, {"printer_extruder_id", "1,2"},
        {"printer_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"single_extruder_multi_material", "0"}, {"filament_map", "1,2"}, {"filament_map_mode", "Manual"},
        {"enable_prime_tower", "0"}, {"gcode_flavor", "marlin2"},
    });
    size_flush_to_nozzles(config);
    config.set_key_value("machine_start_gcode", new ConfigOptionString("M862.3 P \"XL\" ; printer model check\nG28\n"));
    config.set_key_value("filament_type", new ConfigOptionStrings({"PETG", "PETG"}));
    config.set_key_value("enable_pressure_advance", new ConfigOptionBools({false, false}));

    const std::string gcode = slice_with_object_overrides({make_cube(20, 20, 20)}, config, {{{"extruder", std::to_string(tool)}}});
    CHECK(first_pressure_advance(gcode) == (tool == 1 ? "M572 S0.053" : "M572 S0.032"));
}
