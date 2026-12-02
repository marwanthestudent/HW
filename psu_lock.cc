// networking
#include "psu_lock.h"
#include "psu_lock.grpc.pb.h"
#include <arpa/inet.h>
#include <grpcpp/grpcpp.h>
#include <ifaddrs.h>
#include <unistd.h>

// other files
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using grpc::ClientContext;
using grpc::Server;
using grpc::ServerBuilder;
using grpc::ServerContext;
using grpc::Status;
using psu_lock::LeaveReply;
using psu_lock::LeaveRequest;
using psu_lock::LockReply;
using psu_lock::LockRequest;
using psu_lock::LockService;

namespace {

struct NodeEndpoint {
    int id;
    std::string host;
    std::string port;
    std::string target; //"host:port"
};

struct LockState {
    std::mutex mtx;
    std::condition_variable cv;
    int myseqno = 0;
    int highestseqno = 0;
    bool requesting_cs = false;
    bool in_cs = false;
};

struct PeerClient {
    int id;
    std::string target;
    std::unique_ptr<LockService::Stub> stub;
};

// map lockno to its state in addition to storing inactive nodes
// that might've exited
int g_my_id = -1;
std::vector<NodeEndpoint> g_nodes;
std::vector<PeerClient> g_peers;

std::mutex g_locks_mtx;
std::unordered_map<unsigned int, std::unique_ptr<LockState>> g_locks;

std::mutex g_inactive_mtx;
std::unordered_set<int> g_inactive_peers;

std::atomic<bool> g_shutting_down{false};
std::atomic<bool> g_shutdown_done{false};

std::unique_ptr<Server> g_server;
std::thread g_server_thread;
std::once_flag g_init_flag;

LockState *get_or_create_lock(unsigned int lockno) {
    std::lock_guard<std::mutex> lk(g_locks_mtx);
    auto it = g_locks.find(lockno);
    if (it == g_locks.end()) {
        auto state = std::make_unique<LockState>();
        LockState *ptr = state.get();
        g_locks.emplace(lockno, std::move(state));
        return ptr;
    }
    return it->second.get();
}

bool is_peer_inactive(int peer_id) {
    std::lock_guard<std::mutex> lk(g_inactive_mtx);
    return g_inactive_peers.count(peer_id) > 0;
}

class LockServiceImpl final : public LockService::Service {
  public:
    Status RecvRequest(ServerContext *, const LockRequest *req,
                       LockReply *reply) override {
        unsigned int lockno = req->lockno();
        // to match the slides like requested
        int k = req->seqno();
        int j = req->node_id();

        LockState *state = get_or_create_lock(lockno);
        std::unique_lock<std::mutex> lk(state->mtx);

        state->highestseqno = std::max(state->highestseqno, k);

        // Ricart-Agrawala deferral condition:
        // defer while in CS, or while requesting CS with higher priority
        state->cv.wait(lk, [&]() {
            if (g_shutting_down.load())
                return true;
            if (state->in_cs)
                return false;
            if (!state->requesting_cs)
                return true;
            bool defer =
                (k > state->myseqno) || (k == state->myseqno && j > g_my_id);
            return !defer;
        });

        reply->set_granted(true);
        return Status::OK;
    }

    Status NodeLeave(ServerContext *, const LeaveRequest *req,
                     LeaveReply *reply) override {
        {
            std::lock_guard<std::mutex> lk(g_inactive_mtx);
            g_inactive_peers.insert(req->node_id());
        }
        reply->set_ack(true);
        return Status::OK;
    }
};

LockServiceImpl g_service;

// HELPER FUNCTIONS
// these functions help parse the node_list.txt and get its node info.
std::string trim(const std::string &s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos)
        return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

void load_nodes_config() {

	const char* env_file = std::getenv("PSU_NODES_FILE");
	std::ifstream in;
	std::string filename;

	if (env_file) {
	    filename = env_file;
	    in.open(filename);
	} else {
	    for (const char* path : {"node_list.txt", "../node_list.txt", "../../node_list.txt"}) {
		in.open(path);
		if (in.is_open()) {
		    filename = path;
		    break;
		}
	    }
	}

	if (!in.is_open()) {
	    std::cerr << "Cannot open node_list.txt\n";
	    std::exit(EXIT_FAILURE); // use `return 1;` in dsm_directory.cc
	}

    std::string line;
    int id = 0;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;

        size_t colon = line.rfind(':');
        if (colon == std::string::npos) {
            std::cerr << "[psu_lock] ERROR: Invalid entry in " << filename
                      << " (expected host:port): " << line << "\n";
            std::exit(EXIT_FAILURE);
        }

        NodeEndpoint ep;
        ep.id = id++;
        ep.host = line.substr(0, colon);
        ep.port = line.substr(colon + 1);
        ep.target = line;
        g_nodes.push_back(std::move(ep));
    }

    if (g_nodes.size() < 2) {
        std::cerr
            << "[psu_lock] ERROR: Need at least 1 worker and 1 directory in "
            << filename << "\n";
        std::exit(EXIT_FAILURE);
    }
    g_nodes.pop_back(); // Last line is the dedicated DSM Directory Server

    if (g_nodes.empty()) {
        std::cerr << "[psu_lock] ERROR: No nodes found in " << filename << "\n";
        std::exit(EXIT_FAILURE);
    }
}

std::unordered_set<std::string> get_local_addresses() {
    std::unordered_set<std::string> addrs;

    char hostbuf[256] = {0};
    if (gethostname(hostbuf, sizeof(hostbuf) - 1) == 0) {
        addrs.insert(hostbuf);
    }

    struct ifaddrs *ifaddr = nullptr;
    if (getifaddrs(&ifaddr) == 0) {
        for (struct ifaddrs *ifa = ifaddr; ifa != nullptr;
             ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET)
                continue;
            char ip[INET_ADDRSTRLEN] = {0};
            auto *sin = reinterpret_cast<struct sockaddr_in *>(ifa->ifa_addr);
            if (inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) {
                addrs.insert(ip);
            }
        }
        freeifaddrs(ifaddr);
    }
    return addrs;
}

int detect_my_node_id() {
    if (const char *env_id = std::getenv("PSU_NODE_ID")) {
        int id = std::atoi(env_id);
        if (id >= 0 && id < static_cast<int>(g_nodes.size())) {
            return id;
        }
        std::cerr << "[psu_lock] ERROR: PSU_NODE_ID=" << id
                  << " out of range (0.." << (g_nodes.size() - 1) << ")\n";
        std::exit(EXIT_FAILURE);
    }

    auto local_addrs = get_local_addresses();
    for (const auto &node : g_nodes) {
        if (local_addrs.count(node.host) > 0) {
            return node.id;
        }
    }

    std::cerr
        << "[psu_lock] ERROR: Could not match local IP/hostname to nodes.txt. "
        << "Set PSU_NODE_ID=<0..N-1> for local testing.\n";
    std::exit(EXIT_FAILURE);
}

// ensure when exiting program no one is waiting for us
void shutdown_rpc_runtime() {
    if (g_shutdown_done.exchange(true))
        return;
    g_shutting_down.store(true);

    // release any deferred RecvRequest handlers waiting on us
    {
        std::lock_guard<std::mutex> lk(g_locks_mtx);
        for (auto &kv : g_locks) {
            std::lock_guard<std::mutex> slk(kv.second->mtx);
            kv.second->in_cs = false;
            kv.second->requesting_cs = false;
            kv.second->cv.notify_all();
        }
    }

    // notify peers that this node is exiting so they stop waiting for it
    for (auto &peer : g_peers) {
        if (is_peer_inactive(peer.id))
            continue;
        ClientContext ctx;
        ctx.set_deadline(std::chrono::system_clock::now() +
                         std::chrono::milliseconds(200));
        LeaveRequest req;
        req.set_node_id(g_my_id);
        LeaveReply reply;
        (void)peer.stub->NodeLeave(&ctx, req, &reply);
    }

    if (g_server) {
        g_server->Shutdown(std::chrono::system_clock::now() +
                           std::chrono::milliseconds(200));
    }
    if (g_server_thread.joinable()) {
        g_server_thread.join();
    }
}

void start_rpc_runtime() {
    load_nodes_config();
    g_my_id = detect_my_node_id();

    std::string listen_addr = "0.0.0.0:" + g_nodes[g_my_id].port;
    ServerBuilder builder;
    // important to specify that no 2 proccesses can use the same port
    builder.AddChannelArgument(GRPC_ARG_ALLOW_REUSEPORT, 0);
    builder.AddListeningPort(listen_addr, grpc::InsecureServerCredentials());
    builder.RegisterService(&g_service);
    g_server = builder.BuildAndStart();

    if (!g_server) {
        std::cerr << "[psu_lock] ERROR: Failed to bind gRPC server on "
                  << listen_addr << "\n";
        std::exit(EXIT_FAILURE);
    }

    g_server_thread = std::thread([]() { g_server->Wait(); });
    std::atexit(shutdown_rpc_runtime);

    for (const auto &node : g_nodes) {
        if (node.id == g_my_id)
            continue;
        auto channel = grpc::CreateChannel(node.target,
                                           grpc::InsecureChannelCredentials());
        g_peers.push_back(PeerClient{
            node.id,
            node.target,
            LockService::NewStub(channel),
        });
    }
}

void ensure_runtime_started() {
    std::call_once(g_init_flag, start_rpc_runtime);
}

} // namespace

// public API for the locks
extern "C" {

void psu_init_lock(unsigned int lockno) {
    ensure_runtime_started();
    (void)get_or_create_lock(lockno);
}

void psu_mutex_lock(unsigned int lockno) {
    ensure_runtime_started();
    LockState *state = get_or_create_lock(lockno);

    int req_seq = 0;
    {
        std::lock_guard<std::mutex> lk(state->mtx);
        state->requesting_cs = true;
        state->myseqno = state->highestseqno + 1;
        req_seq = state->myseqno;
    }

    // make sure to send all requests at the same time
    // to every node
    std::vector<std::thread> workers;
    workers.reserve(g_peers.size());

    for (auto &peer : g_peers) {
        if (is_peer_inactive(peer.id))
            continue;

        workers.emplace_back([&peer, lockno, req_seq]() {
            LockRequest req;
            req.set_lockno(lockno);
            req.set_seqno(req_seq);
            req.set_node_id(g_my_id);

            while (!is_peer_inactive(peer.id)) {
                ClientContext ctx;
                LockReply reply;
                Status status = peer.stub->RecvRequest(&ctx, req, &reply);

                if (status.ok() && reply.granted()) {
                    return;
                }

                if (status.error_code() == grpc::StatusCode::UNAVAILABLE) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }

                std::cerr << "[psu_lock] RecvRequest to " << peer.target
                          << " failed (" << status.error_code()
                          << "): " << status.error_message() << "\n";
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        });
    }

    for (auto &t : workers) {
        t.join();
    }

    {
        std::lock_guard<std::mutex> lk(state->mtx);
        state->in_cs = true;
    }
}

void psu_mutex_unlock(unsigned int lockno) {
    ensure_runtime_started();
    LockState *state = get_or_create_lock(lockno);

    {
        std::lock_guard<std::mutex> lk(state->mtx);
        state->in_cs = false;
        state->requesting_cs = false;
    }

    state->cv.notify_all();
}

} // for the extern C
