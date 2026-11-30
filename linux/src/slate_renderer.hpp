#pragma once

#include "camera_gst.hpp"
#include "cube_lut.hpp"
#include "optics.hpp"

#include <algorithm>
#include <cairo/cairo.h>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <pango/pangocairo.h>
#include <sstream>
#include <string>
#include <vector>

namespace cineview {

struct ShotMetadata {
    std::string shot_name = "SC01_SH01";
    std::string scene_note = "";
    FramingConfig framing;
    FramingResult result;
    ExposureSettings exposure;
    std::string lut_name = "None";
    bool lut_applied_to_photo = true;
    float lut_intensity = 1.0f;
    std::string device_name;
    std::string device_camera_name;
    std::string timestamp_str;
};

inline std::string current_timestamp_pretty() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_local{};
    localtime_r(&tt, &tm_local);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_local);
    return std::string(buf);
}

inline std::string current_timestamp_slug() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm_local{};
    localtime_r(&tt, &tm_local);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm_local);
    return std::string(buf);
}

inline std::string sanitize_filename(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(static_cast<char>(c));
        else if (c == ' ' || c == '/') out.push_back('_');
    }
    return out.empty() ? "UNTITLED_SHOT" : out;
}

inline std::filesystem::path default_pictures_dir() {
    const char* xdg_pic = std::getenv("XDG_PICTURES_DIR");
    std::filesystem::path base;
    if (xdg_pic && *xdg_pic) {
        base = std::filesystem::path(xdg_pic);
    } else if (const char* home = std::getenv("HOME")) {
        base = std::filesystem::path(home) / "Pictures";
    } else {
        base = std::filesystem::temp_directory_path();
    }
    return base / "Cineview";
}

class SlateRenderer {
public:
    static bool render_reference_shot(const VideoFrame& frame,
                                      const ShotMetadata& meta,
                                      const CubeLUT* lut,
                                      const std::string& output_png_path) {
        if (frame.width <= 0 || frame.height <= 0 || frame.rgba.empty()) return false;

        // Determine output photo dimensions matching target framing aspect
        const int target_long_edge = 1920;
        double ar = std::max(0.25, meta.result.active_aspect);
        int out_w = (ar >= 1.0) ? target_long_edge : static_cast<int>(std::round(target_long_edge * ar));
        int out_h = (ar >= 1.0) ? static_cast<int>(std::round(target_long_edge / ar)) : target_long_edge;
        out_w = std::max(640, out_w);
        out_h = std::max(360, out_h);

        // Footer slate bar height below the framed image
        const int footer_h = std::max(152, static_cast<int>(std::round(out_h * 0.175)));
        const int total_h = out_h + footer_h;

        cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, out_w, total_h);
        cairo_t* cr = cairo_create(surface);

        // Background fill
        cairo_set_source_rgb(cr, 0.04, 0.05, 0.06);
        cairo_paint(cr);

        // Prepare resampled & LUT-graded image buffer for the frame area (out_w x out_h)
        std::vector<uint8_t> argb(static_cast<size_t>(out_w) * out_h * 4);
        const double nw = meta.result.frame_norm_w;
        const double nh = meta.result.frame_norm_h;

        const bool apply_lut = (meta.lut_applied_to_photo && lut && lut->valid && meta.lut_intensity > 0.001f);

        for (int y = 0; y < out_h; ++y) {
            double v = (static_cast<double>(y) + 0.5) / static_cast<double>(out_h);
            double src_ny = 0.5 + (v - 0.5) * nh;
            for (int x = 0; x < out_w; ++x) {
                double u = (static_cast<double>(x) + 0.5) / static_cast<double>(out_w);
                double src_nx = 0.5 + (u - 0.5) * nw;

                uint8_t r8 = 12, g8 = 14, b8 = 18;
                if (src_nx >= 0.0 && src_nx <= 1.0 && src_ny >= 0.0 && src_ny <= 1.0) {
                    double fx = std::clamp(src_nx * (frame.width - 1), 0.0, static_cast<double>(frame.width - 1));
                    double fy = std::clamp(src_ny * (frame.height - 1), 0.0, static_cast<double>(frame.height - 1));
                    int x0 = static_cast<int>(fx);
                    int y0 = static_cast<int>(fy);
                    int x1 = std::min(x0 + 1, frame.width - 1);
                    int y1 = std::min(y0 + 1, frame.height - 1);
                    float tx = static_cast<float>(fx - x0);
                    float ty = static_cast<float>(fy - y0);

                    auto sample_ch = [&](int ch) -> float {
                        float c00 = frame.rgba[(static_cast<size_t>(y0) * frame.width + x0) * 4 + ch] / 255.0f;
                        float c10 = frame.rgba[(static_cast<size_t>(y0) * frame.width + x1) * 4 + ch] / 255.0f;
                        float c01 = frame.rgba[(static_cast<size_t>(y1) * frame.width + x0) * 4 + ch] / 255.0f;
                        float c11 = frame.rgba[(static_cast<size_t>(y1) * frame.width + x1) * 4 + ch] / 255.0f;
                        float top = c00 + (c10 - c00) * tx;
                        float bot = c01 + (c11 - c01) * tx;
                        return top + (bot - top) * ty;
                    };

                    float rf = sample_ch(0);
                    float gf = sample_ch(1);
                    float bf = sample_ch(2);
                    if (apply_lut) {
                        lut->apply_rgb(rf, gf, bf, meta.lut_intensity);
                    }
                    r8 = static_cast<uint8_t>(std::clamp(rf, 0.0f, 1.0f) * 255.0f + 0.5f);
                    g8 = static_cast<uint8_t>(std::clamp(gf, 0.0f, 1.0f) * 255.0f + 0.5f);
                    b8 = static_cast<uint8_t>(std::clamp(bf, 0.0f, 1.0f) * 255.0f + 0.5f);
                }

                // Cairo ARGB32 on little-endian x86_64 is BGRA in memory
                size_t idx = (static_cast<size_t>(y) * out_w + x) * 4;
                argb[idx + 0] = b8;
                argb[idx + 1] = g8;
                argb[idx + 2] = r8;
                argb[idx + 3] = 255;
            }
        }

        cairo_surface_t* img_surf = cairo_image_surface_create_for_data(
            argb.data(), CAIRO_FORMAT_ARGB32, out_w, out_h, out_w * 4);
        cairo_set_source_surface(cr, img_surf, 0, 0);
        cairo_paint(cr);
        cairo_surface_destroy(img_surf);

        // If Open Gate with aspect guide inside, burn subtle reference frame corner ticks
        if (meta.framing.open_gate &&
            (meta.result.guide_rel_w < 0.995 || meta.result.guide_rel_h < 0.995)) {
            double gw = out_w * meta.result.guide_rel_w;
            double gh = out_h * meta.result.guide_rel_h;
            double gx = (out_w - gw) * 0.5;
            double gy = (out_h - gh) * 0.5;
            cairo_set_source_rgba(cr, 0.96, 0.62, 0.04, 0.65);
            cairo_set_line_width(cr, 2.0);
            cairo_rectangle(cr, gx, gy, gw, gh);
            cairo_stroke(cr);
        }

        // Draw bottom cinema slate bar
        cairo_set_source_rgb(cr, 0.043, 0.051, 0.063); // #0B0D10
        cairo_rectangle(cr, 0, out_h, out_w, footer_h);
        cairo_fill(cr);

        // Amber cinema accent bar
        cairo_set_source_rgb(cr, 0.961, 0.620, 0.043); // #F59E0B
        cairo_rectangle(cr, 0, out_h, out_w, 3);
        cairo_fill(cr);

        auto draw_text = [&](double x, double y, double max_w, const std::string& markup) {
            PangoLayout* layout = pango_cairo_create_layout(cr);
            pango_layout_set_width(layout, static_cast<int>(max_w * PANGO_SCALE));
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
            pango_layout_set_markup(layout, markup.c_str(), -1);
            cairo_move_to(cr, x, y);
            pango_cairo_show_layout(cr, layout);
            g_object_unref(layout);
        };

        auto esc = [](const std::string& s) -> std::string {
            gchar* e = g_markup_escape_text(s.c_str(), -1);
            std::string res = e ? e : "";
            if (e) g_free(e);
            return res;
        };

        std::ostringstream oss_lens, oss_sensor, oss_exp, oss_dev;
        oss_lens << std::fixed << std::setprecision(0) << meta.framing.lens.focal_length_mm << "mm "
                 << meta.framing.lens.max_t_stop << "  •  "
                 << std::setprecision(1) << meta.framing.lens.squeeze << "x";
        oss_lens << "  (35eq: " << std::setprecision(0) << meta.result.equiv_35mm
                 << "mm, HFOV " << std::setprecision(1) << meta.result.hfov_deg << "°)";

        oss_sensor << meta.framing.sensor.manufacturer << " " << meta.framing.sensor.name
                   << "  (" << std::fixed << std::setprecision(2)
                   << meta.framing.sensor.width_mm << "x" << meta.framing.sensor.height_mm << " mm)";
        std::string gate_str = meta.framing.open_gate
            ? ("OPEN GATE + " + meta.framing.aspect_label + " Guide")
            : meta.framing.aspect_label;

        oss_exp << meta.exposure.t_stop << "   •   " << meta.exposure.shutter
                << "   •   ISO " << meta.exposure.iso
                << "   •   " << meta.exposure.white_balance_k << "K";

        oss_dev << meta.device_name << "  [" << meta.device_camera_name << "]";

        const double pad_x = 28.0;
        const double col_w = (out_w - pad_x * 2.0) / 3.0;
        const double y0 = out_h + 18.0;
        const double y1 = out_h + 74.0;

        // Column 1: SHOT NAME + TIMESTAMP / LUT
        std::string lut_disp = (meta.lut_applied_to_photo && lut && lut->valid)
            ? (meta.lut_name + " (" + std::to_string(static_cast<int>(std::round(meta.lut_intensity * 100))) + "%)")
            : ("Bypass (" + meta.lut_name + " Preview Only)");

        std::string shot_markup = "<span font='Sans Bold 9' foreground='#F59E0B'>SHOT NAME</span>\n"
                                  "<span font='Sans Bold 17' foreground='#F8FAFC'>" + esc(meta.shot_name) + "</span>";
        if (!meta.scene_note.empty()) {
            shot_markup += "\n<span font='Sans 10' foreground='#94A3B8'>" + esc(meta.scene_note) + "</span>";
        }
        draw_text(pad_x, y0, col_w - 18, shot_markup);
        draw_text(pad_x, y1, col_w - 18,
                  "<span font='Sans Bold 9' foreground='#94A3B8'>LUT / TIMESTAMP</span>\n"
                  "<span font='Sans 11' foreground='#CBD5E1'>" + esc(lut_disp) + "\n" + esc(meta.timestamp_str) + "</span>");

        // Column 2: LENS + SENSOR
        draw_text(pad_x + col_w, y0, col_w - 18,
                  "<span font='Sans Bold 9' foreground='#38BDF8'>LENS PROFILE</span>\n"
                  "<span font='Sans Bold 12' foreground='#F8FAFC'>" + esc(meta.framing.lens.name) + "</span>\n"
                  "<span font='Sans 11' foreground='#CBD5E1'>" + esc(oss_lens.str()) + "</span>");
        draw_text(pad_x + col_w, y1 + 8, col_w - 18,
                  "<span font='Sans Bold 9' foreground='#38BDF8'>CAMERA SENSOR &amp; GATE</span>\n"
                  "<span font='Sans 11' foreground='#F8FAFC'>" + esc(oss_sensor.str()) + "</span>\n"
                  "<span font='Sans 10' foreground='#94A3B8'>" + esc(gate_str) + "</span>");

        // Column 3: EXPOSURE + DEVICE
        draw_text(pad_x + col_w * 2.0, y0, col_w - 8,
                  "<span font='Sans Bold 9' foreground='#34D399'>EXPOSURE</span>\n"
                  "<span font='Sans Bold 13' foreground='#F8FAFC'>" + esc(oss_exp.str()) + "</span>");
        draw_text(pad_x + col_w * 2.0, y1 + 8, col_w - 8,
                  "<span font='Sans Bold 9' foreground='#94A3B8'>DEVICE TAKEN ON</span>\n"
                  "<span font='Sans 11' foreground='#E2E8F0'>" + esc(oss_dev.str()) + "</span>\n"
                  "<span font='Sans 9' foreground='#64748B'>CINEVIEW DIGITAL DIRECTOR'S VIEWFINDER</span>");

        // Subtle column separators
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.08);
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, pad_x + col_w - 12, out_h + 16);
        cairo_line_to(cr, pad_x + col_w - 12, total_h - 16);
        cairo_move_to(cr, pad_x + col_w * 2.0 - 12, out_h + 16);
        cairo_line_to(cr, pad_x + col_w * 2.0 - 12, total_h - 16);
        cairo_stroke(cr);

        std::filesystem::create_directories(std::filesystem::path(output_png_path).parent_path());
        cairo_status_t st = cairo_surface_write_to_png(surface, output_png_path.c_str());

        cairo_destroy(cr);
        cairo_surface_destroy(surface);
        return st == CAIRO_STATUS_SUCCESS;
    }
};

} // namespace cineview
