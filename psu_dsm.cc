#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif // !_GNU_SOURCE

#include "psu_dsm.grpc.pb.h"
#include "psu_dsm_system.h"

#include <arpa/inet.h>
#include <grpcpp/grpcpp.h>
#include <ifaddrs.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

enum LocalPageState { INVALID, READ_ONLY, READ_WRITE };

struct LocalPage {
    std::mutex mtx;
    std::condition_variable cv;
    void *addr = nullptr;
    LocalPageState state = INVALID;
    int version = 0;
};

struct LocalRegion {
    std::string name;
    uintptr_t base = 0;
    size_t size = 0;
    std::vector<std::unique_ptr<LocalPage>> pages;
};

static int g_my_id = -1;
static std::string g_my_dsm_port;
static std::string g_dir_target;

static std::unique_ptr<DirectoryService::Stub> g_dir_stub;
static std::unique_ptr<Server> g_worker_server;
static std::thread g_worker_thread;
static std::once_flag g_dsm_init_flag;

static std::mutex g_regions_mtx;
static std::vector<std::unique_ptr<LocalRegion>> g_regions;
static int g_dataseg_counter = 0;

static LocalPage *find_page_by_name(const std::string &name,
                                    uint32_t page_idx) {
    std::lock_guard<std::mutex> lk(g_regions_mtx);
    for (auto &r : g_regions) {
        if (r->name == name && page_idx < r->pages.size()) {
            return r->pages[page_idx].get();
        }
    }
    return nullptr;
}

static bool find_page_by_addr(uintptr_t fault_addr, std::string &out_name,
                              uint32_t &out_idx, LocalPage *&out_page) {
    std::lock_guard<std::mutex> lk(g_regions_mtx);
    for (auto &r : g_regions) {
        if (fault_addr >= r->base && fault_addr < r->base + r->size) {
            out_name = r->name;
            out_idx = static_cast<uint32_t>((fault_addr - r->base) / PAGE_SIZE);
            out_page = r->pages[out_idx].get();
            return true;
        }
    }
    return false;
}

// handles downgrade and invalidate RPCs from the Directory Server
class WorkerDsmServiceImpl final : public WorkerDsmService::Service {
  public:
    Status Downgrade(ServerContext * /*ctx*/, const CoherenceRequest *req,
                     CoherenceReply *reply) override {
        LocalPage *page =
            find_page_by_name(req->region_name(), req->page_idx());
        if (!page)
            return Status::OK;

        std::unique_lock<std::mutex> lk(page->mtx);
        // Wait if our faulting thread is still installing this version.
        page->cv.wait(
            lk, [&]() { return page->version >= req->expected_version(); });

        if (page->state == READ_WRITE) {
            mprotect(page->addr, PAGE_SIZE, PROT_READ);
            reply->set_data(static_cast<const char *>(page->addr), PAGE_SIZE);
            page->state = READ_ONLY;
        }
        return Status::OK;
    }

    Status Invalidate(ServerContext * /*ctx*/, const CoherenceRequest *req,
                      CoherenceReply *reply) override {
        LocalPage *page =
            find_page_by_name(req->region_name(), req->page_idx());
        if (!page)
            return Status::OK;

        std::unique_lock<std::mutex> lk(page->mtx);
        page->cv.wait(
            lk, [&]() { return page->version >= req->expected_version(); });

        if (page->state == READ_WRITE) {
            mprotect(page->addr, PAGE_SIZE, PROT_READ);
            reply->set_data(static_cast<const char *>(page->addr), PAGE_SIZE);
        }
        mprotect(page->addr, PAGE_SIZE, PROT_NONE);
        page->state = INVALID;
        return Status::OK;
    }
};

static WorkerDsmServiceImpl g_worker_service;
struct PendingFault {
    std::mutex mtx;
    std::condition_variable cv_req;
    std::condition_variable cv_done;
    bool has_work = false;
    bool done = false;
    std::string region_name;
    uint32_t page_idx = 0;
    bool is_write = false;
    FaultReply reply;
};

static PendingFault g_fault_worker_state;
static std::once_flag g_fault_worker_once;

static void fault_worker_loop() {
    while (true) {
        std::unique_lock<std::mutex> lk(g_fault_worker_state.mtx);
        g_fault_worker_state.cv_req.wait(
            lk, [] { return g_fault_worker_state.has_work; });

        FaultRequest req;
        req.set_region_name(g_fault_worker_state.region_name);
        req.set_page_idx(g_fault_worker_state.page_idx);
        req.set_node_id(g_my_id);
        bool is_write = g_fault_worker_state.is_write;
        lk.unlock();

        FaultReply reply;
        while (true) {
            ClientContext ctx;
            Status st = is_write ? g_dir_stub->WriteFault(&ctx, req, &reply)
                                 : g_dir_stub->ReadFault(&ctx, req, &reply);
            if (st.ok())
                break;
            if (st.error_code() == grpc::StatusCode::UNAVAILABLE) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            std::cerr << "[dsm] Fault RPC failed: " << st.error_message() << "\n";
            std::abort();
        }

        lk.lock();
        g_fault_worker_state.reply = std::move(reply);
        g_fault_worker_state.has_work = false;
        g_fault_worker_state.done = true;
        g_fault_worker_state.cv_done.notify_one();
    }
}

// SIGSEGV handler: intercepts reads/writes to protected DSM pages
static void dsm_sigsegv_handler(int, siginfo_t *info, void *uctx) {
    uintptr_t fault_addr = reinterpret_cast<uintptr_t>(info->si_addr);

    std::string region_name;
    uint32_t page_idx = 0;
    LocalPage *page = nullptr;

    if (!find_page_by_addr(fault_addr, region_name, page_idx, page)) {
        std::cerr << "[dsm] Real segmentation fault at " << info->si_addr
                  << "\n";
        std::abort();
    }

    // bit 1 (0x2) of REG_ERR is 1 for a write fault, 0 for a read fault.
    ucontext_t *uc = static_cast<ucontext_t *>(uctx);
    bool is_write = (uc->uc_mcontext.gregs[REG_ERR] & 0x2) != 0;

    std::call_once(g_fault_worker_once, []() {
        std::thread(fault_worker_loop).detach();
    });

    FaultReply reply;
    {
        std::unique_lock<std::mutex> lk(g_fault_worker_state.mtx);
        g_fault_worker_state.region_name = region_name;
        g_fault_worker_state.page_idx = page_idx;
        g_fault_worker_state.is_write = is_write;
        g_fault_worker_state.done = false;
        g_fault_worker_state.has_work = true;
        g_fault_worker_state.cv_req.notify_one();
        g_fault_worker_state.cv_done.wait(
            lk, [] { return g_fault_worker_state.done; });
        reply = std::move(g_fault_worker_state.reply);
    }

    {
        std::lock_guard<std::mutex> lk(page->mtx);
        mprotect(page->addr, PAGE_SIZE, PROT_READ | PROT_WRITE);
        if (reply.data().size() == PAGE_SIZE) {
            std::memcpy(page->addr, reply.data().data(), PAGE_SIZE);
        }
        if (is_write) {
            page->state = READ_WRITE;
        } else {
            mprotect(page->addr, PAGE_SIZE, PROT_READ);
            page->state = READ_ONLY;
        }
        page->version = reply.version();
    }
    page->cv.notify_all();
}

static std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::unordered_set<std::string> get_local_addrs() {
    std::unordered_set<std::string> addrs;
    char hostbuf[256] = {0};
    if (gethostname(hostbuf, sizeof(hostbuf) - 1) == 0)
        addrs.insert(hostbuf);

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

static void dsm_shutdown() {
    if (!g_dir_stub)
        return;

    // 1. Snapshot all local READ_WRITE pages (don't hold locks during the RPC)
    ExitRequest req;
    req.set_node_id(g_my_id);
    {
        std::lock_guard<std::mutex> rlk(g_regions_mtx);
        for (auto &r : g_regions) {
            for (size_t i = 0; i < r->pages.size(); ++i) {
                LocalPage *p = r->pages[i].get();
                std::lock_guard<std::mutex> plk(p->mtx);
                if (p->state == READ_WRITE) {
                    mprotect(p->addr, PAGE_SIZE, PROT_READ);
                    auto *dp = req.add_pages();
                    dp->set_region_name(r->name);
                    dp->set_page_idx(static_cast<uint32_t>(i));
                    dp->set_data(static_cast<const char *>(p->addr), PAGE_SIZE);
                }
            }
        }
    }

    // 2. Flush them to the Directory Server before stopping our server.
    ClientContext ctx;
    ExitReply reply;
    g_dir_stub->WorkerExit(&ctx, req, &reply);

    // 3. Shut down the worker DSM server cleanly.
    if (g_worker_server) {
        g_worker_server->Shutdown(std::chrono::system_clock::now() +
                                  std::chrono::milliseconds(200));
    }

    //fixes hang for seq-consistency 
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(0);
}

static void start_dsm_runtime() {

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

    // last line is Directory Server
    g_dir_target = lines.back();
    size_t num_workers = lines.size() - 1;

    if (const char *env_id = std::getenv("PSU_NODE_ID")) {
        g_my_id = std::atoi(env_id);
    } else {
        auto local_addrs = get_local_addrs();
        for (size_t i = 0; i < num_workers; ++i) {
            std::string host = lines[i].substr(0, lines[i].rfind(':'));
            if (local_addrs.count(host) > 0) {
                g_my_id = static_cast<int>(i);
                break;
            }
        }
    }

    if (g_my_id < 0 || g_my_id >= static_cast<int>(num_workers)) {
        std::cerr << "[dsm] Could not determine worker node ID.\n";
        std::exit(EXIT_FAILURE);
    }

    int base_port =
        std::stoi(lines[g_my_id].substr(lines[g_my_id].rfind(':') + 1));
    g_my_dsm_port = std::to_string(base_port + 1000);

    // 1. Start WorkerDsmService server
    ServerBuilder builder;
    builder.AddChannelArgument(GRPC_ARG_ALLOW_REUSEPORT, 0);
    builder.AddListeningPort("0.0.0.0:" + g_my_dsm_port,
                             grpc::InsecureServerCredentials());
    builder.RegisterService(&g_worker_service);
    g_worker_server = builder.BuildAndStart();
    if (!g_worker_server) {
        std::cerr << "[dsm] Failed to bind worker DSM port " << g_my_dsm_port
                  << "\n";
        std::exit(EXIT_FAILURE);
    }
    g_worker_thread = std::thread([]() { g_worker_server->Wait(); });
    g_worker_thread.detach();
    std::atexit(dsm_shutdown);

    // 2. Connect to Directory Server
    grpc::ChannelArguments args;
    args.SetMaxSendMessageSize(64 * 1024 * 1024);
    auto ch = grpc::CreateCustomChannel(
        g_dir_target, grpc::InsecureChannelCredentials(), args);
    g_dir_stub = DirectoryService::NewStub(ch);

    // 3. Install SIGSEGV handler
    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = dsm_sigsegv_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, nullptr) != 0) {
        perror("[dsm] sigaction");
        std::exit(EXIT_FAILURE);
    }
}

static void ensure_dsm_started() {
    std::call_once(g_dsm_init_flag, start_dsm_runtime);
}

static size_t register_with_directory(const std::string &name, size_t size,
                                      const void *initial_ptr) {
    RegisterRequest req;
    req.set_region_name(name);
    req.set_size(size);
    if (initial_ptr != nullptr && g_my_id == 0) {
        req.set_initial_data(static_cast<const char *>(initial_ptr), size);
    }

    while (true) {
        ClientContext ctx;
        RegisterReply reply;
        Status st = g_dir_stub->RegisterRegion(&ctx, req, &reply);
        if (st.ok())
            return reply.size();
        if (st.error_code() == grpc::StatusCode::UNAVAILABLE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        std::cerr << "[dsm] RegisterRegion failed: " << st.error_message()
                  << "\n";
        std::exit(EXIT_FAILURE);
    }
}

static void add_local_region(const std::string &name, void *base_ptr,
                             size_t size) {
    auto region = std::make_unique<LocalRegion>();
    region->name = name;
    region->base = reinterpret_cast<uintptr_t>(base_ptr);
    region->size = size;

    size_t num_pages = size / PAGE_SIZE;
    region->pages.reserve(num_pages);
    for (size_t i = 0; i < num_pages; ++i) {
        auto p = std::make_unique<LocalPage>();
        p->addr = reinterpret_cast<void *>(region->base + i * PAGE_SIZE);
        p->state = INVALID;
        region->pages.push_back(std::move(p));
    }

    {
        std::lock_guard<std::mutex> lk(g_regions_mtx);
        g_regions.push_back(std::move(region));
    }

    // protect all pages as INVALID (PROT_NONE) so first access faults to
    // Directory.
    if (mprotect(base_ptr, size, PROT_NONE) != 0) {
        perror("[dsm] mprotect");
        std::exit(EXIT_FAILURE);
    }
}

extern "C" {

static void install_sigsegv_handler() {
    static char alt_stack[65536];
    stack_t ss;
    ss.ss_sp = alt_stack;
    ss.ss_size = sizeof(alt_stack);
    ss.ss_flags = 0;
    sigaltstack(&ss, nullptr);

    struct sigaction sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = dsm_sigsegv_handler;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, nullptr) != 0) {
        perror("[dsm] sigaction");
        std::exit(EXIT_FAILURE);
    }
}

void psu_dsm_register_datasegment(void *psu_ds_start, size_t psu_ds_size) {
    ensure_dsm_started();

    size_t aligned_size =
        ((psu_ds_size + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE;
    std::string name =
        "__DATASEG_" + std::to_string(g_dataseg_counter++) + "__";

    register_with_directory(name, aligned_size, psu_ds_start);
    add_local_region(name, psu_ds_start, aligned_size);
    install_sigsegv_handler();
}

psu_dsm_ptr_t psu_dsm_malloc(char *name, size_t size) {
    ensure_dsm_started();
    std::string region_name(name);

    // If this node already mapped this name, return the existing pointer.
    {
        std::lock_guard<std::mutex> lk(g_regions_mtx);
        for (auto &r : g_regions) {
            if (r->name == region_name) {
                return reinterpret_cast<void *>(r->base);
            }
        }
    }

    size_t aligned_size = ((size + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE;
    size_t actual_size =
        register_with_directory(region_name, aligned_size, nullptr);

    void *mem = mmap(nullptr, actual_size, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        perror("[dsm] mmap");
        std::exit(EXIT_FAILURE);
    }

    add_local_region(region_name, mem, actual_size);
    return mem;
}

} // extern "C"
