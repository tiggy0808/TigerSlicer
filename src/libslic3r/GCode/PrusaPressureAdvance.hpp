// TigerSlicer: the pressure advance PrusaSlicer's filament profiles set on Prusa's printers.
//
// Prusa's firmware stores no pressure advance: it starts at 0 and the printer profiles reset it to 0 after a print.
// PrusaSlicer sets it from each filament profile's start G-code, with a value for the printer, nozzle and material.
// TigerSlicer's filaments are one per material for every printer and carry no such G-code, so a filament whose
// "Enable pressure advance" is off would print without any. The values are in PrusaPressureAdvanceTable.inc.
#ifndef slic3r_GCode_PrusaPressureAdvance_hpp_
#define slic3r_GCode_PrusaPressureAdvance_hpp_

#include <optional>
#include <string>

namespace Slic3r::PrusaFirmware {

// In the notes of Prusa's printer profiles with a high flow nozzle, as in PrusaSlicer's.
inline constexpr const char *kHighFlowNozzleNote = "HF_NOZZLE";

// The printer model the start G-code has the firmware check (M862.3): "COREONEL", "MK4S", "XL". A MINI whose start
// G-code also asks for input shaping is "MINIIS", as its values differ. Empty when there is no such check.
std::string firmware_model(const std::string &machine_start_gcode);

// The pressure advance of PrusaSlicer's profiles for a filament type on a printer model and nozzle. Where PrusaSlicer
// has a value for only one kind of nozzle, standard or high flow, the other kind gets it too. No value when
// PrusaSlicer has no profile for that combination.
std::optional<double> pressure_advance(const std::string &model, bool is_high_flow_nozzle, double nozzle_diameter,
                                       const std::string &filament_type);

// The printer's G-code that runs before a filament's own: at the start of the print and at a filament change.
struct PrinterGCode
{
    const std::string &start;
    const std::string &filament_change;
};

// The G-code line that sets it, for where the slicer would write a filament's own pressure advance: M572 S, or
// M900 K on the printers without input shaping. A type or nozzle PrusaSlicer has no value for gets 0, which is what
// its profiles write for a nozzle they do not list, and what stops the previous filament's value from staying on.
// Empty when the printer is not one of Prusa's, when the printer's G-code sets a pressure advance other than 0,
// or when the filament's start G-code sets one itself (a filament profile imported from PrusaSlicer).
std::string pressure_advance_line(const PrinterGCode &printer, const std::string &filament_start_gcode,
                                  bool is_high_flow_nozzle, double nozzle_diameter, const std::string &filament_type);

} // namespace Slic3r::PrusaFirmware

#endif // slic3r_GCode_PrusaPressureAdvance_hpp_
