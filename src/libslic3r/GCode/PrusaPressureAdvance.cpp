#include "PrusaPressureAdvance.hpp"

#include "PrusaFirmware.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace Slic3r::PrusaFirmware {

namespace {

constexpr size_t                           kNozzleCount     = 6;
constexpr std::array<double, kNozzleCount> kNozzleDiameters = {0.25, 0.3, 0.4, 0.5, 0.6, 0.8};
constexpr double                           kNozzleTolerance = 0.005;
constexpr double                           kNone            = -1.; // PrusaSlicer has no profile for that nozzle
constexpr char                             kPressureAdvance = 'S'; // M572 S, with input shaping
constexpr std::string_view                 kModelCheck      = "M862.3";
constexpr std::string_view                 kFeatureCheck    = "M862.6";
constexpr std::string_view                 kInputShaper     = "Input shaper"; // M862.6 P"Input shaper"
constexpr std::string_view                 kMini            = "MINI";
constexpr std::string_view                 kMiniInputShaper = "MINIIS";

struct Row
{
    std::string_view                 models;    // firmware models, separated by spaces
    bool                             high_flow; // nozzle
    char                             parameter; // S of M572 (pressure advance) or K of M900 (linear advance)
    std::string_view                 materials; // the firmware's filament names, separated by spaces
    std::array<double, kNozzleCount> values;    // by kNozzleDiameters
};

constexpr Row kTable[] = {
#include "PrusaPressureAdvanceTable.inc"
};

// Whether `word` is one of the space separated words of `list`.
bool has_word(std::string_view list, std::string_view word)
{
    if (word.empty())
        return false;
    for (size_t begin = 0; begin < list.size();) {
        const size_t end = std::min(list.find(' ', begin), list.size());
        if (list.substr(begin, end - begin) == word)
            return true;
        begin = end + 1;
    }
    return false;
}

// The name the table has for a filament type: the firmware's, without what a type it has no name for is filled with.
std::string material_of(const std::string &filament_type)
{
    const std::string name = filament_name(filament_type);
    return name.substr(0, name.find('-'));
}

std::optional<size_t> nozzle_index(double nozzle_diameter)
{
    for (size_t i = 0; i < kNozzleCount; ++i)
        if (std::abs(kNozzleDiameters[i] - nozzle_diameter) < kNozzleTolerance)
            return i;
    return std::nullopt;
}

std::optional<double> table_value(std::string_view model, bool is_high_flow_nozzle, size_t nozzle, std::string_view material)
{
    for (const Row &row : kTable)
        if (row.high_flow == is_high_flow_nozzle && has_word(row.models, model) && has_word(row.materials, material))
            return row.values[nozzle] == kNone ? std::nullopt : std::optional<double>(row.values[nozzle]);
    return std::nullopt;
}

// The parameter the model's firmware takes, 0 for a model the table does not have.
char parameter_of(std::string_view model)
{
    for (const Row &row : kTable)
        if (has_word(row.models, model))
            return row.parameter;
    return 0;
}

// Whether the text at `at` of `line` is in a comment. A ';' inside a placeholder block before it reads as one too.
bool is_in_comment(std::string_view line, size_t at) { return line.substr(0, at).find(';') != std::string_view::npos; }

// Calls `visit(line)` for each line of `gcode` until it returns true.
template<typename Visit> bool any_line(std::string_view gcode, Visit visit)
{
    for (size_t begin = 0; begin < gcode.size();) {
        const size_t end = std::min(gcode.find('\n', begin), gcode.size());
        if (visit(gcode.substr(begin, end - begin)))
            return true;
        begin = end + 1;
    }
    return false;
}

enum class OwnValue { None, Zero, Set };

// What `gcode` itself does about pressure advance: nothing, turns it off, or sets a value (also one it computes).
OwnValue own_pressure_advance(std::string_view gcode)
{
    constexpr std::array<std::pair<std::string_view, char>, 2> commands = {{{"M572", 'S'}, {"M900", 'K'}}};
    OwnValue   found  = OwnValue::None;
    const bool is_set = any_line(gcode, [&found, &commands](std::string_view line) {
        for (const auto &[command, parameter] : commands)
            for (size_t at = line.find(command); at != std::string_view::npos; at = line.find(command, at + command.size())) {
                if (is_in_comment(line, at))
                    break;
                const std::string_view arguments = line.substr(at + command.size(), line.find(';', at) - at - command.size());
                const size_t           value_at  = arguments.find(parameter);
                if (value_at == std::string_view::npos)
                    break; // M572 W: the smoothing time only
                const std::string text(arguments.substr(value_at + 1));
                char             *parsed = nullptr;
                const double      value  = std::strtod(text.c_str(), &parsed);
                if (parsed == text.c_str() || value != 0.)
                    return true;
                found = OwnValue::Zero;
            }
        return false;
    });
    return is_set ? OwnValue::Set : found;
}

} // namespace

std::string firmware_model(const std::string &machine_start_gcode)
{
    std::string model;
    bool        has_input_shaper = false;
    any_line(machine_start_gcode, [&model, &has_input_shaper](std::string_view line) {
        const size_t check = line.find(kModelCheck);
        if (model.empty() && check != std::string_view::npos && !is_in_comment(line, check)) {
            const size_t open  = line.find('"', check);
            const size_t close = open == std::string_view::npos ? open : line.find('"', open + 1);
            if (close != std::string_view::npos)
                model = std::string(line.substr(open + 1, close - open - 1));
        }
        const size_t feature = line.find(kFeatureCheck);
        if (feature != std::string_view::npos && !is_in_comment(line, feature) &&
            line.find(kInputShaper, feature) != std::string_view::npos)
            has_input_shaper = true;
        return false;
    });
    return model == kMini && has_input_shaper ? std::string(kMiniInputShaper) : model;
}

std::optional<double> pressure_advance(const std::string &model, bool is_high_flow_nozzle, double nozzle_diameter,
                                       const std::string &filament_type)
{
    const std::optional<size_t> nozzle = nozzle_index(nozzle_diameter);
    if (!nozzle)
        return std::nullopt;
    const std::string           material = material_of(filament_type);
    const std::optional<double> value    = table_value(model, is_high_flow_nozzle, *nozzle, material);
    return value ? value : table_value(model, !is_high_flow_nozzle, *nozzle, material);
}

std::string pressure_advance_line(const PrinterGCode &printer, const std::string &filament_start_gcode,
                                  bool is_high_flow_nozzle, double nozzle_diameter, const std::string &filament_type)
{
    const std::string model     = firmware_model(printer.start);
    const char        parameter = parameter_of(model);
    if (parameter == 0 || own_pressure_advance(printer.start) == OwnValue::Set ||
        own_pressure_advance(printer.filament_change) == OwnValue::Set ||
        own_pressure_advance(filament_start_gcode) != OwnValue::None)
        return {};
    const std::optional<double> value = pressure_advance(model, is_high_flow_nozzle, nozzle_diameter, filament_type);
    // The type goes into a comment: nothing in it may end the line.
    std::string type = filament_type;
    std::replace_if(type.begin(), type.end(), [](unsigned char c) { return std::iscntrl(c) != 0; }, ' ');
    const bool         is_pressure_advance = parameter == kPressureAdvance;
    const char        *name                = is_pressure_advance ? "pressure advance" : "linear advance";
    std::ostringstream line;
    line << (is_pressure_advance ? "M572 S" : "M900 K") << std::setprecision(4) << value.value_or(0.) << " ; ";
    if (value)
        line << name << " of Prusa's profiles for " << type;
    else
        line << "Prusa's profiles have no " << name << " for " << type;
    line << '\n';
    return line.str();
}

} // namespace Slic3r::PrusaFirmware
