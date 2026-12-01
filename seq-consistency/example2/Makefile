CXX      = g++
LIB_DIR  = ../..
CXXFLAGS = -std=c++17 -Wall -O0 -I$(LIB_DIR) $(shell pkg-config --cflags protobuf grpc++)
LDFLAGS  = $(shell pkg-config --libs protobuf grpc++) -lpthread

PROTO_GEN = $(LIB_DIR)/psu_dsm.pb.cc $(LIB_DIR)/psu_dsm.grpc.pb.cc
DSM_OBJS  = $(LIB_DIR)/psu_dsm.pb.o  $(LIB_DIR)/psu_dsm.grpc.pb.o $(LIB_DIR)/psu_dsm.o

all: dsm_directory p1 p2 p3

$(LIB_DIR)/psu_dsm.pb.cc $(LIB_DIR)/psu_dsm.grpc.pb.cc: $(LIB_DIR)/psu_dsm.proto
	protoc -I$(LIB_DIR) --cpp_out=$(LIB_DIR) --grpc_out=$(LIB_DIR) \
		--plugin=protoc-gen-grpc=$(shell which grpc_cpp_plugin) $<

%.o: %.cc $(PROTO_GEN)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(LIB_DIR)/%.o: $(LIB_DIR)/%.cc $(PROTO_GEN)
	$(CXX) $(CXXFLAGS) -c $< -o $@

dsm_directory: $(LIB_DIR)/dsm_directory.o $(LIB_DIR)/psu_dsm.pb.o $(LIB_DIR)/psu_dsm.grpc.pb.o
	$(CXX) $^ -o $@ $(LDFLAGS)

p1: $(DSM_OBJS) p1.o
	$(CXX) $^ -o $@ $(LDFLAGS)

p2: $(DSM_OBJS) p2.o
	$(CXX) $^ -o $@ $(LDFLAGS)

p3: $(DSM_OBJS) p3.o
	$(CXX) $^ -o $@ $(LDFLAGS)

clean:
	rm -f *.o dsm_directory p1 p2 p3
