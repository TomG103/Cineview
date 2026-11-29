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

    int selected_sensor_idx = 0;
    int selected_lens_idx = 2; // 35mm default
    int selected_aspect_idx = 0; // 2.39:1 Scope
    int selected_lut_idx = 1;    // Kodak 2383 default
    float lut_intensity = 1.0f;
    bool lut_bake_photo = true;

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

    // GTK widgets
    GtkWindow* window = nullptr;
    GtkGLArea* gl_area = nullptr;
    GtkDrawingArea* hud_overlay = nullptr;
    GtkDropDown* sensor_dd = nullptr;
    GtkDropDown* lens_dd = nullptr;
    GtkDropDown* aspect_dd = nullptr;
    GtkDropDown* grid_dd = nullptr;
    GtkDropDown* cam_dd = nullptr;
    GtkDropDown* lut_dd = nullptr;
    GtkToggleButton* open_gate_btn = nullptr;
    GtkToggleButton* surround_btn = nullptr;
    GtkRevealer* inspector_revealer = nullptr;
    GtkEntry* shot_entry = nullptr;
    GtkLabel* telemetry_label = nullptr;
    GtkLabel* status_label = nullptr;
    GtkLabel* lut_info_label = nullptr;
    GtkButton* open_last_btn = nullptr;

    std::string last_saved_png;
    double flash_alpha = 0.0;
    guint timer_id = 0;
    bool gui_smoke_test = false;
    AdwApplication* app = nullptr;
};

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

void refresh_lens_dropdown(AppState* st);
void refresh_lut_dropdown(AppState* st);

void update_telemetry(AppState* st) {
    double cam_ar = (st->gpu_frame.width > 0 && st->gpu_frame.height > 0)
        ? static_cast<double>(st->gpu_frame.width) / st->gpu_frame.height
        : (16.0 / 9.0);
    FramingResult res = compute_framing(st->framing, cam_ar);

    if (st->telemetry_label) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1)
            << "HFOV " << res.hfov_deg << "°  |  VFOV " << res.vfov_deg << "°  |  "
            << std::setprecision(0) << res.equiv_35mm << "mm (35eq)  |  "
            << "Gate " << std::setprecision(2) << res.active_w_mm << "x" << res.active_h_mm << "mm"
            << (res.is_virtual_wide ? "  |  [VIRTUAL WIDE]" : "");
        gtk_label_set_text(st->telemetry_label, oss.str().c_str());
    }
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
uniform vec2 uScale;       // < 1.0 crops into video; > 1.0 zooms out (virtual wide)
uniform int uSurroundMode; // 1 = show full sensor behind frame lines
uniform float uAspectFix;  // ratio of widget aspect to video aspect

void main() {
    vec2 centered = vTex - vec2(0.5);

    // Letterbox/pillarbox widget to fit video or cropped frame nicely
    vec2 uv;
    if (uSurroundMode == 1) {
        // Fit whole device camera feed in viewport
        vec2 fit = centered;
        if (uAspectFix > 1.0) fit.x *= uAspectFix;
        else fit.y /= max(0.01, uAspectFix);
        // When virtual wide (>1.0), shrink video inside frame box
        float wideScale = max(1.0, max(uScale.x, uScale.y));
        uv = fit * wideScale + vec2(0.5);
    } else {
        // Fill viewport with the active framed rectangle
        vec2 cropFit = centered;
        float frameAspect = (uScale.x / max(0.001, uScale.y)) * (1.0 / max(0.001, 1.0 / max(0.001, uAspectFix)));
        // Compute centered crop directly from uScale
        // Adjust widget aspect to match cropped frame aspect
        uv = centered * uScale + vec2(0.5);
    }

    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        FragColor = vec4(0.03, 0.035, 0.045, 1.0);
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
    glClearColor(0.03f, 0.035f, 0.045f, 1.0f);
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
        // Fit the cropped active frame aspect neatly inside the viewport
        double frame_ar = res.active_aspect;
        if (view_ar > frame_ar) {
            sx *= static_cast<float>(view_ar / frame_ar);
        } else {
            sy *= static_cast<float>(frame_ar / view_ar);
        }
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

    // Compute exact rectangle of active frame in widget coordinates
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

    // Software Cairo video fallback if GtkGLArea is unavailable or errored (e.g. Broadway / no EGL)
    const bool gl_ok = st->gl_ready && st->gl_area &&
                       (gtk_gl_area_get_error(st->gl_area) == nullptr);
    if (!gl_ok && st->gpu_frame.width > 0 && !st->gpu_frame.rgba.empty()) {
        cairo_set_source_rgb(cr, 0.03, 0.035, 0.045);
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
                uint8_t r8 = 8, g8 = 10, b8 = 14;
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

    // Mask outside active frame lines
    if (st->framing.mask_opacity > 0.01) {
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, w, h);
        cairo_rectangle(cr, fx + fw, fy, -fw, fh);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_set_source_rgba(cr, 0.02, 0.025, 0.035, st->framing.mask_opacity);
        cairo_fill(cr);
        cairo_restore(cr);
    }

    // Active frame border & corner cinema ticks
    cairo_set_source_rgba(cr, 0.97, 0.98, 1.0, 0.88);
    cairo_set_line_width(cr, 1.5);
    cairo_rectangle(cr, fx, fy, fw, fh);
    cairo_stroke(cr);

    double tick = std::min(24.0, std::min(fw, fh) * 0.12);
    cairo_set_source_rgba(cr, 0.961, 0.620, 0.043, 0.95);
    cairo_set_line_width(cr, 2.5);
    // TL
    cairo_move_to(cr, fx, fy + tick); cairo_line_to(cr, fx, fy); cairo_line_to(cr, fx + tick, fy);
    // TR
    cairo_move_to(cr, fx + fw - tick, fy); cairo_line_to(cr, fx + fw, fy); cairo_line_to(cr, fx + fw, fy + tick);
    // BL
    cairo_move_to(cr, fx, fy + fh - tick); cairo_line_to(cr, fx, fy + fh); cairo_line_to(cr, fx + tick, fy + fh);
    // BR
    cairo_move_to(cr, fx + fw - tick, fy + fh); cairo_line_to(cr, fx + fw, fy + fh); cairo_line_to(cr, fx + fw, fy + fh - tick);
    cairo_stroke(cr);

    // Open Gate secondary aspect guide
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

    // Gridlines inside active frame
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
        // 90% Action Safe
        cairo_rectangle(cr, fx + fw * 0.05, fy + fh * 0.05, fw * 0.90, fh * 0.90);
        // 80% Title Safe
        cairo_rectangle(cr, fx + fw * 0.10, fy + fh * 0.10, fw * 0.80, fh * 0.80);
        cairo_stroke(cr);
        break;
    }
    case GridMode::None:
    default:
        break;
    }
    cairo_restore(cr);

    // Top-left active badge inside HUD
    cairo_save(cr);
    cairo_set_source_rgba(cr, 0.04, 0.05, 0.07, 0.72);
    cairo_rectangle(cr, 14, 12, 340, 30);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.96, 0.62, 0.04, 1.0);
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, 12.5);
    std::ostringstream badge;
    badge << std::fixed << std::setprecision(0) << st->framing.lens.focal_length_mm << "mm "
          << st->framing.lens.max_t_stop << "  •  "
          << (st->framing.open_gate ? "OPEN GATE" : st->framing.aspect_label);
    if (res.is_virtual_wide) badge << "  •  VIRTUAL WIDE";
    cairo_move_to(cr, 24, 31);
    cairo_show_text(cr, badge.str().c_str());
    cairo_restore(cr);

    // Shutter flash effect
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
    meta.shot_name = st->shot_name;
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
            std::string msg = "Saved reference shot: " + out_path.string();
            gtk_label_set_text(st->status_label, msg.c_str());
        }
        if (st->open_last_btn) gtk_widget_set_visible(GTK_WIDGET(st->open_last_btn), TRUE);
    } else if (st->status_label) {
        gtk_label_set_text(st->status_label, "Failed to save reference shot.");
    }
}

void on_open_last_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    if (st->last_saved_png.empty()) return;
    std::string uri = "file://" + st->last_saved_png;
    GtkUriLauncher* launcher = gtk_uri_launcher_new(uri.c_str());
    gtk_uri_launcher_launch(launcher, st->window, nullptr, nullptr, nullptr);
    g_object_unref(launcher);
}

void on_add_lens_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    GtkWidget* dlg = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(dlg), "Add Custom Cinema Lens");
    gtk_window_set_transient_for(GTK_WINDOW(dlg), st->window);
    gtk_window_set_modal(GTK_WINDOW(dlg), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(dlg), 400, 320);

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
        gtk_widget_set_size_request(l, 130, -1);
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
        refresh_lens_dropdown(c->st);
        update_telemetry(c->st);
        gtk_window_destroy(c->dlg);
    };
    g_signal_connect(save_btn, "clicked", G_CALLBACK(save_cb), ctx);

    gtk_window_present(GTK_WINDOW(dlg));
}

void on_load_cube_clicked(GtkButton*, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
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
                refresh_lut_dropdown(st);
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

void refresh_lens_dropdown(AppState* st) {
    if (!st->lens_dd) return;
    std::vector<std::string> labels;
    std::vector<const char*> ptrs;
    for (const auto& l : st->lenses) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(0) << l.focal_length_mm << "mm  |  " << l.name
            << " (" << l.max_t_stop << ", " << std::setprecision(1) << l.squeeze << "x)";
        if (l.custom) oss << " *";
        labels.push_back(oss.str());
    }
    for (const auto& s : labels) ptrs.push_back(s.c_str());
    ptrs.push_back(nullptr);
    GtkStringList* sl = gtk_string_list_new(ptrs.data());
    gtk_drop_down_set_model(st->lens_dd, G_LIST_MODEL(sl));
    g_object_unref(sl);
    gtk_drop_down_set_selected(st->lens_dd, static_cast<guint>(std::max(0, st->selected_lens_idx)));
}

void refresh_lut_dropdown(AppState* st) {
    if (!st->lut_dd) return;
    std::vector<const char*> ptrs;
    for (const auto& l : st->luts) ptrs.push_back(l.name.c_str());
    ptrs.push_back(nullptr);
    GtkStringList* sl = gtk_string_list_new(ptrs.data());
    gtk_drop_down_set_model(st->lut_dd, G_LIST_MODEL(sl));
    g_object_unref(sl);
    gtk_drop_down_set_selected(st->lut_dd, static_cast<guint>(std::max(0, st->selected_lut_idx)));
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

    // Built-in LUTs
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

void on_activate(GtkApplication* app, gpointer user_data) {
    auto* st = static_cast<AppState*>(user_data);
    st->app = ADW_APPLICATION(app);

    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), ADW_COLOR_SCHEME_FORCE_DARK);

    GtkCssProvider* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        "button, dropdown button, entry, spinbutton { min-height: 38px; font-size: 13.5px; }\n"
        "#shutter-btn { min-height: 48px; min-width: 156px; font-size: 15px; font-weight: 800; }\n");
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    GtkWidget* win = adw_application_window_new(app);
    st->window = GTK_WINDOW(win);
    gtk_window_set_title(st->window, "Cineview — Cinema Director's Viewfinder");
    gtk_window_set_default_size(st->window, 1120, 700);

    GtkWidget* toolbar_view = adw_toolbar_view_new();
    GtkWidget* root_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    // Top Header / Cinema Bar
    GtkWidget* header = adw_header_bar_new();
    GtkWidget* title_lbl = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(title_lbl), "<b>CINEVIEW</b>  <span foreground='#F59E0B'>VIEWFINDER</span>");
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), title_lbl);

    GtkWidget* add_lens_btn = gtk_button_new_with_label("+ Lens");
    adw_header_bar_pack_start(ADW_HEADER_BAR(header), add_lens_btn);
    g_signal_connect(add_lens_btn, "clicked", G_CALLBACK(on_add_lens_clicked), st);

    GtkWidget* insp_btn = gtk_toggle_button_new_with_label("Inspector");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(insp_btn), TRUE);
    adw_header_bar_pack_end(ADW_HEADER_BAR(header), insp_btn);

    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar_view), header);

    // Quick Framing Control Strip
    GtkWidget* top_strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(top_strip, 10);
    gtk_widget_set_margin_end(top_strip, 10);
    gtk_widget_set_margin_top(top_strip, 6);
    gtk_widget_set_margin_bottom(top_strip, 6);

    // Sensor dropdown
    std::vector<std::string> sensor_lbls;
    std::vector<const char*> sensor_ptrs;
    for (const auto& s : st->sensors) sensor_lbls.push_back(s.manufacturer + " " + s.name);
    for (const auto& s : sensor_lbls) sensor_ptrs.push_back(s.c_str());
    sensor_ptrs.push_back(nullptr);
    st->sensor_dd = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(sensor_ptrs.data()));
    set_dropdown_ellipsize(st->sensor_dd, 26);
    gtk_widget_set_hexpand(GTK_WIDGET(st->sensor_dd), TRUE);

    // Lens dropdown
    st->lens_dd = GTK_DROP_DOWN(gtk_drop_down_new(nullptr, nullptr));
    set_dropdown_ellipsize(st->lens_dd, 30);
    refresh_lens_dropdown(st);
    gtk_widget_set_hexpand(GTK_WIDGET(st->lens_dd), TRUE);

    // Aspect dropdown
    std::vector<const char*> aspect_ptrs;
    for (const auto& a : st->aspects) aspect_ptrs.push_back(a.label.c_str());
    aspect_ptrs.push_back(nullptr);
    st->aspect_dd = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(aspect_ptrs.data()));

    // Open Gate toggle
    st->open_gate_btn = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("OPEN GATE"));

    // Gridlines dropdown
    const char* grid_strs[] = {"Grid: Off", "Grid: Thirds", "Grid: Crosshair", "Grid: Golden Ratio", "Grid: Diagonals", "Grid: Safe Zones", nullptr};
    st->grid_dd = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(grid_strs));
    gtk_drop_down_set_selected(st->grid_dd, 1);

    gtk_box_append(GTK_BOX(top_strip), GTK_WIDGET(st->sensor_dd));
    gtk_box_append(GTK_BOX(top_strip), GTK_WIDGET(st->lens_dd));
    gtk_box_append(GTK_BOX(top_strip), GTK_WIDGET(st->aspect_dd));
    gtk_box_append(GTK_BOX(top_strip), GTK_WIDGET(st->open_gate_btn));
    gtk_box_append(GTK_BOX(top_strip), GTK_WIDGET(st->grid_dd));
    gtk_box_append(GTK_BOX(root_box), top_strip);

    // Main Area: Viewfinder + Collapsible Inspector
    GtkWidget* main_hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_vexpand(main_hbox, TRUE);

    GtkWidget* overlay = gtk_overlay_new();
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

    gtk_box_append(GTK_BOX(main_hbox), overlay);

    // Right Inspector Panel
    st->inspector_revealer = GTK_REVEALER(gtk_revealer_new());
    gtk_revealer_set_transition_type(st->inspector_revealer, GTK_REVEALER_TRANSITION_TYPE_SLIDE_LEFT);
    gtk_revealer_set_reveal_child(st->inspector_revealer, TRUE);

    GtkWidget* insp_scroll = gtk_scrolled_window_new();
    gtk_widget_set_size_request(insp_scroll, 320, -1);
    GtkWidget* insp_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_start(insp_box, 12);
    gtk_widget_set_margin_end(insp_box, 12);
    gtk_widget_set_margin_top(insp_box, 10);
    gtk_widget_set_margin_bottom(insp_box, 12);

    auto add_section = [&](const char* title) {
        GtkWidget* l = gtk_label_new(nullptr);
        gchar* esc = g_markup_escape_text(title, -1);
        std::string mk = "<span font='Sans Bold 10' foreground='#F59E0B'>" + std::string(esc) + "</span>";
        g_free(esc);
        gtk_label_set_markup(GTK_LABEL(l), mk.c_str());
        gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
        gtk_box_append(GTK_BOX(insp_box), l);
    };

    // Camera source
    add_section("DEVICE CAMERA & CALIBRATION");
    std::vector<const char*> cam_ptrs;
    for (const auto& c : st->camera.sources()) cam_ptrs.push_back(c.display_name.c_str());
    cam_ptrs.push_back(nullptr);
    st->cam_dd = GTK_DROP_DOWN(gtk_drop_down_new_from_strings(cam_ptrs.data()));
    set_dropdown_ellipsize(st->cam_dd, 28);
    gtk_box_append(GTK_BOX(insp_box), GTK_WIDGET(st->cam_dd));

    GtkWidget* cal_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(cal_row), gtk_label_new("Device Lens (35eq mm):"));
    GtkWidget* cal_spin = gtk_spin_button_new_with_range(12.0, 50.0, 1.0);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(cal_spin), st->framing.device_focal_35mm);
    gtk_box_append(GTK_BOX(cal_row), cal_spin);
    gtk_box_append(GTK_BOX(insp_box), cal_row);

    st->surround_btn = GTK_TOGGLE_BUTTON(gtk_toggle_button_new_with_label("Surround Director View"));
    gtk_toggle_button_set_active(st->surround_btn, TRUE);
    gtk_box_append(GTK_BOX(insp_box), GTK_WIDGET(st->surround_btn));

    const char* mask_opts[] = {"Mask: 0%", "Mask: 25%", "Mask: 50%", "Mask: 68%", "Mask: 85%", "Mask: 100%", nullptr};
    GtkWidget* mask_dd = gtk_drop_down_new_from_strings(mask_opts);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(mask_dd), 3);
    gtk_box_append(GTK_BOX(insp_box), mask_dd);

    // LUT Controls
    add_section("DISPLAY LUT (.CUBE)");
    st->lut_dd = GTK_DROP_DOWN(gtk_drop_down_new(nullptr, nullptr));
    set_dropdown_ellipsize(st->lut_dd, 28);
    refresh_lut_dropdown(st);
    gtk_box_append(GTK_BOX(insp_box), GTK_WIDGET(st->lut_dd));

    GtkWidget* lut_btn_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* load_cube_btn = gtk_button_new_with_label("Open .cube File...");
    gtk_widget_set_hexpand(load_cube_btn, TRUE);
    gtk_box_append(GTK_BOX(lut_btn_row), load_cube_btn);
    gtk_box_append(GTK_BOX(insp_box), lut_btn_row);

    GtkWidget* lut_int_lbl = gtk_label_new("LUT Intensity: 100%");
    gtk_label_set_xalign(GTK_LABEL(lut_int_lbl), 0.0f);
    gtk_box_append(GTK_BOX(insp_box), lut_int_lbl);
    GtkWidget* lut_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0.0, 100.0, 1.0);
    gtk_range_set_value(GTK_RANGE(lut_scale), 100.0);
    gtk_box_append(GTK_BOX(insp_box), lut_scale);

    GtkWidget* bake_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget* bake_lbl = gtk_label_new("Bake LUT into Saved Photo");
    gtk_widget_set_hexpand(bake_lbl, TRUE);
    gtk_label_set_xalign(GTK_LABEL(bake_lbl), 0.0f);
    GtkWidget* bake_sw = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(bake_sw), TRUE);
    gtk_box_append(GTK_BOX(bake_row), bake_lbl);
    gtk_box_append(GTK_BOX(bake_row), bake_sw);
    gtk_box_append(GTK_BOX(insp_box), bake_row);

    // Exposure Metadata
    add_section("EXPOSURE METADATA SLATE");
    GtkWidget* tstop_e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(tstop_e), st->exposure.t_stop.c_str());
    GtkWidget* shut_e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(shut_e), st->exposure.shutter.c_str());
    GtkWidget* iso_s = gtk_spin_button_new_with_range(50, 25600, 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(iso_s), st->exposure.iso);
    GtkWidget* wb_s = gtk_spin_button_new_with_range(2000, 10000, 100);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(wb_s), st->exposure.white_balance_k);

    auto add_kv = [&](const char* k, GtkWidget* w) {
        GtkWidget* r = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget* kl = gtk_label_new(k);
        gtk_widget_set_size_request(kl, 96, -1);
        gtk_label_set_xalign(GTK_LABEL(kl), 0.0f);
        gtk_widget_set_hexpand(w, TRUE);
        gtk_box_append(GTK_BOX(r), kl);
        gtk_box_append(GTK_BOX(r), w);
        gtk_box_append(GTK_BOX(insp_box), r);
    };
    add_kv("T-Stop:", tstop_e);
    add_kv("Shutter:", shut_e);
    add_kv("ISO / EI:", iso_s);
    add_kv("WB (Kelvin):", wb_s);

    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(insp_scroll), insp_box);
    gtk_revealer_set_child(st->inspector_revealer, insp_scroll);
    gtk_box_append(GTK_BOX(main_hbox), GTK_WIDGET(st->inspector_revealer));
    gtk_box_append(GTK_BOX(root_box), main_hbox);

    // Bottom Shot Name & Shutter Bar
    GtkWidget* bot_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_start(bot_bar, 12);
    gtk_widget_set_margin_end(bot_bar, 12);
    gtk_widget_set_margin_top(bot_bar, 8);
    gtk_widget_set_margin_bottom(bot_bar, 10);

    GtkWidget* shot_lbl = gtk_label_new("Shot Name:");
    st->shot_entry = GTK_ENTRY(gtk_entry_new());
    gtk_editable_set_text(GTK_EDITABLE(st->shot_entry), st->shot_name.c_str());
    gtk_widget_set_size_request(GTK_WIDGET(st->shot_entry), 200, -1);

    st->telemetry_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_set_hexpand(GTK_WIDGET(st->telemetry_label), TRUE);
    gtk_label_set_xalign(st->telemetry_label, 0.0f);

    st->open_last_btn = GTK_BUTTON(gtk_button_new_with_label("Open Last Shot"));
    gtk_widget_set_visible(GTK_WIDGET(st->open_last_btn), FALSE);

    GtkWidget* shutter_btn = gtk_button_new_with_label("●  SHUTTER");
    gtk_widget_set_name(shutter_btn, "shutter-btn");
    gtk_widget_add_css_class(shutter_btn, "destructive-action");
    gtk_widget_set_size_request(shutter_btn, 156, 48);

    gtk_box_append(GTK_BOX(bot_bar), shot_lbl);
    gtk_box_append(GTK_BOX(bot_bar), GTK_WIDGET(st->shot_entry));
    gtk_box_append(GTK_BOX(bot_bar), GTK_WIDGET(st->telemetry_label));
    gtk_box_append(GTK_BOX(bot_bar), GTK_WIDGET(st->open_last_btn));
    gtk_box_append(GTK_BOX(bot_bar), shutter_btn);
    gtk_box_append(GTK_BOX(root_box), bot_bar);

    st->status_label = GTK_LABEL(gtk_label_new(("Device: " + st->host_device_name + "  |  Ready").c_str()));
    gtk_label_set_xalign(st->status_label, 0.0f);
    gtk_widget_set_margin_start(GTK_WIDGET(st->status_label), 12);
    gtk_widget_set_margin_bottom(GTK_WIDGET(st->status_label), 6);
    gtk_box_append(GTK_BOX(root_box), GTK_WIDGET(st->status_label));

    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar_view), root_box);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(win), toolbar_view);

    // Signals
    g_signal_connect(insp_btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        gtk_revealer_set_reveal_child(s->inspector_revealer, gtk_toggle_button_get_active(b));
    }), st);

    g_signal_connect(st->sensor_dd, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        if (idx < s->sensors.size()) {
            s->selected_sensor_idx = static_cast<int>(idx);
            s->framing.sensor = s->sensors[idx];
            update_telemetry(s);
        }
    }), st);

    g_signal_connect(st->lens_dd, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        if (idx < s->lenses.size()) {
            s->selected_lens_idx = static_cast<int>(idx);
            s->framing.lens = s->lenses[idx];
            update_telemetry(s);
        }
    }), st);

    g_signal_connect(st->aspect_dd, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        if (idx < s->aspects.size()) {
            s->selected_aspect_idx = static_cast<int>(idx);
            s->framing.aspect_ratio = s->aspects[idx].ratio;
            s->framing.aspect_label = s->aspects[idx].label;
            update_telemetry(s);
        }
    }), st);

    g_signal_connect(st->open_gate_btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->framing.open_gate = gtk_toggle_button_get_active(b);
        update_telemetry(s);
    }), st);

    g_signal_connect(st->grid_dd, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        s->framing.grid_mode = static_cast<GridMode>(std::min<guint>(idx, 5));
        update_telemetry(s);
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

    g_signal_connect(st->surround_btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->framing.surround_context = gtk_toggle_button_get_active(b);
        update_telemetry(s);
    }), st);

    auto mask_cb = +[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        static constexpr double kMasks[6] = {0.0, 0.25, 0.50, 0.68, 0.85, 1.0};
        guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        if (i < 6) s->framing.mask_opacity = kMasks[i];
        update_telemetry(s);
    };
    g_signal_connect(mask_dd, "notify::selected", G_CALLBACK(mask_cb), st);

    g_signal_connect(st->lut_dd, "notify::selected", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
        if (idx < s->luts.size()) {
            s->selected_lut_idx = static_cast<int>(idx);
            s->lut_dirty = true;
            update_telemetry(s);
        }
    }), st);

    g_signal_connect(load_cube_btn, "clicked", G_CALLBACK(on_load_cube_clicked), st);

    struct ScaleCtx { AppState* st; GtkLabel* lbl; };
    auto* sc = new ScaleCtx{st, GTK_LABEL(lut_int_lbl)};
    g_object_set_data_full(G_OBJECT(win), "scale_ctx", sc, [](gpointer p) { delete static_cast<ScaleCtx*>(p); });
    g_signal_connect(lut_scale, "value-changed", G_CALLBACK(+[](GtkRange* r, gpointer data) {
        auto* c = static_cast<ScaleCtx*>(data);
        double v = gtk_range_get_value(r);
        c->st->lut_intensity = static_cast<float>(v / 100.0);
        std::string txt = "LUT Intensity: " + std::to_string(static_cast<int>(std::round(v))) + "%";
        gtk_label_set_text(c->lbl, txt.c_str());
        update_telemetry(c->st);
    }), sc);

    g_signal_connect(bake_sw, "notify::active", G_CALLBACK(+[](GObject* o, GParamSpec*, gpointer data) {
        auto* s = static_cast<AppState*>(data);
        s->lut_bake_photo = gtk_switch_get_active(GTK_SWITCH(o)) != FALSE;
    }), st);

    g_signal_connect(tstop_e, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer data) {
        static_cast<AppState*>(data)->exposure.t_stop = gtk_editable_get_text(e);
    }), st);
    g_signal_connect(shut_e, "changed", G_CALLBACK(+[](GtkEditable* e, gpointer data) {
        static_cast<AppState*>(data)->exposure.shutter = gtk_editable_get_text(e);
    }), st);
    g_signal_connect(iso_s, "value-changed", G_CALLBACK(+[](GtkSpinButton* b, gpointer data) {
        static_cast<AppState*>(data)->exposure.iso = gtk_spin_button_get_value_as_int(b);
    }), st);
    g_signal_connect(wb_s, "value-changed", G_CALLBACK(+[](GtkSpinButton* b, gpointer data) {
        static_cast<AppState*>(data)->exposure.white_balance_k = gtk_spin_button_get_value_as_int(b);
    }), st);

    g_signal_connect(shutter_btn, "clicked", G_CALLBACK(on_capture_clicked), st);
    g_signal_connect(st->open_last_btn, "clicked", G_CALLBACK(on_open_last_clicked), st);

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

    // Start camera & frame tick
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
            if (!SlateRenderer::render_reference_shot(frame, meta, lut, "/tmp/cineview_gui_smoke_shot.png")) {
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

    // Verify custom lens persistence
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

    // Verify framing optics (cropped vs open gate vs virtual wide)
    FramingConfig cfg;
    cfg.sensor = st.sensors[0]; // ALEXA 35
    cfg.lens = st.lenses[2];    // 35mm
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

    // Virtual wide test: ALEXA 65 + 16mm lens on 26mm device camera
    cfg.sensor = st.sensors[2]; // ALEXA 65 (54.12mm)
    cfg.lens = custom;
    cfg.lens.focal_length_mm = 16.0;
    cfg.lens.squeeze = 1.0;
    FramingResult r3 = compute_framing(cfg, 16.0 / 9.0);
    if (!r3.is_virtual_wide || r3.crop_factor_k <= 1.0) {
        std::cerr << "FAIL: expected virtual wide mode for ALEXA 65 + 16mm\n";
        return 1;
    }

    // Render full reference shot PNG with LUT + bottom slate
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
            std::string out_dir = (i + 1 < argc) ? argv[i + 1] : "/tmp/cineview_self_test";
            return run_headless_self_test(out_dir, argv[0]);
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
