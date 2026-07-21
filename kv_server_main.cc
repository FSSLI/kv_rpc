// kv_server_main.cc
// KV 服务进程入口:打开 KVDB → 注册 KVService → 起 RPC server。
// 写法严格对齐 rpc_framework examples/rpc/rpc_server_main.cc。
//
// 用法:
//   kv_server [db_path] [port]
//     db_path 默认 /tmp/kv_rpc_db
//     port    默认 9001(rpc_framework 的 echo 示例用 8888,岔开)

#include <arpa/inet.h>
#include <netinet/in.h>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>

#include "network/event_loop.h"
#include "server/rpc_server.h"
#include "kv_db.h"
#include "kv_service.h"

using namespace rpc;

int main(int argc, char** argv) {
    const std::string dbname = (argc > 1) ? argv[1] : "/tmp/kv_rpc_db";
    const uint16_t port = (argc > 2) ? static_cast<uint16_t>(std::atoi(argv[2])) : 9001;

    // 1) 打开 KV 引擎。
    //    db 是进程级 owner:main 作用域里最先构造、最后析构,
    //    保证比 RpcServer / KVService 都活得久。
    kv::KVDB::Options options;
    options.dbname = dbname;
    std::unique_ptr<kv::KVDB> db;
    kv::Status s = kv::KVDB::Open(options, &db);
    if (!s.ok()) {
        std::cerr << "[kv_server] open db failed: " << s.ToString() << std::endl;
        return 1;
    }
    std::cout << "[kv_server] db opened: " << dbname << std::endl;

    // 2) 起 RPC server 并注册 KVService。
    EventLoop loop;

    struct sockaddr_in listenAddr;
    std::memset(&listenAddr, 0, sizeof(listenAddr));
    listenAddr.sin_family = AF_INET;
    listenAddr.sin_port = htons(port);
    listenAddr.sin_addr.s_addr = INADDR_ANY;

    RpcServer server(&loop, listenAddr);
    server.setIdleTimeout(60);  // 60s 无流量连接被回收,与 echo 示例一致
    server.registerService(std::make_shared<KVService>(db.get()));
    server.start();

    std::cout << "[kv_server] KVService listening on port " << port << std::endl;
    loop.loop();  // 阻塞,直到 loop.quit()
    return 0;
}
