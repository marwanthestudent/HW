GCC_DIR  = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc
PKG_CONFIG_PATH := $(GRPC_DIR)/lib/pkgconfig:$(GRPC_DIR)/lib64/pkgconfig

CXX      = $(GCC_DIR)/bin/g++
PROTOC   = $(GRPC_DIR)/bin/protoc
PLUGIN   = $(GRPC_DIR)/bin/grpc_cpp_plugin

CPPFLAGS = -I. -I$(GRPC_DIR)/include
CXXFLAGS = -std=c++17 -Wall -O0

GRPC_LIBS = -lgrpc++ -lgrpc -lgpr -laddress_sorting -lre2 -lcares \
            $(wildcard $(GRPC_DIR)/lib/libupb_*.a) \
            $(filter-out -pthread,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config --libs --static protobuf)) \
            -lssl -lcrypto -lz

LDFLAGS = -L$(GRPC_DIR)/lib -L$(GRPC_DIR)/lib64 \
          -L$(GCC_DIR)/lib64 -Wl,-rpath,$(GCC_DIR)/lib64 \
          -Wl,-rpath,$(GRPC_DIR)/lib:$(GRPC_DIR)/lib64
LDLIBS  = -Wl,--start-group -lgrpc++_reflection $(GRPC_LIBS) -Wl,--end-group -pthread -ldl

PROTO_GEN = psu_dsm.pb.cc psu_dsm.grpc.pb.cc
CORE_OBJS = psu_dsm.pb.o psu_dsm.grpc.pb.o psu_dsm.o dsm_directory.o dsm_pad.o

SUBDIRS = seq-consistency/example1 \
          seq-consistency/example2 \
          dist_sorting \
          k_means \
          word_count

.PHONY: all core subdirs example1 example2 clean distclean

all: core subdirs

core: $(CORE_OBJS) dsm_directory

psu_dsm.pb.cc psu_dsm.grpc.pb.cc: psu_dsm.proto
	$(PROTOC) -I. --cpp_out=. --grpc_out=. \
		--plugin=protoc-gen-grpc=$(PLUGIN) $<

%.o: %.cc $(PROTO_GEN)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

dsm_pad.o: dsm_pad.c
	$(CXX) -c $< -o $@

dsm_directory: dsm_directory.o psu_dsm.pb.o psu_dsm.grpc.pb.o
	$(CXX) $^ $(LDFLAGS) $(LDLIBS) -o $@

subdirs: core
	@for dir in $(SUBDIRS); do \
		if [ -f $$dir/Makefile ]; then \
			echo "=== Building $$dir ==="; \
			$(MAKE) -C $$dir; \
		fi; \
	done

example1: core
	$(MAKE) -C seq-consistency/example1

example2: core
	$(MAKE) -C seq-consistency/example2

clean:
	rm -f $(CORE_OBJS) dsm_directory
	@for dir in $(SUBDIRS); do \
		if [ -f $$dir/Makefile ]; then \
			$(MAKE) -C $$dir clean; \
		fi; \
	done

distclean: clean
	rm -f psu_dsm.pb.cc psu_dsm.pb.h psu_dsm.grpc.pb.cc psu_dsm.grpc.pb.h

