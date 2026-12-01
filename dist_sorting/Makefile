CXX      = g++
LIB_DIR  = ..
CXXFLAGS = -std=c++17 -Wall -O0 -I$(LIB_DIR) $(shell pkg-config --cflags protobuf grpc++)
LDFLAGS  = $(shell pkg-config --libs protobuf grpc++) -lpthread

PROTO_GEN = $(LIB_DIR)/psu_lock.pb.cc $(LIB_DIR)/psu_lock.grpc.pb.cc \
            $(LIB_DIR)/psu_dsm.pb.cc  $(LIB_DIR)/psu_dsm.grpc.pb.cc

LOCK_OBJS = $(LIB_DIR)/psu_lock.pb.o $(LIB_DIR)/psu_lock.grpc.pb.o $(LIB_DIR)/psu_lock.o
DSM_OBJS  = $(LIB_DIR)/psu_dsm.pb.o  $(LIB_DIR)/psu_dsm.grpc.pb.o  $(LIB_DIR)/psu_dsm.o
MR_OBJS   = $(LIB_DIR)/psu_mr.o

all: dsm_directory app1

$(LIB_DIR)/psu_lock.pb.cc $(LIB_DIR)/psu_lock.grpc.pb.cc: $(LIB_DIR)/psu_lock.proto
	protoc -I$(LIB_DIR) --cpp_out=$(LIB_DIR) --grpc_out=$(LIB_DIR) \
		--plugin=protoc-gen-grpc=$(shell which grpc_cpp_plugin) $<

$(LIB_DIR)/psu_dsm.pb.cc $(LIB_DIR)/psu_dsm.grpc.pb.cc: $(LIB_DIR)/psu_dsm.proto
	protoc -I$(LIB_DIR) --cpp_out=$(LIB_DIR) --grpc_out=$(LIB_DIR) \
		--plugin=protoc-gen-grpc=$(shell which grpc_cpp_plugin) $<

%.o: %.cc $(PROTO_GEN)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB_DIR)/%.o: $(LIB_DIR)/%.cc $(PROTO_GEN)
	$(CXX) $(CXXFLAGS) -c $< -o $@

dsm_directory: $(LIB_DIR)/dsm_directory.o $(LIB_DIR)/psu_dsm.pb.o $(LIB_DIR)/psu_dsm.grpc.pb.o
	$(CXX) $^ -o $@ $(LDFLAGS)

app1: app1.o $(LOCK_OBJS) $(DSM_OBJS)
	$(CXX) $^ -o $@ $(LDFLAGS)

clean:
	rm -f *.o dsm_directory app1 wordcount_mr $(LIB_DIR)/*.o $(LIB_DIR)/*.pb.cc $(LIB_DIR)/*.pb.h
