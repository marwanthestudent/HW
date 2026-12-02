#include "psu_dsm.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using grpc::ClientContext;
using grpc::Server;
using grpc::ServerBuilder;
using grpc::ServerContext;
using grpc::Status;
using psu_dsm::CoherenceReply;
using psu_dsm::CoherenceRequest;
using psu_dsm::DirectoryService;
using psu_dsm::ExitReply;
using psu_dsm::ExitRequest;
using psu_dsm::FaultReply;
using psu_dsm::FaultRequest;
using psu_dsm::RegisterReply;
using psu_dsm::RegisterRequest;
using psu_dsm::WorkerDsmService;

constexpr size_t PAGE_SIZE = 4096;

enum PageDirState { UNOWNED, SHARED, EXCLUSIVE };

struct DirPage {
    PageDirState state = UNOWNED;
    int owner = -1;
    std::set<int> sharers;
    std::string data = std::string(PAGE_SIZE, '\0');
    int version = 0;
    std::unordered_map<int, int>
        node_version; // last version granted to each node
};

struct WorkerClient {
    int id;
    std::string target;
    std::unique_ptr<WorkerDsmService::Stub> stub;
};

static std::mutex g_dir_mtx;
static std::unordered_map<std::string, size_t> g_regions;
static std::unordered_map<std::string, DirPage> g_pages;
static std::unordered_map<int, WorkerClient> g_workers;

static std::string make_page_key(const std::string &region, uint32_t page_idx) {
    return region + ":" + std::to_string(page_idx);
}

static std::string send_downgrade(int node_id, const std::string &region,
                                  uint32_t page_idx, int expected_ver) {
    auto &w = g_workers.at(node_id);
    CoherenceRequest req;
    req.set_region_name(region);
    req.set_page_idx(page_idx);
    req.set_expected_version(expected_ver);

    while (true) {
        ClientContext ctx;
        CoherenceReply reply;
        Status st = w.stub->Downgrade(&ctx, req, &reply);
        if (st.ok())
            return reply.data();
        if (st.error_code() == grpc::StatusCode::UNAVAILABLE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        std::cerr << "[dir] Downgrade to node " << node_id
                  << " failed: " << st.error_message() << "\n";
        return "";
    }
}

static std::string send_invalidate(int node_id, const std::string &region,
                                   uint32_t page_idx, int expected_ver) {
    auto &w = g_workers.at(node_id);
    CoherenceRequest req;
    req.set_region_name(region);
    req.set_page_idx(page_idx);
    req.set_expected_version(expected_ver);

    while (true) {
        ClientContext ctx;
        CoherenceReply reply;
        Status st = w.stub->Invalidate(&ctx, req, &reply);
        if (st.ok())
            return reply.data();
        if (st.error_code() == grpc::StatusCode::UNAVAILABLE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        std::cerr << "[dir] Invalidate to node " << node_id
                  << " failed: " << st.error_message() << "\n";
        return "";
    }
}

class DirectoryServiceImpl final : public DirectoryService::Service {
  public:
    Status RegisterRegion(ServerContext * /*ctx*/, const RegisterRequest *req,
                          RegisterReply *reply) override {
        std::lock_guard<std::mutex> lk(g_dir_mtx);
        const std::string &name = req->region_name();

        if (g_regions.find(name) == g_regions.end()) {
            size_t aligned_size =
                ((req->size() + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE;
            g_regions[name] = aligned_size;

            // If initial data was supplied (e.g. from node 0), copy it into
            // initial pages.
            const std::string &init = req->initial_data();
            size_t num_pages = aligned_size / PAGE_SIZE;
            for (size_t i = 0; i < num_pages; ++i) {
                DirPage &p = g_pages[make_page_key(name, i)];
                if (i * PAGE_SIZE < init.size()) {
                    size_t copy_len =
                        std::min(PAGE_SIZE, init.size() - i * PAGE_SIZE);
                    p.data.replace(0, copy_len, init.data() + i * PAGE_SIZE,
                                   copy_len);
                }
            }
        }

        reply->set_size(g_regions[name]);
        return Status::OK;
    }

    Status ReadFault(ServerContext * /*ctx*/, const FaultRequest *req,
                     FaultReply *reply) override {
        std::lock_guard<std::mutex> lk(g_dir_mtx);
        DirPage &page =
            g_pages[make_page_key(req->region_name(), req->page_idx())];
        int requester = req->node_id();

        if (page.state == EXCLUSIVE && page.owner != requester) {
            int owner = page.owner;
            std::string latest =
                send_downgrade(owner, req->region_name(), req->page_idx(),
                               page.node_version[owner]);
            if (latest.size() == PAGE_SIZE) {
                page.data = latest;
            }
            page.state = SHARED;
            page.sharers.clear();
            page.sharers.insert(owner);
            page.owner = -1;
        }

        if (page.state == UNOWNED) {
            page.state = SHARED;
        }
        if (page.state == SHARED) {
            page.sharers.insert(requester);
        }

        page.version++;
        page.node_version[requester] = page.version;
        reply->set_data(page.data);
        reply->set_version(page.version);
        return Status::OK;
    }

    Status WriteFault(ServerContext *, const FaultRequest *req,
                      FaultReply *reply) override {
        std::lock_guard<std::mutex> lk(g_dir_mtx);
        DirPage &page =
            g_pages[make_page_key(req->region_name(), req->page_idx())];
        int requester = req->node_id();

        if (page.state == EXCLUSIVE && page.owner != requester) {
            int owner = page.owner;
            std::string latest =
                send_invalidate(owner, req->region_name(), req->page_idx(),
                                page.node_version[owner]);
            if (latest.size() == PAGE_SIZE) {
                page.data = latest;
            }
        } else if (page.state == SHARED) {
            for (int sharer : page.sharers) {
                if (sharer == requester)
                    continue;
                send_invalidate(sharer, req->region_name(), req->page_idx(),
                                page.node_version[sharer]);
            }
            page.sharers.clear();
        }

        page.state = EXCLUSIVE;
        page.owner = requester;
        page.version++;
        page.node_version[requester] = page.version;
        reply->set_data(page.data);
        reply->set_version(page.version);
        return Status::OK;
    }
    Status WorkerExit(ServerContext * /*ctx*/, const ExitRequest *req,
                      ExitReply *reply) override {
        std::lock_guard<std::mutex> lk(g_dir_mtx);
        int node_id = req->node_id();

        // Save any dirty EXCLUSIVE pages the exiting worker still owned
        for (const auto &dp : req->pages()) {
            auto it =
                g_pages.find(make_page_key(dp.region_name(), dp.page_idx()));
            if (it == g_pages.end())
                continue;
            DirPage &page = it->second;
            if (page.state == EXCLUSIVE && page.owner == node_id) {
                if (dp.data().size() == PAGE_SIZE) {
                    page.data = dp.data();
                }
                page.state = UNOWNED;
                page.owner = -1;
            }
        }

        // remove the exiting worker from all remaining sharer/owner records
        for (auto &kv : g_pages) {
            DirPage &page = kv.second;
            page.sharers.erase(node_id);
            if (page.state == SHARED && page.sharers.empty()) {
                page.state = UNOWNED;
            }
            if (page.owner == node_id) {
                page.state = UNOWNED;
                page.owner = -1;
            }
        }

        reply->set_ack(true);
        return Status::OK;
    }
};

static std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

int main() {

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


    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (!line.empty() && line[0] != '#')
            lines.push_back(line);
    }

    if (lines.size() < 2) {
        std::cerr << "[dir] Need at least 1 worker and 1 directory line in "
                  << filename << "\n";
        return 1;
    }

    // Last line is the Directory Server; all prior lines are worker nodes.
    std::string dir_line = lines.back();
    std::string dir_port = dir_line.substr(dir_line.rfind(':') + 1);

    for (size_t i = 0; i + 1 < lines.size(); ++i) {
        size_t colon = lines[i].rfind(':');
        std::string host = lines[i].substr(0, colon);
        int worker_dsm_port = std::stoi(lines[i].substr(colon + 1)) + 1000;
        std::string target = host + ":" + std::to_string(worker_dsm_port);

        auto ch =
            grpc::CreateChannel(target, grpc::InsecureChannelCredentials());
        g_workers[i] = WorkerClient{static_cast<int>(i), target,
                                    WorkerDsmService::NewStub(ch)};
    }

    DirectoryServiceImpl service;
    ServerBuilder builder;
    builder.SetMaxReceiveMessageSize(64 * 1024 * 1024);
    builder.AddChannelArgument(GRPC_ARG_ALLOW_REUSEPORT, 0);
    builder.AddListeningPort("0.0.0.0:" + dir_port,
                             grpc::InsecureServerCredentials());
    builder.RegisterService(&service);

    std::unique_ptr<Server> server(builder.BuildAndStart());
    if (!server) {
        std::cerr << "[dir] Failed to start on port " << dir_port << "\n";
        return 1;
    }

    std::cout << "[dir] Directory Server listening on 0.0.0.0:" << dir_port
              << " (" << g_workers.size() << " workers)\n";
    server->Wait();
    return 0;
}
