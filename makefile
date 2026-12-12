# Build with MinGW-w64 (32-bit). MilkShape 3D 1.8.x is a 32-bit program, so the DLLs must be 32-bit too.
#   make            build both plugins
#   make gltf       build only the glTF exporter
#   make probe      build only the bone/vertex diagnostic plugin
#   make stb        download stb_image.h and stb_image_write.h (needed once)
#   make move DEST_DIR=/path/to/MilkShape   build and copy both DLLs there
#   make clean
# Use a different compiler with: make CXX=your-i686-compiler

CXX       = i686-w64-mingw32-g++
CXXFLAGS  = -shared -static-libgcc -static-libstdc++ -O2 -Wall -Wno-unused-function
LDFLAGS   = -luser32 -lcomdlg32
HDRS      = msPlugIn.h msLib.h
DEST_DIR ?=

GLTF_DLL  = msGltf.dll
GLTF_SRC  = msGltf.cpp stb_impl.cpp
GLTF_DEF  = msGltf.def

PROBE_DLL = msBoneProbe.dll
PROBE_SRC = msBoneProbe.cpp
PROBE_DEF = msBoneProbe.def

STB_URL   = https://raw.githubusercontent.com/nothings/stb/master

all: $(GLTF_DLL) $(PROBE_DLL)
gltf:  $(GLTF_DLL)
probe: $(PROBE_DLL)

$(GLTF_DLL): $(GLTF_SRC) $(GLTF_DEF) $(HDRS) stb_image.h stb_image_write.h
	$(CXX) $(CXXFLAGS) -o $@ $(GLTF_SRC) $(GLTF_DEF) $(LDFLAGS)
	@echo "Built $@"

$(PROBE_DLL): $(PROBE_SRC) $(PROBE_DEF) $(HDRS)
	$(CXX) $(CXXFLAGS) -o $@ $(PROBE_SRC) $(PROBE_DEF) $(LDFLAGS)
	@echo "Built $@"

stb_image.h stb_image_write.h:
	@echo "Downloading $@ ..."
	curl -fL -o $@ $(STB_URL)/$@

stb: stb_image.h stb_image_write.h

move: all
	@test -n "$(DEST_DIR)" || (echo "Usage: make move DEST_DIR=/path/to/MilkShape" && false)
	cp $(GLTF_DLL) $(PROBE_DLL) "$(DEST_DIR)"
	@echo "Copied to $(DEST_DIR)"

clean:
	rm -f $(GLTF_DLL) $(PROBE_DLL)

.PHONY: all gltf probe stb move clean
