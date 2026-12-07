#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <glib.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace cineview {

struct CameraSourceInfo {
    std::string id;
    std::string display_name;
    std::string factory_name;
    std::string prop_name;
    std::string dev_prop;
    bool is_simulator = false;
};

struct VideoFrame {
    int width = 0;
    int height = 0;
    uint64_t seq = 0;
    std::vector<uint8_t> rgba;
};

inline std::string detect_host_device_name() {
    const char* show_hw = std::getenv("CINEVIEW_SHOW_DEVICE_MODEL");
    if (show_hw && std::strcmp(show_hw, "1") == 0) {
        auto read_trimmed = [](const char* path) -> std::string {
            std::ifstream ifs(path);
            if (!ifs) return {};
            std::string s;
            std::getline(ifs, s);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
                s.pop_back();
            }
            return s;
        };

        std::string vendor = read_trimmed("/sys/devices/virtual/dmi/id/sys_vendor");
        std::string product = read_trimmed("/sys/devices/virtual/dmi/id/product_name");
        if (!product.empty() && product != "To Be Filled By O.E.M.") {
            if (!vendor.empty() && product.find(vendor) == std::string::npos) {
                return vendor + " " + product;
            }
            return product;
        }
    }
    return "Linux Workstation";
}

inline void generate_studio_simulator_frame(int w, int h, double t_sec, std::vector<uint8_t>& out_rgba) {
    out_rgba.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        float ny = static_cast<float>(y) / static_cast<float>(h);
        for (int x = 0; x < w; ++x) {
            float nx = static_cast<float>(x) / static_cast<float>(w);

            // Cinematic moody tungsten-vs-cyan location studio gradient
            float r = 0.08f + 0.10f * (1.0f - ny) + 0.28f * std::exp(-((nx - 0.36f) * (nx - 0.36f) * 9.0f + (ny - 0.42f) * (ny - 0.42f) * 7.0f));
            float g = 0.11f + 0.12f * (1.0f - ny) + 0.21f * std::exp(-((nx - 0.36f) * (nx - 0.36f) * 9.0f + (ny - 0.42f) * (ny - 0.42f) * 7.0f));
            float b = 0.16f + 0.16f * (1.0f - ny) + 0.26f * std::exp(-((nx - 0.74f) * (nx - 0.74f) * 7.0f + (ny - 0.36f) * (ny - 0.36f) * 6.0f));

            // Distant horizon & architectural silhouettes
            if (ny > 0.62f) {
                float floor_shade = 0.68f - 0.32f * (ny - 0.62f);
                r *= floor_shade;
                g *= floor_shade;
                b *= floor_shade;
            }

            // Subject silhouette + warm key light on face area (centered around 0.44, 0.44)
            float dx_head = (nx - (0.46f + 0.015f * static_cast<float>(std::sin(t_sec * 0.9)))) * 1.777f;
            float dy_head = (ny - 0.40f);
            float dist_head = std::sqrt(dx_head * dx_head + dy_head * dy_head);
            if (dist_head < 0.105f) {
                // Skin tone reference sphere with key/fill gradient
                float shade = std::clamp(0.45f + 0.55f * (0.06f - dx_head) * 6.0f, 0.15f, 1.0f);
                r = 0.76f * shade;
                g = 0.53f * shade;
                b = 0.41f * shade;
            } else if (std::abs(dx_head) < 0.17f * (0.65f + (ny - 0.48f)) && ny > 0.50f && ny < 0.86f) {
                // Dark wardrobe jacket
                r = 0.12f;
                g = 0.14f;
                b = 0.18f;
            }

            // Subtle cinema practical rim light + color checker swatches in bottom-left
            if (ny > 0.83f && ny < 0.90f && nx > 0.06f && nx < 0.30f) {
                int patch = static_cast<int>((nx - 0.06f) / 0.04f);
                static constexpr float kPatches[6][3] = {
                    {0.78f, 0.22f, 0.20f},
                    {0.85f, 0.68f, 0.20f},
                    {0.24f, 0.66f, 0.34f},
                    {0.18f, 0.58f, 0.76f},
                    {0.28f, 0.30f, 0.72f},
                    {0.88f, 0.88f, 0.88f},
                };
                if (patch >= 0 && patch < 6) {
                    r = kPatches[patch][0];
                    g = kPatches[patch][1];
                    b = kPatches[patch][2];
                }
            }

            // Gentle optical vignette
            float vx = (nx - 0.5f);
            float vy = (ny - 0.5f);
            float vig = 1.0f - 0.35f * (vx * vx + vy * vy);
            r = std::clamp(r * vig, 0.0f, 1.0f);
            g = std::clamp(g * vig, 0.0f, 1.0f);
            b = std::clamp(b * vig, 0.0f, 1.0f);

            size_t idx = (static_cast<size_t>(y) * w + x) * 4;
            out_rgba[idx + 0] = static_cast<uint8_t>(r * 255.0f);
            out_rgba[idx + 1] = static_cast<uint8_t>(g * 255.0f);
            out_rgba[idx + 2] = static_cast<uint8_t>(b * 255.0f);
            out_rgba[idx + 3] = 255;
        }
    }
}

class CameraManager {
public:
    CameraManager() = default;
    ~CameraManager() { stop(); }

    void init_gst(int* argc, char*** argv) {
        if (!gst_initialized_) {
            gst_init(argc, argv);
            gst_initialized_ = true;
        }
        refresh_sources();
    }

    void refresh_sources() {
        sources_.clear();
        if (gst_initialized_) {
            GstDeviceMonitor* monitor = gst_device_monitor_new();
            GstCaps* caps = gst_caps_new_empty_simple("video/x-raw");
            gst_device_monitor_add_filter(monitor, "Video/Source", caps);
            gst_caps_unref(caps);

            if (gst_device_monitor_start(monitor)) {
                GList* devices = gst_device_monitor_get_devices(monitor);
                int idx = 0;
                for (GList* l = devices; l != nullptr; l = l->next) {
                    GstDevice* dev = GST_DEVICE(l->data);
                    gchar* name = gst_device_get_display_name(dev);
                    GstElement* elem = gst_device_create_element(dev, "camsrc");
                    std::string factory_name;
                    std::string dev_prop;
                    if (elem) {
                        GstElementFactory* fac = gst_element_get_factory(elem);
                        if (fac) factory_name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(fac));

                        if (g_object_class_find_property(G_OBJECT_GET_CLASS(elem), "device")) {
                            gchar* d = nullptr;
                            g_object_get(elem, "device", &d, nullptr);
                            if (d) { dev_prop = d; g_free(d); }
                        } else if (g_object_class_find_property(G_OBJECT_GET_CLASS(elem), "camera-name")) {
                            gchar* d = nullptr;
                            g_object_get(elem, "camera-name", &d, nullptr);
                            if (d) { dev_prop = d; g_free(d); }
                        } else if (g_object_class_find_property(G_OBJECT_GET_CLASS(elem), "path")) {
                            gchar* d = nullptr;
                            g_object_get(elem, "path", &d, nullptr);
                            if (d) { dev_prop = d; g_free(d); }
                        }
                        gst_object_unref(elem);
                    }

                    CameraSourceInfo info;
                    info.id = "gst_" + std::to_string(idx++);
                    info.display_name = name ? name : "Camera";
                    if (!factory_name.empty()) {
                        std::string low_name = info.display_name + " " + dev_prop;
                        for (auto& ch : low_name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                        if (factory_name == "v4l2src" &&
                            (low_name.find("ipu3-imgu") != std::string::npos ||
                             low_name.find("cio2") != std::string::npos)) {
                            if (name) g_free(name);
                            continue;
                        }
                        info.display_name += " [" + factory_name + "]";
                        info.factory_name = factory_name;
                        if (!dev_prop.empty()) {
                            std::string prop_name = "device";
                            if (factory_name == "libcamerasrc") prop_name = "camera-name";
                            else if (factory_name == "pipewiresrc") prop_name = "path";
                            info.prop_name = std::move(prop_name);
                            info.dev_prop = std::move(dev_prop);
                        }
                        sources_.push_back(std::move(info));
                    }
                    if (name) g_free(name);
                }
                g_list_free_full(devices, g_object_unref);
                gst_device_monitor_stop(monitor);
            }
            g_object_unref(monitor);
        }

        // Prioritize PipeWire and libcamera before raw V4L2 nodes (important on Surface/MIPI cameras)
        auto source_rank = [](const CameraSourceInfo& s) -> int {
            if (s.factory_name == "pipewiresrc") return 0;
            if (s.factory_name == "libcamerasrc") return 1;
            if (s.factory_name == "v4l2src") return 2;
            return 3;
        };
        std::stable_sort(sources_.begin(), sources_.end(), [&](const CameraSourceInfo& a, const CameraSourceInfo& b) {
            return source_rank(a) < source_rank(b);
        });

        bool has_pipewire = std::any_of(sources_.begin(), sources_.end(), [](const CameraSourceInfo& s) {
            return s.factory_name == "pipewiresrc";
        });
        bool has_libcamera = std::any_of(sources_.begin(), sources_.end(), [](const CameraSourceInfo& s) {
            return s.factory_name == "libcamerasrc";
        });
        if (!has_pipewire) {
            sources_.insert(sources_.begin(), {"auto_pipewire", "PipeWire Camera (Auto)", "pipewiresrc", "", "", false});
        }
        if (!has_libcamera) {
            auto it = std::find_if(sources_.begin(), sources_.end(), [&](const CameraSourceInfo& s) {
                return source_rank(s) >= 2;
            });
            sources_.insert(it, {"auto_libcamera", "libcamera (Auto)", "libcamerasrc", "", "", false});
        }

        sources_.push_back({
            "simulator",
            "Cinema Studio Simulator (Test Scene)",
            "simulator",
            "",
            "",
            true
        });
    }

    const std::vector<CameraSourceInfo>& sources() const { return sources_; }
    const CameraSourceInfo& active_source() const { return active_source_; }
    size_t active_index() const { return active_index_; }

    bool start(size_t index) {
        stop();
        if (sources_.empty()) refresh_sources();
        if (index >= sources_.size()) index = 0;

        active_index_ = index;
        active_source_ = sources_[index];
        if (active_source_.is_simulator) {
            start_simulator();
            return true;
        }

        if (start_gst_pipeline(active_source_)) {
            return true;
        }

        // Automatic fallback to simulator if physical camera cannot open
        for (size_t i = 0; i < sources_.size(); ++i) {
            if (sources_[i].is_simulator) {
                active_index_ = i;
                active_source_ = sources_[i];
                active_source_.display_name = "Cinema Studio Simulator (Fallback)";
                break;
            }
        }
        start_simulator();
        return false;
    }

    void stop() {
        sim_running_ = false;
        if (sim_thread_.joinable()) sim_thread_.join();

        if (pipeline_) {
            gst_element_set_state(pipeline_, GST_STATE_NULL);
            gst_object_unref(pipeline_);
            pipeline_ = nullptr;
            appsink_ = nullptr;
        }
    }

    bool copy_latest_frame(VideoFrame& dst) {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (latest_.width <= 0 || latest_.height <= 0 || latest_.rgba.empty()) return false;
        if (dst.seq == latest_.seq) return false;
        dst = latest_;
        return true;
    }

    VideoFrame snapshot_frame() {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (latest_.width > 0 && !latest_.rgba.empty()) return latest_;
        VideoFrame fallback;
        fallback.width = 1280;
        fallback.height = 720;
        fallback.seq = 1;
        generate_studio_simulator_frame(1280, 720, 0.0, fallback.rgba);
        return fallback;
    }

private:
    bool start_gst_pipeline(const CameraSourceInfo& src_info) {
        if (!gst_initialized_ || src_info.factory_name.empty()) return false;

        GstElement* pipe = gst_pipeline_new("cineview-pipeline");
        GstElement* src = gst_element_factory_make(src_info.factory_name.c_str(), "src");
        GstElement* conv = gst_element_factory_make("videoconvert", "conv");
        GstElement* scale = gst_element_factory_make("videoscale", "scale");
        GstElement* capsfilter = gst_element_factory_make("capsfilter", "caps");
        GstElement* sink = gst_element_factory_make("appsink", "sink");

        if (!pipe || !src || !conv || !scale || !capsfilter || !sink) {
            if (pipe) gst_object_unref(pipe);
            if (src) gst_object_unref(src);
            if (conv) gst_object_unref(conv);
            if (scale) gst_object_unref(scale);
            if (capsfilter) gst_object_unref(capsfilter);
            if (sink) gst_object_unref(sink);
            return false;
        }

        if (!src_info.prop_name.empty() && !src_info.dev_prop.empty() &&
            g_object_class_find_property(G_OBJECT_GET_CLASS(src), src_info.prop_name.c_str())) {
            g_object_set(G_OBJECT(src), src_info.prop_name.c_str(), src_info.dev_prop.c_str(), nullptr);
        }

        GstCaps* caps = gst_caps_from_string("video/x-raw,format=RGBA,width=[640,1920],height=[360,1080]");
        g_object_set(G_OBJECT(capsfilter), "caps", caps, nullptr);
        gst_caps_unref(caps);

        g_object_set(G_OBJECT(sink),
                     "max-buffers", 2,
                     "drop", TRUE,
                     "emit-signals", TRUE,
                     "sync", FALSE,
                     nullptr);

        gst_object_ref(sink);
        gst_bin_add_many(GST_BIN(pipe), src, conv, scale, capsfilter, sink, nullptr);
        if (!gst_element_link_many(src, conv, scale, capsfilter, sink, nullptr)) {
            gst_object_unref(sink);
            gst_object_unref(pipe);
            return false;
        }

        g_signal_connect(sink, "new-sample", G_CALLBACK(on_new_sample_cb), this);
        GstStateChangeReturn ret = gst_element_set_state(pipe, GST_STATE_PLAYING);
        if (ret == GST_STATE_CHANGE_FAILURE) {
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(sink);
            gst_object_unref(pipe);
            return false;
        }

        // Wait briefly for transition or error
        GstState state = GST_STATE_NULL;
        gst_element_get_state(pipe, &state, nullptr, 600 * GST_MSECOND);
        if (state != GST_STATE_PLAYING && state != GST_STATE_PAUSED) {
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(sink);
            gst_object_unref(pipe);
            return false;
        }

        gst_object_unref(sink);
        pipeline_ = pipe;
        appsink_ = GST_APP_SINK(sink);
        return true;
    }

    static GstFlowReturn on_new_sample_cb(GstAppSink* sink, gpointer user_data) {
        auto* self = static_cast<CameraManager*>(user_data);
        GstSample* sample = gst_app_sink_pull_sample(sink);
        if (!sample) return GST_FLOW_OK;

        GstCaps* caps = gst_sample_get_caps(sample);
        GstBuffer* buf = gst_sample_get_buffer(sample);
        GstVideoInfo vinfo;
        if (caps && buf && gst_video_info_from_caps(&vinfo, caps)) {
            GstMapInfo map;
            if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
                int w = GST_VIDEO_INFO_WIDTH(&vinfo);
                int h = GST_VIDEO_INFO_HEIGHT(&vinfo);
                int stride = GST_VIDEO_INFO_PLANE_STRIDE(&vinfo, 0);
                size_t row_bytes = (w > 0) ? static_cast<size_t>(w) * 4 : 0;
                if (w > 0 && h > 0 && w <= 8192 && h <= 8192 &&
                    stride > 0 && static_cast<size_t>(stride) >= row_bytes) {
                    size_t required = static_cast<size_t>(h - 1) * static_cast<size_t>(stride) + row_bytes;
                    if (map.size >= required) {
                        std::lock_guard<std::mutex> lock(self->frame_mutex_);
                        self->latest_.width = w;
                        self->latest_.height = h;
                        self->latest_.rgba.resize(static_cast<size_t>(w) * h * 4);
                        for (int y = 0; y < h; ++y) {
                            std::memcpy(self->latest_.rgba.data() + static_cast<size_t>(y) * row_bytes,
                                        map.data + static_cast<size_t>(y) * static_cast<size_t>(stride),
                                        row_bytes);
                        }
                        ++self->latest_.seq;
                    }
                }
                gst_buffer_unmap(buf, &map);
            }
        }
        gst_sample_unref(sample);
        return GST_FLOW_OK;
    }

    void start_simulator() {
        sim_running_ = true;
        sim_thread_ = std::thread([this]() {
            double t = 0.0;
            std::vector<uint8_t> buf;
            while (sim_running_) {
                generate_studio_simulator_frame(1280, 720, t, buf);
                {
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    latest_.width = 1280;
                    latest_.height = 720;
                    latest_.rgba = buf;
                    ++latest_.seq;
                }
                t += 0.05;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });
    }

    bool gst_initialized_ = false;
    std::vector<CameraSourceInfo> sources_;
    CameraSourceInfo active_source_;
    size_t active_index_ = 0;
    GstElement* pipeline_ = nullptr;
    GstAppSink* appsink_ = nullptr;
    std::mutex frame_mutex_;
    VideoFrame latest_;
    std::atomic<bool> sim_running_{false};
    std::thread sim_thread_;
};

} // namespace cineview
