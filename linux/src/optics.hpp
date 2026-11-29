#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <glib.h>
#include <json-glib/json-glib.h>
#include <string>
#include <vector>

namespace cineview {

namespace fs = std::filesystem;

struct SensorProfile {
    std::string id;
    std::string manufacturer;
    std::string name;
    double width_mm = 27.99;
    double height_mm = 19.22;
    std::string resolution = "4608x3164";
    int base_iso = 800;
    std::string format = "Super 35 Open Gate";
    bool custom = false;
};

struct LensProfile {
    std::string id;
    std::string series;
    std::string name;
    double focal_length_mm = 35.0;
    std::string max_t_stop = "T1.8";
    double squeeze = 1.0;
    bool custom = false;
};

struct AspectPreset {
    std::string id;
    std::string label;
    double ratio; // width / height; <= 0 means sensor native
};

enum class GridMode {
    None = 0,
    RuleOfThirds,
    Crosshair,
    GoldenRatio,
    Diagonals,
    SafeZones
};

struct ExposureSettings {
    std::string t_stop = "T2.8";
    std::string shutter = "180° (1/48s)";
    int iso = 800;
    int white_balance_k = 5600;
};

struct FramingConfig {
    SensorProfile sensor;
    LensProfile lens;
    bool open_gate = false;
    double aspect_ratio = 2.39;
    std::string aspect_label = "2.39:1 Scope";
    double device_focal_35mm = 26.0; // calibrated device main camera 35mm-eq focal length
    bool surround_context = true;    // show wider area around frame lines
    double mask_opacity = 0.68;      // opacity outside frame lines
    GridMode grid_mode = GridMode::RuleOfThirds;
};

struct FramingResult {
    double eff_gate_w_mm = 0.0;
    double eff_gate_h_mm = 0.0;
    double active_w_mm = 0.0;
    double active_h_mm = 0.0;
    double active_aspect = 1.7777;
    double guide_aspect = 2.39;
    double hfov_deg = 0.0;
    double vfov_deg = 0.0;
    double equiv_35mm = 35.0;
    double crop_factor_k = 1.0; // target_tan_h / device_tan_h
    bool is_virtual_wide = false;

    // Normalized size of the active cinema frame within the device camera image
    // When <= 1.0: crops inside the device frame. When > 1.0: virtual wide scale-down.
    double frame_norm_w = 1.0;
    double frame_norm_h = 1.0;

    // Inscribed aspect guide box inside the active frame (differs when open_gate == true)
    double guide_rel_w = 1.0;
    double guide_rel_h = 1.0;
};

inline std::vector<AspectPreset> default_aspect_presets() {
    return {
        {"2.39", "2.39:1 Scope", 2.39},
        {"2.35", "2.35:1 Cinemascope", 2.35},
        {"2.00", "2.00:1 Univisium", 2.00},
        {"1.85", "1.85:1 DCI Flat", 1.85},
        {"1.78", "16:9 HD/UHD", 16.0 / 9.0},
        {"1.66", "1.66:1 European Wide", 1.66},
        {"1.50", "3:2 VistaVision", 1.50},
        {"1.33", "4:3 Academy/TV", 4.0 / 3.0},
        {"1.00", "1:1 Square", 1.0},
        {"0.56", "9:16 Vertical", 9.0 / 16.0},
    };
}

inline FramingResult compute_framing(const FramingConfig& cfg, double device_cam_aspect) {
    FramingResult res;
    constexpr double kPi = 3.14159265358979323846;

    double squeeze = std::max(1.0, cfg.lens.squeeze);
    double focal = std::max(1.0, cfg.lens.focal_length_mm);
    double dev_f35 = std::max(8.0, cfg.device_focal_35mm);
    double cam_ar = (device_cam_aspect > 0.1) ? device_cam_aspect : (16.0 / 9.0);

    // Effective desqueezed sensor gate
    res.eff_gate_w_mm = std::max(1.0, cfg.sensor.width_mm) * squeeze;
    res.eff_gate_h_mm = std::max(1.0, cfg.sensor.height_mm);
    double gate_ar = res.eff_gate_w_mm / res.eff_gate_h_mm;

    double target_ar = (cfg.aspect_ratio > 0.05) ? cfg.aspect_ratio : gate_ar;
    res.guide_aspect = target_ar;

    // Inscribe target_ar inside effective sensor gate
    double inscribed_w = res.eff_gate_w_mm;
    double inscribed_h = res.eff_gate_h_mm;
    if (target_ar >= gate_ar) {
        inscribed_w = res.eff_gate_w_mm;
        inscribed_h = res.eff_gate_w_mm / target_ar;
    } else {
        inscribed_h = res.eff_gate_h_mm;
        inscribed_w = res.eff_gate_h_mm * target_ar;
    }

    if (cfg.open_gate) {
        res.active_w_mm = res.eff_gate_w_mm;
        res.active_h_mm = res.eff_gate_h_mm;
        res.guide_rel_w = inscribed_w / res.active_w_mm;
        res.guide_rel_h = inscribed_h / res.active_h_mm;
    } else {
        res.active_w_mm = inscribed_w;
        res.active_h_mm = inscribed_h;
        res.guide_rel_w = 1.0;
        res.guide_rel_h = 1.0;
    }

    res.active_aspect = res.active_w_mm / res.active_h_mm;

    double tan_target_h = res.active_w_mm / (2.0 * focal);
    double tan_target_v = res.active_h_mm / (2.0 * focal);
    res.hfov_deg = 2.0 * std::atan(tan_target_h) * (180.0 / kPi);
    res.vfov_deg = 2.0 * std::atan(tan_target_v) * (180.0 / kPi);
    res.equiv_35mm = 36.0 * (focal / res.active_w_mm);

    double tan_dev_h = 36.0 / (2.0 * dev_f35);
    res.crop_factor_k = tan_target_h / tan_dev_h;

    // Convert horizontal crop k into normalized width & height on the device camera feed
    double norm_w = res.crop_factor_k;
    double norm_h = norm_w * (cam_ar / res.active_aspect);

    res.is_virtual_wide = (norm_w > 1.0001 || norm_h > 1.0001);
    res.frame_norm_w = norm_w;
    res.frame_norm_h = norm_h;

    return res;
}

inline std::string find_data_dir(const char* argv0 = nullptr) {
    std::vector<fs::path> candidates;
    if (const char* env = std::getenv("CINEVIEW_DATA_DIR")) {
        if (*env) candidates.emplace_back(env);
    }
    if (argv0 && *argv0) {
        std::error_code ec;
        fs::path exe = fs::weakly_canonical(fs::path(argv0), ec);
        if (!ec) {
            auto dir = exe.parent_path();
            candidates.push_back(dir / "shared");
            candidates.push_back(dir / "../share/cineview");
            candidates.push_back(dir / "../../shared");
        }
    }
    candidates.emplace_back("./shared");
    candidates.emplace_back("../shared");
    candidates.emplace_back("/app/share/cineview");
    candidates.emplace_back("/usr/share/cineview");
    candidates.emplace_back("/usr/local/share/cineview");

    for (const auto& c : candidates) {
        std::error_code ec;
        if (fs::exists(c / "sensors.json", ec) && fs::exists(c / "lenses.json", ec)) {
            return c.string();
        }
    }
    return "./shared";
}

inline fs::path user_config_dir() {
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    fs::path base;
    if (xdg && *xdg) {
        base = fs::path(xdg);
    } else if (const char* home = std::getenv("HOME")) {
        base = fs::path(home) / ".config";
    } else {
        base = fs::temp_directory_path();
    }
    return base / "cineview";
}

inline std::string json_obj_str(JsonObject* obj, const char* key, const std::string& def = "") {
    if (!json_object_has_member(obj, key)) return def;
    JsonNode* node = json_object_get_member(obj, key);
    if (!node || JSON_NODE_HOLDS_NULL(node)) return def;
    const char* s = json_node_get_string(node);
    return s ? std::string(s) : def;
}

inline double json_obj_double(JsonObject* obj, const char* key, double def = 0.0) {
    if (!json_object_has_member(obj, key)) return def;
    return json_object_get_double_member(obj, key);
}

inline int json_obj_int(JsonObject* obj, const char* key, int def = 0) {
    if (!json_object_has_member(obj, key)) return def;
    return static_cast<int>(json_object_get_int_member(obj, key));
}

inline bool json_obj_bool(JsonObject* obj, const char* key, bool def = false) {
    if (!json_object_has_member(obj, key)) return def;
    return json_object_get_boolean_member(obj, key) != FALSE;
}

inline std::vector<SensorProfile> load_sensors_json(const std::string& path) {
    std::vector<SensorProfile> out;
    JsonParser* parser = json_parser_new();
    GError* err = nullptr;
    if (json_parser_load_from_file(parser, path.c_str(), &err)) {
        JsonNode* root = json_parser_get_root(parser);
        if (root && JSON_NODE_HOLDS_ARRAY(root)) {
            JsonArray* arr = json_node_get_array(root);
            guint len = json_array_get_length(arr);
            for (guint i = 0; i < len; ++i) {
                JsonObject* obj = json_array_get_object_element(arr, i);
                if (!obj) continue;
                SensorProfile s;
                s.id = json_obj_str(obj, "id");
                s.manufacturer = json_obj_str(obj, "manufacturer");
                s.name = json_obj_str(obj, "name");
                s.width_mm = json_obj_double(obj, "width_mm", 27.99);
                s.height_mm = json_obj_double(obj, "height_mm", 19.22);
                s.resolution = json_obj_str(obj, "resolution", "4K");
                s.base_iso = json_obj_int(obj, "base_iso", 800);
                s.format = json_obj_str(obj, "format");
                s.custom = json_obj_bool(obj, "custom", false);
                if (!s.name.empty()) out.push_back(std::move(s));
            }
        }
    }
    if (err) g_error_free(err);
    g_object_unref(parser);
    return out;
}

inline std::vector<LensProfile> load_lenses_json(const std::string& path, bool mark_custom = false) {
    std::vector<LensProfile> out;
    std::error_code ec;
    if (!fs::exists(path, ec)) return out;

    JsonParser* parser = json_parser_new();
    GError* err = nullptr;
    if (json_parser_load_from_file(parser, path.c_str(), &err)) {
        JsonNode* root = json_parser_get_root(parser);
        if (root && JSON_NODE_HOLDS_ARRAY(root)) {
            JsonArray* arr = json_node_get_array(root);
            guint len = json_array_get_length(arr);
            for (guint i = 0; i < len; ++i) {
                JsonObject* obj = json_array_get_object_element(arr, i);
                if (!obj) continue;
                LensProfile l;
                l.id = json_obj_str(obj, "id");
                l.series = json_obj_str(obj, "series", "Custom");
                l.name = json_obj_str(obj, "name");
                l.focal_length_mm = json_obj_double(obj, "focal_length_mm", 35.0);
                l.max_t_stop = json_obj_str(obj, "max_t_stop", "T2.0");
                l.squeeze = json_obj_double(obj, "squeeze", 1.0);
                l.custom = mark_custom || json_obj_bool(obj, "custom", false);
                if (!l.name.empty()) out.push_back(std::move(l));
            }
        }
    }
    if (err) g_error_free(err);
    g_object_unref(parser);
    return out;
}

inline bool save_custom_lenses_json(const std::vector<LensProfile>& all_lenses,
                                    const fs::path& target_path = user_config_dir() / "custom_lenses.json") {
    std::error_code ec;
    fs::create_directories(target_path.parent_path(), ec);

    JsonBuilder* builder = json_builder_new();
    json_builder_begin_array(builder);
    for (const auto& l : all_lenses) {
        if (!l.custom) continue;
        json_builder_begin_object(builder);
        json_builder_set_member_name(builder, "id");
        json_builder_add_string_value(builder, l.id.c_str());
        json_builder_set_member_name(builder, "series");
        json_builder_add_string_value(builder, l.series.c_str());
        json_builder_set_member_name(builder, "name");
        json_builder_add_string_value(builder, l.name.c_str());
        json_builder_set_member_name(builder, "focal_length_mm");
        json_builder_add_double_value(builder, l.focal_length_mm);
        json_builder_set_member_name(builder, "max_t_stop");
        json_builder_add_string_value(builder, l.max_t_stop.c_str());
        json_builder_set_member_name(builder, "squeeze");
        json_builder_add_double_value(builder, l.squeeze);
        json_builder_set_member_name(builder, "custom");
        json_builder_add_boolean_value(builder, TRUE);
        json_builder_end_object(builder);
    }
    json_builder_end_array(builder);

    JsonNode* root = json_builder_get_root(builder);
    JsonGenerator* gen = json_generator_new();
    json_generator_set_pretty(gen, TRUE);
    json_generator_set_root(gen, root);

    GError* err = nullptr;
    gboolean ok = json_generator_to_file(gen, target_path.c_str(), &err);
    if (err) g_error_free(err);

    g_object_unref(gen);
    json_node_unref(root);
    g_object_unref(builder);
    return ok != FALSE;
}

} // namespace cineview
