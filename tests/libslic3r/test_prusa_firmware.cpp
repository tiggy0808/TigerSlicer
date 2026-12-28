#include <catch2/catch_all.hpp>

#include "libslic3r/GCode/PrusaFirmware.hpp"
#include "libslic3r/GCode/PrusaPressureAdvance.hpp"

using namespace Slic3r;

TEST_CASE("Filament types get the names Prusa's firmware has for them", "[PrusaFirmware]")
{
    const auto [type, name] = GENERATE(table<std::string, std::string>({
        // The firmware's own names stay.
        {"PLA", "PLA"}, {"PETG", "PETG"}, {"PA", "PA"}, {"PC", "PC"}, {"PPS", "PPS"}, {"FLEX", "FLEX"}, {"PVA", "PVA"},
        // Filled and blended types are their base polymer.
        {"PPA-CF", "PPA"}, {"PPA-GF", "PPA"}, {"PPS-CF", "PPS"}, {"PETG-CF", "PETG"}, {"PLA-AERO", "PLA"}, {"ABS-GF", "ABS"},
        {"PC-ABS", "PC"}, {"PC-CF", "PC"}, {"PP-GF", "PP"},
        // Every nylon is PA.
        {"PA-CF", "PA"}, {"PA6", "PA"}, {"PA6-CF", "PA"}, {"PA11-CF", "PA"}, {"PA12-GF", "PA"}, {"PAHT-CF", "PA"},
        // Flexibles are FLEX.
        {"TPU", "FLEX"}, {"TPU-AMS", "FLEX"}, {"TPE", "FLEX"},
        // No firmware name: unchanged, for a filament added to the printer under that name.
        {"PCTG", "PCTG"}, {"PEEK-CF", "PEEK-CF"}, {"PET-CF", "PET-CF"}, {"PPSU", "PPSU"}, {"TPI", "TPI"}, {"PE-CF", "PE-CF"},
        {"", ""},
    }));
    CAPTURE(type);
    CHECK(PrusaFirmware::filament_name(type) == name);
}

TEST_CASE("The firmware's filament type line is only written when it is needed", "[PrusaFirmware]")
{
    const std::string prusa = "M17\nM862.3 P \"COREONEL\" ; printer model check\nG28\n";
    const std::string other = "G28\nG29\n";

    CHECK(PrusaFirmware::is_prusa_start_gcode(prusa));
    CHECK(!PrusaFirmware::is_prusa_start_gcode(other));

    CHECK(PrusaFirmware::filament_type_line(prusa, {"PPA-CF"}) == "; filament_type = PPA\n");
    // One name per filament, in the project's order, as the firmware assigns them to its tools.
    CHECK(PrusaFirmware::filament_type_line(prusa, {"PLA", "PA6-CF", "TPU"}) == "; filament_type = PLA;PA;FLEX\n");
    // Nothing to rename.
    CHECK(PrusaFirmware::filament_type_line(prusa, {"PLA", "PETG"}).empty());
    CHECK(PrusaFirmware::filament_type_line(prusa, {}).empty());
    // Other firmware reads the type as it is.
    CHECK(PrusaFirmware::filament_type_line(other, {"PPA-CF"}).empty());
}

static const std::string kCoreOneL = "M17\nM862.3 P \"COREONEL\" ; printer model check\nM862.6 P\"Input shaper\" ; FW feature check\nG28\n";

TEST_CASE("The firmware's printer model is read from the start G-code", "[PrusaFirmware]")
{
    CHECK(PrusaFirmware::firmware_model(kCoreOneL) == "COREONEL");
    CHECK(PrusaFirmware::firmware_model("M862.3 P \"MK3.5\" ; printer model check\n") == "MK3.5");
    CHECK(PrusaFirmware::firmware_model("M862.3 P\"XL\"\n") == "XL");
    // The MINI has two sets of values: with input shaping it takes much more pressure advance.
    CHECK(PrusaFirmware::firmware_model("M862.3 P \"MINI\" ; printer model check\n") == "MINI");
    CHECK(PrusaFirmware::firmware_model("M862.3 P \"MINI\"\nM862.6 P\"Input shaper\" ; FW feature check\n") == "MINIIS");
    CHECK(PrusaFirmware::firmware_model("G28\nG29\n").empty());
    CHECK(PrusaFirmware::firmware_model("M862.3 P\n").empty());
    // A check in a comment is not one.
    CHECK(PrusaFirmware::firmware_model("; M862.3 P \"MK4\" was the old printer\nM862.3 P \"MK4S\"\n") == "MK4S");
    CHECK(PrusaFirmware::firmware_model("G28 ; M862.3 P \"MK4\"\n").empty());
    CHECK(PrusaFirmware::firmware_model("M862.3 P \"MINI\"\n; M862.6 P\"Input shaper\" needs newer firmware\n") == "MINI");
    CHECK(PrusaFirmware::firmware_model("M862.3 P \"MINI\" ; no Input shaper on this one\n") == "MINI");
}

TEST_CASE("A filament type gets the pressure advance of PrusaSlicer's profiles", "[PrusaFirmware]")
{
    // Values of PrusaSlicer's PrusaResearch profiles (the Generic profile of the type where there is one).
    const auto [model, high_flow, nozzle, type, expected] = GENERATE(table<std::string, bool, double, std::string, double>({
        {"COREONEL", false, 0.4, "PLA", 0.03},     {"COREONEL", false, 0.4, "PETG", 0.053},  {"COREONEL", false, 0.4, "ABS", 0.02},
        {"COREONEL", false, 0.6, "PETG", 0.032},   {"COREONEL", false, 0.25, "PLA", 0.1},    {"COREONEL", false, 0.8, "ASA", 0.01},
        // A high flow nozzle has its own values.
        {"COREONEL", true, 0.4, "PETG", 0.047},    {"COREONEL", true, 0.6, "ABS", 0.015},
        // Filled and numbered types are their base material, flexibles get none.
        {"COREONEL", false, 0.4, "PLA-CF", 0.03},  {"COREONEL", false, 0.4, "PA6-CF", 0.05}, {"COREONEL", false, 0.4, "PCTG-CF", 0.053},
        {"COREONEL", false, 0.4, "TPU", 0.},       {"COREONEL", false, 0.4, "PC", 0.05},
        // The high temperature materials have profiles for the standard nozzle only: a high flow one gets those.
        {"COREONEL", false, 0.4, "PPA-CF", 0.02},  {"COREONEL", true, 0.4, "PPA-CF", 0.02},  {"COREONE", false, 0.6, "PPS", 0.012},
        // Each printer has its own.
        {"COREONE", false, 0.4, "PETG", 0.053},    {"MK4S", true, 0.4, "PLA", 0.03},         {"MK4", false, 0.4, "PLA", 0.036},
        {"XL", false, 0.6, "PLA", 0.022},          {"MK3.5", false, 0.4, "PETG", 0.052},     {"MINIIS", false, 0.4, "PLA", 0.27},
        {"MINIIS", false, 0.6, "PETG", 0.22},      {"COREONEINDX", true, 0.4, "PETG", 0.047},
        // The INDX has high flow nozzles from 0.4 up and its profiles only have those: a nozzle set to standard gets them.
        {"COREONEINDX", false, 0.4, "PETG", 0.047},
        // Linear advance on the printers without input shaping.
        {"MINI", false, 0.4, "PLA", 0.2},          {"MK3S", false, 0.4, "PLA", 0.05},        {"MK3S", false, 0.6, "PETG", 0.04},
    }));
    CAPTURE(model, high_flow, nozzle, type);
    const std::optional<double> value = PrusaFirmware::pressure_advance(model, high_flow, nozzle, type);
    REQUIRE(value.has_value());
    CHECK_THAT(*value, Catch::Matchers::WithinAbs(expected, 1e-9));
}

TEST_CASE("There is no pressure advance where PrusaSlicer has no profile", "[PrusaFirmware]")
{
    // A material, a nozzle and a printer it has none for.
    CHECK(!PrusaFirmware::pressure_advance("COREONEL", false, 0.4, "PEI").has_value());
    CHECK(!PrusaFirmware::pressure_advance("COREONEL", false, 1.0, "PLA").has_value());
    CHECK(!PrusaFirmware::pressure_advance("COREONEL", false, 0.5, "PPA").has_value());
    CHECK(!PrusaFirmware::pressure_advance("iX", false, 0.4, "PLA").has_value());
    CHECK(!PrusaFirmware::pressure_advance("", false, 0.4, "PLA").has_value());
    CHECK(!PrusaFirmware::pressure_advance("COREONEL", false, 0.4, "").has_value());
    // A model's name is not matched by a part of it.
    CHECK(!PrusaFirmware::pressure_advance("CORE", false, 0.4, "PLA").has_value());
    CHECK(!PrusaFirmware::pressure_advance("COREONEL", false, 0.4, "PL").has_value());
}

TEST_CASE("The pressure advance line is written for Prusa's firmware only", "[PrusaFirmware]")
{
    auto starts_with = [](const std::string &text, const std::string &prefix) { return text.compare(0, prefix.size(), prefix) == 0; };

    const std::string petg = PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "", false, 0.4, "PETG");
    CHECK(starts_with(petg, "M572 S0.053 ;"));
    CHECK(petg.back() == '\n');
    CHECK(starts_with(PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "", true, 0.4, "PETG"), "M572 S0.047 ;"));
    // The printers without input shaping take linear advance.
    CHECK(starts_with(PrusaFirmware::pressure_advance_line({"M862.3 P \"MK3S\"\n", ""}, "", false, 0.4, "PLA"), "M900 K0.05 ;"));
    // No value: off, so that the filament before it does not leave its own on.
    CHECK(starts_with(PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "", false, 0.4, "PEI"), "M572 S0 ;"));
    CHECK(starts_with(PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "", false, 0.4, "TPU"), "M572 S0 ;"));
    CHECK(starts_with(PrusaFirmware::pressure_advance_line({"M862.3 P \"MINI\"\n", ""}, "", false, 1.0, "PLA"), "M900 K0 ;"));

    // Other firmware, and a Prusa printer PrusaSlicer has no values for.
    CHECK(PrusaFirmware::pressure_advance_line({"G28\nG29\n", ""}, "", false, 0.4, "PETG").empty());
    CHECK(PrusaFirmware::pressure_advance_line({"M862.3 P \"iX\"\n", ""}, "", false, 0.4, "PETG").empty());
}

TEST_CASE("G-code that sets a pressure advance itself keeps it", "[PrusaFirmware]")
{
    // A filament profile from PrusaSlicer: any value of its own, also 0.
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "M572 S0.04 ; Filament gcode\n", false, 0.4, "PETG").empty());
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "M900 K0 ; Filament gcode\n", false, 0.4, "PETG").empty());
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "M572 S{if nozzle_diameter[0]==0.4}0.036{else}0{endif}\n", false, 0.4, "PLA").empty());
    CHECK(!PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "M142 S36 ; set heatbreak target temp\n", false, 0.4, "PETG").empty());
    CHECK(!PrusaFirmware::pressure_advance_line({kCoreOneL, ""}, "; M572 S0.04 was too much\n", false, 0.4, "PETG").empty());

    // The printer's start G-code: a value of its own, but not the reset to 0 or the smoothing time the profiles have.
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL + "M572 S0.045\n", ""}, "", false, 0.4, "PETG").empty());
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL + "M900 K[my_value]\n", ""}, "", false, 0.4, "PETG").empty());
    CHECK(!PrusaFirmware::pressure_advance_line({kCoreOneL + "M572 S0.0 ; Disable PressureAdvance\n", ""}, "", false, 0.4, "PETG").empty());
    CHECK(!PrusaFirmware::pressure_advance_line({kCoreOneL + "M572 W0.06 ; set smooth time\n", ""}, "", false, 0.4, "PETG").empty());
    CHECK(!PrusaFirmware::pressure_advance_line({kCoreOneL + "G92 E0 ; M572 S0.045\n", ""}, "", false, 0.4, "PETG").empty());
    // Any of several on a line counts.
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL + "{if is_abs}M572 S0{else}M572 S0.04{endif}\n", ""}, "", false, 0.4, "PETG").empty());

    // The printer's filament change G-code runs before each filament too.
    CHECK(PrusaFirmware::pressure_advance_line({kCoreOneL, "M572 S0.05\n"}, "", false, 0.4, "PETG").empty());
    CHECK(!PrusaFirmware::pressure_advance_line({kCoreOneL, "M572 S0.0 ; Disable PressureAdvance\n"}, "", false, 0.4, "PETG").empty());
}
