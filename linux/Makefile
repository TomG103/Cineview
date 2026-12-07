CXX := g++
CXXFLAGS := -std=c++20 -O2 -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fPIE '-ffile-prefix-map=$(CURDIR)=.' -Wall -Wextra -Wno-unused-parameter
LDFLAGS := -pie -Wl,-z,relro,-z,now
PKGS := gtk4 libadwaita-1 epoxy gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0 json-glib-1.0 pangocairo

PKG_CFLAGS := $(shell pkg-config --cflags $(PKGS))
PKG_LIBS   := $(shell pkg-config --libs $(PKGS))

TARGET := ../dist/linux/cineview
SRCS   := src/main.cpp
HDRS   := src/optics.hpp src/cube_lut.hpp src/camera_gst.hpp src/slate_renderer.hpp

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(PKG_CFLAGS) $(SRCS) -o $@ $(LDFLAGS) $(PKG_LIBS)

clean:
	rm -f $(TARGET)
