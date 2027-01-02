DEBUG=0
PERF_TEST=0
HAVE_SHARED_CONTEXT=0
WITH_CRC=brumme
FORCE_GLES=0
HAVE_OPENGL=1
HAVE_VULKAN_DEBUG=0
GLIDEN64=0
GLIDEN64ES=0
HAVE_RSP_DUMP=0
HAVE_RDP_DUMP=0
HAVE_GLIDE64=1
HAVE_GLIDEN64=1
HAVE_GLN64=1
HAVE_RICE=1
HAVE_PARALLEL?=0
HAVE_PARALLEL_RSP?=0
HAVE_THR_AL?=1
STATIC_LINKING=0
HAVE_LTCG ?= 0

ifeq ($(ECHO),1)
    E := 1
endif

DYNAFLAGS :=
INCFLAGS  :=
COREFLAGS :=
CPUFLAGS  :=
GLFLAGS   :=

UNAME=$(shell uname -a)

SPACE :=
SPACE := $(SPACE) $(SPACE)
BACKSLASH :=
BACKSLASH := \$(BACKSLASH)
filter_out1 = $(filter-out $(firstword $1),$1)
filter_out2 = $(call filter_out1,$(call filter_out1,$1))

ifeq ($(HAVE_VULKAN_DEBUG),1)
HAVE_RSP_DUMP=1
HAVE_RDP_DUMP=1
endif

# Dirs
ROOT_DIR := .
LIBRETRO_DIR := $(ROOT_DIR)/libretro

ifeq ($(platform),)
   platform = unix
   ifeq ($(UNAME),)
      platform = win
   else ifneq ($(findstring MINGW,$(UNAME)),)
      platform = win
   else ifneq ($(findstring Darwin,$(UNAME)),)
      platform = osx
   else ifneq ($(findstring win,$(UNAME)),)
      platform = win
   endif
else ifneq (,$(findstring armv,$(platform)))
   override platform += unix
else ifneq (,$(findstring rpi,$(platform)))
   override platform += unix
else ifneq (,$(findstring odroid,$(platform)))
   override platform += unix
else ifneq (,$(findstring webos,$(platform)))
   override platform += unix
endif

# system platform
system_platform = unix
ifeq ($(shell uname -a),)
   EXE_EXT = .exe
   system_platform = win
else ifneq ($(findstring Darwin,$(shell uname -a)),)
   system_platform = osx
   arch = intel
	ifeq ($(shell uname -p),arm)
		arch = arm
	endif
ifeq ($(shell uname -p),powerpc)
   arch = ppc
endif
else ifneq ($(findstring MINGW,$(shell uname -a)),)
   system_platform = win
endif

# Cross compile ?

ifeq (,$(ARCH))
   ARCH = $(shell uname -m)
endif

# Target Dynarec
WITH_DYNAREC = $(ARCH)

ifeq ($(ARCH), $(filter $(ARCH), i386 i686))
   WITH_DYNAREC = x86
else ifeq ($(ARCH), $(filter $(ARCH), arm))
   WITH_DYNAREC = arm
else ifeq ($(ARCH), $(filter $(ARCH), aarch64 arm64))
   WITH_DYNAREC = aarch64
endif

ifeq ($(HAVE_VULKAN_DEBUG),1)
TARGET_NAME := parallel_n64_debug
else
TARGET_NAME := parallel_n64
endif

CC_AS ?= $(CC)

GIT_VERSION ?= " $(shell git rev-parse --short HEAD || echo unknown)"
ifneq ($(GIT_VERSION)," unknown")
   COREFLAGS += -DGIT_VERSION=\"$(GIT_VERSION)\"
endif

# Switch 2 dynamic core (libounce)
ifeq ($(platform), libounce)
   include $(DEVKITPRO)/libounce/switch2_rules
   TARGET := $(TARGET_NAME)_libretro_libounce.elf
   CC := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
   CXX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-g++
   AR := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-ar
   WITH_DYNAREC := aarch64
   HAVE_PARALLEL := 0
   HAVE_PARALLEL_RSP := 0
   override HAVE_GLN64 := 0
   override HAVE_RICE := 0

   GLES := 1
   GLES3 := 1
   GL_LIB :=

   fpic := $(SWITCH2_SHARED_ARCH)

   CPUFLAGS += $(SWITCH2_CPU) -mtp=soft
   COREFLAGS += -D__SWITCH__ -D__SWITCH2__ -DHAVE_LIBNX

   INCFLAGS_PLATFORM += -I$(DEVKITPRO)/portlibs/switch2/include
   INCFLAGS_PLATFORM += -I$(DEVKITPRO)/portlibs/switch/include
   INCFLAGS_PLATFORM += -I$(DEVKITPRO)/libounce/include

   LDFLAGS += -shared
   LDFLAGS += -Wl,-soname,$(TARGET:.elf=.nro)
   LDFLAGS += -Wl,--version-script=$(abspath $(LIBRETRO_DIR)/link.T)

   LIBS += -lnx
   LIBS += -lEGL -lGLESv2

   # The renderer for the frontend's deko3d driver too, drako3d here, where
   # the SDK has its header and uam2's runtime library, which makes the
   # shaders (github.com/ouncebrew/uam2)
   HAVE_DEKO3D ?= $(if $(and $(wildcard $(LIBNX)/include/drako3d.h),$(wildcard $(DEVKITPRO)/portlibs/switch2/lib/libuam2rt.a)),1,0)
   ifeq ($(HAVE_DEKO3D),1)
      HAVE_DEKO3D_VULKAN ?= 1
      LIBS += -L$(DEVKITPRO)/portlibs/switch2/lib -luam2rt -lstdc++
   endif

# Switch (libnx): a static core, linked into the frontend's Makefile.libnx.
# HAVE_DEKO3D=1 has the renderer for the frontend's deko3d driver, whose
# library the frontend links; in a frontend without either it is OpenGL.
else ifeq ($(platform), libnx)
   TARGET := $(TARGET_NAME)_libretro_$(platform).a
   CC := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc
   CXX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-g++
   AR := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-gcc-ar
   STATIC_LINKING := 1
   WITH_DYNAREC := aarch64
   HAVE_PARALLEL := 0
   HAVE_PARALLEL_RSP := 0
   HAVE_DEKO3D ?= 0
   GL_LIB :=
   CPUFLAGS += -march=armv8-a+crc+fp+simd -mtune=cortex-a57 -mtp=soft -fPIE -ffunction-sections
   COREFLAGS += -D__SWITCH__ -DHAVE_LIBNX
   INCFLAGS_PLATFORM += -I$(DEVKITPRO)/libnx/include -I$(DEVKITPRO)/portlibs/switch/include

# Unix
else ifneq (,$(findstring unix,$(platform)))
   TARGET := $(TARGET_NAME)_libretro.so
   LDFLAGS += -shared -Wl,--no-undefined
   ifeq ($(DEBUG_JIT),)
      LDFLAGS += -Wl,--version-script=$(LIBRETRO_DIR)/link.T
   endif
   fpic = -fPIC

   HAVE_THR_AL=1
   LDFLAGS += -lpthread
   # clock_gettime (libretro-common features_cpu.c) lives in librt on
   # pre-2.17 glibc and some cross toolchains; harmless on modern glibc
   # where it is in libc (the linker drops the unused -lrt).
   LDFLAGS += -lrt
   # dlopen (GLideN64's GraphicBuffer loader) lives in libdl before glibc
   # 2.34; the link is --no-undefined, so it has to be named.
   LDFLAGS += -ldl
   # deko3d here is a test's, in software: its header, and its calls found
   # in the program that loads the core (tools/lrhost_deko3d.c)
   ifeq ($(HAVE_DEKO3D),1)
      INCFLAGS_PLATFORM += -Itools/deko3d
      LDFLAGS += -Wl,-z,undefs
   endif
   # And so is Metal (tools/lrhost_metal.c)
   ifeq ($(HAVE_VKR_METAL),1)
      METAL_HEADERS ?= tools/metal/include
      LDFLAGS += -Wl,-z,undefs
   endif



   ifeq ($(FORCE_GLES),1)
      GLES = 1
   else ifneq (,$(findstring gles,$(platform)))
      GLES = 1
   endif

   # Raspberry Pi
   ifneq (,$(findstring rpi,$(platform)))
      GLES = 1
      WITH_DYNAREC=arm

      ifeq (,$(findstring mesa,$(platform)))
         INCFLAGS += -I/opt/vc/include -I/opt/vc/include/interface/vcos -I/opt/vc/include/interface/vcos/pthreads
      endif

      ifneq (,$(findstring rpi2,$(platform)))
         CPUFLAGS += -DNO_ASM -DARM -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE
         CPUFLAGS += -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard
         HAVE_NEON = 1
      else ifneq (,$(findstring rpi3,$(platform)))
         CPUFLAGS += -DNO_ASM -DARM -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE
         CPUFLAGS += -mcpu=cortex-a53 -mfpu=neon-fp-armv8 -mfloat-abi=hard
         HAVE_NEON = 1
      # Raspberry pi 4 in 64bit mode with VULKAN
      else ifneq (,$(findstring rpi4_64,$(platform)))
         CPUFLAGS += -DNO_ASM -DARM -DARM_ASM -DDONT_WANT_ARM_OPTIMIZATIONS -DCLASSIC -DARM64
         CPUFLAGS += -march=armv8-a+crc+simd -mtune=cortex-a72
         HAVE_PARALLEL = 1
         WITH_DYNAREC = aarch64
         HAVE_NEON = 0
         HAVE_OPENGL = 0
         GLES = 0
      else
         CPUFLAGS += -DARMv5_ONLY -DNO_ASM
      endif

   endif
   
   # ODROIDs
   ifneq (,$(findstring odroid,$(platform)))
      BOARD ?= $(shell cat /proc/cpuinfo | grep -i odroid | awk '{print $$3}')
      GLES = 1
      CPUFLAGS += -DNO_ASM -DARM -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE
      CPUFLAGS += -marm -mfloat-abi=hard
      HAVE_NEON = 1
      WITH_DYNAREC=arm
      ifneq (,$(findstring ODROIDC,$(BOARD)))
         # ODROID-C1
         CPUFLAGS += -mcpu=cortex-a5 -mfpu=neon
      else ifneq (,$(findstring ODROID-XU,$(BOARD)))
         # ODROID-XU3 XU4 and XU3-Lite
         CPUFLAGS += -mcpu=cortex-a15 -mtune=cortex-a15.cortex-a7 -mfpu=neon-vfpv4
      else
         # ODROID-U3, U2, X2 & X
          CPUFLAGS += -mcpu=cortex-a9 -mfpu=neon
      endif
   endif
   
   # webOS
   ifneq (,$(findstring webos,$(platform)))
      GLES = 1
      GL_LIB := -lGLESv2
      ifneq (,$(findstring aarch64,$(CROSS_COMPILE)))
         CPUFLAGS += -DARM -DDONT_WANT_ARM_OPTIMIZATIONS -DARM64
         WITH_DYNAREC=aarch64
         HAVE_NEON = 0
      else
         CPUFLAGS += -DARM -D__arm__ -D__NEON_OPT -DNOSSE
         CPUFLAGS += -marm -mfloat-abi=softfp
         CPUFLAGS += -mcpu=cortex-a9 -mfpu=neon
         WITH_DYNAREC=arm
         HAVE_NEON = 1
      endif
      LDFLAGS += -static-libgcc -static-libstdc++
   endif

   # Classic Platforms ####################
   # Platform affix = classic_<ISA>_<µARCH>
   # Help at https://modmyclassic.com/comp

   # (armv7 a7, hard point, neon based) ### 
   # NESC, SNESC, C64 mini 
   ifneq (,$(findstring classic_armv7_a7, $(platform)))
      GLES = 1
      HAVE_NEON = 1
      WITH_DYNAREC=arm
      ASFLAGS += -D__ARM_NEON__ -marm -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard
      CPUFLAGS += -DNO_ASM -DARM -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE -DCLASSIC
      CPUFLAGS += -Ofast \
      -flto=4 -fwhole-program -fuse-linker-plugin \
      -fdata-sections -ffunction-sections -Wl,--gc-sections \
      -fno-stack-protector -fno-ident -fomit-frame-pointer \
      -falign-functions=1 -falign-jumps=1 -falign-loops=1 \
      -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-unroll-loops \
      -fmerge-all-constants -fno-math-errno \
      -marm -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard
      LDFLAGS += -marm -mtune=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard
      CPUFLAGS += -march=armv7ve
      # If gcc is 5.0 or later
      ifeq ($(shell echo `$(CC) -dumpversion` ">= 5" | bc -l), 1)
         LDFLAGS += -static-libgcc -static-libstdc++
      endif
   endif  
   
   
   # (armv8 a35, hard point, neon based) ###
   # PlayStation Classic
   ifneq (,$(findstring classic_armv8_a35, $(platform)))
      GLES = 1
      HAVE_NEON = 1
      WITH_DYNAREC=arm
      ASFLAGS += -D__ARM_NEON__ -marm -mtune=cortex-a35 -mfpu=neon-fp-armv8 -mfloat-abi=hard
      CPUFLAGS += -DNO_ASM -DARM -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE -DCLASSIC
      CPUFLAGS += -Ofast \
      -flto -fwhole-program -fuse-linker-plugin \
      -fdata-sections -ffunction-sections -Wl,--gc-sections \
      -fno-stack-protector -fno-ident -fomit-frame-pointer \
      -falign-functions=1 -falign-jumps=1 -falign-loops=1 \
      -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-unroll-loops \
      -fmerge-all-constants -fno-math-errno \
      -marm -mtune=cortex-a35 -mfpu=neon-fp-armv8 -mfloat-abi=hard
      LDFLAGS += -marm -mtune=cortex-a35 -mfpu=neon-fp-armv8 -mfloat-abi=hard
      CPUFLAGS += -march=armv8-a
      LDFLAGS += -static-libgcc -static-libstdc++
   endif

   #######################################
   # Generic ARMV8 - cross - No GL 
   ifneq (,$(findstring armv8,$(platform)))
      CC = aarch64-linux-gnu-gcc
      CXX = aarch64-linux-gnu-g++
      CPUFLAGS += -DNO_ASM -DARM -DARM_ASM -DDONT_WANT_ARM_OPTIMIZATIONS -DCLASSIC -DARM64
      LDFLAGS += -static-libgcc -static-libstdc++
      GLES = 0
      HAVE_NEON = 0
      WITH_DYNAREC=aarch64
      ifneq (,$(findstring neon,$(platform)))
         CPUFLAGS += -D__NEON_OPT -mfpu=neon
         HAVE_NEON = 1
      endif
   endif

   #######################################
   # Generic ARM
   ifneq (,$(findstring armv,$(platform)))
      CPUFLAGS += -DNO_ASM -DARM -D__arm__ -DARM_ASM -DNOSSE
      WITH_DYNAREC=arm
      ifneq (,$(findstring neon,$(platform)))
         CPUFLAGS += -D__NEON_OPT -mfpu=neon
         HAVE_NEON = 1
      endif
      PLATFORM_EXT := unix
   endif

# i.MX6
else ifneq (,$(findstring imx6,$(platform)))
   TARGET := $(TARGET_NAME)_libretro.so
   LDFLAGS += -shared -Wl,--version-script=$(LIBRETRO_DIR)/link.T
   fpic = -fPIC
   GLES = 1
   CPUFLAGS += -DNO_ASM
   PLATFORM_EXT := unix
   WITH_DYNAREC=arm
   HAVE_NEON=1

# OS X
else ifneq (,$(findstring osx,$(platform)))
   TARGET := $(TARGET_NAME)_libretro.dylib
   LDFLAGS += -dynamiclib
   MINVERSION := -mmacosx-version-min=10.7
   OSXVER = `sw_vers -productVersion | cut -d. -f 2`
   OSX_LT_MAVERICKS = `(( $(OSXVER) <= 9)) && echo "YES"`
   LDFLAGS += $(MINVERSION)
   LDFLAGS += -stdlib=libc++
   fpic = -fPIC

   PLATCFLAGS += -D__MACOSX__ -DOSX
   PLATFORM_EXT := unix
   # The renderer for the frontend's Metal driver: it sends its messages
   # through the Objective-C runtime and links nothing else
   HAVE_VKR_METAL ?= 1
   ifeq ($(HAVE_VKR_METAL),1)
      LDFLAGS += -lobjc
      # and parallel-RDP on that driver, a choice beside the others
      HAVE_PARALLEL = 1
   endif
   PLATCFLAGS += -DHAVE_POSIX_MEMALIGN

	COREFLAGS += -DOS_MAC_OS_X
	CXXFLAGS  += -stdlib=libc++

   # Target Dynarec
   ifeq ($(ARCH), $(filter $(ARCH), ppc))
      WITH_DYNAREC =
   endif

   # Native Apple Silicon: uname -m reports arm64, the dynarec backend is
   # the same aarch64 one the cross-compile path uses. NO_ASM must stay
   # off - it compiles out dynarec_setup_code() in r4300.c, which would
   # leave the dynarec selectable but broken.
   ifeq ($(arch), arm)
		CFLAGS +=   -DDONT_WANT_ARM_OPTIMIZATIONS -D__NEON_OPT 
		CPPFLAGS += -DDONT_WANT_ARM_OPTIMIZATIONS -D__NEON_OPT
		CXXFLAGS += -DDONT_WANT_ARM_OPTIMIZATIONS -D__NEON_OPT
		HAVE_NEON=1
		MINVERSION := -mmacosx-version-min=11.0
		WITH_DYNAREC = aarch64
   endif

   ifeq ($(CROSS_COMPILE),1)
		LIBRETRO_APPLE_TARGET := $(LIBRETRO_APPLE_PLATFORM)
		ifneq (,$(findstring arm,$(LIBRETRO_APPLE_PLATFORM)))
			# (a version in the target wins over MINVERSION: arm64 objects
			# were built for 10.15, which no such Mac runs)
			LIBRETRO_APPLE_TARGET := $(firstword $(subst -apple-macos, ,$(LIBRETRO_APPLE_PLATFORM)))-apple-macos
			CFLAGS +=   -DDONT_WANT_ARM_OPTIMIZATIONS -D__NEON_OPT
			CPPFLAGS += -DDONT_WANT_ARM_OPTIMIZATIONS -D__NEON_OPT
			CXXFLAGS += -DDONT_WANT_ARM_OPTIMIZATIONS -D__NEON_OPT
			CPUFLAGS += -fno-stack-protector -fomit-frame-pointer
			HAVE_NEON=1
			MINVERSION := -mmacosx-version-min=11.0
			WITH_DYNAREC = aarch64
		endif

		TARGET_RULE   = -target $(LIBRETRO_APPLE_TARGET) -isysroot $(LIBRETRO_APPLE_ISYSROOT)
		CFLAGS   += $(TARGET_RULE)
		CPPFLAGS += $(TARGET_RULE)
		CXXFLAGS += $(TARGET_RULE)
		LDFLAGS  += $(TARGET_RULE)
   endif

	CFLAGS  += $(ARCHFLAGS)
	CXXFLAGS  += $(ARCHFLAGS)
	LDFLAGS += $(ARCHFLAGS)
	CC_AS = perl ./tools/gas-preprocessor-new.pl -arch arm64 -- $(CC)
	# The .S linkage object (linkage_aarch64.S) is assembled via CC_AS, which
	# otherwise inherits no deployment target and gets stamped with the SDK
	# default (e.g. macOS 13.0), producing a "built for newer macOS version than
	# being linked" warning against the 11.0 link. Pass MINVERSION through
	# ASFLAGS so the object's minimum-OS load command matches the rest of the build.
	ASFLAGS += $(MINVERSION)
	# Same reasoning for the C/C++ objects: with -flto -fwhole-program the final
	# code generation happens at link time from the bitcode, and its deployment
	# target comes from the per-TU compile flags, not LDFLAGS. Without MINVERSION
	# in CFLAGS/CXXFLAGS the LTO intermediate (/tmp/lto.o) defaults to the SDK
	# version and triggers the same "newer macOS version" warning. MINVERSION is
	# final here (after the arch reassignment above), so add it to both.
	CFLAGS   += $(MINVERSION)
	CXXFLAGS += $(MINVERSION)
# iOS
else ifneq (,$(findstring ios,$(platform)))
   ifeq ($(IOSSDK),)
      IOSSDK := $(shell xcodebuild -version -sdk iphoneos Path)
   endif

   TARGET := $(TARGET_NAME)_libretro_ios.dylib
   DEFINES += -DIOS
   HAVE_OPENGL=0
   WITH_DYNAREC=
   PLATFORM_EXT := unix
   MINVERSION :=

   HAVE_PARALLEL=0
   PLATCFLAGS += -DHAVE_POSIX_MEMALIGN -DNO_ASM
   PLATCFLAGS += -DIOS
   CPUFLAGS += -DNO_ASM  -DARM -D__arm__ -DARM_ASM -D__NEON_OPT
   LDFLAGS += -dynamiclib

   fpic = -fPIC
   ifeq ($(platform),ios-arm64)
      CC = clang -arch arm64 -isysroot $(IOSSDK)
      CXX = clang++ -arch arm64 -isysroot $(IOSSDK)
      CFLAGS += -DDONT_WANT_ARM_OPTIMIZATIONS
      CXXFLAGS += -Wc++11-extensions -std=c++11 -stdlib=libc++ -Wc++11-long-long
      # The renderer for the frontend's Metal driver brings GLideN64, Glide64,
      # Rice and glN64 here, which have no OpenGL (Makefile.common); GLideN64's
      # NEON code is what -D__NEON_OPT above asks for.
      HAVE_VKR_METAL ?= 1
      HAVE_NEON=$(HAVE_VKR_METAL)
      ifeq ($(HAVE_VKR_METAL),1)
         LDFLAGS += -lobjc
         HAVE_PARALLEL=1
      endif
   else
      # -mcpu=cortex-a8 is only valid for a pure 32-bit armv7 invocation.
      # clang rejects it when arm64 is also in the target arch list (e.g. the
      # fat armv7+arm64 ios10 super-script build, which sets both -arch flags
      # in CC), so only emit it when arm64 is not among the target arches.
      CPUFLAGS += -mfpu=neon -mfloat-abi=softfp
      ifeq (,$(findstring arm64,$(CC)))
         CPUFLAGS += -marm -mcpu=cortex-a8
         CC = clang -arch armv7 -isysroot $(IOSSDK)
         CXX = clang++ -arch armv7 -isysroot $(IOSSDK)
      endif
      PLATCFLAGS += -marm
      HAVE_NEON=1
   endif
   CC_AS = perl ./tools/gas-preprocessor.pl $(CC)
ifeq ($(platform),$(filter $(platform),ios9 ios-arm64))
      MINVERSION = -miphoneos-version-min=8.0
   else
      MINVERSION = -miphoneos-version-min=5.0
   endif
   PLATCFLAGS += $(MINVERSION)
   LDFLAGS += $(MINVERSION)

else ifeq ($(platform), tvos-arm64)
   ifeq ($(IOSSDK),)
      IOSSDK := $(shell xcodebuild -version -sdk appletvos Path)
   endif

   TARGET := $(TARGET_NAME)_libretro_tvos.dylib
   DEFINES += -DIOS
   WITH_DYNAREC=
   PLATFORM_EXT := unix
   MINVERSION :=

   HAVE_PARALLEL=0
   PLATCFLAGS += -DHAVE_POSIX_MEMALIGN -DNO_ASM
   PLATCFLAGS += -DIOS
   CPUFLAGS += -DNO_ASM  -DARM -D__arm__ -DARM_ASM -D__NEON_OPT
   LDFLAGS += -dynamiclib

   fpic = -fPIC
   HAVE_OPENGL=0
      CC = cc -arch arm64 -isysroot $(IOSSDK)
      CXX = c++ -arch arm64 -isysroot $(IOSSDK)
      CFLAGS += -DDONT_WANT_ARM_OPTIMIZATIONS
      FORCE_GLES=1
      CXXFLAGS += -Wc++11-extensions -std=c++11 -stdlib=libc++ -Wc++11-long-long
      # (as on iOS, above)
      HAVE_VKR_METAL ?= 1
      HAVE_NEON=$(HAVE_VKR_METAL)
      ifeq ($(HAVE_VKR_METAL),1)
         LDFLAGS += -lobjc
         HAVE_PARALLEL=1
      endif
   CC_AS = perl ./tools/gas-preprocessor.pl $(CC)
   MINVERSION = -mappletvos-version-min=11.0
   PLATCFLAGS += $(MINVERSION)
   LDFLAGS += $(MINVERSION)

# Theos iOS
else ifneq (,$(findstring theos_ios,$(platform)))
   DEPLOYMENT_IOSVERSION = 5.0
   TARGET = iphone:latest:$(DEPLOYMENT_IOSVERSION)
   ARCHS = armv7
   TARGET_IPHONEOS_DEPLOYMENT_VERSION=$(DEPLOYMENT_IOSVERSION)
   THEOS_BUILD_DIR := objs
   include $(THEOS)/makefiles/common.mk

   LIBRARY_NAME = $(TARGET_NAME)_libretro_ios
   DEFINES += -DIOS
   HAVE_OPENGL=0
   WITH_DYNAREC=arm

   PLATCFLAGS += -DHAVE_POSIX_MEMALIGN -DNO_ASM
   PLATCFLAGS += -DIOS -marm
   CPUFLAGS += -DNO_ASM  -DARM -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE
   HAVE_NEON=1


# Android
else ifneq (,$(findstring android,$(platform)))
   fpic = -fPIC
   TARGET := $(TARGET_NAME)_libretro_android.so
   LDFLAGS += -shared -Wl,--version-script=$(LIBRETRO_DIR)/link.T -Wl,--no-undefined -Wl,--warn-common

   CC = arm-linux-androideabi-gcc
   CXX = arm-linux-androideabi-g++
   WITH_DYNAREC=arm
   GLES = 1
   PLATCFLAGS += -DANDROID
   CPUCFLAGS  += -DNO_ASM
   HAVE_NEON = 1
   CPUFLAGS += -marm -mcpu=cortex-a8 -mfpu=neon -mfloat-abi=softfp -D__arm__ -DARM_ASM -D__NEON_OPT
   CFLAGS += -DANDROID

   PLATFORM_EXT := unix

# QNX
else ifeq ($(platform), qnx)
   fpic = -fPIC
   TARGET := $(TARGET_NAME)_libretro_$(platform).so
   LDFLAGS += -shared -Wl,--version-script=$(LIBRETRO_DIR)/link.T -Wl,--no-undefined -Wl,--warn-common

   CC = qcc -Vgcc_ntoarmv7le
   CC_AS = qcc -Vgcc_ntoarmv7le
   CXX = QCC -Vgcc_ntoarmv7le
   AR = QCC -Vgcc_ntoarmv7le
   WITH_DYNAREC=arm
   GLES = 1
   PLATCFLAGS += -DNO_ASM -D__BLACKBERRY_QNX__
   CPUFLAGS += -DNOSSE
   HAVE_NEON = 1
   CPUFLAGS += -marm -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=softfp -D__arm__ -DARM_ASM -D__NEON_OPT -DNOSSE
   CFLAGS += -D__QNX__

   PLATFORM_EXT := unix

# emscripten
else ifeq ($(platform), emscripten)
   TARGET := $(TARGET_NAME)_libretro_$(platform).bc
   GLES := 1
   WITH_DYNAREC :=

   HAVE_PARALLEL = 0
   HAVE_THR_AL = 1
   CPUFLAGS += -DNOSSE -DEMSCRIPTEN -DNO_ASM

   WITH_DYNAREC =
   CC = emcc
   CXX = em++
   AR = emar
   HAVE_NEON = 0
   PLATFORM_EXT := unix
   STATIC_LINKING = 1

# PlayStation Vita
else ifneq (,$(findstring vita,$(platform)))
   TARGET:= $(TARGET_NAME)_libretro_$(platform).a
   CPUFLAGS += -DNO_ASM  -DARM -D__arm__ -DARM_ASM -D__NEON_OPT
   CPUFLAGS += -w -mthumb -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -D__arm__ -DARM_ASM -D__NEON_OPT -g
   HAVE_NEON = 1

   PREFIX = arm-vita-eabi
   CC = $(PREFIX)-gcc
   CXX = $(PREFIX)-g++
   AR  = $(PREFIX)-ar
   WITH_DYNAREC = arm
   DYNAREC_USED = 0
   GLES = 0
   HAVE_OPENGL = 0
   PLATCFLAGS += -DVITA
   CPUCFLAGS += -DNO_ASM
   CFLAGS += -DVITA -lm
   VITA = 1
   HAVE_PARALLEL=0

   PLATFORM_EXT := unix
   STATIC_LINKING=1

# Windows MSVC 2017 all architectures
else ifneq (,$(findstring windows_msvc2017,$(platform)))

	PlatformSuffix = $(subst windows_msvc2017_,,$(platform))
	ifneq (,$(findstring desktop,$(PlatformSuffix)))
		WinPartition = desktop
        MSVC2017CompileFlags = -DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP
		HAVE_VKR_D3D ?= 1
		LDFLAGS += -MANIFEST -LTCG:incremental -NXCOMPAT -DYNAMICBASE -DEBUG -OPT:REF -INCREMENTAL:NO -SUBSYSTEM:WINDOWS -MANIFESTUAC:"level='asInvoker' uiAccess='false'" -OPT:ICF -ERRORREPORT:PROMPT -NOLOGO -TLBID:1
		LIBS += kernel32.lib user32.lib gdi32.lib winspool.lib comdlg32.lib advapi32.lib
	else ifneq (,$(findstring uwp,$(PlatformSuffix)))
		WinPartition = uwp
		MSVC2017CompileFlags = -DWINAPI_FAMILY=WINAPI_FAMILY_APP -D_WINDLL -D_UNICODE -DUNICODE -D__WRL_NO_DEFAULT_LIB__ -EHsc
		LDFLAGS += -APPCONTAINER -NXCOMPAT -DYNAMICBASE -MANIFEST:NO -LTCG -OPT:REF -SUBSYSTEM:CONSOLE -MANIFESTUAC:NO -OPT:ICF -ERRORREPORT:PROMPT -NOLOGO -TLBID:1 -DEBUG:FULL -WINMD:NO
		LIBS += WindowsApp.lib

        HAVE_OPENGL = 0
	endif

    WITH_DYNAREC :=

	CFLAGS += $(MSVC2017CompileFlags)
	CXXFLAGS += $(MSVC2017CompileFlags)

	TargetArchMoniker = $(subst $(WinPartition)_,,$(PlatformSuffix))

	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE
	ASFLAGS += -f win64
	HAVE_PARALLEL=0
	HAVE_PARALLEL_RSP=0
	HAVE_THR_AL=1

	reg_query = $(call filter_out2,$(subst $2,,$(shell reg query "$2" -v "$1" 2>nul)))
	fix_path = $(subst $(SPACE),\ ,$(subst \,/,$1))

	ProgramFiles86w := $(shell cmd //c "echo %PROGRAMFILES(x86)%")
	ProgramFiles86 := $(shell cygpath "$(ProgramFiles86w)")

	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir := $(WindowsSdkDir)

	WindowsSDKVersion ?= $(firstword $(foreach folder,$(subst $(subst \,/,$(WindowsSdkDir)Include/),,$(wildcard $(call fix_path,$(WindowsSdkDir)Include\*))),$(if $(wildcard $(call fix_path,$(WindowsSdkDir)Include/$(folder)/um/Windows.h)),$(folder),)))$(BACKSLASH)
	WindowsSDKVersion := $(WindowsSDKVersion)

	VsInstallBuildTools = $(ProgramFiles86)/Microsoft Visual Studio/2017/BuildTools
	VsInstallEnterprise = $(ProgramFiles86)/Microsoft Visual Studio/2017/Enterprise
	VsInstallProfessional = $(ProgramFiles86)/Microsoft Visual Studio/2017/Professional
	VsInstallCommunity = $(ProgramFiles86)/Microsoft Visual Studio/2017/Community

	VsInstallRoot ?= $(shell if [ -d "$(VsInstallBuildTools)" ]; then echo "$(VsInstallBuildTools)"; fi)
	ifeq ($(VsInstallRoot), )
		VsInstallRoot = $(shell if [ -d "$(VsInstallEnterprise)" ]; then echo "$(VsInstallEnterprise)"; fi)
	endif
	ifeq ($(VsInstallRoot), )
		VsInstallRoot = $(shell if [ -d "$(VsInstallProfessional)" ]; then echo "$(VsInstallProfessional)"; fi)
	endif
	ifeq ($(VsInstallRoot), )
		VsInstallRoot = $(shell if [ -d "$(VsInstallCommunity)" ]; then echo "$(VsInstallCommunity)"; fi)
	endif
	VsInstallRoot := $(VsInstallRoot)

	VcCompilerToolsVer := $(shell cat "$(VsInstallRoot)/VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt" | grep -o '[0-9\.]*')
	VcCompilerToolsDir := $(VsInstallRoot)/VC/Tools/MSVC/$(VcCompilerToolsVer)

	WindowsSDKSharedIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\shared")
	WindowsSDKUCRTIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\ucrt")
	WindowsSDKUMIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\um")
	WindowsSDKUCRTLibDir := $(shell cygpath -w "$(WindowsSdkDir)\Lib\$(WindowsSDKVersion)\ucrt\$(TargetArchMoniker)")
	WindowsSDKUMLibDir := $(shell cygpath -w "$(WindowsSdkDir)\Lib\$(WindowsSDKVersion)\um\$(TargetArchMoniker)")

	# For some reason the HostX86 compiler doesn't like compiling for x64
	# ("no such file" opening a shared library), and vice-versa.
	# Work around it for now by using the strictly x86 compiler for x86, and x64 for x64.
	# NOTE: What about ARM?
	ifneq (,$(findstring x64,$(TargetArchMoniker)))
		VCCompilerToolsBinDir := $(VcCompilerToolsDir)\bin\HostX64
		LDFLAGS += -MACHINE:X64
	else
		VCCompilerToolsBinDir := $(VcCompilerToolsDir)\bin\HostX86
		LDFLAGS += -MACHINE:X86
	endif

	PATH := $(shell IFS=$$'\n'; cygpath "$(VCCompilerToolsBinDir)/$(TargetArchMoniker)"):$(PATH)
	PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VsInstallRoot)/Common7/IDE")
	INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VcCompilerToolsDir)/include")
	LIB := $(shell IFS=$$'\n'; cygpath -w "$(VcCompilerToolsDir)/lib/$(TargetArchMoniker)")
	ifneq (,$(findstring uwp,$(PlatformSuffix)))
		LIB := $(shell IFS=$$'\n'; cygpath -w "$(LIB)/store")
	endif
    
	export INCLUDE := $(INCLUDE);$(WindowsSDKSharedIncludeDir);$(WindowsSDKUCRTIncludeDir);$(WindowsSDKUMIncludeDir)
	export LIB := $(LIB);$(WindowsSDKUCRTLibDir);$(WindowsSDKUMLibDir)
	TARGET := $(TARGET_NAME)_libretro.dll
	PSS_STYLE :=2
	LDFLAGS += -DLL

# Windows MSVC 2013 x86
else ifeq ($(platform), windows_msvc2013_x86)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE

PATH := $(shell IFS=$$'\n'; cygpath "$(VS120COMNTOOLS)../../VC/bin"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS120COMNTOOLS)../IDE")
LIB := $(shell IFS=$$'\n'; cygpath -w "$(VS120COMNTOOLS)../../VC/lib")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS120COMNTOOLS)../../VC/include")

WindowsSdkDir := $(shell reg query "HKLM\SOFTWARE\Microsoft\Windows Kits\Installed Roots" -v "KitsRoot81" | grep -o '[A-Z]:\\.*')

WindowsSdkDirInc := $(WindowsSdkDir)Include

INCFLAGS_PLATFORM = -I"$(WindowsSdkDirInc)\um" -I"$(WindowsSdkDirInc)\shared"
export INCLUDE := $(INCLUDE)
export LIB := $(LIB);$(WindowsSdkDir)\Lib;$(WindowsSdkDir)\Lib\winv6.3\um\x86
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
ASFLAGS += -f win32
LDFLAGS += -DLL -MACHINE:X86
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0
WITH_DYNAREC=x86

# Windows MSVC 2013 x64
else ifeq ($(platform), windows_msvc2013_x64)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE

PATH := $(shell IFS=$$'\n'; cygpath "$(VS120COMNTOOLS)../../VC/bin/amd64"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS120COMNTOOLS)../IDE")
LIB := $(shell IFS=$$'\n'; cygpath -w "$(VS120COMNTOOLS)../../VC/lib/amd64")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS120COMNTOOLS)../../VC/include")

WindowsSdkDir := $(shell reg query "HKLM\SOFTWARE\Microsoft\Windows Kits\Installed Roots" -v "KitsRoot81" | grep -o '[A-Z]:\\.*')

WindowsSdkDirInc := $(WindowsSdkDir)Include

INCFLAGS_PLATFORM = -I"$(WindowsSdkDirInc)\um" -I"$(WindowsSdkDirInc)\shared"
export INCLUDE := $(INCLUDE)
export LIB := $(LIB);$(WindowsSdkDir)\Lib;$(WindowsSdkDir)\Lib\winv6.3\um\x64
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
ASFLAGS += -f win64
LDFLAGS += -DLL -MACHINE:X64
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0

# Windows MSVC 2015 x64
else ifeq ($(platform), windows_msvc2015_x64)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE

PATH := $(shell IFS=$$'\n'; cygpath "$(VS140COMNTOOLS)../../VC/bin/amd64"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS140COMNTOOLS)../IDE")
LIB := $(shell IFS=$$'\n'; cygpath -w "$(VS140COMNTOOLS)../../VC/lib/amd64")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS140COMNTOOLS)../../VC/include")
ASFLAGS += -f win64

reg_query = $(call filter_out2,$(subst $2,,$(shell reg query "$2" -v "$1" 2>nul)))
fix_path = $(subst $(SPACE),\ ,$(subst \,/,$1))
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir := $(WindowsSdkDir)

WindowsSDKVersion ?= $(firstword $(foreach folder,$(subst $(subst \,/,$(WindowsSdkDir)Include/),,$(wildcard $(call fix_path,$(WindowsSdkDir)Include\*))),$(if $(wildcard $(call fix_path,$(WindowsSdkDir)Include/$(folder)/um/Windows.h)),$(folder),)))$(BACKSLASH)
WindowsSDKVersion := $(WindowsSDKVersion)

export INCLUDE := $(INCLUDE);$(VCINSTALLDIR)INCLUDE;$(VCINSTALLDIR)ATLMFC\INCLUDE;$(WindowsSdkDir)include\$(WindowsSDKVersion)ucrt;$(WindowsSdkDir)include\$(WindowsSDKVersion)shared;$(WindowsSdkDir)include\$(WindowsSDKVersion)um
export LIB := $(LIB);$(VCINSTALLDIR)LIB\amd64;$(VCINSTALLDIR)ATLMFC\LIB\amd64;$(WindowsSdkDir)lib\$(WindowsSDKVersion)ucrt\x64;$(WindowsSdkDir)lib\$(WindowsSDKVersion)um\x64

INCFLAGS_PLATFORM = -I"$(WindowsSDKVersion)um" -I"$(WindowsSDKVersion)shared"
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
LDFLAGS += -DLL -MACHINE:X64
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0

# Windows MSVC 2015 x86
else ifeq ($(platform), windows_msvc2015_x86)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE

PATH := $(shell IFS=$$'\n'; cygpath "$(VS140COMNTOOLS)../../VC/bin"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS140COMNTOOLS)../IDE")
LIB := $(shell IFS=$$'\n'; cygpath -w "$(VS140COMNTOOLS)../../VC/lib")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS140COMNTOOLS)../../VC/include")
ASFLAGS += -f win32

reg_query = $(call filter_out2,$(subst $2,,$(shell reg query "$2" -v "$1" 2>nul)))
fix_path = $(subst $(SPACE),\ ,$(subst \,/,$1))
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
WindowsSdkDir := $(WindowsSdkDir)

WindowsSDKVersion ?= $(firstword $(foreach folder,$(subst $(subst \,/,$(WindowsSdkDir)Include/),,$(wildcard $(call fix_path,$(WindowsSdkDir)Include\*))),$(if $(wildcard $(call fix_path,$(WindowsSdkDir)Include/$(folder)/um/Windows.h)),$(folder),)))$(BACKSLASH)
WindowsSDKVersion := $(WindowsSDKVersion)

export INCLUDE := $(INCLUDE);$(VCINSTALLDIR)INCLUDE;$(VCINSTALLDIR)ATLMFC\INCLUDE;$(WindowsSdkDir)include\$(WindowsSDKVersion)ucrt;$(WindowsSdkDir)include\$(WindowsSDKVersion)shared;$(WindowsSdkDir)include\$(WindowsSDKVersion)um
export LIB := $(LIB);$(VCINSTALLDIR)LIB;$(VCINSTALLDIR)ATLMFC\LIB;$(WindowsSdkDir)lib\$(WindowsSDKVersion)ucrt\x86;$(WindowsSdkDir)lib\$(WindowsSDKVersion)um\x86

INCFLAGS_PLATFORM = -I"$(WindowsSDKVersion)um" -I"$(WindowsSDKVersion)shared"
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
LDFLAGS += -DLL -MACHINE:X86
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0

# Windows MSVC 2010 x64
else ifeq ($(platform), windows_msvc2010_x64)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE

PATH := $(shell IFS=$$'\n'; cygpath "$(VS100COMNTOOLS)../../VC/bin/amd64"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS100COMNTOOLS)../IDE")
LIB := $(shell IFS=$$'\n'; cygpath "$(VS100COMNTOOLS)../../VC/lib/amd64")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS100COMNTOOLS)../../VC/include")

WindowsSdkDir := $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.0A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')lib/x64
WindowsSdkDir ?= $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.1A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')lib/x64

WindowsSdkDirInc := $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.0A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')Include
WindowsSdkDirInc ?= $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.1A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')Include


INCFLAGS_PLATFORM = -I"$(WindowsSdkDirInc)"
export INCLUDE := $(INCLUDE)
export LIB := $(LIB);$(WindowsSdkDir)
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
ASFLAGS += -f win64
LDFLAGS += -DLL -MACHINE:X64
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0

# Windows MSVC 2010 x86
else ifeq ($(platform), windows_msvc2010_x86)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE

PATH := $(shell IFS=$$'\n'; cygpath "$(VS100COMNTOOLS)../../VC/bin"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS100COMNTOOLS)../IDE")
LIB := $(shell IFS=$$'\n'; cygpath -w "$(VS100COMNTOOLS)../../VC/lib")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS100COMNTOOLS)../../VC/include")

WindowsSdkDir := $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.0A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')lib
WindowsSdkDir ?= $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.1A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')lib

WindowsSdkDirInc := $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.0A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')Include
WindowsSdkDirInc ?= $(shell reg query "HKLM\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v7.1A" -v "InstallationFolder" | grep -o '[A-Z]:\\.*')Include


INCFLAGS_PLATFORM = -I"$(WindowsSdkDirInc)"
export INCLUDE := $(INCLUDE)
export LIB := $(LIB);$(WindowsSdkDir)
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
ASFLAGS += -f win32
LDFLAGS += -DLL -MACHINE:X86
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0

# Windows MSVC 2005 x86
else ifeq ($(platform), windows_msvc2005_x86)
	CC  = cl.exe
	CXX = cl.exe
	CC_AS = nasm.exe
	COREFLAGS += -DOS_WINDOWS -DUNICODE
	HAS_GCC := 0

PATH := $(shell IFS=$$'\n'; cygpath "$(VS80COMNTOOLS)../../VC/bin"):$(PATH)
PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VS80COMNTOOLS)../IDE")
INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VS80COMNTOOLS)../../VC/include")
LIB := $(shell IFS=$$'\n'; cygpath -w "$(VS80COMNTOOLS)../../VC/lib")
BIN := $(shell IFS=$$'\n'; cygpath "$(VS80COMNTOOLS)../../VC/bin")

WindowsSdkDir := $(INETSDK)

export INCLUDE := $(INCLUDE);$(INETSDK)/Include;libretro-common/include/compat/msvc
export LIB := $(LIB);$(WindowsSdkDir);$(INETSDK)/Lib
TARGET := $(TARGET_NAME)_libretro.dll
PSS_STYLE :=2
ASFLAGS += -f win32
LDFLAGS += -DLL -MACHINE:X86
CFLAGS += -D_CRT_SECURE_NO_DEPRECATE
LIBS =
HAVE_PARALLEL=0
HAVE_PARALLEL_RSP=0
NOSSE=1

# Windows
else ifneq (,$(findstring win,$(platform)))
   TARGET := $(TARGET_NAME)_libretro.dll
   # the Vulkan renderer on a D3D11 frontend too
   HAVE_VKR_D3D ?= 1
   LDFLAGS += -shared -static-libgcc -static-libstdc++ -Wl,--version-script=$(LIBRETRO_DIR)/link.T -lwinmm -lgdi32
   PLATFORM_EXT := win32
   CC ?= gcc
   CXX ?= g++
   HAVE_THR_AL=1
	COREFLAGS += -DOS_WINDOWS -DUNICODE

#ifeq ($(WITH_DYNAREC), $(filter $(WITH_DYNAREC), x86_64 x64))
#ifeq ($(HAVE_PARALLEL), 1)
	#HAVE_PARALLEL_RSP=1
   #CPUFLAGS += -D_POSIX_SOURCE
#endif
#endif

endif

ifneq ($(SANITIZER),)
    CFLAGS   += -fsanitize=$(SANITIZER)
    CXXFLAGS += -fsanitize=$(SANITIZER)
    LDFLAGS  += -fsanitize=$(SANITIZER)
endif

ifeq ($(HAVE_OPENGL)$(filter 1,$(HAVE_VKR_METAL)),0)
	HAVE_GLIDE64=0
	HAVE_GLN64=0
	HAVE_GLIDEN64=0
	HAVE_RICE=0
endif

# A GLES build compiles glsym_es2.c, which references the GLESv2 entry
# points directly (the desktop glsym_gl.c resolves them at runtime), so
# the library must be linked. Only the webOS block set GL_LIB, leaving
# the generic unix/rpi/odroid GLES paths to fail at link with undefined
# references to glUseProgram etc. Default it here for any GLES build
# that has not already chosen a GL library.
ifeq ($(GLES),1)
   ifeq ($(GL_LIB),)
      GL_LIB := -lGLESv2
   endif
endif

# Ari64 new_dynarec on x86/x86_64: assembled with nasm. Enabled on the
# desktop targets where the static code cache and linkage are wired up.
NASM ?= nasm
ifeq (,$(findstring msvc,$(platform)))
ifeq ($(WITH_DYNAREC), $(filter $(WITH_DYNAREC), x86_64 x64))
   ifneq (,$(findstring unix,$(platform)))
      HAVE_ARI64_X64 = 1
      NASMFLAGS = -f elf64
   else ifneq (,$(findstring osx,$(platform)))
      HAVE_ARI64_X64 = 1
      NASMFLAGS = -f macho64 -DLEADING_UNDERSCORE
   else ifneq (,$(findstring win,$(platform)))
      HAVE_ARI64_X64 = 1
      NASMFLAGS = -f win64 -DWIN64
   endif
endif
ifeq ($(WITH_DYNAREC), x86)
   # The 32-bit (i686) ari64 dynarec; HAVE_ARI64_X86=0 builds the
   # interpreters only.
   ifneq (,$(findstring unix,$(platform)))
      HAVE_ARI64_X86 ?= 1
      NASMFLAGS = -f elf32 -DELF_TYPE -DPIC
   else ifneq (,$(findstring win,$(platform)))
      HAVE_ARI64_X86 ?= 1
      NASMFLAGS = -f win32 -DLEADING_UNDERSCORE
   endif
   ifeq ($(HAVE_ARI64_X86), 1)
      # The generated code and linkage only keep 4-byte stack alignment
      # (the pre-SSE i386 ABI); have gcc realign in functions that spill
      # SSE registers instead of assuming 16-byte incoming alignment.
      CPUFLAGS += -mincoming-stack-boundary=2
   endif
endif
endif

include Makefile.common

ifeq ($(HAVE_NEON), 1)
   COREFLAGS += -DHAVE_NEON
endif

ifeq ($(PERF_TEST), 1)
   COREFLAGS += -DPERF_TEST
endif

ifeq ($(HAVE_SHARED_CONTEXT), 1)
   COREFLAGS += -DHAVE_SHARED_CONTEXT
endif

COREFLAGS += -D__LIBRETRO__

OBJOUT   = -o 
LINKOUT  = -o 

ifneq (,$(findstring msvc,$(platform)))
	OBJOUT = -Fo
	LINKOUT = -out:
	LD = link.exe
else
	LD = $(CXX)
endif

ifeq ($(DEBUG), 1)
   CPUOPTS += -DOPENGL_DEBUG

   ifneq (,$(findstring msvc,$(platform)))
      ifeq (,$(findstring msvc2005,$(platform)))
      ifeq (,$(findstring msvc2010,$(platform)))
				 # /FS was added in 2013
         CPUOPTS += -FS
      endif
      endif

      ifeq ($(STATIC_LINKING),1)
      CPUOPTS += -Od -MTd -Zi
      else
      CPUOPTS += -Od -MDd -Zi
      endif

      LDFLAGS += -DEBUG
   else
      CPUOPTS += -O0 -g
   endif
else
ifneq (,$(findstring msvc,$(platform)))
   CPUOPTS += -O2
else ifeq ($(platform), emscripten)
   CPUOPTS += -O3
else ifneq ($(SANITIZER),)
	# what a sanitizer finds does not need -Ofast, and -Ofast takes far longer
	CPUOPTS += -O1
else
	CPUOPTS += -Ofast
endif
   CPUOPTS += -DNDEBUG
ifneq ($(findstring Darwin,$(UNAME)),)
   CPUOPTS += -flto
else ifeq ($(findstring msvc,$(platform)),)
ifneq ($(platform), emscripten)
ifneq ($(shell $(CC) -v 2>&1 | grep -c "clang"),1)
   CPUOPTS += -fipa-pta
endif
endif
endif


   ifneq (,$(findstring msvc,$(platform)))
      ifeq (,$(findstring msvc2005,$(platform)))
      ifeq (,$(findstring msvc2010,$(platform)))
				 # /FS was added in 2013
         CPUOPTS += -FS
      endif
      endif

      ifeq ($(STATIC_LINKING),1)
      CPUOPTS += -MT -Zi
      else
      CPUOPTS += -MD -Zi
      endif

      ifeq (,$(findstring msvc2017,$(platform)))
      CPUOPTS += -EHsc -D_CRT_SECURE_NO_WARNINGS -D__LIBRETRO_WIN64__ -D__SSE2__ -DUNICODE -D_UNICODE -D_USRDLL -DWIN32 -D_WINDLL -D_WINDOWS -WX- -Zc:forScope -Zc:wchar_t -Zi -wd4996 -W0 -fp:precise -Gd -GL -Gm- -GS- -Gy -DMSVC2010_EXPORTS -Oi -Ot
      LDFLAGS += -LTCG -DYNAMICBASE -ERRORREPORT:QUEUE -INCREMENTAL:NO -MANIFEST:NO -NXCOMPAT -OPT:ICF -OPT:REF -SUBSYSTEM:WINDOWS,"5.02" -TLBID:1 advapi32.lib comdlg32.lib gdi32.lib kernel32.lib odbc32.lib odbccp32.lib ole32.lib oleaut32.lib shell32.lib user32.lib uuid.lib winspool.lib
      else
      CPUOPTS += -EHsc -D_CRT_SECURE_NO_WARNINGS -D__LIBRETRO_WIN64__ -D__SSE2__ -DUNICODE -D_UNICODE -D_USRDLL -DWIN32 -D_WINDLL -D_WINDOWS -WX- -Zc:forScope -Zc:wchar_t -Zi -wd4996 -W0 -fp:precise -Gd -GL -Gm- -GS- -Gy -DMSVC2010_EXPORTS -Oi -Ot
      LDFLAGS += -LTCG -DYNAMICBASE -ERRORREPORT:QUEUE -INCREMENTAL:NO -NXCOMPAT -OPT:ICF -OPT:REF
      endif
   endif
endif

WANT_CXX11=0

ifeq ($(platform), qnx)
   CFLAGS   += -Wp,-MMD
   CXXFLAGS += -Wp,-MMD
else
ifeq ($(GLIDEN64),1)
   CFLAGS   += -DGLIDEN64
   CXXFLAGS += -DGLIDEN64
   WANT_CXX11=1
   CFLAGS   += -MMD
   CXXFLAGS += -MMD
else ifeq ($(HAVE_PARALLEL), 1)
   WANT_CXX11=1
   ifeq (,$(findstring msvc,$(platform)))
     CFLAGS   += -MMD
     CXXFLAGS += -MMD
   else
     CFLAGS   += -MT
     CXXFLAGS += -MT
   endif
else ifeq (,$(findstring msvc,$(platform)))
    CFLAGS   += -MMD
    ifneq ($(platform),ios-arm64)
        CXXFLAGS += -std=c++11 -MMD
    endif
endif
ifeq ($(GLIDEN64ES),1)
   CFLAGS   += -DGLIDEN64ES
   CXXFLAGS += -DGLIDEN64ES
endif
endif

ifeq ($(HAVE_THR_AL), 1)
WANT_CXX11=1
endif

ifeq ($(WANT_CXX11),1)
ifeq (,$(findstring msvc,$(platform)))
CXXFLAGS += -std=c++11
endif
endif

ifneq (,$(findstring msvc,$(platform)))
CFLAGS += -DINLINE="_inline"
CXXFLAGS += -DINLINE="_inline"
else
CFLAGS += -DINLINE="inline"
CXXFLAGS += -DINLINE="inline"
endif

# Fix for GCC 10, make sure its added to all stages of the compiler
ifneq ($(platform), emscripten)
ifeq "$(shell expr `gcc -dumpversion` \>= 10)" "1"
  CPUFLAGS += -fcommon
endif
CFLAGS += -fcommon
endif

# LTO
ifeq ($(HAVE_LTCG),1)
  CPUFLAGS += -flto
endif

ASFLAGS     := $(ASFLAGS) $(CFLAGS) $(CPUFLAGS)

### Finalize ###
OBJECTS     += $(SOURCES_CXX:.cpp=.o) $(SOURCES_C:.c=.o) $(SOURCES_ASM:.S=.o)
OBJECTS     += $(SOURCES_NASM:.asm=.o)
CXXFLAGS    += $(CPUOPTS) $(COREFLAGS) $(INCFLAGS) $(INCFLAGS_PLATFORM) $(fpic) $(PLATCFLAGS) $(CPUFLAGS) $(GLFLAGS) $(DYNAFLAGS)
CFLAGS      += $(CPUOPTS) $(COREFLAGS) $(INCFLAGS) $(INCFLAGS_PLATFORM) $(fpic) $(PLATCFLAGS) $(CPUFLAGS) $(GLFLAGS) $(DYNAFLAGS)

ifeq ($(findstring Haiku,$(UNAME)),)
ifeq (,$(findstring msvc,$(platform)))
   LDFLAGS += -lm
endif
endif

ifeq ($(platform), libounce)
LDFLAGS := $(filter-out -lm -lpthread -ldl -lrt,$(LDFLAGS))
GL_LIB :=
endif
LDFLAGS    += $(fpic) $(CPUFLAGS)

ifeq ($(platform), theos_ios)
COMMON_FLAGS := -DIOS $(COMMON_DEFINES) $(INCFLAGS) $(INCFLAGS_PLATFORM) -I$(THEOS_INCLUDE_PATH) -Wno-error
$(LIBRARY_NAME)_ASFLAGS += $(CFLAGS) $(COMMON_FLAGS)
$(LIBRARY_NAME)_CFLAGS += $(CFLAGS) $(COMMON_FLAGS)
$(LIBRARY_NAME)_CXXFLAGS += $(CXXFLAGS) $(COMMON_FLAGS)
${LIBRARY_NAME}_FILES = $(SOURCES_CXX) $(SOURCES_C) $(SOURCES_ASM)
${LIBRARY_NAME}_FRAMEWORKS = OpenGLES
${LIBRARY_NAME}_LIBRARIES = z
include $(THEOS_MAKE_PATH)/library.mk
else
all: $(TARGET)
$(TARGET): $(OBJECTS)
ifeq ($(STATIC_LINKING), 1)
	$(AR) rcs $@ $(OBJECTS)
else
	$(LD) $(LINKOUT)$@ $(OBJECTS) $(LDFLAGS) $(GL_LIB) $(LIBS)
endif

ifeq ($(platform), libounce)
TARGET_NRO := $(TARGET:.elf=.nro)

all: $(TARGET_NRO)

$(TARGET_NRO): $(TARGET)
	$(DEVKITPRO)/tools/bin/elf2nro $< $@
endif

%.o: %.S
ifneq (,$(findstring msvc,$(platform)))
	$(CC_AS) $(ASFLAGS) -o$@ $<
else
	$(CC_AS) $(ASFLAGS) -c $< $(OBJOUT)$@
endif

# nasm is invoked from the repo root, so it needs an include search path to
# the directory holding the COMMITTED asm_defines_nasm.h that linkage_x64.asm
# %includes (region 14). The -i flag only points nasm at that committed
# header; nothing is generated at build time.
%.o: %.asm
	$(NASM) $(NASMFLAGS) -i$(ASM_DEFINES_DIR)/ -o $@ $<

# region 14: the asm_defines headers (x64/ and x86/asm_defines_{nasm,gas}.h) are
# GENERATED from the shared C struct (new_dynarec_hot_state) but COMMITTED to the
# tree and treated as source. A normal build NEVER regenerates or touches them --
# doing so on every compile needlessly rebuilt the assembly and (on Windows, via
# line-ending conversion) left the working tree permanently dirty. They are also
# marked -text in .gitattributes so git never rewrites their line endings.
#
# They only need refreshing when struct new_dynarec_hot_state (or struct
# r4300_core's dynarec members) changes, via the explicit `make asm-defines-regen`
# target below; the refreshed headers are then committed. Mechanism: asm_defines.c
# bakes each struct offset into its object as a printable "@ASM_DEFINE ..." string;
# strings|awk turns those into the headers. Adopted from mupen64plus-next.
AWK     ?= awk
STRINGS ?= strings
TR      ?= tr
ifeq ($(WITH_DYNAREC), x86)
ASM_DEFINES_DIR := $(CORE_DIR)/src/device/r4300/new_dynarec/x86
ASM_DEFINES_DYNAREC := 1
else
ASM_DEFINES_DIR := $(CORE_DIR)/src/device/r4300/new_dynarec/x64
ASM_DEFINES_DYNAREC := 2
endif

.PHONY: asm-defines-regen
asm-defines-regen:
	$(CC) $(CFLAGS) $(DYNAFLAGS) -DNEW_DYNAREC=$(ASM_DEFINES_DYNAREC) -c $(CORE_DIR)/src/asm_defines/asm_defines.c $(OBJOUT)$(CORE_DIR)/src/asm_defines/asm_defines.o
	$(STRINGS) "$(CORE_DIR)/src/asm_defines/asm_defines.o" | $(TR) -d '\r' | $(AWK) -v dest_dir="$(ASM_DEFINES_DIR)" -f $(CORE_DIR)/tools/gen_asm_defines.awk
	$(RM) $(CORE_DIR)/src/asm_defines/asm_defines.o

mupen64plus-video-gliden64/src/%.o: mupen64plus-video-gliden64/src/%.c
	$(CC) -I$(VIDEODIR_GLIDEN64)/src $(CPPFLAGS) $(CFLAGS) -c $< $(OBJOUT)$@

mupen64plus-video-gliden64/src/%.o: mupen64plus-video-gliden64/src/%.cpp
	$(CXX) -I$(VIDEODIR_GLIDEN64)/src $(CPPFLAGS) $(CXXFLAGS) -c $< $(OBJOUT)$@

# Objects do not otherwise depend on the flags they were built with, so
# toggling one of the diagnostic switches left every object stale and the
# tool silently absent from the build - enabling HAVE_HLE_AUDIT and seeing
# no captures appear, with nothing to say why.  Stamp the switch state and
# have the objects depend on the stamp, so flipping one rebuilds what it
# affects.
BUILD_FLAG_STATE := HLE_AUDIT=$(HAVE_HLE_AUDIT) RSP_DMA_TRACE=$(HAVE_RSP_DMA_TRACE) RDP_DUMP=$(HAVE_RDP_DUMP)

.build-flags: .FORCE
	@if [ ! -f $@ ] || [ "`cat $@`" != "$(BUILD_FLAG_STATE)" ]; then \
		echo "$(BUILD_FLAG_STATE)" > $@; \
	fi

.FORCE:
.PHONY: .FORCE

$(OBJECTS): .build-flags

# angrylion models the RDP's adders and shifters with plain int arithmetic
# that wraps as the hardware's does: with -fwrapv that is defined.
ifeq (,$(findstring msvc,$(platform)))
$(VIDEODIR_ANGRYLION)/%.o: CFLAGS += -fwrapv
endif

%.o: %.c
	@$(if $(E), $(shell echo echo CC $<),)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< $(OBJOUT)$@

%.o: %.cpp
	@$(if $(E), $(shell echo echo CXX $<),)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< $(OBJOUT)$@

ifeq (,$(findstring msvc,$(platform)))
$(PARALLEL_RDP_NOEXCEPT_OBJECTS): CXXFLAGS += -fno-exceptions
endif

clean: clean-tools
	rm -f $(OBJECTS) $(TARGET) $(if $(filter libounce,$(platform)),$(TARGET:.elf=.nro)) $(OBJECTS:.o=.d) .build-flags

clean-tools:
	rm -f test_gliden64_spirv$(EXE_EXT) test_gliden64_folded$(EXE_EXT) test_dx_shaders$(EXE_EXT) test_rdp_dxil$(EXE_EXT) vk_dxil_roundtrip_layer.so lrhost_d3d9$(EXE_EXT) lrhost_d3d11$(EXE_EXT) lrhost_d3d12$(EXE_EXT) lrhost_deko3d$(EXE_EXT) lrhost_metal$(EXE_EXT) test_air_shaders$(EXE_EXT) test_air_metal$(EXE_EXT) test_rdp_air$(EXE_EXT) test_rdp_metal$(EXE_EXT) test_fetch_metal$(EXE_EXT) test_maxwell_shaders$(EXE_EXT) bake_shaders1$(EXE_EXT) bake_shaders2$(EXE_EXT) test_dk_kept$(EXE_EXT) test_switch_jit$(EXE_EXT) test_rdp_d3d12$(EXE_EXT) test_sm3_shaders$(EXE_EXT) test_sm2_shaders$(EXE_EXT) $(ANGRYLION_TOOLS) lrhost$(EXE_EXT) lrhost_vk$(EXE_EXT) lrhost_gl$(EXE_EXT) $(GLITCH64_TESTS) angrylion_replay$(EXE_EXT) $(ANGRYLION_CHECKS) dd_ipl_hle_test$(EXE_EXT) \
		$(CORE_CHECKS) dynarec_long_block_test$(EXE_EXT) savestate_latch_test$(EXE_EXT) savestate_code_test$(EXE_EXT) stray_game_test$(EXE_EXT) cpu_fallback_test$(EXE_EXT) subsystem_save_test$(EXE_EXT) tools/test_prsp_dmem_wrap.o $(GRANITE_POOL_TEST_OBJS)

# Angrylion benchmark and bit-exactness harnesses (tools/angrylion_*.c),
# linked against the core's own angrylion objects: `make tools` after a
# normal build, or on its own.
ANGRYLION_TOOL_OBJS := $(VIDEODIR_ANGRYLION)/n64video.o \
	$(VIDEODIR_ANGRYLION)/parallel_al.o \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.o \
	$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.o \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.o \
	$(LIBRETRO_COMM_DIR)/time/rtime.o
ANGRYLION_TOOLS := angrylion_bench$(EXE_EXT) angrylion_verify$(EXE_EXT) \
	angrylion_pool_overhead$(EXE_EXT)

angrylion_%$(EXE_EXT): tools/angrylion_%.c $(ANGRYLION_TOOL_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_TOOL_OBJS) -o $@ -lpthread -lm

# Headless libretro host: loads the built core and a ROM, times retro_run.
ifeq ($(EXE_EXT),.exe)
# (features_cpu.c sleeps through rtime.c on Windows; static: no MinGW DLLs beside it)
LRHOST_LIBS := $(LIBRETRO_COMM_DIR)/time/rtime.c -static
else
LRHOST_LIBS := -ldl
endif
lrhost$(EXE_EXT): tools/lrhost.c $(LIBRETRO_COMM_DIR)/features/features_cpu.o
	$(CC) $(CPPFLAGS) $(CFLAGS) -w $< $(LIBRETRO_COMM_DIR)/features/features_cpu.o -o $@ $(LRHOST_LIBS) -lpthread -lm

# The same host with a Vulkan HW context (headless; lavapipe works), for
# running parallel-rdp: make lrhost_vk
lrhost_vk$(EXE_EXT): tools/lrhost.c tools/lrhost_vulkan.h $(LIBRETRO_COMM_DIR)/features/features_cpu.o
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLRHOST_VULKAN -I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include -w $< $(LIBRETRO_COMM_DIR)/features/features_cpu.o -o $@ $(LRHOST_LIBS) -lpthread -lm

# A Windows host with a D3D11 device, for the renderer's D3D11 backend
# (tools/ci/d3d_renderers.py, beside lrhost_vk built for Windows):
# make platform=win CC=x86_64-w64-mingw32-gcc lrhost_d3d11
lrhost_d3d9$(EXE_EXT): tools/lrhost_d3d9.c
	$(CC) -std=c89 -O1 -I$(LIBRETRO_COMM_DIR)/include $< -o $@ -ld3d9 -static
lrhost_d3d11$(EXE_EXT): tools/lrhost_d3d11.c
	$(CC) -std=c89 -O1 -I$(LIBRETRO_COMM_DIR)/include $< -o $@ -ld3d11 -static

# and with a deko3d device in software, for the Switch's renderer
# (tools/ci/deko3d_renderers.py): make lrhost_deko3d, and the core with
# HAVE_DEKO3D=1
lrhost_deko3d$(EXE_EXT): tools/lrhost_deko3d.c tools/deko3d/dk_software.c tools/deko3d/dk_software.h tools/deko3d/deko3d.h \
		tools/deko3d/maxwell_glue.h tools/maxwell_run.h
	$(CC) -std=gnu89 -Wall -Wdeclaration-after-statement -O2 -Itools/deko3d -I$(LIBRETRO_COMM_DIR)/include \
		tools/lrhost_deko3d.c tools/deko3d/dk_software.c -o $@ -rdynamic -ldl -lm

# and with a Metal device: a Mac's own, or in software
# (tools/ci/metal_renderers.py): make lrhost_metal, and the core with
# HAVE_VKR_METAL=1
ifneq (,$(findstring osx,$(platform)))
lrhost_metal$(EXE_EXT): tools/lrhost_metal.c
	$(CC) -std=gnu89 -Wall -Wdeclaration-after-statement -O1 -I$(LIBRETRO_COMM_DIR)/include tools/lrhost_metal.c \
		-o $@ -framework Metal -framework Foundation -lobjc
else
lrhost_metal$(EXE_EXT): tools/lrhost_metal.c tools/metal/mtlsim.c tools/metal/mtlsim.h tools/metal/mtlsim_host.h
	$(CC) -std=gnu99 -Wall -Wextra -O2 $(CHECK_SANITIZE) -Itools/metal/include -I$(LIBRETRO_COMM_DIR)/include \
		tools/lrhost_metal.c tools/metal/mtlsim.c -o $@ -rdynamic -ldl -lpthread -lm
endif

# and with a D3D12 device and queue (CI: vkd3d-proton under Wine)
lrhost_d3d12$(EXE_EXT): tools/lrhost_d3d12.c
	$(CC) -std=c89 -O1 -I$(LIBRETRO_COMM_DIR)/include $< -o $@ -ld3d12 -static

# SPIR-V to DXIL for parallel-RDP's shaders, and what writes the container
# (its header spvg_module.h reads the SPIR-V, here and for Metal's)
RDP_DXIL_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spvg_dxil.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dxil_writer.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_container.c

# parallel-RDP's Vulkan calls on a D3D12 device against Vulkan itself
# (CI: under Wine, D3D12 through vkd3d-proton)
test_rdp_d3d12$(EXE_EXT): tools/test_rdp_d3d12.c $(VIDEODIR_PARALLEL)/parallel-rdp/d3d12/vk_on_d3d12.c $(RDP_DXIL_SRC) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c
	$(CC) -std=gnu89 -Wall -Wdeclaration-after-statement -O1 -DHAVE_RDP_D3D12 -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext -I$(LIBRETRO_COMM_DIR)/include \
		$(COMMAND_RING_TEST_INC) $^ -o $@ -ld3d12 -static

# The same host with an OpenGL HW context (headless EGL; Mesa's llvmpipe
# with EGL_PLATFORM=surfaceless works), for the GL renderers: make lrhost_gl
lrhost_gl$(EXE_EXT): tools/lrhost.c tools/lrhost_gl.h $(LIBRETRO_COMM_DIR)/features/features_cpu.o
	$(CC) $(CPPFLAGS) $(CFLAGS) -DLRHOST_GL -w $< $(LIBRETRO_COMM_DIR)/features/features_cpu.o -o $@ $(LRHOST_LIBS) -lEGL -lpthread -lm

# Glitch64 run on the GL the host gives it (headless EGL in the GL lane),
# built from the renderer's own sources, with glsm, as the core is: its LFB
# write, and its texture uploads for desktop GL and for GLES 2
GLITCH64_TEST_SRCS := $(VIDEODIR_GLIDE)/Glitch64/glitchmain.c $(VIDEODIR_GLIDE)/Glitch64/glitch64_combiner.c $(VIDEODIR_GLIDE)/Glitch64/glitch64_n64_combiner.c \
	$(VIDEODIR_GLIDE)/Glitch64/geometry.c $(VIDEODIR_GLIDE)/Glitch64/glitch64_textures.c $(VIDEODIR_GLIDE)/Glitch64/glitch64_vk.c \
	$(ROOT_DIR)/libretro/glsm/glsm.c $(LIBRETRO_COMM_DIR)/gfx/gl_capabilities.c $(LIBRETRO_COMM_DIR)/glsym/rglgen.c \
	tools/glitch64_test_stubs.c
GLITCH64_TEST_FLAGS := -D__LIBRETRO__ -DINLINE=inline -DHAVE_GLIDE64 \
	-I$(VIDEODIR_GLIDE)/Glitch64/inc -I$(ROOT_DIR)/include -I$(ROOT_DIR)/libretro -I$(ROOT_DIR)/libretro/glsym -I$(LIBRETRO_COMM_DIR)/include \
	-I$(CORE_DIR)/src -I$(CORE_DIR)/src/api -I$(CORE_DIR)/custom $(filter -fsanitize=% -O% -g,$(CFLAGS)) -w
GLITCH64_GL_FLAGS := -DHAVE_OPENGL
GLITCH64_GLES_FLAGS := -DHAVE_OPENGLES -DHAVE_OPENGLES2
test_glitch64_lfb_write$(EXE_EXT): tools/test_glitch64_lfb_write.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GL_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glitch64_draw$(EXE_EXT): tools/test_glitch64_draw.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GL_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glitch64_n64_combiner$(EXE_EXT): tools/test_glitch64_n64_combiner.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GL_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glitch64_n64_combiner_gles$(EXE_EXT): tools/test_glitch64_n64_combiner.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GLES_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_es2.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGLESv2 -lm
test_glitch64_depth_image$(EXE_EXT): tools/test_glitch64_depth_image.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GL_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glitch64_depth_image_gles$(EXE_EXT): tools/test_glitch64_depth_image.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GLES_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_es2.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGLESv2 -lm
test_glitch64_readback$(EXE_EXT): tools/test_glitch64_readback.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GL_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glitch64_textures$(EXE_EXT): tools/test_glitch64_textures.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GL_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glitch64_textures_gles$(EXE_EXT): tools/test_glitch64_textures.c $(GLITCH64_TEST_SRCS)
	$(CC) $(GLITCH64_TEST_FLAGS) $(GLITCH64_GLES_FLAGS) $< $(GLITCH64_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_es2.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGLESv2 -lm
# glsm's draw target: the frontend presents the frame a renderer swapped,
# through the blit (desktop GL) and the texture copy (GLES 2); and the
# state glsm keeps is the state GL holds while the core draws
GLSM_TEST_SRCS := $(ROOT_DIR)/libretro/glsm/glsm.c $(LIBRETRO_COMM_DIR)/gfx/gl_capabilities.c $(LIBRETRO_COMM_DIR)/glsym/rglgen.c
GLSM_TEST_FLAGS := -D__LIBRETRO__ -I$(ROOT_DIR)/libretro -I$(ROOT_DIR)/libretro/glsym -I$(LIBRETRO_COMM_DIR)/include \
	$(filter -fsanitize=% -O% -g,$(CFLAGS)) -w
test_glsm_draw_target$(EXE_EXT): tools/test_glsm_draw_target.c $(GLSM_TEST_SRCS)
	$(CC) $(GLSM_TEST_FLAGS) -DHAVE_OPENGL $< $(GLSM_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glsm_draw_target_gles$(EXE_EXT): tools/test_glsm_draw_target.c $(GLSM_TEST_SRCS)
	$(CC) $(GLSM_TEST_FLAGS) -DHAVE_OPENGLES -DHAVE_OPENGLES2 $< $(GLSM_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_es2.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGLESv2 -lm

test_glsm_state$(EXE_EXT): tools/test_glsm_state.c $(GLSM_TEST_SRCS)
	$(CC) $(GLSM_TEST_FLAGS) -DHAVE_OPENGL $< $(GLSM_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_gl.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm
test_glsm_state_gles$(EXE_EXT): tools/test_glsm_state.c $(GLSM_TEST_SRCS)
	$(CC) $(GLSM_TEST_FLAGS) -DHAVE_OPENGLES -DHAVE_OPENGLES2 $< $(GLSM_TEST_SRCS) $(ROOT_DIR)/libretro/glsym/glsym_es2.c \
		-o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGLESv2 -lm

# Rice's textures (Texture.c, OGLTexture.c), on GL and GLES 2
RICE_TEXTURE_SRCS := $(VIDEODIR_RICE)/Texture.c $(VIDEODIR_RICE)/OGLTexture.c $(VIDEODIR_RICE)/RiceVk.c
test_rice_texture$(EXE_EXT): tools/test_rice_texture.c $(RICE_TEXTURE_SRCS) $(GLSM_TEST_SRCS)
	$(CC) $(GLSM_TEST_FLAGS) -DHAVE_OPENGL -I$(VIDEODIR_RICE) $< $(RICE_TEXTURE_SRCS) $(GLSM_TEST_SRCS) \
		$(ROOT_DIR)/libretro/glsym/glsym_gl.c -o $@ $(filter -fsanitize=%,$(LDFLAGS)) -lEGL -lGL -lm

GLITCH64_TESTS := test_glitch64_lfb_write$(EXE_EXT) test_glitch64_draw$(EXE_EXT) test_glitch64_readback$(EXE_EXT) test_glitch64_textures$(EXE_EXT) test_glitch64_textures_gles$(EXE_EXT) \
	test_glitch64_depth_image$(EXE_EXT) test_glitch64_depth_image_gles$(EXE_EXT) \
	test_glitch64_n64_combiner$(EXE_EXT) test_glitch64_n64_combiner_gles$(EXE_EXT) \
	test_glsm_draw_target$(EXE_EXT) test_glsm_draw_target_gles$(EXE_EXT) test_glsm_state$(EXE_EXT) test_glsm_state_gles$(EXE_EXT) \
	test_rice_texture$(EXE_EXT)

angrylion_replay$(EXE_EXT): tools/angrylion_replay.c $(ANGRYLION_TOOL_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_TOOL_OBJS) -o $@ -lpthread -lm

angrylion_vemit_test$(EXE_EXT): tools/angrylion_vemit_test.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION)/n64video -w $< -o $@

angrylion_gen_test$(EXE_EXT): tools/angrylion_gen_test.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION)/n64video -w $< -o $@

# HLE geometry frontend: the clipper's output must not depend on its
# scratch vertices' previous contents.
ANGRYLION_EMIT_OBJS := $(VIDEODIR_ANGRYLION)/rdp_emit_frontend.o \
	$(VIDEODIR_ANGRYLION)/rdp_emit_bridge.o \
	$(VIDEODIR_ANGRYLION)/rdp_emit_rsp.o \
	$(VIDEODIR_ANGRYLION)/rdp_emit_f3dtri.o \
	$(VIDEODIR_ANGRYLION)/rdp_emit.o
angrylion_clip_test$(EXE_EXT): tools/angrylion_clip_test.c $(ANGRYLION_EMIT_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_EMIT_OBJS) -o $@ -lm

# Fast3D walker: the near clip plane comes from the microcode data segment.
# The walkers reference the HLE activation glue for mid-list microcode
# swaps; the test satisfies those entry points itself, so the glue and the
# rasterizer stay out of the link.
ANGRYLION_WALKER_OBJS := $(filter-out $(VIDEODIR_ANGRYLION)/rdp_emit_hle.o, \
	$(patsubst %.c,%.o,$(wildcard $(VIDEODIR_ANGRYLION)/rdp_emit*.c))) \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.o \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.o \
	$(LIBRETRO_COMM_DIR)/time/rtime.o
angrylion_f3d_near_test$(EXE_EXT): tools/angrylion_f3d_near_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

angrylion_f3d_gbi1_test$(EXE_EXT): tools/angrylion_f3d_gbi1_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

angrylion_texrecip_test$(EXE_EXT): tools/angrylion_texrecip_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

angrylion_cbfd_light_test$(EXE_EXT): tools/angrylion_cbfd_light_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

angrylion_rare_clip_test$(EXE_EXT): tools/angrylion_rare_clip_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

angrylion_far_reject_test$(EXE_EXT): tools/angrylion_far_reject_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

# Legacy (GoldenEye / Perfect Dark) lighting: detection and rounding.
angrylion_legacy_light_test$(EXE_EXT): tools/angrylion_legacy_light_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

# S2DEX 1.x object commands: tile history, sprite triangles, RECTANGLE_R,
# SELECT_DL.
angrylion_s2dex1_test$(EXE_EXT): tools/angrylion_s2dex1_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

# Emitter divide unit against the cxd4 interpreter's VRCP/VRSQ pairs.
angrylion_divide_test$(EXE_EXT): tools/angrylion_divide_test.c $(CXD4DIR)/rsp.o $(ANGRYLION_EMIT_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(CXD4DIR)/rsp.o $(ANGRYLION_EMIT_OBJS) -o $@ -lm

# The RSP's multiplies and accumulator against 64-bit arithmetic, with the
# SSE2 paths and with the plain ones.
ANGRYLION_ACC_OBJS := $(filter-out $(VIDEODIR_ANGRYLION)/rdp_emit_f3dtri.o,$(ANGRYLION_WALKER_OBJS))
ANGRYLION_ACC_DEPS := tools/angrylion_rsp_accumulator_test.c $(VIDEODIR_ANGRYLION)/rdp_emit_f3dtri.c \
	$(wildcard $(CXD4DIR)/*.c $(CXD4DIR)/vu/*.c) $(CORE_DIR)/src/plugin/rsp_regs.h $(ANGRYLION_ACC_OBJS)
angrylion_rsp_accumulator_test$(EXE_EXT): $(ANGRYLION_ACC_DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(CXD4DIR)/rsp.c $(ANGRYLION_ACC_OBJS) -o $@ -lm

angrylion_rsp_accumulator_c_test$(EXE_EXT): $(ANGRYLION_ACC_DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -UARCH_MIN_SSE2 -DF3D_NO_SSE2 -I$(VIDEODIR_ANGRYLION) -w $< $(CXD4DIR)/rsp.c $(ANGRYLION_ACC_OBJS) -o $@ -lm

# The interpreter's other vector instructions, its vector loads and stores and
# the scalar ones it got wrong, a lane or a byte at a time.
CXD4_VECTOR_DEPS := tools/cxd4_vector_test.c $(wildcard $(CXD4DIR)/*.c $(CXD4DIR)/*.h $(CXD4DIR)/vu/*.c $(CXD4DIR)/vu/*.h)
cxd4_vector_test$(EXE_EXT): $(CXD4_VECTOR_DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(CXD4DIR) -w $< -o $@ -lm

cxd4_vector_c_test$(EXE_EXT): $(CXD4_VECTOR_DEPS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -UARCH_MIN_SSE2 -I$(CXD4DIR) -w $< -o $@ -lm

check-cxd4-vector: cxd4_vector_test$(EXE_EXT) cxd4_vector_c_test$(EXE_EXT)
	./cxd4_vector_test$(EXE_EXT)
	./cxd4_vector_c_test$(EXE_EXT)

# Rogue Squadron walker: the list's own SYNC_FULL is not forwarded.
angrylion_rs_fullsync_test$(EXE_EXT): tools/angrylion_rs_fullsync_test.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

# Fast3D triangle setup, clipper and vertex write (GoldenEye, Perfect Dark,
# Mario Kart 64) against LLE-captured vertex records and RDP words.
angrylion_f3dtri_test$(EXE_EXT): tools/angrylion_f3dtri_test.c tools/angrylion_f3dtri_expected.h $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -Itools -w $< $(ANGRYLION_WALKER_OBJS) -o $@ -lm

# The same vectors through the portable vector-unit lane loops.
angrylion_f3dtri_c_test$(EXE_EXT): tools/angrylion_f3dtri_test.c tools/angrylion_f3dtri_expected.h $(VIDEODIR_ANGRYLION)/rdp_emit_f3dtri.c $(ANGRYLION_WALKER_OBJS)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DF3D_NO_SSE2 -I$(VIDEODIR_ANGRYLION) -Itools -w $< $(VIDEODIR_ANGRYLION)/rdp_emit_f3dtri.c $(filter-out $(VIDEODIR_ANGRYLION)/rdp_emit_f3dtri.o,$(ANGRYLION_WALKER_OBJS)) -o $@ -lm

# The F3DEX2-family triangle writer on a fixed pseudo-random stream, with
# the SSE2 attribute lanes and with the scalar loop.
angrylion_tri_write_test$(EXE_EXT): tools/angrylion_tri_write_test.c $(VIDEODIR_ANGRYLION)/rdp_emit_rsp.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(VIDEODIR_ANGRYLION) -w $< $(VIDEODIR_ANGRYLION)/rdp_emit_rsp.c -o $@ -lm

angrylion_tri_write_c_test$(EXE_EXT): tools/angrylion_tri_write_test.c $(VIDEODIR_ANGRYLION)/rdp_emit_rsp.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -DRSP_NO_SSE2 -I$(VIDEODIR_ANGRYLION) -w $< $(VIDEODIR_ANGRYLION)/rdp_emit_rsp.c -o $@ -lm

ANGRYLION_CHECKS := angrylion_vemit_test$(EXE_EXT) angrylion_gen_test$(EXE_EXT) \
	angrylion_clip_test$(EXE_EXT) angrylion_f3d_near_test$(EXE_EXT) \
	angrylion_divide_test$(EXE_EXT) angrylion_rs_fullsync_test$(EXE_EXT) \
	angrylion_far_reject_test$(EXE_EXT) angrylion_f3d_gbi1_test$(EXE_EXT) \
	angrylion_hazard_wrap_test$(EXE_EXT) angrylion_order_test$(EXE_EXT) angrylion_texrecip_test$(EXE_EXT) \
	angrylion_cbfd_light_test$(EXE_EXT) angrylion_rare_clip_test$(EXE_EXT) \
	angrylion_dpc_regs_test$(EXE_EXT) angrylion_noise_frame_test$(EXE_EXT) \
	angrylion_legacy_light_test$(EXE_EXT) angrylion_s2dex1_test$(EXE_EXT) \
	angrylion_f3dtri_test$(EXE_EXT) angrylion_f3dtri_c_test$(EXE_EXT) \
	angrylion_tri_write_test$(EXE_EXT) angrylion_tri_write_c_test$(EXE_EXT) \
	angrylion_vi_workers_test$(EXE_EXT) angrylion_state_test$(EXE_EXT) angrylion_workers_test$(EXE_EXT) angrylion_upscale_test$(EXE_EXT) \
	angrylion_rsp_accumulator_test$(EXE_EXT) angrylion_rsp_accumulator_c_test$(EXE_EXT)

tools: $(ANGRYLION_TOOLS) lrhost$(EXE_EXT) angrylion_replay$(EXE_EXT) $(ANGRYLION_CHECKS)

# Run the angrylion self-tests: the vector emitter, the generated pipeline
# stage, and the HLE geometry frontend's regression lanes. Built with
# SANITIZER=address,undefined they also fail on any undefined behaviour.
check-angrylion: $(ANGRYLION_CHECKS)
	@set -e; for t in $(ANGRYLION_CHECKS); do echo "== $$t"; UBSAN_OPTIONS=halt_on_error=1 ./$$t; done

# Built-in 64DD IPL: boot test disks through the core with no IPL ROM and
# check the state their boot code finds against the retail IPL's (for a
# 43-block and an 8-block boot). Needs the core built first.
dd_ipl_hle_test$(EXE_EXT): tools/dd_ipl_hle_test.c tools/dd_ipl_hle_expected.h
	$(CC) $(CHECK_CFLAGS) -Itools $< -o $@

DD_IPL_CHECK_DIR := dd_ipl_check.tmp
check-dd-ipl: $(TARGET) lrhost$(EXE_EXT) dd_ipl_hle_test$(EXE_EXT)
	@set -e; rm -rf $(DD_IPL_CHECK_DIR); mkdir -p $(DD_IPL_CHECK_DIR)/lrhost-system; \
	for n in 43 8; do \
		echo "== $$n-block boot"; \
		./dd_ipl_hle_test$(EXE_EXT) disk $(DD_IPL_CHECK_DIR)/disk_$$n.ndd $$n; \
		( cd $(DD_IPL_CHECK_DIR) && LRHOST_RAMDUMP=ram_$$n.bin ../lrhost$(EXE_EXT) ../$(TARGET) disk_$$n.ndd 4 \
			parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
			parallel-n64-cpucore=pure_interpreter > /dev/null ); \
		./dd_ipl_hle_test$(EXE_EXT) check $(DD_IPL_CHECK_DIR)/ram_$$n.bin $$n; \
	done; \
	echo "== American disk"; \
	./dd_ipl_hle_test$(EXE_EXT) disk $(DD_IPL_CHECK_DIR)/disk_us.ndd 8 us; \
	( cd $(DD_IPL_CHECK_DIR) && LRHOST_RAMDUMP=ram_us.bin ../lrhost$(EXE_EXT) ../$(TARGET) disk_us.ndd 4 \
		parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
		parallel-n64-cpucore=pure_interpreter > /dev/null ); \
	./dd_ipl_hle_test$(EXE_EXT) check $(DD_IPL_CHECK_DIR)/ram_us.bin us; \
	rm -rf $(DD_IPL_CHECK_DIR)

# The cartridge's save is kept when it is loaded with a disk or a Transfer
# Pak game. Needs the core built first.
subsystem_save_test$(EXE_EXT): tools/subsystem_save_test.c
	$(CC) $(CHECK_CFLAGS) -I$(LIBRETRO_COMM_DIR)/include $< -o $@ $(if $(EXE_EXT),,-ldl)

check-subsystem-save: $(TARGET) subsystem_save_test$(EXE_EXT)
	./subsystem_save_test$(EXE_EXT) ./$(TARGET)

# A straight-line block longer than ari64's instruction buffer, booted
# through the core with each CPU core. Built with SANITIZER=address,undefined
# it also fails on any memory error or undefined behaviour in the CPU cores.
DYNAREC_BLOCK_CHECK_DIR := dynarec_block_check.tmp

dynarec_long_block_test$(EXE_EXT): tools/dynarec_long_block_test.c
	$(CC) -O1 -g $< -o $@

check-dynarec-block: $(TARGET) lrhost$(EXE_EXT) dynarec_long_block_test$(EXE_EXT)
	@set -e; rm -rf $(DYNAREC_BLOCK_CHECK_DIR); mkdir -p $(DYNAREC_BLOCK_CHECK_DIR)/lrhost-system; \
	./dynarec_long_block_test$(EXE_EXT) rom $(DYNAREC_BLOCK_CHECK_DIR)/long_block.z64; \
	for core in pure_interpreter cached_interpreter dynamic_recompiler dynamic_recompiler_ari64; do \
		echo "== $$core"; \
		( cd $(DYNAREC_BLOCK_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 LRHOST_RAMDUMP=ram_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) long_block.z64 4 \
			parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
			parallel-n64-cpucore=$$core > /dev/null ); \
		./dynarec_long_block_test$(EXE_EXT) check $(DYNAREC_BLOCK_CHECK_DIR)/ram_$$core.bin; \
	done; rm -rf $(DYNAREC_BLOCK_CHECK_DIR)

# The COP0 and COP2 move latches across a savestate: a state saved between
# the moves and their read-back is loaded into a fresh boot, with each CPU
# core, and must save back byte for byte. The `saved` step checks the save
# frame lands in that window.
SAVESTATE_LATCH_CHECK_DIR := savestate_latch_check.tmp
SAVESTATE_LATCH_SAVE_AT := 16

savestate_latch_test$(EXE_EXT): tools/savestate_latch_test.c
	$(CC) -O1 -g $< -o $@

check-savestate-latch: $(TARGET) lrhost$(EXE_EXT) savestate_latch_test$(EXE_EXT)
	@set -e; rm -rf $(SAVESTATE_LATCH_CHECK_DIR); mkdir -p $(SAVESTATE_LATCH_CHECK_DIR)/lrhost-system; \
	./savestate_latch_test$(EXE_EXT) rom $(SAVESTATE_LATCH_CHECK_DIR)/latch.z64; \
	for core in pure_interpreter cached_interpreter dynamic_recompiler dynamic_recompiler_ari64; do \
		echo "== $$core"; \
		( cd $(SAVESTATE_LATCH_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 LRHOST_SAVE=state_$$core.bin LRHOST_SAVE_AT=$(SAVESTATE_LATCH_SAVE_AT) \
			LRHOST_RAMDUMP=saved_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) latch.z64 $$(( $(SAVESTATE_LATCH_SAVE_AT) + 1 )) \
			parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
			parallel-n64-cpucore=$$core > /dev/null ); \
		./savestate_latch_test$(EXE_EXT) saved $(SAVESTATE_LATCH_CHECK_DIR)/saved_$$core.bin; \
		( cd $(SAVESTATE_LATCH_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 LRHOST_STATE=state_$$core.bin LRHOST_RESAVE=resave_$$core.bin \
			LRHOST_RAMDUMP=ram_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) latch.z64 120 \
			parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
			parallel-n64-cpucore=$$core > /dev/null ); \
		cmp $(SAVESTATE_LATCH_CHECK_DIR)/state_$$core.bin $(SAVESTATE_LATCH_CHECK_DIR)/resave_$$core.bin; \
		./savestate_latch_test$(EXE_EXT) check $(SAVESTATE_LATCH_CHECK_DIR)/ram_$$core.bin; \
	done; rm -rf $(SAVESTATE_LATCH_CHECK_DIR)

# Cached code across a state loaded back into the running session, as
# run-ahead and rewind load one: the state is saved before a function the
# payload later rewrites is called, and loaded once the rewritten one has
# run, so every CPU core must invalidate what it compiled from the page.
# A run-ahead pass, saving and loading around every frame, must end as the
# plain run does.
SAVESTATE_CODE_CHECK_DIR := savestate_code_check.tmp
SAVESTATE_CODE_SAVE_AT := 16
SAVESTATE_CODE_LOAD_AT := 100
SAVESTATE_CODE_OPTS := parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle

# Games gone astray, on each CPU core (tools/stray_game_test.c): held to a
# time, and to the address space of a session that compiles no more for them
STRAY_GAME_CHECK_DIR := stray_game_check_tmp
stray_game_test$(EXE_EXT): tools/stray_game_test.c
	$(CC) -O1 -g $< -o $@

check-stray-game: $(TARGET) lrhost$(EXE_EXT) stray_game_test$(EXE_EXT)
	@set -e; rm -rf $(STRAY_GAME_CHECK_DIR); mkdir -p $(STRAY_GAME_CHECK_DIR)/lrhost-system; \
	for kind in fault again slot nothing cart slide; do \
		./stray_game_test$(EXE_EXT) rom $$kind $(STRAY_GAME_CHECK_DIR)/$$kind.z64; \
		for core in pure_interpreter cached_interpreter dynamic_recompiler dynamic_recompiler_ari64; do \
			echo "== $$kind, $$core"; \
			( cd $(STRAY_GAME_CHECK_DIR) && ulimit -v 2000000 && LRHOST_RAMDUMP=$${kind}_$$core.bin timeout 60 \
				../lrhost$(EXE_EXT) ../$(TARGET) $$kind.z64 120 parallel-n64-gfxplugin=angrylion \
				parallel-n64-rspplugin=hle parallel-n64-cpucore=$$core > /dev/null 2>&1 ) \
				|| { echo "FAIL: it did not come back"; exit 1; }; \
			if [ $$kind = slide ]; then ./stray_game_test$(EXE_EXT) check $(STRAY_GAME_CHECK_DIR)/$${kind}_$$core.bin; fi; \
		done; \
	done; rm -rf $(STRAY_GAME_CHECK_DIR)

savestate_code_test$(EXE_EXT): tools/savestate_code_test.c
	$(CC) -O1 -g $< -o $@

check-savestate-code: $(TARGET) lrhost$(EXE_EXT) savestate_code_test$(EXE_EXT)
	@set -e; rm -rf $(SAVESTATE_CODE_CHECK_DIR); mkdir -p $(SAVESTATE_CODE_CHECK_DIR)/lrhost-system; \
	./savestate_code_test$(EXE_EXT) rom $(SAVESTATE_CODE_CHECK_DIR)/code.z64; \
	for core in pure_interpreter cached_interpreter dynamic_recompiler dynamic_recompiler_ari64; do \
		echo "== $$core"; \
		( cd $(SAVESTATE_CODE_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
			LRHOST_RAMDUMP=saved_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) code.z64 $$(( $(SAVESTATE_CODE_SAVE_AT) + 1 )) \
			$(SAVESTATE_CODE_OPTS) parallel-n64-cpucore=$$core > /dev/null ); \
		./savestate_code_test$(EXE_EXT) saved $(SAVESTATE_CODE_CHECK_DIR)/saved_$$core.bin; \
		( cd $(SAVESTATE_CODE_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
			LRHOST_RAMDUMP=before_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) code.z64 $$(( $(SAVESTATE_CODE_LOAD_AT) + 1 )) \
			$(SAVESTATE_CODE_OPTS) parallel-n64-cpucore=$$core > /dev/null ); \
		./savestate_code_test$(EXE_EXT) check $(SAVESTATE_CODE_CHECK_DIR)/before_$$core.bin; \
		( cd $(SAVESTATE_CODE_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
			LRHOST_SAVE=state_$$core.bin LRHOST_SAVE_AT=$(SAVESTATE_CODE_SAVE_AT) LRHOST_LOAD_AT=$(SAVESTATE_CODE_LOAD_AT) \
			LRHOST_RAMDUMP=after_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) code.z64 $$(( $(SAVESTATE_CODE_LOAD_AT) * 2 )) \
			$(SAVESTATE_CODE_OPTS) parallel-n64-cpucore=$$core > /dev/null ); \
		./savestate_code_test$(EXE_EXT) check $(SAVESTATE_CODE_CHECK_DIR)/after_$$core.bin; \
		( cd $(SAVESTATE_CODE_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
			LRHOST_RAMDUMP=plain_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) code.z64 $$(( $(SAVESTATE_CODE_LOAD_AT) * 2 )) \
			$(SAVESTATE_CODE_OPTS) parallel-n64-cpucore=$$core > /dev/null ); \
		( cd $(SAVESTATE_CODE_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 LRHOST_RUNAHEAD=1 \
			LRHOST_RAMDUMP=runahead_$$core.bin ../lrhost$(EXE_EXT) ../$(TARGET) code.z64 $$(( $(SAVESTATE_CODE_LOAD_AT) * 2 )) \
			$(SAVESTATE_CODE_OPTS) parallel-n64-cpucore=$$core > /dev/null ); \
		cmp $(SAVESTATE_CODE_CHECK_DIR)/plain_$$core.bin $(SAVESTATE_CODE_CHECK_DIR)/runahead_$$core.bin; \
	done; rm -rf $(SAVESTATE_CODE_CHECK_DIR)

# Instructions the recompilers run through the interpreter (BREAK, the
# COP2 moves, DCFC1/DCTC1): the pure interpreter's exception and value log is
# the reference, and every other CPU core must log the same.
CPU_FALLBACK_CHECK_DIR := cpu_fallback_check.tmp

cpu_fallback_test$(EXE_EXT): tools/cpu_fallback_test.c
	$(CC) -O1 -g $< -o $@

check-cpu-fallback: $(TARGET) lrhost$(EXE_EXT) cpu_fallback_test$(EXE_EXT)
	@set -e; rm -rf $(CPU_FALLBACK_CHECK_DIR); mkdir -p $(CPU_FALLBACK_CHECK_DIR)/lrhost-system; \
	./cpu_fallback_test$(EXE_EXT) rom $(CPU_FALLBACK_CHECK_DIR)/fallback.z64; \
	for core in pure_interpreter cached_interpreter dynamic_recompiler dynamic_recompiler_ari64; do \
		echo "== $$core"; \
		( cd $(CPU_FALLBACK_CHECK_DIR) && UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 LRHOST_RAMDUMP=ram_$$core.bin \
			../lrhost$(EXE_EXT) ../$(TARGET) fallback.z64 4 \
			parallel-n64-gfxplugin=angrylion parallel-n64-rspplugin=hle \
			parallel-n64-cpucore=$$core > /dev/null ); \
		if [ $$core = pure_interpreter ]; then \
			./cpu_fallback_test$(EXE_EXT) check $(CPU_FALLBACK_CHECK_DIR)/ram_$$core.bin; \
		else \
			./cpu_fallback_test$(EXE_EXT) compare $(CPU_FALLBACK_CHECK_DIR)/ram_pure_interpreter.bin \
				$(CPU_FALLBACK_CHECK_DIR)/ram_$$core.bin; \
		fi; \
	done; rm -rf $(CPU_FALLBACK_CHECK_DIR)

# Core self-tests: MMIO register and DMA bounds, the frontend memory map,
# framebuffer write notifications, COP0 exceptions, PI status, the MusyX
# voice loaders, the BOSS audio arithmetic and, in a HAVE_PARALLEL_RSP=1
# build, the paraLLEl-RSP DMEM wrap.  Each unit under test is compiled into
# its test; sanitizers are used where the toolchain has them.
ifeq ($(EXE_EXT),.exe)
CHECK_SANITIZE ?=
else
CHECK_SANITIZE ?= -fsanitize=address,undefined -fno-sanitize-recover=all
endif
CHECK_CFLAGS  := -O1 -g -w -ffunction-sections -fdata-sections
CHECK_LDFLAGS := -Wl,--gc-sections

CORE_DEVICE_DIR := $(CORE_DIR)/src/device
TEST_RCP_BOUNDS_SRCS := $(CORE_DEVICE_DIR)/rcp/ai/ai_controller.c \
	$(CORE_DEVICE_DIR)/rcp/mi/mi_controller.c \
	$(CORE_DEVICE_DIR)/rcp/pi/pi_controller.c \
	$(CORE_DEVICE_DIR)/rcp/rdp/rdp_core.c \
	$(CORE_DEVICE_DIR)/rcp/ri/ri_controller.c \
	$(CORE_DEVICE_DIR)/rcp/rsp/rsp_core.c \
	$(CORE_DEVICE_DIR)/rcp/si/si_controller.c \
	$(CORE_DEVICE_DIR)/rcp/vi/vi_controller.c \
	$(CORE_DEVICE_DIR)/cart/sram.c \
	$(CORE_DEVICE_DIR)/cart/is_viewer.c \
	$(CORE_DEVICE_DIR)/dd/dd_controller.c \
	$(CORE_DIR)/src/api/callbacks.c
test_rcp_bounds$(EXE_EXT): tools/test_rcp_bounds.c $(TEST_RCP_BOUNDS_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

TEST_SP_DMA_ROW_SRCS := $(CXD4DIR)/su.c $(wildcard $(CXD4DIR)/vu/*.c)
test_sp_dma_row$(EXE_EXT): tools/test_sp_dma_row.c $(TEST_SP_DMA_ROW_SRCS) $(CORE_DEVICE_DIR)/rcp/rsp/sp_dma_row.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_sp_dma_row.c $(TEST_SP_DMA_ROW_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_memory_map$(EXE_EXT): tools/test_memory_map.c $(CORE_DEVICE_DIR)/device_memory_map.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_fb_write$(EXE_EXT): tools/test_fb_write.c $(CORE_DEVICE_DIR)/rcp/rdp/fb.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

TEST_CP0_SRCS := $(CORE_DEVICE_DIR)/r4300/cp0.c $(CORE_DEVICE_DIR)/r4300/interrupt.c
test_cp0_exceptions$(EXE_EXT): tools/test_cp0_exceptions.c $(TEST_CP0_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# -Ofast as the core itself is built, so the compares are checked under the
# same floating-point assumptions
test_fpu_compare$(EXE_EXT): tools/test_fpu_compare.c
	$(CC) $(CHECK_CFLAGS) -Ofast $(CHECK_SANITIZE) -I$(CORE_DIR)/src \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

TEST_R4300_INTERP_SRCS := $(CORE_DEVICE_DIR)/r4300/cp0.c $(CORE_DEVICE_DIR)/r4300/interrupt.c \
	$(CORE_DEVICE_DIR)/r4300/pure_interp_modes.c $(CORE_DEVICE_DIR)/r4300/cp1.c $(CORE_DEVICE_DIR)/r4300/idec.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_xxh3.c $(LIBRETRO_COMM_DIR)/features/features_cpu.c
test_r4300_interp$(EXE_EXT): tools/test_r4300_interp.c $(CORE_DEVICE_DIR)/r4300/pure_interp.c \
		$(CORE_DEVICE_DIR)/r4300/mips_instructions.def $(TEST_R4300_INTERP_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$< $(TEST_R4300_INTERP_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

TEST_PI_SRCS := $(CORE_DEVICE_DIR)/rcp/pi/pi_controller.c $(CORE_DEVICE_DIR)/rcp/mi/mi_controller.c
test_pi_status$(EXE_EXT): tools/test_pi_status.c $(TEST_PI_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

TEST_MUSYX_SRCS := $(RSPDIR)/src/hle_memory.c $(RSPDIR)/src/audio.c \
	$(RSPDIR)/src/resample_hq.c
test_musyx_bounds$(EXE_EXT): tools/test_musyx_bounds.c $(RSPDIR)/src/musyx.c $(TEST_MUSYX_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(TEST_MUSYX_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_musyx_aux$(EXE_EXT): tools/test_musyx_aux.c $(RSPDIR)/src/musyx.c $(TEST_MUSYX_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(TEST_MUSYX_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# The HLE plugin's tasks, the graphics walkers' among them, in a savestate.
# (the walkers shift negative numbers left throughout)
TEST_HLE_STATE_SRCS := $(filter $(RSPDIR)/src/%.c,$(SOURCES_C)) $(RDP_EMIT_SOURCES_C)
test_hle_state$(EXE_EXT): tools/test_hle_state.c $(RSPDIR)/src/hle_state.h $(VIDEODIR_ANGRYLION)/rdp_emit_state.h $(TEST_HLE_STATE_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(VIDEODIR_ANGRYLION) -I$(CORE_DIR)/src/api -I$(LIBRETRO_COMM_DIR)/include \
		$< $(TEST_HLE_STATE_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) $(if $(CHECK_SANITIZE),-fno-sanitize=shift) -lm

test_hle_dispatch$(EXE_EXT): tools/test_hle_dispatch.c $(RSPDIR)/src/hle.c $(RSPDIR)/src/hle_memory.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(RSPDIR)/src/hle_memory.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_pif_write$(EXE_EXT): tools/test_pif_write.c $(CORE_DEVICE_DIR)/pif/pif.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

TEST_GB_CART_SRCS := $(CORE_DEVICE_DIR)/gb/gb_cart.c $(CORE_DEVICE_DIR)/gb/mbc3_rtc.c \
	$(CORE_DEVICE_DIR)/gb/m64282fp.c

test_gb_cart_clock$(EXE_EXT): tools/test_gb_cart_clock.c $(TEST_GB_CART_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gb_save_batch$(EXE_EXT): tools/test_gb_save_batch.c $(CORE_DIR)/src/backends/file_storage.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# the cheat engine on an RDRAM of its own, counting the code thrown away
test_cheats$(EXE_EXT): tools/test_cheats.c $(CORE_DIR)/src/main/cheat.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gb_cart_banks$(EXE_EXT): tools/test_gb_cart_banks.c $(TEST_GB_CART_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_calendar_time$(EXE_EXT): tools/test_calendar_time.c \
		$(CORE_DIR)/src/backends/libretro_clock.c $(CORE_DIR)/src/backends/clock_ctime_plus_delta.c \
		$(CORE_DEVICE_DIR)/cart/af_rtc.c $(CORE_DEVICE_DIR)/gb/mbc3_rtc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_dynarec_cache_pages$(EXE_EXT): tools/test_dynarec_cache_pages.c \
		$(CORE_DEVICE_DIR)/r4300/new_dynarec/cache_protect.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src \
		$< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Per-frame stop latches, once per host alias configuration of r4300.h
# (gnu89: the core headers carry // comments)
FRAME_REENTRY_CC := $(CC) -std=gnu89 -Werror=declaration-after-statement $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api
FRAME_REENTRY_DEPS := tools/test_frame_reentry.c $(CORE_DEVICE_DIR)/r4300/r4300.h $(CORE_DEVICE_DIR)/r4300/r4300_core.h \
	$(CORE_DEVICE_DIR)/r4300/new_dynarec/new_dynarec.h
test_frame_reentry$(EXE_EXT): $(FRAME_REENTRY_DEPS)
	$(FRAME_REENTRY_CC) -U__aarch64__ -U__arm64__ -U_M_X64 -UNEW_DYNAREC -DFRAME_REENTRY_CASE=base -c $< -o tools/test_frame_reentry_base.o
	$(FRAME_REENTRY_CC) -U__aarch64__ -U__arm64__ -U_M_X64 -DNEW_DYNAREC=3 -DFRAME_REENTRY_CASE=arm32 -c $< -o tools/test_frame_reentry_arm32.o
	$(FRAME_REENTRY_CC) -U__aarch64__ -U__arm64__ -D_M_X64 -DNEW_DYNAREC=2 -DFRAME_REENTRY_CASE=x64 -c $< -o tools/test_frame_reentry_x64.o
	$(FRAME_REENTRY_CC) -D__arm64__ -U__aarch64__ -UNEW_DYNAREC -DFRAME_REENTRY_CASE=arm64_interp -c $< -o tools/test_frame_reentry_arm64_interp.o
	$(FRAME_REENTRY_CC) -D__arm64__ -U__aarch64__ -DNEW_DYNAREC=4 -DFRAME_REENTRY_CASE=arm64_dynarec -c $< -o tools/test_frame_reentry_arm64_dynarec.o
	$(FRAME_REENTRY_CC) -c $< -o tools/test_frame_reentry_main.o
	$(CC) tools/test_frame_reentry_main.o tools/test_frame_reentry_base.o tools/test_frame_reentry_arm32.o tools/test_frame_reentry_x64.o \
		tools/test_frame_reentry_arm64_interp.o tools/test_frame_reentry_arm64_dynarec.o -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)
	rm -f tools/test_frame_reentry_*.o

test_re2_fill$(EXE_EXT): tools/test_re2_fill.c $(RSPDIR)/src/re2.c $(RSPDIR)/src/hle_memory.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(RSPDIR)/src/hle_memory.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_hle_dram_wrap$(EXE_EXT): tools/test_hle_dram_wrap.c $(RSPDIR)/src/hle_memory.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_alist_ops$(EXE_EXT): tools/test_alist_ops.c $(RSPDIR)/src/alist.c $(RSPDIR)/src/alist_nead.c $(TEST_MUSYX_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(TEST_MUSYX_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_alist_simd$(EXE_EXT): tools/test_alist_simd.c $(RSPDIR)/src/alist.c $(RSPDIR)/src/alist_simd.h $(TEST_MUSYX_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(TEST_MUSYX_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_alist_abi1$(EXE_EXT): tools/test_alist_abi1.c $(RSPDIR)/src/alist.c $(RSPDIR)/src/alist_audio.c $(TEST_MUSYX_SRCS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(RSPDIR)/src -I$(LIBRETRO_COMM_DIR)/include \
		$< $(TEST_MUSYX_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

ZBOSS_TEST_OBJS := $(filter-out $(VIDEODIR_ANGRYLION)/rdp_emit_zboss.o,$(ANGRYLION_WALKER_OBJS))
angrylion_zboss_audio_test$(EXE_EXT): tools/angrylion_zboss_audio_test.c \
		$(VIDEODIR_ANGRYLION)/rdp_emit_zboss.c $(ZBOSS_TEST_OBJS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_ANGRYLION) -I$(LIBRETRO_COMM_DIR)/include \
		$< $(ZBOSS_TEST_OBJS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# The controller backend is #included by the test, which defines the
# frontend globals it reads.
test_mouse_accum$(EXE_EXT): tools/test_mouse_accum.c \
		$(CORE_DIR)/src/plugin/emulate_game_controller_via_libretro.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_txresample$(EXE_EXT): tools/test_gliden64_txresample.c $(VIDEODIR_GLIDEN64)/src/GLideNHQ/TxReSample.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src $< $(VIDEODIR_GLIDEN64)/src/GLideNHQ/TxReSample.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_txquantize$(EXE_EXT): tools/test_gliden64_txquantize.c $(VIDEODIR_GLIDEN64)/src/GLideNHQ/TxQuantize.c \
		$(VIDEODIR_GLIDEN64)/src/GLideNHQ/txpool.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $(filter %.c,$^) \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# -Ofast as the core itself is built: that is what made the quotients one
# approximate reciprocal. No sanitizer: it keeps the loop from being
# vectorized, and the reciprocal with it
test_gliden64_combiner_scales$(EXE_EXT): tools/test_gliden64_combiner_scales.c $(VIDEODIR_GLIDEN64)/src/Graphics/CombinerValues.h
	$(CC) $(CHECK_CFLAGS) -Ofast -I$(VIDEODIR_GLIDEN64)/src tools/test_gliden64_combiner_scales.c -o $@ $(CHECK_LDFLAGS)

test_gliden64_combiner_table$(EXE_EXT): tools/test_gliden64_combiner_table.c $(VIDEODIR_GLIDEN64)/src/CombinerTable.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_texture_params$(EXE_EXT): tools/test_gliden64_texture_params.c $(VIDEODIR_GLIDEN64)/src/Graphics/gli_context.h
	$(CC) $(CHECK_CFLAGS) -std=c89 -pedantic-errors -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_texture_params.c \
		-o $@ $(CHECK_LDFLAGS)

test_gliden64_fb_formats$(EXE_EXT): tools/test_gliden64_fb_formats.c $(VIDEODIR_GLIDEN64)/src/Graphics/FramebufferFormats.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_texture_cache$(EXE_EXT): tools/test_gliden64_texture_cache.c $(VIDEODIR_GLIDEN64)/src/Textures.c \
		$(VIDEODIR_GLIDEN64)/src/TextureLRU.c $(VIDEODIR_GLIDEN64)/src/Graphics/FramebufferFormats.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/inc -Imupen64plus-core/src -Imupen64plus-core/src/api -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

GLIDEN64_CBR_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/ColorBufferReader.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_ColorBufferReader.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_ColorBufferReader.c
test_gliden64_color_reader$(EXE_EXT): tools/test_gliden64_color_reader.c $(GLIDEN64_CBR_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/ColorBufferReader.h $(VIDEODIR_GLIDEN64)/src/Graphics/PixelBuffer.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym \
		-isystem $(LIBRETRO_COMM_DIR)/include -isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		tools/test_gliden64_color_reader.c $(GLIDEN64_CBR_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_window_gpu$(EXE_EXT): tools/test_gliden64_window_gpu.c $(VIDEODIR_GLIDEN64)/src/DisplayWindowGpu.c
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym \
		-isystem $(LIBRETRO_COMM_DIR)/include -isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp -isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_window_gpu.c $(VIDEODIR_GLIDEN64)/src/DisplayWindowGpu.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_gl_info$(EXE_EXT): tools/test_gliden64_gl_info.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_GLInfo.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_GLInfo.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_gl_info.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_GLInfo.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Utils.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_gl_utils$(EXE_EXT): tools/test_gliden64_gl_utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Utils.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Utils.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLFunctions.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_gl_utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Utils.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# GLideN64's settings for a game and the core options (tools/test_gliden64_config.c)
test_gliden64_config$(EXE_EXT): tools/test_gliden64_config.c $(VIDEODIR_GLIDEN64)/src/mupenplus/Config_mupenplus.c \
		$(VIDEODIR_GLIDEN64)/src/Config.c $(LIBRETRO_COMM_DIR)/compat/compat_strl.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/inc -Imupen64plus-core/src -Imupen64plus-core/src/api -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# a texture rectangle kept to the RDP's texels (tools/test_gliden64_texrect_bounds.c)
test_gliden64_texrect_bounds$(EXE_EXT): tools/test_gliden64_texrect_bounds.c $(VIDEODIR_GLIDEN64)/src/DrawerRect.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/inc -Imupen64plus-core/src -Imupen64plus-core/src/api -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_texrect_gpu$(EXE_EXT): tools/test_gliden64_texrect_gpu.c $(VIDEODIR_GLIDEN64)/src/TexrectDrawer.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/FramebufferFormats.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/inc -Imupen64plus-core/src -Imupen64plus-core/src/api -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_depth_buffer$(EXE_EXT): tools/test_gliden64_depth_buffer.c $(VIDEODIR_GLIDEN64)/src/DepthBuffer.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/FramebufferFormats.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/inc -Imupen64plus-core/src -Imupen64plus-core/src/api -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_s2dex_fb$(EXE_EXT): tools/test_gliden64_s2dex_fb.c $(VIDEODIR_GLIDEN64)/src/uCodes/S2DEX_gfx.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-I$(VIDEODIR_GLIDEN64)/src/inc -I$(VIDEODIR_GLIDEN64)/src/uCodes -Imupen64plus-core/src -Imupen64plus-core/src/api -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Rice's texture conversions, held to what they gave as C++ (gnu89: the
# RDP state headers shared with the C++ renderers have // comments; not
# CHECK_CFLAGS, whose -w would let a declaration after a statement by)
RICE_CONVERT_SRCS := $(VIDEODIR_RICE)/ConvertImage.c $(VIDEODIR_RICE)/ConvertImage16.c $(VIDEODIR_RICE)/Texture.c
test_rice_convert$(EXE_EXT): tools/test_rice_convert.c $(RICE_CONVERT_SRCS)
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_convert.c $(RICE_CONVERT_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# Rice's texture cache, on a renderer of its own; its CRCs held to what
# they gave as C++ (gnu89 and not CHECK_CFLAGS, as test_rice_convert)
RICE_CACHE_SRCS := $(VIDEODIR_RICE)/TextureManager.c $(RICE_CONVERT_SRCS)
test_rice_texture_cache$(EXE_EXT): tools/test_rice_texture_cache.c $(RICE_CACHE_SRCS)
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_texture_cache.c $(RICE_CACHE_SRCS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# Rice's texels copied into the N64's colour image in RDRAM
test_rice_framebuffer$(EXE_EXT): tools/test_rice_framebuffer.c $(VIDEODIR_RICE)/FrameBufferRDRAM.c $(VIDEODIR_RICE)/Texture.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_framebuffer.c $(VIDEODIR_RICE)/FrameBufferRDRAM.c $(VIDEODIR_RICE)/Texture.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# Rice's configuration, on a configuration store of its own; held to what
# it did as C++
test_rice_config$(EXE_EXT): tools/test_rice_config.c $(VIDEODIR_RICE)/RiceConfig.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_config.c $(VIDEODIR_RICE)/RiceConfig.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Rice's vertex pipeline, on a renderer and RDRAM of its own; held to
# what it did as C++
test_rice_renderbase$(EXE_EXT): tools/test_rice_renderbase.c $(VIDEODIR_RICE)/RenderBase.c $(VIDEODIR_RICE)/VectorMath.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_renderbase.c $(VIDEODIR_RICE)/RenderBase.c $(VIDEODIR_RICE)/VectorMath.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# Rice's renderer state, on a GL side of its own
test_rice_render$(EXE_EXT): tools/test_rice_render.c $(VIDEODIR_RICE)/RiceRender.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_render.c $(VIDEODIR_RICE)/RiceRender.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Rice's frame-buffer manager; held to what it
# did as C++
test_rice_fb$(EXE_EXT): tools/test_rice_fb.c $(VIDEODIR_RICE)/FrameBuffer.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g -ffunction-sections -fdata-sections \
		$(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_fb.c $(VIDEODIR_RICE)/FrameBuffer.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_rice_gsp$(EXE_EXT): tools/test_rice_gsp.c $(VIDEODIR_RICE)/gSP_rice.c $(VIDEODIR_RICE)/VectorMath.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_gsp.c $(VIDEODIR_RICE)/gSP_rice.c $(VIDEODIR_RICE)/VectorMath.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_rice_decodedmux$(EXE_EXT): tools/test_rice_decodedmux.c $(VIDEODIR_RICE)/DecodedMux.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_decodedmux.c $(VIDEODIR_RICE)/DecodedMux.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_rice_combiner_text$(EXE_EXT): tools/test_rice_combiner_text.c $(VIDEODIR_RICE)/RiceCombinerText.c $(VIDEODIR_RICE)/DecodedMux.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_combiner_text.c $(VIDEODIR_RICE)/RiceCombinerText.c $(VIDEODIR_RICE)/DecodedMux.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_rice_gdp$(EXE_EXT): tools/test_rice_gdp.c $(VIDEODIR_RICE)/gDP_rice.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_gdp.c $(VIDEODIR_RICE)/gDP_rice.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_rice_blender$(EXE_EXT): tools/test_rice_blender.c $(VIDEODIR_RICE)/Blender.c Graphics/RDP/rdp_blender.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_RICE) -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		tools/test_rice_blender.c $(VIDEODIR_RICE)/Blender.c Graphics/RDP/rdp_blender.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_rice_vectormath$(EXE_EXT): tools/test_rice_vectormath.c $(VIDEODIR_RICE)/VectorMath.c
	$(CC) -std=gnu89 -Werror=declaration-after-statement -O1 -g $(CHECK_SANITIZE) -I$(VIDEODIR_RICE) \
		tools/test_rice_vectormath.c $(VIDEODIR_RICE)/VectorMath.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_rsp_viewport$(EXE_EXT): tools/test_rsp_viewport.c Graphics/RSP/rsp_viewport.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -IGraphics -I$(LIBRETRO_COMM_DIR)/include tools/test_rsp_viewport.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_rdp_blender$(EXE_EXT): tools/test_rdp_blender.c Graphics/RDP/rdp_blender.c Graphics/RDP/rdp_blender.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -IGraphics/RDP tools/test_rdp_blender.c Graphics/RDP/rdp_blender.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_rdp_coverage$(EXE_EXT): tools/test_rdp_coverage.c Graphics/rdp_coverage.c Graphics/rdp_coverage.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -IGraphics tools/test_rdp_coverage.c Graphics/rdp_coverage.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_combiner_options$(EXE_EXT): tools/test_gliden64_combiner_options.c $(VIDEODIR_GLIDEN64)/src/CombinerOptions.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_txutil$(EXE_EXT): tools/test_gliden64_txutil.c $(VIDEODIR_GLIDEN64)/src/GLideNHQ/TxUtil.c \
		$(VIDEODIR_GLIDEN64)/src/GLideNHQ/txpool.c $(LIBRETRO_COMM_DIR)/features/features_cpu.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $(filter %.c,$^) \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# rpng and the VFS it reads and writes through
TXIMAGE_TEST_SRC := $(VIDEODIR_GLIDEN64)/src/GLideNHQ/TxImage.c \
	$(addprefix $(LIBRETRO_COMM_DIR)/,formats/png/rpng.c formats/png/rpng_encode.c file/rpng_file.c \
	formats/image/image_cms.c \
	streams/file_stream.c vfs/vfs_implementation.c streams/trans_stream.c streams/trans_stream_deflate.c \
	streams/trans_stream_pipe.c streams/interface_stream.c streams/memory_stream.c encodings/encoding_crc32.c \
	encodings/encoding_deflate.c string/rstrtod.c string/stdstring.c compat/compat_strl.c file/file_path.c \
	file/file_path_io.c time/rtime.c encodings/encoding_utf.c compat/fopen_utf8.c features/features_cpu.c)
test_gliden64_tximage$(EXE_EXT): tools/test_gliden64_tximage.c $(TXIMAGE_TEST_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $^ \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_txcache_store$(EXE_EXT): tools/test_gliden64_txcache_store.c $(TXIMAGE_TEST_SRC) \
		$(addprefix $(VIDEODIR_GLIDEN64)/src/GLideNHQ/,TxCache.c TxUtil.c TxGz.c txpool.c) \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include \
		$(filter-out %/TxImage.c,$(filter %.c,$^)) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# GLideNHQ whole, through its C API
test_gliden64_txcache$(EXE_EXT): tools/test_gliden64_txcache.c $(TXIMAGE_TEST_SRC) \
		$(addprefix $(VIDEODIR_GLIDEN64)/src/GLideNHQ/,TxQuantize.c TxUtil.c TxCache.c TxTexCache.c TxHiResCache.c TxFilter.c TxReSample.c TxGz.c TextureFilters.c \
		TextureFilters_2xsai.c TextureFilters_hq2x.c TextureFilters_hq4x.c TextureFilters_xbrz.c txpool.c) \
		$(addprefix $(LIBRETRO_COMM_DIR)/,rthreads/retro_eventcount.c rthreads/rthreads.c file/retro_dirent.c)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $(filter %.c,$^) \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

test_gliden64_txhirescache$(EXE_EXT): tools/test_gliden64_txhirescache.c $(TXIMAGE_TEST_SRC) \
		$(addprefix $(VIDEODIR_GLIDEN64)/src/GLideNHQ/,TxQuantize.c TxUtil.c TxCache.c TxTexCache.c TxHiResCache.c TxFilter.c TxReSample.c TxGz.c TextureFilters.c \
		TextureFilters_2xsai.c TextureFilters_hq2x.c TextureFilters_hq4x.c TextureFilters_xbrz.c txpool.c) \
		$(addprefix $(LIBRETRO_COMM_DIR)/,rthreads/retro_eventcount.c rthreads/rthreads.c file/retro_dirent.c)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $(filter %.c,$^) \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

GLIDENHQ_FILTERS := $(addprefix $(VIDEODIR_GLIDEN64)/src/GLideNHQ/,TextureFilters.c TextureFilters_2xsai.c TextureFilters_hq2x.c TextureFilters_hq4x.c TextureFilters_xbrz.c)
test_gliden64_txfilters$(EXE_EXT): tools/test_gliden64_txfilters.c $(GLIDENHQ_FILTERS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDENHQ_FILTERS) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_xbrz$(EXE_EXT): tools/test_gliden64_xbrz.c tools/test_gliden64_xbrz.h $(VIDEODIR_GLIDEN64)/src/GLideNHQ/TextureFilters_xbrz.c
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/GLideNHQ -I$(LIBRETRO_COMM_DIR)/include $< \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# The Patch Manager and the pace it runs the console at (tools/test_patch_manager.c)
test_patch_manager$(EXE_EXT): tools/test_patch_manager.c $(ROOT_DIR)/libretro/patch_manager/patch_manager.c \
		$(ROOT_DIR)/libretro/patch_manager/patch_manager.h $(CORE_DIR)/src/device/rcp/vi/vi_pace.h \
		$(ROOT_DIR)/libretro/patch_manager/kigold/kig_fps_code.h $(ROOT_DIR)/libretro/patch_manager/kigold/kig_versions.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src \
		tools/test_patch_manager.c $(ROOT_DIR)/libretro/patch_manager/patch_manager.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Killer Instinct Gold's FPS Unlock: its code for the game's memory, stepped (tools/test_kigold_guest.c)
test_kigold_guest$(EXE_EXT): tools/test_kigold_guest.c $(ROOT_DIR)/libretro/patch_manager/patch_manager.h \
		$(ROOT_DIR)/libretro/patch_manager/kigold/kig_fps_code.h $(ROOT_DIR)/libretro/patch_manager/kigold/kig_versions.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(ROOT_DIR)/libretro -I$(CORE_DIR)/src \
		tools/test_kigold_guest.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_input_bitmasks$(EXE_EXT): tools/test_input_bitmasks.c \
		$(CORE_DIR)/src/plugin/emulate_game_controller_via_libretro.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
		-I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include -I$(ROOT_DIR)/libretro \
		$< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_temporal_upscaler$(EXE_EXT): tools/test_temporal_upscaler.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		-I$(LIBRETRO_COMM_DIR)/include $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# The list module and the libretro-common file and CRC code it reads
# and writes the list with.
PIPELINE_RECORDS_TEST_SRC := $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_record_list.c \
	$(LIBRETRO_COMM_DIR)/streams/file_stream.c $(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c $(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c $(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/file/file_path_io.c $(LIBRETRO_COMM_DIR)/time/rtime.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c
test_pipeline_records$(EXE_EXT): tools/test_pipeline_records.c $(PIPELINE_RECORDS_TEST_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan \
		-I$(LIBRETRO_COMM_DIR)/include $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's dump writer (tools/test_rdp_dump_write.c)
test_rdp_dump_write$(EXE_EXT): tools/test_rdp_dump_write.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_dump_write.c \
		$(filter-out %/pipeline_record_list.c,$(PIPELINE_RECORDS_TEST_SRC))
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		-I$(LIBRETRO_COMM_DIR)/include $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's VI register decoding (tools/test_vi_registers.c)
test_vi_registers$(EXE_EXT): tools/test_vi_registers.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_registers.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		-I$(LIBRETRO_COMM_DIR)/include $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's shader bank and the variants it picks (tools/test_shader_bank.c)
test_shader_bank$(EXE_EXT): tools/test_shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shaders/slangmosh.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) \
		tools/test_shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# what G_SETOTHERMODE_H and _L clear (tools/test_rsp_othermode.c)
test_rsp_othermode$(EXE_EXT): tools/test_rsp_othermode.c Graphics/RSP/rsp_othermode.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_rsp_othermode.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# where a texture rectangle starts on a GPU (tools/test_rdp_texrect.c)
test_rdp_texrect$(EXE_EXT): tools/test_rdp_texrect.c Graphics/RDP/rdp_texrect.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_rdp_texrect.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# what S2DEX has loaded and run already (tools/test_rsp_s2dex.c)
test_rsp_s2dex$(EXE_EXT): tools/test_rsp_s2dex.c Graphics/RSP/rsp_s2dex.h Graphics/RDP/rdp_texrect.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_rsp_s2dex.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's triangle and rectangle decoding (tools/test_primitive_decode.c)
test_primitive_decode$(EXE_EXT): tools/test_primitive_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_primitive_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's masked readback copy, with SSE2 and without (tools/test_masked_copy.c)
test_masked_copy$(EXE_EXT): tools/test_masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_masked_copy_scalar$(EXE_EXT): tools/test_masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.h
	$(CC) -std=c89 -pedantic -DRDP_MASKED_COPY_SCALAR $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's loads into TMEM (tools/test_tmem_load.c)
test_tmem_load$(EXE_EXT): tools/test_tmem_load.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_tmem_load.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# What parallel-RDP's renderer does on a device (tools/test_renderer_caps.c)
test_renderer_caps$(EXE_EXT): tools/test_renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.h $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/device_caps.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/device_caps.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's compute passes, recorded (tools/test_rdp_passes.c)
test_rdp_passes$(EXE_EXT): tools/test_rdp_passes.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_passes.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_passes.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_pipelines.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_buffers.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_name.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's renderer buffers and per-flush streams (tools/test_renderer_buffers.c)
test_renderer_buffers$(EXE_EXT): tools/test_renderer_buffers.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_buffers.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_buffers.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's compute pipelines, built ahead and after misses (tools/test_rdp_pipelines.c)
test_rdp_pipelines$(EXE_EXT): tools/test_rdp_pipelines.c tools/vk_test_device.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_pipelines.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_pipelines.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_name.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's renderer on the device (tools/test_rdp_renderer.c)
test_rdp_renderer$(EXE_EXT): tools/test_rdp_renderer.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_renderer.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_renderer.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_passes.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_pipelines.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_buffers.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_submit.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_sync_ring.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_timeline.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdram_coherency.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_command_decode.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_name.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/timer.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's commands, run into the renderer (tools/test_rdp_commands.c)
test_rdp_commands$(EXE_EXT): tools/test_rdp_commands.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_commands.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_commands.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_upscaler_view.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_renderer.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_renderer.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_passes.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_pipelines.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_buffers.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_submit.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_sync_ring.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_timeline.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdram_coherency.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_command_decode.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_name.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/timer.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's command processor on the device (tools/test_rdp_processor.c)
test_rdp_processor$(EXE_EXT): tools/test_rdp_processor.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_processor.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_processor.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_commands.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/command_ring.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_dump_write.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/video_interface.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_registers.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_image_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/upscaler_pass.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_upscaler_view.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_renderer.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_renderer.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_passes.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_pipelines.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_buffers.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_submit.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_sync_ring.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_timeline.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdram_coherency.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_command_decode.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_name.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/timer.c \
		$(filter-out %/pipeline_record_list.c,$(PIPELINE_RECORDS_TEST_SRC)) \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# The frontend's RDP command list intake (tools/test_rdp_intake.c)
test_rdp_intake$(EXE_EXT): tools/test_rdp_intake.c $(VIDEODIR_PARALLEL)/rdp_intake.c $(VIDEODIR_PARALLEL)/rdp_intake.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL) -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_rdp_intake.c $(VIDEODIR_PARALLEL)/rdp_intake.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# The frontend's pipeline file (tools/test_rdp_pipeline_files.c), read
# with the VFS's map and without
test_rdp_pipeline_files$(EXE_EXT): tools/test_rdp_pipeline_files.c $(VIDEODIR_PARALLEL)/rdp_pipeline_files.c \
		$(VIDEODIR_PARALLEL)/rdp_pipeline_files.h $(PIPELINE_RECORDS_TEST_SRC)
	$(CC) -std=c89 -D_DEFAULT_SOURCE -DHAVE_MMAP $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL) \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan -I$(LIBRETRO_COMM_DIR)/include \
		$(filter-out %/rdp_pipeline_files.c,$(filter %.c,$^)) -o $@ \
		$(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# What the frontend's temporal upscaler is given (tools/test_rdp_upscaler_policy.c)
test_rdp_upscaler_policy$(EXE_EXT): tools/test_rdp_upscaler_policy.c $(VIDEODIR_PARALLEL)/rdp_upscaler_policy.c \
		$(VIDEODIR_PARALLEL)/rdp_upscaler_policy.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL) \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp -I$(LIBRETRO_COMM_DIR)/include $(filter %.c,$^) -o $@ \
		$(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# Granite's Vulkan functions, loaded from the frontend's (tools/test_granite_vk.c)
test_granite_vk$(EXE_EXT): tools/test_granite_vk.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-loader/granite_vk.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-loader/granite_vk.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ \
		$(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# paraLLEl-RDP as the core's graphics plugin, on stand-ins (tools/test_parallel_frontend.c)
test_parallel_frontend$(EXE_EXT): tools/test_parallel_frontend.c $(VIDEODIR_PARALLEL)/parallel.c \
		$(VIDEODIR_PARALLEL)/rdp_intake.c $(VIDEODIR_PARALLEL)/rdp_upscaler_policy.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW -I$(VIDEODIR_PARALLEL) $(COMMAND_RING_TEST_INC) \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-loader -Imupen64plus-core/src/api -Imupen64plus-core/src \
		$(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# parallel-RDP's temporal upscaler view (tools/test_rdp_upscaler_view.c)
test_rdp_upscaler_view$(EXE_EXT): tools/test_rdp_upscaler_view.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_upscaler_view.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_upscaler_view.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# The worker that builds pipelines, and its stack (tools/test_rdp_worker.c)
test_rdp_worker$(EXE_EXT): tools/test_rdp_worker.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.h \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# parallel-RDP's timeline worker (tools/test_rdp_timeline.c)
test_rdp_timeline$(EXE_EXT): tools/test_rdp_timeline.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_timeline.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_timeline.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_worker.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/masked_copy.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's ring of per-flush stream buffers (tools/test_rdp_sync_ring.c)
test_rdp_sync_ring$(EXE_EXT): tools/test_rdp_sync_ring.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_sync_ring.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_sync_ring.h \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's submissions (tools/test_rdp_submit.c)
test_rdp_submit$(EXE_EXT): tools/test_rdp_submit.c tools/vk_test_device.h \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_submit.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_submit.h \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's draw queue (tools/test_rdp_queue.c)
test_rdp_queue$(EXE_EXT): tools/test_rdp_queue.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_queue.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/renderer_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/device_caps.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/tmem_load.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# parallel-RDP's state commands, decoded (tools/test_rdp_command_decode.c)
test_rdp_command_decode$(EXE_EXT): tools/test_rdp_command_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_command_decode.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_command_decode.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_rdp_command_decode.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_command_decode.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# What parallel-RDP works out of its state for each primitive (tools/test_rdp_state.c)
test_rdp_state$(EXE_EXT): tools/test_rdp_state.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/primitive_decode.h
	$(CC) -std=c89 -pedantic $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) \
		tools/test_rdp_state.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdp_state.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's object pools (util/pool.c) and aligned allocation, built as C
# once for the tests that use them
GRANITE_POOL_TEST_OBJS := tools/granite_pool_for_tests.o tools/granite_aligned_for_tests.o
tools/granite_pool_for_tests.o: $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include -c $< -o $@
tools/granite_aligned_for_tests.o: $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include -c $< -o $@

# The slot pools themselves, for odd slot sizes and from several threads
test_granite_pool$(EXE_EXT): tools/test_granite_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_PARALLEL)/parallel-rdp/util -I$(LIBRETRO_COMM_DIR)/include \
		$^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's device memory allocator (tools/test_vk_memory_allocator.c)
test_vk_memory_allocator$(EXE_EXT): tools/test_vk_memory_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# parallel-RDP's VI intermediate image reuse rules
test_vi_image_pool$(EXE_EXT): tools/test_vi_image_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_image_pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_image_pool.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) \
		tools/test_vi_image_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_image_pool.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

COMMAND_RING_TEST_INC := -I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp -I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan \
	-I$(VIDEODIR_PARALLEL)/parallel-rdp/util -I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-loader \
	-I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include -I$(LIBRETRO_COMM_DIR)/include

# The command ring alone, with a stand-in processor (tools/test_command_ring.c).
COMMAND_RING_TEST_SRC := tools/test_command_ring.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/command_ring.c \
	$(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c
test_command_ring$(EXE_EXT): $(COMMAND_RING_TEST_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's fence wait protocol, fence and semaphore pools and cookies (tools/test_vk_sync.c)
VK_SYNC_TEST_SRC := tools/test_vk_sync.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/fence_wait.c \
	$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/cookie.c \
	$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c
test_vk_sync$(EXE_EXT): $(VK_SYNC_TEST_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's command pools (tools/test_vk_command_pool.c)
test_vk_command_pool$(EXE_EXT): tools/test_vk_command_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_pool.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's texture formats and upload layout (tools/test_vk_texture_format.c)
test_vk_texture_format$(EXE_EXT): tools/test_vk_texture_format.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/texture_format.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's descriptor set allocator (tools/test_vk_descriptor_set.c)
test_vk_descriptor_set$(EXE_EXT): tools/test_vk_descriptor_set.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's shader and pipeline layouts (tools/test_vk_shader.c)
test_vk_shader$(EXE_EXT): tools/test_vk_shader.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's per-program pipeline map, from threads (tools/test_vk_pipeline_map.c)
test_vk_pipeline_map$(EXE_EXT): tools/test_vk_pipeline_map.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_map.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's render passes (tools/test_vk_render_pass.c)
test_vk_render_pass$(EXE_EXT): tools/test_vk_render_pass.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_pass.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's framebuffer allocator (tools/test_vk_framebuffer.c)
test_vk_framebuffer$(EXE_EXT): tools/test_vk_framebuffer.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/framebuffer.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's pipeline hashes and create infos (tools/test_vk_pipeline_compile.c)
test_vk_pipeline_compile$(EXE_EXT): tools/test_vk_pipeline_compile.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_compile.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_pass.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's resource bindings and descriptor set flushing (tools/test_vk_resource_bindings.c)
test_vk_resource_bindings$(EXE_EXT): tools/test_vk_resource_bindings.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/resource_bindings.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's command buffer state and its flushing (tools/test_vk_command_state.c)
test_vk_command_state$(EXE_EXT): tools/test_vk_command_state.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/resource_bindings.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's command buffer operations on images (tools/test_vk_command_ops.c)
test_vk_command_ops$(EXE_EXT): tools/test_vk_command_ops.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_ops.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's queue submission composer (tools/test_vk_submit_batch.c)
test_vk_submit_batch$(EXE_EXT): tools/test_vk_submit_batch.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/submit_batch.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's memory type choice and buffer creation (tools/test_vk_buffer_create.c)
test_vk_buffer_create$(EXE_EXT): tools/test_vk_buffer_create.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_create.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's image and image view creation (tools/test_vk_image_create.c)
test_vk_image_create$(EXE_EXT): tools/test_vk_image_create.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/image_create.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_create.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_ops.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's image upload (tools/test_vk_image_upload.c)
test_vk_image_upload$(EXE_EXT): tools/test_vk_image_upload.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/image_upload.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/image_create.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/texture_format.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_create.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_ops.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's vertex and uniform block pool (tools/test_vk_buffer_pool.c)
test_vk_buffer_pool$(EXE_EXT): tools/test_vk_buffer_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_pool.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's counted buffers and buffer views (tools/test_vk_buffer.c)
test_vk_buffer$(EXE_EXT): tools/test_vk_buffer.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/cookie.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's counted images and image views (tools/test_vk_image.c)
test_vk_image$(EXE_EXT): tools/test_vk_image.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/image.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/cookie.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's sampler (tools/test_vk_sampler.c)
test_vk_sampler$(EXE_EXT): tools/test_vk_sampler.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sampler.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/cookie.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's counted fences (tools/test_vk_fence.c)
test_vk_fence$(EXE_EXT): tools/test_vk_fence.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/fence.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/fence_wait.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's counted semaphores (tools/test_vk_semaphore.c)
test_vk_semaphore$(EXE_EXT): tools/test_vk_semaphore.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/semaphore.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/submit_batch.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_garbage.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's queue waits and staging plan (tools/test_vk_queue_submit.c)
test_vk_queue_submit$(EXE_EXT): tools/test_vk_queue_submit.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/queue_submit.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/semaphore.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/submit_batch.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_garbage.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's frame waits (tools/test_vk_frame_sync.c)
test_vk_frame_sync$(EXE_EXT): tools/test_vk_frame_sync.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_sync.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's deferred memory release (tools/test_vk_memory_release.c)
test_vk_memory_release$(EXE_EXT): tools/test_vk_memory_release.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_release.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's Vulkan context (tools/test_vk_context.c)
test_vk_context$(EXE_EXT): tools/test_vk_context.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/context.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's device capabilities (tools/test_vk_device_caps.c)
test_vk_device_caps$(EXE_EXT): tools/test_vk_device_caps.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/device_caps.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Granite's shader, program and layout caches (tools/test_vk_program_cache.c)
test_vk_program_cache$(EXE_EXT): tools/test_vk_program_cache.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/program_cache.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_map.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_pass.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's render targets (tools/test_vk_render_target.c)
test_vk_render_target$(EXE_EXT): tools/test_vk_render_target.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_target.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/program_cache.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/framebuffer.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_map.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_pass.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's command buffer (tools/test_vk_command_buffer.c)
test_vk_command_buffer$(EXE_EXT): tools/test_vk_command_buffer.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_buffer.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_ops.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/resource_bindings.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_compile.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_map.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/program_cache.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_pass.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_target.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/framebuffer.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/device_caps.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's frame contexts (tools/test_vk_frame_context.c)
test_vk_frame_context$(EXE_EXT): tools/test_vk_frame_context.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_context.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_sync.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_garbage.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/release_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_release.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's submissions (tools/test_vk_submission.c)
test_vk_submission$(EXE_EXT): tools/test_vk_submission.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/submission.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/queue_submit.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/submit_batch.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/semaphore.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/fence.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/fence_wait.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_create.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_context.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_sync.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_garbage.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/release_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_release.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/memory_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_buffer.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_state.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/command_ops.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/resource_bindings.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/descriptor_set.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/shader.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_compile.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_map.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/program_cache.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_pass.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/render_target.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/framebuffer.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/device_caps.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/buffer_pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's device (tools/test_vk_device.c): every C file of the Vulkan layer but the context
test_vk_device$(EXE_EXT): tools/test_vk_device.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# parallel-RDP's upscaler passes on the device (tools/test_rdp_upscaler_pass.c)
test_rdp_upscaler_pass$(EXE_EXT): tools/test_rdp_upscaler_pass.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/upscaler_pass.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# parallel-RDP's video interface on the device (tools/test_rdp_video_interface.c)
test_rdp_video_interface$(EXE_EXT): tools/test_rdp_video_interface.c tools/vk_test_device.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/video_interface.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_registers.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/vi_image_pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/upscaler_pass.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# parallel-RDP's RDRAM kept in step with the GPU's (tools/test_rdram_coherency.c)
test_rdram_coherency$(EXE_EXT): tools/test_rdram_coherency.c tools/vk_test_device.h $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/rdram_coherency.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/shader_bank.c \
		$(filter-out %/context.c,$(wildcard $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/*.c)) \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/legion_allocator.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/thread_id.c \
		$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $(filter %.c,$^) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread -lm

# Granite's saved pipeline cache and pipeline record table (tools/test_vk_pipeline_cache.c)
test_vk_pipeline_cache$(EXE_EXT): tools/test_vk_pipeline_cache.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/pipeline_cache.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DRETRO_ATOMIC_FORCE_GCC_NEW $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's per-frame garbage lists (tools/test_frame_garbage.c)
test_frame_garbage$(EXE_EXT): tools/test_frame_garbage.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_garbage.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# GLideN64's combiner key journal, from a thread (tools/test_combiner_journal.c)
COMBINER_JOURNAL_TEST_SRC := $(VIDEODIR_GLIDEN64)/src/CombinerKeyJournal.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
	$(LIBRETRO_COMM_DIR)/file/retro_dirent.c \
	$(LIBRETRO_COMM_DIR)/rthreads/retro_eventcount.c $(LIBRETRO_COMM_DIR)/streams/file_stream.c \
	$(LIBRETRO_COMM_DIR)/vfs/vfs_implementation.c $(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c $(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/file/file_path_io.c $(LIBRETRO_COMM_DIR)/time/rtime.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c $(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c $(LIBRETRO_COMM_DIR)/features/features_cpu.c
test_combiner_journal$(EXE_EXT): tools/test_combiner_journal.c $(COMBINER_JOURNAL_TEST_SRC) $(VIDEODIR_GLIDEN64)/src/CombinerKeyJournal.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_combiner_journal.c $(COMBINER_JOURNAL_TEST_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# GLideN64's NEON matrix, vector, vertex and lighting code against the C++ it replaced
# (tools/test_gliden64_neon_math.c), for 32-bit ARM and AArch64 through
# qemu-user: needs gcc-arm-linux-gnueabihf, gcc-aarch64-linux-gnu and
# qemu-user. With the sources' C89 checked for both.
NEON_MATH_SRCS := $(VIDEODIR_GLIDEN64)/src/Neon/3DMathNeon.c $(VIDEODIR_GLIDEN64)/src/Neon/gSPNeon.c
NEON_MATH_INC := -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api \
	-I$(ROOT_DIR)/libretro -D__NEON_OPT -D__LIBRETRO__
check_gliden64_neon: tools/test_gliden64_neon_math.c $(NEON_MATH_SRCS)
	for f in $(NEON_MATH_SRCS); do \
		arm-linux-gnueabihf-gcc -std=c89 -pedantic -Wno-long-long -Werror=pedantic -Werror=declaration-after-statement \
			-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard $(NEON_MATH_INC) -fsyntax-only $$f || exit 1; \
		aarch64-linux-gnu-gcc -std=c89 -pedantic -Wno-long-long -Werror=pedantic -Werror=declaration-after-statement \
			$(NEON_MATH_INC) -fsyntax-only $$f || exit 1; done
	arm-linux-gnueabihf-gcc -O2 -mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard $(NEON_MATH_INC) \
		tools/test_gliden64_neon_math.c $(NEON_MATH_SRCS) -o test_gliden64_neon_math_arm -lm
	aarch64-linux-gnu-gcc -O2 $(NEON_MATH_INC) tools/test_gliden64_neon_math.c $(NEON_MATH_SRCS) \
		-o test_gliden64_neon_math_aarch64 -lm
	qemu-arm -L /usr/arm-linux-gnueabihf ./test_gliden64_neon_math_arm
	qemu-aarch64 -L /usr/aarch64-linux-gnu ./test_gliden64_neon_math_aarch64

# Glide64's Vulkan cache, one file every game shares (tools/test_glitch64_vk_cache.c),
# read with the VFS's map and without
test_glitch64_vk_cache$(EXE_EXT): tools/test_glitch64_vk_cache.c $(VIDEODIR_GLIDE)/Glitch64/glitch64_vk_cache.c \
		$(VIDEODIR_GLIDE)/Glitch64/glitch64_vk_cache.h $(COMBINER_JOURNAL_TEST_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DHAVE_MMAP -I$(VIDEODIR_GLIDE)/Glitch64 -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_glitch64_vk_cache.c $(filter-out $(VIDEODIR_GLIDEN64)/%,$(COMBINER_JOURNAL_TEST_SRC)) \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# GLideN64's Vulkan cache, one file every game shares (tools/test_gliden64_vk_cache.c),
# read with the VFS's map and without
test_gliden64_vk_cache$(EXE_EXT): tools/test_gliden64_vk_cache.c $(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_cache.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_cache.h $(COMBINER_JOURNAL_TEST_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DHAVE_MMAP -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext \
		-I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_vk_cache.c $(filter-out $(VIDEODIR_GLIDEN64)/%,$(COMBINER_JOURNAL_TEST_SRC)) \
		-o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# What a parallel-rdp pipeline miss uses, allocated up front
test_pipeline_pending$(EXE_EXT): tools/test_pipeline_pending.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/pipeline_pending.h \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) tools/test_pipeline_pending.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# Granite's release queue, from several threads (tools/test_release_queue.c)
test_release_queue$(EXE_EXT): tools/test_release_queue.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/release_queue.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/frame_garbage.c $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan/sync_pools.c \
		$(VIDEODIR_PARALLEL)/parallel-rdp/util/pool.c $(VIDEODIR_PARALLEL)/parallel-rdp/util/aligned_alloc.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) $(COMMAND_RING_TEST_INC) $^ -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lpthread

# GLideN64's RDRAM writeback converting read-back rows in place, against
# the compacting copy it replaced
test_gliden64_write_rdram$(EXE_EXT): tools/test_gliden64_write_rdram.c $(VIDEODIR_GLIDEN64)/src/RdramWrite.c $(VIDEODIR_GLIDEN64)/src/gli_rdram_write.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_write_rdram.c $(VIDEODIR_GLIDEN64)/src/RdramWrite.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# GLideN64's fills of a frame buffer into RDRAM against its asynchronous
# colour copies (tools/test_gliden64_fill_rdram.c)
test_gliden64_fill_rdram$(EXE_EXT): tools/test_gliden64_fill_rdram.c $(VIDEODIR_GLIDEN64)/src/FrameBufferRdram.c $(VIDEODIR_GLIDEN64)/src/gli_fb_rdram.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_fill_rdram.c $(VIDEODIR_GLIDEN64)/src/FrameBufferRdram.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Who filters a texture in GLideN64 (tools/test_gliden64_texture_sampler.c)
test_gliden64_texture_sampler$(EXE_EXT): tools/test_gliden64_texture_sampler.c $(VIDEODIR_GLIDEN64)/src/TextureSizes.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_texture_sampler.c $(VIDEODIR_GLIDEN64)/src/TextureSizes.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# The images beside the picture (tools/test_rdp_images.c)
test_rdp_images$(EXE_EXT): tools/test_rdp_images.c $(ROOT_DIR)/Graphics/RDP/rdp_images.c $(ROOT_DIR)/Graphics/RDP/rdp_images.h
	$(CC) -std=gnu89 -Werror=declaration-after-statement $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include tools/test_rdp_images.c $(ROOT_DIR)/Graphics/RDP/rdp_images.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# The renderers' RDP triangles (tools/test_rdp_triangle.c)
test_rdp_triangle$(EXE_EXT): tools/test_rdp_triangle.c $(ROOT_DIR)/Graphics/RDP/rdp_triangle.c $(ROOT_DIR)/Graphics/RDP/rdp_triangle.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) tools/test_rdp_triangle.c $(ROOT_DIR)/Graphics/RDP/rdp_triangle.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# GLideN64 clipping triangles as the RSP does (tools/test_gliden64_tri_clip.c)
test_gliden64_tri_clip$(EXE_EXT): tools/test_gliden64_tri_clip.c $(VIDEODIR_GLIDEN64)/src/TriangleClip.c $(VIDEODIR_GLIDEN64)/src/gli_tri_clip.h $(ROOT_DIR)/Graphics/RSP/rsp_clip.c $(ROOT_DIR)/Graphics/RSP/rsp_clip.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_tri_clip.c $(VIDEODIR_GLIDEN64)/src/TriangleClip.c $(ROOT_DIR)/Graphics/RSP/rsp_clip.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# The depth GLideN64 draws into RDRAM (tools/test_gliden64_depth_raster.c)
test_gliden64_depth_raster$(EXE_EXT): tools/test_gliden64_depth_raster.c $(VIDEODIR_GLIDEN64)/src/DepthBufferRender/DepthBufferRender.c $(VIDEODIR_GLIDEN64)/src/DepthBufferRender/DepthBufferRender.h
	$(CC) -std=gnu99 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_depth_raster.c $(VIDEODIR_GLIDEN64)/src/DepthBufferRender/DepthBufferRender.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# Glide64's and glN64's RDP command lists (tools/test_rdp_list.c)
test_rdp_list$(EXE_EXT): tools/test_rdp_list.c $(ROOT_DIR)/Graphics/RDP/RDP_state.c $(ROOT_DIR)/Graphics/RDP/RDP_state.h
	$(CC) -std=gnu89 -Werror=declaration-after-statement $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -I$(CORE_DIR)/src/api -I$(CORE_DIR)/custom -I$(LIBRETRO_COMM_DIR)/include tools/test_rdp_list.c $(ROOT_DIR)/Graphics/RDP/RDP_state.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# Glide64's LoadBlock and LoadTile copies, where dxt wraps
test_glide64_loadblock$(EXE_EXT): tools/test_glide64_loadblock.c Graphics/RDP/rdp_load.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include tools/test_glide64_loadblock.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# GLideN64's fixed point matrix elements, negative ones too (C99: a C89 build
# does not have the sanitizer look at the shift)
test_gliden64_matrix_element$(EXE_EXT): tools/test_gliden64_matrix_element.c $(VIDEODIR_GLIDEN64)/src/3DMath.h
	$(CC) -std=c99 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_matrix_element.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# the host texture format holding every bit of the N64's texels
test_gliden64_texture_formats$(EXE_EXT): tools/test_gliden64_texture_formats.c $(VIDEODIR_GLIDEN64)/src/TextureDecode.c $(VIDEODIR_GLIDEN64)/src/convert.c $(VIDEODIR_GLIDEN64)/src/gli_texdecode.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_texture_formats.c $(VIDEODIR_GLIDEN64)/src/TextureDecode.c $(VIDEODIR_GLIDEN64)/src/convert.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# the RDRAM to colour buffer copy widening 5-bit channels to 8
test_gliden64_rdram_to_color$(EXE_EXT): tools/test_gliden64_rdram_to_color.c $(VIDEODIR_GLIDEN64)/src/RdramToColor.c $(VIDEODIR_GLIDEN64)/src/gli_rdram_to_color.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include tools/test_gliden64_rdram_to_color.c $(VIDEODIR_GLIDEN64)/src/RdramToColor.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# every state GLideN64 draws in is one the backends build a pipeline for
GLIDEN64_STATES_SRC := $(VIDEODIR_GLIDEN64)/src/BlendMode.c $(VIDEODIR_GLIDEN64)/src/DrawerStates.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vkr_states.c
test_gliden64_states$(EXE_EXT): tools/test_gliden64_states.c $(GLIDEN64_STATES_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vkr_states.h
	$(CC) $(CHECK_CFLAGS) -DNDEBUG $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(LIBRETRO_COMM_DIR)/include \
		-isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include -I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp -I$(CORE_DIR)/src/api $< $(GLIDEN64_STATES_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# -Ofast as the core itself is built: that is what lost the pixel
test_gln64_scale$(EXE_EXT): tools/test_gln64_scale.c mupen64plus-video-gln64/src/gln64Scale.h
	$(CC) -std=c89 -pedantic -Wno-long-long $(CHECK_CFLAGS) -Ofast -I$(LIBRETRO_COMM_DIR)/include $< -o $@ $(CHECK_LDFLAGS)

# -Ofast as the core itself is built: that is what turned the quotient into
# a product with the reciprocal
test_gliden64_window_scale$(EXE_EXT): tools/test_gliden64_window_scale.c $(VIDEODIR_GLIDEN64)/src/DisplayWindow.c
	$(CC) $(CHECK_CFLAGS) -Ofast $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -I$(LIBRETRO_COMM_DIR)/include -isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include -I$(CORE_DIR)/src/api tools/test_gliden64_window_scale.c $(VIDEODIR_GLIDEN64)/src/DisplayWindow.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_deferred_readback$(EXE_EXT): tools/test_gliden64_deferred_readback.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/DeferredReadback.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -isystem $(LIBRETRO_COMM_DIR)/include $< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_glide64_fb_readback$(EXE_EXT): tools/test_glide64_fb_readback.c $(VIDEODIR_GLIDE)/Glide64/FBReadback.h Graphics/image_convert.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(LIBRETRO_COMM_DIR)/include $< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# GLideN64 is moving to C89 a file at a time: what has moved stays there
GLIDEN64_C89 := N64.c TxFilterStub.c GLideNHQ/TextureFilters.c GLideNHQ/TextureFilters_2xsai.c GLideNHQ/TextureFilters_hq2x.c GLideNHQ/TextureFilters_hq4x.c GLideNHQ/TextureFilters_xbrz.c GLideNHQ/TxGz.c GLideNHQ/TxReSample.c GLideNHQ/TxQuantize.c GLideNHQ/TxImage.c GLideNHQ/TxUtil.c GLideNHQ/TxCache.c GLideNHQ/TxTexCache.c GLideNHQ/TxHiResCache.c GLideNHQ/TxFilter.c convert.c RSP_LoadMatrix.c 3DMath.c CRC32.c RDP.c CRC_OPT.c GLideN64.c SoftwareRender.c DepthBufferRender/ClipPolygon.c DepthBufferRender/DepthBufferRender.c \
	gDP.c VI.c RSP.c GBI.c gSP.c TexrectDrawer.c FrameBufferInfo.c ZlutTexture.c PaletteTexture.c NoiseTexture.c StereoFrames.c TextureFilterHandler.c PostProcessor.c Config.c CombinerKey.c CombinerOptions.c Graphics/CombinerValues.c Graphics/Context.c Graphics/FramebufferFormats.c Graphics/OpenGLContext/GLFunctions.c Graphics/OpenGLContext/opengl_Utils.c Graphics/OpenGLContext/opengl_GLInfo.c Graphics/ColorBufferReader.c Graphics/OpenGLContext/opengl_ColorBufferReader.c Graphics/OpenGLContext/opengl_BufferedDrawer.c Graphics/OpenGLContext/opengl_UnbufferedDrawer.c Graphics/OpenGLContext/opengl_BufferManipulationObjectFactory.c Graphics/OpenGLContext/opengl_TextureManipulationObjectFactory.c Graphics/OpenGLContext/opengl_CachedFunctions.c Graphics/OpenGLContext/opengl_ContextImpl.c Graphics/OpenGLContext/GLSL/glsl_Utils.c Graphics/OpenGLContext/GLSL/glsl_FXAA.c Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.c Graphics/OpenGLContext/GLSL/glsl_CombinerProgramUniformFactory.c Graphics/OpenGLContext/GLSL/glsl_ShaderStorage.c Graphics/OpenGLContext/GLSL/glsl_SpecialShadersFactory.c Graphics/OpenGLContext/GLSL/glsl_CombinerProgramBuilder.c BufferCopy/RDRAMtoColorBuffer.c BufferCopy/DepthBufferToRDRAM.c BufferCopy/ColorBufferToRDRAM.c GraphicsDrawer.c FrameBufferTextures.c FrameBuffer.c DisplayWindowGpu.c Graphics/VulkanContext/vk_ColorBufferReader.c Graphics/VulkanContext/vk_ContextImpl.c Graphics/CombinerStages.c Combiner.c CombinerTable.c PluginAPI.c DisplayWindow.c DepthBuffer.c CombinerDecode.c TextureDecode.c TextureSizes.c Textures.c TextureLRU.c VIUpdate.c FrameBufferRdram.c FrameBufferList.c RdramWrite.c RdramToColor.c TriangleList.c TriangleClip.c DrawerViewport.c DrawerStates.c DrawerRect.c TexrectSpecial.c BlendMode.c mupenplus/Config_mupenplus.c uCodes/F5Rogue.c uCodes/F5Indi_Naboo.c \
	uCodes/S2DEX.c uCodes/S2DEX_gfx.c \
	uCodes/ZSort.c uCodes/ZSortBOSS.c \
	uCodes/T3DUX.c uCodes/Turbo3D.c \
	uCodes/F3DEX2.c uCodes/F3DEX2ACCLAIM.c uCodes/F3DFLX2.c uCodes/L3D.c uCodes/L3DEX.c uCodes/L3DEX2.c uCodes/F3DEX3.c \
	uCodes/F3DEX095.c uCodes/F3DZEX2.c uCodes/F3DPD.c uCodes/F3DTEXA.c uCodes/F3DGOLDEN.c uCodes/S2DEX2.c uCodes/F3DBETA.c uCodes/F3DAM.c uCodes/F3DEX.c uCodes/F3DSETA.c uCodes/F3DDKR.c uCodes/F3DEX2CBFD.c uCodes/F3D.c \
	Graphics/VulkanContext/vk_spirv.c Graphics/VulkanContext/vk_shaders.c \
	Graphics/D3DContext/spv_parse.c Graphics/D3DContext/spv_dxbc.c Graphics/D3DContext/dx_container.c Graphics/D3DContext/dx_quads.c \
	Graphics/D3DContext/spv_dxil.c Graphics/D3DContext/dxil_writer.c Graphics/D3DContext/spv_sm3.c Graphics/D3DContext/dx9_shaders.c Graphics/Deko3dContext/spv_maxwell.c \
	Graphics/MetalContext/air_writer.c Graphics/MetalContext/spv_air.c Graphics/MetalContext/spvg_air.c Graphics/D3DContext/spvg_dxil.c \
	Graphics/VulkanContext/vk_renderer.c Graphics/VulkanContext/vk_device.c Graphics/VulkanContext/vk_upscaler.c Graphics/VulkanContext/vkr_states.c
check_gliden64_c89:
	@if grep -rn "pragma GCC diagnostic" $(VIDEODIR_GLIDEN64)/src --include=*.h --include=*.c --exclude-dir=inc; then echo "no diagnostic pragmas: they turn this check off"; exit 1; fi
	for f in $(GLIDEN64_C89); do $(CC) -std=c89 -pedantic -Wno-long-long -Werror=pedantic -Werror=declaration-after-statement \
		-Werror=implicit-function-declaration -Werror=implicit-int -Werror=strict-prototypes -D_DEFAULT_SOURCE \
		-isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include -isystem mupen64plus-core/src/api -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem libretro -isystem libretro/glsym -D__LIBRETRO__ \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/uCodes -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext \
		-fsyntax-only $(VIDEODIR_GLIDEN64)/src/$$f || exit 1; done
	$(CC) -std=c89 -pedantic -Wno-long-long -Werror=pedantic -Werror=declaration-after-statement \
		-Werror=implicit-function-declaration -Werror=implicit-int -Werror=strict-prototypes -D_DEFAULT_SOURCE -DHAVE_VKR_METAL \
		-isystem tools/metal/include -isystem $(LIBRETRO_COMM_DIR)/include -I$(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		-I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -fsyntax-only $(VIDEODIR_GLIDEN64)/src/Graphics/MetalContext/mtl_renderer.c

GLIDEN64_SPIRV_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_spirv.c $(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_shaders.c \
	$(VIDEODIR_GLIDE)/Glitch64/glitch64_vk_shaders.c $(VIDEODIR_RICE)/RiceVkShaders.c $(VIDEODIR_GLN64)/gln64VkShaders.c
test_gliden64_folded$(EXE_EXT): tools/test_gliden64_folded.c tools/spv_run.h $(GLIDEN64_SPIRV_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_parse.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -Itools -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext \
		-I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) \
		$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_parse.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm
test_gliden64_spirv$(EXE_EXT): tools/test_gliden64_spirv.c $(GLIDEN64_SPIRV_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

DX_SHADER_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_parse.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_dxbc.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_container.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_quads.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_dxil.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dxil_writer.c
test_dx_shaders$(EXE_EXT): tools/test_dx_shaders.c $(GLIDEN64_SPIRV_SRC) $(DX_SHADER_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) $(DX_SHADER_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# And as Direct3D 9 shader model 3 (spv_sm3.c), each run against its SPIR-V
SM3_SHADER_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_parse.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_sm3.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_container.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_quads.c
test_sm3_shaders$(EXE_EXT): tools/test_sm3_shaders.c tools/spv_run.h tools/ms_assemble.h $(GLIDEN64_SPIRV_SRC) $(SM3_SHADER_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) $(SM3_SHADER_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) $(if $(filter .exe,$(EXE_EXT)),-ld3d9) -lm

# And as shader model 2, with less where a device takes no more (dx9_shaders.c)
SM2_SHADER_SRC := $(SM3_SHADER_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx9_shaders.c
test_sm2_shaders$(EXE_EXT): tools/test_sm2_shaders.c tools/spv_run.h tools/ms_assemble.h $(GLIDEN64_SPIRV_SRC) $(SM2_SHADER_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) $(SM2_SHADER_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) $(if $(filter .exe,$(EXE_EXT)),-ld3d9) -lm

# The Switch's code cache for the recompiler, on a libnx in software
SWITCH_JIT_DIR := $(CORE_DIR)/src/device/r4300/new_dynarec/arm64
test_switch_jit$(EXE_EXT): tools/test_switch_jit.c tools/libnx/switch.h $(SWITCH_JIT_DIR)/switch_jit.c $(SWITCH_JIT_DIR)/switch_jit.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -Itools/libnx -I$(SWITCH_JIT_DIR) $< $(SWITCH_JIT_DIR)/switch_jit.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# And as the Switch's machine code (spv_maxwell.c), the same way
MAXWELL_SHADER_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_parse.c $(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/spv_maxwell.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_quads.c
test_maxwell_shaders$(EXE_EXT): tools/test_maxwell_shaders.c tools/spv_run.h tools/maxwell_run.h $(GLIDEN64_SPIRV_SRC) $(MAXWELL_SHADER_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext \
		-Itools/deko3d $(COMMAND_RING_TEST_INC) -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) $(MAXWELL_SHADER_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

# And as Metal's AIR (spv_air.c), which tools/metal/air_native.py makes this
# machine's code: needs clang and LLVM's opt and llvm-dis, 14 to 18
AIR_SHADER_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spv_parse.c $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/dx_quads.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/MetalContext/air_writer.c $(VIDEODIR_GLIDEN64)/src/Graphics/MetalContext/spv_air.c
test_air_shaders$(EXE_EXT): tools/test_air_shaders.c tools/spv_run.h tools/metal/mtlsim.h $(GLIDEN64_SPIRV_SRC) $(AIR_SHADER_SRC)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -Itools -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext \
		-I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include $< $(GLIDEN64_SPIRV_SRC) $(AIR_SHADER_SRC) -o $@ \
		$(CHECK_LDFLAGS) $(CHECK_SANITIZE) -rdynamic -ldl -lm

# whether a Mac's Metal takes the libraries that test left (on a Mac)
test_air_metal$(EXE_EXT): tools/test_air_metal.c
	$(CC) -std=gnu89 -Wall -O1 $< -o $@ -framework Metal -framework Foundation -lobjc

# parallel-RDP's shaders as AIR (spvg_air.c): each on Vulkan and, through
# tools/metal/air_native.py, as this machine's code. (Not CHECK_SANITIZE: a
# threadgroup's threads have stacks of their own, which the address
# sanitizer does not follow.)
RDP_AIR_SANITIZE := -fsanitize=undefined -fno-sanitize-recover=all
RDP_AIR_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/MetalContext/spvg_air.c $(VIDEODIR_GLIDEN64)/src/Graphics/MetalContext/air_writer.c
test_rdp_air$(EXE_EXT): tools/test_rdp_air.c tools/rdp_air_case.h tools/metal/mtlsim.h $(RDP_AIR_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spvg_module.h
	$(CC) -std=gnu89 -Wall -Wdeclaration-after-statement -O1 $(RDP_AIR_SANITIZE) -Itools -I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include \
		$< $(RDP_AIR_SRC) -o $@ $(RDP_AIR_SANITIZE) -rdynamic -ldl -lm

# and what a Mac's Metal makes of the folder that test left (on a Mac)
test_rdp_metal$(EXE_EXT): tools/test_rdp_metal.c tools/rdp_air_case.h
	$(CC) -std=gnu89 -Wall -O1 -Itools $< -o $@ -framework Metal -framework Foundation -lobjc

# Whether this Mac's GPU lets a fragment read what its pixel has, with a
# shader of Apple's own compiler (on a Mac)
test_fetch_metal$(EXE_EXT): tools/test_fetch_metal.c
	$(CC) -std=gnu89 -Wall -O1 $< -o $@ -framework Metal -framework Foundation -lobjc

# And through uam2, as on the Switch 2 (spv_drako3d.c). UAM2=<a checkout of
# github.com/ouncebrew/uam2>, UAM2RT=<where libuam2rt is, built for this
# machine with -Druntime=true>
test_drako3d_shaders$(EXE_EXT): tools/test_maxwell_shaders.c tools/spv_run.h tools/maxwell_run.h $(GLIDEN64_SPIRV_SRC) $(MAXWELL_SHADER_SRC) \
		$(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/spv_drako3d.c
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -DTEST_DRAKO3D -DHAVE_THREADS -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext \
		-I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext \
		-Itools/deko3d $(COMMAND_RING_TEST_INC) -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include -I$(UAM2)/include \
		$< $(GLIDEN64_SPIRV_SRC) $(MAXWELL_SHADER_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/spv_drako3d.c \
		$(LIBRETRO_COMM_DIR)/rthreads/rthreads.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -L$(UAM2RT) -Wl,-rpath,$(UAM2RT) -luam2rt -lpthread -lm

# and what it keeps of the others between sessions
DK_KEPT_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/dk_kept.c $(LIBRETRO_COMM_DIR)/encodings/encoding_xxh3.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c
test_dk_kept$(EXE_EXT): tools/test_dk_kept.c $(DK_KEPT_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/dk_kept.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext -I$(LIBRETRO_COMM_DIR)/include \
		$< $(DK_KEPT_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# The deko3d renderer's shaders made ahead (dk_baked.h), the Switch's set and
# the Switch 2's: to be made again when vk_shaders.c, vk_spirv.c, another
# renderer's shaders or either compiler change. UAM2 and UAM2RT as above.
BAKE_INC := -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext \
	-I$(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext -I$(VIDEODIR_RICE) -I$(VIDEODIR_GLN64) -I$(LIBRETRO_COMM_DIR)/include
BAKE_SRC := tools/deko3d/bake_shaders.c $(GLIDEN64_SPIRV_SRC) $(MAXWELL_SHADER_SRC) $(LIBRETRO_COMM_DIR)/encodings/encoding_xxh3.c \
	$(LIBRETRO_COMM_DIR)/features/features_cpu.c
BAKED_DIR := $(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/baked
bake_shaders1$(EXE_EXT): $(BAKE_SRC)
	$(CC) $(CHECK_CFLAGS) $(BAKE_INC) $(BAKE_SRC) -o $@ $(CHECK_LDFLAGS) -lm
bake_shaders2$(EXE_EXT): $(BAKE_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/spv_drako3d.c
	$(CC) $(CHECK_CFLAGS) -DBAKE_SWITCH2 -DHAVE_THREADS $(BAKE_INC) -I$(UAM2)/include $(BAKE_SRC) \
		$(VIDEODIR_GLIDEN64)/src/Graphics/Deko3dContext/spv_drako3d.c $(LIBRETRO_COMM_DIR)/rthreads/rthreads.c \
		-o $@ $(CHECK_LDFLAGS) -L$(UAM2RT) -Wl,-rpath,$(UAM2RT) -luam2rt -lpthread -lm
bake_deko3d_shaders: bake_shaders1$(EXE_EXT) bake_shaders2$(EXE_EXT)
	mkdir -p $(BAKED_DIR)
	./bake_shaders1$(EXE_EXT) $(BAKED_DIR)/switch1.inc
	./bake_shaders2$(EXE_EXT) $(BAKED_DIR)/switch2.inc
.PHONY: bake_deko3d_shaders

# and whether the Switch's set still is what this tree makes (no uam2)
check_baked_deko3d_shaders: bake_shaders1$(EXE_EXT)
	./bake_shaders1$(EXE_EXT) switch1.inc.now
	cmp switch1.inc.now $(BAKED_DIR)/switch1.inc && rm -f switch1.inc.now

# parallel-RDP's compute shaders as D3D12 DXIL (spvg_dxil.c), each through
# the checker DX_CHECK_DXIL names
test_rdp_dxil$(EXE_EXT): tools/test_rdp_dxil.c $(RDP_DXIL_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext/spvg_module.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext $< $(RDP_DXIL_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# A Vulkan layer for tools/ci/parallel_rdp_dxil.py: compute shaders go to
# DXIL (spvg_dxil.c) and back (dxil-spirv) before the driver sees them.
vk_dxil_roundtrip_layer.so: tools/vk_dxil_roundtrip_layer.c $(RDP_DXIL_SRC)
	$(CC) -O2 -Wall -shared -fPIC -fvisibility=hidden -I$(VIDEODIR_GLIDEN64)/src/Graphics/D3DContext \
		-I$(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include $< $(RDP_DXIL_SRC) -o $@ -lpthread

test_gliden64_texture_objects$(EXE_EXT): tools/test_gliden64_texture_objects.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_TextureManipulationObjectFactory.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_TextureManipulationObjectFactory.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_texture_objects.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_TextureManipulationObjectFactory.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_gl_cache$(EXE_EXT): tools/test_gliden64_gl_cache.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_CachedFunctions.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_CachedFunctions.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_gl_cache.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_CachedFunctions.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_gl_context$(EXE_EXT): tools/test_gliden64_gl_context.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_ContextImpl.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_CachedFunctions.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Programs.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_gl_context.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_ContextImpl.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_glsl_utils$(EXE_EXT): tools/test_gliden64_glsl_utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.h \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_FXAA.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_FXAA.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_glsl_utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_FXAA.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_glsl_program$(EXE_EXT): tools/test_gliden64_glsl_program.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.h \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramUniformFactory.c $(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_glsl_program.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramUniformFactory.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_glsl_storage$(EXE_EXT): tools/test_gliden64_glsl_storage.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_ShaderStorage.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramUniformFactory.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Programs.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_StdHash.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -Dmalloc=test_malloc -Drealloc=test_realloc \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_glsl_storage.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_ShaderStorage.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramImpl.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramUniformFactory.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c \
		$(LIBRETRO_COMM_DIR)/compat/compat_strl.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_std_hash$(EXE_EXT): tools/test_gliden64_std_hash.c tools/test_gliden64_std_hash.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_StdHash.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_std_hash.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_glsl_builder$(EXE_EXT): tools/test_gliden64_glsl_builder.c tools/test_gliden64_glsl_builder.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramBuilder.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Programs.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c \
		$(VIDEODIR_GLIDEN64)/src/CombinerKey.c $(VIDEODIR_GLIDEN64)/src/CombinerDecode.c
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_glsl_builder.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_CombinerProgramBuilder.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c \
		$(VIDEODIR_GLIDEN64)/src/CombinerKey.c $(VIDEODIR_GLIDEN64)/src/CombinerDecode.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_glsl_special$(EXE_EXT): tools/test_gliden64_glsl_special.c tools/test_gliden64_glsl_special.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_SpecialShadersFactory.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Programs.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_Utils.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_FXAA.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_FXAA.h
	$(CC) -std=c89 -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_glsl_special.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_SpecialShadersFactory.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/GLSL/glsl_FXAA.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_rdram_to_cb$(EXE_EXT): tools/test_gliden64_rdram_to_cb.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/RDRAMtoColorBuffer.c \
		$(VIDEODIR_GLIDEN64)/src/BufferCopy/RDRAMtoColorBuffer.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_rdram_to_cb.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/RDRAMtoColorBuffer.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_fb_textures$(EXE_EXT): tools/test_gliden64_fb_textures.c $(VIDEODIR_GLIDEN64)/src/FrameBufferTextures.c \
		$(VIDEODIR_GLIDEN64)/src/gli_fb_rdram.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_fb_textures.c $(VIDEODIR_GLIDEN64)/src/FrameBufferTextures.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_framebuffer$(EXE_EXT): tools/test_gliden64_framebuffer.c $(VIDEODIR_GLIDEN64)/src/FrameBuffer.c \
		$(VIDEODIR_GLIDEN64)/src/FrameBufferList.c $(VIDEODIR_GLIDEN64)/src/FrameBuffer.h $(VIDEODIR_GLIDEN64)/src/gli_framebuffer.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api -isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include \
		tools/test_gliden64_framebuffer.c $(VIDEODIR_GLIDEN64)/src/FrameBuffer.c $(VIDEODIR_GLIDEN64)/src/FrameBufferList.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_vk_context$(EXE_EXT): tools/test_gliden64_vk_context.c $(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_ContextImpl.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c $(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.h \
		$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_cache.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api -isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include \
		-isystem $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		tools/test_gliden64_vk_context.c $(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_ContextImpl.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/CombinerStages.c $(LIBRETRO_COMM_DIR)/compat/compat_strl.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

# (it includes the source)
test_gliden64_upscaler_cut$(EXE_EXT): tools/test_gliden64_upscaler_cut.c \
		$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext/vk_upscaler.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ \
		-I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics -I$(VIDEODIR_GLIDEN64)/src/Graphics/VulkanContext \
		-isystem $(ROOT_DIR)/libretro -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api -isystem $(VIDEODIR_PARALLEL)/parallel-rdp/vulkan-headers/include \
		-isystem $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp \
		tools/test_gliden64_upscaler_cut.c $(VIDEODIR_PARALLEL)/parallel-rdp/parallel-rdp/temporal_upscaler.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_drawer$(EXE_EXT): tools/test_gliden64_drawer.c $(VIDEODIR_GLIDEN64)/src/GraphicsDrawer.c \
		$(VIDEODIR_GLIDEN64)/src/GraphicsDrawer.h $(VIDEODIR_GLIDEN64)/src/gli_drawer.h
	$(CC) -std=c89 -D_DEFAULT_SOURCE -Werror=implicit-function-declaration $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_drawer.c $(VIDEODIR_GLIDEN64)/src/GraphicsDrawer.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE) -lm

test_gliden64_color_to_rdram$(EXE_EXT): tools/test_gliden64_color_to_rdram.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/ColorBufferToRDRAM.c \
		$(VIDEODIR_GLIDEN64)/src/BufferCopy/ColorBufferToRDRAM.h $(VIDEODIR_GLIDEN64)/src/BufferCopy/DeferredReadback.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_color_to_rdram.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/ColorBufferToRDRAM.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_depth_to_rdram$(EXE_EXT): tools/test_gliden64_depth_to_rdram.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/DepthBufferToRDRAM.c \
		$(VIDEODIR_GLIDEN64)/src/BufferCopy/DepthBufferToRDRAM.h $(VIDEODIR_GLIDEN64)/src/BufferCopy/DeferredReadback.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		-isystem mupen64plus-core/src -isystem mupen64plus-core/src/api \
		tools/test_gliden64_depth_to_rdram.c $(VIDEODIR_GLIDEN64)/src/BufferCopy/DepthBufferToRDRAM.c -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

GLIDEN64_BUFOBJ_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_BufferManipulationObjectFactory.c \
	$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Utils.c $(VIDEODIR_GLIDEN64)/src/Graphics/FramebufferFormats.c
test_gliden64_buffer_objects$(EXE_EXT): tools/test_gliden64_buffer_objects.c $(GLIDEN64_BUFOBJ_SRC) \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_BufferManipulationObjectFactory.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_buffer_objects.c $(GLIDEN64_BUFOBJ_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

GLIDEN64_DRAWER_SRC := $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_BufferedDrawer.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_UnbufferedDrawer.c
test_gliden64_gl_drawer$(EXE_EXT): tools/test_gliden64_gl_drawer.c $(GLIDEN64_DRAWER_SRC) $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_Drawer.h \
		$(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_RingSegments.h $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_AttribArrays.h
	$(CC) -std=c89 $(CHECK_CFLAGS) $(CHECK_SANITIZE) -D__LIBRETRO__ -I$(VIDEODIR_GLIDEN64)/src -I$(VIDEODIR_GLIDEN64)/src/Graphics \
		-isystem $(ROOT_DIR)/libretro -isystem $(ROOT_DIR)/libretro/glsym -isystem $(LIBRETRO_COMM_DIR)/include \
		tools/test_gliden64_gl_drawer.c $(GLIDEN64_DRAWER_SRC) -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

test_gliden64_ring_segments$(EXE_EXT): tools/test_gliden64_ring_segments.c $(VIDEODIR_GLIDEN64)/src/Graphics/OpenGLContext/opengl_RingSegments.h
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(VIDEODIR_GLIDEN64)/src -Ilibretro-common/include $< -o $@ $(CHECK_LDFLAGS) $(CHECK_SANITIZE)

CORE_CHECKS := test_rcp_bounds$(EXE_EXT) test_memory_map$(EXE_EXT) test_fb_write$(EXE_EXT) \
	test_cp0_exceptions$(EXE_EXT) test_r4300_interp$(EXE_EXT) test_fpu_compare$(EXE_EXT) test_pi_status$(EXE_EXT) \
	test_musyx_bounds$(EXE_EXT) test_musyx_aux$(EXE_EXT) test_alist_ops$(EXE_EXT) test_alist_simd$(EXE_EXT) test_alist_abi1$(EXE_EXT) test_hle_dispatch$(EXE_EXT) test_hle_state$(EXE_EXT) angrylion_zboss_audio_test$(EXE_EXT) \
	test_mouse_accum$(EXE_EXT) test_input_bitmasks$(EXE_EXT) test_hle_dram_wrap$(EXE_EXT) test_pif_write$(EXE_EXT) \
	test_re2_fill$(EXE_EXT) test_temporal_upscaler$(EXE_EXT) test_pipeline_records$(EXE_EXT) test_rdp_dump_write$(EXE_EXT) test_vi_registers$(EXE_EXT) test_shader_bank$(EXE_EXT) test_primitive_decode$(EXE_EXT) test_masked_copy$(EXE_EXT) test_masked_copy_scalar$(EXE_EXT) test_pipeline_pending$(EXE_EXT) test_rdp_state$(EXE_EXT) test_tmem_load$(EXE_EXT) test_renderer_caps$(EXE_EXT) test_rdp_pipelines$(EXE_EXT) test_renderer_buffers$(EXE_EXT) test_rdp_passes$(EXE_EXT) test_rdp_queue$(EXE_EXT) test_rdp_submit$(EXE_EXT) test_rdp_sync_ring$(EXE_EXT) test_rdp_command_decode$(EXE_EXT) test_rdp_timeline$(EXE_EXT) test_rdp_upscaler_view$(EXE_EXT) test_rdp_renderer$(EXE_EXT) test_rdp_commands$(EXE_EXT) test_rdp_processor$(EXE_EXT) test_rdp_intake$(EXE_EXT) test_rdp_pipeline_files$(EXE_EXT) test_rdp_upscaler_policy$(EXE_EXT) test_granite_vk$(EXE_EXT) test_parallel_frontend$(EXE_EXT) \
	test_command_ring$(EXE_EXT) test_rdp_worker$(EXE_EXT) test_vk_sync$(EXE_EXT) test_vk_command_pool$(EXE_EXT) test_vk_texture_format$(EXE_EXT) test_vk_descriptor_set$(EXE_EXT) test_vk_shader$(EXE_EXT) test_vk_pipeline_map$(EXE_EXT) test_vk_render_pass$(EXE_EXT) test_vk_framebuffer$(EXE_EXT) test_vk_pipeline_compile$(EXE_EXT) test_vk_resource_bindings$(EXE_EXT) test_vk_command_state$(EXE_EXT) test_vk_command_ops$(EXE_EXT) test_vk_submit_batch$(EXE_EXT) test_vk_buffer_create$(EXE_EXT) test_vk_image_create$(EXE_EXT) test_vk_image_upload$(EXE_EXT) test_vk_buffer_pool$(EXE_EXT) test_vk_buffer$(EXE_EXT) test_vk_image$(EXE_EXT) test_vk_sampler$(EXE_EXT) test_vk_fence$(EXE_EXT) test_vk_semaphore$(EXE_EXT) test_vk_queue_submit$(EXE_EXT) test_vk_frame_sync$(EXE_EXT) test_vk_memory_release$(EXE_EXT) test_vk_context$(EXE_EXT) test_vk_device_caps$(EXE_EXT) test_vk_program_cache$(EXE_EXT) test_vk_render_target$(EXE_EXT) test_vk_command_buffer$(EXE_EXT) test_vk_frame_context$(EXE_EXT) test_vk_submission$(EXE_EXT) test_vk_device$(EXE_EXT) test_rdp_upscaler_pass$(EXE_EXT) test_rdp_video_interface$(EXE_EXT) test_rdram_coherency$(EXE_EXT) test_vk_pipeline_cache$(EXE_EXT) test_frame_garbage$(EXE_EXT) test_release_queue$(EXE_EXT) test_gb_cart_banks$(EXE_EXT) test_dynarec_cache_pages$(EXE_EXT) \
	test_combiner_journal$(EXE_EXT) test_gliden64_txfilters$(EXE_EXT) test_gliden64_xbrz$(EXE_EXT) test_gliden64_txresample$(EXE_EXT) test_gliden64_txquantize$(EXE_EXT) test_gliden64_tximage$(EXE_EXT) test_gliden64_txutil$(EXE_EXT) test_gliden64_txcache$(EXE_EXT) test_gliden64_txcache_store$(EXE_EXT) test_gliden64_txhirescache$(EXE_EXT) test_gliden64_combiner_options$(EXE_EXT) test_gliden64_combiner_table$(EXE_EXT) test_gliden64_texture_params$(EXE_EXT) test_gliden64_fb_formats$(EXE_EXT) test_gliden64_texture_cache$(EXE_EXT) test_gliden64_texrect_gpu$(EXE_EXT) test_gliden64_depth_buffer$(EXE_EXT) test_gliden64_s2dex_fb$(EXE_EXT) test_gliden64_gl_utils$(EXE_EXT) test_gliden64_gl_info$(EXE_EXT) test_gliden64_color_reader$(EXE_EXT) test_gliden64_window_gpu$(EXE_EXT) test_rdp_coverage$(EXE_EXT) test_rdp_blender$(EXE_EXT) test_rsp_viewport$(EXE_EXT) test_rice_convert$(EXE_EXT) test_rice_texture_cache$(EXE_EXT) test_rice_framebuffer$(EXE_EXT) test_rice_fb$(EXE_EXT) test_rice_render$(EXE_EXT) test_rice_config$(EXE_EXT) test_rice_renderbase$(EXE_EXT) test_rice_vectormath$(EXE_EXT) test_rice_blender$(EXE_EXT) test_rice_gdp$(EXE_EXT) test_rice_gsp$(EXE_EXT) test_rice_decodedmux$(EXE_EXT) test_rice_combiner_text$(EXE_EXT) test_gliden64_combiner_scales$(EXE_EXT) test_gliden64_write_rdram$(EXE_EXT) test_gliden64_fill_rdram$(EXE_EXT) test_gliden64_tri_clip$(EXE_EXT) test_gliden64_depth_raster$(EXE_EXT) test_gliden64_texture_sampler$(EXE_EXT) test_rdp_triangle$(EXE_EXT) test_rdp_images$(EXE_EXT) test_gliden64_rdram_to_color$(EXE_EXT) test_gliden64_window_scale$(EXE_EXT) test_gliden64_texture_formats$(EXE_EXT) test_glide64_loadblock$(EXE_EXT) test_rdp_list$(EXE_EXT) test_gliden64_matrix_element$(EXE_EXT) test_gliden64_deferred_readback$(EXE_EXT) test_gliden64_ring_segments$(EXE_EXT) test_gliden64_gl_drawer$(EXE_EXT) test_gliden64_buffer_objects$(EXE_EXT) test_gliden64_texture_objects$(EXE_EXT) test_gliden64_gl_cache$(EXE_EXT) test_gliden64_gl_context$(EXE_EXT) test_gliden64_rdram_to_cb$(EXE_EXT) test_gliden64_depth_to_rdram$(EXE_EXT) test_gliden64_color_to_rdram$(EXE_EXT) test_gliden64_drawer$(EXE_EXT) test_gliden64_upscaler_cut$(EXE_EXT) test_gliden64_fb_textures$(EXE_EXT) test_gliden64_framebuffer$(EXE_EXT) test_gliden64_vk_context$(EXE_EXT) test_gliden64_glsl_utils$(EXE_EXT) test_gliden64_glsl_program$(EXE_EXT) test_gliden64_glsl_storage$(EXE_EXT) test_gliden64_std_hash$(EXE_EXT) test_gliden64_glsl_builder$(EXE_EXT) test_gliden64_glsl_special$(EXE_EXT) test_glide64_fb_readback$(EXE_EXT) test_granite_pool$(EXE_EXT) test_vk_memory_allocator$(EXE_EXT) \
	test_vi_image_pool$(EXE_EXT)

ifeq ($(HAVE_PARALLEL_RSP), 1)
PRSP_TEST_OBJS := $(filter $(RSPDIR_PARALLEL)/%,$(OBJECTS))
test_prsp_dmem_wrap$(EXE_EXT): tools/test_prsp_dmem_wrap.c $(PRSP_TEST_OBJS)
	$(CC) $(CHECK_CFLAGS) $(CHECK_SANITIZE) -I$(CORE_DIR)/src -c $< -o tools/test_prsp_dmem_wrap.o
	$(CXX) tools/test_prsp_dmem_wrap.o $(PRSP_TEST_OBJS) -o $@ $(CHECK_SANITIZE) -lpthread -lm
CORE_CHECKS += test_prsp_dmem_wrap$(EXE_EXT)
CORE_CHECKS += test_glitch64_vk_cache$(EXE_EXT)
CORE_CHECKS += test_gliden64_vk_cache$(EXE_EXT)
endif

CORE_CHECKS += test_frame_reentry$(EXE_EXT)
CORE_CHECKS += test_calendar_time$(EXE_EXT)
CORE_CHECKS += test_patch_manager$(EXE_EXT)
CORE_CHECKS += test_sp_dma_row$(EXE_EXT)
CORE_CHECKS += test_kigold_guest$(EXE_EXT)
CORE_CHECKS += test_gb_cart_clock$(EXE_EXT)
CORE_CHECKS += test_gb_save_batch$(EXE_EXT)
CORE_CHECKS += test_cheats$(EXE_EXT)
CORE_CHECKS += test_gln64_scale$(EXE_EXT)
CORE_CHECKS += test_rsp_othermode$(EXE_EXT) test_rsp_s2dex$(EXE_EXT) test_rdp_texrect$(EXE_EXT)
CORE_CHECKS += test_gliden64_states$(EXE_EXT) test_gliden64_folded$(EXE_EXT) test_gliden64_config$(EXE_EXT) test_gliden64_texrect_bounds$(EXE_EXT)

# A test's rule names its sources and few of the headers: one built before the
# newest of them is built again, not run as it was.
ifneq ($(filter check-core test_%,$(MAKECMDGOALS)),)
$(shell n=`find . -name '*.h' -type f | { n=Makefile.common; while read h; do [ "$$h" -nt "$$n" ] && n=$$h; done; echo "$$n"; }`; \
	find . -maxdepth 1 -name 'test_*' -type f ! -newer "$$n" -exec rm -f {} +)
endif

check-core: $(CORE_CHECKS)
	@set -e; for t in $(CORE_CHECKS); do echo "== $$t"; ./$$t; done

.PHONY: clean clean-tools tools check-angrylion check-core check-dynarec-block check-savestate-latch check-savestate-code check-stray-game check-cpu-fallback check-subsystem-save check-cxd4-vector
-include $(OBJECTS:.o=.d)

# A header named by an existing .d file but since deleted is not an error:
# the objects that included it just rebuild.
%.h %.hpp:
	@:

# Nor is a source it names that was since removed or renamed (a .cpp
# that became a .c): the object is rebuilt from the source there is. The
# built-in rules that make a program from a source are dropped, so that
# no missing file is ever "made" from such a source.
%: %.c
%: %.cpp
%: %.o
%.c %.cpp:
	@:
endif

print-%:
	@echo '$*=$($*)'
