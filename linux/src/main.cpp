#include "camera_gst.hpp"
#include "cube_lut.hpp"
#include "optics.hpp"
#include "slate_renderer.hpp"

#include <adwaita.h>
#include <epoxy/gl.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace cineview;

namespace {

struct BuiltinLutEntry {
    std::string name;
    std::string path;
    CubeLUT lut;
};

struct AppState {
    std::string data_dir;
    std::string host_device_name;

    std::vector<SensorProfile> sensors;
    std::vector<LensProfile> lenses;
    std::vector<AspectPreset> aspects;
    std::vector<BuiltinLutEntry> luts;

    FramingConfig framing;
    ExposureSettings exposure;
    std::string shot_name = "SC01_SH01_HERO";
    std::string scene_note = "EXT. LOCATION - DAY";

    int selected_sensor_idx = 0;
    int selected_lens_idx = 2; // 35mm default
    int selected_aspect_idx = 0; // 2.39:1 Scope
    int selected_lut_idx = 1;    // Kodak 2383 default
    float lut_intensity = 1.0f;
    bool lut_bake_photo = true;
    bool show_lut_overlay = false;

    CameraManager camera;
    int selected_cam_idx = 0;
    VideoFrame gpu_frame;
    bool frame_dirty = false;
    bool lut_dirty = true;

    // OpenGL resources
    GLuint gl_prog = 0;
    GLuint gl_vao = 0;
    GLuint gl_vbo = 0;
    GLuint gl_vid_tex = 0;
    GLuint gl_lut_tex = 0;
    bool gl_ready = false;

    // GTK widgets (Universal Cinema Bezel HUD)
    GtkWindow* window = nullptr;
    GtkGLArea* gl_area = nullptr;
    GtkDrawingArea* hud_overlay = nullptr;

    // Top bezel readout labels & popovers
    GtkLabel* top_sensor_lbl = nullptr;
    GtkLabel* top_optics_lbl = nullptr;
    GtkLabel* top_series_lbl = nullptr;
    GtkPopover* sensor_pop = nullptr;
    GtkPopover* exposure_pop = nullptr;
    GtkPopover* lens_pop = nullptr;

    // Dynamic popover containers
    GtkWidget* sensor_list_box = nullptr;
    GtkWidget* aspect_grid_box = nullptr;
    GtkWidget* lens_list_box = nullptr;
    GtkWidget* focal_grid_box = nullptr;
    GtkWidget* lut_list_box = nullptr;
    GtkWidget* mask_list_box = nullptr;
    GtkWidget* grid_list_box = nullptr;
    GtkLabel* help_telemetry_lbl = nullptr;
    GtkLabel* exp_telemetry_lbl = nullptr;

    // Side rails & vertical LUT overlay
    GtkToggleButton* open_gate_btn = nullptr;
    GtkToggleButton* pop_open_gate_btn = nullptr;
    GtkToggleButton* surround_btn = nullptr;
    GtkToggleButton* pop_surround_btn = nullptr;
    GtkMenuButton* grid_menu_btn = nullptr;
    GtkMenuButton* lut_menu_btn = nullptr;
    GtkMenuButton* mask_menu_btn = nullptr;
    GtkWidget* lut_vslider_box = nullptr;
    GtkRange* lut_vslider = nullptr;
    GtkRange* lut_pop_slider = nullptr;
    GtkLabel* lut_vslider_pct = nullptr;
    GtkLabel* lut_pop_pct = nullptr;
    bool syncing_lut_sliders = false;

    // Bottom bezel widgets
    GtkLabel* slate_lbl = nullptr;
    GtkLabel* focal_hero_lbl = nullptr;
    GtkPopover* focal_pop = nullptr;
    GtkPopover* slate_pop = nullptr;
    GtkPopover* mask_pop = nullptr;
    GtkPopover* grid_pop = nullptr;
    GtkPopover* lut_pop = nullptr;
    GtkEntry* shot_entry = nullptr;
    GtkEntry* scene_entry = nullptr;
    GtkButton* open_last_btn = nullptr;
    GtkLabel* status_label = nullptr;

    // Camera dropdown inside settings popover
    GtkDropDown* cam_dd = nullptr;

    std::string last_saved_png;
    double flash_alpha = 0.0;
    guint timer_id = 0;
    bool gui_smoke_test = false;
    AdwApplication* app = nullptr;
};

std::string escape_markup(const std::string& s) {
    gchar* e = g_markup_escape_text(s.c_str(), -1);
    std::string out = e ? e : "";
    if (e) g_free(e);
    return out;
}

std::string short_resolution(const SensorProfile& s) {
    if (s.resolution.find("12288") != std::string::npos) return "12K";
    if (s.resolution.find("8640") != std::string::npos) return "8.6K";
    if (s.resolution.find("8192") != std::string::npos) return "8K";
    if (s.resolution.find("6560") != std::string::npos) return "6.5K";
    if (s.resolution.find("6144") != std::string::npos || s.resolution.find("6048") != std::string::npos) return "6K";
    if (s.resolution.find("4608") != std::string::npos) return "4.6K";
    if (s.resolution.find("4448") != std::string::npos) return "4.5K";
    if (s.resolution.find("4096") != std::string::npos) return "4K";
    return s.format.empty() ? "CINE" : s.format;
}

std::string short_aspect_label(const std::string& full) {
    auto sp = full.find(' ');
    return (sp == std::string::npos) ? full : full.substr(0, sp);
}

void set_dropdown_ellipsize(GtkDropDown* dd, int max_chars) {
    GtkListItemFactory* factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer data) {
        int chars = GPOINTER_TO_INT(data);
        GtkWidget* lbl = gtk_label_new(nullptr);
        gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(lbl), chars);
        gtk_list_item_set_child(item, lbl);
    }), GINT_TO_POINTER(max_chars));
    g_signal_connect(factory, "bind", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer) {
        GtkWidget* lbl = gtk_list_item_get_child(item);
        GtkStringObject* obj = GTK_STRING_OBJECT(gtk_list_item_get_item(item));
        if (lbl && obj) {
            gtk_label_set_text(GTK_LABEL(lbl), gtk_string_object_get_string(obj));
        }
    }), nullptr);
    gtk_drop_down_set_factory(dd, factory);
    g_object_unref(factory);
}

void clear_container(GtkWidget* box) {
    if (!box) return;
    GtkWidget* child = gtk_widget_get_first_child(box);
    while (child) {
        GtkWidget* next = gtk_widget_get_next_sibling(child);
        gtk_widget_unparent(child);
        child = next;
    }
}

void refresh_sensor_aspect_lists(AppState* st);
void refresh_lens_lists(AppState* st);
void refresh_lut_list(AppState* st);
void refresh_mask_grid_lists(AppState* st);
void update_telemetry(AppState* st);

void sync_lut_ui(AppState* st) {
    int pct = static_cast<int>(std::round(st->lut_intensity * 100.0f));
    std::string pct_str = std::to_string(pct) + "%";
    if (st->lut_vslider_pct) gtk_label_set_text(st->lut_vslider_pct, pct_str.c_str());
    if (st->lut_pop_pct) gtk_label_set_text(st->lut_pop_pct, ("LUT Intensity: " + pct_str).c_str());

    st->syncing_lut_sliders = true;
    if (st->lut_vslider) gtk_range_set_value(st->lut_vslider, pct);
    if (st->lut_pop_slider) gtk_range_set_value(st->lut_pop_slider, pct);
    st->syncing_lut_sliders = false;

    if (st->lut_vslider_box) {
        gtk_widget_set_visible(st->lut_vslider_box, st->show_lut_overlay ? TRUE : FALSE);
    }
    if (st->lut_menu_btn) {
        if (st->selected_lut_idx > 0 || st->show_lut_overlay) {
            gtk_widget_add_css_class(GTK_WIDGET(st->lut_menu_btn), "active-amber");
        } else {
            gtk_widget_remove_css_class(GTK_WIDGET(st->lut_menu_btn), "active-amber");
        }
    }
}

void update_telemetry(AppState* st) {
    double cam_ar = (st->gpu_frame.width > 0 && st->gpu_frame.height > 0)
        ? static_cast<double>(st->gpu_frame.width) / st->gpu_frame.height
        : (16.0 / 9.0);
    FramingResult res = compute_framing(st->framing, cam_ar);

    if (st->top_sensor_lbl) {
        std::string gate_tag = st->framing.open_gate ? "Open Gate" : st->framing.sensor.format;
        std::string l1 = short_resolution(st->framing.sensor) + " / " + gate_tag + " / " + short_aspect_label(st->framing.aspect_label);
        std::string l2 = st->framing.sensor.manufacturer + " " + st->framing.sensor.name;
        std::string mk = "<span font='Sans Bold 10.5' foreground='#F59E0B'>" + escape_markup(l1) + "</span>\n"
                         "<span font='Sans 9.5' foreground='#E2E8F0'>" + escape_markup(l2) + "</span>";
        gtk_label_set_markup(st->top_sensor_lbl, mk.c_str());
    }

    if (st->top_optics_lbl) {
        std::ostringstream l1;
        l1 << std::fixed << std::setprecision(1) << "HFOV " << res.hfov_deg << "°  •  35eq "
           << std::setprecision(0) << res.equiv_35mm << "mm";
        if (res.is_virtual_wide) l1 << "  •  V-WIDE";

        std::string shutter_short = st->exposure.shutter;
        auto sp = shutter_short.find(' ');
        if (sp != std::string::npos) shutter_short = shutter_short.substr(0, sp);

        std::ostringstream l2;
        l2 << "<b>" << escape_markup(st->exposure.t_stop) << "</b>  " << escape_markup(shutter_short)
           << "  <b>" << st->exposure.iso << "</b> ISO  <b>" << st->exposure.white_balance_k << "</b>K";

        std::string mk = "<span font='Sans Bold 10.5' foreground='#38BDF8'>" + escape_markup(l1.str()) + "</span>\n"
                         "<span font='Sans 9.5' foreground='#E2E8F0'>" + l2.str() + "</span>";
        gtk_label_set_markup(st->top_optics_lbl, mk.c_str());
    }

    if (st->top_series_lbl) {
        std::string sq = (st->framing.lens.squeeze > 1.01)
            ? (std::to_string(st->framing.lens.squeeze).substr(0, 3) + "x Anamorphic")
            : "Spherical";
        std::string l2 = st->framing.lens.max_t_stop + "  •  " + sq;
        std::string mk = "<span font='Sans Bold 10.5' foreground='#F59E0B'>" + escape_markup(st->framing.lens.series) + "</span>\n"
                         "<span font='Sans 9.5' foreground='#E2E8F0'>" + escape_markup(l2) + "</span>";
        gtk_label_set_markup(st->top_series_lbl, mk.c_str());
    }

    if (st->focal_hero_lbl) {
        std::ostringstream fnum;
        fnum << std::fixed << std::setprecision(0) << st->framing.lens.focal_length_mm;
        std::string unit = (st->framing.lens.squeeze > 1.01)
            ? ("mm " + std::to_string(st->framing.lens.squeeze).substr(0, 3) + "x")
            : "mm";
        std::string mk = "<span font='Sans Heavy 22' foreground='#F59E0B'>" + fnum.str() + "</span>"
                         "  <span font='Sans Bold 10' foreground='#CBD5E1'>" + escape_markup(unit) + "</span>";
        gtk_label_set_markup(st->focal_hero_lbl, mk.c_str());
    }

    if (st->slate_lbl) {
        std::string title = st->shot_name.empty() ? "UNTITLED_SHOT" : st->shot_name;
        std::string sub = st->scene_note.empty() ? "NO SCENE NOTE" : st->scene_note;
        std::string mk = "<span font='Sans Bold 10' foreground='#F8FAFC'>" + escape_markup(title) + "</span>\n"
                         "<span font='Monospace 8.5' foreground='#94A3B8'>" + escape_markup(sub) + "</span>";
        gtk_label_set_markup(st->slate_lbl, mk.c_str());
    }

    std::ostringstream tdetail;
    tdetail << std::fixed << std::setprecision(1)
            << "Sensor: " << st->framing.sensor.width_mm << "×" << st->framing.sensor.height_mm << " mm\n"
            << "Active Frame: " << res.active_w_mm << "×" << res.active_h_mm << " mm\n"
            << "HFOV / VFOV: " << res.hfov_deg << "° / " << res.vfov_deg << "°\n"
            << "35mm Equiv: " << std::setprecision(0) << res.equiv_35mm << " mm  (Crop "
            << std::setprecision(2) << res.crop_factor_k << "×"
            << (res.is_virtual_wide ? " • VIRTUAL WIDE" : "") << ")";

    if (st->help_telemetry_lbl) gtk_label_set_text(st->help_telemetry_lbl, tdetail.str().c_str());
    if (st->exp_telemetry_lbl) gtk_label_set_text(st->exp_telemetry_lbl, tdetail.str().c_str());

    if (st->open_gate_btn) {
        if (st->framing.open_gate) gtk_widget_add_css_class(GTK_WIDGET(st->open_gate_btn), "active-cyan");
        else gtk_widget_remove_css_class(GTK_WIDGET(st->open_gate_btn), "active-cyan");
    }
    if (st->surround_btn) {
        if (st->framing.surround_context) gtk_widget_add_css_class(GTK_WIDGET(st->surround_btn), "active-amber");
        else gtk_widget_remove_css_class(GTK_WIDGET(st->surround_btn), "active-amber");
    }
    if (st->grid_menu_btn) {
        if (st->framing.grid_mode != GridMode::None) gtk_widget_add_css_class(GTK_WIDGET(st->grid_menu_btn), "active-cyan");
        else gtk_widget_remove_css_class(GTK_WIDGET(st->grid_menu_btn), "active-cyan");
    }
    if (st->mask_menu_btn) {
        if (st->framing.mask_opacity > 0.01) gtk_widget_add_css_class(GTK_WIDGET(st->mask_menu_btn), "active-amber");
        else gtk_widget_remove_css_class(GTK_WIDGET(st->mask_menu_btn), "active-amber");
    }

    sync_lut_ui(st);
    if (st->hud_overlay) gtk_widget_queue_draw(GTK_WIDGET(st->hud_overlay));
    if (st->gl_area) gtk_gl_area_queue_render(st->gl_area);
}

GLuint compile_shader(GLenum type, const std::string& src) {
    GLuint s = glCreateShader(type);
    const char* c = src.c_str();
    glShaderSource(s, 1, &c, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        g_warning("Shader compile error: %s", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

void on_gl_realize(GtkGLArea* area, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    gtk_gl_area_make_current(area);
    if (gtk_gl_area_get_error(area) != nullptr) return;

    GdkGLContext* ctx = gtk_gl_area_get_context(area);
    const bool use_es = ctx && gdk_gl_context_get_use_es(ctx);

    const std::string header = use_es
        ? "#version 300 es\nprecision highp float;\nprecision highp sampler3D;\n"
        : "#version 330 core\n";

    const std::string vert_src = header + R"(
layout(location = 0) in vec2 aPos;
layout(location = 1) in vec2 aTex;
out vec2 vTex;
void main() {
    vTex = aTex;
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

    const std::string frag_src = header + R"(
in vec2 vTex;
out vec4 FragColor;

uniform sampler2D uVideo;
uniform sampler3D uLut;
uniform int uUseLut;
uniform float uLutIntensity;
uniform float uLutSize;
uniform vec2 uScale;
uniform int uSurroundMode;
uniform float uAspectFix;

void main() {
    vec2 centered = vTex - vec2(0.5);
    vec2 uv;
    if (uSurroundMode == 1) {
        vec2 fit = centered;
        if (uAspectFix > 1.0) fit.x *= uAspectFix;
        else fit.y /= max(0.01, uAspectFix);
        float wideScale = max(1.0, max(uScale.x, uScale.y));
        uv = fit * wideScale + vec2(0.5);
    } else {
        uv = centered * uScale + vec2(0.5);
    }

    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        FragColor = vec4(0.02, 0.025, 0.035, 1.0);
        return;
    }

    vec3 col = texture(uVideo, uv).rgb;
    if (uUseLut == 1 && uLutIntensity > 0.001) {
        float n = max(2.0, uLutSize);
        vec3 lutCoord = (col * (n - 1.0) + 0.5) / n;
        vec3 graded = texture(uLut, lutCoord).rgb;
        col = mix(col, graded, clamp(uLutIntensity, 0.0, 1.0));
    }
    FragColor = vec4(col, 1.0);
}
)";

    GLuint vs = compile_shader(GL_VERTEX_SHADER, vert_src);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, frag_src);
    if (!vs || !fs) return;

    st->gl_prog = glCreateProgram();
    glAttachShader(st->gl_prog, vs);
    glAttachShader(st->gl_prog, fs);
    glLinkProgram(st->gl_prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(st->gl_prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024];
        glGetProgramInfoLog(st->gl_prog, sizeof(log), nullptr, log);
        g_warning("Shader link error: %s", log);
        glDeleteProgram(st->gl_prog);
        st->gl_prog = 0;
        st->gl_ready = false;
        return;
    }

    static const float quad[] = {
        -1.f, -1.f, 0.f, 1.f,
         1.f, -1.f, 1.f, 1.f,
         1.f,  1.f, 1.f, 0.f,
        -1.f, -1.f, 0.f, 1.f,
         1.f,  1.f, 1.f, 0.f,
        -1.f,  1.f, 0.f, 0.f,
    };

    glGenVertexArrays(1, &st->gl_vao);
    glGenBuffers(1, &st->gl_vbo);
    glBindVertexArray(st->gl_vao);
    glBindBuffer(GL_ARRAY_BUFFER, st->gl_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));

    glGenTextures(1, &st->gl_vid_tex);
    glBindTexture(GL_TEXTURE_2D, st->gl_vid_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const uint8_t init_px[4] = {8, 10, 14, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, init_px);

    glGenTextures(1, &st->gl_lut_tex);
    glBindTexture(GL_TEXTURE_3D, st->gl_lut_tex);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    auto id_vol = CubeLUT::identity(2).to_rgba8_volume();
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 2, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, id_vol.data());

    st->gl_ready = true;
    st->lut_dirty = true;
}

void on_gl_unrealize(GtkGLArea* area, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    gtk_gl_area_make_current(area);
    if (st->gl_vid_tex) { glDeleteTextures(1, &st->gl_vid_tex); st->gl_vid_tex = 0; }
    if (st->gl_lut_tex) { glDeleteTextures(1, &st->gl_lut_tex); st->gl_lut_tex = 0; }
    if (st->gl_vbo) { glDeleteBuffers(1, &st->gl_vbo); st->gl_vbo = 0; }
    if (st->gl_vao) { glDeleteVertexArrays(1, &st->gl_vao); st->gl_vao = 0; }
    if (st->gl_prog) { glDeleteProgram(st->gl_prog); st->gl_prog = 0; }
    st->gl_ready = false;
}

gboolean on_gl_render(GtkGLArea* area, GdkGLContext*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    glClearColor(0.02f, 0.025f, 0.035f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!st->gl_ready || !st->gl_prog) return TRUE;

    if (st->frame_dirty && st->gpu_frame.width > 0 && !st->gpu_frame.rgba.empty()) {
        glBindTexture(GL_TEXTURE_2D, st->gl_vid_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
                     st->gpu_frame.width, st->gpu_frame.height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, st->gpu_frame.rgba.data());
        st->frame_dirty = false;
    }

    const CubeLUT* active_lut = (st->selected_lut_idx >= 0 &&
                                 st->selected_lut_idx < static_cast<int>(st->luts.size()))
        ? &st->luts[st->selected_lut_idx].lut
        : nullptr;

    if (st->lut_dirty && active_lut && active_lut->valid) {
        auto vol = active_lut->to_rgba8_volume();
        glBindTexture(GL_TEXTURE_3D, st->gl_lut_tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8,
                     active_lut->size, active_lut->size, active_lut->size, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, vol.data());
        st->lut_dirty = false;
    }

    int vw = gtk_widget_get_width(GTK_WIDGET(area));
    int vh = gtk_widget_get_height(GTK_WIDGET(area));
    double view_ar = (vh > 0) ? static_cast<double>(vw) / vh : 1.777;
    double cam_ar = (st->gpu_frame.width > 0 && st->gpu_frame.height > 0)
        ? static_cast<double>(st->gpu_frame.width) / st->gpu_frame.height
        : (16.0 / 9.0);
    FramingResult res = compute_framing(st->framing, cam_ar);

    float sx = static_cast<float>(res.frame_norm_w);
    float sy = static_cast<float>(res.frame_norm_h);
    int surround = (st->framing.surround_context && !res.is_virtual_wide) ? 1 : 0;

    if (surround == 0) {
        double frame_ar = res.active_aspect;
        if (view_ar > frame_ar) sx *= static_cast<float>(view_ar / frame_ar);
        else sy *= static_cast<float>(frame_ar / view_ar);
    }

    glUseProgram(st->gl_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, st->gl_vid_tex);
    glUniform1i(glGetUniformLocation(st->gl_prog, "uVideo"), 0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, st->gl_lut_tex);
    glUniform1i(glGetUniformLocation(st->gl_prog, "uLut"), 1);

    bool use_lut = (active_lut && active_lut->valid && st->selected_lut_idx > 0);
    glUniform1i(glGetUniformLocation(st->gl_prog, "uUseLut"), use_lut ? 1 : 0);
    glUniform1f(glGetUniformLocation(st->gl_prog, "uLutIntensity"), st->lut_intensity);
    glUniform1f(glGetUniformLocation(st->gl_prog, "uLutSize"),
                static_cast<float>(active_lut ? active_lut->size : 2));
    glUniform2f(glGetUniformLocation(st->gl_prog, "uScale"), sx, sy);
    glUniform1i(glGetUniformLocation(st->gl_prog, "uSurroundMode"), surround);
    glUniform1f(glGetUniformLocation(st->gl_prog, "uAspectFix"),
                static_cast<float>(view_ar / cam_ar));

    glBindVertexArray(st->gl_vao);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    return TRUE;
}

void draw_hud_overlay(GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (w <= 0 || h <= 0) return;

    double view_ar = static_cast<double>(w) / h;
    double cam_ar = (st->gpu_frame.width > 0 && st->gpu_frame.height > 0)
        ? static_cast<double>(st->gpu_frame.width) / st->gpu_frame.height
        : (16.0 / 9.0);
    FramingResult res = compute_framing(st->framing, cam_ar);

    double fx = 0, fy = 0, fw = w, fh = h;
    if (st->framing.surround_context && !res.is_virtual_wide) {
        double vid_w = w, vid_h = h;
        if (view_ar > cam_ar) vid_w = h * cam_ar;
        else vid_h = w / cam_ar;
        fw = vid_w * res.frame_norm_w;
        fh = vid_h * res.frame_norm_h;
        fx = (w - fw) * 0.5;
        fy = (h - fh) * 0.5;
    } else {
        double target_ar = res.active_aspect;
        if (view_ar > target_ar) {
            fh = h * 0.96;
            fw = fh * target_ar;
        } else {
            fw = w * 0.96;
            fh = fw / target_ar;
        }
        fx = (w - fw) * 0.5;
        fy = (h - fh) * 0.5;
    }

    const bool gl_ok = st->gl_ready && st->gl_area &&
                       (gtk_gl_area_get_error(st->gl_area) == nullptr);
    if (!gl_ok && st->gpu_frame.width > 0 && !st->gpu_frame.rgba.empty()) {
        cairo_set_source_rgb(cr, 0.02, 0.025, 0.035);
        cairo_paint(cr);

        const int pw = std::clamp(w, 160, 960);
        const int ph = std::max(90, static_cast<int>(std::round(pw / view_ar)));
        std::vector<uint8_t> bgra(static_cast<size_t>(pw) * ph * 4);
        const CubeLUT* active_lut = (st->selected_lut_idx > 0 &&
                                     st->selected_lut_idx < static_cast<int>(st->luts.size()))
            ? &st->luts[st->selected_lut_idx].lut
            : nullptr;
        const bool use_lut = active_lut && active_lut->valid && st->lut_intensity > 0.001f;
        const bool surround = st->framing.surround_context && !res.is_virtual_wide;

        for (int py = 0; py < ph; ++py) {
            double v = (py + 0.5) / ph;
            for (int px = 0; px < pw; ++px) {
                double u = (px + 0.5) / pw;
                double src_nx = 0.5, src_ny = 0.5;
                if (surround) {
                    double du = u - 0.5;
                    double dv = v - 0.5;
                    if (view_ar > cam_ar) du *= (view_ar / cam_ar);
                    else dv /= std::max(0.01, view_ar / cam_ar);
                    src_nx = 0.5 + du;
                    src_ny = 0.5 + dv;
                } else {
                    double sx = res.frame_norm_w;
                    double sy = res.frame_norm_h;
                    if (view_ar > res.active_aspect) sx *= (view_ar / res.active_aspect);
                    else sy *= (res.active_aspect / view_ar);
                    src_nx = 0.5 + (u - 0.5) * sx;
                    src_ny = 0.5 + (v - 0.5) * sy;
                }
                uint8_t r8 = 6, g8 = 8, b8 = 12;
                if (src_nx >= 0.0 && src_nx <= 1.0 && src_ny >= 0.0 && src_ny <= 1.0) {
                    int sx_i = std::clamp(static_cast<int>(src_nx * (st->gpu_frame.width - 1)), 0, st->gpu_frame.width - 1);
                    int sy_i = std::clamp(static_cast<int>(src_ny * (st->gpu_frame.height - 1)), 0, st->gpu_frame.height - 1);
                    size_t sidx = (static_cast<size_t>(sy_i) * st->gpu_frame.width + sx_i) * 4;
                    float rf = st->gpu_frame.rgba[sidx + 0] / 255.0f;
                    float gf = st->gpu_frame.rgba[sidx + 1] / 255.0f;
                    float bf = st->gpu_frame.rgba[sidx + 2] / 255.0f;
                    if (use_lut) active_lut->apply_rgb(rf, gf, bf, st->lut_intensity);
                    r8 = static_cast<uint8_t>(std::clamp(rf, 0.0f, 1.0f) * 255.0f);
                    g8 = static_cast<uint8_t>(std::clamp(gf, 0.0f, 1.0f) * 255.0f);
                    b8 = static_cast<uint8_t>(std::clamp(bf, 0.0f, 1.0f) * 255.0f);
                }
                size_t didx = (static_cast<size_t>(py) * pw + px) * 4;
                bgra[didx + 0] = b8;
                bgra[didx + 1] = g8;
                bgra[didx + 2] = r8;
                bgra[didx + 3] = 255;
            }
        }
        cairo_surface_t* vid_surf = cairo_image_surface_create_for_data(
            bgra.data(), CAIRO_FORMAT_ARGB32, pw, ph, pw * 4);
        cairo_save(cr);
        cairo_scale(cr, static_cast<double>(w) / pw, static_cast<double>(h) / ph);
        cairo_set_source_surface(cr, vid_surf, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(vid_surf);
    }

    if (st->framing.mask_opacity > 0.01) {
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, w, h);
        cairo_rectangle(cr, fx + fw, fy, -fw, fh);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_set_source_rgba(cr, 0.02, 0.025, 0.035, st->framing.mask_opacity);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    cairo_set_source_rgba(cr, 0.97, 0.98, 1.0, 0.88);
    cairo_set_line_width(cr, 1.5);
    cairo_rectangle(cr, fx, fy, fw, fh);
    cairo_stroke(cr);

    double tick = std::min(24.0, std::min(fw, fh) * 0.12);
    cairo_set_source_rgba(cr, 0.961, 0.620, 0.043, 0.95);
    cairo_set_line_width(cr, 2.5);
    cairo_move_to(cr, fx, fy + tick); cairo_line_to(cr, fx, fy); cairo_line_to(cr, fx + tick, fy);
    cairo_move_to(cr, fx + fw - tick, fy); cairo_line_to(cr, fx + fw, fy); cairo_line_to(cr, fx + fw, fy + tick);
    cairo_move_to(cr, fx, fy + fh - tick); cairo_line_to(cr, fx, fy + fh); cairo_line_to(cr, fx + tick, fy + fh);
    cairo_move_to(cr, fx + fw - tick, fy + fh); cairo_line_to(cr, fx + fw, fy + fh); cairo_line_to(cr, fx + fw, fy + fh - tick);
    cairo_stroke(cr);

    if (st->framing.open_gate && (res.guide_rel_w < 0.995 || res.guide_rel_h < 0.995)) {
        double gw = fw * res.guide_rel_w;
        double gh = fh * res.guide_rel_h;
        double gx = fx + (fw - gw) * 0.5;
        double gy = fy + (fh - gh) * 0.5;
        double dashes[] = {8.0, 6.0};
        cairo_save(cr);
        cairo_set_dash(cr, dashes, 2, 0);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 0.85);
        cairo_set_line_width(cr, 1.5);
        cairo_rectangle(cr, gx, gy, gw, gh);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    cairo_save(cr);
    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.35);
    cairo_set_line_width(cr, 1.0);
    switch (st->framing.grid_mode) {
    case GridMode::RuleOfThirds:
        for (int i = 1; i <= 2; ++i) {
            cairo_move_to(cr, fx + fw * (i / 3.0), fy);
            cairo_line_to(cr, fx + fw * (i / 3.0), fy + fh);
            cairo_move_to(cr, fx, fy + fh * (i / 3.0));
            cairo_line_to(cr, fx + fw, fy + fh * (i / 3.0));
        }
        cairo_stroke(cr);
        break;
    case GridMode::Crosshair: {
        double cx = fx + fw * 0.5, cy = fy + fh * 0.5;
        cairo_move_to(cr, cx - 18, cy); cairo_line_to(cr, cx + 18, cy);
        cairo_move_to(cr, cx, cy - 18); cairo_line_to(cr, cx, cy + 18);
        cairo_stroke(cr);
        break;
    }
    case GridMode::GoldenRatio: {
        const double p1 = 0.381966, p2 = 0.618034;
        cairo_move_to(cr, fx + fw * p1, fy); cairo_line_to(cr, fx + fw * p1, fy + fh);
        cairo_move_to(cr, fx + fw * p2, fy); cairo_line_to(cr, fx + fw * p2, fy + fh);
        cairo_move_to(cr, fx, fy + fh * p1); cairo_line_to(cr, fx + fw, fy + fh * p1);
        cairo_move_to(cr, fx, fy + fh * p2); cairo_line_to(cr, fx + fw, fy + fh * p2);
        cairo_stroke(cr);
        break;
    }
    case GridMode::Diagonals:
        cairo_move_to(cr, fx, fy); cairo_line_to(cr, fx + fw, fy + fh);
        cairo_move_to(cr, fx + fw, fy); cairo_line_to(cr, fx, fy + fh);
        cairo_stroke(cr);
        break;
    case GridMode::SafeZones: {
        double dashes[] = {5.0, 5.0};
        cairo_set_dash(cr, dashes, 2, 0);
        cairo_rectangle(cr, fx + fw * 0.05, fy + fh * 0.05, fw * 0.90, fh * 0.90);
        cairo_rectangle(cr, fx + fw * 0.10, fy + fh * 0.10, fw * 0.80, fh * 0.80);
        cairo_stroke(cr);
        break;
    }
    case GridMode::None:
    default:
        break;
    }
    cairo_restore(cr);

    if (res.is_virtual_wide) {
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0.04, 0.05, 0.07, 0.78);
        cairo_rectangle(cr, fx + 10, fy + 10, 118, 22);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.22, 0.74, 0.97, 1.0);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 11.0);
        cairo_move_to(cr, fx + 18, fy + 25);
        cairo_show_text(cr, "VIRTUAL WIDE");
        cairo_restore(cr);
    }

    if (st->flash_alpha > 0.01) {
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, st->flash_alpha);
        cairo_paint(cr);
    }
}

gboolean on_tick(gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->camera.copy_latest_frame(st->gpu_frame)) {
        st->frame_dirty = true;
        if (st->gl_area) gtk_gl_area_queue_render(st->gl_area);
        bool gl_ok = st->gl_ready && st->gl_area &&
                     (gtk_gl_area_get_error(st->gl_area) == nullptr);
        if (!gl_ok && st->hud_overlay) {
            gtk_widget_queue_draw(GTK_WIDGET(st->hud_overlay));
        }
    }
    if (st->flash_alpha > 0.0) {
        st->flash_alpha = std::max(0.0, st->flash_alpha - 0.12);
        if (st->hud_overlay) gtk_widget_queue_draw(GTK_WIDGET(st->hud_overlay));
    }
    return G_SOURCE_CONTINUE;
}

void on_capture_clicked(GtkWidget*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    VideoFrame frame = st->camera.snapshot_frame();
    double cam_ar = (frame.width > 0 && frame.height > 0)
        ? static_cast<double>(frame.width) / frame.height
        : (16.0 / 9.0);

    ShotMetadata meta;
    if (st->shot_entry) {
        const char* txt = gtk_editable_get_text(GTK_EDITABLE(st->shot_entry));
        if (txt && *txt) st->shot_name = txt;
    }
    if (st->scene_entry) {
        const char* stxt = gtk_editable_get_text(GTK_EDITABLE(st->scene_entry));
        if (stxt) st->scene_note = stxt;
    }
    meta.shot_name = st->shot_name;
    meta.scene_note = st->scene_note;
    meta.framing = st->framing;
    meta.result = compute_framing(st->framing, cam_ar);
    meta.exposure = st->exposure;
    meta.lut_applied_to_photo = st->lut_bake_photo && (st->selected_lut_idx > 0);
    meta.lut_intensity = st->lut_intensity;
    meta.device_name = st->host_device_name;
    meta.device_camera_name = st->camera.active_source().display_name;
    meta.timestamp_str = current_timestamp_pretty();

    const CubeLUT* lut = (st->selected_lut_idx >= 0 &&
                          st->selected_lut_idx < static_cast<int>(st->luts.size()))
        ? &st->luts[st->selected_lut_idx].lut
        : nullptr;
    meta.lut_name = lut ? lut->title : "None";

    fs::path out_dir = default_pictures_dir();
    std::string filename = "Cineview_" + sanitize_filename(meta.shot_name) + "_" +
                           current_timestamp_slug() + ".png";
    fs::path out_path = out_dir / filename;

    if (SlateRenderer::render_reference_shot(frame, meta, lut, out_path.string())) {
        st->last_saved_png = out_path.string();
        st->flash_alpha = 0.75;
        if (st->status_label) {
            gtk_label_set_text(st->status_label, ("Saved: " + out_path.string()).c_str());
        }
        if (st->open_last_btn) gtk_widget_set_visible(GTK_WIDGET(st->open_last_btn), TRUE);
    } else if (st->status_label) {
        gtk_label_set_text(st->status_label, "Failed to save reference shot.");
    }
}

void on_folder_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    std::string target = !st->last_saved_png.empty()
        ? st->last_saved_png
        : default_pictures_dir().string();
    std::error_code ec;
    fs::create_directories(default_pictures_dir(), ec);
    std::string uri = "file://" + target;
    GtkUriLauncher* launcher = gtk_uri_launcher_new(uri.c_str());
    gtk_uri_launcher_launch(launcher, st->window, nullptr, nullptr, nullptr);
    g_object_unref(launcher);
}

void on_add_lens_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->lens_pop) gtk_popover_popdown(st->lens_pop);
    if (st->focal_pop) gtk_popover_popdown(st->focal_pop);

    GtkWidget* dlg = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(dlg), "Add Custom Cinema Lens");
    gtk_window_set_transient_for(GTK_WINDOW(dlg), st->window);
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 420, 340);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(box, 16);
    gtk_widget_set_margin_bottom(box, 16);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);

    GtkWidget* series_e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(series_e), "Custom Prime");
    GtkWidget* name_e = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(name_e), "e.g. Leica Summilux-C 40mm");
    GtkWidget* focal_s = gtk_spin_button_new_with_range(4.0, 600.0, 1.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(focal_s), 40.0);
    GtkWidget* tstop_e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(tstop_e), "T1.4");

    const char* sq_opts[] = {"1.0x (Spherical)", "1.33x Anamorphic", "1.5x Anamorphic", "1.8x Anamorphic", "2.0x Anamorphic", nullptr};
    GtkWidget* sq_dd = gtk_drop_down_new_from_strings(sq_opts);

    auto add_row = [&](const char* lbl, GtkWidget* w) {
        GtkWidget* r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* l = gtk_label_new(lbl);
        gtk_widget_set_size_request(l, 140, -1);
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_widget_set_hexpand(w, TRUE);
        gtk_box_append(GTK_BOX(r), l);
        gtk_box_append(GTK_BOX(r), w);
        gtk_box_append(GTK_BOX(box), r);
    };

    add_row("Series / Brand:", series_e);
    add_row("Lens Name:", name_e);
    add_row("Focal Length (mm):", focal_s);
    add_row("Max T-Stop:", tstop_e);
    add_row("Anamorphic Squeeze:", sq_dd);

    GtkWidget* btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(btn_row, GTK_ALIGN_END);
    GtkWidget* cancel_btn = gtk_button_new_with_label("Cancel");
    GtkWidget* save_btn = gtk_button_new_with_label("Save Lens");
    gtk_widget_add_css_class(save_btn, "suggested-action");
    gtk_box_append(GTK_BOX(btn_row), cancel_btn);
    gtk_box_append(GTK_BOX(btn_row), save_btn);
    gtk_box_append(GTK_BOX(box), btn_row);

    gtk_window_set_child(GTK_WINDOW(dlg), box);
    g_signal_connect_swapped(cancel_btn, "clicked", G_CALLBACK(gtk_window_destroy), dlg);

    struct AddLensCtx {
        AppState* st;
        GtkWindow* dlg;
        GtkEntry* series_e;
        GtkEntry* name_e;
        GtkSpinButton* focal_s;
        GtkEntry* tstop_e;
        GtkDropDown* sq_dd;
    };
    auto* ctx = new AddLensCtx{st, GTK_WINDOW(dlg), GTK_ENTRY(series_e), GTK_ENTRY(name_e),
                               GTK_SPIN_BUTTON(focal_s), GTK_ENTRY(tstop_e), GTK_DROP_DOWN(sq_dd)};
    g_object_set_data_full(G_OBJECT(dlg), "ctx", ctx, [](gpointer p) { delete static_cast<AddLensCtx*>(p); });

    auto save_cb = +[](GtkButton*, gpointer data) {
        auto* c = static_cast<AddLensCtx*>(data);
        static constexpr double kSqVals[5] = {1.0, 1.33, 1.5, 1.8, 2.0};
        guint sq_i = gtk_drop_down_get_selected(c->sq_dd);
        double sq = (sq_i < 5) ? kSqVals[sq_i] : 1.0;

        LensProfile nl;
        nl.series = gtk_editable_get_text(GTK_EDITABLE(c->series_e));
        if (nl.series.empty()) nl.series = "Custom";
        nl.focal_length_mm = gtk_spin_button_get_value(c->focal_s);
        nl.max_t_stop = gtk_editable_get_text(GTK_EDITABLE(c->tstop_e));
        if (nl.max_t_stop.empty()) nl.max_t_stop = "T2.0";
        nl.squeeze = sq;
        nl.name = gtk_editable_get_text(GTK_EDITABLE(c->name_e));
        if (nl.name.empty()) {
            std::ostringstream oss;
            oss << nl.series << " " << static_cast<int>(std::round(nl.focal_length_mm)) << "mm";
            nl.name = oss.str();
        }
        nl.id = "custom_" + std::to_string(c->st->lenses.size() + 1);
        nl.custom = true;

        c->st->lenses.push_back(nl);
        save_custom_lenses_json(c->st->lenses);
        c->st->selected_lens_idx = static_cast<int>(c->st->lenses.size()) - 1;
        c->st->framing.lens = nl;
        refresh_lens_lists(c->st);
        update_telemetry(c->st);
        gtk_window_destroy(c->dlg);
    };
    g_signal_connect(save_btn, "clicked", G_CALLBACK(save_cb), ctx);

    gtk_window_present(GTK_WINDOW(dlg));
}

void on_load_cube_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->lut_pop) gtk_popover_popdown(st->lut_pop);
    GtkFileDialog* fd = gtk_file_dialog_new();
    gtk_file_dialog_set_title(fd, "Open .cube LUT File");

    GtkFileFilter* filt = gtk_file_filter_new();
    gtk_file_filter_set_name(filt, "Adobe .cube LUT (*.cube)");
    gtk_file_filter_add_pattern(filt, "*.cube");
    gtk_file_filter_add_pattern(filt, "*.CUBE");
    GListStore* filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, filt);
    gtk_file_dialog_set_filters(fd, G_LIST_MODEL(filters));
    g_object_unref(filt);
    g_object_unref(filters);

    gtk_file_dialog_open(fd, st->window, nullptr, +[](GObject* src, GAsyncResult* res, gpointer data) {
        auto* st = static_cast<AppState*>(data);
        GError* err = nullptr;
        GFile* file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, &err);
        if (err) { g_error_free(err); return; }
        if (!file) return;
        char* path = g_file_get_path(file);
        if (path) {
            CubeLUT lut;
            if (CubeLUT::load_from_file(path, lut)) {
                st->luts.push_back({lut.title + " [Custom]", path, std::move(lut)});
                st->selected_lut_idx = static_cast<int>(st->luts.size()) - 1;
                st->lut_dirty = true;
                refresh_lut_list(st);
                update_telemetry(st);
                if (st->status_label) {
                    gtk_label_set_text(st->status_label, ("Loaded LUT: " + std::string(path)).c_str());
                }
            }
            g_free(path);
        }
        g_object_unref(file);
    }, st);
    g_object_unref(fd);
}

void refresh_sensor_aspect_lists(AppState* st) {
    if (st->aspect_grid_box) {
        clear_container(st->aspect_grid_box);
        for (size_t i = 0; i < st->aspects.size(); ++i) {
            const auto& a = st->aspects[i];
            GtkWidget* btn = gtk_button_new_with_label(a.label.c_str());
            gtk_widget_add_css_class(btn, "cine-card-btn");
            if (static_cast<int>(i) == st->selected_aspect_idx) {
                gtk_widget_add_css_class(btn, "cine-selected");
            }
            g_object_set_data(G_OBJECT(btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
                auto* s = static_cast<AppState*>(data);
                int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
                if (idx >= 0 && idx < static_cast<int>(s->aspects.size())) {
                    s->selected_aspect_idx = idx;
                    s->framing.aspect_ratio = s->aspects[idx].ratio;
                    s->framing.aspect_label = s->aspects[idx].label;
                    refresh_sensor_aspect_lists(s);
                    update_telemetry(s);
                }
            }), st);
            gtk_flow_box_insert(GTK_FLOW_BOX(st->aspect_grid_box), btn, -1);
        }
    }

    if (st->sensor_list_box) {
        clear_container(st->sensor_list_box);
        for (size_t i = 0; i < st->sensors.size(); ++i) {
            const auto& sen = st->sensors[i];
            std::ostringstream sub;
            sub << std::fixed << std::setprecision(2) << sen.width_mm << "×" << sen.height_mm
                << " mm  •  " << sen.resolution << "  •  Base ISO " << sen.base_iso;
            std::string mk = "<b>" + escape_markup(sen.manufacturer + " " + sen.name) + "</b>\n"
                             "<span font='Sans 9' foreground='#94A3B8'>" + escape_markup(sub.str()) + "</span>";
            GtkWidget* lbl = gtk_label_new(nullptr);
            gtk_label_set_markup(GTK_LABEL(lbl), mk.c_str());
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);

            GtkWidget* btn = gtk_button_new();
            gtk_button_set_child(GTK_BUTTON(btn), lbl);
            gtk_widget_add_css_class(btn, "cine-card-btn");
            if (static_cast<int>(i) == st->selected_sensor_idx) {
                gtk_widget_add_css_class(btn, "cine-selected");
            }
            g_object_set_data(G_OBJECT(btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
                auto* s = static_cast<AppState*>(data);
                int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
                if (idx >= 0 && idx < static_cast<int>(s->sensors.size())) {
                    s->selected_sensor_idx = idx;
                    s->framing.sensor = s->sensors[idx];
                    refresh_sensor_aspect_lists(s);
                    update_telemetry(s);
                    if (s->sensor_pop) gtk_popover_popdown(s->sensor_pop);
                }
            }), st);
            gtk_box_append(GTK_BOX(st->sensor_list_box), btn);
        }
    }
}

void refresh_lens_lists(AppState* st) {
    if (st->lens_list_box) {
        clear_container(st->lens_list_box);
        for (size_t i = 0; i < st->lenses.size(); ++i) {
            const auto& l = st->lenses[i];
            std::ostringstream sub;
            sub << std::fixed << std::setprecision(0) << l.focal_length_mm << "mm  •  "
                << l.max_t_stop << "  •  " << std::setprecision(1) << l.squeeze << "x"
                << (l.custom ? "  •  Custom" : "");
            std::string mk = "<b>" + escape_markup(l.name) + "</b>\n"
                             "<span font='Sans 9' foreground='#94A3B8'>" + escape_markup(sub.str()) + "</span>";
            GtkWidget* lbl = gtk_label_new(nullptr);
            gtk_label_set_markup(GTK_LABEL(lbl), mk.c_str());
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);

            GtkWidget* btn = gtk_button_new();
            gtk_button_set_child(GTK_BUTTON(btn), lbl);
            gtk_widget_add_css_class(btn, "cine-card-btn");
            if (static_cast<int>(i) == st->selected_lens_idx) {
                gtk_widget_add_css_class(btn, "cine-selected");
            }
            g_object_set_data(G_OBJECT(btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
                auto* s = static_cast<AppState*>(data);
                int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
                if (idx >= 0 && idx < static_cast<int>(s->lenses.size())) {
                    s->selected_lens_idx = idx;
                    s->framing.lens = s->lenses[idx];
                    refresh_lens_lists(s);
                    update_telemetry(s);
                    if (s->lens_pop) gtk_popover_popdown(s->lens_pop);
                }
            }), st);
            gtk_box_append(GTK_BOX(st->lens_list_box), btn);
        }
    }

    if (st->focal_grid_box) {
        clear_container(st->focal_grid_box);
        std::string active_series = st->framing.lens.series;
        for (size_t i = 0; i < st->lenses.size(); ++i) {
            const auto& l = st->lenses[i];
            if (l.series != active_series) continue;
            std::ostringstream txt;
            txt << std::fixed << std::setprecision(0) << l.focal_length_mm << "mm\n" << l.max_t_stop;
            GtkWidget* btn = gtk_button_new_with_label(txt.str().c_str());
            gtk_widget_add_css_class(btn, "cine-card-btn");
            if (static_cast<int>(i) == st->selected_lens_idx) {
                gtk_widget_add_css_class(btn, "cine-selected");
            }
            g_object_set_data(G_OBJECT(btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
                auto* s = static_cast<AppState*>(data);
                int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
                if (idx >= 0 && idx < static_cast<int>(s->lenses.size())) {
                    s->selected_lens_idx = idx;
                    s->framing.lens = s->lenses[idx];
                    refresh_lens_lists(s);
                    update_telemetry(s);
                    if (s->focal_pop) gtk_popover_popdown(s->focal_pop);
                }
            }), st);
            gtk_flow_box_insert(GTK_FLOW_BOX(st->focal_grid_box), btn, -1);
        }
    }
}

void refresh_lut_list(AppState* st) {
    if (!st->lut_list_box) return;
    clear_container(st->lut_list_box);
    for (size_t i = 0; i < st->luts.size(); ++i) {
        const auto& l = st->luts[i];
        GtkWidget* btn = gtk_button_new_with_label(l.name.c_str());
        gtk_widget_add_css_class(btn, "cine-card-btn");
        if (static_cast<int>(i) == st->selected_lut_idx) {
            gtk_widget_add_css_class(btn, "cine-selected");
        }
        g_object_set_data(G_OBJECT(btn), "idx", GINT_TO_POINTER(static_cast<int>(i)));
        g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
            auto* s = static_cast<AppState*>(data);
            int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
            if (idx >= 0 && idx < static_cast<int>(s->luts.size())) {
                s->selected_lut_idx = idx;
                s->lut_dirty = true;
                refresh_lut_list(s);
                update_telemetry(s);
                if (s->lut_pop) gtk_popover_popdown(s->lut_pop);
            }
        }), st);
        gtk_box_append(GTK_BOX(st->lut_list_box), btn);
    }
}

void refresh_mask_grid_lists(AppState* st) {
    if (st->mask_list_box) {
        clear_container(st->mask_list_box);
        static constexpr double kMasks[5] = {0.0, 0.35, 0.68, 0.88, 1.0};
        static const char* kMaskLabels[5] = {"0% (Lines Only)", "35% Light Dim", "68% Cinema Dim", "88% Dark Mask", "100% Hard Crop"};
        for (int i = 0; i < 5; ++i) {
            GtkWidget* btn = gtk_button_new_with_label(kMaskLabels[i]);
            gtk_widget_add_css_class(btn, "cine-card-btn");
            if (std::abs(st->framing.mask_opacity - kMasks[i]) < 0.05) {
                gtk_widget_add_css_class(btn, "cine-selected");
            }
            g_object_set_data(G_OBJECT(btn), "idx", GINT_TO_POINTER(i));
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
                auto* s = static_cast<AppState*>(data);
                int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "idx"));
                if (idx >= 0 && idx < 5) {
                    s->framing.mask_opacity = kMasks[idx];
                    refresh_mask_grid_lists(s);
                    update_telemetry(s);
                    if (s->mask_pop) gtk_popover_popdown(s->mask_pop);
                }
            }), st);
            gtk_box_append(GTK_BOX(st->mask_list_box), btn);
        }
    }

    if (st->grid_list_box) {
        clear_container(st->grid_list_box);
        struct GridOpt { GridMode mode; const char* label; };
        static const GridOpt kGrids[] = {
            {GridMode::RuleOfThirds, "Rule of Thirds"},
            {GridMode::Crosshair, "Center Crosshair"},
            {GridMode::GoldenRatio, "Golden Ratio (Phi)"},
            {GridMode::Diagonals, "Diagonals"},
            {GridMode::SafeZones, "Action & Title Safe"},
            {GridMode::None, "Off (Clean Frame)"},
        };
        for (const auto& g : kGrids) {
            GtkWidget* btn = gtk_button_new_with_label(g.label);
            gtk_widget_add_css_class(btn, "cine-card-btn");
            if (st->framing.grid_mode == g.mode) {
                gtk_widget_add_css_class(btn, "cine-selected-cyan");
            }
            g_object_set_data(G_OBJECT(btn), "mode", GINT_TO_POINTER(static_cast<int>(g.mode)));
            g_signal_connect(btn, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer data) {
                auto* s = static_cast<AppState*>(data);
                int m = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "mode"));
                s->framing.grid_mode = static_cast<GridMode>(m);
                refresh_mask_grid_lists(s);
                update_telemetry(s);
                if (s->grid_pop) gtk_popover_popdown(s->grid_pop);
            }), st);
            gtk_box_append(GTK_BOX(st->grid_list_box), btn);
        }
    }
}

void step_aspect(AppState* st, int delta) {
    if (st->aspects.empty()) return;
    int n = static_cast<int>(st->aspects.size());
    st->selected_aspect_idx = (st->selected_aspect_idx + delta + n) % n;
    st->framing.aspect_ratio = st->aspects[st->selected_aspect_idx].ratio;
    st->framing.aspect_label = st->aspects[st->selected_aspect_idx].label;
    refresh_sensor_aspect_lists(st);
    update_telemetry(st);
}

void step_lens(AppState* st, int delta) {
    if (st->lenses.empty()) return;
    std::string ser = st->framing.lens.series;
    std::vector<int> indices;
    for (size_t i = 0; i < st->lenses.size(); ++i) {
        if (st->lenses[i].series == ser) indices.push_back(static_cast<int>(i));
    }
    if (indices.empty()) {
        for (size_t i = 0; i < st->lenses.size(); ++i) indices.push_back(static_cast<int>(i));
    }
    int pos = 0;
    for (size_t k = 0; k < indices.size(); ++k) {
        if (indices[k] == st->selected_lens_idx) { pos = static_cast<int>(k); break; }
    }
    int next = (pos + delta + static_cast<int>(indices.size())) % static_cast<int>(indices.size());
    st->selected_lens_idx = indices[next];
    st->framing.lens = st->lenses[st->selected_lens_idx];
    refresh_lens_lists(st);
    update_telemetry(st);
}

void load_catalogs(AppState* st, const char* argv0) {
    st->data_dir = find_data_dir(argv0);
    st->host_device_name = detect_host_device_name();
    st->sensors = load_sensors_json((fs::path(st->data_dir) / "sensors.json").string());
    st->lenses = load_lenses_json((fs::path(st->data_dir) / "lenses.json").string(), false);
    auto custom_lenses = load_lenses_json((user_config_dir() / "custom_lenses.json").string(), true);
    st->lenses.insert(st->lenses.end(), custom_lenses.begin(), custom_lenses.end());

    if (st->sensors.empty()) st->sensors.push_back(SensorProfile{});
    if (st->lenses.empty()) st->lenses.push_back(LensProfile{});
    st->aspects = default_aspect_presets();

    st->luts.push_back({"None (Rec.709 Bypass)", "", CubeLUT::identity(2)});
    fs::path lut_dir = fs::path(st->data_dir) / "luts";
    std::error_code ec;
    if (fs::exists(lut_dir, ec)) {
        std::vector<fs::path> files;
        for (const auto& e : fs::directory_iterator(lut_dir, ec)) {
            if (e.path().extension() == ".cube") files.push_back(e.path());
        }
        std::sort(files.begin(), files.end());
        for (const auto& fp : files) {
            CubeLUT lut;
            if (CubeLUT::load_from_file(fp.string(), lut)) {
                st->luts.push_back({lut.title, fp.string(), std::move(lut)});
            }
        }
    }

    st->selected_sensor_idx = 0;
    st->selected_lens_idx = std::min(2, static_cast<int>(st->lenses.size()) - 1);
    st->selected_aspect_idx = 0;
    st->selected_lut_idx = (st->luts.size() > 1) ? 1 : 0;

    st->framing.sensor = st->sensors[st->selected_sensor_idx];
    st->framing.lens = st->lenses[st->selected_lens_idx];
    st->framing.aspect_ratio = st->aspects[st->selected_aspect_idx].ratio;
    st->framing.aspect_label = st->aspects[st->selected_aspect_idx].label;
}

GtkWidget* make_section_lbl(const char* text) {
    GtkWidget* l = gtk_label_new(nullptr);
    std::string mk = "<span font='Sans Bold 9.5' foreground='#38BDF8'>" + escape_markup(text) + "</span>";
    gtk_label_set_markup(GTK_LABEL(l), mk.c_str());
    gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
    return l;
}

void on_activate(GtkApplication* app, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->app = ADW_APPLICATION(app);

    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), ADW_COLOR_SCHEME_FORCE_DARK);

    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        "window, .cine-shell { background-color: #06080c; color: #f8fafc; }\n"
        ".cine-bezel-btn { background: rgba(16,22,32,0.82); border: 1px solid rgba(255,255,255,0.10); border-radius: 10px; padding: 6px 12px; min-height: 48px; }\n"
        ".cine-bezel-btn:hover { background: rgba(26,35,51,0.95); border-color: rgba(255,255,255,0.22); }\n"
        ".cine-rail-btn { background: rgba(16,22,32,0.82); border: 1px solid rgba(255,255,255,0.10); border-radius: 11px; min-width: 46px; min-height: 46px; padding: 4px; font-weight: 800; font-size: 12px; color: #cbd5e1; }\n"
        ".cine-rail-btn:hover { background: rgba(26,36,52,0.95); color: #ffffff; }\n"
        ".cine-rail-btn.active-amber { background: rgba(245,158,11,0.20); border-color: rgba(245,158,11,0.65); color: #f59e0b; }\n"
        ".cine-rail-btn.active-cyan { background: rgba(56,189,248,0.18); border-color: rgba(56,189,248,0.65); color: #38bdf8; }\n"
        ".cine-step-btn { background: transparent; border: 1px solid transparent; border-radius: 10px; min-width: 44px; min-height: 44px; color: #f59e0b; font-size: 15px; font-weight: 800; }\n"
        ".cine-step-btn:hover { background: rgba(245,158,11,0.14); border-color: rgba(245,158,11,0.32); }\n"
        ".cine-viewport { border-radius: 10px; border: 1px solid rgba(255,255,255,0.12); background: #030406; }\n"
        ".cine-vslider-box { background: rgba(8,11,17,0.76); border: 1px solid rgba(255,255,255,0.18); border-radius: 12px; padding: 8px 4px; }\n"
        "#shutter-btn { min-width: 60px; min-height: 60px; border-radius: 999px; border: 3px solid #f8fafc; background: #ef4444; color: #ffffff; font-weight: 900; padding: 0; }\n"
        "#shutter-btn:hover { background: #dc2626; }\n"
        "popover > contents { background-color: #0d121b; border: 1px solid rgba(255,255,255,0.20); border-radius: 14px; padding: 12px; color: #f8fafc; }\n"
        ".cine-card-btn { background: #131a26; border: 1px solid rgba(255,255,255,0.13); border-radius: 10px; min-height: 44px; padding: 8px 12px; color: #f8fafc; }\n"
        ".cine-card-btn:hover { background: #1a2333; }\n"
        ".cine-card-btn.cine-selected { background: rgba(245,158,11,0.20); border-color: #f59e0b; }\n"
        ".cine-card-btn.cine-selected-cyan { background: rgba(56,189,248,0.18); border-color: #38bdf8; }\n");
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget* win = adw_application_window_new(app);
    st->window = GTK_WINDOW(win);
    gtk_window_set_title(st->window, "Cineview — Director's Viewfinder");
    gtk_window_set_default_size(st->window, 1180, 720);

    GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(root_box, "cine-shell");
    gtk_widget_set_margin_start(root_box, 12);
    gtk_widget_set_margin_end(root_box, 12);
    gtk_widget_set_margin_top(root_box, 10);
    gtk_widget_set_margin_bottom(root_box, 10);

    // ================= TOP CINEMA BEZEL (Draggable WindowHandle) =================
    GtkWidget* top_handle = gtk_window_handle_new();
    GtkWidget* top_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    // Top-Left: Sensor / Gate / Aspect MenuButton
    GtkWidget* sensor_mbtn = gtk_menu_button_new();
    gtk_widget_add_css_class(sensor_mbtn, "cine-bezel-btn");
    st->top_sensor_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(st->top_sensor_lbl, 0.0f);
    gtk_label_set_ellipsize(st->top_sensor_lbl, PANGO_ELLIPSIZE_END);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(sensor_mbtn), GTK_WIDGET(st->top_sensor_lbl));
    gtk_widget_set_hexpand(sensor_mbtn, TRUE);
    gtk_widget_set_halign(sensor_mbtn, GTK_ALIGN_START);

    st->sensor_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* sen_pop_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_size_request(sen_pop_box, 420, 460);
    st->pop_open_gate_btn = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("Open Gate Mode (Full Sensor Height)"));
    gtk_widget_add_css_class(GTK_WIDGET(st->pop_open_gate_btn), "cine-card-btn");
    gtk_box_append(GTK_BOX(sen_pop_box), GTK_WIDGET(st->pop_open_gate_btn));
    gtk_box_append(GTK_BOX(sen_pop_box), make_section_lbl("TARGET ASPECT RATIO"));
    st->aspect_grid_box = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(st->aspect_grid_box), GTK_SELECTION_NONE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(st->aspect_grid_box), 2);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(st->aspect_grid_box), 6);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(st->aspect_grid_box), 6);
    gtk_box_append(GTK_BOX(sen_pop_box), st->aspect_grid_box);
    gtk_box_append(GTK_BOX(sen_pop_box), make_section_lbl("CINEMA CAMERA SENSOR"));
    GtkWidget* sen_scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(sen_scroll, TRUE);
    st->sensor_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sen_scroll), st->sensor_list_box);
    gtk_box_append(GTK_BOX(sen_pop_box), sen_scroll);
    gtk_popover_set_child(st->sensor_pop, sen_pop_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(sensor_mbtn), GTK_WIDGET(st->sensor_pop));

    // Top-Center: ◀ Optics & Exposure ▶
    GtkWidget* center_grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget* prev_ar_btn = gtk_button_new_with_label("◀");
    gtk_widget_add_css_class(prev_ar_btn, "cine-step-btn");
    GtkWidget* next_ar_btn = gtk_button_new_with_label("▶");
    gtk_widget_add_css_class(next_ar_btn, "cine-step-btn");

    GtkWidget* exp_mbtn = gtk_menu_button_new();
    gtk_widget_add_css_class(exp_mbtn, "cine-bezel-btn");
    st->top_optics_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_justify(st->top_optics_lbl, GTK_JUSTIFY_CENTER);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(exp_mbtn), GTK_WIDGET(st->top_optics_lbl));

    st->exposure_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* exp_pop_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(exp_pop_box, 340, -1);
    gtk_box_append(GTK_BOX(exp_pop_box), make_section_lbl("EXPOSURE METADATA SLATE"));
    GtkWidget* tstop_e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(tstop_e), st->exposure.t_stop.c_str());
    GtkWidget* shut_e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(shut_e), st->exposure.shutter.c_str());
    GtkWidget* iso_s = gtk_spin_button_new_with_range(50, 25600, 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(iso_s), st->exposure.iso);
    GtkWidget* wb_s = gtk_spin_button_new_with_range(2000, 10000, 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(wb_s), st->exposure.white_balance_k);
    auto add_kv = [&](GtkWidget* target, const char* k, GtkWidget* w) {
        GtkWidget* r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        GtkWidget* kl = gtk_label_new(k);
        gtk_widget_set_size_request(kl, 98, -1);
        gtk_label_set_xalign(GTK_LABEL(kl), 0.0f);
        gtk_widget_set_hexpand(w, TRUE);
        gtk_box_append(GTK_BOX(r), kl);
        gtk_box_append(GTK_BOX(r), w);
        gtk_box_append(GTK_BOX(target), r);
    };
    add_kv(exp_pop_box, "T-Stop:", tstop_e);
    add_kv(exp_pop_box, "Shutter:", shut_e);
    add_kv(exp_pop_box, "ISO / EI:", iso_s);
    add_kv(exp_pop_box, "WB (K):", wb_s);
    gtk_box_append(GTK_BOX(exp_pop_box), make_section_lbl("OPTICAL TELEMETRY"));
    st->exp_telemetry_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(st->exp_telemetry_lbl, 0.0f);
    gtk_box_append(GTK_BOX(exp_pop_box), GTK_WIDGET(st->exp_telemetry_lbl));
    gtk_popover_set_child(st->exposure_pop, exp_pop_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(exp_mbtn), GTK_WIDGET(st->exposure_pop));

    gtk_box_append(GTK_BOX(center_grp), prev_ar_btn);
    gtk_box_append(GTK_BOX(center_grp), exp_mbtn);
    gtk_box_append(GTK_BOX(center_grp), next_ar_btn);

    // Top-Right: Lens Series & Library MenuButton + Native WindowControls
    GtkWidget* right_top_grp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(right_top_grp, TRUE);
    gtk_widget_set_halign(right_top_grp, GTK_ALIGN_END);

    GtkWidget* lens_mbtn = gtk_menu_button_new();
    gtk_widget_add_css_class(lens_mbtn, "cine-bezel-btn");
    st->top_series_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(st->top_series_lbl, 1.0f);
    gtk_label_set_justify(st->top_series_lbl, GTK_JUSTIFY_RIGHT);
    gtk_label_set_ellipsize(st->top_series_lbl, PANGO_ELLIPSIZE_END);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(lens_mbtn), GTK_WIDGET(st->top_series_lbl));

    st->lens_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* lens_pop_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(lens_pop_box, 400, 440);
    GtkWidget* add_lens_btn = gtk_button_new_with_label("+ Add Custom Film Lens");
    gtk_widget_add_css_class(add_lens_btn, "suggested-action");
    gtk_box_append(GTK_BOX(lens_pop_box), add_lens_btn);
    gtk_box_append(GTK_BOX(lens_pop_box), make_section_lbl("ALL FILM LENSES"));
    GtkWidget* lens_scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(lens_scroll, TRUE);
    st->lens_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(lens_scroll), st->lens_list_box);
    gtk_box_append(GTK_BOX(lens_pop_box), lens_scroll);
    gtk_popover_set_child(st->lens_pop, lens_pop_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(lens_mbtn), GTK_WIDGET(st->lens_pop));

    GtkWidget* win_ctrl = gtk_window_controls_new(GTK_PACK_END);
    gtk_box_append(GTK_BOX(right_top_grp), lens_mbtn);
    gtk_box_append(GTK_BOX(right_top_grp), win_ctrl);

    gtk_box_append(GTK_BOX(top_bar), sensor_mbtn);
    gtk_box_append(GTK_BOX(top_bar), center_grp);
    gtk_box_append(GTK_BOX(top_bar), right_top_grp);
    gtk_window_handle_set_child(GTK_WINDOW_HANDLE(top_handle), top_bar);
    gtk_box_append(GTK_BOX(root_box), top_handle);

    // ================= MIDDLE STAGE: LEFT RAIL + VIEWPORT + RIGHT RAIL =================
    GtkWidget* stage_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_vexpand(stage_row, TRUE);

    // Left Rail: ? (Help/Telemetry) + Spacer + ⚙ (Device Camera & Calibration)
    GtkWidget* left_rail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(left_rail, 52, -1);

    GtkWidget* help_mbtn = gtk_menu_button_new();
    gtk_menu_button_set_label(GTK_MENU_BUTTON(help_mbtn), "?");
    gtk_widget_add_css_class(help_mbtn, "cine-rail-btn");
    GtkPopover* help_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* help_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(help_box, 320, -1);
    gtk_box_append(GTK_BOX(help_box), make_section_lbl("OPTICAL TELEMETRY"));
    st->help_telemetry_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(st->help_telemetry_lbl, 0.0f);
    gtk_box_append(GTK_BOX(help_box), GTK_WIDGET(st->help_telemetry_lbl));
    gtk_box_append(GTK_BOX(help_box), make_section_lbl("SHORTCUTS"));
    GtkWidget* kb_lbl = gtk_label_new("Space: Capture Reference Slate\nDevice: " );
    std::string kb_txt = "Space: Capture Reference Slate\nDevice: " + st->host_device_name;
    gtk_label_set_text(GTK_LABEL(kb_lbl), kb_txt.c_str());
    gtk_label_set_xalign(GTK_LABEL(kb_lbl), 0.0f);
    gtk_box_append(GTK_BOX(help_box), kb_lbl);
    gtk_popover_set_child(help_pop, help_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(help_mbtn), GTK_WIDGET(help_pop));

    GtkWidget* rail_spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(rail_spacer, TRUE);

    GtkWidget* dev_mbtn = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(dev_mbtn), "emblem-system-symbolic");
    gtk_widget_add_css_class(dev_mbtn, "cine-rail-btn");
    GtkPopover* dev_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* dev_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_size_request(dev_box, 320, -1);
    gtk_box_append(GTK_BOX(dev_box), make_section_lbl("DEVICE CAMERA & CALIBRATION"));
    std::vector<const char*> cam_ptrs;
    for (const auto& c : st->camera.sources()) cam_ptrs.push_back(c.display_name.c_str());
    cam_ptrs.push_back(nullptr);
    st->cam_dd = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(cam_ptrs.data()));
    set_dropdown_ellipsize(st->cam_dd, 28);
    gtk_box_append(GTK_BOX(dev_box), GTK_WIDGET(st->cam_dd));
    GtkWidget* cal_spin = gtk_spin_button_new_with_range(12.0, 50.0, 0.5);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(cal_spin), st->framing.device_focal_35mm);
    add_kv(dev_box, "35eq Base (mm):", cal_spin);
    st->status_label = GTK_LABEL(gtk_label_new(("Device: " + st->host_device_name + "  |  Ready").c_str()));
    gtk_label_set_xalign(st->status_label, 0.0f);
    gtk_label_set_wrap(st->status_label, TRUE);
    gtk_box_append(GTK_BOX(dev_box), GTK_WIDGET(st->status_label));
    gtk_popover_set_child(dev_pop, dev_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(dev_mbtn), GTK_WIDGET(dev_pop));

    gtk_box_append(GTK_BOX(left_rail), help_mbtn);
    gtk_box_append(GTK_BOX(left_rail), rail_spacer);
    gtk_box_append(GTK_BOX(left_rail), dev_mbtn);

    // Center Viewfinder Overlay
    GtkWidget* overlay = gtk_overlay_new();
    gtk_widget_add_css_class(overlay, "cine-viewport");
    gtk_widget_set_overflow(overlay, GTK_OVERFLOW_HIDDEN);
    gtk_widget_set_hexpand(overlay, TRUE);
    gtk_widget_set_vexpand(overlay, TRUE);

    st->gl_area = GTK_GL_AREA(gtk_gl_area_new());
    gtk_gl_area_set_required_version(st->gl_area, 3, 0);
    g_signal_connect(st->gl_area, "realize", G_CALLBACK(on_gl_realize), st);
    g_signal_connect(st->gl_area, "unrealize", G_CALLBACK(on_gl_unrealize), st);
    g_signal_connect(st->gl_area, "render", G_CALLBACK(on_gl_render), st);
    gtk_overlay_set_child(GTK_OVERLAY(overlay), GTK_WIDGET(st->gl_area));

    st->hud_overlay = GTK_DRAWING_AREA(gtk_drawing_area_new());
    gtk_widget_set_can_target(GTK_WIDGET(st->hud_overlay), FALSE);
    gtk_drawing_area_set_draw_func(st->hud_overlay, draw_hud_overlay, st, nullptr);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), GTK_WIDGET(st->hud_overlay));

    // Right-Edge Vertical LUT Intensity Overlay inside Viewport
    st->lut_vslider_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(st->lut_vslider_box, "cine-vslider-box");
    gtk_widget_set_halign(st->lut_vslider_box, GTK_ALIGN_END);
    gtk_widget_set_valign(st->lut_vslider_box, GTK_ALIGN_FILL);
    gtk_widget_set_margin_end(st->lut_vslider_box, 10);
    gtk_widget_set_margin_top(st->lut_vslider_box, 12);
    gtk_widget_set_margin_bottom(st->lut_vslider_box, 12);
    gtk_widget_set_size_request(st->lut_vslider_box, 52, -1);

    st->lut_vslider_pct = GTK_LABEL(gtk_label_new("100%"));
    GtkWidget* vscale = gtk_scale_new_with_range(GTK_ORIENTATION_VERTICAL, 0.0, 100.0, 1.0);
    gtk_range_set_inverted(GTK_RANGE(vscale), TRUE);
    gtk_range_set_value(GTK_RANGE(vscale), 100.0);
    gtk_widget_set_vexpand(vscale, TRUE);
    st->lut_vslider = GTK_RANGE(vscale);
    GtkWidget* vtag = gtk_label_new("LUT");
    gtk_box_append(GTK_BOX(st->lut_vslider_box), GTK_WIDGET(st->lut_vslider_pct));
    gtk_box_append(GTK_BOX(st->lut_vslider_box), vscale);
    gtk_box_append(GTK_BOX(st->lut_vslider_box), vtag);
    gtk_widget_set_visible(st->lut_vslider_box, FALSE);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), st->lut_vslider_box);

    // Right Rail: Mask, Grid, LUT, Open Gate, Surround
    GtkWidget* right_rail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(right_rail, 52, -1);

    st->mask_menu_btn = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_icon_name(st->mask_menu_btn, "view-fullscreen-symbolic");
    gtk_widget_add_css_class(GTK_WIDGET(st->mask_menu_btn), "cine-rail-btn");
    st->mask_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* mask_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(mask_box, 260, -1);
    st->pop_surround_btn = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("Surround Director View"));
    gtk_toggle_button_set_active(st->pop_surround_btn, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(st->pop_surround_btn), "cine-card-btn");
    gtk_box_append(GTK_BOX(mask_box), GTK_WIDGET(st->pop_surround_btn));
    gtk_box_append(GTK_BOX(mask_box), make_section_lbl("MASK OPACITY"));
    st->mask_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(mask_box), st->mask_list_box);
    gtk_popover_set_child(st->mask_pop, mask_box);
    gtk_menu_button_set_popover(st->mask_menu_btn, GTK_WIDGET(st->mask_pop));

    st->grid_menu_btn = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_icon_name(st->grid_menu_btn, "view-grid-symbolic");
    gtk_widget_add_css_class(GTK_WIDGET(st->grid_menu_btn), "cine-rail-btn");
    st->grid_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* grid_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(grid_box, 260, -1);
    gtk_box_append(GTK_BOX(grid_box), make_section_lbl("COMPOSITION GRIDLINES"));
    st->grid_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(grid_box), st->grid_list_box);
    gtk_popover_set_child(st->grid_pop, grid_box);
    gtk_menu_button_set_popover(st->grid_menu_btn, GTK_WIDGET(st->grid_pop));

    st->lut_menu_btn = GTK_MENU_BUTTON(gtk_menu_button_new());
    gtk_menu_button_set_label(st->lut_menu_btn, "LUT");
    gtk_widget_add_css_class(GTK_WIDGET(st->lut_menu_btn), "cine-rail-btn");
    st->lut_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* lut_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(lut_box, 320, 380);
    GtkWidget* lut_top_btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* load_cube_btn = gtk_button_new_with_label("Open .cube File...");
    gtk_widget_set_hexpand(load_cube_btn, TRUE);
    GtkWidget* vslider_toggle_btn = gtk_toggle_button_new_with_label("HUD Slider");
    gtk_box_append(GTK_BOX(lut_top_btns), load_cube_btn);
    gtk_box_append(GTK_BOX(lut_top_btns), vslider_toggle_btn);
    gtk_box_append(GTK_BOX(lut_box), lut_top_btns);

    GtkWidget* bake_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* bake_lbl = gtk_label_new("Bake LUT into Saved Photo");
    gtk_widget_set_hexpand(bake_lbl, TRUE);
    gtk_label_set_xalign(GTK_LABEL(bake_lbl), 0.0f);
    GtkWidget* bake_sw = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(bake_sw), TRUE);
    gtk_box_append(GTK_BOX(bake_row), bake_lbl);
    gtk_box_append(GTK_BOX(bake_row), bake_sw);
    gtk_box_append(GTK_BOX(lut_box), bake_row);

    st->lut_pop_pct = GTK_LABEL(gtk_label_new("LUT Intensity: 100%"));
    gtk_label_set_xalign(st->lut_pop_pct, 0.0f);
    gtk_box_append(GTK_BOX(lut_box), GTK_WIDGET(st->lut_pop_pct));
    GtkWidget* lut_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_range_set_value(GTK_RANGE(lut_scale), 100.0);
    st->lut_pop_slider = GTK_RANGE(lut_scale);
    gtk_box_append(GTK_BOX(lut_box), lut_scale);

    gtk_box_append(GTK_BOX(lut_box), make_section_lbl("DISPLAY .CUBE LUT"));
    GtkWidget* lut_scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(lut_scroll, TRUE);
    st->lut_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(lut_scroll), st->lut_list_box);
    gtk_box_append(GTK_BOX(lut_box), lut_scroll);
    gtk_popover_set_child(st->lut_pop, lut_box);
    gtk_menu_button_set_popover(st->lut_menu_btn, GTK_WIDGET(st->lut_pop));

    st->open_gate_btn = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("OG"));
    gtk_widget_add_css_class(GTK_WIDGET(st->open_gate_btn), "cine-rail-btn");

    GtkWidget* r_spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(r_spacer, TRUE);

    st->surround_btn = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("⌖"));
    gtk_toggle_button_set_active(st->surround_btn, TRUE);
    gtk_widget_add_css_class(GTK_WIDGET(st->surround_btn), "cine-rail-btn");

    gtk_box_append(GTK_BOX(right_rail), GTK_WIDGET(st->mask_menu_btn));
    gtk_box_append(GTK_BOX(right_rail), GTK_WIDGET(st->grid_menu_btn));
    gtk_box_append(GTK_BOX(right_rail), GTK_WIDGET(st->lut_menu_btn));
    gtk_box_append(GTK_BOX(right_rail), GTK_WIDGET(st->open_gate_btn));
    gtk_box_append(GTK_BOX(right_rail), r_spacer);
    gtk_box_append(GTK_BOX(right_rail), GTK_WIDGET(st->surround_btn));

    gtk_box_append(GTK_BOX(stage_row), left_rail);
    gtk_box_append(GTK_BOX(stage_row), overlay);
    gtk_box_append(GTK_BOX(stage_row), right_rail);
    gtk_box_append(GTK_BOX(root_box), stage_row);

    // ================= BOTTOM CINEMA DECK =================
    GtkWidget* bot_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);

    // Bottom-Left: Folder + 2-Line Shot Slate
    GtkWidget* slate_cluster = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_hexpand(slate_cluster, TRUE);
    gtk_widget_set_halign(slate_cluster, GTK_ALIGN_START);

    GtkWidget* folder_btn = gtk_button_new_from_icon_name("folder-pictures-symbolic");
    gtk_widget_add_css_class(folder_btn, "cine-rail-btn");
    gtk_widget_add_css_class(folder_btn, "active-amber");

    GtkWidget* slate_mbtn = gtk_menu_button_new();
    gtk_widget_add_css_class(slate_mbtn, "cine-bezel-btn");
    st->slate_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_label_set_xalign(st->slate_lbl, 0.0f);
    gtk_label_set_ellipsize(st->slate_lbl, PANGO_ELLIPSIZE_END);
    gtk_menu_button_set_child(GTK_MENU_BUTTON(slate_mbtn), GTK_WIDGET(st->slate_lbl));

    st->slate_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* slate_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(slate_box, 320, -1);
    gtk_box_append(GTK_BOX(slate_box), make_section_lbl("SHOT SLATE & SCENE NOTE"));
    st->shot_entry = GTK_ENTRY(gtk_entry_new());
    gtk_editable_set_text(GTK_EDITABLE(st->shot_entry), st->shot_name.c_str());
    st->scene_entry = GTK_ENTRY(gtk_entry_new());
    gtk_editable_set_text(GTK_EDITABLE(st->scene_entry), st->scene_note.c_str());
    add_kv(slate_box, "Shot Name:", GTK_WIDGET(st->shot_entry));
    add_kv(slate_box, "Scene Note:", GTK_WIDGET(st->scene_entry));
    st->open_last_btn = GTK_BUTTON(gtk_button_new_with_label("Open Last Shot"));
    gtk_widget_set_visible(GTK_WIDGET(st->open_last_btn), FALSE);
    gtk_box_append(GTK_BOX(slate_box), GTK_WIDGET(st->open_last_btn));
    gtk_popover_set_child(st->slate_pop, slate_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(slate_mbtn), GTK_WIDGET(st->slate_pop));

    gtk_box_append(GTK_BOX(slate_cluster), folder_btn);
    gtk_box_append(GTK_BOX(slate_cluster), slate_mbtn);

    // Bottom-Center: ◀ Giant Focal Length ▶
    GtkWidget* focal_cluster = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget* prev_lens_btn = gtk_button_new_with_label("◀");
    gtk_widget_add_css_class(prev_lens_btn, "cine-step-btn");
    GtkWidget* next_lens_btn = gtk_button_new_with_label("▶");
    gtk_widget_add_css_class(next_lens_btn, "cine-step-btn");

    GtkWidget* focal_mbtn = gtk_menu_button_new();
    gtk_widget_add_css_class(focal_mbtn, "cine-bezel-btn");
    st->focal_hero_lbl = GTK_LABEL(gtk_label_new(""));
    gtk_menu_button_set_child(GTK_MENU_BUTTON(focal_mbtn), GTK_WIDGET(st->focal_hero_lbl));

    st->focal_pop = GTK_POPOVER(gtk_popover_new());
    GtkWidget* focal_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_size_request(focal_box, 320, -1);
    gtk_box_append(GTK_BOX(focal_box), make_section_lbl("SERIES FOCAL LENGTHS"));
    st->focal_grid_box = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(st->focal_grid_box), GTK_SELECTION_NONE);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(st->focal_grid_box), 3);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(st->focal_grid_box), 6);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(st->focal_grid_box), 6);
    gtk_box_append(GTK_BOX(focal_box), st->focal_grid_box);
    gtk_popover_set_child(st->focal_pop, focal_box);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(focal_mbtn), GTK_WIDGET(st->focal_pop));

    gtk_box_append(GTK_BOX(focal_cluster), prev_lens_btn);
    gtk_box_append(GTK_BOX(focal_cluster), focal_mbtn);
    gtk_box_append(GTK_BOX(focal_cluster), next_lens_btn);

    // Bottom-Right: Circular Red Shutter + PHOTO/SLATE tag
    GtkWidget* shutter_cluster = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_hexpand(shutter_cluster, TRUE);
    gtk_widget_set_halign(shutter_cluster, GTK_ALIGN_END);

    GtkWidget* shutter_btn = gtk_button_new();
    gtk_widget_set_name(shutter_btn, "shutter-btn");
    gtk_widget_set_tooltip_text(shutter_btn, "Capture Framed Reference Still (Space)");
    GtkWidget* mode_lbl = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(mode_lbl),
        "<span font='Sans Bold 8.5' foreground='#F59E0B'>PHOTO</span>\n"
        "<span font='Sans Bold 8.5' foreground='#475569'>SLATE</span>");

    gtk_box_append(GTK_BOX(shutter_cluster), shutter_btn);
    gtk_box_append(GTK_BOX(shutter_cluster), mode_lbl);

    gtk_box_append(GTK_BOX(bot_bar), slate_cluster);
    gtk_box_append(GTK_BOX(bot_bar), focal_cluster);
    gtk_box_append(GTK_BOX(bot_bar), shutter_cluster);
    gtk_box_append(GTK_BOX(root_box), bot_bar);

    adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), root_box);

    // Populate initial dynamic menus
    refresh_sensor_aspect_lists(st);
    refresh_lens_lists(st);
    refresh_lut_list(st);
    refresh_mask_grid_lists(st);

    // Signals
    g_signal_connect(prev_ar_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) { step_aspect(static_cast<AppState*>(d), -1); }), st);
    g_signal_connect(next_ar_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) { step_aspect(static_cast<AppState*>(d), 1); }), st);
    g_signal_connect(prev_lens_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) { step_lens(static_cast<AppState*>(d), -1); }), st);
    g_signal_connect(next_lens_btn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer d) { step_lens(static_cast<AppState*>(d), 1); }), st);

    g_signal_connect(add_lens_btn, "clicked", G_CALLBACK(on_add_lens_clicked), st);
    g_signal_connect(folder_btn, "clicked", G_CALLBACK(on_folder_clicked), st);
    g_signal_connect(st->open_last_btn, "clicked", G_CALLBACK(on_folder_clicked), st);
    g_signal_connect(shutter_btn, "clicked", G_CALLBACK(on_capture_clicked), st);
    g_signal_connect(load_cube_btn, "clicked", G_CALLBACK(on_load_cube_clicked), st);

    auto toggle_open_gate = +[](GtkToggleButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        bool active = gtk_toggle_button_get_active(b);
        if (s->framing.open_gate == active) return;
        s->framing.open_gate = active;
        if (s->open_gate_btn && GTK_TOGGLE_BUTTON(s->open_gate_btn) != b) {
            gtk_toggle_button_set_active(s->open_gate_btn, active);
        }
        if (s->pop_open_gate_btn && GTK_TOGGLE_BUTTON(s->pop_open_gate_btn) != b) {
            gtk_toggle_button_set_active(s->pop_open_gate_btn, active);
        }
        update_telemetry(s);
    };
    g_signal_connect(st->open_gate_btn, "toggled", G_CALLBACK(toggle_open_gate), st);
    g_signal_connect(st->pop_open_gate_btn, "toggled", G_CALLBACK(toggle_open_gate), st);

    auto toggle_surround = +[](GtkToggleButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        bool active = gtk_toggle_button_get_active(b);
        if (s->framing.surround_context == active) return;
        s->framing.surround_context = active;
        if (s->surround_btn && GTK_TOGGLE_BUTTON(s->surround_btn) != b) {
            gtk_toggle_button_set_active(s->surround_btn, active);
        }
        if (s->pop_surround_btn && GTK_TOGGLE_BUTTON(s->pop_surround_btn) != b) {
            gtk_toggle_button_set_active(s->pop_surround_btn, active);
        }
        update_telemetry(s);
    };
    g_signal_connect(st->surround_btn, "toggled", G_CALLBACK(toggle_surround), st);
    g_signal_connect(st->pop_surround_btn, "toggled", G_CALLBACK(toggle_surround), st);

    g_signal_connect(vslider_toggle_btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->show_lut_overlay = gtk_toggle_button_get_active(b) != FALSE;
        sync_lut_ui(s);
    }), st);

    auto lut_range_cb = +[](GtkRange* r, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        if (s->syncing_lut_sliders) return;
        s->lut_intensity = static_cast<float>(gtk_range_get_value(r) / 100.0);
        update_telemetry(s);
    };
    g_signal_connect(lut_scale, "value-changed", G_CALLBACK(lut_range_cb), st);
    g_signal_connect(vscale, "value-changed", G_CALLBACK(lut_range_cb), st);

    g_signal_connect(bake_sw, "notify::active", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        static_cast<AppState*>(data)->lut_bake_photo = gtk_switch_get_active(GTK_SWITCH(o)) != FALSE;
    }), st);

    g_signal_connect(st->cam_dd, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        s->selected_cam_idx = static_cast<int>(idx);
        s->camera.start(idx);
    }), st);

    g_signal_connect(cal_spin, "value-changed", G_CALLBACK(+[](GtkSpinButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->framing.device_focal_35mm = gtk_spin_button_get_value(b);
        update_telemetry(s);
    }), st);

    g_signal_connect(tstop_e, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->exposure.t_stop = gtk_editable_get_text(e);
        update_telemetry(s);
    }), st);
    g_signal_connect(shut_e, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->exposure.shutter = gtk_editable_get_text(e);
        update_telemetry(s);
    }), st);
    g_signal_connect(iso_s, "value-changed", G_CALLBACK(+[](GtkSpinButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->exposure.iso = gtk_spin_button_get_value_as_int(b);
        update_telemetry(s);
    }), st);
    g_signal_connect(wb_s, "value-changed", G_CALLBACK(+[](GtkSpinButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->exposure.white_balance_k = gtk_spin_button_get_value_as_int(b);
        update_telemetry(s);
    }), st);

    g_signal_connect(st->shot_entry, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->shot_name = gtk_editable_get_text(e);
        update_telemetry(s);
    }), st);
    g_signal_connect(st->scene_entry, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->scene_note = gtk_editable_get_text(e);
        update_telemetry(s);
    }), st);

    GtkEventController* key_ctrl = gtk_event_controller_key_new();
    g_signal_connect(key_ctrl, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint keyval, guint, GdkModifierType, gpointer data) -> gboolean {
        auto* s = static_cast<AppState*>(data);
        if (keyval == GDK_KEY_space) {
            GtkWidget* focus = gtk_window_get_focus(s->window);
            if (!focus || !GTK_IS_EDITABLE(focus)) {
                on_capture_clicked(nullptr, s);
                return TRUE;
            }
        }
        return FALSE;
    }), st);
    gtk_widget_add_controller(GTK_WIDGET(st->window), key_ctrl);

    st->camera.start(0);
    gtk_drop_down_set_selected(st->cam_dd, static_cast<guint>(st->camera.active_index()));
    st->timer_id = g_timeout_add(33, on_tick, st);
    update_telemetry(st);

    gtk_window_present(st->window);

    if (st->gui_smoke_test) {
        g_timeout_add(900, +[](gpointer data) -> gboolean {
            auto* s = static_cast<AppState*>(data);
            if (!s->window || !gtk_widget_get_mapped(GTK_WIDGET(s->window))) {
                std::cerr << "FAIL: window not mapped during GUI smoke test\n";
                if (s->app) g_application_quit(G_APPLICATION(s->app));
                return G_SOURCE_REMOVE;
            }
            VideoFrame frame = s->camera.snapshot_frame();
            double cam_ar = (frame.width > 0 && frame.height > 0)
                ? static_cast<double>(frame.width) / frame.height
                : (16.0 / 9.0);
            ShotMetadata meta;
            meta.shot_name = "GUI_SMOKE_TEST";
            meta.scene_note = s->scene_note;
            meta.framing = s->framing;
            meta.result = compute_framing(s->framing, cam_ar);
            meta.exposure = s->exposure;
            meta.lut_applied_to_photo = (s->selected_lut_idx > 0);
            meta.lut_intensity = s->lut_intensity;
            meta.device_name = s->host_device_name;
            meta.device_camera_name = s->camera.active_source().display_name;
            meta.timestamp_str = current_timestamp_pretty();
            const CubeLUT* lut = (s->selected_lut_idx >= 0 &&
                                  s->selected_lut_idx < static_cast<int>(s->luts.size()))
                ? &s->luts[s->selected_lut_idx].lut
                : nullptr;
            meta.lut_name = lut ? lut->title : "None";
            gchar* smoke_dir = g_dir_make_tmp("cineview-smoke-XXXXXX", nullptr);
            std::string smoke_png = smoke_dir
                ? (fs::path(smoke_dir) / "gui_smoke_shot.png").string()
                : "";
            bool ok = !smoke_png.empty() &&
                      SlateRenderer::render_reference_shot(frame, meta, lut, smoke_png);
            if (smoke_dir) {
                std::error_code ec;
                fs::remove_all(smoke_dir, ec);
                g_free(smoke_dir);
            }
            if (!ok) {
                std::cerr << "FAIL: SlateRenderer failed during GUI smoke test\n";
                if (s->app) g_application_quit(G_APPLICATION(s->app));
                return G_SOURCE_REMOVE;
            }
            std::cout << "GUI_SMOKE_TEST_OK\n";
            if (s->app) g_application_quit(G_APPLICATION(s->app));
            return G_SOURCE_REMOVE;
        }, st);
    }
}

int run_headless_self_test(const std::string& out_dir, const char* argv0) {
    fs::create_directories(out_dir);
    AppState st;
    load_catalogs(&st, argv0);

    if (st.sensors.size() < 16) {
        std::cerr << "FAIL: expected >= 16 sensors, got " << st.sensors.size() << "\n";
        return 1;
    }
    if (st.lenses.size() < 30) {
        std::cerr << "FAIL: expected >= 30 lenses, got " << st.lenses.size() << "\n";
        return 1;
    }
    if (st.luts.size() < 5) {
        std::cerr << "FAIL: expected >= 5 LUT entries (1 bypass + 4 .cube), got " << st.luts.size() << "\n";
        return 1;
    }

    LensProfile custom;
    custom.id = "test_custom_40";
    custom.series = "Test Cine";
    custom.name = "Test Cine 40mm 2x";
    custom.focal_length_mm = 40.0;
    custom.max_t_stop = "T1.5";
    custom.squeeze = 2.0;
    custom.custom = true;
    std::vector<LensProfile> test_lenses = {custom};
    fs::path custom_json = fs::path(out_dir) / "custom_lenses.json";
    if (!save_custom_lenses_json(test_lenses, custom_json)) {
        std::cerr << "FAIL: could not save custom lenses json\n";
        return 1;
    }
    auto reloaded = load_lenses_json(custom_json.string(), true);
    if (reloaded.size() != 1 || std::abs(reloaded[0].squeeze - 2.0) > 0.01) {
        std::cerr << "FAIL: custom lens reload mismatch\n";
        return 1;
    }

    FramingConfig cfg;
    cfg.sensor = st.sensors[0];
    cfg.lens = st.lenses[2];
    cfg.aspect_ratio = 2.39;
    cfg.aspect_label = "2.39:1 Scope";
    cfg.open_gate = false;
    cfg.device_focal_35mm = 26.0;
    FramingResult r1 = compute_framing(cfg, 16.0 / 9.0);
    if (r1.hfov_deg <= 10.0 || r1.hfov_deg >= 120.0 || r1.is_virtual_wide) {
        std::cerr << "FAIL: unexpected framing result r1\n";
        return 1;
    }

    cfg.open_gate = true;
    FramingResult r2 = compute_framing(cfg, 16.0 / 9.0);
    if (std::abs(r2.active_w_mm - cfg.sensor.width_mm) > 0.01 || r2.guide_rel_h >= 0.99) {
        std::cerr << "FAIL: open gate guide framing mismatch\n";
        return 1;
    }

    cfg.sensor = st.sensors[2];
    cfg.lens = custom;
    cfg.lens.focal_length_mm = 16.0;
    cfg.lens.squeeze = 1.0;
    FramingResult r3 = compute_framing(cfg, 16.0 / 9.0);
    if (!r3.is_virtual_wide || r3.crop_factor_k <= 1.0) {
        std::cerr << "FAIL: expected virtual wide mode for ALEXA 65 + 16mm\n";
        return 1;
    }

    VideoFrame frame;
    frame.width = 1280;
    frame.height = 720;
    generate_studio_simulator_frame(1280, 720, 0.2, frame.rgba);

    ShotMetadata meta;
    meta.shot_name = "SELF_TEST_SC01_A";
    meta.framing = st.framing;
    meta.result = compute_framing(st.framing, 16.0 / 9.0);
    meta.exposure = st.exposure;
    meta.lut_name = st.luts[1].lut.title;
    meta.lut_applied_to_photo = true;
    meta.lut_intensity = 1.0f;
    meta.device_name = st.host_device_name;
    meta.device_camera_name = "Cinema Studio Simulator";
    meta.timestamp_str = current_timestamp_pretty();

    fs::path out_png = fs::path(out_dir) / "self_test_shot.png";
    if (!SlateRenderer::render_reference_shot(frame, meta, &st.luts[1].lut, out_png.string())) {
        std::cerr << "FAIL: SlateRenderer failed\n";
        return 1;
    }

    cairo_surface_t* check = cairo_image_surface_create_from_png(out_png.string().c_str());
    int pw = cairo_image_surface_get_width(check);
    int ph = cairo_image_surface_get_height(check);
    cairo_surface_destroy(check);

    int expected_frame_h = static_cast<int>(std::round(pw / meta.result.active_aspect));
    if (pw < 1000 || ph <= expected_frame_h + 100) {
        std::cerr << "FAIL: rendered PNG dimensions invalid (" << pw << "x" << ph
                  << ", frame_h=" << expected_frame_h << ")\n";
        return 1;
    }

    std::cout << "Sensors=" << st.sensors.size()
              << " Lenses=" << st.lenses.size()
              << " LUTs=" << st.luts.size()
              << " ShotPNG=" << pw << "x" << ph << " (" << out_png.string() << ")\n";
    std::cout << "SELF_TEST_OK\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    bool gui_smoke = false;
    std::vector<char*> filtered_args;
    filtered_args.push_back(argv[0]);
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--headless-self-test") {
            if (i + 1 < argc) {
                return run_headless_self_test(argv[i + 1], argv[0]);
            }
            gchar* tmp_dir = g_dir_make_tmp("cineview-selftest-XXXXXX", nullptr);
            if (!tmp_dir) return 1;
            int rc = run_headless_self_test(tmp_dir, argv[0]);
            std::error_code ec;
            fs::remove_all(tmp_dir, ec);
            g_free(tmp_dir);
            return rc;
        } else if (arg == "--gui-smoke-test") {
            gui_smoke = true;
        } else {
            filtered_args.push_back(argv[i]);
        }
    }
    int f_argc = static_cast<int>(filtered_args.size());
    char** f_argv = filtered_args.data();

    auto st = std::make_unique<AppState>();
    st->gui_smoke_test = gui_smoke;
    load_catalogs(st.get(), f_argv[0]);
    st->camera.init_gst(&f_argc, &f_argv);

    AdwApplication* app = adw_application_new("io.cineview.Cineview", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), st.get());
    int status = g_application_run(G_APPLICATION(app), f_argc, f_argv);

    if (st->timer_id) g_source_remove(st->timer_id);
    st->camera.stop();
    g_object_unref(app);
    return status;
}
