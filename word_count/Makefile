GCC_DIR  = /home/software/gcc/gcc-11.3.0
GRPC_DIR = /home/other/CSE511-26/grpc
PKG_CONFIG_PATH := $(GRPC_DIR)/lib/pkgconfig:$(GRPC_DIR)/lib64/pkgconfig

LIB_DIR  = ..
CXX      = $(GCC_DIR)/bin/g++
PROTOC   = $(GRPC_DIR)/bin/protoc
PLUGIN   = $(GRPC_DIR)/bin/grpc_cpp_plugin

CPPFLAGS = -I$(LIB_DIR) -I$(GRPC_DIR)/include
CXXFLAGS = -std=c++17 -Wall -O0

GRPC_LIBS = -lgrpc++ -lgrpc -lgpr -laddress_sorting -lre2 -lcares \
            $(wildcard $(GRPC_DIR)/lib/libupb_*.a) \
            $(filter-out -pthread,$(shell PKG_CONFIG_PATH=$(PKG_CONFIG_PATH) pkg-config --libs --static protobuf)) \
            -lssl -lcrypto -lz

LDFLAGS = -L$(GRPC_DIR)/lib -L$(GRPC_DIR)/lib64 \
          -L$(GCC_DIR)/lib64 -Wl,-rpath,$(GCC_DIR)/lib64 \
          -Wl,-rpath,$(GRPC_DIR)/lib:$(GRPC_DIR)/lib64
LDLIBS  = -Wl,--start-group -lgrpc++_reflection $(GRPC_LIBS) -Wl,--end-group -pthread -ldl

PROTO_GEN = $(LIB_DIR)/psu_lock.pb.cc $(LIB_DIR)/psu_lock.grpc.pb.cc \
            $(LIB_DIR)/psu_dsm.pb.cc  $(LIB_DIR)/psu_dsm.grpc.pb.cc

LOCK_OBJS = $(LIB_DIR)/psu_lock.pb.o $(LIB_DIR)/psu_lock.grpc.pb.o $(LIB_DIR)/psu_lock.o
DSM_OBJS  = $(LIB_DIR)/psu_dsm.pb.o  $(LIB_DIR)/psu_dsm.grpc.pb.o  $(LIB_DIR)/psu_dsm.o

all: dsm_directory wordcount_mr

$(LIB_DIR)/psu_lock.pb.cc $(LIB_DIR)/psu_lock.grpc.pb.cc: $(LIB_DIR)/psu_lock.proto
	$(PROTOC) -I$(LIB_DIR) --cpp_out=$(LIB_DIR) --grpc_out=$(LIB_DIR) \
		--plugin=protoc-gen-grpc=$(PLUGIN) $<

$(LIB_DIR)/psu_dsm.pb.cc $(LIB_DIR)/psu_dsm.grpc.pb.cc: $(LIB_DIR)/psu_dsm.proto
	$(PROTOC) -I$(LIB_DIR) --cpp_out=$(LIB_DIR) --grpc_out=$(LIB_DIR) \
		--plugin=protoc-gen-grpc=$(PLUGIN) $<

%.o: %.cc $(PROTO_GEN)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(LIB_DIR)/%.o: $(LIB_DIR)/%.cc $(PROTO_GEN)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

dsm_directory: $(LIB_DIR)/dsm_directory.o $(LIB_DIR)/psu_dsm.pb.o $(LIB_DIR)/psu_dsm.grpc.pb.o
	$(CXX) $^ $(LDFLAGS) $(LDLIBS) -o $@

wordcount_mr: $(LOCK_OBJS) $(DSM_OBJS) $(LIB_DIR)/psu_mr.o wordcount_mr.o
	$(CXX) $^ $(LDFLAGS) $(LDLIBS) -o $@

clean:
	rm -f *.o dsm_directory wordcount_mr my_out*.txt

