# Built on the machine it runs on. /usr/local may hold the rtl-sdr-blog driver (needed for the V4 dongle),
# which must win over the system's librtlsdr at run time as well: hence the rpath.
ARCH    ?= $(if $(filter aarch64 arm%,$(shell uname -m)),-mcpu=native,-march=native)
CXXFLAGS = -std=c++17 -O3 -ffast-math -fno-finite-math-only $(ARCH) -Wall -I/usr/local/include
LDFLAGS  = -L/usr/local/lib -Wl,-rpath,/usr/local/lib -Wl,--disable-new-dtags
LDLIBS   = -lrtlsdr -lfftw3f -lopus -lcrypto -lpthread

metrosdr: main.cpp detect.h cw.h clean.h voice.h rds.h ctcss.h digi.h sstv.h rtty.h ft8.h ft8_tables.h adsb.h
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS) $(LDLIBS)

clean:
	rm -f metrosdr
